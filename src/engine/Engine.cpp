#include "Engine.h"
#include "ProjectLock.h"
#include "ServiceLog.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"
#include "nucleo/core/Version.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QFile>
#include <QJsonDocument>
#include <QSysInfo>
#include <QUuid>
#include <algorithm>
#include <csignal>
#include <sys/types.h>
#include <unistd.h>

namespace nucleo {

namespace {
QString jf(const QString &dir, const char *name) { return dir + QLatin1Char('/') + QLatin1String(name); }
int jobNumber(const QString &name) { return name.mid(1).toInt(); }
} // namespace

Engine::Engine(Config config, QObject *parent)
    : QObject(parent), m_config(std::move(config)), m_layout(m_config.storageRoot),
      m_recorder(m_config, m_layout), m_launcher(m_config), m_instance(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
    // Users can change their own folders: what the service reads there must be theirs (JsonFile.h).
    installUserFolderGuard(m_config.storageRoot);
    connect(&m_tick, &QTimer::timeout, this, &Engine::tick);
    connect(&m_slurmTimer, &QTimer::timeout, this, &Engine::pollSlurm);
    connect(&m_sampleTimer, &QTimer::timeout, this, &Engine::sampleLocal);
    connect(&m_tablesTimer, &QTimer::timeout, this, &Engine::tablesTick);
    connect(&m_heartbeat, &QTimer::timeout, this, &Engine::heartbeat);
    // Screens follow job changes through the app's event stream; each entry is shown only to the job's user.
    connect(this, &Engine::jobChanged, this, [this](const Job &j) {
        m_appEvents.publish(j.app, QStringLiteral("job"), j.user,
                            {{"project", j.project}, {"job", j.name}, {"task", j.task}, {"state", toString(j.state)}});
    });
    connect(&m_trainingTimer, &QTimer::timeout, this, [this] {
        if (m_training) qInfo().noquote() << "training store check:" << QJsonDocument(m_training->check()).toJson(QJsonDocument::Compact);
    });
}

Engine::~Engine() { stop(); }

bool Engine::loadApps(QString *error)
{
    m_apps.clear();
    for (const QString &dir : m_config.registrationDirs) {
        const QStringList files = QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
        for (const QString &f : files) {
            Registration r;
            QString e;
            if (!Registration::load(dir + QLatin1Char('/') + f, &r, &e)) {
                if (error) *error = e;
                return false;
            }
            if (r.app == QLatin1String("instruments")) {
                // <prefix>instruments is the instruments' MariaDB database (docs/instruments.md §7.1).
                if (error) *error = QStringLiteral("%1: the app name \"instruments\" is reserved").arg(r.sourceFile);
                return false;
            }
            if (m_apps.contains(r.app)) {
                if (error) *error = QStringLiteral("app %1 is registered twice (%2 and %3)").arg(r.app, m_apps.value(r.app).sourceFile, r.sourceFile);
                return false;
            }
            qInfo().noquote() << "registered app" << r.app << r.version << "with" << r.tasks.size() << "tasks from" << r.sourceFile;
            if (!r.screensDir.isEmpty()) qInfo().noquote() << "app" << r.app << "screens:" << QStringList(r.screens.keys()).join(QLatin1Char(','));
            for (const QString &se : std::as_const(r.screenErrors)) qWarning().noquote() << "app" << r.app << "screen left out:" << se;
            for (const QString &se : std::as_const(r.skillErrors)) qWarning().noquote() << "AI skill left out:" << se;
            m_apps.insert(r.app, r);
        }
    }
    return true;
}

QList<Job> Engine::runningJobs(const QString &app) const
{
    QList<Job> out;
    for (const auto &a : m_active)
        if (a->job.app == app && a->job.state == JobState::Running) out << a->job;
    return out;
}

bool Engine::start(QString *error)
{
    if (!QDir(m_config.storageRoot).exists()) {
        if (error) *error = QStringLiteral("storage root %1 does not exist").arg(m_config.storageRoot);
        return false;
    }
    for (const QString &exe : {m_config.nucleoRun, m_config.nucleoLaunch})
        if (!QFileInfo(exe).isExecutable()) {
            if (error) *error = QStringLiteral("%1 is not executable").arg(exe);
            return false;
        }
    if (!loadApps(error))
        return false;
    qInfo().noquote() << "Nucleo" << NUCLEO_VERSION << "instance" << m_instance << "as" << serviceUser()
                      << "storage" << m_config.storageRoot;
    if (!m_recorder.mariaUsed())
        qInfo().noquote() << "records: job.json and SQLite; MariaDB is not used by a local Nucleo";
    for (const auto &app : std::as_const(m_apps)) {
        QString e;
        if (m_recorder.mariaUsed() && !m_recorder.mariadb(app.app, &e))
            qWarning().noquote() << "MariaDB record unavailable for" << app.app << ":" << e;
    }
    if (!m_config.trainingRoot.isEmpty()) {
        TrainingSettings ts{m_config.trainingRoot, m_config.trainingReviewers, m_config.trainingMaxImageMb};
        if (m_config.localMode) ts.reviewers << serviceUser(); // a local Nucleo's user is its only reviewer
        m_training = std::make_unique<TrainingStore>(ts);
        if (!m_training->open(error)) {
            m_training.reset();
            return false;
        }
        qInfo().noquote() << "training store" << m_config.trainingRoot;
        m_trainingTimer.start(24 * 3600 * 1000);
    }
    recover();
    m_tick.start(1000);
    m_slurmTimer.start(m_config.slurmPollS * 1000);
    m_sampleTimer.start(5000);
    m_tablesTimer.start(5000);
    m_heartbeat.start(30000);
    return true;
}

void Engine::stop()
{
    m_tick.stop();
    m_slurmTimer.stop();
    m_sampleTimer.stop();
    m_tablesTimer.stop();
    m_heartbeat.stop();
    // A table worker finishes its transaction; its job is finished again after a restart (rows apply twice safely).
    for (QThread *t : std::as_const(m_tableWorkers)) {
        t->disconnect(this);
        t->wait();
        delete t;
    }
    m_tableWorkers.clear();
    // Running local jobs keep running (their nucleo-run writes the files); a restart re-attaches.
    for (auto &a : m_active)
        if (a->process && !a->preparing) {
            a->process->disconnect(this);
            a->process->setParent(nullptr);
        }
    for (const QString &dir : std::as_const(m_locked))
        ProjectLock::release(dir, m_instance);
    m_locked.clear();
}

// ---------------------------------------------------------------- projects

Result Engine::appFor(const QString &app, const QString &user, const Registration **reg)
{
    const auto it = m_apps.constFind(app);
    if (it == m_apps.constEnd())
        return Result::fail(404, "not_found", QStringLiteral("no app %1").arg(app));
    if (!isSafePathPart(user))
        return Result::fail(400, "bad_request", QStringLiteral("invalid user"));
    if (reg) *reg = &it.value();
    return {};
}

Result Engine::lock(const QString &dir)
{
    QString holder;
    if (!ProjectLock::acquire(dir, m_instance, &holder))
        return Result::fail(409, "project_locked", QStringLiteral("project is locked by another Nucleo on %1").arg(holder),
                            {{"holder", holder}});
    m_locked.insert(dir);
    return {};
}

Result Engine::lock(const Project &p)
{
    if (m_busyProjects.contains(p.user + QLatin1Char('/') + p.folder))
        return Result::fail(409, "project_busy", QStringLiteral("%1 has an operation running (move, copy, archive or delete)").arg(p.folder));
    return lock(m_layout.projectDir(p.user, p.folder));
}

void Engine::heartbeat()
{
    static QDate pruned;
    if (pruned != QDate::currentDate()) { ServiceLog::prune(); pruned = QDate::currentDate(); }
    for (const QString &dir : std::as_const(m_locked)) {
        QString holder;
        if (!ProjectLock::acquire(dir, m_instance, &holder))
            qCritical().noquote() << "lost the lock of" << dir << "to" << holder;
    }
    m_recorder.retryBehind();
}

QList<Project> Engine::allProjects(const QString &user) const
{
    QList<Project> out;
    const QString dir = m_layout.userDir(user);
    // Hidden folders (.nucleo) are not listed. A link that points nowhere (a placed project moved by hand) is
    // listed from its copy in .nucleo/placed, marked folderMissing.
    for (const QString &f : QDir(dir).entryList(QDir::Dirs | QDir::System | QDir::NoDotAndDotDot, QDir::Name)) {
        Project p;
        QJsonObject o;
        const QFileInfo fi(dir + QLatin1Char('/') + f);
        const bool dangling = fi.isSymLink() && !QFileInfo(fi.symLinkTarget()).isDir();
        const QString file = dangling ? m_layout.userDataDir(user) + QStringLiteral("/placed/") + f + QStringLiteral(".json")
                                      : fi.filePath() + QStringLiteral("/project.json");
        if (!fi.isDir() && !dangling) continue;
        if (readJsonObject(file, &o, nullptr) && Project::fromJson(o, &p, nullptr) && p.folder == f && p.user == user) {
            p.folderMissing = dangling;
            out.append(p);
        }
    }
    std::sort(out.begin(), out.end(), [](const Project &a, const Project &b) { return a.number < b.number; });
    return out;
}

bool Engine::ensureUserDataDir(const QString &user, QString *error)
{
    if (QFileInfo(m_layout.userDataDir(user)).isDir()) return true;
    return m_launcher.run(user, {QStringLiteral("mkdir"), QStringLiteral("--path"), m_layout.userDataDir(user)}, error);
}

Result Engine::listProjects(const QString &app, const QString &user, QList<Project> *out)
{
    if (Result r = appFor(app, user, nullptr); !r.ok()) return r;
    for (const Project &p : allProjects(user))
        if (p.app == app) out->append(p);
    return {};
}

Result Engine::createProject(const QString &app, const QString &user, const QString &name, Project *out, const QString &location)
{
    if (Result r = appFor(app, user, nullptr); !r.ok()) return r;
    QString e;
    if (!m_launcher.canActFor(user, &e))
        return Result::fail(403, "forbidden", e);
    // Project numbers are counted per user over all apps and never reused: projects.json keeps the next one.
    if (!ensureUserDataDir(user, &e))
        return Result::fail(500, "internal", e);
    const QString index = m_layout.projectsIndex(user);
    QJsonObject idx;
    readJsonObject(index, &idx, nullptr);
    const QList<Project> existing = allProjects(user);
    int next = std::max(idx.value("next_project").toInt(1), existing.isEmpty() ? 1 : existing.last().number + 1);
    Project p;
    p.app = app;
    p.user = user;
    p.number = next;
    p.name = name.trimmed();
    p.folder = projectFolderName(next, p.name, QDate::currentDate());
    p.created = p.updated = isoNow();
    const QString dir = m_layout.projectDir(user, p.folder);
    if (QFileInfo::exists(dir) || QFileInfo(dir).isSymLink())
        return Result::fail(409, "bad_request", QStringLiteral("%1 already exists").arg(p.folder));
    QString where;
    if (!location.isEmpty() && !checkLocation(user, location, &where, &e))
        return Result::fail(400, "bad_request", e);
    if (where.isEmpty() || where == QFileInfo(m_layout.userDir(user)).canonicalFilePath()) {
        if (!m_launcher.run(user, {QStringLiteral("mkdir"), QStringLiteral("--path"), dir}, &e))
            return Result::fail(500, "internal", e);
    } else {
        // Placed elsewhere: the folder there, and a link to it at <root>/<user>/<folder>.
        const QString target = where + QLatin1Char('/') + p.folder;
        if (QFileInfo::exists(target)) return Result::fail(409, "bad_request", QStringLiteral("%1 already exists").arg(target));
        if (!m_launcher.run(user, {QStringLiteral("project"), QStringLiteral("--op"), QStringLiteral("link"), QStringLiteral("--link"), dir,
                                   QStringLiteral("--dst"), target}, &e))
            return Result::fail(500, "internal", e);
        // The folder of placed projects' copies belongs to the user, like every folder the service reads there.
        if (!m_launcher.run(user, {QStringLiteral("mkdir"), QStringLiteral("--path"), m_layout.userDataDir(user) + QStringLiteral("/placed")}, &e))
            return Result::fail(500, "internal", e);
    }
    if (Result r = lock(dir); !r.ok()) return r;
    idx.insert("next_project", next + 1);
    if (!writeJsonAtomic(index, idx, &e) || !m_recorder.writeProject(p, &e))
        return Result::fail(500, "internal", e);
    qInfo().noquote() << "project created" << user << app << p.folder;
    *out = p;
    return {};
}

bool Engine::checkLocation(const QString &user, const QString &location, QString *canonical, QString *error) const
{
    if (!QDir::isAbsolutePath(location) || location.split(QLatin1Char('/')).contains(QStringLiteral(".."))) {
        if (error) *error = QStringLiteral("location must be an absolute folder");
        return false;
    }
    const QString c = QFileInfo(location).canonicalFilePath();
    if (c.isEmpty() || !QFileInfo(c).isDir()) {
        if (error) *error = QStringLiteral("%1 is not an existing folder").arg(location);
        return false;
    }
    *canonical = c;
    if (c == QFileInfo(m_layout.userDir(user)).canonicalFilePath()) return true;
    for (const QString &p : m_config.projectParents) {
        if (p == QLatin1String("*")) return true;
        const QString cp = QFileInfo(p).canonicalFilePath();
        if (!cp.isEmpty() && (c == cp || c.startsWith(cp + QLatin1Char('/')))) return true;
    }
    if (error) *error = m_config.projectParents.isEmpty()
        ? QStringLiteral("projects stay in the storage root on this Nucleo ([storage] project_parents is not set)")
        : QStringLiteral("%1 is not under a folder projects may go to: %2").arg(location, m_config.projectParents.join(QStringLiteral(", ")));
    return false;
}

QString Engine::projectFolderPath(const QString &user, const QString &folder) const
{
    const QFileInfo fi(m_layout.projectDir(user, folder));
    return fi.isSymLink() ? fi.symLinkTarget() : fi.absoluteFilePath();
}

Result Engine::repointProject(const QString &app, const QString &user, const QString &folder, const QString &dir, Project *out)
{
    if (Result r = appFor(app, user, nullptr); !r.ok()) return r;
    if (!isSafePathPart(folder)) return Result::fail(400, "bad_request", QStringLiteral("invalid project"));
    if (m_busyProjects.contains(user + QLatin1Char('/') + folder)) return Result::fail(409, "project_busy", QStringLiteral("%1 has an operation running").arg(folder));
    QString e, where;
    if (!checkLocation(user, QFileInfo(dir).path(), &where, &e)) return Result::fail(400, "bad_request", e);
    QJsonObject o;
    Project p;
    if (!readJsonObject(dir + QStringLiteral("/project.json"), &o, &e) || !Project::fromJson(o, &p, &e))
        return Result::fail(400, "bad_request", QStringLiteral("%1 holds no project.json").arg(dir));
    if (p.folder != folder || p.user != user || p.app != app)
        return Result::fail(400, "bad_request", QStringLiteral("%1 holds project %2 of %3 (%4), not %5").arg(dir, p.folder, p.user, p.app, folder));
    m_recorder.closeProject(user, folder);
    if (!m_launcher.run(user, {QStringLiteral("project"), QStringLiteral("--op"), QStringLiteral("relink"), QStringLiteral("--link"),
                               m_layout.projectDir(user, folder), QStringLiteral("--dst"), QDir::cleanPath(dir)}, &e))
        return Result::fail(400, "bad_request", e);
    qInfo().noquote() << "project" << user << folder << "points to" << dir;
    return loadProject(app, user, folder, out);
}

QJsonObject Engine::ProjectOp::toJson() const
{
    QJsonObject o{{"id", id}, {"op", op}, {"app", app}, {"project", project}, {"state", state}, {"done", double(done)},
                  {"total", double(total)}, {"started", started}, {"ended", ended.isEmpty() ? QJsonValue() : QJsonValue(ended)},
                  {"error", error.isEmpty() ? QJsonValue() : QJsonValue(error)}};
    if (!archive.isEmpty()) o.insert("archive", archive);
    if (!newProject.isEmpty()) o.insert("new_project", newProject);
    return o;
}

Result Engine::projectOp(const QString &user, const QString &id, ProjectOp *out) const
{
    const auto it = m_ops.constFind(id);
    if (it == m_ops.cend() || (it->user != user && !isAdmin(user))) return Result::fail(404, "not_found", QStringLiteral("no operation %1").arg(id));
    *out = *it;
    return {};
}

QList<Engine::ProjectOp> Engine::projectOps(const QString &user) const
{
    QList<ProjectOp> out;
    for (const ProjectOp &o : m_ops) if (o.user == user) out << o;
    std::sort(out.begin(), out.end(), [](const ProjectOp &a, const ProjectOp &b) { return a.started > b.started; });
    return out;
}

Result Engine::startProjectOp(const QString &app, const QString &user, const QString &folder, const QString &op, const QJsonObject &body,
                              ProjectOp *out)
{
    static const QStringList ops{QStringLiteral("move"), QStringLiteral("copy"), QStringLiteral("archive"), QStringLiteral("delete")};
    if (!ops.contains(op)) return Result::fail(404, "not_found", QStringLiteral("no project operation %1").arg(op));
    // Deleting a placed project whose folder is gone (folder_missing): its link, its copy and its records go;
    // nothing else exists to remove. Done at once.
    if (op == QLatin1String("delete") && isSafePathPart(folder)) {
        const QFileInfo li(m_layout.projectDir(user, folder));
        const QString copy = m_layout.userDataDir(user) + QStringLiteral("/placed/") + folder + QStringLiteral(".json");
        QJsonObject pj;
        Project gone;
        if (li.isSymLink() && !QFileInfo(li.symLinkTarget()).exists() && readJsonObject(copy, &pj, nullptr)
            && Project::fromJson(pj, &gone, nullptr) && gone.app == app && gone.user == user) {
            if (Result r = appFor(app, user, nullptr); !r.ok()) return r;
            QString e;
            if (!m_launcher.run(user, {QStringLiteral("project"), QStringLiteral("--op"), QStringLiteral("forget"), QStringLiteral("--link"), li.filePath()}, &e))
                return Result::fail(500, "internal", e);
            QFile::remove(copy);
            m_recorder.removeProject(user, app, folder);
            m_locked.remove(li.filePath());
            ProjectOp o;
            o.id = QUuid::createUuid().toString(QUuid::Id128).left(16);
            o.op = op;
            o.app = app;
            o.user = user;
            o.project = folder;
            o.state = QStringLiteral("succeeded");
            o.started = o.ended = isoNow();
            m_ops.insert(o.id, o);
            qInfo().noquote() << "project" << user << folder << "forgotten (its folder was missing)";
            *out = o;
            return {};
        }
    }
    Project p;
    if (Result r = loadProject(app, user, folder, &p); !r.ok()) return r;
    const QString busyKey = user + QLatin1Char('/') + folder;
    if (m_busyProjects.contains(busyKey)) return Result::fail(409, "project_busy", QStringLiteral("%1 has an operation running").arg(folder));
    // Refused while a job of the project is active (a draft is not).
    QList<Job> jobs;
    listJobs(app, user, folder, &jobs);
    for (const Job &j : std::as_const(jobs))
        if (j.state != JobState::Draft && !isTerminal(j.state))
            return Result::fail(409, "project_busy", QStringLiteral("%1 is %2: cancel it or wait").arg(j.name, toString(j.state)));
    const QString link = m_layout.projectDir(user, folder);
    QStringList args{QStringLiteral("project"), QStringLiteral("--op"), op, QStringLiteral("--link"), link};
    ProjectOp o;
    o.id = QUuid::createUuid().toString(QUuid::Id128).left(16);
    o.op = op;
    o.app = app;
    o.user = user;
    o.project = folder;
    o.started = isoNow();
    QString e;
    if (op == QLatin1String("move")) {
        QString where;
        if (!checkLocation(user, body.value("location").toString(), &where, &e)) return Result::fail(400, "bad_request", e);
        if (QFileInfo(QFileInfo(projectFolderPath(user, folder)).path()).canonicalFilePath() == where)
            return Result::fail(400, "bad_request", QStringLiteral("%1 is already in %2").arg(folder, where));
        args << QStringLiteral("--dst") << where + QLatin1Char('/') + folder;
    } else if (op == QLatin1String("copy")) {
        // A new project (new number) with the files, but no jobs (as CREMP's old copy).
        Project np;
        if (Result r = createProject(app, user, body.value("name").toString(p.name), &np, body.value("location").toString()); !r.ok()) return r;
        if (body.contains("info"))
            if (Result r = updateProject(app, user, np.folder, {{"info", body.value("info")}}, &np); !r.ok()) return r;
        o.newProject = np.folder;
        args = QStringList{QStringLiteral("project"), QStringLiteral("--op"), op, QStringLiteral("--link"), m_layout.projectDir(user, np.folder),
                           QStringLiteral("--from"), link};
    } else if (op == QLatin1String("archive")) {
        // <app>_export.json (the project and every job record) goes into the archive with the files.
        QJsonArray js;
        for (const Job &j : std::as_const(jobs)) js.append(j.toJson());
        if (!writeJsonAtomic(link + QLatin1Char('/') + app + QStringLiteral("_export.json"),
                             {{"exported", isoNow()}, {"nucleo_version", QStringLiteral(NUCLEO_VERSION)}, {"project", p.toJson()}, {"jobs", js}}, &e))
            return Result::fail(500, "internal", e);
    }
    if (op != QLatin1String("copy")) m_recorder.closeProject(user, folder);
    m_busyProjects.insert(busyKey);
    m_ops.insert(o.id, o);
    auto *proc = new QProcess(this);
    m_launcher.setup(*proc, user, args, m_config.storageRoot);
    auto buffer = std::make_shared<QByteArray>();
    const QString id = o.id;
    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc, buffer, id] {
        *buffer += proc->readAllStandardOutput();
        qsizetype nl;
        while ((nl = buffer->indexOf('\n')) >= 0) {
            const QJsonObject line = QJsonDocument::fromJson(buffer->left(nl)).object();
            buffer->remove(0, nl + 1);
            ProjectOp &x = m_ops[id];
            if (line.contains("total")) x.total = qint64(line.value("total").toDouble());
            if (line.contains("done")) x.done = qint64(line.value("done").toDouble());
            if (line.contains("archive")) x.archive = line.value("archive").toString();
            if (line.contains("error")) x.error = line.value("error").toString();
        }
    });
    connect(proc, &QProcess::finished, this, [this, proc, id, busyKey, app, user, folder, link](int code, QProcess::ExitStatus status) {
        proc->deleteLater();
        ProjectOp &x = m_ops[id];
        x.ended = isoNow();
        if (status == QProcess::NormalExit && code == 0) {
            x.state = QStringLiteral("succeeded");
            if (x.op == QLatin1String("move")) {
                // The copy that keeps a placed project listed when its folder is moved by hand.
                const QString copy = m_layout.userDataDir(user) + QStringLiteral("/placed/") + folder + QStringLiteral(".json");
                QJsonObject pj;
                if (QFileInfo(link).isSymLink() && readJsonObject(link + QStringLiteral("/project.json"), &pj, nullptr)) {
                    QString me;
                    m_launcher.run(user, {QStringLiteral("mkdir"), QStringLiteral("--path"), QFileInfo(copy).path()}, &me);
                    writeJsonAtomic(copy, pj, nullptr);
                } else {
                    QFile::remove(copy);
                }
            }
            if (x.op == QLatin1String("delete") || x.op == QLatin1String("archive")) {
                m_recorder.removeProject(user, app, folder);
                m_locked.remove(link);
                QFile::remove(m_layout.userDataDir(user) + QStringLiteral("/placed/") + folder + QStringLiteral(".json"));
            }
        } else {
            x.state = QStringLiteral("failed");
            if (x.error.isEmpty()) x.error = QString::fromUtf8(proc->readAllStandardError()).trimmed().right(800);
        }
        m_busyProjects.remove(busyKey);
        qInfo().noquote() << "project" << x.op << user << folder << x.state << x.error;
    });
    proc->start();
    qInfo().noquote() << "project" << op << user << folder << "started (operation" << o.id + ")";
    *out = o;
    return {};
}

