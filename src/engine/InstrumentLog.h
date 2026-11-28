#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace nucleo {

class InstrumentDb;

// The records of one instrument (docs/instruments.md §6.1, §7.1), written only here and in this order:
// 1. files, the truth: <dir>/log/sessions/<session>/events.jsonl (every log line as received) and
//    session_end.json (the session file sent with session_end); <dir>/commands/<id>.json (one file per
//    command, rewritten at each change);
// 2. SQLite, <dir>/log/log.sqlite: log lines, sessions, commands; rebuilt from the files when missing;
// 3. MariaDB, <prefix>instruments (InstrumentDb): sessions and commands, not log lines.
// A failure in 2 or 3 does not undo 1; check() compares the three and rebuilds 2 and 3 from 1.
// A log line id is stored once: a resent id is a duplicate, also after a restart. No size or count limit.
class InstrumentLog {
public:
    // Size of one line (compact JSON as received); larger lines are rejected, the rest of the batch is stored.
    static constexpr qsizetype kMaxLineBytes = 256 * 1024;
    static constexpr qsizetype kMaxSessionEndBytes = 2 * 1024 * 1024; // session_end carries the session file

    InstrumentLog(QString instrumentDir, QString instrument);
    ~InstrumentLog();
    bool open(QString *error);

    // MariaDB (not owned; nullptr while it cannot be reached). Setting it brings its rows up to date
    // with SQLite; returns false when that failed (then mariaBehind() stays true).
    bool setMariaDb(InstrumentDb *db, QString *error);
    bool mariaBehind() const { return m_mariaBehind; }

    struct Added {
        int added = 0;
        int duplicates = 0;
        QJsonArray rejected;              // [{id, reason}]
        QList<QJsonObject> sessionNotices; // {kind, session, ...} for the live stream
    };
    // events: [{id, time, kind, data{session, ...}}]
    Added add(const QJsonArray &events, QString *error);

    // A command (InstrumentCommand::toJson) into the three records. False only when its file could
    // not be written; SQL failures are logged and repaired later.
    bool recordCommand(const QJsonObject &command, QString *error);
    // The run in progress (last session_start not yet ended), for linking commands to runs.
    QString currentSession() const { return m_currentSession; }

    QJsonObject sessions(int limit, const QString &before) const; // newest first
    bool session(const QString &id, QJsonObject *out) const;
    bool sessionFile(const QString &id, QJsonObject *out) const;
    // Lines after `after` (seq), optionally of one session and/or one kind, oldest first.
    QJsonObject entries(const QString &session, const QString &kind, qint64 after, int limit) const;
    QJsonObject stats() const;

    // Check-and-repair: files against SQLite, SQLite against MariaDB (db may be nullptr; dbError says why).
    QJsonObject check(bool repair, InstrumentDb *db, const QString &dbError);

private:
    bool rebuild(QString *error);
    bool rebuildCommands(QString *error);
    bool insert(const QJsonObject &line, QString *error, bool *duplicate);
    bool sqliteCommand(const QString &id, const QJsonObject &command, const QString &sha, QString *error);
    bool mariaSession(const QString &session, QString *error);
    // MariaDB rows against SQLite: missing or different rows written, extra rows deleted.
    bool syncMaria(InstrumentDb *db, bool write, QJsonArray *issues, int *fixed, QString *error);
    QHash<QString, QString> commandShas() const;
    QHash<QString, QJsonObject> sessionRows() const;
    static QString sessionOf(const QJsonObject &data);
    QString sessionDir(const QString &session) const { return m_dir + QStringLiteral("/sessions/") + session; }
    QString commandFile(const QString &id) const { return m_commandsDir + QLatin1Char('/') + id + QStringLiteral(".json"); }

    QString m_instrument;
    QString m_dir;         // <instrument dir>/log
    QString m_commandsDir; // <instrument dir>/commands
    QString m_connection;
    InstrumentDb *m_maria = nullptr;
    bool m_mariaBehind = true;
    QString m_currentSession;
    qint64 m_events = 0;
    qint64 m_sessions = 0;
    qint64 m_lastSeq = 0;
};

}
