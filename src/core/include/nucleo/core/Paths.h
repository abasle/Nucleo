#pragma once
#include <QDate>
#include <QString>

namespace nucleo {

// <storage root>/<user>/<project folder>/<job>/ (design §6.1, the user's layout of 28/11/2026).
// Nucleo's own data: <root>/.nucleo/ and <root>/<user>/.nucleo/ (a Unix user name cannot start
// with a dot, so these never clash with a user's folder). The app of a project is in project.json.
class StorageLayout {
public:
    explicit StorageLayout(QString root = {});
    QString root() const { return m_root; }
    QString dataDir() const;                                    // <root>/.nucleo
    QString userDir(const QString &user) const;                 // <root>/<user>
    QString userDataDir(const QString &user) const;             // <root>/<user>/.nucleo
    QString projectsIndex(const QString &user) const;           // <root>/<user>/.nucleo/projects.json
    QString preferencesFile(const QString &user, const QString &app) const; // .../.nucleo/preferences-<app>.json
    QString projectDir(const QString &user, const QString &folder) const;
    QString jobDir(const QString &user, const QString &folder, const QString &job) const;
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
inline constexpr char kIo[] = "io.json";
inline constexpr char kAttempts[] = "attempts";
inline constexpr char kTables[] = "tables.jsonl";            // app table writes (tools), docs/app-tables.md
inline constexpr char kTablesState[] = "tables_state.json";  // how far the service applied them (Nucleo)
inline constexpr char kTraining[] = "training.jsonl";        // AI training-data writes (tools), docs/training-store.md §7
inline constexpr char kTrainingState[] = "training_state.json"; // what the service recorded from them (Nucleo)
inline constexpr char kAiExamples[] = "ai_examples.jsonl";      // examples for mff-ai's training-data bank (tools), docs/ai-examples.md §4.3
inline constexpr char kAiExamplesState[] = "ai_examples_state.json"; // what the service queued from them (Nucleo)
inline constexpr char kTableInputPrefix[] = "table_input_";  // table_input_<name>.jsonl: rows read before the start (Nucleo)
}

}
