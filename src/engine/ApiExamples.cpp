// Training examples for mff-ai's training-data bank (docs/ai-examples.md §4): the users' and service clients'
// routes /api/v1/ai/examples/..., and the instrument agents' signed /agent/examples/<op>.
#include "Api.h"

#include "Instruments.h"

#include <QJsonDocument>

namespace nucleo {

namespace {
Result forbidden(const QString &m) { return Result::fail(403, QStringLiteral("forbidden"), m); }

bool jsonBody(const QHttpServerRequest &req, QJsonObject *out)
{
    if (req.body().isEmpty()) { *out = {}; return true; }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(req.body(), &pe);
    if (pe.error != QJsonParseError::NoError || !d.isObject()) return false;
    *out = d.object();
    return true;
}

Result offResult(AiExamples *ex)
{
    return Result::fail(404, QStringLiteral("examples_off"), QStringLiteral("AI examples are off: %1").arg(ex ? ex->reason() : QStringLiteral("not started")));
}
}

void Api::examples(const QStringList &r, const QHttpServerRequest &req, const Caller &caller,
                   const std::function<void(int, const QJsonObject &)> &reply)
{
    auto answer = [reply](const Result &res, const QJsonObject &body = {}) {
        if (res.ok()) reply(res.http, body); else reply(res.http, res.toJson());
    };
    AiExamples *ex = m_engine->aiExamples();
    const auto method = req.method();
    const bool GET = method == QHttpServerRequest::Method::Get, POST = method == QHttpServerRequest::Method::Post;
    const bool admin = !caller.service && m_engine->isAdmin(caller.user);
    if (caller.service && (!caller.screen.isEmpty() || !caller.screenRefused.isEmpty())) {
        answer(forbidden(QStringLiteral("examples are not sent for a screen (X-Nucleo-Screen)")));
        return;
    }
    if (r.size() == 3 && r[2] == QLatin1String("status") && GET) {
        if (!admin) { answer(forbidden(QStringLiteral("admins only"))); return; }
        QJsonObject st = ex ? ex->status() : QJsonObject{{"enabled", false}, {"reason", "not started"}};
        st.insert("store_forward", m_engine->forwardStatus());
        reply(200, st);
        return;
    }
    if (!ex || !ex->enabled()) { answer(offResult(ex)); return; }
    // POST /ai/examples/forward-store (admins): the old training store's records not yet forwarded, sent to the bank
    // (docs/ai-examples.md §8.3). The answer is the run's counts.
    if (r.size() == 3 && r[2] == QLatin1String("forward-store") && POST) {
        if (!admin) { answer(forbidden(QStringLiteral("admins only"))); return; }
        if (!m_engine->training()) { answer(Result::fail(404, QStringLiteral("training_off"), QStringLiteral("no old training store ([training] root is not set)"))); return; }
        m_engine->forwardStore([reply](const QJsonObject &run) {
            if (run.contains("error") && !run.contains("records")) reply(409, {{"error", run.value("error")}, {"code", "conflict"}});
            else reply(200, run);
        });
        return;
    }
    const QString owner = caller.service ? QStringLiteral("client:") + caller.service->name : QStringLiteral("user:") + caller.user;
    // A user sends for an app with an "ai_source"; a service client for those apps whose source is in its "ai_sources".
    auto mayUpload = [&]() {
        if (caller.service) return !caller.service->aiSources.isEmpty();
        for (const auto &reg : m_engine->apps())
            if (!reg.aiSource.isEmpty()) return true;
        return false;
    };
    if (r.size() == 3 && r[2] == QLatin1String("files") && POST) {
        if (!mayUpload()) { answer(forbidden(QStringLiteral("no app sends examples for this caller (registration \"ai_source\", clients.json \"ai_sources\")"))); return; }
        QJsonObject out;
        const Result res = ex->stage(req.body(), &out);
        answer(res, out);
        return;
    }
    if (r.size() == 2 && POST) {
        QJsonObject body;
        if (!jsonBody(req, &body)) { answer(Result::fail(400, QStringLiteral("bad_request"), QStringLiteral("body is not a JSON object"))); return; }
        const QString app = body.take(QStringLiteral("app")).toString();
        const auto it = m_engine->apps().constFind(app);
        if (it == m_engine->apps().constEnd()) {
            answer(Result::fail(400, QStringLiteral("bad_request"), QStringLiteral("app: the registered app the example comes from"), {{"field", "app"}}));
            return;
        }
        if (it->aiSource.isEmpty()) { answer(forbidden(QStringLiteral("app %1 sends no training examples (no \"ai_source\")").arg(app))); return; }
        if (caller.service && !caller.service->aiSources.contains(it->aiSource)) {
            answer(forbidden(QStringLiteral("service client %1 may not send examples of %2 (its \"ai_sources\")").arg(caller.service->name, it->aiSource)));
            return;
        }
        ex->submit(body, {it->aiSource, it->version, owner}, true, answer);
        return;
    }
    if (r.size() == 3 && GET) {
        QJsonObject out;
        const Result res = ex->get(r[2], owner, admin, &out);
        answer(res, out);
        return;
    }
    answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no such path")));
}

void Api::agentExamples(Instrument *inst, const QString &op, const QHttpServerRequest &req,
                        const std::function<void(int, const QJsonObject &)> &reply)
{
    auto answer = [reply](const Result &res, const QJsonObject &body = {}) {
        if (res.ok()) reply(res.http, body); else reply(res.http, res.toJson());
    };
    AiExamples *ex = m_engine->aiExamples();
    if (!ex || !ex->enabled()) { answer(offResult(ex)); return; }
    const InstrumentConfig &ic = inst->config();
    if (ic.aiSource.isEmpty()) { answer(forbidden(QStringLiteral("instrument %1 has no \"ai_source\"").arg(ic.name))); return; }
    const QString owner = QStringLiteral("agent:") + ic.name;
    if (op == QLatin1String("file")) {
        QJsonObject out;
        const Result res = ex->stage(req.body(), &out);
        answer(res, out);
        return;
    }
    QJsonObject body;
    if (!jsonBody(req, &body)) { answer(Result::fail(400, QStringLiteral("bad_request"), QStringLiteral("POST with a JSON object body"))); return; }
    if (op == QLatin1String("submit")) {
        ex->submit(body, {ic.aiSource, QString(), owner}, true, answer);
        return;
    }
    if (op == QLatin1String("get")) {
        QJsonObject out;
        const Result res = ex->get(body.value("id").toString(), owner, false, &out);
        answer(res, out);
        return;
    }
    answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no such path")));
}

}
