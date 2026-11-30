#include "RecordDb.h"
#include "Config.h"

#include "nucleo/core/Time.h"

#include <QJsonDocument>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

namespace nucleo {

namespace {
QString compact(const QJsonValue &v)
{
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    return {};
}
QVariant nullable(const QString &s) { return s.isEmpty() ? QVariant(QMetaType::fromType<QString>()) : QVariant(s); }
}

RecordDb::RecordDb(Dialect d, QString connection, QString label)
    : m_dialect(d), m_connection(std::move(connection)), m_label(std::move(label)) {}

RecordDb::~RecordDb()
{
    {
        QSqlDatabase d = QSqlDatabase::database(m_connection, false);
        if (d.isValid()) d.close();
    }
    QSqlDatabase::removeDatabase(m_connection);
}

QSqlDatabase RecordDb::db() const { return QSqlDatabase::database(m_connection, false); }

QString RecordDb::mariaDbName(const QString &prefix, const QString &app)
{
    QString n = prefix + app;
    n.replace(QLatin1Char('-'), QLatin1Char('_'));
    return n;
}

std::unique_ptr<RecordDb> RecordDb::openSqlite(const QString &file, QString *error)
{
    const QString conn = QStringLiteral("sqlite:") + file + QLatin1Char(':') + QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
        d.setDatabaseName(file);
        d.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=5000"));
        if (!d.open()) {
            if (error) *error = QStringLiteral("SQLite %1: %2").arg(file, d.lastError().text());
            d = QSqlDatabase();
            QSqlDatabase::removeDatabase(conn);
            return nullptr;
        }
    }
    std::unique_ptr<RecordDb> r(new RecordDb(Dialect::Sqlite, conn, file));
    // Rollback journal, not WAL: WAL needs shared memory, which network file systems do not give.
    if (!r->exec(QStringLiteral("PRAGMA journal_mode=DELETE"), error) || !r->migrate(error))
        return nullptr;
    return r;
}

bool RecordDb::openMariaConnection(const Config &c, const QString &conn, const QString &dbName, QString *error)
{
    {
        QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QMYSQL"), conn);
        bool ok = d.isValid();
        if (!ok) {
            if (error) *error = QStringLiteral("MariaDB: Qt SQL driver QMYSQL is not available");
        } else {
            d.setHostName(c.mariaHost);
            d.setPort(c.mariaPort);
            d.setUserName(c.mariaUser);
            d.setPassword(c.mariaPassword());
            if (!c.mariaSocket.isEmpty())
                d.setConnectOptions(QStringLiteral("UNIX_SOCKET=") + c.mariaSocket);
            ok = d.open();
            if (!ok && error) *error = QStringLiteral("MariaDB %1@%2: %3").arg(c.mariaUser, c.mariaHost, d.lastError().text());
        }
        if (ok) {
            QSqlQuery q(d);
            ok = q.exec(QStringLiteral("CREATE DATABASE IF NOT EXISTS `%1` CHARACTER SET utf8mb4 COLLATE utf8mb4_bin").arg(dbName))
                 && q.exec(QStringLiteral("USE `%1`").arg(dbName));
            if (!ok && error) *error = QStringLiteral("MariaDB %1: %2").arg(dbName, q.lastError().text());
        }
        if (ok) return true;
        d.close();
    }
    QSqlDatabase::removeDatabase(conn);
    return false;
}

std::unique_ptr<RecordDb> RecordDb::openMariaDb(const Config &c, const QString &app, QString *error)
{
    const QString dbName = mariaDbName(c.dbPrefix, app);
    const QString conn = QStringLiteral("mariadb:") + dbName + QLatin1Char(':') + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!openMariaConnection(c, conn, dbName, error))
        return nullptr;
    std::unique_ptr<RecordDb> r(new RecordDb(Dialect::MariaDb, conn, dbName));
    if (!r->migrate(error))
        return nullptr;
    return r;
}

bool RecordDb::exec(const QString &sql, QString *error)
{
    QSqlQuery q(db());
    if (!q.exec(sql)) {
        if (error) *error = QStringLiteral("%1: %2 [%3]").arg(m_label, q.lastError().text(), sql.left(120));
        return false;
    }
    return true;
}

