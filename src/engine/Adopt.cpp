// Engine::adopt: another program's project and job folders become Nucleo projects and jobs (docs/adopt.md).
#include "Engine.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"
#include "nucleo/core/Version.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHostInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

namespace nucleo {

namespace {

// Names Nucleo writes in a job folder: an adopted folder must not bring its own (docs/adopt.md §3).
const QStringList &reservedNames()
{
    static const QStringList names{jobfile::kJob, jobfile::kParams, jobfile::kInputs, jobfile::kEvents, jobfile::kTiming,
                                   jobfile::kResources, jobfile::kCommand, jobfile::kRerun, jobfile::kSlurmScript,
                                   jobfile::kExitCode, jobfile::kTablesState, jobfile::kTrainingState, jobfile::kAttempts};
    return names;
}

bool isIso(const QJsonValue &v)
{
    return v.isString() && QDateTime::fromString(v.toString(), Qt::ISODateWithMs).isValid();
}

int compactSize(const QJsonObject &o) { return int(QJsonDocument(o).toJson(QJsonDocument::Compact).size()); }

bool isJobName(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^J[1-9][0-9]{0,6}$"));
    return re.match(s).hasMatch();
}

bool isIdentifier(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_.-]{1,64}$"));
    return re.match(s).hasMatch();
}

int jobNo(const QString &name) { return name.mid(1).toInt(); }

// One job of the manifest, checked.
struct AdoptJob {
    QJsonObject in;
    QString path;      // "projects[i].jobs[k]" for the report
    QString name;      // J<n>
    QString from;      // source folder (canonical), empty: no files
    QString mode;      // copy | hardlink | move
    QHash<QString, QString> rename;
    bool exists = false; // already adopted (same origin): skipped
};

struct AdoptProject {
    QJsonObject in;
    QString path;
    int number = 0;
    QString folder;
    bool exists = false; // already adopted (same origin): its jobs are added if missing
    int nextJob = 1;
    QList<AdoptJob> jobs;
};

} // namespace

