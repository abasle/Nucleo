#include "nucleo/app/Devices.h"

#include <QFile>
#include <QJsonDocument>
#include <cmath>
#include <exception>

namespace nucleo::app {

QJsonObject DeviceRequest::toJson() const
{
    QJsonObject o{{"op", op}, {"target", target}};
    if (!value.isUndefined() && !value.isNull()) o.insert("value", value);
    if (!args.isEmpty()) o.insert("args", args);
    return o;
}

QJsonObject DeviceResponse::toJson() const
{
    QJsonObject o{{"ok", ok}, {"source", source}};
    if (ok) o.insert("value", value);
    else o.insert("error", QJsonObject{{"code", code}, {"message", message}});
    return o;
}

// ---------------------------------------------------------------- policy

namespace {
bool parseSpec(const QJsonObject &o, const QString &name, ArgSpec *spec, QString *error)
{
    static const QStringList types{"int", "number", "bool", "string", "object", "array"};
    spec->name = name.isEmpty() ? o.value("name").toString() : name;
    spec->type = o.value("type").toString();
    if (!types.contains(spec->type)) {
        if (error) *error = QStringLiteral("%1: type must be one of %2").arg(spec->name, types.join(QStringLiteral(", ")));
        return false;
    }
    spec->required = o.value("required").toBool(true);
    if (o.contains("min")) spec->min = o.value("min").toDouble();
    if (o.contains("max")) spec->max = o.value("max").toDouble();
    for (const auto &c : o.value("choices").toArray()) spec->choices << c.toString();
    spec->maxLength = o.value("max_length").toInt(1024);
    spec->description = o.value("description").toString();
    return true;
}

// The same checks as the command registry's, for one value.
bool checkValue(const ArgSpec &a, const QJsonValue &v, QString *why)
{
    auto fail = [&](const QString &w) { *why = w; return false; };
    if (a.type == QLatin1String("int") || a.type == QLatin1String("number")) {
        if (!v.isDouble() || !std::isfinite(v.toDouble())) return fail(QStringLiteral("a number is required"));
        const double d = v.toDouble();
        if (a.type == QLatin1String("int") && std::floor(d) != d) return fail(QStringLiteral("an integer is required"));
        if (a.min && d < *a.min) return fail(QStringLiteral("below the minimum %1").arg(*a.min));
        if (a.max && d > *a.max) return fail(QStringLiteral("above the maximum %1").arg(*a.max));
        return true;
    }
    if (a.type == QLatin1String("bool")) return v.isBool() || fail(QStringLiteral("true or false is required"));
    if (a.type == QLatin1String("string")) {
        if (!v.isString()) return fail(QStringLiteral("a string is required"));
        if (v.toString().size() > a.maxLength) return fail(QStringLiteral("at most %1 characters").arg(a.maxLength));
        if (!a.choices.isEmpty() && !a.choices.contains(v.toString())) return fail(QStringLiteral("one of %1").arg(a.choices.join(QStringLiteral(", "))));
        return true;
    }
    if (a.type == QLatin1String("object")) return v.isObject() || fail(QStringLiteral("a JSON object is required"));
    return v.isArray() || fail(QStringLiteral("a JSON array is required"));
}
}

bool SafetyPolicy::load(const QJsonObject &list, QString *error)
{
    m_entries.clear();
    m_last.clear();
    m_list = list.value("entries").toArray();
    static const QStringList known{"target", "kind", "value", "args", "min_interval_ms", "when", "help"};
    for (const auto &v : std::as_const(m_list)) {
        const QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it)
            if (!known.contains(it.key())) {
                if (error) *error = QStringLiteral("allow-list: unknown field %1 in %2").arg(it.key(), o.value("target").toString());
                return false;
            }
        Entry e;
        e.target = o.value("target").toString();
        e.kind = o.value("kind").toString();
        if (e.target.isEmpty() || (e.kind != QLatin1String("read") && e.kind != QLatin1String("write") && e.kind != QLatin1String("call"))) {
            if (error) *error = QStringLiteral("allow-list: every entry needs a target and a kind (read, write, call): %1")
                                    .arg(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
            return false;
        }
        if (e.kind == QLatin1String("write")) {
            if (!o.value("value").isObject() || !parseSpec(o.value("value").toObject(), QStringLiteral("value"), &e.value, error)) {
                if (error && error->isEmpty()) *error = QStringLiteral("allow-list: %1: a write needs a value spec").arg(e.target);
                return false;
            }
            e.hasValue = true;
        }
        for (const auto &a : o.value("args").toArray()) {
            ArgSpec s;
            if (!parseSpec(a.toObject(), {}, &s, error) || s.name.isEmpty()) {
                if (error && error->isEmpty()) *error = QStringLiteral("allow-list: %1: every argument needs a name").arg(e.target);
                return false;
            }
            e.args << s;
        }
        e.minIntervalMs = o.value("min_interval_ms").toInt(0);
        for (const auto &w : o.value("when").toArray()) {
            const QJsonObject c = w.toObject();
            Condition cond{c.value("state").toString(), c.value("equals"), {}, {}, c.value("message").toString()};
            if (c.contains("min")) cond.min = c.value("min").toDouble();
            if (c.contains("max")) cond.max = c.value("max").toDouble();
            if (cond.state.isEmpty()) {
                if (error) *error = QStringLiteral("allow-list: %1: a \"when\" condition needs a state key").arg(e.target);
                return false;
            }
            e.when << cond;
        }
        const QString key = e.kind + QLatin1Char(' ') + e.target;
        if (m_entries.contains(key)) {
            if (error) *error = QStringLiteral("allow-list: %1 is listed twice").arg(key);
            return false;
        }
        m_entries.insert(key, e);
    }
    return true;
}

bool SafetyPolicy::loadFile(const QString &path, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot read the allow-list %1").arg(path);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!d.isObject()) {
        if (error) *error = QStringLiteral("%1: %2").arg(path, pe.errorString());
        return false;
    }
    return load(d.object(), error);
}

