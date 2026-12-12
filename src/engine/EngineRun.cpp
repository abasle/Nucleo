// Engine: scheduler, local and SLURM execution, finishing, recovery (design §4, §8, §9).
#include "Engine.h"

#include "nucleo/core/Commands.h"
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QSysInfo>
#include <QUuid>
#include <algorithm>
#include <unistd.h>

namespace nucleo {

namespace {
QString jf(const QString &dir, const char *name) { return dir + QLatin1Char('/') + QLatin1String(name); }
qint64 nowS() { return QDateTime::currentSecsSinceEpoch(); }
// The cause of a job's last state change (events.jsonl).
QString lastEventCause(const QString &dir)
{
    QFile f;
    if (!openForRead(dir + QLatin1Char('/') + QLatin1String(jobfile::kEvents), &f, nullptr)) return {};
    const QList<QByteArray> lines = f.readAll().trimmed().split('\n');
    return QJsonDocument::fromJson(lines.last()).object().value("cause").toString();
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
    tableRequestsTick();
    // Copy: commits change m_active.
    QList<std::shared_ptr<Active>> list = m_active.values();
    std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
        return std::make_pair(a->job.queuedAt, a->job.updated) < std::make_pair(b->job.queuedAt, b->job.updated);
    });

    int localJobs = 0, localCpus = 0, localGpus = 0, aiJobs = 0;
    for (const auto &a : list) {
        const bool local = a->job.execution.mode == QLatin1String("local");
        const bool holds = a->job.state == JobState::Running || a->job.state == JobState::Paused
                           || (a->job.state == JobState::Queued && (a->preparing || a->process));
        if (local && holds) { localJobs++; localCpus += a->job.execution.cpus; localGpus += a->job.execution.gpus; }
        if (holds && a->job.app == QLatin1String("ai")) aiJobs++;
    }

