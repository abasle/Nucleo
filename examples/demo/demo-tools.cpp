// demo-tools: test tools program for Nucleo (task "count", quick request "hello").
#include "nucleo/tools/TaskContext.h"
#include "nucleo/tools/ToolsProgram.h"

#include <QDir>
#include <QFile>
#include <QSysInfo>
#include <QThread>
#include <unistd.h>
#include <pwd.h>
#include "nucleo/core/Version.h"

using namespace nucleo;
using namespace nucleo::tools;

class CountTask : public Task {
public:
    QString name() const override { return QStringLiteral("count"); }
    QStringList requiredPrograms() const override { return {QStringLiteral("hostname")}; }

    QList<ParamError> validate(const QJsonObject &params, const QList<InputJob> &inputs) const override
    {
        const QString source = params.value("source_job").toString();
        if (!source.isEmpty()) {
            bool found = false;
            for (const auto &i : inputs) found = found || i.job == source;
            if (!found) return {ParamError{"source_job", QStringLiteral("%1 is not in inputs.json").arg(source)}};
        }
        return {};
    }

    int run(TaskContext &ctx) override
    {
        const int n = ctx.params().value("n").toInt(10);
        const int delay = ctx.params().value("delay_ms").toInt(100);
        int start = 0;
        if (const InputJob *src = ctx.input(ctx.params().value("source_job").toString())) {
            start = src->outputs.value("results").toObject().value("count").toInt();
            ctx.log().info(QStringLiteral("continuing from %1 (%2)").arg(start).arg(src->job));
        }
        ctx.phase(QStringLiteral("count"));
        ctx.runCommand(QStringLiteral("hostname"), {});
        for (int i = 1; i <= n; ++i) {
            if (TaskContext::isCancelRequested()) {
                ctx.log().warning(QStringLiteral("cancelled at %1").arg(i));
                return 1;
            }
            QThread::msleep(ulong(delay));
            ctx.progress(double(i) / n, QStringLiteral("step %1/%2").arg(i).arg(n));
            ctx.live(QStringLiteral("step"), {{"i", i}});
            if (i % 5 == 0) ctx.debug().d(QStringLiteral("step %1").arg(i));
            std::printf("step %d\n", i);
            std::fflush(stdout);
        }
        ctx.phase(QStringLiteral("write"));
        QFile f(ctx.jobDir() + QStringLiteral("/count.txt"));
        if (!f.open(QIODevice::WriteOnly)) {
            ctx.log().error(QStringLiteral("cannot write count.txt"));
            return 1;
        }
        f.write(QByteArray::number(start + n) + '\n');
        ctx.addOutputFile(QStringLiteral("count.txt"), QStringLiteral("text"));
        ctx.setResult(QStringLiteral("count"), start + n);
        ctx.log().info(QStringLiteral("counted to %1").arg(start + n));
        if (ctx.params().value("fail").toBool()) {
            std::fprintf(stderr, "failing on purpose\n");
            ctx.log().error(QStringLiteral("failing on purpose (parameter fail)"));
            return 1;
        }
        return 0;
    }
};

// Created by Nucleo as a follow_up of each successful count (draft, interactive).
class SummaryTask : public Task {
public:
    QString name() const override { return QStringLiteral("summary"); }
    int run(TaskContext &ctx) override
    {
        const InputJob *src = ctx.input(ctx.params().value("source_job").toString());
        if (!src) { ctx.log().error(QStringLiteral("no source job in inputs.json")); return 1; }
        const int count = src->outputs.value("results").toObject().value("count").toInt();
        ctx.setResult(QStringLiteral("count"), count);
        ctx.log().info(QStringLiteral("%1 counted to %2").arg(src->job).arg(count));
        return 0;
    }
};

int main(int argc, char **argv)
{
    ToolsProgram program(QStringLiteral("demo"), QStringLiteral(NUCLEO_VERSION));
    program.addTask([] { return std::make_unique<CountTask>(); });
    program.addTask([] { return std::make_unique<SummaryTask>(); });
    program.addQuick(QStringLiteral("hello"), [](const QJsonObject &args, QJsonObject *result, QString *error) {
        const QString name = args.value("name").toString();
        if (name.isEmpty()) { *error = QStringLiteral("args.name is required"); return false; }
        const struct passwd *pw = getpwuid(getuid());
        *result = {{"hello", name}, {"host", QSysInfo::machineHostName()}, {"user", pw ? pw->pw_name : "?"}, {"cwd", QDir::currentPath()}};
        return true;
    });
    return program.exec(argc, argv);
}
