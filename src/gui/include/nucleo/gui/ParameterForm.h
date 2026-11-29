#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QWidget>

class QLabel;
class QVBoxLayout;

namespace nucleo::gui {

class NucleoClient;

// Parameter form built from a task JSON (design §7.2). Every parameter type, groups,
// visible_if / enabled_if, job_picker (jobs of this project filtered by job_types and status_filter),
// options_from (a quick request), default_from_prefs. A saved value that is no longer offered
// leaves its field empty (never a substitute). An unknown type is shown as an error.
class ParameterForm : public QWidget {
    Q_OBJECT
public:
    explicit ParameterForm(QWidget *parent = nullptr);
    // The project the task belongs to: options_from quick requests run in its folder (?project=), so they
    // can read the picked jobs' files. Set before setTask().
    void setProject(const QString &folder) { m_project = folder; }
    // projectJobs: job summaries {job, task, title, state}; client may be null (no options_from).
    void setTask(const QJsonObject &task, const QJsonArray &projectJobs, const QJsonObject &preferences, NucleoClient *client);
    void setValues(const QJsonObject &values);
    // Values of the visible fields that have one.
    QJsonObject values() const;
    void setErrors(const QJsonArray &errors);
    void setReadOnly(bool readOnly);
    QStringList problems() const { return m_problems; }

signals:
    void changed();

private:
    struct Field {
        QJsonObject spec;
        QString id;
        QString type;
        QWidget *row = nullptr;
        QWidget *editor = nullptr;
        QLabel *error = nullptr;
        QJsonValue pending; // value waiting for options_from options
        QString lastArgs;   // options_from arguments of the last request (asked again when they change)
    };
    QWidget *makeEditor(Field &f);
    void setFieldValue(Field &f, const QJsonValue &v);
    QJsonValue fieldValue(const Field &f) const;
    void updateRules();
    void refreshOptions(Field &f);
    Field *field(const QString &id);
    const Field *field(const QString &id) const;
    bool ruleHolds(const QJsonObject &rule) const;

    QList<Field> m_fields;
    QVBoxLayout *m_layout = nullptr;
    QJsonArray m_jobs;
    QJsonObject m_prefs;
    QPointer<NucleoClient> m_client;
    QStringList m_problems;
    QString m_project;
    bool m_loading = false;
};

}