DeviceResponse SafetyPolicy::check(const DeviceRequest &r, const StateStore *state) const
{
    const auto it = m_entries.constFind(r.op + QLatin1Char(' ') + r.target);
    if (it == m_entries.cend()) {
        bool other = false;
        for (const char *k : {"read", "write", "call"}) other = other || m_entries.contains(QLatin1String(k) + QLatin1Char(' ') + r.target);
        return other ? DeviceResponse::failure(QStringLiteral("wrong_kind"), QStringLiteral("%1 %2 is not allowed").arg(r.op, r.target))
                     : DeviceResponse::failure(QStringLiteral("unknown_target"), QStringLiteral("%1 is not in the allow-list").arg(r.target));
    }
    const Entry &e = *it;
    QString why;
    if (e.kind == QLatin1String("write") && !checkValue(e.value, r.value, &why))
        return DeviceResponse::failure(QStringLiteral("bad_value"), QStringLiteral("%1: %2").arg(r.target, why));
    if (e.kind != QLatin1String("call") && !r.args.isEmpty())
        return DeviceResponse::failure(QStringLiteral("bad_argument"), QStringLiteral("%1 takes no arguments").arg(r.target));
    for (auto a = r.args.begin(); a != r.args.end(); ++a) {
        bool known = false;
        for (const ArgSpec &s : e.args) known = known || s.name == a.key();
        if (!known) return DeviceResponse::failure(QStringLiteral("bad_argument"), QStringLiteral("%1: unknown argument %2").arg(r.target, a.key()));
    }
    for (const ArgSpec &s : e.args) {
        if (!r.args.contains(s.name)) {
            if (s.required) return DeviceResponse::failure(QStringLiteral("bad_argument"), QStringLiteral("%1: %2 is required").arg(r.target, s.name));
            continue;
        }
        if (!checkValue(s, r.args.value(s.name), &why))
            return DeviceResponse::failure(QStringLiteral("bad_argument"), QStringLiteral("%1: %2: %3").arg(r.target, s.name, why));
    }
    for (const Condition &c : e.when) {
        const Reading v = state ? state->get(c.state) : Reading{};
        bool ok = !v.stale && !v.value.isNull();
        if (ok && !c.equals.isUndefined()) ok = v.value == c.equals;
        if (ok && (c.min || c.max)) ok = v.value.isDouble() && (!c.min || v.value.toDouble() >= *c.min) && (!c.max || v.value.toDouble() <= *c.max);
        if (!ok)
            return DeviceResponse::failure(QStringLiteral("not_allowed_now"),
                                           QStringLiteral("%1: %2").arg(r.target, c.message.isEmpty() ? QStringLiteral("%1 does not allow it now").arg(c.state) : c.message));
    }
    if (e.minIntervalMs > 0) {
        const auto last = m_last.constFind(r.op + QLatin1Char(' ') + r.target);
        if (last != m_last.cend() && last->isValid() && last->elapsed() < e.minIntervalMs)
            return DeviceResponse::failure(QStringLiteral("too_soon"), QStringLiteral("%1: at most once per %2 ms").arg(r.target).arg(e.minIntervalMs));
    }
    return DeviceResponse::success({}, {});
}

void SafetyPolicy::accepted(const DeviceRequest &r)
{
    m_last[r.op + QLatin1Char(' ') + r.target].start();
}

// ---------------------------------------------------------------- router

DeviceRouter::DeviceRouter(const QString &name, BackendFactory factory, SafetyPolicy policy, const StateStore *state, QObject *parent)
    : QObject(parent), m_name(name), m_factory(std::move(factory)), m_policy(std::move(policy)), m_state(state), m_worker(name),
      m_backend(std::make_shared<std::unique_ptr<Backend>>())
{
    connect(&m_worker, &Worker::stuck, this, &DeviceRouter::stuck);
    connect(&m_worker, &Worker::recovered, this, &DeviceRouter::recovered);
}

