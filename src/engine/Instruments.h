#pragma once
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

#include "Video.h"

namespace nucleo {

class AiLive;
class SimulatedTem;
class InstrumentLog;
class InstrumentDb;
struct Config;

// Instrument channel (docs/instruments.md): controllers send commands; an agent (an instrument's
// control program, e.g. TemControl or Scouteum, or the built-in simulator) takes them; replies, events, state and command changes form one ordered
// stream per instrument. Everything is logged and kept on disk.
// One registration file <dir>/<name>.json; the agent's key is <dir>/<name>.key (docs/instruments.md §1).
struct InstrumentConfig {
    QString name;
    QString title;
    QString simulator; // built-in simulator ("tem"); empty: a real agent with a key
    QList<QPair<QHostAddress, int>> agentNetworks;
    QString keyFile;
    QByteArray key; // HMAC key (base64-decoded content of <name>.key)
    QStringList controllers;
    QStringList trainingCases; // the AI training-data cases its agent may write (docs/training-store.md §6)
    QString aiSource; // "ai_source": the source app its agent sends training examples as (docs/ai-examples.md §3)
    int defaultTimeoutS = 60;
    int ackTimeoutS = 10;
    int leaseTtlS = 120; // remote control lease length when the request sends no ttl_s (docs/instruments.md §4.1)
    QString aiUser;      // "ai_user": the account AI live sessions are asked for (§11); empty: no AI sessions
    int videoMaxFps = 10; // "video": {"max_fps", "ai_fps"} (§10)
    int videoAiFps = 5;
    bool simulated() const { return !simulator.isEmpty(); }
};

struct InstrumentCommand {
    QString id;
    QString requestId;
    QString command;
    QJsonObject args;
    QString status; // queued delivered acknowledged succeeded failed timed_out cancelled
    QString created;
    QString deadline;
    qint64 deadlineMs = 0;
    qint64 deliveredMs = 0;
    int attempt = 0;
    QString by;
    QString onBehalfOf;
    QJsonObject reply;
    QString delivered;    // last delivery to the agent
    QString acknowledged;
    QString finished;
    QString session;      // the agent's run in progress when the command was accepted
    QString leaseId;      // the remote control lease it was accepted under (control commands; set by Nucleo)
    bool isOpen() const { return status == QLatin1String("queued") || status == QLatin1String("delivered") || status == QLatin1String("acknowledged"); }
    QJsonObject toJson() const;
    static InstrumentCommand fromJson(const QJsonObject &o);
};

// Remote control lease (docs/instruments.md §4.1): one holder at a time, for a limited time; the
// local operator can take control back at any moment, which revokes it.
struct InstrumentLease {
    QString id;
    QString by;         // MUNGE user of the controller
    QString onBehalfOf; // web user or AI
    QString granted;
    QString expires;
    qint64 expiresMs = 0;
    QJsonObject toJson() const;
    static InstrumentLease fromJson(const QJsonObject &o);
};

// Result of an instrument operation: http status; error code empty on success.
struct InstrumentResult {
    int http = 200;
    QString code;
    QString message;
    QJsonObject body; // the answer; on failure, the error details
    bool ok() const { return code.isEmpty(); }
};

class Instrument : public QObject {
    Q_OBJECT
public:
    using JsonDone = std::function<void(const QJsonObject &)>;
    Instrument(InstrumentConfig config, const QString &dataDir, const QString &bootId, QObject *parent);
    ~Instrument() override;
    bool load(QString *error);
    const InstrumentConfig &config() const { return m_config; }

    // Controllers
    QJsonObject status() const;
    QJsonObject stateJson() const;
    InstrumentResult submit(const QJsonObject &body, const QString &by, const QString &address);
    InstrumentResult cancel(const QString &id, const QString &by, const QString &address);
    InstrumentResult command(const QString &id) const;
    QJsonObject openCommands() const;
    void readStream(qint64 after, int waitS, int limit, JsonDone done);
    qint64 lastSeq() const { return m_nextSeq - 1; }

    // Agent (HTTP agent or the simulator)
    void hello(const QJsonObject &body, const QString &address);
    void poll(const QString &agentId, int waitS, const QString &address, JsonDone done);
    InstrumentResult ack(const QStringList &ids, const QString &address);
    InstrumentResult reply(const QJsonObject &body, const QString &address);
    InstrumentResult events(const QJsonArray &events, const QString &address);
    InstrumentResult postState(const QJsonObject &body, const QString &address);
    // The agent is closing: shown offline at once (docs/instruments.md §6).
    InstrumentResult goodbye(const QJsonObject &body, const QString &address);
    // Log lines and run sessions (docs/instruments.md §6.1): stored per session, not in the live stream.
    InstrumentResult log(const QJsonArray &events, const QString &address);

