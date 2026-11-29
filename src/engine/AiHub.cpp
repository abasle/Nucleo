#include "AiHub.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

namespace nucleo {

namespace {
constexpr qint64 kMaxRequestFileBytes = 2 * 1024 * 1024;  // a call file holds text and image references only
constexpr qint64 kMaxTextBytes = 200 * 1024;              // mff-ai: questions at most 200 KB
constexpr qint64 kMaxImageBytes = 10 * 1024 * 1024;       // mff-ai: images at most 10 MB
constexpr int kMaxNetworkTries = 3;
constexpr qint64 kNetworkRetryMs = 30000;
constexpr int kMaxResultBytes = 4 * 1024 * 1024;

QString sha256(const QByteArray &b) { return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex()); }
QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

// The image type from its first bytes: only PNG, JPEG and WebP are sent (mff-ai's list).
QString imageType(const QByteArray &head)
{
    if (head.startsWith("\x89PNG\r\n\x1a\n")) return QStringLiteral("image/png");
    if (head.startsWith("\xff\xd8\xff")) return QStringLiteral("image/jpeg");
    if (head.size() >= 12 && head.startsWith("RIFF") && head.mid(8, 4) == "WEBP") return QStringLiteral("image/webp");
    return {};
}

// <dir>/<rel> must be a plain file inside <dir>, reached without a symlink.
QString plainFileInside(const QString &dir, const QString &rel)
{
    if (rel.isEmpty() || rel.startsWith(QLatin1Char('/')) || rel.split(QLatin1Char('/')).contains(QStringLiteral(".."))) return {};
    const QString canonicalDir = QFileInfo(dir).canonicalFilePath();
    const QString expected = QDir::cleanPath(canonicalDir + QLatin1Char('/') + rel);
    const QFileInfo fi(expected);
    if (canonicalDir.isEmpty() || fi.isSymLink() || !fi.isFile() || fi.canonicalFilePath() != expected) return {};
    return expected;
}
} // namespace

AiHub::AiHub(Engine *engine, QObject *parent) : QObject(parent), m_engine(engine), m_config(engine->config())
{
    m_net.setProxy(QNetworkProxy::NoProxy);
    connect(&m_timer, &QTimer::timeout, this, &AiHub::relay);
    // The AI usage (no text) goes into the job's resources.json and its resource records.
    m_engine->setResourcesExtra([this](const Job &job) -> QJsonObject {
        QJsonObject rec;
        if (job.app != QLatin1String("ai") || !readRecord(job, &rec)) return {};
        QJsonObject ai{{"skill", rec.value("skill")}, {"version", rec.value("version")}};
        const QJsonObject usage = rec.value("usage").toObject();
        if (usage.value("run_id").toString() == job.runId)
            for (auto it = usage.begin(); it != usage.end(); ++it)
                if (it.key() != QLatin1String("run_id")) ai.insert(it.key(), it.value());
        return {{"ai", ai}};
    });
}

const Registration *AiHub::app() const
{
    const auto it = m_engine->apps().constFind(QStringLiteral("ai"));
    return it == m_engine->apps().constEnd() ? nullptr : &it.value();
}

bool AiHub::start(QString *error)
{
    m_reason.clear();
    if (!app()) m_reason = QStringLiteral("no \"ai\" app registration (docs/ai-link.md §13)");
    else if (m_config.aiEndpoint.isEmpty()) m_reason = QStringLiteral("[ai] endpoint is not set");
    if (!m_reason.isEmpty()) {
        qInfo().noquote() << "AI link off:" << m_reason;
        return true;
    }
    const QUrl url(m_config.aiEndpoint);
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))
        || !m_config.aiAllowedHosts.contains(url.host())) {
        if (error) *error = QStringLiteral("[ai] endpoint %1: the host must be one of [ai] allowed_hosts (%2)")
                                .arg(m_config.aiEndpoint, m_config.aiAllowedHosts.join(QStringLiteral(", ")));
        return false;
    }
    if (m_config.aiTokenFile.isEmpty()) {
        if (error) *error = QStringLiteral("[ai] token_file is not set");
        return false;
    }
    if (m_config.aiMaxJobs < 1 || m_config.aiWaitS < 1 || m_config.aiMaxCallMb < 1) {
        if (error) *error = QStringLiteral("[ai] max_jobs, wait_s and max_call_mb must be positive");
        return false;
    }
    if (token().isEmpty()) qWarning().noquote() << "AI link: the service token file" << m_config.aiTokenFile << "is missing or empty; calls fail until it is installed";
    QDir().mkpath(m_config.aiDataDir + QStringLiteral("/jobs"));
    qInfo().noquote() << "AI link on:" << app()->skills.size() << "skills, endpoint" << m_config.aiEndpoint
                      << "max_jobs" << m_config.aiMaxJobs << "wait_s" << m_config.aiWaitS;
    m_timer.start(1000);
    return true;
}