bool RecordDb::migrate(QString *error)
{
    const bool maria = m_dialect == Dialect::MariaDb;
    const QString key = maria ? QStringLiteral("VARCHAR(160)") : QStringLiteral("TEXT");
    const QString user = maria ? QStringLiteral("VARCHAR(64)") : QStringLiteral("TEXT");
    const QString jobk = maria ? QStringLiteral("VARCHAR(32)") : QStringLiteral("TEXT");
    const QString str = maria ? QStringLiteral("VARCHAR(255)") : QStringLiteral("TEXT");
    const QString text = maria ? QStringLiteral("LONGTEXT") : QStringLiteral("TEXT");
    const QString tail = maria ? QStringLiteral(" ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin") : QString();

    if (!exec(QStringLiteral("CREATE TABLE IF NOT EXISTS schema_version (version INTEGER NOT NULL, applied %1 NOT NULL)%2").arg(str, tail), error))
        return false;
    QSqlQuery q(db());
    if (!q.exec(QStringLiteral("SELECT MAX(version) FROM schema_version"))) {
        if (error) *error = m_label + QStringLiteral(": ") + q.lastError().text();
        return false;
    }
    const int current = q.next() ? q.value(0).toInt() : 0;
    if (current > kSchemaVersion) {
        if (error) *error = QStringLiteral("%1: schema version %2 is newer than this Nucleo (%3)").arg(m_label).arg(current).arg(kSchemaVersion);
        return false;
    }
    if (current == kSchemaVersion)
        return true;

    // Migration 1.
    const QStringList ddl{
        QStringLiteral("CREATE TABLE users (username %1 NOT NULL PRIMARY KEY, created %2 NOT NULL)%3").arg(user, str, tail),
        QStringLiteral("CREATE TABLE projects (username %1 NOT NULL, folder %2 NOT NULL, name %3, number INTEGER NOT NULL, "
                       "created %3, updated %3, archived INTEGER NOT NULL DEFAULT 0, next_job INTEGER NOT NULL, json_sha1 %3, "
                       "PRIMARY KEY (username, folder))%4").arg(user, key, str, tail),
        QStringLiteral("CREATE TABLE jobs (username %1 NOT NULL, folder %2 NOT NULL, name %3 NOT NULL, task %4 NOT NULL, title %4, "
                       "state %4 NOT NULL, attempt INTEGER NOT NULL, run_id %4, stale INTEGER NOT NULL DEFAULT 0, notes %5, "
                       "parents_json %5, params_json %5, execution_mode %4, slurm_job_id %4, slurm_state %4, slurm_partition %4, "
                       "cpus INTEGER, mem_mb INTEGER, gpus INTEGER, exit_code INTEGER, error %5, submitted_user %4, client %4, "
                       "created %4, updated %4, queued_at %4, started %4, ended %4, nucleo_version %4, tools_version %4, json_sha1 %4, "
                       "PRIMARY KEY (username, folder, name))%6").arg(user, key, jobk, str, text, tail),
        QStringLiteral("CREATE TABLE job_events (username %1 NOT NULL, folder %2 NOT NULL, job %3 NOT NULL, seq INTEGER NOT NULL, "
                       "time %4, from_state %4, to_state %4, cause %4, by_who %4, PRIMARY KEY (username, folder, job, seq))%5")
            .arg(user, key, jobk, str, tail),
        QStringLiteral("CREATE TABLE job_outputs (username %1 NOT NULL, folder %2 NOT NULL, job %3 NOT NULL, path %4 NOT NULL, kind %4, "
                       "PRIMARY KEY (username, folder, job, path))%5").arg(user, key, jobk, str, tail),
        QStringLiteral("CREATE TABLE job_resources (username %1 NOT NULL, folder %2 NOT NULL, job %3 NOT NULL, mode %4, slurm_job_id %4, "
                       "wait_s INTEGER, wall_s INTEGER, cpus_req INTEGER, mem_mb_req INTEGER, gpus_req INTEGER, cpu_s INTEGER, "
                       "mem_mb_max INTEGER, disk_mb INTEGER, data_json %5, PRIMARY KEY (username, folder, job))%6")
            .arg(user, key, jobk, str, text, tail),
    };
    for (const QString &s : ddl)
        if (!exec(s, error))
            return false;
    QSqlQuery ins(db());
    ins.prepare(QStringLiteral("INSERT INTO schema_version (version, applied) VALUES (?, ?)"));
    ins.addBindValue(1);
    ins.addBindValue(isoNow());
    if (!ins.exec()) {
        if (error) *error = m_label + QStringLiteral(": ") + ins.lastError().text();
        return false;
    }
    return true;
}

