#include "nucleo/core/Commands.h"
#include "nucleo/core/Job.h"
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Skill.h"
#include "nucleo/core/TaskSpec.h"

#include <QJsonDocument>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace nucleo;

class TstCore : public QObject {
    Q_OBJECT
private slots:
    // The service's read guard: files in a user's folders are read only if they and their folders are the user's.
    void userFolderGuard()
    {
        QTemporaryDir root;
        const QString user = qEnvironmentVariable("USER");
        const QString jobDir = root.path() + "/" + user + "/P1_x_010126/J1";
        QVERIFY(QDir().mkpath(jobDir));
        QFile log(jobDir + "/stdout.log");
        QVERIFY(log.open(QIODevice::WriteOnly));
        log.write("mine\n");
        log.close();
        QFile own(root.path() + "/secret.json");
        QVERIFY(own.open(QIODevice::WriteOnly));
        own.write("{\"secret\": 1}");
        own.close();
        installUserFolderGuard(root.path());
        QFile f;
        QVERIFY(openForRead(jobDir + "/stdout.log", &f, nullptr));                  // the user's own file
        QCOMPARE(f.readAll(), QByteArray("mine\n"));
        f.close();
        QVERIFY(QFile::link(root.path() + "/secret.json", jobDir + "/stderr.log"));  // a log made a link
        QString e;
        QFile g;
        QVERIFY(!openForRead(jobDir + "/stderr.log", &g, &e));
        QJsonObject o;
        QVERIFY(!readJsonObject(jobDir + "/stderr.log", &o, &e));
        QVERIFY(QFile::link("/etc", root.path() + "/" + user + "/P2_y_010126"));     // a folder made a link to root's
        QFile h;
        QVERIFY2(!openForRead(root.path() + "/" + user + "/P2_y_010126/hostname", &h, &e), qPrintable(e));
        QVERIFY2(e.startsWith("refused"), qPrintable(e)); // root's file, in root's folder
        QFile n;
        QVERIFY(openForRead(root.path() + "/secret.json", &n, nullptr));            // outside users' folders: as usual
        installUserFolderGuard(QString());
    }

