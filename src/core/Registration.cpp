#include "nucleo/core/Registration.h"
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Version.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>

namespace nucleo {

int compareVersions(const QString &a, const QString &b)
{
    const QStringList pa = a.split(QLatin1Char('.')), pb = b.split(QLatin1Char('.'));
    for (int i = 0; i < std::max(pa.size(), pb.size()); ++i) {
        const int x = i < pa.size() ? pa[i].toInt() : 0, y = i < pb.size() ? pb[i].toInt() : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

bool Registration::load(const QString &path, Registration *out, QString *error)
{
    QJsonObject o;
    if (!readJsonObject(path, &o, error))
        return false;
    if (o.value("schema").toInt() != kSchema) {
        if (error) *error = QStringLiteral("%1: schema %2 is not %3").arg(path).arg(o.value("schema").toInt()).arg(kSchema);
        return false;
    }
    const QDir base = QFileInfo(path).absoluteDir();
    auto absolute = [&](const QString &p) { return p.isEmpty() ? p : QDir::cleanPath(base.absoluteFilePath(p)); };
    Registration r;
    r.raw = o;
    r.sourceFile = path;
    r.app = o.value("app").toString();
    r.name = o.value("name").toString();
    r.version = o.value("version").toString();
    r.nucleoMinVersion = o.value("nucleo_min_version").toString();
    r.toolsProgram = absolute(o.value("tools_program").toString());
    r.tasksDir = absolute(o.value("tasks_dir").toString());
    r.projectModel = o.value("project_model").toString();
    r.mainTask = o.value("main_task").toString();
    for (const auto &q : o.value("quick_requests").toArray()) r.quickRequests << q.toString();
    const QJsonObject env = o.value("environment").toObject();
    for (const auto &m : env.value("modules").toArray()) r.modules << m.toString();
    r.envVars = env.value("vars").toObject();
    r.configFile = absolute(o.value("config").toString());
    r.theme = o.value("theme").toObject();

    for (const auto &d : o.value("skills_dirs").toArray()) r.skillsDirs << absolute(d.toString());
    if ((r.app == QLatin1String("ai")) != o.contains("skills_dirs")) {
        if (error) *error = QStringLiteral("%1: skills_dirs goes with app \"ai\" (the AI link, docs/ai-link.md), and only with it").arg(path);
        return false;
    }
    if (r.app == QLatin1String("ai")) {
        if (r.toolsProgram.isEmpty() || !r.tasksDir.isEmpty() || r.projectModel != QLatin1String("many_jobs")) {
            if (error) *error = QStringLiteral("%1: the ai app has tools_program, skills_dirs and project_model many_jobs, no tasks_dir").arg(path);
            return false;
        }
        if (compareVersions(QStringLiteral(NUCLEO_VERSION), r.nucleoMinVersion) < 0) {
            if (error) *error = QStringLiteral("%1 needs Nucleo %2, this is %3").arg(r.app, r.nucleoMinVersion, QStringLiteral(NUCLEO_VERSION));
            return false;
        }
        // A skill that does not load is left out with its reason; the others stay usable.
        for (const QString &dir : std::as_const(r.skillsDirs)) {
            const QStringList subs = QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QString &sub : subs) {
                Skill sk;
                QString e;
                if (!Skill::load(dir + QLatin1Char('/') + sub, sub, &sk, &e)) { r.skillErrors << e; continue; }
                if (r.skills.contains(sk.name)) {
                    r.skillErrors << QStringLiteral("%1: skill %2 is already in %3").arg(sk.dir, sk.name, r.skills.value(sk.name).dir);
                    continue;
                }
                r.skills.insert(sk.name, sk);
                r.tasks.insert(sk.name, sk.toTaskSpec());
            }
        }
        *out = r;
        return true;
    }
    if (r.app.isEmpty() || r.toolsProgram.isEmpty() || r.tasksDir.isEmpty()) {
        if (error) *error = QStringLiteral("%1: app, tools_program and tasks_dir are required").arg(path);
        return false;
    }
    if (r.projectModel != QLatin1String("many_jobs") && r.projectModel != QLatin1String("main_job")) {
        if (error) *error = QStringLiteral("%1: project_model must be many_jobs or main_job").arg(path);
        return false;
    }
    if (compareVersions(QStringLiteral(NUCLEO_VERSION), r.nucleoMinVersion) < 0) {
        if (error) *error = QStringLiteral("%1 needs Nucleo %2, this is %3").arg(r.app, r.nucleoMinVersion, QStringLiteral(NUCLEO_VERSION));
        return false;
    }
    const QStringList files = QDir(r.tasksDir).entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString &f : files) {
        QJsonObject to;
        TaskSpec spec;
        if (!readJsonObject(r.tasksDir + QLatin1Char('/') + f, &to, error) || !TaskSpec::fromJson(to, &spec, error))
            return false;
        r.tasks.insert(spec.task, spec);
    }
    if (r.tasks.isEmpty()) {
        if (error) *error = QStringLiteral("%1: no task JSON files in %2").arg(r.app, r.tasksDir);
        return false;
    }
    *out = r;
    return true;
}

}
