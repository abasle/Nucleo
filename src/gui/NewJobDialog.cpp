#include "nucleo/gui/NewJobDialog.h"
#include "nucleo/gui/NucleoClient.h"
#include "nucleo/gui/ParameterForm.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

namespace nucleo::gui {

NewJobDialog::NewJobDialog(NucleoClient *client, const QString &folder, const QHash<QString, QJsonObject> &tasks,
                           const QJsonArray &projectJobs, const QJsonObject &prefs, QWidget *parent)
    : QDialog(parent), m_client(client), m_folder(folder), m_tasks(tasks), m_jobs(projectJobs), m_prefs(prefs)
{
    setWindowTitle(tr("New job in %1").arg(folder));
    resize(560, 640);
    auto *v = new QVBoxLayout(this);
    auto *top = new QFormLayout;
    m_task = new QComboBox(this);
    QStringList names = tasks.keys();
    names.sort();
    for (const QString &n : names) m_task->addItem(tasks.value(n).value("title").toString(n), n);
    m_title = new QLineEdit(this);
    m_mode = new QComboBox(this);
    top->addRow(tr("Task"), m_task);
    top->addRow(tr("Title"), m_title);
    top->addRow(tr("Run on"), m_mode);
    v->addLayout(top);
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    m_form = new ParameterForm(scroll);
    scroll->setWidget(m_form);
    v->addWidget(scroll, 1);
    m_error = new QLabel(this);
    m_error->setWordWrap(true);
    m_error->setStyleSheet(QStringLiteral("color: #c53030;"));
    v->addWidget(m_error);
    auto *buttons = new QDialogButtonBox(this);
    QPushButton *draft = buttons->addButton(tr("Save draft"), QDialogButtonBox::ActionRole);
    QPushButton *submit = buttons->addButton(tr("Submit"), QDialogButtonBox::AcceptRole);
    submit->setProperty("primary", true);
    buttons->addButton(QDialogButtonBox::Cancel);
    connect(draft, &QPushButton::clicked, this, [this] { create(false); });
    connect(submit, &QPushButton::clicked, this, [this] { create(true); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(buttons);
    connect(m_task, &QComboBox::currentIndexChanged, this, &NewJobDialog::taskChanged);
    taskChanged();
}

void NewJobDialog::taskChanged()
{
    const QJsonObject t = m_tasks.value(m_task->currentData().toString());
    m_title->setText(t.value("title").toString());
    m_mode->clear();
    const QJsonObject ex = t.value("execution").toObject();
    for (const auto &m : ex.value("modes").toArray())
        m_mode->addItem(m.toString() == QLatin1String("slurm") ? tr("Cluster (SLURM)") : tr("This server"), m.toString());
    m_mode->setCurrentIndex(m_mode->findData(ex.value("default").toString()));
    m_form->setProject(m_folder);
    m_form->setTask(t, m_jobs, m_prefs, m_client);
    m_error->setText(m_form->problems().join(QLatin1Char('\n')));
}

void NewJobDialog::create(bool submit)
{
    const QJsonObject req{{"task", m_task->currentData().toString()}, {"title", m_title->text()}, {"params", m_form->values()},
                          {"execution", QJsonObject{{"mode", m_mode->currentData().toString()}}}, {"submit", submit}};
    m_client->post(m_client->projectPath(m_folder) + QStringLiteral("/jobs"), req, [this](const QJsonObject &body, const QString &err, int) {
        if (!err.isEmpty()) {
            m_form->setErrors(body.value("error").toObject().value("details").toObject().value("errors").toArray());
            m_error->setText(err);
            return;
        }
        m_created = body.value("job").toString();
        accept();
    });
}

}
