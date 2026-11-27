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
