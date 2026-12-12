#include "Api.h"
#include "Watches.h"
#include "AgentSocket.h"
#include "ImagePreview.h"

#include "nucleo/core/TrainingCases.h"
#include "ServiceLog.h"

#include "nucleo/core/Commands.h"
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"
#include "nucleo/core/Version.h"

#include <QDir>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QMessageAuthenticationCode>
#include <cstdlib>
#include <QFile>
#include <QFileInfo>
#include <QHttpHeaders>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHttpServerConfiguration>
#include <QHttpServerWebSocketUpgradeResponse>
#include <QWebSocket>
#include <algorithm>
#include <QMimeDatabase>
#include <QProcess>
#include <QRegularExpression>
#include <QUrlQuery>
#include <memory>
#include <grp.h>
#include <pwd.h>
#include <vector>

namespace nucleo {

namespace {
using Status = QHttpServerResponder::StatusCode;
constexpr qsizetype kMaxBodyBytes = 256 * 1024;
constexpr qsizetype kMaxAgentBatchBytes = 4 * 1024 * 1024; // agent /log and /events
constexpr qsizetype kMaxQuickBytes = 32 * 1024 * 1024;      // quick request arguments (an app's saved table)
constexpr qsizetype kMaxAppBodyBytes = 8 * 1024 * 1024;     // other /apps requests: preferences and job parameters (an image as base64)
// /training record writes and edits: a record may hold 10 000 marks of up to 16 KiB data each (docs/training-store.md §3);
// a real grid square's 937 hole boxes are 289 KiB (cremp, 01/12/2026).
constexpr qsizetype kMaxTrainingBodyBytes = 64 * 1024 * 1024;
constexpr int kMaxSkewS = 120; // agent signature ts against the server clock

QJsonObject summary(const Job &j, const QString &jobDir)
{
    QJsonObject progress;
    readJsonObject(jobDir + QLatin1Char('/') + QLatin1String(jobfile::kProgress), &progress, nullptr);
    return {{"job", j.name}, {"task", j.task}, {"title", j.title}, {"state", toString(j.state)}, {"attempt", j.attempt},
            {"parents", QJsonArray::fromStringList(j.parents)}, {"stale", j.stale}, {"mode", j.execution.mode},
            {"progress", progress}, {"updated", j.updated}};
}

// A project, with where its folder is ("dir") and the folder it is in ("location").
QJsonObject projectJson(const Project &p, const Engine *engine)
{
    QJsonObject o = p.toJson();
    const QString dir = engine->projectFolderPath(p.user, p.folder);
    o.insert("dir", dir);
    o.insert("location", QFileInfo(dir).path());
    if (p.folderMissing) o.insert("folder_missing", true); // its folder is not at "dir": re-point it (PATCH {"dir"})
    return o;
}

QStringList splitPath(const QString &path)
{
    QStringList parts;
    for (const QString &s : path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        parts << QUrl::fromPercentEncoding(s.toUtf8());
    return parts;
}
} // namespace

Api::Api(Engine *engine, InstrumentHub *instruments, AiHub *ai, QObject *parent)
    : QObject(parent), m_engine(engine), m_instruments(instruments), m_ai(ai)
{
    for (const QString &n : engine->config().allowedNetworks) {
        const auto subnet = QHostAddress::parseSubnet(n);
        if (subnet.first.isNull())
            qWarning().noquote() << "ignoring invalid network in allowed_networks:" << n;
        else
            m_networks << subnet;
    }
    loadClients();
    m_server.setMissingHandler(this, [this](const QHttpServerRequest &req, QHttpServerResponder &responder) {
        dispatch(req, responder);
    });
    // The agent's WebSocket (docs/instruments.md §9): GET /api/v1/instruments/<name>/agent/ws, signed like every
    // agent request, from the instrument's agent_networks. Every upgrade to the path is accepted; a refused one is closed
    // at once with 4007 (no such agent), 4008 (address) or 4009 (signature, with Nucleo's clock), because WebSocket
    // clients do not show an HTTP refusal's body (TemControl's first test, 09/12/2026, saw only "1000").
    m_server.addWebSocketUpgradeVerifier(this, [this](const QHttpServerRequest &req) {
        const QStringList p = splitPath(req.url().path());
        if (p.size() != 6 || p[0] != QLatin1String("api") || p[1] != QLatin1String("v1") || p[2] != QLatin1String("instruments")
            || p[4] != QLatin1String("agent") || p[5] != QLatin1String("ws"))
            return QHttpServerWebSocketUpgradeResponse::passToNext();
        QJsonObject log{{"time", isoNow()}, {"address", req.remoteAddress().toString()}, {"method", "GET"}, {"path", req.url().path()},
                        {"websocket", true}, {"status", 101}};
        WsPending w;
        Instrument *inst = m_instruments ? m_instruments->get(p[3]) : nullptr;
        bool inNetwork = false;
        if (inst) for (const auto &n : inst->config().agentNetworks) inNetwork = inNetwork || req.remoteAddress().isInSubnet(n);
        QString e;
        if (!inst || inst->config().simulated()) {
            w = {p[3], 4007, QStringLiteral("no instrument agent %1").arg(p[3].left(64))};
        } else if (!inNetwork) {
            w = {p[3], 4008, QStringLiteral("address %1 not allowed for this instrument's agent").arg(req.remoteAddress().toString())};
        } else if (!verifyAgent(req, inst, &e)) {
            w = {p[3], 4009, QStringLiteral("%1; server_unix=%2").arg(e.left(80)).arg(QDateTime::currentSecsSinceEpoch())};
        } else {
            w = {inst->config().name, 0, {}};
            log.insert("agent", inst->config().name);
        }
        if (w.refuse) {
            log.insert("closed", w.refuse);
            log.insert("auth_error", w.reason);
            qWarning().noquote() << "instrument" << p[3] << "socket from" << req.remoteAddress().toString() << "refused:" << w.refuse << w.reason;
        }
        ServiceLog::request(log);
        m_wsPending.insert(req.remoteAddress().toString() + QLatin1Char(':') + QString::number(req.remotePort()), w);
        return QHttpServerWebSocketUpgradeResponse::accept();
    });
    connect(&m_server, &QHttpServer::newWebSocketConnection, this, &Api::acceptSockets);
}

void Api::acceptSockets()
{
    while (m_server.hasPendingWebSocketConnections()) {
        std::unique_ptr<QWebSocket> ws = m_server.nextPendingWebSocketConnection();
        if (!ws) continue;
        const QString address = ws->peerAddress().toString();
        const QString key = address + QLatin1Char(':') + QString::number(ws->peerPort());
        WsPending w = m_wsPending.take(key);
        Instrument *inst = w.refuse ? nullptr : m_instruments ? m_instruments->get(w.instrument) : nullptr;
        if (!inst) {
            if (!w.refuse) {
                w = {w.instrument, 4007, QStringLiteral("instrument not registered")};
                qWarning().noquote() << "instrument" << w.instrument << "socket from" << key << "refused:" << w.refuse << w.reason;
            }
            ws->close(QWebSocketProtocol::CloseCode(w.refuse), w.reason.left(120));
            continue;
        }
        new AgentSocket(std::move(ws), inst, address, [this](Instrument *i, const QString &type, const QJsonObject &body, const QString &addr,
                                                             std::function<void(int, const QJsonObject &)> done) {
            agentCall(i, type, body, addr, std::move(done));
        }, this);
    }
}

void Api::agentCall(Instrument *inst, const QString &type, const QJsonObject &body, const QString &addr, std::function<void(int, const QJsonObject &)> done)
{
    auto answer = [done](const InstrumentResult &res) {
        if (res.ok()) done(res.http, res.body); else done(res.http, Result::fail(res.http, res.code, res.message, res.body).toJson());
    };
    auto bad = [done](const QString &msg) { done(400, Result::fail(400, QStringLiteral("bad_request"), msg).toJson()); };
    if (type == QLatin1String("hello")) { inst->hello(body, addr); done(200, inst->status()); return; }
    if (type == QLatin1String("ack")) {
        QStringList ids;
        for (const auto &v : body.value("ids").toArray()) ids << v.toString();
        answer(inst->ack(ids, addr));
        return;
    }
    if (type == QLatin1String("reply")) { answer(inst->reply(body, addr)); return; }
    if (type == QLatin1String("events") || type == QLatin1String("log")) {
        if (!body.value("events").isArray()) { bad(QStringLiteral("events must be an array")); return; }
        if (QJsonDocument(body).toJson(QJsonDocument::Compact).size() > kMaxAgentBatchBytes) {
            done(413, Result::fail(413, QStringLiteral("too_large"), QStringLiteral("batch larger than %1 KiB").arg(kMaxAgentBatchBytes / 1024)).toJson());
            return;
        }
        answer(type == QLatin1String("events") ? inst->events(body.value("events").toArray(), addr) : inst->log(body.value("events").toArray(), addr));
        return;
    }
    if (type == QLatin1String("state")) { answer(inst->postState(body, addr)); return; }
    if (type == QLatin1String("goodbye")) { answer(inst->goodbye(body, addr)); return; }
    if (type == QLatin1String("lease")) { answer(inst->agentLease(body, addr)); return; }
    if (type == QLatin1String("ai_open")) { inst->aiOpen(body, addr, answer); return; }
    if (type == QLatin1String("ai_turn")) { answer(inst->aiTurn(body, addr)); return; }
    if (type == QLatin1String("ai_close")) { answer(inst->aiClose(body, addr)); return; }
    if (type == QLatin1String("ai_locate")) { inst->aiLocate(body, addr, answer); return; }
    done(404, Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no such agent request %1").arg(type)).toJson());
}

QJsonObject Api::withFacts(QJsonObject args, const Caller &caller)
{
    // "_nucleo" is the service's: what a caller sent under it goes, then the facts Nucleo vouches for are added.
    args.remove(QStringLiteral("_nucleo"));
    QJsonObject facts;
    if (caller.rolesGiven) facts.insert("roles", QJsonArray::fromStringList(caller.roles));
    if (!facts.isEmpty()) args.insert(QStringLiteral("_nucleo"), facts);
    return args;
}

void Api::loadClients()
{
    // clients.json (docs/api.md §2): {"clients": [{"name", "token", "user", "apps": {app: [tasks]}, "networks", "project"}]}
    const QString f = m_engine->config().clientsFile;
    if (f.isEmpty()) return;
    if (QFileInfo(f).permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther)) {
        qWarning().noquote() << "no service clients:" << f << "may be read or written by others than its owner (mode 0600 is required)";
        return;
    }
    QJsonObject o;
    QString e;
    if (!readJsonObject(f, &o, &e)) {
        qWarning().noquote() << "no service clients:" << e;
        return;
    }
    for (const auto &v : o.value("clients").toArray()) {
        const QJsonObject c = v.toObject();
        ServiceClient s;
        s.name = c.value("name").toString();
        bool usersOk = c.value("users").isArray() && !c.value("users").toArray().isEmpty();
        for (const auto &u : c.value("users").toArray()) {
            if (!isSafePathPart(u.toString())) usersOk = false;
            s.users << u.toString();
        }
        if (c.contains("project")) s.project = c.value("project").toString();
        const QJsonObject apps = c.value("apps").toObject();
        for (auto it = apps.begin(); it != apps.end(); ++it) {
            QStringList tasks;
            for (const auto &t : it.value().toArray()) tasks << t.toString();
            s.apps.insert(it.key(), tasks);
        }
        const QJsonObject quick = c.value("quick").toObject();
        for (auto it = quick.begin(); it != quick.end(); ++it) {
            QStringList names;
            for (const auto &n : it.value().toArray()) names << n.toString();
            s.quick.insert(it.key(), names);
        }
        bool networksOk = true;
        for (const auto &n : c.value("networks").toArray()) {
            const auto subnet = QHostAddress::parseSubnet(n.toString());
            if (subnet.first.isNull()) networksOk = false;
            else s.networks << subnet;
        }
        const QJsonObject training = c.value("training").toObject();
        s.trainingRead = training.value("read").toBool();
        s.trainingReview = training.value("review").toBool();
        bool trainingOk = true;
        for (const auto &w : training.value("write").toArray()) {
            if (trainingCase(w.toString()).isEmpty()) trainingOk = false;
            s.trainingWrite << w.toString();
        }
        const QJsonObject screens = c.value("screens").toObject();
        bool screensOk = true;
        for (auto it = screens.begin(); it != screens.end(); ++it) {
            QStringList names;
            for (const auto &n : it.value().toArray()) {
                if (!isSafePathPart(n.toString())) screensOk = false;
                names << n.toString();
            }
            s.screens.insert(it.key(), names);
        }
        for (const auto &a : c.value("ai_sources").toArray()) s.aiSources << a.toString();
        s.screenGroup = c.value("screen_users").toObject().value("group").toString();
        s.trustRoles = c.value("roles").toBool();
        const QString token = c.value("token").toString();
        QString problem;
        if (s.name.isEmpty()) problem = QStringLiteral("no name");
        else if (token.size() < 32) problem = QStringLiteral("token shorter than 32 characters");
        else if (!usersOk) problem = QStringLiteral("no \"users\" (the Unix accounts its jobs may run as)");
        else if (s.apps.isEmpty() && s.quick.isEmpty() && !s.training() && s.screens.isEmpty() && s.aiSources.isEmpty())
            problem = QStringLiteral("no \"apps\" (app -> tasks it may submit), no \"quick\", no \"training\", no \"screens\" and no \"ai_sources\"");
        else if (!screensOk) problem = QStringLiteral("an invalid screen name in \"screens\"");
        else if (!s.screens.isEmpty() && (s.screenGroup.isEmpty() || !getgrnam(s.screenGroup.toLocal8Bit().constData())))
            problem = QStringLiteral("\"screens\" needs \"screen_users\": {\"group\": <an existing Unix group>}");
        else if (!trainingOk) problem = QStringLiteral("\"training\" \"write\" names a case the training store does not have");
        else if (!networksOk) problem = QStringLiteral("an invalid network in \"networks\"");
        else if (s.project.isEmpty()) problem = QStringLiteral("an empty \"project\"");
        if (!problem.isEmpty()) {
            qWarning().noquote() << "ignoring service client" << s.name << ":" << problem;
            continue;
        }
        m_clients.insert(token, s);
        qInfo().noquote() << "service client" << s.name << "acts for" << s.users.join(QLatin1Char(',')) << "in" << QStringList(s.apps.keys()).join(QLatin1Char(','));
    }
}

void Api::submit(const QString &app, const QString &user, const Caller &caller, const QJsonObject &body, const QUrlQuery &query,
                 bool POST, const std::function<void(int, const QJsonObject &)> &reply)
{
    auto fail = [&](int http, const QString &code, const QString &msg) { reply(http, Result::fail(http, code, msg).toJson()); };
    auto jobJson = [this](const Job &j) {
        QJsonObject o = j.toJson(), progress;
        readJsonObject(m_engine->jobPath(j) + QLatin1Char('/') + QLatin1String(jobfile::kProgress), &progress, nullptr);
        o.insert("progress", progress);
        return o;
    };
    // The project: the one named, or the service client's own (found by name, made when missing).
    QString folder = body.contains("project") ? body.value("project").toString() : query.queryItemValue("project", QUrl::FullyDecoded);
    if (folder.isEmpty()) {
        if (!caller.service) { fail(400, "bad_request", QStringLiteral("\"project\" (a project folder) is required")); return; }
        QList<Project> list;
        m_engine->listProjects(app, user, &list);
        for (const Project &p : std::as_const(list))
            if (p.name == caller.service->project) folder = p.folder;
        if (folder.isEmpty() && POST) {
            Project p;
            if (Result res = m_engine->createProject(app, user, caller.service->project, &p); !res.ok()) { reply(res.http, res.toJson()); return; }
            folder = p.folder;
        }
    }
    const QString key = POST ? body.value("key").toString() : query.queryItemValue("key", QUrl::FullyDecoded);
    if (key.size() > 200) { fail(400, "bad_request", QStringLiteral("\"key\" is longer than 200 characters")); return; }
    QList<Job> jobs;
    if (!folder.isEmpty())
        if (Result res = m_engine->listJobs(app, user, folder, &jobs); !res.ok()) { reply(res.http, res.toJson()); return; }
    if (!POST) { // GET ?key=: the jobs submitted with that key, latest first
        if (key.isEmpty()) { fail(400, "bad_request", QStringLiteral("?key= is required")); return; }
        QJsonArray out;
        for (auto it = jobs.crbegin(); it != jobs.crend() && out.size() < 20; ++it)
            if (it->submittedBy.key == key) out.append(jobJson(*it));
        reply(200, {{"jobs", out}, {"project", folder}});
        return;
    }
    const QString task = body.value("task").toString();
    if (caller.service && caller.screen.isEmpty()) { // through a screen, its bindings decided already (docs/ui-screens.md §5.6)
        const QStringList tasks = caller.service->apps.value(app);
        if (!tasks.contains(QStringLiteral("*")) && !tasks.contains(task)) {
            fail(403, "forbidden", QStringLiteral("service client %1 may not submit task %2 of %3").arg(caller.service->name, task, app));
            return;
        }
    }
    // The same key while a job of it is still waiting, queued or running: that job, not a second one.
    if (!key.isEmpty())
        for (auto it = jobs.crbegin(); it != jobs.crend(); ++it)
            if (it->submittedBy.key == key && it->state != JobState::Draft && !isTerminal(it->state)) {
                reply(200, {{"job", jobJson(*it)}, {"existing", true}});
                return;
            }
    SubmittedBy by{caller.user, caller.client, caller.host, caller.onBehalfOf, key};
    QJsonObject req{{"task", task}, {"params", body.value("params").toObject()}, {"submit", true}};
    if (body.contains("title")) req.insert("title", body.value("title"));
    if (body.contains("execution")) req.insert("execution", body.value("execution"));
    Job j;
    if (Result res = m_engine->createJob(app, user, folder, req, by, &j); !res.ok()) { reply(res.http, res.toJson()); return; }
    reply(201, {{"job", jobJson(j)}, {"existing", false}});
}

quint16 Api::listen(QString *error)
{
    const Config &c = m_engine->config();
    // Qt HTTP Server refuses bodies over 32 MiB by default, before any route sees them (found by mff-core): it must
    // allow the largest route limit, and the routes keep their own (a JSON 413 names the limit). 1 MiB over it, so a
    // body just over a route's limit still gets that JSON answer.
    QHttpServerConfiguration hc = m_server.configuration();
    hc.setMaximumBodySize(std::max({kMaxTrainingBodyBytes, kMaxQuickBytes, qsizetype(c.trainingMaxImageMb) * 1024 * 1024,
                                    qsizetype(c.aiExampleMaxMb) * 1024 * 1024}) + 1024 * 1024);
    m_server.setConfiguration(hc);
    m_tcp = new QTcpServer(this);
    const QHostAddress addr = c.localMode ? QHostAddress(QHostAddress::LocalHost) : QHostAddress(c.httpListen);
    if (!m_tcp->listen(addr, quint16(c.httpPort)) || !m_server.bind(m_tcp)) {
        if (error) *error = QStringLiteral("cannot listen on %1:%2: %3").arg(addr.toString()).arg(c.httpPort).arg(m_tcp->errorString());
        return 0;
    }
    qInfo().noquote() << "web API on" << addr.toString() + ':' + QString::number(m_tcp->serverPort()) << "/api/v1";
    return m_tcp->serverPort();
}

bool Api::allowedAddress(const QHostAddress &a) const
{
    if (m_engine->config().localMode)
        return a.isLoopback();
    for (const auto &n : m_networks)
        if (a.isInSubnet(n))
            return true;
    return false;
}

bool Api::identify(const QHttpServerRequest &req, Caller *caller, QString *error, bool trainingRoute)
{
    const QString auth = QString::fromUtf8(req.value("authorization"));
    caller->client = QString::fromUtf8(req.value("x-nucleo-client"));
    caller->host = req.remoteAddress().toString();
    if (auth.startsWith(QLatin1String("Munge "))) {
        // The credential proves the caller's uid; unmunge refuses replays and expired credentials.
        QProcess p;
        p.start(QStringLiteral("unmunge"), {});
        p.write(auth.mid(6).trimmed().toLatin1());
        p.closeWriteChannel();
        if (!p.waitForFinished(5000) || p.exitCode() != 0) {
            // unmunge gives the reason in its STATUS line on stdout (e.g. "Replayed credential (17)").
            const QString out = QString::fromUtf8(p.readAllStandardOutput());
            const auto st = QRegularExpression(QStringLiteral("^STATUS:\\s+(.+)$"), QRegularExpression::MultilineOption).match(out);
            const QString reason = st.hasMatch() ? st.captured(1).trimmed() : QString::fromUtf8(p.readAllStandardError()).trimmed();
            if (error) *error = QStringLiteral("MUNGE credential refused: %1").arg(reason.isEmpty() ? QStringLiteral("unmunge failed") : reason);
            return false;
        }
        const QString out = QString::fromUtf8(p.readAllStandardOutput());
        const auto m = QRegularExpression(QStringLiteral("^UID:\\s+\\S+\\s+\\((\\d+)\\)"), QRegularExpression::MultilineOption).match(out);
        const struct passwd *pw = m.hasMatch() ? getpwuid(uid_t(m.captured(1).toUInt())) : nullptr;
        if (!pw) {
            if (error) *error = QStringLiteral("MUNGE credential has no known UID");
            return false;
        }
        caller->user = QString::fromLocal8Bit(pw->pw_name);
        caller->actor = caller->user;
        caller->via = QStringLiteral("munge");
        if (caller->client.isEmpty()) caller->client = QStringLiteral("desktop");
    } else if (auth.startsWith(QLatin1String("Bearer "))) {
        const auto it = m_clients.constFind(auth.mid(7).trimmed());
        if (it == m_clients.cend()) {
            if (error) *error = QStringLiteral("unknown service token");
            return false;
        }
        const ServiceClient &s = *it;
        if (!s.networks.isEmpty()) {
            bool inside = false;
            for (const auto &n : s.networks) inside = inside || req.remoteAddress().isInSubnet(n);
            if (!inside) {
                if (error) *error = QStringLiteral("service client %1 may not call from %2").arg(s.name, caller->host);
                return false;
            }
        }
        if (!req.value("x-nucleo-user").isEmpty()) {
            if (error) *error = QStringLiteral("X-Nucleo-User is not used with a service token: the account is set for the client in clients.json");
            return false;
        }
        // X-Nucleo-Actor: the person who acts, always percent-encoded UTF-8 (docs/training-store.md §5).
        const QByteArray actorRaw = req.value("x-nucleo-actor");
        if (!actorRaw.isEmpty()) {
            caller->actor = QUrl::fromPercentEncoding(actorRaw).trimmed();
            bool clean = !caller->actor.isEmpty() && caller->actor.size() <= 128;
            for (const QChar c : std::as_const(caller->actor)) clean = clean && c.category() != QChar::Other_Control;
            if (!clean) {
                if (error) *error = QStringLiteral("X-Nucleo-Actor: 1 to 128 characters (percent-encoded UTF-8), no control characters");
                return false;
            }
        }
        if (trainingRoute) {
            // Nothing runs as an account here: the client names the person who acts.
            if (caller->actor.isEmpty()) {
                if (error) *error = QStringLiteral("X-Nucleo-Actor (the person who acts) is missing");
                return false;
            }
            if (!s.training()) {
                if (error) *error = QStringLiteral("service client %1 has no \"training\" entry").arg(s.name);
                return false;
            }
            caller->user = QString();
            caller->service = &s;
            caller->via = QStringLiteral("token:") + s.name;
            if (caller->client.isEmpty()) caller->client = QStringLiteral("web");
            return true;
        }
        // The job runs as the Unix account whose name is the client's user (the user's decision of 30/11/2026),
        // and only for the accounts listed for the client.
        caller->onBehalfOf = QString::fromUtf8(req.value("x-nucleo-on-behalf-of")).trimmed();
        if (caller->onBehalfOf.isEmpty()) {
            if (error) *error = QStringLiteral("X-Nucleo-On-Behalf-Of (the user, whose Unix account runs the job) is missing");
            return false;
        }
        // X-Nucleo-Screen (docs/ui-screens.md §5.7): MFF has checked the user's page access; Nucleo checks the account is
        // a facility user (the client's screen_users group, no system account) and, in dispatch, that the request is
        // one the screen offers.
        const QString screenHeader = QString::fromUtf8(req.value("x-nucleo-screen")).trimmed();
        if (!screenHeader.isEmpty()) {
            const QString sApp = screenHeader.section(QLatin1Char('/'), 0, 0), sName = screenHeader.section(QLatin1Char('/'), 1);
            // Authenticated, but the screen or the user is not allowed: 403 in dispatch, not 401.
            if (!s.screens.value(sApp).contains(sName))
                caller->screenRefused = QStringLiteral("service client %1 may not use screen %2 (its \"screens\"; a request from an included screen names the page's top screen)").arg(s.name, screenHeader);
            const struct passwd *pw = getpwnam(caller->onBehalfOf.toLocal8Bit().constData());
            const struct group *gr = getgrnam(s.screenGroup.toLocal8Bit().constData());
            bool member = false;
            if (pw && gr && pw->pw_uid >= 1000) {
                int n = 64;
                std::vector<gid_t> groups(size_t(n), 0);
                if (getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &n) < 0) {
                    groups.resize(size_t(n));
                    getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &n);
                }
                for (int i = 0; i < n; ++i) member = member || groups[size_t(i)] == gr->gr_gid;
            }
            if (!member && caller->screenRefused.isEmpty())
                caller->screenRefused = QStringLiteral("%1 is not a facility user (group %2) for screens").arg(caller->onBehalfOf, s.screenGroup);
            caller->screenApp = sApp;
            caller->screen = sName;
        } else if (!s.users.contains(caller->onBehalfOf)) {
            if (error) *error = QStringLiteral("service client %1 may not act for %2 (its \"users\")").arg(s.name, caller->onBehalfOf);
            return false;
        }
        caller->user = caller->onBehalfOf;
        caller->service = &s;
        caller->via = QStringLiteral("token:") + s.name;
        if (caller->client.isEmpty()) caller->client = QStringLiteral("web");
    } else {
        if (error) *error = QStringLiteral("no credential (Authorization: Munge <credential>, or Bearer <service token> with X-Nucleo-On-Behalf-Of)");
        return false;
    }
    if (m_engine->config().localMode && caller->user != m_engine->serviceUser()) {
        if (error) *error = QStringLiteral("this local Nucleo serves only %1").arg(m_engine->serviceUser());
        return false;
    }
    // X-Nucleo-Roles (docs/api.md §1.2): the user's MFF roles, a fact Nucleo hands to the apps only from a client
    // trusted for it. From anyone else the header is refused, so that nobody believes it was used.
    if (req.headers().contains("x-nucleo-roles")) {
        if (!caller->service || !caller->service->trustRoles) {
            if (error) *error = QStringLiteral("X-Nucleo-Roles is accepted only from a service client trusted for roles (clients.json \"roles\": true)");
            return false;
        }
        static const QRegularExpression role(QStringLiteral("^[a-z0-9_]{1,32}$"));
        const QString raw = QString::fromUtf8(req.value("x-nucleo-roles")).trimmed();
        const QStringList list = raw.isEmpty() ? QStringList() : raw.split(QLatin1Char(','));
        if (list.size() > 32) { if (error) *error = QStringLiteral("X-Nucleo-Roles: at most 32 roles"); return false; }
        for (QString r : list) {
            r = r.trimmed();
            if (!role.match(r).hasMatch()) { if (error) *error = QStringLiteral("X-Nucleo-Roles: role names of a-z, 0-9 and _, 1 to 32 characters, comma-separated"); return false; }
            if (!caller->roles.contains(r)) caller->roles << r;
        }
        caller->rolesGiven = true;
    }
    return true;
}

