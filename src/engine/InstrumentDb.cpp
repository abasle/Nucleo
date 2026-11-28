#include "InstrumentDb.h"
#include "Config.h"
#include "RecordDb.h"

#include "nucleo/core/Time.h"

#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>

namespace nucleo {

namespace {
QString compact(const QJsonValue &v)
{
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    return {};
}
QVariant text(const QJsonValue &v) { return v.isString() && !v.toString().isEmpty() ? QVariant(v.toString()) : QVariant(QMetaType::fromType<QString>()); }
}

InstrumentDb::~InstrumentDb()
{
    {
        QSqlDatabase d = QSqlDatabase::database(m_connection, false);
        if (d.isValid()) d.close();
    }
    QSqlDatabase::removeDatabase(m_connection);
}

QString InstrumentDb::databaseName(const Config &c) { return RecordDb::mariaDbName(c.dbPrefix, QStringLiteral("instruments")); }

std::unique_ptr<InstrumentDb> InstrumentDb::open(const Config &c, QString *error)
{
    const QString dbName = databaseName(c);
    const QString conn = QStringLiteral("mariadb:") + dbName + QLatin1Char(':') + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!RecordDb::openMariaConnection(c, conn, dbName, error))
        return nullptr;
    std::unique_ptr<InstrumentDb> db(new InstrumentDb(conn, dbName));
    if (!db->migrate(error))
        return nullptr;
    return db;
}

bool InstrumentDb::exec(const QString &sql, QString *error)
{
    QSqlQuery q(QSqlDatabase::database(m_connection, false));
    if (!q.exec(sql)) {
        if (error) *error = QStringLiteral("%1: %2 [%3]").arg(m_name, q.lastError().text(), sql.left(120));
        return false;
    }
    return true;
}

bool InstrumentDb::migrate(QString *error)
{
    const QString tail = QStringLiteral(" ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin");
    if (!exec(QStringLiteral("CREATE TABLE IF NOT EXISTS schema_version (version INTEGER NOT NULL, applied VARCHAR(64) NOT NULL)") + tail, error))
        return false;
    QSqlQuery q(QSqlDatabase::database(m_connection, false));
    if (!q.exec(QStringLiteral("SELECT MAX(version) FROM schema_version"))) {
        if (error) *error = m_name + QStringLiteral(": ") + q.lastError().text();
        return false;
    }
    const int current = q.next() ? q.value(0).toInt() : 0;
    if (current > kSchemaVersion) {
        if (error) *error = QStringLiteral("%1: schema version %2 is newer than this Nucleo (%3)").arg(m_name).arg(current).arg(kSchemaVersion);
        return false;
    }
    if (current == kSchemaVersion) return true;
    QStringList ddl;
    if (current < 1) ddl = QStringList{
        QStringLiteral("CREATE TABLE instruments (name VARCHAR(64) NOT NULL PRIMARY KEY, title VARCHAR(255), simulator VARCHAR(32), "
                       "registered VARCHAR(32) NOT NULL, updated VARCHAR(32) NOT NULL)") + tail,
        QStringLiteral("CREATE TABLE instrument_sessions (instrument VARCHAR(64) NOT NULL, session VARCHAR(64) NOT NULL, "
                       "first_time VARCHAR(32), last_time VARCHAR(32), started VARCHAR(32), ended VARCHAR(32), "
                       "unclean INTEGER NOT NULL, log_lines BIGINT NOT NULL, has_session_file INTEGER NOT NULL, "
                       "session_file_bytes BIGINT, start_data_json LONGTEXT, row_sha1 VARCHAR(40) NOT NULL, "
                       "PRIMARY KEY (instrument, session))") + tail,
        QStringLiteral("CREATE TABLE instrument_commands (instrument VARCHAR(64) NOT NULL, id VARCHAR(32) NOT NULL, "
                       "request_id VARCHAR(128), command VARCHAR(255) NOT NULL, args_json LONGTEXT, status VARCHAR(16) NOT NULL, "
                       "by_user VARCHAR(64) NOT NULL, on_behalf_of VARCHAR(128), session VARCHAR(64), created VARCHAR(32) NOT NULL, "
                       "delivered VARCHAR(32), acknowledged VARCHAR(32), finished VARCHAR(32), deadline VARCHAR(32), "
                       "attempt INTEGER NOT NULL, ok INTEGER, result_json LONGTEXT, error LONGTEXT, json_sha1 VARCHAR(40) NOT NULL, "
                       "PRIMARY KEY (instrument, id), KEY by_created (instrument, created), KEY by_user (by_user, created))") + tail,
    };
    if (current < 2) ddl << QStringLiteral("ALTER TABLE instrument_commands ADD COLUMN lease_id VARCHAR(32) AFTER on_behalf_of");
    for (const QString &s : ddl)
        if (!exec(s, error)) return false;
    QSqlQuery ins(QSqlDatabase::database(m_connection, false));
    ins.prepare(QStringLiteral("INSERT INTO schema_version (version, applied) VALUES (?, ?)"));
    ins.addBindValue(kSchemaVersion);
    ins.addBindValue(isoNow());
    if (!ins.exec()) {
        if (error) *error = m_name + QStringLiteral(": ") + ins.lastError().text();
        return false;
    }
    return true;
}

