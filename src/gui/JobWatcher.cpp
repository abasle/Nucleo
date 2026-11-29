#include "nucleo/gui/JobWatcher.h"
#include "nucleo/gui/NucleoClient.h"

#include <QJsonDocument>
#include <QPointer>
#include <QTimer>

namespace nucleo::gui {

JobWatcher::JobWatcher(NucleoClient *client, QObject *parent) : QObject(parent), m_client(client)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &JobWatcher::poll);
}

bool JobWatcher::isActive(const QString &s)
{
    return s == QLatin1String("waiting") || s == QLatin1String("queued") || s == QLatin1String("running")
           || s == QLatin1String("paused") || s == QLatin1String("finishing");
}

void JobWatcher::watch(const QString &folder, const QString &job)
{
    m_folder = folder;
    m_job = job;
    m_state.clear();
    m_current = {};
    m_liveOffset = 0;
    m_partial.clear();
    poll();
    m_timer->start(2000);
}

void JobWatcher::stop()
{
    m_timer->stop();
    m_job.clear();
}

void JobWatcher::poll()
{
    if (m_job.isEmpty()) return;
    const QString key = m_folder + QLatin1Char('/') + m_job;
    QPointer<JobWatcher> self(this);
    m_client->get(m_client->jobPath(m_folder, m_job), [self, key](const QJsonObject &j, const QString &err, int) {
        if (!self || key != self->m_folder + QLatin1Char('/') + self->m_job) return;
        if (!err.isEmpty()) { emit self->error(err); return; }
        self->m_current = j;
        const QString state = j.value("state").toString(), previous = self->m_state;
        self->m_state = state;
        emit self->changed(j);
        if (state != previous) {
            emit self->stateChanged(state, previous);
            if (state == QLatin1String("succeeded") || state == QLatin1String("failed") || state == QLatin1String("cancelled"))
                emit self->finished(state);
        }
        self->m_timer->setInterval(isActive(state) ? 2000 : 15000);
    });
    m_client->getText(m_client->jobPath(m_folder, m_job) + QStringLiteral("/logs/live"), m_liveOffset,
                      [self, key](const QByteArray &data, qint64 next, const QString &err) {
        if (!self || key != self->m_folder + QLatin1Char('/') + self->m_job || !err.isEmpty()) return;
        self->m_liveOffset = next;
        self->m_partial += data;
        // Only whole lines: the tools program may be writing the next one.
        const qsizetype end = self->m_partial.lastIndexOf('\n');
        if (end < 0) return;
        const QByteArray whole = self->m_partial.left(end);
        self->m_partial = self->m_partial.mid(end + 1);
        for (const QByteArray &line : whole.split('\n')) {
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (!o.isEmpty()) emit self->live(o.value("type").toString(), o.value("data").toObject(), o.value("time").toString());
        }
    });
}

namespace mainjob {

void findOrCreate(NucleoClient *client, const QString &folder, const QString &task, const QJsonObject &params, JobDone done)
{
    client->get(client->projectPath(folder) + QStringLiteral("/jobs"), [client, folder, task, params, done](const QJsonObject &body, const QString &err, int) {
        if (!err.isEmpty()) { done({}, err); return; }
        for (const auto &v : body.value("jobs").toArray()) {
            const QJsonObject j = v.toObject();
            if (j.value("task").toString() == task && j.value("parents").toArray().isEmpty()) { done(j, {}); return; }
        }
        client->post(client->projectPath(folder) + QStringLiteral("/jobs"), {{"task", task}, {"params", params}, {"submit", true}},
                     [done](const QJsonObject &job, const QString &e, int) { done(e.isEmpty() ? job : QJsonObject(), e); });
    });
}

void submitChild(NucleoClient *client, const QString &folder, const QString &mainJob, const QString &task,
                 const QJsonObject &params, JobDone done, const QJsonObject &execution)
{
    QJsonObject req{{"task", task}, {"params", params}, {"parents", QJsonArray{mainJob}}, {"submit", true}};
    if (!execution.isEmpty()) req.insert("execution", execution);
    client->post(client->projectPath(folder) + QStringLiteral("/jobs"), req,
                 [done](const QJsonObject &job, const QString &e, int) { done(e.isEmpty() ? job : QJsonObject(), e); });
}

}

}
