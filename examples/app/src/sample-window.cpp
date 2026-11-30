// sample: the window of the sample app (docs/gui-guide.md). A client of Nucleo only.
//   sample [--server <url> | --local [--storage <dir>] [--apps <dir>] [--nucleo <program>]]
//   sample --selftest ...   runs the whole flow without a person (Nucleo's SDK check), prints PASS/FAIL
//
// Layout of a main_job app: the project list on the left; on the right the app's own page for the
// project's main job (here a small "Run work" form and a live view) and, below, the jobs behind the
// scenes as a tree for debugging (JobBoard without "New job").
#include <nucleo/gui/Connection.h>
#include <nucleo/gui/JobBoard.h>
#include <nucleo/gui/JobView.h>
#include <nucleo/gui/JobWatcher.h>
#include <nucleo/gui/NucleoClient.h>
#include <nucleo/gui/ProjectList.h>
#include <nucleo/gui/ProjectWatcher.h>
#include <nucleo/gui/Theme.h>

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>

using namespace nucleo::gui;

// The app's own page for "work" jobs inside JobView: the live points as text.
class WorkTab : public JobTab {
public:
    WorkTab(NucleoClient *client, QWidget *parent) : JobTab(parent), m_watcher(client, this)
    {
        auto *v = new QVBoxLayout(this);
        m_text = new QPlainTextEdit(this);
        m_text->setReadOnly(true);
        v->addWidget(m_text);
        connect(&m_watcher, &JobWatcher::live, this, [this](const QString &type, const QJsonObject &d) {
            m_text->appendPlainText(QStringLiteral("%1 x=%2 y=%3").arg(type).arg(d.value("x").toInt()).arg(d.value("y").toInt()));
        });
    }
    void setJob(const QString &folder, const QJsonObject &job) override
    {
        if (m_watcher.job() != job.value("job").toString()) { m_text->clear(); m_watcher.watch(folder, job.value("job").toString()); }
    }
    QString text() const { return m_text->toPlainText(); }
private:
    JobWatcher m_watcher;
    QPlainTextEdit *m_text;
};