namespace {
bool upsertRow(const QString &connection, const QString &label, const QString &table, const QStringList &cols,
               const QStringList &keys, const QVariantList &values, QString *error)
{
    QStringList marks, updates;
    for (const QString &c : cols) {
        marks << QStringLiteral("?");
        if (!keys.contains(c)) updates << QStringLiteral("%1=VALUES(%1)").arg(c);
    }
    QSqlQuery q(QSqlDatabase::database(connection, false));
    q.prepare(QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON DUPLICATE KEY UPDATE %4")
                  .arg(table, cols.join(QLatin1Char(',')), marks.join(QLatin1Char(',')), updates.join(QLatin1Char(','))));
    for (const QVariant &v : values) q.addBindValue(v);
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2 (%3)").arg(label, q.lastError().text(), table);
        return false;
    }
    return true;
}
}

bool InstrumentDb::upsertInstrument(const QString &name, const QString &title, const QString &simulator, QString *error)
{
    QSqlQuery q(QSqlDatabase::database(m_connection, false));
    q.prepare(QStringLiteral("INSERT INTO instruments (name, title, simulator, registered, updated) VALUES (?, ?, ?, ?, ?) "
                             "ON DUPLICATE KEY UPDATE title=VALUES(title), simulator=VALUES(simulator), "
                             "updated=IF(title<=>VALUES(title) AND simulator<=>VALUES(simulator), updated, VALUES(updated))"));
    const QString now = isoNow();
    for (const QVariant &v : {QVariant(name), QVariant(title), text(simulator), QVariant(now), QVariant(now)}) q.addBindValue(v);
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2 (instruments)").arg(m_name, q.lastError().text());
        return false;
    }
    return true;
}

