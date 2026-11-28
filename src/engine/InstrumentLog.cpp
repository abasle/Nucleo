#include "InstrumentLog.h"
#include "InstrumentDb.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QCryptographicHash>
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
constexpr int kSchema = 2; // 2: commands table (28/11/2026)
QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
QString sha1(const QJsonObject &o) { return QString::fromLatin1(QCryptographicHash::hash(compact(o), QCryptographicHash::Sha1).toHex()); }
QString err(const QSqlQuery &q) { return q.lastError().text(); }
}

InstrumentLog::InstrumentLog(QString instrumentDir, QString instrument)
    : m_instrument(std::move(instrument)), m_dir(instrumentDir + QStringLiteral("/log")),
      m_commandsDir(instrumentDir + QStringLiteral("/commands")), m_connection(QStringLiteral("instrumentlog:") + QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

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
    if (!QDir().mkpath(m_dir + QStringLiteral("/sessions")) || !QDir().mkpath(m_commandsDir)) {
        if (error) *error = QStringLiteral("cannot create %1/sessions or %2").arg(m_dir, m_commandsDir);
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
        QStringLiteral("CREATE TABLE IF NOT EXISTS commands (id TEXT PRIMARY KEY, created TEXT NOT NULL, status TEXT NOT NULL, "
                       "session TEXT, sha TEXT NOT NULL, data TEXT NOT NULL)"),
    };
    for (const QString &s : ddl)
        if (!q.exec(s)) {
            if (error) *error = QStringLiteral("%1: %2").arg(file, err(q));
            return false;
        }
    bool migrated = false;
    if (q.exec(QStringLiteral("SELECT MAX(version) FROM schema_version")) && q.next() && !q.value(0).isNull()) {
        const int version = q.value(0).toInt();
        if (version > kSchema) {
            if (error) *error = QStringLiteral("%1: schema %2 is newer than this Nucleo (%3)").arg(file).arg(version).arg(kSchema);
            return false;
        }
        migrated = version < kSchema; // 1 -> 2: the commands table, created above, filled below
    }
    if (migrated || fresh) q.exec(QStringLiteral("INSERT INTO schema_version (version) VALUES (%1)").arg(kSchema));
    if (fresh && !rebuild(error))
        return false;
    if (migrated && !rebuildCommands(error))
        return false;
    if (q.exec(QStringLiteral("SELECT session FROM sessions WHERE started IS NOT NULL AND ended IS NULL AND unclean = 0 "
                              "ORDER BY started DESC, rowid DESC LIMIT 1")) && q.next())
        m_currentSession = q.value(0).toString();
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
    return rebuildCommands(error);
}

bool InstrumentLog::rebuildCommands(QString *error)
{
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    const QStringList files = QDir(m_commandsDir).entryList({QStringLiteral("*.json")}, QDir::Files);
    db.transaction();
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral("DELETE FROM commands"))) { if (error) *error = err(q); db.rollback(); return false; }
    for (const QString &f : files) {
        QJsonObject c;
        if (!readJsonObject(m_commandsDir + QLatin1Char('/') + f, &c, nullptr)) continue;
        if (!sqliteCommand(c.value("id").toString(), c, sha1(c), error)) { db.rollback(); return false; }
    }
    db.commit();
    if (!files.isEmpty())
        qInfo().noquote() << "instrument" << m_instrument << "commands indexed from" << files.size() << "files";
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
    QStringList touched; // sessions whose MariaDB row changes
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
        if (!touched.contains(session)) touched << session;
        if (kind == QLatin1String("session_start")) m_currentSession = session;
        else if (kind == QLatin1String("session_end") && session == m_currentSession) m_currentSession.clear();
        else if (kind == QLatin1String("previous_session_unclean")) {
            const QString prev = sessionOf(QJsonObject{{"session", e.value("data").toObject().value("previous_session")}});
            if (prev != QLatin1String("no-session") && !touched.contains(prev)) touched << prev;
        }
        if (kind == QLatin1String("session_start") || kind == QLatin1String("session_end") || kind == QLatin1String("previous_session_unclean")) {
            QJsonObject notice{{"kind", kind}, {"session", session}, {"log_seq", line.value("seq")}};
            if (kind == QLatin1String("previous_session_unclean")) notice.insert("previous_session", e.value("data").toObject().value("previous_session"));
            r.sessionNotices << notice;
        }
    }
    if (!db.commit()) { if (error) *error = db.lastError().text(); return r; }
    QSqlQuery q(db);
    if (q.exec(QStringLiteral("SELECT COUNT(*) FROM sessions")) && q.next()) m_sessions = q.value(0).toLongLong();
    for (const QString &s : std::as_const(touched)) {
        QString e;
        if (!mariaSession(s, &e)) {
            qWarning().noquote() << "instrument" << m_instrument << "MariaDB session" << s << ":" << e;
            break; // the rest is brought up to date by the next sync
        }
    }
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

