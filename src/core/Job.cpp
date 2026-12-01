#include "nucleo/core/Job.h"

#include <QJsonArray>

namespace nucleo {

namespace {
QJsonValue strOrNull(const QString &s) { return s.isEmpty() ? QJsonValue() : QJsonValue(s); }
}

QJsonObject Execution::toJson() const
{
    return {
        {"mode", mode}, {"cpus", cpus}, {"mem_mb", memMb}, {"gpus", gpus},
        {"gpu_type", strOrNull(gpuType)}, {"partition", strOrNull(partition)},
        {"time_limit", strOrNull(timeLimit)}, {"account", strOrNull(account)}, {"qos", strOrNull(qos)}, {"nodelist", strOrNull(nodelist)}, {"script_template", strOrNull(scriptTemplate)},
        {"slurm_job_id", strOrNull(slurmJobId)}, {"slurm_state", strOrNull(slurmState)},
    };
}

Execution Execution::fromJson(const QJsonObject &o)
{
    Execution e;
    e.mode = o.value("mode").toString();
    e.cpus = o.value("cpus").toInt(1);
    e.memMb = o.value("mem_mb").toInt(0);
    e.gpus = o.value("gpus").toInt(0);
    e.gpuType = o.value("gpu_type").toString();
    e.partition = o.value("partition").toString();
    e.timeLimit = o.value("time_limit").toString();
    e.account = o.value("account").toString();
    e.qos = o.value("qos").toString();
    e.nodelist = o.value("nodelist").toString();
    e.scriptTemplate = o.value("script_template").toString();
    e.slurmJobId = o.value("slurm_job_id").toString();
    e.slurmState = o.value("slurm_state").toString();
    return e;
}

QJsonObject LocalProcess::toJson() const
{
    return {{"host", host}, {"pid", pid}, {"pid_start_time", pidStartTime}};
}

LocalProcess LocalProcess::fromJson(const QJsonObject &o)
{
    LocalProcess p;
    p.host = o.value("host").toString();
    p.pid = o.value("pid").toInteger();
    p.pidStartTime = o.value("pid_start_time").toInteger();
    return p;
}

QJsonObject SubmittedBy::toJson() const
{
    QJsonObject o{{"user", user}, {"client", client}, {"host", host}};
    if (!onBehalfOf.isEmpty()) o.insert("on_behalf_of", onBehalfOf);
    if (!key.isEmpty()) o.insert("key", key);
    return o;
}

SubmittedBy SubmittedBy::fromJson(const QJsonObject &o)
{
    return {o.value("user").toString(), o.value("client").toString(), o.value("host").toString(),
            o.value("on_behalf_of").toString(), o.value("key").toString()};
}

QJsonObject Job::toJson() const
{
    QJsonObject o{
        {"schema", kSchema}, {"app", app}, {"user", user}, {"project", project}, {"job", name},
        {"task", task}, {"title", title}, {"state", toString(state)}, {"attempt", attempt},
        {"run_id", strOrNull(runId)}, {"parents", QJsonArray::fromStringList(parents)},
        {"stale", stale}, {"notes", notes}, {"execution", execution.toJson()},
        {"local", local.isSet() ? QJsonValue(local.toJson()) : QJsonValue()},
        {"submitted_by", submittedBy.toJson()}, {"created", created}, {"updated", updated},
        {"queued_at", strOrNull(queuedAt)}, {"started", strOrNull(started)}, {"ended", strOrNull(ended)},
        {"exit_code", exitCode ? QJsonValue(*exitCode) : QJsonValue()},
        {"error", strOrNull(error)}, {"nucleo_version", nucleoVersion},
        {"tools_version", strOrNull(toolsVersion)},
        {"origin", origin.isEmpty() ? QJsonValue() : QJsonValue(origin)}, {"rerunnable", rerunnable},
    };
    return o;
}

bool Job::fromJson(const QJsonObject &o, Job *out, QString *error)
{
    if (o.value("schema").toInt() != kSchema) {
        if (error) *error = QStringLiteral("job.json schema %1 is not %2").arg(o.value("schema").toInt()).arg(kSchema);
        return false;
    }
    const auto state = jobStateFromString(o.value("state").toString());
    if (!state) {
        if (error) *error = QStringLiteral("unknown job state '%1'").arg(o.value("state").toString());
        return false;
    }
    Job j;
    j.app = o.value("app").toString();
    j.user = o.value("user").toString();
    j.project = o.value("project").toString();
    j.name = o.value("job").toString();
    j.task = o.value("task").toString();
    j.title = o.value("title").toString();
    j.state = *state;
    j.attempt = o.value("attempt").toInt(1);
    j.runId = o.value("run_id").toString();
    for (const auto &p : o.value("parents").toArray())
        j.parents << p.toString();
    j.stale = o.value("stale").toBool();
    j.notes = o.value("notes").toString();
    j.execution = Execution::fromJson(o.value("execution").toObject());
    j.local = LocalProcess::fromJson(o.value("local").toObject());
    j.submittedBy = SubmittedBy::fromJson(o.value("submitted_by").toObject());
    j.created = o.value("created").toString();
    j.updated = o.value("updated").toString();
    j.queuedAt = o.value("queued_at").toString();
    j.started = o.value("started").toString();
    j.ended = o.value("ended").toString();
    if (o.value("exit_code").isDouble())
        j.exitCode = o.value("exit_code").toInt();
    j.error = o.value("error").toString();
    j.nucleoVersion = o.value("nucleo_version").toString();
    j.toolsVersion = o.value("tools_version").toString();
    j.origin = o.value("origin").toObject();
    j.rerunnable = o.value("rerunnable").toBool(true);
    if (j.name.isEmpty() || j.task.isEmpty() || j.project.isEmpty() || j.app.isEmpty() || j.user.isEmpty()) {
        if (error) *error = QStringLiteral("job.json lacks app, user, project, job or task");
        return false;
    }
    *out = j;
    return true;
}

} // namespace nucleo
