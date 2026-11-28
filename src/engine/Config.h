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
    QString logsDir;
    QStringList admins;
    QString instrumentsConfig; // instruments.json (docs/instruments.md)
    QString clientsFile;   // service tokens (MFF), design §11.1
    bool localMode = false; // nucleo --local: 127.0.0.1, own user only
    QString nucleoRun;   // path of nucleo-run
    QString pluginDir;   // Nucleo's own Qt plugins (MariaDB SQL driver)
    QString nucleoLaunch; // path of nucleo-launch (run through sudo for other users)
    QString usersGroup;  // Unix group of the users Nucleo may run jobs as
    QString dbPrefix = QStringLiteral("nucleo_"); // MariaDB database name prefix
    QString sourceFile;

    static bool load(const QString &path, Config *out, QString *error);
    QString mariaPassword() const; // read from mariaPasswordFile
};

}