QString AiHub::token() const
{
    QFile f(m_config.aiTokenFile);
    if (m_config.aiTokenFile.isEmpty() || !f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll()).trimmed();
}

QJsonArray AiHub::skills(const QString &user) const
{
    QJsonArray out;
    if (!enabled()) return out;
    const bool admin = m_engine->isAdmin(user);
    QStringList names = app()->skills.keys();
    names.sort();
    for (const QString &n : names) {
        const Skill &s = app()->skills[n];
        if (s.roles.contains(QStringLiteral("user")) || (admin && s.roles.contains(QStringLiteral("admin")))) out.append(s.summary());
    }
    return out;
}

QString AiHub::recordFile(const Job &job) const
{
    return QStringLiteral("%1/jobs/%2/%3/%4.json").arg(m_config.aiDataDir, job.user, job.project, job.name);
}

bool AiHub::readRecord(const Job &job, QJsonObject *out) const { return readJsonObject(recordFile(job), out, nullptr); }

Result AiHub::request(const QString &user, const SubmittedBy &by, const QJsonObject &body, Job *out)
{
    if (!enabled()) return Result::fail(503, "ai_unavailable", m_reason);
    for (auto it = body.begin(); it != body.end(); ++it)
        if (it.key() != QLatin1String("skill") && it.key() != QLatin1String("inputs"))
            return Result::fail(400, "bad_request", QStringLiteral("unknown field %1 (skill, inputs)").arg(it.key()));
    const QString name = body.value("skill").toString();
    const auto sit = app()->skills.constFind(name);
    if (sit == app()->skills.constEnd()) return Result::fail(404, "not_found", QStringLiteral("no skill %1").arg(name));
    const Skill &skill = *sit;
    const bool admin = m_engine->isAdmin(user);
    if (!skill.roles.contains(QStringLiteral("user")) && !(admin && skill.roles.contains(QStringLiteral("admin"))))
        return Result::fail(403, "forbidden", QStringLiteral("skill %1 is for %2 only").arg(name, skill.roles.join(QStringLiteral(", "))));
    if (!body.value("inputs").isObject() && !body.value("inputs").isUndefined())
        return Result::fail(400, "bad_request", QStringLiteral("inputs must be an object"));
    const QJsonObject inputs = body.value("inputs").toObject();

    // Checks beyond the parameter types: lengths, own data (Q8), image counts.
    QJsonArray errs;
    auto err = [&](const QString &p, const QString &m) { errs.append(QJsonObject{{"param", p}, {"message", m}}); };
    static const QRegularExpression jobRe(QStringLiteral("^J[0-9]+$"));
    int images = 0;
    for (auto it = inputs.begin(); it != inputs.end(); ++it) {
        const SkillInput *in = skill.input(it.key());
        if (!in) continue; // the task's validation names it
        const QJsonValue v = it.value();
        if (in->type == QLatin1String("text") && v.toString().size() > in->maxChars)
            err(in->name, QStringLiteral("at most %1 characters").arg(in->maxChars));
        if (in->type == QLatin1String("project")) {
            const QStringList parts = v.toString().split(QLatin1Char('/'));
            const QString owner = parts.size() == 2 ? parts[0] : user, folder = parts.last();
            if (parts.size() > 2 || !isSafePathPart(owner) || !isSafePathPart(folder)) { err(in->name, QStringLiteral("a project folder, or <user>/<folder>")); continue; }
            if (owner != user && (skill.ownDataOnly || !admin)) { err(in->name, QStringLiteral("only your own projects")); continue; }
            if (!QFileInfo::exists(StorageLayout(m_config.storageRoot).projectDir(owner, folder) + QStringLiteral("/project.json")))
                err(in->name, QStringLiteral("no project %1").arg(v.toString()));
        }
        if (in->type == QLatin1String("jobs"))
            for (const auto &j : v.toArray())
                if (!jobRe.match(j.toString()).hasMatch()) err(in->name, QStringLiteral("%1 is not a job name").arg(j.toString()));
        auto checkImage = [&](const QJsonValue &iv) {
            const QString path = iv.toString();
            images++;
            if (!path.startsWith(QLatin1Char('/')) || path.contains(QLatin1Char('\n'))) err(in->name, QStringLiteral("%1 is not an absolute path").arg(path));
        };
        if (in->type == QLatin1String("image")) checkImage(v);
        if (in->type == QLatin1String("images")) for (const auto &iv : v.toArray()) checkImage(iv);
    }
    if (images > skill.maxImages) err(QStringLiteral("images"), QStringLiteral("at most %1 images").arg(skill.maxImages));
    if (!errs.isEmpty()) return Result::fail(400, "invalid_params", QStringLiteral("invalid inputs"), {{"errors", errs}});

    // The user's AI project, created on first use.
    QList<Project> projects;
    if (Result r = m_engine->listProjects(QStringLiteral("ai"), user, &projects); !r.ok()) return r;
    Project project;
    for (const Project &p : projects)
        if (!p.archived && p.name == QLatin1String("AI")) { project = p; break; }
    if (project.folder.isEmpty())
        if (Result r = m_engine->createProject(QStringLiteral("ai"), user, QStringLiteral("AI"), &project); !r.ok()) return r;

    Job job;
    // The title is the skill's: a title typed by a person would put their text in the records (Q13).
    const QJsonObject req{{"task", name}, {"title", skill.title}, {"params", inputs}};
    if (Result r = m_engine->createJob(QStringLiteral("ai"), user, project.folder, req, by, &job); !r.ok()) return r;

    // The skill as it is now goes into the job folder (what nucleo-ai reads), and the service keeps its
    // own record (no text: hashes only) to check every call against.
    const QString dir = m_engine->jobPath(job);
    QString e;
    bool ok = QDir().mkpath(dir + QStringLiteral("/skill"));
    for (const QString &f : QStringList{QStringLiteral("SKILL.md"), QStringLiteral("skill.json")} + skill.files) {
        QFile::remove(dir + QStringLiteral("/skill/") + f);
        ok = ok && QFile::copy(skill.dir + QLatin1Char('/') + f, dir + QStringLiteral("/skill/") + f);
    }
    QJsonObject params;
    ok = ok && readJsonObject(dir + QLatin1Char('/') + QLatin1String(jobfile::kParams), &params, &e);
    const QJsonObject record{{"schema", 1}, {"skill", skill.name}, {"version", skill.version},
                             {"skill_md_sha256", skill.skillMdSha256}, {"skill_json_sha256", skill.skillJsonSha256},
                             {"params_sha256", sha256(compact(params))}, {"user", user}, {"project", job.project},
                             {"job", job.name}, {"created", isoNow()}, {"by", by.user}, {"client", by.client}};
    ok = ok && QDir().mkpath(QFileInfo(recordFile(job)).path()) && writeJsonAtomic(recordFile(job), record, &e);
    if (!ok) {
        m_engine->deleteJob(QStringLiteral("ai"), user, job.project, job.name);
        return Result::fail(500, "internal", QStringLiteral("cannot prepare the AI job: %1").arg(e.isEmpty() ? QStringLiteral("copying the skill failed") : e));
    }
    if (Result r = m_engine->jobAction(QStringLiteral("ai"), user, job.project, job.name, QStringLiteral("submit"), by, &job); !r.ok()) return r;
    qInfo().noquote() << "AI request" << user + '/' + job.project + '/' + job.name << "skill" << skill.name + '@' + QString::number(skill.version)
                      << "by" << by.user << "(" + by.client + ")";
    *out = job;
    return {};
}

