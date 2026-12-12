#include "AiExamples.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <memory>

namespace nucleo {

namespace {
constexpr qint64 kStageKeepMs = 24LL * 3600 * 1000;       // a staged file not used by an example
constexpr qint64 kStateKeepMs = 30LL * 24 * 3600 * 1000;  // a sent or refused example's state
constexpr qint64 kGiveUpMs = 7LL * 24 * 3600 * 1000;      // not delivered: refused
constexpr qint64 kPauseMs = 10LL * 60 * 1000;             // 401 or no token: the relay waits
constexpr qint64 kInlineBytes = 8LL * 1024 * 1024;        // larger files go through /uploads (mff-ai's body: 40 MB)
constexpr qint64 kMaxChunkBytes = 16LL * 1024 * 1024;     // mff-ai's chunkBytes through Nucleo
constexpr qsizetype kMaxExampleJson = 1024 * 1024;        // the example without its files
// One example at a time, at most 5 a second: each one makes mff-ai re-encode its image on the MFF server, which
// serves every MFF user (mff-ai and master, 12/12/2026).
constexpr int kMaxInFlight = 1;
constexpr qint64 kMinGapMs = 200;
constexpr int kWaitMs = 60 * 1000;                        // longest wait for a first attempt's outcome
constexpr int kTransferTimeoutMs = 5 * 60 * 1000;

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
QString msIso(qint64 ms) { return toIso(QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC)); }
qint64 isoMs(const QString &s) { const QDateTime t = fromIso(s); return t.isValid() ? t.toMSecsSinceEpoch() : 0; }
QString sha256(const QByteArray &b) { return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex()); }
Result bad(const QString &field, const QString &m) { return Result::fail(400, QStringLiteral("bad_request"), m, {{"field", field}}); }
Result off(const QString &why) { return Result::fail(404, QStringLiteral("examples_off"), QStringLiteral("AI examples are off: %1").arg(why)); }

bool isUuid(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return re.match(s).hasMatch();
}
bool isSha(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}$"));
    return re.match(s).hasMatch();
}

// The bank's file types (PNG, TIFF, JPEG, MRC), from the first bytes; mff-ai checks the file again.
QString fileType(const QByteArray &b, QString *ext)
{
    if (b.size() >= 1024 && b.mid(208, 4) == "MAP ") { *ext = QStringLiteral("mrc"); return QStringLiteral("application/x-mrc"); }
    if (b.startsWith("\x89PNG\r\n\x1a\n")) { *ext = QStringLiteral("png"); return QStringLiteral("image/png"); }
    if (b.startsWith(QByteArray("II*\0", 4)) || b.startsWith(QByteArray("MM\0*", 4))) { *ext = QStringLiteral("tif"); return QStringLiteral("image/tiff"); }
    if (b.startsWith("\xff\xd8\xff")) { *ext = QStringLiteral("jpg"); return QStringLiteral("image/jpeg"); }
    return {};
}

