#pragma once
#include "Engine.h"

#include "nucleo/core/Skill.h"

#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>

class QNetworkReply;

namespace nucleo {

// The AI link (docs/ai-link.md): AI requests become jobs of the "ai" app; the job's tools program
// (nucleo-ai, run as the asking user) builds the context and writes each call it needs as
// ai/call-<n>.request.json in its job folder; this hub, in the service, checks the call, adds the
// skill's instructions and the guard text from its own records, sends it to mff-ai's internal endpoint
// with the MFF service token, and writes ai/call-<n>.answer.json. The token never reaches a job.
// No question, context or answer text leaves the job folder: the records and logs keep the skill,
// model, tokens and guard results only (Q13).
class AiHub : public QObject {
    Q_OBJECT
public:
    AiHub(Engine *engine, QObject *parent = nullptr);
    // Checks the [ai] settings. With no "ai" registration or no endpoint the link is off (not an error);
    // an endpoint on a host not in [ai] allowed_hosts is an error.
    bool start(QString *error);
    bool enabled() const { return m_reason.isEmpty(); }
    QString reason() const { return m_reason; }

    // GET /ai/skills: the skills this user may run.
    QJsonArray skills(const QString &user) const;
    // POST /ai/requests {skill, inputs}: creates and submits the AI job in the user's AI project.
    Result request(const QString &user, const SubmittedBy &by, const QJsonObject &body, Job *out);
    // GET /ai/requests/{project}/{job}: the job and, once it succeeded, its result.
    Result result(const QString &user, const QString &project, const QString &job, QJsonObject *out);
    QJsonObject status() const;
    // GET /ai/status: Nucleo's side and mff-ai's own status (asked live).
    void liveStatus(std::function<void(const QJsonObject &)> done);

private:
    struct Call {
        QPointer<QNetworkReply> reply;
        int tries = 0;
        qint64 notBeforeMs = 0;  // retry time (busy, network error)
        bool done = false;
    };
    void relay();
    void send(const Job &job, int n, Call &call);
    void finishCall(const Job &job, int n, int http, const QJsonObject &answer);
    QString recordFile(const Job &job) const;
    bool readRecord(const Job &job, QJsonObject *out) const;
    void addUsage(const Job &job, int n, int http, const QJsonObject &answer);
    QString callKey(const Job &job, int n) const { return job.user + '/' + job.project + '/' + job.name + '#' + QString::number(n); }
    const Registration *app() const;
    QString token() const;

    Engine *m_engine;
    const Config &m_config;
    QString m_reason;
    QNetworkAccessManager m_net;
    QTimer m_timer;
    QHash<QString, Call> m_calls; // callKey -> call
};

}
