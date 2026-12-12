#pragma once
#include "nucleo/tools/Task.h"
#include "nucleo/tools/TaskLog.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <functional>
#include <memory>

namespace nucleo::tools {

// What a running task can use. Owned by ToolsProgram for one run.
class TaskContext {
public:
    TaskContext(QString jobDir, QString runId, QJsonObject params, QList<InputJob> inputs);

    const QString &jobDir() const { return m_jobDir; }
    const QString &runId() const { return m_runId; }
    const QJsonObject &params() const { return m_params; }
    const QList<InputJob> &inputs() const { return m_inputs; }
    const InputJob *input(const QString &job) const;

    // Typed parameter values (the defaults of the task JSON are already filled in by Nucleo).
    QString paramString(const QString &id) const { return m_params.value(id).toString(); }
    int paramInt(const QString &id) const { return m_params.value(id).toInt(); }
    double paramDouble(const QString &id) const { return m_params.value(id).toDouble(); }
    bool paramBool(const QString &id) const { return m_params.value(id).toBool(); }
    QStringList paramList(const QString &id) const;

    // The app's configuration file named in its registration ("config"); empty object when there is none.
    // Read as the user running the task: never put secrets in it (GET /apps/<app>/config serves it too).
    QJsonObject appConfig();
    QString appConfigPath() const;
    // The user's own folder for this app, $HOME/.config/nucleo/<app> (not created here): where a task finds
    // per-user settings and secrets (mode 0600 files written by the user or the app's window). Tasks run as
    // the user, so nobody else's job can read them, and nothing there enters params.json or the records.
    static QString userAppDir();

    TaskLog &log() { return m_log; }
    DebugLog &debug() { return m_debug; }

    // progress.json, rewritten each call.
    void progress(double fraction, const QString &message);
    // Starts a named phase (ends the previous one); phases go to timing.json through outputs.json.
    void phase(const QString &name);
    // live.jsonl line for the window's plots.
    void live(const QString &type, const QJsonObject &data);
    // Runs an external program; its terminal output goes to this program's stdout/stderr
    // (captured into stdout.log/stderr.log by nucleo-run). The command line goes to debug.log.
    // Returns the exit code, or -1 when it could not start or was cancelled.
    int runCommand(const QString &program, const QStringList &args);

    void addOutputFile(const QString &path, const QString &kind);
    void setResult(const QString &key, const QJsonValue &value);
    // App tables (registration "app_tables", docs/app-tables.md). A task never opens a database: these calls
    // append to tables.jsonl and Nucleo's service applies them, up to each tableCommit(), while the job runs.
    // Values may be plain JSON, ref(table, key) (the id of that row) or now() (the service's UTC time).
    void tableUpsert(const QString &table, const QJsonObject &row);
    void tableUpdate(const QString &table, const QJsonObject &set, const QJsonObject &where);
    // A commit point: what was written since the last one is applied in one transaction. Lines after the last
    // commit point are applied only when the job succeeds.
    void tableCommit();
    // AI training data (registration "training_cases", docs/training-store.md §7): one write per call, appended to
    // training.jsonl; Nucleo records them once the job has succeeded. An image is {"file": "<path in the job folder>"},
    // {"root", "path"} (a file_roots file) or {"sha256"}.
    void trainingWrite(const QJsonObject &write);
    // An example for mff-ai's training-data bank (registration "ai_examples", docs/ai-examples.md §4.3): appended to
    // ai_examples.jsonl; Nucleo checks and queues it once the job has succeeded. {area, task, session, label,
    // acquisition, captured?, client_id?, raw, marked}; an image is {"file": "<path in the job folder>"} or
    // {"root", "path"} (a file_roots file). Never put a project, sample, user, barcode or path in label or acquisition.
    void aiExample(const QJsonObject &example);
    static QJsonObject ref(const QString &table, const QJsonObject &key) { return {{"$ref", QJsonObject{{"table", table}, {"key", key}}}}; }
    static QJsonObject now() { return {{"$now", true}}; }
    // Rows the service read before the start (the task's "table_inputs"): table_input_<table>.jsonl.
    QString tableInputPath(const QString &table) const;
    // Calls f for each row until it returns false. False with *error when the file is missing or a line is not JSON.
    bool readTableInput(const QString &table, const std::function<bool(const QJsonObject &)> &f, QString *error = nullptr) const;
    // A fresh read while the task runs (e.g. the excluded places, before each piece of disc work): the service reads
    // the table now and the rows go to f. False with *error when the read failed, timed out, or the job was cancelled:
    // then the task must not go on as if it had the rows. Only for a job Nucleo runs (not `try`).
    bool readTableNow(const QString &table, const QStringList &columns, const QJsonObject &where,
                      const std::function<bool(const QJsonObject &)> &f, QString *error = nullptr, int timeoutS = 120);

    // Set when the tools program receives SIGTERM (cancel). Tasks check it and stop.
    static bool isCancelRequested();

    // For ToolsProgram.
    QJsonObject outputsJson(int exitCode) const;
    void endPhases();
    void closeTables();

private:
    QString m_jobDir;
    QString m_runId;
    QJsonObject m_params;
    QList<InputJob> m_inputs;
    DebugLog m_debug;
    TaskLog m_log;
    QJsonArray m_files;
    QJsonObject m_results;
    QJsonArray m_phases;
    QString m_phaseName;
    QString m_phaseStart;
    std::unique_ptr<QFile> m_tables;
    std::unique_ptr<QFile> m_training;
    std::unique_ptr<QFile> m_examples;
    int m_tableRequests = 0;
    void tableLine(const QJsonObject &line);
};

}