Result AiHub::result(const QString &user, const QString &project, const QString &jobName, QJsonObject *out)
{
    Job job;
    if (Result r = m_engine->getJob(QStringLiteral("ai"), user, project, jobName, &job); !r.ok()) return r;
    QJsonObject o{{"job", job.toJson()}};
    const QString dir = m_engine->jobPath(job);
    QJsonObject outputs;
    if (job.state == JobState::Succeeded && readJsonObject(dir + QLatin1Char('/') + QLatin1String(jobfile::kOutputs), &outputs, nullptr)) {
        o.insert("ai", outputs.value("results").toObject().value("ai"));
        for (const auto &f : outputs.value("files").toArray()) {
            if (f.toObject().value("kind").toString() != QLatin1String("result")) continue;
            const QString rel = f.toObject().value("path").toString();
            const QString path = plainFileInside(dir, rel);
            QFile file(path);
            if (path.isEmpty() || file.size() > kMaxResultBytes || !file.open(QIODevice::ReadOnly)) continue;
            const QByteArray data = file.readAll();
            if (rel.endsWith(QLatin1String(".json"))) o.insert("result", QJsonObject{{"format", "json"}, {"file", rel}, {"json", QJsonDocument::fromJson(data).object()}});
            else o.insert("result", QJsonObject{{"format", rel.endsWith(QLatin1String(".md")) ? "markdown" : "text"}, {"file", rel}, {"text", QString::fromUtf8(data)}});
        }
    }
    *out = o;
    return {};
}

