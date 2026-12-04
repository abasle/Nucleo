// The build check of a program's screen bindings (docs/ui-screens.md §4, §4.8) and their allow-list (§5.6).
#include "nucleo/core/ScreenExpr.h"
#include "nucleo/core/UiScreens.h"

#include <QRegularExpression>
#include <functional>

namespace nucleo::screens {

namespace {

void forEachNode(const QJsonObject &n, const std::function<void(const QJsonObject &)> &f)
{
    if (n.isEmpty()) return;
    f(n);
    for (const auto &p : n.value("pages").toArray()) forEachNode(p.toObject().value("node").toObject(), f);
    for (const auto &c : n.value("split").toObject().value("children").toArray()) forEachNode(c.toObject(), f);
    forEachNode(n.value("child").toObject(), f);
    std::function<void(const QJsonObject &)> layout = [&](const QJsonObject &l) {
        for (const auto &it : l.value("items").toArray()) {
            forEachNode(it.toObject().value("node").toObject(), f);
            if (it.toObject().contains("layout")) layout(it.toObject().value("layout").toObject());
        }
    };
    layout(n.value("layout").toObject());
}

// A value in args, params or props: an expression ($..., reads..., state..., lease..., vars...), a text with
// ${...} parts, or a literal.
enum class ValueKind { Literal, Expression, Template };
ValueKind kindOf(const QJsonValue &v)
{
    if (!v.isString()) return ValueKind::Literal;
    const QString s = v.toString();
    if (s.contains(QLatin1String("${"))) return ValueKind::Template;
    static const QRegularExpression expr(QStringLiteral("^(\\$|reads\\.|state\\.|lease\\.|vars\\.|program\\.)"));
    return expr.match(s).hasMatch() ? ValueKind::Expression : ValueKind::Literal;
}

const QRegularExpression &defaultName()
{
    static const QRegularExpression re(QStringLiteral(
        "^(pushButton|toolButton|checkBox|radioButton|commandLinkButton|lineEdit|plainTextEdit|textEdit|textBrowser|spinBox|doubleSpinBox|"
        "comboBox|fontComboBox|horizontalSlider|verticalSlider|horizontalScrollBar|verticalScrollBar|dial|dateEdit|timeEdit|dateTimeEdit|"
        "buttonBox|tableView|tableWidget|treeView|treeWidget|listView|listWidget|columnView|groupBox|action)(_\\d+)?$"));
    return re;
}

// Who writes each var in a binding file: "<screen>.<widget>.<key>" for var, sort_var and edit_var, and for the steps
// set (not a null value), toggle, step and play. Used for edit_var (docs/ui-screens.md §4.1).
void varWriters(const QString &screen, const QJsonObject &b, QHash<QString, QStringList> *out)
{
    auto stepsOf = [&](const QString &where, const QJsonValue &list) {
        for (const auto &sv : list.toArray()) {
            const QJsonObject st = sv.toObject();
            if (st.contains("set") && !(st.contains("value") && st.value("value").isNull())) (*out)[st.value("set").toString()] << where + QStringLiteral(".set");
            if (st.contains("toggle")) (*out)[st.value("toggle").toString()] << where + QStringLiteral(".toggle");
            if (st.contains("step")) (*out)[st.value("step").toString()] << where + QStringLiteral(".step");
            if (st.value("client").toString() == QLatin1String("play")) (*out)[st.value("step").toString()] << where + QStringLiteral(".play");
        }
    };
    auto widget = [&](const QString &name, const QJsonObject &w) {
        const QString where = screen + QLatin1Char('.') + name;
        for (const char *k : {"var", "sort_var", "edit_var"})
            if (w.contains(QLatin1String(k))) (*out)[w.value(QLatin1String(k)).toString()] << where + QLatin1Char('.') + QLatin1String(k);
        const QJsonObject on = w.value("on").toObject();
        for (auto it = on.begin(); it != on.end(); ++it) stepsOf(where, it.value());
        for (const auto &c : w.value("columns").toArray())
            for (const auto &e : c.toObject().value("editor").toObject().value("on").toObject()) stepsOf(where, e);
        for (const auto &c : w.value("context").toArray()) stepsOf(where, c.toObject().value("steps"));
    };
    const QJsonObject widgets = b.value("widgets").toObject(), actions = b.value("actions").toObject();
    for (auto it = widgets.begin(); it != widgets.end(); ++it) widget(it.key(), it.value().toObject());
    for (auto it = actions.begin(); it != actions.end(); ++it) widget(it.key(), it.value().toObject());
}

class Checker {
public:
    Checker(const QList<Screen> &screens, const QHash<QString, QJsonObject> &bindings, const ProgramInfo &p, Messages *m)
        : m_screens(screens), m_bindings(bindings), m_p(p), m_m(m)
    {
        for (const Screen &s : screens) {
            m_desc.insert(s.id, s.description);
            forEachNode(s.description.value("root").toObject(), [&](const QJsonObject &n) {
                m_nodes[s.id].insert(n.value("name").toString(), n);
                if (n.contains("include")) { m_includes[s.id] << n.value("include").toString(); m_includedBy[n.value("include").toString()] << s.id; }
            });
        }
        // Repeat "as" names, valid as $name anywhere (a template's bindings are its screen's).
        for (auto it = bindings.begin(); it != bindings.end(); ++it)
            for (const auto &w : it.value().value("widgets").toObject())
                if (w.toObject().contains("repeat")) m_repeatNames.insert(w.toObject().value("repeat").toObject().value("as").toString());
    }

