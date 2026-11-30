#include "nucleo/core/AppTable.h"

#include <QJsonArray>
#include <QRegularExpression>

namespace nucleo {

namespace {
// Table and column names go into SQL text: plain identifiers only.
bool identifier(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    return re.match(s).hasMatch();
}
QStringList strings(const QJsonValue &v)
{
    QStringList out;
    for (const auto &x : v.toArray()) out << x.toString();
    return out;
}
}

const QStringList &AppTable::typeNames()
{
    static const QStringList t{QStringLiteral("text"), QStringLiteral("integer"), QStringLiteral("real"), QStringLiteral("bool"),
                               QStringLiteral("datetime"), QStringLiteral("json")};
    return t;
}

bool AppTable::isHashed(const QString &c) const
{
    for (const Hashed &h : hashed)
        if (h.column == c) return true;
    return false;
}

bool AppTable::mayChange(const QString &c) const
{
    if (key.contains(c) || insertOnly.contains(c) || isHashed(c) || c == idColumn) return false;
    return updateColumns.isEmpty() || updateColumns.contains(c);
}

bool AppTable::fromJson(const QJsonObject &o, AppTable *out, QString *error)
{
    AppTable t;
    t.name = o.value("name").toString();
    t.target = o.value("target").toString();
    t.table = o.value("table").toString();
    auto fail = [&](const QString &m) {
        if (error) *error = QStringLiteral("app_tables %1: %2").arg(t.name.isEmpty() ? QStringLiteral("(no name)") : t.name, m);
        return false;
    };
    if (!identifier(t.name)) return fail(QStringLiteral("\"name\" must be a plain identifier"));
    if (!identifier(t.target)) return fail(QStringLiteral("\"target\" must name a [table_target.<name>] of Nucleo's configuration"));
    if (!identifier(t.table)) return fail(QStringLiteral("\"table\" must be a plain identifier"));
    const QJsonObject cols = o.value("columns").toObject();
    if (cols.isEmpty()) return fail(QStringLiteral("\"columns\" is empty"));
    for (auto it = cols.begin(); it != cols.end(); ++it) {
        if (!identifier(it.key())) return fail(QStringLiteral("column \"%1\" is not a plain identifier").arg(it.key()));
        if (!typeNames().contains(it.value().toString()))
            return fail(QStringLiteral("column %1: type must be one of %2").arg(it.key(), typeNames().join(QStringLiteral(", "))));
        t.columns << it.key();
        t.types.insert(it.key(), it.value().toString());
    }
    t.key = strings(o.value("key"));
    t.idColumn = o.value("id").toString();
    t.insertOnly = strings(o.value("insert_only"));
    t.updateColumns = strings(o.value("update_columns"));
    t.userColumns = strings(o.value("user_columns"));
    t.read = o.value("read").toBool(false);
    t.write = o.value("write").toString(QStringLiteral("none"));
    if (t.write != QLatin1String("none") && t.write != QLatin1String("update") && t.write != QLatin1String("upsert"))
        return fail(QStringLiteral("\"write\" must be none, update or upsert"));
    if (!t.read && t.write == QLatin1String("none")) return fail(QStringLiteral("neither \"read\" nor \"write\": nothing to do"));
    if (t.key.isEmpty() && t.write != QLatin1String("none")) return fail(QStringLiteral("\"key\" is required to write"));
    for (const QString &c : t.key + t.insertOnly + t.updateColumns + t.userColumns)
        if (!t.hasColumn(c)) return fail(QStringLiteral("\"%1\" is not in \"columns\"").arg(c));
    for (const QString &c : t.userColumns)
        if (t.types.value(c) != QLatin1String("text")) return fail(QStringLiteral("user_columns: %1 must be text").arg(c));
    if (!t.idColumn.isEmpty() && !t.hasColumn(t.idColumn) && !identifier(t.idColumn))
        return fail(QStringLiteral("\"id\" must be a plain identifier"));
    const QJsonObject hashed = o.value("hashed_keys").toObject();
    for (auto it = hashed.begin(); it != hashed.end(); ++it) {
        Hashed h;
        h.column = it.key();
        if (!identifier(h.column)) return fail(QStringLiteral("hashed key \"%1\" is not a plain identifier").arg(h.column));
        if (t.hasColumn(h.column)) return fail(QStringLiteral("hashed key %1 is generated: leave it out of \"columns\"").arg(h.column));
        for (const auto &v : it.value().toObject().value("of").toArray()) {
            const QString c = v.isObject() ? v.toObject().value("column").toString() : v.toString();
            if (!t.hasColumn(c)) return fail(QStringLiteral("hashed key %1: \"%2\" is not in \"columns\"").arg(h.column, c));
            const QString type = t.types.value(c);
            if (type != QLatin1String("text") && type != QLatin1String("integer"))
                return fail(QStringLiteral("hashed key %1: %2 must be text or integer").arg(h.column, c));
            h.of << c;
            if (v.isObject() && v.toObject().contains("null_as")) h.nullAs.insert(c, v.toObject().value("null_as").toString());
        }
        if (h.of.isEmpty()) return fail(QStringLiteral("hashed key %1: \"of\" is empty").arg(h.column));
        t.hashed << h;
    }
    *out = t;
    return true;
}

}
