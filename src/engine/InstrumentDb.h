#pragma once
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <memory>

namespace nucleo {

struct Config;

// The instruments' MariaDB record (docs/instruments.md §7.1): database <prefix>instruments, shared by
// every instrument. Third of the three records: written only by InstrumentLog, after the files (the
// truth) and the instrument's SQLite file; rebuilt from them by check-and-repair. Log lines are not
// here, only run sessions and commands.
class InstrumentDb {
public:
    static constexpr int kSchemaVersion = 2; // 2: instrument_commands.lease_id

    ~InstrumentDb();
    static std::unique_ptr<InstrumentDb> open(const Config &config, QString *error);
    static QString databaseName(const Config &config);
    QString name() const { return m_name; }

    bool upsertInstrument(const QString &name, const QString &title, const QString &simulator, QString *error);
    // A command as in commands/<id>.json; sha: SHA-1 of its compact JSON.
    bool upsertCommand(const QString &instrument, const QJsonObject &command, const QString &sha, QString *error);
    // A session row as in the SQLite index (InstrumentLog::sessionRow); sha: SHA-1 of its compact JSON.
    bool upsertSession(const QString &instrument, const QJsonObject &session, const QString &sha, QString *error);
    bool deleteCommand(const QString &instrument, const QString &id, QString *error);
    bool deleteSession(const QString &instrument, const QString &session, QString *error);
    // id -> json_sha1 and session -> row_sha1, for one instrument.
    bool commandShas(const QString &instrument, QHash<QString, QString> *out, QString *error);
    bool sessionShas(const QString &instrument, QHash<QString, QString> *out, QString *error);

private:
    InstrumentDb(QString connection, QString name) : m_connection(std::move(connection)), m_name(std::move(name)) {}
    bool migrate(QString *error);
    bool exec(const QString &sql, QString *error);
    bool shas(const QString &sql, const QString &instrument, QHash<QString, QString> *out, QString *error);

    QString m_connection;
    QString m_name;
};

}
