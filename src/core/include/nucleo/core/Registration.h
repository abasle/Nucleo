#pragma once
#include "nucleo/core/AppTable.h"
#include "nucleo/core/Skill.h"
#include "nucleo/core/TaskSpec.h"
#include "nucleo/core/UiScreens.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace nucleo {

// <app id>.json registration file (design §7.1), with its tasks loaded from tasks_dir.
struct Registration {
    static constexpr int kSchema = 1;
    QString app;
    QString name;
    QString version;
    QString nucleoMinVersion;
    QString toolsProgram;
    QString tasksDir;
    QString projectModel; // many_jobs | main_job
    QString mainTask;
    QStringList quickRequests;
    QStringList modules;
    QStringList sources;    // environment.source: shell scripts sourced before the tools program (e.g. CCP4's setup)
    QHash<QString, QString> fileRoots; // file_roots: read-only folders served by name (GET /apps/<app>/files/<root>/<path>)
    QJsonObject envVars;
    QString configFile;
    QJsonObject theme;
    QList<AppTable> appTables; // app_tables (docs/app-tables.md)
    // quick_table_inputs: per quick request, the reads the service makes before running it; the rows reach the
    // tools program as args["table_inputs"][<as or table>] (docs/app-tables.md §3.2).
    QHash<QString, QJsonArray> quickTableInputs;
    // training_cases: the AI training-data cases its quick requests and jobs may write (docs/training-store.md §7).
    QStringList trainingCases;
    // ai_source: the source app its quick requests and jobs send training examples as, to mff-ai's training-data bank
    // (docs/ai-examples.md §3); empty: it sends none.
    QString aiSource;
    // screens_dir (docs/ui-screens.md §5.1): the program's screens, built by nucleo-uic. Each one loaded is checked as
    // at build time; one that fails is left out with its reason (screenErrors), the others are served.
    struct LoadedScreen {
        QJsonObject description;
        QJsonObject bindings;
        QString hash;               // sha256 of the description and bindings: the ETag
        screens::AllowList allow;   // what a client using this screen may call (§5.6)
    };
    QString screensDir;
    QHash<QString, LoadedScreen> screens;
    QStringList screenErrors;
    const AppTable *appTable(const QString &name) const;
    QJsonObject raw;
    QHash<QString, TaskSpec> tasks;
    QString sourceFile;
    // The "ai" app only (docs/ai-link.md §3): its tasks are the skills found in skills_dirs, one folder each.
    QStringList skillsDirs;
    QHash<QString, Skill> skills;
    QStringList skillErrors; // skills left out, with the reason

    // Reads the file and every <tasks_dir>/*.json (or, for "ai", every skill in skills_dirs).
    // Relative paths are taken from the file's folder.
    static bool load(const QString &path, Registration *out, QString *error);

private:
    static void loadScreens(Registration *r);
public:
};

// Compares dotted versions; returns <0, 0, >0.
int compareVersions(const QString &a, const QString &b);

}
