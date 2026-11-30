#include "nucleo/core/Commands.h"
#include "nucleo/core/Paths.h"

#include <QHash>
#include <QRegularExpression>

namespace nucleo {

QString shellQuote(const QString &s)
{
    static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9_@%+=:,./-]+$"));
    if (!s.isEmpty() && plain.match(s).hasMatch())
        return s;
    QString q = s;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

QString commandLine(const QStringList &cmd)
{
    QStringList parts;
    for (const QString &c : cmd) parts << shellQuote(c);
    return parts.join(QLatin1Char(' '));
}

QProcessEnvironment toolsEnvironment(const QString &user, const QString &home, const Registration &reg, const Execution &ex)
{
    QProcessEnvironment env;
    env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/local/bin:/usr/bin:/bin"));
    env.insert(QStringLiteral("HOME"), home);
    env.insert(QStringLiteral("USER"), user);
    env.insert(QStringLiteral("LOGNAME"), user);
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    env.insert(QStringLiteral("NUCLEO_APP"), reg.app);
    if (!reg.configFile.isEmpty()) env.insert(QStringLiteral("NUCLEO_APP_CONFIG"), reg.configFile);
    for (auto it = reg.envVars.begin(); it != reg.envVars.end(); ++it) {
        QString v = it.value().toString();
        v.replace(QStringLiteral("${cpus}"), QString::number(ex.cpus));
        v.replace(QStringLiteral("${mem_mb}"), QString::number(ex.memMb));
        v.replace(QStringLiteral("${gpus}"), QString::number(ex.gpus));
        env.insert(it.key(), v);
    }
    return env;
}

QStringList setupPrefix(const Registration &reg)
{
    if (reg.modules.isEmpty() && reg.sources.isEmpty()) return {};
    QString script;
    if (!reg.modules.isEmpty()) {
        script += QStringLiteral("if ! type module >/dev/null 2>&1; then for f in /etc/profile.d/modules.sh /usr/share/lmod/lmod/init/bash; do "
                                 "[ -f \"$f\" ] && . \"$f\"; done; fi; ");
        for (const QString &m : reg.modules) script += QStringLiteral("module load %1 || exit 3; ").arg(shellQuote(m));
    }
    for (const QString &f : reg.sources) script += QStringLiteral(". %1 || exit 3; ").arg(shellQuote(f));
    script += QStringLiteral("exec \"$@\"");
    return {QStringLiteral("/bin/bash"), QStringLiteral("-c"), script, QStringLiteral("nucleo-setup")};
}

QStringList toolsCommand(const Registration &reg, const QStringList &args)
{
    return setupPrefix(reg) + QStringList{reg.toolsProgram} + args;
}

QStringList toolsRunCommand(const Registration &reg, const QString &jobDir)
{
    return toolsCommand(reg, {QStringLiteral("run"), QStringLiteral("--job-dir"), jobDir});
}

QStringList wrappedRunCommand(const QString &nucleoRun, const Registration &reg, const QString &jobDir)
{
    return QStringList{nucleoRun, QStringLiteral("--job-dir"), jobDir, QStringLiteral("--")} + toolsRunCommand(reg, jobDir);
}

QString slurmScript(const Job &job, const Registration &reg, const QString &dir, const QString &nucleoRun)
{
    const Execution &ex = job.execution;
    auto f = [&](const char *name) { return dir + QLatin1Char('/') + QLatin1String(name); };
    if (!ex.scriptTemplate.isEmpty()) {
        // The user's own template: Nucleo fills the tokens; the run line and the output files are always Nucleo's.
        // A *_LINE token is "#SBATCH ...\n" with its own newline, or nothing when not set; {{COMMAND}} ends with a
        // newline too (as CREMP's own templates expect: "{{PARTITION_LINE}}{{NODELIST_LINE}}#SBATCH ...").
        auto line = [](const QString &opt, const QString &v) { return v.isEmpty() ? QString() : QStringLiteral("#SBATCH --%1=%2\n").arg(opt, shellQuote(v)); };
        const QHash<QString, QString> v{
            {QStringLiteral("JOB_NAME"), QStringLiteral("%1_%2_%3").arg(job.app, job.project.section(QLatin1Char('_'), 0, 0), job.name)},
            {QStringLiteral("PARTITION_LINE"), line(QStringLiteral("partition"), ex.partition)},
            {QStringLiteral("ACCOUNT_LINE"), line(QStringLiteral("account"), ex.account)},
            {QStringLiteral("QOS_LINE"), line(QStringLiteral("qos"), ex.qos)},
            {QStringLiteral("NODELIST_LINE"), line(QStringLiteral("nodelist"), ex.nodelist)},
            {QStringLiteral("CPUS"), QString::number(ex.cpus)},
            {QStringLiteral("MEM_MB"), QString::number(ex.memMb)},
            {QStringLiteral("GRES_LINE"), ex.gpus > 0 ? QStringLiteral("#SBATCH --gres=gpu:%1%2\n").arg(ex.gpuType.isEmpty() ? QString() : shellQuote(ex.gpuType) + QLatin1Char(':')).arg(ex.gpus) : QString()},
            {QStringLiteral("WALLTIME"), ex.timeLimit},
            {QStringLiteral("WALLTIME_LINE"), line(QStringLiteral("time"), ex.timeLimit)},
            {QStringLiteral("CHDIR_LINE"), QStringLiteral("#SBATCH --chdir=%1\n").arg(shellQuote(dir))},
            {QStringLiteral("OUTPUT_LINE"), QStringLiteral("#SBATCH --output=%1\n").arg(shellQuote(f(jobfile::kSlurmOut)))},
            {QStringLiteral("ERROR_LINE"), QStringLiteral("#SBATCH --error=%1\n").arg(shellQuote(f(jobfile::kSlurmErr)))},
            // Modules, sourced scripts and the registration's variables are already in the run line and the job's environment.
            {QStringLiteral("MODULES"), QString()},
            {QStringLiteral("ENV_VARS"), QString()},
            {QStringLiteral("COMMAND"), QStringLiteral("exec %1\n").arg(commandLine(wrappedRunCommand(nucleoRun, reg, dir)))}};
        QString s = ex.scriptTemplate;
        for (auto it = v.cbegin(); it != v.cend(); ++it) s.replace(QStringLiteral("{{%1}}").arg(it.key()), it.value());
        return s.endsWith(QLatin1Char('\n')) ? s : s + QLatin1Char('\n');
    }
    QString s = QStringLiteral("#!/bin/bash\n");
    s += QStringLiteral("#SBATCH --job-name=%1\n").arg(shellQuote(QStringLiteral("%1_%2_%3").arg(job.app, job.project.section(QLatin1Char('_'), 0, 0), job.name)));
    if (!ex.partition.isEmpty()) s += QStringLiteral("#SBATCH --partition=%1\n").arg(shellQuote(ex.partition));
    if (!ex.account.isEmpty()) s += QStringLiteral("#SBATCH --account=%1\n").arg(shellQuote(ex.account));
    if (!ex.qos.isEmpty()) s += QStringLiteral("#SBATCH --qos=%1\n").arg(shellQuote(ex.qos));
    if (!ex.nodelist.isEmpty()) s += QStringLiteral("#SBATCH --nodelist=%1\n").arg(shellQuote(ex.nodelist));
    s += QStringLiteral("#SBATCH --ntasks=1\n#SBATCH --cpus-per-task=%1\n").arg(ex.cpus);
    if (ex.memMb > 0) s += QStringLiteral("#SBATCH --mem=%1M\n").arg(ex.memMb);
    if (ex.gpus > 0) s += QStringLiteral("#SBATCH --gres=gpu:%1%2\n").arg(ex.gpuType.isEmpty() ? QString() : shellQuote(ex.gpuType) + QLatin1Char(':')).arg(ex.gpus);
    if (!ex.timeLimit.isEmpty()) s += QStringLiteral("#SBATCH --time=%1\n").arg(shellQuote(ex.timeLimit));
    s += QStringLiteral("#SBATCH --chdir=%1\n#SBATCH --output=%2\n#SBATCH --error=%3\n")
             .arg(shellQuote(dir), shellQuote(f(jobfile::kSlurmOut)), shellQuote(f(jobfile::kSlurmErr)));
    s += QStringLiteral("exec %1\n").arg(commandLine(wrappedRunCommand(nucleoRun, reg, dir)));
    return s;
}

QString rerunScript(const Job &job, const Registration &reg, const QString &dir, const QProcessEnvironment &env)
{
    QString sh = QStringLiteral("#!/bin/bash\n# Re-runs %1 %2 %3 by hand (debugging). Does not change Nucleo's records.\n"
                                "cd %4 || exit 1\n").arg(job.app, job.project, job.name, shellQuote(dir));
    QStringList envArgs;
    for (const QString &k : env.keys()) envArgs << shellQuote(k + QLatin1Char('=') + env.value(k));
    sh += QStringLiteral("exec env -i %1 %2\n").arg(envArgs.join(QLatin1Char(' ')), commandLine(toolsRunCommand(reg, dir)));
    return sh;
}

}
