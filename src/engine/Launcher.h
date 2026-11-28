#pragma once
#include <QProcess>
#include <QString>
#include <QStringList>

namespace nucleo {

struct Config;

// Starts every process of a job or quick request through nucleo-launch (design §16 Q1):
// directly for the service's own user, through `sudo -n -u <user>` for anyone else.
// Only members of [access] users_group are served.
class Launcher {
public:
    explicit Launcher(const Config &config);
    QString serviceUser() const { return m_serviceUser; }
    bool canActFor(const QString &user, QString *error) const;
    bool viaSudo(const QString &user) const { return user != m_serviceUser; }
    // Sets program, arguments, environment and working folder for `nucleo-launch <args>` as <user>.
    void setup(QProcess &p, const QString &user, const QStringList &launchArgs, const QString &workDir) const;
    // Runs a short subcommand (mkdir, signal, scancel) and waits for it.
    bool run(const QString &user, const QStringList &launchArgs, QString *error, int timeoutMs = 30000) const;
    static QString homeOf(const QString &user);

private:
    const Config &m_config;
    QString m_serviceUser;
};

// /proc helpers for local jobs.
qint64 processStartTime(qint64 pid);           // field 22 of /proc/<pid>/stat, 0 when gone
bool processAlive(qint64 pid, qint64 startTime);
qint64 childOf(qint64 pid);                     // first child process of <pid>, 0 when none
struct GroupUsage { qint64 rssKb = 0; double cpuS = 0; int processes = 0; };
GroupUsage processGroupUsage(qint64 pgid);

}
