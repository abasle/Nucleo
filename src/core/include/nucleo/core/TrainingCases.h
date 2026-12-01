#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace nucleo {

// The cases of the AI training-data store (docs/training-store.md §3.1), built into Nucleo: a new case is a MINOR
// release. Each case: name, title, score ([min, max] or null), classes, labels (mark labels; empty: free names),
// subject_required, images_min, links (rel -> target cases; "outside" for {"ref": ...}).
const QJsonArray &trainingCases();
// The case named, or an empty object.
QJsonObject trainingCase(const QString &name);

}
