// .ui (Qt Designer XML, ui4.xsd of Qt 6.11) -> screen description, format 1 (docs/ui-screens.md §2, §3).
#include "nucleo/core/UiScreens.h"
#include "nucleo/core/Version.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <functional>

namespace nucleo::screens {

namespace {

// A small element tree read with QXmlStreamReader (Qt Core only, no widget code runs).
struct El {
    QString name;
    QHash<QString, QString> attrs;
    QString text;
    QList<El> kids;
    const El *child(const char *n) const
    {
        for (const El &k : kids) if (k.name == QLatin1String(n)) return &k;
        return nullptr;
    }
    QList<const El *> children(const char *n) const
    {
        QList<const El *> out;
        for (const El &k : kids) if (k.name == QLatin1String(n)) out << &k;
        return out;
    }
    QString attr(const char *n) const { return attrs.value(QLatin1String(n)); }
};

bool readTree(QXmlStreamReader &r, El *el)
{
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement()) {
            El k;
            k.name = r.name().toString();
            for (const auto &a : r.attributes()) k.attrs.insert(a.name().toString(), a.value().toString());
            if (!readTree(r, &k)) return false;
            el->kids << k;
        } else if (r.isCharacters() && !r.isWhitespace()) {
            el->text += r.text();
        } else if (r.isEndElement()) {
            return true;
        }
    }
    return !r.hasError();
}

// The classes format 1 draws (§3.4), and the ones that hold others.
const QSet<QString> &knownClasses()
{
    static const QSet<QString> s{
        "QWidget", "QFrame", "Line", "QLabel", "QPushButton", "QToolButton", "QCheckBox", "QRadioButton", "QCommandLinkButton",
        "QLineEdit", "QPlainTextEdit", "QTextEdit", "QTextBrowser", "QSpinBox", "QDoubleSpinBox", "QComboBox", "QFontComboBox",
        "QSlider", "QScrollBar", "QDial", "QDateEdit", "QTimeEdit", "QDateTimeEdit", "QProgressBar", "QLCDNumber", "QDialogButtonBox",
        "QGroupBox", "QTabWidget", "QStackedWidget", "QToolBox", "QSplitter", "QScrollArea",
        "QTableView", "QTableWidget", "QTreeView", "QTreeWidget", "QListView", "QListWidget", "QColumnView", "QUndoView",
        "QMainWindow", "QDialog", "QMenuBar", "QMenu", "QToolBar", "QStatusBar", "QDockWidget"};
    return s;
}

// Widgets a person acts on: each needs a binding (§4.8). QGroupBox only when checkable; text views only when editable.
bool interactive(const QString &cls, const QJsonObject &props)
{
    static const QSet<QString> always{"QPushButton", "QToolButton", "QCheckBox", "QRadioButton", "QCommandLinkButton", "QLineEdit",
                                      "QSpinBox", "QDoubleSpinBox", "QComboBox", "QFontComboBox", "QSlider", "QScrollBar", "QDial",
                                      "QDateEdit", "QTimeEdit", "QDateTimeEdit", "QDialogButtonBox", "QTableView", "QTableWidget",
                                      "QTreeView", "QTreeWidget", "QListView", "QListWidget", "QColumnView"};
    if (always.contains(cls)) return true;
    if (cls == QLatin1String("QGroupBox")) return props.value("checkable").toBool();
    if (cls == QLatin1String("QPlainTextEdit") || cls == QLatin1String("QTextEdit")) return !props.value("readOnly").toBool();
    return false;
}

// Properties kept per widget (§3.3); everything else, styling above all, is dropped (the user's rule, 03/12/2026).
const QSet<QString> &keptProps()
{
    static const QSet<QString> s{"text", "title", "windowTitle", "toolTip", "statusTip", "whatsThis", "placeholderText", "enabled",
                                 "checkable", "checked", "readOnly", "maxLength", "inputMask", "echoMode", "minimum", "maximum",
                                 "singleStep", "decimals", "suffix", "prefix", "value", "currentIndex", "orientation", "wordWrap",
                                 "alignment", "frameShape", "pixmap", "icon", "iconSize", "editable", "flat", "sortingEnabled",
                                 "selectionMode", "selectionBehavior", "textVisible", "format", "tabPosition", "documentMode",
                                 "headerHidden", "rootIsDecorated", "modal", "shortcut", "autoExclusive", "openExternalLinks",
                                 "standardButtons", "buddy", "widgetResizable", "invertedAppearance", "tristate"};
    return s;
}

