#include "nucleo/core/Job.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/TaskSpec.h"

#include <QJsonDocument>
#include <QTest>

using namespace nucleo;

class TstCore : public QObject {
    Q_OBJECT
private slots:
    void states()
    {
        QCOMPARE(toString(JobState::Finishing), QStringLiteral("finishing"));
        QVERIFY(*jobStateFromString("succeeded") == JobState::Succeeded);
        QVERIFY(!jobStateFromString("completed")); // CREMP's name is not accepted
        QVERIFY(canMove(JobState::Draft, JobState::Waiting));
        QVERIFY(canMove(JobState::Running, JobState::Paused));
        QVERIFY(canMove(JobState::Failed, JobState::Draft));     // rerun
        QVERIFY(!canMove(JobState::Draft, JobState::Running));
        QVERIFY(!canMove(JobState::Succeeded, JobState::Failed));
        QVERIFY(!canMove(JobState::Finishing, JobState::Cancelled));
        QVERIFY(isTerminal(JobState::Cancelled));
        QVERIFY(!isActive(JobState::Draft));
    }

    void jobRoundTrip()
    {
        Job j;
        j.app = "demo"; j.user = "u"; j.project = "P1_x_271126"; j.name = "J3"; j.task = "count";
        j.state = JobState::Running; j.parents = {"J1", "J2"}; j.exitCode = 0;
        j.execution.mode = "slurm"; j.execution.slurmJobId = "42"; j.execution.gpus = 2;
        j.local = {"h", 10, 20};
        Job back;
        QString e;
        QVERIFY2(Job::fromJson(j.toJson(), &back, &e), qPrintable(e));
        QCOMPARE(back.toJson(), j.toJson());
        QJsonObject bad = j.toJson();
        bad["schema"] = 2;
        QVERIFY(!Job::fromJson(bad, &back, &e));
        bad = j.toJson();
        bad["state"] = "held";
        QVERIFY(!Job::fromJson(bad, &back, &e));
    }

    void names()
    {
        QCOMPARE(sanitizeName("Apo ferritin/№1"), QStringLiteral("Apo_ferritin1"));
        QCOMPARE(projectFolderName(3, "grid 2", QDate(2026, 11, 27)), QStringLiteral("P3_grid_2_271126"));
        QCOMPARE(projectFolderName(4, "  ", QDate(2026, 11, 27)), QStringLiteral("P4_271126"));
        QVERIFY(!isSafePathPart(".."));
        QVERIFY(!isSafePathPart("a/b"));
    }

    void taskSpec()
    {
        const auto o = QJsonDocument::fromJson(R"({"schema":1,"task":"t","execution":{"modes":["local","slurm"],"default":"local",
            "slurm":{"partition":"cpu","cpus":2}},
            "params":[{"id":"n","type":"integer","default":3,"min":1,"max":5},
                      {"id":"m","type":"combobox","options":[{"label":"A","value":"a"}],"required":true},
                      {"id":"x","type":"text","required":true,"visible_if":{"param":"m","equals":"b"}},
                      {"id":"src","type":"job_picker","job_types":["t"]}]})").object();
        TaskSpec s;
        QString e;
        QVERIFY2(TaskSpec::fromJson(o, &s, &e), qPrintable(e));
        QJsonObject withDefaults;
        auto errors = s.validate({{"m", "a"}, {"src", "J2"}}, &withDefaults);
        QVERIFY(errors.isEmpty());
        QCOMPARE(withDefaults.value("n").toInt(), 3);
        QCOMPARE(s.jobPickerValues(withDefaults), QStringList{"J2"});
        errors = s.validate({{"n", 9}, {"m", "z"}, {"q", 1}, {"src", "nope"}}, nullptr);
        QCOMPARE(errors.size(), 4); // range, option, unknown, job name
        errors = s.validate({}, nullptr);
        QCOMPARE(errors.size(), 1); // m required; x hidden so not required
        Execution ex;
        QVERIFY(s.resolveExecution({{"mode", "slurm"}, {"cpus", 4}}, &ex, &e));
        QCOMPARE(ex.partition, QStringLiteral("cpu"));
        QCOMPARE(ex.cpus, 4);
        QVERIFY(!s.resolveExecution({{"mode", "cloud"}}, &ex, &e));
        QJsonObject badType = o;
        QJsonArray ps = badType["params"].toArray();
        ps.append(QJsonObject{{"id", "f"}, {"type", "float"}});
        badType["params"] = ps;
        QVERIFY(!TaskSpec::fromJson(badType, &s, &e)); // CREMP's unrendered types are refused
    }
};

QTEST_GUILESS_MAIN(TstCore)
#include "tst_core.moc"
