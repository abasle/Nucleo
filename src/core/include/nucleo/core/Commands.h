#pragma once
#include "nucleo/core/Job.h"
#include "nucleo/core/Registration.h"

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace nucleo {

QString shellQuote(const QString &s);
QString commandLine(const QStringList &cmd);

// Clean environment of a tools program (design §9.1): PATH, HOME, USER, LOGNAME, LANG,
// QT_QPA_PLATFORM=offscreen, NUCLEO_APP, NUCLEO_APP_CONFIG (the registration's "config" file, when set),
// then the registration's environment.vars with ${cpus}, ${mem_mb}, ${gpus} substituted. Built by nucleo-launch as the user; also written into rerun.sh.
QProcessEnvironment toolsEnvironment(const QString &user, const QString &home, const Registration &reg, const Execution &ex);

// The registration's environment setup (modules, source scripts) as a command prefix:
// bash -c '<setup>; exec "$@"' nucleo-setup ... ; empty when the app has none.
QStringList setupPrefix(const Registration &reg);
// [setup prefix] <tools> <args>
QStringList toolsCommand(const Registration &reg, const QStringList &args);
// [setup prefix] <tools> run --job-dir <dir>
QStringList toolsRunCommand(const Registration &reg, const QString &jobDir);
// nucleo-run --job-dir <dir> -- <tools> run --job-dir <dir>
QStringList wrappedRunCommand(const QString &nucleoRun, const Registration &reg, const QString &jobDir);
// The whole sbatch script of a SLURM job (design §9.2).
QString slurmScript(const Job &job, const Registration &reg, const QString &jobDir, const QString &nucleoRun);
// rerun.sh: the same command and environment by hand, without touching the records.
QString rerunScript(const Job &job, const Registration &reg, const QString &jobDir, const QProcessEnvironment &env);

}