QString stripScope(QString e)
{
    const qsizetype i = e.lastIndexOf(QLatin1String("::"));
    return i >= 0 ? e.mid(i + 2) : e;
}

class Converter {
public:
    Converter(const QString &file, const ConvertOptions &o, Screen *s, Messages *m) : m_file(file), m_opt(o), m_screen(s), m_msg(m) {}

    bool run(const El &ui)
    {
        const El *top = ui.child("widget");
        if (!top) return error(QString(), QStringLiteral("no top-level widget"));
        m_screen->id = QFileInfo(m_file).completeBaseName();
        m_screen->formClass = ui.child("class") ? ui.child("class")->text.trimmed() : QString();
        for (const El *cw : childrenOf(ui, "customwidgets", "customwidget")) {
            const QString cls = cw->child("class") ? cw->child("class")->text.trimmed() : QString();
            m_custom.insert(cls, QJsonObject{{"header", cw->child("header") ? cw->child("header")->text.trimmed() : QString()},
                                             {"extends", cw->child("extends") ? cw->child("extends")->text.trimmed() : QString()}});
        }
        for (const El *a : top->children("action")) actionOf(*a);
        for (const El *g : top->children("actiongroup"))
            for (const El *a : g->children("action")) actionOf(*a);
        const QString topClass = top->attr("class");
        const QString top_ = topClass == QLatin1String("QMainWindow") ? QStringLiteral("window")
                             : (topClass == QLatin1String("QDialog") || m_custom.value(topClass).value("extends").toString() == QLatin1String("QDialog"))
                                 ? QStringLiteral("dialog") : QStringLiteral("panel");
        QJsonObject d{{"format", kFormat}, {"kind", "screen"}, {"app", m_opt.app}, {"screen", m_screen->id},
                      {"program", QJsonObject{{"name", m_opt.app}, {"version", m_opt.programVersion}}},
                      {"source", QJsonObject{{"file", QFileInfo(m_file).fileName()}}},
                      {"converter", QStringLiteral("nucleo-uic %1").arg(QStringLiteral(NUCLEO_VERSION))},
                      {"top", top_}, {"form_class", m_screen->formClass}};
        QJsonObject topProps = propsOf(*top, topClass);
        d.insert("title", topProps.value("windowTitle").toString());
        if (topClass == QLatin1String("QMainWindow")) {
            QJsonArray toolbars;
            for (const El *w : top->children("widget")) {
                const QString cls = w->attr("class");
                if (cls == QLatin1String("QMenuBar")) d.insert("menubar", menuBar(*w));
                else if (cls == QLatin1String("QStatusBar")) d.insert("statusbar", QJsonObject{{"name", w->attr("name")}});
                else if (cls == QLatin1String("QToolBar")) toolbars.append(QJsonObject{{"name", w->attr("name")}, {"items", addActions(*w)}});
                else if (cls == QLatin1String("QDockWidget")) warn(w->attr("name"), QStringLiteral("a dock widget is drawn as a panel"));
                else if (w->attr("name") == QLatin1String("centralwidget") || cls == QLatin1String("QWidget") || m_custom.contains(cls))
                    d.insert("root", node(*w, false));
            }
            if (!toolbars.isEmpty()) d.insert("toolbars", toolbars);
            if (!d.contains("root")) return error(top->attr("name"), QStringLiteral("a main window with no central widget"));
        } else {
            d.insert("root", node(*top, false));
        }
        if (!m_actions.isEmpty()) d.insert("actions", m_actions);
        QJsonArray tabs;
        for (const El *t : childrenOf(ui, "tabstops", "tabstop")) tabs.append(t->text.trimmed());
        if (!tabs.isEmpty()) d.insert("tab_order", tabs);
        if (!m_groups.isEmpty()) d.insert("button_groups", m_groups);
        QJsonObject custom;
        for (auto it = m_custom.begin(); it != m_custom.end(); ++it) custom.insert(it.key(), it.value());
        if (!custom.isEmpty()) d.insert("custom_classes", custom);
        if (const El *c = ui.child("connections"); c && !c->kids.isEmpty())
            warn(QString(), QStringLiteral("%1 connection(s) in <connections>: behaviour belongs in the bindings").arg(c->kids.size()));
        m_screen->description = d;
        return m_msg->errors.size() == m_errorsAtStart;
    }

