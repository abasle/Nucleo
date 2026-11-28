#include "nucleo/agent/Agent.h"
#include "nucleo/agent/Sign.h"

#include <QDateTime>
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUuid>
#include <cstdlib>

namespace nucleo::agent {

namespace {
QString utcNow() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
constexpr int kRetryMs = 5000;
constexpr int kClockRetryMs = 30000;
constexpr int kRefusedRetryMs = 60000;
constexpr int kBusyRetryMs = 10000;
constexpr int kSaveDelayMs = 10000;
}

Agent::Agent(AgentConfig config, QObject *parent)
    : QObject(parent), m_config(std::move(config)), m_outbox(m_config.stateDir + QStringLiteral("/outbox.json")),
      m_handled(m_config.stateDir + QStringLiteral("/handled.json"))
{
    // A LAN address must never go through a system or WinINET proxy.
    m_nam.setProxy(QNetworkProxy::NoProxy);
    for (QTimer *t : {&m_helloRetry, &m_pollRetry, &m_sendRetry, &m_saveTimer, &m_stateTimer}) t->setSingleShot(true);
    connect(&m_helloRetry, &QTimer::timeout, this, &Agent::sayHello);
    connect(&m_pollRetry, &QTimer::timeout, this, &Agent::poll);
    connect(&m_sendRetry, &QTimer::timeout, this, &Agent::sendNext);
    connect(&m_saveTimer, &QTimer::timeout, this, &Agent::persist);
    connect(&m_stateTimer, &QTimer::timeout, this, &Agent::queueState);
    m_testSkewS = qEnvironmentVariableIntValue("NUCLEO_AGENT_CLOCK_SKEW_S");
    m_flushTimer.setInterval(m_config.logFlushMs);
    connect(&m_flushTimer, &QTimer::timeout, this, &Agent::flushLines);
}

Agent::~Agent()
{
    if (!m_closing) {
        flushLines();
        persist();
    }
    for (QPointer<QNetworkReply> *r : {&m_hello, &m_poll, &m_send}) {
        QNetworkReply *x = *r;
        *r = nullptr;
        if (x) x->abort();
    }
}

bool Agent::open(QString *error)
{
    if (!readKeyFile(m_config.keyFile, &m_key, error)) return false;
    if (!m_outbox.load(error) || !m_handled.load(error)) return false;
    m_flushTimer.start();
    diag(QStringLiteral("info"), QStringLiteral("nucleo_open"),
         {{"instrument", m_config.instrument}, {"url", m_config.nucleoUrl.toString()}, {"key_bytes", int(m_key.size())},
          {"queued", m_outbox.size()}, {"handled_ids", m_handled.size()}});
    return true;
}

QNetworkReply *Agent::post(const QString &endpoint, const QJsonObject &body, int timeoutMs, Done done)
{
    const QByteArray path = "/api/v1/instruments/" + m_config.instrument.toUtf8() + "/agent/" + endpoint.toUtf8();
    QUrl url = m_config.nucleoUrl;
    url.setPath(QString::fromUtf8(path));
    // The body is serialised once; the same bytes are hashed, signed and sent.
    const QByteArray bytes = compact(body);
    const qint64 ts = QDateTime::currentSecsSinceEpoch() + m_testSkewS + m_offsetS;
    const QByteArray nonce = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    req.setRawHeader("Authorization", authorization(m_config.instrument, m_key, "POST", path, ts, nonce, bytes));
    req.setTransferTimeout(timeoutMs);
    QNetworkReply *reply = m_nam.post(req, bytes);
    connect(reply, &QNetworkReply::finished, this, [reply, done = std::move(done)] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject answer = reply->isOpen() ? QJsonDocument::fromJson(reply->readAll()).object() : QJsonObject();
        done(status, answer, reply);
        reply->deleteLater();
    });
    return reply;
}

void Agent::setLink(Link link, const QString &text)
{
    if (link == m_link && link != Link::Retrying && link != Link::Refused) return;
    m_link = link;
    emit linkChanged(link, text);
}

