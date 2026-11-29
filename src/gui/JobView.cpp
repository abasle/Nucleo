#include "nucleo/gui/JobView.h"
#include "nucleo/gui/NucleoClient.h"
#include "nucleo/gui/ParameterForm.h"
#include "nucleo/gui/Theme.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace nucleo::gui {

namespace {
bool active(const QString &s)
{
    return s == QLatin1String("waiting") || s == QLatin1String("queued") || s == QLatin1String("running")
        || s == QLatin1String("paused") || s == QLatin1String("finishing");
}
}

JobView::JobView(NucleoClient *client, QWidget *parent) : QWidget(parent), m_client(client)
{
    auto *v = new QVBoxLayout(this);
    auto *top = new QHBoxLayout;
    m_header = new QLabel(this);
    m_header->setStyleSheet(QStringLiteral("font-size: large; font-weight: bold;"));
    m_stateChip = new QLabel(this);
    m_stateChip->setObjectName(QStringLiteral("stateChip"));
    top->addWidget(m_header, 1);
    top->addWidget(m_stateChip);
    v->addLayout(top);
    m_info = new QLabel(this);
    m_info->setWordWrap(true);
    m_info->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(m_info);
    m_error = new QLabel(this);
    m_error->setWordWrap(true);
    m_error->setStyleSheet(QStringLiteral("color: #c53030;"));
    v->addWidget(m_error);

    auto *bar = new QHBoxLayout;
    const QList<QPair<QString, QString>> actions{{"submit", tr("Submit")}, {"hold", tr("Hold")}, {"pause", tr("Pause")},
                                                 {"resume", tr("Resume")}, {"cancel", tr("Cancel")}, {"rerun", tr("Re-run")},
                                                 {"copy", tr("Copy")}, {"delete", tr("Delete")}};
    for (const auto &[name, label] : actions) {
        auto *b = new QPushButton(label, this);
        if (name == QLatin1String("submit")) b->setProperty("primary", true);
        connect(b, &QPushButton::clicked, this, [this, name] { action(name); });
        bar->addWidget(b);
        m_buttons.insert(name, b);
    }
    bar->addStretch(1);
    v->addLayout(bar);

    m_tabs = new QTabWidget(this);
    auto *paramsPage = new QWidget(m_tabs);
    auto *pv = new QVBoxLayout(paramsPage);
    auto *scroll = new QScrollArea(paramsPage);
    scroll->setWidgetResizable(true);
    m_form = new ParameterForm(scroll);
    scroll->setWidget(m_form);
    m_save = new QPushButton(tr("Save parameters"), paramsPage);
    connect(m_save, &QPushButton::clicked, this, [this] {
        m_client->patch(m_client->jobPath(m_folder, m_job), {{"params", m_form->values()}}, [this](const QJsonObject &body, const QString &err, int) {
            if (!err.isEmpty()) { m_form->setErrors(body.value("error").toObject().value("details").toObject().value("errors").toArray()); emit error(err); return; }
            m_form->setErrors({});
            emit changed();
        });
    });
    pv->addWidget(scroll, 1);
    pv->addWidget(m_save, 0, Qt::AlignRight);
    m_tabs->addTab(paramsPage, tr("Parameters"));
    for (const auto &[name, label] : QList<QPair<QString, QString>>{{"task", tr("Log")}, {"stdout", tr("Terminal")}, {"stderr", tr("Errors")}, {"debug", tr("Debug")}}) {
        auto *e = new QPlainTextEdit(m_tabs);
        e->setReadOnly(true);
        e->setLineWrapMode(QPlainTextEdit::NoWrap);
        e->setFont(QFont(QStringLiteral("monospace")));
        m_logs.insert(name, e);
        m_tabs->addTab(e, label);
    }
    m_events = new QTableWidget(0, 4, m_tabs);
    m_events->setHorizontalHeaderLabels({tr("Time"), tr("From"), tr("To"), tr("Cause")});
    m_events->horizontalHeader()->setStretchLastSection(true);
    m_events->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_events->verticalHeader()->hide();
    m_events->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tabs->addTab(m_events, tr("Events"));
    m_outputs = new QListWidget(m_tabs);
    connect(m_outputs, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        QDesktopServices::openUrl(m_client->fileUrl(m_client->jobPath(m_folder, m_job) + QStringLiteral("/files/") + item->text()));
    });
    m_tabs->addTab(m_outputs, tr("Outputs"));
    v->addWidget(m_tabs, 1);

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &JobView::refresh);
    clear();
}

