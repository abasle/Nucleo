// The template instrument: the core with its simulated device, then chillerd and chillerctl as programs.
#include "ChillerBackend.h"
#include "ChillerCore.h"

#include "nucleo/app/LocalLink.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

using namespace nucleo::app;

namespace {
struct Answer { bool ok = false; QJsonObject result; QString error; bool done = false; };
Answer run(ChillerCore &core, const QString &cmd, const QJsonObject &args, const CallContext &ctx)
{
    Answer a;
    core.commands().execute(cmd, args, ctx, [&](bool ok, const QJsonObject &r, const QString &e) { a = {ok, r, e, true}; });
    (void)QTest::qWaitFor([&] { return a.done; }, 5000);
    if (!a.done) a.error = QStringLiteral("no answer within 5 s");
    return a;
}
QJsonObject lease() { return {{"remote", QJsonObject{{"id", "l-1"}, {"by", "namlb"}, {"on_behalf_of", "web"}, {"expires", "2026-11-28T23:00:00.000Z"}}}}; }
std::unique_ptr<ChillerCore> core(const QJsonObject &device, const QJsonObject &config)
{
    QString e;
    QJsonObject d = device;
    d.insert("type", "simulated");
    BackendFactory f = chillerBackendFactory(d, &e);
    SafetyPolicy p;
    if (!chillerSafetyPolicy(&p, &e)) qFatal("allow-list: %s", qPrintable(e));
    return std::make_unique<ChillerCore>(f, p, config);
}
QStringList kinds(const QString &logDir)
{
    QStringList out;
    for (const QString &f : QDir(logDir).entryList({"chillerd-*.jsonl"}, QDir::Files, QDir::Name)) {
        QFile file(logDir + "/" + f);
        if (!file.open(QIODevice::ReadOnly)) continue;
        while (!file.atEnd()) out << QJsonDocument::fromJson(file.readLine()).object().value("kind").toString();
    }
    return out;
}
}

class TestChiller : public QObject {
    Q_OBJECT
private slots:
    void coreCommandsAndControl()
    {
        auto c = ::core({{"call_ms", 0}, {"rate_c_per_s", 50}}, {{"poll_ms", 100}});
        ChillerCore &core = *c;
        core.start();
        const CallContext local{Source::Local, "local:1"};
        const CallContext remote{Source::Remote, "nucleo", "namlb", "web", "c-1"};
        Answer early = run(core, "get_state", {}, local);
        QTRY_VERIFY_WITH_TIMEOUT(!core.state().get("chiller.source").stale, 3000); // the device is open
        QVERIFY(early.ok);
        QVERIFY(run(core, "set_setpoint", {{"value", 10}}, local).ok);
        QVERIFY(run(core, "start", {}, local).ok);
        QTRY_COMPARE_WITH_TIMEOUT(core.state().get("chiller.temperature_c").value.toDouble(), 10.0, 3000);
        QVERIFY(!run(core, "set_setpoint", {{"value", 99}}, local).ok);                 // range
        QVERIFY(run(core, "get_state", {}, remote).ok);                                  // read: no lease needed
        Answer a = run(core, "set_setpoint", {{"value", 12}}, remote);
        QVERIFY(!a.ok && a.error.contains("not allowed"));                               // no lease
        core.setRemoteLease(lease());
        QVERIFY(run(core, "set_setpoint", {{"value", 12}}, remote).ok);
        QVERIFY(core.state().get("control.remote").value.toString().startsWith("web until"));
        QVERIFY(run(core, "take_control", {{"by", "operator"}}, local).ok);
        a = run(core, "stop", {}, remote);
        QVERIFY(!a.ok && a.error.contains("not allowed"));                               // the local operator first
        QVERIFY(run(core, "stop", {}, local).ok);                                        // local always may
        a = run(core, "take_control", {}, remote);
        QVERIFY(!a.ok && a.error.contains("not offered remotely"));
        QVERIFY(run(core, "release_control", {}, local).ok);
        QVERIFY(run(core, "start", {}, remote).ok);
        const QJsonArray pub = core.commands().published();
        QStringList names;
        for (const auto &v : pub) names << v.toObject().value("name").toString();
        QCOMPARE(names, QStringList({"get_state", "set_setpoint", "start", "stop"}));
    }

    void allowListInterlock()
    {
        auto c = ::core({{"call_ms", 0}, {"ambient_c", 38}}, {{"poll_ms", 100}});
        ChillerCore &core = *c;
        core.start();
        const CallContext local{Source::Local, "local:1"};
        QTRY_VERIFY_WITH_TIMEOUT(!core.state().get("chiller.temperature_c").stale, 3000);
        Answer a = run(core, "start", {}, local);
        QVERIFY2(!a.ok && a.error.startsWith("not_allowed_now") && a.error.contains("too warm"), qPrintable(a.error));
        QVERIFY(run(core, "stop", {}, local).ok); // stopping is always allowed
        QCOMPARE(core.state().get("chiller.source").value.toString(), QString("simulated"));
        a = run(core, "allowlist", {}, local);
        QVERIFY(a.ok && a.result.value("entries").toArray().size() == 7);
    }

    void aDeviceThatHangsBecomesUnknown()
    {
        auto c = ::core({{"call_ms", 0}, {"hang_ms", 1500}}, {{"poll_ms", 100}, {"timeout_ms", 300}});
        ChillerCore &core = *c;
        core.start();
        QTRY_VERIFY_WITH_TIMEOUT(!core.state().get("chiller.model").stale, 2000);
        QVERIFY(core.state().get("chiller.temperature_c").stale); // the first read hangs
        QTRY_VERIFY_WITH_TIMEOUT(!core.state().get("chiller.temperature_c").stale, 5000); // then the device answers again
    }

