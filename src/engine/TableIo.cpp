#include "TableIo.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTimeZone>
#include <QUuid>
#include <limits>
#include <memory>

namespace nucleo {

namespace {
constexpr int kInlineList = 500;          // longer in/not_in lists go through a temporary table
constexpr int kMaxBatchRows = 500;
constexpr qint64 kMaxBatchBytes = 2 * 1024 * 1024; // well under MariaDB's max_allowed_packet (16 MiB by default)
constexpr int kMaxPlaceholders = 60000;   // MariaDB allows 65535 per statement

QString q(const QString &identifier) { return QLatin1Char('`') + identifier + QLatin1Char('`'); }
bool isRef(const QJsonValue &v) { return v.isObject() && v.toObject().contains("$ref"); }
bool isNow(const QJsonValue &v) { return v.isObject() && v.toObject().contains("$now"); }
bool isUser(const QJsonValue &v) { return v.isObject() && v.toObject().contains("$user"); }
QVariant nullOf(const QString &type)
{
    if (type == QLatin1String("integer") || type == QLatin1String("bool")) return QVariant(QMetaType(QMetaType::LongLong));
    if (type == QLatin1String("real")) return QVariant(QMetaType(QMetaType::Double));
    return QVariant(QMetaType(QMetaType::QString));
}
qint64 sizeOf(const QVariant &v) { return v.typeId() == QMetaType::QString ? v.toString().size() * 2 + 8 : v.typeId() == QMetaType::QByteArray ? v.toByteArray().size() + 8 : 16; }
// The text MariaDB compares and hashes: UTF-8 of text, decimal of integers.
QByteArray textOf(const QVariant &v) { return v.typeId() == QMetaType::LongLong ? QByteArray::number(v.toLongLong()) : v.toString().toUtf8(); }
QByteArray sha256(const QByteArray &b) { return QCryptographicHash::hash(b, QCryptographicHash::Sha256); }
QString nowSql() { return QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz000")); }
}

bool sqlDatetime(const QString &iso, QString *sql)
{
    static const QRegularExpression re(QStringLiteral("^(\\d{4})-(\\d\\d)-(\\d\\d)[T ](\\d\\d):(\\d\\d):(\\d\\d)(?:\\.(\\d{1,6}))?(Z|[+-]\\d\\d:\\d\\d)$"));
    const auto m = re.match(iso);
    if (!m.hasMatch()) return false;
    const QDate d(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    const QTime t(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).toInt());
    if (!d.isValid() || !t.isValid()) return false;
    QDateTime dt(d, t, QTimeZone::UTC);
    const QString zone = m.captured(8);
    if (zone != QLatin1String("Z")) {
        const int sign = zone.startsWith(QLatin1Char('-')) ? -1 : 1;
        dt = dt.addSecs(-sign * (zone.mid(1, 2).toInt() * 3600 + zone.mid(4, 2).toInt() * 60));
    }
    QString frac = m.captured(7);
    while (frac.size() < 6) frac += QLatin1Char('0');
    *sql = dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.")) + frac;
    return true;
}

bool TableLogin::load(const QString &path, TableLogin *out, QString *error)
{
    const QFileInfo fi(path);
    if (!fi.exists()) {
        if (error) *error = QStringLiteral("login file %1 not found (or not readable by this account)").arg(path);
        return false;
    }
    if (fi.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther)) {
        if (error) *error = QStringLiteral("login file %1 may be read or written by others than its owner (mode 0600 is required)").arg(path);
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot read login file %1").arg(path);
        return false;
    }
    TableLogin l;
    for (const QByteArray &raw : f.readAll().split('\n')) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char('['))) continue;
        const qsizetype eq = line.indexOf(QLatin1Char('='));
        if (eq < 0) continue;
        const QString k = line.left(eq).trimmed(), v = line.mid(eq + 1).trimmed();
        if (k == QLatin1String("host")) l.host = v;
        else if (k == QLatin1String("port")) l.port = v.toInt();
        else if (k == QLatin1String("socket")) l.socket = v;
        else if (k == QLatin1String("user")) l.user = v;
        else if (k == QLatin1String("password")) l.password = v;
        else if (k == QLatin1String("database")) l.database = v;
    }
    if (l.user.isEmpty() || l.database.isEmpty()) {
        if (error) *error = QStringLiteral("login file %1 needs user and database").arg(path);
        return false;
    }
    *out = l;
    return true;
}

QString tableTargetProblem(const Config &config, const QString &app, const QString &target, const QString &user)
{
    const auto it = config.tableTargets.constFind(target);
    if (it == config.tableTargets.cend())
        return config.localMode ? QStringLiteral("table target %1 is not configured on this local Nucleo (nucleo --local --table-targets FILE)").arg(target)
                                : QStringLiteral("table target %1 is not configured on this Nucleo ([table_target.%1] in its configuration)").arg(target);
    if (!it->apps.contains(app)) return QStringLiteral("app %1 may not use table target %2 (its \"apps\")").arg(app, target);
    if (!it->users.isEmpty() && !it->users.contains(user))
        return QStringLiteral("jobs of %1 may not use table target %2 (its \"users\")").arg(user, target);
    return {};
}

TableSession::TableSession(TableTarget target, const QList<AppTable> &tables) : m_target(std::move(target))
{
    for (const AppTable &t : tables)
        if (t.target == m_target.name) m_tables.insert(t.name, t);
    m_connection = QStringLiteral("tables:%1:%2").arg(m_target.name, QUuid::createUuid().toString(QUuid::WithoutBraces));
}

TableSession::~TableSession()
{
    if (m_open) {
        {
            QSqlDatabase d = QSqlDatabase::database(m_connection, false);
            if (m_inTransaction) d.rollback();
            d.close();
        }
    }
    QSqlDatabase::removeDatabase(m_connection);
}

void TableSession::noteError(const QSqlError &e)
{
    static const QStringList lost{QStringLiteral("2002"), QStringLiteral("2003"), QStringLiteral("2006"), QStringLiteral("2013")};
    if (e.type() == QSqlError::ConnectionError || lost.contains(e.nativeErrorCode())) m_connectionError = true;
}

