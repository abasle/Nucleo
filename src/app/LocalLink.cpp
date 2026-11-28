#include "nucleo/app/LocalLink.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>

namespace nucleo::app {

QString localServerName(const QString &app)
{
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) user = qEnvironmentVariable("USERNAME");
    QString name = app + QLatin1Char('-') + user;
    name.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("_"));
    return name;
}

LocalServer::LocalServer(QObject *parent) : QObject(parent)
{
    // Only the user who started the server can connect (Unix: socket mode; Windows: the pipe's ACL).
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, &LocalServer::onConnection);
}

LocalServer::~LocalServer()
{
    // The sockets are children of m_server and go with it: they must not call back into this object.
    for (auto it = m_clients.cbegin(); it != m_clients.cend(); ++it) it.key()->disconnect(this);
    m_clients.clear();
}

bool LocalServer::listen(const QString &app, QString *error)
{
    const QString name = localServerName(app);
    {
        QLocalSocket probe;
        probe.connectToServer(name);
        if (probe.waitForConnected(500)) {
            if (error) *error = QStringLiteral("a server already answers on %1").arg(name);
            return false;
        }
    }
    QLocalServer::removeServer(name); // a socket file left by a server that crashed
    if (!m_server.listen(name)) {
        if (error) *error = QStringLiteral("cannot listen on %1: %2").arg(name, m_server.errorString());
        return false;
    }
    return true;
}

void LocalServer::onConnection()
{
    while (QLocalSocket *s = m_server.nextPendingConnection()) {
        const QString id = QStringLiteral("local:%1").arg(m_next++);
        m_clients.insert(s, id);
        connect(s, &QLocalSocket::readyRead, this, [this, s] { onReadable(s); });
        connect(s, &QLocalSocket::disconnected, this, [this, s] {
            const QString id = m_clients.take(s);
            s->deleteLater();
            emit clientDisconnected(id);
        });
        emit clientConnected(id);
    }
}

void LocalServer::send(QLocalSocket *socket, const QJsonObject &o)
{
    if (!m_clients.contains(socket)) return; // gone meanwhile
    socket->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
}

void LocalServer::onReadable(QLocalSocket *s)
{
    while (s->canReadLine()) {
        const QByteArray line = s->readLine(kMaxLineBytes).trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError pe;
        const QJsonDocument d = QJsonDocument::fromJson(line, &pe);
        const QJsonObject o = d.object();
        const QJsonValue id = o.value("id");
        auto refuse = [&](const QString &code, const QString &msg) {
            send(s, {{"v", kLinkVersion}, {"id", id}, {"ok", false}, {"error", QJsonObject{{"code", code}, {"message", msg}}}});
        };
        if (!d.isObject()) { refuse(QStringLiteral("bad_request"), QStringLiteral("not a JSON object: %1").arg(pe.errorString())); continue; }
        if (o.value("v").toInt() != kLinkVersion) { refuse(QStringLiteral("bad_version"), QStringLiteral("link version %1 expected").arg(kLinkVersion)); continue; }
        if (o.value("cmd").toString().isEmpty()) { refuse(QStringLiteral("bad_request"), QStringLiteral("cmd is required")); continue; }
        if (o.contains("args") && !o.value("args").isObject()) { refuse(QStringLiteral("bad_request"), QStringLiteral("args must be a JSON object")); continue; }
        if (!m_handler) { refuse(QStringLiteral("unavailable"), QStringLiteral("the server is starting")); continue; }
        QPointer<QLocalSocket> guard(s);
        m_handler(Request{o.value("cmd").toString(), o.value("args").toObject(), m_clients.value(s)},
                  [this, guard, id](bool ok, const QJsonObject &result, const QString &code, const QString &message) {
                      if (!guard) return;
                      QJsonObject a{{"v", kLinkVersion}, {"id", id}, {"ok", ok}};
                      if (ok) a.insert("result", result);
                      else a.insert("error", QJsonObject{{"code", code.isEmpty() ? QStringLiteral("failed") : code}, {"message", message}});
                      send(guard, a);
                  });
    }
    if (s->bytesAvailable() > kMaxLineBytes) {
        // A line without end beyond the limit: the client is broken.
        s->abort();
    }
}

