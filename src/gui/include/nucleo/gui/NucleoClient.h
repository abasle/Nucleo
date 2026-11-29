#pragma once
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QUrl>
#include <functional>

namespace nucleo::gui {

// HTTP client of the Nucleo web API (design §11) for the desktop windows. Every request carries a
// fresh MUNGE credential (`munge -n`), so the service knows the logged-in user.
class NucleoClient : public QObject {
    Q_OBJECT
public:
    // error is empty on success; status is the HTTP status (0 when the service cannot be reached).
    using Done = std::function<void(const QJsonObject &body, const QString &error, int status)>;
    using TextDone = std::function<void(const QByteArray &data, qint64 nextOffset, const QString &error)>;
    using BytesDone = std::function<void(const QByteArray &data, const QString &contentType, const QString &error, int status)>;

    NucleoClient(QUrl server, QString app, QObject *parent = nullptr);
    QUrl server() const { return m_server; }
    QString app() const { return m_app; }

    void get(const QString &path, Done done);
    void post(const QString &path, const QJsonObject &body, Done done);
    void patch(const QString &path, const QJsonObject &body, Done done);
    void put(const QString &path, const QJsonObject &body, Done done);
    void del(const QString &path, Done done);
    // Log tail: GET .../logs/<name>?from=<offset>
    void getText(const QString &path, qint64 from, TextDone done);
    // Any file the API serves as bytes (a job's files/..., an app file root).
    void getBytes(const QString &path, BytesDone done);
    // Quick request <name> of this app (POST /apps/<app>/quick/<name>); with a project (and job) it runs in that folder.
    void quick(const QString &name, const QJsonObject &args, Done done, const QString &project = {}, const QString &job = {});
    // A file under one of this app's file_roots (GET /apps/<app>/files/<root>/<path>), read as the user.
    void appFile(const QString &root, const QString &relativePath, BytesDone done);
    QUrl fileUrl(const QString &path) const;

    // Paths under /api/v1/apps/<app>
    QString appPath() const { return QStringLiteral("/apps/") + m_app; }
    QString projectPath(const QString &folder) const { return appPath() + QStringLiteral("/projects/") + folder; }
    QString jobPath(const QString &folder, const QString &job) const { return projectPath(folder) + QStringLiteral("/jobs/") + job; }

signals:
    void unreachable(const QString &error);

private:
    void send(const QByteArray &verb, const QString &path, const QJsonObject *body, Done done);
    QNetworkRequest request(const QString &path, const QUrlQuery *query = nullptr) const;

    QUrl m_server;
    QString m_app;
    QNetworkAccessManager m_net;
};

// "dd/MM/yyyy HH:mm" in local time from an ISO 8601 UTC time (empty when invalid).
QString displayTime(const QString &iso);

}