Result Engine::loadProject(const QString &app, const QString &user, const QString &folder, Project *out)
{
    if (Result r = appFor(app, user, nullptr); !r.ok()) return r;
    if (!isSafePathPart(folder))
        return Result::fail(400, "bad_request", QStringLiteral("invalid project"));
    QJsonObject o;
    QString e;
    if (!readJsonObject(m_layout.projectDir(user, folder) + QStringLiteral("/project.json"), &o, &e))
        return Result::fail(404, "not_found", QStringLiteral("no project %1").arg(folder));
    if (!Project::fromJson(o, out, &e))
        return Result::fail(500, "internal", e);
    if (out->app != app) // another app's project in the same user folder
        return Result::fail(404, "not_found", QStringLiteral("no %1 project %2").arg(app, folder));
    return {};
}

Result Engine::getProject(const QString &app, const QString &user, const QString &folder, Project *out)
{
    return loadProject(app, user, folder, out);
}

Result Engine::updateProject(const QString &app, const QString &user, const QString &folder, const QJsonObject &patch, Project *out)
{
    Project p;
    if (Result r = loadProject(app, user, folder, &p); !r.ok()) return r;
    if (Result r = lock(p); !r.ok()) return r;
    if (patch.contains("name")) p.name = patch.value("name").toString().trimmed();
    if (patch.contains("archived")) p.archived = patch.value("archived").toBool();
    if (patch.contains("info")) {
        if (!patch.value("info").isObject() || QJsonDocument(patch.value("info").toObject()).toJson(QJsonDocument::Compact).size() > 64 * 1024)
            return Result::fail(400, "bad_request", QStringLiteral("info must be a JSON object of at most 64 KiB"));
        p.info = patch.value("info").toObject();
    }
    p.updated = isoNow();
    QString e;
    if (!m_recorder.writeProject(p, &e))
        return Result::fail(500, "internal", e);
    *out = p;
    return {};
}