bool InstrumentDb::upsertCommand(const QString &instrument, const QJsonObject &c, const QString &sha, QString *error)
{
    const QJsonObject reply = c.value("reply").toObject();
    const QVariant ok = reply.contains("ok") ? QVariant(reply.value("ok").toBool() ? 1 : 0) : QVariant(QMetaType::fromType<int>());
    QString errorText = reply.value("error").isObject() ? compact(reply.value("error")) : reply.value("error").toString();
    return upsertRow(m_connection, m_name, QStringLiteral("instrument_commands"),
                     {"instrument", "id", "request_id", "command", "args_json", "status", "by_user", "on_behalf_of", "lease_id", "session",
                      "created", "delivered", "acknowledged", "finished", "deadline", "attempt", "ok", "result_json", "error", "json_sha1"},
                     {"instrument", "id"},
                     {instrument, c.value("id").toString(), text(c.value("request_id")), c.value("command").toString(),
                      compact(c.value("args")), c.value("status").toString(), c.value("by").toString(), text(c.value("on_behalf_of")),
                      text(c.value("lease_id")), text(c.value("session")), c.value("created").toString(), text(c.value("delivered")), text(c.value("acknowledged")),
                      text(c.value("finished")), text(c.value("deadline")), c.value("attempt").toInt(), ok,
                      reply.contains("result") ? QVariant(compact(reply.value("result"))) : QVariant(QMetaType::fromType<QString>()),
                      errorText.isEmpty() ? QVariant(QMetaType::fromType<QString>()) : QVariant(errorText), sha},
                     error);
}

bool InstrumentDb::upsertSession(const QString &instrument, const QJsonObject &s, const QString &sha, QString *error)
{
    return upsertRow(m_connection, m_name, QStringLiteral("instrument_sessions"),
                     {"instrument", "session", "first_time", "last_time", "started", "ended", "unclean", "log_lines",
                      "has_session_file", "session_file_bytes", "start_data_json", "row_sha1"},
                     {"instrument", "session"},
                     {instrument, s.value("session").toString(), text(s.value("first_time")), text(s.value("last_time")),
                      text(s.value("started")), text(s.value("ended")), s.value("unclean").toBool() ? 1 : 0,
                      s.value("events").toInteger(), s.value("has_session_file").toBool() ? 1 : 0,
                      s.contains("session_file_bytes") ? QVariant(s.value("session_file_bytes").toInteger()) : QVariant(QMetaType::fromType<qint64>()),
                      s.contains("start_data") ? QVariant(compact(s.value("start_data"))) : QVariant(QMetaType::fromType<QString>()), sha},
                     error);
}

namespace {
bool deleteRow(const QString &connection, const QString &label, const QString &table, const QString &keyCol,
               const QString &instrument, const QString &key, QString *error)
{
    QSqlQuery q(QSqlDatabase::database(connection, false));
    q.prepare(QStringLiteral("DELETE FROM %1 WHERE instrument=? AND %2=?").arg(table, keyCol));
    q.addBindValue(instrument);
    q.addBindValue(key);
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2").arg(label, q.lastError().text());
        return false;
    }
    return true;
}
}

bool InstrumentDb::deleteCommand(const QString &instrument, const QString &id, QString *error)
{
    return deleteRow(m_connection, m_name, QStringLiteral("instrument_commands"), QStringLiteral("id"), instrument, id, error);
}

bool InstrumentDb::deleteSession(const QString &instrument, const QString &session, QString *error)
{
    return deleteRow(m_connection, m_name, QStringLiteral("instrument_sessions"), QStringLiteral("session"), instrument, session, error);
}

bool InstrumentDb::shas(const QString &sql, const QString &instrument, QHash<QString, QString> *out, QString *error)
{
    QSqlQuery q(QSqlDatabase::database(m_connection, false));
    q.prepare(sql);
    q.addBindValue(instrument);
    if (!q.exec()) {
        if (error) *error = QStringLiteral("%1: %2").arg(m_name, q.lastError().text());
        return false;
    }
    while (q.next()) out->insert(q.value(0).toString(), q.value(1).toString());
    return true;
}

bool InstrumentDb::commandShas(const QString &instrument, QHash<QString, QString> *out, QString *error)
{
    return shas(QStringLiteral("SELECT id, json_sha1 FROM instrument_commands WHERE instrument=?"), instrument, out, error);
}

bool InstrumentDb::sessionShas(const QString &instrument, QHash<QString, QString> *out, QString *error)
{
    return shas(QStringLiteral("SELECT session, row_sha1 FROM instrument_sessions WHERE instrument=?"), instrument, out, error);
}

}