    void states()
    {
        QCOMPARE(toString(JobState::Finishing), QStringLiteral("finishing"));
        QVERIFY(*jobStateFromString("succeeded") == JobState::Succeeded);
        QVERIFY(!jobStateFromString("completed")); // CREMP's name is not accepted
        QVERIFY(canMove(JobState::Draft, JobState::Waiting));
        QVERIFY(canMove(JobState::Running, JobState::Paused));
        QVERIFY(canMove(JobState::Failed, JobState::Draft));     // rerun
        QVERIFY(canMove(JobState::Finishing, JobState::Cancelled)); // a cancel waits for its committed rows
        QVERIFY(!canMove(JobState::Draft, JobState::Running));
        QVERIFY(!canMove(JobState::Succeeded, JobState::Failed));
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
        QCOMPARE(s.validate({}, nullptr, false).size(), 0); // a draft may leave required parameters empty
        QCOMPARE(s.validate({{"n", 9}}, nullptr, false).size(), 1); // ranges are still checked
        Execution ex;
        QVERIFY(s.resolveExecution({{"mode", "slurm"}, {"cpus", 4}}, &ex, &e));
        QCOMPARE(ex.partition, QStringLiteral("cpu"));
        QCOMPARE(ex.cpus, 4);
        QVERIFY(!s.resolveExecution({{"mode", "cloud"}}, &ex, &e));
        QVERIFY(s.resolveExecution({{"mode", "slurm"}, {"nodelist", "gpu5"}}, &ex, &e));
        QCOMPARE(ex.nodelist, QStringLiteral("gpu5"));
        Job sj;
        sj.app = "a"; sj.project = "P1_x_010126"; sj.name = "J1"; sj.execution = ex;
        Registration reg;
        reg.toolsProgram = "/bin/true";
        QVERIFY(slurmScript(sj, reg, "/tmp/j", "/bin/nucleo-run").contains("#SBATCH --nodelist=gpu5\n"));
        QVERIFY(!s.resolveExecution({{"mode", "slurm"}, {"nodelist", "gpu5; rm -rf /"}}, &ex, &e)); // node names only
        // CREMP's default template puts line tokens back to back: each set one carries its own newline.
        {
            const QString cremp = "#!/bin/bash\n#SBATCH --job-name={{JOB_NAME}}\n{{PARTITION_LINE}}{{NODELIST_LINE}}#SBATCH --ntasks={{CPUS}}\n"
                                  "{{GRES_LINE}}{{CHDIR_LINE}}{{OUTPUT_LINE}}{{ERROR_LINE}}\n{{COMMAND}}";
            Execution cx;
            QVERIFY2(s.resolveExecution({{"mode", "slurm"}, {"nodelist", "gpu5"}, {"cpus", 7}, {"script_template", cremp}}, &cx, &e), qPrintable(e));
            Job cj;
            cj.app = "a"; cj.project = "P1_x_010126"; cj.name = "J1"; cj.execution = cx;
            Registration creg;
            creg.toolsProgram = "/bin/true";
            const QString out = slurmScript(cj, creg, "/tmp/j", "/bin/nucleo-run");
            QVERIFY2(out.contains("#SBATCH --partition=cpu\n#SBATCH --nodelist=gpu5\n#SBATCH --ntasks=7\n#SBATCH --chdir=/tmp/j\n"
                                  "#SBATCH --output=/tmp/j/slurm.out\n#SBATCH --error=/tmp/j/slurm.err\n\nexec ")
                     && out.endsWith("\n") && !out.contains("--gres"), qPrintable(out));
        }
        // The user's own sbatch template: required tokens, no unknown ones, filled by Nucleo.
        const QString tpl = "#!/bin/bash\n#SBATCH --job-name={{JOB_NAME}}\n{{PARTITION_LINE}}\n{{NODELIST_LINE}}\n#SBATCH --cpus-per-task={{CPUS}}\n"
                            "#SBATCH --mem={{MEM_MB}}M\n{{GRES_LINE}}\n#SBATCH --time={{WALLTIME}}\n{{CHDIR_LINE}}\n{{OUTPUT_LINE}}\n{{ERROR_LINE}}\n"
                            "{{MODULES}}\n{{ENV_VARS}}\n# site extra\n{{COMMAND}}\n";
        QVERIFY2(s.resolveExecution({{"mode", "slurm"}, {"nodelist", "gpu5"}, {"cpus", 3}, {"script_template", tpl}}, &ex, &e), qPrintable(e));
        sj.execution = ex;
        const QString filled = slurmScript(sj, reg, "/tmp/j", "/bin/nucleo-run");
        QVERIFY2(filled.contains("#SBATCH --job-name=a_P1_J1\n") && filled.contains("#SBATCH --partition=cpu\n") && filled.contains("#SBATCH --nodelist=gpu5\n")
                 && filled.contains("#SBATCH --cpus-per-task=3\n") && filled.contains("#SBATCH --output=/tmp/j/slurm.out\n")
                 && filled.contains("#SBATCH --error=/tmp/j/slurm.err\n") && filled.contains("# site extra\nexec ") && filled.contains("/bin/nucleo-run")
                 && !filled.contains("{{"), qPrintable(filled));
        QVERIFY(!s.resolveExecution({{"mode", "slurm"}, {"script_template", QString(tpl).remove("{{COMMAND}}")}}, &ex, &e));
        QVERIFY(e.contains("{{COMMAND}}"));
        QVERIFY(!s.resolveExecution({{"mode", "slurm"}, {"script_template", tpl + "{{TASK_EXTRA}}\n"}}, &ex, &e));
        QVERIFY(e.contains("TASK_EXTRA"));
        QVERIFY(!s.resolveExecution({{"mode", "slurm"}, {"script_template", QString(tpl).remove("#!/bin/bash\n")}}, &ex, &e));
        QJsonObject badType = o;
        QJsonArray ps = badType["params"].toArray();
        ps.append(QJsonObject{{"id", "f"}, {"type", "float"}});
        badType["params"] = ps;
        QVERIFY(!TaskSpec::fromJson(badType, &s, &e)); // CREMP's unrendered types are refused
    }