bool Engine::reloadApps(QString *error)
{
    QHash<QString, Registration> before = m_apps;
    if (!loadApps(error)) {
        m_apps = before;
        return false;
    }
    return true;
}

bool Engine::readJob(const QString &dir, Job *out, QString *error) const
{
    QJsonObject o;
    return readJsonObject(jf(dir, jobfile::kJob), &o, error) && Job::fromJson(o, out, error);
}

Result Engine::findJob(const QString &app, const QString &user, const QString &folder, const QString &job, Job *out)
{
    Project p;
    if (Result r = loadProject(app, user, folder, &p); !r.ok()) return r;
    if (!isSafePathPart(job))
        return Result::fail(400, "bad_request", QStringLiteral("invalid job"));
    Job j;
    j.app = app; j.user = user; j.project = folder; j.name = job;
    if (Active *a = active(j)) { *out = a->job; return {}; }
    QString e;
    if (!readJob(m_layout.jobDir(user, folder, job), out, &e))
        return Result::fail(404, "not_found", QStringLiteral("no job %1 in %2").arg(job, folder));
    return {};
}

Result Engine::getJob(const QString &app, const QString &user, const QString &folder, const QString &job, Job *out)
{
    return findJob(app, user, folder, job, out);
}

Result Engine::listJobs(const QString &app, const QString &user, const QString &folder, QList<Job> *out)
{
    Project p;
    if (Result r = loadProject(app, user, folder, &p); !r.ok()) return r;
    const QString dir = m_layout.projectDir(user, folder);
    QStringList names = QDir(dir).entryList({QStringLiteral("J*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return jobNumber(a) < jobNumber(b); });
    for (const QString &n : names) {
        Job j;
        if (findJob(app, user, folder, n, &j).ok())
            out->append(j);
    }
    return {};
}

bool Engine::commit(Job &job, std::optional<JobState> to, const QString &cause, const QString &by, Result *r)
{
    QString e;
    if (!m_recorder.commit(job, to, cause, by, &e)) {
        qCritical().noquote() << "cannot record" << key(job) << ":" << e;
        if (r) *r = Result::fail(to && !canMove(job.state, *to) ? 409 : 500,
                                 to && !canMove(job.state, *to) ? "invalid_transition" : "internal", e);
        return false;
    }
    const QString k = key(job);
    // `job` may be the job of an Active entry this commit removes: keep the entry alive until we return.
    const std::shared_ptr<Active> keep = m_active.value(k);
    if (isActive(job.state)) {
        auto it = m_active.find(k);
        if (it == m_active.end())
            it = m_active.insert(k, std::make_shared<Active>());
        (*it)->job = job;
    } else {
        m_active.remove(k);
    }
    if (to)
        qInfo().noquote() << k << "->" << toString(job.state) << "(" + cause + ")";
    emit jobChanged(job);
    return true;
}

QStringList Engine::childrenOf(const Job &job)
{
    QList<Job> jobs;
    listJobs(job.app, job.user, job.project, &jobs);
    QStringList out;
    for (const Job &j : jobs)
        if (j.parents.contains(job.name))
            out << j.name;
    return out;
}

bool Engine::parentsWouldCycle(const Job &job, const QStringList &parents)
{
    // A cycle exists if `job` is an ancestor of one of the new parents.
    QStringList todo = parents;
    QSet<QString> seen;
    while (!todo.isEmpty()) {
        const QString n = todo.takeFirst();
        if (n == job.name) return true;
        if (seen.contains(n)) continue;
        seen.insert(n);
        Job p;
        if (findJob(job.app, job.user, job.project, n, &p).ok())
            todo << p.parents;
    }
    return false;
}

Result Engine::createJob(const QString &app, const QString &user, const QString &folder, const QJsonObject &req,
                         const SubmittedBy &by, Job *out)
{
    const Registration *reg = nullptr;
    if (Result r = appFor(app, user, &reg); !r.ok()) return r;
    QString e;
    if (!m_launcher.canActFor(user, &e))
        return Result::fail(403, "forbidden", e);
    Project project;
    if (Result r = loadProject(app, user, folder, &project); !r.ok()) return r;
    if (Result r = lock(project); !r.ok()) return r;
    const QString taskName = req.value("task").toString();
    const auto spec = reg->tasks.constFind(taskName);
    if (spec == reg->tasks.constEnd())
        return Result::fail(404, "not_found", QStringLiteral("app %1 has no task %2").arg(app, taskName));

    QJsonObject params;
    QJsonArray errs;
    // A draft may be incomplete (required parameters are checked at submit).
    for (const auto &pe : spec->validate(req.value("params").toObject(), &params, req.value("submit").toBool())) errs.append(pe.toJson());
    QStringList parents = spec->jobPickerValues(params);
    for (const auto &p : req.value("parents").toArray())
        if (!parents.contains(p.toString())) parents << p.toString();
    for (const QString &p : std::as_const(parents)) {
        Job pj;
        if (!findJob(app, user, folder, p, &pj).ok()) {
            errs.append(QJsonObject{{"param", "parents"}, {"message", QStringLiteral("no job %1 in this project").arg(p)}});
            continue;
        }
        for (const auto &ps : spec->params)
            if (ps.type == QLatin1String("job_picker") && params.value(ps.id).toString() == p
                && !ps.jobTypes.isEmpty() && !ps.jobTypes.contains(pj.task))
                errs.append(QJsonObject{{"param", ps.id}, {"message", QStringLiteral("%1 is a %2 job, not %3").arg(p, pj.task, ps.jobTypes.join(", "))}});
    }
    Execution ex;
    if (!spec->resolveExecution(req.value("execution").toObject(), &ex, &e))
        errs.append(QJsonObject{{"param", "execution"}, {"message", e}});
    if (!errs.isEmpty())
        return Result::fail(400, "invalid_params", QStringLiteral("invalid parameters"), {{"errors", errs}});

    Job job;
    job.app = app;
    job.user = user;
    job.project = folder;
    job.name = QStringLiteral("J%1").arg(project.nextJob);
    job.task = taskName;
    job.title = req.value("title").toString(spec->title);
    job.parents = parents;
    job.execution = ex;
    job.submittedBy = by;
    job.nucleoVersion = QStringLiteral(NUCLEO_VERSION);
    project.nextJob++;
    project.updated = isoNow();
    if (!m_recorder.writeProject(project, &e))
        return Result::fail(500, "internal", e);
    const QString dir = dirOf(job);
    if (!m_launcher.run(user, {QStringLiteral("mkdir"), QStringLiteral("--path"), dir}, &e)
        || !writeJsonAtomic(jf(dir, jobfile::kParams), params, &e))
        return Result::fail(500, "internal", e);
    if (!m_recorder.create(job, by.user, &e))
        return Result::fail(500, "internal", e);
    emit jobChanged(job);
    qInfo().noquote() << key(job) << "created, task" << taskName << "by" << by.user << "(" + by.client + ")";
    if (req.value("submit").toBool())
        submitInternal(job, by.user);
    *out = job;
    return {};
}

Result Engine::updateJob(const QString &app, const QString &user, const QString &folder, const QString &name,
                         const QJsonObject &patch, Job *out)
{
    const Registration *reg = nullptr;
    if (Result r = appFor(app, user, &reg); !r.ok()) return r;
    Job job;
    if (Result r = findJob(app, user, folder, name, &job); !r.ok()) return r;
    Project project;
    loadProject(app, user, folder, &project);
    if (Result r = lock(project); !r.ok()) return r;
    const bool editsDraft = patch.contains("params") || patch.contains("title") || patch.contains("execution") || patch.contains("parents");
    if (editsDraft && job.state != JobState::Draft)
        return Result::fail(409, "invalid_transition", QStringLiteral("%1 is %2; only draft jobs can be edited").arg(name, toString(job.state)));
    QString e;
    if (editsDraft) {
        const TaskSpec &spec = reg->tasks.value(job.task);
        QJsonObject current;
        readJsonObject(jf(dirOf(job), jobfile::kParams), &current, nullptr);
        QJsonObject requested = patch.contains("params") ? patch.value("params").toObject() : current;
        QJsonObject params;
        QJsonArray errs;
        for (const auto &pe : spec.validate(requested, &params, false)) errs.append(pe.toJson()); // draft: may be incomplete
        QStringList parents = spec.jobPickerValues(params);
        for (const auto &p : patch.value("parents").toArray())
            if (!parents.contains(p.toString())) parents << p.toString();
        for (const QString &p : std::as_const(parents)) {
            Job pj;
            if (!findJob(app, user, folder, p, &pj).ok())
                errs.append(QJsonObject{{"param", "parents"}, {"message", QStringLiteral("no job %1 in this project").arg(p)}});
        }
        if (parentsWouldCycle(job, parents))
            return Result::fail(409, "cycle", QStringLiteral("these parents would make a cycle through %1").arg(name));
        Execution ex = job.execution;
        if (patch.contains("execution") && !spec.resolveExecution(patch.value("execution").toObject(), &ex, &e))
            errs.append(QJsonObject{{"param", "execution"}, {"message", e}});
        if (!errs.isEmpty())
            return Result::fail(400, "invalid_params", QStringLiteral("invalid parameters"), {{"errors", errs}});
        if (!writeJsonAtomic(jf(dirOf(job), jobfile::kParams), params, &e))
            return Result::fail(500, "internal", e);
        job.parents = parents;
        job.execution = ex;
        if (patch.contains("title")) job.title = patch.value("title").toString();
    }
    if (patch.contains("notes"))
        job.notes = patch.value("notes").toString();
    Result r;
    if (!commit(job, std::nullopt, {}, user, &r)) return r;
    *out = job;
    return {};
}

void Engine::submitInternal(Job &job, const QString &by)
{
    commit(job, JobState::Waiting, QStringLiteral("submit"), by);
}

Result Engine::jobAction(const QString &app, const QString &user, const QString &folder, const QString &name,
                         const QString &action, const SubmittedBy &by, Job *out)
{
    Job job;
    if (Result r = findJob(app, user, folder, name, &job); !r.ok()) return r;
    Project project;
    loadProject(app, user, folder, &project);
    if (Result r = lock(project); !r.ok()) return r;
    QString e;
    if (!m_launcher.canActFor(user, &e))
        return Result::fail(403, "forbidden", e);
    auto bad = [&](const QString &why) {
        return Result::fail(409, "invalid_transition", QStringLiteral("cannot %1 %2: %3").arg(action, name, why));
    };
    Result r;
    Active *a = active(job);

    if (action == QLatin1String("submit")) {
        if (job.state != JobState::Draft) return bad(QStringLiteral("it is %1").arg(toString(job.state)));
        // The parameters must be complete now (a draft may have been saved without them).
        if (const auto it = m_apps.constFind(job.app); it != m_apps.constEnd()) {
            QJsonObject params;
            readJsonObject(jf(dirOf(job), jobfile::kParams), &params, nullptr);
            QJsonArray errs;
            for (const auto &pe : it->tasks.value(job.task).validate(params, nullptr, true)) errs.append(pe.toJson());
            if (!errs.isEmpty())
                return Result::fail(400, "invalid_params", QStringLiteral("%1 cannot be submitted: parameters are missing or invalid").arg(name), {{"errors", errs}});
        }
        if (!commit(job, JobState::Waiting, QStringLiteral("submit"), by.user, &r)) return r;
    } else if (action == QLatin1String("hold")) {
        const bool localQueued = job.state == JobState::Queued && job.execution.mode == QLatin1String("local")
                                 && !(a && (a->preparing || a->process));
        if (job.state != JobState::Waiting && !localQueued)
            return bad(QStringLiteral("only waiting jobs and local queued jobs not yet started can be held"));
        if (!commit(job, JobState::Draft, QStringLiteral("hold"), by.user, &r)) return r;
    } else if (action == QLatin1String("cancel")) {
        if (job.state == JobState::Draft || job.state == JobState::Waiting
            || (job.state == JobState::Queued && job.execution.slurmJobId.isEmpty() && !(a && a->process && !a->preparing))) {
            if (a && a->preparing && a->process) { a->process->disconnect(this); a->process->kill(); }
            if (!commit(job, JobState::Cancelled, QStringLiteral("cancel"), by.user, &r)) return r;
        } else if (job.state == JobState::Queued || job.state == JobState::Running || job.state == JobState::Paused) {
            if (!a) return Result::fail(500, "internal", QStringLiteral("%1 is not tracked").arg(name));
            a->cancelRequested = true;
            const QString dir = dirOf(job);
            if (job.execution.mode == QLatin1String("slurm")) {
                if (!m_launcher.run(user, {QStringLiteral("scancel"), QStringLiteral("--job-dir"), dir}, &e))
                    return Result::fail(500, "internal", e);
                qInfo().noquote() << key(job) << "scancel" << job.execution.slurmJobId;
            } else {
                if (!m_launcher.run(user, {QStringLiteral("signal"), QStringLiteral("--job-dir"), dir, QStringLiteral("--sig"), QStringLiteral("TERM")}, &e))
                    return Result::fail(500, "internal", e);
                if (job.state == JobState::Paused)
                    m_launcher.run(user, {QStringLiteral("signal"), QStringLiteral("--job-dir"), dir, QStringLiteral("--sig"), QStringLiteral("CONT")}, &e);
                const QString k = key(job);
                QTimer::singleShot(10000, this, [this, k, user, dir] {
                    if (m_active.contains(k)) {
                        QString e2;
                        m_launcher.run(user, {QStringLiteral("signal"), QStringLiteral("--job-dir"), dir, QStringLiteral("--sig"), QStringLiteral("KILL")}, &e2);
                    }
                });
                qInfo().noquote() << key(job) << "SIGTERM to process group" << job.local.pid;
            }
        } else {
            return bad(QStringLiteral("it is %1").arg(toString(job.state)));
        }
    } else if (action == QLatin1String("pause") || action == QLatin1String("resume")) {
        const bool pause = action == QLatin1String("pause");
        if (job.execution.mode != QLatin1String("local")) return bad(QStringLiteral("only local jobs can be paused"));
        if (job.state != (pause ? JobState::Running : JobState::Paused)) return bad(QStringLiteral("it is %1").arg(toString(job.state)));
        if (!m_launcher.run(user, {QStringLiteral("signal"), QStringLiteral("--job-dir"), dirOf(job), QStringLiteral("--sig"),
                                   pause ? QStringLiteral("STOP") : QStringLiteral("CONT")}, &e))
            return Result::fail(500, "internal", e);
        if (!commit(job, pause ? JobState::Paused : JobState::Running, action, by.user, &r)) return r;
    } else if (action == QLatin1String("rerun")) {
        if (!isTerminal(job.state)) return bad(QStringLiteral("it is %1").arg(toString(job.state)));
        if (!job.rerunnable)
            return Result::fail(409, "not_rerunnable", QStringLiteral("%1 was adopted from another program and cannot be run again").arg(name));
        const QString dir = dirOf(job);
        const QString dest = dir + QStringLiteral("/attempts/") + QString::number(job.attempt);
        QDir().mkpath(dest);
        QStringList keep{jobfile::kJob, jobfile::kParams, jobfile::kEvents, jobfile::kAttempts};
        if (job.app == QLatin1String("ai")) keep << QStringLiteral("skill"); // the skill the job was made with (docs/ai-link.md §3)
        for (const QString &f : QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot))
            if (!keep.contains(f) && !QFile::rename(dir + QLatin1Char('/') + f, dest + QLatin1Char('/') + f))
                return Result::fail(500, "internal", QStringLiteral("cannot move %1 to %2").arg(f, dest));
        job.attempt++;
        job.runId.clear();
        job.exitCode.reset();
        job.error.clear();
        job.local = {};
        job.execution.slurmJobId.clear();
        job.execution.slurmState.clear();
        job.stale = false;
        job.toolsVersion.clear();
        if (!commit(job, JobState::Draft, QStringLiteral("rerun"), by.user, &r)) return r;
        for (const QString &c : childrenOf(job)) {
            Job child;
            if (findJob(app, user, folder, c, &child).ok() && child.state == JobState::Succeeded && !child.stale) {
                child.stale = true;
                commit(child, std::nullopt, {}, QStringLiteral("service"));
            }
        }
    } else if (action == QLatin1String("copy")) {
        QJsonObject params;
        readJsonObject(jf(dirOf(job), jobfile::kParams), &params, nullptr);
        QJsonObject ex = job.execution.toJson();
        for (const char *k : {"slurm_job_id", "slurm_state"}) ex.remove(QLatin1String(k));
        for (auto it = ex.begin(); it != ex.end();)
            it = it.value().isNull() ? ex.erase(it) : it + 1;
        Job copy;
        const Result cr = createJob(app, user, folder,
                                    {{"task", job.task}, {"title", job.title + QStringLiteral(" (copy)")}, {"params", params},
                                     {"parents", QJsonArray::fromStringList(job.parents)}, {"execution", ex}},
                                    by, &copy);
        if (!cr.ok()) return cr;
        *out = copy;
        return {};
    } else {
        return Result::fail(400, "bad_request", QStringLiteral("unknown action %1").arg(action));
    }
    if (Active *now = active(job)) *out = now->job; else *out = job;
    return {};
}

Result Engine::deleteJob(const QString &app, const QString &user, const QString &folder, const QString &name, Children children)
{
    Job job;
    if (Result r = findJob(app, user, folder, name, &job); !r.ok()) return r;
    Project project;
    loadProject(app, user, folder, &project);
    if (Result r = lock(project); !r.ok()) return r;
    // The jobs to delete: this one, and with withChildren every job below it, deepest first.
    QList<Job> order{job};
    QStringList seen{name};
    const bool withChildren = children == Children::Delete;
    for (int i = 0; withChildren && i < order.size(); ++i)
        for (const QString &c : childrenOf(order[i])) {
            if (seen.contains(c)) continue;
            Job cj;
            if (!findJob(app, user, folder, c, &cj).ok()) continue;
            seen << c;
            order << cj;
        }
    for (const Job &j : std::as_const(order))
        if (j.state != JobState::Draft && !isTerminal(j.state))
            return Result::fail(409, "invalid_transition", QStringLiteral("%1 is %2; cancel it first").arg(j.name, toString(j.state)));
    for (const Job &j : std::as_const(order))
        if (m_tableWorkers.contains(key(j)))
            return Result::fail(409, "invalid_transition", QStringLiteral("%1 is still writing its app-table rows; try again in a moment").arg(j.name));
    if (children == Children::Refuse) {
        const QStringList children = childrenOf(job);
        if (!children.isEmpty())
            return Result::fail(409, "has_children", QStringLiteral("%1 is a parent of %2 (?children=delete removes them too; ?children=keep deletes only this job)")
                                                         .arg(name, children.join(", ")),
                                {{"children", QJsonArray::fromStringList(children)}});
    }
    for (auto it = order.crbegin(); it != order.crend(); ++it) {
        if (!QDir(dirOf(*it)).removeRecursively())
            return Result::fail(500, "internal", QStringLiteral("cannot remove %1").arg(dirOf(*it)));
        m_recorder.removeJob(*it);
        qInfo().noquote() << key(*it) << "deleted by" << user << (it->name == name ? QString() : QStringLiteral("(below %1)").arg(name));
    }
    return {};
}

void Engine::quick(const QString &app, const QString &user, const QString &name, const QJsonObject &args, QuickDone doneIn,
                   const QString &folder, const QString &jobName, const QString &actor)
{
    // The "events" an answer names (docs/ui-screens.md §4.4) go to the app's event stream, so other open pages refresh.
    auto timing = std::make_shared<QuickTiming>();
    timing->total.start();
    QuickDone done = [this, app, user, name, doneIn, timing](const Result &r, const QJsonObject &a) {
        const qint64 total = timing->total.elapsed();
        if (total > 1000)
            qInfo().noquote() << QStringLiteral("slow quick %1 %2 for %3: %4 ms (inputs %5 ms, tools %6 ms)")
                                     .arg(app, name, user).arg(total)
                                     .arg(timing->inputsMs < 0 ? QStringLiteral("none") : QString::number(timing->inputsMs))
                                     .arg(timing->toolsMs < 0 ? QStringLiteral("-") : QString::number(timing->toolsMs));
        if (r.ok())
            for (const auto &ev : a.value("events").toArray())
                if (ev.isString() && !ev.toString().isEmpty() && ev.toString().size() <= 128)
                    m_appEvents.publish(app, QStringLiteral("event"), QString(), {{"name", ev.toString()}});
        doneIn(r, a);
    };
    const Registration *reg = nullptr;
    if (Result r = appFor(app, user, &reg); !r.ok()) { done(r, {}); return; }
    if (!reg->quickRequests.contains(name)) {
        done(Result::fail(404, "not_found", QStringLiteral("app %1 has no quick request %2").arg(app, name)), {});
        return;
    }
    QString e;
    if (!m_launcher.canActFor(user, &e)) { done(Result::fail(403, "forbidden", e), {}); return; }
    // The arguments go on stdin: a command-line argument is limited to 128 KiB on Linux.
    QStringList launchArgs{QStringLiteral("quick"), QStringLiteral("--app"), app, QStringLiteral("--name"), name};
    if (!folder.isEmpty()) {
        Project project;
        if (Result r = loadProject(app, user, folder, &project); !r.ok()) { done(r, {}); return; }
        QString dir = m_layout.projectDir(user, folder);
        if (!jobName.isEmpty()) {
            Job j;
            if (Result r = findJob(app, user, folder, jobName, &j); !r.ok()) { done(r, {}); return; }
            dir = dirOf(j);
        }
        launchArgs << QStringLiteral("--dir") << dir;
    } else if (!jobName.isEmpty()) {
        done(Result::fail(400, "bad_request", QStringLiteral("job needs project")), {});
        return;
    }
    // Table rows reach the tools program only from the service: whatever a client sent as "table_inputs" goes.
    QJsonObject clean = args;
    clean.remove(QStringLiteral("table_inputs"));
    if (reg->quickTableInputs.contains(name)) {
        // Service routes first (HTTP, in parallel), then the tables (a worker thread), then the request.
        QJsonArray tableReads, serviceReads;
        for (const auto &v : reg->quickTableInputs.value(name))
            (v.toObject().contains("service") ? serviceReads : tableReads).append(v);
        TableInputsRequest r;
        r.app = app;
        r.tables = reg->appTables;
        r.inputs = tableReads;
        r.user = user;
        r.args = clean;
        r.admin = isAdmin(user);
        r.config = m_config;
        fetchServiceRows(app, user, name, serviceReads, clean, [=](const QString &serviceError, const QJsonObject &serviceRows) {
            if (!serviceError.isEmpty()) {
                done(Result::fail(502, "table_inputs_failed", QStringLiteral("%1 quick %2: %3").arg(app, name, serviceError)), {});
                return;
            }
            auto rows = std::make_shared<QJsonObject>(serviceRows);
            if (tableReads.isEmpty()) {
                QJsonObject withRows = clean;
                withRows.insert(QStringLiteral("table_inputs"), *rows);
                timing->inputsMs = timing->total.elapsed();
                runQuick(reg, user, name, launchArgs, withRows, done, actor, timing);
                return;
            }
            runTableWorker(QStringLiteral("quick#") + QUuid::createUuid().toString(QUuid::WithoutBraces), [r, rows] { return readQuickInputs(r, rows.get()); },
                           [=](const TablesOutcome &o) {
                if (!o.error.isEmpty()) {
                    done(Result::fail(502, "table_inputs_failed", QStringLiteral("%1 quick %2: %3").arg(app, name, o.error)), {});
                    return;
                }
                QJsonObject withRows = clean;
                withRows.insert(QStringLiteral("table_inputs"), *rows);
                timing->inputsMs = timing->total.elapsed();
                runQuick(reg, user, name, launchArgs, withRows, done, actor, timing);
            });
        });
        return;
    }
    runQuick(reg, user, name, launchArgs, clean, done, actor, timing);
}

namespace {
// "${user}" and "${arg:<name>}" in a service read's args.
QJsonValue fillPlaceholders(const QJsonValue &v, const QString &user, const QJsonObject &args)
{
    if (v.isString()) {
        const QString s = v.toString();
        if (s == QLatin1String("${user}")) return user;
        if (s.startsWith(QLatin1String("${arg:")) && s.endsWith(QLatin1Char('}'))) return args.value(s.mid(6, s.size() - 7));
        return v;
    }
    if (v.isArray()) {
        QJsonArray a;
        for (const auto &x : v.toArray()) a.append(fillPlaceholders(x, user, args));
        return a;
    }
    if (v.isObject()) {
        QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) it.value() = fillPlaceholders(it.value(), user, args);
        return o;
    }
    return v;
}
}

void Engine::fetchServiceRows(const QString &app, const QString &user, const QString &quickName, const QJsonArray &reads, const QJsonObject &args,
                              std::function<void(const QString &, const QJsonObject &)> done)
{
    if (reads.isEmpty()) { done(QString(), {}); return; }
    struct State { int left; QString error; QJsonObject rows; };
    auto st = std::make_shared<State>(State{int(reads.size()), {}, {}});
    auto finishOne = [st, done]() { if (--st->left == 0) done(st->error, st->error.isEmpty() ? st->rows : QJsonObject()); };
    for (const auto &v : reads) {
        const QJsonObject in = v.toObject();
        const QString as = in.value("as").toString();
        const auto it = m_config.serviceSources.constFind(in.value("service").toString());
        if (it == m_config.serviceSources.cend() || !it->apps.contains(app)) {
            if (st->error.isEmpty())
                st->error = it == m_config.serviceSources.cend()
                    ? QStringLiteral("service source %1 is not configured on this Nucleo ([service_source.%1])").arg(in.value("service").toString())
                    : QStringLiteral("app %1 may not use service source %2").arg(app, it->name);
            finishOne();
            continue;
        }
        QFile tf(it->tokenFile);
        if (tf.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther)) {
            if (st->error.isEmpty()) st->error = QStringLiteral("service source %1: its token file may be read by others than its owner (0600 is required)").arg(it->name);
            finishOne();
            continue;
        }
        if (!tf.open(QIODevice::ReadOnly)) {
            if (st->error.isEmpty()) st->error = QStringLiteral("service source %1: cannot read its token file").arg(it->name);
            finishOne();
            continue;
        }
        QNetworkRequest req{QUrl(it->url)};
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setRawHeader("Authorization", "Bearer " + tf.readAll().trimmed());
        req.setTransferTimeout(15000);
        const QJsonObject body{{"user", user}, {"app", app}, {"quick", quickName},
                               {"args", fillPlaceholders(in.value("args").toObject(), user, args).toObject()}};
        QNetworkReply *reply = m_net.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        const QString source = it->name;
        connect(reply, &QNetworkReply::finished, this, [reply, st, as, source, finishOne] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray data = reply->readAll();
            const QJsonObject o = QJsonDocument::fromJson(data).object();
            if (status != 200 || !o.value("rows").isArray()) {
                if (st->error.isEmpty())
                    st->error = QStringLiteral("service source %1 answered %2%3: %4").arg(source).arg(status)
                                    .arg(reply->error() != QNetworkReply::NoError ? QStringLiteral(" (") + reply->errorString() + QLatin1Char(')') : QString(),
                                         QString::fromUtf8(data.left(300)));
            } else {
                st->rows.insert(as, o.value("rows").toArray());
            }
            finishOne();
        });
    }
}

