#include "nucleo/app/Worker.h"

#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <exception>

namespace nucleo::app {

Worker::Worker(const QString &name, QObject *parent) : QObject(parent)
{
    m_thread.setObjectName(name);
    m_context = new QObject;
    m_context->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_context, &QObject::deleteLater);
    m_thread.start();
}

Worker::~Worker()
{
    // The jobs already queued run first (e.g. a backend's close, which must happen on its own thread);
    // their answers are no longer delivered.
    *m_alive = false;
    QThread *thread = &m_thread;
    QMetaObject::invokeMethod(m_context, [thread] { thread->quit(); }, Qt::QueuedConnection);
    if (!m_thread.wait(m_stopWaitMs)) {
        // A blocked driver call: the thread cannot be stopped safely; it ends with the process.
        m_thread.setParent(nullptr);
        qWarning("worker %s: a driver call did not return; left running", qPrintable(m_thread.objectName()));
    }
}

void Worker::run(const QString &what, Job job, int timeoutMs, Done done)
{
    ++m_pending;
    struct Call { bool answered = false; };
    auto call = std::make_shared<Call>();
    auto doneShared = std::make_shared<Done>(std::move(done));
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, call, doneShared, what, timer] {
        timer->deleteLater();
        if (call->answered) return;
        call->answered = true;
        m_stuck = what;
        emit stuck(what);
        (*doneShared)(JobResult::failure(QStringLiteral("%1: no answer from the device (timeout)").arg(what)));
    });
    std::weak_ptr<bool> alive = m_alive;
    Worker *self = this;
    QPointer<QTimer> guard(timer);
    QMetaObject::invokeMethod(m_context, [self, alive, job = std::move(job), call, doneShared, what, guard, timeoutMs] {
        // Worker thread. The timeout starts when the job starts (a job queued behind a stuck one waits).
        {
            const auto a = alive.lock();
            if (a && *a) QMetaObject::invokeMethod(self, [guard, timeoutMs] { if (guard) guard->start(timeoutMs); }, Qt::QueuedConnection);
        }
        QElapsedTimer t;
        t.start();
        JobResult r;
        try {
            r = job();
        } catch (const std::exception &e) {
            r = JobResult::failure(QString::fromLocal8Bit(e.what()));
        } catch (...) {
            r = JobResult::failure(QStringLiteral("driver error"));
        }
        const qint64 ms = t.elapsed();
        const auto a = alive.lock();
        if (!a || !*a) return;
        // Answered on the Worker's thread; an event posted to a Worker being destroyed is discarded.
        QMetaObject::invokeMethod(self, [self, call, doneShared, r, what, ms, guard] {
            self->m_pending--;
            if (!self->m_stuck.isEmpty() && self->m_stuck == what && call->answered) {
                self->m_stuck.clear();
                emit self->recovered(what, ms);
            }
            if (call->answered) return; // timed out: the late result is dropped
            call->answered = true;
            if (guard) { guard->stop(); guard->deleteLater(); }
            (*doneShared)(r);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

}
