// App tables (docs/app-tables.md) end to end: a scratch MariaDB database shaped like mff-mx's contract
// (generated hash keys, AUTO_INCREMENT ids, utf8mb4_bin), the service reading rows for a task before it
// starts and applying what the task writes: while it runs, at its end, nested $ref, null in a key,
// insert_only, update_columns, not_in over 500 values, a dropped tail, a refused row, a missing target,
// and applying the same file twice.
#include "Engine.h"
#include "FolderWatch.h"
#include "TableIo.h"

#include "nucleo/core/JsonFile.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

using namespace nucleo;

namespace {
const QString kDb = QStringLiteral("nucleodev_tabletest");
QString sql(const QString &statement, QString *error = nullptr)
{
    QProcess p;
    p.start(QStringLiteral("mariadb"), {"-N", "-B", "-e", statement, kDb});
    p.waitForFinished(30000);
    if (error) *error = QString::fromUtf8(p.readAllStandardError());
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}
}

class TstTables : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir{QStringLiteral(TEST_STORAGE_PARENT "/tables-storage-XXXXXX")};
    std::unique_ptr<Engine> m_engine;
    QString m_user, m_project, m_scanDir;

    Job run(const QString &task, const QJsonObject &params, const QString &until)
    {
        Job j;
        const Result r = m_engine->createJob("tabletest", m_user, m_project, {{"task", task}, {"params", params}, {"submit", true}},
                                             SubmittedBy{m_user, QStringLiteral("cli"), QStringLiteral("test")}, &j);
        if (!r.ok()) qWarning() << r.code << r.message << r.details;
        if (!until.isEmpty()) waitState(j.name, until);
        return j;
    }
    Job job(const QString &name)
    {
        Job j;
        m_engine->getJob("tabletest", m_user, m_project, name, &j);
        return j;
    }
    void waitState(const QString &name, const QString &state)
    {
        QTRY_COMPARE_WITH_TIMEOUT(toString(job(name).state), state, 60000);
    }
    QString lastCause(const QString &name)
    {
        QFile f(m_engine->jobPath(job(name)) + "/events.jsonl");
        f.open(QIODevice::ReadOnly);
        const QList<QByteArray> lines = f.readAll().trimmed().split('\n');
        return QJsonDocument::fromJson(lines.last()).object().value("cause").toString();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        QProcess p;
        p.start(QStringLiteral("mariadb"), {"-e", QStringLiteral("DROP DATABASE IF EXISTS %1; CREATE DATABASE %1").arg(kDb)});
        QVERIFY(p.waitForFinished(10000) && p.exitCode() == 0);
        QString e;
        sql("CREATE TABLE t_folders (id BIGINT AUTO_INCREMENT PRIMARY KEY, path VARCHAR(1024) NOT NULL, owner VARCHAR(64) NOT NULL, "
            "enabled TINYINT NOT NULL DEFAULT 1, scan_state VARCHAR(32) NULL, scan_started_at DATETIME NULL, scan_finished_at DATETIME NULL, "
            "watch TINYINT NOT NULL DEFAULT 0, rescan_requested_at DATETIME NULL, "
            "path_key BINARY(32) AS (UNHEX(SHA2(path, 256))) STORED, UNIQUE KEY uq_path (path_key)) "
            "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;"
            "CREATE TABLE t_dirs (id BIGINT AUTO_INCREMENT PRIMARY KEY, folder_id BIGINT NULL, parent_id BIGINT NULL, path TEXT NOT NULL, "
            "member_path VARCHAR(1024) NOT NULL DEFAULT '', n_files INT NULL, first_seen_at DATETIME NULL, last_seen_at DATETIME NULL, "
            "path_key BINARY(32) AS (UNHEX(SHA2(CONCAT(path, CHAR(0), member_path), 256))) STORED, UNIQUE KEY uq_path (path_key)) "
            "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;"
            "CREATE TABLE t_series (id BIGINT AUTO_INCREMENT PRIMARY KEY, dir_id BIGINT NOT NULL, prefix VARCHAR(255) NOT NULL, run INT NULL, "
            "format VARCHAR(16) NOT NULL, image_count INT NULL, "
            "series_key BINARY(32) AS (UNHEX(SHA2(CONCAT(prefix, CHAR(0), IFNULL(run, ''), CHAR(0), format), 256))) STORED, "
            "UNIQUE KEY uq_series (dir_id, series_key)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;"
            "CREATE TABLE t_files (id BIGINT AUTO_INCREMENT PRIMARY KEY, dir_id BIGINT NOT NULL, name VARCHAR(1024) NOT NULL, size BIGINT NULL, "
            "mtime DATETIME(6) NULL, series_id BIGINT NULL, meta LONGTEXT NULL, first_seen_at DATETIME NULL, last_seen_at DATETIME NULL, "
            "gone_at DATETIME NULL, name_key BINARY(32) AS (UNHEX(SHA2(name, 256))) STORED, UNIQUE KEY uq_name (dir_id, name_key)) "
            "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;", &e);
        QVERIFY2(e.isEmpty(), qPrintable(e));
        // The folder to scan: 600 files (a not_in list over 500 goes through a temporary table).
        m_scanDir = m_dir.path() + "/raw/A";
        QDir().mkpath(m_scanDir);
        for (int i = 0; i < 600; ++i) {
            QFile f(QStringLiteral("%1/img_%2.cbf").arg(m_scanDir).arg(i, 4, 10, QLatin1Char('0')));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(i % 7, 'x'));
        }
        const QString user = qEnvironmentVariable("USER");
        sql(QStringLiteral("INSERT INTO t_folders (path, owner, enabled) VALUES ('%1', '%2', 1), ('%3/raw/B', '%2', 0), ('%3/raw/C', 'someone_else', 1)")
                .arg(m_scanDir, user, m_dir.path()), &e);
        QVERIFY2(e.isEmpty(), qPrintable(e));
        // The target: this user's own MariaDB login (unix socket), in a 0600 login file.
        const QString login = m_dir.path() + "/scratch.login";
        QFile lf(login);
        QVERIFY(lf.open(QIODevice::WriteOnly));
        lf.write(QStringLiteral("# test target\nuser=%1\nsocket=/run/mysqld/mysqld.sock\ndatabase=%2\n").arg(user, kDb).toUtf8());
        lf.close();
        QFile::setPermissions(login, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const QString conf = m_dir.path() + "/nucleo.conf";
        QFile f(conf);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral("[storage]\nroot=%1/storage\n[apps]\nregistration_dirs=%2\n[local]\nmax_cpus=4\nmax_jobs=4\n"
                               "[access]\nusers_group=DomainUsers\n"
                               "[mariadb]\nuser=%5\nsocket=/run/mysqld/mysqld.sock\ndatabase_prefix=nucleodev_test_\n"
                               "[paths]\nnucleo_run=%3\nnucleo_launch=%4\nplugins=%6\n"
                               "[table_target.scratch]\nlogin_file=%7\napps=tabletest\n"
                               "[folder_watch.tabletest]\nuser=%5\ninterval_s=1\nnightly=off\nmax_running=1\n")
                    .arg(m_dir.path(), QStringLiteral(TABLES_APPS_DIR), QStringLiteral(NUCLEO_RUN), QStringLiteral(NUCLEO_LAUNCH), user,
                         QStringLiteral(PLUGIN_DIR), login).toUtf8());
        f.close();
        Config c;
        QVERIFY2(Config::load(conf, &c, &e), qPrintable(e));
        QCOMPARE(c.tableTargets.value("scratch").apps, QStringList{"tabletest"});
        QCoreApplication::addLibraryPath(c.pluginDir);
        QDir().mkpath(c.storageRoot);
        m_engine = std::make_unique<Engine>(c);
        QVERIFY2(m_engine->start(&e), qPrintable(e));
        m_user = m_engine->serviceUser();
        Project pr;
        QVERIFY(m_engine->createProject("tabletest", m_user, "tables", &pr).ok());
        m_project = pr.folder;
    }

    void loginFileMustBePrivate()
    {
        const QString open = m_dir.path() + "/open.login";
        QFile f(open);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("user=x\ndatabase=y\n");
        f.close();
        QFile::setPermissions(open, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadOther);
        TableLogin l;
        QString e;
        QVERIFY(!TableLogin::load(open, &l, &e));
        QVERIFY2(e.contains("0600"), qPrintable(e));
    }

    void datetimes()
    {
        QString s;
        QVERIFY(sqlDatetime("2026-11-30T10:11:12Z", &s));
        QCOMPARE(s, QString("2026-11-30 10:11:12.000000"));
        QVERIFY(sqlDatetime("2026-11-30T10:11:12.5+01:30", &s));
        QCOMPARE(s, QString("2026-11-30 08:41:12.500000"));
        QVERIFY(!sqlDatetime("30/11/2026 10:11", &s));
        QVERIFY(!sqlDatetime("2026-11-30T10:11:12", &s)); // no zone: refused, never guessed
    }

    void firstScan()
    {
        const Job j = run("scan", {}, "succeeded");
        const QString dir = m_engine->jobPath(job(j.name));
        // Read before the start: only this user's enabled folder; datetimes in the stated form, NULL as null.
        QFile in(dir + "/table_input_folders.jsonl");
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = in.readAll().trimmed().split('\n');
        QCOMPARE(lines.size(), 1);
        const QJsonObject row = QJsonDocument::fromJson(lines.first()).object();
        QCOMPARE(row.value("path").toString(), m_scanDir);
        QVERIFY(row.value("scan_started_at").isNull());
        QVERIFY(row.value("id").isDouble());
        QCOMPARE(sql("SELECT COUNT(*) FROM t_dirs"), QString("1"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files"), QString("600"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_series WHERE run IS NULL AND image_count = 600"), QString("1"));
        // Nested $ref: every file points at the series, found through its directory.
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files f JOIN t_series s ON f.series_id = s.id JOIN t_dirs d ON f.dir_id = d.id AND s.dir_id = d.id"),
                 QString("600"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE gone_at IS NULL AND meta = '{\"n\":1}'"), QString("600"));
        QCOMPARE(sql("SELECT scan_state FROM t_folders WHERE path = '" + m_scanDir + "'"), QString("done"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_folders WHERE scan_state IS NULL"), QString("2")); // disabled, someone else's
        QJsonObject state;
        QVERIFY(readJsonObject(dir + "/tables_state.json", &state, nullptr));
        QCOMPARE(state.value("offset").toDouble(), double(QFileInfo(dir + "/tables.jsonl").size()));
        QCOMPARE(state.value("upserted").toInt(), 602);
        QVERIFY(state.value("error").isNull());
    }

    void secondScanMarksGone()
    {
        QTest::qWait(1100); // a later scan time
        for (int i = 0; i < 5; ++i) QVERIFY(QFile::remove(QStringLiteral("%1/img_%2.cbf").arg(m_scanDir).arg(i, 4, 10, QLatin1Char('0'))));
        QFile n(m_scanDir + "/new.cbf");
        QVERIFY(n.open(QIODevice::WriteOnly));
        n.close();
        const Job j = run("scan", {}, "succeeded");
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files"), QString("601"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE gone_at IS NOT NULL"), QString("5"));
        // insert_only: first_seen_at kept from the first scan, last_seen_at moved.
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE first_seen_at < last_seen_at"), QString("595"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_dirs WHERE first_seen_at < last_seen_at"), QString("1"));
        // The second read gives the first scan's time in the stated UTC form.
        QFile in(m_engine->jobPath(job(j.name)) + "/table_input_folders.jsonl");
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QString started = QJsonDocument::fromJson(in.readAll().trimmed()).object().value("scan_started_at").toString();
        QVERIFY2(QRegularExpression("^\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d\\.000000Z$").match(started).hasMatch(), qPrintable(started));
    }

    void applyingTwiceChangesNothing()
    {
        QList<Job> jobs;
        m_engine->listJobs("tabletest", m_user, m_project, &jobs);
        const Job last = jobs.last();
        const QString before = sql("SELECT COUNT(*), SUM(gone_at IS NOT NULL), MIN(first_seen_at), MAX(last_seen_at) FROM t_files");
        const QString dir = m_engine->jobPath(last);
        QVERIFY(QFile::remove(dir + "/tables_state.json")); // as after a crash before the state was written
        TablesApply req;
        req.app = "tabletest";
        req.jobDir = dir;
        req.tables = m_engine->apps().value("tabletest").appTables;
        req.config = m_engine->config();
        req.includeTail = true;
        const TablesOutcome o = applyTables(req);
        QVERIFY2(o.error.isEmpty(), qPrintable(o.error));
        QCOMPARE(sql("SELECT COUNT(*), SUM(gone_at IS NOT NULL), MIN(first_seen_at), MAX(last_seen_at) FROM t_files"), before);
    }

    void rowsAppearWhileTheJobRuns()
    {
        const Job j = run("scan", {{"mode", "slow"}}, "running");
        QTRY_COMPARE_WITH_TIMEOUT(sql("SELECT COUNT(*) FROM t_files WHERE name = 'slow-marker'"), QString("1"), 10000);
        QCOMPARE(toString(job(j.name).state), QString("running"));
        waitState(j.name, "succeeded");
    }

    void freshReadWhileRunning()
    {
        const Job j = run("scan", {{"mode", "fresh_read"}}, "succeeded");
        QJsonObject out;
        QVERIFY(readJsonObject(m_engine->jobPath(job(j.name)) + "/outputs.json", &out, nullptr));
        const QJsonObject r = out.value("results").toObject().value("fresh").toObject();
        QVERIFY2(r.value("ok1").toBool() && r.value("ok2").toBool(), qPrintable(r.value("e1").toString() + r.value("e2").toString()));
        QCOMPARE(r.value("folders").toInt(), 2);  // every enabled folder, read now
        // This folder's files, through in_table on dirs (earlier checks added rows: count them in the database).
        QCOMPARE(QString::number(r.value("files").toInt()),
                 sql("SELECT COUNT(*) FROM t_files f JOIN t_dirs d ON f.dir_id = d.id WHERE d.path = '" + m_scanDir + "'"));
        QVERIFY(r.value("files").toInt() >= 601);
        QVERIFY(!r.value("ok3").toBool());        // a target that is not configured: false, never an empty answer
        QVERIFY2(r.value("error3").toString().contains("not configured"), qPrintable(r.value("error3").toString()));
        QVERIFY(QDir(m_engine->jobPath(job(j.name))).entryList({"table_request_*", "table_reply_*"}).isEmpty());
    }

    void uncommittedTailOfAFailedJobIsDropped()
    {
        const Job j = run("scan", {{"mode", "fail_tail"}}, "failed");
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE name = 'tail-only.cbf'"), QString("0"));
        QCOMPARE(sql("SELECT scan_state FROM t_folders WHERE path = '" + m_scanDir + "'"), QString("done")); // committed before
        QJsonObject state;
        QVERIFY(readJsonObject(m_engine->jobPath(job(j.name)) + "/tables_state.json", &state, nullptr));
        QVERIFY(state.value("dropped_bytes").toDouble() > 0);
        QVERIFY(state.value("final").toBool());
    }

    void refusedRowFailsTheJob()
    {
        const Job j = run("scan", {{"mode", "bad_column"}}, "failed");
        QCOMPARE(lastCause(j.name), QString("tables_not_recorded"));
        QVERIFY2(job(j.name).error.contains("nosuch"), qPrintable(job(j.name).error));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE name = 'bad'"), QString("0"));
    }

    void missingTargetFailsBeforeTheStart()
    {
        const Job j = run("missing", {}, "failed");
        QCOMPARE(lastCause(j.name), QString("table_inputs_failed"));
        QVERIFY2(job(j.name).error.contains("not configured"), qPrintable(job(j.name).error));
        QVERIFY(!QFileInfo::exists(m_engine->jobPath(job(j.name)) + "/stdout.log")); // never started
    }

    // Rows per second for a scan-shaped file: 100 directories, nested $ref on every file row, a commit per directory.
    // 20,000 files by default; NUCLEO_TABLES_BENCH=<n> for more.
    void throughput()
    {
        const int n = qEnvironmentVariableIsSet("NUCLEO_TABLES_BENCH") ? qEnvironmentVariableIntValue("NUCLEO_TABLES_BENCH") : 20000;
        const QString dir = m_dir.path() + "/bench";
        QDir().mkpath(dir);
        QFile out(dir + "/tables.jsonl");
        QVERIFY(out.open(QIODevice::WriteOnly));
        const QString root = m_dir.path() + "/bench-tree/a-rather-long/path/to/the/raw/data/of/a/visit";
        for (int d = 0; d < 100; ++d) {
            const QJsonObject key{{"path", QStringLiteral("%1/dir_%2").arg(root).arg(d)}, {"member_path", ""}};
            auto line = [&](const QJsonObject &o) { out.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n'); };
            line({{"op", "upsert"}, {"table", "dirs"}, {"row", QJsonObject{{"path", key.value("path")}, {"member_path", ""}, {"n_files", n / 100}}}});
            const QJsonObject dirRef{{"$ref", QJsonObject{{"table", "dirs"}, {"key", key}}}};
            line({{"op", "upsert"}, {"table", "series"}, {"row", QJsonObject{{"dir_id", dirRef}, {"prefix", "img"}, {"run", 1}, {"format", "cbf"}}}});
            const QJsonObject seriesRef{{"$ref", QJsonObject{{"table", "series"}, {"key", QJsonObject{{"dir_id", dirRef}, {"prefix", "img"}, {"run", 1}, {"format", "cbf"}}}}}};
            for (int i = 0; i < n / 100; ++i)
                line({{"op", "upsert"}, {"table", "files"}, {"row", QJsonObject{{"dir_id", dirRef}, {"name", QStringLiteral("img_%1.cbf").arg(i, 6, 10, QLatin1Char('0'))},
                                                                              {"size", 6291456}, {"mtime", "2026-11-30T10:11:12.123456Z"}, {"series_id", seriesRef},
                                                                              {"last_seen_at", "2026-11-30T10:11:12Z"}}}});
            out.write("{\"op\":\"commit\"}\n");
        }
        out.close();
        TablesApply req;
        req.app = "tabletest";
        req.jobDir = dir;
        req.tables = m_engine->apps().value("tabletest").appTables;
        req.config = m_engine->config();
        QElapsedTimer t;
        t.start();
        const TablesOutcome o = applyTables(req);
        const double s = t.elapsed() / 1000.0;
        QVERIFY2(o.error.isEmpty(), qPrintable(o.error));
        qInfo().noquote() << QStringLiteral("%1 file rows (%2 MB of tables.jsonl) applied in %3 s: %4 rows/s")
                                 .arg(n).arg(QFileInfo(dir + "/tables.jsonl").size() / 1e6, 0, 'f', 1).arg(s, 0, 'f', 1).arg(n / s, 0, 'f', 0);
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files f JOIN t_dirs d ON f.dir_id = d.id WHERE d.path LIKE '" + root + "%'"), QString::number(n / 100 * 100));
    }

    // folder_watch: Nucleo starts the scans itself. Two new folders on one file server: scanned one after the
    // other; a rescan asked after the last scan started: scanned again; "rescan all": every folder again.
    void folderWatch()
    {
        FolderWatch *w = m_engine->folderWatch("tabletest");
        QVERIFY(w);
        QStringList paths;
        for (int d = 1; d <= 2; ++d) {
            const QString p = m_dir.path() + QStringLiteral("/raw/W%1").arg(d);
            QDir().mkpath(p);
            for (int i = 0; i < d + 2; ++i) {
                QFile f(QStringLiteral("%1/w_%2.cbf").arg(p).arg(i));
                QVERIFY(f.open(QIODevice::WriteOnly));
            }
            paths << p;
        }
        QCOMPARE(FolderWatch::fileServerOf(paths.at(0)), FolderWatch::fileServerOf(paths.at(1)));
        QVERIFY(!FolderWatch::fileServerOf(paths.at(0)).isEmpty());
        QString e;
        sql(QStringLiteral("INSERT INTO t_folders (path, owner, enabled, watch) VALUES ('%1', 'x', 1, 1), ('%2', 'x', 1, 1)")
                .arg(paths.at(0), paths.at(1)), &e);
        QVERIFY2(e.isEmpty(), qPrintable(e));
        QTRY_COMPARE_WITH_TIMEOUT(sql("SELECT COUNT(*) FROM t_folders WHERE watch = 1 AND scan_state = 'done'"), QString("2"), 60000);
        const QString project = w->status().value("project").toString();
        QVERIFY(!project.isEmpty());
        auto scans = [&] {
            QList<Job> jobs, out;
            m_engine->listJobs("tabletest", m_user, project, &jobs);
            for (const Job &j : jobs) if (j.task == "scan_one") out << j;
            return out;
        };
        QTRY_COMPARE_WITH_TIMEOUT(scans().size(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(isTerminal(scans().at(1).state), 30000);
        const QList<Job> first = scans();
        for (const Job &j : first) {
            QCOMPARE(toString(j.state), QString("succeeded"));
            QCOMPARE(j.submittedBy.client, QString("service"));
        }
        // One file server: the second started after the first ended.
        QVERIFY2(first.at(1).started >= first.at(0).ended, qPrintable(first.at(0).ended + " / " + first.at(1).started));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files f JOIN t_dirs d ON f.dir_id = d.id WHERE d.path LIKE '" + m_dir.path() + "/raw/W%'"),
                 QString("7"));
        // A rescan asked after the last scan started.
        QTest::qWait(1100);
        sql(QStringLiteral("UPDATE t_folders SET rescan_requested_at = scan_started_at + INTERVAL 1 SECOND WHERE path = '%1'").arg(paths.at(0)), &e);
        QVERIFY2(e.isEmpty(), qPrintable(e));
        QTRY_COMPARE_WITH_TIMEOUT(scans().size(), 3, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(isTerminal(scans().at(2).state), 30000);
        QCOMPARE(toString(scans().at(2).state), QString("succeeded"));
        QCOMPARE(scans().at(2).title, QString("W1"));
        QTest::qWait(3000); // the request is older than the new scan: not due again
        QCOMPARE(scans().size(), 3);
        // Every folder again (the nightly rescan).
        w->rescanAll();
        QTRY_COMPARE_WITH_TIMEOUT(scans().size(), 5, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(isTerminal(scans().at(4).state) && isTerminal(scans().at(3).state), 30000);
        QCOMPARE(m_engine->status().value("folder_watch").toArray().first().toObject().value("pending").toInt(), 0);
        // max_running=1: never two scans at once.
        const QList<Job> all = scans();
        for (int i = 1; i < all.size(); ++i) QVERIFY(all.at(i).started >= all.at(i - 1).ended);
    }

    void cleanupTestCase() { if (m_engine) m_engine->stop(); }
};

QTEST_GUILESS_MAIN(TstTables)
#include "tst_tables.moc"
