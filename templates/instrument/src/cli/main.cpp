// chillerctl: command-line client of chillerd (docs/instrument-apps.md §4).
//   chillerctl [--start] <command> [name=value ...]     e.g. chillerctl set_setpoint value=18.5
//   chillerctl commands | status | watch | link on=true | take_control | release_control | quit
// Values are read as JSON when they parse (18.5, true, "text", {...}), as text otherwise.
// --start starts chillerd (next to this program) when it is not running. Exit code 0 on success.
#include "nucleo/app/LocalLink.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <cstdio>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStringList a = app.arguments().mid(1);
    const bool start = a.removeAll(QStringLiteral("--start")) > 0;
    if (a.isEmpty()) {
        fprintf(stderr, "usage: chillerctl [--start] <command> [name=value ...]\n");
        return 2;
    }
    const QString cmd = a.takeFirst();
    QJsonObject args;
    for (const QString &kv : std::as_const(a)) {
        const qsizetype eq = kv.indexOf(QLatin1Char('='));
        if (eq <= 0) { fprintf(stderr, "chillerctl: %s is not name=value\n", qPrintable(kv)); return 2; }
        const QByteArray raw = kv.mid(eq + 1).toUtf8();
        const QJsonDocument d = QJsonDocument::fromJson("[" + raw + "]");
        args.insert(kv.left(eq), d.isArray() && d.array().size() == 1 ? d.array().at(0) : QJsonValue(QString::fromUtf8(raw)));
    }
    nucleo::app::LocalClient client;
    QString error;
#ifdef Q_OS_WIN
    const QString server = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("chillerd.exe"));
#else
    const QString server = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("chillerd"));
#endif
    if (!client.connectToServer(QStringLiteral("chiller"), 5000, &error, start ? server : QString())) {
        fprintf(stderr, "chillerctl: %s\n", qPrintable(error));
        return 3;
    }
    if (cmd == QLatin1String("watch")) {
        QObject::connect(&client, &nucleo::app::LocalClient::event, [](const QString &name, const QJsonObject &data) {
            printf("%s %s\n", qPrintable(name), QJsonDocument(data).toJson(QJsonDocument::Compact).constData());
            fflush(stdout);
        });
        QObject::connect(&client, &nucleo::app::LocalClient::disconnected, &app, &QCoreApplication::quit);
        return app.exec();
    }
    QJsonObject result;
    if (!client.callSync(cmd, args, &result, &error)) {
        fprintf(stderr, "chillerctl: %s\n", qPrintable(error));
        return 1;
    }
    printf("%s", QJsonDocument(result).toJson(QJsonDocument::Indented).constData());
    return 0;
}
