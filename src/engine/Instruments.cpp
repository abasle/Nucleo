#include "Instruments.h"

#include "nucleo/core/TrainingCases.h"
#include "SimulatedTem.h"
#include "InstrumentLog.h"
#include "InstrumentDb.h"
#include "Config.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"
#include "nucleo/core/Version.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>

namespace nucleo {

namespace {
// In memory: the last 10 000 stream entries, and at most 64 MiB of them (large state snapshots);
// older entries stay in the daily stream files and a reader behind them gets gap = true.
constexpr int kRingSize = 10000;
constexpr qint64 kRingBytes = 64LL * 1024 * 1024;
constexpr qint64 kOnlineMs = 30000;
qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
QString day() { return QDate::currentDate().toString(QStringLiteral("ddMMyyyy")); }
bool isFinal(const QString &s) { return s == QLatin1String("succeeded") || s == QLatin1String("failed") || s == QLatin1String("timed_out") || s == QLatin1String("cancelled"); }
}

QJsonObject InstrumentCommand::toJson() const
{
    QJsonObject o{{"id", id}, {"request_id", requestId}, {"command", command}, {"args", args}, {"status", status},
                  {"created", created}, {"deadline", deadline}, {"attempt", attempt}, {"by", by}, {"on_behalf_of", onBehalfOf}};
    if (!reply.isEmpty()) o.insert("reply", reply);
    if (!delivered.isEmpty()) o.insert("delivered", delivered);
    if (!acknowledged.isEmpty()) o.insert("acknowledged", acknowledged);
    if (!finished.isEmpty()) o.insert("finished", finished);
    if (!session.isEmpty()) o.insert("session", session);
    if (!leaseId.isEmpty()) o.insert("lease_id", leaseId);
    return o;
}

InstrumentCommand InstrumentCommand::fromJson(const QJsonObject &o)
{
    InstrumentCommand c;
    c.id = o.value("id").toString();
    c.requestId = o.value("request_id").toString();
    c.command = o.value("command").toString();
    c.args = o.value("args").toObject();
    c.status = o.value("status").toString();
    c.created = o.value("created").toString();
    c.deadline = o.value("deadline").toString();
    c.deadlineMs = fromIso(c.deadline).toMSecsSinceEpoch();
    c.attempt = o.value("attempt").toInt();
    c.by = o.value("by").toString();
    c.onBehalfOf = o.value("on_behalf_of").toString();
    c.reply = o.value("reply").toObject();
    c.delivered = o.value("delivered").toString();
    c.acknowledged = o.value("acknowledged").toString();
    c.finished = o.value("finished").toString();
    c.session = o.value("session").toString();
    c.leaseId = o.value("lease_id").toString();
    return c;
}

QJsonObject InstrumentLease::toJson() const
{
    return {{"id", id}, {"by", by}, {"on_behalf_of", onBehalfOf}, {"granted", granted}, {"expires", expires}};
}

InstrumentLease InstrumentLease::fromJson(const QJsonObject &o)
{
    InstrumentLease l;
    l.id = o.value("id").toString();
    l.by = o.value("by").toString();
    l.onBehalfOf = o.value("on_behalf_of").toString();
    l.granted = o.value("granted").toString();
    l.expires = o.value("expires").toString();
    l.expiresMs = fromIso(l.expires).toMSecsSinceEpoch();
    return l;
}

// ---------------------------------------------------------------- Instrument

Instrument::Instrument(InstrumentConfig config, const QString &dataDir, const QString &bootId, QObject *parent)
    : QObject(parent), m_config(std::move(config)), m_dir(dataDir + QLatin1Char('/') + m_config.name), m_bootId(bootId)
{
}

Instrument::~Instrument()
{
    for (auto &w : m_readers) if (w->timer) w->timer->stop();
    for (auto &w : m_agentWaits) if (w->timer) w->timer->stop();
}

bool Instrument::load(QString *error)
{
    if (!QDir().mkpath(m_dir)) {
        if (error) *error = QStringLiteral("cannot create %1").arg(m_dir);
        return false;
    }
    QJsonObject meta;
    if (readJsonObject(m_dir + QStringLiteral("/meta.json"), &meta, nullptr)) {
        m_epoch = meta.value("epoch").toString();
        m_nextSeq = meta.value("next_seq").toInteger(1);
        m_nextCommand = meta.value("next_command").toInt(1);
    }
    if (m_epoch.isEmpty()) {
        m_epoch = QUuid::createUuid().toString(QUuid::WithoutBraces);
        saveMeta();
    }
    // Stream history: newest daily files first until the ring is full.
    QStringList files = QDir(m_dir).entryList({QStringLiteral("stream-*.jsonl")}, QDir::Files);
    std::sort(files.begin(), files.end(), [](const QString &a, const QString &b) {
        const QDate da = QDate::fromString(a.mid(7, 8), QStringLiteral("ddMMyyyy")), db = QDate::fromString(b.mid(7, 8), QStringLiteral("ddMMyyyy"));
        return da > db;
    });
    QList<QPair<QJsonObject, qint64>> loaded;
    qint64 loadedBytes = 0;
    for (const QString &f : std::as_const(files)) {
        QFile in(m_dir + QLatin1Char('/') + f);
        if (!in.open(QIODevice::ReadOnly)) continue;
        QList<QPair<QJsonObject, qint64>> part;
        while (!in.atEnd()) {
            const QByteArray line = in.readLine().trimmed();
            const QJsonDocument d = QJsonDocument::fromJson(line);
            if (d.isObject()) { part << qMakePair(d.object(), qint64(line.size())); loadedBytes += line.size(); }
        }
        loaded = part + loaded;
        if (loaded.size() >= kRingSize || loadedBytes >= kRingBytes) break;
    }
    for (const auto &[entry, bytes] : std::as_const(loaded)) pushRing(entry, bytes);
    if (!m_ring.isEmpty())
        m_nextSeq = std::max(m_nextSeq, m_ring.last().value("seq").toInteger() + 1);
    QJsonObject st;
    if (readJsonObject(m_dir + QStringLiteral("/state.json"), &st, nullptr)) {
        m_state = st.value("state").toObject();
        m_stateTime = st.value("time").toString();
        m_stateSeq = st.value("seq").toInteger();
    }
    QJsonObject cmds;
    if (readJsonObject(m_dir + QStringLiteral("/commands.json"), &cmds, nullptr)) {
        for (const auto &v : cmds.value("commands").toArray()) {
            const InstrumentCommand c = InstrumentCommand::fromJson(v.toObject());
            m_commands.insert(c.id, c);
            m_order << c.id;
            m_requestIds.insert(c.by + QLatin1Char('\n') + c.requestId, c.id);
        }
    }
    // Event ids already in the stream count as seen (a resent event after a Nucleo restart is a duplicate).
    for (const auto &e : std::as_const(m_ring)) {
        const QString eid = e.value("data").toObject().value("event_id").toString();
        if (!eid.isEmpty()) m_eventIds.insert(eid, nowMs());
    }
    QJsonObject lease;
    if (readJsonObject(m_dir + QStringLiteral("/lease.json"), &lease, nullptr)) {
        if (lease.value("remote").isObject()) m_lease = InstrumentLease::fromJson(lease.value("remote").toObject());
        const QJsonObject local = lease.value("local").toObject();
        m_localControl = local.value("taken").toBool();
        m_localBy = local.value("by").toString();
        m_localSince = local.value("since").toString();
    }
    m_log = std::make_unique<InstrumentLog>(m_dir, m_config.name);
    if (!m_log->open(error))
        return false;
    // Every command kept in commands.json has its record file (and SQLite row); unchanged ones are rewritten identically.
    for (const QString &id : std::as_const(m_order)) record(m_commands.value(id));
    // Delivered but not acknowledged before the restart: deliver again.
    for (auto &c : m_commands)
        if (c.status == QLatin1String("delivered")) setStatus(c, QStringLiteral("queued"), {{"redelivery", true}, {"reason", "nucleo restart"}});
    if (m_config.simulated())
        m_sim = std::make_unique<SimulatedTem>(this);
    qInfo().noquote() << "instrument" << m_config.name << (m_config.simulated() ? "(simulated)" : "") << "epoch" << m_epoch
                      << "next seq" << m_nextSeq << "open commands" << openCommands().value("commands").toArray().size();
    return true;
}

void Instrument::pushRing(const QJsonObject &entry, qint64 bytes)
{
    m_ring << entry;
    m_ringSizes << bytes;
    m_ringBytes += bytes;
    while (m_ring.size() > 1 && (m_ring.size() > kRingSize || m_ringBytes > kRingBytes)) {
        m_ring.removeFirst();
        m_ringBytes -= m_ringSizes.takeFirst();
    }
}

void Instrument::saveMeta()
{
    writeJsonAtomic(m_dir + QStringLiteral("/meta.json"),
                    {{"epoch", m_epoch}, {"next_seq", m_nextSeq}, {"next_command", m_nextCommand}}, nullptr);
}

void Instrument::saveCommands()
{
    // Writes only: callers may be iterating m_order (pruning is done in pruneOld(), from tick()).
    QJsonArray arr;
    for (const QString &id : std::as_const(m_order))
        arr.append(m_commands.value(id).toJson());
    QString e;
    if (!writeJsonAtomic(m_dir + QStringLiteral("/commands.json"), {{"commands", arr}}, &e))
        qCritical().noquote() << "instrument" << m_config.name << ":" << e;
}

void Instrument::pruneOld()
{
    // Finished commands are kept 24 h (request_id idempotency), then dropped.
    const qint64 cutoff = nowMs() - 24LL * 3600 * 1000;
    QStringList keep;
    bool changed = false;
    for (const QString &id : QStringList(m_order)) {
        const InstrumentCommand c = m_commands.value(id);
        if (!c.isOpen() && fromIso(c.finished.isEmpty() ? c.created : c.finished).toMSecsSinceEpoch() < cutoff) {
            m_requestIds.remove(c.by + QLatin1Char('\n') + c.requestId);
            m_commands.remove(id);
            changed = true;
            continue;
        }
        keep << id;
    }
    if (changed) {
        m_order = keep;
        saveCommands();
    }
}

qint64 Instrument::append(const QString &type, const QJsonObject &data, const QString &commandId, const QString &source)
{
    QJsonObject entry{{"seq", m_nextSeq}, {"time", isoNow()}, {"type", type}, {"data", data}};
    if (!commandId.isEmpty()) entry.insert("command_id", commandId);
    if (!source.isEmpty()) entry.insert("source", source);
    const qint64 seq = m_nextSeq++;
    pushRing(entry, QJsonDocument(entry).toJson(QJsonDocument::Compact).size());
    QString e;
    if (!appendJsonLine(m_dir + QStringLiteral("/stream-") + day() + QStringLiteral(".jsonl"), entry, &e))
        qCritical().noquote() << "instrument" << m_config.name << ":" << e;
    saveMeta();
    if (type == QLatin1String("state")) {
        m_state = data;
        m_stateTime = entry.value("time").toString();
        m_stateSeq = seq;
        writeJsonAtomic(m_dir + QStringLiteral("/state.json"), {{"state", m_state}, {"time", m_stateTime}, {"seq", seq}}, nullptr);
    }
    wakeReaders();
    return seq;
}

void Instrument::logMessage(const QString &direction, const QString &who, const QString &address, const QString &kind,
                            const QString &commandId, const QJsonObject &payload)
{
    QJsonObject m{{"time", isoNow()}, {"direction", direction}, {"who", who}, {"address", address}, {"kind", kind}, {"payload", payload}};
    if (!commandId.isEmpty()) m.insert("command_id", commandId);
    QString e;
    if (!appendJsonLine(m_dir + QStringLiteral("/messages-") + day() + QStringLiteral(".jsonl"), m, &e))
        qCritical().noquote() << "instrument" << m_config.name << ":" << e;
}

void Instrument::setStatus(InstrumentCommand &c, const QString &status, const QJsonObject &extra)
{
    c.status = status;
    if (isFinal(status)) c.finished = isoNow();
    else if (status == QLatin1String("delivered")) c.delivered = isoNow();
    else if (status == QLatin1String("acknowledged")) c.acknowledged = isoNow();
    QJsonObject data = extra;
    data.insert("status", status);
    append(QStringLiteral("command"), data, c.id, QStringLiteral("nucleo"));
    saveCommands();
    record(c);
}

void Instrument::record(const InstrumentCommand &c)
{
    QString e;
    if (!m_log->recordCommand(c.toJson(), &e))
        qCritical().noquote() << "instrument" << m_config.name << "command" << c.id << "not recorded:" << e;
}

bool Instrument::online() const
{
    if (m_sim) return m_sim->isOnline();
    return !m_agentWaits.isEmpty() || (m_lastSeenMs > 0 && nowMs() - m_lastSeenMs < kOnlineMs);
}

void Instrument::updateOnline()
{
    const bool on = online();
    if (on == m_wasOnline) return;
    m_wasOnline = on;
    if (on) m_onlineSince = isoNow();
    append(QStringLiteral("agent"), {{"online", on}, {"agent", m_agentId}, {"version", m_agentVersion}, {"address", m_agentAddress}},
           {}, QStringLiteral("nucleo"));
    qInfo().noquote() << "instrument" << m_config.name << "agent" << m_agentId << (on ? "online" : "offline");
}

QJsonObject Instrument::status() const
{
    int queued = 0, inProgress = 0;
    for (const auto &c : m_commands) {
        if (c.status == QLatin1String("queued")) queued++;
        else if (c.isOpen()) inProgress++;
    }
    return {{"name", m_config.name}, {"title", m_config.title}, {"simulated", m_config.simulated()}, {"online", online()},
            {"online_since", online() ? QJsonValue(m_onlineSince) : QJsonValue()},
            {"last_seen", m_lastSeen.isEmpty() ? QJsonValue() : QJsonValue(m_lastSeen)},
            {"agent", QJsonObject{{"id", m_agentId}, {"version", m_agentVersion}, {"address", m_agentAddress}}},
            {"commands", m_agentCommands}, {"queued", queued}, {"in_progress", inProgress},
            {"log", m_log ? m_log->stats() : QJsonObject()}, {"lease", leaseJson()},
            {"epoch", m_epoch}, {"last_seq", m_nextSeq - 1},
            {"nucleo", QJsonObject{{"version", QStringLiteral(NUCLEO_VERSION)}, {"boot_id", m_bootId}, {"time", isoNow()}}}};
}

QJsonObject Instrument::stateJson() const
{
    return {{"state", m_state}, {"time", m_stateTime.isEmpty() ? QJsonValue() : QJsonValue(m_stateTime)}, {"seq", m_stateSeq}};
}

InstrumentResult Instrument::submit(const QJsonObject &body, const QString &by, const QString &address)
{
    const QString requestId = body.value("request_id").toString();
    const QString name = body.value("command").toString();
    const QString onBehalf = body.value("on_behalf_of").toString();
    logMessage(QStringLiteral("controller→nucleo"), by + (onBehalf.isEmpty() ? QString() : QStringLiteral(" for ") + onBehalf),
               address, QStringLiteral("command"), {}, body);
    auto refuse = [&](int http, const QString &code, const QString &msg, const QJsonObject &details = {}) {
        logMessage(QStringLiteral("nucleo→controller"), by, address, QStringLiteral("refused"), {}, {{"code", code}, {"message", msg}, {"request_id", requestId}});
        return InstrumentResult{http, code, msg, details};
    };
    if (requestId.isEmpty() || requestId.size() > 128 || name.isEmpty())
        return refuse(400, QStringLiteral("bad_request"), QStringLiteral("request_id (1-128 characters) and command are required"));
    static const QRegularExpression printable(QStringLiteral("^[\\x20-\\x7E]{0,128}$"));
    if (!printable.match(onBehalf).hasMatch())
        return refuse(400, QStringLiteral("bad_request"), QStringLiteral("on_behalf_of: at most 128 printable ASCII characters"));
    if (body.contains("args") && !body.value("args").isObject())
        return refuse(400, QStringLiteral("bad_request"), QStringLiteral("args must be a JSON object"));
    const auto dup = m_requestIds.constFind(by + QLatin1Char('\n') + requestId);
    if (dup != m_requestIds.constEnd() && m_commands.contains(*dup)) {
        QJsonObject o = m_commands.value(*dup).toJson();
        o.insert("duplicate", true);
        logMessage(QStringLiteral("nucleo→controller"), by, address, QStringLiteral("duplicate"), *dup, {{"request_id", requestId}});
        return InstrumentResult{200, {}, {}, o};
    }
    const int timeout = body.contains("timeout_s") ? body.value("timeout_s").toInt(-1) : m_config.defaultTimeoutS;
    if (timeout < 1 || timeout > 3600)
        return refuse(400, QStringLiteral("bad_request"), QStringLiteral("timeout_s must be 1-3600"));
    if (!m_agentCommands.isEmpty()) {
        bool known = false;
        for (const auto &c : m_agentCommands) known = known || c.toObject().value("name").toString() == name;
        if (!known) return refuse(422, QStringLiteral("unknown_command"), QStringLiteral("%1 does not offer the command %2").arg(m_config.name, name));
    }
    if (isControlCommand(name)) {
        if (m_localControl)
            return refuse(409, QStringLiteral("local_control"), QStringLiteral("the local operator of %1 has control (since %2)").arg(m_config.name, m_localSince), leaseJson());
        // The holder is the MUNGE user and on_behalf_of: every web user reaches Nucleo as the same Unix user.
        if (!isHolder(by, onBehalf))
            return refuse(409, QStringLiteral("lease_required"),
                          QStringLiteral("%1 is a control command: it needs the remote control lease of %2, for on_behalf_of \"%3\" (POST /instruments/%2/lease)%4")
                              .arg(name, m_config.name, onBehalf, m_lease ? QStringLiteral("; held by %1 until %2").arg(holderName(), m_lease->expires) : QString()),
                          leaseJson());
    }
    if (!online() && !body.value("queue_if_offline").toBool())
        return refuse(409, QStringLiteral("instrument_offline"), QStringLiteral("%1 is not connected (last seen %2)")
                                                                   .arg(m_config.name, m_lastSeen.isEmpty() ? QStringLiteral("never") : m_lastSeen));
    InstrumentCommand c;
    c.id = QStringLiteral("c-%1").arg(m_nextCommand++, 6, 10, QLatin1Char('0'));
    c.requestId = requestId;
    c.command = name;
    c.args = body.value("args").toObject();
    c.status = QStringLiteral("queued");
    c.created = isoNow();
    c.deadlineMs = nowMs() + qint64(timeout) * 1000;
    c.deadline = toIso(QDateTime::fromMSecsSinceEpoch(c.deadlineMs, QTimeZone::UTC));
    c.by = by;
    c.onBehalfOf = onBehalf;
    c.session = m_log->currentSession();
    if (isControlCommand(name)) c.leaseId = m_lease->id;
    m_commands.insert(c.id, c);
    m_order << c.id;
    m_requestIds.insert(by + QLatin1Char('\n') + requestId, c.id);
    const qint64 seq = append(QStringLiteral("command"), {{"status", "queued"}, {"command", name}, {"args", c.args}, {"by", by},
                                                          {"on_behalf_of", onBehalf}, {"request_id", requestId}, {"deadline", c.deadline}, {"lease_id", c.leaseId}},
                              c.id, QStringLiteral("nucleo"));
    saveCommands();
    saveMeta();
    record(c);
    QJsonObject o = c.toJson();
    o.insert("seq", seq);
    logMessage(QStringLiteral("nucleo→controller"), by, address, QStringLiteral("accepted"), c.id, {{"request_id", requestId}});
    deliverToWaiting();
    return InstrumentResult{202, {}, {}, o};
}

InstrumentResult Instrument::cancel(const QString &id, const QString &by, const QString &address)
{
    logMessage(QStringLiteral("controller→nucleo"), by, address, QStringLiteral("cancel"), id, {});
    auto it = m_commands.find(id);
    if (it == m_commands.end()) return {404, QStringLiteral("not_found"), QStringLiteral("no command %1").arg(id), {}};
    if (it->status != QLatin1String("queued") && it->status != QLatin1String("delivered"))
        return {409, QStringLiteral("invalid_transition"), QStringLiteral("%1 is %2; only queued or delivered commands can be cancelled").arg(id, it->status), {}};
    setStatus(*it, QStringLiteral("cancelled"), {{"by", by}});
    return {200, {}, {}, it->toJson()};
}

InstrumentResult Instrument::command(const QString &id) const
{
    const auto it = m_commands.constFind(id);
    if (it == m_commands.constEnd()) return {404, QStringLiteral("not_found"), QStringLiteral("no command %1").arg(id), {}};
    return {200, {}, {}, it->toJson()};
}

QJsonObject Instrument::openCommands() const
{
    QJsonArray arr;
    for (const QString &id : m_order)
        if (m_commands.value(id).isOpen()) arr.append(m_commands.value(id).toJson());
    return {{"commands", arr}};
}

QJsonObject Instrument::streamAnswer(qint64 after, int limit) const
{
    const qint64 oldest = m_ring.isEmpty() ? m_nextSeq : m_ring.first().value("seq").toInteger();
    const bool gap = after < oldest - 1;
    QJsonArray entries;
    for (const auto &e : m_ring) {
        if (e.value("seq").toInteger() <= after) continue;
        if (entries.size() >= limit) break;
        entries.append(e);
    }
    return {{"epoch", m_epoch}, {"boot_id", m_bootId}, {"last_seq", m_nextSeq - 1}, {"oldest_seq", oldest}, {"gap", gap}, {"entries", entries}};
}

void Instrument::readStream(qint64 after, int waitS, int limit, JsonDone done)
{
    limit = std::clamp(limit, 1, 5000);
    // Hold only when the client is exactly at the end; after > last_seq (a reset stream) answers at once.
    if (after == m_nextSeq - 1 && waitS > 0) {
        auto w = std::make_shared<Waiter>();
        w->after = after;
        w->limit = limit;
        w->done = std::move(done);
        w->timer = new QTimer(this);
        w->timer->setSingleShot(true);
        std::weak_ptr<Waiter> weak = w;
        connect(w->timer, &QTimer::timeout, this, [this, weak] {
            auto w = weak.lock();
            if (!w) return;
            m_readers.removeOne(w);
            w->timer->deleteLater();
            w->done(streamAnswer(w->after, w->limit));
        });
        w->timer->start(std::min(waitS, 30) * 1000);
        m_readers << w;
        return;
    }
    done(streamAnswer(std::max<qint64>(after, 0), limit));
}

void Instrument::releaseWaiters()
{
    wakeReaders();
    const auto waits = m_agentWaits;
    m_agentWaits.clear();
    for (const auto &w : waits) {
        w->timer->stop();
        w->timer->deleteLater();
        w->done(pollAnswer(QJsonArray()));
    }
}

void Instrument::wakeReaders()
{
    const auto readers = m_readers;
    m_readers.clear();
    for (const auto &w : readers) {
        w->timer->stop();
        w->timer->deleteLater();
        w->done(streamAnswer(w->after, w->limit));
    }
}

void Instrument::hello(const QJsonObject &body, const QString &address)
{
    logMessage(QStringLiteral("agent→nucleo"), body.value("agent").toString(), address, QStringLiteral("hello"), {}, body);
    m_agentId = body.value("agent").toString();
    m_agentVersion = body.value("version").toString();
    m_agentAddress = address;
    m_agentCommands = body.value("commands").toArray();
    // A new agent run starts without local control; the agent reports it again when the operator takes it.
    if (m_localControl) setLocal(false, QString(), QStringLiteral("agent hello"));
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    append(QStringLiteral("agent"), {{"hello", true}, {"agent", m_agentId}, {"version", m_agentVersion},
                                     {"commands", int(m_agentCommands.size())}}, {}, QStringLiteral("agent"));
    updateOnline();
}

void Instrument::poll(const QString &agentId, int waitS, const QString &address, JsonDone done)
{
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    if (!agentId.isEmpty()) m_agentId = agentId;
    m_agentAddress = address;
    // One waiting poll per agent: a new poll answers the previous one empty.
    for (const auto &w : std::as_const(m_agentWaits)) { w->timer->stop(); w->timer->deleteLater(); w->done(pollAnswer(QJsonArray())); }
    m_agentWaits.clear();
    auto w = std::make_shared<AgentWait>();
    w->agentId = agentId;
    w->address = address;
    w->done = std::move(done);
    w->timer = new QTimer(this);
    w->timer->setSingleShot(true);
    std::weak_ptr<AgentWait> weak = w;
    connect(w->timer, &QTimer::timeout, this, [this, weak] {
        auto w = weak.lock();
        if (!w) return;
        m_agentWaits.removeOne(w);
        w->timer->deleteLater();
        m_lastSeenMs = nowMs();
        m_lastSeen = isoNow();
        w->done(pollAnswer(QJsonArray()));
    });
    w->timer->start(std::clamp(waitS, 0, 25) * 1000);
    m_agentWaits << w;
    updateOnline();
    deliverToWaiting();
}

void Instrument::deliverToWaiting()
{
    if (m_agentWaits.isEmpty()) return;
    QJsonArray out;
    for (const QString &id : QStringList(m_order)) { // copy: setStatus() below writes files and may run callbacks
        InstrumentCommand &c = m_commands[id];
        if (c.status != QLatin1String("queued") || c.deadlineMs <= nowMs()) continue;
        c.attempt++;
        c.deliveredMs = nowMs();
        out.append(QJsonObject{{"id", c.id}, {"command", c.command}, {"args", c.args}, {"deadline", c.deadline}, {"attempt", c.attempt},
                               {"by", c.by}, {"on_behalf_of", c.onBehalfOf}, {"lease_id", c.leaseId}});
        setStatus(c, QStringLiteral("delivered"), {{"attempt", c.attempt}});
    }
    if (out.isEmpty()) return;
    auto w = m_agentWaits.takeFirst();
    w->timer->stop();
    w->timer->deleteLater();
    for (const auto &v : out)
        logMessage(QStringLiteral("nucleo→agent"), w->agentId, w->address, QStringLiteral("command"), v.toObject().value("id").toString(), v.toObject());
    w->done(pollAnswer(out));
}

InstrumentResult Instrument::ack(const QStringList &ids, const QString &address)
{
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    QJsonArray unknown;
    for (const QString &id : ids) {
        logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("ack"), id, {});
        auto it = m_commands.find(id);
        if (it == m_commands.end()) { unknown.append(id); continue; }
        if (it->status == QLatin1String("delivered")) setStatus(*it, QStringLiteral("acknowledged"));
    }
    return {200, {}, {}, {{"unknown", unknown}}};
}

