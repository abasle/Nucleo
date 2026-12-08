#pragma once
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>

class QWebSocket;

namespace nucleo {

class Instrument;

// One agent's WebSocket, protocol 1 (docs/instruments.md §9). Every message, both ways, is an auth line and a
// payload: "<n> <mac>\n" + payload, mac = Base64(HMAC-SHA256(key, dir + "\n" + conn_id + "\n" + n + "\n" +
// hex(SHA-256(payload)))), n counted per direction from 1. Text payloads are JSON messages; binary payloads are
// frames, sent with a credit. Requests are answered as the agent's HTTP routes would answer them.
class AgentSocket : public QObject {
    Q_OBJECT
public:
    // A request of the agent (hello, ack, reply, events, state, log, lease, goodbye, ai_open, ai_turn, ai_close),
    // handled as its HTTP route; done(status, body).
    using Request = std::function<void(Instrument *, const QString &type, const QJsonObject &body, const QString &address,
                                       std::function<void(int, const QJsonObject &)> done)>;
    AgentSocket(std::unique_ptr<QWebSocket> ws, Instrument *instrument, const QString &address, Request request, QObject *parent);
    ~AgentSocket() override;

    static constexpr int kCredits = 2;
    static constexpr int kPingS = 15;
    static constexpr int kIdleS = 45;

private:
    void onMessage(const QByteArray &message, bool binary);
    QByteArray mac(char dir, const QString &connId, qint64 n, const QByteArray &payload) const;
    void send(const QJsonObject &o, bool welcome = false);
    void closeWith(int code, const QString &reason);

    std::unique_ptr<QWebSocket> m_ws;
    QPointer<Instrument> m_inst;
    QByteArray m_key;
    QString m_address, m_connId;
    Request m_request;
    qint64 m_inN = 0, m_outN = 0;
    int m_credits = kCredits;
    qint64 m_lastActivityMs = 0;
    bool m_closing = false;
    QTimer m_ping;
};

}
