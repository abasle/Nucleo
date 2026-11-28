// demo-window: the Nucleo demo app's window, built on nucleo-gui.
//   demo-window [--server http://host:port] [--project P] [--job J] [--tab N] [--screenshot file.png --wait ms]
#include "nucleo/gui/JobBoard.h"
#include "nucleo/gui/JobView.h"
#include "nucleo/gui/NucleoClient.h"
#include "nucleo/gui/ProjectList.h"
#include "nucleo/gui/Theme.h"

#include <QApplication>
#include <QJsonArray>
#include <QMainWindow>
#include <QScreen>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>

using namespace nucleo::gui;

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const QStringList a = app.arguments();
    auto option = [&](const QString &n, const QString &def = {}) {
        const qsizetype i = a.indexOf(n);
        return i >= 0 && i + 1 < a.size() ? a.at(i + 1) : def;
    };
    auto *client = new NucleoClient(QUrl(option("--server", "http://localhost:8741")), "demo", &app);

    QMainWindow w;
    w.setWindowTitle(QStringLiteral("Nucleo demo — %1").arg(client->server().toString()));
    auto *split = new QSplitter(&w);
    auto *projects = new ProjectList(client, split);
    auto *board = new JobBoard(client, split);
    split->addWidget(projects);
    split->addWidget(board);
    split->setStretchFactor(1, 4);
    split->setSizes({220, 1060});
    w.setCentralWidget(split);
    w.resize(1280, 780);
    QObject::connect(projects, &ProjectList::projectSelected, board, [board](const QString &folder) { board->setProject(folder); });
    QObject::connect(projects, &ProjectList::error, w.statusBar(), [&w](const QString &e) { w.statusBar()->showMessage(e, 10000); });
    QObject::connect(board, &JobBoard::error, w.statusBar(), [&w](const QString &e) { w.statusBar()->showMessage(e, 10000); });
    QObject::connect(client, &NucleoClient::unreachable, w.statusBar(), [&w](const QString &e) { w.statusBar()->showMessage(e); });

    client->get("/apps", [&app](const QJsonObject &body, const QString &, int) {
        for (const auto &v : body.value("apps").toArray())
            if (v.toObject().value("app") == "demo") Theme::apply(app, v.toObject().value("theme").toObject());
    });
    projects->reload();
    w.show();

    const QString project = option("--project"), job = option("--job"), shot = option("--screenshot");
    if (!project.isEmpty())
        QTimer::singleShot(800, board, [board, project] { board->setProject(project); });
    if (!job.isEmpty())
        QTimer::singleShot(1600, board, [board, job] { board->select(job); });
    if (!option("--tab").isEmpty())
        QTimer::singleShot(2000, board, [board, tab = option("--tab").toInt()] { board->view()->showTab(tab); });
    if (!shot.isEmpty()) {
        const int wait = option("--wait", "4000").toInt();
        QTimer::singleShot(wait, &w, [&w, shot] {
            w.grab().save(shot);
            QApplication::quit();
        });
    }
    return app.exec();
}