InstrumentResult Instrument::reply(const QJsonObject &body, const QString &address)
{
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    const QString id = body.value("id").toString();
    logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("reply"), id, body);
    auto it = m_commands.find(id);
    if (it == m_commands.end()) return {404, QStringLiteral("not_found"), QStringLiteral("no command %1").arg(id), {}};
    const bool ok = body.value("ok").toBool();
    QJsonObject data{{"ok", ok}};
    if (ok) data.insert("result", body.value("result").toObject());
    else data.insert("error", body.value("error").toString(QStringLiteral("failed")));
    if (it->status == QLatin1String("succeeded") || it->status == QLatin1String("failed"))
        return {200, {}, {}, {{"duplicate", true}}}; // a resent reply: recorded once
    if (it->status == QLatin1String("timed_out") || it->status == QLatin1String("cancelled")) {
        data.insert("late", true);
        append(QStringLiteral("reply"), data, id, QStringLiteral("agent"));
        return {200, {}, {}, {{"late", true}}};
    }
    it->reply = data;
    append(QStringLiteral("reply"), data, id, QStringLiteral("agent"));
    setStatus(*it, ok ? QStringLiteral("succeeded") : QStringLiteral("failed"));
    return {200, {}, {}, {}};
}

InstrumentResult Instrument::events(const QJsonArray &events, const QString &address)
{
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    int added = 0, duplicates = 0;
    QJsonArray rejected;
    for (const auto &v : events) {
        const QJsonObject e = v.toObject();
        const QString eid = e.value("id").toString();
        if (!eid.isEmpty() && m_eventIds.contains(eid)) { duplicates++; continue; }
        if (QJsonDocument(e).toJson(QJsonDocument::Compact).size() > InstrumentLog::kMaxLineBytes) {
            rejected.append(QJsonObject{{"id", eid}, {"reason", QStringLiteral("event larger than %1 KiB").arg(InstrumentLog::kMaxLineBytes / 1024)}});
            logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("event_rejected"), e.value("command_id").toString(),
                       {{"id", eid}, {"kind", e.value("kind")}, {"reason", "too large"}});
            continue;
        }
        if (!eid.isEmpty()) m_eventIds.insert(eid, nowMs());
        logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("event"), e.value("command_id").toString(), e);
        QJsonObject data = e.value("data").toObject();
        data.insert("kind", e.value("kind").toString());
        if (e.contains("time")) data.insert("agent_time", e.value("time"));
        if (!eid.isEmpty()) data.insert("event_id", eid);
        append(QStringLiteral("event"), data, e.value("command_id").toString(), QStringLiteral("agent"));
        added++;
    }
    return {200, {}, {}, {{"added", added}, {"duplicates", duplicates}, {"rejected", rejected}}};
}