bool TableSession::open(QString *error)
{
    TableLogin login;
    if (!TableLogin::load(m_target.loginFile, &login, error)) return false;
    QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QMYSQL"), m_connection);
    if (!d.isValid()) {
        if (error) *error = QStringLiteral("Qt SQL driver QMYSQL is not available");
        return false;
    }
    d.setHostName(login.host);
    d.setPort(login.port);
    d.setUserName(login.user);
    d.setPassword(login.password);
    d.setDatabaseName(login.database);
    if (!login.socket.isEmpty()) d.setConnectOptions(QStringLiteral("UNIX_SOCKET=") + login.socket);
    if (!d.open()) {
        m_connectionError = true;
        if (error) *error = QStringLiteral("table target %1: cannot connect: %2").arg(m_target.name, d.lastError().text());
        return false;
    }
    m_open = true;
    QSqlQuery s(d);
    if (!s.exec(QStringLiteral("SET time_zone = '+00:00'"))) {
        noteError(s.lastError());
        if (error) *error = QStringLiteral("table target %1: %2").arg(m_target.name, s.lastError().text());
        return false;
    }
    return true;
}

bool TableSession::begin(QString *error)
{
    if (m_inTransaction) return true;
    QSqlDatabase d = QSqlDatabase::database(m_connection, false);
    if (!d.transaction()) {
        noteError(d.lastError());
        if (error) *error = QStringLiteral("table target %1: cannot start a transaction: %2").arg(m_target.name, d.lastError().text());
        return false;
    }
    m_inTransaction = true;
    return true;
}

bool TableSession::commit(QString *error)
{
    if (!flush(error)) return false;
    if (!m_inTransaction) return true;
    QSqlDatabase d = QSqlDatabase::database(m_connection, false);
    if (!d.commit()) {
        noteError(d.lastError());
        if (error) *error = QStringLiteral("table target %1: commit failed: %2").arg(m_target.name, d.lastError().text());
        return false;
    }
    m_inTransaction = false;
    return true;
}

void TableSession::rollback()
{
    m_pending = Pending();
    // Ids found or made in the rolled-back transaction may not exist any more.
    m_refCache.clear();
    if (!m_inTransaction) return;
    QSqlDatabase::database(m_connection, false).rollback();
    m_inTransaction = false;
}

const AppTable *TableSession::table(const QString &name, QString *error) const
{
    const auto it = m_tables.constFind(name);
    if (it == m_tables.cend()) {
        if (error) *error = QStringLiteral("table %1 is not an app table of target %2").arg(name, m_target.name);
        return nullptr;
    }
    return &*it;
}

QString TableSession::typeOf(const AppTable &t, const QString &column) const
{
    if (column == t.idColumn && !t.hasColumn(column)) return QStringLiteral("integer");
    return t.types.value(column);
}

bool TableSession::exec(const QString &sql, const QVariantList &binds, qint64 *affected, QString *error)
{
    QSqlQuery query(QSqlDatabase::database(m_connection, false));
    if (!query.prepare(sql)) {
        noteError(query.lastError());
        if (error) *error = QStringLiteral("%1 [%2]").arg(query.lastError().text(), sql.left(200));
        return false;
    }
    for (int i = 0; i < binds.size(); ++i) query.bindValue(i, binds.at(i));
    if (!query.exec()) {
        noteError(query.lastError());
        if (error) *error = QStringLiteral("%1 [%2]").arg(query.lastError().text(), sql.left(200));
        return false;
    }
    if (affected) *affected = query.numRowsAffected();
    return true;
}

void TableSession::dropTemporary()
{
    for (const QString &t : std::as_const(m_temporary)) exec(QStringLiteral("DROP TEMPORARY TABLE IF EXISTS %1").arg(q(t)), {}, nullptr, nullptr);
    m_temporary.clear();
}

// A name column the service fills (user_columns): a literal name is refused, whoever wrote the line.
static bool userColumnOk(const AppTable &t, const QString &column, const QJsonValue &v, QString *error)
{
    if (!t.userColumns.contains(column) || v.isNull() || isUser(v)) return true;
    if (error) *error = QStringLiteral("%1.%2: only {\"$user\": true} (or null) may be written here").arg(t.name, column);
    return false;
}

bool TableSession::value(const AppTable &t, const QString &column, const QJsonValue &v, QVariant *out, QString *error)
{
    const QString type = typeOf(t, column);
    if (type.isEmpty()) {
        if (error) *error = QStringLiteral("%1: column %2 is not declared").arg(t.name, column);
        return false;
    }
    auto bad = [&](const QString &what) {
        if (error) *error = QStringLiteral("%1.%2 (%3): %4").arg(t.name, column, type, what);
        return false;
    };
    if (v.isNull() || v.isUndefined()) { *out = nullOf(type); return true; }
    if (isRef(v)) {
        if (type != QLatin1String("integer")) return bad(QStringLiteral("a $ref gives an id: the column must be integer"));
        return resolveRef(v.toObject().value("$ref").toObject(), out, error);
    }
    if (isNow(v)) {
        if (type != QLatin1String("datetime")) return bad(QStringLiteral("$now is for datetime columns"));
        *out = nowSql();
        return true;
    }
    if (v.isObject() && v.toObject().contains("$user")) {
        // The user the job or quick request runs as, filled by the service: a task cannot write another name.
        if (type != QLatin1String("text")) return bad(QStringLiteral("$user is for text columns"));
        if (m_user.isEmpty()) return bad(QStringLiteral("$user: no user known here"));
        *out = m_user;
        return true;
    }
    if (type == QLatin1String("text")) {
        if (!v.isString()) return bad(QStringLiteral("a string is expected"));
        *out = v.toString();
    } else if (type == QLatin1String("integer")) {
        if (!v.isDouble()) return bad(QStringLiteral("a number is expected"));
        const qint64 i = v.toInteger(std::numeric_limits<qint64>::min());
        if (i == std::numeric_limits<qint64>::min() && v.toDouble() != double(i)) return bad(QStringLiteral("an integer is expected"));
        *out = QVariant::fromValue<qlonglong>(i);
    } else if (type == QLatin1String("real")) {
        if (!v.isDouble()) return bad(QStringLiteral("a number is expected"));
        *out = v.toDouble();
    } else if (type == QLatin1String("bool")) {
        if (!v.isBool()) return bad(QStringLiteral("true or false is expected"));
        *out = QVariant::fromValue<qlonglong>(v.toBool() ? 1 : 0);
    } else if (type == QLatin1String("datetime")) {
        QString s;
        if (!v.isString() || !sqlDatetime(v.toString(), &s)) return bad(QStringLiteral("YYYY-MM-DDTHH:MM:SS[.ffffff]Z (or +HH:MM) is expected"));
        *out = s;
    } else { // json
        *out = QString::fromUtf8(v.isObject() ? QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact)
                                 : v.isArray() ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)
                                               : QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact).mid(1).chopped(1));
    }
    return true;
}