bool RecordDb::upsert(const QString &table, const QStringList &keys, const QVariantMap &values, QString *error)
{
    const QStringList cols = values.keys();
    QStringList marks, updates;
    for (const QString &c : cols) {
        marks << QStringLiteral("?");
        if (!keys.contains(c))
            updates << (m_dialect == Dialect::Sqlite ? QStringLiteral("%1=excluded.%1").arg(c) : QStringLiteral("%1=VALUES(%1)").arg(c));
    }
    QString sql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)").arg(table, cols.join(QLatin1Char(',')), marks.join(QLatin1Char(',')));
    if (m_dialect == Dialect::Sqlite)
        sql += updates.isEmpty() ? QStringLiteral(" ON CONFLICT(%1) DO NOTHING").arg(keys.join(QLatin1Char(',')))
                                 : QStringLiteral(" ON CONFLICT(%1) DO UPDATE SET %2").arg(keys.join(QLatin1Char(',')), updates.join(QLatin1Char(',')));
    else
        sql += updates.isEmpty() ? QStringLiteral(" ON DUPLICATE KEY UPDATE %1=%1").arg(keys.first())
                                 : QStringLiteral(" ON DUPLICATE KEY UPDATE %1").arg(updates.join(QLatin1Char(',')));
    QSqlQuery q(db());
    if (!q.prepare(sql)) {
        if (error) *error = QStringLiteral("%1: %2").arg(m_label, q.lastError().text());
        return false;
    }
    for (const QString &c : cols)
        q.addBindValue(values.value(c));
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2 (%3)").arg(m_label, q.lastError().text(), table);
        return false;
    }
    return true;
}

bool RecordDb::upsertProject(const Project &p, const QString &sha, QString *error)
{
    if (!upsert(QStringLiteral("users"), {"username"}, {{"username", p.user}, {"created", p.created}}, error))
        return false;
    return upsert(QStringLiteral("projects"), {"username", "folder"},
                  {{"username", p.user}, {"folder", p.folder}, {"name", p.name}, {"number", p.number},
                   {"created", p.created}, {"updated", p.updated}, {"archived", p.archived ? 1 : 0},
                   {"next_job", p.nextJob}, {"json_sha1", sha}}, error);
}

bool RecordDb::upsertJob(const Job &j, const QJsonObject &paramsIn, const QString &sha, QString *error)
{
    // AI jobs: the inputs hold what a person typed to the AI, which stays in the job folder only
    // (docs/ai-link.md Q13); the records keep who, skill, when, model, tokens and guard results.
    const QJsonObject params = j.app == QLatin1String("ai") ? QJsonObject() : paramsIn;
    return upsert(QStringLiteral("jobs"), {"username", "folder", "name"}, {
        {"username", j.user}, {"folder", j.project}, {"name", j.name}, {"task", j.task}, {"title", j.title},
        {"state", toString(j.state)}, {"attempt", j.attempt}, {"run_id", nullable(j.runId)}, {"stale", j.stale ? 1 : 0},
        {"notes", j.notes}, {"parents_json", compact(QJsonArray::fromStringList(j.parents))}, {"params_json", compact(params)},
        {"execution_mode", j.execution.mode}, {"slurm_job_id", nullable(j.execution.slurmJobId)},
        {"slurm_state", nullable(j.execution.slurmState)}, {"slurm_partition", nullable(j.execution.partition)},
        {"cpus", j.execution.cpus}, {"mem_mb", j.execution.memMb}, {"gpus", j.execution.gpus},
        {"exit_code", j.exitCode ? QVariant(*j.exitCode) : QVariant(QMetaType::fromType<int>())},
        {"error", nullable(j.error)}, {"submitted_user", j.submittedBy.user}, {"client", j.submittedBy.client},
        {"created", j.created}, {"updated", j.updated}, {"queued_at", nullable(j.queuedAt)},
        {"started", nullable(j.started)}, {"ended", nullable(j.ended)}, {"nucleo_version", j.nucleoVersion},
        {"tools_version", nullable(j.toolsVersion)}, {"json_sha1", sha}}, error);
}

bool RecordDb::upsertEvent(const Job &j, int seq, const QJsonObject &e, QString *error)
{
    return upsert(QStringLiteral("job_events"), {"username", "folder", "job", "seq"},
                  {{"username", j.user}, {"folder", j.project}, {"job", j.name}, {"seq", seq},
                   {"time", e.value("time").toString()}, {"from_state", e.value("from").toString()},
                   {"to_state", e.value("to").toString()}, {"cause", e.value("cause").toString()},
                   {"by_who", e.value("by").toString()}}, error);
}

