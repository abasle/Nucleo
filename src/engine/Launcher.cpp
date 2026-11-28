#include "Launcher.h"

#include "Config.h"

#include <grp.h>
#include <vector>

#include <QDir>
#include <QFile>
#include <pwd.h>
#include <unistd.h>

namespace nucleo {

Launcher::Launcher(const Config &config) : m_config(config)
{
    const struct passwd *pw = getpwuid(getuid());
    m_serviceUser = pw ? QString::fromLocal8Bit(pw->pw_name) : QString();
}

QString Launcher::homeOf(const QString &user)
{
    const struct passwd *pw = getpwnam(user.toLocal8Bit().constData());
    return pw ? QString::fromLocal8Bit(pw->pw_dir) : QString();
}

bool Launcher::canActFor(const QString &user, QString *error) const
{
    if (user == m_serviceUser)
        return true;
    const struct passwd *pw = getpwnam(user.toLocal8Bit().constData());
    if (!pw) {
        if (error) *error = QStringLiteral("unknown user %1").arg(user);
        return false;
    }
    const struct group *gr = m_config.usersGroup.isEmpty() ? nullptr : getgrnam(m_config.usersGroup.toLocal8Bit().constData());
    if (!gr) {
        if (error) *error = QStringLiteral("this Nucleo serves only %1 (no [access] users_group)").arg(m_serviceUser);
        return false;
    }
    int n = 64;
    std::vector<gid_t> groups(static_cast<size_t>(n), 0);
    if (getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &n) < 0) {
        groups.resize(size_t(n));
        getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &n);
    }
    for (int i = 0; i < n; ++i)
        if (groups[size_t(i)] == gr->gr_gid)
            return true;
    if (error) *error = QStringLiteral("%1 is not in group %2").arg(user, m_config.usersGroup);
    return false;
}

void Launcher::setup(QProcess &p, const QString &user, const QStringList &launchArgs, const QString &workDir) const
{
    QProcessEnvironment env;
    env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/local/bin:/usr/bin:/bin"));
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    if (viaSudo(user)) {
        p.setProgram(QStringLiteral("sudo"));
        p.setArguments(QStringList{QStringLiteral("-n"), QStringLiteral("-u"), user, QStringLiteral("--"), m_config.nucleoLaunch} + launchArgs);
    } else {
        // Same user: no sudo; nucleo-launch reads this service's configuration file.
        env.insert(QStringLiteral("NUCLEO_LAUNCH_CONFIG"), m_config.sourceFile);
        env.insert(QStringLiteral("HOME"), homeOf(user));
        p.setProgram(m_config.nucleoLaunch);
        p.setArguments(launchArgs);
    }
    p.setProcessEnvironment(env);
    p.setWorkingDirectory(workDir);
}

bool Launcher::run(const QString &user, const QStringList &launchArgs, QString *error, int timeoutMs) const
{
    QProcess p;
    setup(p, user, launchArgs, QStringLiteral("/"));
    p.start();
    if (!p.waitForFinished(timeoutMs) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        if (error) *error = QStringLiteral("nucleo-launch %1 as %2 failed: %3 %4").arg(launchArgs.value(0), user,
                                 QString::fromUtf8(p.readAllStandardError()).trimmed(), p.errorString());
        return false;
    }
    return true;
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

qint64 childOf(qint64 pid)
{
    const QStringList pids = QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : pids) {
        bool ok = false;
        const qint64 p = name.toLongLong(&ok);
        if (!ok) continue;
        const auto f = statFields(p);
        if (f.size() > 1 && f.at(1).toLongLong() == pid) // field 4: ppid
            return p;
    }
    return 0;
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
