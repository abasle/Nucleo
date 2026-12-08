#include "AiLive.h"
#include "Config.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <memory>

namespace nucleo {

AiLive::AiLive(const Config &config, QObject *parent) : QObject(parent), m_config(config)
{
    m_net.setProxy(QNetworkProxy::NoProxy);
}

bool AiLive::start(QString *error)
{
    m_reason.clear();
    if (m_config.aiEndpoint.isEmpty()) m_reason = QStringLiteral("[ai] endpoint is not set");
    else if (m_config.aiTokenFile.isEmpty()) m_reason = QStringLiteral("[ai] token_file is not set");
    if (!m_reason.isEmpty()) {
        qInfo().noquote() << "AI live sessions off:" << m_reason;
        return true;
    }
    const QUrl url(m_config.aiEndpoint);
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))
        || !m_config.aiAllowedHosts.contains(url.host())) {
        if (error) *error = QStringLiteral("[ai] endpoint %1: the host must be one of [ai] allowed_hosts (%2)")
                                .arg(m_config.aiEndpoint, m_config.aiAllowedHosts.join(QStringLiteral(", ")));
        return false;
    }
    if (token().isEmpty())
        qWarning().noquote() << "AI live sessions: the service token file" << m_config.aiTokenFile << "is missing or empty; sessions fail until it is installed";
    qInfo().noquote() << "AI live sessions on:" << m_config.aiEndpoint + QStringLiteral("/live");
    return true;
}

QString AiLive::token() const
{
    // Read at every call, so that a new token needs no restart.
    QFile f(m_config.aiTokenFile);
    if (m_config.aiTokenFile.isEmpty() || !f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll()).trimmed();
}

namespace {
void finish(QNetworkReply *reply, std::shared_ptr<QElapsedTimer> t, const AiLive::Done &done)
{
    reply->deleteLater();
    const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray data = reply->readAll();
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(data, &pe);
    QString error;
    if (http == 0) error = reply->errorString();
    else if (!data.isEmpty() && !d.isObject()) error = QStringLiteral("mff-ai answered %1 with a body that is not a JSON object").arg(http);
    done(http, d.object(), error, t->elapsed());
}
}

void AiLive::post(const QString &path, const QJsonObject &body, int timeoutMs, Done done)
{
    if (!enabled()) { done(0, {}, m_reason, 0); return; }
    const QString tok = token();
    if (tok.isEmpty()) { done(0, {}, QStringLiteral("the service token file %1 is missing or empty").arg(m_config.aiTokenFile), 0); return; }
    QNetworkRequest nr(QUrl(m_config.aiEndpoint + path));
    nr.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    nr.setRawHeader("Authorization", "Bearer " + tok.toUtf8());
    nr.setTransferTimeout(timeoutMs);
    auto t = std::make_shared<QElapsedTimer>();
    t->start();
    QNetworkReply *reply = m_net.post(nr, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, t, done] { finish(reply, t, done); });
}

void AiLive::remove(const QString &path, Done done)
{
    if (!enabled()) { done(0, {}, m_reason, 0); return; }
    QNetworkRequest nr(QUrl(m_config.aiEndpoint + path));
    nr.setRawHeader("Authorization", "Bearer " + token().toUtf8());
    nr.setTransferTimeout(10000);
    auto t = std::make_shared<QElapsedTimer>();
    t->start();
    QNetworkReply *reply = m_net.deleteResource(nr);
    connect(reply, &QNetworkReply::finished, this, [reply, t, done] { finish(reply, t, done); });
}

}