bool Api::verifyAgent(const QHttpServerRequest &req, Instrument *inst, QString *error)
{
    // Authorization: Nucleo-HMAC instrument=<name>, ts=<unix s>, nonce=<uuid>, sig=<base64>
    const QString auth = QString::fromUtf8(req.value("authorization"));
    if (!auth.startsWith(QLatin1String("Nucleo-HMAC "))) { *error = QStringLiteral("no Nucleo-HMAC signature"); return false; }
    QHash<QString, QString> f;
    for (const QString &part : auth.mid(12).split(QLatin1Char(','))) {
        const qsizetype eq = part.indexOf(QLatin1Char('='));
        if (eq > 0) f.insert(part.left(eq).trimmed(), part.mid(eq + 1).trimmed());
    }
    if (f.value("instrument") != inst->config().name) { *error = QStringLiteral("signature is for another instrument"); return false; }
    bool ok = false;
    const qint64 ts = f.value("ts").toLongLong(&ok);
    if (!ok || std::llabs(QDateTime::currentSecsSinceEpoch() - ts) > kMaxSkewS) { *error = QStringLiteral("ts missing or more than %1 s from the server clock").arg(kMaxSkewS); return false; }
    const QByteArray message = req.url().path().toUtf8() + '\n';
    const QByteArray methodName = req.method() == QHttpServerRequest::Method::Post ? "POST" : "GET";
    const QByteArray canonical = methodName + '\n' + message + f.value("ts").toUtf8() + '\n' + f.value("nonce").toUtf8() + '\n'
                                 + QCryptographicHash::hash(req.body(), QCryptographicHash::Sha256).toHex();
    const QByteArray expected = QMessageAuthenticationCode::hash(canonical, inst->config().key, QCryptographicHash::Sha256);
    const QByteArray given = QByteArray::fromBase64(f.value("sig").toLatin1());
    // Constant-time comparison.
    if (given.size() != expected.size()) { *error = QStringLiteral("bad signature"); return false; }
    unsigned char diff = 0;
    for (qsizetype i = 0; i < given.size(); ++i) diff |= uchar(given[i]) ^ uchar(expected[i]);
    if (diff != 0) { *error = QStringLiteral("bad signature"); return false; }
    if (!inst->checkNonce(f.value("nonce"))) { *error = QStringLiteral("nonce missing or already used"); return false; }
    return true;
}

