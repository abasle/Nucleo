// Engine: scheduler, local and SLURM execution, finishing, recovery (design §4, §8, §9).
#include "Engine.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QSysInfo>
#include <QUuid>
#include <algorithm>
#include <unistd.h>

namespace nucleo {

namespace {
QString jf(const QString &dir, const char *name) { return dir + QLatin1Char('/') + QLatin1String(name); }
qint64 nowS() { return QDateTime::currentSecsSinceEpoch(); }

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

enum class SlurmGroup { Queued, Running, Ended, Unknown };
SlurmGroup slurmGroup(const QString &s)
{
    static const QStringList queued{"PENDING", "CONFIGURING", "REQUEUED", "REQUEUE_HOLD", "REQUEUE_FED", "RESV_DEL_HOLD"};
    static const QStringList running{"RUNNING", "COMPLETING", "STAGE_OUT", "SIGNALING", "SUSPENDED", "STOPPED", "RESIZING"};
    static const QStringList ended{"COMPLETED", "CANCELLED", "FAILED", "TIMEOUT", "OUT_OF_MEMORY", "NODE_FAIL", "BOOT_FAIL",
                                   "DEADLINE", "PREEMPTED", "SPECIAL_EXIT", "REVOKED"};
    if (queued.contains(s)) return SlurmGroup::Queued;
    if (running.contains(s)) return SlurmGroup::Running;
    if (ended.contains(s)) return SlurmGroup::Ended;
    return SlurmGroup::Unknown;
}

QString slurmState(const QJsonObject &job)
{
    const QJsonValue v = job.contains("job_state") ? job.value("job_state") : job.value("state").toObject().value("current");
    return v.isArray() ? v.toArray().first().toString() : v.toString();
}

qint64 slurmNumber(const QJsonValue &v)
{
    return v.isObject() ? v.toObject().value("number").toInteger() : v.toInteger();
}

qint64 dirSizeBytes(const QString &dir)
{
    qint64 total = 0;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) total += it.nextFileInfo().size();
    return total;
}

QJsonObject parseJsonOutput(const QByteArray &out)
{
    const QJsonDocument d = QJsonDocument::fromJson(out);
    return d.isObject() ? d.object() : QJsonObject();
}
} // namespace

// ---------------------------------------------------------------- scheduler

void Engine::tick()
{
    // Copy: commits change m_active.
    QList<std::shared_ptr<Active>> list = m_active.values();
    std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
        return std::make_pair(a->job.queuedAt, a->job.updated) < std::make_pair(b->job.queuedAt, b->job.updated);
    });

    int localJobs = 0, localCpus = 0, localGpus = 0;
    for (const auto &a : list) {
        const bool local = a->job.execution.mode == QLatin1String("local");
        const bool holds = a->job.state == JobState::Running || a->job.state == JobState::Paused
                           || (a->job.state == JobState::Queued && (a->preparing || a->process));
        if (local && holds) { localJobs++; localCpus += a->job.execution.cpus; localGpus += a->job.execution.gpus; }
    }

    for (const auto &sp : list) {
        Active *a = sp.get();
        Job &job = a->job;
        if (job.state == JobState::Waiting) {
            QString blocker, cause;
            bool ready = true;
            for (const QString &p : std::as_const(job.parents)) {
                Job pj;
                if (!getJob(job.app, job.user, job.project, p, &pj).ok()) { cause = QStringLiteral("parent_missing:") + p; break; }
                if (pj.state == JobState::Failed) { cause = QStringLiteral("parent_failed:") + p; break; }
                if (pj.state == JobState::Cancelled) { cause = QStringLiteral("parent_cancelled:") + p; break; }
                if (pj.state != JobState::Succeeded) ready = false;
            }
            if (!cause.isEmpty()) {
                job.error = QStringLiteral("parent did not succeed (%1)").arg(cause);
                commit(job, JobState::Failed, cause, QStringLiteral("scheduler"));
            } else if (ready) {
                commit(job, JobState::Queued, QStringLiteral("parents_succeeded"), QStringLiteral("scheduler"));
            }
        } else if (job.state == JobState::Queued && !a->preparing && !a->process && job.execution.slurmJobId.isEmpty()) {
            if (job.execution.mode == QLatin1String("local")) {
                if (localJobs + 1 > m_config.maxJobs || localCpus + job.execution.cpus > m_config.maxCpus
                    || localGpus + job.execution.gpus > m_config.maxGpus)
                    continue; // does not fit now; smaller jobs behind it may
                localJobs++;
                localCpus += job.execution.cpus;
                localGpus += job.execution.gpus;
            }
            prepare(a);
        } else if (job.state == JobState::Finishing && a->finishingSince > 0) {
            finish(a); // SLURM job waiting for its exit_code file
        } else if ((job.state == JobState::Running || job.state == JobState::Paused) && a->reattached
                   && !processAlive(job.local.pid, job.local.pidStartTime)) {
            onLocalEnded(a, -1);
        }
    }
}