bool writeFile(const QString &path, const QByteArray &data, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(data) != data.size() || !f.flush()) {
        if (error) *error = QStringLiteral("cannot write %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}
} // namespace

AiExamples::AiExamples(const Config &config, QObject *parent) : QObject(parent), m_config(config), m_dir(config.aiExamplesDir)
{
    m_net.setProxy(QNetworkProxy::NoProxy);
    connect(&m_timer, &QTimer::timeout, this, &AiExamples::tick);
    connect(&m_pruneTimer, &QTimer::timeout, this, &AiExamples::prune);
}

bool AiExamples::start(QString *error)
{
    m_reason.clear();
    if (m_config.aiEndpoint.isEmpty()) m_reason = QStringLiteral("[ai] endpoint is not set");
    else if (m_config.aiTokenFile.isEmpty()) m_reason = QStringLiteral("[ai] token_file is not set");
    if (!m_reason.isEmpty()) {
        qInfo().noquote() << "AI examples off:" << m_reason;
        return true;
    }
    const QUrl url(m_config.aiEndpoint);
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))
        || !m_config.aiAllowedHosts.contains(url.host())) {
        if (error) *error = QStringLiteral("[ai] endpoint %1: the host must be one of [ai] allowed_hosts").arg(m_config.aiEndpoint);
        return false;
    }
    if (m_config.aiExampleQueueMax < 1 || m_config.aiExampleQueueMax > 1000000) {
        if (error) *error = QStringLiteral("[ai] example_queue_max must be 1-1000000");
        return false;
    }
    if (m_config.aiExampleMaxMb < 1 || m_config.aiExampleMaxMb > 256) {
        if (error) *error = QStringLiteral("[ai] example_max_mb must be 1-256 (mff-ai takes images up to 256 MB)");
        return false;
    }
    for (const char *sub : {"incoming", "queue", "sent", "refused"})
        if (!QDir().mkpath(m_dir + QLatin1Char('/') + QLatin1String(sub))) {
            if (error) *error = QStringLiteral("cannot make %1/%2").arg(m_dir, QLatin1String(sub));
            return false;
        }
    QFile::setPermissions(m_dir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    // The queue as it was left, and the senders' own ids of every example still known.
    m_pending.clear();
    m_clientIds.clear();
    const QDir queue(m_dir + QStringLiteral("/queue"));
    for (const QString &name : queue.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
        if (name.startsWith(QLatin1String(".tmp-"))) { QDir(queue.filePath(name)).removeRecursively(); continue; }
        QJsonObject st;
        QString e;
        if (!readJsonObject(queue.filePath(name) + QStringLiteral("/state.json"), &st, &e)) {
            qWarning().noquote() << "AI examples: queued" << name << "is damaged and left alone:" << e;
            continue;
        }
        m_pending.append({name, isoMs(st.value("queued").toString()), isoMs(st.value("next_try").toString()), st.value("tries").toInt()});
        if (st.contains("client_id")) m_clientIds.insert(st.value("owner").toString() + QLatin1Char('#') + st.value("client_id").toString(), name);
    }
    for (const char *sub : {"sent", "refused"}) {
        const QDir d(m_dir + QLatin1Char('/') + QLatin1String(sub));
        for (const QString &file : d.entryList({QStringLiteral("*.json")}, QDir::Files)) {
            QJsonObject st;
            if (readJsonObject(d.filePath(file), &st, nullptr) && st.contains("client_id"))
                m_clientIds.insert(st.value("owner").toString() + QLatin1Char('#') + st.value("client_id").toString(), file.chopped(5));
        }
    }
    std::sort(m_pending.begin(), m_pending.end(), [](const Pending &a, const Pending &b) { return a.queuedMs < b.queuedMs; });
    prune();
    m_timer.start(2000);
    m_pruneTimer.start(6 * 3600 * 1000);
    if (token().isEmpty()) qWarning().noquote() << "AI examples: the service token file" << m_config.aiTokenFile << "is missing or empty; nothing is sent until it is installed";
    qInfo().noquote() << "AI examples relay on:" << m_pending.size() << "queued, to" << m_config.aiEndpoint + QStringLiteral("/training/examples");
    return true;
}

QString AiExamples::token() const
{
    QFile f(m_config.aiTokenFile);
    if (m_config.aiTokenFile.isEmpty() || !f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll()).trimmed();
}

Result AiExamples::stage(const QByteArray &bytes, QJsonObject *answer)
{
    if (!enabled()) return off(m_reason);
    if (bytes.size() > maxFileBytes())
        return Result::fail(413, QStringLiteral("too_large"), QStringLiteral("a file is at most %1 MB").arg(m_config.aiExampleMaxMb), {{"limit", double(maxFileBytes())}});
    QString ext;
    const QString type = fileType(bytes, &ext);
    if (type.isEmpty()) return bad(QStringLiteral("body"), QStringLiteral("the body is a PNG, TIFF, JPEG or MRC file's bytes"));
    const QString sha = sha256(bytes);
    const QString path = m_dir + QStringLiteral("/incoming/") + sha;
    QString e;
    if (!writeFile(path + QStringLiteral(".part"), bytes, &e)) return Result::fail(500, QStringLiteral("internal"), e);
    QFile::remove(path);
    if (!QFile::rename(path + QStringLiteral(".part"), path)) return Result::fail(500, QStringLiteral("internal"), QStringLiteral("cannot store the file"));
    *answer = {{"file", sha}, {"type", type}, {"bytes", double(bytes.size())}};
    return Result{201, {}, {}, {}};
}