QJsonObject AiHub::status() const
{
    QJsonObject o{{"enabled", enabled()}};
    if (!enabled()) { o.insert("reason", m_reason); return o; }
    int inFlight = 0;
    for (const auto &c : m_calls) inFlight += c.reply ? 1 : 0;
    o.insert("endpoint", m_config.aiEndpoint);
    o.insert("skills", int(app()->skills.size()));
    o.insert("skill_errors", QJsonArray::fromStringList(app()->skillErrors));
    o.insert("calls_in_flight", inFlight);
    o.insert("max_jobs", m_config.aiMaxJobs);
    o.insert("wait_s", m_config.aiWaitS);
    o.insert("token_installed", !token().isEmpty());
    return o;
}

void AiHub::liveStatus(std::function<void(const QJsonObject &)> done)
{
    QJsonObject mine = status();
    if (!enabled()) { done({{"nucleo", mine}}); return; }
    QNetworkRequest nr(QUrl(m_config.aiEndpoint + QStringLiteral("/status")));
    nr.setRawHeader("Authorization", "Bearer " + token().toUtf8());
    nr.setTransferTimeout(5000);
    QNetworkReply *reply = m_net.get(nr);
    connect(reply, &QNetworkReply::finished, this, [reply, mine, done] {
        reply->deleteLater();
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject body = QJsonDocument::fromJson(reply->isOpen() ? reply->readAll() : QByteArray()).object();
        QJsonObject other = http == 200 ? body : QJsonObject{{"error", http ? body.value("error") : QJsonValue(reply->errorString())}, {"http", http}};
        done({{"nucleo", mine}, {"mff_ai", other}});
    });
}

// ---------------------------------------------------------------- the relay

void AiHub::relay()
{
    QSet<QString> live;
    for (const Job &job : m_engine->runningJobs(QStringLiteral("ai"))) {
        const QString dir = m_engine->jobPath(job);
        const QString aiDir = dir + QStringLiteral("/ai");
        // ai/ must be a real folder of the job (a symlink could send the answers elsewhere).
        if (QFileInfo(aiDir).isSymLink() || QFileInfo(aiDir).canonicalFilePath() != QFileInfo(dir).canonicalFilePath() + QStringLiteral("/ai"))
            continue;
        static const QRegularExpression callRe(QStringLiteral("^call-([0-9]{1,4})\\.request\\.json$"));
        for (const QString &f : QDir(aiDir).entryList({QStringLiteral("call-*.request.json")}, QDir::Files)) {
            const auto m = callRe.match(f);
            if (!m.hasMatch()) continue;
            const int n = m.captured(1).toInt();
            const QString key = callKey(job, n);
            live.insert(key);
            Call &c = m_calls[key];
            if (c.done || c.reply || nowMs() < c.notBeforeMs) continue;
            QJsonObject answer;
            if (readJsonObject(QStringLiteral("%1/call-%2.answer.json").arg(aiDir).arg(n), &answer, nullptr)
                && answer.value("run_id").toString() == job.runId) {
                c.done = true; // answered before a service restart
                continue;
            }
            send(job, n, c);
        }
    }
    // Calls of jobs that ended (cancelled, failed) are dropped.
    for (auto it = m_calls.begin(); it != m_calls.end();) {
        if (live.contains(it.key())) { ++it; continue; }
        if (it->reply) { it->reply->disconnect(this); it->reply->abort(); it->reply->deleteLater(); }
        it = m_calls.erase(it);
    }
}