void LocalServer::broadcast(const QString &event, const QJsonObject &data)
{
    const QByteArray line = QJsonDocument(QJsonObject{{"v", kLinkVersion}, {"event", event}, {"data", data}}).toJson(QJsonDocument::Compact) + '\n';
    for (auto it = m_clients.cbegin(); it != m_clients.cend(); ++it) it.key()->write(line);
}

LocalClient::LocalClient(QObject *parent) : QObject(parent)
{
    connect(&m_socket, &QLocalSocket::readyRead, this, &LocalClient::onReadable);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
            if (it->second) it->second->deleteLater();
            it->first(false, {}, QStringLiteral("disconnected"), QStringLiteral("the server closed the connection"));
        }
        m_pending.clear();
        emit disconnected();
    });
}

LocalClient::~LocalClient()
{
    m_socket.disconnect(this); // the socket's own destruction must not call back into this object
    for (auto it = m_pending.begin(); it != m_pending.end(); ++it)
        if (it->second) it->second->deleteLater();
}

bool LocalClient::connectToServer(const QString &app, int timeoutMs, QString *error, const QString &program, const QStringList &arguments)
{
    const QString name = localServerName(app);
    if (isConnected()) return true;
    m_socket.abort();
    m_socket.connectToServer(name);
    if (m_socket.waitForConnected(std::min(timeoutMs, 1000))) return true;
    if (program.isEmpty()) {
        if (error) *error = QStringLiteral("no server on %1: %2").arg(name, m_socket.errorString());
        return false;
    }
    // The server keeps running when this client closes (docs/instrument-apps.md §2).
    if (!QProcess::startDetached(program, arguments)) {
        if (error) *error = QStringLiteral("cannot start %1").arg(program);
        return false;
    }
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        m_socket.abort();
        m_socket.connectToServer(name);
        if (m_socket.waitForConnected(200)) return true;
        QThread::msleep(100);
    }
    if (error) *error = QStringLiteral("%1 started but %2 does not answer within %3 ms").arg(program, name).arg(timeoutMs);
    return false;
}

void LocalClient::call(const QString &cmd, const QJsonObject &args, Done done, int timeoutMs)
{
    if (!isConnected()) { done(false, {}, QStringLiteral("disconnected"), QStringLiteral("not connected to the server")); return; }
    const qint64 id = m_next++;
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, id] {
        auto it = m_pending.find(id);
        if (it == m_pending.end()) return;
        Done d = it->first;
        if (it->second) it->second->deleteLater();
        m_pending.erase(it);
        d(false, {}, QStringLiteral("timeout"), QStringLiteral("no answer from the server"));
    });
    timer->start(timeoutMs);
    m_pending.insert(id, {std::move(done), timer});
    m_socket.write(QJsonDocument(QJsonObject{{"v", kLinkVersion}, {"id", id}, {"cmd", cmd}, {"args", args}}).toJson(QJsonDocument::Compact) + '\n');
}

bool LocalClient::callSync(const QString &cmd, const QJsonObject &args, QJsonObject *result, QString *error, int timeoutMs)
{
    QEventLoop loop;
    bool ok = false, finished = false;
    call(cmd, args, [&](bool o, const QJsonObject &r, const QString &code, const QString &message) {
        ok = o;
        if (result) *result = r;
        if (!o && error) *error = code + QStringLiteral(": ") + message;
        finished = true;
        loop.quit();
    }, timeoutMs);
    if (!finished) loop.exec();
    return ok;
}

void LocalClient::onReadable()
{
    while (m_socket.canReadLine()) {
        const QJsonObject o = QJsonDocument::fromJson(m_socket.readLine(kMaxLineBytes).trimmed()).object();
        if (o.contains("event")) { emit event(o.value("event").toString(), o.value("data").toObject()); continue; }
        auto it = m_pending.find(qint64(o.value("id").toDouble()));
        if (it == m_pending.end()) continue;
        Done d = it->first;
        if (it->second) it->second->deleteLater();
        m_pending.erase(it);
        const QJsonObject err = o.value("error").toObject();
        d(o.value("ok").toBool(), o.value("result").toObject(), err.value("code").toString(), err.value("message").toString());
    }
}

}
