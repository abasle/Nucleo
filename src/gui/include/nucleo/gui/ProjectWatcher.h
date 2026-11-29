#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

class QTimer;

namespace nucleo::gui {

class NucleoClient;

// Data only, no widget: for an app that keeps its own windows (CREMP, guida-MX, CrystalEye keep their old
// GUI exactly). Follows the jobs of one project (GET .../jobs every 2 s while one is active, every 15 s
// otherwise) and says what changed.
class ProjectWatcher : public QObject {
    Q_OBJECT
public:
    ProjectWatcher(NucleoClient *client, QObject *parent = nullptr);
    void watch(const QString &folder);
    void stop();
    void refresh();          // ask now (after the app created or changed a job)
    QString folder() const { return m_folder; }
    QJsonArray jobs() const { return m_jobs; } // job summaries, in job order

signals:
    void jobsChanged(const QJsonArray &jobs);          // after every answer that differs from the last one
    void jobAdded(const QJsonObject &job);
    void jobChanged(const QJsonObject &job);           // its state, progress or anything else in the summary
    void jobRemoved(const QString &job);
    void error(const QString &message);

private:
    NucleoClient *m_client;
    QString m_folder;
    QJsonArray m_jobs;
    QHash<QString, QJsonObject> m_byName;
    QTimer *m_timer;
};

// Data only: follows one log of a job (stdout, stderr, task, debug, live, slurm.out, slurm.err) and gives
// the new text as it arrives (GET .../logs/<name>?from=<offset>), for the app's own log views.
class LogTail : public QObject {
    Q_OBJECT
public:
    LogTail(NucleoClient *client, QObject *parent = nullptr);
    // Starts at the beginning of the log; polls every intervalMs.
    void follow(const QString &folder, const QString &job, const QString &log, int intervalMs = 2000);
    void stop();

signals:
    void appended(const QString &text);
    void error(const QString &message);

private:
    void poll();
    NucleoClient *m_client;
    QString m_folder, m_job, m_log;
    qint64 m_offset = 0;
    QByteArray m_partial; // an incomplete UTF-8 sequence at the end of the last read
    QTimer *m_timer;
};

}
