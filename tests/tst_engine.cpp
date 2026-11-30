// End-to-end tests of the engine with the demo app: quick request, local jobs (success, failure,
// cancel, parent failure), one SLURM job, check-and-repair. Storage is a temporary folder under
// the build folder (visible from the SLURM nodes).
#include "Engine.h"
#include "RecordDb.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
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
    QString mariaSha(const QString &name)
    {
        QString e;
        QHash<QString, QString> shas;
        RecordDb *db = m_engine->recorder().mariadb("demo", &e);
        if (db) db->jobShas(m_user, m_project, &shas, &e);
        else qWarning() << e;
        return shas.value(name);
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
        // This test's own MariaDB database starts empty (earlier runs reuse the same project names).
        QProcess drop;
        drop.start(QStringLiteral("mariadb"), {"-e", "DROP DATABASE IF EXISTS nucleodev_test_demo"});
        QVERIFY(drop.waitForFinished(10000) && drop.exitCode() == 0);
        // A real configuration file: nucleo-launch reads it.
        const QString conf = m_dir.path() + "/nucleo.conf";
        QFile f(conf);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral("[storage]\nroot=%1/storage\n[apps]\nregistration_dirs=%2\n[local]\nmax_cpus=4\nmax_jobs=4\n"
                               "[slurm]\npoll_interval_s=2\n[access]\nusers_group=DomainUsers\n"
                               "[mariadb]\nuser=%5\nsocket=/run/mysqld/mysqld.sock\ndatabase_prefix=nucleodev_test_\n"
                               "[paths]\nnucleo_run=%3\nnucleo_launch=%4\nplugins=%6\n")
                    .arg(m_dir.path(), QStringLiteral(DEMO_APPS_DIR), QStringLiteral(NUCLEO_RUN), QStringLiteral(NUCLEO_LAUNCH),
                         qEnvironmentVariable("USER"), QStringLiteral(PLUGIN_DIR)).toUtf8());
        f.close();
        Config c;
        QString err;
        QVERIFY2(Config::load(conf, &c, &err), qPrintable(err));
        QCoreApplication::addLibraryPath(c.pluginDir);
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

    void launchRefuses()
    {
        // nucleo-launch refuses folders outside <root>/<user>/ and unknown subcommands.
        auto launch = [&](const QStringList &args) {
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("NUCLEO_LAUNCH_CONFIG", m_engine->config().sourceFile);
            p.setProcessEnvironment(env);
            p.start(QStringLiteral(NUCLEO_LAUNCH), args);
            p.waitForFinished(10000);
            return p.exitCode();
        };
        QCOMPARE(launch({"run-local", "--job-dir", QDir::tempPath()}), 126);
        QCOMPARE(launch({"mkdir", "--path", m_engine->config().storageRoot + "/someone_else/x"}), 126);
        QCOMPARE(launch({"mkdir", "--path", m_engine->config().storageRoot + "/" + m_user + "/../escape"}), 126);
        QCOMPARE(launch({"quick", "--app", "demo", "--name", "not_registered"}), 126);
        QCOMPARE(launch({"rm", "-rf", "/"}), 126);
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
        QCOMPARE(mariaSha(j.name), fileSha1(dir + "/job.json")); // the three records agree
        // follow_up: a summary draft whose parent is this job.
        QList<Job> jobs;
        m_engine->listJobs("demo", m_user, m_project, &jobs);
        bool followUp = false;
        for (const Job &x : jobs)
            followUp = followUp || (x.task == "summary" && x.parents == QStringList{j.name} && x.state == JobState::Draft
                                    && x.submittedBy.client == "service");
        QVERIFY(followUp);
    }

    void describeSoftware()
    {
        QProcess p;
        p.start(QStringLiteral(DEMO_TOOLS), {"describe", "--check-software"});
        QVERIFY(p.waitForFinished(10000));
        const QJsonObject d = QJsonDocument::fromJson(p.readAllStandardOutput()).object();
        bool found = false;
        for (const auto &t : d.value("tasks").toArray())
            if (t.toObject().value("task") == "count")
                found = !t.toObject().value("programs").toObject().value("hostname").toString().isEmpty();
        QVERIFY(found);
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
        // The same with the user's own sbatch template.
        const QString tpl = "#!/bin/bash\n#SBATCH --job-name={{JOB_NAME}}\n{{PARTITION_LINE}}\n#SBATCH --ntasks=1\n#SBATCH --cpus-per-task={{CPUS}}\n"
                            "{{CHDIR_LINE}}\n{{OUTPUT_LINE}}\n{{ERROR_LINE}}\n# from the user's template\n{{COMMAND}}\n";
        const Job t = create({{"task", "count"}, {"params", QJsonObject{{"n", 2}, {"delay_ms", 100}}},
                              {"execution", QJsonObject{{"mode", "slurm"}, {"script_template", tpl}}}, {"submit", true}});
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(t.name).state), QStringLiteral("succeeded"), 180000);
        QFile script(jobDir(t.name) + "/slurm_script.sh");
        QVERIFY(script.open(QIODevice::ReadOnly));
        QVERIFY(script.readAll().contains("# from the user's template\nexec "));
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
        // MariaDB: a missing row and a row behind job.json are rebuilt from job.json.
        RecordDb *maria = m_engine->recorder().mariadb("demo", &e);
        QVERIFY2(maria, qPrintable(e));
        QVERIFY(maria->deleteJobRow(m_user, m_project, "J2", &e));
        Job j3 = job("J3");
        j3.state = JobState::Running;
        QVERIFY(maria->upsertJob(j3, {}, "stale", &e));
        QVERIFY(mariaSha("J2").isEmpty());
        report = m_engine->check("demo", m_user, m_project, true);
        QCOMPARE(mariaSha("J2"), fileSha1(jobDir("J2") + "/job.json"));
        QCOMPARE(mariaSha("J3"), fileSha1(jobDir("J3") + "/job.json"));
        QCOMPARE(report.value("issues").toInt(), report.value("repaired").toInt());
        // Every job of the project: the three records agree.
        QList<Job> all;
        m_engine->listJobs("demo", m_user, m_project, &all);
        for (const Job &x : all) {
            const QString sha = fileSha1(jobDir(x.name) + "/job.json");
            QCOMPARE(sqliteSha(x.name), sha);
            QCOMPARE(mariaSha(x.name), sha);
        }
    }

    // ?children=keep: only the job goes; its waiting child stays waiting and still names it (CREMP's old runner).
    void deleteKeepingChildren()
    {
        const Job parent = create({{"task", "count"}, {"params", QJsonObject{{"n", 1}}}});
        const Job child = create({{"task", "count"}, {"params", QJsonObject{{"n", 1}}}, {"parents", QJsonArray{parent.name}}, {"submit", true}});
        QCOMPARE(toString(job(child.name).state), QStringLiteral("waiting"));
        QCOMPARE(m_engine->deleteJob("demo", m_user, m_project, parent.name).code, QStringLiteral("has_children"));
        QVERIFY(m_engine->deleteJob("demo", m_user, m_project, parent.name, Engine::Children::Keep).ok());
        QVERIFY(!QFileInfo::exists(m_engine->jobPath(parent)));
        QTest::qWait(2500); // the scheduler ticks every second
        QCOMPARE(toString(job(child.name).state), QStringLiteral("waiting"));
        QCOMPARE(job(child.name).parents, QStringList{parent.name});
        Job out;
        QVERIFY(m_engine->jobAction("demo", m_user, m_project, child.name, "cancel", m_by, &out).ok()); // tidy: no waiting job left
    }

    void cleanupTestCase() { m_engine->stop(); }
};

QTEST_GUILESS_MAIN(TstEngine)
#include "tst_engine.moc"
