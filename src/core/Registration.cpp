#include "nucleo/core/Registration.h"
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Version.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>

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

const AppTable *Registration::appTable(const QString &n) const
{
    for (const AppTable &t : appTables)
        if (t.name == n) return &t;
    return nullptr;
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
    for (const auto &m : env.value("source").toArray()) r.sources << absolute(m.toString());
    const QJsonObject roots = o.value("file_roots").toObject();
    for (auto it = roots.begin(); it != roots.end(); ++it) {
        static const QRegularExpression nameRe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_-]*$"));
        const QString dir = it.value().toString();
        if (!nameRe.match(it.key()).hasMatch() || !QDir::isAbsolutePath(dir)) {
            if (error) *error = QStringLiteral("%1: file_roots: \"%2\" must be a plain name with an absolute folder").arg(path, it.key());
            return false;
        }
        r.fileRoots.insert(it.key(), QDir::cleanPath(dir));
    }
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
    if (r.app.isEmpty() || r.toolsProgram.isEmpty()) {
        if (error) *error = QStringLiteral("%1: app and tools_program are required").arg(path);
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
    // tasks_dir is optional: an app may offer quick requests only (no jobs yet).
    const QStringList files = r.tasksDir.isEmpty() ? QStringList()
                                                   : QDir(r.tasksDir).entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString &f : files) {
        QJsonObject to;
        TaskSpec spec;
        if (!readJsonObject(r.tasksDir + QLatin1Char('/') + f, &to, error) || !TaskSpec::fromJson(to, &spec, error))
            return false;
        r.tasks.insert(spec.task, spec);
    }
    if (!r.tasksDir.isEmpty() && r.tasks.isEmpty()) {
        if (error) *error = QStringLiteral("%1: no task JSON files in %2").arg(r.app, r.tasksDir);
        return false;
    }
    if (r.tasks.isEmpty() && r.quickRequests.isEmpty()) {
        if (error) *error = QStringLiteral("%1: an app needs tasks (tasks_dir) or quick_requests").arg(path);
        return false;
    }
    for (const auto &v : o.value("app_tables").toArray()) {
        AppTable t;
        QString e;
        if (!AppTable::fromJson(v.toObject(), &t, &e)) {
            if (error) *error = QStringLiteral("%1: %2").arg(path, e);
            return false;
        }
        if (r.appTable(t.name)) {
            if (error) *error = QStringLiteral("%1: app_tables: %2 is declared twice").arg(path, t.name);
            return false;
        }
        r.appTables << t;
    }
    for (const TaskSpec &spec : std::as_const(r.tasks)) {
        QStringList seen;
        for (const auto &v : spec.tableInputs) {
            const QJsonObject in = v.toObject();
            const AppTable *t = r.appTable(in.value("table").toString());
            auto fail = [&](const QString &m) {
                if (error) *error = QStringLiteral("%1: task %2: table_inputs: %3").arg(path, spec.task, m);
                return false;
            };
            if (!t) return fail(QStringLiteral("\"%1\" is not in app_tables").arg(in.value("table").toString()));
            if (!t->read) return fail(QStringLiteral("%1 is not declared \"read\": true").arg(t->name));
            if (seen.contains(t->name)) return fail(QStringLiteral("%1 is read twice").arg(t->name));
            seen << t->name;
            const QJsonArray cols = in.value("columns").toArray();
            if (cols.isEmpty()) return fail(QStringLiteral("%1: \"columns\" is empty").arg(t->name));
            for (const auto &c : cols)
                if (!t->hasColumn(c.toString()) && c.toString() != t->idColumn)
                    return fail(QStringLiteral("%1: column %2 is not declared").arg(t->name, c.toString()));
            const QJsonObject where = in.value("where").toObject();
            for (auto it = where.begin(); it != where.end(); ++it)
                if (!t->hasColumn(it.key()) && it.key() != t->idColumn)
                    return fail(QStringLiteral("%1: where column %2 is not declared").arg(t->name, it.key()));
        }
    }
    if (o.contains("folder_watch")) {
        const QJsonObject w = o.value("folder_watch").toObject();
        FolderWatchSpec &s = r.folderWatch;
        s.table = w.value("table").toString();
        s.task = w.value("task").toString();
        s.param = w.value("param").toString();
        s.pathColumn = w.value("path_column").toString();
        s.where = w.value("where").toObject();
        s.due = w.value("due").toArray();
        auto fail = [&](const QString &m) {
            if (error) *error = QStringLiteral("%1: folder_watch: %2").arg(path, m);
            return false;
        };
        const AppTable *t = r.appTable(s.table);
        if (!t || !t->read || t->idColumn.isEmpty()) return fail(QStringLiteral("\"table\" must be an app table with \"read\": true and an \"id\""));
        if (!r.tasks.contains(s.task)) return fail(QStringLiteral("no task %1").arg(s.task));
        if (!r.tasks.value(s.task).param(s.param)) return fail(QStringLiteral("task %1 has no parameter %2").arg(s.task, s.param));
        if (!t->hasColumn(s.pathColumn)) return fail(QStringLiteral("\"path_column\" must be a column of %1").arg(t->name));
        if (s.due.isEmpty()) return fail(QStringLiteral("\"due\" is empty: nothing would ever be scanned"));
        QJsonArray all{s.where};
        for (const auto &d : s.due) all.append(d);
        for (const auto &c : all)
            for (const QString &col : c.toObject().keys())
                if (!t->hasColumn(col) && col != t->idColumn) return fail(QStringLiteral("column %1 is not declared in %2").arg(col, t->name));
    }
    if (r.projectModel == QLatin1String("main_job") && !r.tasks.contains(r.mainTask)) {
        if (error) *error = QStringLiteral("%1: project_model main_job needs main_task naming one of its tasks").arg(path);
        return false;
    }
    *out = r;
    return true;
}

}