    int m_errorsAtStart = 0;

private:
    QList<const El *> childrenOf(const El &el, const char *outer, const char *inner)
    {
        const El *o = el.child(outer);
        return o ? o->children(inner) : QList<const El *>();
    }
    bool error(const QString &widget, const QString &what)
    {
        m_msg->errors << QStringLiteral("%1%2: %3").arg(m_file, widget.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(widget), what);
        return false;
    }
    void warn(const QString &widget, const QString &what)
    {
        m_msg->warnings << QStringLiteral("%1%2: %3").arg(m_file, widget.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(widget), what);
    }

    // A credential written into a .ui (§2): a long run of letters and digits with both, or any text on a widget
    // named like a secret. The message names the widget, never the value.
    void scanSecret(const QString &widget, const QString &where, const QString &value)
    {
        if (value.isEmpty() || m_opt.privateWidgets.contains(widget)) return;
        static const QRegularExpression run(QStringLiteral("[A-Za-z0-9]{20,}"));
        static const QRegularExpression secretName(QStringLiteral("token|key|secret|password|passwd"), QRegularExpression::CaseInsensitiveOption);
        bool looks = secretName.match(widget).hasMatch();
        for (auto it = run.globalMatch(value); it.hasNext() && !looks;) {
            const QString m = it.next().captured();
            looks = m.contains(QRegularExpression(QStringLiteral("[0-9]"))) && m.contains(QRegularExpression(QStringLiteral("[A-Za-z]")));
        }
        if (looks) error(widget, QStringLiteral("%1 looks like a credential: remove it from the .ui or mark the widget \"private\" in its bindings").arg(where));
    }

    QJsonValue icon(const El &iconset)
    {
        if (!iconset.attr("theme").isEmpty()) return QStringLiteral("theme:") + iconset.attr("theme");
        QString res = iconset.child("normaloff") ? iconset.child("normaloff")->text.trimmed() : iconset.text.trimmed();
        if (res.isEmpty()) return QJsonValue();
        const QString file = m_opt.resources.value(res);
        if (file.isEmpty()) {
            warn(QString(), QStringLiteral("icon %1 is not in the given .qrc files: left out").arg(res));
            return QJsonValue();
        }
        const QString name = QStringLiteral("icons/") + QFileInfo(file).fileName();
        m_screen->icons.insert(name, file);
        return name;
    }

    QJsonValue value(const El &p)
    {
        if (p.kids.isEmpty()) return QJsonValue();
        const El &v = p.kids.first();
        const QString t = v.name;
        if (t == QLatin1String("string") || t == QLatin1String("cstring")) return v.text;
        if (t == QLatin1String("number") || t == QLatin1String("longlong") || t == QLatin1String("uint") || t == QLatin1String("ulonglong"))
            return v.text.trimmed().toLongLong();
        if (t == QLatin1String("double") || t == QLatin1String("float")) return v.text.trimmed().toDouble();
        if (t == QLatin1String("bool")) return v.text.trimmed() == QLatin1String("true");
        if (t == QLatin1String("enum")) return stripScope(v.text.trimmed());
        if (t == QLatin1String("set")) {
            QJsonArray a;
            for (const QString &x : v.text.split(QLatin1Char('|'), Qt::SkipEmptyParts)) a.append(stripScope(x.trimmed()));
            return a;
        }
        if (t == QLatin1String("size")) return QJsonArray{v.child("width") ? v.child("width")->text.toInt() : 0, v.child("height") ? v.child("height")->text.toInt() : 0};
        if (t == QLatin1String("rect"))
            return QJsonArray{v.child("x") ? v.child("x")->text.toInt() : 0, v.child("y") ? v.child("y")->text.toInt() : 0,
                              v.child("width") ? v.child("width")->text.toInt() : 0, v.child("height") ? v.child("height")->text.toInt() : 0};
        if (t == QLatin1String("iconset") || t == QLatin1String("pixmap")) return icon(v);
        if (t == QLatin1String("stringlist")) {
            QJsonArray a;
            for (const El *s : v.children("string")) a.append(s->text);
            return a;
        }
        if (t == QLatin1String("date") || t == QLatin1String("datetime") || t == QLatin1String("time")) return QJsonValue(); // display follows MFF's rule
        return QJsonValue(); // font, palette, color, brush, cursor, locale...: styling or not drawn
    }

