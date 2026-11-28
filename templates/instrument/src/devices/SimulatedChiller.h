#pragma once
#include "ChillerDevice.h"

#include <QElapsedTimer>
#include <QMutex>

// A chiller for tests and for the template: the temperature moves towards the setpoint at `rate_c_per_s`
// while running and drifts to `ambient_c` when stopped. Each call takes `call_ms`; `hang_ms` > 0 makes the
// next temperature read block that long once (to show the worker timeout).
class SimulatedChiller : public ChillerDevice {
public:
    explicit SimulatedChiller(const QJsonObject &config);
    void open() override;
    double temperature() override;
    double setpoint() override;
    void setSetpoint(double celsius) override;
    bool running() override;
    void setRunning(bool on) override;
    QString model() override { return QStringLiteral("simulated chiller"); }

private:
    void advance();
    void delay();
    QMutex m_mutex;
    QElapsedTimer m_clock;
    double m_temp, m_setpoint, m_ambient, m_rate;
    bool m_running = false;
    int m_callMs, m_hangMs;
};