void Engine::runQuick(const Registration *reg, const QString &user, const QString &name, const QStringList &launchArgs,
                      const QJsonObject &args, QuickDone done, const QString &actor, std::shared_ptr<QuickTiming> timing)
{
    const QString app = reg->app;
    const qint64 toolsStart = timing->total.elapsed();
    const QByteArray argsJson = QJsonDocument(args).toJson(QJsonDocument::Compact);
    auto *p = new QProcess(this);
    m_launcher.setup(*p, user, launchArgs, QDir::tempPath());
    auto timer = new QTimer(p);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, p, [p] { p->kill(); });
    connect(p, &QProcess::finished, this, [=](int code, QProcess::ExitStatus status) {
        timing->toolsMs = timing->total.elapsed() - toolsStart;
        const QByteArray out = p->readAllStandardOutput();
        const QByteArray err = p->readAllStandardError();
        p->deleteLater();
        const QJsonDocument d = QJsonDocument::fromJson(out.trimmed().split('\n').last());
        if (status != QProcess::NormalExit || !d.isObject()) {
            qWarning().noquote() << "quick" << app << name << "for" << user << "failed:" << (status != QProcess::NormalExit ? QStringLiteral("killed or timed out") : QStringLiteral("no JSON")) << err;
            done(Result::fail(502, "tools_failed", QStringLiteral("%1 quick %2 failed").arg(reg->app, name), {{"stderr", QString::fromUtf8(err)}}), {});
            return;
        }
        if (code != 0) {
            done(Result::fail(502, "tools_failed", d.object().value("error").toString(QStringLiteral("quick request failed")),
                              {{"exit_code", code}}), {});
            return;
        }
        QJsonObject result = d.object();
        const QJsonArray writes = result.take(QStringLiteral("_table_writes")).toArray();
        const QJsonArray trainingIn = result.take(QStringLiteral("_training_writes")).toArray();
        // The request's table writes, all or none, before the answer (a score per key press).
        const QList<AppTable> tables = reg->appTables;
        const Config config = m_config;
        auto applyTables = [=](std::function<void(const Result &, QJsonObject)> next) {
            if (writes.isEmpty()) { next({}, result); return; }
            runTableWorker(QStringLiteral("quick#") + QUuid::createUuid().toString(QUuid::WithoutBraces),
                           [app, user, tables, config, writes] { return applyQuickWrites(app, user, tables, config, writes); },
                           [=](const TablesOutcome &o) {
                if (!o.error.isEmpty()) {
                    next(Result::fail(502, "tables_not_recorded", QStringLiteral("%1 quick %2: nothing written: %3").arg(app, name, o.error)), {});
                    return;
                }
                QJsonObject answer = result;
                answer.insert(QStringLiteral("table_writes"), QJsonObject{{"rows", double(o.offset)}});
                next({}, answer);
            });
        };
        if (trainingIn.isEmpty()) {
            applyTables([done](const Result &r, const QJsonObject &a) { done(r, a); });
            return;
        }
        // Training writes (docs/training-store.md §7): checked and their images stored first, then the table
        // writes, then the records. ${actor} in a key is the person: X-Nucleo-Actor, else the user.
        const QString person = actor.isEmpty() ? user : actor;
        auto items = std::make_shared<QJsonArray>();
        for (const auto &v : trainingIn) {
            QJsonObject w = v.toObject();
            if (w.value("key").isString()) w.insert("key", w.value("key").toString().replace(QStringLiteral("${actor}"), person));
            items->append(w);
        }
        if (!m_training) {
            QJsonArray res;
            for (const auto &v : std::as_const(*items))
                res.append(QJsonObject{{"result", "skipped"}, {"reason", "training_off"}, {"key", v.toObject().value("key")}});
            applyTables([done, res](const Result &r, QJsonObject a) {
                if (!r.ok()) { done(r, {}); return; }
                a.insert(QStringLiteral("training_writes"), res);
                done({}, a);
            });
            return;
        }
        const TrainingActor ta{person, QStringLiteral("quick:") + name, app, {}, {}};
        const QStringList allowed = reg->trainingCases;
        // Each write: {"write"} ready, or {"failed": reason} (an update that failed does not block the request).
        auto prepared = std::make_shared<QList<QJsonObject>>();
        auto step = std::make_shared<std::function<void(int)>>();
        *step = [=](int i) {
            if (i == items->size()) {
                applyTables([=](const Result &r, QJsonObject a) {
                    if (!r.ok()) { done(r, {}); return; }
                    QJsonArray res;
                    for (const QJsonObject &pw : std::as_const(*prepared)) {
                        if (pw.contains("failed")) {
                            res.append(QJsonObject{{"result", "failed"}, {"reason", pw.value("failed")}, {"key", pw.value("key")}});
                            continue;
                        }
                        QJsonObject out;
                        const Result wr = m_training ? m_training->write(pw.value("write").toObject(), ta, &out)
                                                     : Result::fail(503, "training_off", QStringLiteral("the training store is off"));
                        if (!wr.ok()) res.append(QJsonObject{{"result", "failed"}, {"reason", wr.message}, {"key", pw.value("key")}});
                        else {
                            QJsonObject e{{"result", out.value("result")}, {"id", out.value("id")}, {"key", out.value("key")}};
                            if (out.contains("reason")) e.insert("reason", out.value("reason")); // skipped: not_found
                            res.append(e);
                        }
                    }
                    a.insert(QStringLiteral("training_writes"), res);
                    QTimer::singleShot(0, this, [step] { *step = nullptr; }); // breaks the cycle once this call returns
                    done({}, a);
                });
                return;
            }
            const QJsonObject w = items->at(i).toObject();
            const bool updateOnly = w.value("op").toString() == QLatin1String("update");
            auto failed = [=](const QString &why) {
                if (!updateOnly) {
                    QTimer::singleShot(0, this, [step] { *step = nullptr; });
                    done(Result::fail(502, "training_not_recorded", QStringLiteral("%1 quick %2: nothing written: training write %3: %4").arg(app, name).arg(i).arg(why)), {});
                    return;
                }
                prepared->append(QJsonObject{{"failed", why}, {"key", w.value("key")}});
                (*step)(i + 1);
            };
            if (!allowed.contains(w.value("case").toString())) {
                failed(QStringLiteral("app %1 declares no training case %2 (registration training_cases)").arg(app, w.value("case").toString()));
                return;
            }
            // An update of a record that is not there needs no image.
            QString existing;
            if (updateOnly && m_training && !m_training->findKey(w.value("case").toString(), w.value("key").toString(), &existing).ok()) {
                QJsonObject bare = w;
                bare.remove(QStringLiteral("image"));
                bare.remove(QStringLiteral("images"));
                prepared->append(QJsonObject{{"write", bare}, {"key", w.value("key")}});
                (*step)(i + 1);
                return;
            }
            resolveTrainingImages(app, user, QString(), w, [=](const QString &error, const QJsonObject &resolved) {
                if (!error.isEmpty()) { failed(error); return; }
                if (!m_training) { failed(QStringLiteral("the training store is off")); return; }
                if (Result r = m_training->checkWrite(resolved, ta); !r.ok()) { failed(r.message); return; }
                prepared->append(QJsonObject{{"write", resolved}, {"key", w.value("key")}});
                (*step)(i + 1);
            });
        };
        (*step)(0);
    });
    connect(p, &QProcess::errorOccurred, this, [=](QProcess::ProcessError pe) {
        if (pe != QProcess::FailedToStart) return;
        p->deleteLater();
        done(Result::fail(502, "tools_failed", QStringLiteral("cannot start %1: %2").arg(reg->toolsProgram, p->errorString())), {});
    });
    p->start();
    p->write(argsJson);
    p->closeWriteChannel();
    timer->start(30000);
}