bool InstrumentLog::sqliteCommand(const QString &id, const QJsonObject &c, const QString &sha, QString *error)
{
    QSqlQuery q(QSqlDatabase::database(m_connection));
    q.prepare(QStringLiteral("INSERT INTO commands (id, created, status, session, sha, data) VALUES (?, ?, ?, ?, ?, ?) "
                             "ON CONFLICT(id) DO UPDATE SET created = excluded.created, status = excluded.status, "
                             "session = excluded.session, sha = excluded.sha, data = excluded.data"));
    for (const QVariant &v : {QVariant(id), QVariant(c.value("created").toString()), QVariant(c.value("status").toString()),
                              QVariant(c.value("session").toString()), QVariant(sha), QVariant(QString::fromUtf8(compact(c)))})
        q.addBindValue(v);
    if (!q.exec()) { if (error) *error = QStringLiteral("%1 commands: %2").arg(m_dir, err(q)); return false; }
    return true;
}

bool InstrumentLog::recordCommand(const QJsonObject &c, QString *error)
{
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_-]{1,32}$"));
    const QString id = c.value("id").toString();
    if (!safe.match(id).hasMatch()) {
        if (error) *error = QStringLiteral("invalid command id %1").arg(id);
        return false;
    }
    const QString sha = sha1(c);
    // 1. The file (the truth).
    if (!writeJsonAtomic(commandFile(id), c, error))
        return false;
    // 2. SQLite.
    QString e;
    if (!sqliteCommand(id, c, sha, &e)) {
        qCritical().noquote() << "instrument" << m_instrument << "SQLite command" << id << ":" << e << "(repaired by nucleo check --repair)";
        return true;
    }
    // 3. MariaDB.
    if (m_maria && !m_mariaBehind && !m_maria->upsertCommand(m_instrument, c, sha, &e)) {
        m_mariaBehind = true;
        qWarning().noquote() << "instrument" << m_instrument << "MariaDB command" << id << ":" << e << "(retried)";
    }
    return true;
}

bool InstrumentLog::mariaSession(const QString &s, QString *error)
{
    if (!m_maria || m_mariaBehind) return true; // brought up to date by the next sync
    QJsonObject row;
    if (!session(s, &row)) return true;
    if (!m_maria->upsertSession(m_instrument, row, sha1(row), error)) {
        m_mariaBehind = true;
        return false;
    }
    return true;
}

QHash<QString, QString> InstrumentLog::commandShas() const
{
    QHash<QString, QString> out;
    QSqlQuery q(QSqlDatabase::database(m_connection));
    if (q.exec(QStringLiteral("SELECT id, sha FROM commands")))
        while (q.next()) out.insert(q.value(0).toString(), q.value(1).toString());
    return out;
}

QHash<QString, QJsonObject> InstrumentLog::sessionRows() const
{
    QHash<QString, QJsonObject> out;
    QSqlQuery q(QSqlDatabase::database(m_connection));
    if (q.exec(QStringLiteral("SELECT %1 FROM sessions").arg(QLatin1String(kSessionCols))))
        while (q.next()) {
            const QJsonObject row = sessionRow(q);
            out.insert(row.value("session").toString(), row);
        }
    return out;
}

