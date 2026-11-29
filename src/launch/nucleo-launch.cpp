// nucleo-launch: the only way the Nucleo service starts anything as another user (design §16 Q1).
// The service runs `sudo -n -u <user> nucleo-launch <subcommand> ...`; this program, now running as
// <user>, accepts only these subcommands, checks every path against <storage root>/<user>/, takes
// programs only from root-owned configuration and registration files, builds the command and
// environment itself, and execs it:
//   mkdir     --path <dir>                     create folders under <root>/<user>/ (with ACLs for the service)
//   run-local --job-dir <dir>                  nucleo-run -- <tools> run (own process group)
//   validate  --job-dir <dir>                  <tools> validate
//   sbatch    --job-dir <dir>                  writes slurm_script.sh, then sbatch --parsable
//   scancel   --job-dir <dir>                  scancel <the job's SLURM id>
//   signal    --job-dir <dir> --sig TERM|KILL|STOP|CONT   to the job's process group
//   quick     --app <a> --name <n> [--dir <project or job folder>]    (the arguments, JSON, on stdin)
//   read-file --app <a> --root <name> --path <relative path>   a file under one of the app's file_roots, to stdout
// Exit code 126: refused (reason on stderr).
#include "Config.h"
#include "Launcher.h"

#include "nucleo/core/Commands.h"
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTextStream>
#include <csignal>
#include <cstdlib>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace nucleo;

