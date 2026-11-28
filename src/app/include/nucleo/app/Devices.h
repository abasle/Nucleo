#pragma once
#include "nucleo/app/CommandRegistry.h"
#include "nucleo/app/StateStore.h"
#include "nucleo/app/Worker.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>

// Devices (docs/instrument-apps.md §9), generalised from TemControl's Backend → Router → SafetyPolicy:
// every action on hardware is a request to a Backend, checked by the SafetyPolicy (a reviewed allow-list
// file), run on the backend's own worker thread with a timeout. GUI, server and Nucleo commands all pass
// through the same checks.
namespace nucleo::app {

// A request to a device: read a value, write a value, or call an action with arguments.
struct DeviceRequest {
    QString op;          // read, write, call
    QString target;      // e.g. "Chiller.Setpoint"
    QJsonValue value;    // write
    QJsonObject args;    // call
    QJsonObject toJson() const;
};

struct DeviceResponse {
    bool ok = false;
    QJsonValue value;
    QString code;    // stable error code: unknown_target, wrong_kind, bad_value, bad_argument, not_allowed_now,
                     // too_soon, not_connected, stuck, timeout, device_error
    QString message; // for people
    QString source;  // "simulated", "com", ...: a simulated value can never pass as a real one
    static DeviceResponse success(const QJsonValue &v, const QString &source) { return {true, v, {}, {}, source}; }
    static DeviceResponse failure(const QString &code, const QString &message, const QString &source = {}) { return {false, {}, code, message, source}; }
    QJsonObject toJson() const;
};

// One device. Created, used and destroyed on its worker thread (a COM apartment, a serial port); calls
// block; errors are answered as DeviceResponse failures (exceptions are turned into device_error).
// The destructor closes the device.
class Backend {
public:
    virtual ~Backend() = default;
    virtual QString source() const = 0;
    virtual bool open(QString *error) = 0;
    virtual DeviceResponse execute(const DeviceRequest &request) = 0;
};
using BackendFactory = std::function<std::unique_ptr<Backend>()>;

// The allow-list: what may be read, written and called, with value and argument checks, rate limits
// and interlocks. Everything not listed is refused. One reviewed JSON file per backend:
//   {"entries": [
//     {"target": "Chiller.Temperature", "kind": "read"},
//     {"target": "Chiller.Setpoint", "kind": "write", "value": {"type": "number", "min": 4, "max": 40}, "min_interval_ms": 500},
//     {"target": "Chiller.Running", "kind": "write", "value": {"type": "bool"},
//      "when": [{"state": "chiller.temperature_c", "max": 35, "message": "too warm to start"}]},
//     {"target": "Chiller.Purge", "kind": "call", "args": [{"name": "seconds", "type": "int", "min": 1, "max": 60}]}]}
// A "when" condition reads the StateStore: a value that is unknown or stale never satisfies it.
class SafetyPolicy {
public:
    bool load(const QJsonObject &list, QString *error);
    bool loadFile(const QString &path, QString *error); // also ":/..." resources
    // Checks one request; on refusal the response says why. `state` may be null (then "when" rules refuse).
    DeviceResponse check(const DeviceRequest &request, const StateStore *state) const;
    // Records an accepted request (for min_interval_ms).
    void accepted(const DeviceRequest &request);
    QJsonArray entries() const { return m_list; }

private:
    struct Condition { QString state; QJsonValue equals; std::optional<double> min, max; QString message; };
    struct Entry { QString target, kind; ArgSpec value; bool hasValue = false; QList<ArgSpec> args; int minIntervalMs = 0; QList<Condition> when; };
    QHash<QString, Entry> m_entries; // kind + ' ' + target
    QHash<QString, QElapsedTimer> m_last;
    QJsonArray m_list;
};

// One Router per backend: owns the backend's worker thread, the policy, and the timeouts. While a call
// is stuck every request is refused at once ("stuck"); when the call returns the router recovers.
class DeviceRouter : public QObject {
    Q_OBJECT
public:
    DeviceRouter(const QString &name, BackendFactory factory, SafetyPolicy policy, const StateStore *state = nullptr,
                 QObject *parent = nullptr);
    ~DeviceRouter() override;
    QString name() const { return m_name; }

    using Done = std::function<void(const DeviceResponse &)>;
    // Creates the backend on its thread and opens it.
    void open(int timeoutMs, std::function<void(bool ok, const QString &error)> done);
    // Destroys the backend (closing the device) and creates and opens a new one, on the same thread.
    void reopen(int timeoutMs, std::function<void(bool ok, const QString &error)> done);
    void request(const DeviceRequest &request, int timeoutMs, Done done);
    bool isOpen() const { return m_open; }
    bool isStuck() const { return m_worker.isStuck(); }
    QString source() const { return m_source; }
    const SafetyPolicy &policy() const { return m_policy; }

signals:
    void stuck(const QString &what);
    void recovered(const QString &what, qint64 ms);

private:
    QString m_name;
    BackendFactory m_factory;
    SafetyPolicy m_policy;
    const StateStore *m_state;
    Worker m_worker;
    std::shared_ptr<std::unique_ptr<Backend>> m_backend; // touched only on the worker thread
    bool m_open = false;
    QString m_source;
};

// Reads targets regularly into the StateStore, in the core (not in a window): a failed or timed-out read
// makes the value unknown at once. A read is skipped while the previous one of the same target is pending.
class Poller : public QObject {
    Q_OBJECT
public:
    explicit Poller(StateStore *state, QObject *parent = nullptr) : QObject(parent), m_state(state) {}
    void add(DeviceRouter *router, const QString &target, const QString &stateKey, int intervalMs, int timeoutMs);
    void start();
    void stop();

signals:
    void readFailed(const QString &target, const QString &code, const QString &message);

private:
    struct Item { DeviceRouter *router; QString target, key; int timeoutMs; QTimer *timer; bool pending = false; std::function<void()> read; };
    QList<std::shared_ptr<Item>> m_items;
    StateStore *m_state;
};

}