    void run()
    {
        for (const Screen &s : m_screens) {
            if (!m_bindings.contains(s.id)) {
                bool needs = false;
                for (const QJsonObject &n : std::as_const(m_nodes[s.id])) needs = needs || n.value("interactive").toBool() || n.value("custom").toBool();
                needs = needs || !s.description.value("actions").toObject().isEmpty();
                if (needs) err(s.id, QString(), QStringLiteral("no bindings file (%1.bind.json) for a screen with widgets to bind").arg(s.id));
                continue;
            }
            checkScreen(s);
        }
        for (auto it = m_bindings.begin(); it != m_bindings.end(); ++it)
            if (!m_desc.contains(it.key())) err(it.key(), QString(), QStringLiteral("bindings for a screen with no .ui"));
    }

private:
    void err(const QString &screen, const QString &where, const QString &what)
    {
        m_m->errors << QStringLiteral("%1.bind.json%2: %3").arg(screen, where.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(where), what);
    }
    void warn(const QString &screen, const QString &where, const QString &what)
    {
        m_m->warnings << QStringLiteral("%1.bind.json%2: %3").arg(screen, where.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(where), what);
    }

    // The screens that share page variables with this one: those it includes and those including it, transitively.
    QSet<QString> family(const QString &id)
    {
        QSet<QString> out{id};
        QStringList todo{id};
        while (!todo.isEmpty()) {
            const QString s = todo.takeFirst();
            for (const QString &x : m_includes.value(s) + m_includedBy.value(s))
                if (!out.contains(x)) { out.insert(x); todo << x; }
        }
        return out;
    }

    void expr(const QString &screen, const QString &where, const QString &text, bool allowIt = true)
    {
        ScreenExpr e;
        QString why;
        if (!e.parse(text, &why)) { err(screen, where, QStringLiteral("expression \"%1\": %2").arg(text, why)); return; }
        for (const QString &ref : e.references()) {
            const QString root = ref.section(QLatin1Char('.'), 0, 0).section(QLatin1Char('['), 0, 0);
            if (root.startsWith(QLatin1Char('$'))) {
                const QString name = root.mid(1);
                if (name == QLatin1String("it")) { if (!allowIt) err(screen, where, QStringLiteral("$it outside a list filter")); continue; }
                if (!m_vars.contains(name) && !m_names.contains(name) && !m_repeatNames.contains(name) && !m_extraNames.contains(name))
                    err(screen, where, QStringLiteral("$%1 is not a var, a widget or a repeat item of this screen").arg(name));
            } else if (root == QLatin1String("reads")) {
                const QString r = ref.section(QLatin1Char('.'), 1, 1).section(QLatin1Char('['), 0, 0);
                if (!m_reads.contains(r)) err(screen, where, QStringLiteral("reads.%1 is not a declared read").arg(r));
            } else if (root == QLatin1String("vars")) {
                const QString v = ref.section(QLatin1Char('.'), 1, 1);
                if (!m_vars.contains(v)) err(screen, where, QStringLiteral("vars.%1 is not a declared var").arg(v));
            } else if ((root == QLatin1String("state") || root == QLatin1String("lease")) && !m_p.instrument) {
                err(screen, where, QStringLiteral("%1. is for instrument programs").arg(root));
            }
        }
    }

