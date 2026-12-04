#include "AppEvents.h"

#include "nucleo/core/Time.h"

#include <QUuid>
#include <algorithm>

namespace nucleo {

namespace { constexpr int kKeep = 10000; }

AppEvents::AppEvents(QObject *parent) : QObject(parent), m_epoch(QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

void AppEvents::publish(const QString &app, const QString &type, const QString &user, const QJsonObject &data)
{
    QList<Entry> &list = m_entries[app];
    list.append({m_nextSeq++, isoNow(), type, user, data});
    if (list.size() > kKeep) list.erase(list.begin(), list.begin() + (list.size() - kKeep));
    const Entry &e = list.last();
    const auto waiters = m_waiters;
    for (const auto &w : waiters) {
        if (w->app != app || !visible(e, w->user)) continue;
        m_waiters.removeOne(w);
        w->timer->stop();
        w->timer->deleteLater();
        w->done(answer(w->app, w->user, w->after, w->limit));
    }
}

QJsonObject AppEvents::answer(const QString &app, const QString &user, qint64 after, int limit) const
{
    const QList<Entry> &list = m_entries.value(app);
    QJsonArray out;
    for (const Entry &e : list) {
        if (e.seq <= after || !visible(e, user)) continue;
        out.append(QJsonObject{{"seq", double(e.seq)}, {"time", e.time}, {"type", e.type}, {"data", e.data}});
        if (out.size() >= limit) break;
    }
    const qint64 oldest = list.isEmpty() ? m_nextSeq : list.first().seq;
    return {{"epoch", m_epoch}, {"last_seq", double(m_nextSeq - 1)}, {"gap", after > 0 && after < oldest - 1}, {"entries", out}};
}

void AppEvents::read(const QString &app, const QString &user, qint64 after, int waitS, int limit, Done done)
{
    limit = std::clamp(limit, 1, 5000);
    const QJsonObject now = answer(app, user, std::max<qint64>(after, 0), limit);
    if (!now.value("entries").toArray().isEmpty() || waitS <= 0 || after > m_nextSeq - 1) {
        done(now);
        return;
    }
    auto w = std::make_shared<Waiter>();
    w->app = app;
    w->user = user;
    w->after = after;
    w->limit = limit;
    w->done = std::move(done);
    w->timer = new QTimer(this);
    w->timer->setSingleShot(true);
    std::weak_ptr<Waiter> weak = w;
    connect(w->timer, &QTimer::timeout, this, [this, weak] {
        auto w = weak.lock();
        if (!w) return;
        m_waiters.removeOne(w);
        w->timer->deleteLater();
        w->done(answer(w->app, w->user, w->after, w->limit));
    });
    w->timer->start(std::min(waitS, 30) * 1000);
    m_waiters << w;
}

}
