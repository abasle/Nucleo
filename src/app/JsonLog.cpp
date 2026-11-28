#include "nucleo/app/JsonLog.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QHostInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>
#include <cstdio>

namespace nucleo::app {

QString levelName(Level l)
{
    switch (l) {
    case Level::Debug: return QStringLiteral("debug");
    case Level::Info: return QStringLiteral("info");
    case Level::Warning: return QStringLiteral("warning");
    case Level::Error: return QStringLiteral("error");
    }
    return {};
}

JsonLog &JsonLog::instance()
{
    static JsonLog log;
    return log;
}

bool JsonLog::open(const QString &dir, const QString &app, const QJsonObject &startData, QString *error)
{
    m_dir = dir;
    m_app = app;
    if (!QDir().mkpath(dir)) {
        if (error) *error = QStringLiteral("cannot create %1").arg(dir);
        return false;
    }
    // The marker of the run in progress: still there at the next start means this run did not close.
    const QString marker = dir + QLatin1Char('/') + app + QStringLiteral(".session");
    QFile m(marker);
    if (m.open(QIODevice::ReadOnly)) m_previousUnclean = QString::fromUtf8(m.readAll()).trimmed();
    m.close();
    m_session = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSaveFile w(marker);
    if (!w.open(QIODevice::WriteOnly) || w.write(m_session.toUtf8()) < 0 || !w.commit()) {
        if (error) *error = QStringLiteral("cannot write %1").arg(marker);
        return false;
    }
    rotate();
    if (!m_file.isOpen()) {
        if (error) *error = QStringLiteral("cannot open %1: %2").arg(m_file.fileName(), m_file.errorString());
        return false;
    }
    QJsonObject start = startData;
    start.insert("host", QHostInfo::localHostName());
    start.insert("pid", qint64(QCoreApplication::applicationPid()));
    write(Level::Info, QStringLiteral("session_start"), start);
    if (!m_previousUnclean.isEmpty())
        write(Level::Warning, QStringLiteral("previous_session_unclean"), {{"previous_session", m_previousUnclean}});
    return true;
}

void JsonLog::close(const QJsonObject &endData)
{
    if (!m_file.isOpen()) return;
    write(Level::Info, QStringLiteral("session_end"), endData);
    m_file.close();
    QFile::remove(m_dir + QLatin1Char('/') + m_app + QStringLiteral(".session"));
}

void JsonLog::rotate()
{
    const QString day = QDate::currentDate().toString(QStringLiteral("ddMMyyyy"));
    if (day == m_day && m_file.isOpen()) return;
    m_file.close();
    m_day = day;
    m_file.setFileName(m_dir + QLatin1Char('/') + m_app + QLatin1Char('-') + day + QStringLiteral(".jsonl"));
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append))
        fprintf(stderr, "cannot open %s\n", qPrintable(m_file.fileName()));
}

void JsonLog::write(Level level, const QString &kind, const QJsonObject &data)
{
    if (m_inWrite) return; // a sink that logs must not loop
    m_inWrite = true;
    const QJsonObject line{{"time", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}, {"level", levelName(level)},
                           {"kind", kind}, {"session", m_session}, {"data", data}};
    if (m_file.isOpen() && level >= m_fileLevel) {
        rotate();
        m_file.write(QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n');
        m_file.flush();
    }
    for (const SinkEntry &s : std::as_const(m_sinks)) {
        if (level < s.min) continue;
        bool excluded = false;
        for (const QString &p : s.excluded) excluded = excluded || kind.startsWith(p);
        if (!excluded) s.sink(line);
    }
    m_inWrite = false;
}

void JsonLog::addSink(Sink sink, Level minLevel, const QStringList &excludedKindPrefixes)
{
    m_sinks << SinkEntry{std::move(sink), minLevel, excludedKindPrefixes};
}

namespace {
void qtHandler(QtMsgType type, const QMessageLogContext &, const QString &msg)
{
    const Level l = type == QtDebugMsg ? Level::Debug : type == QtInfoMsg ? Level::Info : type == QtWarningMsg ? Level::Warning : Level::Error;
    JsonLog::instance().write(l, QStringLiteral("qt"), {{"message", msg}});
    if (type == QtWarningMsg || type == QtCriticalMsg || type == QtFatalMsg)
        fprintf(stderr, "%s\n", msg.toLocal8Bit().constData());
}
}

void JsonLog::captureQtMessages() { qInstallMessageHandler(qtHandler); }

}
