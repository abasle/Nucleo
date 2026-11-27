#pragma once
#include <QDateTime>
#include <QString>

namespace nucleo {
// ISO 8601 UTC with milliseconds: internal storage only (job.json, events.jsonl, records).
QString isoNow();
QString toIso(const QDateTime &t);
QDateTime fromIso(const QString &s);
// Time stamp shown to people (log line prefixes): dd/MM/yyyy HH:mm:ss.zzz, local time.
QString displayStampNow();
// Project folder date: ddMMyy.
QString folderDate(const QDate &d);
}