void Engine::writeInputs(const Job &job)
{
    QJsonArray parents;
    for (const QString &p : job.parents) {
        Job pj;
        if (!getJob(job.app, job.user, job.project, p, &pj).ok()) continue;
        QJsonObject outputs;
        readJsonObject(jf(dirOf(pj), jobfile::kOutputs), &outputs, nullptr);
        parents.append(QJsonObject{{"job", pj.name}, {"task", pj.task}, {"state", toString(pj.state)},
                                   {"folder", dirOf(pj)}, {"outputs", outputs}});
    }
    writeJsonAtomic(jf(dirOf(job), jobfile::kInputs), {{"schema", 1}, {"parents", parents}}, nullptr);
}

void Engine::failStart(Active *a, const QString &cause, const QString &message)
{
    a->preparing = false;
    a->job.error = message;
    appendText(jf(dirOf(a->job), jobfile::kTaskLog), displayStampNow() + QStringLiteral(" [ERROR] ") + message + QLatin1Char('\n'), nullptr);
    commit(a->job, JobState::Failed, cause, QStringLiteral("service"));
}

void Engine::prepare(Active *a)
{
    Job &job = a->job;
    const Registration &reg = m_apps.value(job.app);
    QString e;
    if (!m_launcher.canActFor(job.user, &e)) { failStart(a, QStringLiteral("forbidden_user"), e); return; }
    a->preparing = true;
    a->cancelRequested = false;
    job.runId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    writeInputs(job);
    if (!commit(job, std::nullopt, {}, QStringLiteral("service"))) { a->preparing = false; return; }

    const QString dir = dirOf(job);
    auto *p = new QProcess(this);
    a->process = p;
    m_launcher.prepare(*p, job.user, m_launcher.environment(job.user, reg, job.execution), dir);
    auto timer = new QTimer(p);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, p, [p] { p->kill(); });
    const QString k = key(job);
    connect(p, &QProcess::finished, this, [this, p, k](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        Active *a = it->get();
        a->process = nullptr;
        const QJsonObject res = parseJsonOutput(p->readAllStandardOutput().trimmed());
        if (status != QProcess::NormalExit || res.isEmpty()) {
            failStart(a, QStringLiteral("validate_failed"), QStringLiteral("validation did not answer (timeout or crash): %1")
                                                                  .arg(QString::fromUtf8(p->readAllStandardError()).trimmed()));
            return;
        }
        if (code != 0 || !res.value("ok").toBool()) {
            QStringList msgs;
            for (const auto &v : res.value("errors").toArray())
                msgs << v.toObject().value("param").toString() + QStringLiteral(": ") + v.toObject().value("message").toString();
            failStart(a, QStringLiteral("validate_failed"), QStringLiteral("invalid parameters: ") + msgs.join(QStringLiteral("; ")));
            return;
        }
        if (a->job.execution.mode == QLatin1String("slurm")) startSlurm(a); else startLocal(a);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, k](QProcess::ProcessError pe) {
        if (pe != QProcess::FailedToStart) return;
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        (*it)->process = nullptr;
        failStart(it->get(), QStringLiteral("validate_failed"), QStringLiteral("cannot start %1: %2").arg(p->program(), p->errorString()));
    });
    p->start(reg.toolsProgram, {QStringLiteral("validate"), QStringLiteral("--task"), job.task, QStringLiteral("--params"),
                                jf(dir, jobfile::kParams), QStringLiteral("--inputs"), jf(dir, jobfile::kInputs)});
    timer->start(30000);
}

