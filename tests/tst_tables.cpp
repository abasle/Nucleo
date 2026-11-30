// App tables (docs/app-tables.md) end to end: a scratch MariaDB database shaped like mff-mx's contract
// (generated hash keys, AUTO_INCREMENT ids, utf8mb4_bin), the service reading rows for a task before it
// starts and applying what the task writes: while it runs, at its end, nested $ref, null in a key,
// insert_only, update_columns, not_in over 500 values, a dropped tail, a refused row, a missing target,
// and applying the same file twice.
#include "Engine.h"
#include "TableIo.h"

#include "nucleo/core/JsonFile.h"

#include <QElapsedTimer>
#include <QFile>
#include <QHttpServer>
#include <QHttpServerResponse>
#include <QTcpServer>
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
    // Plays an MFF service route: POST {"user","app","quick","args"} with the Bearer token -> {"rows": [...]}.
    QHttpServer m_route;
    QTcpServer *m_routeTcp = nullptr;
    QJsonObject m_routeLast;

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
            "rescan_requested_at DATETIME NULL, "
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
            "gone_at DATETIME NULL, tag VARCHAR(64) NULL, name_key BINARY(32) AS (UNHEX(SHA2(name, 256))) STORED, UNIQUE KEY uq_name (dir_id, name_key)) "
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
        // The service route and its token.
        m_route.route("/rows", QHttpServerRequest::Method::Post, [this](const QHttpServerRequest &req) {
            if (req.value("authorization") != "Bearer route-token-for-the-test")
                return QHttpServerResponse(QHttpServerResponse::StatusCode::Unauthorized);
            m_routeLast = QJsonDocument::fromJson(req.body()).object();
            const QJsonObject a = m_routeLast.value("args").toObject();
            return QHttpServerResponse(QJsonObject{{"rows", QJsonArray{QJsonObject{{"who", a.value("who")}, {"n", a.value("n")}},
                                                                        QJsonObject{{"who", a.value("who")}, {"n", 2}}}}});
        });
        m_route.route("/fail", QHttpServerRequest::Method::Post, [](const QHttpServerRequest &) {
            return QHttpServerResponse(QHttpServerResponse::StatusCode::InternalServerError);
        });
        m_routeTcp = new QTcpServer(this);
        QVERIFY(m_routeTcp->listen(QHostAddress::LocalHost, 0) && m_route.bind(m_routeTcp));
        const QString routeToken = m_dir.path() + "/route.token";
        QFile rt(routeToken);
        QVERIFY(rt.open(QIODevice::WriteOnly));
        rt.write("route-token-for-the-test\n");
        rt.close();
        QFile::setPermissions(routeToken, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const QString routes = QStringLiteral("[service_source.science]\nurl=http://127.0.0.1:%1/rows\ntoken_file=%2\napps=tabletest\n"
                                              "[service_source.broken]\nurl=http://127.0.0.1:%1/fail\ntoken_file=%2\napps=tabletest\n")
                                   .arg(m_routeTcp->serverPort()).arg(routeToken);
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
                               "[access]\nusers_group=DomainUsers\nadmins=%5\n"
                               "[mariadb]\nuser=%5\nsocket=/run/mysqld/mysqld.sock\ndatabase_prefix=nucleodev_test_\n"
                               "[paths]\nnucleo_run=%3\nnucleo_launch=%4\nplugins=%6\n"
                               "[table_target.scratch]\nlogin_file=%7\napps=tabletest\nusers=%5\n%8")
                    .arg(m_dir.path(), QStringLiteral(TABLES_APPS_DIR), QStringLiteral(NUCLEO_RUN), QStringLiteral(NUCLEO_LAUNCH), user,
                         QStringLiteral(PLUGIN_DIR), login, routes).toUtf8());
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

    void targetUsers()
    {
        // Only the listed users' jobs may read or write through the target.
        QVERIFY(tableTargetProblem(m_engine->config(), "tabletest", "scratch", m_user).isEmpty());
        QVERIFY(tableTargetProblem(m_engine->config(), "tabletest", "scratch", "someone_else").contains("users"));
        QVERIFY(tableTargetProblem(m_engine->config(), "demo", "scratch", m_user).contains("apps"));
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
        req.user = m_user;
        req.jobDir = dir;
        req.tables = m_engine->apps().value("tabletest").appTables;
        req.config = m_engine->config();
        req.includeTail = true;
        TablesApply other = req;
        other.user = "someone_else";
        const TablesOutcome refused = applyTables(other); // [table_target] users: refused, nothing applied
        QVERIFY2(refused.error.contains("users"), qPrintable(refused.error));
        QVERIFY(QFile::remove(dir + "/tables_state.json"));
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

    // A cancelled job passes through finishing while its committed rows are applied (app-tables.md §6).
    QJsonObject quick(const QString &name, const QJsonObject &args, Result *result = nullptr)
    {
        bool done = false;
        QJsonObject out;
        Result r;
        m_engine->quick("tabletest", m_user, name, args, [&](const Result &res, const QJsonObject &o) { r = res; out = o; done = true; });
        QTest::qWaitFor([&] { return done; }, 30000);
        if (result) *result = r;
        return out;
    }

    // Quick requests read tables before they run (quick_table_inputs) and write through the service.
    void quickRequestsReadAndWrite()
    {
        Result r;
        const QString id = sql("SELECT id FROM t_folders WHERE path = '" + m_scanDir + "'");
        const QJsonObject o = quick("rows", {{"id", id.toLongLong()}, {"table_inputs", QJsonObject{{"forged", QJsonArray{1, 2}}}}}, &r);
        QVERIFY2(r.ok(), qPrintable(r.message));
        // m_user is an admin here: "admin_sees_all" drops the ${user} condition; without it the rows are the user's.
        QCOMPARE(QString::number(o.value("mine").toArray().size()), sql("SELECT COUNT(*) FROM t_folders"));
        QCOMPARE(QString::number(o.value("filtered").toArray().size()), sql("SELECT COUNT(*) FROM t_folders WHERE owner = '" + m_user + "'"));
        QVERIFY(o.value("filtered").toArray().size() < o.value("mine").toArray().size());
        QCOMPARE(o.value("one").toArray().size(), 1);                              // ${arg:id}
        QCOMPARE(o.value("one").toArray().first().toObject().value("path").toString(), m_scanDir);
        QVERIFY(o.value("forged").toArray().isEmpty());                             // a client's table_inputs never arrive
        quick("broken", {}, &r);
        QCOMPARE(r.code, QStringLiteral("table_inputs_failed"));                    // a failed read: the request does not run
        QVERIFY2(r.message.contains("not configured"), qPrintable(r.message));
        // Writes: applied before the answer; {"$user"} is the requesting user; a refused row writes nothing at all.
        const QJsonObject w = quick("write", {{"path", m_scanDir}}, &r);
        QVERIFY2(r.ok(), qPrintable(r.message));
        QCOMPARE(w.value("table_writes").toObject().value("rows").toInt(), 1);
        QVERIFY(!w.contains("_table_writes"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE name = '" + m_user + "' AND size = 1"), QString("1"));
        sql("DELETE FROM t_files WHERE name = '" + m_user + "'");
        quick("write", {{"path", m_scanDir}, {"bad", true}}, &r);
        QCOMPARE(r.code, QStringLiteral("tables_not_recorded"));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE name = '" + m_user + "'"), QString("0"));
        // user_columns: a literal name is refused (and nothing of the request is written); {"$user"} is the user.
        quick("write", {{"path", m_scanDir}, {"tag", "someone_else"}}, &r);
        QCOMPARE(r.code, QStringLiteral("tables_not_recorded"));
        QVERIFY2(r.message.contains("only {\"$user\": true}"), qPrintable(r.message));
        QCOMPARE(sql("SELECT COUNT(*) FROM t_files WHERE name IN ('tagged', '" + m_user + "')"), QString("0"));
        quick("write", {{"path", m_scanDir}, {"tag", "$user"}}, &r);
        QVERIFY2(r.ok(), qPrintable(r.message));
        QCOMPARE(sql("SELECT tag FROM t_files WHERE name = 'tagged'"), m_user);
    }

    // Rows from an MFF service route (the projects a user may see, answered by Science's own code).
    void quickRequestsReadAServiceRoute()
    {
        Result r;
        const QString id = sql("SELECT id FROM t_folders WHERE path = '" + m_scanDir + "'");
        const QJsonObject o = quick("svc", {{"n", 7}, {"id", id.toLongLong()}}, &r);
        QVERIFY2(r.ok(), qPrintable(r.message));
        QCOMPARE(o.value("projects").toArray().size(), 2);
        QCOMPARE(o.value("projects").toArray().first().toObject().value("who").toString(), m_user); // ${user}
        QCOMPARE(o.value("projects").toArray().first().toObject().value("n").toInt(), 7);            // ${arg:n}
        QCOMPARE(m_routeLast.value("user").toString(), m_user);
        QCOMPARE(m_routeLast.value("quick").toString(), QString("svc"));
        QCOMPARE(o.value("f").toArray().size(), 1); // a table read in the same request
        quick("svcbroken", {}, &r);
        QCOMPARE(r.code, QStringLiteral("table_inputs_failed"));
        QVERIFY2(r.message.contains("answered 500"), qPrintable(r.message));
        quick("svcmissing", {}, &r);
        QCOMPARE(r.code, QStringLiteral("table_inputs_failed"));
        QVERIFY2(r.message.contains("not configured"), qPrintable(r.message));
    }

    void cancelledJobHasItsRowsBeforeItSaysCancelled()
    {
        const Job j = run("scan", {{"mode", "wait_cancel"}}, "running");
        const QString dir = m_engine->jobPath(job(j.name));
        QTRY_VERIFY_WITH_TIMEOUT(QFile(dir + "/tables.jsonl").open(QIODevice::ReadOnly)
                                     && QFile(dir + "/tables.jsonl").size() > 0, 20000);
        QTRY_VERIFY_WITH_TIMEOUT([&] { QFile f(dir + "/tables.jsonl"); f.open(QIODevice::ReadOnly); return f.readAll().contains("{\"op\":\"commit\"}"); }(), 20000);
        const QString runId = job(j.name).runId;
        QString atCancel = "not seen";
        auto c = connect(m_engine.get(), &Engine::jobChanged, this, [&](const nucleo::Job &x) {
            if (x.name == j.name && x.state == JobState::Cancelled)
                atCancel = sql("SELECT COUNT(*) FROM t_files WHERE name = 'cancel-marker-" + runId + "'");
        });
        Job out;
        QVERIFY(m_engine->jobAction("tabletest", m_user, m_project, j.name, "cancel", SubmittedBy{m_user, "cli", "test"}, &out).ok());
        waitState(j.name, "cancelled");
        disconnect(c);
        QCOMPARE(atCancel, QString("1"));
        // Its events: running -> finishing (cancel) -> cancelled (cancel).
        QFile ev(dir + "/events.jsonl");
        QVERIFY(ev.open(QIODevice::ReadOnly));
        const QByteArray all = ev.readAll();
        QVERIFY(all.contains("\"from\":\"running\",\"time\"") || all.contains("\"to\":\"finishing\""));
        QVERIFY2(all.contains("\"cause\":\"cancel\",\"from\":\"finishing\""), all.constData());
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
        req.user = m_user;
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

    void cleanupTestCase() { if (m_engine) m_engine->stop(); }
};

QTEST_GUILESS_MAIN(TstTables)
#include "tst_tables.moc"
