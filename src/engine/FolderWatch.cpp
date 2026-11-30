#include "FolderWatch.h"
#include "Engine.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <memory>

namespace nucleo {

namespace {
// Scans running now, per file server, across every watcher of this service.
QHash<QString, int> &busyServers()
{
    static QHash<QString, int> busy;
    return busy;
}
qint64 nowS() { return QDateTime::currentSecsSinceEpoch(); }
// Mount table fields escape space, tab, newline and backslash as \ooo.
QString unescape(const QByteArray &b)
{
    QByteArray out;
    for (qsizetype i = 0; i < b.size(); ++i) {
        if (b[i] == '\\' && i + 3 < b.size()) {
            bool ok = false;
            const int c = b.mid(i + 1, 3).toInt(&ok, 8);
            if (ok) { out += char(c); i += 3; continue; }
        }
        out += b[i];
    }
    return QString::fromUtf8(out);
}
}

QString FolderWatch::fileServerOf(const QString &pathIn)
{
    const QString canonical = QFileInfo(pathIn).canonicalFilePath();
    const QString path = canonical.isEmpty() ? QDir::cleanPath(pathIn) : canonical;
    QFile f(QStringLiteral("/proc/self/mountinfo"));
    if (!f.open(QIODevice::ReadOnly)) return QStringLiteral("unknown");
    QString best, bestType, bestSource;
    for (const QByteArray &line : f.readAll().split('\n')) {
        const QList<QByteArray> fields = line.split(' ');
        const qsizetype dash = fields.indexOf("-");
        if (fields.size() < 10 || dash < 6 || dash + 2 >= fields.size()) continue;
        const QString mountPoint = unescape(fields.at(4));
        const bool under = mountPoint == QLatin1String("/") || path == mountPoint || path.startsWith(mountPoint + QLatin1Char('/'));
        if (!under || mountPoint.size() < best.size()) continue;
        best = mountPoint;
        bestType = QString::fromUtf8(fields.at(dash + 1));
        bestSource = unescape(fields.at(dash + 2));
    }
    if (best.isEmpty()) return QStringLiteral("unknown");
    if (bestType.startsWith(QLatin1String("nfs")) && bestSource.contains(QLatin1Char(':')))
        return bestSource.left(bestSource.indexOf(QLatin1Char(':')));
    if ((bestType == QLatin1String("cifs") || bestType.startsWith(QLatin1String("smb"))) && bestSource.startsWith(QLatin1String("//")))
        return bestSource.mid(2).section(QLatin1Char('/'), 0, 0);
    return bestType + QLatin1Char(':') + bestSource;
}

FolderWatch::FolderWatch(Engine *engine, FolderWatchConfig config, QObject *parent)
    : QObject(parent), m_engine(engine), m_config(std::move(config))
{
    connect(&m_pollTimer, &QTimer::timeout, this, &FolderWatch::poll);
    connect(&m_stepTimer, &QTimer::timeout, this, &FolderWatch::step);
}

FolderWatch::~FolderWatch() { stop(); }

QString FolderWatch::statePath() const
{
    return StorageLayout(m_engine->config().storageRoot).dataDir() + QStringLiteral("/watch/") + m_config.app + QStringLiteral(".json");
}

void FolderWatch::load()
{
    QJsonObject s;
    if (!readJsonObject(statePath(), &s, nullptr)) return;
    m_projectFolder = s.value("project").toString();
    m_lastNightly = QDate::fromString(s.value("last_nightly").toString(), Qt::ISODate);
    for (const auto &v : s.value("pending").toArray()) {
        const QJsonObject p = v.toObject();
        m_pending.append({p.value("id").toInteger(), p.value("path").toString(), p.value("reason").toString()});
    }
    const QJsonObject active = s.value("active").toObject();
    for (auto it = active.begin(); it != active.end(); ++it) {
        const qint64 id = it.key().toLongLong();
        m_activeJob.insert(id, it.value().toObject().value("job").toString());
        m_activeServer.insert(id, it.value().toObject().value("server").toString());
        busyServers()[m_activeServer.value(id)]++;
    }
    const QJsonObject failed = s.value("failed").toObject();
    for (auto it = failed.begin(); it != failed.end(); ++it) m_failedAt.insert(it.key().toLongLong(), it.value().toInteger());
}

void FolderWatch::save() const
{
    QJsonArray pending;
    for (const Pending &p : m_pending) pending.append(QJsonObject{{"id", p.id}, {"path", p.path}, {"reason", p.reason}});
    QJsonObject active, failed;
    for (auto it = m_activeJob.cbegin(); it != m_activeJob.cend(); ++it)
        active.insert(QString::number(it.key()), QJsonObject{{"job", it.value()}, {"server", m_activeServer.value(it.key())}});
    for (auto it = m_failedAt.cbegin(); it != m_failedAt.cend(); ++it) failed.insert(QString::number(it.key()), it.value());
    QDir().mkpath(QFileInfo(statePath()).absolutePath());
    writeJsonAtomic(statePath(), {{"app", m_config.app}, {"user", m_config.user}, {"project", m_projectFolder},
                                  {"last_nightly", m_lastNightly.toString(Qt::ISODate)}, {"pending", pending}, {"active", active},
                                  {"failed", failed}, {"time", isoNow()}}, nullptr);
}

void FolderWatch::start()
{
    load();
    qInfo().noquote() << "folder_watch" << m_config.app << "as" << m_config.user << "every" << m_config.intervalS << "s; nightly"
                      << (m_config.nightly.isEmpty() ? QStringLiteral("off") : m_config.nightly);
    m_pollTimer.start(m_config.intervalS * 1000);
    m_stepTimer.start(5000);
    QTimer::singleShot(0, this, &FolderWatch::poll);
}

void FolderWatch::stop()
{
    m_pollTimer.stop();
    m_stepTimer.stop();
    if (m_worker) {
        m_worker->disconnect(this);
        m_worker->wait();
        delete m_worker;
        m_worker = nullptr;
    }
    // This watcher's scans no longer hold their servers here; a restart loads them again.
    for (const QString &s : std::as_const(m_activeServer))
        if (--busyServers()[s] <= 0) busyServers().remove(s);
    m_activeServer.clear();
    m_activeJob.clear();
}

void FolderWatch::rescanAll()
{
    m_rescanAll = true;
    poll();
}

void FolderWatch::poll()
{
    if (m_worker) return; // the last read is still going
    const Registration reg = m_engine->apps().value(m_config.app);
    const FolderWatchSpec spec = reg.folderWatch;
    const AppTable *t = reg.appTable(spec.table);
    if (!spec.enabled() || !t) {
        m_lastError = QStringLiteral("app %1 has no folder_watch in its registration").arg(m_config.app);
        return;
    }
    const QString problem = tableTargetProblem(m_engine->config(), m_config.app, t->target);
    if (!problem.isEmpty()) {
        if (m_lastError != problem) qWarning().noquote() << "folder_watch" << m_config.app << ":" << problem;
        m_lastError = problem;
        return;
    }
    const TableTarget target = m_engine->config().tableTargets.value(t->target);
    const QList<AppTable> tables = reg.appTables;
    const AppTable table = *t;
    auto rows = std::make_shared<QList<TableSession::WatchRow>>();
    auto error = std::make_shared<QString>();
    m_worker = QThread::create([target, tables, table, spec, rows, error] {
        TableSession s(target, tables);
        if (s.open(error.get())) s.selectWatched(table, spec.pathColumn, spec.where, spec.due, rows.get(), error.get());
    });
    connect(m_worker, &QThread::finished, this, [this, rows, error] {
        m_worker->deleteLater();
        m_worker = nullptr;
        onRows(*rows, *error);
    });
    m_worker->start();
}

void FolderWatch::onRows(const QList<TableSession::WatchRow> &rows, const QString &error)
{
    m_lastPoll = isoNow();
    if (!error.isEmpty()) {
        if (m_lastError != error) qWarning().noquote() << "folder_watch" << m_config.app << ": cannot read the folders:" << error;
        m_lastError = error;
        return;
    }
    m_lastError.clear();
    QHash<qint64, QString> present;
    for (const auto &r : rows) present.insert(r.id, r.path);
    // A folder no longer listed (disabled, removed) is not scanned.
    for (qsizetype i = m_pending.size() - 1; i >= 0; --i)
        if (!present.contains(m_pending.at(i).id)) m_pending.removeAt(i);
    auto pendingHas = [this](qint64 id) {
        for (const Pending &p : std::as_const(m_pending))
            if (p.id == id) return true;
        return false;
    };
    const bool all = m_rescanAll;
    m_rescanAll = false;
    for (const auto &r : rows) {
        if (m_activeJob.contains(r.id) || pendingHas(r.id)) continue;
        if (all) { m_pending.append({r.id, r.path, QStringLiteral("rescan_all")}); continue; }
        if (!r.due) continue;
        if (m_failedAt.contains(r.id) && nowS() - m_failedAt.value(r.id) < m_config.retryAfterS) continue;
        m_pending.append({r.id, r.path, QStringLiteral("due")});
    }
    save();
    step();
}

bool FolderWatch::ensureProject(QString *error)
{
    Project p;
    if (!m_projectFolder.isEmpty() && m_engine->getProject(m_config.app, m_config.user, m_projectFolder, &p).ok()) return true;
    QList<Project> list;
    m_engine->listProjects(m_config.app, m_config.user, &list);
    for (const Project &x : std::as_const(list))
        if (x.name == m_config.project) { m_projectFolder = x.folder; return true; }
    const Result r = m_engine->createProject(m_config.app, m_config.user, m_config.project, &p);
    if (!r.ok()) { if (error) *error = r.message; return false; }
    m_projectFolder = p.folder;
    qInfo().noquote() << "folder_watch" << m_config.app << "project" << p.folder << "for" << m_config.user;
    return true;
}

void FolderWatch::step()
{
    bool changed = false;
    // Scans that ended free their server; a failed one waits retry_after_s before its folder is due again.
    for (auto it = m_activeJob.begin(); it != m_activeJob.end();) {
        Job j;
        const Result r = m_engine->getJob(m_config.app, m_config.user, m_projectFolder, it.value(), &j);
        if (r.ok() && !isTerminal(j.state)) { ++it; continue; }
        if (!r.ok() || j.state != JobState::Succeeded) m_failedAt.insert(it.key(), nowS());
        else m_failedAt.remove(it.key());
        const QString server = m_activeServer.take(it.key());
        if (--busyServers()[server] <= 0) busyServers().remove(server);
        qInfo().noquote() << "folder_watch" << m_config.app << "folder" << it.key() << it.value()
                          << (r.ok() ? toString(j.state) : QStringLiteral("gone"));
        it = m_activeJob.erase(it);
        changed = true;
    }
    // Nightly rescan, once a day from its time on.
    if (!m_config.nightly.isEmpty()) {
        const QDateTime now = QDateTime::currentDateTime();
        if (m_lastNightly != now.date() && now.time() >= QTime::fromString(m_config.nightly, QStringLiteral("HH:mm"))) {
            m_lastNightly = now.date();
            qInfo().noquote() << "folder_watch" << m_config.app << "nightly rescan";
            save();
            rescanAll();
            return;
        }
    }
    if (!m_pending.isEmpty()) {
        QString e;
        if (!ensureProject(&e)) {
            if (m_lastError != e) qWarning().noquote() << "folder_watch" << m_config.app << ": no project:" << e;
            m_lastError = e;
            if (changed) save();
            return;
        }
        const Registration reg = m_engine->apps().value(m_config.app);
        for (qsizetype i = 0; i < m_pending.size();) {
            if (m_config.maxRunning > 0 && m_activeJob.size() >= m_config.maxRunning) break;
            const Pending p = m_pending.at(i);
            const QString server = fileServerOf(p.path);
            if (busyServers().value(server) > 0) { ++i; continue; }
            Job j;
            const Result r = m_engine->createJob(m_config.app, m_config.user, m_projectFolder,
                                                 {{"task", reg.folderWatch.task}, {"title", QFileInfo(p.path).fileName()},
                                                  {"params", QJsonObject{{reg.folderWatch.param, p.id}}}, {"submit", true}},
                                                 SubmittedBy{m_config.user, QStringLiteral("service"), QStringLiteral("folder_watch")}, &j);
            m_pending.removeAt(i);
            changed = true;
            if (!r.ok()) {
                qWarning().noquote() << "folder_watch" << m_config.app << "folder" << p.id << p.path << "not submitted:" << r.message;
                m_lastError = r.message;
                m_failedAt.insert(p.id, nowS());
                continue;
            }
            m_activeJob.insert(p.id, j.name);
            m_activeServer.insert(p.id, server);
            busyServers()[server]++;
            qInfo().noquote() << "folder_watch" << m_config.app << "folder" << p.id << p.path << "(" + p.reason + ")" << "->" << j.name
                              << "on" << server;
        }
    }
    if (changed) save();
}

QJsonObject FolderWatch::status() const
{
    QJsonObject active;
    for (auto it = m_activeJob.cbegin(); it != m_activeJob.cend(); ++it)
        active.insert(QString::number(it.key()), QJsonObject{{"job", it.value()}, {"server", m_activeServer.value(it.key())}});
    return {{"app", m_config.app}, {"user", m_config.user}, {"project", m_projectFolder}, {"interval_s", m_config.intervalS},
            {"nightly", m_config.nightly.isEmpty() ? QStringLiteral("off") : m_config.nightly}, {"max_running", m_config.maxRunning}, {"pending", int(m_pending.size())},
            {"active", active}, {"failed_waiting", int(m_failedAt.size())}, {"last_poll", m_lastPoll},
            {"last_error", m_lastError.isEmpty() ? QJsonValue() : QJsonValue(m_lastError)}};
}

}
