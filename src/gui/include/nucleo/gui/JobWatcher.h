#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>

class QTimer;

namespace nucleo::gui {

class NucleoClient;

// Follows one job for an app's own views (result pages, live plots): polls the job every 2 s while it
// is active and every 15 s otherwise, and reads the new lines of its live.jsonl (TaskContext::live).
class JobWatcher : public QObject {
    Q_OBJECT
public:
    JobWatcher(NucleoClient *client, QObject *parent = nullptr);
    // Starts following <folder>/<job>; live lines are read from the start of the file.
    void watch(const QString &folder, const QString &job);
    void stop();
    QString folder() const { return m_folder; }
    QString job() const { return m_job; }
    QJsonObject current() const { return m_current; }
    static bool isActive(const QString &state); // queued, running, paused, finishing, waiting

signals:
    void changed(const QJsonObject &job);                 // GET .../jobs/<job>, with "progress"
    void stateChanged(const QString &state, const QString &previous);
    void finished(const QString &state);                  // succeeded, failed or cancelled
    void live(const QString &type, const QJsonObject &data, const QString &time);
    void error(const QString &message);

private:
    void poll();
    NucleoClient *m_client;
    QString m_folder, m_job, m_state;
    QJsonObject m_current;
    qint64 m_liveOffset = 0;
    QByteArray m_partial;
    QTimer *m_timer;
};

// project_model "main_job" (guida-MX, CrystalEye): one main job per project, whose folder anchors the
// project; the jobs the app runs behind the scenes have it as parent and start once it has succeeded.
namespace mainjob {
using JobDone = std::function<void(const QJsonObject &job, const QString &error)>;
// The project's main job: the first job of task <task> with no parents; created and submitted with
// <params> when there is none.
void findOrCreate(NucleoClient *client, const QString &folder, const QString &task, const QJsonObject &params, JobDone done);
// A job behind the scenes: task <task> with parent <mainJob>, submitted at once.
void submitChild(NucleoClient *client, const QString &folder, const QString &mainJob, const QString &task,
                 const QJsonObject &params, JobDone done, const QJsonObject &execution = {});
}

}