    // Controllers: stored log and sessions
    QJsonObject logSessions(int limit, const QString &before) const;
    InstrumentResult logSession(const QString &session) const;
    InstrumentResult logSessionFile(const QString &session) const;
    QJsonObject logEntries(const QString &session, const QString &kind, qint64 after, int limit) const;

    // Remote control lease (docs/instruments.md §4.1)
    QJsonObject leaseJson() const; // {remote: <lease> | null, local: {taken, by, since}}
    InstrumentResult requestLease(const QJsonObject &body, const QString &by, const QString &address);
    // Renew and release name the holder (MUNGE user + on_behalf_of), not a lease id (0.22.0).
    InstrumentResult renewLease(const QJsonObject &body, const QString &by, const QString &address);
    InstrumentResult releaseLease(const QJsonObject &body, const QString &by, bool admin, const QString &address);
    // The agent reports whether the local operator has control: {"local": bool, "by": "<local user>"}.
    InstrumentResult agentLease(const QJsonObject &body, const QString &address);

    // Simulator only: {"online": bool} and/or {"local": bool, "by": "..."} (test switches).
    InstrumentResult simulator(const QJsonObject &body, const QString &by);
    InstrumentResult setSimulatorOnline(bool online, const QString &by);

    // Live video (docs/instruments.md §10): a frame from the agent, from its WebSocket or POST /agent/video/frame.
    // The answer: {credit: {add, frame}, profile}.
    InstrumentResult addFrame(const QByteArray &payload, const QString &address);
    VideoChannel *video() const { return m_video.get(); }
    QJsonObject videoStatus() const;

    // The agent's WebSocket (§9): while attached, commands, lease changes, video profiles and AI results are pushed
    // through it; a second socket replaces the first (closed with 4005).
    struct SocketLink {
        QObject *owner = nullptr;
        std::function<void(const QJsonObject &)> push;
        std::function<void(int code, const QString &reason)> close;
    };
    void attachSocket(const SocketLink &link, const QString &address);
    void detachSocket(QObject *owner);

    // AI live sessions in mff-ai (§11).
    void setAiLive(AiLive *ai) { m_ai = ai; }
    void aiOpen(const QJsonObject &body, const QString &address, std::function<void(const InstrumentResult &)> done);
    InstrumentResult aiTurn(const QJsonObject &body, const QString &address);
    InstrumentResult aiClose(const QJsonObject &body, const QString &address);
    // One picture to mff-ai's /locate (§11.7): the agent's body as it is, with requestedBy and instrument set by Nucleo.
    void aiLocate(const QJsonObject &body, const QString &address, std::function<void(const InstrumentResult &)> done);

    void tick();
    // Answers every waiting long-poll now (before the HTTP server goes away).
    void releaseWaiters();
    InstrumentLog *records() const { return m_log.get(); }
    bool checkNonce(const QString &nonce); // false when seen in the last 10 minutes

private:
    qint64 append(const QString &type, const QJsonObject &data, const QString &commandId = {}, const QString &source = {});
    void logMessage(const QString &direction, const QString &who, const QString &address, const QString &kind,
                    const QString &commandId, const QJsonObject &payload);
    void saveCommands();
    void pruneOld();
    void saveMeta();
    void setStatus(InstrumentCommand &c, const QString &status, const QJsonObject &extra = {});
    void record(const InstrumentCommand &c); // the command's three records (InstrumentLog)
    bool isControlCommand(const QString &name) const;
    void endLease(const QString &state, const QString &reason);
    void setLocal(bool taken, const QString &by, const QString &reason);
    void saveLease();
    bool isHolder(const QString &by, const QString &onBehalf) const { return m_lease && m_lease->by == by && m_lease->onBehalfOf == onBehalf; }
    QString holderName() const { return m_lease ? (m_lease->onBehalfOf.isEmpty() ? m_lease->by : m_lease->onBehalfOf) : QString(); }
    // The ttl_s of a lease request or renewal (30-3600), or the registration's lease_ttl_s; -1 when invalid.
    int leaseTtl(const QJsonObject &body) const { const int t = body.contains("ttl_s") ? body.value("ttl_s").toInt(-1) : m_config.leaseTtlS; return t >= 30 && t <= 3600 ? t : -1; }
    void announceLease(); // stream entry, and the held poll answered so that the agent learns it at once
    // The poll answer; AI results waiting for an HTTP agent go with it (and are then removed).
    QJsonObject pollAnswer(const QJsonArray &commands);
    void answerWaitingPoll(); // a held poll answered now (lease change, AI result)
    bool online() const;
    void updateOnline();
    void deliverToWaiting();
    void wakeReaders();
    QJsonObject streamAnswer(qint64 after, int limit) const;
    QString dir() const { return m_dir; }

