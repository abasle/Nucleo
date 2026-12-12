#pragma once
#include "nucleo/tools/Task.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <functional>
#include <memory>

namespace nucleo::tools {

// What a quick request knows besides its arguments.
struct QuickContext {
    QString dir;        // the project or job folder the request was given (?project=&job=), else empty;
                        // the request may write its own app files there (never job.json or Nucleo's files)
    QString appConfig;  // the registration's "config" file (NUCLEO_APP_CONFIG), else empty
    QString user;       // the user it runs as
    QString userAppDir; // $HOME/.config/nucleo/<app>: the user's own settings and secrets (TaskContext::userAppDir)
    // The asking user's roles in MFF (developer, administrator, facility_manager, ...), from X-Nucleo-Roles. Nucleo
    // passes them only from a service client its clients.json trusts for roles (MFF's backend) and drops any a caller
    // put in the arguments (docs/api.md §1.2). rolesKnown is false for every other caller (a desktop window, a
    // client not trusted for roles, a run by hand): the program then decides with what it knows itself.
    QStringList roles;
    bool rolesKnown = false;

    // App tables (docs/app-tables.md §3.2, §4.2). Rows the service read before the request (quick_table_inputs),
    // by "as" (or table) name; empty when the read matched nothing.
    static QJsonArray tableInput(const QJsonObject &args, const QString &name)
    {
        return args.value(QStringLiteral("table_inputs")).toObject().value(name).toArray();
    }
    // Writes the service applies in one transaction once the request returns true, before it answers (a manual
    // score per key press). Values as in TaskContext: plain JSON, TaskContext::ref(...), now(), or {"$user": true}.
    void tableUpsert(const QString &table, const QJsonObject &row) const
    {
        m_tableOps->append(QJsonObject{{"op", "upsert"}, {"table", table}, {"row", row}});
    }
    void tableUpdate(const QString &table, const QJsonObject &set, const QJsonObject &where) const
    {
        m_tableOps->append(QJsonObject{{"op", "update"}, {"table", table}, {"set", set}, {"where", where}});
    }
    // AI training data (registration "training_cases", docs/training-store.md §7): recorded by the service with
    // the table writes. An image is {"root", "path"} (read as the user from a file root) or {"sha256"}; "${actor}"
    // in the key is the person (X-Nucleo-Actor, else the user).
    void trainingWrite(const QJsonObject &write) const { m_trainingOps->append(write); }
    // An example for mff-ai's training-data bank (registration "ai_examples", docs/ai-examples.md §4.3), queued by the
    // service with the answer; the answer gets "ai_examples" (one outcome each). Images are {"root", "path"}.
    void aiExample(const QJsonObject &example) const { m_exampleOps->append(example); }
    std::shared_ptr<QJsonArray> m_tableOps = std::make_shared<QJsonArray>(); // for ToolsProgram
    std::shared_ptr<QJsonArray> m_trainingOps = std::make_shared<QJsonArray>(); // for ToolsProgram
    std::shared_ptr<QJsonArray> m_exampleOps = std::make_shared<QJsonArray>(); // for ToolsProgram
};

// Returns true and fills *result, or false and sets *error.
using QuickHandler = std::function<bool(const QJsonObject &args, QJsonObject *result, QString *error)>;
using QuickHandlerEx = std::function<bool(const QuickContext &ctx, const QJsonObject &args, QJsonObject *result, QString *error)>;
using TaskFactory = std::function<std::unique_ptr<Task>()>;

// main() of every app's tools program (design §7.3):
//   <app>-tools run --job-dir <dir>
//   <app>-tools validate --task <t> --params <file> [--inputs <file>]
//   <app>-tools quick <name> (--args <json> | --args-stdin) [--dir <project or job folder>]
//   <app>-tools try --task <t> --params <file> --dir <new folder> [--inputs <file>]   (by hand, without Nucleo)
//   <app>-tools describe
//   <app>-tools --version
// Exit codes: 0 success, 1 task failed, 2 invalid parameters, 3 internal error.
class ToolsProgram {
public:
    ToolsProgram(QString appId, QString version);
    void addTask(const TaskFactory &factory);
    void addQuick(const QString &name, QuickHandler handler);
    void addQuick(const QString &name, QuickHandlerEx handler);
    // A task for every name not added with addTask (nucleo-ai: one task runs any skill). The factory gets the name.
    void setAnyTask(std::function<std::unique_ptr<Task>(const QString &name)> factory) { m_anyTask = std::move(factory); }
    // Uses the application object main() already made (QApplication with QT_QPA_PLATFORM=offscreen for
    // painting and PDF), or makes a QCoreApplication.
    int exec(int argc, char **argv);

    enum ExitCode { Success = 0, TaskFailed = 1, InvalidParams = 2, InternalError = 3 };

private:
    int runJob(const QString &jobDir);
    int validate(const QString &task, const QString &paramsFile, const QString &inputsFile);
    int quick(const QString &name, const QString &argsJson, const QString &dir);
    int tryTask(const QString &task, const QString &paramsFile, const QString &dir, const QString &inputsFile);
    int describe();
    void writeEnvironment(const QString &jobDir, const QString &task);
    std::unique_ptr<Task> create(const QString &task) const;

    QString m_app;
    QString m_version;
    QHash<QString, TaskFactory> m_tasks;
    QHash<QString, QuickHandlerEx> m_quick;
    std::function<std::unique_ptr<Task>(const QString &)> m_anyTask;
};

}
