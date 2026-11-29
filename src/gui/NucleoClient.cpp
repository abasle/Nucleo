#include "nucleo/gui/NucleoClient.h"

#include "nucleo/core/Version.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QProcess>
#include <QUrlQuery>

namespace nucleo::gui {

namespace {
QByteArray mungeCredential()
{
    QProcess p;
    p.start(QStringLiteral("munge"), {QStringLiteral("-n")});
    if (!p.waitForFinished(5000) || p.exitCode() != 0)
        return {};
    return p.readAllStandardOutput().trimmed();
}
}

QString displayTime(const QString &iso)
{
    const QDateTime t = QDateTime::fromString(iso, Qt::ISODateWithMs);
    return t.isValid() ? t.toLocalTime().toString(QStringLiteral("dd/MM/yyyy HH:mm")) : QString();
}

NucleoClient::NucleoClient(QUrl server, QString app, QObject *parent)
    : QObject(parent), m_server(std::move(server)), m_app(std::move(app)) {}

QNetworkRequest NucleoClient::request(const QString &path, const QUrlQuery *query) const
{
    QUrl url = m_server;
    url.setPath(QStringLiteral("/api/v1") + path);
    if (query) url.setQuery(*query);
    QNetworkRequest r(url);
    r.setRawHeader("Authorization", "Munge " + mungeCredential());
    r.setRawHeader("X-Nucleo-Client", "desktop");
    r.setRawHeader("User-Agent", "nucleo-gui/" NUCLEO_VERSION);
    r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    return r;
}

void NucleoClient::send(const QByteArray &verb, const QString &path, const QJsonObject *body, Done done)
{
    QString pathOnly = path;
    QUrlQuery query;
    if (const qsizetype q = path.indexOf(QLatin1Char('?')); q >= 0) {
        pathOnly = path.left(q);
        query = QUrlQuery(path.mid(q + 1));
    }
    const QNetworkRequest req = request(pathOnly, &query);
    const QByteArray data = body ? QJsonDocument(*body).toJson(QJsonDocument::Compact) : QByteArray();
    QNetworkReply *reply = m_net.sendCustomRequest(req, verb, data);
    connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        if (status == 0) {
            const QString e = QStringLiteral("Nucleo service not reachable at %1: %2").arg(m_server.toString(), reply->errorString());
            emit unreachable(e);
            done({}, e, 0);
            return;
        }
        if (status >= 400) {
            const QJsonObject err = obj.value("error").toObject();
            done(obj, err.value("message").toString(QStringLiteral("HTTP %1").arg(status)), status);
            return;
        }
        done(obj, {}, status);
    });
}

void NucleoClient::get(const QString &path, Done done) { send("GET", path, nullptr, std::move(done)); }
void NucleoClient::post(const QString &path, const QJsonObject &body, Done done) { send("POST", path, &body, std::move(done)); }
void NucleoClient::patch(const QString &path, const QJsonObject &body, Done done) { send("PATCH", path, &body, std::move(done)); }
void NucleoClient::put(const QString &path, const QJsonObject &body, Done done) { send("PUT", path, &body, std::move(done)); }
void NucleoClient::del(const QString &path, Done done) { send("DELETE", path, nullptr, std::move(done)); }

void NucleoClient::getText(const QString &path, qint64 from, TextDone done)
{
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("from"), QString::number(from));
    QNetworkReply *reply = m_net.get(request(path, &q));
    connect(reply, &QNetworkReply::finished, this, [reply, done, from] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status != 200) {
            done({}, from, QStringLiteral("HTTP %1 %2").arg(status).arg(reply->errorString()));
            return;
        }
        done(reply->readAll(), reply->rawHeader("X-Next-Offset").toLongLong(), {});
    });
}

void NucleoClient::getBytes(const QString &path, BytesDone done)
{
    QNetworkReply *reply = m_net.get(request(path));
    connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->readAll();
        if (status == 0) {
            const QString e = QStringLiteral("Nucleo service not reachable at %1: %2").arg(m_server.toString(), reply->errorString());
            emit unreachable(e);
            done({}, {}, e, 0);
            return;
        }
        if (status >= 400) {
            const QString msg = QJsonDocument::fromJson(data).object().value("error").toObject().value("message").toString();
            done({}, {}, msg.isEmpty() ? QStringLiteral("HTTP %1").arg(status) : msg, status);
            return;
        }
        done(data, reply->header(QNetworkRequest::ContentTypeHeader).toString(), {}, status);
    });
}

void NucleoClient::quick(const QString &name, const QJsonObject &args, Done done, const QString &project, const QString &job)
{
    QUrlQuery q;
    if (!project.isEmpty()) q.addQueryItem(QStringLiteral("project"), project);
    if (!job.isEmpty()) q.addQueryItem(QStringLiteral("job"), job);
    const QString query = q.isEmpty() ? QString() : QLatin1Char('?') + q.toString(QUrl::FullyEncoded);
    post(appPath() + QStringLiteral("/quick/") + name + query, args, std::move(done));
}

void NucleoClient::appFile(const QString &root, const QString &relativePath, BytesDone done)
{
    // The path is set decoded (QUrl encodes spaces, '?' and '#' itself).
    getBytes(appPath() + QStringLiteral("/files/") + root + QLatin1Char('/') + relativePath, std::move(done));
}

QUrl NucleoClient::fileUrl(const QString &path) const
{
    QUrl url = m_server;
    url.setPath(QStringLiteral("/api/v1") + path);
    return url;
}

}
