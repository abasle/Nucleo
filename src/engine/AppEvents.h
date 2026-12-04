#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <functional>
#include <memory>

namespace nucleo {

// Per-app event stream for screens (docs/ui-screens.md §5.3): the "events" of actions' answers, and job changes.
// A long-poll with a sequence number to resume from, as an instrument's stream. In memory: a restart changes the
// epoch, and pages then read everything again. A job entry is shown only to the job's user; an app event names
// nothing of a user's data and is shown to everyone who reads the app's events.
class AppEvents : public QObject {
    Q_OBJECT
public:
    explicit AppEvents(QObject *parent = nullptr);
    using Done = std::function<void(const QJsonObject &)>;

    // type "event" (data {"name"}) or "job" (data {"project", "job", "task", "state"}); user empty: everyone.
    void publish(const QString &app, const QString &type, const QString &user, const QJsonObject &data);
    // Entries with seq > after visible to user, at most limit; held up to waitS (max 30) when there are none.
    void read(const QString &app, const QString &user, qint64 after, int waitS, int limit, Done done);
    QString epoch() const { return m_epoch; }

private:
    struct Entry { qint64 seq; QString time; QString type; QString user; QJsonObject data; };
    struct Waiter { QString app; QString user; qint64 after = 0; int limit = 500; Done done; QTimer *timer = nullptr; };
    QJsonObject answer(const QString &app, const QString &user, qint64 after, int limit) const;
    static bool visible(const Entry &e, const QString &user) { return e.user.isEmpty() || e.user == user; }

    QString m_epoch;
    qint64 m_nextSeq = 1;
    QHash<QString, QList<Entry>> m_entries; // per app, oldest first, at most kKeep
    QList<std::shared_ptr<Waiter>> m_waiters;
};

}