void TableSession::equality(const AppTable &t, const QString &column, const QVariant &v, QStringList *conds, QVariantList *binds) const
{
    const QString c = q(column);
    if (v.isNull()) { *conds << c + QStringLiteral(" IS NULL"); return; }
    if (typeOf(t, column) == QLatin1String("text")) {
        // The plain comparison can use an index; the binary one makes it exact (case and accents) under any collation.
        *conds << QStringLiteral("(%1 = ? AND %1 = CAST(? AS BINARY))").arg(c);
        *binds << v << v.toString().toUtf8();
    } else {
        *conds << c + QStringLiteral(" = ?");
        *binds << v;
    }
}

void TableSession::hashedConditions(const AppTable &t, const QHash<QString, QVariant> &equal, QStringList *conds, QVariantList *binds) const
{
    for (const AppTable::Hashed &h : t.hashed) {
        QByteArray text;
        bool ok = true;
        for (int i = 0; i < h.of.size() && ok; ++i) {
            if (!equal.contains(h.of.at(i))) { ok = false; break; }
            const QVariant v = equal.value(h.of.at(i));
            if (i > 0) text += '\0';
            if (v.isNull()) {
                if (!h.nullAs.contains(h.of.at(i))) ok = false; // CONCAT with NULL is NULL: no hash to look up
                else text += h.nullAs.value(h.of.at(i)).toUtf8();
            } else {
                text += textOf(v);
            }
        }
        if (!ok) continue;
        *conds << q(h.column) + QStringLiteral(" = ?");
        *binds << sha256(text);
    }
}

bool TableSession::listCondition(const AppTable &t, const QString &column, const QJsonArray &values, bool negate, QStringList *conds,
                                 QVariantList *binds, QString *error)
{
    const QString type = typeOf(t, column);
    if (type != QLatin1String("text") && type != QLatin1String("integer")) {
        if (error) *error = QStringLiteral("%1.%2: in/not_in work on text and integer columns").arg(t.name, column);
        return false;
    }
    if (values.isEmpty()) { // an empty list: "in" matches nothing, "not_in" everything
        *conds << (negate ? QStringLiteral("1 = 1") : QStringLiteral("1 = 0"));
        return true;
    }
    QVariantList vs;
    for (const auto &x : values) {
        QVariant v;
        if (!value(t, column, x, &v, error)) return false;
        if (v.isNull()) {
            if (error) *error = QStringLiteral("%1.%2: null in an in/not_in list (use null or {\"is_null\": ...})").arg(t.name, column);
            return false;
        }
        vs << v;
    }
    const QString c = q(t.table) + QLatin1Char('.') + q(column);
    const QString exact = type == QLatin1String("text") ? QStringLiteral("CAST(%1 AS BINARY)").arg(c) : c;
    if (vs.size() <= kInlineList) {
        const QString marks = QStringList(vs.size(), QStringLiteral("?")).join(QLatin1Char(','));
        QVariantList exactBinds;
        for (const QVariant &v : vs) exactBinds << (type == QLatin1String("text") ? QVariant(v.toString().toUtf8()) : v);
        if (negate) {
            *conds << QStringLiteral("(%1 IS NULL OR %2 NOT IN (%3))").arg(c, exact, marks);
            *binds << exactBinds;
        } else if (type == QLatin1String("text")) {
            *conds << QStringLiteral("(%1 IN (%2) AND %3 IN (%2))").arg(c, marks, exact);
            *binds << vs << exactBinds;
        } else {
            *conds << QStringLiteral("%1 IN (%2)").arg(c, marks);
            *binds << vs;
        }
        return true;
    }
    // A long list (a folder of 100,000 files): a temporary table, filled in batches, keyed by SHA-256 of the value.
    const QString tmp = QStringLiteral("nucleo_list_%1").arg(++m_temporaryCount);
    if (!exec(QStringLiteral("CREATE TEMPORARY TABLE %1 (h BINARY(32) NOT NULL PRIMARY KEY, v LONGBLOB NOT NULL)").arg(q(tmp)), {}, nullptr, error))
        return false;
    m_temporary << tmp;
    QVariantList batch;
    qint64 bytes = 0;
    auto insert = [&]() {
        if (batch.isEmpty()) return true;
        const QString rows = QStringList(batch.size() / 2, QStringLiteral("(?,?)")).join(QLatin1Char(','));
        const bool ok = exec(QStringLiteral("INSERT IGNORE INTO %1 (h, v) VALUES %2").arg(q(tmp), rows), batch, nullptr, error);
        batch.clear();
        bytes = 0;
        return ok;
    };
    for (const QVariant &v : std::as_const(vs)) {
        const QByteArray text = textOf(v);
        batch << sha256(text) << text;
        bytes += text.size() + 40;
        if (batch.size() >= 2 * kMaxBatchRows || bytes >= kMaxBatchBytes)
            if (!insert()) return false;
    }
    if (!insert()) return false;
    const QString found = QStringLiteral("EXISTS (SELECT 1 FROM %1 l WHERE l.h = UNHEX(SHA2(%2, 256)) AND l.v = %3)").arg(q(tmp), c, exact);
    *conds << (negate ? QStringLiteral("(%1 IS NULL OR NOT %2)").arg(c, found) : found);
    return true;
}