void Engine::readAppFile(const QString &app, const QString &user, const QString &root, const QString &path, FileDone done)
{
    const Registration *reg = nullptr;
    if (Result r = appFor(app, user, &reg); !r.ok()) { done(r, {}); return; }
    if (!reg->fileRoots.contains(root)) { done(Result::fail(404, "not_found", QStringLiteral("app %1 has no file root %2").arg(app, root)), {}); return; }
    if (path.isEmpty() || path.startsWith(QLatin1Char('/')) || path.split(QLatin1Char('/')).contains(QStringLiteral(".."))) {
        done(Result::fail(400, "bad_request", QStringLiteral("a relative path without ..")), {});
        return;
    }
    QString e;
    if (!m_launcher.canActFor(user, &e)) { done(Result::fail(403, "forbidden", e), {}); return; }
    auto *p = new QProcess(this);
    m_launcher.setup(*p, user, {QStringLiteral("read-file"), QStringLiteral("--app"), app, QStringLiteral("--root"), root,
                                QStringLiteral("--path"), path}, QStringLiteral("/"));
    auto data = std::make_shared<QByteArray>();
    constexpr qint64 kMax = 256LL * 1024 * 1024;
    connect(p, &QProcess::readyReadStandardOutput, p, [p, data] {
        data->append(p->readAllStandardOutput());
        if (data->size() > kMax) p->kill();
    });
    auto timer = new QTimer(p);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, p, [p] { p->kill(); });
    connect(p, &QProcess::finished, this, [p, data, done, path](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        data->append(p->readAllStandardOutput());
        const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed();
        if (status != QProcess::NormalExit || data->size() > kMax) { done(Result::fail(413, "too_large", QStringLiteral("%1: over 256 MiB or over 60 s").arg(path)), {}); return; }
        if (code == 126) { done(Result::fail(404, "not_found", err.section(QStringLiteral(": "), 1)), {}); return; }
        if (code != 0) { done(Result::fail(500, "internal", err), {}); return; }
        done({}, *data);
    });
    connect(p, &QProcess::errorOccurred, this, [p, done](QProcess::ProcessError pe) {
        if (pe != QProcess::FailedToStart) return;
        p->deleteLater();
        done(Result::fail(500, "internal", QStringLiteral("cannot start nucleo-launch: %1").arg(p->errorString())), {});
    });
    p->start();
    timer->start(60000);
}