    void serverAndCtlEndToEnd()
    {
        QTemporaryDir d;
        // Kept when the test fails, with its path in the failure message, so the logs and the marker can be read.
        d.setAutoRemove(false);
        auto marker = [&] {
            QFile f(d.filePath("logs/chillerd.session"));
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).trimmed() : QStringLiteral("(none)");
        };
        auto where = [&] {
            return QStringLiteral("folder %1 kept; marker %2; log files %3; kinds %4")
                .arg(QDir::toNativeSeparators(d.path()), marker(), QDir(d.filePath("logs")).entryList(QDir::Files).join(','),
                     kinds(d.filePath("logs")).join(','));
        };
        QFile cfg(d.filePath("chiller.json"));
        QVERIFY(cfg.open(QIODevice::WriteOnly));
        cfg.write(QJsonDocument(QJsonObject{{"data_dir", d.path()}, {"device", QJsonObject{{"type", "simulated"}, {"call_ms", 0}, {"poll_ms", 200}}}})
                      .toJson());
        cfg.close();
        QProcess server;
        server.setProcessChannelMode(QProcess::ForwardedChannels);
        server.start(CHILLERD, {"--config", d.filePath("chiller.json")});
        QVERIFY(server.waitForStarted());
        LocalClient client;
        QString e;
        QTRY_VERIFY_WITH_TIMEOUT(client.connectToServer("chiller", 500, &e), 5000);
        QJsonObject r;
        QVERIFY2(client.callSync("set_setpoint", {{"value", 15.5}}, &r, &e), qPrintable(e));
        QCOMPARE(r.value("setpoint_c").toDouble(), 15.5);
        QVERIFY(!client.callSync("set_setpoint", {{"value", 2}}, &r, &e));
        QVERIFY(e.contains("out of range"));
        QVERIFY(client.callSync("status", {}, &r, &e));
        QCOMPARE(r.value("link").toString(), QString("not configured"));
        // chillerctl as a separate program.
        QProcess ctl;
        ctl.start(CHILLERCTL, {"get_state"});
        QVERIFY(ctl.waitForFinished(5000));
        QCOMPARE(ctl.exitCode(), 0);
        const QJsonObject state = QJsonDocument::fromJson(ctl.readAllStandardOutput()).object();
        QCOMPARE(state.value("chiller").toObject().value("setpoint_c").toObject().value("value").toDouble(), 15.5);
        QVERIFY(state.value("chiller").toObject().value("setpoint_c").toObject().contains("read")); // local clients see read times
        ctl.start(CHILLERCTL, {"set_setpoint", "value=99"});
        QVERIFY(ctl.waitForFinished(5000));
        QCOMPARE(ctl.exitCode(), 1);
        // A second server on the same app and user is refused, and leaves the running server's marker and log alone.
        const QString running = marker();
        QProcess second;
        second.start(CHILLERD, {"--config", d.filePath("chiller.json")});
        QVERIFY(second.waitForFinished(5000));
        QVERIFY(second.exitCode() != 0);
        QVERIFY2(marker() == running && running != QLatin1String("(none)"), qPrintable(where()));
        QVERIFY2(!kinds(d.filePath("logs")).contains("previous_session_unclean"), qPrintable(where()));
        QVERIFY(client.callSync("quit", {}, &r, &e));
        QVERIFY(server.waitForFinished(8000));
        QCOMPARE(server.exitCode(), 0);
        const QStringList k = kinds(d.filePath("logs"));
        QCOMPARE(k.first(), QString("session_start"));
        QCOMPARE(k.last(), QString("session_end"));
        // A run that is killed is reported by the next one.
        // A new client: `client` may still count itself connected to the run that just quit (its disconnect is
        // seen only once the event loop runs), and would then return at once, before this run has started.
        server.start(CHILLERD, {"--config", d.filePath("chiller.json")});
        QVERIFY(server.waitForStarted());
        LocalClient c1;
        QTRY_VERIFY_WITH_TIMEOUT(c1.connectToServer("chiller", 500, &e), 5000);
        QVERIFY2(server.state() == QProcess::Running, qPrintable(QStringLiteral("the run to kill ended by itself (exit %1); %2").arg(server.exitCode()).arg(where())));
        const QString killed = marker();
        server.kill();
        QVERIFY(server.waitForFinished(5000));
        QVERIFY2(marker() == killed && killed != QLatin1String("(none)"), qPrintable(QStringLiteral("marker after kill; ") + where()));
        server.start(CHILLERD, {"--config", d.filePath("chiller.json")});
        QVERIFY(server.waitForStarted());
        QTRY_VERIFY2_WITH_TIMEOUT(kinds(d.filePath("logs")).contains("previous_session_unclean"), qPrintable(where()), 5000);
        LocalClient c2;
        QTRY_VERIFY_WITH_TIMEOUT(c2.connectToServer("chiller", 500, &e), 5000);
        QVERIFY(c2.callSync("quit", {}, &r, &e));
        QVERIFY(server.waitForFinished(8000));
        d.setAutoRemove(true); // passed: nothing to keep
    }
};

QTEST_GUILESS_MAIN(TestChiller)
#include "tst_chiller.moc"
