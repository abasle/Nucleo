#include "nucleo/tools/TaskLog.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

namespace nucleo::tools {

namespace {
QString line(const QString &level, const QString &message)
{
    return displayStampNow() + QStringLiteral(" [") + level + QStringLiteral("] ") + message + QLatin1Char('\n');
}
}

DebugLog::DebugLog(QString path) : m_path(std::move(path)) {}

void DebugLog::d(const QString &message) { write(QStringLiteral("DEBUG"), message); }

void DebugLog::write(const QString &level, const QString &message)
{
    if (!m_path.isEmpty())
        appendText(m_path, line(level, message), nullptr);
}

TaskLog::TaskLog(QString path, DebugLog *debug) : m_path(std::move(path)), m_debug(debug) {}

void TaskLog::info(const QString &m) { write(QStringLiteral("INFO"), m); }
void TaskLog::warning(const QString &m) { write(QStringLiteral("WARNING"), m); }
void TaskLog::error(const QString &m) { write(QStringLiteral("ERROR"), m); }

void TaskLog::write(const QString &level, const QString &message)
{
    if (!m_path.isEmpty())
        appendText(m_path, line(level, message), nullptr);
    if (m_debug)
        m_debug->write(level, message);
}

}
