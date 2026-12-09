#include "Watches.h"
#include "Engine.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QUrl>
#include <algorithm>

namespace nucleo {

namespace {
constexpr int kPostTimeoutMs = 15000;
constexpr int kMaxBodyBytes = 64 * 1024; // mff-crystaleye's limit for one signal
constexpr int kMaxItemsPerPoll = 1000;
constexpr qint64 kKeepSeenDays = 90;

QString iso(const QDateTime &t) { return t.toUTC().toString(Qt::ISODateWithMs); }

int backoffS(int attempts)
{
    // 30 s, 60 s, 120 s ... at most 30 min.
    qint64 s = 30;
    for (int i = 1; i < attempts && s < 1800; ++i) s *= 2;
    return int(std::min<qint64>(s, 1800));
}
}

Watches::Watches(Engine *engine, QObject *parent) : QObject(parent), m_engine(engine)
{
    m_net.setProxy(QNetworkProxy::NoProxy);
    m_pumpTimer.setInterval(5000);
    connect(&m_pumpTimer, &QTimer::timeout, this, [this] {
        for (auto &w : m_watches) pump(*w);
    });
}

bool Watches::start(QString *error)
{
    const Config &c = m_engine->config();
    for (const WatchConfig &wc : c.watches) {
        auto w = std::make_shared<State>();
        w->config = wc;
        w->dir = c.watchesDir + QLatin1Char('/') + wc.name;
        if (!QDir().mkpath(w->dir)) {
            if (error) *error = QStringLiteral("watch %1: cannot create %2").arg(wc.name, w->dir);
            return false;
        }
        if (!load(*w, error)) return false;
        QString te;
        if (token(*w, &te).isEmpty())
            qWarning().noquote() << QStringLiteral("watch %1: %2; posts are retried until it is installed").arg(wc.name, te);
        w->pollTimer = std::make_unique<QTimer>();
        w->pollTimer->setInterval(wc.everyS * 1000);
        State *raw = w.get();
        connect(w->pollTimer.get(), &QTimer::timeout, this, [this, raw] { poll(*raw); });
        w->pollTimer->start();
        m_watches.insert(wc.name, w);
        qInfo().noquote() << QStringLiteral("watch %1 on: %2 quick %3 as %4 every %5 s, posts to %6 (%7 queued)")
                                 .arg(wc.name, wc.app, wc.quick, wc.user).arg(wc.everyS).arg(wc.url).arg(w->outbox.size());
        // The first poll soon after the start (the registrations are loaded by then).
        QTimer::singleShot(5000, this, [this, raw] { poll(*raw); });
    }
    if (!m_watches.isEmpty()) m_pumpTimer.start();
    return true;
}

QString Watches::token(const State &w, QString *error) const
{
    QFile f(w.config.tokenFile);
    if (!f.exists()) { if (error) *error = QStringLiteral("its token file %1 is missing").arg(w.config.tokenFile); return {}; }
    if (f.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther)) {
        if (error) *error = QStringLiteral("its token file %1 may be read by others than its owner (0600 is required)").arg(w.config.tokenFile);
        return {};
    }
    if (!f.open(QIODevice::ReadOnly)) { if (error) *error = QStringLiteral("cannot read its token file %1").arg(w.config.tokenFile); return {}; }
    const QString t = QString::fromUtf8(f.readAll()).trimmed();
    if (t.isEmpty() && error) *error = QStringLiteral("its token file %1 is empty").arg(w.config.tokenFile);
    return t;
}

