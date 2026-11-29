#include "nucleo/gui/ParameterForm.h"
#include "nucleo/gui/NucleoClient.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QJsonDocument>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <limits>

namespace nucleo::gui {

namespace {
QJsonValue prefValue(const QJsonObject &prefs, const QString &dotPath)
{
    QJsonValue v = prefs;
    for (const QString &part : dotPath.split(QLatin1Char('.'), Qt::SkipEmptyParts))
        v = v.toObject().value(part);
    return v;
}
QStringList lines(const QPlainTextEdit *e)
{
    QStringList out;
    for (const QString &l : e->toPlainText().split(QLatin1Char('\n')))
        if (!l.trimmed().isEmpty()) out << l.trimmed();
    return out;
}
}

ParameterForm::ParameterForm(QWidget *parent) : QWidget(parent)
{
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
}

ParameterForm::Field *ParameterForm::field(const QString &id)
{
    for (auto &f : m_fields) if (f.id == id) return &f;
    return nullptr;
}
const ParameterForm::Field *ParameterForm::field(const QString &id) const
{
    for (const auto &f : m_fields) if (f.id == id) return &f;
    return nullptr;
}

void ParameterForm::setTask(const QJsonObject &task, const QJsonArray &projectJobs, const QJsonObject &preferences, NucleoClient *client)
{
    m_loading = true;
    while (QLayoutItem *it = m_layout->takeAt(0)) { delete it->widget(); delete it; }
    m_fields.clear();
    m_problems.clear();
    m_jobs = projectJobs;
    m_prefs = preferences;
    m_client = client;

    // Groups in the order of the task JSON; parameters without a group go first.
    QHash<QString, QFormLayout *> forms;
    auto formFor = [&](const QString &groupId) -> QFormLayout * {
        if (forms.contains(groupId)) return forms.value(groupId);
        QString title;
        bool collapsed = false;
        for (const auto &g : task.value("groups").toArray())
            if (g.toObject().value("id").toString() == groupId) {
                title = g.toObject().value("title").toString();
                collapsed = g.toObject().value("collapsed").toBool();
            }
        auto *box = new QWidget(this);
        auto *v = new QVBoxLayout(box);
        v->setContentsMargins(0, 4, 0, 4);
        auto *body = new QWidget(box);
        auto *form = new QFormLayout(body);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        if (!groupId.isEmpty()) {
            auto *head = new QToolButton(box);
            head->setText(title.isEmpty() ? groupId : title);
            head->setCheckable(true);
            head->setChecked(!collapsed);
            head->setArrowType(collapsed ? Qt::RightArrow : Qt::DownArrow);
            head->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            head->setAutoRaise(true);
            connect(head, &QToolButton::toggled, body, [head, body](bool on) {
                body->setVisible(on);
                head->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
            });
            body->setVisible(!collapsed);
            v->addWidget(head);
        }
        v->addWidget(body);
        m_layout->addWidget(box);
        forms.insert(groupId, form);
        return form;
    };

    for (const auto &pv : task.value("params").toArray()) {
        Field f;
        f.spec = pv.toObject();
        f.id = f.spec.value("id").toString();
        f.type = f.spec.value("type").toString();
        QFormLayout *form = formFor(f.spec.value("group").toString());
        f.row = new QWidget(this);
        auto *v = new QVBoxLayout(f.row);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(1);
        f.editor = makeEditor(f);
        f.error = new QLabel(f.row);
        f.error->setProperty("class", "fieldError");
        f.error->setStyleSheet(QStringLiteral("color: #c53030;"));
        f.error->setWordWrap(true);
        f.error->hide();
        if (f.editor) {
            f.editor->setToolTip(f.spec.value("tooltip").toString());
            v->addWidget(f.editor);
        } else {
            m_problems << QStringLiteral("%1: unsupported parameter type '%2'").arg(f.id, f.type);
            f.error->setText(m_problems.last());
            f.error->show();
        }
        v->addWidget(f.error);
        QString label = f.spec.value("label").toString(f.id);
        if (f.spec.value("required").toBool()) label += QStringLiteral(" *");
        form->addRow(label, f.row);
        m_fields << f;
    }
    // Defaults: preferences first, then the task JSON default.
    for (auto &f : m_fields) {
        const QString pref = f.spec.value("default_from_prefs").toString();
        const QJsonValue pv = pref.isEmpty() ? QJsonValue() : prefValue(m_prefs, pref);
        setFieldValue(f, !pv.isUndefined() && !pv.isNull() ? pv : f.spec.value("default"));
    }
    m_layout->addStretch(1);
    m_loading = false;
    for (auto &f : m_fields)
        if (!f.spec.value("options_from").toObject().isEmpty()) refreshOptions(f);
    updateRules();
}

QWidget *ParameterForm::makeEditor(Field &f)
{
    const QJsonObject &s = f.spec;
    const QString &t = f.type;
    auto notify = [this] {
        if (m_loading) return;
        updateRules();
        // options_from arguments may name this field (${id}): ask again when they changed.
        for (auto &o : m_fields)
            if (!o.spec.value("options_from").toObject().isEmpty()) refreshOptions(o);
        emit changed();
    };
    if (t == QLatin1String("checkbox")) {
        auto *w = new QCheckBox(f.row);
        connect(w, &QCheckBox::toggled, this, notify);
        return w;
    }
    if (t == QLatin1String("integer")) {
        auto *w = new QSpinBox(f.row);
        // Range before value (CREMP set the value first and Qt's default range clipped it).
        w->setRange(s.contains("min") ? s.value("min").toInt() : std::numeric_limits<int>::min(),
                    s.contains("max") ? s.value("max").toInt() : std::numeric_limits<int>::max());
        connect(w, &QSpinBox::valueChanged, this, notify);
        return w;
    }
    if (t == QLatin1String("real")) {
        auto *w = new QDoubleSpinBox(f.row);
        w->setDecimals(s.value("decimals").toInt(3));
        w->setRange(s.contains("min") ? s.value("min").toDouble() : -1e12, s.contains("max") ? s.value("max").toDouble() : 1e12);
        connect(w, &QDoubleSpinBox::valueChanged, this, notify);
        return w;
    }
    if (t == QLatin1String("text")) {
        auto *w = new QLineEdit(f.row);
        connect(w, &QLineEdit::textChanged, this, notify);
        return w;
    }
    if (t == QLatin1String("combobox") || t == QLatin1String("job_picker")) {
        auto *w = new QComboBox(f.row);
        w->addItem(QStringLiteral("— none —"), QString());
        if (t == QLatin1String("combobox")) {
            for (const auto &o : s.value("options").toArray())
                w->addItem(o.toObject().value("label").toString(), o.toObject().value("value").toVariant());
        } else {
            QStringList types, states;
            for (const auto &x : s.value("job_types").toArray()) types << x.toString();
            for (const auto &x : s.value("status_filter").toArray()) states << x.toString();
            for (const auto &jv : m_jobs) {
                const QJsonObject j = jv.toObject();
                if (!types.isEmpty() && !types.contains(j.value("task").toString())) continue;
                if (!states.isEmpty() && !states.contains(j.value("state").toString())) continue;
                w->addItem(QStringLiteral("%1 — %2 (%3)").arg(j.value("job").toString(), j.value("title").toString(), j.value("state").toString()),
                           j.value("job").toString());
            }
        }
        connect(w, &QComboBox::currentIndexChanged, this, notify);
        return w;
    }
    if (t == QLatin1String("checklist")) {
        auto *w = new QListWidget(f.row);
        w->setMaximumHeight(120);
        for (const auto &o : s.value("options").toArray()) {
            auto *item = new QListWidgetItem(o.toObject().value("label").toString(), w);
            item->setData(Qt::UserRole, o.toObject().value("value").toVariant());
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Unchecked);
        }
        connect(w, &QListWidget::itemChanged, this, notify);
        return w;
    }
    if (t == QLatin1String("stringlist") || t == QLatin1String("folder_list")) {
        auto *w = new QPlainTextEdit(f.row);
        w->setPlaceholderText(t == QLatin1String("folder_list") ? tr("One folder per line") : tr("One value per line"));
        w->setMaximumHeight(90);
        connect(w, &QPlainTextEdit::textChanged, this, notify);
        return w;
    }
    if (t == QLatin1String("file") || t == QLatin1String("folder")) {
        auto *box = new QWidget(f.row);
        auto *h = new QHBoxLayout(box);
        h->setContentsMargins(0, 0, 0, 0);
        auto *edit = new QLineEdit(box);
        edit->setObjectName(QStringLiteral("path"));
        auto *browse = new QToolButton(box);
        browse->setText(QStringLiteral("…"));
        const bool folder = t == QLatin1String("folder");
        const QString filter = s.value("filter").toString();
        const QString startPref = s.value("dialog_start_dir_from_prefs").toString();
        connect(browse, &QToolButton::clicked, this, [this, edit, folder, filter, startPref] {
            const QString start = edit->text().isEmpty() && !startPref.isEmpty() ? prefValue(m_prefs, startPref).toString() : edit->text();
            const QString p = folder ? QFileDialog::getExistingDirectory(this, tr("Choose a folder"), start)
                                     : QFileDialog::getOpenFileName(this, tr("Choose a file"), start, filter.isEmpty() ? QString() : tr("Files (%1)").arg(filter));
            if (!p.isEmpty()) edit->setText(p);
        });
        connect(edit, &QLineEdit::textChanged, this, notify);
        h->addWidget(edit, 1);
        h->addWidget(browse);
        return box;
    }
    return nullptr;
}

