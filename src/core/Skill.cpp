#include "nucleo/core/Skill.h"
#include "nucleo/core/JsonFile.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace nucleo {

const QStringList &SkillInput::types()
{
    static const QStringList t{"text", "choice", "int", "number", "bool", "project", "jobs", "image", "images"};
    return t;
}

QString fileSha256(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return QString::fromLatin1(h.result().toHex());
}

namespace {
bool unknownKeys(const QJsonObject &o, const QSet<QString> &allowed, const QString &where, QString *error)
{
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!allowed.contains(it.key())) {
            if (error) *error = QStringLiteral("%1: unknown field \"%2\"").arg(where, it.key());
            return true;
        }
    return false;
}

QStringList strings(const QJsonValue &v)
{
    QStringList out;
    for (const auto &x : v.toArray()) out << x.toString();
    return out;
}

const QRegularExpression &fileNameRe()
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]*$"));
    return re;
}
} // namespace

bool Skill::load(const QString &dirArg, const QString &expectedName, Skill *out, QString *error)
{
    Skill s;
    s.dir = QDir(dirArg).absolutePath();
    const QString where = s.dir;
    auto fail = [&](const QString &m) { if (error) *error = where + QStringLiteral(": ") + m; return false; };

    // SKILL.md: exactly mff-ai's format.
    QFile md(s.dir + QStringLiteral("/SKILL.md"));
    if (!md.open(QIODevice::ReadOnly)) return fail(QStringLiteral("SKILL.md cannot be read"));
    const QString text = QString::fromUtf8(md.readAll()).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (!text.startsWith(QStringLiteral("---\n"))) return fail(QStringLiteral("SKILL.md must start with front matter (---)"));
    const qsizetype end = text.indexOf(QStringLiteral("\n---\n"), 3);
    if (end < 0) return fail(QStringLiteral("SKILL.md front matter is not closed (---)"));
    for (const QString &line : text.mid(4, end - 4).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const qsizetype colon = line.indexOf(QLatin1Char(':'));
        const QString key = line.left(colon).trimmed(), value = line.mid(colon + 1).trimmed();
        if (colon < 0) return fail(QStringLiteral("front matter line without ':'"));
        if (key == QLatin1String("name")) s.name = value;
        else if (key == QLatin1String("description")) s.description = value;
        else return fail(QStringLiteral("front matter has only name and description, not \"%1\"").arg(key));
    }
    s.body = text.mid(end + 5).trimmed();
    static const QRegularExpression nameRe(QStringLiteral("^[a-z0-9][a-z0-9-]*$"));
    if (s.name.isEmpty() || s.name.size() > 64 || !nameRe.match(s.name).hasMatch())
        return fail(QStringLiteral("name must be 1-64 lowercase letters, digits and '-'"));
    if (!expectedName.isEmpty() && s.name != expectedName)
        return fail(QStringLiteral("name \"%1\" is not the folder's name \"%2\"").arg(s.name, expectedName));
    if (s.description.isEmpty() || s.description.size() > 1024) return fail(QStringLiteral("description must be 1-1024 characters"));
    if (s.body.isEmpty()) return fail(QStringLiteral("SKILL.md has no instructions after the front matter"));

    // Reference files: letters, digits, . - _; no folders.
    const QFileInfoList entries = QDir(s.dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
    for (const QFileInfo &fi : entries) {
        if (fi.isSymLink() || !fi.isFile()) return fail(QStringLiteral("%1 is not a plain file").arg(fi.fileName()));
        if (!fileNameRe().match(fi.fileName()).hasMatch()) return fail(QStringLiteral("file name %1 is not allowed").arg(fi.fileName()));
        if (fi.fileName() != QLatin1String("SKILL.md") && fi.fileName() != QLatin1String("skill.json")) s.files << fi.fileName();
    }

    QJsonObject o;
    QString e;
    if (!readJsonObject(s.dir + QStringLiteral("/skill.json"), &o, &e)) return fail(e);
    s.raw = o;
    if (unknownKeys(o, {"version", "app", "title", "inputs", "context", "output", "model", "who", "limits"}, QStringLiteral("skill.json"), &e))
        return fail(e);
    s.version = o.value("version").toInt();
    if (s.version < 1) return fail(QStringLiteral("version must be a whole number from 1"));
    s.app = o.value("app").toString();
    s.title = o.value("title").toString();
    if (s.title.isEmpty()) return fail(QStringLiteral("title is required"));

    bool hasProject = false;
    int textChars = 0;
    for (const auto &v : o.value("inputs").toArray()) {
        const QJsonObject io = v.toObject();
        if (unknownKeys(io, {"name", "type", "label", "required", "choices", "min", "max", "default", "max_chars"}, QStringLiteral("inputs"), &e))
            return fail(e);
        SkillInput in;
        in.name = io.value("name").toString();
        in.type = io.value("type").toString();
        in.label = io.value("label").toString(in.name);
        in.required = io.value("required").toBool();
        in.choices = strings(io.value("choices"));
        in.min = io.value("min");
        in.max = io.value("max");
        in.defaultValue = io.value("default");
        in.maxChars = io.value("max_chars").toInt(4000);
        static const QRegularExpression inRe(QStringLiteral("^[a-z][a-z0-9_]*$"));
        if (!inRe.match(in.name).hasMatch() || s.input(in.name)) return fail(QStringLiteral("input name \"%1\" is invalid or repeated").arg(in.name));
        if (!SkillInput::types().contains(in.type))
            return fail(QStringLiteral("input %1: type must be one of %2").arg(in.name, SkillInput::types().join(QStringLiteral(", "))));
        if ((in.type == QLatin1String("choice")) != !in.choices.isEmpty())
            return fail(QStringLiteral("input %1: choices go with type choice, and only with it").arg(in.name));
        if (in.type == QLatin1String("text")) {
            if (in.maxChars < 1) return fail(QStringLiteral("input %1: max_chars must be positive").arg(in.name));
            textChars += in.maxChars;
        }
        if (in.type == QLatin1String("project")) {
            if (hasProject) return fail(QStringLiteral("only one project input"));
            hasProject = true;
        }
        s.inputs << in;
    }
    if (textChars > kMaxGuardChars)
        return fail(QStringLiteral("text inputs may hold %1 characters in all (mff-ai's guard limit), max_chars add up to %2")
                        .arg(kMaxGuardChars).arg(textChars));
    const bool hasImages = std::any_of(s.inputs.begin(), s.inputs.end(), [](const SkillInput &i) {
        return i.type == QLatin1String("image") || i.type == QLatin1String("images"); });
    const bool hasJobs = std::any_of(s.inputs.begin(), s.inputs.end(), [](const SkillInput &i) { return i.type == QLatin1String("jobs"); });
    if (hasJobs && !hasProject) return fail(QStringLiteral("a jobs input needs a project input"));

    // The context recipe: every source and field is checked here, so a job never meets an unknown one.
    static const QHash<QString, QSet<QString>> sourceKeys{
        {"project", {"source"}},
        {"jobs", {"source", "fields", "default"}},
        {"job_files", {"source", "pattern", "max_bytes"}},
        {"job_logs", {"source", "files", "lines"}},
        {"skill_files", {"source", "names"}}};
    static const QSet<QString> jobFields{"task", "title", "state", "params", "created", "updated", "error", "exit_code",
                                         "tools_version", "timing", "outputs", "environment"};
    static const QSet<QString> logFiles{"task.log", "stderr.log", "stdout.log", "debug.log"};
    for (const auto &v : o.value("context").toArray()) {
        const QJsonObject c = v.toObject();
        const QString src = c.value("source").toString();
        if (!sourceKeys.contains(src))
            return fail(QStringLiteral("context source \"%1\" is not one of %2").arg(src, QStringList(sourceKeys.keys()).join(QStringLiteral(", "))));
        if (unknownKeys(c, sourceKeys.value(src), QStringLiteral("context source ") + src, &e)) return fail(e);
        if (src != QLatin1String("skill_files") && !hasProject)
            return fail(QStringLiteral("context source %1 needs a project input").arg(src));
        if (src == QLatin1String("jobs")) {
            for (const QString &f : strings(c.value("fields")))
                if (!jobFields.contains(f)) return fail(QStringLiteral("jobs: unknown field %1").arg(f));
            const QString d = c.value("default").toString(QStringLiteral("all"));
            if (d != QLatin1String("all") && d != QLatin1String("succeeded") && d != QLatin1String("failed"))
                return fail(QStringLiteral("jobs: default must be all, succeeded or failed"));
        }
        if (src == QLatin1String("job_files")) {
            const QString p = c.value("pattern").toString();
            if (p.isEmpty() || p.contains(QStringLiteral("..")) || p.startsWith(QLatin1Char('/')))
                return fail(QStringLiteral("job_files: pattern must be a relative pattern without .."));
            if (c.value("max_bytes").toInt(20000) < 1) return fail(QStringLiteral("job_files: max_bytes must be positive"));
        }
        if (src == QLatin1String("job_logs")) {
            for (const QString &f : strings(c.value("files")))
                if (!logFiles.contains(f)) return fail(QStringLiteral("job_logs: %1 is not a job log").arg(f));
            if (c.value("lines").toInt(50) < 1) return fail(QStringLiteral("job_logs: lines must be positive"));
        }
        if (src == QLatin1String("skill_files"))
            for (const QString &n : strings(c.value("names")))
                if (!s.files.contains(n)) return fail(QStringLiteral("skill_files: %1 is not a file of the skill").arg(n));
    }
    s.context = o.value("context").toArray();

    const QJsonObject out_ = o.value("output").toObject();
    if (unknownKeys(out_, {"format", "schema", "max_tokens", "must_cite_context", "check_numbers"}, QStringLiteral("output"), &e)) return fail(e);
    s.outputFormat = out_.value("format").toString();
    if (s.outputFormat != QLatin1String("markdown") && s.outputFormat != QLatin1String("text") && s.outputFormat != QLatin1String("json"))
        return fail(QStringLiteral("output.format must be markdown, text or json"));
    s.outputSchema = out_.value("schema").toObject();
    if (!out_.value("schema").isNull() && !out_.value("schema").isUndefined() && !out_.value("schema").isObject())
        return fail(QStringLiteral("output.schema must be a JSON Schema object or null"));
    if (!s.outputSchema.isEmpty() && s.outputFormat != QLatin1String("json")) return fail(QStringLiteral("output.schema goes with format json"));
    s.maxTokens = out_.value("max_tokens").toInt(1500);
    if (s.maxTokens < 1 || s.maxTokens > kMaxAnswerTokens) return fail(QStringLiteral("output.max_tokens must be 1-%1").arg(kMaxAnswerTokens));
    s.mustCite = out_.value("must_cite_context").toBool();
    s.checkNumbers = out_.value("check_numbers").toBool();

    const QJsonObject model = o.value("model").toObject();
    if (unknownKeys(model, {"kind", "prefer", "temperature", "thinking"}, QStringLiteral("model"), &e)) return fail(e);
    s.modelKind = model.value("kind").toString();
    if (s.modelKind != QLatin1String("text") && s.modelKind != QLatin1String("vision"))
        return fail(QStringLiteral("model.kind must be text or vision (audio comes later)"));
    if (hasImages != (s.modelKind == QLatin1String("vision")))
        return fail(QStringLiteral("image inputs go with model.kind vision, and vision needs an image input"));
    s.modelPrefer = model.value("prefer").toString();
    s.temperature = model.value("temperature");
    if (!s.temperature.isUndefined() && (!s.temperature.isDouble() || s.temperature.toDouble() < 0 || s.temperature.toDouble() > 2))
        return fail(QStringLiteral("model.temperature must be 0-2"));
    s.thinking = model.value("thinking").toBool();

    const QJsonObject who = o.value("who").toObject();
    if (unknownKeys(who, {"roles", "own_data_only"}, QStringLiteral("who"), &e)) return fail(e);
    s.roles = strings(who.value("roles"));
    if (s.roles.isEmpty()) return fail(QStringLiteral("who.roles is required (user, admin)"));
    for (const QString &r : s.roles)
        if (r != QLatin1String("user") && r != QLatin1String("admin")) return fail(QStringLiteral("who.roles: %1 is not user or admin").arg(r));
    s.ownDataOnly = who.value("own_data_only").toBool(true);

    const QJsonObject limits = o.value("limits").toObject();
    if (unknownKeys(limits, {"timeout_s", "context_tokens", "max_images"}, QStringLiteral("limits"), &e)) return fail(e);
    s.timeoutS = limits.value("timeout_s").toInt(600);
    s.contextTokens = limits.value("context_tokens").toInt(60000);
    s.maxImages = limits.value("max_images").toInt(10);
    if (s.timeoutS < 10 || s.timeoutS > 4 * 3600) return fail(QStringLiteral("limits.timeout_s must be 10-14400"));
    if (s.contextTokens < 1000 || s.contextTokens > 200000) return fail(QStringLiteral("limits.context_tokens must be 1000-200000"));
    if (s.maxImages < 1 || s.maxImages > 200) return fail(QStringLiteral("limits.max_images must be 1-200"));

    s.skillMdSha256 = fileSha256(s.dir + QStringLiteral("/SKILL.md"));
    s.skillJsonSha256 = fileSha256(s.dir + QStringLiteral("/skill.json"));
    *out = s;
    return true;
}

const SkillInput *Skill::input(const QString &n) const
{
    for (const auto &i : inputs)
        if (i.name == n) return &i;
    return nullptr;
}

TaskSpec Skill::toTaskSpec() const
{
    static const QHash<QString, QString> paramType{
        {"text", "text"}, {"choice", "combobox"}, {"int", "integer"}, {"number", "real"}, {"bool", "checkbox"},
        {"project", "text"}, {"jobs", "stringlist"}, {"image", "file"}, {"images", "stringlist"}};
    QJsonArray params;
    for (const auto &in : inputs) {
        QJsonObject p{{"id", in.name}, {"type", paramType.value(in.type)}, {"label", in.label}, {"required", in.required}};
        if (!in.min.isUndefined()) p.insert("min", in.min);
        if (!in.max.isUndefined()) p.insert("max", in.max);
        if (!in.defaultValue.isUndefined()) p.insert("default", in.defaultValue);
        if (!in.choices.isEmpty()) {
            QJsonArray opts;
            for (const QString &c : in.choices) opts.append(QJsonObject{{"label", c}, {"value", c}});
            p.insert("options", opts);
        }
        p.insert("ai_type", in.type);
        params.append(p);
    }
    const QJsonObject o{{"schema", TaskSpec::kSchema}, {"task", name}, {"title", title}, {"description", description},
                        {"execution", QJsonObject{{"modes", QJsonArray{"local"}}, {"default", "local"},
                                                  {"local", QJsonObject{{"cpus", 1}, {"gpus", 0}}}}},
                        {"params", params},
                        {"ai", QJsonObject{{"version", version}, {"model_kind", modelKind}, {"output_format", outputFormat}}}};
    TaskSpec t;
    TaskSpec::fromJson(o, &t, nullptr); // built from checked values: cannot fail
    return t;
}

QString Skill::guardText(const QJsonObject &params) const
{
    QStringList parts;
    for (const auto &in : inputs) {
        if (in.type != QLatin1String("text")) continue;
        const QString v = params.value(in.name).toString();
        if (!v.trimmed().isEmpty()) parts << in.name + QStringLiteral(": ") + v;
    }
    return parts.join(QStringLiteral("\n\n"));
}

QJsonObject Skill::summary() const
{
    QJsonArray ins;
    for (const auto &in : inputs) {
        QJsonObject i{{"name", in.name}, {"type", in.type}, {"label", in.label}, {"required", in.required}};
        if (!in.choices.isEmpty()) i.insert("choices", QJsonArray::fromStringList(in.choices));
        if (!in.min.isUndefined()) i.insert("min", in.min);
        if (!in.max.isUndefined()) i.insert("max", in.max);
        if (!in.defaultValue.isUndefined()) i.insert("default", in.defaultValue);
        if (in.type == QLatin1String("text")) i.insert("max_chars", in.maxChars);
        ins.append(i);
    }
    return {{"name", name}, {"title", title}, {"description", description}, {"version", version}, {"app", app},
            {"inputs", ins}, {"model", QJsonObject{{"kind", modelKind}}}, {"output", QJsonObject{{"format", outputFormat}}},
            {"roles", QJsonArray::fromStringList(roles)}, {"own_data_only", ownDataOnly}, {"max_images", maxImages}};
}

}