void Engine::writeRunFiles(Active *a, const QStringList &command)
{
    const Job &job = a->job;
    const QString dir = dirOf(job);
    const Registration &reg = m_apps.value(job.app);
    QFile::remove(jf(dir, jobfile::kCommand));
    appendText(jf(dir, jobfile::kCommand), commandLine(command) + QLatin1Char('\n'), nullptr);
    // rerun.sh: the same command and environment, by hand, without touching the records.
    const QProcessEnvironment env = m_launcher.environment(job.user, reg, job.execution);
    QString sh = QStringLiteral("#!/bin/bash\n# Re-runs %1 %2 %3 by hand (debugging). Does not change Nucleo's records.\n"
                                "cd %4 || exit 1\n").arg(job.app, job.project, job.name, shellQuote(dir));
    for (const QString &m : reg.modules) sh += QStringLiteral("module load %1\n").arg(shellQuote(m));
    QStringList envArgs;
    for (const QString &k : env.keys()) envArgs << shellQuote(k + QLatin1Char('=') + env.value(k));
    sh += QStringLiteral("exec env -i %1 %2\n").arg(envArgs.join(QLatin1Char(' ')), commandLine(command));
    QFile::remove(jf(dir, jobfile::kRerun));
    appendText(jf(dir, jobfile::kRerun), sh, nullptr);
    QFile::setPermissions(jf(dir, jobfile::kRerun), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup);
}

void Engine::startLocal(Active *a)
{
    Job &job = a->job;
    const Registration &reg = m_apps.value(job.app);
    const QString dir = dirOf(job);
    const QStringList tools{reg.toolsProgram, QStringLiteral("run"), QStringLiteral("--job-dir"), dir};
    const QStringList command = QStringList{m_config.nucleoRun, QStringLiteral("--job-dir"), dir, QStringLiteral("--")} + tools;
    writeRunFiles(a, tools);

    auto *p = new QProcess(this);
    a->process = p;
    m_launcher.prepare(*p, job.user, m_launcher.environment(job.user, reg, job.execution), dir);
    p->setStandardOutputFile(QProcess::nullDevice());
    p->setStandardErrorFile(QProcess::nullDevice());
    p->setChildProcessModifier([] { ::setpgid(0, 0); }); // own process group: cancel/pause reach every child
    const QString k = key(job);
    connect(p, &QProcess::started, this, [this, p, k] {
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        Active *a = it->get();
        a->preparing = false;
        a->job.local = {QSysInfo::machineHostName(), p->processId(), processStartTime(p->processId())};
        commit(a->job, JobState::Running, QStringLiteral("process_started"), QStringLiteral("service"));
    });
    connect(p, &QProcess::finished, this, [this, p, k](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        (*it)->process = nullptr;
        onLocalEnded(it->get(), status == QProcess::NormalExit ? code : -1);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, k](QProcess::ProcessError pe) {
        if (pe != QProcess::FailedToStart) return;
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        (*it)->process = nullptr;
        failStart(it->get(), QStringLiteral("start_failed"), QStringLiteral("cannot start %1: %2").arg(p->program(), p->errorString()));
    });
    p->start(command.first(), command.mid(1));
}

void Engine::onLocalEnded(Active *a, int processExit)
{
    a->processExit = processExit;
    const bool reattached = a->reattached;
    a->reattached = false;
    if (a->cancelRequested) {
        m_recorder.recordResults(a->job, {}, resourcesFor(a));
        writeJsonAtomic(jf(dirOf(a->job), jobfile::kResources), resourcesFor(a), nullptr);
        a->job.exitCode = processExit;
        commit(a->job, JobState::Cancelled, QStringLiteral("cancel"), QStringLiteral("service"));
        return;
    }
    if (a->job.state == JobState::Paused) // ended while stopped (killed)
        commit(a->job, JobState::Running, QStringLiteral("process_exited_while_paused"), QStringLiteral("service"));
    // A re-attached process is not our child: its exit code comes from the exit_code file in finish().
    const QString cause = reattached ? QStringLiteral("process_ended_after_restart") : QStringLiteral("process_exited:%1").arg(processExit);
    if (!commit(a->job, JobState::Finishing, cause, QStringLiteral("service")))
        return;
    finish(a);
}

