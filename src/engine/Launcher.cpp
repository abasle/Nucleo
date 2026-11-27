#include "Launcher.h"

#include "nucleo/core/Job.h"

#include <QDir>
#include <QFile>
#include <pwd.h>
#include <unistd.h>

namespace nucleo {

Launcher::Launcher()
{
    const struct passwd *pw = getpwuid(getuid());
    m_serviceUser = pw ? QString::fromLocal8Bit(pw->pw_name) : QString();
}

bool Launcher::canActFor(const QString &user, QString *error) const
{
    if (user == m_serviceUser)
        return true;
    if (error)
        *error = QStringLiteral("this Nucleo runs as %1 and cannot yet run jobs as %2 (nucleo-launch is not set up)")
                     .arg(m_serviceUser, user);
    return false;
}

QProcessEnvironment Launcher::environment(const QString &user, const Registration &reg, const Execution &ex) const
{
    const QProcessEnvironment sys = QProcessEnvironment::systemEnvironment();
    QProcessEnvironment env;
    const struct passwd *pw = getpwnam(user.toLocal8Bit().constData());
    env.insert(QStringLiteral("PATH"), sys.value(QStringLiteral("PATH"), QStringLiteral("/usr/local/bin:/usr/bin:/bin")));
    env.insert(QStringLiteral("HOME"), pw ? QString::fromLocal8Bit(pw->pw_dir) : QDir::homePath());
    env.insert(QStringLiteral("USER"), user);
    env.insert(QStringLiteral("LOGNAME"), user);
    env.insert(QStringLiteral("LANG"), sys.value(QStringLiteral("LANG"), QStringLiteral("C.UTF-8")));
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    for (auto it = reg.envVars.begin(); it != reg.envVars.end(); ++it) {
        QString v = it.value().toString();
        v.replace(QStringLiteral("${cpus}"), QString::number(ex.cpus));
        v.replace(QStringLiteral("${mem_mb}"), QString::number(ex.memMb));
        v.replace(QStringLiteral("${gpus}"), QString::number(ex.gpus));
        env.insert(it.key(), v);
    }
    return env;
}

void Launcher::prepare(QProcess &p, const QString &, const QProcessEnvironment &env, const QString &workDir) const
{
    p.setProcessEnvironment(env);
    p.setWorkingDirectory(workDir);
}

namespace {
// Fields after "(comm)" of /proc/<pid>/stat; index 0 is field 3 (state).
QList<QByteArray> statFields(qint64 pid)
{
    QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QByteArray s = f.readAll();
    const qsizetype close = s.lastIndexOf(')');
    if (close < 0)
        return {};
    return s.mid(close + 2).trimmed().split(' ');
}
}

qint64 processStartTime(qint64 pid)
{
    const auto f = statFields(pid);
    return f.size() > 19 ? f.at(19).toLongLong() : 0; // field 22
}

bool processAlive(qint64 pid, qint64 startTime)
{
    const auto f = statFields(pid);
    if (f.size() <= 19 || f.at(0) == "Z")
        return false;
    return f.at(19).toLongLong() == startTime;
}

GroupUsage processGroupUsage(qint64 pgid)
{
    GroupUsage u;
    const long tick = sysconf(_SC_CLK_TCK);
    const long pageKb = sysconf(_SC_PAGESIZE) / 1024;
    const QStringList pids = QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : pids) {
        bool ok = false;
        const qint64 pid = name.toLongLong(&ok);
        if (!ok) continue;
        const auto f = statFields(pid);
        if (f.size() <= 21 || f.at(2).toLongLong() != pgid) // field 5: pgrp
            continue;
        u.processes++;
        u.cpuS += double(f.at(11).toLongLong() + f.at(12).toLongLong()) / double(tick); // utime, stime
        u.rssKb += f.at(21).toLongLong() * pageKb;                                      // field 24: rss
    }
    return u;
}

}
