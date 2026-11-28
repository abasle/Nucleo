#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"

#include <QDir>

namespace nucleo {

StorageLayout::StorageLayout(QString root) : m_root(QDir::cleanPath(root)) {}

QString StorageLayout::dataDir() const { return m_root + QStringLiteral("/.nucleo"); }
QString StorageLayout::userDir(const QString &user) const { return m_root + QLatin1Char('/') + user; }
QString StorageLayout::userDataDir(const QString &user) const { return userDir(user) + QStringLiteral("/.nucleo"); }
QString StorageLayout::projectsIndex(const QString &user) const { return userDataDir(user) + QStringLiteral("/projects.json"); }
QString StorageLayout::preferencesFile(const QString &user, const QString &app) const { return userDataDir(user) + QStringLiteral("/preferences-") + app + QStringLiteral(".json"); }
QString StorageLayout::projectDir(const QString &user, const QString &folder) const { return userDir(user) + QLatin1Char('/') + folder; }
QString StorageLayout::jobDir(const QString &user, const QString &folder, const QString &job) const { return projectDir(user, folder) + QLatin1Char('/') + job; }

QString StorageLayout::relative(const QString &absolutePath) const
{
    return QDir(m_root).relativeFilePath(absolutePath);
}

QString sanitizeName(const QString &name)
{
    QString out;
    for (const QChar c : name.trimmed()) {
        if (c.isLetterOrNumber() && c.unicode() < 128)
            out += c;
        else if (c == QLatin1Char('_') || c == QLatin1Char('-'))
            out += c;
        else if (c.isSpace())
            out += QLatin1Char('_');
    }
    return out;
}

QString projectFolderName(int number, const QString &name, const QDate &date)
{
    const QString clean = sanitizeName(name);
    if (clean.isEmpty())
        return QStringLiteral("P%1_%2").arg(number).arg(folderDate(date));
    return QStringLiteral("P%1_%2_%3").arg(number).arg(clean, folderDate(date));
}

bool isSafePathPart(const QString &part)
{
    return !part.isEmpty() && part != QLatin1String(".") && part != QLatin1String("..")
        && !part.contains(QLatin1Char('/')) && !part.contains(QLatin1Char('\0'));
}

}