void JobView::showTab(int index) { m_tabs->setCurrentIndex(index); }

void JobView::addTaskTab(const QString &task, const QString &title, JobTabFactory factory)
{
    m_tabSpecs.append({task, title, std::move(factory)});
}

void JobView::clear()
{
    m_timer->stop();
    m_job.clear();
    m_header->setText(tr("No job selected"));
    m_stateChip->clear();
    m_stateChip->setStyleSheet({});
    m_info->clear();
    m_error->clear();
    for (auto *b : std::as_const(m_buttons)) b->setEnabled(false);
    m_save->setEnabled(false);
    for (auto *e : std::as_const(m_logs)) e->clear();
    m_events->setRowCount(0);
    m_outputs->clear();
    for (JobTab *t : std::as_const(m_appTabs)) { m_tabs->removeTab(m_tabs->indexOf(t)); t->deleteLater(); }
    m_appTabs.clear();
}

void JobView::setJob(const QString &folder, const QString &job, const QJsonObject &task, const QJsonArray &projectJobs, const QJsonObject &prefs)
{
    clear();
    m_folder = folder;
    m_job = job;
    m_task = task;
    m_offsets.clear();
    m_paramsShown = false;
    m_form->setProject(folder);
    m_form->setTask(task, projectJobs, prefs, m_client);
    for (const QString &p : m_form->problems()) m_error->setText(m_error->text() + p + QLatin1Char('\n'));
    m_appTabsMade = false; // made from the job's own task name when it arrives (the task JSON may still be loading)
    refresh();
    m_timer->start(2000);
}

void JobView::refresh()
{
    if (m_job.isEmpty()) return;
    const QString job = m_job;
    m_client->get(m_client->jobPath(m_folder, m_job), [this, job](const QJsonObject &j, const QString &err, int) {
        if (job != m_job) return;
        if (!err.isEmpty()) { emit error(err); return; }
        showJob(j);
    });
    tailLogs();
    loadEvents();
}

void JobView::showJob(const QJsonObject &j)
{
    if (!m_appTabsMade) {
        m_appTabsMade = true;
        const QString taskName = j.value("task").toString();
        int at = 0;
        for (const TabSpec &ts : std::as_const(m_tabSpecs)) {
            if (ts.task != QLatin1String("*") && ts.task != taskName) continue;
            JobTab *t = ts.factory(m_client, m_tabs);
            if (!t) continue;
            m_tabs->insertTab(at++, t, ts.title);
            m_appTabs << t;
        }
        if (!m_appTabs.isEmpty()) m_tabs->setCurrentIndex(0);
    }
    for (JobTab *t : std::as_const(m_appTabs)) t->setJob(m_folder, j);
    const QString state = j.value("state").toString();
    const bool stateChanged = state != m_state;
    m_state = state;
    m_header->setText(QStringLiteral("%1 — %2").arg(j.value("job").toString(), j.value("title").toString()));
    m_stateChip->setText(state);
    m_stateChip->setStyleSheet(QStringLiteral("background: %1;").arg(Theme::stateColor(state).name()));
    const QJsonObject ex = j.value("execution").toObject();
    QString info = QStringLiteral("Task %1 · %2").arg(j.value("task").toString(), ex.value("mode").toString());
    if (!ex.value("slurm_job_id").toString().isEmpty())
        info += QStringLiteral(" · SLURM %1 (%2)").arg(ex.value("slurm_job_id").toString(), ex.value("slurm_state").toString());
    info += QStringLiteral(" · attempt %1").arg(j.value("attempt").toInt());
    info += QStringLiteral("\nCreated %1").arg(displayTime(j.value("created").toString()));
    if (!j.value("started").toString().isEmpty()) info += QStringLiteral(" · started %1").arg(displayTime(j.value("started").toString()));
    if (!j.value("ended").toString().isEmpty()) info += QStringLiteral(" · ended %1").arg(displayTime(j.value("ended").toString()));
    const QJsonObject progress = j.value("progress").toObject();
    if (active(state) && !progress.isEmpty())
        info += QStringLiteral("\n%1 (%2 %)").arg(progress.value("message").toString()).arg(int(progress.value("fraction").toDouble() * 100));
    m_info->setText(info);
    m_error->setText(j.value("error").toString());

    const bool draft = state == QLatin1String("draft"), local = ex.value("mode").toString() == QLatin1String("local");
    const bool terminal = state == QLatin1String("succeeded") || state == QLatin1String("failed") || state == QLatin1String("cancelled");
    m_buttons["submit"]->setEnabled(draft);
    m_buttons["hold"]->setEnabled(state == QLatin1String("waiting"));
    m_buttons["pause"]->setEnabled(local && state == QLatin1String("running"));
    m_buttons["resume"]->setEnabled(state == QLatin1String("paused"));
    m_buttons["cancel"]->setEnabled(draft || (active(state) && state != QLatin1String("finishing")));
    m_buttons["rerun"]->setEnabled(terminal);
    m_buttons["copy"]->setEnabled(true);
    m_buttons["delete"]->setEnabled(draft || terminal);
    m_save->setEnabled(draft);
    m_form->setReadOnly(!draft);
    if (!m_paramsShown) {
        m_paramsShown = true;
        m_client->get(m_client->jobPath(m_folder, m_job) + QStringLiteral("/files/params.json"), [this](const QJsonObject &p, const QString &, int) {
            m_form->setValues(p);
        });
    }
    if (stateChanged || terminal) loadOutputs();
    if (!active(state)) m_timer->setInterval(15000); else m_timer->setInterval(2000);
    if (stateChanged) emit changed();
}