QJsonObject Engine::status() const
{
    QJsonArray jobs;
    int cpus = 0;
    for (const auto &a : m_active) {
        jobs.append(QJsonObject{{"job", key(a->job)}, {"state", toString(a->job.state)}, {"mode", a->job.execution.mode},
                                {"slurm_job_id", a->job.execution.slurmJobId}, {"preparing", a->preparing}});
        if (a->job.execution.mode == QLatin1String("local") && (a->job.state == JobState::Running || a->job.state == JobState::Paused))
            cpus += a->job.execution.cpus;
    }
    QJsonArray apps;
    for (const auto &r : m_apps) apps.append(r.app);
    return {{"version", QStringLiteral(NUCLEO_VERSION)}, {"instance", m_instance}, {"user", serviceUser()},
            {"host", QSysInfo::machineHostName()}, {"apps", apps}, {"active_jobs", jobs}, {"local_cpus_used", cpus},
            {"local_cpus_max", m_config.maxCpus}, {"records_behind", QJsonArray::fromStringList(m_recorder.behind())}};
}

void Engine::resolveTrainingImages(const QString &app, const QString &user, const QString &jobDir, const QJsonObject &write,
                                   std::function<void(const QString &error, const QJsonObject &resolved)> done)
{
    QJsonArray in;
    if (write.contains("image")) {
        if (write.contains("images")) { done(QStringLiteral("give \"image\" or \"images\", not both"), {}); return; }
        in.append(write.value("image"));
    } else if (write.contains("images")) {
        in = write.value("images").toArray();
    } else {
        done({}, write);
        return;
    }
    auto out = std::make_shared<QJsonArray>();
    auto step = std::make_shared<std::function<void(int)>>();
    *step = [=](int i) {
        auto finish = [=](const QString &error) {
            QTimer::singleShot(0, this, [step] { *step = nullptr; });
            if (!error.isEmpty()) { done(error, {}); return; }
            QJsonObject w = write;
            w.remove(QStringLiteral("image"));
            w.insert(QStringLiteral("images"), *out);
            done({}, w);
        };
        if (i == in.size()) { finish({}); return; }
        QJsonObject e = in.at(i).toObject();
        auto stored = [=](const QByteArray &bytes, const QString &name) mutable {
            if (!m_training) { finish(QStringLiteral("the training store is off")); return; }
            QJsonObject info;
            if (Result r = m_training->putImage(bytes, user, &info); !r.ok()) { finish(QStringLiteral("image %1: %2").arg(i).arg(r.message)); return; }
            e.remove(QStringLiteral("root"));
            e.remove(QStringLiteral("path"));
            e.remove(QStringLiteral("file"));
            if (!e.contains("name")) e.insert("name", name);
            e.insert("sha256", info.value("sha256"));
            out->append(e);
            (*step)(i + 1);
        };
        if (e.contains("root")) {
            const QString root = e.value("root").toString(), path = e.value("path").toString();
            readAppFile(app, user, root, path, [=](const Result &r, const QByteArray &data) mutable {
                if (!r.ok()) { finish(QStringLiteral("image %1 (%2/%3): %4").arg(i).arg(root, path, r.message)); return; }
                stored(data, QFileInfo(path).fileName());
            });
            return;
        }
        if (e.contains("file")) {
            const QString rel = e.value("file").toString();
            if (jobDir.isEmpty()) { finish(QStringLiteral("image %1: \"file\" is for a job's training.jsonl").arg(i)); return; }
            if (rel.isEmpty() || rel.startsWith(QLatin1Char('/')) || rel.split(QLatin1Char('/')).contains(QStringLiteral(".."))) {
                finish(QStringLiteral("image %1: file is a path inside the job folder, without ..").arg(i));
                return;
            }
            QFile f;
            QString err;
            if (!openForRead(jobDir + QLatin1Char('/') + rel, &f, &err)) { finish(QStringLiteral("image %1: %2").arg(i).arg(err)); return; }
            if (f.size() > m_config.trainingMaxImageMb * 1024 * 1024) { finish(QStringLiteral("image %1: larger than %2 MB").arg(i).arg(m_config.trainingMaxImageMb)); return; }
            stored(f.readAll(), QFileInfo(rel).fileName());
            return;
        }
        if (e.contains("sha256")) {
            out->append(e);
            (*step)(i + 1);
            return;
        }
        finish(QStringLiteral("image %1: {root, path}, {file} or {sha256}").arg(i));
    };
    (*step)(0);
}

