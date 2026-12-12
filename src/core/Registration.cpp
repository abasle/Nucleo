#include "nucleo/core/Registration.h"

#include "nucleo/core/TrainingCases.h"
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Version.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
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
    r.screensDir = absolute(o.value("screens_dir").toString());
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
    for (const auto &c : o.value("training_cases").toArray()) {
        if (trainingCase(c.toString()).isEmpty()) {
            if (error) *error = QStringLiteral("%1: training_cases: \"%2\" is not a case of the training store (docs/training-store.md §3.1)").arg(path, c.toString());
            return false;
        }
        r.trainingCases << c.toString();
    }
    r.aiSource = o.value("ai_source").toString();
    if (!r.aiSource.isEmpty() && !QRegularExpression(QStringLiteral("^[a-z0-9][a-z0-9-]{0,39}$")).match(r.aiSource).hasMatch()) {
        if (error) *error = QStringLiteral("%1: ai_source: a source app of the training-data bank (a-z, 0-9, -; docs/ai-examples.md §3)").arg(path);
        return false;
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
    // A list of table reads (a task's table_inputs, a quick request's quick_table_inputs): declared, readable tables
    // and columns; each result has its own name ("as", else the table's).
    auto checkInputs = [&](const QJsonArray &inputs, const QString &owner) {
        QStringList seen;
        for (const auto &v : inputs) {
            const QJsonObject in = v.toObject();
            auto fail = [&](const QString &m) {
                if (error) *error = QStringLiteral("%1: %2: %3").arg(path, owner, m);
                return false;
            };
            // Rows from an MFF service route (quick requests only): {"service", "as", "args"}.
            if (in.contains("service")) {
                if (!owner.startsWith(QLatin1String("quick_table_inputs"))) return fail(QStringLiteral("\"service\" reads are for quick requests"));
                const QString as = in.value("as").toString();
                if (in.value("service").toString().isEmpty() || as.isEmpty()) return fail(QStringLiteral("a service read needs \"service\" and \"as\""));
                if (seen.contains(as)) return fail(QStringLiteral("%1 is read twice (give each read its own \"as\")").arg(as));
                seen << as;
                continue;
            }
            const AppTable *t = r.appTable(in.value("table").toString());
            if (!t) return fail(QStringLiteral("\"%1\" is not in app_tables").arg(in.value("table").toString()));
            if (!t->read) return fail(QStringLiteral("%1 is not declared \"read\": true").arg(t->name));
            const QString as = in.value("as").toString(t->name);
            if (seen.contains(as)) return fail(QStringLiteral("%1 is read twice (give each read its own \"as\")").arg(as));
            seen << as;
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
        return true;
    };
    for (const TaskSpec &spec : std::as_const(r.tasks))
        if (!checkInputs(spec.tableInputs, QStringLiteral("task %1: table_inputs").arg(spec.task))) return false;
    const QJsonObject quickInputs = o.value("quick_table_inputs").toObject();
    for (auto it = quickInputs.begin(); it != quickInputs.end(); ++it) {
        if (!r.quickRequests.contains(it.key())) {
            if (error) *error = QStringLiteral("%1: quick_table_inputs: %2 is not in quick_requests").arg(path, it.key());
            return false;
        }
        if (!checkInputs(it.value().toArray(), QStringLiteral("quick_table_inputs %1").arg(it.key()))) return false;
        r.quickTableInputs.insert(it.key(), it.value().toArray());
    }
    if (r.projectModel == QLatin1String("main_job") && !r.tasks.contains(r.mainTask)) {
        if (error) *error = QStringLiteral("%1: project_model main_job needs main_task naming one of its tasks").arg(path);
        return false;
    }
    loadScreens(&r);
    *out = r;
    return true;
}

void Registration::loadScreens(Registration *r)
{
    if (r->screensDir.isEmpty()) return;
    const QDir dir(r->screensDir);
    if (!dir.exists()) { r->screenErrors << QStringLiteral("screens_dir %1 does not exist").arg(r->screensDir); return; }
    QList<screens::Screen> list;
    QHash<QString, QJsonObject> bindings;
    for (const QString &f : dir.entryList({QStringLiteral("*.screen.json")}, QDir::Files, QDir::Name)) {
        const QString id = f.chopped(int(qstrlen(".screen.json")));
        QJsonObject d, b;
        QString e;
        if (!readJsonObject(dir.filePath(f), &d, &e)) { r->screenErrors << e; continue; }
        if (d.value("format").toInt() != screens::kFormat || d.value("kind").toString() != QLatin1String("screen")
            || d.value("app").toString() != r->app || d.value("screen").toString() != id) {
            r->screenErrors << QStringLiteral("%1: not a format %2 screen of %3 named %4").arg(f).arg(screens::kFormat).arg(r->app, id);
            continue;
        }
        if (QFileInfo::exists(dir.filePath(id + QStringLiteral(".bind.json")))) {
            if (!readJsonObject(dir.filePath(id + QStringLiteral(".bind.json")), &b, &e)) { r->screenErrors << e; continue; }
            bindings.insert(id, b);
        }
        screens::Screen s;
        s.id = id;
        s.formClass = d.value("form_class").toString();
        s.description = d;
        list << s;
    }
    // The same check as at build time, against this registration (a file edited by hand after the build is caught).
    screens::ProgramInfo p;
    p.app = r->app;
    p.quickRequests = r->quickRequests;
    p.tasks = r->tasks.keys();
    p.fileRoots = r->fileRoots.keys();
    screens::Messages m;
    screens::checkBindings(list, bindings, p, &m);
    QHash<QString, QJsonObject> descriptions;
    for (const screens::Screen &s : std::as_const(list)) descriptions.insert(s.id, s.description);
    for (const screens::Screen &s : std::as_const(list)) {
        QStringList own;
        for (const QString &x : std::as_const(m.errors))
            if (x.startsWith(s.id + QStringLiteral(".bind.json"))) own << x;
        if (!own.isEmpty()) { r->screenErrors << own; continue; }
        LoadedScreen ls;
        ls.description = s.description;
        ls.bindings = bindings.value(s.id);
        QCryptographicHash h(QCryptographicHash::Sha256);
        h.addData(QJsonDocument(ls.description).toJson(QJsonDocument::Compact));
        h.addData(QJsonDocument(ls.bindings).toJson(QJsonDocument::Compact));
        ls.hash = QString::fromLatin1(h.result().toHex());
        ls.allow = screens::allowList(s.id, descriptions, bindings);
        r->screens.insert(s.id, ls);
    }
}

}