bool TableSession::where(const AppTable &t, const QJsonObject &w, QString *sql, QVariantList *binds, QString *error)
{
    QStringList conds;
    QHash<QString, QVariant> equal;
    for (auto it = w.begin(); it != w.end(); ++it) {
        const QString col = it.key();
        if (typeOf(t, col).isEmpty()) {
            if (error) *error = QStringLiteral("%1: where column %2 is not declared").arg(t.name, col);
            return false;
        }
        const QJsonValue spec = it.value();
        if (spec.isObject() && !isRef(spec) && !isNow(spec) && !isUser(spec)) {
            const QJsonObject o = spec.toObject();
            if (o.size() != 1) {
                if (error) *error = QStringLiteral("%1.%2: one operator per column (ne, lt, le, gt, ge, in, not_in, in_table, not_in_table, is_null, after)").arg(t.name, col);
                return false;
            }
            const QString op = o.begin().key();
            const QJsonValue arg = o.begin().value();
            static const QHash<QString, QString> cmp{{QStringLiteral("ne"), QStringLiteral("<>")}, {QStringLiteral("lt"), QStringLiteral("<")},
                                                     {QStringLiteral("le"), QStringLiteral("<=")}, {QStringLiteral("gt"), QStringLiteral(">")},
                                                     {QStringLiteral("ge"), QStringLiteral(">=")}};
            if (cmp.contains(op)) {
                QVariant v;
                if (!value(t, col, arg, &v, error)) return false;
                if (v.isNull()) {
                    if (error) *error = QStringLiteral("%1.%2: %3 null compares nothing (use {\"is_null\": ...})").arg(t.name, col, op);
                    return false;
                }
                const bool text = typeOf(t, col) == QLatin1String("text");
                conds << QStringLiteral("%1 %2 %3").arg(text ? QStringLiteral("CAST(%1 AS BINARY)").arg(q(col)) : q(col), cmp.value(op),
                                                        text ? QStringLiteral("CAST(? AS BINARY)") : QStringLiteral("?"));
                *binds << v;
            } else if (op == QLatin1String("in_table") || op == QLatin1String("not_in_table")) {
                // A sub-select in the same target: e.g. the files of the directories of some datasets.
                const QJsonObject sub = arg.toObject();
                const AppTable *t2 = table(sub.value("table").toString(), error);
                if (!t2) return false;
                if (!t2->read) {
                    if (error) *error = QStringLiteral("%1.%2: %3 is not declared \"read\": true").arg(t.name, col, t2->name);
                    return false;
                }
                const QString subCol = sub.value("column").toString();
                if (typeOf(*t2, subCol).isEmpty()) {
                    if (error) *error = QStringLiteral("%1.%2: %3.%4 is not declared").arg(t.name, col, t2->name, subCol);
                    return false;
                }
                QString subCond;
                QVariantList subBinds;
                if (!where(*t2, sub.value("where").toObject(), &subCond, &subBinds, error)) return false;
                const QString select = QStringLiteral("SELECT %1 FROM %2 WHERE %1 IS NOT NULL%3")
                                           .arg(q(t2->table) + QLatin1Char('.') + q(subCol), q(t2->table),
                                                subCond.isEmpty() ? QString() : QStringLiteral(" AND ") + subCond);
                const QString c = q(t.table) + QLatin1Char('.') + q(col);
                conds << (op == QLatin1String("in_table") ? QStringLiteral("%1 IN (%2)").arg(c, select)
                                                          : QStringLiteral("(%1 IS NULL OR %1 NOT IN (%2))").arg(c, select));
                *binds << subBinds;
            } else if (op == QLatin1String("after")) {
                // Set and later than another column (or that one not set): e.g. a rescan asked after the last scan started.
                const QString other = arg.toString();
                if (typeOf(t, other).isEmpty()) {
                    if (error) *error = QStringLiteral("%1.%2: after: %3 is not declared").arg(t.name, col, other);
                    return false;
                }
                conds << QStringLiteral("(%1 IS NOT NULL AND (%2 IS NULL OR %1 > %2))").arg(q(col), q(other));
            } else if (op == QLatin1String("is_null")) {
                conds << q(col) + (arg.toBool() ? QStringLiteral(" IS NULL") : QStringLiteral(" IS NOT NULL"));
            } else if (op == QLatin1String("in") || op == QLatin1String("not_in")) {
                if (!arg.isArray()) {
                    if (error) *error = QStringLiteral("%1.%2: %3 takes a list").arg(t.name, col, op);
                    return false;
                }
                if (!listCondition(t, col, arg.toArray(), op == QLatin1String("not_in"), &conds, binds, error)) return false;
            } else {
                if (error) *error = QStringLiteral("%1.%2: unknown operator %3").arg(t.name, col, op);
                return false;
            }
            continue;
        }
        QVariant v;
        if (!value(t, col, spec, &v, error)) return false;
        equality(t, col, v, &conds, binds);
        equal.insert(col, v);
    }
    QStringList hashConds;
    QVariantList hashBinds;
    hashedConditions(t, equal, &hashConds, &hashBinds);
    conds = hashConds + conds;
    *binds = hashBinds + *binds;
    *sql = conds.join(QStringLiteral(" AND "));
    return true;
}

