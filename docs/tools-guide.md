# Writing an app's tools program on Nucleo (nucleo-tools)

For the app sessions (CREMP, guida-MX, CrystalEye). Version 0.15.1. The full design is `design.md` (installed beside this file); the web API is `api.md`; every file of a job folder is in `job-folder.md`. A complete working app is in `examples/app/` beside this file: copy it to start.

## 1. Building against Nucleo

Nucleo is installed once; apps never copy it. Development install: `/home/linuxhomes/software/nucleo/current`. Qt: `/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64`. C++17, CMake ≥ 3.21, Ninja.

```cmake
find_package(Nucleo 0.3 REQUIRED COMPONENTS Tools Gui)
add_executable(myapp-tools src/tools.cpp)
target_link_libraries(myapp-tools PRIVATE Nucleo::Tools)   # Nucleo::Core comes with it
add_executable(myapp src/window.cpp)
target_link_libraries(myapp PRIVATE Nucleo::Gui)
```

```
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64;/home/linuxhomes/software/nucleo/current"
```

`find_package(Nucleo 0.3)` refuses an older Nucleo at configure time. Headers: `<nucleo/tools/...>`, `<nucleo/gui/...>`, `<nucleo/core/...>`.

## 2. The parts of an app

| Part | What | Runs as |
|---|---|---|
| `<app>-tools` | tasks and quick requests, no window | the asking user, started by Nucleo (`nucleo-launch`), on the server or a SLURM node |
| `<app>` | the window: a client of the Nucleo API (`nucleo-gui`) | the person at the workstation |
| `<app>.json` | the registration: tools program, tasks, quick requests, environment | read by Nucleo; root-owned in production |
| `tasks/<task>.json` | one task JSON per task: parameters, execution, follow-ups | read by Nucleo and by the window's parameter form |

Tools programs never open a database and never write `job.json` or `events.jsonl`: they write files in the job folder and Nucleo records them (the three records: `job.json`, the project's SQLite, MariaDB).

## 3. The tools program

```cpp
#include <nucleo/tools/TaskContext.h>
#include <nucleo/tools/ToolsProgram.h>
using namespace nucleo::tools;

class Count : public Task {
public:
    QString name() const override { return "count"; }                 // = "task" in tasks/count.json
    QStringList requiredPrograms() const override { return {"xia2"}; } // checked in PATH before run()
    QList<nucleo::ParamError> validate(const QJsonObject &p, const QList<InputJob> &inputs) const override; // optional
    int run(TaskContext &ctx) override;                                 // 0 ok, 1 failed
};

int main(int argc, char **argv)
{
    // A task that paints (QPainter, QPdfWriter) needs a QGuiApplication: make it here first
    // (tools run with QT_QPA_PLATFORM=offscreen); ToolsProgram uses it instead of making its own.
    ToolsProgram program("myapp", "1.0.0");
    program.addTask([] { return std::make_unique<Count>(); });
    program.addQuick("plates.list", [](const QJsonObject &args, QJsonObject *result, QString *error) { ...; return true; });
    program.addQuick("state.save", [](const QuickContext &ctx, const QJsonObject &args, QJsonObject *result, QString *error) { ... });
    return program.exec(argc, argv);
}
```

Command line (`ToolsProgram` provides it; Nucleo calls it):

| Command | Does |
|---|---|
| `run --job-dir D` | runs the task named in `D/job.json` with `D/params.json`; cwd = D |
| `validate --task T --params F [--inputs F]` | prints `{"ok":bool,"errors":[{"param","message"}]}` |
| `quick NAME (--args JSON \| --args-stdin) [--dir D]` | prints one JSON object on stdout (exit 0), or `{"error":...}` (exit 1); Nucleo sends the arguments on stdin |
| `try --task T --params F --dir NEW [--inputs F]` | runs a task by hand in a new folder, without Nucleo (debugging, tests) |
| `describe [--check-software]` | tasks, quick requests, and where each required program was found |
| `--version` | |

Exit codes: 0 success, 1 task failed, 2 invalid parameters, 3 internal error.

Environment: a clean one, built by Nucleo: `PATH=/usr/local/bin:/usr/bin:/bin`, `HOME`, `USER`, `LOGNAME`, `LANG=C.UTF-8`, `QT_QPA_PLATFORM=offscreen`, `NUCLEO_APP`, `NUCLEO_APP_CONFIG` (when the registration has `config`), then the registration's `environment.vars` (`${cpus}`, `${mem_mb}`, `${gpus}` substituted). Setup scripts (`environment.source`, e.g. CCP4's `ccp4.setup-sh`) and `environment.modules` are applied before the tools program for every command: run, validate and quick, local and SLURM.

