// nucleo-app: command registry, state store, local link, JSON log sessions, configuration, worker timeouts.
#include "nucleo/app/AppConfig.h"
#include "nucleo/app/CommandRegistry.h"
#include "nucleo/app/Devices.h"
#include "nucleo/app/JsonLog.h"
#include "nucleo/app/LocalLink.h"
#include "nucleo/app/StateStore.h"
#include "nucleo/app/Worker.h"

#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

using namespace nucleo::app;

namespace {
// A backend that records the thread it lives on and can block.
struct FakeBackend : Backend {
    static inline QThread *createdOn = nullptr, *destroyedOn = nullptr;
    static inline int blockMs = 0;
    FakeBackend() { createdOn = QThread::currentThread(); }
    ~FakeBackend() override { destroyedOn = QThread::currentThread(); }
    QString source() const override { return QStringLiteral("fake"); }
    bool open(QString *) override { return true; }
    DeviceResponse execute(const DeviceRequest &r) override
    {
        if (blockMs > 0) { const int ms = blockMs; blockMs = 0; QThread::msleep(ms); }
        if (r.target == QLatin1String("Dev.Fail")) return DeviceResponse::failure("device_error", "it broke", source());
        return DeviceResponse::success(r.op == QLatin1String("write") ? r.value : QJsonValue(7), source());
    }
};
DeviceResponse ask(DeviceRouter &router, const DeviceRequest &r, int timeoutMs = 2000)
{
    DeviceResponse out;
    bool done = false;
    router.request(r, timeoutMs, [&](const DeviceResponse &x) { out = x; done = true; });
    (void)QTest::qWaitFor([&] { return done; }, 5000);
    return out;
}
const char *kAllowList = R"({"entries": [
  {"target": "Dev.Value", "kind": "read"},
  {"target": "Dev.Fail", "kind": "read"},
  {"target": "Dev.Setpoint", "kind": "write", "value": {"type": "number", "min": 0, "max": 10}, "min_interval_ms": 300},
  {"target": "Dev.Go", "kind": "call", "args": [{"name": "speed", "type": "int", "min": 1, "max": 3}],
   "when": [{"state": "dev.ready", "equals": true, "message": "not ready"}]}]})";

CommandRegistry registry(bool *remoteAllowed)
{
    CommandRegistry r;
    r.add({"get_state", "the state", {}, false, true}, [](const QJsonObject &, const CallContext &, Reply reply) { reply(true, {{"x", 1}}, {}); });
    r.add({"set_temp", "setpoint", {ArgSpec{"value", "number", true, 4.0, 40.0, {}, 0, "degrees C"}}, true, true},
          [](const QJsonObject &a, const CallContext &, Reply reply) { reply(true, {{"value", a.value("value")}}, {}); });
    r.add({"set_mode", "mode", {ArgSpec{"mode", "string", true, {}, {}, {"idle", "run"}}, ArgSpec{"count", "int", false, 1, 10}}, true, false},
          [](const QJsonObject &, const CallContext &, Reply reply) { reply(true, {}, {}); });
    r.setRemoteControlAllowed([remoteAllowed] { return *remoteAllowed; });
    return r;
}
}

