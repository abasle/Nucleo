// Test tools program for the AI training-data store (tests/training_test.py): quick request "mark" returns the
// training writes it is given (and "fail" makes it fail); task "export" writes images into its job folder and its
// training.jsonl lines through TaskContext::trainingWrite.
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
        for (const auto &l : spec.value("lines").toArray()) ctx.trainingWrite(l.toObject());
        return spec.value("fail").toBool() ? 1 : 0;
    }
};

int main(int argc, char **argv)
{
    ToolsProgram program(QStringLiteral("traintest"), QStringLiteral("1.0.0"));
    program.addQuick(QStringLiteral("mark"), [](const QuickContext &ctx, const QJsonObject &args, QJsonObject *out, QString *) {
        for (const auto &w : args.value("writes").toArray()) ctx.trainingWrite(w.toObject());
        *out = {{"marked", true}};
        return true;
    });
    program.addTask([] { return std::make_unique<ExportTask>(); });
    return program.exec(argc, argv);
}