bool Watches::load(State &w, QString *error)
{
    QFile f(w.dir + QStringLiteral("/state.json"));
    if (!f.exists()) return true; // first run: the cursor is null, the tools program answers "from now"
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("watch %1: cannot read %2").arg(w.config.name, f.fileName());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!d.isObject()) {
        if (error) *error = QStringLiteral("watch %1: %2 is not a JSON object (%3)").arg(w.config.name, f.fileName(), pe.errorString());
        return false;
    }
    const QJsonObject o = d.object();
    w.cursor = o.value("cursor");
    const QJsonObject seen = o.value("seen").toObject();
    for (auto it = seen.begin(); it != seen.end(); ++it)
        w.seen.insert(it.key(), QDateTime::fromString(it.value().toString(), Qt::ISODateWithMs));
    for (const auto &v : o.value("outbox").toArray()) {
        const QJsonObject e = v.toObject();
        Outgoing out;
        out.key = e.value("key").toString();
        out.item = e.value("item").toObject();
        out.queuedAt = QDateTime::fromString(e.value("queued_at").toString(), Qt::ISODateWithMs);
        out.nextTry = QDateTime::fromString(e.value("next_try").toString(), Qt::ISODateWithMs);
        out.attempts = e.value("attempts").toInt();
        w.outbox.append(out);
    }
    return true;
}

bool Watches::save(State &w)
{
    const QDateTime cutoff = QDateTime::currentDateTimeUtc().addDays(-kKeepSeenDays);
    QJsonObject seen;
    for (auto it = w.seen.begin(); it != w.seen.end();) {
        if (it.value() < cutoff) { it = w.seen.erase(it); continue; }
        seen.insert(it.key(), iso(it.value()));
        ++it;
    }
    QJsonArray outbox;
    for (const Outgoing &o : std::as_const(w.outbox))
        outbox.append(QJsonObject{{"key", o.key}, {"item", o.item}, {"queued_at", iso(o.queuedAt)},
                                  {"next_try", iso(o.nextTry)}, {"attempts", o.attempts}});
    QSaveFile f(w.dir + QStringLiteral("/state.json"));
    if (!f.open(QIODevice::WriteOnly)) {
        qCritical().noquote() << "watch" << w.config.name << ": cannot write" << f.fileName();
        return false;
    }
    f.write(QJsonDocument(QJsonObject{{"cursor", w.cursor}, {"seen", seen}, {"outbox", outbox}}).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        qCritical().noquote() << "watch" << w.config.name << ": cannot write" << f.fileName();
        return false;
    }
    return true;
}

void Watches::log(State &w, const QJsonObject &event)
{
    QJsonObject e{{"at", iso(QDateTime::currentDateTimeUtc())}};
    for (auto it = event.begin(); it != event.end(); ++it) e.insert(it.key(), it.value());
    QFile f(w.dir + QStringLiteral("/signals.jsonl"));
    if (f.open(QIODevice::Append)) f.write(QJsonDocument(e).toJson(QJsonDocument::Compact) + '\n');
    QString line = QStringLiteral("watch %1: %2").arg(w.config.name, event.value("event").toString());
    for (const char *k : {"key", "http", "attempt", "items", "queued", "next_try", "error"})
        if (event.contains(QLatin1String(k)))
            line += QStringLiteral(" %1=%2").arg(QLatin1String(k),
                event.value(QLatin1String(k)).isString() ? event.value(QLatin1String(k)).toString()
                                                         : QString::number(event.value(QLatin1String(k)).toDouble()));
    const QString ev = event.value("event").toString();
    if (ev == QLatin1String("failed") || ev == QLatin1String("abandoned") || ev == QLatin1String("retry")
        || ev == QLatin1String("poll_failed") || ev == QLatin1String("bad_item"))
        qWarning().noquote() << line;
    else
        qInfo().noquote() << line;
}

void Watches::poll(State &w)
{
    if (w.polling) return;
    w.polling = true;
    w.lastPoll = QDateTime::currentDateTimeUtc();
    const QString name = w.config.name;
    m_engine->quick(w.config.app, w.config.user, w.config.quick, QJsonObject{{"cursor", w.cursor}},
                    [this, name](const Result &r, const QJsonObject &answer) {
        const auto it = m_watches.constFind(name);
        if (it == m_watches.cend()) return;
        onPolled(**it, r.ok(), r.ok() ? QString() : QStringLiteral("%1 %2: %3").arg(r.http).arg(r.code, r.message), answer);
    });
}