InstrumentResult Instrument::log(const QJsonArray &events, const QString &address)
{
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    QString e;
    const InstrumentLog::Added r = m_log->add(events, &e);
    // The lines are stored in the log; the message log records the batch (who, when, how many).
    logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("log"), {},
               {{"events", int(events.size())}, {"added", r.added}, {"duplicates", r.duplicates}, {"rejected", r.rejected},
                {"first_id", events.isEmpty() ? QJsonValue() : events.first().toObject().value("id")},
                {"last_id", events.isEmpty() ? QJsonValue() : events.last().toObject().value("id")}, {"error", e}});
    // Session starts and ends also appear in the live stream (small notices, not the session file).
    for (const QJsonObject &n : r.sessionNotices)
        append(QStringLiteral("event"), n, {}, QStringLiteral("agent"));
    if (!e.isEmpty()) {
        qCritical().noquote() << "instrument" << m_config.name << "log:" << e;
        return {500, QStringLiteral("internal"), QStringLiteral("log not stored: %1").arg(e), {}};
    }
    return {200, {}, {}, {{"added", r.added}, {"duplicates", r.duplicates}, {"rejected", r.rejected}}};
}

QJsonObject Instrument::logSessions(int limit, const QString &before) const { return m_log->sessions(limit, before); }

