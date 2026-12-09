#include "AgentSocket.h"
#include "Instruments.h"
#include "Video.h"

#include "nucleo/core/Time.h"
#include "nucleo/core/Version.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QUuid>
#include <QWebSocket>

namespace nucleo {

namespace {
qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
const QStringList kRequests{"hello", "ack", "reply", "events", "state", "log", "lease", "goodbye", "ai_open", "ai_turn", "ai_close", "ai_locate"};
}

AgentSocket::AgentSocket(std::unique_ptr<QWebSocket> ws, Instrument *instrument, const QString &address, Request request, QObject *parent)
    : QObject(parent), m_ws(std::move(ws)), m_inst(instrument), m_key(instrument->config().key), m_address(address), m_request(std::move(request))
{
    m_connId = QStringLiteral("w-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_lastActivityMs = nowMs();
    // The auth line and a frame of 16 MiB at most (1009 above it).
    m_ws->setMaxAllowedIncomingMessageSize(quint64(kMaxFrameMessageBytes) + 256);
    m_ws->setMaxAllowedIncomingFrameSize(quint64(kMaxFrameMessageBytes) + 256);
    connect(m_ws.get(), &QWebSocket::textMessageReceived, this, [this](const QString &m) { onMessage(m.toUtf8(), false); });
    connect(m_ws.get(), &QWebSocket::binaryMessageReceived, this, [this](const QByteArray &m) { onMessage(m, true); });
    connect(m_ws.get(), &QWebSocket::pong, this, [this] { m_lastActivityMs = nowMs(); });
    connect(m_ws.get(), &QWebSocket::disconnected, this, [this] {
        m_ping.stop();
        if (m_inst) m_inst->detachSocket(this);
        qInfo().noquote() << "instrument" << (m_inst ? m_inst->config().name : QString()) << "socket" << m_connId << "closed:"
                          << int(m_ws->closeCode()) << m_ws->closeReason();
        deleteLater();
    });
    connect(&m_ping, &QTimer::timeout, this, [this] {
        if (nowMs() - m_lastActivityMs > qint64(kIdleS) * 1000) { closeWith(4006, QStringLiteral("idle: no message or pong for %1 s").arg(kIdleS)); return; }
        m_ws->ping();
    });
    m_ping.start(kPingS * 1000);

    const QJsonObject st = instrument->status();
    send({{"type", "welcome"}, {"protocol", 1}, {"conn_id", m_connId}, {"server_time", isoNow()}, {"server_unix", QDateTime::currentSecsSinceEpoch()},
          {"nucleo", QJsonObject{{"version", QStringLiteral(NUCLEO_VERSION)}, {"boot_id", st.value("nucleo").toObject().value("boot_id")}}},
          {"credits", kCredits}, {"profile", instrument->video()->profile().toJson()}, {"lease", instrument->leaseJson()},
          {"max_message_bytes", qint64(kMaxFrameMessageBytes)}, {"ping_s", kPingS}},
         true);
    qInfo().noquote() << "instrument" << instrument->config().name << "socket" << m_connId << "open from" << address;
    instrument->attachSocket({this, [this](const QJsonObject &o) { send(o); }, [this](int code, const QString &reason) { closeWith(code, reason); }}, address);
}

AgentSocket::~AgentSocket()
{
    if (m_inst) m_inst->detachSocket(this);
}

QByteArray AgentSocket::mac(char dir, const QString &connId, qint64 n, const QByteArray &payload) const
{
    const QByteArray canonical = QByteArray(1, dir) + '\n' + connId.toUtf8() + '\n' + QByteArray::number(n) + '\n'
                                 + QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
    return QMessageAuthenticationCode::hash(canonical, m_key, QCryptographicHash::Sha256);
}

void AgentSocket::send(const QJsonObject &o, bool welcome)
{
    if (m_closing) return;
    const QByteArray payload = QJsonDocument(o).toJson(QJsonDocument::Compact);
    const qint64 n = ++m_outN;
    const QByteArray line = QByteArray::number(n) + ' ' + mac('n', welcome ? QString() : m_connId, n, payload).toBase64() + '\n';
    m_ws->sendTextMessage(QString::fromUtf8(line + payload));
}

void AgentSocket::closeWith(int code, const QString &reason)
{
    if (m_closing) return;
    m_closing = true;
    qInfo().noquote() << "instrument" << (m_inst ? m_inst->config().name : QString()) << "socket" << m_connId << "closing" << code << reason;
    m_ws->close(QWebSocketProtocol::CloseCode(code), reason.left(120));
}

void AgentSocket::onMessage(const QByteArray &message, bool binary)
{
    if (m_closing || !m_inst) return;
    m_lastActivityMs = nowMs();
    // The auth line: "<n> <mac>\n".
    const qsizetype nl = message.indexOf('\n');
    if (nl <= 0 || nl > 80) { closeWith(4003, QStringLiteral("malformed: no auth line")); return; }
    const QList<QByteArray> parts = message.left(nl).split(' ');
    bool ok = false;
    const qint64 n = parts.size() == 2 ? parts[0].toLongLong(&ok) : 0;
    if (!ok) { closeWith(4003, QStringLiteral("malformed: the auth line is \"<n> <mac>\"")); return; }
    const QByteArray payload = message.mid(nl + 1);
    const QByteArray given = QByteArray::fromBase64(parts[1]);
    const QByteArray expected = mac('a', m_connId, n, payload);
    unsigned char diff = given.size() == expected.size() ? 0 : 1;
    for (qsizetype i = 0; i < given.size() && i < expected.size(); ++i) diff |= uchar(given[i]) ^ uchar(expected[i]);
    if (diff != 0) { closeWith(4001, QStringLiteral("bad mac")); return; }
    if (n != m_inN + 1) { closeWith(4002, QStringLiteral("n %1 out of order: expected %2").arg(n).arg(m_inN + 1)); return; }
    m_inN = n;

    if (binary) {
        if (m_credits <= 0) { closeWith(4004, QStringLiteral("a frame sent without a credit")); return; }
        m_credits--;
        const InstrumentResult r = m_inst->addFrame(payload, m_address);
        if (!r.ok()) { closeWith(4003, QStringLiteral("malformed frame: %1").arg(r.message)); return; }
        m_credits++;
        QJsonObject credit = r.body.value("credit").toObject();
        credit.insert("type", "credit");
        send(credit);
        return;
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(payload, &pe);
    const QJsonObject o = d.object();
    const QString type = o.value("type").toString();
    if (!d.isObject() || !kRequests.contains(type) || (o.contains("body") && !o.value("body").isObject())) {
        closeWith(4003, d.isObject() ? QStringLiteral("malformed: unknown type \"%1\" or a body that is not an object").arg(type)
                                     : QStringLiteral("malformed: not a JSON object"));
        return;
    }
    QPointer<AgentSocket> self(this);
    m_request(m_inst, type, o.value("body").toObject(), m_address, [self, n, type](int status, const QJsonObject &body) {
        if (!self) return;
        self->send({{"type", "answer"}, {"to", n}, {"status", status}, {"body", body}});
        if (type == QLatin1String("goodbye")) self->closeWith(1000, QStringLiteral("goodbye"));
    });
}

}
