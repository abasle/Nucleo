// nucleo-agent without a Nucleo service: signature test vector, key file, outbox, handled ids, configuration.
#include "nucleo/agent/AgentConfig.h"
#include "nucleo/agent/Outbox.h"
#include "nucleo/agent/Sign.h"

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>

using namespace nucleo::agent;

class TestAgent : public QObject {
    Q_OBJECT
private slots:
    void signatureMatchesTheDocumentedVector()
    {
        // docs/instrument-agent.md §3
        const QByteArray key = QByteArray::fromBase64("AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=");
        const QByteArray sig = signature(key, "POST", "/api/v1/instruments/temcontrol/agent/poll", 1795870000,
                                         "00000000-0000-4000-8000-000000000000", R"({"agent":"temcontrol-pc","wait":25})");
        QCOMPARE(sig, QByteArray("LLyh1x54HfbZdboGWlFvzg9p960s+rKDbus6he5oYjY="));
        const QByteArray h = authorization("temcontrol", key, "POST", "/api/v1/instruments/temcontrol/agent/poll", 1795870000,
                                           "00000000-0000-4000-8000-000000000000", R"({"agent":"temcontrol-pc","wait":25})");
        QCOMPARE(h, QByteArray("Nucleo-HMAC instrument=temcontrol, ts=1795870000, nonce=00000000-0000-4000-8000-000000000000, "
                               "sig=LLyh1x54HfbZdboGWlFvzg9p960s+rKDbus6he5oYjY="));
    }

    void keyFile()
    {
        QTemporaryDir d;
        QFile f(d.filePath("k.key"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=\n");
        f.close();
        QByteArray key;
        QString e;
        QVERIFY2(readKeyFile(d.filePath("k.key"), &key, &e), qPrintable(e));
        QCOMPARE(key.size(), 32);
        QFile g(d.filePath("short.key"));
        QVERIFY(g.open(QIODevice::WriteOnly));
        g.write("AAEC\n");
        g.close();
        QVERIFY(!readKeyFile(d.filePath("short.key"), &key, &e));
        QVERIFY(e.contains("at least 32 bytes"));
        QVERIFY(!readKeyFile(d.filePath("missing.key"), &key, &e));
    }

    void outboxOrderCoalesceAndPersist()
    {
        QTemporaryDir d;
        Outbox o(d.filePath("outbox.json"));
        QString e;
        QVERIFY(o.load(&e));
        o.push({"reply", {{"id", "c-1"}}});
        o.coalesce({"state", {{"n", 1}}}, false);
        o.push({"log", {{"events", QJsonArray{1, 2, 3}}}});
        o.coalesce({"state", {{"n", 2}}}, false); // replaces the unsent state in place
        QCOMPARE(o.size(), 3);
        QCOMPARE(o.items().at(1).body.value("n").toInt(), 2);
        // Item 0 in flight is never replaced.
        Outbox p(d.filePath("p.json"));
        p.coalesce({"state", {{"n", 1}}}, false);
        p.coalesce({"state", {{"n", 2}}}, true);
        QCOMPARE(p.size(), 2);
        QCOMPARE(p.front().body.value("n").toInt(), 1);
        QVERIFY(o.save(&e));
        Outbox again(d.filePath("outbox.json"));
        QVERIFY(again.load(&e));
        // State and lease items of an earlier run are dropped at load; the rest keeps its order.
        QCOMPARE(again.size(), 2);
        QCOMPARE(again.front().endpoint, QString("reply"));
        QCOMPARE(again.items().at(1).endpoint, QString("log"));
    }

    void outboxLimitDropsOldestLogBatches()
    {
        QTemporaryDir d;
        Outbox o(d.filePath("o.json"));
        for (int i = 0; i < 5; ++i) o.push({"log", {{"events", QJsonArray{i, i, i, i}}, {"n", i}}});
        o.push({"reply", {{"id", "c-1"}}});
        QCOMPARE(o.queuedLogLines(), 20);
        QCOMPARE(o.limitLogLines(9, true), 12); // batches 1, 2, 3 dropped; batch 0 is in flight
        QCOMPARE(o.queuedLogLines(), 8);
        QCOMPARE(o.front().body.value("n").toInt(), 0);
        QCOMPARE(o.items().at(1).body.value("n").toInt(), 4);
        QCOMPARE(o.items().last().endpoint, QString("reply"));
    }

    void handledIdsSurviveARestartUntilDeadlinePlusOneHour()
    {
        QTemporaryDir d;
        QString e;
        {
            HandledIds h(d.filePath("handled.json"));
            QVERIFY(h.load(&e));
            h.add("c-1", QDateTime::currentDateTimeUtc().addSecs(60).toString(Qt::ISODateWithMs));
            h.add("c-2", QString());                                                        // no deadline: 24 h
            h.add("c-3", QDateTime::currentDateTimeUtc().addSecs(-7200).toString(Qt::ISODateWithMs)); // past: 24 h
            QVERIFY(h.save(&e));
        }
        HandledIds h(d.filePath("handled.json"));
        QVERIFY(h.load(&e));
        QVERIFY(h.contains("c-1") && h.contains("c-2") && h.contains("c-3"));
        QVERIFY(!h.contains("c-4"));
    }

    void configRefusesUnknownFields()
    {
        AgentConfig c;
        QString e;
        QJsonObject o{{"nucleo_url", "http://192.168.1.1:8740"}, {"instrument", "x"}, {"agent_id", "x-pc"},
                      {"key_file", "k"}, {"state_dir", "s"}};
        QVERIFY2(AgentConfig::fromJson(o, &c, &e), qPrintable(e));
        QCOMPARE(c.pollWaitS, 25);
        o.insert("pollwait", 3);
        QVERIFY(!AgentConfig::fromJson(o, &c, &e));
        QVERIFY(e.contains("pollwait"));
        o.remove("pollwait");
        o.insert("nucleo_url", "https://x");
        QVERIFY(!AgentConfig::fromJson(o, &c, &e));
    }
};

QTEST_GUILESS_MAIN(TestAgent)
#include "tst_agent.moc"
