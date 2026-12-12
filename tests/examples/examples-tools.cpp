// Test tools program for the AI examples relay (tests/ai_examples_test.py): quick request "send" returns the
// examples it is given; task "export" writes files into its job folder and one ai_examples.jsonl line per example
// through TaskContext::aiExample.
#include "nucleo/tools/TaskContext.h"
#include "nucleo/tools/ToolsProgram.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

using namespace nucleo;
using namespace nucleo::tools;

class ExportTask : public Task {
public:
    QString name() const override { return QStringLiteral("export"); }
    int run(TaskContext &ctx) override
    {
        const QJsonObject spec = QJsonDocument::fromJson(ctx.paramString("spec").toUtf8()).object();
        const QJsonObject files = spec.value("files").toObject();
        for (auto it = files.begin(); it != files.end(); ++it) {
            QFile f(ctx.jobDir() + QLatin1Char('/') + it.key());
            if (!f.open(QIODevice::WriteOnly)) return 1;
            f.write(QByteArray::fromBase64(it.value().toString().toLatin1()));
        }
        for (const auto &l : spec.value("examples").toArray()) ctx.aiExample(l.toObject());
        return 0;
    }
};

int main(int argc, char **argv)
{
    ToolsProgram program(QStringLiteral("examplestest"), QStringLiteral("1.0.0"));
    program.addQuick(QStringLiteral("send"), [](const QuickContext &ctx, const QJsonObject &args, QJsonObject *out, QString *) {
        for (const auto &e : args.value("examples").toArray()) ctx.aiExample(e.toObject());
        *out = {{"sent", true}};
        return true;
    });
    program.addTask([] { return std::make_unique<ExportTask>(); });
    return program.exec(argc, argv);
}
