#pragma once
#include <QJsonObject>
#include <QHash>
#include <QList>
#include <QString>

namespace nucleo::agent {

// The agent's ordered queue of requests to Nucleo, kept on disk so that nothing is lost while Nucleo
// is unreachable or the program restarts. Item 0 may be in flight: it is never changed or removed
// except by popFront().
class Outbox {
public:
    struct Item {
        QString endpoint; // reply, events, state, log, lease
        QJsonObject body;
    };
    explicit Outbox(QString file) : m_file(std::move(file)) {}

    // Loads the saved queue; "state" and "lease" items of an earlier run are dropped (the program
    // sends fresh ones at start).
    bool load(QString *error);
    bool save(QString *error); // when changed since the last save (atomic)
    bool isDirty() const { return m_dirty; }

    void push(const Item &item);
    // "state" and "lease": one unsent item at most; a newer one replaces it in place.
    void coalesce(const Item &item, bool frontInFlight);
    bool isEmpty() const { return m_items.isEmpty(); }
    int size() const { return int(m_items.size()); }
    const Item &front() const { return m_items.first(); }
    void popFront();
    const QList<Item> &items() const { return m_items; }

    qint64 queuedLogLines() const;
    // Drops the oldest whole "log" batches (never item 0 when in flight) until at most maxLines
    // lines are queued. Returns the number of lines dropped.
    qint64 limitLogLines(qint64 maxLines, bool frontInFlight);

private:
    QString m_file;
    QList<Item> m_items;
    bool m_dirty = false;
};

// Command ids already received (docs/instrument-agent.md §7 rule 2), kept on disk until their
// deadline + 1 h (24 h when there is no deadline).
class HandledIds {
public:
    explicit HandledIds(QString file) : m_file(std::move(file)) {}
    bool load(QString *error);
    bool save(QString *error);
    bool contains(const QString &id) const { return m_keepUntil.contains(id); }
    void add(const QString &id, const QString &deadline);
    int size() const { return int(m_keepUntil.size()); }

private:
    void prune();
    QString m_file;
    QHash<QString, qint64> m_keepUntil; // ms since epoch
};

}
