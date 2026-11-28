#include "InstrumentLog.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

namespace nucleo {

namespace {
constexpr int kSchema = 1;
QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
QString err(const QSqlQuery &q) { return q.lastError().text(); }
}

InstrumentLog::InstrumentLog(QString dir)
    : m_dir(std::move(dir)), m_connection(QStringLiteral("instrumentlog:") + QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

InstrumentLog::~InstrumentLog()
{
    {
        QSqlDatabase d = QSqlDatabase::database(m_connection, false);
        if (d.isValid()) d.close();
    }
    QSqlDatabase::removeDatabase(m_connection);
}

QString InstrumentLog::sessionOf(const QJsonObject &data)
{
    // A session id names a folder: letters, digits, '-', '_' only.
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    const QString s = data.value("session").toString();
    return safe.match(s).hasMatch() ? s : QStringLiteral("no-session");
}

bool InstrumentLog::open(QString *error)
{
    if (!QDir().mkpath(m_dir + QStringLiteral("/sessions"))) {
        if (error) *error = QStringLiteral("cannot create %1/sessions").arg(m_dir);
        return false;
    }
    const QString file = m_dir + QStringLiteral("/log.sqlite");
    const bool fresh = !QFile::exists(file);
    {
        QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connection);
        d.setDatabaseName(file);
        if (!d.open()) {
            if (error) *error = QStringLiteral("%1: %2").arg(file, d.lastError().text());
            return false;
        }
    }
    QSqlQuery q(QSqlDatabase::database(m_connection));
    const QStringList ddl{
        QStringLiteral("PRAGMA journal_mode=DELETE"), // no -wal/-shm files in a tree exported to the nodes
        QStringLiteral("CREATE TABLE IF NOT EXISTS schema_version (version INTEGER NOT NULL)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS events (seq INTEGER PRIMARY KEY, id TEXT NOT NULL UNIQUE, session TEXT NOT NULL, "
                       "time TEXT, received TEXT NOT NULL, kind TEXT NOT NULL, data TEXT NOT NULL)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS events_session ON events (session, seq)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS events_kind ON events (kind, seq)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS sessions (session TEXT PRIMARY KEY, first_time TEXT, last_time TEXT, started TEXT, "
                       "ended TEXT, unclean INTEGER NOT NULL DEFAULT 0, events INTEGER NOT NULL DEFAULT 0, end_bytes INTEGER, "
                       "start_data TEXT)"),
    };
    for (const QString &s : ddl)
        if (!q.exec(s)) {
            if (error) *error = QStringLiteral("%1: %2").arg(file, err(q));
            return false;
        }
    if (q.exec(QStringLiteral("SELECT MAX(version) FROM schema_version")) && q.next() && !q.value(0).isNull()) {
        if (q.value(0).toInt() != kSchema) {
            if (error) *error = QStringLiteral("%1: schema %2 is not %3").arg(file).arg(q.value(0).toInt()).arg(kSchema);
            return false;
        }
    } else {
        q.exec(QStringLiteral("INSERT INTO schema_version (version) VALUES (%1)").arg(kSchema));
    }
    if (fresh && !rebuild(error))
        return false;
    if (q.exec(QStringLiteral("SELECT COUNT(*), COALESCE(MAX(seq), 0) FROM events")) && q.next()) {
        m_events = q.value(0).toLongLong();
        m_lastSeq = q.value(1).toLongLong();
    }
    if (q.exec(QStringLiteral("SELECT COUNT(*) FROM sessions")) && q.next())
        m_sessions = q.value(0).toLongLong();
    return true;
}

bool InstrumentLog::rebuild(QString *error)
{
    // The index was missing: rebuild it from the session folders (the truth).
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    const QStringList sessions = QDir(m_dir + QStringLiteral("/sessions")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    int lines = 0;
    db.transaction();
    for (const QString &s : sessions) {
        QFile f(sessionDir(s) + QStringLiteral("/events.jsonl"));
        if (!f.open(QIODevice::ReadOnly)) continue;
        while (!f.atEnd()) {
            const QJsonDocument d = QJsonDocument::fromJson(f.readLine().trimmed());
            if (!d.isObject()) continue;
            bool dup = false;
            if (!insert(d.object(), error, &dup)) { db.rollback(); return false; }
            lines++;
        }
    }
    db.commit();
    if (lines > 0)
        qInfo().noquote() << "instrument log" << m_dir << "index rebuilt from" << sessions.size() << "sessions," << lines << "lines";
    return true;
}

// Indexes one stored line ({seq, id, session, time, received, kind, data}) and updates its session.
bool InstrumentLog::insert(const QJsonObject &line, QString *error, bool *duplicate)
{
    QSqlQuery q(QSqlDatabase::database(m_connection));
    q.prepare(QStringLiteral("INSERT OR IGNORE INTO events (seq, id, session, time, received, kind, data) VALUES (?, ?, ?, ?, ?, ?, ?)"));
    const QString session = line.value("session").toString();
    const QString kind = line.value("kind").toString();
    const QString time = line.value("time").toString();
    const QJsonObject data = line.value("data").toObject();
    for (const QVariant &v : {QVariant(line.value("seq").toInteger()), QVariant(line.value("id").toString()), QVariant(session),
                              QVariant(time), QVariant(line.value("received").toString()), QVariant(kind),
                              QVariant(QString::fromUtf8(compact(data)))})
        q.addBindValue(v);
    if (!q.exec()) { if (error) *error = err(q); return false; }
    *duplicate = q.numRowsAffected() == 0;
    if (*duplicate) return true;
    m_lastSeq = std::max(m_lastSeq, line.value("seq").toInteger());

    QSqlQuery s(QSqlDatabase::database(m_connection));
    s.prepare(QStringLiteral("INSERT INTO sessions (session, first_time, last_time, events) VALUES (?, ?, ?, 1) "
                             "ON CONFLICT(session) DO UPDATE SET events = events + 1, "
                             "first_time = CASE WHEN first_time IS NULL OR excluded.first_time < first_time THEN excluded.first_time ELSE first_time END, "
                             "last_time = CASE WHEN last_time IS NULL OR excluded.last_time > last_time THEN excluded.last_time ELSE last_time END"));
    s.addBindValue(session);
    s.addBindValue(time);
    s.addBindValue(time);
    if (!s.exec()) { if (error) *error = err(s); return false; }
    if (kind == QLatin1String("session_start")) {
        s.prepare(QStringLiteral("UPDATE sessions SET started = ?, start_data = ? WHERE session = ?"));
        s.addBindValue(time);
        s.addBindValue(QString::fromUtf8(compact(data)));
        s.addBindValue(session);
        if (!s.exec()) { if (error) *error = err(s); return false; }
    } else if (kind == QLatin1String("session_end")) {
        s.prepare(QStringLiteral("UPDATE sessions SET ended = ?, end_bytes = ? WHERE session = ?"));
        s.addBindValue(time);
        s.addBindValue(data.value("bytes").toInteger());
        s.addBindValue(session);
        if (!s.exec()) { if (error) *error = err(s); return false; }
    } else if (kind == QLatin1String("previous_session_unclean")) {
        const QString prev = sessionOf(QJsonObject{{"session", data.value("previous_session")}});
        if (prev != QLatin1String("no-session")) {
            s.prepare(QStringLiteral("INSERT INTO sessions (session, unclean) VALUES (?, 1) ON CONFLICT(session) DO UPDATE SET unclean = 1"));
            s.addBindValue(prev);
            if (!s.exec()) { if (error) *error = err(s); return false; }
        }
    }
    return true;
}

InstrumentLog::Added InstrumentLog::add(const QJsonArray &events, QString *error)
{
    Added r;
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    db.transaction();
    QSqlQuery seen(db);
    seen.prepare(QStringLiteral("SELECT 1 FROM events WHERE id = ?"));
    const QString received = isoNow();
    for (const auto &v : events) {
        const QJsonObject e = v.toObject();
        const QString id = e.value("id").toString();
        const QString kind = e.value("kind").toString();
        auto reject = [&](const QString &why) { r.rejected.append(QJsonObject{{"id", id}, {"reason", why}}); };
        if (id.isEmpty() || id.size() > 128) { reject(QStringLiteral("id must be 1-128 characters")); continue; }
        if (kind.isEmpty() || kind.size() > 64) { reject(QStringLiteral("kind must be 1-64 characters")); continue; }
        if (e.contains("data") && !e.value("data").isObject()) { reject(QStringLiteral("data must be a JSON object")); continue; }
        const qsizetype max = kind == QLatin1String("session_end") ? kMaxSessionEndBytes : kMaxLineBytes;
        if (QJsonDocument(e).toJson(QJsonDocument::Compact).size() > max) {
            reject(QStringLiteral("line larger than %1 KiB").arg(max / 1024));
            continue;
        }
        seen.addBindValue(id);
        if (seen.exec() && seen.next()) { r.duplicates++; continue; }
        QJsonObject data = e.value("data").toObject();
        const QString session = sessionOf(data);
        const QString dir = sessionDir(session);
        if (!QDir().mkpath(dir)) { if (error) *error = QStringLiteral("cannot create %1").arg(dir); db.rollback(); return r; }
        if (kind == QLatin1String("session_end")) {
            // The session file is kept whole beside the lines; the line points to it.
            const QByteArray bytes = QJsonDocument(data).toJson(QJsonDocument::Indented);
            QString e2;
            if (!writeJsonAtomic(dir + QStringLiteral("/session_end.json"), data, &e2)) { if (error) *error = e2; db.rollback(); return r; }
            data = QJsonObject{{"session", data.value("session")}, {"session_file", "session_end.json"}, {"bytes", qint64(bytes.size())}};
        }
        const QJsonObject line{{"seq", m_lastSeq + 1}, {"id", id}, {"session", session}, {"time", e.value("time").toString()},
                               {"received", received}, {"kind", kind}, {"data", data}};
        QString e2;
        if (!appendJsonLine(dir + QStringLiteral("/events.jsonl"), line, &e2)) { if (error) *error = e2; db.rollback(); return r; }
        bool dup = false;
        if (!insert(line, error, &dup)) { db.rollback(); return r; }
        r.added++;
        m_events++;
        if (kind == QLatin1String("session_start") || kind == QLatin1String("session_end") || kind == QLatin1String("previous_session_unclean")) {
            QJsonObject notice{{"kind", kind}, {"session", session}, {"log_seq", line.value("seq")}};
            if (kind == QLatin1String("previous_session_unclean")) notice.insert("previous_session", e.value("data").toObject().value("previous_session"));
            r.sessionNotices << notice;
        }
    }
    if (!db.commit()) { if (error) *error = db.lastError().text(); return r; }
    QSqlQuery q(db);
    if (q.exec(QStringLiteral("SELECT COUNT(*) FROM sessions")) && q.next()) m_sessions = q.value(0).toLongLong();
    return r;
}

namespace {
QJsonObject sessionRow(const QSqlQuery &q)
{
    QJsonObject o{{"session", q.value(0).toString()}, {"first_time", q.value(1).toString()}, {"last_time", q.value(2).toString()},
                  {"started", q.value(3).isNull() ? QJsonValue() : QJsonValue(q.value(3).toString())},
                  {"ended", q.value(4).isNull() ? QJsonValue() : QJsonValue(q.value(4).toString())},
                  {"unclean", q.value(5).toInt() != 0}, {"events", q.value(6).toLongLong()},
                  {"has_session_file", !q.value(7).isNull()}};
    if (!q.value(7).isNull()) o.insert("session_file_bytes", q.value(7).toLongLong());
    if (!q.value(8).isNull()) o.insert("start_data", QJsonDocument::fromJson(q.value(8).toString().toUtf8()).object());
    return o;
}
const char *kSessionCols = "session, first_time, last_time, started, ended, unclean, events, end_bytes, start_data";
}

QJsonObject InstrumentLog::sessions(int limit, const QString &before) const
{
    QSqlQuery q(QSqlDatabase::database(m_connection));
    q.prepare(QStringLiteral("SELECT %1 FROM sessions %2 ORDER BY COALESCE(started, first_time) DESC, rowid DESC LIMIT ?")
                  .arg(QLatin1String(kSessionCols), before.isEmpty() ? QString() : QStringLiteral("WHERE COALESCE(started, first_time) < ?")));
    if (!before.isEmpty()) q.addBindValue(before);
    q.addBindValue(std::clamp(limit, 1, 1000));
    QJsonArray out;
    if (q.exec())
        while (q.next()) out.append(sessionRow(q));
    return {{"sessions", out}, {"total", m_sessions}};
}

bool InstrumentLog::session(const QString &id, QJsonObject *out) const
{
    QSqlQuery q(QSqlDatabase::database(m_connection));
    q.prepare(QStringLiteral("SELECT %1 FROM sessions WHERE session = ?").arg(QLatin1String(kSessionCols)));
    q.addBindValue(id);
    if (!q.exec() || !q.next()) return false;
    *out = sessionRow(q);
    return true;
}

bool InstrumentLog::sessionFile(const QString &id, QJsonObject *out) const
{
    if (sessionOf(QJsonObject{{"session", id}}) != id) return false;
    return readJsonObject(sessionDir(id) + QStringLiteral("/session_end.json"), out, nullptr);
}

QJsonObject InstrumentLog::entries(const QString &session, const QString &kind, qint64 after, int limit) const
{
    QString where = QStringLiteral("seq > ?");
    if (!session.isEmpty()) where += QStringLiteral(" AND session = ?");
    if (!kind.isEmpty()) where += QStringLiteral(" AND kind = ?");
    QSqlQuery q(QSqlDatabase::database(m_connection));
    q.prepare(QStringLiteral("SELECT seq, id, session, time, received, kind, data FROM events WHERE %1 ORDER BY seq LIMIT ?").arg(where));
    q.addBindValue(after);
    if (!session.isEmpty()) q.addBindValue(session);
    if (!kind.isEmpty()) q.addBindValue(kind);
    q.addBindValue(std::clamp(limit, 1, 5000));
    QJsonArray out;
    if (q.exec())
        while (q.next())
            out.append(QJsonObject{{"seq", q.value(0).toLongLong()}, {"id", q.value(1).toString()}, {"session", q.value(2).toString()},
                                   {"time", q.value(3).toString()}, {"received", q.value(4).toString()}, {"kind", q.value(5).toString()},
                                   {"data", QJsonDocument::fromJson(q.value(6).toString().toUtf8()).object()}});
    return {{"entries", out}, {"last_seq", m_lastSeq}};
}

QJsonObject InstrumentLog::stats() const
{
    return {{"events", m_events}, {"sessions", m_sessions}, {"last_seq", m_lastSeq}};
}

}