void Engine::applyJobTraining(const Job &job)
{
    const QString dir = dirOf(job);
    const QString path = jf(dir, jobfile::kTraining);
    if (!QFileInfo::exists(path)) return;
    const QString statePath = jf(dir, jobfile::kTrainingState);
    if (!m_training) {
        writeJsonAtomic(statePath, {{"store", "off"}}, nullptr);
        return;
    }
    QFile f;
    QString e;
    if (!openForRead(path, &f, &e)) {
        writeJsonAtomic(statePath, {{"store", "on"}, {"error", e}}, nullptr);
        return;
    }
    QList<QByteArray> lines;
    for (const QByteArray &l : f.readAll().split('\n'))
        if (!l.trimmed().isEmpty()) lines << l;
    const auto regIt = m_apps.constFind(job.app);
    const QStringList allowed = regIt == m_apps.constEnd() ? QStringList() : regIt->trainingCases;
    const TrainingActor ta{job.user, QStringLiteral("job:%1/%2/%3").arg(job.user, job.project, job.name), job.app, {}, {}};
    const QString k = key(job);
    auto results = std::make_shared<QJsonArray>();
    auto applied = std::make_shared<int>(0);
    auto step = std::make_shared<std::function<void(int)>>();
    *step = [=](int i) {
        if (i == lines.size()) {
            QTimer::singleShot(0, this, [step] { *step = nullptr; });
            writeJsonAtomic(statePath, {{"store", "on"}, {"lines", int(lines.size())}, {"applied", *applied}, {"results", *results}}, nullptr);
            qInfo().noquote() << k << "training records:" << *applied << "of" << lines.size() << "lines applied";
            return;
        }
        auto record = [=](const QJsonObject &r) {
            results->append(r);
            (*step)(i + 1);
        };
        const QJsonDocument d = QJsonDocument::fromJson(lines.at(i));
        if (!d.isObject()) { record({{"line", i + 1}, {"result", "failed"}, {"reason", "not a JSON object"}}); return; }
        QJsonObject w = d.object();
        if (w.value("key").isString()) w.insert("key", w.value("key").toString().replace(QStringLiteral("${actor}"), job.user));
        if (!allowed.contains(w.value("case").toString())) {
            record({{"line", i + 1}, {"result", "failed"}, {"key", w.value("key")},
                    {"reason", QStringLiteral("app %1 declares no training case %2 (registration training_cases)").arg(job.app, w.value("case").toString())}});
            return;
        }
        resolveTrainingImages(job.app, job.user, dir, w, [=](const QString &error, const QJsonObject &resolved) {
            if (!error.isEmpty()) { record({{"line", i + 1}, {"result", "failed"}, {"key", w.value("key")}, {"reason", error}}); return; }
            QJsonObject out;
            const Result r = m_training ? m_training->write(resolved, ta, &out) : Result::fail(503, "training_off", QStringLiteral("the training store is off"));
            if (!r.ok()) { record({{"line", i + 1}, {"result", "failed"}, {"key", w.value("key")}, {"reason", r.message}}); return; }
            if (out.value("result").toString() != QLatin1String("skipped")) ++*applied;
            QJsonObject e{{"line", i + 1}, {"result", out.value("result")}, {"id", out.value("id")}, {"key", out.value("key")}};
            if (out.contains("reason")) e.insert("reason", out.value("reason"));
            record(e);
        });
    };
    (*step)(0);
}

} // namespace nucleo