void AiHub::send(const Job &job, int n, Call &c)
{
    auto fail = [&](const QString &code, const QString &message) {
        finishCall(job, n, 0, {{"ok", false}, {"error", QJsonObject{{"code", code}, {"message", message}}}});
    };
    const QString dir = m_engine->jobPath(job);
    QJsonObject record;
    if (!readRecord(job, &record)) { fail(QStringLiteral("not_registered"), QStringLiteral("this job was not made through POST /ai/requests")); return; }
    Skill skill;
    QString e;
    if (!Skill::load(dir + QStringLiteral("/skill"), job.task, &skill, &e)) { fail(QStringLiteral("skill_changed"), e); return; }
    if (skill.skillMdSha256 != record.value("skill_md_sha256").toString() || skill.skillJsonSha256 != record.value("skill_json_sha256").toString()) {
        fail(QStringLiteral("skill_changed"), QStringLiteral("the job's copy of the skill differs from the one it was made with"));
        return;
    }
    QJsonObject params;
    if (!readJsonObject(dir + QLatin1Char('/') + QLatin1String(jobfile::kParams), &params, &e)
        || sha256(compact(params)) != record.value("params_sha256").toString()) {
        fail(QStringLiteral("inputs_changed"), QStringLiteral("params.json differs from the request's inputs"));
        return;
    }
    const qint64 deadline = fromIso(job.started).toMSecsSinceEpoch() + qint64(skill.timeoutS) * 1000;
    if (nowMs() > deadline) { fail(QStringLiteral("timeout"), QStringLiteral("the skill's time limit (%1 s) has passed").arg(skill.timeoutS)); return; }

    // The call file, written by nucleo-ai as the user: checked field by field.
    const QString file = plainFileInside(dir, QStringLiteral("ai/call-%1.request.json").arg(n));
    if (file.isEmpty() || QFileInfo(file).size() > kMaxRequestFileBytes) { fail(QStringLiteral("bad_request"), QStringLiteral("the call file is not a plain file under 2 MB")); return; }
    QJsonObject call;
    if (!readJsonObject(file, &call, &e)) { fail(QStringLiteral("bad_request"), e); return; }
    for (auto it = call.begin(); it != call.end(); ++it)
        if (it.key() != QLatin1String("run_id") && it.key() != QLatin1String("call") && it.key() != QLatin1String("messages") && it.key() != QLatin1String("max_tokens")) {
            fail(QStringLiteral("bad_request"), QStringLiteral("unknown field %1 in the call file").arg(it.key()));
            return;
        }
    if (call.value("run_id").toString() != job.runId || call.value("call").toInt() != n) {
        fail(QStringLiteral("bad_request"), QStringLiteral("the call file is from another run"));
        return;
    }
    // The system message is the skill's instructions, from the checked copy; the rest comes from the job.
    QJsonArray messages{QJsonObject{{"role", "system"}, {"content", skill.body}}};
    qint64 textBytes = skill.body.toUtf8().size();
    int images = 0;
    QString why;
    for (const auto &mv : call.value("messages").toArray()) {
        const QJsonObject m = mv.toObject();
        const QString role = m.value("role").toString();
        if ((role != QLatin1String("user") && role != QLatin1String("assistant")) || m.size() != 2) { why = QStringLiteral("messages are {role: user|assistant, content}"); break; }
        if (m.value("content").isString()) {
            textBytes += m.value("content").toString().toUtf8().size();
            messages.append(m);
            continue;
        }
        QJsonArray parts;
        for (const auto &pv : m.value("content").toArray()) {
            const QJsonObject p = pv.toObject();
            if (p.value("type") == QLatin1String("text") && p.size() == 2) {
                textBytes += p.value("text").toString().toUtf8().size();
                parts.append(p);
            } else if (p.value("type") == QLatin1String("image_file") && p.size() == 2 && role == QLatin1String("user")) {
                const QString rel = p.value("path").toString();
                const QString path = rel.startsWith(QLatin1String("ai/sent/")) ? plainFileInside(dir, rel) : QString();
                QFile img(path);
                if (path.isEmpty() || img.size() > kMaxImageBytes || !img.open(QIODevice::ReadOnly)) { why = QStringLiteral("image %1 is not a plain file under ai/sent/ of at most 10 MB").arg(rel); break; }
                const QByteArray data = img.readAll();
                const QString type = imageType(data.left(16));
                if (type.isEmpty()) { why = QStringLiteral("image %1 is not PNG, JPEG or WebP").arg(rel); break; }
                parts.append(QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{{"url", QStringLiteral("data:%1;base64,").arg(type) + QString::fromLatin1(data.toBase64())}}}});
                images++;
            } else {
                why = QStringLiteral("content parts are text, or image_file in user messages");
                break;
            }
        }
        if (!why.isEmpty()) break;
        messages.append(QJsonObject{{"role", role}, {"content", parts}});
    }
    if (why.isEmpty() && messages.size() < 2) why = QStringLiteral("no messages");
    if (why.isEmpty() && textBytes > kMaxTextBytes) why = QStringLiteral("%1 bytes of text, at most %2 (mff-ai's limit)").arg(textBytes).arg(kMaxTextBytes);
    if (why.isEmpty() && images > Skill::kMaxImagesPerCall) why = QStringLiteral("%1 images, at most %2 per call").arg(images).arg(Skill::kMaxImagesPerCall);
    if (!why.isEmpty()) { fail(QStringLiteral("bad_request"), why); return; }

    const int maxTokens = std::min(call.value("max_tokens").toInt(skill.maxTokens), skill.maxTokens);
    QJsonObject body{{"purpose", QStringLiteral("nucleo:%1@%2").arg(skill.name).arg(skill.version)},
                     {"user", job.user},
                     {"job", job.user + '/' + job.project + '/' + job.name},
                     {"request_id", QStringLiteral("%1:c%2").arg(job.runId).arg(n)},
                     {"model", QJsonObject{{"kind", skill.modelKind}, {"prefer", skill.modelPrefer.isEmpty() ? QJsonValue() : QJsonValue(skill.modelPrefer)}}},
                     {"messages", messages},
                     {"guard_text", skill.guardText(params)},
                     {"max_tokens", std::max(1, maxTokens)},
                     {"thinking", skill.thinking},
                     {"json", skill.outputFormat == QLatin1String("json")},
                     {"wait_s", m_config.aiWaitS}};
    if (!skill.temperature.isUndefined()) body.insert("temperature", skill.temperature);
    const QByteArray bytes = compact(body);
    if (bytes.size() > qint64(m_config.aiMaxCallMb) * 1024 * 1024) { fail(QStringLiteral("too_large"), QStringLiteral("the call is larger than [ai] max_call_mb")); return; }
    const QString tok = token();
    if (tok.isEmpty()) { fail(QStringLiteral("unavailable"), QStringLiteral("the MFF service token is not installed ([ai] token_file)")); return; }

    QNetworkRequest nr(QUrl(m_config.aiEndpoint + QStringLiteral("/complete")));
    nr.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    nr.setRawHeader("Authorization", "Bearer " + tok.toUtf8());
    nr.setTransferTimeout(int((qint64(m_config.aiWaitS) + 900 + 60) * 1000));
    c.tries++;
    c.reply = m_net.post(nr, bytes);
    const QString key = callKey(job, n);
    const qint64 started = nowMs();
    connect(c.reply.data(), &QNetworkReply::finished, this, [this, key, job, n, images, started, deadline] {
        auto it = m_calls.find(key);
        if (it == m_calls.end()) return;
        QNetworkReply *reply = it->reply;
        it->reply = nullptr;
        if (!reply) return;
        reply->deleteLater();
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->isOpen() ? reply->readAll() : QByteArray();
        const QJsonObject o = QJsonDocument::fromJson(data).object();
        const QString callName = key.section(QLatin1Char('#'), 0, 0) + QStringLiteral(" c") + QString::number(n);
        if (http == 0) {
            qWarning().noquote() << "AI call" << callName << "network error:" << reply->errorString() << "try" << it->tries;
            if (it->tries < kMaxNetworkTries && nowMs() + kNetworkRetryMs < deadline) { it->notBeforeMs = nowMs() + kNetworkRetryMs; return; }
            finishCall(job, n, 0, {{"ok", false}, {"error", QJsonObject{{"code", "unavailable"}, {"message", QStringLiteral("mff-ai cannot be reached: %1").arg(reply->errorString())}}}});
            return;
        }
        if (http == 503 || http == 429) {
            int after = o.value("error").toObject().value("details").toObject().value("retry_after_s").toInt();
            if (after <= 0) after = reply->rawHeader("Retry-After").toInt();
            after = std::clamp(after, 1, 120);
            qInfo().noquote() << "AI call" << callName << "busy (" + o.value("error").toObject().value("details").toObject().value("reason").toString() + "), retry in" << after << "s";
            if (nowMs() + after * 1000 < deadline) { it->notBeforeMs = nowMs() + after * 1000; it->tries = 0; return; }
        }
        QJsonObject answer;
        if (http == 200) {
            answer = {{"ok", true}};
            for (const char *k : {"text", "model", "finish_reason", "tokens", "guard", "scan", "timing"}) answer.insert(QLatin1String(k), o.value(QLatin1String(k)));
        } else {
            QJsonObject error = o.value("error").toObject();
            if (error.value("code").toString().isEmpty()) error = {{"code", QStringLiteral("http_%1").arg(http)}, {"message", QString::fromUtf8(data.left(300))}};
            answer = {{"ok", false}, {"error", error}};
        }
        answer.insert("images", images);
        answer.insert("ms", double(nowMs() - started));
        finishCall(job, n, http, answer);
    });
}

