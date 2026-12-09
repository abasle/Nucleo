// nucleo: the Nucleo service (design §4).
//   nucleo [--config FILE] serve
//   nucleo [--config FILE] check [--app A] [--user U] [--project P] [--repair]
//   nucleo --local --storage DIR --apps DIR [--port N] [--training-root DIR]   (desktop "local" option, design §12.1)
//   nucleo --local --storage DIR --apps DIR adopt --manifest FILE [--dry-run]  (another program's folders, docs/adopt.md)
//   nucleo --init [--config FILE]                          (asks for the storage root)
//   nucleo --version
#include "AiHub.h"
#include "Api.h"
#include "Engine.h"
#include "Instruments.h"
#include "Watches.h"
#include "ServiceLog.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Version.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QSettings>
#include <QTextStream>
#include <QThread>
#include <csignal>

using namespace nucleo;

namespace {
void onSignal(int) { QCoreApplication::quit(); }

QString option(const QStringList &a, const QString &name)
{
    const qsizetype i = a.indexOf(name);
    return i >= 0 && i + 1 < a.size() ? a.at(i + 1) : QString();
}

int init(const QString &configPath)
{
    QTextStream in(stdin), out(stdout);
    out << "Processing storage root (projects go to <root>/<user>/<app>/...): " << Qt::flush;
    const QString root = in.readLine().trimmed();
    if (root.isEmpty() || !QDir(root).exists()) {
        out << "not an existing folder: " << root << '\n';
        return 1;
    }
    QSettings s(configPath, QSettings::IniFormat);
    s.setValue("storage/root", QDir(root).absolutePath());
    s.sync();
    if (s.status() != QSettings::NoError) {
        out << "cannot write " << configPath << '\n';
        return 1;
    }
    out << "storage root written to " << configPath << '\n';
    return 0;
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("nucleo"));
    app.setApplicationVersion(QStringLiteral(NUCLEO_VERSION));
    const QStringList a = app.arguments();
    QTextStream err(stderr), out(stdout);
    const QString configPath = option(a, QStringLiteral("--config")).isEmpty() ? QStringLiteral("/etc/nucleo/nucleo.conf")
                                                                                 : option(a, QStringLiteral("--config"));
    if (a.contains(QStringLiteral("--version"))) {
        out << "nucleo " << NUCLEO_VERSION << " (API " << NUCLEO_API_VERSION << ", Qt " << qVersion() << ")\n";
        return 0;
    }
    if (a.contains(QStringLiteral("--init")))
        return init(configPath);

    Config config;
    QString error;
    if (a.contains(QStringLiteral("--local"))) {
        config.localMode = true;
        config.storageRoot = option(a, QStringLiteral("--storage"));
        config.registrationDirs = {option(a, QStringLiteral("--apps"))};
        config.httpPort = option(a, QStringLiteral("--port")).toInt();
        config.deriveFromRoot();
        config.nucleoRun = QCoreApplication::applicationDirPath() + QStringLiteral("/nucleo-run");
        config.pluginDir = QCoreApplication::applicationDirPath() + QStringLiteral("/../lib/nucleo/plugins");
        config.nucleoLaunch = QCoreApplication::applicationDirPath() + QStringLiteral("/../libexec/nucleo/nucleo-launch");
        config.maxCpus = QThread::idealThreadCount();
        config.projectParents = {QStringLiteral("*")}; // a local Nucleo: any folder the user can write
        if (config.storageRoot.isEmpty() || config.registrationDirs.first().isEmpty()) {
            err << "usage: nucleo --local --storage DIR --apps DIR [--port N] [--table-targets FILE] [--clients FILE] [--training-root DIR]\n";
            return 2;
        }
        // App-table targets of a local Nucleo: the user's own databases and login files (docs/app-tables.md §6).
        const QString targets = option(a, QStringLiteral("--table-targets"));
        if (!targets.isEmpty() && !Config::loadTableTargets(targets, &config, &error)) {
            err << "nucleo: " << error << '\n';
            return 2;
        }
        // Service clients of a local Nucleo (docs/api.md §2): to test a client such as MFF's backend on one machine.
        // Their "user" must be the user running this Nucleo.
        config.clientsFile = option(a, QStringLiteral("--clients"));
        // The AI training-data store of a local Nucleo (docs/training-store.md §1); its user is the only reviewer.
        config.trainingRoot = option(a, QStringLiteral("--training-root"));
    } else if (!Config::load(configPath, &config, &error)) {
        err << "nucleo: " << error << '\n';
        return 2;
    }
    ServiceLog::install(config.logsDir);
    if (config.localMode) {
        // nucleo-launch (run directly, same user) reads the configuration from a file.
        QDir().mkpath(config.logsDir);
        config.sourceFile = config.logsDir + QStringLiteral("/local.conf");
        QSettings s(config.sourceFile, QSettings::IniFormat);
        s.setValue("storage/root", config.storageRoot);
        s.setValue("apps/registration_dirs", config.registrationDirs);
        s.setValue("paths/nucleo_run", config.nucleoRun);
        s.setValue("paths/nucleo_launch", config.nucleoLaunch);
        s.setValue("paths/plugins", config.pluginDir);
        s.setValue("storage/project_parents", config.projectParents);
        s.sync();
    }
    // Plugins come only from Nucleo's own folder (its MariaDB and SQLite drivers): Qt's own QMYSQL driver
    // needs a library this system lacks, and the Qt installation's folders are writable by others.
    QCoreApplication::setLibraryPaths({QDir(config.pluginDir).absolutePath()});
    // Nucleo uses no TLS and loads no TLS backend plugin: Qt Network's warnings about it are noise.
    QLoggingCategory::setFilterRules(QStringLiteral("qt.network.ssl.warning=false"));

