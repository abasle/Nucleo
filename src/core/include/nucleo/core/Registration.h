#pragma once
#include "nucleo/core/AppTable.h"
#include "nucleo/core/Skill.h"
#include "nucleo/core/TaskSpec.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace nucleo {

// "folder_watch" (docs/app-tables.md §8): Nucleo itself starts a scan job for a folder row that is due.
struct FolderWatchSpec {
    QString table;        // an app table with "read": true and an "id"
    QString task;         // the scan task; one job per folder
    QString param;        // the task parameter that gets the folder's id
    QString pathColumn;   // the folder's path: which file server it is on (one scan at a time per server)
    QJsonObject where;    // the folders that count (e.g. enabled scan folders)
    QJsonArray due;       // any of these conditions: scan now (e.g. never scanned, rescan asked)
    bool enabled() const { return !table.isEmpty(); }
};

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
    FolderWatchSpec folderWatch;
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
};

// Compares dotted versions; returns <0, 0, >0.
int compareVersions(const QString &a, const QString &b);

}
