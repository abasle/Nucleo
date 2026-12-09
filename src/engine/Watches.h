#pragma once
#include "Config.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QTimer>
#include <memory>

namespace nucleo {

class Engine;

// Watches (docs/watches.md): [watch.<name>] in nucleo.conf. Every every_s seconds the service runs the app's quick
// request as the watch's user with {"cursor"} (answer {"ok", "result": {"cursor", "items"}}); each new item (by its key) is queued, then posted once to the MFF
// route with the Bearer token. A post that is refused (other than 400/422) or not answered is retried with a backoff
// (30 s doubling to 30 min) for retry_hours, then abandoned. State: <root>/.nucleo/watches/<name>/state.json, written
// before every post; every event goes to signals.jsonl in the same folder and to the service log.
class Watches : public QObject {
    Q_OBJECT
public:
    explicit Watches(Engine *engine, QObject *parent = nullptr);
    bool start(QString *error);
    QJsonObject status() const;

    // One watch's state (exposed for the tests through status()).
    struct Outgoing {
        QString key;
        QJsonObject item;
        QDateTime queuedAt;
        QDateTime nextTry;
        int attempts = 0;
    };
    struct State {
        WatchConfig config;
        QString dir;
        QJsonValue cursor = QJsonValue::Null;
        QHash<QString, QDateTime> seen; // key -> queued (kept 90 days)
        QList<Outgoing> outbox;
        bool polling = false;
        bool posting = false;
        QString lastPollError;
        QDateTime lastPoll;
        QDateTime lastPollOk;
        std::unique_ptr<QTimer> pollTimer;
    };

private:
    void poll(State &w);
    void pump(State &w);
    void onPolled(State &w, bool ok, const QString &error, const QJsonObject &envelope);
    bool load(State &w, QString *error);
    bool save(State &w);
    void log(State &w, const QJsonObject &event);
    QString token(const State &w, QString *error) const;

    Engine *m_engine;
    QHash<QString, std::shared_ptr<State>> m_watches;
    QNetworkAccessManager m_net;
    QTimer m_pumpTimer;
};

}
