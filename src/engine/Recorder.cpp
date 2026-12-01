#include "Recorder.h"
#include "Config.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>

namespace nucleo {

namespace {
QString file(const QString &dir, const char *name) { return dir + QLatin1Char('/') + QLatin1String(name); }

QList<QJsonObject> readEvents(const QString &path)
{
    QList<QJsonObject> out;
    QFile f;
    if (!openForRead(path, &f, nullptr))
        return out;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine().trimmed();
        if (line.isEmpty()) continue;
        const QJsonDocument d = QJsonDocument::fromJson(line);
        if (d.isObject()) out << d.object();
    }
    return out;
}
} // namespace

Recorder::Recorder(const Config &config, StorageLayout layout) : m_config(config), m_layout(std::move(layout)) {}
Recorder::~Recorder() = default;

RecordDb *Recorder::sqlite(const QString &user, const QString &app, const QString &folder, QString *error)
{
    const QString path = m_layout.projectDir(user, folder) + QStringLiteral("/project.sqlite");
    auto it = m_sqlite.find(path);
    if (it != m_sqlite.end())
        return it->get();
    auto db = RecordDb::openSqlite(path, error);
    if (!db)
        return nullptr;
    return m_sqlite.insert(path, std::shared_ptr<RecordDb>(std::move(db)))->get();
}

void Recorder::closeProject(const QString &user, const QString &folder)
{
    m_sqlite.remove(m_layout.projectDir(user, folder) + QStringLiteral("/project.sqlite"));
}

void Recorder::removeProject(const QString &user, const QString &app, const QString &folder)
{
    closeProject(user, folder);
    QString e;
    if (RecordDb *m = mariaUsed() ? mariadb(app, &e) : nullptr)
        if (!m->deleteProject(user, folder, &e)) qWarning().noquote() << "cannot delete MariaDB rows of" << user << folder << ":" << e;
}

bool Recorder::mariaUsed() const { return !m_config.localMode; }

RecordDb *Recorder::mariadb(const QString &app, QString *error)
{
    if (!mariaUsed()) {
        if (error) *error = QStringLiteral("MariaDB is not used by a local Nucleo");
        return nullptr;
    }
    auto it = m_maria.find(app);
    if (it != m_maria.end())
        return it->get();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (m_mariaRetryAt.value(app) > now) {
        if (error) *error = QStringLiteral("MariaDB for %1 unavailable (next try in %2 s)").arg(app).arg(m_mariaRetryAt.value(app) - now);
        return nullptr;
    }
    auto db = RecordDb::openMariaDb(m_config, app, error);
    if (!db) {
        m_mariaRetryAt.insert(app, now + 60);
        return nullptr;
    }
    return m_maria.insert(app, std::shared_ptr<RecordDb>(std::move(db)))->get();
}

bool Recorder::writeProject(const Project &p, QString *error)
{
    const QString dir = m_layout.projectDir(p.user, p.folder);
    const QString path = dir + QStringLiteral("/project.json");
    if (!QDir().mkpath(dir)) {
        if (error) *error = QStringLiteral("cannot create %1").arg(dir);
        return false;
    }
    if (!writeJsonAtomic(path, p.toJson(), error))
        return false;
    // A project placed outside the root: a copy beside its link, so that it is still listed (to be re-pointed)
    // when its folder is moved by hand.
    const QString copy = m_layout.userDataDir(p.user) + QStringLiteral("/placed/") + p.folder + QStringLiteral(".json");
    if (QFileInfo(dir).isSymLink()) {
        QDir().mkpath(QFileInfo(copy).path());
        writeJsonAtomic(copy, p.toJson(), nullptr);
    } else {
        QFile::remove(copy);
    }
    QString e;
    if (!rebuildProject(p, &e))
        qWarning().noquote() << "record behind for project" << p.folder << ":" << e;
    return true;
}

bool Recorder::rebuildProject(const Project &p, QString *error)
{
    const QString sha = fileSha1(m_layout.projectDir(p.user, p.folder) + QStringLiteral("/project.json"));
    QStringList errors;
    QString e;
    RecordDb *s = sqlite(p.user, p.app, p.folder, &e);
    if (!s || !s->upsertProject(p, sha, &e)) errors << e;
    e.clear();
    if (mariaUsed()) {
        RecordDb *m = mariadb(p.app, &e);
        if (!m || !m->upsertProject(p, sha, &e)) errors << e;
    }
    if (error) *error = errors.join(QStringLiteral("; "));
    return errors.isEmpty();
}

