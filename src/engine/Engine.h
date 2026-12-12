#pragma once
#include "Config.h"
#include "Result.h"
#include "Launcher.h"
#include "Recorder.h"
#include "TableIo.h"
#include "TrainingStore.h"
#include "AiExamples.h"
#include "TrainingBank.h"
#include "AppEvents.h"

#include "nucleo/core/Job.h"
#include "nucleo/core/Project.h"
#include "nucleo/core/Registration.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <functional>
#include <memory>

namespace nucleo {


// The service's job engine: projects, jobs, scheduler, local and SLURM runners, recovery,
// check-and-repair. Single-threaded (Qt event loop). The web API calls into it.
class Engine : public QObject {
    Q_OBJECT
public:
    explicit Engine(Config config, QObject *parent = nullptr);
    ~Engine() override;

    // Loads registrations, recovers active jobs from the storage tree, starts the timers.
    bool start(QString *error);
    // Loads registrations only (for `nucleo check`).
    bool loadApps(QString *error);
    void stop();

    const Config &config() const { return m_config; }
    // The AI training-data store (docs/training-store.md), or null when [training] root is not set.
    TrainingStore *training() const { return m_training.get(); }
    // Training examples relayed to mff-ai's intake (docs/ai-examples.md); off without [ai] endpoint and token_file.
    AiExamples *aiExamples() const { return m_examples.get(); }
    // The old store's records forwarded to the bank (docs/ai-examples.md §8.3), those not forwarded at their revision:
    // done({records, forwarded, examples, skipped, failed}). Runs at start when the store and the relay are both on.
    void forwardStore(std::function<void(const QJsonObject &)> done);
    QJsonObject forwardStatus() const;
    // Per-app events for screens (docs/ui-screens.md §5.3).
    AppEvents *appEvents() { return &m_appEvents; }
    const QHash<QString, Registration> &apps() const { return m_apps; }
    QString serviceUser() const { return m_launcher.serviceUser(); }
    bool isAdmin(const QString &user) const { return m_config.admins.contains(user); }
    Recorder &recorder() { return m_recorder; }

    Result listProjects(const QString &app, const QString &user, QList<Project> *out);
    // location: the folder the project goes under (empty: the storage root); [storage] project_parents.
    Result createProject(const QString &app, const QString &user, const QString &name, Project *out, const QString &location = {});
    // Where a project's folder is: the target of its link when it was placed outside the root.
    QString projectFolderPath(const QString &user, const QString &folder) const;
    // The project's folder was moved by hand: point the project at it (a project placed outside the root only).
    Result repointProject(const QString &app, const QString &user, const QString &folder, const QString &dir, Project *out);
    // move {location}, copy {name, info, location}, archive, delete: run in the background as the user
    // (nucleo-launch project), refused while a job of the project is active; follow them with projectOp().
    struct ProjectOp {
        QString id, op, app, user, project, state = QStringLiteral("running"), error, archive, newProject, started, ended;
        qint64 done = 0, total = 0;
        QJsonObject toJson() const;
    };
    Result startProjectOp(const QString &app, const QString &user, const QString &folder, const QString &op, const QJsonObject &body,
                          ProjectOp *out);
    Result projectOp(const QString &user, const QString &id, ProjectOp *out) const;
    QList<ProjectOp> projectOps(const QString &user) const;
    Result getProject(const QString &app, const QString &user, const QString &folder, Project *out);
    // patch: {name, archived}
    Result updateProject(const QString &app, const QString &user, const QString &folder, const QJsonObject &patch, Project *out);
    QString preferencesFile(const QString &user, const QString &app) const { return m_layout.preferencesFile(user, app); }
    // <root>/<user>/.nucleo, created as the user (through nucleo-launch) when missing.
    bool ensureUserDataDir(const QString &user, QString *error);
    QString jobPath(const Job &j) const { return dirOf(j); }
    bool reloadApps(QString *error);
    Result listJobs(const QString &app, const QString &user, const QString &folder, QList<Job> *out);
    Result getJob(const QString &app, const QString &user, const QString &folder, const QString &job, Job *out);
    // req: {task, title, params, parents, execution, submit}
    Result createJob(const QString &app, const QString &user, const QString &folder, const QJsonObject &req,
                     const SubmittedBy &by, Job *out);
    // patch: {title, params, parents, execution} (draft only), {notes} (any state)
    Result updateJob(const QString &app, const QString &user, const QString &folder, const QString &job,
                     const QJsonObject &patch, Job *out);
    // action: submit, hold, cancel, pause, resume, rerun, copy
    Result jobAction(const QString &app, const QString &user, const QString &folder, const QString &job,
                     const QString &action, const SubmittedBy &by, Job *out);
    // children: Refuse (has_children while it has any), Delete (every job below it too, none active), or Keep
    // (only this job; its children stay and still name it, and a waiting child stays waiting: CREMP's old runner).
    enum class Children { Refuse, Delete, Keep };
    Result deleteJob(const QString &app, const QString &user, const QString &folder, const QString &job, Children children = Children::Refuse);