void Engine::startSlurm(Active *a)
{
    Job &job = a->job;
    const Registration &reg = m_apps.value(job.app);
    const QString dir = dirOf(job);
    const Execution &ex = job.execution;
    const QStringList tools{reg.toolsProgram, QStringLiteral("run"), QStringLiteral("--job-dir"), dir};
    writeRunFiles(a, tools);

    QString s = QStringLiteral("#!/bin/bash\n");
    s += QStringLiteral("#SBATCH --job-name=%1\n").arg(shellQuote(QStringLiteral("%1_%2_%3").arg(job.app, job.project.section(QLatin1Char('_'), 0, 0), job.name)));
    if (!ex.partition.isEmpty()) s += QStringLiteral("#SBATCH --partition=%1\n").arg(ex.partition);
    if (!ex.account.isEmpty()) s += QStringLiteral("#SBATCH --account=%1\n").arg(ex.account);
    if (!ex.qos.isEmpty()) s += QStringLiteral("#SBATCH --qos=%1\n").arg(ex.qos);
    s += QStringLiteral("#SBATCH --ntasks=1\n#SBATCH --cpus-per-task=%1\n").arg(ex.cpus);
    if (ex.memMb > 0) s += QStringLiteral("#SBATCH --mem=%1M\n").arg(ex.memMb);
    if (ex.gpus > 0) s += QStringLiteral("#SBATCH --gres=gpu:%1%2\n").arg(ex.gpuType.isEmpty() ? QString() : ex.gpuType + QLatin1Char(':')).arg(ex.gpus);
    if (!ex.timeLimit.isEmpty()) s += QStringLiteral("#SBATCH --time=%1\n").arg(ex.timeLimit);
    s += QStringLiteral("#SBATCH --chdir=%1\n#SBATCH --output=%2\n#SBATCH --error=%3\n")
             .arg(dir, jf(dir, jobfile::kSlurmOut), jf(dir, jobfile::kSlurmErr));
    for (const QString &m : reg.modules) s += QStringLiteral("module load %1\n").arg(shellQuote(m));
    s += QStringLiteral("exec %1\n").arg(commandLine(QStringList{m_config.nucleoRun, QStringLiteral("--job-dir"), dir, QStringLiteral("--")} + tools));
    const QString script = jf(dir, jobfile::kSlurmScript);
    QFile::remove(script);
    if (!appendText(script, s, nullptr)) { failStart(a, QStringLiteral("submit_failed"), QStringLiteral("cannot write %1").arg(script)); return; }

    auto *p = new QProcess(this);
    a->process = p;
    m_launcher.prepare(*p, job.user, m_launcher.environment(job.user, reg, job.execution), dir);
    const QString k = key(job);
    connect(p, &QProcess::finished, this, [this, p, k](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        Active *a = it->get();
        a->process = nullptr;
        a->preparing = false;
        const QString out = QString::fromUtf8(p->readAllStandardOutput()).trimmed();
        const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed();
        const QString id = out.section(QLatin1Char(';'), 0, 0);
        bool numeric = false;
        id.toLongLong(&numeric);
        if (status != QProcess::NormalExit || code != 0 || !numeric) {
            failStart(a, QStringLiteral("submit_failed"), QStringLiteral("sbatch failed (exit %1): %2").arg(code).arg(err.isEmpty() ? out : err));
            return;
        }
        a->job.execution.slurmJobId = id;
        a->job.execution.slurmState = QStringLiteral("PENDING");
        a->lastSeenSlurm = nowS();
        commit(a->job, std::nullopt, {}, QStringLiteral("service"));
        qInfo().noquote() << k << "submitted to SLURM as" << id;
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, k](QProcess::ProcessError pe) {
        if (pe != QProcess::FailedToStart) return;
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        (*it)->process = nullptr;
        failStart(it->get(), QStringLiteral("submit_failed"), QStringLiteral("cannot start sbatch: %1").arg(p->errorString()));
    });
    p->start(QStringLiteral("sbatch"), {QStringLiteral("--parsable"), script});
}