void Api::dispatch(const QHttpServerRequest &req, QHttpServerResponder &responderRef)
{
    QElapsedTimer timer;
    timer.start();
    // Shared so that an asynchronous answer (quick request) can respond later.
    auto responder = std::make_shared<QHttpServerResponder>(std::move(responderRef));
    const QString path = req.url().path();
    const QStringList p = splitPath(path);
    const QUrlQuery query = req.query();
    const auto method = req.method();
    const QString methodName = method == QHttpServerRequest::Method::Get ? QStringLiteral("GET")
                             : method == QHttpServerRequest::Method::Post ? QStringLiteral("POST")
                             : method == QHttpServerRequest::Method::Patch ? QStringLiteral("PATCH")
                             : method == QHttpServerRequest::Method::Put ? QStringLiteral("PUT")
                             : method == QHttpServerRequest::Method::Delete ? QStringLiteral("DELETE") : QStringLiteral("OTHER");
    auto log = std::make_shared<QJsonObject>(QJsonObject{{"time", isoNow()}, {"address", req.remoteAddress().toString()},
                                                         {"method", methodName}, {"path", path}});
    auto reply = [responder, log, timer](int status, const QJsonObject &body) mutable {
        log->insert("status", status);
        log->insert("ms", double(timer.elapsed()));
        ServiceLog::request(*log);
        responder->write(QJsonDocument(body), Status(status));
    };
    auto replyResult = [reply](const Result &r) mutable { reply(r.http, r.toJson()); };
    auto fail = [replyResult](int http, const QString &code, const QString &msg) mutable { replyResult(Result::fail(http, code, msg)); };

    // Agents' log and event batches may be larger (each line is limited separately, docs/instrument-agent.md §5).
    const bool agentBatch = p.size() == 6 && p[2] == QLatin1String("instruments") && p[4] == QLatin1String("agent")
                            && (p[5] == QLatin1String("log") || p[5] == QLatin1String("events"));
    const bool agentFrame = p.size() == 7 && p[2] == QLatin1String("instruments") && p[4] == QLatin1String("agent")
                            && p[5] == QLatin1String("video") && p[6] == QLatin1String("frame");
    // One picture as base64 JSON to mff-ai's /locate (docs/instruments.md §11.7).
    const bool agentLocate = p.size() == 7 && p[2] == QLatin1String("instruments") && p[4] == QLatin1String("agent")
                             && p[5] == QLatin1String("ai") && p[6] == QLatin1String("locate");
    const bool quickRequest = p.size() == 6 && p[2] == QLatin1String("apps") && p[4] == QLatin1String("quick");
    const bool appRequest = p.size() >= 4 && p[2] == QLatin1String("apps");
    // A whole image (POST /training/images) may be as large as the store allows.
    const bool trainingImage = p.size() == 4 && p[2] == QLatin1String("training") && p[3] == QLatin1String("images");
    const bool trainingJson = p.size() >= 4 && p[2] == QLatin1String("training") && !trainingImage;
    // An example's file (docs/ai-examples.md §4): as large as [ai] example_max_mb.
    const bool exampleFile = (p.size() == 5 && p[2] == QLatin1String("ai") && p[3] == QLatin1String("examples") && p[4] == QLatin1String("files"))
                             || (p.size() == 7 && p[2] == QLatin1String("instruments") && p[4] == QLatin1String("agent")
                                 && p[5] == QLatin1String("examples") && p[6] == QLatin1String("file"));
    const qsizetype maxBody = exampleFile ? qsizetype(m_engine->config().aiExampleMaxMb) * 1024 * 1024
                            : trainingImage ? qsizetype(m_engine->config().trainingMaxImageMb) * 1024 * 1024
                            : trainingJson ? kMaxTrainingBodyBytes
                            : agentFrame || agentLocate ? kMaxFrameMessageBytes
                            : agentBatch ? kMaxAgentBatchBytes : quickRequest ? kMaxQuickBytes : appRequest ? kMaxAppBodyBytes : kMaxBodyBytes;
    if (req.body().size() > maxBody) { fail(413, "too_large", QStringLiteral("request body larger than %1 KiB").arg(maxBody / 1024)); return; }
    if (p.size() < 2 || p[0] != QLatin1String("api") || p[1] != QLatin1String("v1")) { fail(404, "not_found", QStringLiteral("no such path")); return; }
    const QStringList r = p.mid(2);
    auto parseBody = [&req](QJsonObject *out) {
        if (req.body().isEmpty()) return true;
        const QJsonDocument d = QJsonDocument::fromJson(req.body());
        if (!d.isObject()) return false;
        *out = d.object();
        return true;
    };

    // ---- instrument agents: own networks and HMAC signature, docs/instrument-agent.md
    if ((r.size() == 4 || (r.size() == 5 && (r[3] == QLatin1String("training") || r[3] == QLatin1String("video") || r[3] == QLatin1String("ai")
                                            || r[3] == QLatin1String("examples"))))
        && r[0] == QLatin1String("instruments") && r[2] == QLatin1String("agent")) {
        Instrument *inst = m_instruments ? m_instruments->get(r[1]) : nullptr;
        if (!inst || inst->config().simulated()) { fail(404, "not_found", QStringLiteral("no instrument agent %1").arg(r[1])); return; }
        bool inNetwork = false;
        for (const auto &n : inst->config().agentNetworks) inNetwork = inNetwork || req.remoteAddress().isInSubnet(n);
        QString e;
        if (!inNetwork) { fail(403, "forbidden", QStringLiteral("address not allowed for this instrument's agent")); return; }
        if (!verifyAgent(req, inst, &e)) {
            log->insert("auth_error", e);
            // The server clock, so that an agent can log its offset and correct its ts.
            replyResult(Result::fail(401, QStringLiteral("forbidden"), e,
                                     {{"server_time", isoNow()}, {"server_unix", QDateTime::currentSecsSinceEpoch()}, {"max_skew_s", kMaxSkewS}}));
            return;
        }
        log->insert("agent", inst->config().name);
        const QString addr = req.remoteAddress().toString();
        if (r.size() == 4 && r[3] == QLatin1String("ws")) { fail(400, "bad_request", QStringLiteral("not a WebSocket upgrade (docs/instruments.md §9)")); return; }
        // The HTTP fallback for frames (§10.4): the same payload as the socket's binary message, no auth line.
        if (r.size() == 5 && r[3] == QLatin1String("video") && r[4] == QLatin1String("frame") && method == QHttpServerRequest::Method::Post) {
            const InstrumentResult res = inst->addFrame(req.body(), addr);
            if (res.ok()) reply(res.http, res.body); else replyResult(Result::fail(res.http, res.code, res.message, res.body));
            return;
        }
        // Examples for mff-ai's training-data bank (docs/ai-examples.md §4.1): "file" takes the raw bytes.
        if (r.size() == 5 && r[3] == QLatin1String("examples")) {
            if (method != QHttpServerRequest::Method::Post) { fail(400, "bad_request", QStringLiteral("POST")); return; }
            log->insert("examples", r[4]);
            agentExamples(inst, r[4], req, [reply](int status, const QJsonObject &o) mutable { reply(status, o); });
            return;
        }
        QJsonObject body;
        if (method != QHttpServerRequest::Method::Post || !parseBody(&body)) { fail(400, "bad_request", QStringLiteral("POST with a JSON object body")); return; }
        auto answer = [reply, replyResult](const InstrumentResult &res) mutable {
            if (res.ok()) reply(res.http, res.body); else replyResult(Result::fail(res.http, res.code, res.message, res.body));
        };
        if (r.size() == 5 && r[3] == QLatin1String("ai")) {
            static const QStringList ops{"open", "turn", "close", "locate"};
            if (!ops.contains(r[4])) { fail(404, "not_found", QStringLiteral("no such path")); return; }
            agentCall(inst, QStringLiteral("ai_") + r[4], body, addr, [reply](int status, const QJsonObject &o) mutable { reply(status, o); });
            return;
        }
        if (r.size() == 5 && r[3] != QLatin1String("training")) { fail(404, "not_found", QStringLiteral("no such path")); return; }
        if (r.size() == 5) {
            log->insert("training", r[4]);
            agentTraining(inst, r[4], body, [reply](int status, const QJsonObject &o) mutable { reply(status, o); });
            return;
        }
        if (r[3] == QLatin1String("poll")) {
            inst->poll(body.value("agent").toString(), body.value("wait").toInt(25), addr,
                       [reply](const QJsonObject &o) mutable { reply(200, o); });
            return;
        }
        static const QStringList routes{"hello", "ack", "reply", "events", "state", "goodbye", "lease", "log"};
        if (!routes.contains(r[3])) { fail(404, "not_found", QStringLiteral("no such path")); return; }
        agentCall(inst, r[3], body, addr, [reply](int status, const QJsonObject &o) mutable { reply(status, o); });
        return;
    }
    if (!allowedAddress(req.remoteAddress())) { fail(403, "forbidden", QStringLiteral("address not allowed")); return; }
    if (r == QStringList{"health"} && method == QHttpServerRequest::Method::Get) {
        reply(200, {{"status", "ok"}, {"version", QStringLiteral(NUCLEO_VERSION)}, {"api", NUCLEO_API_VERSION},
                    {"screens", QJsonObject{{"formats", QJsonArray{screens::kFormat, screens::kFormat}}}}});
        return;
    }
    Caller caller;
    QString e;
    const bool trainingRoute = r.value(0) == QLatin1String("training");
    if (!identify(req, &caller, &e, trainingRoute)) { fail(401, "forbidden", e); return; }
    log->insert("user", caller.user);
    log->insert("client", caller.client);
    log->insert("via", caller.via);
    if (caller.service) log->insert("on_behalf_of", caller.onBehalfOf);
    if (caller.service && !caller.actor.isEmpty()) log->insert("actor", caller.actor);
    if (caller.rolesGiven) log->insert("roles", QJsonArray::fromStringList(caller.roles));
    if (r.value(0) == QLatin1String("ai") && r.value(1) == QLatin1String("examples")) {
        examples(r, req, caller, [reply](int status, const QJsonObject &o) mutable { reply(status, o); });
        return;
    }
    if (trainingRoute) {
        training(r, req, query, caller, [reply](int status, const QJsonObject &o) mutable { reply(status, o); },
                 [responder, log, timer](const QByteArray &data, const QString &type) mutable {
                     log->insert("status", 200);
                     log->insert("bytes", double(data.size()));
                     log->insert("ms", double(timer.elapsed()));
                     ServiceLog::request(*log);
                     QHttpHeaders h;
                     h.append("Content-Type", type.toUtf8());
                     responder->write(data, h, Status::Ok);
                 });
        return;
    }

    QJsonObject body;
    if (!req.body().isEmpty()) {
        QJsonParseError pe;
        const QJsonDocument d = QJsonDocument::fromJson(req.body(), &pe);
        if (pe.error != QJsonParseError::NoError || !d.isObject()) { fail(400, "bad_request", QStringLiteral("body is not a JSON object")); return; }
        body = d.object();
    }
    const bool GET = method == QHttpServerRequest::Method::Get, POST = method == QHttpServerRequest::Method::Post,
               PATCH = method == QHttpServerRequest::Method::Patch, PUT = method == QHttpServerRequest::Method::Put,
               DEL = method == QHttpServerRequest::Method::Delete;
    // A service token is never an admin, even when its account is one.
    const bool admin = !caller.service && m_engine->isAdmin(caller.user);
    const SubmittedBy by{caller.user, caller.client, caller.host, caller.onBehalfOf, QString()};

    // A service client acting for a screen (X-Nucleo-Screen): only what that screen's served bindings offer
    // (docs/ui-screens.md §5.6); the screen's app only.
    if (caller.service && !caller.screen.isEmpty()) {
        log->insert("screen", caller.screenApp + QLatin1Char('/') + caller.screen);
        if (!caller.screenRefused.isEmpty()) { fail(403, "forbidden", caller.screenRefused); return; }
        const auto regIt = m_engine->apps().constFind(caller.screenApp);
        const Registration::LoadedScreen *ls = nullptr;
        if (regIt != m_engine->apps().constEnd()) {
            const auto sIt = regIt->screens.constFind(caller.screen);
            if (sIt != regIt->screens.cend()) ls = &sIt.value();
        }
        if (!ls) { fail(404, "not_found", QStringLiteral("no screen %1/%2").arg(caller.screenApp, caller.screen)); return; }
        const QString sec = r.value(2);
        bool allowed = false;
        if (r.value(0) == QLatin1String("apps") && r.value(1) == caller.screenApp) {
            if (GET) {
                allowed = (sec == QLatin1String("screens") && (r.size() == 3 || ls->allow.screens.contains(r.value(3))))
                          || (sec == QLatin1String("events") && r.size() == 3)
                          || (sec == QLatin1String("tasks") && (r.size() == 3 || ls->allow.tasks.contains(r.value(3))))
                          || (sec == QLatin1String("files") && r.size() >= 5 && ls->allow.roots.contains(r.value(3)))
                          || sec == QLatin1String("projects");
            } else if (POST && sec == QLatin1String("quick") && !query.hasQueryItem("job")) {
                if (r.size() == 4) allowed = ls->allow.quick.contains(r[3]);
                else if (r.size() == 3) {
                    allowed = body.value("requests").isArray() && !body.value("requests").toArray().isEmpty();
                    for (const auto &q : body.value("requests").toArray()) allowed = allowed && ls->allow.quick.contains(q.toObject().value("name").toString());
                }
            } else if (POST && sec == QLatin1String("submit") && r.size() == 3) {
                allowed = ls->allow.tasks.contains(body.value("task").toString());
            }
        }
        if (!allowed) {
            fail(403, "forbidden", QStringLiteral("screen %1/%2 does not offer this request").arg(caller.screenApp, caller.screen));
            return;
        }
    } else if (caller.service) {
    // A service client reads, submits and cancels in its own apps; nothing else (docs/api.md §2).
        const bool appsList = r.size() == 1 && r[0] == QLatin1String("apps") && GET;
        const bool ownApp = r.value(0) == QLatin1String("apps") && caller.service->apps.contains(r.value(1));
        // A quick request named for the client, in no folder or in one of the user's projects of that app (0.19.0:
        // pickers such as CREMP's atlases.list read the picked job's files from the project folder); never in a job folder.
        const bool namedQuick = r.value(0) == QLatin1String("apps") && POST && r.size() == 4 && r[2] == QLatin1String("quick")
                                && caller.service->quick.value(r[1]).contains(r[3]) && !query.hasQueryItem("job");
        // Several of its named quick requests in one call (docs/ui-screens.md §5.3).
        bool namedBatch = r.value(0) == QLatin1String("apps") && POST && r.size() == 3 && r[2] == QLatin1String("quick") && !query.hasQueryItem("job")
                          && body.value("requests").isArray() && !body.value("requests").toArray().isEmpty();
        for (const auto &q : body.value("requests").toArray())
            namedBatch = namedBatch && caller.service->quick.value(r.value(1)).contains(q.toObject().value("name").toString());
        const bool allowed = appsList || namedQuick || namedBatch
            || (ownApp && GET)
            || (ownApp && POST && r.size() == 3 && r[2] == QLatin1String("submit"))
            || (ownApp && POST && r.size() == 7 && r[2] == QLatin1String("projects") && r[4] == QLatin1String("jobs") && r[6] == QLatin1String("cancel"));
        if (!allowed) {
            fail(403, "forbidden", QStringLiteral("service client %1 may only read, submit and cancel jobs of %2, and call its named quick requests")
                                       .arg(caller.service->name, QStringList(caller.service->apps.keys()).join(QStringLiteral(", "))));
            return;
        }
    }

    // ---- watches (docs/watches.md): their state, for admins
    if (r == QStringList{"watches"} && GET) {
        if (!admin) { fail(403, "forbidden", QStringLiteral("admins only")); return; }
        reply(200, m_watches ? m_watches->status() : QJsonObject{{"watches", QJsonArray()}});
        return;
    }

    // ---- instruments, controller side (docs/instruments.md §3-5)
    if (r.value(0) == QLatin1String("instruments")) {
        if (!m_instruments) { fail(404, "not_found", QStringLiteral("no instruments")); return; }
        const QString addr = req.remoteAddress().toString();
        auto mayControl = [&](Instrument *inst) { return admin || inst->config().controllers.contains(caller.user); };
        if (r.size() == 1 && GET) {
            QJsonArray list;
            for (const QString &n : m_instruments->names())
                if (mayControl(m_instruments->get(n))) list.append(m_instruments->get(n)->status());
            reply(200, {{"instruments", list}});
            return;
        }
        Instrument *inst = m_instruments->get(r.value(1));
        if (!inst) { fail(404, "not_found", QStringLiteral("no instrument %1").arg(r.value(1))); return; }
        if (!mayControl(inst)) { fail(403, "forbidden", QStringLiteral("%1 is not a controller of %2").arg(caller.user, inst->config().name)); return; }
        log->insert("instrument", inst->config().name);
        auto answer = [reply, replyResult](const InstrumentResult &res) mutable {
            if (res.ok()) reply(res.http, res.body); else replyResult(Result::fail(res.http, res.code, res.message, res.body));
        };
        const QString sub = r.value(2);
        if (r.size() == 2 && GET) { reply(200, inst->status()); return; }
        if (r.size() == 3 && sub == QLatin1String("state") && GET) { reply(200, inst->stateJson()); return; }
        if (r.size() == 3 && sub == QLatin1String("commands") && POST) {
            log->insert("on_behalf_of", body.value("on_behalf_of").toString());
            answer(inst->submit(body, caller.user, addr));
            return;
        }
        if (r.size() == 3 && sub == QLatin1String("commands") && GET) { reply(200, inst->openCommands()); return; }
        // Remote control lease (docs/instruments.md §4.1)
        if (r.size() == 3 && sub == QLatin1String("lease") && GET) { reply(200, inst->leaseJson()); return; }
        if (r.size() == 3 && sub == QLatin1String("lease") && POST) {
            log->insert("on_behalf_of", body.value("on_behalf_of").toString());
            answer(inst->requestLease(body, caller.user, addr));
            return;
        }
        // Renew and release name the holder (MUNGE user + on_behalf_of in the body), not a lease id (0.22.0).
        if (r.size() == 4 && sub == QLatin1String("lease") && r[3] == QLatin1String("renew") && POST) {
            log->insert("on_behalf_of", body.value("on_behalf_of").toString());
            answer(inst->renewLease(body, caller.user, addr));
            return;
        }
        if (r.size() == 4 && sub == QLatin1String("lease") && r[3] == QLatin1String("release") && POST) {
            log->insert("on_behalf_of", body.value("on_behalf_of").toString());
            answer(inst->releaseLease(body, caller.user, admin, addr));
            return;
        }
        if (r.size() == 4 && sub == QLatin1String("commands") && GET) { answer(inst->command(r[3])); return; }
        if (r.size() == 5 && sub == QLatin1String("commands") && r[4] == QLatin1String("cancel") && POST) {
            answer(inst->cancel(r[3], caller.user + (body.value("on_behalf_of").toString().isEmpty() ? QString() : QStringLiteral(" for ") + body.value("on_behalf_of").toString()), addr));
            return;
        }
        if (r.size() == 3 && sub == QLatin1String("stream") && GET) {
            bool ok = true;
            qint64 after = query.hasQueryItem("after") ? query.queryItemValue("after", QUrl::FullyDecoded).toLongLong(&ok) : 0;
            if (!ok || after < 0) { fail(400, "bad_request", QStringLiteral("after must be a sequence number >= 0")); return; }
            int limit = query.hasQueryItem("limit") ? query.queryItemValue("limit", QUrl::FullyDecoded).toInt() : 500;
            // tail=N: the latest N entries at once (0.22.0), in place of after/wait/limit.
            if (query.hasQueryItem("tail")) {
                const int tail = query.queryItemValue("tail", QUrl::FullyDecoded).toInt(&ok);
                if (!ok || tail < 1 || tail > 5000) { fail(400, "bad_request", QStringLiteral("tail must be 1-5000")); return; }
                if (query.hasQueryItem("after") || query.hasQueryItem("wait") || query.hasQueryItem("limit")) {
                    fail(400, "bad_request", QStringLiteral("tail is not combined with after, wait or limit"));
                    return;
                }
                after = std::max<qint64>(0, inst->lastSeq() - tail);
                limit = tail;
            }
            inst->readStream(after, query.hasQueryItem("tail") ? 0 : query.queryItemValue("wait", QUrl::FullyDecoded).toInt(), limit,
                             [reply](const QJsonObject &o) mutable { reply(200, o); });
            return;
        }
        // Stored log and run sessions (docs/instruments.md §5.1)
        if (r.size() == 3 && sub == QLatin1String("sessions") && GET) {
            reply(200, inst->logSessions(query.hasQueryItem("limit") ? query.queryItemValue("limit", QUrl::FullyDecoded).toInt() : 100, query.queryItemValue("before", QUrl::FullyDecoded)));
            return;
        }
        if (r.size() == 4 && sub == QLatin1String("sessions") && GET) { answer(inst->logSession(r[3])); return; }
        if (r.size() == 5 && sub == QLatin1String("sessions") && r[4] == QLatin1String("file") && GET) { answer(inst->logSessionFile(r[3])); return; }
        if (r.size() == 3 && sub == QLatin1String("log") && GET) {
            bool ok = true;
            const qint64 after = query.hasQueryItem("after") ? query.queryItemValue("after", QUrl::FullyDecoded).toLongLong(&ok) : 0;
            if (!ok || after < 0) { fail(400, "bad_request", QStringLiteral("after must be a sequence number >= 0")); return; }
            reply(200, inst->logEntries(query.queryItemValue("session", QUrl::FullyDecoded), query.queryItemValue("kind", QUrl::FullyDecoded), after,
                                        query.hasQueryItem("limit") ? query.queryItemValue("limit", QUrl::FullyDecoded).toInt() : 500));
            return;
        }
        if (r.size() == 3 && sub == QLatin1String("simulator") && POST) { answer(inst->simulator(body, caller.user)); return; }
        // Live video (docs/instruments.md §10.2): the newest frame, made for this viewer.
        if (r.size() == 3 && sub == QLatin1String("video") && GET) { reply(200, inst->videoStatus()); return; }
        if (r.size() == 4 && sub == QLatin1String("video") && r[3] == QLatin1String("frame") && GET) {
            bool ok1 = true, ok2 = true, ok3 = true, ok4 = true, ok5 = true;
            auto num = [&query](const char *k, qint64 dflt, bool *ok) {
                return query.hasQueryItem(QLatin1String(k)) ? query.queryItemValue(QLatin1String(k), QUrl::FullyDecoded).toLongLong(ok) : dflt;
            };
            const qint64 after = num("after", -1, &ok1);
            const qint64 wait = num("wait", 0, &ok2), maxSide = num("max_side", 0, &ok3), quality = num("quality", 85, &ok4), fps = num("fps", 10, &ok5);
            const QString encoding = query.hasQueryItem("encoding") ? query.queryItemValue("encoding", QUrl::FullyDecoded) : QStringLiteral("jpeg");
            if (!ok1 || !ok2 || !ok3 || !ok4 || !ok5 || after < -1 || wait < 0 || wait > 30 || maxSide < 0 || maxSide > 16384 || quality < 1 || quality > 100
                || fps < 1 || fps > 60 || (encoding != QLatin1String("jpeg") && encoding != QLatin1String("png"))) {
                fail(400, "bad_request", QStringLiteral("after >= -1, wait 0-30, max_side 0-16384, quality 1-100, fps 1-60, encoding jpeg or png"));
                return;
            }
            inst->video()->viewerFrame(caller.user + QLatin1Char('@') + addr, after, int(wait * 1000), int(fps),
                                       [responder, log, timer, encoding, maxSide, quality, replyResult](FramePtr f) mutable {
                log->insert("ms", double(timer.elapsed()));
                if (!f) {
                    log->insert("status", 204);
                    ServiceLog::request(*log);
                    responder->write(QByteArray(), QHttpHeaders(), Status::NoContent);
                    return;
                }
                QByteArray img;
                QString e;
                if (!renderFrame(*f, encoding, int(maxSide), int(quality), &img, &e)) { replyResult(Result::fail(500, QStringLiteral("internal"), e)); return; }
                log->insert("status", 200);
                ServiceLog::request(*log);
                QHttpHeaders h;
                h.append("Content-Type", encoding == QLatin1String("png") ? "image/png" : "image/jpeg");
                h.append("Cache-Control", "no-store");
                h.append("X-Frame-Seq", QByteArray::number(f->seq));
                h.append("X-Frame-Time", f->header.value("time").toString(f->received).toLatin1());
                h.append("X-Frame-Width", QByteArray::number(f->width));
                h.append("X-Frame-Height", QByteArray::number(f->height));
                h.append("X-Frame-Bits", QByteArray::number(f->encoding == QLatin1String("raw") ? f->bits : 8));
                h.append("X-Frame-Header", QJsonDocument(f->header).toJson(QJsonDocument::Compact).toBase64());
                responder->write(img, h, Status::Ok);
            });
            return;
        }
        fail(404, "not_found", QStringLiteral("no such path"));
        return;
    }

    // ---- the AI link (docs/ai-link.md): requests become jobs of the "ai" app
    if (r.value(0) == QLatin1String("ai")) {
        if (!m_ai) { fail(404, "not_found", QStringLiteral("no AI link")); return; }
        if (r.size() == 2 && r[1] == QLatin1String("status") && GET) {
            m_ai->liveStatus([reply](const QJsonObject &o) mutable { reply(200, o); });
            return;
        }
        if (r.size() == 2 && r[1] == QLatin1String("skills") && GET) {
            if (!m_ai->enabled()) { fail(503, "ai_unavailable", m_ai->reason()); return; }
            reply(200, {{"skills", m_ai->skills(caller.user)}});
            return;
        }
        if (r.size() == 2 && r[1] == QLatin1String("requests") && POST) {
            Job job;
            if (Result res = m_ai->request(caller.user, by, body, &job); !res.ok()) { replyResult(res); return; }
            log->insert("app", "ai");
            log->insert("project", job.project);
            log->insert("job", job.name);
            log->insert("skill", job.task);
            reply(202, {{"job", job.toJson()}});
            return;
        }
        if (r.size() == 4 && r[1] == QLatin1String("requests") && GET) {
            QJsonObject o;
            log->insert("project", r[2]);
            log->insert("job", r[3]);
            if (Result res = m_ai->result(caller.user, r[2], r[3], &o); !res.ok()) { replyResult(res); return; }
            reply(200, o);
            return;
        }
        fail(404, "not_found", QStringLiteral("no such path"));
        return;
    }

    // ---- admin
    if (r.value(0) == QLatin1String("admin")) {
        if (!admin) { fail(403, "forbidden", QStringLiteral("admins only")); return; }
        if (r.size() == 2 && r[1] == QLatin1String("status") && GET) {
            QJsonObject st = m_engine->status();
            if (m_ai) st.insert("ai", m_ai->status());
            if (m_engine->aiExamples()) st.insert("ai_examples", m_engine->aiExamples()->status());
            reply(200, st);
            return;
        }
        if (r.size() == 2 && r[1] == QLatin1String("check") && POST) {
            const bool repair = body.value("repair").toBool();
            QJsonObject report = m_engine->check(body.value("app").toString(), body.value("user").toString(),
                                                 body.value("project").toString(), repair);
            // Instruments' records (docs/instruments.md §7.1), unless the check is limited to an app's projects.
            if (m_instruments && body.value("app").toString().isEmpty() && body.value("user").toString().isEmpty()
                && body.value("project").toString().isEmpty()) {
                const QJsonObject ir = m_instruments->check(repair);
                report.insert("instruments", ir.value("instruments"));
                report.insert("issues", report.value("issues").toInt() + ir.value("issues").toInt());
                report.insert("repaired", report.value("repaired").toInt() + ir.value("repaired").toInt());
            }
            reply(200, report);
            return;
        }
        if (r.size() == 2 && r[1] == QLatin1String("reload") && POST) {
            if (!m_engine->reloadApps(&e)) { fail(500, "internal", e); return; }
            reply(200, {{"apps", int(m_engine->apps().size())}});
            return;
        }
        fail(404, "not_found", QStringLiteral("no such path"));
        return;
    }
    if (r.value(0) != QLatin1String("apps")) { fail(404, "not_found", QStringLiteral("no such path")); return; }
    if (r.size() == 1 && GET) {
        QJsonArray apps;
        for (const auto &reg : m_engine->apps())
            if (!caller.service || caller.service->apps.contains(reg.app) || caller.service->quick.contains(reg.app)) apps.append(QJsonObject{{"app", reg.app}, {"name", reg.name}, {"version", reg.version},
                                    {"project_model", reg.projectModel}, {"main_task", reg.mainTask}, {"theme", reg.theme}});
        reply(200, {{"apps", apps}});
        return;
    }
    const QString app = r.value(1);
    const auto regIt = m_engine->apps().constFind(app);
    if (regIt == m_engine->apps().constEnd()) { fail(404, "not_found", QStringLiteral("no app %1").arg(app)); return; }
    const Registration &reg = regIt.value();
    // Admins may act on another user's projects with ?user=.
    const QString user = admin && query.hasQueryItem("user") ? query.queryItemValue("user", QUrl::FullyDecoded) : caller.user;
    log->insert("for_user", user);
    const QString section = r.value(2);

    if (section == QLatin1String("submit") && r.size() == 3 && (POST || GET)) {
        submit(app, user, caller, body, query, POST, reply);
        return;
    }
    // The sbatch script an example job of this task would get (the user's template filled in, or Nucleo's own).
    if (section == QLatin1String("slurm") && r.size() == 4 && r[3] == QLatin1String("preview") && POST) {
        const auto t = reg.tasks.constFind(body.value("task").toString());
        if (t == reg.tasks.cend()) { fail(404, "not_found", QStringLiteral("no task %1").arg(body.value("task").toString())); return; }
        QJsonObject ex = body.value("execution").toObject();
        if (!ex.contains("mode")) ex.insert("mode", QStringLiteral("slurm"));
        if (ex.value("mode").toString() != QLatin1String("slurm")) { fail(400, "bad_request", QStringLiteral("the preview is for mode slurm")); return; }
        Job j;
        j.app = app;
        j.user = user;
        j.project = QStringLiteral("P1_example_%1").arg(QDate::currentDate().toString(QStringLiteral("ddMMyy")));
        j.name = QStringLiteral("J1");
        j.task = t->task;
        QString e2;
        if (!t->resolveExecution(ex, &j.execution, &e2)) { fail(400, "invalid_params", e2); return; }
        const QString dir = StorageLayout(m_engine->config().storageRoot).jobDir(user, j.project, j.name);
        reply(200, {{"script", slurmScript(j, reg, dir, m_engine->config().nucleoRun)}, {"job_dir", dir}});
        return;
    }
    if (section == QLatin1String("tasks") && GET) {
        if (r.size() == 3) {
            QJsonArray tasks;
            for (const auto &t : reg.tasks)
                tasks.append(QJsonObject{{"task", t.task}, {"title", t.title}, {"description", t.description}});
            reply(200, {{"tasks", tasks}});
            return;
        }
        if (r.size() == 4 && reg.tasks.contains(r[3])) { reply(200, reg.tasks.value(r[3]).raw); return; }
        fail(404, "not_found", QStringLiteral("no task %1").arg(r.value(3)));
        return;
    }
    // ---- screens (docs/ui-screens.md §5.1)
    if (section == QLatin1String("screens") && GET) {
        if (r.size() == 3) {
            QJsonArray list;
            QStringList ids = reg.screens.keys();
            ids.sort();
            for (const QString &id : std::as_const(ids)) {
                const QJsonObject d = reg.screens.value(id).description;
                list.append(QJsonObject{{"screen", id}, {"title", d.value("title")}, {"top", d.value("top")}, {"hash", reg.screens.value(id).hash}});
            }
            reply(200, {{"format", screens::kFormat}, {"program", QJsonObject{{"name", reg.app}, {"version", reg.version}}}, {"screens", list}});
            return;
        }
        const auto sIt = reg.screens.constFind(r.value(3));
        if (sIt == reg.screens.cend()) { fail(404, "not_found", QStringLiteral("app %1 has no screen %2").arg(app, r.value(3))); return; }
        if (r.size() == 4) {
            const QByteArray etag = '"' + sIt->hash.toLatin1() + '"';
            QHttpHeaders h;
            h.append("ETag", etag);
            h.append("Cache-Control", "no-cache");
            log->insert("ms", double(timer.elapsed()));
            if (req.value("if-none-match") == etag) {
                log->insert("status", 304);
                ServiceLog::request(*log);
                responder->write(QByteArray(), h, Status::NotModified);
                return;
            }
            const QByteArray data = QJsonDocument(QJsonObject{{"description", sIt->description}, {"bindings", sIt->bindings}, {"hash", sIt->hash}})
                                        .toJson(QJsonDocument::Compact);
            log->insert("status", 200);
            log->insert("bytes", double(data.size()));
            ServiceLog::request(*log);
            h.append("Content-Type", "application/json");
            responder->write(data, h, Status::Ok);
            return;
        }
        if (r.size() == 6 && r[4] == QLatin1String("icons") && isSafePathPart(r[5])) {
            QFile f(reg.screensDir + QStringLiteral("/icons/") + r[5]);
            if (!f.open(QIODevice::ReadOnly)) { fail(404, "not_found", QStringLiteral("no icon %1").arg(r[5])); return; }
            const QByteArray data = f.readAll();
            log->insert("status", 200);
            log->insert("ms", double(timer.elapsed()));
            ServiceLog::request(*log);
            QHttpHeaders h;
            h.append("Content-Type", QMimeDatabase().mimeTypeForFileNameAndData(r[5], data).name().toUtf8());
            h.append("Cache-Control", "max-age=86400");
            responder->write(data, h, Status::Ok);
            return;
        }
        fail(404, "not_found", QStringLiteral("no such path"));
        return;
    }
    // ---- the app's events for screens (§5.3): long-poll, ?after=<seq>&wait=<s>&limit=<n>
    if (section == QLatin1String("events") && r.size() == 3 && GET) {
        m_engine->appEvents()->read(app, user, query.queryItemValue("after").toLongLong(), query.queryItemValue("wait").toInt(),
                                    query.hasQueryItem("limit") ? query.queryItemValue("limit").toInt() : 500,
                                    [reply](const QJsonObject &o) mutable { reply(200, o); });
        return;
    }
    // ---- several quick requests in one call (§5.3): {"requests": [{"id", "name", "args"}]}, run side by side
    if (section == QLatin1String("quick") && r.size() == 3 && POST) {
        const QJsonArray requests = body.value("requests").toArray();
        if (requests.isEmpty() || requests.size() > 20) { fail(400, "bad_request", QStringLiteral("\"requests\": 1 to 20 of {id, name, args}")); return; }
        QSet<QString> ids;
        for (const auto &q : requests) {
            const QString id = q.toObject().value("id").toString();
            if (id.isEmpty() || ids.contains(id)) { fail(400, "bad_request", QStringLiteral("each request needs its own \"id\"")); return; }
            ids.insert(id);
            if (caller.service && caller.screen.isEmpty() && !caller.service->quick.value(app).contains(q.toObject().value("name").toString())) {
                fail(403, "forbidden", QStringLiteral("service client %1 may not call %2").arg(caller.service->name, q.toObject().value("name").toString()));
                return;
            }
        }
        auto answers = std::make_shared<QJsonObject>();
        auto left = std::make_shared<int>(int(requests.size()));
        for (const auto &q : requests) {
            const QJsonObject o = q.toObject();
            const QString id = o.value("id").toString();
            m_engine->quick(app, user, o.value("name").toString(), withFacts(o.value("args").toObject(), caller),
                            [reply, answers, left, id](const Result &res, const QJsonObject &out) mutable {
                                answers->insert(id, res.ok() ? out : res.toJson());
                                if (--*left == 0) reply(200, {{"answers", *answers}});
                            },
                            query.queryItemValue("project", QUrl::FullyDecoded), QString(), caller.service ? caller.actor : QString());
        }
        return;
    }
    if (section == QLatin1String("quick") && r.size() == 4 && POST) {
        // ?project=<folder>[&job=J<n>]: the request runs in that folder and may write app files there.
        m_engine->quick(app, user, r[3], withFacts(body, caller), [reply, replyResult](const Result &res, const QJsonObject &out) mutable {
            if (res.ok()) reply(200, out); else replyResult(res);
        }, query.queryItemValue("project", QUrl::FullyDecoded), query.queryItemValue("job", QUrl::FullyDecoded),
           caller.service ? caller.actor : QString());
        return;
    }
    if (section == QLatin1String("files") && r.size() >= 5 && GET) {
        // A file under one of the app's file_roots, read as the user (registration "file_roots").
        const QString rel = r.mid(4).join(QLatin1Char('/'));
        // ?max=256|512|1024|2048: a JPEG preview of an image (docs/ui-screens.md §5.4).
        bool maxOk = true;
        const int max = query.hasQueryItem("max") ? query.queryItemValue("max").toInt(&maxOk) : 0;
        if (!maxOk || (max != 0 && max != 256 && max != 512 && max != 1024 && max != 2048)) { fail(400, "bad_request", QStringLiteral("max: 256, 512, 1024 or 2048")); return; }
        m_engine->readAppFile(app, user, r[3], rel, [responder, log, timer, replyResult, rel, max](const Result &res, const QByteArray &data) mutable {
            if (!res.ok()) { replyResult(res); return; }
            QByteArray body = data;
            QByteArray type = QMimeDatabase().mimeTypeForFileNameAndData(rel, data).name().toUtf8();
            if (max) {
                QString why;
                QByteArray jpeg;
                if (!previewJpeg(data, max, &jpeg, &why)) { replyResult(Result::fail(415, "not_an_image", QStringLiteral("%1: %2").arg(rel, why))); return; }
                body = jpeg;
                type = "image/jpeg";
            }
            log->insert("status", 200);
            log->insert("bytes", double(body.size()));
            log->insert("ms", double(timer.elapsed()));
            ServiceLog::request(*log);
            QHttpHeaders h;
            h.append("Content-Type", type);
            responder->write(body, h, Status::Ok);
        });
        return;
    }
    if (section == QLatin1String("config") && r.size() == 3 && GET) {
        QJsonObject cfg;
        if (!reg.configFile.isEmpty() && !readJsonObject(reg.configFile, &cfg, &e)) { fail(500, "internal", e); return; }
        reply(200, cfg);
        return;
    }
    if (section == QLatin1String("preferences") && r.size() == 3 && (GET || PUT)) {
        const QString f = m_engine->preferencesFile(user, app);
        if (GET) { QJsonObject prefs; readJsonObject(f, &prefs, nullptr); reply(200, prefs); return; }
        if (!m_engine->ensureUserDataDir(user, &e) || !writeJsonAtomic(f, body, &e)) { fail(500, "internal", e); return; }
        reply(200, body);
        return;
    }
    if (section == QLatin1String("operations") && GET) {
        if (r.size() == 3) {
            QJsonArray ops;
            for (const auto &op : m_engine->projectOps(user)) if (op.app == app) ops.append(op.toJson());
            reply(200, {{"operations", ops}});
            return;
        }
        if (r.size() == 4) {
            Engine::ProjectOp op;
            if (Result res = m_engine->projectOp(user, r[3], &op); !res.ok()) { replyResult(res); return; }
            reply(200, op.toJson());
            return;
        }
    }
    if (section != QLatin1String("projects")) { fail(404, "not_found", QStringLiteral("no such path")); return; }

    if (r.size() == 3) {
        if (GET) {
            QList<Project> list;
            if (Result res = m_engine->listProjects(app, user, &list); !res.ok()) { replyResult(res); return; }
            QJsonArray out;
            for (const auto &pr : list) out.append(projectJson(pr, m_engine));
            reply(200, {{"projects", out}});
            return;
        }
        if (POST) {
            Project pr;
            if (Result res = m_engine->createProject(app, user, body.value("name").toString(), &pr, body.value("location").toString()); !res.ok()) { replyResult(res); return; }
            log->insert("project", pr.folder);
            // {"name", "info"}: the app's own fields go with the new project.
            if (body.contains("info"))
                if (Result res = m_engine->updateProject(app, user, pr.folder, {{"info", body.value("info")}}, &pr); !res.ok()) { replyResult(res); return; }
            reply(201, projectJson(pr, m_engine));
            return;
        }
    }
    const QString folder = r.value(3);
    log->insert("project", folder);
    if (r.size() == 4) {
        Project pr;
        if (GET) {
            if (Result res = m_engine->getProject(app, user, folder, &pr); !res.ok()) { replyResult(res); return; }
            QList<Job> jobs;
            m_engine->listJobs(app, user, folder, &jobs);
            QJsonArray js;
            for (const Job &j : jobs) js.append(summary(j, m_engine->jobPath(j)));
            QJsonObject o = projectJson(pr, m_engine);
            o.insert("jobs", js);
            reply(200, o);
            return;
        }
        if (PATCH) {
            // {"dir"}: the folder was moved by hand; the other fields as before.
            QJsonObject rest = body;
            if (rest.contains("dir")) {
                if (Result res = m_engine->repointProject(app, user, folder, rest.take("dir").toString(), &pr); !res.ok()) { replyResult(res); return; }
            }
            if (!rest.isEmpty())
                if (Result res = m_engine->updateProject(app, user, folder, rest, &pr); !res.ok()) { replyResult(res); return; }
            if (rest.isEmpty() && !body.contains("dir")) { fail(400, "bad_request", QStringLiteral("nothing to change")); return; }
            reply(200, projectJson(pr, m_engine));
            return;
        }
        if (DEL) {
            Engine::ProjectOp op;
            if (Result res = m_engine->startProjectOp(app, user, folder, QStringLiteral("delete"), body, &op); !res.ok()) { replyResult(res); return; }
            reply(202, {{"operation", op.toJson()}});
            return;
        }
    }
    // Move, copy and archive run in the background: follow them with GET /apps/{app}/operations/{id}.
    if (r.size() == 5 && POST && (r[4] == QLatin1String("move") || r[4] == QLatin1String("copy") || r[4] == QLatin1String("archive"))) {
        Engine::ProjectOp op;
        if (Result res = m_engine->startProjectOp(app, user, folder, r[4], body, &op); !res.ok()) { replyResult(res); return; }
        QJsonObject o{{"operation", op.toJson()}};
        Project np;
        if (!op.newProject.isEmpty() && m_engine->getProject(app, user, op.newProject, &np).ok()) o.insert("project", projectJson(np, m_engine));
        reply(202, o);
        return;
    }
    if (r.value(4) != QLatin1String("jobs")) { fail(404, "not_found", QStringLiteral("no such path")); return; }
    if (r.size() == 5) {
        if (GET) {
            QList<Job> jobs;
            if (Result res = m_engine->listJobs(app, user, folder, &jobs); !res.ok()) { replyResult(res); return; }
            const QString since = query.queryItemValue("since", QUrl::FullyDecoded);
            const QString state = query.queryItemValue("state", QUrl::FullyDecoded);
            QJsonArray js;
            for (const Job &j : jobs)
                if ((since.isEmpty() || j.updated > since) && (state.isEmpty() || toString(j.state) == state))
                    js.append(summary(j, m_engine->jobPath(j)));
            reply(200, {{"jobs", js}, {"time", isoNow()}});
            return;
        }
        if (POST && app == QLatin1String("ai")) { fail(403, "forbidden", QStringLiteral("AI jobs are made through POST /api/v1/ai/requests")); return; }
        if (POST) {
            Job j;
            if (Result res = m_engine->createJob(app, user, folder, body, by, &j); !res.ok()) { replyResult(res); return; }
            log->insert("job", j.name);
            reply(201, j.toJson());
            return;
        }
    }
    const QString jobName = r.value(5);
    log->insert("job", jobName);
    Job job;
    if (r.size() == 6) {
        if (GET) {
            if (Result res = m_engine->getJob(app, user, folder, jobName, &job); !res.ok()) { replyResult(res); return; }
            QJsonObject o = job.toJson(), progress;
            readJsonObject(m_engine->jobPath(job) + QLatin1Char('/') + QLatin1String(jobfile::kProgress), &progress, nullptr);
            o.insert("progress", progress);
            reply(200, o);
            return;
        }
        if (PATCH && app == QLatin1String("ai") && (body.size() != 1 || !body.contains("notes"))) {
            fail(403, "forbidden", QStringLiteral("only the notes of an AI job can change"));
            return;
        }
        if (PATCH) {
            if (Result res = m_engine->updateJob(app, user, folder, jobName, body, &job); !res.ok()) { replyResult(res); return; }
            reply(200, job.toJson());
            return;
        }
        if (DEL) {
            // ?children=delete: the jobs below it go too; ?children=keep: only this job, its children stay.
            const QString children = query.queryItemValue("children", QUrl::FullyDecoded);
            if (!children.isEmpty() && children != QLatin1String("delete") && children != QLatin1String("keep")) {
                fail(400, "bad_request", QStringLiteral("children must be delete or keep"));
                return;
            }
            const Engine::Children mode = children == QLatin1String("delete") ? Engine::Children::Delete
                                        : children == QLatin1String("keep")   ? Engine::Children::Keep
                                                                              : Engine::Children::Refuse;
            if (Result res = m_engine->deleteJob(app, user, folder, jobName, mode); !res.ok()) { replyResult(res); return; }
            reply(200, {{"deleted", jobName}});
            return;
        }
    }
    static const QStringList actions{"submit", "hold", "cancel", "pause", "resume", "rerun", "copy"};
    if (r.size() == 7 && POST && actions.contains(r[6])) {
        if (app == QLatin1String("ai") && r[6] == QLatin1String("copy")) { fail(403, "forbidden", QStringLiteral("AI jobs are made through POST /api/v1/ai/requests")); return; }
        if (Result res = m_engine->jobAction(app, user, folder, jobName, r[6], by, &job); !res.ok()) { replyResult(res); return; }
        reply(r[6] == QLatin1String("copy") ? 201 : 200, job.toJson());
        return;
    }
    if (r.size() >= 7 && GET) {
        if (Result res = m_engine->getJob(app, user, folder, jobName, &job); !res.ok()) { replyResult(res); return; }
        const QString dir = m_engine->jobPath(job);
        if (r.size() == 7 && r[6] == QLatin1String("events")) {
            QFile f;
            QJsonArray events;
            if (openForRead(dir + QLatin1Char('/') + QLatin1String(jobfile::kEvents), &f, nullptr))
                while (!f.atEnd()) {
                    const QJsonDocument d = QJsonDocument::fromJson(f.readLine().trimmed());
                    if (d.isObject()) events.append(d.object());
                }
            reply(200, {{"events", events}});
            return;
        }
        if (r.size() == 8 && r[6] == QLatin1String("logs")) {
            static const QHash<QString, QString> logs{
                {"stdout", jobfile::kStdout}, {"stderr", jobfile::kStderr}, {"task", jobfile::kTaskLog},
                {"debug", jobfile::kDebugLog}, {"live", jobfile::kLive}, {"slurm.out", jobfile::kSlurmOut},
                {"slurm.err", jobfile::kSlurmErr}};
            if (!logs.contains(r[7])) { fail(404, "not_found", QStringLiteral("no log %1").arg(r[7])); return; }
            QFile f;
            const qint64 from = query.queryItemValue("from", QUrl::FullyDecoded).toLongLong();
            QByteArray data;
            qint64 next = 0;
            if (openForRead(dir + QLatin1Char('/') + logs.value(r[7]), &f, nullptr)) {
                f.seek(std::min(from, f.size()));
                data = f.readAll();
                next = f.pos();
            }
            QHttpHeaders h;
            h.append("Content-Type", "text/plain; charset=utf-8");
            h.append("X-Next-Offset", QByteArray::number(next));
            log->insert("status", 200);
            log->insert("ms", double(timer.elapsed()));
            ServiceLog::request(*log);
            responder->write(data, h, Status::Ok);
            return;
        }
        if (r[6] == QLatin1String("files")) {
            // The path must stay inside the job folder (no "..", no symlink escape).
            const QString rel = r.mid(7).join(QLatin1Char('/'));
            const QString canonicalDir = QFileInfo(dir).canonicalFilePath();
            auto *f = new QFile;
            // Opened through the guard (the user's own file, in the user's folders), then the file actually opened
            // must lie in this job's folder: checked on the open file, so nothing can be swapped in between.
            const bool opened = !rel.isEmpty() && !rel.split(QLatin1Char('/')).contains(QStringLiteral(".."))
                                && openForRead(dir + QLatin1Char('/') + rel, f, nullptr);
            const QString real = opened ? QFileInfo(QStringLiteral("/proc/self/fd/%1").arg(f->handle())).symLinkTarget() : QString();
            if (!opened || canonicalDir.isEmpty() || !real.startsWith(canonicalDir + QLatin1Char('/'))) {
                delete f;
                fail(404, "not_found", QStringLiteral("no file %1 in %2").arg(rel, jobName));
                return;
            }
            const QString target = real;
            log->insert("status", 200);
            log->insert("ms", double(timer.elapsed()));
            ServiceLog::request(*log);
            responder->write(f, QMimeDatabase().mimeTypeForFile(target).name().toUtf8(), Status::Ok);
            return;
        }
    }
    fail(404, "not_found", QStringLiteral("no such path"));
}

}
