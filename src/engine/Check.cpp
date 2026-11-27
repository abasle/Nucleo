// Engine::check: check-and-repair of the three records (design §10.2).
#include "Engine.h"
#include "ProjectLock.h"
#include "ServiceLog.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QProcess>
#include <QSysInfo>

namespace nucleo {

namespace {
// State of a SLURM job right now, from squeue then sacct (synchronous: used by `nucleo check`).
QString slurmStateNow(const QString &id)
{
    QProcess p;
    p.start(QStringLiteral("squeue"), {QStringLiteral("-h"), QStringLiteral("-j"), id, QStringLiteral("-o"), QStringLiteral("%T")});
    p.waitForFinished(30000);
    QString s = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    if (!s.isEmpty()) return s;
    p.start(QStringLiteral("sacct"), {QStringLiteral("-X"), QStringLiteral("-n"), QStringLiteral("--parsable2"), QStringLiteral("-o"), QStringLiteral("State"), QStringLiteral("-j"), id});
    p.waitForFinished(30000);
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed().section(QLatin1Char(' '), 0, 0);
}
}

QJsonObject Engine::check(const QString &appFilter, const QString &userFilter, const QString &folderFilter, bool repair)
{
    QJsonArray projects;
    int issues = 0, repaired = 0, jobsSeen = 0;
    for (const auto &reg : std::as_const(m_apps)) {
        if (!appFilter.isEmpty() && reg.app != appFilter) continue;
        QString maErr;
        RecordDb *maria = m_recorder.mariadb(reg.app, &maErr);
        for (const QString &user : QDir(m_config.storageRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (!userFilter.isEmpty() && user != userFilter) continue;
            const QString appDir = m_layout.appDir(user, reg.app);
            if (!QDir(appDir).exists()) continue;
            QHash<QString, QString> mariaProjects;
            if (maria) maria->projectShas(user, &mariaProjects, &maErr);
            QStringList folders = QDir(appDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (auto it = mariaProjects.cbegin(); it != mariaProjects.cend(); ++it)
                if (!folders.contains(it.key())) folders << it.key();
            for (const QString &folder : std::as_const(folders)) {
                if (!folderFilter.isEmpty() && folder != folderFilter) continue;
                const QString pdir = appDir + QLatin1Char('/') + folder;
                QJsonArray found;
                auto issue = [&](const QString &job, const QString &record, const QString &what, bool fixed, const QString &detail = {}) {
                    found.append(QJsonObject{{"job", job}, {"record", record}, {"issue", what}, {"repaired", fixed}, {"detail", detail}});
                    issues++;
                    if (fixed) repaired++;
                };
                Project project;
                QJsonObject po;
                QString e;
                if (!readJsonObject(pdir + QStringLiteral("/project.json"), &po, &e) || !Project::fromJson(po, &project, &e)) {
                    if (!QDir(pdir).exists()) {
                        bool fixed = false;
                        if (repair && maria) {
                            QHash<QString, QString> rows;
                            maria->jobShas(user, folder, &rows, &e);
                            for (auto r = rows.cbegin(); r != rows.cend(); ++r) maria->deleteJobRow(user, folder, r.key(), &e);
                            fixed = true; // project row itself is kept as a trace; its jobs are removed
                        }
                        issue({}, QStringLiteral("mariadb"), QStringLiteral("project rows with no folder"), fixed);
                    } else {
                        issue({}, QStringLiteral("project.json"), QStringLiteral("missing or invalid, cannot be rebuilt"), false, e);
                    }
                    projects.append(QJsonObject{{"app", reg.app}, {"user", user}, {"project", folder}, {"issues", found}});
                    continue;
                }
                bool canRepair = repair;
                if (repair) {
                    if (Result r = lock(pdir); !r.ok()) {
                        canRepair = false;
                        issue({}, QStringLiteral("lock"), QStringLiteral("project locked, not repaired"), false, r.message);
                    }
                }
                const QString psha = fileSha1(pdir + QStringLiteral("/project.json"));
                RecordDb *sq = m_recorder.sqlite(user, reg.app, folder, &e);
                QHash<QString, QString> sqProj, sqJobs, maJobs;
                if (sq) { sq->projectShas(user, &sqProj, &e); sq->jobShas(user, folder, &sqJobs, &e); }
                else issue({}, QStringLiteral("sqlite"), QStringLiteral("cannot open"), false, e);
                if (maria) maria->jobShas(user, folder, &maJobs, &maErr);
                else issue({}, QStringLiteral("mariadb"), QStringLiteral("cannot open"), false, maErr);
                const bool projBehind = (sq && sqProj.value(folder) != psha) || (maria && mariaProjects.value(folder) != psha);
                if (projBehind) {
                    const bool fixed = canRepair && m_recorder.rebuildProject(project, &e);
                    issue({}, QStringLiteral("project"), QStringLiteral("project row missing or behind project.json"), fixed, e);
                }
                QStringList jobNames = QDir(pdir).entryList({QStringLiteral("J*")}, QDir::Dirs | QDir::NoDotAndDotDot);
                for (const QString &jn : std::as_const(jobNames)) {
                    jobsSeen++;
                    Job job;
                    if (!readJob(pdir + QLatin1Char('/') + jn, &job, &e)) {
                        issue(jn, QStringLiteral("job.json"), QStringLiteral("missing or invalid, cannot be rebuilt"), false, e);
                        continue;
                    }
                    const QString sha = fileSha1(pdir + QLatin1Char('/') + jn + QStringLiteral("/job.json"));
                    const bool sqBehind = sq && sqJobs.value(jn) != sha;
                    const bool maBehind = maria && maJobs.value(jn) != sha;
                    if (sqBehind || maBehind) {
                        if (canRepair) m_recorder.rebuildJob(job, &e);
                        // Judge each record by reading it back, not by the rebuild's overall result.
                        QHash<QString, QString> sqAfter, maAfter;
                        if (canRepair && sq) sq->jobShas(user, folder, &sqAfter, &e);
                        if (canRepair && maria) maria->jobShas(user, folder, &maAfter, &e);
                        if (sqBehind)
                            issue(jn, QStringLiteral("sqlite"), sqJobs.contains(jn) ? QStringLiteral("row behind job.json") : QStringLiteral("row missing"),
                                  canRepair && sqAfter.value(jn) == sha);
                        if (maBehind)
                            issue(jn, QStringLiteral("mariadb"), maJobs.contains(jn) ? QStringLiteral("row behind job.json") : QStringLiteral("row missing"),
                                  canRepair && maAfter.value(jn) == sha);
                    }
                    // Active jobs with nothing running behind them.
                    if (isActive(job.state) && job.state != JobState::Waiting && !active(job)) {
                        bool dead = false;
                        QString detail;
                        if (job.execution.mode == QLatin1String("local") && (job.state == JobState::Running || job.state == JobState::Paused)) {
                            dead = job.local.host == QSysInfo::machineHostName() && !processAlive(job.local.pid, job.local.pidStartTime);
                            detail = QStringLiteral("pid %1 on %2").arg(job.local.pid).arg(job.local.host);
                        } else if (!job.execution.slurmJobId.isEmpty()) {
                            const QString st = slurmStateNow(job.execution.slurmJobId);
                            dead = st.isEmpty() || st == QLatin1String("COMPLETED") || st == QLatin1String("FAILED")
                                   || st.startsWith(QLatin1String("CANCELLED")) || st == QLatin1String("TIMEOUT")
                                   || st == QLatin1String("NODE_FAIL") || st == QLatin1String("OUT_OF_MEMORY");
                            detail = QStringLiteral("SLURM %1: %2").arg(job.execution.slurmJobId, st.isEmpty() ? QStringLiteral("unknown") : st);
                        }
                        if (dead) {
                            bool fixed = false;
                            if (canRepair) {
                                job.error = QStringLiteral("check-and-repair found nothing running (%1)").arg(detail);
                                fixed = commit(job, JobState::Failed, QStringLiteral("repair_lost_process"), QStringLiteral("check"));
                            }
                            issue(jn, QStringLiteral("state"), QStringLiteral("%1 but nothing is running").arg(toString(job.state)), fixed, detail);
                        }
                    }
                }
                // Rows with no folder.
                for (const auto *rows : {&sqJobs, &maJobs}) {
                    const bool isSq = rows == &sqJobs;
                    for (auto r = rows->cbegin(); r != rows->cend(); ++r) {
                        if (jobNames.contains(r.key())) continue;
                        bool fixed = false;
                        if (canRepair) {
                            RecordDb *db = isSq ? sq : maria;
                            fixed = db && db->deleteJobRow(user, folder, r.key(), &e);
                        }
                        issue(r.key(), isSq ? QStringLiteral("sqlite") : QStringLiteral("mariadb"), QStringLiteral("row with no job folder"), fixed);
                    }
                }
                projects.append(QJsonObject{{"app", reg.app}, {"user", user}, {"project", folder}, {"jobs", jobNames.size()}, {"issues", found}});
            }
        }
    }
    QJsonObject report{{"time", isoNow()}, {"repair", repair}, {"jobs_checked", jobsSeen}, {"issues", issues},
                       {"repaired", repaired}, {"projects", projects}};
    if (!m_config.logsDir.isEmpty()) {
        QDir().mkpath(m_config.logsDir);
        const QString path = m_config.logsDir + QStringLiteral("/check-")
                             + QDateTime::currentDateTime().toString(QStringLiteral("ddMMyyyy-HHmmss")) + QStringLiteral(".json");
        writeJsonAtomic(path, report, nullptr);
        report.insert("report_file", path);
    }
    return report;
}

}