void Engine::pollSlurm()
{
    if (m_slurmPoll) return; // previous poll still running
    QHash<QString, QString> ids; // slurm id -> key
    for (const auto &a : std::as_const(m_active))
        if (!a->job.execution.slurmJobId.isEmpty() && a->finishingSince == 0
            && (a->job.state == JobState::Queued || a->job.state == JobState::Running))
            ids.insert(a->job.execution.slurmJobId, key(a->job));
    if (ids.isEmpty()) return;

    auto *sq = new QProcess(this);
    m_slurmPoll = sq;
    connect(sq, &QProcess::finished, this, [this, sq, ids](int code, QProcess::ExitStatus) {
        sq->deleteLater();
        const QJsonObject root = parseJsonOutput(sq->readAllStandardOutput());
        if (code != 0 || root.isEmpty()) {
            qWarning().noquote() << "squeue failed:" << QString::fromUtf8(sq->readAllStandardError()).trimmed();
            return;
        }
        QHash<QString, QJsonObject> seen;
        for (const auto &v : root.value("jobs").toArray()) {
            const QJsonObject j = v.toObject();
            seen.insert(QString::number(j.value("job_id").toInteger()), j);
        }
        QStringList missing;
        for (auto it = ids.cbegin(); it != ids.cend(); ++it) {
            auto ait = m_active.find(it.value());
            if (ait == m_active.end()) continue;
            Active *a = ait->get();
            if (!seen.contains(it.key())) { missing << it.key(); continue; }
            a->lastSeenSlurm = nowS();
            const QString state = slurmState(seen.value(it.key()));
            const SlurmGroup g = slurmGroup(state);
            if (g == SlurmGroup::Ended) { missing << it.key(); continue; } // final details from sacct
            if (state != a->job.execution.slurmState) {
                a->job.execution.slurmState = state;
                if (g == SlurmGroup::Running && a->job.state == JobState::Queued)
                    commit(a->job, JobState::Running, QStringLiteral("slurm_running"), QStringLiteral("slurm"));
                else
                    commit(a->job, std::nullopt, {}, QStringLiteral("slurm"));
            }
        }
        if (missing.isEmpty()) return;
        auto *sa = new QProcess(this);
        m_slurmPoll = sa;
        connect(sa, &QProcess::finished, this, [this, sa, ids, missing](int, QProcess::ExitStatus) {
            sa->deleteLater();
            const QJsonObject r = parseJsonOutput(sa->readAllStandardOutput());
            QHash<QString, QJsonObject> acct;
            for (const auto &v : r.value("jobs").toArray()) {
                const QJsonObject j = v.toObject();
                acct.insert(QString::number(j.value("job_id").toInteger()), j);
            }
            for (const QString &id : missing) {
                auto ait = m_active.find(ids.value(id));
                if (ait == m_active.end()) continue;
                Active *a = ait->get();
                const QString state = acct.contains(id) ? slurmState(acct.value(id)) : QString();
                if (slurmGroup(state) == SlurmGroup::Ended) {
                    onSlurmEnded(a, state, acct.value(id));
                } else if (acct.contains(id)) {
                    a->lastSeenSlurm = nowS(); // accounting still shows it pending/running
                } else if (nowS() - a->lastSeenSlurm > m_config.slurmLostS) {
                    onSlurmEnded(a, QStringLiteral("LOST"), {});
                }
            }
        });
        sa->start(QStringLiteral("sacct"), {QStringLiteral("--json"), QStringLiteral("-j"), missing.join(QLatin1Char(','))});
    });
    sq->start(QStringLiteral("squeue"), {QStringLiteral("--json")});
}

