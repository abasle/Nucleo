#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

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
    // Parameters, Log, Terminal, Errors, Debug, Events, Outputs
    void showTab(int index);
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
};

}
