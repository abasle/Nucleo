#pragma once
#include "Config.h"
#include "Result.h"

#include <QHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <functional>

namespace nucleo {

// Who sends a training example (docs/ai-examples.md §3).
struct ExampleSender {
    QString source;   // the bank's source app it sends as (registration or instrument "ai_source"); set by Nucleo
    QString version;  // source.version when the example gives none (an app's registered version)
    QString owner;    // who may read the example's state: user:<u> | client:<c> | agent:<instrument>
};

// Training examples relayed to mff-ai's training-data bank (docs/ai-examples.md). mff-ai's intake is the only writer
// of the bank: it anonymises, checks, re-encodes the images and stores them. Nucleo sets the source, queues each
// example under <root>/.nucleo/ai-examples (so none is lost while mff-ai is away) and sends it to
// <[ai] endpoint>/training/examples with the "nucleo" service token: files inline up to 8 MiB, larger ones through
// /training/uploads in chunks. Once mff-ai has answered, Nucleo keeps only the example's state and mff-ai's answer.
// Single-threaded: the service's event loop.
class AiExamples : public QObject {
    Q_OBJECT
public:
    using Done = std::function<void(const Result &, const QJsonObject &)>;

    explicit AiExamples(const Config &config, QObject *parent = nullptr);
    // Off (not an error) without [ai] endpoint or token_file; an endpoint host outside [ai] allowed_hosts is an error.
    bool start(QString *error);
    bool enabled() const { return m_reason.isEmpty(); }
    QString reason() const { return m_reason; }
    qint64 maxFileBytes() const { return qint64(m_config.aiExampleMaxMb) * 1024 * 1024; }

    // A file sent ahead of its example (agents and the API): *answer {file: <sha256>, type, bytes}. Kept 24 h.
    Result stage(const QByteArray &bytes, QJsonObject *answer);
    // An example in mff-ai's format with its files as {"file": <sha256>} of staged files. wait: the first attempt is
    // made at once and done() gets its outcome (at most 60 s later); otherwise done() gets "queued".
    // done: 201 {id, state: sent|refused|queued, bank?, reason?, ...} or 200 {..., repeat: true}; or an error.
    void submit(const QJsonObject &body, const ExampleSender &sender, bool wait, Done done);
    // The same with the files given (quick requests and jobs); marked may be empty.
    void submitFiles(QJsonObject body, const QByteArray &raw, const QByteArray &marked, const ExampleSender &sender, bool wait, Done done);
    // {id, state: queued|sent|refused, source, area, task, queued, sent?|refused?, tries, bank?, reason?}; 404 for another owner.
    Result get(const QString &id, const QString &owner, bool admin, QJsonObject *answer) const;
    QJsonObject status() const;
    // {queued, max}: how full the queue is, so a sender of many examples can pace itself.
    QJsonObject queue() const { return {{"queued", int(m_pending.size())}, {"max", m_config.aiExampleQueueMax}}; }

private:
    struct Pending {
        QString id;
        qint64 queuedMs = 0;
        qint64 nextTryMs = 0;
        int tries = 0;
    };
    using Reply = std::function<void(int http, const QJsonObject &answer, const QString &networkError)>;
    bool repeat(const QJsonObject &body, const ExampleSender &sender, const Done &done) const;
    void tick();
    void attempt(const QString &id);
    void post(const QString &path, const QJsonObject &body, Reply reply);
    // A file through /uploads and its chunks: done(upload id, or the failing answer).
    void upload(const QString &path, const QString &type, std::function<void(const QString &upload, int http, const QJsonObject &, const QString &)> done);
    void finished(const QString &id, int http, const QJsonObject &answer, const QString &networkError);
    void close(const QString &id, const QString &state, const QJsonObject &extra);
    void notify(const QString &id);
    void prune();
    QString token() const;
    QString queueDir(const QString &id) const { return m_dir + QStringLiteral("/queue/") + id; }

    const Config &m_config;
    QString m_dir;
    QString m_reason;
    QNetworkAccessManager m_net;
    QTimer m_timer;
    QTimer m_pruneTimer;
    QList<Pending> m_pending;                // queued, oldest first
    QHash<QString, QString> m_clientIds;     // "<owner>#<client_id>" -> id
    QHash<QString, QList<Done>> m_waiters;   // id -> senders waiting for the first attempt
    QSet<QString> m_inFlight;
    qint64 m_pausedUntilMs = 0;              // 401 or no token: the relay waits
    QString m_lastError;
    qint64 m_lastStartMs = 0;                // the last attempt's start: at most one per 200 ms
    bool m_gapTimer = false;                 // a tick is due at the end of that gap
    qint64 m_sent = 0, m_refused = 0;        // since the start
};

}