## 4. TaskContext (what a running task uses)

| Call | Does |
|---|---|
| `params()`, `paramString/Int/Double/Bool/List(id)` | the parameters (task JSON defaults already filled in) |
| `inputs()`, `input("J5")` | parent jobs from `inputs.json`: job, task, state, absolute folder, its `outputs.json` |
| `jobDir()`, `runId()` | the job folder (cwd), the run id |
| `log().info/warning/error` | `task.log`: the normal log, for the user (also copied into `debug.log`) |
| `debug().d(...)` | `debug.log`: always full, for the developer |
| `progress(fraction, message)` | `progress.json` (shown on job cards and by the API) |
| `phase(name)` | named phases, timed into `timing.json` |
| `live(type, data)` | one line of `live.jsonl` `{time, type, data}`: the window's live plots (`JobWatcher::live`) |
| `runCommand(program, args)` | runs an external program; its output goes to `stdout.log`/`stderr.log`, the command to `debug.log`; stops it on cancel |
| `addOutputFile(path, kind)`, `setResult(key, value)` | `outputs.json`: files and result values, read by Nucleo when the job ends and by child jobs |
| `tableUpsert(table, row)`, `tableUpdate(table, set, where)`, `tableCommit()`, `ref(table, key)`, `now()` | app tables: `tables.jsonl`, applied by the service while the job runs (`app-tables.md`) |
| `readTableInput(table, f)`, `tableInputPath(table)` | rows the service read before the start (`table_inputs` of the task JSON) |
| `readTableNow(table, columns, where, f, &error)` | a fresh read while the task runs; false when it failed |
| `appConfig()`, `appConfigPath()` | the registration's `config` file (facility settings). Served read-only by `GET /apps/<app>/config` too: **no secrets in it** |
| `userAppDir()` | `$HOME/.config/nucleo/<app>`: the user's own settings and secrets (see §8) |
| `isCancelRequested()` | set on SIGTERM (cancel): stop and return 1 |

Terminal output (stdout/stderr) is captured with a time stamp into `stdout.log`/`stderr.log` by `nucleo-run`; never use it for the log.

## 5. The task JSON (`tasks/<task>.json`)

```json
{"schema": 1, "task": "copy_epu", "title": "Copy EPU", "description": "...", "interactive": false,
 "execution": {"modes": ["slurm", "local"], "default": "slurm",
               "local": {"cpus": 4, "gpus": 0},
               "slurm": {"partition": "cpu", "cpus": 8, "mem_mb": 16000, "gpus": 0, "gpu_type": null, "time_limit": "04:00:00"}},
 "groups": [{"id": "main", "title": "Input"}, {"id": "adv", "title": "Advanced", "collapsed": true}],
 "params": [
   {"id": "import_job", "type": "job_picker", "label": "Import", "job_types": ["import_epu"], "status_filter": ["succeeded"], "required": true},
   {"id": "atlases", "type": "checklist", "label": "Atlases", "options_from": {"quick": "atlases.list", "args": {"job": "${import_job}"}}},
   {"id": "cs", "type": "real", "label": "Cs (mm)", "default": 2.7, "min": 0, "max": 10, "decimals": 2, "default_from_prefs": "microscope.cs"},
   {"id": "eer", "type": "integer", "label": "EER grouping", "default": 32, "visible_if": {"param": "format", "equals": "eer"}, "group": "adv"}],
 "follow_up": [{"on": "succeeded", "task": "report", "params": {"source_job": "${job}"}, "submit": false}]}
```

