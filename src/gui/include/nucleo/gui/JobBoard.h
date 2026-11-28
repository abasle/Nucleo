#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

class QLabel;
class QPushButton;
class QTimer;
class QVBoxLayout;

namespace nucleo::gui {

class JobCard;
class JobView;
class NucleoClient;

// The jobs of one project as cards, with the selected job expanded beside them (CREMP's layout,
// design §3). Polls every 2 s while a job is active, every 15 s otherwise.
class JobBoard : public QWidget {
    Q_OBJECT
public:
    JobBoard(NucleoClient *client, QWidget *parent = nullptr);
    void setProject(const QString &folder);
    void select(const QString &job);
    JobView *view() const { return m_view; }
signals:
    void error(const QString &message);
private:
    void reload();
    void loadTasks();
    void newJob();

    NucleoClient *m_client;
    QString m_folder, m_selected;
    QHash<QString, QJsonObject> m_tasks;
    QJsonObject m_prefs;
    QJsonArray m_jobs;
    QHash<QString, JobCard *> m_cards;
    QVBoxLayout *m_cardsLayout;
    QLabel *m_title;
    QPushButton *m_new;
    JobView *m_view;
    QTimer *m_timer;
};

}
