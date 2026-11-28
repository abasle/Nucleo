#pragma once
#include "nucleo/agent/AgentConfig.h"
#include "nucleo/agent/Outbox.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>

class QNetworkReply;

namespace nucleo::agent {

// A command delivered by Nucleo (docs/instrument-agent.md §4).
struct Command {
    QString id;
    QString command;
    QJsonObject args;
    QString deadline;
    int attempt = 0;
    QString by;         // Unix user of the controller
    QString onBehalfOf; // signed-in user of the web GUI, or the AI
    QString leaseId;    // remote control lease the command was sent under (empty for read commands)
};

// The instrument side of the Nucleo instrument channel (docs/instrument-agent.md): hello, long poll,
// ack and reply, live events, state, log lines, local control (lease) and goodbye; HMAC signatures with
// the clock offset taken from Nucleo's 401 answers; an ordered outbox and the handled command ids kept
// on disk. Runs in the thread that owns it (normally the server's main thread); never blocks except in
// shutdown(), for at most the time given.
class Agent : public QObject {
    Q_OBJECT
public:
    enum class Link { Off, Connecting, Online, Retrying, Refused };
    Q_ENUM(Link)

    explicit Agent(AgentConfig config, QObject *parent = nullptr);
    ~Agent() override;

    // Reads the key, the outbox and the handled ids. Call once before setEnabled(true).
    bool open(QString *error);
    const AgentConfig &config() const { return m_config; }

    // The command list published in hello ([{name, description, args, control}]); sent again when it changes.
    void setCommands(const QJsonArray &commands);
    // Called for every new, unexpired command that is allowed now (not a control command while the
    // local operator has control). The handler validates and runs it, then calls reply() exactly once.
    using Handler = std::function<void(const Command &)>;
    void setCommandHandler(Handler handler) { m_handler = std::move(handler); }

    // The link: off at start (the program decides when to switch it on). Queued items stay queued while off.
    void setEnabled(bool on);
    bool isEnabled() const { return m_enabled; }
    Link link() const { return m_link; }

    void reply(const QString &commandId, bool ok, const QJsonObject &result, const QString &error = {});
    // A live event (the stream a GUI follows), e.g. a command's progress.
    void sendEvent(const QString &kind, const QJsonObject &data, const QString &commandId = {});
    // The full state snapshot. Sent when it differs from the last one sent, at most once per
    // stateMinIntervalMs, and again after stateIdleIntervalMs.
    void setState(const QJsonObject &snapshot);
    // The program's run (session) id, added to every log line as data.session.
    void setSession(const QString &session) { m_session = session; }
    QString session() const { return m_session; }
    // A log line: {kind, data, time (UTC; now when invalid)}. Batched and stored by Nucleo per session.
    void log(const QString &kind, const QJsonObject &data, const QDateTime &time = {});
    // Local operator control (docs/instruments.md §4.1): while taken, Nucleo revokes and refuses remote
    // control leases, and the agent itself refuses remote control commands.
    void setLocalControl(bool taken, const QString &by);
    bool localControl() const { return m_localControl; }
    // The current remote lease as last reported by Nucleo ({} when none).
    QJsonObject remoteLease() const { return m_lease; }

    // Persists everything, then (link on) sends what it can, stops polling and says goodbye, within maxMs.
    void shutdown(int maxMs = 3500);

    qint64 clockOffsetS() const { return m_offsetS; }
    int queued() const { return m_outbox.size(); }
    qint64 queuedLines() const { return m_outbox.queuedLogLines() + m_pendingLines.size(); }

signals:
    void linkChanged(nucleo::agent::Agent::Link link, const QString &text);
    void leaseChanged(const QJsonObject &lease);
    // The agent's own diagnostics (level: debug, info, warning, error). Not forwarded to Nucleo.
    void message(const QString &level, const QString &kind, const QJsonObject &data);

private:
    using Done = std::function<void(int status, const QJsonObject &body, QNetworkReply *reply)>;
    QNetworkReply *post(const QString &endpoint, const QJsonObject &body, int timeoutMs, Done done);
    void setLink(Link link, const QString &text);
    void sayHello();
    void poll();
    void handlePoll(const QJsonObject &answer);
    void sendNext();
    void onSent(int status, const QJsonObject &body, QNetworkReply *reply);
    void flushLines();
    void saveSoon();
    void persist();
    void retryAfter(QTimer &timer, int ms);
    bool adoptClock(const QJsonObject &body); // from a 401: true when the offset changed by more than 2 s
    int retryAfterMs(QNetworkReply *reply, int fallbackMs) const;
    bool isControl(const QString &command) const;
    void queueState();
    void diag(const QString &level, const QString &kind, const QJsonObject &data = {}) { emit message(level, kind, data); }

    AgentConfig m_config;
    QByteArray m_key;
    QNetworkAccessManager m_nam;
    Outbox m_outbox;
    HandledIds m_handled;
    Handler m_handler;
    QJsonArray m_commands;
    bool m_enabled = false;
    bool m_helloDone = false;
    bool m_closing = false;
    bool m_pollClosedOnce = false;
    Link m_link = Link::Off;
    QString m_session;
    qint64 m_offsetS = 0;
    qint64 m_testSkewS = 0; // NUCLEO_AGENT_CLOCK_SKEW_S: a wrong clock, for tests of the 401 correction
    bool m_localControl = false;
    QString m_localBy;
    QJsonObject m_lease;

    QPointer<QNetworkReply> m_hello, m_poll, m_send;
    QTimer m_helloRetry, m_pollRetry, m_sendRetry, m_flushTimer, m_saveTimer, m_stateTimer;
    QList<QJsonObject> m_pendingLines;
    qint64 m_pendingBytes = 0;
    QJsonObject m_state, m_stateSent;
    QElapsedTimer m_sinceState;
};

}