    void value(const QString &screen, const QString &where, const QJsonValue &v)
    {
        switch (kindOf(v)) {
        case ValueKind::Literal:
            if (v.isObject()) {
                const QJsonObject o = v.toObject();
                for (auto it = o.begin(); it != o.end(); ++it) value(screen, where + QLatin1Char('.') + it.key(), it.value());
            }
            if (v.isArray()) for (const auto &x : v.toArray()) value(screen, where, x);
            break;
        case ValueKind::Expression: expr(screen, where, v.toString()); break;
        case ValueKind::Template: {
            static const QRegularExpression part(QStringLiteral("\\$\\{([^}]*)\\}"));
            for (auto it = part.globalMatch(v.toString()); it.hasNext();) expr(screen, where, it.next().captured(1));
            break;
        }
        }
    }

    bool keysIn(const QString &screen, const QString &where, const QJsonObject &o, const QStringList &allowed)
    {
        bool ok = true;
        for (auto it = o.begin(); it != o.end(); ++it)
            if (!allowed.contains(it.key())) { err(screen, where, QStringLiteral("unknown key \"%1\"").arg(it.key())); ok = false; }
        return ok;
    }

    void steps(const QString &screen, const QString &where, const QJsonValue &v)
    {
        if (!v.isArray()) { err(screen, where, QStringLiteral("a list of steps")); return; }
        for (const auto &sv : v.toArray()) {
            const QJsonObject s = sv.toObject();
            if (s.contains("quick")) {
                keysIn(screen, where, s, {"quick", "args", "project", "writes"});
                if (!m_p.quickRequests.contains(s.value("quick").toString()))
                    err(screen, where, QStringLiteral("quick request %1 is not in the registration's quick_requests").arg(s.value("quick").toString()));
                value(screen, where, s.value("args"));
                value(screen, where, s.value("project"));
            } else if (s.contains("submit")) {
                keysIn(screen, where, s, {"submit", "params", "project", "key", "title", "execution"});
                if (!m_p.tasks.contains(s.value("submit").toString())) err(screen, where, QStringLiteral("task %1 is not one of the program's tasks").arg(s.value("submit").toString()));
                value(screen, where, s.value("params"));
                value(screen, where, s.value("project"));
            } else if (s.contains("command")) {
                keysIn(screen, where, s, {"command", "args"});
                if (!m_p.instrument) err(screen, where, QStringLiteral("commands are for instrument programs"));
                else if (!m_p.commands.isEmpty() && !m_p.commands.contains(s.value("command").toString()))
                    err(screen, where, QStringLiteral("command %1 is not in the program's commands").arg(s.value("command").toString()));
                value(screen, where, s.value("args"));
            } else if (s.contains("client")) {
                // Before set/step/toggle: a play step also carries "step".
                // The renderer's own actions only: a module adds no behaviour (the user's rule of 03/12/2026).
                static const QStringList actions{"openScreen", "closeScreen", "copy", "download", "pickServerFolder", "play", "stop"};
                const QString c = s.value("client").toString();
                if (!actions.contains(c)) err(screen, where, QStringLiteral("client action %1 is not one of %2").arg(c, actions.join(QStringLiteral(", "))));
                if (c == QLatin1String("openScreen") && !m_desc.contains(s.value("screen").toString()))
                    err(screen, where, QStringLiteral("openScreen: no screen %1").arg(s.value("screen").toString()));
                if (c == QLatin1String("play")) {
                    keysIn(screen, where, s, {"client", "step", "in", "key", "every_ms", "running"});
                    for (const char *v : {"step", "running"})
                        if (!m_vars.contains(s.value(QLatin1String(v)).toString())) err(screen, where, QStringLiteral("play: %1 %2 is not a declared var").arg(QLatin1String(v), s.value(QLatin1String(v)).toString()));
                    expr(screen, where, s.value("in").toString());
                }
            } else if (s.contains("set")) {
                keysIn(screen, where, s, {"set", "value", "from"});
                if (!m_vars.contains(s.value("set").toString())) err(screen, where, QStringLiteral("set: %1 is not a declared var").arg(s.value("set").toString()));
                if (s.contains("value")) value(screen, where, s.value("value"));
            } else if (s.contains("step")) {
                keysIn(screen, where, s, {"step", "by", "in", "key", "wrap"});
                if (!m_vars.contains(s.value("step").toString())) err(screen, where, QStringLiteral("step: %1 is not a declared var").arg(s.value("step").toString()));
                expr(screen, where, s.value("in").toString());
            } else if (s.contains("toggle")) {
                keysIn(screen, where, s, {"toggle", "value"});
                if (!m_vars.contains(s.value("toggle").toString())) err(screen, where, QStringLiteral("toggle: %1 is not a declared var").arg(s.value("toggle").toString()));
                if (s.contains("value")) value(screen, where, s.value("value"));
            } else if (s.contains("refresh")) {
                const QString r = s.value("refresh").toString();
                if (r != QLatin1String("*") && !m_reads.contains(r)) err(screen, where, QStringLiteral("refresh: %1 is not a declared read").arg(r));
            } else if (s.contains("confirm")) {
                keysIn(screen, where, s, {"confirm"});
            } else {
                err(screen, where, QStringLiteral("a step is one of quick, submit, command, set, step, refresh, confirm, client"));
            }
        }
    }

