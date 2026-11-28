#include "ChillerCore.h"

using namespace nucleo::app;

ChillerCore::ChillerCore(std::unique_ptr<ChillerDevice> device, const QJsonObject &config, QObject *parent)
    : QObject(parent), m_device(std::move(device)), m_worker(QStringLiteral("chiller-device")),
      m_timeoutMs(config.value("timeout_ms").toInt(2000))
{
    const int pollMs = config.value("poll_ms").toInt(1000);
    // A value not read again within 5 polls is unknown.
    m_state.define(QStringLiteral("chiller.temperature_c"), QStringLiteral("number"), 5 * pollMs);
    m_state.define(QStringLiteral("chiller.setpoint_c"), QStringLiteral("number"), 5 * pollMs);
    m_state.define(QStringLiteral("chiller.running"), QStringLiteral("bool"), 5 * pollMs);
    m_state.define(QStringLiteral("chiller.model"), QStringLiteral("string"), 0);
    m_state.define(QStringLiteral("control.local"), QStringLiteral("bool"), 0);
    m_state.define(QStringLiteral("control.local_by"), QStringLiteral("string"), 0);
    m_state.define(QStringLiteral("control.remote"), QStringLiteral("string"), 0);
    m_state.set(QStringLiteral("control.local"), false);
    m_state.set(QStringLiteral("control.local_by"), QString());
    m_state.set(QStringLiteral("control.remote"), QString());
    m_poll.setInterval(pollMs);
    connect(&m_poll, &QTimer::timeout, this, &ChillerCore::poll);
    connect(&m_worker, &Worker::stuck, this, [this](const QString &what) {
        emit log(QStringLiteral("error"), QStringLiteral("device_stuck"), {{"call", what}});
    });
    connect(&m_worker, &Worker::recovered, this, [this](const QString &what, qint64 ms) {
        emit log(QStringLiteral("warning"), QStringLiteral("device_recovered"), {{"call", what}, {"ms", ms}});
    });
    registerCommands();
    // Remote control commands only while a lease is held and the local operator has not taken control.
    m_commands.setRemoteControlAllowed([this] { return !m_localControl && m_remoteLease.value("remote").isObject(); });
}

void ChillerCore::start()
{
    call(QStringLiteral("open"), [](ChillerDevice &d) {
        d.open();
        return JobResult::success(d.model());
    }, [this](bool ok, const QJsonObject &r, const QString &e) {
        if (ok) m_state.set(QStringLiteral("chiller.model"), r.value("value"));
        emit log(ok ? QStringLiteral("info") : QStringLiteral("error"), QStringLiteral("device_open"), ok ? r : QJsonObject{{"error", e}});
    });
    poll();
    m_poll.start();
}

void ChillerCore::call(const QString &what, std::function<JobResult(ChillerDevice &)> job, Reply reply)
{
    ChillerDevice *d = m_device.get();
    m_worker.run(what, [d, job] { return job(*d); }, m_timeoutMs, [reply](const JobResult &r) {
        reply(r.ok, r.ok ? QJsonObject{{"value", r.value}} : QJsonObject(), r.error);
    });
}

void ChillerCore::poll()
{
    if (m_worker.pending() > 0) return; // the last read is not back yet (or the device is stuck)
    call(QStringLiteral("read"), [](ChillerDevice &d) {
        return JobResult::success(QJsonObject{{"t", d.temperature()}, {"s", d.setpoint()}, {"r", d.running()}});
    }, [this](bool ok, const QJsonObject &r, const QString &e) {
        if (!ok) {
            for (const char *k : {"chiller.temperature_c", "chiller.setpoint_c", "chiller.running"}) m_state.setUnknown(QLatin1String(k));
            emit log(QStringLiteral("warning"), QStringLiteral("device_read_failed"), {{"error", e}});
            return;
        }
        const QJsonObject v = r.value("value").toObject();
        m_state.set(QStringLiteral("chiller.temperature_c"), v.value("t"));
        m_state.set(QStringLiteral("chiller.setpoint_c"), v.value("s"));
        m_state.set(QStringLiteral("chiller.running"), v.value("r"));
    });
}