InstrumentResult Instrument::logSession(const QString &session) const
{
    QJsonObject o;
    if (!m_log->session(session, &o)) return {404, QStringLiteral("not_found"), QStringLiteral("no session %1").arg(session), {}};
    return {200, {}, {}, o};
}

InstrumentResult Instrument::logSessionFile(const QString &session) const
{
    QJsonObject o;
    if (!m_log->sessionFile(session, &o)) return {404, QStringLiteral("not_found"), QStringLiteral("no session file for %1").arg(session), {}};
    return {200, {}, {}, o};
}

QJsonObject Instrument::logEntries(const QString &session, const QString &kind, qint64 after, int limit) const
{
    return m_log->entries(session, kind, after, limit);
}

InstrumentResult Instrument::goodbye(const QJsonObject &body, const QString &address)
{
    logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("goodbye"), {}, body);
    // Offline at once: a held poll is answered empty and the 30 s grace is skipped. The next request
    // from the agent brings it online again.
    for (const auto &w : std::as_const(m_agentWaits)) { w->timer->stop(); w->timer->deleteLater(); w->done(pollAnswer(QJsonArray())); }
    m_agentWaits.clear();
    m_lastSeen = isoNow();
    m_lastSeenMs = 0;
    QJsonObject data{{"goodbye", true}, {"agent", m_agentId}};
    if (body.contains("session")) data.insert("session", body.value("session"));
    append(QStringLiteral("agent"), data, {}, QStringLiteral("agent"));
    updateOnline();
    return {200, {}, {}, {}};
}