bool TableSession::resolveRef(const QJsonObject &ref, QVariant *id, QString *error)
{
    const AppTable *t = table(ref.value("table").toString(), error);
    if (!t) return false;
    if (t->idColumn.isEmpty()) {
        if (error) *error = QStringLiteral("$ref to %1: the table declares no \"id\"").arg(t->name);
        return false;
    }
    const QJsonObject key = ref.value("key").toObject();
    QStringList given = key.keys(), wanted = t->key;
    std::sort(given.begin(), given.end());
    std::sort(wanted.begin(), wanted.end());
    if (given != wanted) {
        if (error) *error = QStringLiteral("$ref to %1: \"key\" must give exactly %2").arg(t->name, t->key.join(QStringLiteral(", ")));
        return false;
    }
    QHash<QString, QVariant> values;
    QByteArray cacheKey = t->name.toUtf8();
    for (const QString &c : std::as_const(given)) {
        QVariant v;
        if (!value(*t, c, key.value(c), &v, error)) return false;
        values.insert(c, v);
        cacheKey += '\x1f' + c.toUtf8() + '=' + (v.isNull() ? QByteArray("\x01null") : textOf(v));
    }
    const auto hit = m_refCache.constFind(QString::fromUtf8(cacheKey.toBase64()));
    if (hit != m_refCache.cend()) { *id = *hit; return true; }
    // Rows waiting in the batch may be the one asked for.
    if (!flush(error)) return false;
    QStringList conds;
    QVariantList binds;
    hashedConditions(*t, values, &conds, &binds);
    for (const QString &c : std::as_const(given)) equality(*t, c, values.value(c), &conds, &binds);
    QSqlQuery query(QSqlDatabase::database(m_connection, false));
    const QString sql = QStringLiteral("SELECT %1 FROM %2 WHERE %3 LIMIT 2").arg(q(t->idColumn), q(t->table), conds.join(QStringLiteral(" AND ")));
    query.prepare(sql);
    for (int i = 0; i < binds.size(); ++i) query.bindValue(i, binds.at(i));
    if (!query.exec()) {
        noteError(query.lastError());
        if (error) *error = QStringLiteral("$ref to %1: %2").arg(t->name, query.lastError().text());
        return false;
    }
    if (!query.next()) {
        if (error) *error = QStringLiteral("$ref to %1: no row with %2").arg(t->name, QString::fromUtf8(QJsonDocument(key).toJson(QJsonDocument::Compact)));
        return false;
    }
    const QVariant found = QVariant::fromValue<qlonglong>(query.value(0).toLongLong());
    if (query.next()) {
        if (error) *error = QStringLiteral("$ref to %1: more than one row with %2").arg(t->name, QString::fromUtf8(QJsonDocument(key).toJson(QJsonDocument::Compact)));
        return false;
    }
    m_refCache.insert(QString::fromUtf8(cacheKey.toBase64()), found);
    *id = found;
    return true;
}

bool TableSession::flush(QString *error)
{
    if (!m_pending.table) return true;
    const Pending p = m_pending;
    m_pending = Pending();
    const AppTable &t = *p.table;
    QStringList cols, change;
    for (const QString &c : p.columns) {
        cols << q(c);
        if (t.mayChange(c)) change << QStringLiteral("%1 = VALUES(%1)").arg(q(c));
    }
    // A row whose key exists and that changes nothing: the key is set to itself (not INSERT IGNORE, which hides other errors).
    if (change.isEmpty()) change << QStringLiteral("%1 = %1").arg(q(t.key.first()));
    const QString one = QLatin1Char('(') + QStringList(p.columns.size(), QStringLiteral("?")).join(QLatin1Char(',')) + QLatin1Char(')');
    const QString sql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3 ON DUPLICATE KEY UPDATE %4")
                            .arg(q(t.table), cols.join(QLatin1Char(',')), QStringList(p.rows, one).join(QLatin1Char(',')), change.join(QStringLiteral(", ")));
    QString e;
    if (!exec(sql, p.binds, nullptr, &e)) {
        if (error) *error = QStringLiteral("upsert into %1 (%2 rows): %3").arg(t.name).arg(p.rows).arg(e);
        return false;
    }
    m_upserted += p.rows;
    return true;
}

bool TableSession::apply(const QJsonObject &line, QString *error)
{
    const QString op = line.value("op").toString();
    const AppTable *t = table(line.value("table").toString(), error);
    if (!t) return false;
    if (op == QLatin1String("upsert")) {
        if (t->write != QLatin1String("upsert")) {
            if (error) *error = QStringLiteral("%1 is not declared \"write\": \"upsert\"").arg(t->name);
            return false;
        }
        const QJsonObject row = line.value("row").toObject();
        QStringList cols;
        QVariantList binds;
        qint64 bytes = 0;
        for (auto it = row.begin(); it != row.end(); ++it) { // sorted by column name
            if (t->isHashed(it.key())) {
                if (error) *error = QStringLiteral("%1.%2 is generated: never written").arg(t->name, it.key());
                return false;
            }
            if (!userColumnOk(*t, it.key(), it.value(), error)) return false;
            QVariant v;
            if (!value(*t, it.key(), it.value(), &v, error)) return false;
            cols << it.key();
            binds << v;
            bytes += sizeOf(v);
        }
        for (const QString &k : t->key)
            if (!row.contains(k)) {
                if (error) *error = QStringLiteral("upsert into %1: key column %2 is missing").arg(t->name, k);
                return false;
            }
        if (m_pending.table && (m_pending.table != t || m_pending.columns != cols))
            if (!flush(error)) return false;
        if (!m_pending.table) { m_pending.table = t; m_pending.columns = cols; }
        m_pending.binds << binds;
        m_pending.rows++;
        m_pending.bytes += bytes;
        if (m_pending.rows >= std::min(kMaxBatchRows, kMaxPlaceholders / int(cols.size())) || m_pending.bytes >= kMaxBatchBytes)
            return flush(error);
        return true;
    }
    if (op == QLatin1String("update")) {
        if (t->write == QLatin1String("none")) {
            if (error) *error = QStringLiteral("%1 is not declared for writing").arg(t->name);
            return false;
        }
        const QJsonObject set = line.value("set").toObject(), w = line.value("where").toObject();
        if (set.isEmpty() || w.isEmpty()) {
            if (error) *error = QStringLiteral("update of %1 needs \"set\" and \"where\" (never every row)").arg(t->name);
            return false;
        }
        if (!flush(error)) return false;
        QStringList sets;
        QVariantList binds;
        for (auto it = set.begin(); it != set.end(); ++it) {
            if (!userColumnOk(*t, it.key(), it.value(), error)) return false;
            if (!t->mayChange(it.key())) {
                if (error) *error = QStringLiteral("%1.%2 may not be changed (key, insert_only, generated, or not in update_columns)").arg(t->name, it.key());
                return false;
            }
            QVariant v;
            if (!value(*t, it.key(), it.value(), &v, error)) return false;
            sets << q(it.key()) + QStringLiteral(" = ?");
            binds << v;
        }
        QString cond;
        QVariantList whereBinds;
        const bool ok = where(*t, w, &cond, &whereBinds, error);
        qint64 affected = 0;
        QString e;
        const bool done = ok && exec(QStringLiteral("UPDATE %1 SET %2 WHERE %3").arg(q(t->table), sets.join(QStringLiteral(", ")), cond),
                                     binds + whereBinds, &affected, &e);
        dropTemporary();
        if (!ok) return false;
        if (!done) {
            if (error) *error = QStringLiteral("update of %1: %2").arg(t->name, e);
            return false;
        }
        m_updated += std::max<qint64>(0, affected);
        return true;
    }
    if (error) *error = QStringLiteral("unknown op \"%1\" (upsert, update, commit)").arg(op);
    return false;
}

