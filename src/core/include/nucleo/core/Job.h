#pragma once
#include "nucleo/core/JobState.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace nucleo {

// Resources and placement of one job (job.json "execution"). mode is "local" or "slurm".
struct Execution {
    QString mode;
    int cpus = 1;
    int memMb = 0;
    int gpus = 0;
    QString gpuType;
    QString partition;
    QString timeLimit; // HH:MM:SS
    QString account;
    QString qos;
    QString nodelist;  // SLURM: pin the job to these nodes (sbatch --nodelist), e.g. "gpu5"
    QString scriptTemplate; // SLURM: the user's own sbatch script with {{TOKENS}} (slurmTemplateTokens()); empty: Nucleo's
    QString slurmJobId;
    QString slurmState;

    QJsonObject toJson() const;
    static Execution fromJson(const QJsonObject &o);
};

// Process of a local job, used by recovery after a service restart (design §4).
struct LocalProcess {
    QString host;
    qint64 pid = 0;
    qint64 pidStartTime = 0; // /proc/<pid>/stat field 22
    bool isSet() const { return pid > 0; }
    QJsonObject toJson() const;
    static LocalProcess fromJson(const QJsonObject &o);
};

struct SubmittedBy {
    QString user;
    QString client; // desktop | web | cli | service
    QString host;
    QString onBehalfOf; // a service client's own user (e.g. the MFF user who pressed Rescan), recorded only
    QString key;        // a service client's key for the job (e.g. "mx:folder:12"): POST /apps/<app>/submit
    QJsonObject toJson() const;
    static SubmittedBy fromJson(const QJsonObject &o);
};

// The job record. job.json (schema 1) is its only on-disk form and the truth (design §6.2).
struct Job {
    static constexpr int kSchema = 1;

    QString app;
    QString user;
    QString project; // project folder name
    QString name;    // J<n>
    QString task;
    QString title;
    JobState state = JobState::Draft;
    int attempt = 1;
    QString runId;
    QStringList parents;
    bool stale = false;
    QString notes;
    Execution execution;
    LocalProcess local;
    SubmittedBy submittedBy;
    QString created;
    QString updated;
    QString queuedAt;
    QString started;
    QString ended;
    std::optional<int> exitCode;
    QString error;
    QString nucleoVersion;
    QString toolsVersion;
    // A job adopted from another program's folder (docs/adopt.md): what it was there, as given, plus
    // {"kind": "adopted", "time", "by"}. Empty for a job made by Nucleo.
    QJsonObject origin;
    bool rerunnable = true; // false: a rerun is refused (an adopted job whose task cannot run any more)

    QJsonObject toJson() const;
    // Refuses an unknown schema or state (no fallback readers).
    static bool fromJson(const QJsonObject &o, Job *out, QString *error);
};

} // namespace nucleo