bool AiExamples::repeat(const QJsonObject &body, const ExampleSender &sender, const Done &done) const
{
    const QString clientId = body.value("client_id").toString();
    if (clientId.isEmpty()) return false;
    const QString known = m_clientIds.value(sender.owner + QLatin1Char('#') + clientId);
    QJsonObject st;
    if (known.isEmpty() || !get(known, sender.owner, false, &st).ok()) return false;
    st.insert("repeat", true);
    done(Result{200, {}, {}, {}}, st);
    return true;
}

void AiExamples::submit(const QJsonObject &body, const ExampleSender &sender, bool wait, Done done)
{
    if (!enabled()) { done(off(m_reason), {}); return; }
    if (repeat(body, sender, done)) return; // its staged files were used the first time
    QByteArray files[2];
    const char *names[2] = {"raw", "marked"};
    for (int i = 0; i < 2; ++i) {
        const QString field = QLatin1String(names[i]);
        if (i == 1 && !body.contains(field)) continue;
        const QString sha = body.value(field).toObject().value("file").toString();
        if (!isSha(sha)) { done(bad(field, QStringLiteral("%1: {\"file\": <sha256>} of a staged file").arg(field)), {}); return; }
        QFile f(m_dir + QStringLiteral("/incoming/") + sha);
        if (!f.open(QIODevice::ReadOnly)) {
            done(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("%1: no staged file %2 (send it first; files are kept 24 h)").arg(field, sha), {{"field", field}}), {});
            return;
        }
        files[i] = f.readAll();
    }
    QJsonObject b = body;
    b.remove(QStringLiteral("raw"));
    b.remove(QStringLiteral("marked"));
    submitFiles(b, files[0], files[1], sender, wait, [this, body, done](const Result &r, const QJsonObject &a) {
        if (r.ok() && !a.value("repeat").toBool())
            for (const char *n : {"raw", "marked"})
                if (body.contains(QLatin1String(n))) QFile::remove(m_dir + QStringLiteral("/incoming/") + body.value(QLatin1String(n)).toObject().value("file").toString());
        done(r, a);
    });
}

