#pragma once
#include <QJsonObject>
#include <QString>

namespace nucleo {

// nucleo.log (every qDebug/qInfo/qWarning/qCritical of the service, time-stamped)
// and requests.jsonl (one line per API request). Design §6.3.
class ServiceLog {
public:
    static void install(const QString &logsDir);
    static void request(const QJsonObject &entry);
    static QString logsDir();
    // Deletes nucleo-*.log older than 90 days and requests-*.jsonl older than 365 days.
    static void prune();
};

}