    // The command: the first argument that is neither an option nor an option's value; `serve` for --local.
    static const QStringList withValue{QStringLiteral("--config"), QStringLiteral("--storage"), QStringLiteral("--apps"),
        QStringLiteral("--port"), QStringLiteral("--table-targets"), QStringLiteral("--clients"), QStringLiteral("--training-root"),
        QStringLiteral("--app"), QStringLiteral("--user"), QStringLiteral("--project"), QStringLiteral("--manifest")};
    QString command;
    for (qsizetype i = 1; i < a.size(); ++i) {
        if (withValue.contains(a.at(i))) { ++i; continue; }
        if (a.at(i).startsWith(QLatin1String("--"))) continue;
        command = a.at(i);
        break;
    }
    if (command.isEmpty() && config.localMode) command = QStringLiteral("serve");

    if (command == QLatin1String("adopt")) {
        if (!config.localMode) {
            err << "nucleo: adopt works on a local storage (nucleo --local --storage DIR --apps DIR adopt ...)\n";
            return 2;
        }
        const QString manifest = option(a, QStringLiteral("--manifest"));
        QJsonObject m;
        if (manifest.isEmpty() || !readJsonObject(manifest, &m, &error)) {
            err << "nucleo: adopt --manifest FILE [--dry-run]" << (error.isEmpty() ? QString() : QStringLiteral(": ") + error) << '\n';
            return 2;
        }
        Engine engine(config);
        if (!engine.loadApps(&error)) { err << "nucleo: " << error << '\n'; return 2; }
        const QJsonObject report = engine.adopt(m, a.contains(QStringLiteral("--dry-run")));
        out << QJsonDocument(report).toJson(QJsonDocument::Indented);
        engine.stop();
        return report.value("ok").toBool() ? 0 : 1;
    }

    if (command == QLatin1String("check")) {
        Engine engine(config);
        if (!engine.loadApps(&error)) { err << "nucleo: " << error << '\n'; return 2; }
        const bool repair = a.contains(QStringLiteral("--repair"));
        QJsonObject report = engine.check(option(a, QStringLiteral("--app")), option(a, QStringLiteral("--user")),
                                          option(a, QStringLiteral("--project")), repair);
        // Instruments' records (docs/instruments.md §7.1), unless the check is limited to an app's projects.
        if (option(a, QStringLiteral("--app")).isEmpty() && option(a, QStringLiteral("--user")).isEmpty()
            && option(a, QStringLiteral("--project")).isEmpty() && !config.instrumentsDir.isEmpty()) {
            const QJsonObject ir = InstrumentHub::checkOffline(config, repair);
            report.insert("instruments", ir.value("instruments"));
            report.insert("issues", report.value("issues").toInt() + ir.value("issues").toInt());
            report.insert("repaired", report.value("repaired").toInt() + ir.value("repaired").toInt());
        }
        out << QJsonDocument(report).toJson(QJsonDocument::Indented);
        engine.stop();
        return report.value("issues").toInt() > report.value("repaired").toInt() ? 1 : 0;
    }
    if (command != QLatin1String("serve")) {
        err << "usage: nucleo [--config FILE] serve | check [--app A] [--user U] [--project P] [--repair]\n"
               "       nucleo --local --storage DIR --apps DIR [--port N] [--table-targets FILE] [--clients FILE] [--training-root DIR]\n"
               "       nucleo --local --storage DIR --apps DIR adopt --manifest FILE [--dry-run]\n"
               "       nucleo --init [--config FILE] | --version\n";
        return 2;
    }

    Engine engine(config);
    if (!engine.start(&error)) {
        qCritical().noquote() << "cannot start:" << error;
        return 1;
    }
    InstrumentHub instruments;
    if (!instruments.load(config, &error)) {
        qCritical().noquote() << "instruments:" << error;
        return 1;
    }
    AiHub ai(&engine);
    if (!ai.start(&error)) {
        qCritical().noquote() << "AI link:" << error;
        return 1;
    }
    Watches watches(&engine);
    if (!watches.start(&error)) {
        qCritical().noquote() << "watches:" << error;
        return 1;
    }
    Api api(&engine, &instruments, &ai);
    api.setWatches(&watches);
    const quint16 port = api.listen(&error);
    if (port == 0) {
        qCritical().noquote() << error;
        return 1;
    }
    if (config.localMode)
        out << "port " << port << Qt::endl; // read by the desktop window
    std::signal(SIGTERM, onSignal);
    std::signal(SIGINT, onSignal);
    const int rc = app.exec();
    instruments.shutdown(); // waiting long-polls are answered while the HTTP server still exists
    engine.stop();
    qInfo().noquote() << "stopped";
    return rc;
}
