#pragma once
#include <QHash>
#include <QString>
#include <QStringList>

namespace nucleo {

// [service_source.<name>]: an MFF service route the service asks for rows (e.g. the projects a user may see,
// answered by the Science module's own code), for quick requests (docs/app-tables.md §3.3).
struct ServiceSource {
    QString name;
    QString url;       // POST {"user", "app", "quick", "args"} -> 200 {"rows": [...]}
    QString tokenFile; // Bearer token, readable by the service account only
    QStringList apps;
};

// [watch.<name>] (docs/watches.md): every every_s seconds the service runs an app's quick request as a user, and
// posts each new item it answers, once, to an MFF route (e.g. CrystalEye's completed imagings to mff-crystaleye).
struct WatchConfig {
    QString name;
    QString app;
    QString quick;     // answers {"cursor": string, "items": [object...]} to {"cursor": string or null}
    QString user;      // the Unix user the quick request runs as
    QString key;       // the item field that identifies it (a non-empty string); an item is posted once
    int everyS = 300;
    QString url;       // POST one item per call, Bearer token
    QString tokenFile; // readable by the service account only (0600)
    int retryHours = 48; // a refused or unanswered post is retried this long, then abandoned
};

// [table_target.<name>]: a database the service reads and writes app tables in (docs/app-tables.md).
struct TableTarget {
    QString name;
    QString loginFile; // INI: host, port, socket, user, password, database; readable by the service account only
    QStringList apps;  // the apps whose registrations may use it
    QStringList users; // the Unix users whose jobs may read and write through it (a job folder belongs to its user,
                       // who could write tables.jsonl by hand); empty: every user this Nucleo runs jobs for
};

// nucleo.conf (INI), design §4.1.
struct Config {
    QString storageRoot;
    // [storage] project_parents: folders a project may be placed under besides the root (the user's decision of
    // 30/11/2026); "*" (a local Nucleo): any folder the user can write. Empty: projects stay in the root.
    QStringList projectParents;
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
    // Training examples relayed to mff-ai's intake (docs/ai-examples.md): on with [ai] endpoint and token_file.
    int aiExampleMaxMb = 256;    // [ai] example_max_mb: largest raw image
    int aiExampleQueueMax = 5000; // [ai] example_queue_max: examples waiting to be sent; more are refused 503 queue_full
    QString aiExamplesDir;       // <root>/.nucleo/ai-examples (derived from the root)
    QString watchesDir;          // <root>/.nucleo/watches (derived from the root)
    // [training] (docs/training-store.md §1): the AI training-data store; no root: the store is off.
    QString trainingRoot;
    QStringList trainingReviewers;
    qint64 trainingMaxImageMb = 64;
    QString clientsFile;   // service tokens (MFF), design §11.1
    bool localMode = false; // nucleo --local: 127.0.0.1, own user only
    QString nucleoRun;   // path of nucleo-run
    QString pluginDir;   // Nucleo's own Qt plugins (MariaDB SQL driver)
    QString nucleoLaunch; // path of nucleo-launch (run through sudo for other users)
    QString usersGroup;  // Unix group of the users Nucleo may run jobs as
    QString dbPrefix = QStringLiteral("nucleo_"); // MariaDB database name prefix
    QString sourceFile;
    QHash<QString, TableTarget> tableTargets;
    QHash<QString, ServiceSource> serviceSources;
    QHash<QString, WatchConfig> watches;
    qint64 tableInputMaxMb = 4096; // [tables] input_max_mb: a larger table input fails the job

    // [table_target.<name>], [service_source.<name>], [watch.<name>] sections and [tables] of an INI file (nucleo.conf, or --table-targets for nucleo --local).
    static bool loadTableTargets(const QString &path, Config *c, QString *error);

    static bool load(const QString &path, Config *out, QString *error);
    // Everything Nucleo stores goes under the storage root; the derived folders follow it.
    void deriveFromRoot();
    QString mariaPassword() const; // read from mariaPasswordFile
};

}
