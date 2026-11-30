#pragma once
// App tables in a database target (docs/app-tables.md, design §16 Q2): the service reads rows for a task
// before it starts (table_inputs -> table_input_<name>.jsonl) and applies what the task wrote (tables.jsonl).
// Everything here runs in a worker thread, one connection per call; nothing touches the Engine.
#include "Config.h"

#include "nucleo/core/AppTable.h"
#include "nucleo/core/TaskSpec.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QSqlError>
#include <QVariant>
#include <functional>

namespace nucleo {

// The login file of a target: key=value lines (host, port, socket, user, password, database).
struct TableLogin {
    QString host = QStringLiteral("localhost");
    int port = 3306;
    QString socket;
    QString user;
    QString password;
    QString database;
    // Refuses a file that its group or others may read.
    static bool load(const QString &path, TableLogin *out, QString *error);
};

// Error text when the target is not configured on this Nucleo, or the app or the job's user may not use it.
QString tableTargetProblem(const Config &config, const QString &app, const QString &target, const QString &user);

// One connection to one target, used from the thread that made it.
class TableSession {
public:
    TableSession(TableTarget target, const QList<AppTable> &tables); // the app's tables of this target
    ~TableSession();
    TableSession(const TableSession &) = delete;
    TableSession &operator=(const TableSession &) = delete;

    bool open(QString *error);
    bool connectionError() const { return m_connectionError; }
    bool begin(QString *error);
    bool commit(QString *error);
    void rollback();
    bool inTransaction() const { return m_inTransaction; }
    // One line of tables.jsonl: {"op":"upsert","table","row"} or {"op":"update","table","set","where"}.
    bool apply(const QJsonObject &op, QString *error);
    // Rows of a table_inputs entry; writes outPath through a temporary file (never a short file).
    bool readInput(const AppTable &t, const QStringList &columns, const QJsonObject &where, const QString &outPath, qint64 maxBytes,
                   qint64 *rows, QString *error);
    // The same rows, into *out (a quick request's reads, small).
    bool selectRows(const AppTable &t, const QStringList &columns, const QJsonObject &where, qint64 maxBytes, QJsonArray *out, QString *error);
    // The user {"$user": true} stands for: the job's or quick request's user.
    void setUser(const QString &user) { m_user = user; }
    qint64 upserted() const { return m_upserted; }
    qint64 updated() const { return m_updated; }

private:
    struct Pending {
        const AppTable *table = nullptr;
        QStringList columns;
        QVariantList binds;
        int rows = 0;
        qint64 bytes = 0;
    };
    const AppTable *table(const QString &name, QString *error) const;
    QString typeOf(const AppTable &t, const QString &column) const;
    bool value(const AppTable &t, const QString &column, const QJsonValue &v, QVariant *out, QString *error);
    bool resolveRef(const QJsonObject &ref, QVariant *id, QString *error);
    bool readRows(const AppTable &t, const QStringList &columns, const QJsonObject &where,
                  const std::function<bool(const QJsonObject &, QString *)> &sink, QString *error);
    bool where(const AppTable &t, const QJsonObject &w, QString *sql, QVariantList *binds, QString *error);
    void equality(const AppTable &t, const QString &column, const QVariant &v, QStringList *conds, QVariantList *binds) const;
    void hashedConditions(const AppTable &t, const QHash<QString, QVariant> &equal, QStringList *conds, QVariantList *binds) const;
    bool listCondition(const AppTable &t, const QString &column, const QJsonArray &values, bool negate, QStringList *conds,
                       QVariantList *binds, QString *error);
    bool flush(QString *error);
    bool exec(const QString &sql, const QVariantList &binds, qint64 *affected, QString *error);
    void dropTemporary();
    void noteError(const QSqlError &e);

    TableTarget m_target;
    QHash<QString, AppTable> m_tables;
    QString m_connection;
    bool m_open = false;
    bool m_inTransaction = false;
    bool m_connectionError = false;
    Pending m_pending;
    QHash<QString, QVariant> m_refCache;
    QStringList m_temporary;
    int m_temporaryCount = 0;
    qint64 m_upserted = 0;
    QString m_user;
    qint64 m_updated = 0;
};

// Applies tables.jsonl from the offset in tables_state.json up to the last {"op":"commit"} line, or to the
// end when includeTail (a job that succeeded). Each commit group is one transaction per target.
struct TablesApply {
    QString app;
    QString user; // the job's user ([table_target] users)
    QString jobDir;
    QList<AppTable> tables;
    Config config;      // targets and the local flag
    bool includeTail = false;
    bool final = false; // the job has ended: lines left after this run are dropped (recorded in the state)
};
struct TablesOutcome {
    QString error;
    bool connectionError = false; // the target could not be reached: worth trying again
    qint64 offset = 0;
};
TablesOutcome applyTables(const TablesApply &request);

// table_inputs of a task: one table_input_<name>.jsonl per entry. Placeholders in "where" values:
// "${user}", "${project}", "${job}", "${param:<id>}" (the whole string).
struct TableInputsRequest {
    QString app;
    QString jobDir;
    QList<AppTable> tables;
    QJsonArray inputs;
    QJsonObject params;
    QString user, project, job;
    QJsonObject args;   // a quick request's arguments: "${arg:<name>}"
    bool admin = false; // the user is a Nucleo admin: reads marked "admin_sees_all" drop their "${user}" conditions
    Config config;
};
TablesOutcome readTableInputs(const TableInputsRequest &request);
// quick_table_inputs of a quick request: the rows of each read into *rows[<as or table>].
TablesOutcome readQuickInputs(const TableInputsRequest &request, QJsonObject *rows);
// A quick request's table writes (its answer's "_table_writes"): all applied, or none (one transaction per target).
// On success, outcome.offset is the number of rows upserted or updated.
TablesOutcome applyQuickWrites(const QString &app, const QString &user, const QList<AppTable> &tables, const Config &config,
                               const QJsonArray &ops);

// A running task's request for a fresh read (TaskContext::readTableNow): table_request_<n>.json in the job folder.
// Writes table_reply_<n>.jsonl (the rows) and then table_reply_<n>.json ({"ok", "rows"} or {"ok": false, "error"}).
struct TableReadNow {
    QString app;
    QString user;
    QString jobDir;
    int number = 0;
    QList<AppTable> tables;
    Config config;
};
TablesOutcome readTableNow(const TableReadNow &request);

// Datetime values: "YYYY-MM-DDTHH:MM:SS[.ffffff](Z|+HH:MM|-HH:MM)" in, "YYYY-MM-DDTHH:MM:SS.ffffffZ" (UTC) out.
bool sqlDatetime(const QString &iso, QString *sql);

}
