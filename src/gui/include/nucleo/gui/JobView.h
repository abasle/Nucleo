#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>
#include <functional>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;
class QTimer;
class QListWidget;

namespace nucleo::gui {

class NucleoClient;
class ParameterForm;

// An app's own page for a job inside JobView (live plots, a report, a summary). JobView calls setJob()
// with the job's JSON (GET .../jobs/<job>, with "progress") at every refresh, so the page can follow
// the job; it may fetch the job's files with client->getBytes(client->jobPath(folder, job) + "/files/...").
class JobTab : public QWidget {
    Q_OBJECT
public:
    using QWidget::QWidget;
    virtual void setJob(const QString &folder, const QJsonObject &job) = 0;
};
using JobTabFactory = std::function<JobTab *(NucleoClient *client, QWidget *parent)>;

// Expanded job (design §3): state, actions allowed in that state, parameters (editable in draft),
// task log, terminal output, debug log, events and output files. Polls while the job is active.
class JobView : public QWidget {
    Q_OBJECT
public:
    JobView(NucleoClient *client, QWidget *parent = nullptr);
    void setJob(const QString &folder, const QString &job, const QJsonObject &task, const QJsonArray &projectJobs,
                const QJsonObject &prefs);
    void clear();
    QString job() const { return m_job; }
    // Parameters, Log, Terminal, Errors, Debug, Events, Outputs, then the app's own pages
    void showTab(int index);
    // An app page shown first for jobs of <task> ("*": every job). Several may be added.
    void addTaskTab(const QString &task, const QString &title, JobTabFactory factory);
signals:
    void changed();
    void error(const QString &message);
private:
    void refresh();
    void showJob(const QJsonObject &job);
    void action(const QString &name);
    void tailLogs();
    void loadEvents();
    void loadOutputs();

    NucleoClient *m_client;
    QString m_folder, m_job, m_state;
    QJsonObject m_task;
    QLabel *m_header, *m_stateChip, *m_info, *m_error;
    QHash<QString, QPushButton *> m_buttons;
    QPushButton *m_save;
    ParameterForm *m_form;
    QTabWidget *m_tabs;
    QHash<QString, QPlainTextEdit *> m_logs;
    QHash<QString, qint64> m_offsets;
    QTableWidget *m_events;
    QListWidget *m_outputs;
    QTimer *m_timer;
    bool m_paramsShown = false;
    struct TabSpec { QString task, title; JobTabFactory factory; };
    QList<TabSpec> m_tabSpecs;
    QList<JobTab *> m_appTabs;
    bool m_appTabsMade = false;
};

}
