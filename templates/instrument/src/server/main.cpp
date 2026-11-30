// chillerd: the chiller's server (docs/instrument-apps.md §2). Started when the PC's account signs in;
// keeps running when the window closes. Stops on SIGTERM/SIGINT (Windows: Ctrl+C, or "quit" on the local link).
//   chillerd [--config FILE]
#include "ChillerServer.h"

#include "nucleo/app/AppConfig.h"
#include "nucleo/app/JsonLog.h"
#include "nucleo/app/LocalLink.h"

#include <QCoreApplication>
#include <QLocalSocket>
#include <csignal>
#include <cstdio>

namespace {
void onSignal(int) { QCoreApplication::quit(); }
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("chiller"));
    app.setApplicationVersion(QStringLiteral(PROJECT_VERSION_STRING));
    nucleo::app::AppConfig config;
    QString error;
    if (!config.load(QStringLiteral("chiller"), app.arguments(), {"data_dir", "device", "nucleo", "log"}, &error)) {
        fprintf(stderr, "chillerd: %s\n", qPrintable(error));
        return 2;
    }
    // One server per app and user. Checked before the log opens: a refused second start must not replace the
    // running server's session marker (its close would then delete it, and a later crash would go unreported).
    {
        QLocalSocket probe;
        probe.connectToServer(nucleo::app::localServerName(QStringLiteral("chiller")));
        if (probe.waitForConnected(500)) {
            fprintf(stderr, "chillerd: a chiller server already runs for this user (%s)\n", qPrintable(probe.serverName()));
            return 1;
        }
    }
    auto &log = nucleo::app::JsonLog::instance();
    const QString logDir = config.path(config.section("log").value("dir").toString(), config.dataDir() + QStringLiteral("/logs"));
    if (!log.open(logDir, QStringLiteral("chillerd"), {{"version", app.applicationVersion()}, {"config", config.file()}}, &error)) {
        fprintf(stderr, "chillerd: %s\n", qPrintable(error));
        return 2;
    }
    log.captureQtMessages();
    ChillerServer server;
    if (!server.start(config, &error)) {
        log.error(QStringLiteral("server_not_started"), {{"error", error}});
        fprintf(stderr, "chillerd: %s\n", qPrintable(error));
        log.close({{"error", error}});
        return 1;
    }
    std::signal(SIGTERM, onSignal);
    std::signal(SIGINT, onSignal);
    const int rc = app.exec();
    server.shutdown();
    log.close();
    return rc;
}