void ChillerCore::setLocalControl(bool taken, const QString &by)
{
    if (taken == m_localControl && by == m_localBy) return;
    m_localControl = taken;
    m_localBy = taken ? by : QString();
    m_state.set(QStringLiteral("control.local"), taken);
    m_state.set(QStringLiteral("control.local_by"), m_localBy);
    emit log(QStringLiteral("info"), taken ? QStringLiteral("local_control_taken") : QStringLiteral("local_control_released"), {{"by", by}});
    emit localControlChanged(taken, m_localBy);
}

void ChillerCore::setRemoteLease(const QJsonObject &lease)
{
    m_remoteLease = lease;
    const QJsonObject r = lease.value("remote").toObject();
    const QString who = r.isEmpty() ? QString() : (r.value("on_behalf_of").toString().isEmpty() ? r.value("by").toString() : r.value("on_behalf_of").toString());
    m_state.set(QStringLiteral("control.remote"), r.isEmpty() ? QString() : QStringLiteral("%1 until %2").arg(who, r.value("expires").toString()));
}

void ChillerCore::registerCommands()
{
    m_commands.add({QStringLiteral("get_state"), QStringLiteral("The chiller's state"), {}, false, true},
                   [this](const QJsonObject &, const CallContext &ctx, Reply reply) {
                       reply(true, ctx.source == Source::Local ? m_state.detailed() : m_state.snapshot(), {});
                   });
    m_commands.add({QStringLiteral("set_setpoint"), QStringLiteral("Set the temperature setpoint"),
                    {ArgSpec{QStringLiteral("value"), QStringLiteral("number"), true, 4.0, 40.0, {}, 0, QStringLiteral("degrees C")}}, true, true},
                   [this](const QJsonObject &a, const CallContext &, Reply reply) {
                       const double v = a.value("value").toDouble();
                       call(QStringLiteral("set_setpoint"), [v](ChillerDevice &d) { d.setSetpoint(v); return JobResult::success(v); },
                            [this, reply](bool ok, const QJsonObject &r, const QString &e) {
                                if (ok) m_state.set(QStringLiteral("chiller.setpoint_c"), r.value("value"));
                                reply(ok, ok ? QJsonObject{{"setpoint_c", r.value("value")}} : QJsonObject(), e);
                            });
                   });
    for (const bool on : {true, false}) {
        m_commands.add({on ? QStringLiteral("start") : QStringLiteral("stop"), on ? QStringLiteral("Start cooling") : QStringLiteral("Stop cooling"), {}, true, true},
                       [this, on](const QJsonObject &, const CallContext &, Reply reply) {
                           call(on ? QStringLiteral("start") : QStringLiteral("stop"), [on](ChillerDevice &d) { d.setRunning(on); return JobResult::success(on); },
                                [this, reply](bool ok, const QJsonObject &r, const QString &e) {
                                    if (ok) m_state.set(QStringLiteral("chiller.running"), r.value("value"));
                                    reply(ok, ok ? QJsonObject{{"running", r.value("value")}} : QJsonObject(), e);
                                });
                       });
    }
    // Local only (not offered through Nucleo).
    m_commands.add({QStringLiteral("take_control"), QStringLiteral("The local operator takes control (remote control stops)"),
                    {ArgSpec{QStringLiteral("by"), QStringLiteral("string"), false, {}, {}, {}, 64}}, true, false},
                   [this](const QJsonObject &a, const CallContext &ctx, Reply reply) {
                       setLocalControl(true, a.value("by").toString(ctx.client));
                       reply(true, {{"local", true}}, {});
                   });
    m_commands.add({QStringLiteral("release_control"), QStringLiteral("The local operator gives control back"), {}, true, false},
                   [this](const QJsonObject &, const CallContext &, Reply reply) {
                       setLocalControl(false, {});
                       reply(true, {{"local", false}}, {});
                   });
}
