#pragma once
#include "RecordDb.h"

#include "nucleo/core/Job.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Project.h"

#include <QHash>
#include <QSet>
#include <memory>
#include <optional>

namespace nucleo {

struct Config;

// The only writer of the three records (design §10): job.json / project.json first (the truth),
// then the project's SQLite file, then the app's MariaDB database. A failure in step 2 or 3 does
// not undo step 1: the job is listed as "behind" and rebuilt later from its files.
class Recorder {
public:
    Recorder(const Config &config, StorageLayout layout);
    ~Recorder();

    const StorageLayout &layout() const { return m_layout; }

    bool writeProject(const Project &p, QString *error);
    // First record of a new job (state draft, event "created").
    bool create(Job &job, const QString &by, QString *error);
    // Writes a job. With `to`, moves its state (checked against the transition table) and records
    // the event (events.jsonl, timing.json). Returns false only when job.json could not be written.
    bool commit(Job &job, std::optional<JobState> to, const QString &cause, const QString &by, QString *error);
    // At finishing: output files and resources into the SQL records.
    void recordResults(const Job &job, const QJsonArray &files, const QJsonObject &resources);
    void setTimingPhases(const Job &job, const QJsonArray &phases);
    void removeJob(const Job &job);
    // Before its folder moves or goes: the project's SQLite file is closed (opened again when next used).
    void closeProject(const QString &user, const QString &folder);
    // A project deleted or archived: its MariaDB rows go (its SQLite file went with its folder).
    void removeProject(const QString &user, const QString &app, const QString &folder);

    // An adopted job (docs/adopt.md): its first job.json, events.jsonl (one "adopted" event) and timing.json,
    // written into `dir` (the job's folder while it is still being prepared under another name). The caller
    // renames the folder into place and then calls rebuildJob.
    bool adopt(const Job &job, const QString &dir, const QJsonObject &timing, QString *error);
    // Rebuilds a job's rows in both SQL records from its files. Returns false with *error on failure.
    bool rebuildJob(const Job &job, QString *error);
    bool rebuildProject(const Project &p, QString *error);

    QStringList behind() const;  // "user/app/folder/job" keys
    void retryBehind();

    // Records, opened on demand (nullptr with *error when they cannot be opened).
    RecordDb *sqlite(const QString &user, const QString &app, const QString &folder, QString *error);
    RecordDb *mariadb(const QString &app, QString *error);
    // False for a local Nucleo (nucleo --local, a user's own run): its records are job.json and SQLite only.
    // MariaDB has one account, the service's (design §16 Q1), so a local run never tries it.
    bool mariaUsed() const;

    QString jobDir(const Job &j) const { return m_layout.jobDir(j.user, j.project, j.name); }

private:
    void writeSql(const Job &job, int eventSeq, const QJsonObject &event);
    QString key(const Job &j) const { return j.user + '/' + j.app + '/' + j.project + '/' + j.name; }

    const Config &m_config;
    StorageLayout m_layout;
    QHash<QString, std::shared_ptr<RecordDb>> m_sqlite;
    QHash<QString, std::shared_ptr<RecordDb>> m_maria;
    QHash<QString, qint64> m_mariaRetryAt;
    QHash<QString, Job> m_behind;
};

}