InstrumentResult Instrument::postState(const QJsonObject &body, const QString &address)
{
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    if (!body.value("state").isObject()) {
        logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("state"), {}, body);
        return {400, QStringLiteral("bad_request"), QStringLiteral("state must be a JSON object"), {}};
    }
    const QJsonObject state = body.value("state").toObject();
    // A periodic snapshot identical to the last one is logged as "unchanged" and adds no stream entry
    // (the stream keeps 10 000 entries in memory; the agent's polls already show it is alive).
    if (state == m_state && m_stateSeq > 0) {
        logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("state"), {},
                   {{"time", body.value("time")}, {"unchanged", true}, {"same_as_seq", m_stateSeq}});
        return {200, {}, {}, {{"unchanged", true}}};
    }
    logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("state"), {}, body);
    append(QStringLiteral("state"), state, {}, QStringLiteral("agent"));
    return {200, {}, {}, {}};
}

InstrumentResult Instrument::simulator(const QJsonObject &body, const QString &by)
{
    if (!m_sim) return {409, QStringLiteral("bad_request"), QStringLiteral("%1 is not simulated").arg(m_config.name), {}};
    if (body.contains("local")) {
        // Test switch: the simulated local operator takes or gives back control.
        if (!body.value("local").isBool()) return {400, QStringLiteral("bad_request"), QStringLiteral("local must be true or false"), {}};
        logMessage(QStringLiteral("controller→nucleo"), by, QStringLiteral("api"), QStringLiteral("simulator"), {}, body);
        const bool taken = body.value("local").toBool();
        if (taken != m_localControl) setLocal(taken, body.value("by").toString(QStringLiteral("simulated operator")), QStringLiteral("simulator switch"));
        if (!body.contains("online")) return {200, {}, {}, status()};
    }
    return setSimulatorOnline(body.value("online").toBool(), by);
}

