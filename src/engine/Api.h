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
class Watches;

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
    // "ai_sources" (docs/ai-examples.md §4.2): the source apps it may send training examples for.
    QStringList aiSources;
    // "screens" and "screen_users" (docs/ui-screens.md §5.6, §5.7): app -> the screens it may use, with
    // X-Nucleo-Screen; the on-behalf-of user must then be in this Unix group (MFF decides who has the page).
    QHash<QString, QStringList> screens;
    QString screenGroup;
    bool trustRoles = false; // "roles": true: its X-Nucleo-Roles are passed to the apps (docs/api.md §1.2)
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
    QString screenApp, screen;              // X-Nucleo-Screen <app>/<screen> (service clients): the screen asking
    QString screenRefused;                  // why that screen is refused to this client or user (answered 403 in dispatch)
    QStringList roles;                      // X-Nucleo-Roles from a client trusted for roles
    bool rolesGiven = false;
};

// The web API, /api/v1 (design §11.2), on Qt HTTP Server. One dispatcher routes every path.
class Api : public QObject {
    Q_OBJECT
public:
    Api(Engine *engine, InstrumentHub *instruments, AiHub *ai, QObject *parent = nullptr);
    // Listens on the configured address and port (0: any free port). Returns the port, or 0.
    quint16 listen(QString *error);
    // The watches (docs/watches.md), for GET /watches (admins).
    void setWatches(Watches *watches) { m_watches = watches; }

private:
    void dispatch(const QHttpServerRequest &req, QHttpServerResponder &responder);
    bool allowedAddress(const QHostAddress &a) const;
    // trainingRoute: /training, where a service client names the person (X-Nucleo-Actor) and acts for no account.
    bool identify(const QHttpServerRequest &req, Caller *caller, QString *error, bool trainingRoute);
    // Agent request signature (docs/instruments.md §6).
    bool verifyAgent(const QHttpServerRequest &req, Instrument *inst, QString *error);
    // An agent's request, from its HTTP route or its WebSocket (§9): hello, ack, reply, events, state, log, lease,
    // goodbye, ai_open, ai_turn, ai_close. done(status, body).
    void agentCall(Instrument *inst, const QString &type, const QJsonObject &body, const QString &address,
                   std::function<void(int, const QJsonObject &)> done);
    void acceptSockets();
    void loadClients();
    // A quick request's arguments with the facts Nucleo hands to the app ("_nucleo": roles), any sent by the caller removed.
    static QJsonObject withFacts(QJsonObject args, const Caller &caller);
    // /api/v1/training/... (docs/training-store.md §4), after identify.
    void training(const QStringList &r, const QHttpServerRequest &req, const QUrlQuery &query, const Caller &caller,
                  const std::function<void(int, const QJsonObject &)> &reply, const std::function<void(const QByteArray &, const QString &)> &replyBytes);
    // /api/v1/instruments/<name>/agent/training/<op> (§6), after the signature.
    void agentTraining(Instrument *inst, const QString &op, const QJsonObject &body, const std::function<void(int, const QJsonObject &)> &reply);
    bool isReviewer(const Caller &caller) const;
    // /api/v1/ai/examples/... (docs/ai-examples.md §4.2), after identify.
    void examples(const QStringList &r, const QHttpServerRequest &req, const Caller &caller,
                  const std::function<void(int, const QJsonObject &)> &reply);
    // /api/v1/instruments/<name>/agent/examples/<op> (§4.1), after the signature.
    void agentExamples(Instrument *inst, const QString &op, const QHttpServerRequest &req,
                       const std::function<void(int, const QJsonObject &)> &reply);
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
    // "<address>:<port>" of an upgrade to an agent socket -> its instrument, or why it is refused (code 4007-4009, reason).
    // Every upgrade to the path is accepted and a refused one is closed at once, so that a client sees the code and reason.
    struct WsPending {
        QString instrument;
        int refuse = 0;
        QString reason;
    };
    QHash<QString, WsPending> m_wsPending;
    Watches *m_watches = nullptr;
};

}