bool InstrumentLog::syncMaria(InstrumentDb *db, bool write, QJsonArray *issues, int *fixed, QString *error)
{
    QHash<QString, QString> maCommands, maSessions;
    if (!db->commandShas(m_instrument, &maCommands, error) || !db->sessionShas(m_instrument, &maSessions, error))
        return false;
    auto issue = [&](const QString &kind, const QString &key, const QString &what, bool done) {
        if (issues) issues->append(QJsonObject{{"record", "mariadb"}, {"kind", kind}, {"key", key}, {"issue", what}, {"repaired", done}});
        if (done && fixed) (*fixed)++;
    };
    const QHash<QString, QString> sqCommands = commandShas();
    for (auto it = sqCommands.cbegin(); it != sqCommands.cend(); ++it) {
        const QString have = maCommands.value(it.key());
        if (have == it.value()) continue;
        bool done = false;
        if (write) {
            QJsonObject c;
            QSqlQuery q(QSqlDatabase::database(m_connection));
            q.prepare(QStringLiteral("SELECT data FROM commands WHERE id = ?"));
            q.addBindValue(it.key());
            if (q.exec() && q.next()) c = QJsonDocument::fromJson(q.value(0).toString().toUtf8()).object();
            if (!db->upsertCommand(m_instrument, c, it.value(), error)) return false;
            done = true;
        }
        issue(QStringLiteral("command"), it.key(), have.isEmpty() ? QStringLiteral("missing") : QStringLiteral("behind"), done);
    }
    for (auto it = maCommands.cbegin(); it != maCommands.cend(); ++it) {
        if (sqCommands.contains(it.key())) continue;
        if (write && !db->deleteCommand(m_instrument, it.key(), error)) return false;
        issue(QStringLiteral("command"), it.key(), QStringLiteral("row with no command file"), write);
    }
    const QHash<QString, QJsonObject> sqSessions = sessionRows();
    for (auto it = sqSessions.cbegin(); it != sqSessions.cend(); ++it) {
        const QString sha = sha1(it.value());
        const QString have = maSessions.value(it.key());
        if (have == sha) continue;
        if (write && !db->upsertSession(m_instrument, it.value(), sha, error)) return false;
        issue(QStringLiteral("session"), it.key(), have.isEmpty() ? QStringLiteral("missing") : QStringLiteral("behind"), write);
    }
    for (auto it = maSessions.cbegin(); it != maSessions.cend(); ++it) {
        if (sqSessions.contains(it.key())) continue;
        if (write && !db->deleteSession(m_instrument, it.key(), error)) return false;
        issue(QStringLiteral("session"), it.key(), QStringLiteral("row with no session"), write);
    }
    return true;
}

bool InstrumentLog::setMariaDb(InstrumentDb *db, QString *error)
{
    m_maria = db;
    m_mariaBehind = true;
    if (!db) return false;
    int fixed = 0;
    if (!syncMaria(db, true, nullptr, &fixed, error)) return false;
    m_mariaBehind = false;
    if (fixed > 0) qInfo().noquote() << "instrument" << m_instrument << "MariaDB:" << fixed << "rows brought up to date";
    return true;
}

