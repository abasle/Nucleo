# Writing an app's window on Nucleo (nucleo-gui)

For the app sessions. Version 0.15.1. Link `Nucleo::Gui` (Qt Widgets, Qt Network). Headers `<nucleo/gui/...>`. A complete window is `examples/app/src/sample-window.cpp` beside this file. The window is a client only: it talks to Nucleo through the web API (`api.md`) and never writes into a job folder.

## 0. Keeping the app's own window (the user's rule, 29/11/2026)

The new CREMP, guida-MX and CrystalEye windows are exact copies of the old ones (branch `frozen`): not one detail of their GUI changes. nucleo-gui is therefore two separate things, and an app may use only the first:

- **Plumbing (no widget, no look, no global effect):** `ConnectionOptions`/`Connection`, `NucleoClient` (every API call, `quick`, `getBytes`, `appFile`), `JobWatcher` (one job: state, progress, `live.jsonl`), `ProjectWatcher` (a project's jobs: added, changed, removed), `LogTail` (new text of a job's log), `mainjob::findOrCreate` / `submitChild`, `displayTime`. Feed the app's old widgets from these.
- **Ready-made widgets (optional):** `ProjectList`, `JobBoard`, `JobCard`, `JobView`, `ParameterForm`, `NewJobDialog`, and `Theme`. Only these draw anything, and only when the app creates them. `Theme::apply` is the only call that touches the whole application (Fusion style, palette, style sheet): an app that keeps its old look never calls it.

Nothing in nucleo-gui runs by itself: linking it changes nothing until the app creates an object. `ConnectionOptions` is a plain struct: an app whose old command line differs fills it itself instead of calling `fromArguments`. When an old window needs something nucleo-gui does not give, ask nucleo: the answer is new plumbing, never a change to the app's look.

## 1. Connecting: server or local

```cpp
QApplication app(argc, argv);
Connection connection(ConnectionOptions::fromArguments(app.arguments()), "myapp");
QObject::connect(&connection, &Connection::connected, [&](NucleoClient *client) { /* build the window */ });
QObject::connect(&connection, &Connection::failed, [&](const QString &e) { /* show e, quit */ });
connection.start();
```

Every window takes the same options (`ConnectionOptions::usage()`):

| Option | |
|---|---|
| `--server <url>` | the Nucleo service (default: setting `server` of `QSettings("NUSBF","Nucleo")`, else `http://nusbf:8740`) |
| `--local` | start a Nucleo on this workstation as the logged-in user (`nucleo --local`), and talk to it on 127.0.0.1 |
| `--training-root <dir>` | with `--local` (0.17.0): give that Nucleo an AI training-data store in `<dir>`, kept outside the storage root (`docs/training-store.md`); without it the store is off |
| `--storage <dir>` | local: storage root (default `~/nucleo-local/storage`) |
| `--apps <dir>` | local: folder with the registration file(s) (default `~/nucleo-local/apps`) |
| `--nucleo <program>` | local: the `nucleo` program (default: the one installed with nucleo-gui) |

A `ConnectionOptions` filled by hand gets the same defaults for every field left empty. The local Nucleo is stopped when the `Connection` object is destroyed. `connection.describe()` says which one is used (for the status bar).

Every request carries a fresh MUNGE credential (`munge -n`): the service knows the logged-in user. Dates shown to people: `displayTime(iso)` gives `dd/MM/yyyy HH:mm`.

## 2. Building blocks

