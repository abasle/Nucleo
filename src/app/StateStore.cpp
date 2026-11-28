#include "nucleo/app/StateStore.h"

#include <cmath>

namespace nucleo::app {

namespace {
bool typeOk(const QString &type, const QJsonValue &v)
{
    if (type == QLatin1String("int")) return v.isDouble() && std::floor(v.toDouble()) == v.toDouble();
    if (type == QLatin1String("number")) return v.isDouble() && std::isfinite(v.toDouble());
    if (type == QLatin1String("bool")) return v.isBool();
    if (type == QLatin1String("string")) return v.isString();
    if (type == QLatin1String("object")) return v.isObject();
    if (type == QLatin1String("array")) return v.isArray();
    return false;
}
QString iso(const QDateTime &t) { return t.isValid() ? t.toUTC().toString(Qt::ISODateWithMs) : QString(); }
}

StateStore::StateStore(QObject *parent) : QObject(parent)
{
    m_staleTimer.setInterval(500);
    connect(&m_staleTimer, &QTimer::timeout, this, &StateStore::checkStale);
    m_staleTimer.start();
}

void StateStore::define(const QString &key, const QString &type, int staleAfterMs)
{
    if (!m_entries.contains(key)) m_order << key;
    m_entries.insert(key, Entry{type, staleAfterMs, QJsonValue(), {}, {}, true});
}

bool StateStore::set(const QString &key, const QJsonValue &value, const QDateTime &read)
{
    auto it = m_entries.find(key);
    if (it == m_entries.end() || !typeOk(it->type, value)) return false;
    const QDateTime t = read.isValid() ? read.toUTC() : QDateTime::currentDateTimeUtc();
    const bool changedValue = it->stale || it->value != value;
    it->read = t;
    if (changedValue) {
        it->value = value;
        it->since = t;
        it->stale = false;
        emit changed(key);
    }
    return true;
}

void StateStore::setUnknown(const QString &key)
{
    auto it = m_entries.find(key);
    if (it == m_entries.end() || it->stale) return;
    it->stale = true;
    it->value = QJsonValue();
    it->since = QDateTime::currentDateTimeUtc();
    emit changed(key);
}

void StateStore::checkStale()
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (const QString &k : std::as_const(m_order)) {
        Entry &e = m_entries[k];
        if (e.stale || e.staleAfterMs <= 0 || !e.read.isValid()) continue;
        if (e.read.msecsTo(now) > e.staleAfterMs) {
            e.stale = true;
            e.value = QJsonValue();
            e.since = now;
            emit changed(k);
        }
    }
}

Reading StateStore::get(const QString &key) const
{
    const auto it = m_entries.constFind(key);
    if (it == m_entries.cend()) return {};
    return Reading{it->stale ? QJsonValue() : it->value, it->read, it->since, it->stale};
}

QJsonObject StateStore::build(bool withRead) const
{
    QJsonObject out;
    for (const QString &k : m_order) {
        const Entry &e = m_entries.value(k);
        const qsizetype dot = k.indexOf(QLatin1Char('.'));
        const QString device = dot > 0 ? k.left(dot) : QStringLiteral("state");
        const QString field = dot > 0 ? k.mid(dot + 1) : k;
        QJsonObject v{{"value", e.stale ? QJsonValue() : e.value}, {"stale", e.stale}};
        if (e.since.isValid()) v.insert("since", iso(e.since));
        if (withRead && e.read.isValid()) v.insert("read", iso(e.read));
        QJsonObject d = out.value(device).toObject();
        d.insert(field, v);
        out.insert(device, d);
    }
    return out;
}

QJsonObject StateStore::snapshot() const { return build(false); }
QJsonObject StateStore::detailed() const { return build(true); }

}
