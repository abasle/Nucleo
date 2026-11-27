#pragma once
#include "nucleo/core/Registration.h"

#include <QProcess>
#include <QProcessEnvironment>
#include <QString>

namespace nucleo {

struct Execution;

// Starts processes as the asking user (design §16 Q1). Until the facility users group and the
// service account are given, only the service's own user is served: a request for another user
// is refused, never run as the service account.
class Launcher {
public:
    Launcher();
    QString serviceUser() const { return m_serviceUser; }
    bool canActFor(const QString &user, QString *error) const;
    // Clean environment for a tools program (design §9.1): PATH, HOME, USER, LANG and the
    // registration's environment.vars with ${cpus}, ${mem_mb}, ${gpus} substituted.
    QProcessEnvironment environment(const QString &user, const Registration &reg, const Execution &ex) const;
    void prepare(QProcess &p, const QString &user, const QProcessEnvironment &env, const QString &workDir) const;

private:
    QString m_serviceUser;
};

// /proc helpers for local jobs.
qint64 processStartTime(qint64 pid);           // field 22 of /proc/<pid>/stat, 0 when gone
bool processAlive(qint64 pid, qint64 startTime);
struct GroupUsage { qint64 rssKb = 0; double cpuS = 0; int processes = 0; };
GroupUsage processGroupUsage(qint64 pgid);

}
