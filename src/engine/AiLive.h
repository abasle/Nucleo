#pragma once
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <functional>

namespace nucleo {

struct Config;

// mff-ai's live sessions (docs/instruments.md §11): one AI session per instrument task, one turn per decision.
// The endpoint and the MFF service token are [ai] endpoint and token_file; the routes are <endpoint>/live,
// <endpoint>/live/<session>/turns and DELETE <endpoint>/live/<session>. On when the endpoint and the token
// file are set, independently of the "ai" app (docs/ai-link.md).
class AiLive : public QObject {
    Q_OBJECT
public:
    explicit AiLive(const Config &config, QObject *parent = nullptr);
    // An endpoint on a host not in [ai] allowed_hosts is an error; no endpoint or no token file: off.
    bool start(QString *error);
    bool enabled() const { return m_reason.isEmpty(); }
    QString reason() const { return m_reason; }
    // http 0: no answer (network error or timeout; error says which).
    using Done = std::function<void(int http, const QJsonObject &body, const QString &error, qint64 ms)>;
    void post(const QString &path, const QJsonObject &body, int timeoutMs, Done done);
    void remove(const QString &path, Done done);

private:
    QString token() const;
    const Config &m_config;
    QString m_reason;
    QNetworkAccessManager m_net;
};

}