QJsonObject Engine::adopt(const QJsonObject &m, bool dryRun)
{
    QJsonArray errors;
    auto fail = [&](const QString &where, const QString &what) { errors.append(QJsonObject{{"at", where}, {"error", what}}); };

    const QString app = m.value("app").toString();
    const QString user = m.value("user").toString();
    const QString source = m.value("source").toString();
    const Registration *reg = nullptr;
    if (Result r = appFor(app, user, &reg); !r.ok()) fail(QStringLiteral("app"), r.message);
    if (user != m_launcher.serviceUser())
        fail(QStringLiteral("user"), QStringLiteral("adopt runs as the storage's user: run it as %1, not %2").arg(user, m_launcher.serviceUser()));
    if (!m.value("projects").isArray() || m.value("projects").toArray().isEmpty())
        fail(QStringLiteral("projects"), QStringLiteral("a non-empty array"));
    if (!errors.isEmpty())
        return {{"ok", false}, {"dry_run", dryRun}, {"errors", errors}};

    // ---- check everything first
    const QList<Project> existing = allProjects(user);
    QHash<int, Project> byNumber;
    for (const Project &p : existing) byNumber.insert(p.number, p);
    QJsonObject idx;
    readJsonObject(m_layout.projectsIndex(user), &idx, nullptr);
    int nextNumber = std::max(idx.value("next_project").toInt(1), existing.isEmpty() ? 1 : existing.last().number + 1);

    QList<AdoptProject> plan;
    QSet<int> manifestNumbers;
    QSet<QString> manifestFolders;
    QSet<int> explicitSeen;
    const QJsonArray projects = m.value("projects").toArray();
    for (const auto &v : projects) // explicit numbers first, so that the others skip them
        if (v.toObject().value("number").isDouble()) manifestNumbers.insert(v.toObject().value("number").toInt());
    for (qsizetype i = 0; i < projects.size(); ++i) {
        AdoptProject ap;
        ap.in = projects.at(i).toObject();
        ap.path = QStringLiteral("projects[%1]").arg(i);
        const QJsonObject &pin = ap.in;
        const QJsonObject origin = pin.value("origin").toObject();
        if (origin.isEmpty() || compactSize(origin) > 16 * 1024)
            fail(ap.path + QStringLiteral(".origin"), QStringLiteral("a non-empty object of at most 16 KiB (what the project was in the old program)"));
        if (!isIso(pin.value("created")))
            fail(ap.path + QStringLiteral(".created"), QStringLiteral("an ISO 8601 time"));
        if (pin.contains("info") && (!pin.value("info").isObject() || compactSize(pin.value("info").toObject()) > 64 * 1024))
            fail(ap.path + QStringLiteral(".info"), QStringLiteral("an object of at most 64 KiB"));
        if (pin.contains("name") && !pin.value("name").isString())
            fail(ap.path + QStringLiteral(".name"), QStringLiteral("a string"));
        if (pin.contains("archived") && !pin.value("archived").isBool())
            fail(ap.path + QStringLiteral(".archived"), QStringLiteral("true or false"));
        if (pin.contains("number")) {
            const QJsonValue n = pin.value("number");
            if (!n.isDouble() || n.toDouble() != double(n.toInt()) || n.toInt() < 1) {
                fail(ap.path + QStringLiteral(".number"), QStringLiteral("a whole number from 1"));
                continue;
            }
            ap.number = n.toInt();
            if (explicitSeen.contains(ap.number)) fail(ap.path + QStringLiteral(".number"), QStringLiteral("P%1 is twice in the manifest").arg(ap.number));
            explicitSeen.insert(ap.number);
        } else {
            while (byNumber.contains(nextNumber) || manifestNumbers.contains(nextNumber)) ++nextNumber;
            ap.number = nextNumber++;
            manifestNumbers.insert(ap.number);
        }
        const QDate date = QDateTime::fromString(pin.value("created").toString(), Qt::ISODateWithMs).toLocalTime().date();
        ap.folder = projectFolderName(ap.number, pin.value("name").toString().trimmed(), date);
        if (manifestFolders.contains(ap.folder)) fail(ap.path, QStringLiteral("%1 is twice in the manifest").arg(ap.folder));
        manifestFolders.insert(ap.folder);

        // An existing project: the same one adopted before (same origin), or a clash.
        int nextJob = 1;
        QSet<QString> existingJobs;
        const QString pdir = m_layout.projectDir(user, ap.folder);
        if (byNumber.contains(ap.number)) {
            const Project &old = byNumber.value(ap.number);
            if (old.folder != ap.folder || old.app != app || old.origin.value("data").toObject() != origin) {
                fail(ap.path + QStringLiteral(".number"), QStringLiteral("P%1 is already %2 (%3)").arg(ap.number).arg(old.folder, old.app));
                continue;
            }
            ap.exists = true;
            nextJob = old.nextJob;
            for (const QString &n : QDir(pdir).entryList({QStringLiteral("J*")}, QDir::Dirs | QDir::NoDotAndDotDot)) existingJobs.insert(n);
        } else if (QFileInfo::exists(pdir) || QFileInfo(pdir).isSymLink()) {
            fail(ap.path, QStringLiteral("%1 already exists and holds no project of this origin").arg(pdir));
            continue;
        }

        // Jobs: names, sources, parents.
        const QJsonArray jobs = pin.value("jobs").toArray();
        QSet<QString> names = existingJobs;
        QSet<QString> manifestNames;
        for (const auto &jv : jobs)
            if (isJobName(jv.toObject().value("job").toString())) manifestNames.insert(jv.toObject().value("job").toString());
        int maxNo = nextJob - 1;
        for (const QString &n : std::as_const(manifestNames)) maxNo = std::max(maxNo, jobNo(n));
        for (const QString &n : std::as_const(existingJobs)) maxNo = std::max(maxNo, jobNo(n));
        int autoNo = maxNo + 1;
        QHash<QString, QStringList> parentsOf;
        for (qsizetype k = 0; k < jobs.size(); ++k) {
            AdoptJob aj;
            aj.in = jobs.at(k).toObject();
            aj.path = ap.path + QStringLiteral(".jobs[%1]").arg(k);
            const QJsonObject &j = aj.in;
            if (j.contains("job")) {
                aj.name = j.value("job").toString();
                if (!isJobName(aj.name)) { fail(aj.path + QStringLiteral(".job"), QStringLiteral("J<n>")); continue; }
            } else {
                aj.name = QStringLiteral("J%1").arg(autoNo++);
            }
            const QJsonObject jorigin = j.value("origin").toObject();
            if (jorigin.isEmpty() || compactSize(jorigin) > 16 * 1024)
                fail(aj.path + QStringLiteral(".origin"), QStringLiteral("a non-empty object of at most 16 KiB (what the job was in the old program)"));
            if (existingJobs.contains(aj.name)) {
                Job old;
                QString e;
                if (!readJob(m_layout.jobDir(user, ap.folder, aj.name), &old, &e) || old.origin.value("data").toObject() != jorigin) {
                    fail(aj.path + QStringLiteral(".job"), QStringLiteral("%1 already exists in %2 and was not adopted from this origin").arg(aj.name, ap.folder));
                    continue;
                }
                aj.exists = true;
            } else if (names.contains(aj.name)) {
                fail(aj.path + QStringLiteral(".job"), QStringLiteral("%1 is twice in the project").arg(aj.name));
                continue;
            }
            names.insert(aj.name);
            const QString task = j.value("task").toString();
            if (!isIdentifier(task)) fail(aj.path + QStringLiteral(".task"), QStringLiteral("a task name"));
            const bool rerunnable = j.value("rerunnable").toBool(true);
            if (j.contains("rerunnable") && !j.value("rerunnable").isBool())
                fail(aj.path + QStringLiteral(".rerunnable"), QStringLiteral("true or false"));
            if (rerunnable && reg && !reg->tasks.contains(task))
                fail(aj.path + QStringLiteral(".rerunnable"), QStringLiteral("app %1 has no task %2: give \"rerunnable\": false").arg(app, task));
            const QString state = j.value("state").toString();
            if (state != QLatin1String("succeeded") && state != QLatin1String("failed") && state != QLatin1String("cancelled"))
                fail(aj.path + QStringLiteral(".state"), QStringLiteral("succeeded, failed or cancelled"));
            if (!isIso(j.value("created"))) fail(aj.path + QStringLiteral(".created"), QStringLiteral("an ISO 8601 time"));
            for (const char *t : {"started", "ended"})
                if (!j.value(QLatin1String(t)).isNull() && !j.value(QLatin1String(t)).isUndefined() && !isIso(j.value(QLatin1String(t))))
                    fail(aj.path + QLatin1Char('.') + QLatin1String(t), QStringLiteral("an ISO 8601 time or null"));
            for (const char *t : {"title", "error", "notes", "tools_version"})
                if (!j.value(QLatin1String(t)).isNull() && !j.value(QLatin1String(t)).isUndefined() && !j.value(QLatin1String(t)).isString())
                    fail(aj.path + QLatin1Char('.') + QLatin1String(t), QStringLiteral("a string or null"));
            const QJsonValue ec = j.value("exit_code");
            if (!ec.isNull() && !ec.isUndefined() && (!ec.isDouble() || ec.toDouble() != double(ec.toInt())))
                fail(aj.path + QStringLiteral(".exit_code"), QStringLiteral("a whole number or null"));
            for (const char *o : {"params", "outputs", "execution"})
                if (j.contains(QLatin1String(o)) && !j.value(QLatin1String(o)).isObject())
                    fail(aj.path + QLatin1Char('.') + QLatin1String(o), QStringLiteral("an object"));
            if (j.contains("execution")) {
                const QString mode = j.value("execution").toObject().value("mode").toString();
                if (mode != QLatin1String("local") && mode != QLatin1String("slurm"))
                    fail(aj.path + QStringLiteral(".execution.mode"), QStringLiteral("local or slurm"));
            }
            QStringList parents;
            for (const auto &p : j.value("parents").toArray()) {
                const QString pn = p.toString();
                if (!isJobName(pn) || (!manifestNames.contains(pn) && !existingJobs.contains(pn)))
                    fail(aj.path + QStringLiteral(".parents"), QStringLiteral("%1 is not a job of this project").arg(p.toVariant().toString()));
                else if (pn == aj.name)
                    fail(aj.path + QStringLiteral(".parents"), QStringLiteral("a job cannot be its own parent"));
                parents << pn;
            }
            parentsOf.insert(aj.name, parents);

            // Files.
            if (j.contains("files") && !aj.exists) {
                const QJsonObject f = j.value("files").toObject();
                aj.mode = f.value("mode").toString();
                if (aj.mode != QLatin1String("copy") && aj.mode != QLatin1String("hardlink") && aj.mode != QLatin1String("move"))
                    fail(aj.path + QStringLiteral(".files.mode"), QStringLiteral("copy, hardlink or move"));
                const QString from = f.value("from").toString();
                const QFileInfo fi(from);
                if (!QDir::isAbsolutePath(from) || !fi.isDir() || fi.isSymLink()) {
                    fail(aj.path + QStringLiteral(".files.from"), QStringLiteral("%1 is not a folder (absolute path, not a link)").arg(from));
                    continue;
                }
                aj.from = fi.canonicalFilePath();
                const QString storage = QFileInfo(m_config.storageRoot).canonicalFilePath();
                if (aj.from == storage || aj.from.startsWith(storage + QLatin1Char('/')))
                    fail(aj.path + QStringLiteral(".files.from"), QStringLiteral("%1 is inside the storage root").arg(from));
                const QJsonObject rn = f.value("rename").toObject();
                const QStringList present = QDir(aj.from).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
                QSet<QString> after(present.cbegin(), present.cend());
                for (auto it = rn.begin(); it != rn.end(); ++it) {
                    const QString to = it.value().toString();
                    if (!present.contains(it.key())) { fail(aj.path + QStringLiteral(".files.rename"), QStringLiteral("%1 is not in %2").arg(it.key(), from)); continue; }
                    if (!isSafePathPart(to) || to.startsWith(QLatin1Char('.')) || reservedNames().contains(to) || to == QLatin1String(jobfile::kOutputs)
                        || after.contains(to)) {
                        fail(aj.path + QStringLiteral(".files.rename"), QStringLiteral("%1 cannot be renamed to '%2'").arg(it.key(), to));
                        continue;
                    }
                    aj.rename.insert(it.key(), to);
                    after.remove(it.key());
                    after.insert(to);
                }
                for (const QString &n : reservedNames())
                    if (after.contains(n))
                        fail(aj.path + QStringLiteral(".files"), QStringLiteral("%1 holds %2, which Nucleo writes: rename it (\"rename\")").arg(from, n));
                if (j.contains("outputs") && after.contains(QLatin1String(jobfile::kOutputs)))
                    fail(aj.path + QStringLiteral(".files"), QStringLiteral("%1 holds outputs.json and \"outputs\" is given: rename it").arg(from));
            }
            ap.jobs.append(aj);
        }
        // Parents must not make a cycle.
        for (auto it = parentsOf.cbegin(); it != parentsOf.cend(); ++it) {
            QStringList todo = it.value();
            QSet<QString> seen;
            while (!todo.isEmpty()) {
                const QString n = todo.takeFirst();
                if (n == it.key()) { fail(ap.path, QStringLiteral("the parents of %1 make a cycle").arg(it.key())); break; }
                if (seen.contains(n)) continue;
                seen.insert(n);
                todo << parentsOf.value(n);
            }
        }
        for (const AdoptJob &aj : std::as_const(ap.jobs)) maxNo = std::max(maxNo, jobNo(aj.name));
        ap.nextJob = std::max(nextJob, maxNo + 1);
        plan.append(ap);
    }

    QJsonArray report;
    for (const AdoptProject &ap : std::as_const(plan)) {
        QJsonArray jobs;
        for (const AdoptJob &aj : ap.jobs)
            jobs.append(QJsonObject{{"job", aj.name}, {"result", aj.exists ? "exists" : dryRun ? "to_adopt" : "pending"},
                                    {"from", aj.from.isEmpty() ? QJsonValue() : QJsonValue(aj.from)}});
        report.append(QJsonObject{{"project", ap.folder}, {"number", ap.number}, {"result", ap.exists ? "exists" : dryRun ? "to_create" : "pending"},
                                  {"next_job", ap.nextJob}, {"jobs", jobs}});
    }
    if (!errors.isEmpty() || dryRun)
        return {{"ok", errors.isEmpty()}, {"dry_run", dryRun}, {"errors", errors}, {"projects", report}};

    // ---- write
    QString e;
    if (!ensureUserDataDir(user, &e))
        return {{"ok", false}, {"dry_run", false}, {"errors", QJsonArray{QJsonObject{{"at", "user"}, {"error", e}}}}};
    const QString now = isoNow();
    const QJsonObject adoptedBy{{"kind", "adopted"}, {"time", now}, {"by", user}, {"source", source}, {"nucleo_version", NUCLEO_VERSION}};
    auto originOf = [&](const QJsonObject &data) { QJsonObject o = adoptedBy; o.insert("data", data); return o; };
    int adopted = 0, skipped = 0;
    bool ok = true;
    for (qsizetype i = 0; i < plan.size() && ok; ++i) {
        AdoptProject &ap = plan[i];
        QJsonObject pr = report.at(i).toObject();
        QJsonArray jr = pr.value("jobs").toArray();
        const QString pdir = m_layout.projectDir(user, ap.folder);
        auto stop = [&](const QString &where, const QString &what) { fail(where, what); ok = false; };
        Project p;
        if (ap.exists) {
            if (Result r = loadProject(app, user, ap.folder, &p); !r.ok()) { stop(ap.path, r.message); break; }
            if (Result r = lock(p); !r.ok()) { stop(ap.path, r.message); break; }
            if (p.nextJob < ap.nextJob) {
                p.nextJob = ap.nextJob;
                p.updated = now;
                if (!m_recorder.writeProject(p, &e)) { stop(ap.path, e); break; }
            }
        } else {
            if (!m_launcher.run(user, {QStringLiteral("mkdir"), QStringLiteral("--path"), pdir}, &e)) { stop(ap.path, e); break; }
            if (Result r = lock(pdir); !r.ok()) { stop(ap.path, r.message); break; }
            p.app = app;
            p.user = user;
            p.folder = ap.folder;
            p.name = ap.in.value("name").toString().trimmed();
            p.number = ap.number;
            p.created = ap.in.value("created").toString();
            p.updated = now;
            p.archived = ap.in.value("archived").toBool();
            p.nextJob = ap.nextJob;
            p.info = ap.in.value("info").toObject();
            p.origin = originOf(ap.in.value("origin").toObject());
            QJsonObject index;
            readJsonObject(m_layout.projectsIndex(user), &index, nullptr);
            index.insert("next_project", std::max(index.value("next_project").toInt(1), ap.number + 1));
            if (!writeJsonAtomic(m_layout.projectsIndex(user), index, &e) || !m_recorder.writeProject(p, &e)) { stop(ap.path, e); break; }
            pr.insert("result", "created");
        }
        for (qsizetype k = 0; k < ap.jobs.size() && ok; ++k) {
            const AdoptJob &aj = ap.jobs.at(k);
            QJsonObject r = jr.at(k).toObject();
            if (aj.exists) { skipped++; continue; }
            const QJsonObject &j = aj.in;
            // Prepared under a hidden name, renamed into place only when complete (a failed run leaves no J<n>).
            const QString tmp = pdir + QStringLiteral("/.") + aj.name + QStringLiteral(".adopting");
            if (QFileInfo::exists(tmp) && !QDir(tmp).removeRecursively()) { stop(aj.path, QStringLiteral("cannot remove %1").arg(tmp)); break; }
            if (aj.from.isEmpty()) {
                if (!QDir().mkdir(tmp)) { stop(aj.path, QStringLiteral("cannot create %1").arg(tmp)); break; }
            } else if (aj.mode == QLatin1String("move")) {
                if (!QDir().rename(aj.from, tmp)) { stop(aj.path, QStringLiteral("cannot move %1 to %2 (another file system? use copy)").arg(aj.from, tmp)); break; }
            } else {
                QProcess cp;
                cp.start(QStringLiteral("cp"), {aj.mode == QLatin1String("hardlink") ? QStringLiteral("-al") : QStringLiteral("-a"),
                                                QStringLiteral("--no-target-directory"), QStringLiteral("--"), aj.from, tmp});
                if (!cp.waitForFinished(-1) || cp.exitStatus() != QProcess::NormalExit || cp.exitCode() != 0) {
                    stop(aj.path, QStringLiteral("cp %1 %2 failed: %3").arg(aj.from, tmp, QString::fromUtf8(cp.readAllStandardError()).trimmed()));
                    break;
                }
            }
            for (auto it = aj.rename.cbegin(); it != aj.rename.cend(); ++it)
                if (!QFile::rename(tmp + QLatin1Char('/') + it.key(), tmp + QLatin1Char('/') + it.value())) {
                    stop(aj.path, QStringLiteral("cannot rename %1 to %2").arg(it.key(), it.value()));
                    break;
                }
            if (!ok) break;
            Job job;
            job.app = app;
            job.user = user;
            job.project = ap.folder;
            job.name = aj.name;
            job.task = j.value("task").toString();
            job.title = j.value("title").toString();
            job.state = *jobStateFromString(j.value("state").toString());
            for (const auto &pv : j.value("parents").toArray()) job.parents << pv.toString();
            job.notes = j.value("notes").toString();
            if (j.contains("execution")) job.execution = Execution::fromJson(j.value("execution").toObject());
            else job.execution.mode = QStringLiteral("local");
            job.submittedBy = {j.value("submitted_by").toString(user), QStringLiteral("adopt"), QHostInfo::localHostName(), {}, {}};
            job.created = j.value("created").toString();
            job.updated = now;
            job.started = j.value("started").toString();
            job.ended = j.value("ended").toString();
            if (j.value("exit_code").isDouble()) job.exitCode = j.value("exit_code").toInt();
            job.error = j.value("error").toString();
            job.nucleoVersion = QStringLiteral(NUCLEO_VERSION);
            job.toolsVersion = j.value("tools_version").toString();
            job.origin = originOf(j.value("origin").toObject());
            job.rerunnable = j.value("rerunnable").toBool(true);
            QJsonObject timing{{"created", job.created}, {"recorded", now}};
            if (!job.started.isEmpty()) timing.insert("started", job.started);
            if (!job.ended.isEmpty()) timing.insert("ended", job.ended);
            if (!writeJsonAtomic(tmp + QLatin1Char('/') + QLatin1String(jobfile::kParams), j.value("params").toObject(), &e)
                || (j.contains("outputs") && !writeJsonAtomic(tmp + QLatin1Char('/') + QLatin1String(jobfile::kOutputs), j.value("outputs").toObject(), &e))
                || !m_recorder.adopt(job, tmp, timing, &e)) {
                stop(aj.path, e);
                break;
            }
            const QString dir = m_layout.jobDir(user, ap.folder, aj.name);
            if (!QDir().rename(tmp, dir)) { stop(aj.path, QStringLiteral("cannot rename %1 to %2").arg(tmp, dir)); break; }
            if (!m_recorder.rebuildJob(job, &e)) qWarning().noquote() << "record behind for" << dir << ":" << e;
            r.insert("result", "adopted");
            jr.replace(k, r);
            adopted++;
        }
        pr.insert("jobs", jr);
        report.replace(i, pr);
        qInfo().noquote() << "adopted" << user << app << ap.folder << "(" + pr.value("result").toString() + ")";
    }
    return {{"ok", ok}, {"dry_run", false}, {"errors", errors}, {"projects", report}, {"jobs_adopted", adopted}, {"jobs_skipped", skipped}};
}

} // namespace nucleo
