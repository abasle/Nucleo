#pragma once
#include "nucleo/core/Job.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace nucleo {

struct ParamError {
    QString param;
    QString message;
    QJsonObject toJson() const { return {{"param", param}, {"message", message}}; }
};

// The tokens of a user's sbatch template (execution.script_template, design §9.2).
const QStringList &slurmTemplateTokens();
// Starts with #!, holds {{COMMAND}}, {{OUTPUT_LINE}} and {{ERROR_LINE}}, and no unknown {{TOKEN}}.
bool checkSlurmTemplate(const QString &scriptTemplate, QString *error);

// One parameter of a task JSON (design §7.2).
struct ParamSpec {
    QString id;
    QString type;
    QString label;
    QJsonValue defaultValue;
    bool required = false;
    QJsonValue min;
    QJsonValue max;
    QJsonArray options;      // [{label, value}]
    QJsonObject optionsFrom; // {quick, args}
    QStringList jobTypes;
    QStringList statusFilter;
    QJsonObject visibleIf;   // {param, equals}
    QJsonObject raw;         // the whole object, for clients
};

// A task JSON file (schema 1).
struct TaskSpec {
    static constexpr int kSchema = 1;
    static const QStringList &paramTypes();

    QString task;
    QString title;
    QString description;
    bool interactive = false;
    QStringList modes;   // allowed: local, slurm
    QString defaultMode;
    QJsonObject slurmDefaults;
    QJsonObject localDefaults;
    QList<ParamSpec> params;
    QJsonArray followUp;
    QJsonArray tableInputs; // [{table, columns, where}] read by the service before the start (docs/app-tables.md)
    QJsonObject raw;

    static bool fromJson(const QJsonObject &o, TaskSpec *out, QString *error);

    // Checks types, ranges, options and required (only for visible parameters).
    // Unknown parameter ids are errors. Missing optional values get their defaults in *withDefaults.
    // requireAll false: a draft may leave required parameters empty (they are required at submit).
    QList<ParamError> validate(const QJsonObject &params, QJsonObject *withDefaults, bool requireAll = true) const;
    // Values of job_picker parameters: these jobs are parents.
    QStringList jobPickerValues(const QJsonObject &params) const;
    // Execution block for a mode: task defaults, then the request's overrides.
    bool resolveExecution(const QJsonObject &request, Execution *out, QString *error) const;
    const ParamSpec *param(const QString &id) const;
};

}