void ParameterForm::setFieldValue(Field &f, const QJsonValue &v)
{
    if (!f.editor) return;
    const QString &t = f.type;
    if (t == QLatin1String("checkbox")) static_cast<QCheckBox *>(f.editor)->setChecked(v.toBool());
    else if (t == QLatin1String("integer")) static_cast<QSpinBox *>(f.editor)->setValue(v.toInt());
    else if (t == QLatin1String("real")) static_cast<QDoubleSpinBox *>(f.editor)->setValue(v.toDouble());
    else if (t == QLatin1String("text")) static_cast<QLineEdit *>(f.editor)->setText(v.toString());
    else if (t == QLatin1String("combobox") || t == QLatin1String("job_picker")) {
        auto *c = static_cast<QComboBox *>(f.editor);
        const int i = v.toString().isEmpty() ? 0 : c->findData(v.toString());
        c->setCurrentIndex(i < 0 ? 0 : i); // not offered: empty, never a substitute
        f.pending = i < 0 ? v : QJsonValue();
    } else if (t == QLatin1String("checklist")) {
        auto *l = static_cast<QListWidget *>(f.editor);
        QStringList on;
        for (const auto &x : v.toArray()) on << x.toString();
        int found = 0;
        for (int i = 0; i < l->count(); ++i) {
            const bool checked = on.contains(l->item(i)->data(Qt::UserRole).toString());
            found += checked ? 1 : 0;
            l->item(i)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        }
        // Values not offered (yet): kept for options_from, never replaced by others.
        f.pending = found < on.size() ? v : QJsonValue();
    } else if (t == QLatin1String("stringlist") || t == QLatin1String("folder_list")) {
        QStringList ls;
        for (const auto &x : v.toArray()) ls << x.toString();
        static_cast<QPlainTextEdit *>(f.editor)->setPlainText(ls.join(QLatin1Char('\n')));
    } else if (t == QLatin1String("file") || t == QLatin1String("folder")) {
        f.editor->findChild<QLineEdit *>(QStringLiteral("path"))->setText(v.toString());
    }
}