    void widget(const QString &screen, const QString &name, const QJsonObject &b, const QJsonObject &node, bool isAction)
    {
        static const QStringList keys{"shows", "format", "items", "label", "value", "where", "rows", "columns", "mode", "var", "persist", "on",
                                      "enabled", "visible", "checked", "role", "custom", "props", "needs_lease", "repeat", "key", "context",
                                      "task_form", "private", "local", "unsupported",
                                      // 0.21.0, from CrystalEye's bindings:
                                      "page", "none", "multi", "sort_var", "filter", "tree", "var_key", "default_item", "colour", "colour_swatch", "image",
                                      // 0.23.0, agreed with mff-core for CrystalEye's Setup tables:
                                      "edit_var",
                                      // 0.23.0, from CrystalEye's bindings: a tool tip from data
                                      "tooltip"};
        keysIn(screen, name, b, keys);
        for (const char *k : {"enabled", "visible", "checked"})
            if (b.contains(QLatin1String(k))) expr(screen, name, b.value(QLatin1String(k)).toString());
        for (const char *k : {"items", "rows"})
            if (b.contains(QLatin1String(k))) expr(screen, name, b.value(QLatin1String(k)).toString());
        // shows and tooltip: an expression, or a text with ${…} parts ("Drop ${$d.number}", 0.23.0).
        for (const char *k : {"shows", "tooltip"}) {
            if (!b.contains(QLatin1String(k))) continue;
            const QJsonValue v = b.value(QLatin1String(k));
            if (kindOf(v) == ValueKind::Template) value(screen, name, v);
            else expr(screen, name, v.toString());
        }
        if (b.contains("where")) expr(screen, name, b.value("where").toString(), true);
        if (b.contains("role")) {
            static const QStringList roles{"danger", "warn", "ok", "muted", "accent"};
            const QJsonObject r = b.value("role").toObject();
            for (auto it = r.begin(); it != r.end(); ++it) {
                if (!roles.contains(it.key())) err(screen, name, QStringLiteral("role %1: danger, warn, ok, muted or accent").arg(it.key()));
                expr(screen, name, it.value().toString());
            }
        }
        if (b.contains("var") && !m_vars.contains(b.value("var").toString())) err(screen, name, QStringLiteral("var %1 is not declared in \"vars\"").arg(b.value("var").toString()));
        if (b.contains("sort_var") && !m_vars.contains(b.value("sort_var").toString())) err(screen, name, QStringLiteral("sort_var %1 is not declared in \"vars\"").arg(b.value("sort_var").toString()));
        for (const char *k : {"page", "filter", "colour", "colour_swatch", "var_key"})
            if (b.contains(QLatin1String(k))) value(screen, name, b.value(QLatin1String(k)));
        if (b.contains("image")) value(screen, name, b.value("image"));
        if (b.contains("var_key") && !b.contains("var")) err(screen, name, QStringLiteral("var_key goes with var (a list of the ticked items' keys)"));
        // edit_var: the table's rows with the user's unsaved edits (docs/ui-screens.md §4.1). Who else writes it is
        // checked in checkScreen, over the screens that share vars.
        if (b.contains("edit_var")) {
            const QString v = b.value("edit_var").toString();
            if (!m_vars.contains(v)) err(screen, name, QStringLiteral("edit_var %1 is not declared in \"vars\"").arg(v));
            if (b.value("var").toString() == v) err(screen, name, QStringLiteral("edit_var and var are different vars (var is the selection)"));
            bool editor = false;
            for (const auto &c : b.value("columns").toArray()) editor = editor || c.toObject().contains("editor");
            if (!b.contains("rows") || !editor) err(screen, name, QStringLiteral("edit_var goes on an item view with \"rows\" and at least one editor column"));
        }
        if (b.contains("tree")) keysIn(screen, name + QStringLiteral(".tree"), b.value("tree").toObject(), {"key", "parent"});
        if (b.contains("format")) {
            static const QRegularExpression fmt(QStringLiteral("^(date|datetime|bytes|percent|html|text|number(:[0-9])?)$"));
            if (!fmt.match(b.value("format").toString()).hasMatch()) err(screen, name, QStringLiteral("format: date, datetime, number[:n], bytes, percent, html or text"));
        }
        if (b.contains("key")) value(screen, name, b.value("key"));
        if (b.contains("on")) {
            static const QStringList events{"clicked", "toggled", "changed", "activated", "triggered", "selected", "double_clicked"};
            const QJsonObject on = b.value("on").toObject();
            static const QRegularExpression eventName(QStringLiteral("^[a-z][a-z0-9_]{0,31}$"));
            for (auto it = on.begin(); it != on.end(); ++it) {
                // A custom widget's component names its own events (e.g. "clicked_at"); their data is $event.
                if (b.contains("custom") ? !eventName.match(it.key()).hasMatch() : !events.contains(it.key()))
                    err(screen, name, QStringLiteral("event %1 is not one of %2").arg(it.key(), events.join(QStringLiteral(", "))));
                m_extraNames = {QStringLiteral("item"), QStringLiteral("event")};
                steps(screen, name + QLatin1Char('.') + it.key(), it.value());
                m_extraNames.clear();
            }
        }
        for (const auto &c : b.value("context").toArray()) steps(screen, name + QStringLiteral(".context"), c.toObject().value("steps"));
        if (b.contains("custom")) value(screen, name, b.value("props"));
        if (b.contains("repeat")) {
            const QJsonObject r = b.value("repeat").toObject();
            keysIn(screen, name + QStringLiteral(".repeat"), r, {"items", "template", "screen", "as", "flow", "where", "key"});
            expr(screen, name, r.value("items").toString());
            if (r.contains("where")) expr(screen, name, r.value("where").toString(), true);
            if (r.value("as").toString().isEmpty()) err(screen, name, QStringLiteral("repeat needs \"as\""));
            if (r.contains("template") && !m_nodes[screen].contains(r.value("template").toString()))
                err(screen, name, QStringLiteral("repeat template %1 is not a widget of this screen").arg(r.value("template").toString()));
            if (r.contains("screen") && !m_desc.contains(r.value("screen").toString()))
                err(screen, name, QStringLiteral("repeat screen %1 does not exist").arg(r.value("screen").toString()));
            if (r.contains("template") == r.contains("screen")) err(screen, name, QStringLiteral("repeat takes either \"template\" or \"screen\""));
        }
        if (b.contains("task_form")) {
            const QJsonObject t = b.value("task_form").toObject();
            keysIn(screen, name + QStringLiteral(".task_form"), t, {"task", "tasks", "project", "job", "read_only"});
            const QJsonValue task = t.value("task");
            QStringList tasks;
            if (kindOf(task) == ValueKind::Literal) tasks << task.toString();
            else { value(screen, name, task); for (const auto &x : t.value("tasks").toArray()) tasks << x.toString(); }
            if (tasks.isEmpty()) err(screen, name, QStringLiteral("task_form with a task from an expression lists its possible \"tasks\""));
            for (const QString &x : tasks) if (!m_p.tasks.contains(x)) err(screen, name, QStringLiteral("task %1 is not one of the program's tasks").arg(x));
            value(screen, name, t.value("project"));
            value(screen, name, t.value("job"));
            if (t.contains("read_only")) value(screen, name, t.value("read_only"));
        }
        // Columns of an item view; a cell may be an editor whose steps see $row and $value (docs/ui-screens.md §4.1).
        for (const auto &cv : b.value("columns").toArray()) {
            const QJsonObject c = cv.toObject();
            const QString where = name + QStringLiteral(".columns.") + c.value("key").toString();
            keysIn(screen, where, c, {"key", "title", "format", "sort", "editor"});
            if (c.value("key").toString().isEmpty()) err(screen, where, QStringLiteral("a column needs \"key\""));
            if (!c.contains("editor")) continue;
            const QJsonObject ed = c.value("editor").toObject();
            keysIn(screen, where + QStringLiteral(".editor"), ed, {"kind", "items", "label", "value", "on", "enabled"});
            static const QStringList kinds{"text", "number", "colour", "choice", "check"};
            if (!kinds.contains(ed.value("kind").toString())) err(screen, where, QStringLiteral("editor kind: %1").arg(kinds.join(QStringLiteral(", "))));
            if (ed.value("kind").toString() == QLatin1String("choice") && !ed.contains("items")) err(screen, where, QStringLiteral("a choice editor needs \"items\""));
            m_extraNames = {QStringLiteral("row"), QStringLiteral("value")};
            if (ed.contains("items")) expr(screen, where, ed.value("items").toString());
            if (ed.contains("enabled")) expr(screen, where, ed.value("enabled").toString());
            const QJsonObject on = ed.value("on").toObject();
            for (auto it = on.begin(); it != on.end(); ++it) {
                if (it.key() != QLatin1String("changed")) err(screen, where, QStringLiteral("an editor has only the event \"changed\""));
                steps(screen, where + QStringLiteral(".changed"), it.value());
            }
            m_extraNames.clear();
        }
        // An item view on a read the program marks as large must page on the server.
        if (b.contains("rows")) {
            const QString r = b.value("rows").toString().section(QLatin1Char('.'), 1, 1);
            if (m_largeReads.contains(r) && b.value("mode").toString() != QLatin1String("server"))
                err(screen, name, QStringLiteral("rows from the large read %1 need \"mode\": \"server\"").arg(r));
        }
        if (!isAction && node.value("custom").toBool() && !b.contains("custom") && !b.contains("unsupported"))
            err(screen, name, QStringLiteral("custom widget %1 needs \"custom\" (its component) or \"unsupported\"").arg(node.value("class").toString()));
    }

