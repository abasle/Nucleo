#pragma once
#include <QDialog>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

class QComboBox;
class QLabel;
class QLineEdit;

namespace nucleo::gui {

class NucleoClient;
class ParameterForm;

// Creates a job: task, title, parameters (ParameterForm), execution mode; "Save draft" or "Submit".
class NewJobDialog : public QDialog {
    Q_OBJECT
public:
    NewJobDialog(NucleoClient *client, const QString &folder, const QHash<QString, QJsonObject> &tasks,
                 const QJsonArray &projectJobs, const QJsonObject &prefs, QWidget *parent = nullptr);
    QString createdJob() const { return m_created; }
private:
    void taskChanged();
    void create(bool submit);
    NucleoClient *m_client;
    QString m_folder;
    QHash<QString, QJsonObject> m_tasks;
    QJsonArray m_jobs;
    QJsonObject m_prefs;
    QComboBox *m_task, *m_mode;
    QLineEdit *m_title;
    ParameterForm *m_form;
    QLabel *m_error;
    QString m_created;
};

}
