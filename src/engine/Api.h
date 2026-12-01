#pragma once
#include "AiHub.h"
#include "Engine.h"
#include "Instruments.h"

#include <QHttpServer>
#include <QHttpServerRequest>
#include <QHttpServerResponder>
#include <QHash>
#include <QObject>
#include <QPair>
#include <QHostAddress>
#include <QTcpServer>
#include <QUrlQuery>
#include <functional>

namespace nucleo {

// A service client of /etc/nucleo/clients.json (docs/api.md §2): MFF's backend, for example.
struct ServiceClient {
    QString name;
    QStringList users; // the Unix accounts its jobs may run as: the one named by X-Nucleo-On-Behalf-Of (the user's
                       // decision of 30/11/2026: the account whose name is the MFF user's); any other name is refused
    QString project = QStringLiteral("MFF"); // that user's project its submitted jobs go into, per app
    QHash<QString, QStringList> apps;        // app -> tasks it may submit ("*": every task)
    QHash<QString, QStringList> quick;       // app -> quick requests it may call (named; none by default)
    QList<QPair<QHostAddress, int>> networks; // where its requests may come from (empty: [http] allowed_networks)
    // "training" (docs/training-store.md §4.3): read every record, write these cases, review.
    bool trainingRead = false;
    bool trainingReview = false;
    QStringList trainingWrite;
    bool training() const { return trainingRead || trainingReview || !trainingWrite.isEmpty(); }
};

// Who is asking (design §11.1).
struct Caller {
    QString user;
    QString client; // desktop | web | cli
    QString host;
    QString via;    // munge | token:<name>
    QString onBehalfOf;                     // X-Nucleo-On-Behalf-Of (service clients)
    QString actor;                          // X-Nucleo-Actor (service clients): the person who acts; recorded only
    const ServiceClient *service = nullptr; // set for a service token
};

// The web API, /api/v1 (design §11.2), on Qt HTTP Server. One dispatcher routes every path.
class Api : public QObject {
    Q_OBJECT
public:
    Api(Engine *engine, InstrumentHub *instruments, AiHub *ai, QObject *parent = nullptr);
    // Listens on the configured address and port (0: any free port). Returns the port, or 0.
    quint16 listen(QString *error);

private:
    void dispatch(const QHttpServerRequest &req, QHttpServerResponder &responder);
    bool allowedAddress(const QHostAddress &a) const;
    // trainingRoute: /training, where a service client names the person (X-Nucleo-Actor) and acts for no account.
    bool identify(const QHttpServerRequest &req, Caller *caller, QString *error, bool trainingRoute);
    // Agent request signature (docs/instruments.md §6).
    bool verifyAgent(const QHttpServerRequest &req, Instrument *inst, QString *error);
    void loadClients();
    // /api/v1/training/... (docs/training-store.md §4), after identify.
    void training(const QStringList &r, const QHttpServerRequest &req, const QUrlQuery &query, const Caller &caller,
                  const std::function<void(int, const QJsonObject &)> &reply, const std::function<void(const QByteArray &, const QString &)> &replyBytes);
    // /api/v1/instruments/<name>/agent/training/<op> (§6), after the signature.
    void agentTraining(Instrument *inst, const QString &op, const QJsonObject &body, const std::function<void(int, const QJsonObject &)> &reply);
    bool isReviewer(const Caller &caller) const;
    // POST/GET /apps/<app>/submit (docs/api.md §3).
    void submit(const QString &app, const QString &user, const Caller &caller, const QJsonObject &body, const QUrlQuery &query,
                bool post, const std::function<void(int, const QJsonObject &)> &reply);

    Engine *m_engine;
    InstrumentHub *m_instruments;
    AiHub *m_ai;
    QHttpServer m_server;
    QTcpServer *m_tcp = nullptr;
    QList<QPair<QHostAddress, int>> m_networks;
    QHash<QString, ServiceClient> m_clients; // token -> client
};

}