- `required` is enforced when the job is submitted: a draft may be saved without it.
- Types: `checkbox`, `integer`, `real`, `text`, `combobox`, `checklist`, `stringlist`, `file`, `folder`, `folder_list`, `job_picker`. Any other type is refused.
- Keys: `id`, `type`, `label`, `tooltip`, `default`, `default_from_prefs`, `required`, `min`, `max`, `decimals`, `options` (`[{label,value}]`), `options_from` (`{quick, args}`; `${id}` in args takes another field's value), `job_types`, `status_filter`, `filter`, `dialog_start_dir_from_prefs`, `group`, `visible_if`, `enabled_if`.
- `job_picker`: the picked job becomes a parent; the task finds its folder in `ctx.inputs()`. Parents must be in the same project.
- `options_from`: the window runs the quick request **in the project's folder** (`QuickContext::dir` = the project folder), so it can read the picked job's files (`dir + "/" + job`). It answers `{"options":[{label,value}]}` and is asked again when the arguments change. Works for `combobox` and `checklist`.
- `execution.slurm` keys: `partition`, `cpus`, `mem_mb`, `gpus`, `gpu_type`, `time_limit`, `account`, `qos`, `nodelist` (pins the job to nodes, e.g. CREMP's old `slurm:<node>:<partition>` run mode).
- SLURM resources come from `execution.slurm`; a request may override them within the allowed modes. CREMP's `supports_local/supports_slurm/forced_mode` become `modes` and `default`.
- Preferences (`<root>/<user>/.nucleo/preferences-<app>.json`, `GET/PUT /apps/<app>/preferences`) reach a task only as parameters, through `default_from_prefs`: tasks never read the preferences file.

## 6. The registration (`<app>.json`)

```json
{"schema": 1, "app": "myapp", "name": "My app", "version": "1.0.0", "nucleo_min_version": "0.2.0",
 "tools_program": "/opt/myapp/1.0.0/bin/myapp-tools",
 "tasks_dir": "/opt/myapp/1.0.0/share/myapp/tasks",
 "project_model": "main_job", "main_task": "session",
 "theme": {"primary": "#2b6cb0"},
 "quick_requests": ["plates.list", "plate.wells"],
 "config": "/etc/nucleo/apps/myapp.config.json",
 "file_roots": {"wellimages": "/home/data/R/RockImagerStorage/WellImages"},
 "environment": {"modules": [], "source": ["/opt/xtal/ccp4-9/bin/ccp4.setup-sh"], "vars": {"OMP_NUM_THREADS": "${cpus}"}}}
```

- `app`: the app's id, used in API paths and in its MariaDB database name (`nucleo_<app>`): keep to lowercase letters and digits. `ai` and `instruments` are reserved.
- `tasks_dir` is optional: an app may have quick requests only (then `project_model` `many_jobs`, `main_task` null). With `project_model: main_job`, `main_task` must name one of its tasks.
- `quick_requests`: the only names the API forwards (dots allowed: `plates.list`).
- `file_roots`: read-only folders served by name, `GET /apps/<app>/files/<root>/<relative path>`, read **as the asking user** (§7).
- `screens_dir` (0.21.0): the folder of the program's screens built by `nucleo_add_screens` (§7.1). Each screen is checked again when Nucleo loads it; one that fails is left out with a warning in the service log, and the others are served.
- `training_cases` (0.16.0): the AI training-data cases the app's quick requests and jobs may write (`docs/training-store.md` §7). Since 0.29.0 these writes go to mff-ai's training-data bank, made into its examples by case (`docs/ai-examples.md` §8); the old store is read only.
  - A quick request calls `QuickContext::trainingWrite({...})`, applied by the service after its table writes; the answer's `training_writes` lists the examples queued.
  - A task calls `TaskContext::trainingWrite({...})`; the line goes to `training.jsonl` and is sent when the job succeeds, with the outcome in `training_state.json`.
- `ai_source` (0.29.0): the source app its examples go to mff-ai's training-data bank as (e.g. `"crystaleye"`; `docs/ai-examples.md`).
  - A quick request calls `QuickContext::aiExample({...})` with files `{"root", "path"}`; the answer gets `"ai_examples"`, one outcome per example.
  - A task calls `TaskContext::aiExample({...})` with files `{"file"}` or `{"root", "path"}`; the line goes to `ai_examples.jsonl` and is queued when the job succeeds, with the outcome in `ai_examples_state.json`.
  - Never put a project, sample, user, barcode or path in an example; give the session's own key in `session`.
- `environment.source`: shell scripts sourced (`. script`) before the tools program; `modules`: `module load` lines (no environment modules on nusbf today).
- Relative paths are taken from the registration file's folder.

## 7. Quick requests

- From the window: `NucleoClient::quick(name, args, done[, project[, job]])`; from the web: `POST /api/v1/apps/<app>/quick/<name>[?project=<folder>[&job=J<n>]]`, body = args.
- Runs `<tools> quick <name> --args-stdin` as the asking user, with the arguments (JSON) on stdin, so they may be large (up to 32 MiB through the API; a 3 MiB request is tested). By hand: `<tools> quick <name> --args '<json>'`. Time limit 30 s; the answer is the JSON object printed on stdout (one line; large answers are fine, a 0.5 MB answer is tested). A new process per call (no kept-warm process; tell nucleo when a call the window waits on takes over ~300 ms of start-up).
- No project needed. With `?project=` (and `&job=`), the request runs with cwd = that project (or job) folder and `QuickContext::dir` = it, and may write the app's own files there (an editable results table, a session state). Never `job.json`, `params.json` or any other file of `job-folder.md`.
- Errors: `502 tools_failed` with the tools program's `error` text.
- **For screens (0.21.0, `ui-screens.md` §4.4).** A quick request a screen uses answers `{"ok", "message", "errors": {objectName: text}, "result", "events"}`. Build it with `nucleo/tools/ScreenAnswer.h`. A refusal is an answer: return `true` with `ok: false`, not an error. The `events` go to the app's event stream so other open pages refresh. The program re-checks everything it is sent.
- **Roles (0.21.0, `api.md` §1.2).** `QuickContext::roles` holds the asking user's MFF roles, and `QuickContext::rolesKnown` is true only when MFF sent them. Decide what a user may do in the program: the MFF module only shows it.

## 7.1 Screens: the `.ui` files in MFF (0.21.0)

The program's Qt Creator `.ui` files become its MFF pages (`ui-screens.md`). In CMake:

```cmake
find_package(Nucleo 0.21 REQUIRED COMPONENTS Tools)
nucleo_add_screens(myapp_screens APP myapp VERSION ${PROJECT_VERSION}
    REGISTRATION ${CMAKE_CURRENT_SOURCE_DIR}/myapp.json      # quick_requests and file_roots are checked against it
    BINDINGS ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/screens      # <ui base name>.bind.json
    TASKS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tasks
    UI src/gui/mainwindow.ui src/gui/leftpanel.ui)
```

- `nucleo-uic` converts each `.ui`, checks each binding (§4.8 of `ui-screens.md`), and writes `<screen>.screen.json`, `<screen>.bind.json` and the icons. Any error fails the build and names the widget.
- They are installed to `share/<app>/screens` (`DESTINATION` to change it). The registration's `screens_dir` names that folder.
- By hand: `nucleo-uic --app … --version … --registration … --bindings … --out … file.ui…`. `nucleo-uic --test-expressions <cases.json>` runs expression cases (the shared file is `share/doc/nucleo/expressions.json`).

## 8. Secrets

- Never in `params.json`, `job.json`, task JSON or `config` (all readable through the API or by every user).
- A per-user secret (e.g. a CCP4 Cloud id) goes in a file of the user's own `userAppDir()` (`$HOME/.config/nucleo/<app>/`, mode 0600), written by the user or by the app's window. Tasks and quick requests run as that user, so they can read it and other users' jobs cannot. Nothing there enters the records.
- A facility-wide database login never goes to a task: declare the tables in `app_tables` and let the service read and write them (`app-tables.md`). The login file is readable by the service account only.

## 9. Testing without a server

- By hand: `<app>-tools try --task count --params p.json --dir /tmp/t1`, then read `/tmp/t1/task.log` and `outputs.json`.
- With a local Nucleo (no root, no sudo, runs as you): put your registration in a folder of its own and run
  `/home/linuxhomes/software/nucleo/current/bin/nucleo --local --storage ~/nucleo-local/storage --apps <folder> --port 0`
  (it prints `port N`), or start the window with `--local --apps <folder>` (`nucleo-gui` `Connection` starts it). The local Nucleo's records are `job.json` and SQLite; it does not use MariaDB.
  Every `*.json` in that folder is read as a registration: keep the app's `config` file and anything else elsewhere (a sibling folder).
- `examples/app/`: `cmake`, build, then `build/sample --local --apps build/apps --storage /tmp/s` (or `--selftest`).