// --selftest: create a project, its main job, a job behind it; follow it; quick requests; an app file.
class SelfTest : public QObject {
public:
    SelfTest(NucleoClient *c) : m_c(c), m_watch(c, this) {}
    void run()
    {
        m_c->quick(QStringLiteral("where"), {}, [this](const QJsonObject &o, const QString &e, int) {
            check("quick without a folder runs in the temporary folder", e.isEmpty() && o.value("dir").toString().isEmpty(), e);
            check("environment.source was sourced for the quick request", o.value("setup") == QLatin1String("sourced"), o);
            check("NUCLEO_APP_CONFIG reaches the tools program", o.value("config").toString().endsWith(QLatin1String("/config.json")), o);
            m_c->post(m_c->appPath() + QStringLiteral("/projects"), {{"name", "selftest"}, {"info", QJsonObject{{"owner", "A. Person"}, {"notes", "n"}}}},
                      [this](const QJsonObject &p, const QString &e, int) {
                check("project created with the app's own info fields", e.isEmpty() && p.value("info").toObject().value("owner") == QLatin1String("A. Person"), p);
                m_folder = p.value("folder").toString();
                drafts();
            });
        });
    }

private:
    // An incomplete draft is accepted; submitting it is refused until the required parameter is set.
    void drafts()
    {
        m_c->post(m_c->projectPath(m_folder) + QStringLiteral("/jobs"), {{"task", "work"}, {"params", QJsonObject{{"n", QJsonValue()}}}},
                  [this](const QJsonObject &d, const QString &e, int) {
            check("empty draft accepted (required n missing)", e.isEmpty() && d.value("state") == QLatin1String("draft"), e);
            const QString draft = d.value("job").toString();
            m_c->post(m_c->jobPath(m_folder, draft) + QStringLiteral("/submit"), {}, [this, draft](const QJsonObject &b, const QString &e2, int status) {
                check("submitting it is refused: invalid_params for n", status == 400 && b.value("error").toObject().value("details").toObject()
                      .value("errors").toArray().first().toObject().value("param") == QLatin1String("n"), b);
                // A child draft below it: plain delete refused, ?children=delete removes both.
                m_c->post(m_c->projectPath(m_folder) + QStringLiteral("/jobs"), {{"task", "work"}, {"parents", QJsonArray{draft}}},
                          [this, draft](const QJsonObject &child, const QString &, int) {
                    m_c->del(m_c->jobPath(m_folder, draft), [this, draft, child](const QJsonObject &, const QString &, int status) {
                        check("delete of a job with a child: 409 has_children", status == 409, status);
                        m_c->del(m_c->jobPath(m_folder, draft) + QStringLiteral("?children=delete"), [this, child](const QJsonObject &, const QString &e3, int) {
                            m_c->get(m_c->jobPath(m_folder, child.value("job").toString()), [this, e3](const QJsonObject &, const QString &, int status) {
                                check("?children=delete removed the job and its child", e3.isEmpty() && status == 404, e3);
                                bigBodies();
                            });
                        });
                    });
                });
            });
        });
    }
    // Preferences holding an image as base64: /apps bodies up to 8 MiB, larger ones refused.
    void bigBodies()
    {
        const QString logo(3 * 1024 * 1024, QLatin1Char('A'));
        m_c->put(m_c->appPath() + QStringLiteral("/preferences"), {{"logo", logo}}, [this](const QJsonObject &, const QString &e, int) {
            m_c->get(m_c->appPath() + QStringLiteral("/preferences"), [this, e](const QJsonObject &p, const QString &e2, int) {
                check("preferences of 3 MiB stored and read back", e.isEmpty() && e2.isEmpty() && p.value("logo").toString().size() == 3 * 1024 * 1024, e + e2);
                const QString tooBig(9 * 1024 * 1024, QLatin1Char('A'));
                m_c->put(m_c->appPath() + QStringLiteral("/preferences"), {{"logo", tooBig}}, [this](const QJsonObject &b, const QString &, int status) {
                    check("preferences of 9 MiB: 413 too_large", status == 413 && b.value("error").toObject().value("code") == QLatin1String("too_large"), status);
                    m_c->put(m_c->appPath() + QStringLiteral("/preferences"), QJsonObject{}, [this](const QJsonObject &, const QString &, int) { mainJob(); });
                });
            });
        });
    }
    void mainJob()
    {
        mainjob::findOrCreate(m_c, m_folder, QStringLiteral("main"), {{"label", "first"}}, [this](const QJsonObject &j, const QString &e) {
            m_main = j.value("job").toString();
            check("main job created and submitted", e.isEmpty() && !m_main.isEmpty() && j.value("parents").toArray().isEmpty(), e);
            // Asked again: the same job, not a second one.
            mainjob::findOrCreate(m_c, m_folder, QStringLiteral("main"), {}, [this](const QJsonObject &j2, const QString &e2) {
                check("main job found again (no second one)", e2.isEmpty() && j2.value("job") == m_main, j2);
                mainjob::submitChild(m_c, m_folder, m_main, QStringLiteral("work"), {{"n", 4}, {"delay_ms", 700}, {"write_mb", 2}},
                                     [this](const QJsonObject &w, const QString &e3) {
                    check("job behind the main job submitted with the main job as parent", e3.isEmpty() && w.value("parents").toArray() == QJsonArray{m_main}, w);
                    m_work = w.value("job").toString();
                    connect(&m_watch, &JobWatcher::live, this, [this](const QString &type, const QJsonObject &) { if (type == QLatin1String("point")) ++m_points; });
                    connect(&m_watch, &JobWatcher::finished, this, [this](const QString &state) { finished(state); });
                    m_watch.watch(m_folder, m_work);
                });
            });
        });
    }
    void finished(const QString &state)
    {
        const QJsonObject r = m_watch.current().value("results").toObject();
        check("the job behind succeeded", state == QLatin1String("succeeded"), m_watch.current());
        QTimer::singleShot(300, this, [this] {
            check("JobWatcher read the 4 live points", m_points == 4, m_points);
            m_c->get(m_c->jobPath(m_folder, m_work) + QStringLiteral("/files/outputs.json"), [this](const QJsonObject &o, const QString &e, int) {
                const QJsonObject res = o.value("results").toObject();
                check("result values (setup script and app configuration seen by the task)", e.isEmpty() && res.value("square").toInt() == 16
                      && res.value("setup") == QLatin1String("sourced") && res.value("greeting").toString().startsWith(QLatin1String("hello")), o);
                m_c->get(m_c->jobPath(m_folder, m_work) + QStringLiteral("/files/resources.json"), [this](const QJsonObject &r, const QString &e2, int) {
                    // 4 steps of 2 MB, 0.7 s apart; I/O in the last second before the end may be missed (sampled every second).
                    const double written = r.value("io").toObject().value("write_bytes").toDouble();
                    check(QStringLiteral("resources.json io: %1 MB of 8 written seen").arg(written / 1048576.0, 0, 'f', 1),
                          e2.isEmpty() && written >= 4 * 1048576.0 && written <= 8 * 1048576.0 + 65536
                              && r.value("io").toObject().value("peak_write_rate_bps").toDouble() > 0, r);
                    quickInFolder();
                });
            });
        });
    }
    void quickInFolder()
    {
        m_c->quick(QStringLiteral("where"), {{"note", "kept"}}, [this](const QJsonObject &o, const QString &e, int) {
            check("quick with project and job runs in the job folder", e.isEmpty() && o.value("dir").toString().endsWith(m_folder + QLatin1Char('/') + m_main)
                  && o.value("cwd") == o.value("dir"), o);
            m_c->getBytes(m_c->jobPath(m_folder, m_main) + QStringLiteral("/files/sample-note.json"),
                          [this](const QByteArray &d, const QString &, const QString &e2, int) {
                check("the quick request wrote its app file into the main job's folder", e2.isEmpty() && d.contains("kept"), e2);
                m_c->quick(QStringLiteral("options"), {}, [this](const QJsonObject &o, const QString &e3, int) {
                    check("options_from-style quick request lists the project's jobs", e3.isEmpty() && o.value("options").toArray().size() == 2, o);
                    m_c->quick(QStringLiteral("rows.list"), {{"count", 10000}}, [this](const QJsonObject &o, const QString &e4, int) {
                        const QByteArray size = QJsonDocument(o).toJson(QJsonDocument::Compact);
                        check(QStringLiteral("dotted quick name with a %1 kB answer").arg(size.size() / 1024), e4.isEmpty()
                              && o.value("rows").toArray().size() == 10000 && size.size() > 500 * 1024, e4);
                        // Large arguments (an app's saved table): 3 MiB through stdin.
                        const QString big(3 * 1024 * 1024, QLatin1Char('x'));
                        m_c->quick(QStringLiteral("where"), {{"note", big}}, [this](const QJsonObject &, const QString &e5, int) {
                            m_c->getBytes(m_c->jobPath(m_folder, m_main) + QStringLiteral("/files/sample-note.json"),
                                          [this, e5](const QByteArray &d, const QString &, const QString &e6, int) {
                                check("quick request with 3 MiB of arguments", e5.isEmpty() && e6.isEmpty() && d.size() > 3 * 1024 * 1024, e5 + e6);
                                appFile();
                            });
                        }, m_folder, m_main);
                    });
                }, m_folder);
            });
        }, m_folder, m_main);
    }
    void appFile()
    {
        m_c->appFile(QStringLiteral("tasks"), QStringLiteral("work.json"), [this](const QByteArray &d, const QString &type, const QString &e, int) {
            check("app file root: tasks/work.json served", e.isEmpty() && d.contains("\"task\": \"work\"") && type.contains(QLatin1String("json")), e);
            m_c->appFile(QStringLiteral("tasks"), QStringLiteral("../sample.json.in"), [this](const QByteArray &, const QString &, const QString &e2, int status) {
                // QUrl removes "a/.." before sending, so this reaches no file root (404); the service also refuses ".." (400).
                check("app file root: .. gives nothing", !e2.isEmpty() && (status == 400 || status == 404), status);
                m_c->appFile(QStringLiteral("nope"), QStringLiteral("x"), [this](const QByteArray &, const QString &, const QString &e3, int status) {
                    check("unknown file root: 404", !e3.isEmpty() && status == 404, status);
                    plumbing();
                });
            });
        });
    }
    // Data only, for apps that keep their own windows: the project's jobs and a job's log.
    void plumbing()
    {
        auto *pw = new ProjectWatcher(m_c, this);
        auto *tail = new LogTail(m_c, this);
        auto text = std::make_shared<QString>();
        connect(tail, &LogTail::appended, this, [text](const QString &t) { *text += t; });
        connect(pw, &ProjectWatcher::jobsChanged, this, [this, pw, tail, text](const QJsonArray &jobs) {
            check("ProjectWatcher gives the project's two jobs", jobs.size() == 2, jobs);
            pw->stop();
            tail->follow(m_folder, m_work, QStringLiteral("task"), 300);
            QTimer::singleShot(1200, this, [this, tail, text] {
                tail->stop();
                check("LogTail gives the job's task.log", text->contains(QLatin1String("SAMPLE_SETUP=sourced")) && text->contains(QLatin1String("succeeded")), *text);
                board();
            });
        });
        pw->watch(m_folder);
    }
    void board()
    {
        auto *b = new JobBoard(m_c);
        b->setNewJobAllowed(false);
        b->setTree(true);
        b->view()->addTaskTab(QStringLiteral("work"), QStringLiteral("Points"), [](NucleoClient *c, QWidget *p) { return new WorkTab(c, p); });
        connect(b, &JobBoard::jobsChanged, this, [this, b](const QJsonArray &jobs) {
            if (m_boardSeen) return;
            m_boardSeen = true;
            check("JobBoard lists the main job and the job behind it", jobs.size() == 2, jobs);
            b->select(m_work);
            QTimer::singleShot(1500, this, [this, b] {
                auto *tab = dynamic_cast<WorkTab *>(b->view()->findChild<JobTab *>());
                check("the app's own tab shows the live points in JobView", tab && tab->text().count(QStringLiteral("point")) == 4,
                      tab ? tab->text() : QStringLiteral("no tab"));
                delete b;
                QTextStream(stdout) << m_pass << "/" << (m_pass + m_fail) << " passed\n";
                QCoreApplication::exit(m_fail ? 1 : 0);
            });
        });
        b->setProject(m_folder);
    }
    template <typename T> void check(const QString &name, bool ok, const T &detail)
    {
        (ok ? m_pass : m_fail)++;
        QTextStream out(stdout);
        out << (ok ? "PASS " : "FAIL ") << name;
        if (!ok) {
            QString d;
            if constexpr (std::is_same_v<T, QJsonObject>) d = QString::fromUtf8(QJsonDocument(detail).toJson(QJsonDocument::Compact));
            else if constexpr (std::is_same_v<T, QJsonArray>) d = QString::fromUtf8(QJsonDocument(detail).toJson(QJsonDocument::Compact));
            else if constexpr (std::is_same_v<T, QString>) d = detail;
            else d = QString::number(detail);
            out << "  -- " << d.left(500);
        }
        out << Qt::endl;
    }
    NucleoClient *m_c;
    JobWatcher m_watch;
    QString m_folder, m_work, m_main;
    int m_points = 0, m_pass = 0, m_fail = 0;
    bool m_boardSeen = false;
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.contains(QStringLiteral("--help"))) {
        QTextStream(stdout) << "sample [options]\n" << ConnectionOptions::usage() << "  --selftest           run the SDK check\n";
        return 0;
    }
    // --selftest-manual-options: the options filled by hand (only local, apps, storage set; the rest default).
    ConnectionOptions options = ConnectionOptions::fromArguments(args);
    if (args.contains(QStringLiteral("--selftest-manual-options"))) {
        ConnectionOptions manual;
        manual.local = options.local;
        manual.apps = options.apps;
        manual.storage = options.storage;
        options = manual;
    }
    Connection connection(options, QStringLiteral("sample"));
    QMainWindow w;
    std::unique_ptr<SelfTest> test;
    QObject::connect(&connection, &Connection::failed, &app, [&](const QString &e) {
        QTextStream(stderr) << "Nucleo: " << e << Qt::endl;
        QCoreApplication::exit(2);
    });
    QObject::connect(&connection, &Connection::connected, &app, [&](NucleoClient *client) {
        if (args.contains(QStringLiteral("--selftest"))) {
            test = std::make_unique<SelfTest>(client);
            test->run();
            return;
        }
        // The app's theme comes from its registration.
        client->get(QStringLiteral("/apps"), [&app](const QJsonObject &b, const QString &, int) {
            for (const auto &v : b.value("apps").toArray())
                if (v.toObject().value("app") == QLatin1String("sample")) Theme::apply(app, v.toObject().value("theme").toObject());
        });
        auto *split = new QSplitter(&w);
        auto *projects = new ProjectList(client, split);
        auto *right = new QWidget(split);
        auto *v = new QVBoxLayout(right);
        auto *steps = new QSpinBox(right);
        steps->setRange(1, 1000);
        steps->setValue(5);
        auto *run = new QPushButton(QStringLiteral("Run work"), right);
        auto *board = new JobBoard(client, right);
        board->setNewJobAllowed(false);
        board->setTree(true);
        board->view()->addTaskTab(QStringLiteral("work"), QStringLiteral("Points"), [](NucleoClient *c, QWidget *p) { return new WorkTab(c, p); });
        v->addWidget(new QLabel(QStringLiteral("Steps"), right));
        v->addWidget(steps);
        v->addWidget(run);
        v->addWidget(board, 1);
        w.setCentralWidget(split);
        auto mainJob = std::make_shared<QString>();
        QObject::connect(projects, &ProjectList::projectSelected, board, [=, &w](const QString &folder) {
            board->setProject(folder);
            mainjob::findOrCreate(client, folder, QStringLiteral("main"), {}, [=, &w](const QJsonObject &j, const QString &e) {
                if (!e.isEmpty()) { w.statusBar()->showMessage(e, 10000); return; }
                *mainJob = j.value("job").toString();
            });
        });
        QObject::connect(run, &QPushButton::clicked, board, [=, &w] {
            mainjob::submitChild(client, board->project(), *mainJob, QStringLiteral("work"), {{"n", steps->value()}},
                                 [=, &w](const QJsonObject &, const QString &e) {
                if (!e.isEmpty()) w.statusBar()->showMessage(e, 10000); else board->reload();
            });
        });
        QObject::connect(projects, &ProjectList::error, &w, [&w](const QString &e) { w.statusBar()->showMessage(e, 10000); });
        w.statusBar()->showMessage(connection.describe());
        w.resize(1200, 800);
        w.show();
    });
    connection.start();
    return app.exec();
}
