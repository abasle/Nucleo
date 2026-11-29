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
                // A job of this task selected before its JSON arrived: shown again with its parameter form.
                for (const auto &v : std::as_const(m_jobs))
                    if (v.toObject().value("job").toString() == m_selected && v.toObject().value("task").toString() == name) select(m_selected);
            });
        }
    });
    m_client->get(m_client->appPath() + QStringLiteral("/preferences"), [this](const QJsonObject &p, const QString &, int) { m_prefs = p; });
}

void JobBoard::setNewJobAllowed(bool allowed)
{
    m_newAllowed = allowed;
    m_new->setVisible(allowed);
}

void JobBoard::setTree(bool tree)
{
    m_tree = tree;
    reload();
}

void JobBoard::setJobFilter(std::function<bool(const QJsonObject &)> filter)
{
    m_filter = std::move(filter);
    reload();
}

void JobBoard::setProject(const QString &folder)
{
    m_folder = folder;
    m_selected.clear();
    m_view->clear();
    qDeleteAll(m_cards);
    m_cards.clear();
    m_title->setText(folder);
    m_new->setEnabled(!folder.isEmpty() && m_newAllowed);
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
        emit jobsChanged(m_jobs);
        bool anyActive = false;
        QSet<QString> seen;
        int index = 0;
        // Tree: each job after its parent (its first parent), indented by depth.
        QList<QJsonObject> ordered;
        QHash<QString, int> depth;
        if (m_tree) {
            QHash<QString, QList<QJsonObject>> children;
            QList<QJsonObject> roots;
            QSet<QString> names;
            for (const auto &v : std::as_const(m_jobs)) names.insert(v.toObject().value("job").toString());
            for (const auto &v : std::as_const(m_jobs)) {
                const QJsonObject j = v.toObject();
                const QString parent = j.value("parents").toArray().first().toString();
                if (parent.isEmpty() || !names.contains(parent)) roots << j; else children[parent] << j;
            }
            std::function<void(const QJsonObject &, int)> add = [&](const QJsonObject &j, int d) {
                const QString name = j.value("job").toString();
                if (depth.contains(name)) return;
                depth.insert(name, d);
                ordered << j;
                for (const QJsonObject &c : children.value(name)) add(c, d + 1);
            };
            for (const QJsonObject &r : roots) add(r, 0);
        } else {
            for (const auto &v : std::as_const(m_jobs)) ordered << v.toObject();
        }
        for (const QJsonObject &s : std::as_const(ordered)) {
            if (m_filter && !m_filter(s)) continue;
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
            }
            if (m_cardsLayout->indexOf(card) != index) {
                m_cardsLayout->removeWidget(card);
                m_cardsLayout->insertWidget(index, card);
            }
            card->setContentsMargins(m_tree ? 18 * depth.value(name) : 0, 0, 0, 0);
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
    emit jobSelected(job);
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
