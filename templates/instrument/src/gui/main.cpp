// chiller: the window. A client of chillerd only; starts chillerd (next to this program, with the same
// --config) when it is not running. chillerd keeps running when the window closes.
#include "ChillerWindow.h"

#include <QApplication>
#include <QDir>
#include <QMessageBox>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("chiller"));
    nucleo::app::LocalClient client;
    QString error;
#ifdef Q_OS_WIN
    const QString server = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("chillerd.exe"));
#else
    const QString server = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("chillerd"));
#endif
    QStringList serverArgs;
    const qsizetype i = app.arguments().indexOf(QStringLiteral("--config"));
    if (i >= 0 && i + 1 < app.arguments().size()) serverArgs << QStringLiteral("--config") << QDir(app.arguments().at(i + 1)).absolutePath();
    if (!client.connectToServer(QStringLiteral("chiller"), 8000, &error, server, serverArgs)) {
        QMessageBox::critical(nullptr, QStringLiteral("Chiller"), error); // the program cannot work: an error, not a question
        return 1;
    }
    ChillerWindow w(&client);
    w.resize(460, 260);
    w.show();
    return app.exec();
}