QJsonValue ParameterForm::fieldValue(const Field &f) const
{
    if (!f.editor) return {};
    const QString &t = f.type;
    if (t == QLatin1String("checkbox")) return static_cast<QCheckBox *>(f.editor)->isChecked();
    if (t == QLatin1String("integer")) return static_cast<QSpinBox *>(f.editor)->value();
    if (t == QLatin1String("real")) return static_cast<QDoubleSpinBox *>(f.editor)->value();
    if (t == QLatin1String("text")) {
        const QString s = static_cast<QLineEdit *>(f.editor)->text();
        return s.isEmpty() ? QJsonValue() : QJsonValue(s);
    }
    if (t == QLatin1String("combobox") || t == QLatin1String("job_picker")) {
        const QString s = static_cast<QComboBox *>(f.editor)->currentData().toString();
        return s.isEmpty() ? QJsonValue() : QJsonValue(s);
    }
    if (t == QLatin1String("checklist")) {
        QJsonArray a;
        auto *l = static_cast<QListWidget *>(f.editor);
        for (int i = 0; i < l->count(); ++i)
            if (l->item(i)->checkState() == Qt::Checked) a.append(l->item(i)->data(Qt::UserRole).toString());
        return a;
    }
    if (t == QLatin1String("stringlist") || t == QLatin1String("folder_list"))
        return QJsonArray::fromStringList(lines(static_cast<QPlainTextEdit *>(f.editor)));
    if (t == QLatin1String("file") || t == QLatin1String("folder")) {
        const QString s = f.editor->findChild<QLineEdit *>(QStringLiteral("path"))->text();
        return s.isEmpty() ? QJsonValue() : QJsonValue(s);
    }
    return {};
}