class TestApp : public QObject {
    Q_OBJECT
private slots:
    void registryChecksEverything()
    {
        bool allowed = true;
        const CommandRegistry r = registry(&allowed);
        const CallContext local{Source::Local};
        const CallContext remote{Source::Remote, "nucleo"};
        QString e;
        QVERIFY(r.validate("set_temp", {{"value", 20}}, local, &e));
        QVERIFY(!r.validate("nope", {}, local, &e) && e.contains("unknown command"));
        QVERIFY(!r.validate("set_temp", {}, local, &e) && e.contains("required"));
        QVERIFY(!r.validate("set_temp", {{"value", 50}}, local, &e) && e.contains("out of range"));
        QVERIFY(!r.validate("set_temp", {{"value", "20"}}, local, &e) && e.contains("number"));
        QVERIFY(!r.validate("set_temp", {{"value", 20}, {"extra", 1}}, local, &e) && e.contains("unknown argument"));
        QVERIFY(!r.validate("set_mode", {{"mode", "fast"}}, local, &e) && e.contains("one of"));
        QVERIFY(!r.validate("set_mode", {{"mode", "run"}, {"count", 2.5}}, local, &e) && e.contains("integer"));
        QVERIFY(r.validate("set_mode", {{"mode", "run"}, {"count", 2}}, local, &e));
        // Remote: only remote commands; control commands only while remote control is allowed.
        QVERIFY(!r.validate("set_mode", {{"mode", "run"}}, remote, &e) && e.contains("not offered remotely"));
        QVERIFY(r.validate("set_temp", {{"value", 20}}, remote, &e));
        allowed = false;
        QVERIFY(!r.validate("set_temp", {{"value", 20}}, remote, &e) && e.contains("not allowed"));
        QVERIFY(r.validate("get_state", {}, remote, &e)); // read commands need no control
        QVERIFY(r.validate("set_temp", {{"value", 20}}, local, &e)); // the local operator always may
        const QJsonArray pub = r.published();
        QCOMPARE(pub.size(), 2);
        QCOMPARE(pub.at(1).toObject().value("control").toBool(), true);
        QCOMPARE(pub.at(0).toObject().value("control").toBool(), false);
        QCOMPARE(pub.at(1).toObject().value("args").toArray().at(0).toObject().value("range").toString(), QString("4..40"));
        bool answered = false;
        r.execute("set_temp", {{"value", 99}}, local, [&](bool ok, const QJsonObject &, const QString &err) {
            answered = true;
            QVERIFY(!ok);
            QVERIFY(err.contains("out of range"));
        });
        QVERIFY(answered);
    }

    void stateGoesStaleAndUnknown()
    {
        StateStore s;
        s.define("bath.temp", "number", 300);
        s.define("bath.setpoint", "number", 0);
        QSignalSpy spy(&s, &StateStore::changed);
        QVERIFY(!s.set("bath.temp", "hot")); // wrong type refused
        QVERIFY(!s.set("nope.x", 1));
        QVERIFY(s.set("bath.temp", 20.5));
        QVERIFY(s.set("bath.setpoint", 20));
        QCOMPARE(spy.count(), 2);
        const QJsonObject before = s.snapshot();
        QVERIFY(s.set("bath.temp", 20.5)); // re-read, unchanged: no signal, same snapshot
        QCOMPARE(spy.count(), 2);
        QCOMPARE(s.snapshot(), before);
        QCOMPARE(s.get("bath.temp").value.toDouble(), 20.5);
        QTRY_VERIFY_WITH_TIMEOUT(s.get("bath.temp").stale, 2000);
        QVERIFY(s.get("bath.temp").value.isNull());
        QVERIFY(s.snapshot().value("bath").toObject().value("temp").toObject().value("value").isNull());
        QVERIFY(!s.get("bath.setpoint").stale); // 0: never stale
        s.setUnknown("bath.setpoint");
        QVERIFY(s.get("bath.setpoint").stale);
        QVERIFY(s.detailed().value("bath").toObject().value("temp").toObject().contains("read"));
    }

    void localLinkRoundTripAndEvents()
    {
        const QString app = QStringLiteral("nucleotest%1").arg(QCoreApplication::applicationPid());
        LocalServer server;
        QString e;
        QVERIFY2(server.listen(app, &e), qPrintable(e));
        LocalServer second;
        QVERIFY(!second.listen(app, &e)); // one server per app and user
        QVERIFY(e.contains("already"));
        bool allowed = true;
        const CommandRegistry r = registry(&allowed);
        server.setHandler([&r](const Request &req, Respond respond) {
            r.execute(req.cmd, req.args, CallContext{Source::Local, req.client},
                      [respond](bool ok, const QJsonObject &res, const QString &err) { respond(ok, res, ok ? QString() : QStringLiteral("refused"), err); });
        });
        LocalClient client;
        QVERIFY2(client.connectToServer(app, 3000, &e), qPrintable(e));
        QJsonObject res;
        QVERIFY2(client.callSync("set_temp", {{"value", 25}}, &res, &e), qPrintable(e));
        QCOMPARE(res.value("value").toInt(), 25);
        QVERIFY(!client.callSync("set_temp", {{"value", 99}}, &res, &e));
        QVERIFY(e.contains("refused") && e.contains("out of range"));
        QSignalSpy events(&client, &LocalClient::event);
        server.broadcast("state", {{"bath", 1}});
        QTRY_COMPARE(events.count(), 1);
        QCOMPARE(events.at(0).at(0).toString(), QString("state"));
    }

