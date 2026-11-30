#pragma once
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace nucleo {

// One entry of a registration's "app_tables" (docs/app-tables.md): a table in a database target named in
// Nucleo's configuration. Tools programs never open it: they read table_input_<name>.jsonl, written by the
// service before the job starts, and write tables.jsonl, which the service applies (design §16 Q2).
struct AppTable {
    // A generated key column: UNHEX(SHA2(CONCAT(of[0], CHAR(0), of[1], ...), 256)), with IFNULL(col, nullAs)
    // for a column that has nullAs. Nucleo computes the same value to find rows through its index.
    struct Hashed {
        QString column;
        QStringList of;
        QHash<QString, QString> nullAs; // column -> replacement of NULL (IFNULL)
    };

    QString name;      // what tasks call it
    QString target;    // [table_target.<name>] in nucleo.conf
    QString table;     // the table in the target database
    QStringList columns;            // sorted by name
    QHash<QString, QString> types;  // column -> text | integer | real | bool | datetime | json
    QStringList key;        // natural key: a unique index (directly or through a hashed column)
    QString idColumn;       // AUTO_INCREMENT id, what a {"$ref"} resolves to
    QStringList insertOnly; // set when a row is inserted, never changed by an upsert
    QStringList updateColumns; // when not empty: the only columns an update or an upsert may change
    QStringList userColumns;   // written only as {"$user": true} (or null): the service's user, never a literal name
    bool read = false;      // table_inputs may read it
    QString write = QStringLiteral("none"); // none | update | upsert
    QList<Hashed> hashed;

    static const QStringList &typeNames();
    static bool fromJson(const QJsonObject &o, AppTable *out, QString *error);
    bool hasColumn(const QString &c) const { return types.contains(c); }
    bool isHashed(const QString &c) const;
    // May an update or the update part of an upsert change this column?
    bool mayChange(const QString &c) const;
};

}
