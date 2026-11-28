#include "ChillerServer.h"
#include "ChillerBackend.h"

#include "nucleo/app/JsonLog.h"

#include <QCoreApplication>
#include <QPointer>
#include <QTimer>

using namespace nucleo;
using app::JsonLog;

namespace {
app::Level level(const QString &l)
{
    return l == QLatin1String("error") ? app::Level::Error : l == QLatin1String("warning") ? app::Level::Warning
         : l == QLatin1String("debug") ? app::Level::Debug : app::Level::Info;
}
}

ChillerServer::ChillerServer(QObject *parent) : QObject(parent)
{
    // State changes are gathered for 100 ms before they go out.
    m_stateTimer.setSingleShot(true);
    m_stateTimer.setInterval(100);
    connect(&m_stateTimer, &QTimer::timeout, this, &ChillerServer::publishState);
}

ChillerServer::~ChillerServer() { shutdown(); }

bool ChillerServer::start(const app::AppConfig &config, QString *error)
{
    const QJsonObject deviceConfig = config.section(QStringLiteral("device"));
    app::BackendFactory factory = chillerBackendFactory(deviceConfig, error);
    if (!factory) return false;
    app::SafetyPolicy policy;
    if (!chillerSafetyPolicy(&policy, error)) return false;
    m_core = std::make_unique<ChillerCore>(std::move(factory), std::move(policy), deviceConfig);
    connect(m_core.get(), &ChillerCore::log, this, [](const QString &l, const QString &kind, const QJsonObject &data) {
        JsonLog::instance().write(level(l), kind, data);
    });
    connect(&m_core->state(), &app::StateStore::changed, this, [this] { if (!m_stateTimer.isActive()) m_stateTimer.start(); });

    if (!m_local.listen(QStringLiteral("chiller"), error)) return false;
    m_local.setHandler([this](const app::Request &r, app::Respond respond) { onLocalRequest(r, respond); });

    const QJsonObject nucleoConfig = config.section(QStringLiteral("nucleo"));
    if (!nucleoConfig.isEmpty()) {
        QJsonObject agentConfig = nucleoConfig;
        const bool linkAtStart = agentConfig.take("link_at_start").toBool(false);
        const QJsonArray excluded = agentConfig.take("log_exclude").toArray();
        agentConfig.insert("key_file", config.path(agentConfig.value("key_file").toString()));
        agentConfig.insert("state_dir", config.path(agentConfig.value("state_dir").toString(), config.dataDir() + QStringLiteral("/nucleo")));
        agent::AgentConfig ac;
        if (!agent::AgentConfig::fromJson(agentConfig, &ac, error)) return false;
        ac.version = QCoreApplication::applicationVersion();
        m_agent = std::make_unique<agent::Agent>(ac);
        if (!m_agent->open(error)) return false;
        m_agent->setSession(JsonLog::instance().session());
        m_agent->setCommands(m_core->commands().published());
        m_agent->setCommandHandler([this](const agent::Command &c) { onRemoteCommand(c); });
        connect(m_agent.get(), &agent::Agent::message, this, [](const QString &l, const QString &kind, const QJsonObject &data) {
            JsonLog::instance().write(level(l), kind, data); // kinds nucleo_*: never forwarded (no feedback loop)
        });
        connect(m_agent.get(), &agent::Agent::linkChanged, this, [this](agent::Agent::Link, const QString &text) {
            JsonLog::instance().info(QStringLiteral("link"), {{"status", text}});
            m_local.broadcast(QStringLiteral("status"), status());
        });
        connect(m_agent.get(), &agent::Agent::leaseChanged, this, [this](const QJsonObject &lease) {
            m_core->setRemoteLease(lease);
            m_local.broadcast(QStringLiteral("status"), status());
        });
        connect(m_core.get(), &ChillerCore::localControlChanged, this, [this](bool taken, const QString &by) {
            m_agent->setLocalControl(taken, by);
            m_local.broadcast(QStringLiteral("status"), status());
        });
        // Log lines go to Nucleo too (info and above), except the link's own lines (no feedback loop), the
        // session lines (sent below and at shutdown) and the kinds the configuration excludes.
        QStringList exclude{QStringLiteral("nucleo_"), QStringLiteral("link"), QStringLiteral("session_"), QStringLiteral("previous_session")};
        for (const auto &v : excluded) exclude << v.toString();
        QPointer<agent::Agent> a = m_agent.get();
        JsonLog::instance().addSink([a](const QJsonObject &line) {
            if (a) a->log(line.value("kind").toString(), line.value("data").toObject(), QDateTime::fromString(line.value("time").toString(), Qt::ISODateWithMs));
        }, app::Level::Info, exclude);
        // The lines written before the sink existed (session_start, previous_session_unclean) are sent now.
        m_agent->log(QStringLiteral("session_start"), {{"version", ac.version}});
        if (!JsonLog::instance().previousUnclean().isEmpty())
            m_agent->log(QStringLiteral("previous_session_unclean"), {{"previous_session", JsonLog::instance().previousUnclean()}});
        if (linkAtStart) m_agent->setEnabled(true);
    }
    m_core->start();
    JsonLog::instance().info(QStringLiteral("server_started"), {{"local", m_local.name()}, {"nucleo", !nucleoConfig.isEmpty()}});
    return true;
}