void JobView::action(const QString &name)
{
    if (name == QLatin1String("delete")) {
        if (QMessageBox::question(this, tr("Delete job"), tr("Delete %1 and its folder? This cannot be undone.").arg(m_job)) != QMessageBox::Yes)
            return;
        m_client->del(m_client->jobPath(m_folder, m_job), [this](const QJsonObject &, const QString &err, int) {
            if (!err.isEmpty()) { emit error(err); return; }
            clear();
            emit changed();
        });
        return;
    }
    m_client->post(m_client->jobPath(m_folder, m_job) + QLatin1Char('/') + name, {}, [this, name](const QJsonObject &, const QString &err, int) {
        if (!err.isEmpty()) { emit error(err); return; }
        if (name == QLatin1String("rerun")) { m_offsets.clear(); for (auto *e : std::as_const(m_logs)) e->clear(); m_paramsShown = false; }
        refresh();
        emit changed();
    });
}

void JobView::tailLogs()
{
    for (auto it = m_logs.cbegin(); it != m_logs.cend(); ++it) {
        const QString name = it.key();
        const QString job = m_job;
        m_client->getText(m_client->jobPath(m_folder, m_job) + QStringLiteral("/logs/") + name, m_offsets.value(name),
                          [this, name, job](const QByteArray &data, qint64 next, const QString &err) {
            if (job != m_job || !err.isEmpty() || data.isEmpty()) return;
            QPlainTextEdit *e = m_logs.value(name);
            const bool atEnd = e->verticalScrollBar()->value() == e->verticalScrollBar()->maximum();
            e->moveCursor(QTextCursor::End);
            e->insertPlainText(QString::fromUtf8(data));
            if (atEnd) e->verticalScrollBar()->setValue(e->verticalScrollBar()->maximum());
            m_offsets[name] = next;
        });
    }
}

void JobView::loadEvents()
{
    m_client->get(m_client->jobPath(m_folder, m_job) + QStringLiteral("/events"), [this](const QJsonObject &body, const QString &err, int) {
        if (!err.isEmpty()) return;
        const QJsonArray ev = body.value("events").toArray();
        if (ev.size() == m_events->rowCount()) return;
        m_events->setRowCount(int(ev.size()));
        for (int i = 0; i < ev.size(); ++i) {
            const QJsonObject e = ev.at(i).toObject();
            const QStringList cells{QDateTime::fromString(e.value("time").toString(), Qt::ISODateWithMs).toLocalTime().toString(QStringLiteral("dd/MM/yyyy HH:mm:ss")), e.value("from").toString(), e.value("to").toString(),
                                    e.value("cause").toString() + QStringLiteral(" (") + e.value("by").toString() + QLatin1Char(')')};
            for (int c = 0; c < cells.size(); ++c) m_events->setItem(i, c, new QTableWidgetItem(cells.at(c)));
        }
    });
}

void JobView::loadOutputs()
{
    m_client->get(m_client->jobPath(m_folder, m_job) + QStringLiteral("/files/outputs.json"), [this](const QJsonObject &o, const QString &err, int) {
        m_outputs->clear();
        if (!err.isEmpty()) return;
        for (const auto &f : o.value("files").toArray()) m_outputs->addItem(f.toObject().value("path").toString());
    });
}

}
