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

namespace nucleo {

// Who is asking (design §11.1).
struct Caller {
    QString user;
    QString client; // desktop | web | cli
    QString host;
    QString via;    // munge | token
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
    bool identify(const QHttpServerRequest &req, Caller *caller, QString *error);
    // Agent request signature (docs/instruments.md §6).
    bool verifyAgent(const QHttpServerRequest &req, Instrument *inst, QString *error);
    void loadClients();

    Engine *m_engine;
    InstrumentHub *m_instruments;
    AiHub *m_ai;
    QHttpServer m_server;
    QTcpServer *m_tcp = nullptr;
    QList<QPair<QHostAddress, int>> m_networks;
    QHash<QString, QString> m_tokens; // token -> client name
};

}
