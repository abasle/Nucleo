#pragma once
#include <functional>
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
    QString project() const { return m_folder; }
    QJsonArray jobs() const { return m_jobs; }
    // "New job" button (off for main_job apps, whose jobs the app makes itself).
    void setNewJobAllowed(bool allowed);
    // Cards indented under their parent (the jobs behind a main job).
    void setTree(bool tree);
    // Only jobs for which the filter is true get a card (summaries of GET .../jobs).
    void setJobFilter(std::function<bool(const QJsonObject &job)> filter);
    void reload();
signals:
    void error(const QString &message);
    void jobsChanged(const QJsonArray &jobs);
    void jobSelected(const QString &job);
private:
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
    bool m_newAllowed = true;
    bool m_tree = false;
    std::function<bool(const QJsonObject &)> m_filter;
};

}