bool Recorder::create(Job &job, const QString &by, QString *error)
{
    const QString dir = jobDir(job);
    const QString now = isoNow();
    job.state = JobState::Draft;
    job.created = now;
    job.updated = now;
    if (!writeJsonAtomic(file(dir, jobfile::kJob), job.toJson(), error))
        return false;
    const QJsonObject event{{"time", now}, {"from", QString()}, {"to", toString(JobState::Draft)}, {"cause", "created"}, {"by", by}};
    appendJsonLine(file(dir, jobfile::kEvents), event, nullptr);
    writeJsonAtomic(file(dir, jobfile::kTiming), {{"created", now}}, nullptr);
    writeSql(job, 1, event);
    return true;
}

bool Recorder::adopt(const Job &job, const QString &dir, const QJsonObject &timing, QString *error)
{
    if (!writeJsonAtomic(file(dir, jobfile::kJob), job.toJson(), error))
        return false;
    const QJsonObject event{{"time", job.updated}, {"from", QString()}, {"to", toString(job.state)}, {"cause", "adopted"},
                            {"by", job.submittedBy.user}};
    return appendJsonLine(file(dir, jobfile::kEvents), event, error) && writeJsonAtomic(file(dir, jobfile::kTiming), timing, error);
}

bool Recorder::commit(Job &job, std::optional<JobState> to, const QString &cause, const QString &by, QString *error)
{
    const QString dir = jobDir(job);
    const JobState from = job.state;
    const QString now = isoNow();
    if (to) {
        if (!canMove(from, *to)) {
            if (error) *error = QStringLiteral("%1 cannot move from %2 to %3").arg(job.name, toString(from), toString(*to));
            return false;
        }
        job.state = *to;
        if (*to == JobState::Queued) job.queuedAt = now;
        if (*to == JobState::Running && job.started.isEmpty()) job.started = now;
        if ((*to == JobState::Finishing || isTerminal(*to)) && job.ended.isEmpty()) job.ended = now;
        if (*to == JobState::Draft) { job.queuedAt.clear(); job.started.clear(); job.ended.clear(); }
    }
    job.updated = now;
    if (!writeJsonAtomic(file(dir, jobfile::kJob), job.toJson(), error)) {
        job.state = from;
        return false;
    }
    QJsonObject event;
    int seq = 0;
    if (to) {
        event = {{"time", now}, {"from", toString(from)}, {"to", toString(*to)}, {"cause", cause}, {"by", by}};
        appendJsonLine(file(dir, jobfile::kEvents), event, nullptr);
        seq = int(readEvents(file(dir, jobfile::kEvents)).size());
        QJsonObject timing;
        readJsonObject(file(dir, jobfile::kTiming), &timing, nullptr);
        const char *k = *to == JobState::Draft ? "created" : *to == JobState::Waiting ? "submitted"
                      : *to == JobState::Queued ? "queued" : *to == JobState::Running ? "started"
                      : *to == JobState::Finishing ? "ended" : isTerminal(*to) ? "recorded" : nullptr;
        if (k && !(qstrcmp(k, "started") == 0 && timing.contains("started")))
            timing.insert(QLatin1String(k), now);
        if (isTerminal(*to) && !timing.contains("ended"))
            timing.insert("ended", now);
        writeJsonAtomic(file(dir, jobfile::kTiming), timing, nullptr);
    }
    writeSql(job, seq, event);
    return true;
}