void AiExamples::submitFiles(QJsonObject body, const QByteArray &raw, const QByteArray &marked, const ExampleSender &sender, bool wait, Done done)
{
    if (!enabled()) { done(off(m_reason), {}); return; }
    if (repeat(body, sender, done)) return;
    body.remove(QStringLiteral("raw"));
    body.remove(QStringLiteral("marked"));
    const QString clientId = body.take(QStringLiteral("client_id")).toString();
    static const QRegularExpression idRe(QStringLiteral("^[A-Za-z0-9._:#/-]{1,100}$"));
    if (!clientId.isEmpty() && !idRe.match(clientId).hasMatch()) { done(bad(QStringLiteral("client_id"), QStringLiteral("client_id: 1-100 of A-Z a-z 0-9 . _ : # / -")), {}); return; }
    const QString session = body.value("session").toString();
    if (session.isEmpty() || session.size() > 200) {
        done(bad(QStringLiteral("session"), QStringLiteral("session: the source's own key of the session, 1-200 characters (mff-ai turns it into a code)")), {});
        return;
    }
    if (body.contains("source") && !body.value("source").isObject()) { done(bad(QStringLiteral("source"), QStringLiteral("source: an object")), {}); return; }
    // The source app is Nucleo's to say: the sender's registration, never the example.
    const QString version = body.value("source").toObject().value("version").toString(sender.version);
    QJsonObject source{{"app", sender.source}};
    if (!version.isEmpty()) source.insert("version", version);
    body.insert("source", source);
    if (!body.contains("schemaVersion")) body.insert("schemaVersion", 1);
    if (QJsonDocument(body).toJson(QJsonDocument::Compact).size() > kMaxExampleJson) {
        done(Result::fail(413, QStringLiteral("too_large"), QStringLiteral("the example without its files is at most 1 MiB")), {});
        return;
    }
    QString rawExt, markedExt;
    const QString rawType = fileType(raw, &rawExt);
    if (rawType.isEmpty()) { done(bad(QStringLiteral("raw"), QStringLiteral("raw: a PNG, TIFF, JPEG or MRC file")), {}); return; }
    const QString markedType = marked.isEmpty() ? QString() : fileType(marked, &markedExt);
    if (!marked.isEmpty() && markedType != QLatin1String("image/png") && markedType != QLatin1String("image/jpeg")) {
        done(bad(QStringLiteral("marked"), QStringLiteral("marked: a PNG or JPEG file")), {});
        return;
    }
    for (const auto &[field, size] : {std::pair<QString, qint64>{QStringLiteral("raw"), raw.size()}, {QStringLiteral("marked"), marked.size()}})
        if (size > maxFileBytes()) {
            done(Result::fail(413, QStringLiteral("too_large"), QStringLiteral("%1: at most %2 MB").arg(field).arg(m_config.aiExampleMaxMb),
                              {{"field", field}, {"limit", double(maxFileBytes())}}), {});
            return;
        }
    // A full queue: the sender sends again later (a backfill feeds the queue in batches, docs/ai-examples.md §5).
    if (m_pending.size() >= m_config.aiExampleQueueMax) {
        done(Result::fail(503, QStringLiteral("queue_full"),
                          QStringLiteral("%1 examples are waiting to be sent ([ai] example_queue_max); send again later").arg(m_pending.size()),
                          {{"queued", int(m_pending.size())}, {"max", m_config.aiExampleQueueMax}}), {});
        return;
    }
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const qint64 now = nowMs();
    QJsonObject files{{"raw", QJsonObject{{"file", QStringLiteral("raw.") + rawExt}, {"type", rawType}}}};
    if (!marked.isEmpty()) files.insert("marked", QJsonObject{{"file", QStringLiteral("marked.") + markedExt}, {"type", markedType}});
    QJsonObject state{{"id", id}, {"state", "queued"}, {"owner", sender.owner}, {"source", sender.source}, {"area", body.value("area")},
                      {"task", body.value("task")}, {"queued", msIso(now)}, {"tries", 0}, {"next_try", msIso(now)}, {"files", files}};
    if (!clientId.isEmpty()) state.insert("client_id", clientId);
    const QString tmp = m_dir + QStringLiteral("/queue/.tmp-") + id;
    QString e;
    if (!QDir().mkpath(tmp) || !writeFile(tmp + QStringLiteral("/raw.") + rawExt, raw, &e)
        || (!marked.isEmpty() && !writeFile(tmp + QStringLiteral("/marked.") + markedExt, marked, &e))
        || !writeJsonAtomic(tmp + QStringLiteral("/example.json"), body, &e) || !writeJsonAtomic(tmp + QStringLiteral("/state.json"), state, &e)
        || !QDir().rename(tmp, queueDir(id))) {
        QDir(tmp).removeRecursively();
        done(Result::fail(500, QStringLiteral("internal"), e.isEmpty() ? QStringLiteral("cannot queue the example") : e), {});
        return;
    }
    m_pending.append({id, now, now, 0});
    if (!clientId.isEmpty()) m_clientIds.insert(sender.owner + QLatin1Char('#') + clientId, id);
    qInfo().noquote() << "AI example" << id << "queued:" << body.value("area").toString() + QLatin1Char('/') + body.value("task").toString()
                      << "from" << sender.source << "(" + sender.owner + ")";
    const QString owner = sender.owner;
    // A sender that waits gets the first attempt's outcome when no other example is due before it (the one being
    // sent, if any, ends first); behind a backlog it gets "queued" at once.
    const qint64 t = nowMs();
    const bool behind = std::any_of(m_pending.cbegin(), m_pending.cend(), [&](const Pending &p) {
        return p.id != id && !m_inFlight.contains(p.id) && p.nextTryMs <= t; // due now, ahead of this one
    });
    if (!wait || t < m_pausedUntilMs || behind) {
        QJsonObject st;
        get(id, owner, false, &st);
        done(Result{201, {}, {}, {}}, st);
        return;
    }
    // The first attempt now; the sender gets its outcome, or "queued" after 60 s.
    auto fired = std::make_shared<bool>(false);
    const Done once = [this, id, owner, done, fired](const Result &, const QJsonObject &) {
        if (*fired) return;
        *fired = true;
        QJsonObject st;
        get(id, owner, false, &st);
        done(Result{201, {}, {}, {}}, st);
    };
    m_waiters[id].append(once);
    QTimer::singleShot(kWaitMs, this, [once] { once({}, {}); });
    tick(); // at once, or when the one being sent has its answer and 200 ms have passed
}