bool TableSession::readRows(const AppTable &t, const QStringList &columns, const QJsonObject &w,
                            const std::function<bool(const QJsonObject &, QString *)> &sink, QString *error)
{
    QStringList select;
    for (const QString &c : columns)
        select << (typeOf(t, c) == QLatin1String("datetime") ? QStringLiteral("DATE_FORMAT(%1, '%Y-%m-%dT%H:%i:%s.%fZ')").arg(q(c)) : q(c));
    QString cond;
    QVariantList binds;
    if (!w.isEmpty() && !where(t, w, &cond, &binds, error)) { dropTemporary(); return false; }
    const QString sql = QStringLiteral("SELECT %1 FROM %2%3").arg(select.join(QStringLiteral(", ")), q(t.table),
                                                                  cond.isEmpty() ? QString() : QStringLiteral(" WHERE ") + cond);
    bool ok = true;
    {
        QSqlQuery query(QSqlDatabase::database(m_connection, false));
        query.setForwardOnly(true);
        ok = query.prepare(sql);
        for (int i = 0; ok && i < binds.size(); ++i) query.bindValue(i, binds.at(i));
        if (ok) ok = query.exec();
        if (!ok) {
            noteError(query.lastError());
            if (error) *error = QStringLiteral("read %1: %2").arg(t.name, query.lastError().text());
        }
        while (ok && query.next()) {
            QJsonObject row;
            for (int i = 0; i < columns.size(); ++i) {
                const QVariant v = query.value(i);
                const QString type = typeOf(t, columns.at(i));
                QJsonValue j;
                if (v.isNull()) j = QJsonValue::Null;
                else if (type == QLatin1String("integer")) j = QJsonValue(qint64(v.toLongLong()));
                else if (type == QLatin1String("real")) j = v.toDouble();
                else if (type == QLatin1String("bool")) j = v.toLongLong() != 0;
                else if (type == QLatin1String("json")) {
                    QJsonParseError pe;
                    const QJsonDocument d = QJsonDocument::fromJson("[" + v.toString().toUtf8() + "]", &pe);
                    if (pe.error != QJsonParseError::NoError) {
                        ok = false;
                        if (error) *error = QStringLiteral("read %1: %2 holds no valid JSON").arg(t.name, columns.at(i));
                        break;
                    }
                    j = d.array().first();
                } else j = v.toString();
                row.insert(columns.at(i), j);
            }
            if (ok) ok = sink(row, error);
        }
        if (ok && query.lastError().isValid()) {
            ok = false;
            noteError(query.lastError());
            if (error) *error = QStringLiteral("read %1: %2").arg(t.name, query.lastError().text());
        }
    }
    dropTemporary();
    return ok;
}

bool TableSession::readInput(const AppTable &t, const QStringList &columns, const QJsonObject &w, const QString &outPath, qint64 maxBytes,
                             qint64 *rows, QString *error)
{
    const QString part = outPath + QStringLiteral(".part");
    QFile out(part);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("cannot write %1: %2").arg(part, out.errorString());
        return false;
    }
    qint64 n = 0;
    bool ok = readRows(t, columns, w, [&](const QJsonObject &row, QString *e) {
        const QByteArray line = QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n';
        if (out.write(line) != line.size()) {
            if (e) *e = QStringLiteral("cannot write %1: %2").arg(part, out.errorString());
            return false;
        }
        if (out.size() > maxBytes) {
            if (e) *e = QStringLiteral("read %1: more than %2 MiB ([tables] input_max_mb)").arg(t.name).arg(maxBytes / (1024 * 1024));
            return false;
        }
        ++n;
        return true;
    }, error);
    out.close();
    if (ok) {
        QFile::remove(outPath);
        ok = QFile::rename(part, outPath);
        if (!ok && error) *error = QStringLiteral("cannot rename %1").arg(part);
    }
    if (!ok) QFile::remove(part);
    if (ok && rows) *rows = n;
    return ok;
}

bool TableSession::selectRows(const AppTable &t, const QStringList &columns, const QJsonObject &w, qint64 maxBytes, QJsonArray *out,
                              QString *error)
{
    qint64 bytes = 0;
    return readRows(t, columns, w, [&](const QJsonObject &row, QString *e) {
        bytes += QJsonDocument(row).toJson(QJsonDocument::Compact).size();
        if (bytes > maxBytes) {
            if (e) *e = QStringLiteral("read %1: more than %2 MiB").arg(t.name).arg(maxBytes / (1024 * 1024));
            return false;
        }
        out->append(row);
        return true;
    }, error);
}

namespace {
QJsonValue substitute(const QJsonValue &v, const TableInputsRequest &r)
{
    if (v.isString()) {
        const QString s = v.toString();
        if (s == QLatin1String("${user}")) return r.user;
        if (s == QLatin1String("${project}")) return r.project;
        if (s == QLatin1String("${job}")) return r.job;
        if (s.startsWith(QLatin1String("${param:")) && s.endsWith(QLatin1Char('}')))
            return r.params.value(s.mid(8, s.size() - 9));
        if (s.startsWith(QLatin1String("${arg:")) && s.endsWith(QLatin1Char('}')))
            return r.args.value(s.mid(6, s.size() - 7));
        return v;
    }
    if (v.isArray()) {
        QJsonArray a;
        for (const auto &x : v.toArray()) a.append(substitute(x, r));
        return a;
    }
    if (v.isObject()) {
        QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) it.value() = substitute(it.value(), r);
        return o;
    }
    return v;
}
}