void Engine::onSlurmEnded(Active *a, const QString &state, const QJsonObject &sacct)
{
    a->sacct = sacct;
    a->slurmFinal = state;
    a->job.execution.slurmState = state;
    if (a->cancelRequested && state == QLatin1String("CANCELLED")) {
        writeJsonAtomic(jf(dirOf(a->job), jobfile::kResources), resourcesFor(a), nullptr);
        m_recorder.recordResults(a->job, {}, resourcesFor(a));
        commit(a->job, JobState::Cancelled, QStringLiteral("cancel"), QStringLiteral("slurm"));
        return;
    }
    if (!commit(a->job, JobState::Finishing, QStringLiteral("slurm_%1").arg(state), QStringLiteral("slurm")))
        return;
    a->finishingSince = nowS();
    finish(a);
}

QJsonObject Engine::resourcesFor(Active *a) const
{
    const Job &job = a->job;
    QJsonObject r{{"mode", job.execution.mode}, {"cpus_req", job.execution.cpus}, {"mem_mb_req", job.execution.memMb},
                  {"gpus_req", job.execution.gpus}, {"disk_mb", double(dirSizeBytes(dirOf(job))) / (1024.0 * 1024.0)}};
    const QDateTime q = fromIso(job.queuedAt), s = fromIso(job.started), e = fromIso(job.ended);
    if (job.execution.mode == QLatin1String("local")) {
        r.insert("source", QStringLiteral("/proc sampling of the job's process group every 5 s"));
        r.insert("mem_mb_max", double(a->peakRssKb) / 1024.0);
        r.insert("cpu_s", a->cpuS);
        if (s.isValid() && e.isValid()) r.insert("wall_s", double(s.secsTo(e)));
        if (q.isValid() && s.isValid()) r.insert("wait_s", double(q.secsTo(s)));
    } else {
        r.insert("source", QStringLiteral("sacct"));
        r.insert("slurm_job_id", job.execution.slurmJobId);
        r.insert("slurm_state", a->slurmFinal);
        const QJsonObject t = a->sacct.value("time").toObject();
        if (!t.isEmpty()) {
            r.insert("wall_s", double(t.value("elapsed").toInteger()));
            r.insert("wait_s", double(t.value("start").toInteger() - t.value("submission").toInteger()));
            const QJsonObject total = t.value("total").toObject();
            r.insert("cpu_s", double(total.value("seconds").toInteger()) + total.value("microseconds").toInteger() / 1e6);
        }
        qint64 maxMem = 0;
        for (const auto &st : a->sacct.value("steps").toArray())
            for (const auto &tv : st.toObject().value("tres").toObject().value("requested").toObject().value("max").toArray())
                if (tv.toObject().value("type").toString() == QLatin1String("mem"))
                    maxMem = std::max(maxMem, tv.toObject().value("count").toInteger());
        if (maxMem > 0) r.insert("mem_mb_max", double(maxMem) / (1024.0 * 1024.0));
        if (!a->sacct.isEmpty()) {
            r.insert("nodes", a->sacct.value("nodes").toString());
            r.insert("exit_code", double(slurmNumber(a->sacct.value("exit_code").toObject().value("return_code"))));
        }
    }
    return r;
}

void Engine::finish(Active *a)
{
    Job &job = a->job;
    const QString dir = dirOf(job);
    const bool slurm = job.execution.mode == QLatin1String("slurm");
    QFile ec(jf(dir, jobfile::kExitCode));
    int code = a->processExit;
    bool haveCode = false;
    if (ec.open(QIODevice::ReadOnly)) {
        code = QString::fromUtf8(ec.readAll()).trimmed().toInt(&haveCode);
    }
    if (!haveCode && slurm && a->slurmFinal == QLatin1String("COMPLETED") && nowS() - a->finishingSince < 60)
        return; // shared storage may show the file late; tick() retries
    a->finishingSince = 0;

    QJsonObject outputs;
    const bool outputsOk = readJsonObject(jf(dir, jobfile::kOutputs), &outputs, nullptr)
                           && outputs.value("run_id").toString() == job.runId;
    if (outputsOk) {
        m_recorder.setTimingPhases(job, outputs.value("phases").toArray());
        job.toolsVersion = outputs.value("tools_version").toString();
    }
    const QJsonObject res = resourcesFor(a);
    writeJsonAtomic(jf(dir, jobfile::kResources), res, nullptr);
    m_recorder.recordResults(job, outputsOk ? outputs.value("files").toArray() : QJsonArray(), res);
    job.exitCode = haveCode || !slurm ? std::optional<int>(code) : std::nullopt;

    QString cause;
    if (slurm && a->slurmFinal != QLatin1String("COMPLETED"))
        cause = QStringLiteral("slurm_%1").arg(a->slurmFinal);
    else if (!haveCode && slurm)
        cause = QStringLiteral("exit_code_missing");
    else if (code != 0)
        cause = QStringLiteral("exit_code:%1").arg(code);
    else if (!outputsOk)
        cause = QStringLiteral("outputs_invalid");

    if (cause.isEmpty()) {
        commit(job, JobState::Succeeded, QStringLiteral("outputs_recorded"), QStringLiteral("service"));
    } else {
        job.error = cause == QLatin1String("outputs_invalid")
            ? QStringLiteral("outputs.json missing or from another run")
            : QStringLiteral("job ended with %1; see task.log and stderr.log").arg(cause);
        commit(job, JobState::Failed, cause, QStringLiteral("service"));
    }
}

