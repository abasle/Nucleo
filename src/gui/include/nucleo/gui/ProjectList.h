#pragma once
#include <QJsonObject>
#include <QWidget>

class QListWidget;
class QPushButton;

namespace nucleo::gui {

class NucleoClient;

// The user's projects of one app, with "New project" (design §3).
class ProjectList : public QWidget {
    Q_OBJECT
public:
    ProjectList(NucleoClient *client, QWidget *parent = nullptr);
    void reload();
    QString current() const;
signals:
    void projectSelected(const QString &folder, const QJsonObject &project);
    void error(const QString &message);
private:
    void create();
    NucleoClient *m_client;
    QListWidget *m_list;
    QPushButton *m_new;
};

}