| Class | What |
|---|---|
| `NucleoClient` | the API: `get/post/patch/put/del(path, done)`, `getText` (log tails), `getBytes(path, done)` (any file), `quick(name, args, done[, project[, job]])`, `appFile(root, path, done)` (registration `file_roots`), path helpers `appPath()`, `projectPath(folder)`, `jobPath(folder, job)`. `done(body, error, status)`: `error` is empty on success, `status` 0 when the service cannot be reached (also signal `unreachable`). |
| `Theme::apply(app, theme)` | the app's colours from its registration `theme` (`GET /apps` lists it) |
| `ProjectList` | the user's projects of this app, "New project"; signal `projectSelected(folder, project)` |
| `JobBoard` | the jobs of a project as cards with the selected one expanded (`JobView`) beside them; polls every 2 s while a job is active, 15 s otherwise |
| `JobCard` | one card: name, title, task, state chip, progress |
| `JobView` | the expanded job: state, actions allowed in that state, parameters (editable in draft), task log, terminal output, errors, debug log, events, output files, and the app's own pages (§4) |
| `ParameterForm` | the parameter form built from a task JSON (every type, groups, `visible_if`/`enabled_if`, `job_picker`, `options_from`, `default_from_prefs`); `setProject(folder)` before `setTask(...)` so `options_from` runs in the project folder |
| `NewJobDialog` | task, title, parameters, execution mode; "Save draft" or "Submit" |
| `JobWatcher` | follows one job for the app's own views: signals `changed(job)`, `stateChanged`, `finished(state)`, `live(type, data, time)` (new lines of `live.jsonl`) |
| `ProjectWatcher` | follows a project's jobs (no widget): `jobsChanged(jobs)`, `jobAdded`, `jobChanged`, `jobRemoved`; `refresh()` after the app changed something |
| `LogTail` | follows one log of a job (no widget): `appended(text)` with the new text (`stdout`, `stderr`, `task`, `debug`, `live`, `slurm.out`, `slurm.err`) |
| `mainjob::findOrCreate`, `mainjob::submitChild` | the main job of a `main_job` project, and the jobs behind it (§3) |

## 3. The two project models

**`many_jobs` (CREMP):** `ProjectList` + `JobBoard` (cards, "New job", the expanded job). The app adds its own pages to `JobView` (§4).

**`main_job` (guida-MX, CrystalEye):** one main job per project, whose folder anchors the project; the window is the app's own page for that project.

```cpp
mainjob::findOrCreate(client, folder, "session", {/* params */}, [](const QJsonObject &job, const QString &error) { ... });
mainjob::submitChild(client, folder, mainJob, "autoproc_scan", {/* params */}, [](const QJsonObject &job, const QString &error) { ... });
```

- `findOrCreate` gives the first job of the main task with no parents, creating and submitting it when there is none.
- The main task should finish quickly (prepare the folder, succeed): jobs behind it have it as parent and start only once it has **succeeded**.
- Jobs behind the scenes are full Nucleo jobs (folder, logs, records). List them for debugging with a `JobBoard` with `setNewJobAllowed(false)` and `setTree(true)` (cards indented under their parent), in a dock or a dialog. `setJobFilter(...)` hides jobs you do not want as cards.
- App state the person edits (a results table) is written by a quick request given the main job: `client->quick("table.save", args, done, folder, mainJob)`; the tools program writes its file in `QuickContext::dir` as the user.
- Browsing that needs no project (CrystalEye's plates) is quick requests only.

## 4. The app's own pages inside a job

```cpp
class DosePlot : public JobTab {
public:
    DosePlot(NucleoClient *client, QWidget *parent) : JobTab(parent), m_watch(client, this) {
        connect(&m_watch, &JobWatcher::live, this, [this](const QString &type, const QJsonObject &data) { /* add a point */ });
    }
    void setJob(const QString &folder, const QJsonObject &job) override {   // at every refresh of the JobView
        if (m_watch.job() != job.value("job").toString()) m_watch.watch(folder, job.value("job").toString());
    }
private:
    JobWatcher m_watch;
};
board->view()->addTaskTab("copy_epu", tr("Dose"), [](NucleoClient *c, QWidget *p) { return new DosePlot(c, p); });
```

`addTaskTab(task, title, factory)` (`"*"` for every task): the page is created when a job of that task is shown and is the first tab. A report PDF or an image: `client->getBytes(client->jobPath(folder, job) + "/files/report.pdf", done)`.

## 5. Files outside the storage root

`client->appFile("wellimages", "plate123/well_A1_1.jpg", [](const QByteArray &data, const QString &contentType, const QString &error, int status) { ... })` reads a file under a registration `file_roots` folder **as the logged-in user** (through `nucleo-launch`): 404 when it is missing or not readable, 400 for `..`, at most 256 MiB.

## 6. Testing a window

- `--local --apps <folder with your registration> --storage /tmp/x`: no server needed.
- Offscreen: `QT_QPA_PLATFORM=offscreen`.
- `examples/app`: `build/sample --selftest --local --apps build/apps --storage /tmp/s` runs the whole flow (project, main job, job behind it, live lines, quick requests in a folder, app files, the board with an app page) and prints PASS/FAIL.
