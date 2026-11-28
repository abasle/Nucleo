#pragma once
#include "nucleo/app/Devices.h"

#include <QElapsedTimer>

// A chiller for tests and for the template (source "simulated"): the temperature moves towards the
// setpoint at `rate_c_per_s` while running and drifts to `ambient_c` when stopped. Each call takes
// `call_ms`; `hang_ms` > 0 makes the first temperature read block that long (to show the timeout).
class SimulatedChiller : public nucleo::app::Backend {
public:
    explicit SimulatedChiller(const QJsonObject &config);
    QString source() const override { return QStringLiteral("simulated"); }
    bool open(QString *error) override;
    nucleo::app::DeviceResponse execute(const nucleo::app::DeviceRequest &request) override;

private:
    void advance();
    QElapsedTimer m_clock;
    double m_temp, m_setpoint, m_ambient, m_rate;
    bool m_running = false;
    int m_callMs, m_hangMs;
};
