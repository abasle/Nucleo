#include "nucleo/gui/ProjectList.h"
#include "nucleo/gui/NucleoClient.h"

#include <QInputDialog>
#include <QJsonArray>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace nucleo::gui {

ProjectList::ProjectList(NucleoClient *client, QWidget *parent) : QWidget(parent), m_client(client)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    m_new = new QPushButton(tr("New project"), this);
    m_new->setProperty("primary", true);
    m_list = new QListWidget(this);
    v->addWidget(m_new);
    v->addWidget(m_list, 1);
    connect(m_new, &QPushButton::clicked, this, &ProjectList::create);
    connect(m_list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (item) emit projectSelected(item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toJsonObject());
    });
}

QString ProjectList::current() const
{
    return m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString();
}

void ProjectList::reload()
{
    const QString keep = current();
    m_client->get(m_client->appPath() + QStringLiteral("/projects"), [this, keep](const QJsonObject &body, const QString &err, int) {
        if (!err.isEmpty()) { emit error(err); return; }
        m_list->clear();
        for (const auto &v : body.value("projects").toArray()) {
            const QJsonObject p = v.toObject();
            if (p.value("archived").toBool()) continue;
            auto *item = new QListWidgetItem(QStringLiteral("%1\n%2").arg(p.value("name").toString(p.value("folder").toString()),
                                                                          p.value("folder").toString()), m_list);
            item->setData(Qt::UserRole, p.value("folder").toString());
            item->setData(Qt::UserRole + 1, p);
            if (p.value("folder").toString() == keep) m_list->setCurrentItem(item);
        }
    });
}

void ProjectList::create()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("New project"), tr("Project name:"), QLineEdit::Normal, {}, &ok);
    if (!ok) return;
    m_client->post(m_client->appPath() + QStringLiteral("/projects"), {{"name", name}}, [this](const QJsonObject &p, const QString &err, int) {
        if (!err.isEmpty()) { emit error(err); return; }
        const QString folder = p.value("folder").toString();
        m_client->get(m_client->appPath() + QStringLiteral("/projects"), [this, folder](const QJsonObject &body, const QString &, int) {
            m_list->clear();
            for (const auto &v : body.value("projects").toArray()) {
                const QJsonObject pr = v.toObject();
                auto *item = new QListWidgetItem(QStringLiteral("%1\n%2").arg(pr.value("name").toString(), pr.value("folder").toString()), m_list);
                item->setData(Qt::UserRole, pr.value("folder").toString());
                item->setData(Qt::UserRole + 1, pr);
                if (pr.value("folder").toString() == folder) m_list->setCurrentItem(item);
            }
        });
    });
}

}