Result AiExamples::get(const QString &id, const QString &owner, bool admin, QJsonObject *answer) const
{
    const Result missing = Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no example %1").arg(id));
    if (!isUuid(id)) return missing;
    QJsonObject st;
    if (!readJsonObject(queueDir(id) + QStringLiteral("/state.json"), &st, nullptr)
        && !readJsonObject(m_dir + QStringLiteral("/sent/") + id + QStringLiteral(".json"), &st, nullptr)
        && !readJsonObject(m_dir + QStringLiteral("/refused/") + id + QStringLiteral(".json"), &st, nullptr))
        return missing;
    if (!admin && st.value("owner").toString() != owner) return missing;
    st.remove(QStringLiteral("owner"));
    st.remove(QStringLiteral("files"));
    *answer = st;
    return {};
}

QJsonObject AiExamples::status() const
{
    QJsonObject o{{"enabled", enabled()}};
    if (!enabled()) { o.insert("reason", m_reason); return o; }
    o.insert("queued", int(m_pending.size()));
    o.insert("queue_max", m_config.aiExampleQueueMax);
    if (!m_pending.isEmpty()) o.insert("oldest_queued", msIso(m_pending.first().queuedMs));
    o.insert("sending", int(m_inFlight.size()));
    if (m_pausedUntilMs > nowMs()) o.insert("paused_until", msIso(m_pausedUntilMs));
    if (!m_lastError.isEmpty()) o.insert("last_error", m_lastError);
    o.insert("sent_since_start", double(m_sent));
    o.insert("refused_since_start", double(m_refused));
    return o;
}

void AiExamples::tick()
{
    // The backlog, oldest first, one at a time and at most one start per kMinGapMs; each answer starts the next.
    if (!enabled() || m_pending.isEmpty() || m_inFlight.size() >= kMaxInFlight) return;
    const qint64 now = nowMs();
    if (now < m_pausedUntilMs) return;
    if (now - m_lastStartMs < kMinGapMs) {
        if (!m_gapTimer) {
            m_gapTimer = true;
            QTimer::singleShot(kMinGapMs - (now - m_lastStartMs), this, [this] { m_gapTimer = false; tick(); });
        }
        return;
    }
    QStringList due, expired;
    for (const Pending &p : std::as_const(m_pending)) {
        if (m_inFlight.size() + due.size() >= kMaxInFlight) break;
        if (m_inFlight.contains(p.id)) continue;
        if (now - p.queuedMs > kGiveUpMs) expired << p.id;
        else if (p.nextTryMs <= now) due << p.id;
    }
    for (const QString &id : std::as_const(expired)) {
        close(id, QStringLiteral("refused"), {{"reason", QStringLiteral("not delivered in 7 days: %1").arg(m_lastError)}});
        ++m_refused;
    }
    for (const QString &id : std::as_const(due)) attempt(id);
}

void AiExamples::post(const QString &path, const QJsonObject &body, Reply reply)
{
    QNetworkRequest req(QUrl(m_config.aiEndpoint + path));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Authorization", "Bearer " + token().toUtf8());
    req.setTransferTimeout(kTransferTimeoutMs);
    QNetworkReply *r = m_net.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(r, &QNetworkReply::finished, this, [r, reply] {
        r->deleteLater();
        const int http = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply(http, QJsonDocument::fromJson(r->readAll()).object(), http == 0 ? r->errorString() : QString());
    });
}

