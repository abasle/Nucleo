#pragma once
#include "nucleo/tools/Task.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <functional>
#include <memory>

namespace nucleo::tools {

// Returns true and fills *result, or false and sets *error.
using QuickHandler = std::function<bool(const QJsonObject &args, QJsonObject *result, QString *error)>;
using TaskFactory = std::function<std::unique_ptr<Task>()>;

// main() of every app's tools program (design §7.3):
//   <app>-tools run --job-dir <dir>
//   <app>-tools validate --task <t> --params <file> [--inputs <file>]
//   <app>-tools quick <name> --args <json>
//   <app>-tools describe
//   <app>-tools --version
// Exit codes: 0 success, 1 task failed, 2 invalid parameters, 3 internal error.
class ToolsProgram {
public:
    ToolsProgram(QString appId, QString version);
    void addTask(const TaskFactory &factory);
    void addQuick(const QString &name, QuickHandler handler);
    // A task for every name not added with addTask (nucleo-ai: one task runs any skill). The factory gets the name.
    void setAnyTask(std::function<std::unique_ptr<Task>(const QString &name)> factory) { m_anyTask = std::move(factory); }
    int exec(int argc, char **argv);

    enum ExitCode { Success = 0, TaskFailed = 1, InvalidParams = 2, InternalError = 3 };

private:
    int runJob(const QString &jobDir);
    int validate(const QString &task, const QString &paramsFile, const QString &inputsFile);
    int quick(const QString &name, const QString &argsJson);
    int describe();
    void writeEnvironment(const QString &jobDir, const QString &task);
    std::unique_ptr<Task> create(const QString &task) const;

    QString m_app;
    QString m_version;
    QHash<QString, TaskFactory> m_tasks;
    QHash<QString, QuickHandler> m_quick;
    std::function<std::unique_ptr<Task>(const QString &)> m_anyTask;
};

}