void Agent::setEnabled(bool on)
{
    if (on == m_enabled) return;
    m_enabled = on;
    if (on) {
        setLink(Link::Connecting, QStringLiteral("connecting to %1").arg(m_config.nucleoUrl.toString()));
        sayHello();
        return;
    }
    m_helloDone = false;
    for (QTimer *t : {&m_helloRetry, &m_pollRetry, &m_sendRetry}) t->stop();
    for (QPointer<QNetworkReply> *r : {&m_hello, &m_poll, &m_send}) {
        QNetworkReply *x = *r;
        *r = nullptr; // the finished handler ignores a reply that is no longer the current one
        if (x) x->abort();
    }
    persist();
    setLink(Link::Off, QStringLiteral("link off"));
}

void Agent::setCommands(const QJsonArray &commands)
{
    if (commands == m_commands) return;
    m_commands = commands;
    if (!m_enabled) return;
    if (QNetworkReply *x = m_hello) { m_hello = nullptr; x->abort(); }
    m_helloRetry.stop();
    sayHello();
}

bool Agent::isControl(const QString &command) const
{
    for (const auto &v : m_commands) {
        const QJsonObject c = v.toObject();
        if (c.value("name").toString() == command) return c.value("control").toBool(true);
    }
    return true; // not published: treated as a control command
}

bool Agent::adoptClock(const QJsonObject &body)
{
    const QJsonValue serverUnix = body.value("error").toObject().value("details").toObject().value("server_unix");
    if (!serverUnix.isDouble()) return false;
    const qint64 offset = qint64(serverUnix.toDouble()) - (QDateTime::currentSecsSinceEpoch() + m_testSkewS);
    if (std::llabs(offset - m_offsetS) <= 2) return false;
    m_offsetS = offset;
    diag(QStringLiteral("warning"), QStringLiteral("nucleo_clock"), {{"offset_s", offset}});
    return true;
}

int Agent::retryAfterMs(QNetworkReply *reply, int fallbackMs) const
{
    bool ok = false;
    const int s = reply ? reply->rawHeader("Retry-After").toInt(&ok) : 0;
    return ok && s > 0 && s <= 3600 ? s * 1000 : fallbackMs;
}

void Agent::retryAfter(QTimer &timer, int ms)
{
    if (m_enabled) timer.start(ms);
}

void Agent::sayHello()
{
    if (!m_enabled || m_hello) return;
    const QJsonObject body{{"agent", m_config.agentId}, {"version", m_config.version}, {"commands", m_commands}};
    m_hello = post(QStringLiteral("hello"), body, m_config.requestTimeoutMs, [this](int status, const QJsonObject &answer, QNetworkReply *reply) {
        if (reply != m_hello) return;
        m_hello = nullptr;
        if (status == 200) {
            m_helloDone = true;
            setLink(Link::Online, QStringLiteral("online"));
            diag(QStringLiteral("info"), QStringLiteral("nucleo_hello"), {{"commands", int(m_commands.size())}});
            poll();
            queueState();
            sendNext();
            return;
        }
        const QString why = answer.value("error").toObject().value("message").toString(reply->errorString());
        diag(QStringLiteral("warning"), QStringLiteral("nucleo_hello_failed"), {{"status", status}, {"error", why}});
        if (status == 401) {
            setLink(Link::Refused, QStringLiteral("refused: %1").arg(why));
            retryAfter(m_helloRetry, adoptClock(answer) ? kRetryMs : kClockRetryMs);
        } else if (status == 403 || status == 404) {
            setLink(Link::Refused, QStringLiteral("refused: %1").arg(why));
            retryAfter(m_helloRetry, kRefusedRetryMs);
        } else {
            setLink(Link::Retrying, QStringLiteral("unreachable: %1").arg(why));
            retryAfter(m_helloRetry, status == 429 || status == 503 ? retryAfterMs(reply, kBusyRetryMs) : kRetryMs);
        }
    });
}