    using QuickDone = std::function<void(const Result &, const QJsonObject &)>;
    // folder/job (optional): the quick request runs in that project or job folder (cwd and --dir) and may write app files there.
    // actor (optional): the person a service client acts for (X-Nucleo-Actor), marked_by of its training writes.
    void quick(const QString &app, const QString &user, const QString &name, const QJsonObject &args, QuickDone done,
               const QString &folder = {}, const QString &job = {}, const QString &actor = {});
    // A file under one of the app's file_roots, read as the user through nucleo-launch (at most 256 MiB).
    using FileDone = std::function<void(const Result &, const QByteArray &data)>;
    void readAppFile(const QString &app, const QString &user, const QString &root, const QString &path, FileDone done);

    // Adopts another program's project and job folders (docs/adopt.md): checks the whole manifest, then writes.
    // Run by `nucleo --local ... adopt` as the storage's user, with no other Nucleo using these projects.
    QJsonObject adopt(const QJsonObject &manifest, bool dryRun);

    // Check-and-repair (design §10.2). Empty filters mean all.
    QJsonObject check(const QString &app, const QString &user, const QString &folder, bool repair);

    QJsonObject status() const;
    void tick();

    // Jobs of an app that are running now (the AI relay follows its jobs' call files, docs/ai-link.md §5).
    QList<Job> runningJobs(const QString &app) const;
    // Extra fields for a job's resources.json and resource records (the AI usage: model, tokens, guard).
    void setResourcesExtra(std::function<QJsonObject(const Job &)> f) { m_resourcesExtra = std::move(f); }

signals:
    void jobChanged(const nucleo::Job &job);

private:
    struct Active {
        Job job;
        QPointer<QProcess> process;   // local: nucleo-run; or the validate / sbatch step in flight
        bool preparing = false;
        bool cancelRequested = false;
        bool reattached = false;      // local job found alive after a service restart
        qint64 peakRssKb = 0;
        double cpuS = 0;
        qint64 lastSeenSlurm = 0;     // epoch s
        qint64 finishingSince = 0;    // epoch s, waiting for exit_code
        QString slurmFinal;           // final SLURM state
        QJsonObject sacct;            // sacct record of a finished SLURM job
        int processExit = -1;
    };

    // Every project of a user (all apps), from the project.json files.
    QList<Project> allProjects(const QString &user) const;
    Result loadProject(const QString &app, const QString &user, const QString &folder, Project *out);
    bool readJob(const QString &dir, Job *out, QString *error) const;
    Result findJob(const QString &app, const QString &user, const QString &folder, const QString &job, Job *out);
    Result lock(const Project &p);
    Result lock(const QString &projectDir);
    Result appFor(const QString &app, const QString &user, const Registration **reg);
    bool commit(Job &job, std::optional<JobState> to, const QString &cause, const QString &by, Result *r = nullptr);
    QString key(const Job &j) const { return j.user + '/' + j.app + '/' + j.project + '/' + j.name; }
    Active *active(const Job &j) { auto it = m_active.find(key(j)); return it == m_active.end() ? nullptr : it->get(); }
    QString dirOf(const Job &j) const { return m_recorder.jobDir(j); }
    bool parentsWouldCycle(const Job &job, const QStringList &parents);
    QStringList childrenOf(const Job &job);

