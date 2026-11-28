#include "nucleo/agent/Outbox.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTimeZone>

namespace nucleo::agent {

namespace {
bool writeAtomic(const QString &path, const QByteArray &bytes, QString *error)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
        if (error) *error = QStringLiteral("cannot write %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}
bool readAll(const QString &path, QByteArray *out, QString *error)
{
    QFile f(path);
    if (!f.exists()) { out->clear(); return true; }
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return false;
    }
    *out = f.readAll();
    return true;
}
bool coalesced(const QString &endpoint) { return endpoint == QLatin1String("state") || endpoint == QLatin1String("lease"); }
}

bool Outbox::load(QString *error)
{
    QByteArray bytes;
    if (!readAll(m_file, &bytes, error)) return false;
    m_items.clear();
    if (bytes.isEmpty()) return true;
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(bytes, &pe);
    if (!d.isArray()) {
        if (error) *error = QStringLiteral("%1: not a JSON array (%2)").arg(m_file, pe.errorString());
        return false;
    }
    for (const auto &v : d.array()) {
        const QJsonObject o = v.toObject();
        const Item it{o.value("endpoint").toString(), o.value("body").toObject()};
        if (it.endpoint.isEmpty() || coalesced(it.endpoint)) { m_dirty = true; continue; }
        m_items << it;
    }
    return true;
}

bool Outbox::save(QString *error)
{
    if (!m_dirty) return true;
    QJsonArray a;
    for (const Item &it : std::as_const(m_items)) a.append(QJsonObject{{"endpoint", it.endpoint}, {"body", it.body}});
    if (!writeAtomic(m_file, QJsonDocument(a).toJson(QJsonDocument::Compact), error)) return false;
    m_dirty = false;
    return true;
}

void Outbox::push(const Item &item)
{
    m_items << item;
    m_dirty = true;
}

void Outbox::coalesce(const Item &item, bool frontInFlight)
{
    for (int i = frontInFlight ? 1 : 0; i < m_items.size(); ++i)
        if (m_items[i].endpoint == item.endpoint) {
            m_items[i] = item;
            m_dirty = true;
            return;
        }
    push(item);
}

void Outbox::popFront()
{
    if (m_items.isEmpty()) return;
    m_items.removeFirst();
    m_dirty = true;
}

qint64 Outbox::queuedLogLines() const
{
    qint64 n = 0;
    for (const Item &it : m_items)
        if (it.endpoint == QLatin1String("log")) n += it.body.value("events").toArray().size();
    return n;
}

qint64 Outbox::limitLogLines(qint64 maxLines, bool frontInFlight)
{
    qint64 queued = queuedLogLines(), dropped = 0;
    for (int i = frontInFlight ? 1 : 0; i < m_items.size() && queued > maxLines;) {
        if (m_items[i].endpoint != QLatin1String("log")) { ++i; continue; }
        const qint64 n = m_items[i].body.value("events").toArray().size();
        m_items.removeAt(i);
        queued -= n;
        dropped += n;
        m_dirty = true;
    }
    return dropped;
}

bool HandledIds::load(QString *error)
{
    QByteArray bytes;
    if (!readAll(m_file, &bytes, error)) return false;
    m_keepUntil.clear();
    if (bytes.isEmpty()) return true;
    const QJsonObject o = QJsonDocument::fromJson(bytes).object();
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QDateTime t = QDateTime::fromString(it.value().toString(), Qt::ISODateWithMs);
        if (t.isValid()) m_keepUntil.insert(it.key(), t.toMSecsSinceEpoch());
    }
    prune();
    return true;
}

void HandledIds::prune()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_keepUntil.begin(); it != m_keepUntil.end();)
        it = it.value() < now ? m_keepUntil.erase(it) : std::next(it);
}

void HandledIds::add(const QString &id, const QString &deadline)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QDateTime d = QDateTime::fromString(deadline, Qt::ISODateWithMs);
    m_keepUntil.insert(id, d.isValid() && d.toMSecsSinceEpoch() > now ? d.toMSecsSinceEpoch() + 3600000 : now + 24LL * 3600000);
}

bool HandledIds::save(QString *error)
{
    prune();
    QJsonObject o;
    for (auto it = m_keepUntil.cbegin(); it != m_keepUntil.cend(); ++it)
        o.insert(it.key(), QDateTime::fromMSecsSinceEpoch(it.value(), QTimeZone::UTC).toString(Qt::ISODateWithMs));
    return writeAtomic(m_file, QJsonDocument(o).toJson(QJsonDocument::Indented), error);
}

}
