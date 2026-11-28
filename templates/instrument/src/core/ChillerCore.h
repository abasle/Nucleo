#pragma once
#include "ChillerDevice.h"

#include "nucleo/app/CommandRegistry.h"
#include "nucleo/app/StateStore.h"
#include "nucleo/app/Worker.h"

#include <QObject>
#include <QTimer>
#include <memory>

// Everything the chiller program does, without window or network: the device on its worker thread,
// the state with read times, the commands with their argument checks, and local operator control.
class ChillerCore : public QObject {
    Q_OBJECT
public:
    // config: the "device" section; pollMs: how often the device is read.
    ChillerCore(std::unique_ptr<ChillerDevice> device, const QJsonObject &config, QObject *parent = nullptr);
    void start();

    nucleo::app::CommandRegistry &commands() { return m_commands; }
    nucleo::app::StateStore &state() { return m_state; }

    // The local operator has taken control: remote control commands are refused (and Nucleo is told).
    bool localControl() const { return m_localControl; }
    QString localControlBy() const { return m_localBy; }
    void setLocalControl(bool taken, const QString &by);
    // Set by the server from the agent: whether a remote lease is held now.
    void setRemoteLease(const QJsonObject &lease);

signals:
    void localControlChanged(bool taken, const QString &by);
    void log(const QString &level, const QString &kind, const QJsonObject &data);

private:
    void poll();
    void call(const QString &what, std::function<nucleo::app::JobResult(ChillerDevice &)> job, nucleo::app::Reply reply);
    void registerCommands();

    std::unique_ptr<ChillerDevice> m_device;
    nucleo::app::Worker m_worker;
    nucleo::app::StateStore m_state;
    nucleo::app::CommandRegistry m_commands;
    QTimer m_poll;
    int m_timeoutMs;
    bool m_localControl = false;
    QString m_localBy;
    QJsonObject m_remoteLease;
};