    void submitInternal(Job &job, const QString &by);
    void prepare(Active *a);
    void startLocal(Active *a);
    void startSlurm(Active *a);
    void onLocalEnded(Active *a, int processExit);
    void onSlurmEnded(Active *a, const QString &state, const QJsonObject &sacct);
    void finish(Active *a);
    // The job's last state, once its app-table rows are applied (docs/app-tables.md).
    void finishTables(const QString &k, const QString &cause, qint64 firstTry);
    void finishCommit(const QString &k, const QString &cause, const QString &tablesError);
    void startAfterInputs(Active *a);
    bool writesTables(const QString &app) const;
    void tablesTick();
    void tableRequestsTick(); // running tasks' readTableNow requests, every second
    // Runs work in its own thread (one per job at a time); done runs in the engine's thread.
    // Rows from MFF service routes ([service_source.<name>]) for a quick request: done(error, rows by "as").
    void fetchServiceRows(const QString &app, const QString &user, const QString &quickName, const QJsonArray &reads, const QJsonObject &args,
                          std::function<void(const QString &, const QJsonObject &)> done);
    // Where a quick request's time goes (logged when it takes more than 1 s): the table and service inputs read
    // by Nucleo, then the tools process (start to exit).
    struct QuickTiming { QElapsedTimer total; qint64 inputsMs = -1; qint64 toolsMs = -1; };
    void runQuick(const Registration *reg, const QString &user, const QString &name, const QStringList &launchArgs,
                  const QJsonObject &args, QuickDone done, const QString &actor, std::shared_ptr<QuickTiming> timing);
    // An app's training write (docs/training-store.md §7) made into bank examples (docs/ai-examples.md §8): its images
    // read ({root, path} as the user, {file} in the job folder, {sha256} from the old store), an "update" with no
    // image completed from the old store's record. The old store is read, never written.
    void prepareTraining(const QString &app, const QString &user, const QString &person, const QString &jobDir,
                         const QJsonObject &write, std::function<void(const PreparedWrite &)> done);
    // A prepared write's examples queued for the bank: {result: queued|repeat|skipped|failed, key, examples, reason?}.
    QJsonObject submitTraining(const PreparedWrite &p, const QString &user, const QString &version, const QString &clientPrefix);
    // A succeeded job's training.jsonl, sent to the bank; the outcome in training_state.json.
    void applyJobTraining(const Job &job);
    // Examples for mff-ai's training-data bank (docs/ai-examples.md §4.3): each one's two images read ({root, path}
    // as the user, or {file} in the job folder), then queued. done(results), one per example, in order.
    // clientPrefix (jobs): the client_id of an example that has none is <clientPrefix>#<line>.
    void sendExamples(const QString &app, const QString &user, const QString &jobDir, const QString &clientPrefix,
                      const QJsonArray &items, std::function<void(const QJsonArray &)> done);
    // A succeeded job's ai_examples.jsonl, queued; the outcome in ai_examples_state.json.
    void applyJobExamples(const Job &job);
    void runTableWorker(const QString &k, std::function<TablesOutcome()> work, std::function<void(const TablesOutcome &)> done);
    TablesApply tablesRequest(const Job &job, bool includeTail, bool final) const;
    void cancelThroughFinishing(Active *a);
    void runFollowUps(const Job &job);
    void forget(Active *a);
    void failStart(Active *a, const QString &cause, const QString &message);
    void writeRunFiles(Active *a, const QStringList &command);
    void writeInputs(const Job &job);
    QJsonObject resourcesFor(Active *a) const;

    void pollSlurm();
    void sampleLocal();
    void heartbeat();
    void recover();

    Config m_config;
    StorageLayout m_layout;
    Recorder m_recorder;
    Launcher m_launcher;
    QString m_instance;
    QHash<QString, Registration> m_apps;
    QHash<QString, std::shared_ptr<Active>> m_active;
    QSet<QString> m_locked;
    QTimer m_tick;
    QTimer m_slurmTimer;
    QTimer m_sampleTimer;
    QTimer m_heartbeat;
    QPointer<QProcess> m_slurmPoll;
    QTimer m_tablesTimer;
    QHash<QString, QThread *> m_tableWorkers;  // by job key
    QHash<QString, qint64> m_tablesSeenSize;   // tables.jsonl size at the last apply while running
    QHash<QString, qint64> m_tablesRetryAt;    // target not reachable: next try (epoch s)
    QHash<QString, QString> m_tablesError;
    QSet<QString> m_tableReads; // "<job key>#<n>" being read
    QNetworkAccessManager m_net; // service sources
    std::unique_ptr<TrainingStore> m_training;
    std::unique_ptr<AiExamples> m_examples;
    AppEvents m_appEvents;
    bool m_forwarding = false; // the old store's records being forwarded to the bank
    QHash<QString, ProjectOp> m_ops;   // by id
    QSet<QString> m_busyProjects;      // "<user>/<folder>" with an operation running
    bool checkLocation(const QString &user, const QString &location, QString *canonical, QString *error) const;     // an apply failed while running: the job fails at its end
    std::function<QJsonObject(const Job &)> m_resourcesExtra;
};

}