    for (const auto &sp : list) {
        Active *a = sp.get();
        Job &job = a->job;
        if (job.state == JobState::Waiting) {
            QString blocker, cause;
            bool ready = true;
            for (const QString &p : std::as_const(job.parents)) {
                Job pj;
                // A parent deleted with ?children=keep: the child stays waiting (CREMP's old runner did the same).
                if (!getJob(job.app, job.user, job.project, p, &pj).ok()) { ready = false; continue; }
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
            // AI jobs have their own limit as well ([ai] max_jobs, docs/ai-link.md Q5).
            if (job.app == QLatin1String("ai")) {
                if (aiJobs + 1 > m_config.aiMaxJobs) continue;
                aiJobs++;
            }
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
    m_tablesError.remove(key(job));
    m_tablesSeenSize.remove(key(job));
    m_tablesRetryAt.remove(key(job));
    job.runId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    writeInputs(job);
    if (!commit(job, std::nullopt, {}, QStringLiteral("service"))) { a->preparing = false; return; }

    const QString dir = dirOf(job);
    auto *p = new QProcess(this);
    a->process = p;
    m_launcher.setup(*p, job.user, {QStringLiteral("validate"), QStringLiteral("--job-dir"), dir}, dir);
    auto timer = new QTimer(p);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, p, [p] { p->kill(); });
    const QString k = key(job);
    connect(p, &QProcess::finished, this, [this, p, k](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        const auto keep = *it; // keeps `a` alive if a commit drops it from m_active
        Active *a = keep.get();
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
        startAfterInputs(a);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, k](QProcess::ProcessError pe) {
        if (pe != QProcess::FailedToStart) return;
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        const auto keep = *it;
        keep->process = nullptr;
        failStart(keep.get(), QStringLiteral("validate_failed"), QStringLiteral("cannot start %1: %2").arg(p->program(), p->errorString()));
    });
    p->start();
    timer->start(30000);
}

void Engine::writeRunFiles(Active *a, const QStringList &command)
{
    const Job &job = a->job;
    const QString dir = dirOf(job);
    const Registration &reg = m_apps.value(job.app);
    QFile::remove(jf(dir, jobfile::kCommand));
    appendText(jf(dir, jobfile::kCommand), commandLine(command) + QLatin1Char('\n'), nullptr);
    const QProcessEnvironment env = toolsEnvironment(job.user, Launcher::homeOf(job.user), reg, job.execution);
    QFile::remove(jf(dir, jobfile::kRerun));
    appendText(jf(dir, jobfile::kRerun), rerunScript(job, reg, dir, env), nullptr);
    QFile::setPermissions(jf(dir, jobfile::kRerun), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup);
}

void Engine::startLocal(Active *a)
{
    Job &job = a->job;
    const Registration &reg = m_apps.value(job.app);
    const QString dir = dirOf(job);
    writeRunFiles(a, toolsRunCommand(reg, dir));

    auto *p = new QProcess(this);
    a->process = p;
    m_launcher.setup(*p, job.user, {QStringLiteral("run-local"), QStringLiteral("--job-dir"), dir}, dir);
    p->setStandardOutputFile(QProcess::nullDevice());
    p->setChildProcessModifier([] { ::setpgid(0, 0); });
    const QString k = key(job);
    const bool sudo = m_launcher.viaSudo(job.user);
    connect(p, &QProcess::started, this, [this, p, k, sudo] {
        // Direct: nucleo-launch execs nucleo-run in this pid (its own process group).
        // Through sudo: the job's process group leader is sudo's child.
        auto record = [this, k](qint64 pid) {
            auto it = m_active.find(k);
            if (it == m_active.end()) return;
            const auto keep = *it; // keeps `a` alive if a commit drops it from m_active
        Active *a = keep.get();
            a->preparing = false;
            a->job.local = {QSysInfo::machineHostName(), pid, processStartTime(pid)};
            commit(a->job, JobState::Running, QStringLiteral("process_started"), QStringLiteral("service"));
        };
        if (!sudo) { record(p->processId()); return; }
        const qint64 sudoPid = p->processId();
        auto tries = std::make_shared<int>(0);
        auto *t = new QTimer(p);
        connect(t, &QTimer::timeout, this, [=] {
            const qint64 child = childOf(sudoPid);
            if (child > 0 || ++*tries > 50) { t->stop(); t->deleteLater(); if (child > 0) record(child); }
        });
        t->start(100);
    });
    connect(p, &QProcess::finished, this, [this, p, k](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        const auto keep = *it; // keeps `a` alive if a commit drops it from m_active
        Active *a = keep.get();
        a->process = nullptr;
        if (code == 126 && !QFileInfo::exists(jf(dirOf(a->job), jobfile::kExitCode))) {
            failStart(a, QStringLiteral("start_failed"), QStringLiteral("nucleo-launch refused: %1").arg(err));
            return;
        }
        if (!err.isEmpty()) qWarning().noquote() << k << "launcher:" << err;
        if (a->job.state == JobState::Queued) // ended before its pid was recorded
            commit(a->job, JobState::Running, QStringLiteral("process_started"), QStringLiteral("service"));
        onLocalEnded(a, status == QProcess::NormalExit ? code : -1);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, k](QProcess::ProcessError pe) {
        if (pe != QProcess::FailedToStart) return;
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        const auto keep = *it;
        keep->process = nullptr;
        failStart(keep.get(), QStringLiteral("start_failed"), QStringLiteral("cannot start %1: %2").arg(p->program(), p->errorString()));
    });
    p->start();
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
        cancelThroughFinishing(a);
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
    // nucleo-launch writes slurm_script.sh as the user (same generator, nucleo::slurmScript) and runs sbatch.
    writeRunFiles(a, toolsRunCommand(reg, dir));

    auto *p = new QProcess(this);
    a->process = p;
    m_launcher.setup(*p, job.user, {QStringLiteral("sbatch"), QStringLiteral("--job-dir"), dir}, dir);
    const QString k = key(job);
    connect(p, &QProcess::finished, this, [this, p, k](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        auto it = m_active.find(k);
        if (it == m_active.end()) return;
        const auto keep = *it; // keeps `a` alive if a commit drops it from m_active
        Active *a = keep.get();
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
        const auto keep = *it;
        keep->process = nullptr;
        failStart(keep.get(), QStringLiteral("submit_failed"), QStringLiteral("cannot start sbatch: %1").arg(p->errorString()));
    });
    p->start();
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
            const auto keep = *ait;
            Active *a = keep.get();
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
                const auto keep = *ait;
            Active *a = keep.get();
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
        cancelThroughFinishing(a);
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
    // I/O measured by nucleo-run as the job's user (io.json), local and SLURM alike.
    QJsonObject io;
    if (readJsonObject(jf(dirOf(job), jobfile::kIo), &io, nullptr)) r.insert("io", io);
    if (m_resourcesExtra) {
        const QJsonObject extra = m_resourcesExtra(job);
        for (auto it = extra.begin(); it != extra.end(); ++it) r.insert(it.key(), it.value());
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

    finishTables(key(job), cause, nowS());
}

void Engine::finishTables(const QString &k, const QString &cause, qint64 firstTry)
{
    auto it = m_active.find(k);
    if (it == m_active.end()) return;
    const Job job = (*it)->job;
    const bool written = QFileInfo::exists(jf(dirOf(job), jobfile::kTables));
    if (written && !writesTables(job.app)) {
        finishCommit(k, cause, QStringLiteral("the task wrote tables.jsonl but app %1 declares no app_tables to write").arg(job.app));
        return;
    }
    if (!written) { finishCommit(k, cause, QString()); return; }
    // An apply started while the job ran is still going: the last one follows it.
    if (m_tableWorkers.contains(k)) {
        QTimer::singleShot(500, this, [this, k, cause, firstTry] { finishTables(k, cause, firstTry); });
        return;
    }
    // A job that succeeded applies all its rows; one that did not keeps only what it committed.
    const TablesApply req = tablesRequest(job, cause.isEmpty(), true);
    runTableWorker(k, [req] { return applyTables(req); }, [this, k, cause, firstTry](const TablesOutcome &o) {
        if (o.connectionError && nowS() - firstTry < 600) {
            qWarning().noquote() << k << "app tables: target not reachable, trying again in 30 s:" << o.error;
            QTimer::singleShot(30000, this, [this, k, cause, firstTry] { finishTables(k, cause, firstTry); });
            return;
        }
        finishCommit(k, cause, o.error);
    });
}

void Engine::finishCommit(const QString &k, const QString &causeIn, const QString &tablesError)
{
    auto it = m_active.find(k);
    if (it == m_active.end()) return;
    const auto keep = *it;
    Job &job = keep->job;
    QString cause = causeIn;
    // An apply that failed while the job ran fails it even if the last apply got through
    // (the rows of that batch may have been refused for good).
    const QString runError = m_tablesError.take(k);
    m_tablesSeenSize.remove(k);
    m_tablesRetryAt.remove(k);
    const QString tableProblem = !tablesError.isEmpty() ? tablesError : runError;
    if (cause.isEmpty() && !tableProblem.isEmpty()) {
        cause = QStringLiteral("tables_not_recorded");
        job.error = QStringLiteral("app-table rows not recorded: %1 (see tables_state.json)").arg(tableProblem);
        appendText(jf(dirOf(job), jobfile::kTaskLog), displayStampNow() + QStringLiteral(" [ERROR] ") + job.error + QLatin1Char('\n'), nullptr);
    }
    if (cause == QLatin1String("cancel")) {
        if (!tableProblem.isEmpty()) job.error = QStringLiteral("cancelled; app-table rows: ") + tableProblem;
        commit(job, JobState::Cancelled, QStringLiteral("cancel"), QStringLiteral("service"));
    } else if (cause.isEmpty()) {
        commit(job, JobState::Succeeded, QStringLiteral("outputs_recorded"), QStringLiteral("service"));
        applyJobTraining(job); // training.jsonl, recorded only for a job that succeeded (docs/training-store.md §7)
        applyJobExamples(job); // ai_examples.jsonl, likewise (docs/ai-examples.md §4.3)
    } else {
        if (cause != QLatin1String("tables_not_recorded"))
            job.error = cause == QLatin1String("outputs_invalid")
                ? QStringLiteral("outputs.json missing or from another run")
                : QStringLiteral("job ended with %1; see task.log and stderr.log").arg(cause);
        if (!tableProblem.isEmpty() && cause != QLatin1String("tables_not_recorded"))
            job.error += QStringLiteral("; app-table rows: ") + tableProblem;
        commit(job, JobState::Failed, cause, QStringLiteral("service"));
    }
    runFollowUps(job);
}

bool Engine::writesTables(const QString &app) const
{
    for (const AppTable &t : m_apps.value(app).appTables)
        if (t.write != QLatin1String("none")) return true;
    return false;
}

TablesApply Engine::tablesRequest(const Job &job, bool includeTail, bool final) const
{
    TablesApply r;
    r.app = job.app;
    r.user = job.user;
    r.jobDir = dirOf(job);
    r.tables = m_apps.value(job.app).appTables;
    r.config = m_config;
    r.includeTail = includeTail;
    r.final = final;
    return r;
}

void Engine::runTableWorker(const QString &k, std::function<TablesOutcome()> work, std::function<void(const TablesOutcome &)> done)
{
    auto result = std::make_shared<TablesOutcome>();
    QThread *t = QThread::create([work, result] { *result = work(); });
    m_tableWorkers.insert(k, t);
    connect(t, &QThread::finished, this, [this, k, t, result, done] {
        m_tableWorkers.remove(k);
        t->deleteLater();
        done(*result);
    });
    t->start();
}

void Engine::startAfterInputs(Active *a)
{
    auto launch = [this](Active *x) {
        if (x->job.execution.mode == QLatin1String("slurm")) startSlurm(x); else startLocal(x);
    };
    const Registration &reg = m_apps.value(a->job.app);
    const TaskSpec spec = reg.tasks.value(a->job.task);
    if (spec.tableInputs.isEmpty()) { launch(a); return; }
    TableInputsRequest r;
    r.app = a->job.app;
    r.jobDir = dirOf(a->job);
    r.tables = reg.appTables;
    r.inputs = spec.tableInputs;
    readJsonObject(jf(r.jobDir, jobfile::kParams), &r.params, nullptr);
    r.user = a->job.user;
    r.project = a->job.project;
    r.job = a->job.name;
    r.config = m_config;
    const QString k = key(a->job);
    const QString runId = a->job.runId;
    runTableWorker(k, [r] { return readTableInputs(r); }, [this, k, runId, launch](const TablesOutcome &o) {
        auto it = m_active.find(k);
        if (it == m_active.end()) return; // cancelled meanwhile
        const auto keep = *it;
        Active *x = keep.get();
        if (x->job.state != JobState::Queued || x->job.runId != runId) return;
        if (!o.error.isEmpty()) { failStart(x, QStringLiteral("table_inputs_failed"), QStringLiteral("table_inputs: ") + o.error); return; }
        launch(x);
    });
}

// While a job runs: what it committed so far goes into its tables.
void Engine::tablesTick()
{
    const QList<std::shared_ptr<Active>> list = m_active.values();
    for (const auto &sp : list) {
        const Job &job = sp->job;
        if (job.state != JobState::Running && job.state != JobState::Paused) continue;
        if (!writesTables(job.app)) continue;
        const QString k = key(job);
        if (m_tableWorkers.contains(k) || m_tablesError.contains(k) || nowS() < m_tablesRetryAt.value(k)) continue;
        const qint64 size = QFileInfo(jf(dirOf(job), jobfile::kTables)).size();
        if (size == 0 || size == m_tablesSeenSize.value(k, -1)) continue;
        m_tablesSeenSize.insert(k, size);
        const TablesApply req = tablesRequest(job, false, false);
        runTableWorker(k, [req] { return applyTables(req); }, [this, k](const TablesOutcome &o) {
            if (o.error.isEmpty()) return;
            if (o.connectionError) {
                qWarning().noquote() << k << "app tables: target not reachable, trying again in 30 s:" << o.error;
                m_tablesRetryAt.insert(k, nowS() + 30);
                m_tablesSeenSize.remove(k);
            } else {
                qWarning().noquote() << k << "app tables: rows refused; the job will fail at its end:" << o.error;
                m_tablesError.insert(k, o.error);
            }
        });
    }
}

void Engine::tableRequestsTick()
{
    static const QRegularExpression re(QStringLiteral("^table_request_(\\d+)\\.json$"));
    for (const auto &sp : std::as_const(m_active)) {
        const Job &job = sp->job;
        if (job.state != JobState::Running && job.state != JobState::Paused) continue;
        const Registration &reg = m_apps.value(job.app);
        bool reads = false;
        for (const AppTable &t : reg.appTables) reads = reads || t.read;
        if (!reads) continue;
        const QString dir = dirOf(job);
        for (const QString &f : QDir(dir).entryList({QStringLiteral("table_request_*.json")}, QDir::Files)) {
            const auto m = re.match(f);
            if (!m.hasMatch()) continue;
            const int n = m.captured(1).toInt();
            const QString k = key(job) + QLatin1Char('#') + QString::number(n);
            if (m_tableReads.contains(k) || QFileInfo::exists(dir + QStringLiteral("/table_reply_%1.json").arg(n))) continue;
            m_tableReads.insert(k);
            TableReadNow r;
            r.app = job.app;
            r.user = job.user;
            r.jobDir = dir;
            r.number = n;
            r.tables = reg.appTables;
            r.config = m_config;
            QThread *t = QThread::create([r] {
                const TablesOutcome o = readTableNow(r);
                if (!o.error.isEmpty()) qWarning().noquote() << r.jobDir << "table read" << r.number << ":" << o.error;
            });
            connect(t, &QThread::finished, this, [this, t, k] { m_tableReads.remove(k); t->deleteLater(); });
            t->start();
        }
    }
}

// A cancelled job keeps what it committed: finishing (cause "cancel") while those rows are applied, then cancelled
// (app-tables.md §6). A job with no app-table rows passes through finishing at once.
void Engine::cancelThroughFinishing(Active *a)
{
    if (a->job.state == JobState::Paused && !commit(a->job, JobState::Running, QStringLiteral("cancel"), QStringLiteral("service")))
        return;
    if (!commit(a->job, JobState::Finishing, QStringLiteral("cancel"), QStringLiteral("service")))
        return;
    finishTables(key(a->job), QStringLiteral("cancel"), nowS());
}

// follow_up in the task JSON (design §7.2, §16 Q12): jobs the service creates when a job reaches a
// state, so they also happen with no window open. "${job}" in their parameters is the job's name.
void Engine::runFollowUps(const Job &job)
{
    const TaskSpec spec = m_apps.value(job.app).tasks.value(job.task);
    for (const auto &v : spec.followUp) {
        const QJsonObject f = v.toObject();
        if (f.value("on").toString() != toString(job.state))
            continue;
        QJsonObject params = f.value("params").toObject();
        for (auto it = params.begin(); it != params.end(); ++it)
            if (it.value().isString())
                it.value() = it.value().toString().replace(QStringLiteral("${job}"), job.name);
        Job created;
        const Result r = createJob(job.app, job.user, job.project,
                                   {{"task", f.value("task").toString()}, {"params", params}, {"submit", f.value("submit").toBool()}},
                                   SubmittedBy{job.user, QStringLiteral("service"), QStringLiteral("follow_up:") + job.name}, &created);
        if (r.ok())
            qInfo().noquote() << key(job) << "follow_up created" << created.name << "task" << created.task;
        else
            qWarning().noquote() << key(job) << "follow_up" << f.value("task").toString() << "not created:" << r.message << r.details;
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
    const QStringList users = QDir(m_config.storageRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &user : users) {
        for (const Project &project : allProjects(user)) {
            if (!m_apps.contains(project.app)) continue;
            {
                const QString pdir = m_layout.projectDir(user, project.folder);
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
                        if (lastEventCause(dirOf(job)) == QLatin1String("cancel")) finishTables(key(job), QStringLiteral("cancel"), nowS());
                        else finish(a.get());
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