QJsonObject InstrumentLog::check(bool repair, InstrumentDb *db, const QString &dbError)
{
    QJsonArray issues;
    int repaired = 0;
    auto issue = [&](const QString &record, const QString &kind, const QString &key, const QString &what, bool done) {
        issues.append(QJsonObject{{"record", record}, {"kind", kind}, {"key", key}, {"issue", what}, {"repaired", done}});
        if (done) repaired++;
    };
    // 1 -> 2: command files against SQLite.
    QHash<QString, QJsonObject> files;
    for (const QString &f : QDir(m_commandsDir).entryList({QStringLiteral("*.json")}, QDir::Files)) {
        QJsonObject c;
        if (readJsonObject(m_commandsDir + QLatin1Char('/') + f, &c, nullptr)) files.insert(c.value("id").toString(), c);
        else issue(QStringLiteral("file"), QStringLiteral("command"), f, QStringLiteral("unreadable command file"), false);
    }
    const QHash<QString, QString> sq = commandShas();
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        const QString sha = sha1(it.value());
        if (sq.value(it.key()) == sha) continue;
        QString e;
        const bool done = repair && sqliteCommand(it.key(), it.value(), sha, &e);
        issue(QStringLiteral("sqlite"), QStringLiteral("command"), it.key(), sq.contains(it.key()) ? QStringLiteral("behind") : QStringLiteral("missing"), done);
    }
    for (auto it = sq.cbegin(); it != sq.cend(); ++it) {
        if (files.contains(it.key())) continue;
        bool done = false;
        if (repair) {
            QSqlQuery q(QSqlDatabase::database(m_connection));
            q.prepare(QStringLiteral("DELETE FROM commands WHERE id = ?"));
            q.addBindValue(it.key());
            done = q.exec();
        }
        issue(QStringLiteral("sqlite"), QStringLiteral("command"), it.key(), QStringLiteral("row with no command file"), done);
    }
    // 1 -> 2: session folders (line counts, session file) against SQLite.
    const QHash<QString, QJsonObject> rows = sessionRows();
    QList<QPair<QString, QString>> sessionIssues; // session, what
    QStringList folders = QDir(m_dir + QStringLiteral("/sessions")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &s : std::as_const(folders)) {
        QFile f(sessionDir(s) + QStringLiteral("/events.jsonl"));
        qint64 lines = 0;
        if (f.open(QIODevice::ReadOnly))
            while (!f.atEnd()) if (!f.readLine().trimmed().isEmpty()) lines++;
        const QJsonObject row = rows.value(s);
        const bool hasFile = QFile::exists(sessionDir(s) + QStringLiteral("/session_end.json"));
        QString what;
        if (row.isEmpty()) what = QStringLiteral("missing");
        else if (row.value("events").toInteger() != lines) what = QStringLiteral("%1 lines indexed, %2 in the file").arg(row.value("events").toInteger()).arg(lines);
        else if (row.value("has_session_file").toBool() != hasFile) what = QStringLiteral("session file not indexed");
        if (!what.isEmpty()) sessionIssues << qMakePair(s, what);
    }
    for (auto it = rows.cbegin(); it != rows.cend(); ++it)
        if (!folders.contains(it.key()) && it.value().value("events").toInteger() > 0)
            sessionIssues << qMakePair(it.key(), QStringLiteral("row with no session folder"));
    if (!sessionIssues.isEmpty()) {
        bool rebuilt = false;
        QSqlQuery q(QSqlDatabase::database(m_connection));
        if (repair) {
            // The log index is rebuilt whole from the session folders.
            QString e;
            rebuilt = q.exec(QStringLiteral("DELETE FROM events")) && q.exec(QStringLiteral("DELETE FROM sessions")) && rebuild(&e);
            if (!rebuilt)
                qCritical().noquote() << "instrument" << m_instrument << "rebuild of the log index failed:" << (e.isEmpty() ? err(q) : e);
        }
        for (const auto &[key, what] : std::as_const(sessionIssues))
            issue(QStringLiteral("sqlite"), QStringLiteral("session"), key, what, rebuilt);
        if (q.exec(QStringLiteral("SELECT COUNT(*), COALESCE(MAX(seq), 0) FROM events")) && q.next()) {
            m_events = q.value(0).toLongLong();
            m_lastSeq = q.value(1).toLongLong();
        }
        if (q.exec(QStringLiteral("SELECT COUNT(*) FROM sessions")) && q.next()) m_sessions = q.value(0).toLongLong();
    }
    // 2 -> 3: SQLite against MariaDB.
    QString mariaError = dbError;
    if (db) {
        int fixed = 0;
        if (!syncMaria(db, repair, &issues, &fixed, &mariaError)) {
            issue(QStringLiteral("mariadb"), QString(), QString(), mariaError, false);
        } else {
            repaired += fixed;
            mariaError.clear();
            if (repair && db == m_maria) m_mariaBehind = false;
        }
    } else {
        issue(QStringLiteral("mariadb"), QString(), QString(), QStringLiteral("not reachable: %1").arg(dbError), false);
    }
    return {{"instrument", m_instrument}, {"commands", files.size()}, {"sessions", folders.size()},
            {"issues", issues}, {"issue_count", issues.size()}, {"repaired", repaired}};
}

}
