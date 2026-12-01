#pragma once
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace nucleo::gui {

class NucleoClient;

// Where a window's Nucleo is (design §12.1): the service on the server (default), or a "local" Nucleo
// that the window starts on the workstation as the logged-in user.
// Fields left empty get the defaults of fromArguments() when a Connection is made from them.
struct ConnectionOptions {
    QUrl server;          // used when local is false
    bool local = false;
    QString storage;      // local: storage root (projects go to <storage>/<user>/...)
    QString apps;         // local: folder with the app's registration file(s)
    QString nucleo;       // local: the nucleo program (default: the one installed with nucleo-gui)
    QString tableTargets; // local: [table_target.<name>] file for app tables (docs/app-tables.md §6); none by default
    QString trainingRoot; // local: the AI training-data store (docs/training-store.md §1); none by default: the store is off

    // Every window takes the same options:
    //   --server <url>                                   (default: setting "server" of QSettings("NUSBF", "Nucleo"),
    //                                                     else http://nusbf:8740)
    //   --local [--storage <dir>] [--apps <dir>] [--nucleo <program>] [--table-targets <file>] [--training-root <dir>]
    //                                                     (defaults: ~/nucleo-local/storage and ~/nucleo-local/apps)
    // Unknown arguments are left for the app.
    static ConnectionOptions fromArguments(const QStringList &arguments);
    static QString usage();
};

// Starts the local Nucleo when asked, then gives a NucleoClient for the app. With a server it is ready
// at once (connected() is emitted from the event loop). The local Nucleo is stopped when this object goes.
class Connection : public QObject {
    Q_OBJECT
public:
    Connection(ConnectionOptions options, QString app, QObject *parent = nullptr);
    ~Connection() override;
    void start();
    NucleoClient *client() const { return m_client; }
    const ConnectionOptions &options() const { return m_options; }
    QString describe() const; // "server http://..." or "local Nucleo on port N (storage ...)"

signals:
    void connected(nucleo::gui::NucleoClient *client);
    void failed(const QString &message);

private:
    void ready(const QUrl &url);
    ConnectionOptions m_options;
    QString m_app;
    QPointer<QProcess> m_local;
    QByteArray m_localOut;
    NucleoClient *m_client = nullptr;
    QUrl m_url;
};

}
