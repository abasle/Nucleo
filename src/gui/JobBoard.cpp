#include "nucleo/gui/JobBoard.h"
#include "nucleo/gui/JobCard.h"
#include "nucleo/gui/JobView.h"
#include "nucleo/gui/NewJobDialog.h"
#include "nucleo/gui/NucleoClient.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>

namespace nucleo::gui {

JobBoard::JobBoard(NucleoClient *client, QWidget *parent) : QWidget(parent), m_client(client)
{
    auto *h = new QHBoxLayout(this);
    h->setContentsMargins(0, 0, 0, 0);
    auto *split = new QSplitter(this);
    auto *left = new QWidget(split);
    auto *lv = new QVBoxLayout(left);
    lv->setContentsMargins(0, 0, 0, 0);
    auto *head = new QHBoxLayout;
    m_title = new QLabel(left);
    m_title->setStyleSheet(QStringLiteral("font-weight: bold;"));
    m_new = new QPushButton(tr("New job"), left);
    m_new->setProperty("primary", true);
    m_new->setEnabled(false);
    head->addWidget(m_title, 1);
    head->addWidget(m_new);
    lv->addLayout(head);
    auto *scroll = new QScrollArea(left);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *cards = new QWidget(scroll);
    m_cardsLayout = new QVBoxLayout(cards);
    m_cardsLayout->addStretch(1);
    scroll->setWidget(cards);
    lv->addWidget(scroll, 1);
    m_view = new JobView(client, split);
    split->addWidget(left);
    split->addWidget(m_view);
    left->setMinimumWidth(360);
    split->setStretchFactor(1, 2);
    split->setSizes({400, 900});
    h->addWidget(split);
    connect(m_new, &QPushButton::clicked, this, &JobBoard::newJob);
    connect(m_view, &JobView::changed, this, &JobBoard::reload);
    connect(m_view, &JobView::error, this, &JobBoard::error);
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &JobBoard::reload);
    loadTasks();
}

void JobBoard::loadTasks()
{
    m_client->get(m_client->appPath() + QStringLiteral("/tasks"), [this](const QJsonObject &body, const QString &err, int) {
        if (!err.isEmpty()) { emit error(err); return; }
        for (const auto &t : body.value("tasks").toArray()) {
            const QString name = t.toObject().value("task").toString();
            m_client->get(m_client->appPath() + QStringLiteral("/tasks/") + name, [this, name](const QJsonObject &spec, const QString &, int) {
                m_tasks.insert(name, spec);
            });
        }
    });
    m_client->get(m_client->appPath() + QStringLiteral("/preferences"), [this](const QJsonObject &p, const QString &, int) { m_prefs = p; });
}

void JobBoard::setProject(const QString &folder)
{
    m_folder = folder;
    m_selected.clear();
    m_view->clear();
    qDeleteAll(m_cards);
    m_cards.clear();
    m_title->setText(folder);
    m_new->setEnabled(!folder.isEmpty());
    reload();
    m_timer->start(2000);
}

void JobBoard::reload()
{
    if (m_folder.isEmpty()) return;
    const QString folder = m_folder;
    m_client->get(m_client->projectPath(m_folder) + QStringLiteral("/jobs"), [this, folder](const QJsonObject &body, const QString &err, int) {
        if (folder != m_folder) return;
        if (!err.isEmpty()) { emit error(err); return; }
        m_jobs = body.value("jobs").toArray();
        bool anyActive = false;
        QSet<QString> seen;
        int index = 0;
        for (const auto &v : std::as_const(m_jobs)) {
            const QJsonObject s = v.toObject();
            const QString name = s.value("job").toString();
            seen.insert(name);
            const QString st = s.value("state").toString();
            anyActive = anyActive || (st != QLatin1String("draft") && st != QLatin1String("succeeded")
                                      && st != QLatin1String("failed") && st != QLatin1String("cancelled"));
            JobCard *card = m_cards.value(name);
            if (!card) {
                card = new JobCard(this);
                connect(card, &JobCard::clicked, this, &JobBoard::select);
                m_cards.insert(name, card);
                m_cardsLayout->insertWidget(index, card);
            }
            card->setJob(s);
            card->setSelected(name == m_selected);
            ++index;
        }
        for (auto it = m_cards.begin(); it != m_cards.end();) {
            if (!seen.contains(it.key())) { delete it.value(); it = m_cards.erase(it); } else ++it;
        }
        m_timer->setInterval(anyActive ? 2000 : 15000);
    });
}

void JobBoard::select(const QString &job)
{
    m_selected = job;
    for (auto it = m_cards.cbegin(); it != m_cards.cend(); ++it) it.value()->setSelected(it.key() == job);
    QString task;
    for (const auto &v : std::as_const(m_jobs))
        if (v.toObject().value("job").toString() == job) task = v.toObject().value("task").toString();
    m_view->setJob(m_folder, job, m_tasks.value(task), m_jobs, m_prefs);
}

void JobBoard::newJob()
{
    NewJobDialog d(m_client, m_folder, m_tasks, m_jobs, m_prefs, this);
    if (d.exec() == QDialog::Accepted) {
        reload();
        const QString created = d.createdJob();
        QTimer::singleShot(300, this, [this, created] { select(created); });
    }
}

}