    void checkScreen(const Screen &s)
    {
        const QString id = s.id;
        const QJsonObject b = m_bindings.value(id);
        keysIn(id, QString(), b, {"format", "kind", "app", "screen", "roots", "vars", "reads", "widgets", "actions"});
        if (b.value("format").toInt() != kFormat) err(id, QString(), QStringLiteral("format must be %1").arg(kFormat));
        if (b.value("kind").toString() != QLatin1String("bindings")) err(id, QString(), QStringLiteral("kind must be \"bindings\""));
        if (b.value("app").toString() != m_p.app) err(id, QString(), QStringLiteral("app must be %1").arg(m_p.app));
        if (b.value("screen").toString() != id) err(id, QString(), QStringLiteral("screen must be %1").arg(id));
        // Names visible to expressions: the vars, widgets and reads of the screens sharing page variables.
        m_vars.clear(); m_names.clear(); m_reads.clear(); m_largeReads.clear();
        const QJsonObject ownVars = b.value("vars").toObject();
        for (const QString &f : family(id)) {
            const QJsonObject fb = m_bindings.value(f);
            const QJsonObject fvars = fb.value("vars").toObject(), freads = fb.value("reads").toObject();
            for (auto it = fvars.begin(); it != fvars.end(); ++it) {
                // Screens that include each other share their vars: each name is declared once among them.
                if (f != id && ownVars.contains(it.key()))
                    err(id, QStringLiteral("vars.") + it.key(), QStringLiteral("also declared in %1.bind.json (included screens share their vars)").arg(f));
                m_vars.insert(it.key());
            }
            for (auto it = freads.begin(); it != freads.end(); ++it) {
                m_reads.insert(it.key());
                if (it.value().toObject().value("large").toBool()) m_largeReads.insert(it.key());
            }
            for (const QString &n : m_nodes.value(f).keys()) m_names.insert(n);
        }
        for (const auto &r : b.value("roots").toArray())
            if (!m_p.fileRoots.contains(r.toString())) err(id, QStringLiteral("roots"), QStringLiteral("%1 is not one of the registration's file_roots").arg(r.toString()));
        const QJsonObject vars = b.value("vars").toObject();
        for (auto it = vars.begin(); it != vars.end(); ++it) {
            if (!it.value().isObject()) { err(id, QStringLiteral("vars.") + it.key(), QStringLiteral("{\"default\": ..., \"persist\": true|false}")); continue; }
            keysIn(id, QStringLiteral("vars.") + it.key(), it.value().toObject(), {"default", "persist"});
        }
        const QJsonObject reads = b.value("reads").toObject();
        for (auto it = reads.begin(); it != reads.end(); ++it) {
            const QJsonObject r = it.value().toObject();
            const QString where = QStringLiteral("reads.") + it.key();
            keysIn(id, where, r, {"quick", "args", "project", "when", "refresh", "large"});
            if (!m_p.quickRequests.contains(r.value("quick").toString()))
                err(id, where, QStringLiteral("quick request %1 is not in the registration's quick_requests").arg(r.value("quick").toString()));
            value(id, where, r.value("args"));
            value(id, where, r.value("project"));
            if (r.contains("when")) expr(id, where, r.value("when").toString());
            keysIn(id, where + QStringLiteral(".refresh"), r.value("refresh").toObject(), {"events", "poll_s"});
        }
        const QJsonObject widgets = b.value("widgets").toObject();
        const QHash<QString, QJsonObject> &nodes = m_nodes[id];
        for (auto it = widgets.begin(); it != widgets.end(); ++it) {
            if (!nodes.contains(it.key()) && it.key() != s.description.value("statusbar").toObject().value("name").toString()) {
                err(id, it.key(), QStringLiteral("no widget of that name in the screen"));
                continue;
            }
            widget(id, it.key(), it.value().toObject(), nodes.value(it.key()), false);
        }
        // An edit_var is written only by its table, and by {"set": var, "value": null} (discard the draft).
        QHash<QString, QStringList> writers;
        for (const QString &f : family(id)) varWriters(f, m_bindings.value(f), &writers);
        for (auto it = widgets.begin(); it != widgets.end(); ++it) {
            const QString v = it.value().toObject().value("edit_var").toString();
            if (v.isEmpty()) continue;
            const QStringList others = writers.value(v).filter(QRegularExpression(QStringLiteral("^(?!") + QRegularExpression::escape(id + QLatin1Char('.') + it.key() + QStringLiteral(".edit_var")) + QStringLiteral("$)")));
            if (!others.isEmpty()) err(id, it.key(), QStringLiteral("edit_var %1 is also written by %2; only its table writes it (and {\"set\": \"%1\", \"value\": null} to discard)").arg(v, others.join(QStringLiteral(", "))));
        }
        const QJsonObject actions = b.value("actions").toObject(), declared = s.description.value("actions").toObject();
        for (auto it = actions.begin(); it != actions.end(); ++it) {
            if (!declared.contains(it.key())) { err(id, it.key(), QStringLiteral("no action of that name in the screen")); continue; }
            widget(id, it.key(), it.value().toObject(), {}, true);
        }
        // Coverage: every widget a person acts on, every custom widget and every action is bound, local or unsupported.
        for (auto it = nodes.begin(); it != nodes.end(); ++it) {
            const QJsonObject &n = it.value();
            const bool needs = n.value("interactive").toBool() || n.value("custom").toBool();
            if (!needs) continue;
            if (defaultName().match(it.key()).hasMatch()) err(id, it.key(), QStringLiteral("give this %1 a name of its own (Qt Creator's default name)").arg(n.value("class").toString()));
            if (!widgets.contains(it.key())) err(id, it.key(), QStringLiteral("%1 has no binding (bind it, or mark it \"local\" or \"unsupported\")").arg(n.value("class").toString()));
        }
        for (auto it = declared.begin(); it != declared.end(); ++it)
            if (!actions.contains(it.key())) err(id, it.key(), QStringLiteral("action has no binding (bind it, or mark it \"local\" or \"unsupported\")"));
    }