void Recorder::writeSql(const Job &job, int seq, const QJsonObject &event)
{
    const QString dir = jobDir(job);
    const QString sha = fileSha1(file(dir, jobfile::kJob));
    QJsonObject params;
    readJsonObject(file(dir, jobfile::kParams), &params, nullptr);
    QStringList errors;
    QString e;
    RecordDb *s = sqlite(job.user, job.app, job.project, &e);
    if (!s || !s->upsertJob(job, params, sha, &e) || (seq > 0 && !s->upsertEvent(job, seq, event, &e)))
        errors << e;
    e.clear();
    if (mariaUsed()) {
        RecordDb *m = mariadb(job.app, &e);
        if (!m || !m->upsertJob(job, params, sha, &e) || (seq > 0 && !m->upsertEvent(job, seq, event, &e)))
            errors << e;
    }
    if (!errors.isEmpty()) {
        if (!m_behind.contains(key(job))) // once per job until it is caught up
            qWarning().noquote() << "record behind for" << key(job) << ":" << errors.join(QStringLiteral("; "));
        m_behind.insert(key(job), job);
    }
}

void Recorder::setTimingPhases(const Job &job, const QJsonArray &phases)
{
    const QString path = file(jobDir(job), jobfile::kTiming);
    QJsonObject timing;
    readJsonObject(path, &timing, nullptr);
    timing.insert("phases", phases);
    writeJsonAtomic(path, timing, nullptr);
}

void Recorder::recordResults(const Job &job, const QJsonArray &files, const QJsonObject &resources)
{
    QStringList errors;
    QString e;
    RecordDb *s = sqlite(job.user, job.app, job.project, &e);
    if (!s || !s->replaceOutputs(job, files, &e) || !s->upsertResources(job, resources, &e)) errors << e;
    e.clear();
    if (mariaUsed()) {
        RecordDb *m = mariadb(job.app, &e);
        if (!m || !m->replaceOutputs(job, files, &e) || !m->upsertResources(job, resources, &e)) errors << e;
    }
    if (!errors.isEmpty()) {
        m_behind.insert(key(job), job);
        qWarning().noquote() << "record behind for" << key(job) << ":" << errors.join(QStringLiteral("; "));
    }
}

void Recorder::removeJob(const Job &job)
{
    QString e;
    if (RecordDb *s = sqlite(job.user, job.app, job.project, &e)) s->deleteJob(job, &e);
    if (mariaUsed()) {
        if (RecordDb *m = mariadb(job.app, &e)) {
            if (!m->deleteJob(job, &e)) qWarning().noquote() << "cannot delete MariaDB rows of" << key(job) << ":" << e;
        } else {
            qWarning().noquote() << "cannot delete MariaDB rows of" << key(job) << ":" << e << "(check-and-repair removes them)";
        }
    }
    m_behind.remove(key(job));
}

bool Recorder::rebuildJob(const Job &job, QString *error)
{
    const QString dir = jobDir(job);
    const QString sha = fileSha1(file(dir, jobfile::kJob));
    QJsonObject params, outputs, resources;
    readJsonObject(file(dir, jobfile::kParams), &params, nullptr);
    const bool hasOutputs = readJsonObject(file(dir, jobfile::kOutputs), &outputs, nullptr)
        && outputs.value("run_id").toString() == job.runId;
    const bool hasResources = readJsonObject(file(dir, jobfile::kResources), &resources, nullptr);
    const QList<QJsonObject> events = readEvents(file(dir, jobfile::kEvents));
    QStringList errors;
    for (int which = 0; which < (mariaUsed() ? 2 : 1); ++which) {
        QString e;
        RecordDb *db = which == 0 ? sqlite(job.user, job.app, job.project, &e) : mariadb(job.app, &e);
        bool ok = db && db->upsertJob(job, params, sha, &e) && db->replaceEvents(job, events, &e)
            && db->replaceOutputs(job, hasOutputs ? outputs.value("files").toArray() : QJsonArray(), &e)
            && (!hasResources || db->upsertResources(job, resources, &e));
        if (!ok) errors << e;
    }
    if (errors.isEmpty())
        m_behind.remove(key(job));
    if (error) *error = errors.join(QStringLiteral("; "));
    return errors.isEmpty();
}

QStringList Recorder::behind() const { return m_behind.keys(); }

void Recorder::retryBehind()
{
    const auto jobs = m_behind.values();
    for (const Job &stale : jobs) {
        QJsonObject o;
        Job current;
        if (!readJsonObject(file(jobDir(stale), jobfile::kJob), &o, nullptr) || !Job::fromJson(o, &current, nullptr)) {
            m_behind.remove(key(stale));
            continue;
        }
        QString e;
        rebuildJob(current, &e);
    }
}

}
