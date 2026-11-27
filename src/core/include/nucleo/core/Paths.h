#pragma once
#include <QDate>
#include <QString>

namespace nucleo {

// <storage root>/<user>/<app>/<project folder>/<job>/ (design §6.1)
class StorageLayout {
public:
    explicit StorageLayout(QString root = {});
    QString root() const { return m_root; }
    QString userDir(const QString &user) const;
    QString appDir(const QString &user, const QString &app) const;
    QString projectsIndex(const QString &user, const QString &app) const; // projects.json
    QString projectDir(const QString &user, const QString &app, const QString &folder) const;
    QString jobDir(const QString &user, const QString &app, const QString &folder, const QString &job) const;
    // Path relative to the storage root (what the records store).
    QString relative(const QString &absolutePath) const;

private:
    QString m_root;
};

// Letters, digits, '_' and '-'; spaces become '_'; everything else dropped (CREMP's sanitizeName).
QString sanitizeName(const QString &name);
// P<n>_<name>_<ddMMyy>, or P<n>_<ddMMyy> with no name.
QString projectFolderName(int number, const QString &name, const QDate &date);
// Names the API accepts as user, app, project folder or job: no '/', no "..", not empty.
bool isSafePathPart(const QString &part);

namespace jobfile {
inline constexpr char kJob[] = "job.json";
inline constexpr char kParams[] = "params.json";
inline constexpr char kInputs[] = "inputs.json";
inline constexpr char kCommand[] = "command.txt";
inline constexpr char kRerun[] = "rerun.sh";
inline constexpr char kSlurmScript[] = "slurm_script.sh";
inline constexpr char kSlurmOut[] = "slurm.out";
inline constexpr char kSlurmErr[] = "slurm.err";
inline constexpr char kStdout[] = "stdout.log";
inline constexpr char kStderr[] = "stderr.log";
inline constexpr char kTaskLog[] = "task.log";
inline constexpr char kDebugLog[] = "debug.log";
inline constexpr char kEvents[] = "events.jsonl";
inline constexpr char kEnvironment[] = "environment.txt";
inline constexpr char kTiming[] = "timing.json";
inline constexpr char kResources[] = "resources.json";
inline constexpr char kProgress[] = "progress.json";
inline constexpr char kLive[] = "live.jsonl";
inline constexpr char kOutputs[] = "outputs.json";
inline constexpr char kExitCode[] = "exit_code";
inline constexpr char kAttempts[] = "attempts";
}

}
