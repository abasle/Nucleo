#pragma once
#include <QJsonObject>
#include <QString>
#include <QStringList>

// The program's runtime configuration (docs/instrument-apps.md §8): one JSON file, found at run time
// (--config FILE, then the environment variable <APP>_CONFIG, then <AppConfigLocation>/<app>.json).
// No path is fixed at compile time; relative paths in the file are relative to the file's folder.
namespace nucleo::app {

class AppConfig {
public:
    // Locates and reads the file. Top-level keys must be in `sections`.
    bool load(const QString &app, const QStringList &arguments, const QStringList &sections, QString *error);
    // The file that was read, and where it is looked for when not given.
    QString file() const { return m_file; }
    static QString defaultFile(const QString &app);

    QJsonObject section(const QString &name) const { return m_root.value(name).toObject(); }
    QJsonObject root() const { return m_root; }
    // A path from the file: absolute as given, relative to the file's folder otherwise; `fallback` when empty.
    QString path(const QString &value, const QString &fallback = {}) const;
    // <AppDataLocation> or "data_dir" from the file: logs and state go below it.
    QString dataDir() const;

private:
    QString m_file;
    QJsonObject m_root;
};

}