    InstrumentConfig m_config;
    QString m_dir;
    QString m_bootId;
    QString m_epoch;
    qint64 m_nextSeq = 1;
    int m_nextCommand = 1;
    QList<QJsonObject> m_ring;
    QList<qint64> m_ringSizes; // bytes of each entry (compact JSON)
    qint64 m_ringBytes = 0;
    void pushRing(const QJsonObject &entry, qint64 bytes);
    QJsonObject m_state;
    QString m_stateTime;
    qint64 m_stateSeq = 0;
    QHash<QString, InstrumentCommand> m_commands;
    QStringList m_order; // command ids in acceptance order
    QHash<QString, QString> m_requestIds; // by + '\n' + request_id -> command id
    QHash<QString, qint64> m_eventIds;    // agent event id -> ms seen
    QHash<QString, qint64> m_nonces;      // HMAC nonce -> ms seen
    QString m_agentId, m_agentVersion, m_agentAddress, m_onlineSince, m_lastSeen;
    QJsonArray m_agentCommands;
    qint64 m_lastSeenMs = 0;
    bool m_wasOnline = false;

    struct Waiter { qint64 after = 0; int limit = 500; JsonDone done; QTimer *timer = nullptr; };
    QList<std::shared_ptr<Waiter>> m_readers;
    struct AgentWait { QString agentId; QString address; JsonDone done; QTimer *timer = nullptr; };
    QList<std::shared_ptr<AgentWait>> m_agentWaits;

    std::optional<InstrumentLease> m_lease;
    bool m_localControl = false;
    QString m_localBy, m_localSince;

    std::unique_ptr<InstrumentLog> m_log;
    std::unique_ptr<VideoChannel> m_video;
    SocketLink m_socket;
    QString m_socketAddress;

    // AI live sessions (§11)
    struct AiSession {
        QString id, mffId, skill, mode, operatorName, opened, dir;
        QJsonObject image, limits;
        int deadlineS = 5;
        QString thinking;
        int lastTurn = 0;
        bool busy = false;
        QJsonObject lastResult; // the last ai_result message (sent again for a repeated turn)
    };
    QHash<QString, AiSession> m_aiSessions;
    QList<QJsonObject> m_aiPending; // AI messages for an HTTP agent's next poll
    qint64 m_offlineSinceMs = 0;
    AiLive *m_ai = nullptr;
    void deliverAi(const QJsonObject &msg);
    void sendTurn(const QString &session, int turn, const QJsonObject &body, const QList<FramePtr> &frames, qint64 startMs);
    void turnFailed(const QString &session, int turn, const QString &code, const QString &message, const QJsonArray &frames, qint64 startMs);
    void endAiSession(const QString &session, const QString &reason, bool tellAgent);
    void writeSession(const AiSession &s, const QJsonObject &extra = {});

    std::unique_ptr<SimulatedTem> m_sim;
    friend class SimulatedTem;
};

class InstrumentHub : public QObject {
    Q_OBJECT
public:
    explicit InstrumentHub(QObject *parent = nullptr);
    ~InstrumentHub() override;
    // [instruments] dir: <name>.json and <name>.key per instrument (docs/instruments.md §1); empty: no
    // instruments. Data: <root>/.nucleo/instruments/<name>. MariaDB: <prefix>instruments (§7.1).
    // `config` must outlive the hub.
    bool load(const Config &config, QString *error);
    // mff-ai's live sessions (§11); off when [ai] has no endpoint or token file.
    AiLive *aiLive() const { return m_aiLive.get(); }
    // Check-and-repair of the instruments' records (live, from the service).
    QJsonObject check(bool repair);
    // The same from `nucleo check`, without a running service.
    static QJsonObject checkOffline(const Config &config, bool repair);
    Instrument *get(const QString &name) const { return m_instruments.value(name); }
    QStringList names() const;
    QString bootId() const { return m_bootId; }
    // Call before the web API is destroyed: answers every waiting long-poll.
    void shutdown();

private:
    void syncMaria(); // opens MariaDB if needed and brings every instrument's rows up to date

    const Config *m_config = nullptr;
    QHash<QString, Instrument *> m_instruments;
    QString m_bootId;
    QTimer m_tick;
    std::unique_ptr<InstrumentDb> m_db;
    std::unique_ptr<AiLive> m_aiLive;
    QString m_dbError;
    qint64 m_nextMariaTry = 0;
};

}
