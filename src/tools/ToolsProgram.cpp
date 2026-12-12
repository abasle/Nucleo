#include "nucleo/tools/ToolsProgram.h"
#include "nucleo/tools/TaskContext.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"
#include "nucleo/core/Version.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTextStream>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <pwd.h>
#include <unistd.h>

namespace nucleo::tools {

extern std::atomic<bool> gCancelRequested;

namespace {
void onSigterm(int) { gCancelRequested.store(true); }

void printJson(const QJsonObject &o)
{
    const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Compact);
    std::fwrite(b.constData(), 1, size_t(b.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

QList<InputJob> readInputs(const QString &file, QString *error)
{
    QList<InputJob> out;
    if (file.isEmpty())
        return out;
    QJsonObject o;
    if (!readJsonObject(file, &o, error))
        return out;
    for (const auto &v : o.value("parents").toArray()) {
        const QJsonObject p = v.toObject();
        out << InputJob{p.value("job").toString(), p.value("task").toString(), p.value("state").toString(),
                        p.value("folder").toString(), p.value("outputs").toObject()};
    }
    return out;
}

QString errorsText(const QList<ParamError> &errors)
{
    QStringList parts;
    for (const auto &e : errors) parts << e.param + QStringLiteral(": ") + e.message;
    return parts.join(QStringLiteral("; "));
}
} // namespace

ToolsProgram::ToolsProgram(QString appId, QString version) : m_app(std::move(appId)), m_version(std::move(version)) {}

void ToolsProgram::addTask(const TaskFactory &factory)
{
    const auto probe = factory();
    m_tasks.insert(probe->name(), factory);
}

void ToolsProgram::addQuick(const QString &name, QuickHandler handler)
{
    m_quick.insert(name, [h = std::move(handler)](const QuickContext &, const QJsonObject &args, QJsonObject *result, QString *error) {
        return h(args, result, error);
    });
}

void ToolsProgram::addQuick(const QString &name, QuickHandlerEx handler) { m_quick.insert(name, std::move(handler)); }

std::unique_ptr<Task> ToolsProgram::create(const QString &task) const
{
    const auto it = m_tasks.find(task);
    if (it != m_tasks.end()) return (*it)();
    return m_anyTask ? m_anyTask(task) : nullptr;
}

int ToolsProgram::exec(int argc, char **argv)
{
    // A main() that needs a QGuiApplication or QApplication (painting, PDF, offscreen) makes it first;
    // otherwise a QCoreApplication is made here.
    std::unique_ptr<QCoreApplication> own;
    if (!QCoreApplication::instance()) own = std::make_unique<QCoreApplication>(argc, argv);
    QCoreApplication &app = *QCoreApplication::instance();
    app.setApplicationName(m_app + QStringLiteral("-tools"));
    app.setApplicationVersion(m_version);
    std::signal(SIGTERM, onSigterm);

    const QStringList a = app.arguments();
    auto option = [&](const QString &name) {
        const qsizetype i = a.indexOf(name);
        return i >= 0 && i + 1 < a.size() ? a.at(i + 1) : QString();
    };
    const QString cmd = a.value(1);
    if (cmd == QLatin1String("--version")) {
        QTextStream(stdout) << m_app << "-tools " << m_version << " (Nucleo " << NUCLEO_VERSION << ")\n";
        return Success;
    }
    if (cmd == QLatin1String("run") && !option("--job-dir").isEmpty())
        return runJob(option("--job-dir"));
    if (cmd == QLatin1String("validate") && !option("--task").isEmpty())
        return validate(option("--task"), option("--params"), option("--inputs"));
    if (cmd == QLatin1String("quick") && a.size() > 2) {
        // Nucleo sends the arguments on stdin (no size limit); --args <json> is for running it by hand.
        QString argsJson = option("--args");
        if (a.contains(QStringLiteral("--args-stdin"))) {
            QFile in;
            if (!in.open(stdin, QIODevice::ReadOnly)) { printJson({{"error", "cannot read stdin"}}); return InternalError; }
            argsJson = QString::fromUtf8(in.readAll());
        }
        return quick(a.at(2), argsJson, option("--dir"));
    }
    if (cmd == QLatin1String("try") && !option("--task").isEmpty() && !option("--dir").isEmpty())
        return tryTask(option("--task"), option("--params"), option("--dir"), option("--inputs"));
    if (cmd == QLatin1String("describe"))
        return describe();
    QTextStream(stderr) << "usage: " << m_app << "-tools run --job-dir <dir> | validate --task <t> --params <file> [--inputs <file>]"
                        << " | quick <name> (--args <json> | --args-stdin) [--dir <folder>] | try --task <t> --params <file> --dir <new folder> [--inputs <file>]"
                        << " | describe | --version\n";
    return InternalError;
}

int ToolsProgram::describe()
{
    // With --check-software, each task lists its programs and where they were found here.
    const bool check = QCoreApplication::arguments().contains(QStringLiteral("--check-software"));
    QJsonArray tasks, quick;
    for (auto it = m_tasks.cbegin(); it != m_tasks.cend(); ++it) {
        if (!check) { tasks.append(it.key()); continue; }
        QJsonObject progs;
        for (const QString &p : (*it)()->requiredPrograms()) {
            const QString found = QStandardPaths::findExecutable(p);
            progs.insert(p, found.isEmpty() ? QJsonValue() : QJsonValue(found));
        }
        tasks.append(QJsonObject{{"task", it.key()}, {"programs", progs}});
    }
    for (auto it = m_quick.cbegin(); it != m_quick.cend(); ++it) quick.append(it.key());
    printJson({{"app", m_app}, {"version", m_version}, {"nucleo_version", QStringLiteral(NUCLEO_VERSION)},
               {"tasks", tasks}, {"quick", quick}});
    return Success;
}

int ToolsProgram::validate(const QString &taskName, const QString &paramsFile, const QString &inputsFile)
{
    auto task = create(taskName);
    if (!task) {
        printJson({{"ok", false}, {"errors", QJsonArray{QJsonObject{{"param", ""}, {"message", "unknown task " + taskName}}}}});
        return InvalidParams;
    }
    QJsonObject params;
    QString error;
    if (!paramsFile.isEmpty() && !readJsonObject(paramsFile, &params, &error)) {
        printJson({{"ok", false}, {"errors", QJsonArray{QJsonObject{{"param", ""}, {"message", error}}}}});
        return InvalidParams;
    }
    const auto inputs = readInputs(inputsFile, &error);
    QJsonArray errors;
    for (const auto &e : task->validate(params, inputs)) errors.append(e.toJson());
    printJson({{"ok", errors.isEmpty()}, {"errors", errors}});
    return errors.isEmpty() ? Success : InvalidParams;
}

int ToolsProgram::quick(const QString &name, const QString &argsJson, const QString &dir)
{
    const auto it = m_quick.find(name);
    if (it == m_quick.end()) {
        printJson({{"error", "unknown quick request " + name}});
        return TaskFailed;
    }
    QJsonObject args;
    if (!argsJson.isEmpty()) {
        QJsonParseError pe;
        const QJsonDocument d = QJsonDocument::fromJson(argsJson.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !d.isObject()) {
            printJson({{"error", "--args is not a JSON object: " + pe.errorString()}});
            return InvalidParams;
        }
        args = d.object();
    }
    QJsonObject result;
    QString error;
    const struct passwd *pw = getpwuid(getuid());
    QuickContext ctx{dir, qEnvironmentVariable("NUCLEO_APP_CONFIG"), pw ? QString::fromLocal8Bit(pw->pw_name) : QString(),
                     QDir::homePath() + QStringLiteral("/.config/nucleo/") + m_app};
    // Facts the service adds about the request (never sent by a caller: the service removes them first).
    const QJsonObject facts = args.take(QStringLiteral("_nucleo")).toObject();
    if (facts.value("roles").isArray()) {
        ctx.rolesKnown = true;
        for (const auto &r : facts.value("roles").toArray()) ctx.roles << r.toString();
    }
    if (!(*it)(ctx, args, &result, &error)) {
        printJson({{"error", error}});
        return TaskFailed;
    }
    // Table writes go to the service with the answer; it applies them (or refuses them all) before it replies.
    if (!ctx.m_tableOps->isEmpty()) result.insert("_table_writes", *ctx.m_tableOps);
    if (!ctx.m_trainingOps->isEmpty()) result.insert("_training_writes", *ctx.m_trainingOps);
    if (!ctx.m_exampleOps->isEmpty()) result.insert("_ai_examples", *ctx.m_exampleOps);
    printJson(result);
    return Success;
}

// Runs a task by hand in a new folder, without Nucleo (debugging and tests): writes job.json (state
// "running", run id "try-<time>") and params.json there, then does what `run` does. Never touches a
// project or the records.
int ToolsProgram::tryTask(const QString &taskName, const QString &paramsFile, const QString &dirArg, const QString &inputsFile)
{
    const QString dir = QDir(dirArg).absolutePath();
    if (QDir(dir).exists() && !QDir(dir).isEmpty()) {
        QTextStream(stderr) << dir << " exists and is not empty\n";
        return InternalError;
    }
    QJsonObject params;
    QString error;
    if (!paramsFile.isEmpty() && !readJsonObject(paramsFile, &params, &error)) {
        QTextStream(stderr) << error << '\n';
        return InvalidParams;
    }
    const struct passwd *pw = getpwuid(getuid());
    const QJsonObject job{{"schema", 1}, {"app", m_app}, {"user", pw ? QString::fromLocal8Bit(pw->pw_name) : QString()},
                          {"project", "try"}, {"job", QFileInfo(dir).fileName()}, {"task", taskName}, {"title", taskName},
                          {"state", "running"}, {"attempt", 1}, {"run_id", QStringLiteral("try-") + isoNow()}};
    if (!QDir().mkpath(dir) || !writeJsonAtomic(dir + QStringLiteral("/job.json"), job, &error)
        || !writeJsonAtomic(dir + QLatin1Char('/') + QLatin1String(jobfile::kParams), params, &error)) {
        QTextStream(stderr) << error << '\n';
        return InternalError;
    }
    if (!inputsFile.isEmpty() && !QFile::copy(inputsFile, dir + QLatin1Char('/') + QLatin1String(jobfile::kInputs))) {
        QTextStream(stderr) << "cannot copy " << inputsFile << '\n';
        return InternalError;
    }
    const int code = runJob(dir);
    QTextStream(stdout) << "exit " << code << "; see " << dir << "/task.log and outputs.json\n";
    return code;
}

void ToolsProgram::writeEnvironment(const QString &jobDir, const QString &task)
{
    const struct passwd *pw = getpwuid(getuid());
    QString text;
    QTextStream s(&text);
    s << "time: " << displayStampNow() << '\n'
      << "host: " << QSysInfo::machineHostName() << '\n'
      << "user: " << (pw ? pw->pw_name : "?") << " uid=" << getuid() << " gid=" << getgid() << '\n'
      << "os: " << QSysInfo::prettyProductName() << " kernel " << QSysInfo::kernelVersion() << '\n'
      << "app: " << m_app << " tools " << m_version << '\n'
      << "task: " << task << '\n'
      << "nucleo: " << NUCLEO_VERSION << '\n'
      << "qt: " << qVersion() << '\n'
      << "program: " << QCoreApplication::applicationFilePath() << '\n'
      << "working_dir: " << QDir::currentPath() << '\n'
      << "environment:\n";
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    QStringList keys = env.keys();
    keys.sort();
    for (const QString &k : keys)
        if (k.startsWith(QLatin1String("SLURM_")) || k == QLatin1String("PATH") || k == QLatin1String("LD_LIBRARY_PATH")
            || k == QLatin1String("LOADEDMODULES") || k == QLatin1String("CUDA_VISIBLE_DEVICES")
            || k == QLatin1String("OMP_NUM_THREADS") || k == QLatin1String("HOME") || k == QLatin1String("LANG"))
            s << "  " << k << '=' << env.value(k) << '\n';
    s.flush();
    QFile::remove(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kEnvironment));
    appendText(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kEnvironment), text, nullptr);
}

int ToolsProgram::runJob(const QString &jobDirArg)
{
    const QString jobDir = QDir(jobDirArg).absolutePath();
    QDir::setCurrent(jobDir);
    DebugLog debug(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kDebugLog));
    TaskLog log(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTaskLog), &debug);

    QJsonObject job, params;
    QString error;
    if (!readJsonObject(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kJob), &job, &error)
        || !readJsonObject(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kParams), &params, &error)) {
        log.error(error);
        return InternalError;
    }
    const QString taskName = job.value("task").toString();
    const QString runId = job.value("run_id").toString();
    writeEnvironment(jobDir, taskName);
    const auto inputs = readInputs(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kInputs), &error);

    log.info(QStringLiteral("%1 — %2 %3, %4-tools %5, Nucleo %6")
                 .arg(taskName, job.value("project").toString(), job.value("job").toString(), m_app, m_version,
                      QStringLiteral(NUCLEO_VERSION)));
    QElapsedTimer timer;
    timer.start();
    auto footer = [&](const QString &result) {
        log.info(QStringLiteral("%1 — finished in %2 s (%3)").arg(taskName).arg(timer.elapsed() / 1000.0, 0, 'f', 1).arg(result));
    };

    auto task = create(taskName);
    if (!task) {
        log.error(QStringLiteral("this tools program has no task %1").arg(taskName));
        footer(QStringLiteral("internal error"));
        return InternalError;
    }
    QStringList missing;
    for (const QString &prog : task->requiredPrograms())
        if (QStandardPaths::findExecutable(prog).isEmpty())
            missing << prog;
    if (!missing.isEmpty()) {
        log.error(QStringLiteral("programs not found on %1: %2 (PATH=%3)")
                      .arg(QSysInfo::machineHostName(), missing.join(QStringLiteral(", ")), qEnvironmentVariable("PATH")));
        footer(QStringLiteral("missing software"));
        return TaskFailed;
    }
    const auto errors = task->validate(params, inputs);
    if (!errors.isEmpty()) {
        log.error(QStringLiteral("invalid parameters: %1").arg(errorsText(errors)));
        footer(QStringLiteral("invalid parameters"));
        return InvalidParams;
    }
    TaskContext ctx(jobDir, runId, params, inputs);
    int code = InternalError;
    try {
        code = task->run(ctx);
    } catch (const std::exception &e) {
        log.error(QStringLiteral("exception: %1").arg(QString::fromLocal8Bit(e.what())));
        code = InternalError;
    }
    ctx.endPhases();
    ctx.closeTables();
    QJsonObject outputs = ctx.outputsJson(code);
    outputs.insert("tools_version", m_version);
    if (!writeJsonAtomic(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kOutputs), outputs, &error)) {
        log.error(error);
        code = InternalError;
    }
    footer(code == Success ? QStringLiteral("succeeded")
           : TaskContext::isCancelRequested() ? QStringLiteral("cancelled")
                                              : QStringLiteral("failed, exit %1").arg(code));
    return code;
}

}