namespace {
[[noreturn]] void refuse(const QString &why)
{
    QTextStream(stderr) << "nucleo-launch: " << why << '\n';
    std::exit(126);
}

QString option(const QStringList &a, const QString &name)
{
    const qsizetype i = a.indexOf(name);
    return i >= 0 && i + 1 < a.size() ? a.at(i + 1) : QString();
}

[[noreturn]] void execWith(const QStringList &cmd, const QProcessEnvironment &env, const QString &dir)
{
    if (!dir.isEmpty() && ::chdir(QFile::encodeName(dir).constData()) != 0)
        refuse(QStringLiteral("cannot enter %1").arg(dir));
    std::vector<QByteArray> store;
    std::vector<char *> argv, envp;
    for (const QString &c : cmd) store.push_back(QFile::encodeName(c));
    for (auto &s : store) argv.push_back(s.data());
    argv.push_back(nullptr);
    std::vector<QByteArray> envStore;
    for (const QString &k : env.keys()) envStore.push_back((k + QLatin1Char('=') + env.value(k)).toLocal8Bit());
    for (auto &s : envStore) envp.push_back(s.data());
    envp.push_back(nullptr);
    if (cmd.first().contains(QLatin1Char('/')))
        ::execve(argv[0], argv.data(), envp.data());
    else
        ::execvpe(argv[0], argv.data(), envp.data());
    refuse(QStringLiteral("cannot run %1: %2").arg(cmd.first(), QString::fromLocal8Bit(strerror(errno))));
}

struct Me { QString user; QString home; uid_t uid; };

Me me()
{
    const struct passwd *pw = getpwuid(getuid());
    if (!pw) refuse(QStringLiteral("unknown uid %1").arg(getuid()));
    return {QString::fromLocal8Bit(pw->pw_name), QString::fromLocal8Bit(pw->pw_dir), getuid()};
}

// <dir> must be <root>/<me> or inside it, after resolving symlinks.
bool insideUserRoot(const Config &c, const Me &m, const QString &dir, bool allowRootItself)
{
    const QString userRoot = QDir::cleanPath(c.storageRoot + QLatin1Char('/') + m.user);
    const QString canonical = QFileInfo(dir).canonicalFilePath();
    const QString canonicalRoot = QFileInfo(userRoot).canonicalFilePath();
    if (canonical.isEmpty() || canonicalRoot.isEmpty()) return false;
    return canonical.startsWith(canonicalRoot + QLatin1Char('/')) || (allowRootItself && canonical == canonicalRoot);
}

struct JobCtx { Job job; Registration reg; QString dir; };

JobCtx loadJob(const Config &c, const Me &m, const QString &dirArg)
{
    if (dirArg.isEmpty()) refuse(QStringLiteral("--job-dir is required"));
    if (!insideUserRoot(c, m, dirArg, false)) refuse(QStringLiteral("%1 is not inside %2/%3").arg(dirArg, c.storageRoot, m.user));
    JobCtx x;
    x.dir = QFileInfo(dirArg).canonicalFilePath();
    QJsonObject o;
    QString e;
    if (!readJsonObject(x.dir + QStringLiteral("/job.json"), &o, &e) || !Job::fromJson(o, &x.job, &e)) refuse(e);
    if (x.job.user != m.user) refuse(QStringLiteral("job.json belongs to %1, not %2").arg(x.job.user, m.user));
    bool found = false;
    for (const QString &d : c.registrationDirs) {
        const QString f = d + QLatin1Char('/') + x.job.app + QStringLiteral(".json");
        if (QFileInfo::exists(f)) {
            if (!Registration::load(f, &x.reg, &e)) refuse(e);
            found = x.reg.app == x.job.app;
            break;
        }
    }
    if (!found) refuse(QStringLiteral("app %1 is not registered").arg(x.job.app));
    return x;
}

int mkdirs(const Config &c, const Me &m, const QString &path)
{
    const QString userRoot = QDir::cleanPath(c.storageRoot + QLatin1Char('/') + m.user);
    const QString target = QDir::cleanPath(path);
    if (target != userRoot && !target.startsWith(userRoot + QLatin1Char('/')))
        refuse(QStringLiteral("%1 is not inside %2").arg(path, userRoot));
    if (target.split(QLatin1Char('/')).contains(QStringLiteral("..")))
        refuse(QStringLiteral("%1 contains ..").arg(path));
    // The service account (the sudo caller) gets rwx and a default ACL on every folder created here;
    // the owning group and others get nothing (user folders are private; namlb's access comes from
    // the default ACL on the storage root).
    const QByteArray sudoUid = qgetenv("SUDO_UID");
    QStringList todo;
    for (QString d = target; d.size() >= userRoot.size(); d = QFileInfo(d).path()) {
        if (QFileInfo::exists(d)) break;
        todo.prepend(d);
    }
    ::umask(007);
    for (const QString &d : std::as_const(todo)) {
        if (::mkdir(QFile::encodeName(d).constData(), 0770) != 0 && errno != EEXIST)
            refuse(QStringLiteral("cannot create %1: %2").arg(d, QString::fromLocal8Bit(strerror(errno))));
        if (!sudoUid.isEmpty()) {
            const QString acl = QStringLiteral("u:%1:rwx,d:u:%1:rwx,d:u:%2:rwx,g::---,d:g::---,o::---,d:o::---")
                                    .arg(QString::fromLatin1(sudoUid)).arg(m.uid);
            QProcess p;
            p.start(QStringLiteral("setfacl"), {QStringLiteral("-m"), acl, d});
            if (!p.waitForFinished(10000) || p.exitCode() != 0)
                refuse(QStringLiteral("setfacl on %1 failed: %2").arg(d, QString::fromLocal8Bit(p.readAllStandardError()).trimmed()));
        }
    }
    if (!insideUserRoot(c, m, target, true)) refuse(QStringLiteral("%1 resolves outside %2").arg(path, userRoot));
    return 0;
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    // The configuration is root-owned; another one is accepted only when not run through sudo (tests).
    QString configPath = QStringLiteral(NUCLEO_LAUNCH_DEFAULT_CONFIG);
    if (qEnvironmentVariableIsEmpty("SUDO_UID") && !qEnvironmentVariableIsEmpty("NUCLEO_LAUNCH_CONFIG"))
        configPath = qEnvironmentVariable("NUCLEO_LAUNCH_CONFIG");
    Config c;
    QString e;
    if (!Config::load(configPath, &c, &e)) refuse(e);
    const Me m = me();
    const QString cmd = a.value(1);

    if (cmd == QLatin1String("mkdir"))
        return mkdirs(c, m, option(a, QStringLiteral("--path")));

    auto loadApp = [&](const QString &appId) {
        Registration reg;
        bool found = false;
        for (const QString &d : c.registrationDirs) {
            const QString f = d + QLatin1Char('/') + appId + QStringLiteral(".json");
            if (isSafePathPart(appId) && QFileInfo::exists(f)) { found = Registration::load(f, &reg, &e) && reg.app == appId; break; }
        }
        if (!found) refuse(QStringLiteral("app %1 is not registered").arg(appId));
        return reg;
    };
    if (cmd == QLatin1String("quick")) {
        const QString appId = option(a, QStringLiteral("--app")), name = option(a, QStringLiteral("--name"));
        const Registration reg = loadApp(appId);
        if (!reg.quickRequests.contains(name)) refuse(QStringLiteral("%1 has no quick request %2").arg(appId, name));
        QStringList args{QStringLiteral("quick"), name, QStringLiteral("--args-stdin")}; // stdin goes through exec
        QString workDir = QDir::tempPath();
        if (const QString dir = option(a, QStringLiteral("--dir")); !dir.isEmpty()) {
            // A project or job folder of this user: the quick request runs there and may write app files.
            if (!insideUserRoot(c, m, dir, false)) refuse(QStringLiteral("%1 is not inside %2/%3").arg(dir, c.storageRoot, m.user));
            workDir = QFileInfo(dir).canonicalFilePath();
            args << QStringLiteral("--dir") << workDir;
        }
        execWith(toolsCommand(reg, args), toolsEnvironment(m.user, m.home, reg, Execution{}), workDir);
    }
    if (cmd == QLatin1String("read-file")) {
        const Registration reg = loadApp(option(a, QStringLiteral("--app")));
        const QString root = reg.fileRoots.value(option(a, QStringLiteral("--root")));
        const QString rel = option(a, QStringLiteral("--path"));
        if (root.isEmpty()) refuse(QStringLiteral("%1 has no file root %2").arg(reg.app, option(a, QStringLiteral("--root"))));
        const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
        const QString target = QFileInfo(root + QLatin1Char('/') + rel).canonicalFilePath();
        if (rel.isEmpty() || canonicalRoot.isEmpty() || target.isEmpty() || !target.startsWith(canonicalRoot + QLatin1Char('/'))
            || !QFileInfo(target).isFile())
            refuse(QStringLiteral("no file %1 under %2").arg(rel, root));
        QFile f(target);
        if (!f.open(QIODevice::ReadOnly)) refuse(QStringLiteral("%1 cannot be read by %2").arg(target, m.user));
        QFile out;
        if (!out.open(stdout, QIODevice::WriteOnly)) refuse(QStringLiteral("no stdout"));
        while (!f.atEnd()) {
            const QByteArray chunk = f.read(1 << 20);
            if (out.write(chunk) != chunk.size()) return 1;
        }
        return 0;
    }

    const JobCtx x = loadJob(c, m, option(a, QStringLiteral("--job-dir")));
    const QProcessEnvironment env = toolsEnvironment(m.user, m.home, x.reg, x.job.execution);
    if (cmd == QLatin1String("run-local")) {
        ::setpgid(0, 0); // own process group: cancel and pause reach every child
        execWith(wrappedRunCommand(c.nucleoRun, x.reg, x.dir), env, x.dir);
    }
    if (cmd == QLatin1String("validate"))
        execWith(toolsCommand(x.reg, {QStringLiteral("validate"), QStringLiteral("--task"), x.job.task, QStringLiteral("--params"),
                  x.dir + QStringLiteral("/params.json"), QStringLiteral("--inputs"), x.dir + QStringLiteral("/inputs.json")}), env, x.dir);
    if (cmd == QLatin1String("sbatch")) {
        const QString script = x.dir + QLatin1Char('/') + QLatin1String(jobfile::kSlurmScript);
        QFile::remove(script);
        if (!appendText(script, slurmScript(x.job, x.reg, x.dir, c.nucleoRun), &e)) refuse(e);
        execWith({QStringLiteral("sbatch"), QStringLiteral("--parsable"), script}, env, x.dir);
    }
    if (cmd == QLatin1String("scancel")) {
        if (x.job.execution.slurmJobId.isEmpty()) refuse(QStringLiteral("%1 has no SLURM job").arg(x.job.name));
        execWith({QStringLiteral("scancel"), x.job.execution.slurmJobId}, env, x.dir);
    }
    if (cmd == QLatin1String("signal")) {
        static const QHash<QString, int> sigs{{"TERM", SIGTERM}, {"KILL", SIGKILL}, {"STOP", SIGSTOP}, {"CONT", SIGCONT}};
        const QString sig = option(a, QStringLiteral("--sig"));
        const pid_t pgid = pid_t(x.job.local.pid);
        if (!sigs.contains(sig) || pgid <= 1) refuse(QStringLiteral("bad signal %1 or no process for %2").arg(sig, x.job.name));
        if (!processAlive(pgid, x.job.local.pidStartTime)) return 0; // already gone (or the pid was reused)
        struct stat st;
        if (::stat(QStringLiteral("/proc/%1").arg(pgid).toLocal8Bit().constData(), &st) != 0) return 0;
        if (st.st_uid != m.uid) refuse(QStringLiteral("process %1 is not %2's").arg(pgid).arg(m.user));
        return ::kill(-pgid, sigs.value(sig)) == 0 || errno == ESRCH ? 0 : 1;
    }
    refuse(QStringLiteral("unknown subcommand '%1'").arg(cmd));
}
