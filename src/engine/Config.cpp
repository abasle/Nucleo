#include "Config.h"

#include "nucleo/core/Paths.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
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
    c.projectParents = list(s, "storage/project_parents");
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
    c.admins = list(s, "access/admins");
    c.clientsFile = s.value("access/clients_file").toString();
    c.instrumentsDir = s.value("instruments/dir").toString();
    c.nucleoRun = s.value("paths/nucleo_run").toString();
    c.pluginDir = s.value("paths/plugins").toString();
    c.nucleoLaunch = s.value("paths/nucleo_launch").toString();
    c.usersGroup = s.value("access/users_group").toString();
    c.dbPrefix = s.value("mariadb/database_prefix", c.dbPrefix).toString();
    c.aiEndpoint = s.value("ai/endpoint").toString();
    c.aiTokenFile = s.value("ai/token_file").toString();
    c.aiAllowedHosts = list(s, "ai/allowed_hosts");
    c.aiMaxJobs = s.value("ai/max_jobs", c.aiMaxJobs).toInt();
    c.aiWaitS = s.value("ai/wait_s", c.aiWaitS).toInt();
    c.aiMaxCallMb = s.value("ai/max_call_mb", c.aiMaxCallMb).toInt();
    c.aiExampleMaxMb = s.value("ai/example_max_mb", c.aiExampleMaxMb).toInt();
    c.aiExampleQueueMax = s.value("ai/example_queue_max", c.aiExampleQueueMax).toInt();
    c.trainingRoot = s.value("training/root").toString();
    c.trainingReviewers = list(s, "training/reviewers");
    c.trainingMaxImageMb = s.value("training/max_image_mb", c.trainingMaxImageMb).toLongLong();
    if (s.status() != QSettings::NoError) {
        if (error) *error = QStringLiteral("cannot read %1").arg(path);
        return false;
    }
    if (c.storageRoot.isEmpty()) {
        if (error) *error = QStringLiteral("%1: [storage] root is not set (run nucleo --init)").arg(path);
        return false;
    }
    for (const char *removed : {"logs/dir", "instruments/config"}) {
        if (s.contains(QLatin1String(removed))) {
            if (error) *error = QStringLiteral("%1: [%2 was removed: Nucleo's data goes under [storage] root (<root>/.nucleo/logs, "
                                               "<root>/.nucleo/instruments); instruments are registered in [instruments] dir (docs/install.md §4)")
                                    .arg(path, QString::fromLatin1(removed).replace(QLatin1Char('/'), QStringLiteral("] ")));
            return false;
        }
    }
    if (!loadTableTargets(path, &c, error)) return false;
    c.deriveFromRoot();
    if (c.nucleoRun.isEmpty() || c.pluginDir.isEmpty() || c.nucleoLaunch.isEmpty() || c.registrationDirs.isEmpty()) {
        if (error) *error = QStringLiteral("%1: [paths] nucleo_run, [paths] nucleo_launch, [paths] plugins and [apps] registration_dirs are required").arg(path);
        return false;
    }
    *out = c;
    return true;
}

bool Config::loadTableTargets(const QString &path, Config *c, QString *error)
{
    QSettings s(path, QSettings::IniFormat);
    if (s.status() != QSettings::NoError) {
        if (error) *error = QStringLiteral("cannot read %1").arg(path);
        return false;
    }
    c->tableInputMaxMb = s.value("tables/input_max_mb", c->tableInputMaxMb).toLongLong();
    for (const QString &g : s.childGroups()) {
        if (!g.startsWith(QLatin1String("table_target."))) continue;
        TableTarget t;
        t.name = g.mid(int(qstrlen("table_target.")));
        t.loginFile = s.value(g + QStringLiteral("/login_file")).toString();
        t.apps = list(s, g + QStringLiteral("/apps"));
        t.users = list(s, g + QStringLiteral("/users"));
        if (t.name.isEmpty() || t.loginFile.isEmpty() || t.apps.isEmpty()) {
            if (error) *error = QStringLiteral("%1: [%2] needs login_file and apps").arg(path, g);
            return false;
        }
        c->tableTargets.insert(t.name, t);
    }
    for (const QString &g : s.childGroups()) {
        if (!g.startsWith(QLatin1String("service_source."))) continue;
        ServiceSource src;
        src.name = g.mid(int(qstrlen("service_source.")));
        src.url = s.value(g + QStringLiteral("/url")).toString();
        src.tokenFile = s.value(g + QStringLiteral("/token_file")).toString();
        src.apps = list(s, g + QStringLiteral("/apps"));
        if (src.name.isEmpty() || !(src.url.startsWith(QLatin1String("http://")) || src.url.startsWith(QLatin1String("https://")))
            || src.tokenFile.isEmpty() || src.apps.isEmpty()) {
            if (error) *error = QStringLiteral("%1: [%2] needs url (http or https), token_file and apps").arg(path, g);
            return false;
        }
        c->serviceSources.insert(src.name, src);
    }
    for (const QString &g : s.childGroups()) {
        if (!g.startsWith(QLatin1String("watch."))) continue;
        WatchConfig w;
        w.name = g.mid(int(qstrlen("watch.")));
        w.app = s.value(g + QStringLiteral("/app")).toString();
        w.quick = s.value(g + QStringLiteral("/quick")).toString();
        w.user = s.value(g + QStringLiteral("/user")).toString();
        w.key = s.value(g + QStringLiteral("/key")).toString();
        w.everyS = s.value(g + QStringLiteral("/every_s"), w.everyS).toInt();
        w.url = s.value(g + QStringLiteral("/url")).toString();
        w.tokenFile = s.value(g + QStringLiteral("/token_file")).toString();
        w.retryHours = s.value(g + QStringLiteral("/retry_hours"), w.retryHours).toInt();
        static const QRegularExpression nameRe(QStringLiteral("^[a-z0-9_]+$"));
        if (!nameRe.match(w.name).hasMatch() || w.app.isEmpty() || w.quick.isEmpty() || w.user.isEmpty() || w.key.isEmpty()
            || !(w.url.startsWith(QLatin1String("http://")) || w.url.startsWith(QLatin1String("https://"))) || w.tokenFile.isEmpty()
            || w.everyS < 10 || w.retryHours < 1) {
            if (error) *error = QStringLiteral("%1: [%2] needs a name of a-z 0-9 _, app, quick, user, key, url (http or https), "
                                               "token_file, every_s >= 10 and retry_hours >= 1").arg(path, g);
            return false;
        }
        c->watches.insert(w.name, w);
    }
    return true;
}

void Config::deriveFromRoot()
{
    const StorageLayout layout(storageRoot);
    logsDir = layout.dataDir() + QStringLiteral("/logs");
    instrumentsDataDir = layout.dataDir() + QStringLiteral("/instruments");
    aiDataDir = layout.dataDir() + QStringLiteral("/ai");
    aiExamplesDir = layout.dataDir() + QStringLiteral("/ai-examples");
    watchesDir = layout.dataDir() + QStringLiteral("/watches");
}

QString Config::mariaPassword() const
{
    QFile f(mariaPasswordFile);
    if (mariaPasswordFile.isEmpty() || !f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll()).trimmed();
}

}