TablesOutcome readTableInputs(const TableInputsRequest &r)
{
    TablesOutcome out;
    QHash<QString, std::shared_ptr<TableSession>> sessions;
    for (const auto &v : r.inputs) {
        const QJsonObject in = v.toObject();
        const QString name = in.value("table").toString();
        const AppTable *t = nullptr;
        for (const AppTable &x : r.tables)
            if (x.name == name) t = &x;
        if (!t) { out.error = QStringLiteral("table_inputs: %1 is not an app table").arg(name); return out; }
        const QString problem = tableTargetProblem(r.config, r.app, t->target, r.user);
        if (!problem.isEmpty()) { out.error = problem; return out; }
        auto &s = sessions[t->target];
        if (!s) {
            s = std::make_shared<TableSession>(r.config.tableTargets.value(t->target), r.tables);
            s->setUser(r.user);
            if (!s->open(&out.error)) { out.connectionError = s->connectionError(); return out; }
        }
        QStringList columns;
        for (const auto &c : in.value("columns").toArray()) columns << c.toString();
        const QJsonObject where = substitute(in.value("where").toObject(), r).toObject();
        qint64 rows = 0;
        const QString path = r.jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTableInputPrefix) + name + QStringLiteral(".jsonl");
        if (!s->readInput(*t, columns, where, path, r.config.tableInputMaxMb * 1024 * 1024, &rows, &out.error)) {
            out.connectionError = s->connectionError();
            return out;
        }
    }
    return out;
}

TablesOutcome readQuickInputs(const TableInputsRequest &r, QJsonObject *rows)
{
    TablesOutcome out;
    QHash<QString, std::shared_ptr<TableSession>> sessions;
    for (const auto &v : r.inputs) {
        const QJsonObject in = v.toObject();
        const QString name = in.value("table").toString();
        const AppTable *t = nullptr;
        for (const AppTable &x : r.tables)
            if (x.name == name) t = &x;
        if (!t) { out.error = QStringLiteral("quick_table_inputs: %1 is not an app table").arg(name); return out; }
        const QString problem = tableTargetProblem(r.config, r.app, t->target, r.user);
        if (!problem.isEmpty()) { out.error = problem; return out; }
        auto &s = sessions[t->target];
        if (!s) {
            s = std::make_shared<TableSession>(r.config.tableTargets.value(t->target), r.tables);
            s->setUser(r.user);
            if (!s->open(&out.error)) { out.connectionError = s->connectionError(); return out; }
        }
        QStringList columns;
        for (const auto &c : in.value("columns").toArray()) columns << c.toString();
        QJsonObject where = in.value("where").toObject();
        // A Nucleo admin (namlb, who may view as any user) gets every row: conditions on "${user}" are dropped.
        if (r.admin && in.value("admin_sees_all").toBool())
            for (const QString &k : where.keys())
                if (where.value(k) == QLatin1String("${user}")) where.remove(k);
        where = substitute(where, r).toObject();
        QJsonArray got;
        if (!s->selectRows(*t, columns, where, r.config.tableInputMaxMb * 1024 * 1024, &got, &out.error)) {
            out.connectionError = s->connectionError();
            return out;
        }
        rows->insert(in.value("as").toString(t->name), got);
    }
    return out;
}

TablesOutcome applyQuickWrites(const QString &app, const QString &user, const QList<AppTable> &tables, const Config &config,
                               const QJsonArray &ops)
{
    TablesOutcome out;
    QHash<QString, std::shared_ptr<TableSession>> sessions;
    QString error;
    for (const auto &v : ops) {
        const QJsonObject op = v.toObject();
        const AppTable *t = nullptr;
        for (const AppTable &x : tables)
            if (x.name == op.value("table").toString()) t = &x;
        if (!t) { error = QStringLiteral("%1 is not an app table of %2").arg(op.value("table").toString(), app); break; }
        if (!sessions.contains(t->target)) {
            const QString problem = tableTargetProblem(config, app, t->target, user);
            if (!problem.isEmpty()) { error = problem; break; }
        }
        auto &s = sessions[t->target];
        if (!s) {
            s = std::make_shared<TableSession>(config.tableTargets.value(t->target), tables);
            s->setUser(user);
            if (!s->open(&error)) { out.connectionError = s->connectionError(); break; }
        }
        if (!s->begin(&error) || !s->apply(op, &error)) { out.connectionError = s->connectionError(); break; }
    }
    // All or nothing (per target): one transaction each.
    for (auto &s : sessions)
        if (error.isEmpty() && !s->commit(&error)) out.connectionError = s->connectionError();
    if (!error.isEmpty()) for (auto &s : sessions) s->rollback();
    qint64 u = 0, d = 0;
    for (auto &s : sessions) { u += s->upserted(); d += s->updated(); }
    out.error = error;
    out.offset = u + d;
    return out;
}