void AiExamples::upload(const QString &path, const QString &type,
                        std::function<void(const QString &, int, const QJsonObject &, const QString &)> done)
{
    auto f = std::make_shared<QFile>(path);
    if (!f->open(QIODevice::ReadOnly)) { done({}, 0, {}, QStringLiteral("cannot read %1").arg(path)); return; }
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(f.get());
    const qint64 size = f->size();
    post(QStringLiteral("/training/uploads"), {{"bytes", double(size)}, {"sha256", QString::fromLatin1(h.result().toHex())}, {"type", type}},
         [this, f, size, done](int http, const QJsonObject &a, const QString &net) {
        if (http != 201 && http != 200) { done({}, http, a, net); return; }
        const QString up = a.value("upload").toString();
        const qint64 chunk = std::clamp<qint64>(qint64(a.value("chunkBytes").toDouble()), 64 * 1024, kMaxChunkBytes);
        auto step = std::make_shared<std::function<void(int)>>();
        *step = [this, f, size, chunk, up, done, step](int index) {
            if (qint64(index) * chunk >= size) {
                QTimer::singleShot(0, this, [step] { *step = nullptr; });
                done(up, 201, {}, {});
                return;
            }
            f->seek(qint64(index) * chunk);
            const QByteArray data = f->read(chunk);
            post(QStringLiteral("/training/uploads/%1/chunks").arg(up), {{"index", index}, {"data", QString::fromLatin1(data.toBase64())}},
                 [this, done, step, index](int http, const QJsonObject &a, const QString &net) {
                if (http != 200 && http != 201) {
                    QTimer::singleShot(0, this, [step] { *step = nullptr; });
                    done({}, http, a, net);
                    return;
                }
                (*step)(index + 1);
            });
        };
        (*step)(0);
    });
}

void AiExamples::attempt(const QString &id)
{
    if (token().isEmpty()) {
        m_lastError = QStringLiteral("the service token file %1 is missing or empty").arg(m_config.aiTokenFile);
        m_pausedUntilMs = nowMs() + kPauseMs;
        qWarning().noquote() << "AI examples:" << m_lastError;
        notify(id);
        return;
    }
    const QString dir = queueDir(id);
    auto example = std::make_shared<QJsonObject>();
    QJsonObject st;
    QString e;
    if (!readJsonObject(dir + QStringLiteral("/example.json"), example.get(), &e) || !readJsonObject(dir + QStringLiteral("/state.json"), &st, &e)) {
        close(id, QStringLiteral("refused"), {{"reason", QStringLiteral("damaged in the queue: %1").arg(e)}});
        ++m_refused;
        notify(id);
        return;
    }
    m_inFlight.insert(id);
    m_lastStartMs = nowMs();
    // Each file inline, or uploaded first when it is large; then the example.
    const QJsonObject files = st.value("files").toObject();
    auto parts = std::make_shared<QStringList>(files.keys());
    auto step = std::make_shared<std::function<void()>>();
    *step = [this, id, dir, files, parts, step, example] {
        auto stop = [this, step] { QTimer::singleShot(0, this, [step] { *step = nullptr; }); };
        if (parts->isEmpty()) {
            stop();
            post(QStringLiteral("/training/examples"), *example, [this, id](int http, const QJsonObject &a, const QString &net) { finished(id, http, a, net); });
            return;
        }
        const QString part = parts->takeFirst();
        const QJsonObject info = files.value(part).toObject();
        const QString path = dir + QLatin1Char('/') + info.value("file").toString();
        const QString type = info.value("type").toString();
        if (QFileInfo(path).size() <= kInlineBytes) {
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly)) {
                stop();
                finished(id, 0, {}, QStringLiteral("cannot read %1").arg(path));
                return;
            }
            example->insert(part, QJsonObject{{"data", QString::fromLatin1(f.readAll().toBase64())}, {"type", type}});
            (*step)();
            return;
        }
        upload(path, type, [this, id, part, type, step, example, stop](const QString &up, int http, const QJsonObject &a, const QString &net) {
            if (up.isEmpty()) {
                stop();
                finished(id, http, a, net);
                return;
            }
            example->insert(part, QJsonObject{{"upload", up}, {"type", type}});
            (*step)();
        });
    };
    (*step)();
}