    QJsonObject propsOf(const El &w, const QString &cls)
    {
        QJsonObject props;
        for (const El *p : w.children("property")) {
            const QString n = p->attr("name");
            if (!keptProps().contains(n)) continue;
            const QJsonValue v = value(*p);
            if (v.isNull() || v.isUndefined()) continue;
            if (v.isString() && (n == QLatin1String("text") || n == QLatin1String("toolTip") || n == QLatin1String("placeholderText")
                                 || n == QLatin1String("whatsThis") || n == QLatin1String("statusTip") || n == QLatin1String("title"))) {
                if (m_opt.privateWidgets.contains(w.attr("name"))) continue;
                scanSecret(w.attr("name"), n, v.toString());
            }
            props.insert(n, v);
        }
        Q_UNUSED(cls)
        return props;
    }

    QJsonObject sizeOf(const El &w)
    {
        QJsonObject s;
        for (const El *p : w.children("property")) {
            const QString n = p->attr("name");
            if (n == QLatin1String("minimumSize")) s.insert("min", value(*p));
            else if (n == QLatin1String("maximumSize")) {
                const QJsonArray a = value(*p).toArray();
                if (a.size() == 2 && (a[0].toInt() < 16777215 || a[1].toInt() < 16777215))
                    s.insert("max", QJsonArray{a[0].toInt() < 16777215 ? a[0] : QJsonValue(), a[1].toInt() < 16777215 ? a[1] : QJsonValue()});
            } else if (n == QLatin1String("sizePolicy") && p->child("sizepolicy")) {
                const El *sp = p->child("sizepolicy");
                s.insert("policy", QJsonArray{sp->attr("hsizetype"), sp->attr("vsizetype")});
                s.insert("stretch", QJsonArray{sp->child("horstretch") ? sp->child("horstretch")->text.toInt() : 0,
                                               sp->child("verstretch") ? sp->child("verstretch")->text.toInt() : 0});
            }
        }
        return s;
    }

    QJsonArray itemTexts(const El &w)
    {
        QJsonArray items;
        for (const El *i : w.children("item")) {
            for (const El *p : i->children("property"))
                if (p->attr("name") == QLatin1String("text")) {
                    const QString t = value(*p).toString();
                    scanSecret(w.attr("name"), QStringLiteral("an item"), t);
                    items.append(t);
                }
        }
        return items;
    }

    QJsonArray headerTexts(const El &w, const char *what)
    {
        QJsonArray out;
        for (const El *c : w.children(what))
            for (const El *p : c->children("property"))
                if (p->attr("name") == QLatin1String("text")) out.append(value(*p).toString());
        return out;
    }

    QJsonValue attribute(const El &w, const char *name)
    {
        for (const El *a : w.children("attribute"))
            if (a->attr("name") == QLatin1String(name) && !a->kids.isEmpty()) return value(*a);
        return QJsonValue();
    }