    void jsonLogSessionsAndUncleanRuns()
    {
        QTemporaryDir d;
        QString e;
        JsonLog &log = JsonLog::instance();
        QList<QJsonObject> forwarded;
        log.addSink([&](const QJsonObject &l) { forwarded << l; }, Level::Info, {"nucleo_"});
        QVERIFY2(log.open(d.path(), "tst", {{"version", "1"}}, &e), qPrintable(e));
        const QString first = log.session();
        log.debug("detail");          // below the sink's level
        log.info("nucleo_poll");      // excluded kind
        log.warning("door_open", {{"door", 1}});
        // A crash: the file stays open, the marker stays.
        QVERIFY(QFile::exists(d.filePath("tst.session")));
        QVERIFY2(log.open(d.path(), "tst", {}, &e), qPrintable(e));
        QCOMPARE(log.previousUnclean(), first);
        log.close({{"ok", true}});
        QVERIFY(!QFile::exists(d.filePath("tst.session")));
        QStringList kinds;
        for (const QJsonObject &l : forwarded) kinds << l.value("kind").toString();
        QCOMPARE(kinds, QStringList({"session_start", "door_open", "session_start", "previous_session_unclean", "session_end"}));
        QCOMPARE(forwarded.at(1).value("session").toString(), first);
        QVERIFY(forwarded.at(1).value("time").toString().endsWith('Z'));
    }

