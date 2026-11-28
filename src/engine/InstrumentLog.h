#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace nucleo {

// The agent's log lines and run sessions for one instrument (docs/instruments.md §6.1).
// Truth: one folder per session, <dir>/sessions/<session>/events.jsonl (every line as received) and
// session_end.json (the session file sent with session_end). Index: <dir>/log.sqlite, rebuilt from
// the files when it is missing. An event id is stored once: a resent id is a duplicate, also after
// a restart of Nucleo or of the agent. No size or count limit.
class InstrumentLog {
public:
    // Size of one line (compact JSON as received); larger lines are rejected, the rest of the batch is stored.
    static constexpr qsizetype kMaxLineBytes = 256 * 1024;
    static constexpr qsizetype kMaxSessionEndBytes = 2 * 1024 * 1024; // session_end carries the session file

    explicit InstrumentLog(QString dir);
    ~InstrumentLog();
    bool open(QString *error);

    struct Added {
        int added = 0;
        int duplicates = 0;
        QJsonArray rejected;              // [{id, reason}]
        QList<QJsonObject> sessionNotices; // {kind, session, ...} for the live stream
    };
    // events: [{id, time, kind, data{session, ...}}]
    Added add(const QJsonArray &events, QString *error);

    QJsonObject sessions(int limit, const QString &before) const; // newest first
    bool session(const QString &id, QJsonObject *out) const;
    bool sessionFile(const QString &id, QJsonObject *out) const;
    // Lines after `after` (seq), optionally of one session and/or one kind, oldest first.
    QJsonObject entries(const QString &session, const QString &kind, qint64 after, int limit) const;
    QJsonObject stats() const;

private:
    bool rebuild(QString *error);
    bool insert(const QJsonObject &line, QString *error, bool *duplicate);
    static QString sessionOf(const QJsonObject &data);
    QString sessionDir(const QString &session) const { return m_dir + QStringLiteral("/sessions/") + session; }

    QString m_dir;
    QString m_connection;
    qint64 m_events = 0;
    qint64 m_sessions = 0;
    qint64 m_lastSeq = 0;
};

}