    QJsonObject spacer(const El &s)
    {
        QJsonObject o{{"name", s.attr("name")}};
        for (const El *p : s.children("property")) {
            const QString n = p->attr("name");
            if (n == QLatin1String("orientation")) o.insert("orientation", value(*p).toString() == QLatin1String("Vertical") ? "vertical" : "horizontal");
            else if (n == QLatin1String("sizeType")) o.insert("policy", value(*p));
            else if (n == QLatin1String("sizeHint")) o.insert("size", value(*p));
        }
        return o;
    }

    QJsonObject layout(const El &l)
    {
        static const QHash<QString, QString> kinds{{"QVBoxLayout", "vbox"}, {"QHBoxLayout", "hbox"}, {"QGridLayout", "grid"}, {"QFormLayout", "form"}};
        QJsonObject o{{"kind", kinds.value(l.attr("class"), QStringLiteral("vbox"))}};
        if (!kinds.contains(l.attr("class"))) error(l.attr("name"), QStringLiteral("layout class %1 is not drawn (format 1: QVBoxLayout, QHBoxLayout, QGridLayout, QFormLayout)").arg(l.attr("class")));
        QJsonArray margins{QJsonValue(), QJsonValue(), QJsonValue(), QJsonValue()};
        bool anyMargin = false;
        QJsonValue spacing;
        QJsonArray spacing2{QJsonValue(), QJsonValue()};
        for (const El *p : l.children("property")) {
            const QString n = p->attr("name");
            const int idx = n == QLatin1String("leftMargin") ? 0 : n == QLatin1String("topMargin") ? 1 : n == QLatin1String("rightMargin") ? 2 : n == QLatin1String("bottomMargin") ? 3 : -1;
            if (idx >= 0) { margins[idx] = value(*p); anyMargin = true; }
            else if (n == QLatin1String("spacing")) spacing = value(*p);
            else if (n == QLatin1String("horizontalSpacing")) spacing2[0] = value(*p);
            else if (n == QLatin1String("verticalSpacing")) spacing2[1] = value(*p);
        }
        if (anyMargin) o.insert("margins", margins);
        if (!spacing.isNull()) o.insert("spacing", spacing);
        else if (!spacing2[0].isNull() || !spacing2[1].isNull()) o.insert("spacing", spacing2);
        auto ints = [](const QString &csv) { QJsonArray a; for (const QString &x : csv.split(QLatin1Char(','), Qt::SkipEmptyParts)) a.append(x.trimmed().toInt()); return a; };
        const bool box = o.value("kind").toString() == QLatin1String("vbox") || o.value("kind").toString() == QLatin1String("hbox");
        const QJsonArray boxStretch = ints(l.attr("stretch"));
        if (!l.attr("rowstretch").isEmpty() || !l.attr("columnstretch").isEmpty())
            o.insert("stretch", QJsonObject{{"rows", ints(l.attr("rowstretch"))}, {"cols", ints(l.attr("columnstretch"))}});
        const bool form = o.value("kind").toString() == QLatin1String("form");
        QJsonArray items;
        int i = 0;
        for (const El *it : l.children("item")) {
            QJsonObject item;
            if (const El *w = it->child("widget")) item.insert("node", node(*w, false));
            else if (const El *sub = it->child("layout")) item.insert("layout", layout(*sub));
            else if (const El *sp = it->child("spacer")) item.insert("spacer", spacer(*sp));
            else continue;
            if (!it->attr("row").isEmpty()) item.insert("row", it->attr("row").toInt());
            if (!it->attr("column").isEmpty()) item.insert("col", it->attr("column").toInt());
            if (!it->attr("rowspan").isEmpty()) item.insert("row_span", it->attr("rowspan").toInt());
            if (!it->attr("colspan").isEmpty()) item.insert("col_span", it->attr("colspan").toInt());
            if (!it->attr("alignment").isEmpty()) {
                QStringList al;
                for (const QString &x : it->attr("alignment").split(QLatin1Char('|'))) al << stripScope(x.trimmed()).remove(QLatin1String("Align")).toLower();
                item.insert("align", al.join(QLatin1Char('|')));
            }
            if (box && i < boxStretch.size() && boxStretch.at(i).toInt() != 0) item.insert("stretch", boxStretch.at(i));
            if (form) item.insert("role", it->attr("colspan").toInt() == 2 ? "spanning" : it->attr("column").toInt() == 0 ? "label" : "field");
            items.append(item);
            ++i;
        }
        o.insert("items", items);
        return o;
    }

