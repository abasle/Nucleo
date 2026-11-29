#pragma once
#include "nucleo/tools/Task.h"
#include "nucleo/tools/TaskLog.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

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
    // One row for the app table <table> (registration "app_tables", design §16 Q2), appended to
    // table_<table>.jsonl in the job folder. Recording these rows into SQLite and MariaDB is not built yet.
    void addTableRow(const QString &table, const QJsonObject &row);

    // Set when the tools program receives SIGTERM (cancel). Tasks check it and stop.
    static bool isCancelRequested();

    // For ToolsProgram.
    QJsonObject outputsJson(int exitCode) const;
    void endPhases();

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
};

}
