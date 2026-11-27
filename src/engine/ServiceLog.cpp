#include "ServiceLog.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QDate>
#include <QDir>
#include <QMutex>
#include <cstdio>

namespace nucleo {

namespace {
QString gDir;
QMutex gMutex;

// One file per day: nucleo-ddMMyyyy.log (daily rotation without a rename step).
QString dailyFile(const QString &stem, const QString &ext)
{
    return gDir + QLatin1Char('/') + stem + QLatin1Char('-') + QDate::currentDate().toString(QStringLiteral("ddMMyyyy")) + ext;
}

void handler(QtMsgType type, const QMessageLogContext &, const QString &msg)
{
    const char *level = type == QtDebugMsg ? "DEBUG" : type == QtInfoMsg ? "INFO"
                      : type == QtWarningMsg ? "WARNING" : type == QtCriticalMsg ? "ERROR" : "FATAL";
    const QString line = displayStampNow() + QStringLiteral(" [") + QLatin1String(level) + QStringLiteral("] ") + msg + QLatin1Char('\n');
    QMutexLocker lock(&gMutex);
    appendText(dailyFile(QStringLiteral("nucleo"), QStringLiteral(".log")), line, nullptr);
    std::fputs(line.toLocal8Bit().constData(), stderr);
}
}

void ServiceLog::install(const QString &logsDir)
{
    gDir = logsDir;
    QDir().mkpath(gDir);
    qInstallMessageHandler(handler);
}

QString ServiceLog::logsDir() { return gDir; }

void ServiceLog::request(const QJsonObject &entry)
{
    if (gDir.isEmpty())
        return;
    QMutexLocker lock(&gMutex);
    appendJsonLine(dailyFile(QStringLiteral("requests"), QStringLiteral(".jsonl")), entry, nullptr);
}

}