void AiHub::finishCall(const Job &job, int n, int http, const QJsonObject &answerIn)
{
    QJsonObject answer = answerIn;
    answer.insert("run_id", job.runId);
    answer.insert("call", n);
    answer.insert("http", http);
    const QString dir = m_engine->jobPath(job);
    QString e;
    const QString aiDir = QFileInfo(dir).canonicalFilePath() + QStringLiteral("/ai");
    if (QFileInfo(aiDir).isSymLink() || QFileInfo(aiDir).canonicalFilePath() != aiDir
        || !writeJsonAtomic(QStringLiteral("%1/call-%2.answer.json").arg(aiDir).arg(n), answer, &e))
        qWarning().noquote() << "AI call" << job.user + '/' + job.project + '/' + job.name << "c" + QString::number(n) << "answer not written:" << e;
    m_calls[callKey(job, n)].done = true;
    addUsage(job, n, http, answer);
    // The service log keeps the outcome, never the text (Q13).
    const QJsonObject tokens = answer.value("tokens").toObject();
    qInfo().noquote() << "AI call" << job.user + '/' + job.project + '/' + job.name << "c" + QString::number(n) << job.task
                      << "http" << http << (answer.value("ok").toBool() ? QStringLiteral("ok") : answer.value("error").toObject().value("code").toString())
                      << "model" << answer.value("model").toString() << "tokens" << tokens.value("in").toInt() << "/" << tokens.value("out").toInt()
                      << "images" << answer.value("images").toInt() << answer.value("ms").toDouble() / 1000.0 << "s";
}