void Engine::sampleLocal()
{
    for (const auto &a : std::as_const(m_active)) {
        if (a->job.execution.mode != QLatin1String("local") || a->job.state != JobState::Running || a->job.local.pid <= 0)
            continue;
        const GroupUsage u = processGroupUsage(a->job.local.pid);
        a->peakRssKb = std::max(a->peakRssKb, u.rssKb);
        a->cpuS = std::max(a->cpuS, u.cpuS);
    }
}

void Engine::recover()
{
    // The job folders are the truth: scan them for jobs that were active when the service stopped.
    int found = 0;
    for (const auto &reg : std::as_const(m_apps)) {
        const QStringList users = QDir(m_config.storageRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &user : users) {
            const QString appDir = m_layout.appDir(user, reg.app);
            for (const QString &folder : QDir(appDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QString pdir = appDir + QLatin1Char('/') + folder;
                for (const QString &jn : QDir(pdir).entryList({QStringLiteral("J*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
                    Job job;
                    if (!readJob(pdir + QLatin1Char('/') + jn, &job, nullptr) || !isActive(job.state))
                        continue;
                    if (Result r = lock(pdir); !r.ok()) {
                        qWarning().noquote() << "recovery skips" << pdir << ":" << r.message;
                        break;
                    }
                    found++;
                    auto a = std::make_shared<Active>();
                    a->job = job;
                    m_active.insert(key(job), a);
                    const bool local = job.execution.mode == QLatin1String("local");
                    if (job.state == JobState::Finishing) {
                        a->finishingSince = QDateTime::currentSecsSinceEpoch();
                        qInfo().noquote() << key(job) << "recovered in finishing; finishing again";
                        finish(a.get());
                    } else if (local && (job.state == JobState::Running || job.state == JobState::Paused)) {
                        if (job.local.host == QSysInfo::machineHostName() && processAlive(job.local.pid, job.local.pidStartTime)) {
                            a->reattached = true;
                            qInfo().noquote() << key(job) << "re-attached to pid" << job.local.pid;
                        } else if (QFileInfo::exists(jf(dirOf(job), jobfile::kExitCode))) {
                            onLocalEnded(a.get(), -1);
                        } else {
                            job.error = QStringLiteral("the local process was lost while the service was down");
                            a->job = job;
                            commit(a->job, JobState::Failed, QStringLiteral("service_restart_lost_process"), QStringLiteral("service"));
                        }
                    } else if (job.state == JobState::Queued && local) {
                        // not started (no process recorded): the scheduler starts it again
                    } else if (!job.execution.slurmJobId.isEmpty()) {
                        a->lastSeenSlurm = QDateTime::currentSecsSinceEpoch();
                        qInfo().noquote() << key(job) << "resumes SLURM polling of" << job.execution.slurmJobId;
                    } else if (job.state == JobState::Queued) {
                        // SLURM job not yet submitted: the scheduler submits it
                    }
                }
            }
        }
    }
    qInfo().noquote() << "recovery:" << found << "active jobs";
}

} // namespace nucleo
