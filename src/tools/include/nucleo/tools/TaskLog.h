#pragma once
#include <QString>

namespace nucleo::tools {

// debug.log: always full, for the developer (design §6.3).
class DebugLog {
public:
    explicit DebugLog(QString path = {});
    void setPath(const QString &path) { m_path = path; }
    void d(const QString &message);
    void write(const QString &level, const QString &message);
private:
    QString m_path;
};

// task.log: the normal log, for the user. Every line is also copied into debug.log.
class TaskLog {
public:
    TaskLog(QString path, DebugLog *debug);
    void setPath(const QString &path) { m_path = path; }
    void info(const QString &message);
    void warning(const QString &message);
    void error(const QString &message);
private:
    void write(const QString &level, const QString &message);
    QString m_path;
    DebugLog *m_debug;
};

}
