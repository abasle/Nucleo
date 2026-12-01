// The AI training-data store's routes (docs/training-store.md §4, §6).
#include "Api.h"

#include "nucleo/core/TrainingCases.h"

#include <QJsonDocument>

namespace nucleo {

namespace {
Result off() { return Result::fail(404, QStringLiteral("training_off"), QStringLiteral("the training store is off ([training] root is not set)")); }
Result forbidden(const QString &m) { return Result::fail(403, QStringLiteral("forbidden"), m); }
}

bool Api::isReviewer(const Caller &caller) const
{
    if (caller.service) return caller.service->trainingReview;
    const Config &c = m_engine->config();
    return m_engine->isAdmin(caller.user) || c.trainingReviewers.contains(caller.user)
           || (c.localMode && caller.user == m_engine->serviceUser());
}

void Api::training(const QStringList &r, const QHttpServerRequest &req, const QUrlQuery &query, const Caller &caller,
                   const std::function<void(int, const QJsonObject &)> &reply, const std::function<void(const QByteArray &, const QString &)> &replyBytes)
{
    auto answer = [&](const Result &res, const QJsonObject &body = {}) {
        if (res.ok()) reply(res.http, body); else reply(res.http, res.toJson());
    };
    TrainingStore *store = m_engine->training();
    if (!store) { answer(off()); return; }
    const auto method = req.method();
    const bool GET = method == QHttpServerRequest::Method::Get, POST = method == QHttpServerRequest::Method::Post,
               PATCH = method == QHttpServerRequest::Method::Patch;
    const bool reviewer = isReviewer(caller);
    const bool readAll = caller.service ? (caller.service->trainingRead || caller.service->trainingReview) : reviewer;
    const bool writer = caller.service && !caller.service->trainingWrite.isEmpty();
    const QString person = caller.actor;
    const QString via = caller.service ? QStringLiteral("client:") + caller.service->name : QStringLiteral("munge:") + caller.user;

    // POST /training/images: the raw bytes, not JSON.
    if (r.size() == 2 && r[1] == QLatin1String("images") && POST) {
        if (!writer && !reviewer) { answer(forbidden(QStringLiteral("only writers and reviewers upload images"))); return; }
        QJsonObject info;
        const Result res = store->putImage(req.body(), person, &info);
        answer(res, info);
        return;
    }
    QJsonObject body;
    if (!req.body().isEmpty()) {
        const QJsonDocument d = QJsonDocument::fromJson(req.body());
        if (!d.isObject()) { answer(Result::fail(400, QStringLiteral("bad_request"), QStringLiteral("body is not a JSON object"))); return; }
        body = d.object();
    }
    if (r.size() == 2 && r[1] == QLatin1String("cases") && GET) {
        reply(200, {{"cases", trainingCases()}});
        return;
    }
    if (r.size() == 3 && r[1] == QLatin1String("images") && r[2] == QLatin1String("chunks") && POST) {
        if (!writer && !reviewer) { answer(forbidden(QStringLiteral("only writers and reviewers upload images"))); return; }
        QJsonObject out;
        const Result res = store->putChunk(body, person, &out);
        answer(res, out);
        return;
    }
    if (r.size() == 3 && r[1] == QLatin1String("images") && GET) {
        if (!readAll && !store->imageMarkedBy(r[2], caller.user)) { answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no image %1").arg(r[2]))); return; }
        bool ok = true;
        const int max = query.hasQueryItem(QStringLiteral("max")) ? query.queryItemValue(QStringLiteral("max")).toInt(&ok) : 0;
        if (!ok) { answer(Result::fail(400, QStringLiteral("bad_request"), QStringLiteral("max: 256, 512, 1024 or 2048"))); return; }
        QByteArray bytes;
        QString type;
        const Result res = store->readImage(r[2], max, &bytes, &type);
        if (!res.ok()) { answer(res); return; }
        replyBytes(bytes, type);
        return;
    }
    if (r.size() == 2 && r[1] == QLatin1String("check") && POST) {
        if (caller.service || !m_engine->isAdmin(caller.user)) { answer(forbidden(QStringLiteral("only an admin runs the check"))); return; }
        reply(200, store->check());
        return;
    }
    if (r.value(1) != QLatin1String("records")) { answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no such path"))); return; }
    if (r.size() == 2 && GET) {
        QJsonObject out;
        const Result res = store->list(query, readAll ? QString() : caller.user, &out);
        answer(res, out);
        return;
    }
    if (r.size() == 2 && POST) {
        const QString c = body.value("case").toString();
        if (!caller.service || !caller.service->trainingWrite.contains(c)) {
            answer(forbidden(caller.service ? QStringLiteral("service client %1 may not write case %2").arg(caller.service->name, c)
                                            : QStringLiteral("records are written by apps (quick requests and jobs), instruments and service clients")));
            return;
        }
        QJsonObject out;
        const Result res = store->write(body, {person, via, {}, {}, caller.service->name}, &out);
        if (!res.ok()) { answer(res); return; }
        reply(out.value("result").toString() == QLatin1String("created") ? 201 : 200, out);
        return;
    }
    const QString id = r.value(2);
    QJsonObject rec;
    if (Result res = store->get(id, &rec); !res.ok()) { answer(res); return; }
    // A record not theirs is "not found" to a caller who may not read it.
    if (!readAll && rec.value("marked_by").toString() != caller.user) { answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no record %1").arg(id))); return; }
    if (r.size() == 3 && GET) { reply(200, rec); return; }
    if (r.size() == 4 && GET && r[3] == QLatin1String("events")) {
        bool ok1 = true, ok2 = true;
        const int after = query.hasQueryItem(QStringLiteral("after")) ? query.queryItemValue(QStringLiteral("after")).toInt(&ok1) : -1;
        const int limit = query.hasQueryItem(QStringLiteral("limit")) ? query.queryItemValue(QStringLiteral("limit")).toInt(&ok2) : 1000;
        if (!ok1 || !ok2) { answer(Result::fail(400, QStringLiteral("bad_request"), QStringLiteral("after and limit are whole numbers"))); return; }
        QJsonObject out;
        const Result res = store->events(id, after, limit, &out);
        answer(res, out);
        return;
    }
    if (r.size() == 4 && GET && r[3] == QLatin1String("history")) {
        QJsonObject out;
        const Result res = store->history(id, &out);
        answer(res, out);
        return;
    }
    if (r.size() == 5 && GET && r[3] == QLatin1String("revisions")) {
        bool ok = false;
        const int n = r[4].toInt(&ok);
        QJsonObject out;
        const Result res = ok ? store->revision(id, n, &out) : Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no revision %1").arg(r[4]));
        answer(res, out);
        return;
    }
    if (r.size() == 3 && PATCH) {
        if (!reviewer) { answer(forbidden(QStringLiteral("only reviewers edit records"))); return; }
        QJsonObject out;
        const Result res = store->reviewEdit(id, body, person, via, &out);
        answer(res, out);
        return;
    }
    if (r.size() == 4 && POST && r[3] == QLatin1String("validation")) {
        if (!reviewer) { answer(forbidden(QStringLiteral("only reviewers validate records"))); return; }
        QJsonObject out;
        const Result res = store->validate(id, body, person, via, &out);
        answer(res, out);
        return;
    }
    if (r.size() == 4 && POST && (r[3] == QLatin1String("append") || r[3] == QLatin1String("complete"))) {
        if (!caller.service || !caller.service->trainingWrite.contains(rec.value("case").toString())) {
            answer(forbidden(QStringLiteral("only the record's writer appends to it or completes it")));
            return;
        }
        const TrainingActor a{person, via, {}, {}, caller.service->name};
        QJsonObject out;
        const Result res = r[3] == QLatin1String("append") ? store->append(id, body, a, &out) : store->complete(id, a, &out);
        answer(res, out);
        return;
    }
    answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no such path")));
}

void Api::agentTraining(Instrument *inst, const QString &op, const QJsonObject &body, const std::function<void(int, const QJsonObject &)> &reply)
{
    auto answer = [&](const Result &res, const QJsonObject &out = {}) {
        if (res.ok()) reply(res.http, out); else reply(res.http, res.toJson());
    };
    TrainingStore *store = m_engine->training();
    if (!store) { answer(off()); return; }
    const InstrumentConfig &ic = inst->config();
    const QJsonValue mb = body.value("marked_by");
    if (!mb.isUndefined() && !mb.isNull() && (!mb.isString() || mb.toString().isEmpty() || mb.toString().size() > 128)) {
        answer(Result::fail(400, QStringLiteral("bad_request"), QStringLiteral("marked_by: 1 to 128 characters, or null")));
        return;
    }
    const TrainingActor a{mb.toString(), QStringLiteral("agent:") + ic.name, {}, ic.name, {}};
    if (op == QLatin1String("cases")) {
        QJsonArray cases;
        for (const auto &c : trainingCases())
            if (ic.trainingCases.contains(c.toObject().value("name").toString())) cases.append(c);
        reply(200, {{"cases", cases}});
        return;
    }
    if (op == QLatin1String("chunks")) {
        if (ic.trainingCases.isEmpty()) { answer(forbidden(QStringLiteral("instrument %1 has no training_cases").arg(ic.name))); return; }
        QJsonObject out;
        const Result res = store->putChunk(body, QStringLiteral("agent:") + ic.name, &out);
        answer(res, out);
        return;
    }
    if (op == QLatin1String("records")) {
        const QString c = body.value("case").toString();
        if (!ic.trainingCases.contains(c)) { answer(forbidden(QStringLiteral("instrument %1 may not write case %2 (training_cases)").arg(ic.name, c))); return; }
        QJsonObject w = body;
        w.remove(QStringLiteral("marked_by"));
        QJsonObject out;
        const Result res = store->write(w, a, &out);
        if (!res.ok()) { answer(res); return; }
        reply(out.value("result").toString() == QLatin1String("created") ? 201 : 200, out);
        return;
    }
    // The other operations name one of this instrument's records, by id or by case and key.
    QString id = body.value("id").toString();
    if (id.isEmpty()) {
        if (Result res = store->findKey(body.value("case").toString(), body.value("key").toString(), &id); !res.ok()) { answer(res); return; }
    }
    QJsonObject rec;
    if (Result res = store->get(id, &rec); !res.ok()) { answer(res); return; }
    if (rec.value("source").toObject().value("instrument").toString() != ic.name) {
        answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no record %1 of instrument %2").arg(id, ic.name)));
        return;
    }
    QJsonObject out;
    if (op == QLatin1String("get")) { reply(200, rec); return; }
    if (op == QLatin1String("append")) { answer(store->append(id, body, a, &out), out); return; }
    if (op == QLatin1String("complete")) { answer(store->complete(id, a, &out), out); return; }
    answer(Result::fail(404, QStringLiteral("not_found"), QStringLiteral("no training operation %1").arg(op)));
}

}