void AiExamples::finished(const QString &id, int http, const QJsonObject &answer, const QString &networkError)
{
    m_inFlight.remove(id);
    QTimer::singleShot(0, this, &AiExamples::tick); // the next of the backlog at once, not at the next 2 s tick
    const auto it = std::find_if(m_pending.begin(), m_pending.end(), [&](const Pending &p) { return p.id == id; });
    if (it == m_pending.end()) { notify(id); return; }
    // mff-ai's errors: {error, code}.
    const QString why = http == 0 ? networkError
                                  : QStringLiteral("HTTP %1 %2: %3").arg(http).arg(answer.value("code").toString(), answer.value("error").toString());
    if (http == 200 || http == 201) {
        close(id, QStringLiteral("sent"), {{"http", http}, {"bank", answer}});
        ++m_sent;
        m_lastError.clear();
        notify(id);
        return;
    }
    // 409 "conflict": the id or this image and label are already in the bank with other content: final. 409
    // "bad_index" (a chunk out of order) and 404 (an upload expired) are tried again from the start.
    if (http == 400 || http == 403 || (http == 409 && answer.value("code").toString() == QLatin1String("conflict"))) {
        close(id, QStringLiteral("refused"), {{"http", http}, {"reason", answer.value("error").toString(why)}, {"code", answer.value("code")}});
        ++m_refused;
        notify(id);
        return;
    }
    const qint64 now = nowMs();
    m_lastError = why;
    if (http == 401) {
        m_pausedUntilMs = now + kPauseMs;
        it->nextTryMs = m_pausedUntilMs;
        qWarning().noquote() << "AI examples: mff-ai refused Nucleo's token (" + why + "); the relay waits 10 min";
    } else {
        // 404 (an upload expired), 409 bad_index (a chunk out of order), 503 (the bank cannot write), others, the network:
        // again later, from the start.
        const qint64 waitS = std::min<qint64>(60LL << std::min(it->tries, 5), 1800);
        it->nextTryMs = now + waitS * 1000;
        ++it->tries;
        qInfo().noquote() << "AI example" << id << "not sent (" + why + "), next try in" << waitS << "s";
    }
    QJsonObject st;
    if (readJsonObject(queueDir(id) + QStringLiteral("/state.json"), &st, nullptr)) {
        st.insert("tries", it->tries);
        st.insert("next_try", msIso(it->nextTryMs));
        st.insert("last_error", why);
        writeJsonAtomic(queueDir(id) + QStringLiteral("/state.json"), st, nullptr);
    }
    notify(id);
}

void AiExamples::notify(const QString &id)
{
    const QList<Done> waiting = m_waiters.take(id);
    for (const Done &d : waiting) d({}, {});
}

void AiExamples::close(const QString &id, const QString &state, const QJsonObject &extra)
{
    QJsonObject st;
    readJsonObject(queueDir(id) + QStringLiteral("/state.json"), &st, nullptr);
    st.insert("id", id);
    st.insert("state", state);
    st.insert(state, isoNow()); // "sent" or "refused": when
    st.remove(QStringLiteral("next_try"));
    for (auto it = extra.begin(); it != extra.end(); ++it) st.insert(it.key(), it.value());
    QString e;
    if (!writeJsonAtomic(m_dir + QLatin1Char('/') + state + QLatin1Char('/') + id + QStringLiteral(".json"), st, &e))
        qWarning().noquote() << "AI examples:" << e;
    QDir(queueDir(id)).removeRecursively();
    m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(), [&](const Pending &p) { return p.id == id; }), m_pending.end());
    if (state == QLatin1String("sent"))
        qInfo().noquote() << "AI example" << id << "sent: bank id" << st.value("bank").toObject().value("id").toString();
    else
        qWarning().noquote() << "AI example" << id << "refused:" << st.value("reason").toString();
}

void AiExamples::prune()
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QDir incoming(m_dir + QStringLiteral("/incoming"));
    for (const QFileInfo &fi : incoming.entryInfoList(QDir::Files))
        if (fi.lastModified().msecsTo(now) > kStageKeepMs) QFile::remove(fi.filePath());
    for (const char *sub : {"sent", "refused"}) {
        const QDir d(m_dir + QLatin1Char('/') + QLatin1String(sub));
        for (const QFileInfo &fi : d.entryInfoList({QStringLiteral("*.json")}, QDir::Files))
            if (fi.lastModified().msecsTo(now) > kStateKeepMs) QFile::remove(fi.filePath());
    }
}

}
