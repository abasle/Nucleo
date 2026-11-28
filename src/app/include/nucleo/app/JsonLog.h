#pragma once
#include <QFile>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

// The program's log (docs/instrument-apps.md §7): one JSON object per line, in <dir>/<app>-ddMMyyyy.jsonl,
// {time (UTC), level, kind, session, data}. Every run is a session: session_start at open, session_end at
// close; a run that did not close is reported by the next one (previous_session_unclean). Sinks receive
// the lines too (e.g. the Nucleo agent), each with its own level and kind filter.
namespace nucleo::app {

enum class Level { Debug = 0, Info = 1, Warning = 2, Error = 3 };
QString levelName(Level l);

class JsonLog {
public:
    static JsonLog &instance();

    // Opens the log and starts the session. `startData` goes into session_start.
    bool open(const QString &dir, const QString &app, const QJsonObject &startData, QString *error);
    // Ends the session (session_end with endData) and closes the file.
    void close(const QJsonObject &endData = {});
    QString session() const { return m_session; }
    QString previousUnclean() const { return m_previousUnclean; }
    bool isOpen() const { return m_file.isOpen(); }

    void write(Level level, const QString &kind, const QJsonObject &data = {});
    void debug(const QString &kind, const QJsonObject &data = {}) { write(Level::Debug, kind, data); }
    void info(const QString &kind, const QJsonObject &data = {}) { write(Level::Info, kind, data); }
    void warning(const QString &kind, const QJsonObject &data = {}) { write(Level::Warning, kind, data); }
    void error(const QString &kind, const QJsonObject &data = {}) { write(Level::Error, kind, data); }

    void setFileLevel(Level l) { m_fileLevel = l; }
    // A sink receives lines at minLevel or above whose kind does not start with any excluded prefix.
    using Sink = std::function<void(const QJsonObject &line)>;
    void addSink(Sink sink, Level minLevel, const QStringList &excludedKindPrefixes);
    // qDebug/qInfo/qWarning/qCritical go to this log (kind "qt").
    void captureQtMessages();

private:
    JsonLog() = default;
    void rotate();
    struct SinkEntry { Sink sink; Level min; QStringList excluded; };
    QString m_dir, m_app, m_session, m_previousUnclean, m_day;
    QFile m_file;
    Level m_fileLevel = Level::Debug;
    QList<SinkEntry> m_sinks;
    bool m_inWrite = false;
};

}
