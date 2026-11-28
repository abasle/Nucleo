#pragma once
#include "nucleo/app/CommandRegistry.h"
#include "nucleo/app/Devices.h"
#include "nucleo/app/StateStore.h"

#include <QObject>
#include <memory>

// Everything the chiller program does, without window or network: the device behind its Router and
// allow-list, polled into the state store; the commands with their argument checks; local operator control.
class ChillerCore : public QObject {
    Q_OBJECT
public:
    // config: the "device" section ({"type", "poll_ms", "timeout_ms", ...}).
    ChillerCore(nucleo::app::BackendFactory factory, nucleo::app::SafetyPolicy policy, const QJsonObject &config, QObject *parent = nullptr);
    void start();

    nucleo::app::CommandRegistry &commands() { return m_commands; }
    nucleo::app::StateStore &state() { return m_state; }

    bool localControl() const { return m_localControl; }
    QString localControlBy() const { return m_localBy; }
    void setLocalControl(bool taken, const QString &by);
    void setRemoteLease(const QJsonObject &lease);

signals:
    void localControlChanged(bool taken, const QString &by);
    void log(const QString &level, const QString &kind, const QJsonObject &data);

private:
    void registerCommands();
    // A device request for a command: the answer, or the refusal ("<code>: <message>").
    void device(const nucleo::app::DeviceRequest &r, const QString &stateKey, const QString &resultKey, nucleo::app::Reply reply);

    nucleo::app::StateStore m_state;
    nucleo::app::DeviceRouter m_router;
    nucleo::app::Poller m_poller;
    nucleo::app::CommandRegistry m_commands;
    int m_timeoutMs;
    bool m_localControl = false;
    QString m_localBy;
    QJsonObject m_remoteLease;
};