    QJsonObject node(const El &w, bool absolute)
    {
        const QString cls = w.attr("class"), name = w.attr("name");
        QJsonObject n{{"name", name}, {"class", cls}};
        if (!knownClasses().contains(cls) && !m_custom.contains(cls))
            error(name, QStringLiteral("class %1 is not drawn by format 1 and is not a declared custom widget").arg(cls));
        const QJsonObject props = propsOf(w, cls);
        if (!props.isEmpty()) n.insert("props", props);
        const QJsonObject size = sizeOf(w);
        if (!size.isEmpty()) n.insert("size", size);
        if (absolute) {
            for (const El *p : w.children("property"))
                if (p->attr("name") == QLatin1String("geometry")) n.insert("geometry", value(*p));
        }
        if (interactive(cls, props)) n.insert("interactive", true);
        if (m_custom.contains(cls)) n.insert("custom", true);
        if (const QJsonValue g = attribute(w, "buttonGroup"); g.isString()) {
            QJsonArray members = m_groups.value(g.toString()).toArray();
            members.append(name);
            m_groups.insert(g.toString(), members);
        }
        if (cls == QLatin1String("QComboBox") || cls == QLatin1String("QListWidget") || cls == QLatin1String("QFontComboBox")) {
            if (m_opt.privateWidgets.contains(name)) n.insert("items_private", true);
            else if (const QJsonArray items = itemTexts(w); !items.isEmpty()) n.insert("items", items);
        }
        if (cls == QLatin1String("QTableWidget") || cls == QLatin1String("QTreeWidget")) {
            if (const QJsonArray c = headerTexts(w, "column"); !c.isEmpty()) n.insert("columns", c);
            if (const QJsonArray r = headerTexts(w, "row"); !r.isEmpty()) n.insert("rows", r);
        }
        // Containers.
        const QList<const El *> kids = w.children("widget");
        if (cls == QLatin1String("QTabWidget") || cls == QLatin1String("QStackedWidget") || cls == QLatin1String("QToolBox")) {
            QJsonArray pages;
            for (const El *k : kids) {
                QJsonObject page{{"node", node(*k, false)}};
                const QJsonValue t = attribute(*k, cls == QLatin1String("QToolBox") ? "label" : "title");
                if (t.isString()) page.insert("title", t);
                if (const QJsonValue ic = attribute(*k, "icon"); !ic.isNull()) page.insert("icon", ic);
                pages.append(page);
            }
            n.insert("pages", pages);
            return n;
        }
        if (cls == QLatin1String("QSplitter")) {
            QJsonArray children;
            for (const El *k : kids) children.append(node(*k, false));
            n.insert("split", QJsonObject{{"orientation", props.value("orientation").toString() == QLatin1String("Vertical") ? "vertical" : "horizontal"},
                                          {"children", children}});
            return n;
        }
        if (cls == QLatin1String("QScrollArea")) {
            if (!kids.isEmpty()) n.insert("child", node(*kids.first(), false));
            return n;
        }
        if (const El *l = w.child("layout")) {
            n.insert("layout", layout(*l));
        } else if (!kids.isEmpty()) {
            // No layout: the children keep their geometry (§3.1); the check warns.
            QJsonObject geom;
            for (const El *p : w.children("property"))
                if (p->attr("name") == QLatin1String("geometry")) {
                    const QJsonArray g = value(*p).toArray();
                    if (g.size() == 4) geom.insert("size", QJsonArray{g.at(2), g.at(3)});
                }
            QJsonArray items;
            for (const El *k : kids) {
                const QString kc = k->attr("class");
                if (kc == QLatin1String("QMenuBar") || kc == QLatin1String("QStatusBar") || kc == QLatin1String("QToolBar")) continue;
                items.append(QJsonObject{{"node", node(*k, true)}});
            }
            if (!items.isEmpty()) {
                QJsonObject abs{{"kind", "absolute"}, {"items", items}};
                if (geom.contains("size")) abs.insert("size", geom.value("size"));
                n.insert("layout", abs);
                warn(name, QStringLiteral("no layout: its children are placed by geometry and are drawn scaled (§3.1)"));
            }
        }
        return n;
    }

