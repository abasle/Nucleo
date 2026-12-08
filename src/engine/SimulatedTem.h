#pragma once
#include "Video.h"

#include <QJsonArray>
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
    // An AI message for the simulated agent (ai_result, ai_ended; docs/instruments.md §11).
    void aiMessage(const QJsonObject &msg);
    // The simulator's AI loop (§8): opens a live session and runs it to the end, applying each beam shift to the
    // simulated beam. {"skill", "mode", "max_turns", "operator", "think"}. 202, or 409 while a loop runs.
    QJsonObject startAiLoop(const QJsonObject &config, int *http, QString *error);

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
    // Synthetic Flucam frames (§8): 1024 x 1024, 12-bit, a bright disc where the beam is.
    void setProfile(const VideoProfile &p);
    void sendFrame();
    void loopTurn(int turn, const QJsonObject &lastAction);
    void endLoop(const QString &reason, const QString &close);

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
    QTimer m_frames;
    qint64 m_frameSeq = 0;
    double m_beamX = 90, m_beamY = -60; // the spot's offset from the screen centre, in frame pixels
    QString m_afterMove;                // tags the next frame
    quint32 m_noise = 12345;
    // The AI loop
    QString m_loopSession;
    int m_loopMaxTurns = 10;
    bool m_loopThink = false;
    QJsonArray m_loopTurns;
};

}