void AiHub::addUsage(const Job &job, int n, int http, const QJsonObject &answer)
{
    QJsonObject rec;
    if (!readRecord(job, &rec)) return;
    QJsonObject u = rec.value("usage").toObject();
    if (u.value("run_id").toString() != job.runId) u = {{"run_id", job.runId}};
    u.insert("calls", u.value("calls").toInt() + 1);
    const QJsonObject tokens = answer.value("tokens").toObject();
    u.insert("tokens_in", u.value("tokens_in").toInt() + tokens.value("in").toInt());
    u.insert("tokens_out", u.value("tokens_out").toInt() + tokens.value("out").toInt());
    u.insert("images", u.value("images").toInt() + answer.value("images").toInt());
    if (answer.value("ok").toBool()) {
        QJsonArray models = u.value("models").toArray();
        if (!models.contains(answer.value("model"))) models.append(answer.value("model"));
        u.insert("models", models);
    }
    QJsonArray guard = u.value("guard").toArray();
    for (const auto &g : answer.value("guard").toArray()) {
        QJsonObject go = g.toObject();
        go.insert("call", n);
        guard.append(go);
    }
    const QJsonObject err = answer.value("error").toObject();
    if (err.value("code").toString() == QLatin1String("guard_refused"))
        guard.append(QJsonObject{{"call", n}, {"stage", err.value("details").toObject().value("stage")}, {"result", "unsafe"},
                                 {"categories", err.value("details").toObject().value("categories")}});
    u.insert("guard", guard);
    if (!answer.value("ok").toBool()) {
        QJsonArray errors = u.value("errors").toArray();
        errors.append(QJsonObject{{"call", n}, {"http", http}, {"code", err.value("code")}});
        u.insert("errors", errors);
    }
    rec.insert("usage", u);
    writeJsonAtomic(recordFile(job), rec, nullptr);
}

}