void Agent::poll()
{
    if (!m_enabled || !m_helloDone || m_poll || m_closing) return;
    const QJsonObject body{{"agent", m_config.agentId}, {"wait", m_config.pollWaitS}};
    m_poll = post(QStringLiteral("poll"), body, (m_config.pollWaitS + 10) * 1000, [this](int status, const QJsonObject &answer, QNetworkReply *reply) {
        if (reply != m_poll) return;
        m_poll = nullptr;
        if (status == 200) {
            m_pollClosedOnce = false;
            setLink(Link::Online, QStringLiteral("online"));
            handlePoll(answer);
            poll();
            return;
        }
        const QString why = answer.value("error").toObject().value("message").toString(reply->errorString());
        if (status == 0 && reply->error() == QNetworkReply::RemoteHostClosedError && !m_pollClosedOnce) {
            // A kept-alive connection the server had closed: poll again at once, once.
            m_pollClosedOnce = true;
            retryAfter(m_pollRetry, 100);
            return;
        }
        if (status == 401) {
            setLink(Link::Refused, QStringLiteral("refused: %1").arg(why));
            retryAfter(m_pollRetry, adoptClock(answer) ? kRetryMs : kClockRetryMs);
        } else if (status == 403 || status == 404) {
            setLink(Link::Refused, QStringLiteral("refused: %1").arg(why));
            retryAfter(m_pollRetry, kRefusedRetryMs);
        } else {
            setLink(Link::Retrying, QStringLiteral("unreachable: %1").arg(why));
            retryAfter(m_pollRetry, status == 429 || status == 503 ? retryAfterMs(reply, kBusyRetryMs) : kRetryMs);
        }
    });
}

void Agent::handlePoll(const QJsonObject &answer)
{
    if (answer.contains("lease")) {
        const QJsonObject lease = answer.value("lease").toObject();
        if (lease != m_lease) {
            m_lease = lease;
            emit leaseChanged(lease);
        }
    }
    const QJsonArray commands = answer.value("commands").toArray();
    if (commands.isEmpty()) return;
    QJsonArray ids;
    for (const auto &v : commands) ids.append(v.toObject().value("id"));
    // Every delivered id is acknowledged at once, also one already handled (Nucleo delivers again
    // when an acknowledgement was lost).
    post(QStringLiteral("ack"), {{"ids", ids}}, m_config.requestTimeoutMs, [this](int status, const QJsonObject &, QNetworkReply *) {
        if (status != 200) diag(QStringLiteral("warning"), QStringLiteral("nucleo_ack_failed"), {{"status", status}});
    });
    const QDateTime now = QDateTime::currentDateTimeUtc().addSecs(m_testSkewS + m_offsetS); // the corrected clock
    for (const auto &v : commands) {
        const QJsonObject o = v.toObject();
        Command c{o.value("id").toString(), o.value("command").toString(), o.value("args").toObject(), o.value("deadline").toString(),
                  o.value("attempt").toInt(), o.value("by").toString(), o.value("on_behalf_of").toString(), o.value("lease_id").toString()};
        if (c.id.isEmpty()) continue;
        if (m_handled.contains(c.id)) {
            diag(QStringLiteral("info"), QStringLiteral("nucleo_repeat_ignored"), {{"id", c.id}, {"command", c.command}});
            continue;
        }
        m_handled.add(c.id, c.deadline);
        QString e;
        if (!m_handled.save(&e)) diag(QStringLiteral("error"), QStringLiteral("nucleo_handled_not_saved"), {{"error", e}});
        diag(QStringLiteral("info"), QStringLiteral("nucleo_command"),
             {{"id", c.id}, {"command", c.command}, {"by", c.by}, {"on_behalf_of", c.onBehalfOf}, {"attempt", c.attempt}});
        const QDateTime deadline = QDateTime::fromString(c.deadline, Qt::ISODateWithMs);
        if (deadline.isValid() && deadline < now) { reply(c.id, false, {}, QStringLiteral("deadline passed")); continue; }
        if (!o.value("args").isObject() && !o.value("args").isUndefined() && !o.value("args").isNull()) {
            reply(c.id, false, {}, QStringLiteral("args must be a JSON object"));
            continue;
        }
        if (m_localControl && isControl(c.command)) { reply(c.id, false, {}, QStringLiteral("local operator has control")); continue; }
        if (!m_handler) { reply(c.id, false, {}, QStringLiteral("no command handler")); continue; }
        m_handler(c);
    }
}

void Agent::reply(const QString &commandId, bool ok, const QJsonObject &result, const QString &error)
{
    QJsonObject body{{"id", commandId}, {"ok", ok}};
    if (ok) body.insert("result", result);
    else body.insert("error", error.isEmpty() ? QStringLiteral("failed") : error);
    m_outbox.push({QStringLiteral("reply"), body});
    saveSoon();
    sendNext();
}

