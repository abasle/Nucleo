#include "ProjectLock.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QSysInfo>
#include <unistd.h>
#include <pwd.h>

namespace nucleo {

bool ProjectLock::acquire(const QString &dir, const QString &instance, QString *holder)
{
    const QString path = dir + QStringLiteral("/.nucleo.lock");
    QJsonObject cur;
    QString since = isoNow();
    if (readJsonObject(path, &cur, nullptr) && cur.value("instance").toString() != instance) {
        const QDateTime beat = fromIso(cur.value("heartbeat").toString());
        if (beat.isValid() && beat.secsTo(QDateTime::currentDateTimeUtc()) < kStaleS) {
            if (holder) *holder = QStringLiteral("%1 (pid %2)").arg(cur.value("host").toString()).arg(cur.value("pid").toInteger());
            return false;
        }
        qWarning().noquote() << "taking over stale lock of" << dir << "from" << cur.value("host").toString()
                             << "pid" << cur.value("pid").toInteger() << "last heartbeat" << cur.value("heartbeat").toString();
    } else if (cur.value("instance").toString() == instance) {
        since = cur.value("since").toString();
    }
    const struct passwd *pw = getpwuid(getuid());
    return writeJsonAtomic(path, {{"host", QSysInfo::machineHostName()}, {"pid", qint64(QCoreApplication::applicationPid())},
                                  {"instance", instance}, {"user", pw ? pw->pw_name : "?"}, {"since", since},
                                  {"heartbeat", isoNow()}}, holder);
}

void ProjectLock::release(const QString &dir, const QString &instance)
{
    const QString path = dir + QStringLiteral("/.nucleo.lock");
    QJsonObject cur;
    if (readJsonObject(path, &cur, nullptr) && cur.value("instance").toString() == instance)
        QFile::remove(path);
}

}