void ParameterForm::setValues(const QJsonObject &values)
{
    m_loading = true;
    for (auto &f : m_fields)
        if (values.contains(f.id)) setFieldValue(f, values.value(f.id));
    m_loading = false;
    for (auto &f : m_fields)
        if (!f.spec.value("options_from").toObject().isEmpty()) refreshOptions(f);
    updateRules();
}

QJsonObject ParameterForm::values() const
{
    QJsonObject out;
    for (const auto &f : m_fields) {
        if (f.row->isHidden()) continue; // hidden by visible_if
        const QJsonValue v = fieldValue(f);
        if (!v.isUndefined() && !v.isNull()) out.insert(f.id, v);
    }
    return out;
}

bool ParameterForm::ruleHolds(const QJsonObject &rule) const
{
    const Field *other = field(rule.value("param").toString());
    return other && fieldValue(*other) == rule.value("equals");
}

void ParameterForm::updateRules()
{
    for (auto &f : m_fields) {
        const QJsonObject vis = f.spec.value("visible_if").toObject();
        const QJsonObject en = f.spec.value("enabled_if").toObject();
        const bool visible = vis.isEmpty() || ruleHolds(vis);
        f.row->setHidden(!visible);
        if (auto *form = qobject_cast<QFormLayout *>(f.row->parentWidget() ? f.row->parentWidget()->layout() : nullptr))
            form->setRowVisible(f.row, visible);
        if (f.editor && !en.isEmpty()) f.editor->setEnabled(ruleHolds(en));
    }
}

void ParameterForm::refreshOptions(Field &f)
{
    const QJsonObject from = f.spec.value("options_from").toObject();
    if (!m_client || from.value("quick").toString().isEmpty() || !f.editor) return;
    QJsonObject args = from.value("args").toObject();
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (!it.value().isString()) continue;
        QString v = it.value().toString();
        for (const auto &o : m_fields) {
            const QJsonValue ov = fieldValue(o);
            v.replace(QStringLiteral("${%1}").arg(o.id), ov.isArray() ? QString::fromUtf8(QJsonDocument(ov.toArray()).toJson(QJsonDocument::Compact))
                                                                    : ov.toVariant().toString());
        }
        it.value() = v;
    }
    const QString key = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
    if (key == f.lastArgs) return;
    f.lastArgs = key;
    const QString id = f.id;
    QPointer<ParameterForm> self(this);
    m_client->quick(from.value("quick").toString(), args, [self, id, key](const QJsonObject &body, const QString &error, int) {
        if (!self) return;
        Field *f = self->field(id);
        if (!f || f->lastArgs != key) return; // an older answer
        if (!error.isEmpty()) { f->error->setText(error); f->error->show(); return; }
        f->error->hide();
        const QJsonArray options = body.value("options").toArray();
        self->m_loading = true;
        if (f->type == QLatin1String("checklist")) {
            auto *l = static_cast<QListWidget *>(f->editor);
            const QJsonValue keep = f->pending.isArray() ? f->pending : self->fieldValue(*f);
            l->clear();
            for (const auto &o : options) {
                auto *item = new QListWidgetItem(o.toObject().value("label").toString(), l);
                item->setData(Qt::UserRole, o.toObject().value("value").toVariant());
                item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                item->setCheckState(Qt::Unchecked);
            }
            self->setFieldValue(*f, keep);
        } else {
            auto *c = static_cast<QComboBox *>(f->editor);
            const QString keep = c->currentData().toString().isEmpty() ? f->pending.toString() : c->currentData().toString();
            c->clear();
            c->addItem(QStringLiteral("— none —"), QString());
            for (const auto &o : options)
                c->addItem(o.toObject().value("label").toString(), o.toObject().value("value").toVariant());
            const int i = keep.isEmpty() ? 0 : c->findData(keep);
            c->setCurrentIndex(i < 0 ? 0 : i);
        }
        self->m_loading = false;
        emit self->changed();
    }, m_project);
}

void ParameterForm::setErrors(const QJsonArray &errors)
{
    for (auto &f : m_fields) if (f.editor) f.error->hide();
    for (const auto &e : errors) {
        const QJsonObject o = e.toObject();
        if (Field *f = field(o.value("param").toString())) {
            f->error->setText(o.value("message").toString());
            f->error->show();
        }
    }
}

void ParameterForm::setReadOnly(bool ro)
{
    for (auto &f : m_fields)
        if (f.editor) f.editor->setEnabled(!ro);
}

}
