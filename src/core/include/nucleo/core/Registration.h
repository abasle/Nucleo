#pragma once
#include "nucleo/core/TaskSpec.h"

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
    QJsonObject envVars;
    QString configFile;
    QJsonObject theme;
    QJsonObject raw;
    QHash<QString, TaskSpec> tasks;
    QString sourceFile;

    // Reads the file and every <tasks_dir>/*.json. Relative paths are taken from the file's folder.
    static bool load(const QString &path, Registration *out, QString *error);
};

// Compares dotted versions; returns <0, 0, >0.
int compareVersions(const QString &a, const QString &b);

}
