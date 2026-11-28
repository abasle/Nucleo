#include "SimulatedChiller.h"

#include <QThread>
#include <algorithm>
#include <cmath>

SimulatedChiller::SimulatedChiller(const QJsonObject &c)
    : m_temp(c.value("ambient_c").toDouble(21.0)), m_setpoint(c.value("setpoint_c").toDouble(20.0)),
      m_ambient(c.value("ambient_c").toDouble(21.0)), m_rate(c.value("rate_c_per_s").toDouble(0.5)),
      m_callMs(c.value("call_ms").toInt(20)), m_hangMs(c.value("hang_ms").toInt(0))
{
    m_clock.start();
}

void SimulatedChiller::delay()
{
    if (m_callMs > 0) QThread::msleep(m_callMs);
}

void SimulatedChiller::advance()
{
    const double dt = m_clock.restart() / 1000.0;
    const double target = m_running ? m_setpoint : m_ambient;
    const double step = (m_running ? m_rate : m_rate / 5) * dt;
    if (std::abs(target - m_temp) <= step) m_temp = target;
    else m_temp += target > m_temp ? step : -step;
}

void SimulatedChiller::open() { delay(); }

double SimulatedChiller::temperature()
{
    delay();
    int hang = 0;
    {
        QMutexLocker l(&m_mutex);
        std::swap(hang, m_hangMs);
    }
    if (hang > 0) QThread::msleep(hang);
    QMutexLocker l(&m_mutex);
    advance();
    return std::round(m_temp * 100) / 100;
}

double SimulatedChiller::setpoint()
{
    delay();
    QMutexLocker l(&m_mutex);
    return m_setpoint;
}

void SimulatedChiller::setSetpoint(double c)
{
    delay();
    QMutexLocker l(&m_mutex);
    advance();
    m_setpoint = c;
}

bool SimulatedChiller::running()
{
    delay();
    QMutexLocker l(&m_mutex);
    return m_running;
}

void SimulatedChiller::setRunning(bool on)
{
    delay();
    QMutexLocker l(&m_mutex);
    advance();
    m_running = on;
}
