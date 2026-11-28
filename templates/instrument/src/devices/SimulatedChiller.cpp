#include "SimulatedChiller.h"

#include <QThread>
#include <cmath>

using nucleo::app::DeviceRequest;
using nucleo::app::DeviceResponse;

SimulatedChiller::SimulatedChiller(const QJsonObject &c)
    : m_temp(c.value("ambient_c").toDouble(21.0)), m_setpoint(c.value("setpoint_c").toDouble(20.0)),
      m_ambient(c.value("ambient_c").toDouble(21.0)), m_rate(c.value("rate_c_per_s").toDouble(0.5)),
      m_callMs(c.value("call_ms").toInt(20)), m_hangMs(c.value("hang_ms").toInt(0))
{
    m_clock.start();
}

bool SimulatedChiller::open(QString *)
{
    if (m_callMs > 0) QThread::msleep(m_callMs);
    return true;
}

void SimulatedChiller::advance()
{
    const double dt = m_clock.restart() / 1000.0;
    const double target = m_running ? m_setpoint : m_ambient;
    const double step = (m_running ? m_rate : m_rate / 5) * dt;
    if (std::abs(target - m_temp) <= step) m_temp = target;
    else m_temp += target > m_temp ? step : -step;
}

DeviceResponse SimulatedChiller::execute(const DeviceRequest &r)
{
    if (m_callMs > 0) QThread::msleep(m_callMs);
    advance();
    const QString key = r.op + QLatin1Char(' ') + r.target;
    if (key == QLatin1String("read Chiller.Temperature")) {
        if (m_hangMs > 0) { QThread::msleep(m_hangMs); m_hangMs = 0; }
        return DeviceResponse::success(std::round(m_temp * 100) / 100, source());
    }
    if (key == QLatin1String("read Chiller.Setpoint")) return DeviceResponse::success(m_setpoint, source());
    if (key == QLatin1String("read Chiller.Running")) return DeviceResponse::success(m_running, source());
    if (key == QLatin1String("read Chiller.Model")) return DeviceResponse::success(QStringLiteral("simulated chiller"), source());
    if (key == QLatin1String("write Chiller.Setpoint")) { m_setpoint = r.value.toDouble(); return DeviceResponse::success(m_setpoint, source()); }
    if (key == QLatin1String("call Chiller.Start")) { m_running = true; return DeviceResponse::success(true, source()); }
    if (key == QLatin1String("call Chiller.Stop")) { m_running = false; return DeviceResponse::success(false, source()); }
    return DeviceResponse::failure(QStringLiteral("not_implemented"), QStringLiteral("%1 is not implemented").arg(key), source());
}
