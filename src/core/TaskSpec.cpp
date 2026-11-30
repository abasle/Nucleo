#include "nucleo/core/TaskSpec.h"

#include <QRegularExpression>

namespace nucleo {

const QStringList &TaskSpec::paramTypes()
{
    static const QStringList types{
        "checkbox", "integer", "real", "text", "combobox", "checklist", "stringlist",
        "file", "folder", "folder_list", "job_picker"};
    return types;
}

namespace {
QStringList toStringList(const QJsonValue &v)
{
    QStringList out;
    for (const auto &x : v.toArray())
        out << x.toString();
    return out;
}
}

bool TaskSpec::fromJson(const QJsonObject &o, TaskSpec *out, QString *error)
{
    if (o.value("schema").toInt() != kSchema) {
        if (error) *error = QStringLiteral("task JSON schema %1 is not %2").arg(o.value("schema").toInt()).arg(kSchema);
        return false;
    }
    TaskSpec t;
    t.raw = o;
    t.task = o.value("task").toString();
    t.title = o.value("title").toString();
    t.description = o.value("description").toString();
    t.interactive = o.value("interactive").toBool();
    const QJsonObject ex = o.value("execution").toObject();
    t.modes = toStringList(ex.value("modes"));
    t.defaultMode = ex.value("default").toString();
    t.slurmDefaults = ex.value("slurm").toObject();
    t.localDefaults = ex.value("local").toObject();
    t.followUp = o.value("follow_up").toArray();
    t.tableInputs = o.value("table_inputs").toArray();
    if (t.task.isEmpty()) {
        if (error) *error = QStringLiteral("task JSON has no \"task\"");
        return false;
    }
    for (const QString &m : t.modes) {
        if (m != QLatin1String("local") && m != QLatin1String("slurm")) {
            if (error) *error = QStringLiteral("task %1: unknown execution mode '%2'").arg(t.task, m);
            return false;
        }
    }
    if (t.modes.isEmpty() || !t.modes.contains(t.defaultMode)) {
        if (error) *error = QStringLiteral("task %1: execution.default must be one of execution.modes").arg(t.task);
        return false;
    }
    for (const auto &pv : o.value("params").toArray()) {
        const QJsonObject p = pv.toObject();
        ParamSpec s;
        s.raw = p;
        s.id = p.value("id").toString();
        s.type = p.value("type").toString();
        s.label = p.value("label").toString();
        s.defaultValue = p.value("default");
        s.required = p.value("required").toBool();
        s.min = p.value("min");
        s.max = p.value("max");
        s.options = p.value("options").toArray();
        s.optionsFrom = p.value("options_from").toObject();
        s.jobTypes = toStringList(p.value("job_types"));
        s.statusFilter = toStringList(p.value("status_filter"));
        s.visibleIf = p.value("visible_if").toObject();
        if (s.id.isEmpty() || !paramTypes().contains(s.type)) {
            if (error) *error = QStringLiteral("task %1: parameter '%2' has unknown type '%3'").arg(t.task, s.id, s.type);
            return false;
        }
        t.params << s;
    }
    *out = t;
    return true;
}

const ParamSpec *TaskSpec::param(const QString &id) const
{
    for (const auto &p : params)
        if (p.id == id)
            return &p;
    return nullptr;
}

QList<ParamError> TaskSpec::validate(const QJsonObject &input, QJsonObject *withDefaults, bool requireAll) const
{
    QList<ParamError> errors;
    QJsonObject values = input;
    for (auto it = input.begin(); it != input.end(); ++it)
        if (!param(it.key()))
            errors << ParamError{it.key(), QStringLiteral("unknown parameter")};
    for (const auto &p : params)
        if (!values.contains(p.id) && !p.defaultValue.isUndefined() && !p.defaultValue.isNull())
            values.insert(p.id, p.defaultValue);

    for (const auto &p : params) {
        if (!p.visibleIf.isEmpty()) {
            const QJsonValue other = values.value(p.visibleIf.value("param").toString());
            if (other != p.visibleIf.value("equals"))
                continue;
        }
        const QJsonValue v = values.value(p.id);
        const bool empty = v.isUndefined() || v.isNull()
            || (v.isString() && v.toString().isEmpty()) || (v.isArray() && v.toArray().isEmpty());
        if (empty) {
            if (p.required && requireAll)
                errors << ParamError{p.id, QStringLiteral("required")};
            continue;
        }
        const QString &t = p.type;
        if (t == QLatin1String("checkbox")) {
            if (!v.isBool()) errors << ParamError{p.id, QStringLiteral("must be true or false")};
        } else if (t == QLatin1String("integer") || t == QLatin1String("real")) {
            if (!v.isDouble()) { errors << ParamError{p.id, QStringLiteral("must be a number")}; continue; }
            const double d = v.toDouble();
            if (t == QLatin1String("integer") && d != double(qint64(d)))
                errors << ParamError{p.id, QStringLiteral("must be a whole number")};
            if (p.min.isDouble() && d < p.min.toDouble())
                errors << ParamError{p.id, QStringLiteral("must be at least %1").arg(p.min.toDouble())};
            if (p.max.isDouble() && d > p.max.toDouble())
                errors << ParamError{p.id, QStringLiteral("must be at most %1").arg(p.max.toDouble())};
        } else if (t == QLatin1String("checklist") || t == QLatin1String("stringlist") || t == QLatin1String("folder_list")) {
            if (!v.isArray()) errors << ParamError{p.id, QStringLiteral("must be a list")};
        } else {
            if (!v.isString()) { errors << ParamError{p.id, QStringLiteral("must be text")}; continue; }
            if (t == QLatin1String("combobox") && !p.options.isEmpty()) {
                bool found = false;
                for (const auto &opt : p.options)
                    found = found || opt.toObject().value("value") == v;
                if (!found) errors << ParamError{p.id, QStringLiteral("'%1' is not one of the options").arg(v.toString())};
            }
            if (t == QLatin1String("job_picker")
                && !QRegularExpression(QStringLiteral("^J[1-9][0-9]*$")).match(v.toString()).hasMatch())
                errors << ParamError{p.id, QStringLiteral("must be a job name J<n>")};
        }
    }
    if (withDefaults) *withDefaults = values;
    return errors;
}

QStringList TaskSpec::jobPickerValues(const QJsonObject &values) const
{
    QStringList out;
    for (const auto &p : params)
        if (p.type == QLatin1String("job_picker")) {
            const QString v = values.value(p.id).toString();
            if (!v.isEmpty() && !out.contains(v))
                out << v;
        }
    return out;
}

const QStringList &slurmTemplateTokens()
{
    static const QStringList t{QStringLiteral("JOB_NAME"), QStringLiteral("PARTITION_LINE"), QStringLiteral("ACCOUNT_LINE"),
                               QStringLiteral("QOS_LINE"), QStringLiteral("NODELIST_LINE"), QStringLiteral("CPUS"), QStringLiteral("MEM_MB"),
                               QStringLiteral("GRES_LINE"), QStringLiteral("WALLTIME"), QStringLiteral("WALLTIME_LINE"), QStringLiteral("CHDIR_LINE"),
                               QStringLiteral("OUTPUT_LINE"), QStringLiteral("ERROR_LINE"), QStringLiteral("MODULES"), QStringLiteral("ENV_VARS"),
                               QStringLiteral("COMMAND")};
    return t;
}

bool checkSlurmTemplate(const QString &t, QString *error)
{
    auto fail = [&](const QString &m) { if (error) *error = QStringLiteral("script_template: ") + m; return false; };
    if (t.size() > 64 * 1024) return fail(QStringLiteral("larger than 64 KiB"));
    if (!t.startsWith(QLatin1String("#!"))) return fail(QStringLiteral("must start with #! (e.g. #!/bin/bash)"));
    // Nucleo's run line and its output files: without them the job is not followed.
    for (const char *needed : {"COMMAND", "OUTPUT_LINE", "ERROR_LINE"})
        if (!t.contains(QStringLiteral("{{%1}}").arg(QLatin1String(needed)))) return fail(QStringLiteral("{{%1}} is required").arg(QLatin1String(needed)));
    static const QRegularExpression token(QStringLiteral("\\{\\{([A-Za-z0-9_]+)\\}\\}"));
    for (auto it = token.globalMatch(t); it.hasNext();) {
        const QString name = it.next().captured(1);
        if (!slurmTemplateTokens().contains(name)) return fail(QStringLiteral("unknown token {{%1}} (fill app-specific parts such as {{TASK_EXTRA}} before sending)").arg(name));
    }
    return true;
}

bool TaskSpec::resolveExecution(const QJsonObject &req, Execution *out, QString *error) const
{
    const QString mode = req.value("mode").toString(defaultMode);
    if (!modes.contains(mode)) {
        if (error) *error = QStringLiteral("task %1 cannot run in mode '%2'").arg(task, mode);
        return false;
    }
    const QJsonObject d = mode == QLatin1String("slurm") ? slurmDefaults : localDefaults;
    auto pick = [&](const char *key) { return req.contains(key) ? req.value(key) : d.value(key); };
    Execution e;
    e.mode = mode;
    e.cpus = pick("cpus").toInt(1);
    e.memMb = pick("mem_mb").toInt(0);
    e.gpus = pick("gpus").toInt(0);
    e.gpuType = pick("gpu_type").toString();
    if (mode == QLatin1String("slurm")) {
        e.partition = pick("partition").toString();
        e.timeLimit = pick("time_limit").toString();
        e.account = pick("account").toString();
        e.qos = pick("qos").toString();
        e.nodelist = pick("nodelist").toString();
        e.scriptTemplate = req.value("script_template").toString(); // the user's own; never a task default
        if (!e.scriptTemplate.isEmpty() && !checkSlurmTemplate(e.scriptTemplate, error)) return false;
        static const QRegularExpression nodes(QStringLiteral("^[A-Za-z0-9,\\[\\]_.-]*$"));
        if (!nodes.match(e.nodelist).hasMatch()) {
            if (error) *error = QStringLiteral("nodelist: node names only (letters, digits, , [ ] - _ .)");
            return false;
        }
    }
    if (e.cpus < 1 || e.memMb < 0 || e.gpus < 0) {
        if (error) *error = QStringLiteral("invalid resources");
        return false;
    }
    *out = e;
    return true;
}

}
