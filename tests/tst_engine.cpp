// End-to-end tests of the engine with the demo app: quick request, local jobs (success, failure,
// cancel, parent failure), one SLURM job, check-and-repair. Storage is a temporary folder under
// the build folder (visible from the SLURM nodes).
#include "Engine.h"
#include "RecordDb.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"

#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace nucleo;

class TstEngine : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir{QStringLiteral(TEST_STORAGE_PARENT "/test-storage-XXXXXX")};
    std::unique_ptr<Engine> m_engine;
    QString m_user;
    QString m_project;
    const SubmittedBy m_by{QString(), QStringLiteral("cli"), QStringLiteral("test")};

    Job job(const QString &name)
    {
        Job j;
        m_engine->getJob("demo", m_user, m_project, name, &j);
        return j;
    }
    QString jobDir(const QString &name) { return m_engine->jobPath(job(name)); }
    Job create(const QJsonObject &req)
    {
        Job j;
        SubmittedBy by = m_by;
        by.user = m_user;
        const Result r = m_engine->createJob("demo", m_user, m_project, req, by, &j);
        if (!r.ok()) qWarning() << r.code << r.message << r.details;
        return j;
    }
    QString sqliteSha(const QString &name)
    {
        QString e;
        QHash<QString, QString> shas;
        RecordDb *db = m_engine->recorder().sqlite(m_user, "demo", m_project, &e);
        if (db) db->jobShas(m_user, m_project, &shas, &e);
        return shas.value(name);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        Config c;
        c.storageRoot = m_dir.path() + "/storage";
        c.logsDir = m_dir.path() + "/logs";
        c.nucleoRun = QStringLiteral(NUCLEO_RUN);
        c.registrationDirs = {QStringLiteral(DEMO_APPS_DIR)};
        c.maxCpus = 4;
        c.maxJobs = 4;
        c.slurmPollS = 2;
        QDir().mkpath(c.storageRoot);
        m_engine = std::make_unique<Engine>(c);
        QString e;
        QVERIFY2(m_engine->start(&e), qPrintable(e));
        m_user = m_engine->serviceUser();
        Project p;
        const Result r = m_engine->createProject("demo", m_user, "engine test", &p);
        QVERIFY2(r.ok(), qPrintable(r.message));
        m_project = p.folder;
    }

    void quickRequest()
    {
        bool done = false;
        QJsonObject out;
        m_engine->quick("demo", m_user, "hello", {{"name", "test"}}, [&](const Result &r, const QJsonObject &o) {
            QVERIFY(r.ok());
            out = o;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
        QCOMPARE(out.value("hello").toString(), QStringLiteral("test"));
        QCOMPARE(out.value("user").toString(), m_user);
        Result missing;
        m_engine->quick("demo", m_user, "nope", {}, [&](const Result &r, const QJsonObject &) { missing = r; });
        QCOMPARE(missing.code, QStringLiteral("not_found"));
    }

    void otherUserRefused()
    {
        Project p;
        QCOMPARE(m_engine->createProject("demo", "someone_else", "x", &p).code, QStringLiteral("forbidden"));
    }

    void localJob()
    {
        const Job j = create({{"task", "count"}, {"params", QJsonObject{{"n", 5}, {"delay_ms", 50}}}, {"submit", true}});
        QCOMPARE(toString(j.state), QStringLiteral("waiting"));
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(j.name).state), QStringLiteral("succeeded"), 30000);
        const QString dir = jobDir(j.name);
        for (const char *f : {"job.json", "params.json", "inputs.json", "command.txt", "rerun.sh", "stdout.log", "stderr.log",
                              "task.log", "debug.log", "events.jsonl", "environment.txt", "timing.json", "resources.json",
                              "progress.json", "live.jsonl", "outputs.json", "exit_code", "count.txt"})
            QVERIFY2(QFileInfo::exists(dir + '/' + f), f);
        QCOMPARE(job(j.name).exitCode.value_or(-9), 0);
        QCOMPARE(sqliteSha(j.name), fileSha1(dir + "/job.json"));
    }

    void failingJob()
    {
        const Job j = create({{"task", "count"}, {"params", QJsonObject{{"n", 1}, {"delay_ms", 0}, {"fail", true}}}, {"submit", true}});
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(j.name).state), QStringLiteral("failed"), 30000);
        QCOMPARE(job(j.name).exitCode.value_or(-9), 1);
        // A child of a failed parent fails instead of waiting for ever.
        const Job child = create({{"task", "count"}, {"params", QJsonObject{{"n", 1}, {"source_job", j.name}}}, {"submit", true}});
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(child.name).state), QStringLiteral("failed"), 10000);
        QVERIFY(job(child.name).error.contains("parent_failed"));
    }

    void cancelLocal()
    {
        const Job j = create({{"task", "count"}, {"params", QJsonObject{{"n", 500}, {"delay_ms", 50}}}, {"submit", true}});
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(j.name).state), QStringLiteral("running"), 30000);
        Job out;
        SubmittedBy by = m_by;
        by.user = m_user;
        QVERIFY(m_engine->jobAction("demo", m_user, m_project, j.name, "pause", by, &out).ok());
        QCOMPARE(toString(job(j.name).state), QStringLiteral("paused"));
        QVERIFY(m_engine->jobAction("demo", m_user, m_project, j.name, "resume", by, &out).ok());
        QVERIFY(m_engine->jobAction("demo", m_user, m_project, j.name, "cancel", by, &out).ok());
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(j.name).state), QStringLiteral("cancelled"), 20000);
    }

    void rerunAndStale()
    {
        const Job parent = create({{"task", "count"}, {"params", QJsonObject{{"n", 1}, {"delay_ms", 0}}}, {"submit", true}});
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(parent.name).state), QStringLiteral("succeeded"), 30000);
        const Job child = create({{"task", "count"}, {"params", QJsonObject{{"n", 1}, {"delay_ms", 0}, {"source_job", parent.name}}}, {"submit", true}});
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(child.name).state), QStringLiteral("succeeded"), 30000);
        QFile count(jobDir(child.name) + "/count.txt");
        QVERIFY(count.open(QIODevice::ReadOnly));
        QCOMPARE(count.readAll().trimmed(), QByteArray("2"));
        Job out;
        SubmittedBy by = m_by;
        by.user = m_user;
        QVERIFY(m_engine->jobAction("demo", m_user, m_project, parent.name, "rerun", by, &out).ok());
        QCOMPARE(toString(out.state), QStringLiteral("draft"));
        QCOMPARE(out.attempt, 2);
        QVERIFY(QFileInfo::exists(jobDir(parent.name) + "/attempts/1/count.txt"));
        QVERIFY(job(child.name).stale);
        QCOMPARE(m_engine->deleteJob("demo", m_user, m_project, parent.name).code, QStringLiteral("has_children"));
    }

    void slurmJob()
    {
        if (QStandardPaths::findExecutable("sbatch").isEmpty() || qgetenv("NUCLEO_TEST_SLURM") == "0")
            QSKIP("no sbatch here (or NUCLEO_TEST_SLURM=0)");
        const Job j = create({{"task", "count"}, {"params", QJsonObject{{"n", 3}, {"delay_ms", 100}}},
                              {"execution", QJsonObject{{"mode", "slurm"}}}, {"submit", true}});
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(j.name).state), QStringLiteral("succeeded"), 180000);
        const QString dir = jobDir(j.name);
        QVERIFY(!job(j.name).execution.slurmJobId.isEmpty());
        for (const char *f : {"slurm_script.sh", "slurm.out", "slurm.err", "stdout.log", "exit_code", "resources.json"})
            QVERIFY2(QFileInfo::exists(dir + '/' + f), f);
        QFile env(dir + "/environment.txt");
        QVERIFY(env.open(QIODevice::ReadOnly));
        QVERIFY(env.readAll().contains("SLURM_JOB_ID=" + job(j.name).execution.slurmJobId.toUtf8()));
        QJsonObject res;
        QVERIFY(readJsonObject(dir + "/resources.json", &res, nullptr));
        QCOMPARE(res.value("source").toString(), QStringLiteral("sacct"));
    }

    void checkAndRepair()
    {
        QString e;
        RecordDb *db = m_engine->recorder().sqlite(m_user, "demo", m_project, &e);
        QVERIFY(db);
        QVERIFY(db->deleteJobRow(m_user, m_project, "J1", &e));
        QVERIFY(sqliteSha("J1").isEmpty());
        QJsonObject report = m_engine->check("demo", m_user, m_project, false);
        bool found = false;
        for (const auto &p : report.value("projects").toArray())
            for (const auto &i : p.toObject().value("issues").toArray())
                found = found || (i.toObject().value("job") == "J1" && i.toObject().value("record") == "sqlite");
        QVERIFY(found);
        report = m_engine->check("demo", m_user, m_project, true);
        QCOMPARE(sqliteSha("J1"), fileSha1(jobDir("J1") + "/job.json"));
    }

    void cleanupTestCase() { m_engine->stop(); }
};

QTEST_GUILESS_MAIN(TstEngine)
#include "tst_engine.moc"
