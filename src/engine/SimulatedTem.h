#pragma once
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <functional>

namespace nucleo {

class Instrument;

// Simulated TemControl agent inside Nucleo (docs/instruments.md §8). It goes through the same path
// as a real agent: it polls the queue, acknowledges, sends events, state and replies.
class SimulatedTem : public QObject {
    Q_OBJECT
public:
    explicit SimulatedTem(Instrument *instrument);
    bool isOnline() const { return m_online; }
    void setOnline(bool online);

private:
    void pollOnce();
    void execute(const QJsonObject &cmd);
    void replyOk(const QString &id, const QJsonObject &result);
    void replyError(const QString &id, const QString &error);
    void event(const QString &kind, const QJsonObject &data, const QString &commandId = {});
    void publishState();
    void finishAction(bool aborted);
    void send(std::function<void()> f); // now, or kept while offline and sent on reconnect
    // Log line through the agent log path (docs/instruments.md §6.1), with this run's session id.
    void logLine(const QString &kind, QJsonObject data);
    void startSession();
    void endSession();

    Instrument *m_inst;
    bool m_online = true;
    bool m_polling = false;
    QJsonObject m_state;
    QTimer m_poll, m_periodic, m_action;
    // Current long action (stage move or exposure)
    QString m_actionId, m_actionKind;
    QJsonObject m_from, m_to;
    qint64 m_actionStart = 0, m_actionMs = 0;
    int m_images = 0;
    QList<std::function<void()>> m_outbox;
    QString m_session;
    QString m_sessionStarted;
};

}