    // AI skills (docs/ai-link.md §3): mff-ai's SKILL.md format plus skill.json, every field checked.
    void skills()
    {
        QTemporaryDir tmp;
        auto write = [&](const QString &name, const QByteArray &md, const QByteArray &json, const QString &extra = {}) {
            const QString d = tmp.path() + QLatin1Char('/') + name;
            QDir(d).removeRecursively();
            QDir().mkpath(d);
            QFile f(d + QStringLiteral("/SKILL.md"));
            if (!f.open(QIODevice::WriteOnly)) return QString();
            f.write(md);
            f.close();
            QFile g(d + QStringLiteral("/skill.json"));
            if (!g.open(QIODevice::WriteOnly)) return QString();
            g.write(json);
            g.close();
            if (!extra.isEmpty()) { QFile h(d + QLatin1Char('/') + extra); if (h.open(QIODevice::WriteOnly)) h.write("x"); }
            return d;
        };
        const QByteArray md = "---\nname: s1\ndescription: Use to test.\n---\nDo the thing.\n";
        const QByteArray ok = R"({"version":2,"title":"T","inputs":[{"name":"project","type":"project","required":true},
            {"name":"q","type":"text","max_chars":100},{"name":"style","type":"choice","choices":["a","b"]}],
            "context":[{"source":"jobs","fields":["task","params"],"default":"succeeded"},{"source":"job_logs","files":["task.log"],"lines":5}],
            "output":{"format":"markdown","max_tokens":100,"must_cite_context":true},"model":{"kind":"text","temperature":0.2},
            "who":{"roles":["user"]},"limits":{"timeout_s":60}})";
        Skill sk;
        QString e;
        QVERIFY2(Skill::load(write("s1", md, ok), "s1", &sk, &e), qPrintable(e));
        QCOMPARE(sk.body, QStringLiteral("Do the thing."));
        QCOMPARE(sk.version, 2);
        QCOMPARE(sk.skillMdSha256.size(), 64);
        QCOMPARE(sk.guardText({{"q", "why?"}, {"style", "a"}}), QStringLiteral("q: why?"));
        const TaskSpec t = sk.toTaskSpec();
        QCOMPARE(t.task, QStringLiteral("s1"));
        QCOMPARE(t.param("style")->type, QStringLiteral("combobox"));
        QVERIFY(t.validate({{"project", "P1_x_010126"}, {"style", "c"}}, nullptr).size() == 1); // not a choice

        auto refused = [&](const QByteArray &m, const QByteArray &j, const QString &extra = {}) {
            return !Skill::load(write("s1", m, j, extra), "s1", &sk, &e);
        };
        QVERIFY(refused("---\nname: s1\ndescription: d\n---\n\n", ok));                         // no instructions
        QVERIFY(refused("---\nname: other\ndescription: d\n---\nx\n", ok));                      // name is not the folder's
        QVERIFY(refused("---\nname: s1\ndescription: d\ntag: x\n---\nx\n", ok));                // only name and description
        QVERIFY(refused(md, QByteArray(ok).replace("\"title\":\"T\"", "\"title\":\"T\",\"guard\":{}")));     // unknown field
        QVERIFY(refused(md, QByteArray(ok).replace("\"kind\":\"text\"", "\"kind\":\"vision\"")));             // vision without images
        QVERIFY(refused(md, QByteArray(ok).replace("\"max_chars\":100", "\"max_chars\":13000")));                // over the guard's 12 000
        QVERIFY(refused(md, QByteArray(ok).replace("\"source\":\"jobs\"", "\"source\":\"database\"")));       // unknown source
        QVERIFY(refused(md, QByteArray(ok).replace("\"max_tokens\":100", "\"max_tokens\":20000")));              // over mff-ai's limit
        QVERIFY(refused(md, ok, QStringLiteral("bad name.md")));                                                 // file name
    }
};

QTEST_GUILESS_MAIN(TstCore)
#include "tst_core.moc"
