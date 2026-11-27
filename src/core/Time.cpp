#include "nucleo/core/Time.h"

namespace nucleo {

QString toIso(const QDateTime &t) { return t.toUTC().toString(Qt::ISODateWithMs); }
QString isoNow() { return toIso(QDateTime::currentDateTimeUtc()); }
QDateTime fromIso(const QString &s) { return QDateTime::fromString(s, Qt::ISODateWithMs); }
QString displayStampNow() { return QDateTime::currentDateTime().toString(QStringLiteral("dd/MM/yyyy HH:mm:ss.zzz")); }
QString folderDate(const QDate &d) { return d.toString(QStringLiteral("ddMMyy")); }

}
