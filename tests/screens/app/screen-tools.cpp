// Test tools program for screens (tests/screens_test.py): quick requests answered as a screen expects
// (ScreenAnswer), one not offered by any screen, and a task.
#include "nucleo/tools/ScreenAnswer.h"
#include "nucleo/tools/TaskContext.h"
#include "nucleo/tools/ToolsProgram.h"

using namespace nucleo;
using namespace nucleo::tools;

class NoopTask : public Task {
public:
    explicit NoopTask(QString n) : m_name(std::move(n)) {}
    QString name() const override { return m_name; }
    int run(TaskContext &) override { return 0; }
private:
    QString m_name;
};

int main(int argc, char **argv)
{
    ToolsProgram program(QStringLiteral("screentest"), QStringLiteral("1.0.0"));
    program.addQuick(QStringLiteral("ping"), [](const QJsonObject &args, QJsonObject *out, QString *) {
        ScreenAnswer a;
        a.setResult({{"echo", args}});
        a.addEvent(QStringLiteral("screentest.pinged"));
        *out = a.toJson();
        return true;
    });
    program.addQuick(QStringLiteral("items"), [](const QJsonObject &, QJsonObject *out, QString *) {
        *out = ScreenAnswer().toJson();
        out->insert("result", QJsonObject{{"items", QJsonArray{QJsonObject{{"id", 1}, {"label", "one"}}, QJsonObject{{"id", 2}, {"label", "two"}}}}});
        return true;
    });
    program.addQuick(QStringLiteral("refuse"), [](const QJsonObject &, QJsonObject *out, QString *) {
        ScreenAnswer a;
        a.fieldError(QStringLiteral("nameEdit"), QStringLiteral("already taken"));
        a.fail(QStringLiteral("Not saved."));
        *out = a.toJson();
        return true;
    });
    program.addQuick(QStringLiteral("secret"), [](const QJsonObject &, QJsonObject *out, QString *) {
        *out = {{"secret", true}};
        return true;
    });
    program.addQuick(QStringLiteral("whoami"), [](const QuickContext &ctx, const QJsonObject &args, QJsonObject *out, QString *) {
        *out = {{"user", ctx.user}, {"roles", QJsonArray::fromStringList(ctx.roles)}, {"roles_known", ctx.rolesKnown}, {"args", args}};
        return true;
    });
    program.addTask([] { return std::make_unique<NoopTask>(QStringLiteral("noop")); });
    program.addTask([] { return std::make_unique<NoopTask>(QStringLiteral("other")); });
    return program.exec(argc, argv);
}
