#pragma once
#include <QString>
#include <QStringList>

namespace nucleo {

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

    static bool load(const QString &path, Config *out, QString *error);
    // Everything Nucleo stores goes under the storage root; the derived folders follow it.
    void deriveFromRoot();
    QString mariaPassword() const; // read from mariaPasswordFile
};

}