    const QList<Screen> &m_screens;
    const QHash<QString, QJsonObject> &m_bindings;
    const ProgramInfo &m_p;
    Messages *m_m;
    QHash<QString, QJsonObject> m_desc;
    QHash<QString, QHash<QString, QJsonObject>> m_nodes;
    QHash<QString, QStringList> m_includes, m_includedBy;
    QSet<QString> m_repeatNames, m_vars, m_names, m_reads, m_largeReads;
    QSet<QString> m_extraNames; // $row and $value while checking a cell editor
};

void collectSteps(const QJsonValue &v, AllowList *out)
{
    for (const auto &sv : v.toArray()) {
        const QJsonObject s = sv.toObject();
        if (s.contains("quick")) out->quick.insert(s.value("quick").toString());
        if (s.contains("submit")) out->tasks.insert(s.value("submit").toString());
        if (s.contains("command")) out->commands.insert(s.value("command").toString());
    }
}

void collectBinding(const QJsonObject &b, AllowList *out)
{
    for (const auto &r : b.value("reads").toObject()) out->quick.insert(r.toObject().value("quick").toString());
    for (const auto &r : b.value("roots").toArray()) out->roots.insert(r.toString());
    auto widgetSteps = [&](const QJsonObject &w) {
        for (const auto &e : w.value("on").toObject()) collectSteps(e, out);
        for (const auto &c : w.value("columns").toArray())
            for (const auto &e : c.toObject().value("editor").toObject().value("on").toObject()) collectSteps(e, out);
        for (const auto &c : w.value("context").toArray()) collectSteps(c.toObject().value("steps"), out);
        if (w.contains("task_form")) {
            const QJsonObject t = w.value("task_form").toObject();
            if (kindOf(t.value("task")) == ValueKind::Literal) out->tasks.insert(t.value("task").toString());
            for (const auto &x : t.value("tasks").toArray()) out->tasks.insert(x.toString());
        }
    };
    for (const auto &w : b.value("widgets").toObject()) widgetSteps(w.toObject());
    for (const auto &w : b.value("actions").toObject()) widgetSteps(w.toObject());
}

} // namespace

void checkBindings(const QList<Screen> &screens, const QHash<QString, QJsonObject> &bindings, const ProgramInfo &program, Messages *messages)
{
    Checker c(screens, bindings, program, messages);
    c.run();
}

QSet<QString> privateWidgets(const QJsonObject &bindings)
{
    QSet<QString> out;
    const QJsonObject w = bindings.value("widgets").toObject();
    for (auto it = w.begin(); it != w.end(); ++it)
        if (it.value().toObject().value("private").toBool()) out.insert(it.key());
    return out;
}

AllowList allowList(const QString &screen, const QHash<QString, QJsonObject> &descriptions, const QHash<QString, QJsonObject> &bindings)
{
    AllowList out;
    QSet<QString> seen;
    QStringList todo{screen};
    while (!todo.isEmpty()) {
        const QString s = todo.takeFirst();
        if (seen.contains(s)) continue;
        seen.insert(s);
        out.screens.insert(s);
        const QJsonObject b = bindings.value(s);
        collectBinding(b, &out);
        forEachNode(descriptions.value(s).value("root").toObject(), [&](const QJsonObject &n) {
            if (n.contains("include")) todo << n.value("include").toString();
        });
        for (const auto &w : b.value("widgets").toObject()) {
            const QJsonObject r = w.toObject().value("repeat").toObject();
            if (r.contains("screen")) todo << r.value("screen").toString();
        }
        // Screens opened from this one (dialogs, a Setup window) are separate screens with their own access.
    }
    return out;
}

}
