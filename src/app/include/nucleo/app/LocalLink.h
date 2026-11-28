#pragma once
#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>

// The local link between an instrument's server and its clients (GUI, CLI) on the same PC
// (docs/instrument-apps.md §4): QLocalServer/QLocalSocket, current user only, one JSON object per line.
//   request  {"v": 1, "id": <client's id>, "cmd": "<name>", "args": {...}}
//   answer   {"v": 1, "id": <same id>, "ok": true, "result": {...}}  or  {"v": 1, "id", "ok": false, "error": {"code", "message"}}
//   event    {"v": 1, "event": "<name>", "data": {...}}                 (pushed by the server to every client)
namespace nucleo::app {

constexpr int kLinkVersion = 1;
constexpr qint64 kMaxLineBytes = 4 * 1024 * 1024;

// The socket name for an app and the current user ("<app>-<user>"), so that two users of one PC never meet.
QString localServerName(const QString &app);

struct Request {
    QString cmd;
    QJsonObject args;
    QString client; // "local:<n>"
};
using Respond = std::function<void(bool ok, const QJsonObject &result, const QString &code, const QString &message)>;

class LocalServer : public QObject {
    Q_OBJECT
public:
    explicit LocalServer(QObject *parent = nullptr);
    ~LocalServer() override;
    // Listens on localServerName(app). Refuses when another server already answers there; removes a
    // stale socket left by a crashed server.
    bool listen(const QString &app, QString *error);
    QString name() const { return m_server.serverName(); }
    // The handler answers every request exactly once (now or later) through respond.
    void setHandler(std::function<void(const Request &, Respond)> handler) { m_handler = std::move(handler); }
    void broadcast(const QString &event, const QJsonObject &data);
    int clients() const { return int(m_clients.size()); }

signals:
    void clientConnected(const QString &client);
    void clientDisconnected(const QString &client);

private:
    void onConnection();
    void onReadable(QLocalSocket *socket);
    void send(QLocalSocket *socket, const QJsonObject &o);

    QLocalServer m_server;
    std::function<void(const Request &, Respond)> m_handler;
    QHash<QLocalSocket *, QString> m_clients;
    int m_next = 1;
};

class LocalClient : public QObject {
    Q_OBJECT
public:
    explicit LocalClient(QObject *parent = nullptr);
    ~LocalClient() override;
    // Connects to the app's server. With `program`, starts it (detached, so that it keeps running when
    // the client closes) when nothing answers, then waits up to timeoutMs for it.
    bool connectToServer(const QString &app, int timeoutMs, QString *error, const QString &program = {},
                         const QStringList &arguments = {});
    bool isConnected() const { return m_socket.state() == QLocalSocket::ConnectedState; }
    using Done = std::function<void(bool ok, const QJsonObject &result, const QString &code, const QString &message)>;
    void call(const QString &cmd, const QJsonObject &args, Done done, int timeoutMs = 30000);
    // Blocking form for command-line tools.
    bool callSync(const QString &cmd, const QJsonObject &args, QJsonObject *result, QString *error, int timeoutMs = 30000);

signals:
    void event(const QString &name, const QJsonObject &data);
    void disconnected();

private:
    void onReadable();
    QLocalSocket m_socket;
    QHash<qint64, std::pair<Done, QPointer<QTimer>>> m_pending;
    qint64 m_next = 1;
};

}
