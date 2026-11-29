#include "nucleo/gui/ProjectWatcher.h"
#include "nucleo/gui/JobWatcher.h"
#include "nucleo/gui/NucleoClient.h"

#include <QPointer>
#include <QSet>
#include <QTimer>

namespace nucleo::gui {

ProjectWatcher::ProjectWatcher(NucleoClient *client, QObject *parent) : QObject(parent), m_client(client)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &ProjectWatcher::refresh);
}

void ProjectWatcher::watch(const QString &folder)
{
    m_folder = folder;
    m_jobs = {};
    m_byName.clear();
    refresh();
    m_timer->start(2000);
}

void ProjectWatcher::stop()
{
    m_timer->stop();
    m_folder.clear();
}

void ProjectWatcher::refresh()
{
    if (m_folder.isEmpty()) return;
    const QString folder = m_folder;
    QPointer<ProjectWatcher> self(this);
    m_client->get(m_client->projectPath(folder) + QStringLiteral("/jobs"), [self, folder](const QJsonObject &body, const QString &err, int) {
        if (!self || folder != self->m_folder) return;
        if (!err.isEmpty()) { emit self->error(err); return; }
        const QJsonArray jobs = body.value("jobs").toArray();
        bool active = false, differs = jobs != self->m_jobs;
        QSet<QString> seen;
        for (const auto &v : jobs) {
            const QJsonObject j = v.toObject();
            const QString name = j.value("job").toString();
            seen.insert(name);
            active = active || JobWatcher::isActive(j.value("state").toString());
            const auto it = self->m_byName.constFind(name);
            if (it == self->m_byName.constEnd()) emit self->jobAdded(j);
            else if (*it != j) emit self->jobChanged(j);
            self->m_byName.insert(name, j);
        }
        for (const QString &name : QStringList(self->m_byName.keys()))
            if (!seen.contains(name)) { self->m_byName.remove(name); emit self->jobRemoved(name); }
        self->m_jobs = jobs;
        if (differs) emit self->jobsChanged(jobs);
        self->m_timer->setInterval(active ? 2000 : 15000);
    });
}

LogTail::LogTail(NucleoClient *client, QObject *parent) : QObject(parent), m_client(client)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &LogTail::poll);
}

void LogTail::follow(const QString &folder, const QString &job, const QString &log, int intervalMs)
{
    m_folder = folder;
    m_job = job;
    m_log = log;
    m_offset = 0;
    m_partial.clear();
    poll();
    m_timer->start(intervalMs);
}

void LogTail::stop()
{
    m_timer->stop();
    m_job.clear();
}

void LogTail::poll()
{
    if (m_job.isEmpty()) return;
    const QString key = m_folder + QLatin1Char('/') + m_job + QLatin1Char('/') + m_log;
    QPointer<LogTail> self(this);
    m_client->getText(m_client->jobPath(m_folder, m_job) + QStringLiteral("/logs/") + m_log, m_offset,
                      [self, key](const QByteArray &data, qint64 next, const QString &err) {
        if (!self || key != self->m_folder + QLatin1Char('/') + self->m_job + QLatin1Char('/') + self->m_log) return;
        if (!err.isEmpty()) { emit self->error(err); return; }
        if (data.isEmpty()) return;
        self->m_offset = next;
        QByteArray bytes = self->m_partial + data;
        // Keep an incomplete UTF-8 character for the next read.
        qsizetype cut = bytes.size();
        for (qsizetype i = bytes.size() - 1; i >= 0 && i >= bytes.size() - 4; --i) {
            const uchar c = uchar(bytes[i]);
            if ((c & 0xC0) == 0x80) continue;                  // continuation byte
            const int need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
            if (bytes.size() - i < need) cut = i;
            break;
        }
        self->m_partial = bytes.mid(cut);
        emit self->appended(QString::fromUtf8(bytes.left(cut)));
    });
}

}