TablesOutcome readTableNow(const TableReadNow &r)
{
    TablesOutcome out;
    const QString reply = r.jobDir + QStringLiteral("/table_reply_%1").arg(r.number);
    QJsonObject req;
    QString error;
    const AppTable *t = nullptr;
    if (!readJsonObject(r.jobDir + QStringLiteral("/table_request_%1.json").arg(r.number), &req, &error)) {
        out.error = error;
    } else {
        for (const AppTable &x : r.tables)
            if (x.name == req.value("table").toString()) t = &x;
        QStringList columns;
        for (const auto &c : req.value("columns").toArray()) columns << c.toString();
        if (!t) out.error = QStringLiteral("%1 is not an app table").arg(req.value("table").toString());
        else if (!t->read) out.error = QStringLiteral("%1 is not declared \"read\": true").arg(t->name);
        else if (columns.isEmpty()) out.error = QStringLiteral("no columns asked");
        else {
            for (const QString &c : std::as_const(columns))
                if (!t->hasColumn(c) && c != t->idColumn) out.error = QStringLiteral("%1.%2 is not declared").arg(t->name, c);
        }
        if (out.error.isEmpty()) out.error = tableTargetProblem(r.config, r.app, t->target, r.user);
        if (out.error.isEmpty()) {
            TableSession s(r.config.tableTargets.value(t->target), r.tables);
            s.setUser(r.user);
            qint64 rows = 0;
            if (!s.open(&out.error) || !s.readInput(*t, columns, req.value("where").toObject(), reply + QStringLiteral(".jsonl"),
                                                     r.config.tableInputMaxMb * 1024 * 1024, &rows, &out.error))
                out.connectionError = s.connectionError();
            else
                out.offset = rows;
        }
    }
    // The task waits for this file: written last, after the rows.
    writeJsonAtomic(reply + QStringLiteral(".json"),
                    out.error.isEmpty() ? QJsonObject{{"ok", true}, {"rows", double(out.offset)}, {"time", isoNow()}}
                                        : QJsonObject{{"ok", false}, {"error", out.error}, {"time", isoNow()}},
                    nullptr);
    return out;
}

TablesOutcome applyTables(const TablesApply &r)
{
    TablesOutcome out;
    const QString statePath = r.jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTablesState);
    QJsonObject state;
    readJsonObject(statePath, &state, nullptr);
    qint64 offset = qint64(state.value("offset").toDouble());
    qint64 commits = qint64(state.value("commits").toDouble()), upserted = qint64(state.value("upserted").toDouble()),
           updated = qint64(state.value("updated").toDouble());
    out.offset = offset;
    QFile f;
    const bool tablesOpen = openForRead(r.jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTables), &f, nullptr);
    auto writeState = [&](const QString &error, qint64 dropped) {
        QJsonObject s{{"offset", double(offset)}, {"commits", double(commits)}, {"upserted", double(upserted)},
                      {"updated", double(updated)}, {"time", isoNow()}, {"error", error.isEmpty() ? QJsonValue() : QJsonValue(error)}};
        if (r.final) s.insert("final", true);
        if (dropped > 0) s.insert("dropped_bytes", double(dropped)); // lines after the last commit of a job that did not succeed
        writeJsonAtomic(statePath, s, nullptr);
    };
    if (!tablesOpen) {
        if (r.final && !state.isEmpty()) writeState(QString(), 0);
        return out;
    }
    if (!f.seek(offset)) { out.error = QStringLiteral("tables.jsonl is shorter than its applied offset %1").arg(offset); return out; }
    // First pass: where the last commit line and the last complete line end.
    qint64 lastCommit = offset, lastComplete = offset;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine();
        if (!line.endsWith('\n')) break; // being written
        lastComplete = f.pos();
        if (line.trimmed() == "{\"op\":\"commit\"}") lastCommit = f.pos();
    }
    const qint64 end = r.includeTail ? lastComplete : lastCommit;
    const qint64 dropped = r.final ? f.size() - end : 0;
    if (end <= offset) {
        if (r.final) writeState(QString(), dropped);
        return out;
    }
    f.seek(offset);
    QHash<QString, std::shared_ptr<TableSession>> sessions;
    auto rollbackAll = [&] { for (auto &s : sessions) s->rollback(); };
    auto commitAll = [&](QString *error) {
        for (auto &s : sessions)
            if (!s->commit(error)) { out.connectionError = s->connectionError(); return false; }
        return true;
    };
    auto counted = [&] {
        qint64 u = 0, d = 0;
        for (auto &s : sessions) { u += s->upserted(); d += s->updated(); }
        return std::make_pair(u, d);
    };
    const auto base = std::make_pair(upserted, updated);
    qint64 lastWrite = 0;
    QString error;
    while (f.pos() < end) {
        const QByteArray raw = f.readLine();
        if (raw.trimmed().isEmpty()) continue;
        QJsonParseError pe;
        const QJsonObject line = QJsonDocument::fromJson(raw, &pe).object();
        if (pe.error != QJsonParseError::NoError) { error = QStringLiteral("tables.jsonl at byte %1: %2").arg(f.pos() - raw.size()).arg(pe.errorString()); break; }
        if (line.value("op").toString() == QLatin1String("commit")) {
            if (!commitAll(&error)) break;
            offset = f.pos();
            commits++;
            const auto c = counted();
            upserted = base.first + c.first;
            updated = base.second + c.second;
            if (QDateTime::currentMSecsSinceEpoch() - lastWrite > 1000) { writeState(QString(), 0); lastWrite = QDateTime::currentMSecsSinceEpoch(); }
            continue;
        }
        const QString tableName = line.value("table").toString();
        const AppTable *t = nullptr;
        for (const AppTable &x : r.tables)
            if (x.name == tableName) t = &x;
        if (!t) { error = QStringLiteral("tables.jsonl: %1 is not an app table of %2").arg(tableName, r.app); break; }
        if (!sessions.contains(t->target)) {
            // Checked before the session is added: the error path rolls back every session in the map.
            const QString problem = tableTargetProblem(r.config, r.app, t->target, r.user);
            if (!problem.isEmpty()) { error = problem; break; }
        }
        auto &s = sessions[t->target];
        if (!s) {
            s = std::make_shared<TableSession>(r.config.tableTargets.value(t->target), r.tables);
            s->setUser(r.user);
            if (!s->open(&error)) { out.connectionError = s->connectionError(); break; }
        }
        if (!s->begin(&error) || !s->apply(line, &error)) { out.connectionError = s->connectionError(); break; }
    }
    if (error.isEmpty() && f.pos() >= end && end > offset) { // the tail of a job that succeeded
        if (commitAll(&error)) {
            offset = end;
            const auto c = counted();
            upserted = base.first + c.first;
            updated = base.second + c.second;
        }
    }
    if (!error.isEmpty()) rollbackAll();
    out.error = error;
    out.offset = offset;
    writeState(error, error.isEmpty() ? dropped : 0);
    return out;
}

}
