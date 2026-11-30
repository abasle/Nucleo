#pragma once
#include <QHash>
#include <QString>
#include <QStringList>

namespace nucleo {

// [folder_watch.<app>]: switches on the registration's folder_watch (docs/app-tables.md §8).
struct FolderWatchConfig {
    QString app;
    QString user;            // the Unix user the scan jobs run as (a member of [access] users_group)
    QString project = QStringLiteral("Folder scans"); // the project of that user the jobs go into
    int intervalS = 300;     // reading the folder table
    int retryAfterS = 3600;  // a folder whose scan failed waits this long before it is due again
    QString nightly;         // HH:MM: every folder is scanned again each night; empty: off
    int maxRunning = 0;      // scans of this app at once (0: no limit beyond one per file server)
};

// [table_target.<name>]: a database the service reads and writes app tables in (docs/app-tables.md).
struct TableTarget {
    QString name;
    QString loginFile; // INI: host, port, socket, user, password, database; readable by the service account only
    QStringList apps;  // the apps whose registrations may use it
};

// nucleo.conf (INI), design §4.1.
struct Config {
    QString storageRoot;
    QString httpListen = QStringLiteral("0.0.0.0");
    int httpPort = 8740;
    QStringList allowedNetworks;
    QString mariaHost = QStringLiteral("localhost");
    int mariaPort = 3306;
    QString mariaUser;
    QString mariaPasswordFile;
    QString mariaSocket;
    QStringList registrationDirs;
    int maxCpus = 8;
    int maxJobs = 4;
    int maxGpus = 0;
    int slurmPollS = 15;
    int slurmLostS = 600;
    QString logsDir;          // <root>/.nucleo/logs (derived from the root, not a setting)
    QString instrumentsDataDir; // <root>/.nucleo/instruments (derived from the root)
    QStringList admins;
    QString instrumentsDir; // instrument registrations: <name>.json and <name>.key (docs/instruments.md §1)
    // [ai] (docs/ai-link.md §5): mff-ai's internal endpoint, called by the service only.
    QString aiEndpoint;          // e.g. http://127.0.0.1:8000/api/ai/internal (complete and status below it)
    QString aiTokenFile;         // MFF service token (Bearer), readable by the service account only
    QStringList aiAllowedHosts;  // the endpoint's host must be one of these (facility hosts only)
    int aiMaxJobs = 2;           // AI jobs running at once (Q5)
    int aiWaitS = 600;           // longest wait in mff-ai's job lane per call
    int aiMaxCallMb = 32;        // largest body of one call
    QString aiDataDir;           // <root>/.nucleo/ai (derived from the root)
    QString clientsFile;   // service tokens (MFF), design §11.1
    bool localMode = false; // nucleo --local: 127.0.0.1, own user only
    QString nucleoRun;   // path of nucleo-run
    QString pluginDir;   // Nucleo's own Qt plugins (MariaDB SQL driver)
    QString nucleoLaunch; // path of nucleo-launch (run through sudo for other users)
    QString usersGroup;  // Unix group of the users Nucleo may run jobs as
    QString dbPrefix = QStringLiteral("nucleo_"); // MariaDB database name prefix
    QString sourceFile;
    QHash<QString, TableTarget> tableTargets;
    QHash<QString, FolderWatchConfig> folderWatches;
    qint64 tableInputMaxMb = 4096; // [tables] input_max_mb: a larger table input fails the job

    // [table_target.<name>] sections and [tables] of an INI file (nucleo.conf, or --table-targets for nucleo --local).
    static bool loadTableTargets(const QString &path, Config *c, QString *error);

    static bool load(const QString &path, Config *out, QString *error);
    // Everything Nucleo stores goes under the storage root; the derived folders follow it.
    void deriveFromRoot();
    QString mariaPassword() const; // read from mariaPasswordFile
};

}