void Watches::onPolled(State &w, bool ok, const QString &errorIn, const QJsonObject &envelope)
{
    w.polling = false;
    QString error = errorIn;
    // The quick request answers a screen answer (docs/tools-guide.md §7): {"ok", "message", "result": {"cursor", "items"}}.
    const QJsonObject answer = envelope.value("result").toObject();
    if (ok && !envelope.value("ok").isBool()) error = QStringLiteral("the answer is not {\"ok\", \"result\"}");
    else if (ok && !envelope.value("ok").toBool())
        error = QStringLiteral("refused: %1").arg(envelope.value("message").toString(QStringLiteral("(no message)")));
    else if (ok && !answer.value("cursor").isString()) error = QStringLiteral("the answer's result has no \"cursor\" string");
    else if (ok && !answer.value("items").isArray()) error = QStringLiteral("the answer's result has no \"items\" array");
    else if (ok && answer.value("items").toArray().size() > kMaxItemsPerPoll)
        error = QStringLiteral("the answer's result has more than %1 items").arg(kMaxItemsPerPoll);
    if (!error.isEmpty()) {
        // Logged at every poll in signals.jsonl; in the service log when it changes.
        QJsonObject e{{"event", "poll_failed"}, {"error", error.left(500)}};
        if (error != w.lastPollError) log(w, e);
        else {
            QFile f(w.dir + QStringLiteral("/signals.jsonl"));
            e.insert("at", iso(QDateTime::currentDateTimeUtc()));
            if (f.open(QIODevice::Append)) f.write(QJsonDocument(e).toJson(QJsonDocument::Compact) + '\n');
        }
        w.lastPollError = error;
        return;
    }
    if (!w.lastPollError.isEmpty()) log(w, {{"event", "poll_ok"}});
    w.lastPollError.clear();
    w.lastPollOk = QDateTime::currentDateTimeUtc();
    const bool first = w.cursor.isNull();
    const QJsonArray items = answer.value("items").toArray();
    const QDateTime now = QDateTime::currentDateTimeUtc();
    int queued = 0;
    QStringList skipped;
    for (const auto &v : items) {
        const QJsonObject item = v.toObject();
        const QJsonValue k = item.value(w.config.key);
        if (!v.isObject() || !k.isString() || k.toString().isEmpty() || k.toString().size() > 200) {
            log(w, {{"event", "bad_item"}, {"error", QStringLiteral("an item without a \"%1\" string").arg(w.config.key)},
                    {"item", QString::fromUtf8(QJsonDocument(item).toJson(QJsonDocument::Compact).left(300))}});
            continue;
        }
        const QString key = k.toString();
        if (w.seen.contains(key)) continue;
        w.seen.insert(key, now);
        if (first) {
            // The first run starts from now: what the program answers then is not signalled.
            skipped << key;
            continue;
        }
        w.outbox.append(Outgoing{key, item, now, now, 0});
        ++queued;
    }
    w.cursor = answer.value("cursor");
    // The state (cursor, keys, queue) is on disk before any of the new items is posted.
    save(w);
    if (first)
        log(w, {{"event", "started"}, {"cursor", w.cursor}, {"skipped", QJsonArray::fromStringList(skipped)}});
    for (int i = w.outbox.size() - queued; i < w.outbox.size(); ++i)
        log(w, {{"event", "queued"}, {"key", w.outbox.at(i).key}});
    pump(w);
}

