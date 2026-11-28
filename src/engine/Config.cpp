#include "Config.h"

#include <QFile>
#include <QFileInfo>
#include <QSettings>

namespace nucleo {

namespace {
QStringList list(const QSettings &s, const QString &key)
{
    // QSettings returns a comma-separated value as a QStringList.
    QStringList out;
    for (const QString &v : s.value(key).toStringList())
        if (!v.trimmed().isEmpty())
            out << v.trimmed();
    return out;
}
}

bool Config::load(const QString &path, Config *out, QString *error)
{
    if (!QFileInfo::exists(path)) {
        if (error) *error = QStringLiteral("configuration %1 not found").arg(path);
        return false;
    }
    QSettings s(path, QSettings::IniFormat);
    Config c;
    c.sourceFile = QFileInfo(path).absoluteFilePath(); // nucleo-launch runs from another folder
    c.storageRoot = s.value("storage/root").toString();
    c.httpListen = s.value("http/listen", c.httpListen).toString();
    c.httpPort = s.value("http/port", c.httpPort).toInt();
    c.allowedNetworks = list(s, "http/allowed_networks");
    c.mariaHost = s.value("mariadb/host", c.mariaHost).toString();
    c.mariaPort = s.value("mariadb/port", c.mariaPort).toInt();
    c.mariaUser = s.value("mariadb/user").toString();
    c.mariaPasswordFile = s.value("mariadb/password_file").toString();
    c.mariaSocket = s.value("mariadb/socket").toString();
    c.registrationDirs = list(s, "apps/registration_dirs");
    c.maxCpus = s.value("local/max_cpus", c.maxCpus).toInt();
    c.maxJobs = s.value("local/max_jobs", c.maxJobs).toInt();
    c.maxGpus = s.value("local/max_gpus", c.maxGpus).toInt();
    c.slurmPollS = s.value("slurm/poll_interval_s", c.slurmPollS).toInt();
    c.slurmLostS = s.value("slurm/lost_after_s", c.slurmLostS).toInt();
    c.logsDir = s.value("logs/dir").toString();
    c.admins = list(s, "access/admins");
    c.clientsFile = s.value("access/clients_file").toString();
    c.instrumentsConfig = s.value("instruments/config").toString();
    c.nucleoRun = s.value("paths/nucleo_run").toString();
    c.pluginDir = s.value("paths/plugins").toString();
    c.nucleoLaunch = s.value("paths/nucleo_launch").toString();
    c.usersGroup = s.value("access/users_group").toString();
    c.dbPrefix = s.value("mariadb/database_prefix", c.dbPrefix).toString();
    if (s.status() != QSettings::NoError) {
        if (error) *error = QStringLiteral("cannot read %1").arg(path);
        return false;
    }
    if (c.storageRoot.isEmpty()) {
        if (error) *error = QStringLiteral("%1: [storage] root is not set (run nucleo --init)").arg(path);
        return false;
    }
    if (c.logsDir.isEmpty() || c.nucleoRun.isEmpty() || c.pluginDir.isEmpty() || c.nucleoLaunch.isEmpty() || c.registrationDirs.isEmpty()) {
        if (error) *error = QStringLiteral("%1: [logs] dir, [paths] nucleo_run, [paths] nucleo_launch, [paths] plugins and [apps] registration_dirs are required").arg(path);
        return false;
    }
    *out = c;
    return true;
}

QString Config::mariaPassword() const
{
    QFile f(mariaPasswordFile);
    if (mariaPasswordFile.isEmpty() || !f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll()).trimmed();
}

}