DeviceRouter::~DeviceRouter()
{
    // The backend is destroyed on its own thread (it may hold a COM apartment or a port).
    auto backend = m_backend;
    if (!m_worker.isStuck()) m_worker.run(QStringLiteral("close"), [backend] { backend->reset(); return JobResult::success(); }, 3000, [](const JobResult &) {});
}

void DeviceRouter::open(int timeoutMs, std::function<void(bool, const QString &)> done)
{
    auto backend = m_backend;
    auto factory = m_factory;
    m_worker.run(QStringLiteral("open"), [backend, factory] {
        *backend = factory();
        if (!*backend) return JobResult::failure(QStringLiteral("no backend"));
        QString e;
        if (!(*backend)->open(&e)) return JobResult::failure(e.isEmpty() ? QStringLiteral("open failed") : e);
        return JobResult::success((*backend)->source());
    }, timeoutMs, [this, done](const JobResult &r) {
        m_open = r.ok;
        if (r.ok) m_source = r.value.toString();
        done(r.ok, r.error);
    });
}

void DeviceRouter::reopen(int timeoutMs, std::function<void(bool, const QString &)> done)
{
    m_open = false;
    auto backend = m_backend;
    m_worker.run(QStringLiteral("close"), [backend] { backend->reset(); return JobResult::success(); }, timeoutMs, [](const JobResult &) {});
    open(timeoutMs, std::move(done));
}

void DeviceRouter::request(const DeviceRequest &r, int timeoutMs, Done done)
{
    // Refusals never reach the backend.
    DeviceResponse refusal = m_policy.check(r, m_state);
    if (!refusal.ok) { refusal.source = m_source; done(refusal); return; }
    if (!m_open) { done(DeviceResponse::failure(QStringLiteral("not_connected"), QStringLiteral("%1 is not open").arg(m_name), m_source)); return; }
    if (m_worker.isStuck()) {
        // A call that cannot be cancelled is still running: everything else waits for it to return.
        done(DeviceResponse::failure(QStringLiteral("stuck"), QStringLiteral("%1 has not answered an earlier call").arg(m_name), m_source));
        return;
    }
    m_policy.accepted(r);
    auto backend = m_backend;
    const QString source = m_source;
    m_worker.run(r.op + QLatin1Char(' ') + r.target, [backend, r] {
        if (!*backend) return JobResult::failure(QStringLiteral("not_connected"));
        const DeviceResponse resp = (*backend)->execute(r);
        return resp.ok ? JobResult::success(resp.toJson()) : JobResult::failure(QString::fromUtf8(QJsonDocument(resp.toJson()).toJson(QJsonDocument::Compact)));
    }, timeoutMs, [done, source](const JobResult &j) {
        if (j.ok) {
            const QJsonObject o = j.value.toObject();
            done(DeviceResponse::success(o.value("value"), o.value("source").toString(source)));
            return;
        }
        const QJsonObject o = QJsonDocument::fromJson(j.error.toUtf8()).object();
        if (!o.isEmpty()) {
            const QJsonObject err = o.value("error").toObject();
            done(DeviceResponse::failure(err.value("code").toString(QStringLiteral("device_error")), err.value("message").toString(), o.value("source").toString(source)));
        } else {
            const bool timeout = j.error.contains(QLatin1String("(timeout)"));
            done(DeviceResponse::failure(timeout ? QStringLiteral("timeout") : QStringLiteral("device_error"), j.error, source));
        }
    });
}

// ---------------------------------------------------------------- poller

void Poller::add(DeviceRouter *router, const QString &target, const QString &stateKey, int intervalMs, int timeoutMs)
{
    auto item = std::make_shared<Item>(Item{router, target, stateKey, timeoutMs, new QTimer(this)});
    item->timer->setInterval(intervalMs);
    std::weak_ptr<Item> weak = item;
    item->read = [this, weak] {
        auto it = weak.lock();
        if (!it || it->pending) return;
        it->pending = true;
        it->router->request({QStringLiteral("read"), it->target, {}, {}}, it->timeoutMs, [this, weak](const DeviceResponse &r) {
            auto it = weak.lock();
            if (!it) return;
            it->pending = false;
            if (r.ok && m_state->set(it->key, r.value)) return;
            m_state->setUnknown(it->key);
            emit readFailed(it->target, r.ok ? QStringLiteral("bad_value") : r.code, r.ok ? QStringLiteral("value of the wrong type") : r.message);
        });
    };
    connect(item->timer, &QTimer::timeout, this, [weak] { if (auto it = weak.lock()) it->read(); });
    m_items << item;
}

void Poller::start()
{
    for (const auto &i : std::as_const(m_items)) {
        i->timer->start();
        i->read(); // a first read now
    }
}

void Poller::stop()
{
    for (const auto &i : std::as_const(m_items)) i->timer->stop();
}

}