    QJsonArray addActions(const El &w)
    {
        QJsonArray items;
        for (const El *a : w.children("addaction")) {
            const QString n = a->attr("name");
            items.append(n == QLatin1String("separator") ? QStringLiteral("-") : n);
        }
        return items;
    }

    QJsonArray menuBar(const El &bar)
    {
        QHash<QString, QJsonObject> menus;
        std::function<void(const El &)> collect = [&](const El &w) {
            for (const El *m : w.children("widget"))
                if (m->attr("class") == QLatin1String("QMenu")) {
                    QJsonObject menu{{"name", m->attr("name")}, {"items", addActions(*m)}};
                    for (const El *p : m->children("property"))
                        if (p->attr("name") == QLatin1String("title")) menu.insert("title", value(*p));
                    menus.insert(m->attr("name"), menu);
                    collect(*m);
                }
        };
        collect(bar);
        QJsonArray out;
        // Top-level menus in the bar's order; a submenu stays an item of its parent, described in "submenus".
        for (const El *a : bar.children("addaction")) {
            QJsonObject m = menus.value(a->attr("name"));
            if (m.isEmpty()) continue;
            QJsonObject subs;
            std::function<void(const QJsonObject &)> nest = [&](const QJsonObject &menu) {
                for (const auto &it : menu.value("items").toArray())
                    if (menus.contains(it.toString())) { subs.insert(it.toString(), menus.value(it.toString())); nest(menus.value(it.toString())); }
            };
            nest(m);
            if (!subs.isEmpty()) m.insert("submenus", subs);
            out.append(m);
        }
        return out;
    }

    void actionOf(const El &a)
    {
        QJsonObject o;
        for (const El *p : a.children("property")) {
            const QString n = p->attr("name");
            if (n == QLatin1String("text") || n == QLatin1String("shortcut") || n == QLatin1String("checkable") || n == QLatin1String("checked")
                || n == QLatin1String("toolTip") || n == QLatin1String("icon") || n == QLatin1String("enabled")) {
                const QJsonValue v = value(*p);
                if (!v.isNull()) o.insert(n, v);
            }
        }
        m_actions.insert(a.attr("name"), o);
    }

    QString m_file;
    const ConvertOptions &m_opt;
    Screen *m_screen;
    Messages *m_msg;
    QHash<QString, QJsonObject> m_custom;
    QJsonObject m_actions;
    QJsonObject m_groups;
};

void walkNodes(QJsonObject &n, const std::function<void(QJsonObject &)> &f)
{
    f(n);
    auto walkArray = [&](const char *key, const char *inner) {
        if (!n.contains(QLatin1String(key))) return;
        QJsonArray a = n.value(QLatin1String(key)).toArray();
        for (qsizetype i = 0; i < a.size(); ++i) {
            QJsonObject item = a.at(i).toObject();
            if (inner) {
                if (item.contains(QLatin1String(inner))) {
                    QJsonObject c = item.value(QLatin1String(inner)).toObject();
                    walkNodes(c, f);
                    item.insert(QLatin1String(inner), c);
                }
            } else {
                walkNodes(item, f);
            }
            a.replace(i, item);
        }
        n.insert(QLatin1String(key), a);
    };
    walkArray("pages", "node");
    if (n.contains("split")) {
        QJsonObject s = n.value("split").toObject();
        QJsonArray c = s.value("children").toArray();
        for (qsizetype i = 0; i < c.size(); ++i) { QJsonObject x = c.at(i).toObject(); walkNodes(x, f); c.replace(i, x); }
        s.insert("children", c);
        n.insert("split", s);
    }
    if (n.contains("child")) { QJsonObject c = n.value("child").toObject(); walkNodes(c, f); n.insert("child", c); }
    if (n.contains("layout")) {
        std::function<QJsonObject(QJsonObject)> walkLayout = [&](QJsonObject l) {
            QJsonArray items = l.value("items").toArray();
            for (qsizetype i = 0; i < items.size(); ++i) {
                QJsonObject it = items.at(i).toObject();
                if (it.contains("node")) { QJsonObject c = it.value("node").toObject(); walkNodes(c, f); it.insert("node", c); }
                if (it.contains("layout")) it.insert("layout", walkLayout(it.value("layout").toObject()));
                items.replace(i, it);
            }
            l.insert("items", items);
            return l;
        };
        n.insert("layout", walkLayout(n.value("layout").toObject()));
    }
}

} // namespace