void Agent::sendEvent(const QString &kind, const QJsonObject &data, const QString &commandId)
{
    const QJsonObject e{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"time", utcNow()}, {"kind", kind},
                        {"command_id", commandId}, {"data", data}};
    m_outbox.push({QStringLiteral("events"), {{"events", QJsonArray{e}}}});
    saveSoon();
    sendNext();
}

void Agent::setState(const QJsonObject &snapshot)
{
    m_state = snapshot;
    queueState();
}

void Agent::queueState()
{
    if (m_state.isEmpty()) return;
    const qsizetype bytes = compact(m_state).size();
    if (bytes > m_config.maxStateBytes) {
        diag(QStringLiteral("error"), QStringLiteral("nucleo_state_too_large"), {{"bytes", qint64(bytes)}, {"max", m_config.maxStateBytes}});
        return;
    }
    const bool started = m_sinceState.isValid();
    const qint64 elapsed = started ? m_sinceState.elapsed() : 0;
    if (m_state == m_stateSent && started) {
        if (m_config.stateIdleIntervalMs <= 0) return;
        if (elapsed < m_config.stateIdleIntervalMs) {
            if (!m_stateTimer.isActive()) m_stateTimer.start(int(m_config.stateIdleIntervalMs - elapsed));
            return;
        }
    } else if (started && elapsed < m_config.stateMinIntervalMs) {
        if (!m_stateTimer.isActive()) m_stateTimer.start(int(m_config.stateMinIntervalMs - elapsed));
        return;
    }
    m_outbox.coalesce({QStringLiteral("state"), {{"time", utcNow()}, {"state", m_state}}}, m_send != nullptr);
    m_stateSent = m_state;
    m_sinceState.restart();
    m_stateTimer.stop();
    if (m_config.stateIdleIntervalMs > 0) m_stateTimer.start(m_config.stateIdleIntervalMs);
    saveSoon();
    sendNext();
}

void Agent::log(const QString &kind, const QJsonObject &data, const QDateTime &time)
{
    QJsonObject d = data;
    if (!d.contains("session") && !m_session.isEmpty()) d.insert("session", m_session);
    const QJsonObject line{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                           {"time", (time.isValid() ? time.toUTC() : QDateTime::currentDateTimeUtc()).toString(Qt::ISODateWithMs)},
                           {"kind", kind}, {"command_id", QString()}, {"data", d}};
    m_pendingLines << line;
    m_pendingBytes += compact(line).size() + 1;
    if (m_pendingLines.size() >= m_config.logBatchLines || m_pendingBytes >= m_config.logBatchBytes) flushLines();
}

void Agent::flushLines()
{
    if (m_pendingLines.isEmpty()) return;
    QJsonArray batch;
    qint64 bytes = 0;
    for (const QJsonObject &line : std::as_const(m_pendingLines)) {
        const qint64 n = compact(line).size() + 1;
        if (!batch.isEmpty() && (batch.size() >= m_config.logBatchLines || bytes + n > m_config.logBatchBytes)) {
            m_outbox.push({QStringLiteral("log"), {{"events", batch}}});
            batch = QJsonArray();
            bytes = 0;
        }
        batch.append(line);
        bytes += n;
    }
    if (!batch.isEmpty()) m_outbox.push({QStringLiteral("log"), {{"events", batch}}});
    m_pendingLines.clear();
    m_pendingBytes = 0;
    const qint64 dropped = m_outbox.limitLogLines(m_config.maxQueuedLines, m_send != nullptr);
    if (dropped > 0) diag(QStringLiteral("warning"), QStringLiteral("nucleo_lines_dropped"), {{"lines", dropped}});
    saveSoon();
    sendNext();
}

void Agent::setLocalControl(bool taken, const QString &by)
{
    m_localControl = taken;
    m_localBy = by;
    m_outbox.coalesce({QStringLiteral("lease"), {{"local", taken}, {"by", by}, {"time", utcNow()}}}, m_send != nullptr);
    saveSoon();
    sendNext();
}