InstrumentResult Instrument::setSimulatorOnline(bool on, const QString &by)
{
    if (!m_sim) return {409, QStringLiteral("bad_request"), QStringLiteral("%1 is not simulated").arg(m_config.name), {}};
    logMessage(QStringLiteral("controller→nucleo"), by, QStringLiteral("api"), QStringLiteral("simulator"), {}, {{"online", on}});
    m_sim->setOnline(on);
    updateOnline();
    return {200, {}, {}, status()};
}

bool Instrument::checkNonce(const QString &nonce)
{
    const qint64 now = nowMs();
    for (auto it = m_nonces.begin(); it != m_nonces.end();)
        it = now - it.value() > 600000 ? m_nonces.erase(it) : std::next(it);
    if (nonce.isEmpty() || m_nonces.contains(nonce)) return false;
    m_nonces.insert(nonce, now);
    return true;
}

void Instrument::tick()
{
    const qint64 now = nowMs();
    for (const QString &id : QStringList(m_order)) {
        auto it = m_commands.find(id);
        if (it == m_commands.end() || !it->isOpen()) continue;
        if (it->deadlineMs <= now) {
            setStatus(*it, QStringLiteral("timed_out"));
            logMessage(QStringLiteral("nucleo→controller"), it->by, {}, QStringLiteral("timed_out"), id, {});
        } else if (it->status == QLatin1String("delivered") && now - it->deliveredMs > qint64(m_config.ackTimeoutS) * 1000) {
            setStatus(*it, QStringLiteral("queued"), {{"redelivery", true}, {"reason", "no acknowledgement"}});
        }
    }
    for (auto it = m_eventIds.begin(); it != m_eventIds.end();)
        it = now - it.value() > 3600000 ? m_eventIds.erase(it) : std::next(it);
    if (m_lease && m_lease->expiresMs <= now) endLease(QStringLiteral("expired"), QStringLiteral("not renewed"));
    pruneOld();
    updateOnline();
    deliverToWaiting();
}

// ---------------------------------------------------------------- lease

bool Instrument::isControlCommand(const QString &name) const
{
    // A command the agent published with "control": false only reads; every other command (also when no
    // list is published) changes the instrument and needs the lease.
    for (const auto &v : m_agentCommands) {
        const QJsonObject c = v.toObject();
        if (c.value("name").toString() == name) return c.value("control").toBool(true);
    }
    return true;
}

QJsonObject Instrument::leaseJson() const
{
    return {{"remote", m_lease ? QJsonValue(m_lease->toJson()) : QJsonValue()},
            {"local", QJsonObject{{"taken", m_localControl}, {"by", m_localBy},
                                  {"since", m_localSince.isEmpty() ? QJsonValue() : QJsonValue(m_localSince)}}}};
}

void Instrument::saveLease()
{
    QString e;
    if (!writeJsonAtomic(m_dir + QStringLiteral("/lease.json"), leaseJson(), &e))
        qCritical().noquote() << "instrument" << m_config.name << ":" << e;
}

void Instrument::announceLease()
{
    saveLease();
    append(QStringLiteral("lease"), leaseJson(), {}, QStringLiteral("nucleo"));
    for (const auto &w : std::as_const(m_agentWaits)) { w->timer->stop(); w->timer->deleteLater(); w->done(pollAnswer(QJsonArray())); }
    m_agentWaits.clear();
}

void Instrument::endLease(const QString &state, const QString &reason)
{
    if (!m_lease) return;
    const InstrumentLease old = *m_lease;
    m_lease.reset();
    logMessage(QStringLiteral("nucleo"), old.by, {}, QStringLiteral("lease_") + state, {}, {{"lease", old.toJson()}, {"reason", reason}});
    // Control commands not yet delivered under this lease are not delivered any more.
    for (const QString &id : QStringList(m_order)) {
        InstrumentCommand &c = m_commands[id];
        if (c.status == QLatin1String("queued") && c.leaseId == old.id)
            setStatus(c, QStringLiteral("cancelled"), {{"reason", QStringLiteral("lease %1: %2").arg(state, reason)}});
    }
    announceLease();
    append(QStringLiteral("lease"), {{"state", state}, {"lease_id", old.id}, {"reason", reason}}, {}, QStringLiteral("nucleo"));
}

void Instrument::setLocal(bool taken, const QString &by, const QString &reason)
{
    m_localControl = taken;
    m_localBy = taken ? by : QString();
    m_localSince = taken ? isoNow() : QString();
    logMessage(QStringLiteral("nucleo"), by, {}, taken ? QStringLiteral("local_control_taken") : QStringLiteral("local_control_released"), {}, {{"reason", reason}});
    if (taken && m_lease) endLease(QStringLiteral("revoked"), QStringLiteral("the local operator took control"));
    else announceLease();
}

