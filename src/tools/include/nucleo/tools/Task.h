#pragma once
#include "nucleo/core/TaskSpec.h"

#include <QJsonObject>
#include <QList>
#include <QString>

namespace nucleo::tools {

class TaskContext;

// A parent job as given to a task in inputs.json.
struct InputJob {
    QString job;
    QString task;
    QString state;
    QString folder; // absolute path of the parent's job folder
    QJsonObject outputs;
};

// Base class of every task (design §7.3). A task never opens a database and never
// writes job.json or events.jsonl.
class Task {
public:
    virtual ~Task() = default;
    virtual QString name() const = 0;
    // Checks beyond the task JSON (files exist, parents fit together...). Default: none.
    virtual QList<ParamError> validate(const QJsonObject &params, const QList<InputJob> &inputs) const;
    // External programs the task calls (looked up in PATH where the task runs, before run()).
    virtual QStringList requiredPrograms() const { return {}; }
    // Does the work. Returns 0 on success, 1 when the task failed.
    virtual int run(TaskContext &ctx) = 0;
};

}