bool convertUi(const QByteArray &xml, const QString &fileName, const ConvertOptions &options, Screen *out, Messages *messages)
{
    QXmlStreamReader r(xml);
    El doc;
    if (!readTree(r, &doc) || r.hasError()) {
        messages->errors << QStringLiteral("%1: not a readable .ui file: %2 (line %3)").arg(fileName, r.errorString()).arg(r.lineNumber());
        return false;
    }
    const El *ui = doc.child("ui");
    if (!ui) {
        messages->errors << QStringLiteral("%1: no <ui> element").arg(fileName);
        return false;
    }
    Converter c(fileName, options, out, messages);
    c.m_errorsAtStart = int(messages->errors.size());
    return c.run(*ui);
}

void resolveIncludes(QList<Screen> &screens, Messages *messages)
{
    QHash<QString, QString> byClass; // form class -> screen id
    for (const Screen &s : std::as_const(screens))
        if (!s.formClass.isEmpty()) byClass.insert(s.formClass, s.id);
    QHash<QString, QStringList> includes;
    for (Screen &s : screens) {
        QJsonObject root = s.description.value("root").toObject();
        walkNodes(root, [&](QJsonObject &n) {
            const QString cls = n.value("class").toString();
            if (n.value("custom").toBool() && byClass.contains(cls) && byClass.value(cls) != s.id) {
                n.insert("include", byClass.value(cls));
                n.remove("custom");
                n.remove("interactive");
                includes[s.id] << byClass.value(cls);
            }
        });
        s.description.insert("root", root);
        // A screen that is the root form of a custom class is not itself a custom node.
    }
    // Cycles.
    for (const Screen &s : std::as_const(screens)) {
        QStringList path{s.id};
        std::function<bool(const QString &)> visit = [&](const QString &id) {
            for (const QString &inc : includes.value(id)) {
                if (path.contains(inc)) {
                    messages->errors << QStringLiteral("include cycle: %1 -> %2").arg(path.join(QStringLiteral(" -> ")), inc);
                    return false;
                }
                path << inc;
                if (!visit(inc)) return false;
                path.removeLast();
            }
            return true;
        };
        if (!visit(s.id)) break;
    }
}

bool readQrc(const QString &qrcFile, QHash<QString, QString> *resources, QString *error)
{
    QFile f(qrcFile);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot read %1").arg(qrcFile);
        return false;
    }
    QXmlStreamReader r(&f);
    El doc;
    if (!readTree(r, &doc)) {
        if (error) *error = QStringLiteral("%1: %2").arg(qrcFile, r.errorString());
        return false;
    }
    const QDir dir = QFileInfo(qrcFile).absoluteDir();
    const El *rcc = doc.child("RCC");
    if (!rcc) return true;
    for (const El *q : rcc->children("qresource")) {
        QString prefix = q->attr("prefix");
        if (!prefix.startsWith(QLatin1Char('/'))) prefix.prepend(QLatin1Char('/'));
        if (!prefix.endsWith(QLatin1Char('/'))) prefix += QLatin1Char('/');
        for (const El *file : q->children("file")) {
            const QString path = file->text.trimmed();
            const QString alias = file->attr("alias").isEmpty() ? path : file->attr("alias");
            resources->insert(QLatin1Char(':') + prefix + alias, dir.absoluteFilePath(path));
        }
    }
    return true;
}

}
