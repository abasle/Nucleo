#include "nucleo/app/AppConfig.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QStandardPaths>

namespace nucleo::app {

QString AppConfig::defaultFile(const QString &app)
{
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + QLatin1Char('/') + app + QStringLiteral(".json");
}

bool AppConfig::load(const QString &app, const QStringList &arguments, const QStringList &sections, QString *error)
{
    const qsizetype i = arguments.indexOf(QStringLiteral("--config"));
    if (i >= 0 && i + 1 < arguments.size()) m_file = arguments.at(i + 1);
    else if (!qEnvironmentVariable((app.toUpper() + QStringLiteral("_CONFIG")).toLocal8Bit().constData()).isEmpty())
        m_file = qEnvironmentVariable((app.toUpper() + QStringLiteral("_CONFIG")).toLocal8Bit().constData());
    else m_file = defaultFile(app);
    m_file = QFileInfo(m_file).absoluteFilePath();
    QFile f(m_file);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("configuration %1 not found (give --config FILE)").arg(m_file);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!d.isObject()) {
        if (error) *error = QStringLiteral("%1: %2").arg(m_file, pe.errorString());
        return false;
    }
    m_root = d.object();
    for (auto it = m_root.begin(); it != m_root.end(); ++it)
        if (!sections.contains(it.key())) {
            if (error) *error = QStringLiteral("%1: unknown section %2").arg(m_file, it.key());
            return false;
        }
    return true;
}

QString AppConfig::path(const QString &value, const QString &fallback) const
{
    if (value.isEmpty()) return fallback;
    if (QDir::isAbsolutePath(value)) return QDir::cleanPath(value);
    return QDir::cleanPath(QFileInfo(m_file).absolutePath() + QLatin1Char('/') + value);
}

QString AppConfig::dataDir() const
{
    return path(m_root.value("data_dir").toString(), QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
}

}
