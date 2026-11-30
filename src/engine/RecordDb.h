#pragma once
#include "nucleo/core/Job.h"
#include "nucleo/core/Project.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QString>
#include <QVariantMap>
#include <memory>

namespace nucleo {

struct Config;

// One SQL record: the project's SQLite file, or the app's MariaDB database (design §10.1).
// Both use the same tables with natural keys (username, folder, job), so the same rows
// can be written to either.
class RecordDb {
public:
    enum class Dialect { Sqlite, MariaDb };
    static constexpr int kSchemaVersion = 1;

    ~RecordDb();
    static std::unique_ptr<RecordDb> openSqlite(const QString &file, QString *error);
    static std::unique_ptr<RecordDb> openMariaDb(const Config &config, const QString &app, QString *error);
    static QString mariaDbName(const QString &prefix, const QString &app);
    // Opens a MariaDB connection named `connection`, creates database `dbName` if needed and selects
    // it. On failure the connection is removed. Shared with the instrument records (InstrumentDb).
    static bool openMariaConnection(const Config &config, const QString &connection, const QString &dbName, QString *error);

    Dialect dialect() const { return m_dialect; }
    QString name() const { return m_label; }

    bool upsertProject(const Project &p, const QString &jsonSha1, QString *error);
    bool upsertJob(const Job &job, const QJsonObject &params, const QString &jsonSha1, QString *error);
    bool upsertEvent(const Job &job, int seq, const QJsonObject &event, QString *error);
    bool replaceEvents(const Job &job, const QList<QJsonObject> &events, QString *error);
    bool replaceOutputs(const Job &job, const QJsonArray &files, QString *error);
    bool upsertResources(const Job &job, const QJsonObject &resources, QString *error);
    bool deleteJob(const Job &job, QString *error);

    // job name -> json_sha1, for one project.
    bool jobShas(const QString &user, const QString &folder, QHash<QString, QString> *out, QString *error);
    // project folder -> json_sha1, for one user (MariaDB) or the one project (SQLite).
    bool projectShas(const QString &user, QHash<QString, QString> *out, QString *error);
    // Every row of a project (deleted or archived).
    bool deleteProject(const QString &user, const QString &folder, QString *error);
    bool deleteJobRow(const QString &user, const QString &folder, const QString &job, QString *error);

private:
    RecordDb(Dialect d, QString connection, QString label);
    bool migrate(QString *error);
    bool exec(const QString &sql, QString *error);
    bool upsert(const QString &table, const QStringList &keys, const QVariantMap &values, QString *error);
    QSqlDatabase db() const;

    Dialect m_dialect;
    QString m_connection;
    QString m_label;
};

}
