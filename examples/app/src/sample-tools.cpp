// sample-tools: the tools program of the sample app (docs/tools-guide.md).
//   task "main"   the project's main job: writes session.json in its folder and succeeds at once
//   task "work"   a job behind the scenes: n steps, one live point each, result.txt, a result value
//   quick "where"   where and as whom a quick request runs; with a folder it may write app files there
//   quick "options" options for a checklist (options_from): the jobs of the project it is given
#include <nucleo/tools/TaskContext.h>
#include <nucleo/tools/ToolsProgram.h>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>

using namespace nucleo::tools;

class MainTask : public Task {
public:
    QString name() const override { return QStringLiteral("main"); }
    int run(TaskContext &ctx) override
    {
        QFile f(ctx.jobDir() + QStringLiteral("/session.json"));
        if (!f.open(QIODevice::WriteOnly)) { ctx.log().error(QStringLiteral("cannot write session.json")); return 1; }
        f.write(QJsonDocument(QJsonObject{{"label", ctx.paramString("label")}}).toJson());
        ctx.addOutputFile(QStringLiteral("session.json"), QStringLiteral("session"));
        ctx.log().info(QStringLiteral("session %1 ready").arg(ctx.paramString("label")));
        return 0;
    }
};

class WorkTask : public Task {
public:
    QString name() const override { return QStringLiteral("work"); }
    int run(TaskContext &ctx) override
    {
        const int n = ctx.paramInt("n");
        // Set by setup.sh (registration environment.source) and the app configuration (registration config).
        ctx.log().info(QStringLiteral("SAMPLE_SETUP=%1; %2").arg(qEnvironmentVariable("SAMPLE_SETUP"),
                                                                 ctx.appConfig().value("greeting").toString()));
        ctx.phase(QStringLiteral("steps"));
        for (int i = 1; i <= n; ++i) {
            if (TaskContext::isCancelRequested()) return 1;
            QThread::msleep(ulong(ctx.paramInt("delay_ms")));
            if (const int mb = ctx.paramInt("write_mb"); mb > 0) { // I/O, measured by nucleo-run into io.json
                QFile data(ctx.jobDir() + QStringLiteral("/data.bin"));
                if (data.open(QIODevice::Append)) { data.write(QByteArray(mb * 1024 * 1024, 'x')); data.flush(); }
            }
            ctx.live(QStringLiteral("point"), {{"x", i}, {"y", i * i}});
            ctx.progress(double(i) / n, QStringLiteral("step %1/%2").arg(i).arg(n));
        }
        ctx.addTableRow(QStringLiteral("steps"), {{"n", n}});
        QFile f(ctx.jobDir() + QStringLiteral("/result.txt"));
        if (!f.open(QIODevice::WriteOnly)) return 1;
        f.write(QByteArray::number(n * n) + '\n');
        ctx.addOutputFile(QStringLiteral("result.txt"), QStringLiteral("text"));
        ctx.setResult(QStringLiteral("square"), n * n);
        ctx.setResult(QStringLiteral("setup"), qEnvironmentVariable("SAMPLE_SETUP"));
        ctx.setResult(QStringLiteral("greeting"), ctx.appConfig().value("greeting"));
        return 0;
    }
};

int main(int argc, char **argv)
{
    ToolsProgram program(QStringLiteral("sample"), QStringLiteral("1.0.0"));
    program.addTask([] { return std::make_unique<MainTask>(); });
    program.addTask([] { return std::make_unique<WorkTask>(); });
    program.addQuick(QStringLiteral("where"), [](const QuickContext &ctx, const QJsonObject &args, QJsonObject *result, QString *error) {
        if (!args.value("note").toString().isEmpty()) {
            if (ctx.dir.isEmpty()) { *error = QStringLiteral("a note needs a project or job folder"); return false; }
            QFile f(ctx.dir + QStringLiteral("/sample-note.json"));
            if (!f.open(QIODevice::WriteOnly)) { *error = QStringLiteral("cannot write in %1").arg(ctx.dir); return false; }
            f.write(QJsonDocument(QJsonObject{{"note", args.value("note")}}).toJson());
        }
        *result = {{"dir", ctx.dir}, {"cwd", QDir::currentPath()}, {"user", ctx.user}, {"config", ctx.appConfig},
                   {"setup", qEnvironmentVariable("SAMPLE_SETUP")}};
        return true;
    });
    program.addQuick(QStringLiteral("options"), [](const QuickContext &ctx, const QJsonObject &, QJsonObject *result, QString *) {
        QJsonArray options;
        if (!ctx.dir.isEmpty())
            for (const QString &j : QDir(ctx.dir).entryList({QStringLiteral("J*")}, QDir::Dirs, QDir::Name))
                options.append(QJsonObject{{"label", j}, {"value", j}});
        *result = {{"options", options}};
        return true;
    });
    // Names may contain dots; answers may be large (one JSON line on stdout).
    program.addQuick(QStringLiteral("rows.list"), [](const QJsonObject &args, QJsonObject *result, QString *) {
        QJsonArray rows;
        for (int i = 0; i < args.value("count").toInt(10); ++i)
            rows.append(QJsonObject{{"id", i}, {"name", QStringLiteral("row %1 with some text to make it longer").arg(i)}});
        *result = {{"rows", rows}};
        return true;
    });
    return program.exec(argc, argv);
}