    void configLookupAndRelativePaths()
    {
        QTemporaryDir d;
        QFile f(d.filePath("x.json"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(R"({"data_dir": "data", "nucleo": {"instrument": "x"}})");
        f.close();
        AppConfig c;
        QString e;
        QVERIFY2(c.load("x", {"prog", "--config", d.filePath("x.json")}, {"data_dir", "nucleo"}, &e), qPrintable(e));
        QCOMPARE(c.section("nucleo").value("instrument").toString(), QString("x"));
        QCOMPARE(c.dataDir(), d.filePath("data"));
        QCOMPARE(c.path("/abs/k.key"), QString("/abs/k.key"));
        QVERIFY(!c.load("x", {"prog", "--config", d.filePath("x.json")}, {"nucleo"}, &e));
        QVERIFY(e.contains("unknown section data_dir"));
        QVERIFY(!c.load("x", {"prog", "--config", d.filePath("none.json")}, {}, &e));
    }

    void safetyPolicyAndRouter()
    {
        SafetyPolicy policy;
        QString e;
        QVERIFY2(policy.load(QJsonDocument::fromJson(kAllowList).object(), &e), qPrintable(e));
        SafetyPolicy bad;
        QVERIFY(!bad.load(QJsonDocument::fromJson(R"({"entries": [{"target": "X", "kind": "write"}]})").object(), &e));
        QVERIFY(!bad.load(QJsonDocument::fromJson(R"({"entries": [{"target": "X", "kind": "read", "typo": 1}]})").object(), &e));
        StateStore state;
        state.define("dev.ready", "bool", 0);
        {
            DeviceRouter router("dev", [] { return std::make_unique<FakeBackend>(); }, policy, &state);
            bool opened = false;
            router.open(2000, [&](bool ok, const QString &) { opened = ok; });
            QTRY_VERIFY(opened);
            QVERIFY(FakeBackend::createdOn != QThread::currentThread()); // created on the device's thread
            QCOMPARE(router.source(), QString("fake"));
            DeviceResponse r = ask(router, {"read", "Dev.Value", {}, {}});
            QVERIFY(r.ok && r.value.toInt() == 7 && r.source == "fake");
            QCOMPARE(ask(router, {"read", "Dev.Nope", {}, {}}).code, QString("unknown_target"));
            QCOMPARE(ask(router, {"write", "Dev.Value", 3, {}}).code, QString("wrong_kind"));
            QCOMPARE(ask(router, {"write", "Dev.Setpoint", 11, {}}).code, QString("bad_value"));
            QVERIFY(ask(router, {"write", "Dev.Setpoint", 5, {}}).ok);
            QCOMPARE(ask(router, {"write", "Dev.Setpoint", 6, {}}).code, QString("too_soon")); // min_interval_ms 300
            QTest::qWait(350);
            QVERIFY(ask(router, {"write", "Dev.Setpoint", 6, {}}).ok);
            QCOMPARE(ask(router, {"call", "Dev.Go", {}, {{"speed", 2}}}).code, QString("not_allowed_now")); // dev.ready unknown
            state.set("dev.ready", false);
            r = ask(router, {"call", "Dev.Go", {}, {{"speed", 2}}});
            QVERIFY(r.code == "not_allowed_now" && r.message.contains("not ready"));
            state.set("dev.ready", true);
            QCOMPARE(ask(router, {"call", "Dev.Go", {}, {{"speed", 9}}}).code, QString("bad_argument"));
            QCOMPARE(ask(router, {"call", "Dev.Go", {}, {{"speed", 2}, {"x", 1}}}).code, QString("bad_argument"));
            QVERIFY(ask(router, {"call", "Dev.Go", {}, {{"speed", 2}}}).ok);
            r = ask(router, {"read", "Dev.Fail", {}, {}});
            QVERIFY(!r.ok && r.code == "device_error" && r.message == "it broke");
            // A call that hangs: timeout, then every request refused at once until it returns.
            FakeBackend::blockMs = 800;
            r = ask(router, {"read", "Dev.Value", {}, {}}, 200);
            QCOMPARE(r.code, QString("timeout"));
            QVERIFY(router.isStuck());
            QCOMPARE(ask(router, {"read", "Dev.Value", {}, {}}).code, QString("stuck"));
            QTRY_VERIFY_WITH_TIMEOUT(!router.isStuck(), 3000);
            QVERIFY(ask(router, {"read", "Dev.Value", {}, {}}).ok);
            // Poller: values into the state store; a failing read makes the value unknown.
            state.define("dev.value", "number", 0);
            state.define("dev.fail", "number", 0);
            Poller poller(&state);
            poller.add(&router, "Dev.Value", "dev.value", 100, 500);
            poller.add(&router, "Dev.Fail", "dev.fail", 100, 500);
            QSignalSpy failed(&poller, &Poller::readFailed);
            poller.start();
            QTRY_COMPARE(state.get("dev.value").value.toInt(), 7);
            QTRY_VERIFY(failed.count() > 0);
            QVERIFY(state.get("dev.fail").stale);
            poller.stop();
        }
        // The backend is destroyed on its own thread too.
        QVERIFY(FakeBackend::destroyedOn == FakeBackend::createdOn);
    }

    void workerTimesOutAndRecovers()
    {
        Worker w("dev");
        QSignalSpy stuck(&w, &Worker::stuck), recovered(&w, &Worker::recovered);
        JobResult quick, slow, after;
        bool gotQuick = false, gotSlow = false, gotAfter = false;
        w.run("read", [] { return JobResult::success(42); }, 1000, [&](const JobResult &r) { quick = r; gotQuick = true; });
        QTRY_VERIFY(gotQuick);
        QVERIFY(quick.ok && quick.value.toInt() == 42);
        QVERIFY(QThread::currentThread() == thread());
        w.run("hang", [] { QThread::msleep(700); return JobResult::success(1); }, 200, [&](const JobResult &r) { slow = r; gotSlow = true; });
        w.run("next", [] { return JobResult::success(2); }, 2000, [&](const JobResult &r) { after = r; gotAfter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(gotSlow, 1000);
        QVERIFY(!slow.ok && slow.error.contains("timeout"));
        QCOMPARE(stuck.count(), 1);
        QVERIFY(w.isStuck());
        QTRY_VERIFY_WITH_TIMEOUT(gotAfter, 3000); // queued behind the stuck call, then runs
        QVERIFY(after.ok && after.value.toInt() == 2);
        QCOMPARE(recovered.count(), 1);
        QVERIFY(!w.isStuck());
        bool gotThrow = false;
        w.run("throws", []() -> JobResult { throw std::runtime_error("bus error"); }, 1000, [&](const JobResult &r) {
            gotThrow = true;
            QVERIFY(!r.ok && r.error == "bus error");
        });
        QTRY_VERIFY(gotThrow);
    }
};

QTEST_GUILESS_MAIN(TestApp)
#include "tst_app.moc"