QJsonObject ChillerServer::status() const
{
    QJsonObject s{{"local_control", m_core && m_core->localControl()}, {"local_by", m_core ? m_core->localControlBy() : QString()},
                  {"session", JsonLog::instance().session()}, {"clients", m_local.clients()}};
    if (m_agent) {
        static const char *names[] = {"off", "connecting", "online", "retrying", "refused"};
        s.insert("link", QLatin1String(names[int(m_agent->link())]));
        s.insert("link_enabled", m_agent->isEnabled());
        s.insert("lease", m_agent->remoteLease());
        s.insert("queued", m_agent->queued());
        s.insert("clock_offset_s", m_agent->clockOffsetS());
    } else {
        s.insert("link", QStringLiteral("not configured"));
    }
    return s;
}

void ChillerServer::publishState()
{
    m_local.broadcast(QStringLiteral("state"), m_core->state().detailed());
    if (m_agent) m_agent->setState(m_core->state().snapshot());
}

void ChillerServer::onLocalRequest(const app::Request &req, app::Respond respond)
{
    JsonLog::instance().debug(QStringLiteral("local_request"), {{"client", req.client}, {"cmd", req.cmd}, {"args", req.args}});
    // Server commands (local link only).
    if (req.cmd == QLatin1String("status")) { respond(true, status(), {}, {}); return; }
    if (req.cmd == QLatin1String("commands")) { respond(true, {{"commands", m_core->commands().all()}}, {}, {}); return; }
    if (req.cmd == QLatin1String("link")) {
        if (!m_agent) { respond(false, {}, QStringLiteral("unavailable"), QStringLiteral("no \"nucleo\" section in the configuration")); return; }
        if (!req.args.value("on").isBool()) { respond(false, {}, QStringLiteral("bad_request"), QStringLiteral("on: true or false")); return; }
        m_agent->setEnabled(req.args.value("on").toBool());
        JsonLog::instance().info(QStringLiteral("link_switched"), {{"on", m_agent->isEnabled()}, {"by", req.client}});
        respond(true, status(), {}, {});
        return;
    }
    if (req.cmd == QLatin1String("quit")) {
        respond(true, {}, {}, {});
        QTimer::singleShot(100, qApp, &QCoreApplication::quit);
        return;
    }
    const app::CallContext ctx{app::Source::Local, req.client};
    m_core->commands().execute(req.cmd, req.args, ctx, [this, respond, req](bool ok, const QJsonObject &result, const QString &error) {
        JsonLog::instance().write(ok ? app::Level::Info : app::Level::Warning, QStringLiteral("command"),
                                  {{"source", "local"}, {"client", req.client}, {"cmd", req.cmd}, {"args", req.args}, {"ok", ok}, {"error", error}});
        respond(ok, result, ok ? QString() : QStringLiteral("refused"), error);
    });
}

void ChillerServer::onRemoteCommand(const agent::Command &c)
{
    const app::CallContext ctx{app::Source::Remote, QStringLiteral("nucleo"), c.by, c.onBehalfOf, c.id};
    m_core->commands().execute(c.command, c.args, ctx, [this, c](bool ok, const QJsonObject &result, const QString &error) {
        JsonLog::instance().write(ok ? app::Level::Info : app::Level::Warning, QStringLiteral("command"),
                                  {{"source", "nucleo"}, {"id", c.id}, {"cmd", c.command}, {"args", c.args}, {"by", c.by},
                                   {"on_behalf_of", c.onBehalfOf}, {"ok", ok}, {"error", error}});
        if (m_agent) m_agent->reply(c.id, ok, result, error);
    });
}

void ChillerServer::shutdown()
{
    if (m_stopping) return;
    m_stopping = true;
    if (m_agent) {
        publishState();
        m_agent->log(QStringLiteral("session_end"), {{"state", m_core ? m_core->state().snapshot() : QJsonObject()}});
        m_agent->shutdown(3500);
    }
}
