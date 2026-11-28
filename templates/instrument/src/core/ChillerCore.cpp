#include "ChillerCore.h"

using namespace nucleo::app;

ChillerCore::ChillerCore(BackendFactory factory, SafetyPolicy policy, const QJsonObject &config, QObject *parent)
    : QObject(parent), m_router(QStringLiteral("chiller"), std::move(factory), std::move(policy), &m_state), m_poller(&m_state),
      m_timeoutMs(config.value("timeout_ms").toInt(2000))
{
    const int pollMs = config.value("poll_ms").toInt(1000);
    // A value not read again within 5 polls is unknown.
    m_state.define(QStringLiteral("chiller.temperature_c"), QStringLiteral("number"), 5 * pollMs);
    m_state.define(QStringLiteral("chiller.setpoint_c"), QStringLiteral("number"), 5 * pollMs);
    m_state.define(QStringLiteral("chiller.running"), QStringLiteral("bool"), 5 * pollMs);
    m_state.define(QStringLiteral("chiller.model"), QStringLiteral("string"), 0);
    m_state.define(QStringLiteral("chiller.source"), QStringLiteral("string"), 0);
    m_state.define(QStringLiteral("control.local"), QStringLiteral("bool"), 0);
    m_state.define(QStringLiteral("control.local_by"), QStringLiteral("string"), 0);
    m_state.define(QStringLiteral("control.remote"), QStringLiteral("string"), 0);
    m_state.set(QStringLiteral("control.local"), false);
    m_state.set(QStringLiteral("control.local_by"), QString());
    m_state.set(QStringLiteral("control.remote"), QString());
    m_poller.add(&m_router, QStringLiteral("Chiller.Temperature"), QStringLiteral("chiller.temperature_c"), pollMs, m_timeoutMs);
    m_poller.add(&m_router, QStringLiteral("Chiller.Setpoint"), QStringLiteral("chiller.setpoint_c"), pollMs, m_timeoutMs);
    m_poller.add(&m_router, QStringLiteral("Chiller.Running"), QStringLiteral("chiller.running"), pollMs, m_timeoutMs);
    connect(&m_poller, &Poller::readFailed, this, [this](const QString &target, const QString &code, const QString &message) {
        emit log(QStringLiteral("warning"), QStringLiteral("device_read_failed"), {{"target", target}, {"code", code}, {"message", message}});
    });
    connect(&m_router, &DeviceRouter::stuck, this, [this](const QString &what) { emit log(QStringLiteral("error"), QStringLiteral("device_stuck"), {{"call", what}}); });
    connect(&m_router, &DeviceRouter::recovered, this, [this](const QString &what, qint64 ms) {
        emit log(QStringLiteral("warning"), QStringLiteral("device_recovered"), {{"call", what}, {"ms", ms}});
    });
    registerCommands();
    // Remote control commands only while a lease is held and the local operator has not taken control.
    m_commands.setRemoteControlAllowed([this] { return !m_localControl && m_remoteLease.value("remote").isObject(); });
}

void ChillerCore::start()
{
    m_router.open(m_timeoutMs, [this](bool ok, const QString &error) {
        emit log(ok ? QStringLiteral("info") : QStringLiteral("error"), QStringLiteral("device_open"), {{"ok", ok}, {"error", error}, {"source", m_router.source()}});
        if (!ok) return;
        m_state.set(QStringLiteral("chiller.source"), m_router.source());
        m_router.request({QStringLiteral("read"), QStringLiteral("Chiller.Model"), {}, {}}, m_timeoutMs, [this](const DeviceResponse &r) {
            if (r.ok) m_state.set(QStringLiteral("chiller.model"), r.value);
        });
        m_poller.start();
    });
}

void ChillerCore::device(const DeviceRequest &r, const QString &stateKey, const QString &resultKey, Reply reply)
{
    m_router.request(r, m_timeoutMs, [this, stateKey, resultKey, reply](const DeviceResponse &resp) {
        if (!resp.ok) { reply(false, {}, QStringLiteral("%1: %2").arg(resp.code, resp.message)); return; }
        if (!stateKey.isEmpty()) m_state.set(stateKey, resp.value);
        reply(true, {{resultKey, resp.value}, {"source", resp.source}}, {});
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
    // The commands' argument specs repeat the allow-list's ranges so that a refusal names the argument;
    // the allow-list still checks every device request, whoever sends it.
    m_commands.add({QStringLiteral("get_state"), QStringLiteral("The chiller's state"), {}, false, true},
                   [this](const QJsonObject &, const CallContext &ctx, Reply reply) {
                       reply(true, ctx.source == Source::Local ? m_state.detailed() : m_state.snapshot(), {});
                   });
    m_commands.add({QStringLiteral("set_setpoint"), QStringLiteral("Set the temperature setpoint"),
                    {ArgSpec{QStringLiteral("value"), QStringLiteral("number"), true, 4.0, 40.0, {}, 0, QStringLiteral("degrees C")}}, true, true},
                   [this](const QJsonObject &a, const CallContext &, Reply reply) {
                       device({QStringLiteral("write"), QStringLiteral("Chiller.Setpoint"), a.value("value"), {}}, QStringLiteral("chiller.setpoint_c"),
                              QStringLiteral("setpoint_c"), reply);
                   });
    m_commands.add({QStringLiteral("start"), QStringLiteral("Start cooling (refused when the bath is above 35 °C)"), {}, true, true},
                   [this](const QJsonObject &, const CallContext &, Reply reply) {
                       device({QStringLiteral("call"), QStringLiteral("Chiller.Start"), {}, {}}, QStringLiteral("chiller.running"), QStringLiteral("running"), reply);
                   });
    m_commands.add({QStringLiteral("stop"), QStringLiteral("Stop cooling"), {}, true, true},
                   [this](const QJsonObject &, const CallContext &, Reply reply) {
                       device({QStringLiteral("call"), QStringLiteral("Chiller.Stop"), {}, {}}, QStringLiteral("chiller.running"), QStringLiteral("running"), reply);
                   });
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
    m_commands.add({QStringLiteral("allowlist"), QStringLiteral("The device allow-list"), {}, false, false},
                   [this](const QJsonObject &, const CallContext &, Reply reply) {
                       reply(true, {{"entries", m_router.policy().entries()}, {"source", m_router.source()}}, {});
                   });
}