void Agent::sendNext()
{
    if (!m_enabled || !m_helloDone || m_send || m_outbox.isEmpty() || m_sendRetry.isActive()) return;
    const Outbox::Item &item = m_outbox.front();
    m_send = post(item.endpoint, item.body, m_config.requestTimeoutMs, [this](int status, const QJsonObject &body, QNetworkReply *reply) {
        onSent(status, body, reply);
    });
}

void Agent::onSent(int status, const QJsonObject &body, QNetworkReply *reply)
{
    if (reply != m_send) return;
    m_send = nullptr;
    if (m_outbox.isEmpty()) return;
    const QString endpoint = m_outbox.front().endpoint;
    const QString why = body.value("error").toObject().value("message").toString(reply->errorString());
    auto drop = [&](const QString &kind) {
        diag(QStringLiteral("error"), kind, {{"endpoint", endpoint}, {"status", status}, {"error", why}, {"dropped", true}});
        m_outbox.popFront();
        saveSoon();
        sendNext();
    };
    if (status >= 200 && status < 300) {
        const QJsonArray rejected = body.value("rejected").toArray();
        if (!rejected.isEmpty())
            diag(QStringLiteral("warning"), QStringLiteral("nucleo_rejected"), {{"endpoint", endpoint}, {"rejected", rejected}});
        m_outbox.popFront();
        saveSoon();
        sendNext();
        return;
    }
    if (status == 401) {
        setLink(Link::Refused, QStringLiteral("refused: %1").arg(why));
        retryAfter(m_sendRetry, adoptClock(body) ? kRetryMs : kClockRetryMs);
    } else if (status == 408 || status == 429 || status == 503) {
        retryAfter(m_sendRetry, retryAfterMs(reply, kBusyRetryMs));
    } else if (status == 404 && endpoint == QLatin1String("reply")) {
        drop(QStringLiteral("nucleo_unknown_command"));
    } else if (status == 403 || status == 404) {
        setLink(Link::Refused, QStringLiteral("refused: %1").arg(why));
        retryAfter(m_sendRetry, kRefusedRetryMs);
    } else if (status >= 400 && status < 500) {
        drop(QStringLiteral("nucleo_error")); // one bad item must not block the queue
    } else {
        setLink(Link::Retrying, QStringLiteral("unreachable: %1").arg(why));
        retryAfter(m_sendRetry, kRetryMs);
    }
}

void Agent::saveSoon()
{
    if (!m_saveTimer.isActive()) m_saveTimer.start(kSaveDelayMs);
}

void Agent::persist()
{
    m_saveTimer.stop();
    QString e;
    if (!m_outbox.save(&e)) diag(QStringLiteral("error"), QStringLiteral("nucleo_outbox_not_saved"), {{"error", e}});
}

void Agent::shutdown(int maxMs)
{
    m_closing = true;
    flushLines();
    persist();
    QElapsedTimer clock;
    clock.start();
    if (m_enabled && m_helloDone) {
        // No new commands while closing: the held poll is abandoned first (a command delivered in it
        // is delivered again by Nucleo after the acknowledgement timeout).
        if (QNetworkReply *x = m_poll) { m_poll = nullptr; x->abort(); }
        m_pollRetry.stop();
        QEventLoop loop;
        QTimer tick;
        tick.setInterval(20);
        connect(&tick, &QTimer::timeout, &loop, [&] {
            if ((m_outbox.isEmpty() && !m_send) || clock.elapsed() > maxMs * 6 / 10 || !m_enabled) loop.quit();
        });
        tick.start();
        sendNext();
        loop.exec();
        m_helloDone = false;
        const int left = std::max(300, maxMs - int(clock.elapsed()));
        QPointer<QNetworkReply> bye = post(QStringLiteral("goodbye"), {{"session", m_session}}, left,
                                           [this](int status, const QJsonObject &, QNetworkReply *) {
            diag(QStringLiteral("info"), QStringLiteral("nucleo_goodbye"), {{"status", status}, {"unsent", m_outbox.size()}});
        });
        QEventLoop wait;
        connect(bye, &QNetworkReply::finished, &wait, &QEventLoop::quit);
        QTimer::singleShot(left, &wait, &QEventLoop::quit);
        if (bye && !bye->isFinished()) wait.exec();
    }
    setEnabled(false);
    persist();
}

}