void Watches::pump(State &w)
{
    if (w.posting || w.outbox.isEmpty()) return;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    int idx = -1;
    for (int i = 0; i < w.outbox.size(); ++i)
        if (w.outbox.at(i).nextTry <= now) { idx = i; break; }
    if (idx < 0) return;
    const Outgoing out = w.outbox.at(idx);
    const QString name = w.config.name;
    const int attempt = out.attempts + 1;

    // Answer of one attempt: http 0 is no answer (network error, timeout, no token).
    auto finish = [this, name, key = out.key, attempt](int http, const QJsonObject &body, const QString &error, qint64 ms) {
        const auto it = m_watches.constFind(name);
        if (it == m_watches.cend()) return;
        State &w = **it;
        w.posting = false;
        int i = -1;
        for (int j = 0; j < w.outbox.size(); ++j)
            if (w.outbox.at(j).key == key) { i = j; break; }
        if (i < 0) return;
        Outgoing &o = w.outbox[i];
        o.attempts = attempt;
        QJsonObject e{{"key", key}, {"attempt", attempt}, {"http", http}, {"ms", double(ms)}};
        if (http >= 200 && http < 300) {
            e.insert("event", body.value("duplicate").toBool() ? QStringLiteral("duplicate") : QStringLiteral("sent"));
            e.insert("answer", body);
            w.outbox.removeAt(i);
        } else if (http == 400 || http == 413 || http == 422) {
            e.insert("event", "failed");
            e.insert("error", error.isEmpty() ? QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact).left(500)) : error);
            w.outbox.removeAt(i);
        } else {
            e.insert("error", error.isEmpty() ? QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact).left(500)) : error);
            const QDateTime now = QDateTime::currentDateTimeUtc();
            if (o.queuedAt.addSecs(qint64(w.config.retryHours) * 3600) <= now) {
                e.insert("event", "abandoned");
                w.outbox.removeAt(i);
            } else {
                o.nextTry = now.addSecs(backoffS(attempt));
                e.insert("event", "retry");
                e.insert("next_try", iso(o.nextTry));
            }
        }
        save(w);
        log(w, e);
        pump(w);
    };

    QString te;
    const QString tok = token(w, &te);
    const QByteArray body = QJsonDocument(out.item).toJson(QJsonDocument::Compact);
    w.posting = true;
    if (body.size() > kMaxBodyBytes) {
        // Never accepted: failed at once (like a 400), not retried.
        w.posting = false;
        w.outbox.removeAt(idx);
        save(w);
        log(w, {{"event", "failed"}, {"key", out.key}, {"attempt", attempt}, {"http", 0},
                {"error", QStringLiteral("the item is %1 bytes, more than %2").arg(body.size()).arg(kMaxBodyBytes)}});
        pump(w);
        return;
    }
    if (tok.isEmpty()) {
        finish(0, {}, te, 0);
        return;
    }
    QNetworkRequest nr{QUrl(w.config.url)};
    nr.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    nr.setRawHeader("Authorization", "Bearer " + tok.toUtf8());
    nr.setTransferTimeout(kPostTimeoutMs);
    auto t = std::make_shared<QElapsedTimer>();
    t->start();
    QNetworkReply *reply = m_net.post(nr, body);
    connect(reply, &QNetworkReply::finished, this, [reply, t, finish] {
        reply->deleteLater();
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->readAll();
        const QJsonDocument d = QJsonDocument::fromJson(data);
        QString error;
        if (http == 0) error = reply->errorString();
        else if (!d.isObject() && !data.isEmpty()) error = QString::fromUtf8(data.left(300));
        finish(http, d.object(), error, t->elapsed());
    });
}

QJsonObject Watches::status() const
{
    QJsonArray list;
    for (const auto &w : m_watches) {
        QJsonArray queue;
        for (const Outgoing &o : w->outbox)
            queue.append(QJsonObject{{"key", o.key}, {"attempts", o.attempts}, {"queued_at", iso(o.queuedAt)}, {"next_try", iso(o.nextTry)}});
        list.append(QJsonObject{{"name", w->config.name}, {"app", w->config.app}, {"quick", w->config.quick}, {"user", w->config.user},
                                {"every_s", w->config.everyS}, {"url", w->config.url}, {"cursor", w->cursor},
                                {"last_poll", w->lastPoll.isValid() ? QJsonValue(iso(w->lastPoll)) : QJsonValue()},
                                {"last_poll_ok", w->lastPollOk.isValid() ? QJsonValue(iso(w->lastPollOk)) : QJsonValue()},
                                {"poll_error", w->lastPollError.isEmpty() ? QJsonValue() : QJsonValue(w->lastPollError)},
                                {"seen", int(w->seen.size())}, {"queue", queue}});
    }
    return {{"watches", list}};
}

}
