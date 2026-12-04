// nucleo-uic --app APP --version VERSION --registration FILE --bindings DIR --out DIR
//            [--tasks-dir DIR] [--commands FILE] [--instrument] [--qrc FILE]... UI_FILE...
// Converts each .ui into <out>/<screen>.screen.json, checks <bindings>/<screen>.bind.json against it and the program,
// and writes them with the icons they use. Any error: nothing is written and the exit code is 1 (docs/ui-screens.md).
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/ScreenExpr.h"
#include "nucleo/core/UiScreens.h"
#include "nucleo/core/Version.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTextStream>

using namespace nucleo;

namespace {
QJsonObject readObject(const QString &path, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { *error = QStringLiteral("cannot read %1").arg(path); return {}; }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!d.isObject()) { *error = QStringLiteral("%1: not a JSON object (%2)").arg(path, pe.errorString()); return {}; }
    return d.object();
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTextStream err(stderr), out(stdout);
    QStringList a = app.arguments().mid(1);
    QString appName, version, registration, bindingsDir, outDir, tasksDir, commandsFile;
    QStringList qrcs, uis;
    bool instrument = false;
    for (int i = 0; i < a.size(); ++i) {
        const QString o = a[i];
        auto next = [&]() { return i + 1 < a.size() ? a[++i] : QString(); };
        if (o == QLatin1String("--app")) appName = next();
        else if (o == QLatin1String("--version")) version = next();
        else if (o == QLatin1String("--registration")) registration = next();
        else if (o == QLatin1String("--bindings")) bindingsDir = next();
        else if (o == QLatin1String("--out")) outDir = next();
        else if (o == QLatin1String("--tasks-dir")) tasksDir = next();
        else if (o == QLatin1String("--commands")) commandsFile = next();
        else if (o == QLatin1String("--qrc")) qrcs << next();
        else if (o == QLatin1String("--instrument")) instrument = true;
        else if (o == QLatin1String("--nucleo-version")) { out << NUCLEO_VERSION << '\n'; return 0; }
        else if (o == QLatin1String("--test-expressions")) {
            // Runs a case file such as tests/screens/expressions.json: the same cases core's renderer runs.
            QString e;
            const QJsonObject cases = readObject(next(), &e);
            if (!e.isEmpty()) { err << "nucleo-uic: " << e << '\n'; return 2; }
            if (cases.value("grammar").toInt() != ScreenExpr::kGrammar) { err << "nucleo-uic: grammar " << cases.value("grammar").toInt() << " is not " << ScreenExpr::kGrammar << '\n'; return 2; }
            int failed = 0, n = 0;
            for (const auto &cv : cases.value("cases").toArray()) {
                const QJsonObject c = cv.toObject();
                ScreenExpr x;
                QString why;
                const bool parsed = x.parse(c.value("expr").toString(), &why);
                bool ok;
                QString got;
                if (c.value("error").toBool()) { ok = !parsed; got = parsed ? QStringLiteral("parsed") : why; }
                else {
                    const QJsonValue v = parsed ? x.evaluate(cases.value("env")) : QJsonValue();
                    const QJsonValue want = c.value("expect");
                    ok = parsed && (v.isDouble() && want.isDouble() ? v.toDouble() == want.toDouble() : v == want);
                    got = parsed ? QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact)) : why;
                }
                ++n;
                if (!ok) { ++failed; err << "FAIL " << c.value("expr").toString() << " -> " << got << '\n'; }
            }
            out << (n - failed) << "/" << n << " expression cases passed\n";
            return failed ? 1 : 0;
        }
        else if (o.startsWith(QLatin1String("--"))) { err << "nucleo-uic: unknown option " << o << '\n'; return 2; }
        else uis << o;
    }
    if (appName.isEmpty() || version.isEmpty() || registration.isEmpty() || bindingsDir.isEmpty() || outDir.isEmpty() || uis.isEmpty()) {
        err << "usage: nucleo-uic --app APP --version VERSION --registration FILE --bindings DIR --out DIR [--tasks-dir DIR]\n"
               "                  [--commands FILE] [--instrument] [--qrc FILE]... UI_FILE...\n";
        return 2;
    }
    screens::Messages m;
    QString e;

    // The program: quick requests and file roots from its registration, tasks from its task files, commands.
    screens::ProgramInfo program;
    program.app = appName;
    program.instrument = instrument;
    const QJsonObject reg = readObject(registration, &e);
    if (!e.isEmpty()) { err << "nucleo-uic: " << e << '\n'; return 1; }
    for (const auto &q : reg.value("quick_requests").toArray()) program.quickRequests << q.toString();
    program.fileRoots = reg.value("file_roots").toObject().keys();
    if (!tasksDir.isEmpty())
        for (const QFileInfo &fi : QDir(tasksDir).entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
            const QJsonObject t = readObject(fi.filePath(), &e);
            if (!e.isEmpty()) { m.errors << e; e.clear(); continue; }
            program.tasks << t.value("task").toString(fi.completeBaseName());
        }
    if (!commandsFile.isEmpty()) {
        const QJsonObject c = readObject(commandsFile, &e);
        if (!e.isEmpty()) { err << "nucleo-uic: " << e << '\n'; return 1; }
        for (const auto &x : c.value("commands").toArray()) program.commands << x.toObject().value("name").toString();
    }

    // The bindings, before converting: a "private" widget's text never enters a description.
    QHash<QString, QJsonObject> bindings;
    QHash<QString, QByteArray> bindingBytes;
    for (const QFileInfo &fi : QDir(bindingsDir).entryInfoList({QStringLiteral("*.bind.json")}, QDir::Files)) {
        const QString id = fi.fileName().chopped(int(qstrlen(".bind.json")));
        const QJsonObject b = readObject(fi.filePath(), &e);
        if (!e.isEmpty()) { m.errors << e; e.clear(); continue; }
        bindings.insert(id, b);
        bindingBytes.insert(id, QJsonDocument(b).toJson(QJsonDocument::Indented));
    }
    screens::ConvertOptions opt;
    opt.app = appName;
    opt.programVersion = version;
    for (const QString &q : qrcs)
        if (!screens::readQrc(q, &opt.resources, &e)) { m.errors << e; e.clear(); }

    QList<screens::Screen> list;
    QSet<QString> ids;
    for (const QString &ui : uis) {
        QFile f(ui);
        if (!f.open(QIODevice::ReadOnly)) { m.errors << QStringLiteral("cannot read %1").arg(ui); continue; }
        const QString id = QFileInfo(ui).completeBaseName();
        if (ids.contains(id)) { m.errors << QStringLiteral("two .ui files named %1").arg(id); continue; }
        ids.insert(id);
        screens::ConvertOptions o = opt;
        o.privateWidgets = screens::privateWidgets(bindings.value(id));
        screens::Screen s;
        if (screens::convertUi(f.readAll(), ui, o, &s, &m)) list << s;
    }
    screens::resolveIncludes(list, &m);
    if (m.errors.isEmpty()) screens::checkBindings(list, bindings, program, &m);

    for (const QString &w : std::as_const(m.warnings)) err << "warning: " << w << '\n';
    for (const QString &x : std::as_const(m.errors)) err << "error: " << x << '\n';
    if (!m.errors.isEmpty()) {
        err << "nucleo-uic: " << m.errors.size() << " error(s); nothing written\n";
        return 1;
    }

    // Write: the folder holds exactly this build's screens.
    QDir dir(outDir);
    if (!dir.mkpath(QStringLiteral("icons"))) { err << "nucleo-uic: cannot create " << outDir << '\n'; return 1; }
    for (const QString &old : dir.entryList({QStringLiteral("*.screen.json"), QStringLiteral("*.bind.json")}, QDir::Files)) dir.remove(old);
    for (const QString &old : QDir(dir.filePath(QStringLiteral("icons"))).entryList(QDir::Files)) QFile::remove(dir.filePath(QStringLiteral("icons/") + old));
    for (const screens::Screen &s : std::as_const(list)) {
        if (!writeJsonAtomic(dir.filePath(s.id + QStringLiteral(".screen.json")), s.description, &e)) { err << "nucleo-uic: " << e << '\n'; return 1; }
        if (bindings.contains(s.id)) {
            QFile b(dir.filePath(s.id + QStringLiteral(".bind.json")));
            if (!b.open(QIODevice::WriteOnly | QIODevice::Truncate) || b.write(bindingBytes.value(s.id)) < 0) { err << "nucleo-uic: cannot write " << b.fileName() << '\n'; return 1; }
        }
        for (auto it = s.icons.begin(); it != s.icons.end(); ++it) {
            QFile::remove(dir.filePath(it.key()));
            if (!QFile::copy(it.value(), dir.filePath(it.key()))) { err << "nucleo-uic: cannot copy " << it.value() << '\n'; return 1; }
        }
    }
    out << "nucleo-uic: " << list.size() << " screen(s) written to " << outDir << " (" << m.warnings.size() << " warning(s))\n";
    return 0;
}
