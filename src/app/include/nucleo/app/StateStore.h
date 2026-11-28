#pragma once
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QStringList>
#include <QTimer>

// Typed instrument state with the time each value was read (docs/instrument-apps.md §6). A value not
// read again within its stale time reads as unknown (null). Keys are "<device>.<field>".
namespace nucleo::app {

struct Reading {
    QJsonValue value;  // null when unknown or stale
    QDateTime read;    // last read (UTC); invalid when never read
    QDateTime since;   // when the value last changed
    bool stale = true;
};

class StateStore : public QObject {
    Q_OBJECT
public:
    explicit StateStore(QObject *parent = nullptr);

    // type: int, number, bool, string, object, array; staleAfterMs: 0 for values that never go stale
    // (settings the program itself holds).
    void define(const QString &key, const QString &type, int staleAfterMs);
    // A value read from the device now (or at `read`). Refused (false) when the key is unknown or the type is wrong.
    bool set(const QString &key, const QJsonValue &value, const QDateTime &read = {});
    // The device could not be read: the value becomes unknown at once.
    void setUnknown(const QString &key);
    Reading get(const QString &key) const;
    QStringList keys() const { return m_order; }

    // {device: {field: {"value", "since", "stale"}}} — no read times, so that a value read again
    // unchanged does not change the snapshot (Nucleo stores every snapshot that differs).
    QJsonObject snapshot() const;
    // The same with "read" times, for local clients.
    QJsonObject detailed() const;

signals:
    // A value changed, became stale or became unknown (not emitted for an unchanged re-read).
    void changed(const QString &key);

private:
    struct Entry { QString type; int staleAfterMs = 0; QJsonValue value; QDateTime read, since; bool stale = true; };
    void checkStale();
    QJsonObject build(bool withRead) const;
    QHash<QString, Entry> m_entries;
    QStringList m_order;
    QTimer m_staleTimer;
};

}