namespace {
bool deleteWhere(const QSqlDatabase &db, const QString &label, const QString &table, const QString &keyCol,
                 const Job &j, QString *error)
{
    QSqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM %1 WHERE username=? AND folder=? AND %2=?").arg(table, keyCol));
    q.addBindValue(j.user);
    q.addBindValue(j.project);
    q.addBindValue(j.name);
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2").arg(label, q.lastError().text());
        return false;
    }
    return true;
}
}

bool RecordDb::replaceEvents(const Job &j, const QList<QJsonObject> &events, QString *error)
{
    if (!deleteWhere(db(), m_label, QStringLiteral("job_events"), QStringLiteral("job"), j, error))
        return false;
    for (int i = 0; i < events.size(); ++i)
        if (!upsertEvent(j, i + 1, events.at(i), error))
            return false;
    return true;
}

bool RecordDb::replaceOutputs(const Job &j, const QJsonArray &files, QString *error)
{
    if (!deleteWhere(db(), m_label, QStringLiteral("job_outputs"), QStringLiteral("job"), j, error))
        return false;
    for (const auto &v : files) {
        const QJsonObject f = v.toObject();
        if (!upsert(QStringLiteral("job_outputs"), {"username", "folder", "job", "path"},
                    {{"username", j.user}, {"folder", j.project}, {"job", j.name},
                     {"path", f.value("path").toString()}, {"kind", f.value("kind").toString()}}, error))
            return false;
    }
    return true;
}

bool RecordDb::upsertResources(const Job &j, const QJsonObject &r, QString *error)
{
    auto num = [&](const char *k) { return r.value(k).isDouble() ? QVariant(qint64(r.value(k).toDouble())) : QVariant(QMetaType::fromType<qint64>()); };
    return upsert(QStringLiteral("job_resources"), {"username", "folder", "job"},
                  {{"username", j.user}, {"folder", j.project}, {"job", j.name}, {"mode", r.value("mode").toString()},
                   {"slurm_job_id", nullable(r.value("slurm_job_id").toString())}, {"wait_s", num("wait_s")},
                   {"wall_s", num("wall_s")}, {"cpus_req", num("cpus_req")}, {"mem_mb_req", num("mem_mb_req")},
                   {"gpus_req", num("gpus_req")}, {"cpu_s", num("cpu_s")}, {"mem_mb_max", num("mem_mb_max")},
                   {"disk_mb", num("disk_mb")}, {"data_json", compact(r)}}, error);
}

bool RecordDb::deleteJob(const Job &j, QString *error)
{
    for (const char *t : {"job_events", "job_outputs", "job_resources"})
        if (!deleteWhere(db(), m_label, QLatin1String(t), QStringLiteral("job"), j, error))
            return false;
    return deleteWhere(db(), m_label, QStringLiteral("jobs"), QStringLiteral("name"), j, error);
}

bool RecordDb::deleteProject(const QString &user, const QString &folder, QString *error)
{
    for (const char *t : {"job_events", "job_outputs", "job_resources", "jobs", "projects"}) {
        QSqlQuery q(db());
        q.prepare(QStringLiteral("DELETE FROM %1 WHERE username = ? AND folder = ?").arg(QLatin1String(t)));
        q.addBindValue(user);
        q.addBindValue(folder);
        if (!q.exec()) {
            if (error) *error = QStringLiteral("%1: %2").arg(m_label, q.lastError().text());
            return false;
        }
    }
    return true;
}

bool RecordDb::deleteJobRow(const QString &user, const QString &folder, const QString &job, QString *error)
{
    Job j;
    j.user = user;
    j.project = folder;
    j.name = job;
    return deleteJob(j, error);
}

bool RecordDb::jobShas(const QString &user, const QString &folder, QHash<QString, QString> *out, QString *error)
{
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT name, json_sha1 FROM jobs WHERE username=? AND folder=?"));
    q.addBindValue(user);
    q.addBindValue(folder);
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2").arg(m_label, q.lastError().text());
        return false;
    }
    while (q.next())
        out->insert(q.value(0).toString(), q.value(1).toString());
    return true;
}

bool RecordDb::projectShas(const QString &user, QHash<QString, QString> *out, QString *error)
{
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT folder, json_sha1 FROM projects WHERE username=?"));
    q.addBindValue(user);
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2").arg(m_label, q.lastError().text());
        return false;
    }
    while (q.next())
        out->insert(q.value(0).toString(), q.value(1).toString());
    return true;
}

}