InstrumentResult Instrument::requestLease(const QJsonObject &body, const QString &by, const QString &address)
{
    const QString onBehalf = body.value("on_behalf_of").toString();
    logMessage(QStringLiteral("controller→nucleo"), by + (onBehalf.isEmpty() ? QString() : QStringLiteral(" for ") + onBehalf), address,
               QStringLiteral("lease_request"), {}, body);
    const int ttl = leaseTtl(body);
    if (ttl < 0) return {400, QStringLiteral("bad_request"), QStringLiteral("ttl_s must be 30-3600"), {}};
    static const QRegularExpression printable(QStringLiteral("^[\\x20-\\x7E]{0,128}$"));
    if (!printable.match(onBehalf).hasMatch())
        return {400, QStringLiteral("bad_request"), QStringLiteral("on_behalf_of: at most 128 printable ASCII characters"), {}};
    if (m_localControl)
        return {409, QStringLiteral("local_control"), QStringLiteral("the local operator of %1 has control (since %2)").arg(m_config.name, m_localSince), leaseJson()};
    const qint64 expiresMs = nowMs() + qint64(ttl) * 1000;
    const QString expires = toIso(QDateTime::fromMSecsSinceEpoch(expiresMs, QTimeZone::UTC));
    if (m_lease) {
        if (!isHolder(by, onBehalf))
            return {409, QStringLiteral("lease_held"), QStringLiteral("remote control of %1 is held by %2 until %3").arg(m_config.name, holderName(), m_lease->expires),
                    leaseJson()};
        m_lease->expires = expires; // the same holder asks again: renewed
        m_lease->expiresMs = expiresMs;
        saveLease();
        return {200, {}, {}, m_lease->toJson()};
    }
    InstrumentLease l;
    l.id = QStringLiteral("l-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(13);
    l.by = by;
    l.onBehalfOf = onBehalf;
    l.granted = isoNow();
    l.expires = expires;
    l.expiresMs = expiresMs;
    m_lease = l;
    logMessage(QStringLiteral("nucleo→controller"), by, address, QStringLiteral("lease_granted"), {}, l.toJson());
    announceLease();
    return {201, {}, {}, l.toJson()};
}

InstrumentResult Instrument::renewLease(const QJsonObject &body, const QString &by, const QString &address)
{
    const QString onBehalf = body.value("on_behalf_of").toString();
    logMessage(QStringLiteral("controller→nucleo"), by + (onBehalf.isEmpty() ? QString() : QStringLiteral(" for ") + onBehalf), address,
               QStringLiteral("lease_renew"), {}, body);
    const int ttl = leaseTtl(body);
    if (ttl < 0) return {400, QStringLiteral("bad_request"), QStringLiteral("ttl_s must be 30-3600"), {}};
    if (m_localControl)
        return {409, QStringLiteral("local_control"), QStringLiteral("the local operator of %1 has control (since %2)").arg(m_config.name, m_localSince), leaseJson()};
    if (!m_lease)
        return {409, QStringLiteral("lease_required"), QStringLiteral("no remote control lease of %1 is held (expired, released or revoked); ask for one with POST /instruments/%1/lease").arg(m_config.name), leaseJson()};
    if (!isHolder(by, onBehalf))
        return {409, QStringLiteral("lease_held"), QStringLiteral("remote control of %1 is held by %2 until %3").arg(m_config.name, holderName(), m_lease->expires), leaseJson()};
    m_lease->expiresMs = nowMs() + qint64(ttl) * 1000;
    m_lease->expires = toIso(QDateTime::fromMSecsSinceEpoch(m_lease->expiresMs, QTimeZone::UTC));
    saveLease();
    return {200, {}, {}, m_lease->toJson()};
}

InstrumentResult Instrument::releaseLease(const QJsonObject &body, const QString &by, bool admin, const QString &address)
{
    const QString onBehalf = body.value("on_behalf_of").toString();
    logMessage(QStringLiteral("controller→nucleo"), by + (onBehalf.isEmpty() ? QString() : QStringLiteral(" for ") + onBehalf), address,
               QStringLiteral("lease_release"), {}, body);
    const bool force = admin && body.value("force").toBool();
    // Nothing held, or held by someone else without force: nothing is released. Only the second is an error
    // (a sign-out releases whatever its user may hold, and finds nothing when the lease already ended).
    if (!m_lease) {
        QJsonObject o = leaseJson();
        o.insert("released", false);
        return {200, {}, {}, o};
    }
    const bool holder = isHolder(by, onBehalf);
    if (!holder && !force)
        return {409, QStringLiteral("lease_held"), QStringLiteral("remote control of %1 is held by %2 until %3; only its holder releases it (an admin may with \"force\": true)")
                                                       .arg(m_config.name, holderName(), m_lease->expires), leaseJson()};
    endLease(QStringLiteral("released"), holder ? QStringLiteral("released by its holder") : QStringLiteral("released by admin %1 (force)").arg(by));
    QJsonObject o = leaseJson();
    o.insert("released", true);
    return {200, {}, {}, o};
}

InstrumentResult Instrument::agentLease(const QJsonObject &body, const QString &address)
{
    m_lastSeenMs = nowMs();
    m_lastSeen = isoNow();
    logMessage(QStringLiteral("agent→nucleo"), m_agentId, address, QStringLiteral("lease"), {}, body);
    if (!body.value("local").isBool()) return {400, QStringLiteral("bad_request"), QStringLiteral("local (true or false) is required"), {}};
    const bool taken = body.value("local").toBool();
    if (taken != m_localControl || (taken && body.value("by").toString() != m_localBy))
        setLocal(taken, body.value("by").toString(), QStringLiteral("reported by the agent"));
    return {200, {}, {}, {{"lease", leaseJson()}}};
}

// ---------------------------------------------------------------- hub

InstrumentHub::InstrumentHub(QObject *parent)
    : QObject(parent), m_bootId(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
    connect(&m_tick, &QTimer::timeout, this, [this] {
        for (auto *i : std::as_const(m_instruments)) i->tick();
        syncMaria();
    });
}

InstrumentHub::~InstrumentHub() = default;

void InstrumentHub::shutdown()
{
    m_tick.stop();
    for (auto *i : std::as_const(m_instruments)) i->releaseWaiters();
}

QStringList InstrumentHub::names() const
{
    QStringList n = m_instruments.keys();
    n.sort();
    return n;
}

bool InstrumentHub::load(const Config &config, QString *error)
{
    m_config = &config;
    const QString registrationDir = config.instrumentsDir, dataDir = config.instrumentsDataDir;
    if (registrationDir.isEmpty()) return true;
    const QDir reg(registrationDir);
    if (!reg.exists()) {
        if (error) *error = QStringLiteral("[instruments] dir %1 does not exist").arg(registrationDir);
        return false;
    }
    static const QRegularExpression nameRx(QStringLiteral("^[a-z0-9][a-z0-9_-]{0,63}$"));
    static const QStringList known = {"title", "simulator", "agent_networks", "controllers", "default_timeout_s", "ack_timeout_s", "lease_ttl_s", "training_cases"};
    for (const QString &file : reg.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        const QString path = reg.filePath(file);
        InstrumentConfig c;
        c.name = file.chopped(5);
        if (!nameRx.match(c.name).hasMatch()) {
            if (error) *error = QStringLiteral("%1: an instrument name is 1-64 characters a-z 0-9 _ - (from the file name)").arg(path);
            return false;
        }
        QJsonObject i;
        if (!readJsonObject(path, &i, error)) return false;
        for (auto it = i.begin(); it != i.end(); ++it)
            if (!known.contains(it.key())) {
                if (error) *error = QStringLiteral("%1: unknown field %2").arg(path, it.key());
                return false;
            }
        c.title = i.value("title").toString(c.name);
        c.simulator = i.value("simulator").toString();
        if (c.simulated() && c.simulator != QLatin1String("tem")) {
            if (error) *error = QStringLiteral("%1: unknown simulator %2 (built in: tem)").arg(path, c.simulator);
            return false;
        }
        c.defaultTimeoutS = i.value("default_timeout_s").toInt(60);
        c.ackTimeoutS = i.value("ack_timeout_s").toInt(10);
        c.leaseTtlS = i.value("lease_ttl_s").toInt(120);
        if (c.leaseTtlS < 30 || c.leaseTtlS > 3600) {
            if (error) *error = QStringLiteral("%1: lease_ttl_s must be 30-3600").arg(path);
            return false;
        }
        for (const auto &x : i.value("controllers").toArray()) c.controllers << x.toString();
        for (const auto &x : i.value("training_cases").toArray()) {
            if (trainingCase(x.toString()).isEmpty()) {
                if (error) *error = QStringLiteral("%1: training_cases: \"%2\" is not a case of the training store (docs/training-store.md §3.1)").arg(path, x.toString());
                return false;
            }
            c.trainingCases << x.toString();
        }
        for (const auto &x : i.value("agent_networks").toArray()) {
            const auto subnet = QHostAddress::parseSubnet(x.toString());
            if (subnet.first.isNull()) {
                if (error) *error = QStringLiteral("%1: invalid network %2").arg(path, x.toString());
                return false;
            }
            c.agentNetworks << subnet;
        }
        if (!c.simulated()) {
            if (c.agentNetworks.isEmpty()) {
                if (error) *error = QStringLiteral("%1: agent_networks is required (the agent's address or subnet)").arg(path);
                return false;
            }
            c.keyFile = reg.filePath(c.name + QStringLiteral(".key"));
            QFile k(c.keyFile);
            if (!k.open(QIODevice::ReadOnly)) {
                if (error) *error = QStringLiteral("%1: cannot read the key %2").arg(c.name, c.keyFile);
                return false;
            }
            c.key = QByteArray::fromBase64(k.readAll().trimmed());
            if (c.key.size() < 32) {
                if (error) *error = QStringLiteral("%1: %2 must hold at least 32 bytes, base64").arg(c.name, c.keyFile);
                return false;
            }
        }
        auto *inst = new Instrument(c, dataDir, m_bootId, this);
        if (!inst->load(error)) return false;
        m_instruments.insert(c.name, inst);
    }
    syncMaria();
    m_tick.start(1000);
    return true;
}

void InstrumentHub::syncMaria()
{
    // MariaDB is the third record: when it cannot be reached the instruments keep working and their rows
    // are brought up to date once it can (tried at most once a minute).
    bool behind = !m_db;
    for (auto *i : std::as_const(m_instruments)) behind = behind || i->records()->mariaBehind();
    if (!behind || m_instruments.isEmpty() || QDateTime::currentMSecsSinceEpoch() < m_nextMariaTry) return;
    m_nextMariaTry = QDateTime::currentMSecsSinceEpoch() + 60000;
    if (!m_db) {
        m_db = InstrumentDb::open(*m_config, &m_dbError);
        if (!m_db) {
            qWarning().noquote() << "instruments: MariaDB" << InstrumentDb::databaseName(*m_config) << ":" << m_dbError << "(retried in 60 s)";
            return;
        }
        qInfo().noquote() << "instruments: MariaDB" << m_db->name() << "open";
    }
    QString e;
    for (auto *i : std::as_const(m_instruments)) {
        const auto &c = i->config();
        if (!m_db->upsertInstrument(c.name, c.title, c.simulator, &e) || !i->records()->setMariaDb(m_db.get(), &e)) {
            qWarning().noquote() << "instruments: MariaDB" << c.name << ":" << e << "(reopened and retried in 60 s)";
            for (auto *j : std::as_const(m_instruments)) j->records()->setMariaDb(nullptr, nullptr);
            m_db.reset();
            m_dbError = e;
            return;
        }
    }
}

QJsonObject InstrumentHub::check(bool repair)
{
    QJsonArray out;
    int issues = 0, repaired = 0;
    for (const QString &n : names()) {
        const QJsonObject r = m_instruments.value(n)->records()->check(repair, m_db.get(), m_dbError);
        issues += r.value("issue_count").toInt();
        repaired += r.value("repaired").toInt();
        out.append(r);
    }
    return {{"instruments", out}, {"issues", issues}, {"repaired", repaired}};
}

QJsonObject InstrumentHub::checkOffline(const Config &config, bool repair)
{
    QJsonArray out;
    int issues = 0, repaired = 0;
    QString dbError;
    std::unique_ptr<InstrumentDb> db = InstrumentDb::open(config, &dbError);
    // Every instrument with data (registered now or not).
    const QStringList names = QDir(config.instrumentsDataDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &n : names) {
        InstrumentLog log(config.instrumentsDataDir + QLatin1Char('/') + n, n);
        QString e;
        QJsonObject r;
        if (!log.open(&e)) {
            r = {{"instrument", n}, {"issue_count", 1}, {"repaired", 0},
                 {"issues", QJsonArray{QJsonObject{{"record", "sqlite"}, {"issue", e}, {"repaired", false}}}}};
        } else {
            r = log.check(repair, db.get(), dbError);
        }
        issues += r.value("issue_count").toInt();
        repaired += r.value("repaired").toInt();
        out.append(r);
    }
    return {{"instruments", out}, {"issues", issues}, {"repaired", repaired}};
}

}
