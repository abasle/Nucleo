#pragma once
// folder_watch (docs/app-tables.md §8): Nucleo itself starts the scans, never MFF. Every interval it reads the
// app's folder table; a folder that is due (new, rescan asked, ...) gets a job of the app's scan task, one
// running scan at a time per file server, across all watchers. A nightly rescan of every folder can be
// switched on. MFF only writes the folder rows and reads the results.
#include "Config.h"
#include "TableIo.h"

#include <QDate>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QTimer>

namespace nucleo {

class Engine;

class FolderWatch : public QObject {
    Q_OBJECT
public:
    FolderWatch(Engine *engine, FolderWatchConfig config, QObject *parent = nullptr);
    ~FolderWatch() override;
    void start();
    void stop();
    // Reads the folder table now (the timer does it every interval_s).
    void poll();
    // Every folder of the table gets a scan, as at night.
    void rescanAll();
    QJsonObject status() const;
    // The file server a path is on, from the mount table: the host of an NFS or CIFS mount, else type and source.
    static QString fileServerOf(const QString &path);

private:
    struct Pending {
        qint64 id = 0;
        QString path;
        QString reason;
    };
    void onRows(const QList<TableSession::WatchRow> &rows, const QString &error);
    void step();         // follow the running scans, start the next ones
    bool ensureProject(QString *error);
    void load();
    void save() const;
    QString statePath() const;

    Engine *m_engine;
    FolderWatchConfig m_config;
    QTimer m_pollTimer;
    QTimer m_stepTimer;
    QThread *m_worker = nullptr;
    bool m_rescanAll = false;
    QList<Pending> m_pending;
    QHash<qint64, QString> m_activeJob;    // folder id -> job name
    QHash<qint64, QString> m_activeServer; // folder id -> file server
    QHash<qint64, qint64> m_failedAt;      // folder id -> epoch s of the last failed scan
    QString m_projectFolder;
    QDate m_lastNightly;
    QString m_lastPoll;
    QString m_lastError;
};

}
