#pragma once
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QThread>
#include <functional>
#include <memory>

// One thread per device for drivers whose calls block (docs/instrument-apps.md §9). Jobs run one at a
// time, in order, on the worker thread; each answer comes back on the thread that owns the Worker. A
// job that exceeds its timeout is answered with an error at once; its late result is dropped, the
// device is "stuck" until the call returns, and the jobs queued behind it wait.
namespace nucleo::app {

struct JobResult {
    bool ok = false;
    QJsonValue value;
    QString error;
    static JobResult success(const QJsonValue &v = {}) { return {true, v, {}}; }
    static JobResult failure(const QString &e) { return {false, {}, e}; }
};

class Worker : public QObject {
    Q_OBJECT
public:
    explicit Worker(const QString &name, QObject *parent = nullptr);
    // Runs the jobs already queued, waiting up to stopWaitMs in all; a driver that never returns is left behind.
    ~Worker() override;
    void setStopWait(int ms) { m_stopWaitMs = ms; }

    using Job = std::function<JobResult()>;
    using Done = std::function<void(const JobResult &)>;
    // `what` names the job in the stuck/recovered signals and in the timeout error.
    void run(const QString &what, Job job, int timeoutMs, Done done);
    int pending() const { return m_pending; }
    bool isStuck() const { return !m_stuck.isEmpty(); }

signals:
    void stuck(const QString &what);
    void recovered(const QString &what, qint64 ms);

private:
    QThread m_thread;
    QObject *m_context = nullptr; // lives in m_thread
    int m_pending = 0;
    QString m_stuck;
    int m_stopWaitMs = 3000;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};

}
