# Nucleo — design

Status: **approved** by the user through `master` on 27/11/2026 (commit 3b196f1), with the recommended answer to every question in §16. Those answers are now decisions.
Source: `Nucleo-plan.md` (decided with the user on 14/11/2026, copied into the local `CLAUDE.md`) and CREMP's runner on branch `frozen` (1885eb4), read by the `cremp` session (see §15 for what was taken from it).

Points that were open are listed in §16 with the decision taken.

---

## 1. What Nucleo is

One C++ engine core that the three NUSBF Qt apps (guida-MX, CrystalEye, CREMP) are rebuilt on, so that every feature is written once and each app can be used from its own desktop window, from the command line, and later from a web page (an MFF React module).

The user's requirements and where this design meets them:

| # | Requirement | Where |
|---|---|---|
| 1 | The C++ engine does the work; a web module is the interface (later) | §4 service, §11 web API |
| 2 | Each app stays a desktop program (GUI + command line) | §3 parts, §12 desktop |
| 3 | One server runs as a service, answers a web API, starts an app's tools only when needed | §4, §8 |
| 4 | Jobs run on the server CPU or through SLURM; desktop and web can both submit | §9 |
| 5 | Apps are independent; same architecture and libraries | §3, §7 |
| 6 | One core, a feature written once | §3 |
| 7 | The web works with no desktop app running | §4 |
| 8 | Every job runs with the asking user's permissions; SLURM sees the real user | §10, §16 Q1 |

## 2. Words used in this document

- **App** — guida-MX, CrystalEye or CREMP. Each app has a short id: `guida-mx`, `crystaleye`, `cremp`.
- **Tools program** — the app's command-line program that does the work (`<app>-tools`). It has no window, never touches a database, and is built on `nucleo-tools`.
- **Task** — one kind of work a tools program can do (for CREMP: `import_epu`, `motioncorr`, `report`, ...). Each task has a parameter description (task JSON, §7.2).
- **Job** — one run of one task with given parameters inside a project. Named `J<n>`. A job has parents (jobs whose outputs it uses), a state (§5) and a job folder (§6).
- **Project** — a set of jobs for one user in one app. CREMP: many jobs per project, shown as job cards. guida-MX and CrystalEye: one **main job** per project with its own window; the jobs it starts behind the scenes are full Nucleo jobs with `parent = main job`, listed for debugging.
- **Quick request** — a short call into a tools program that is not a job (e.g. "list the images of this plate", "read this header"). No job folder, no records; answered in the HTTP response (§8.3).
- **Service** — the `nucleo` program running with no window on the server, answering the web API.

## 3. Parts, one repository, one version

```
Nucleo/
  CMakeLists.txt            one project, one version (§14)
  src/core/                 libnucleo-core: job model, states, job folder format, records, JSON schemas
  src/service/              nucleo (executable): web API, queue, runners, recorder, check-and-repair
  src/tools/                libnucleo-tools: task base class, tools program main(), logging, job folder writer
  src/gui/                  libnucleo-gui: project list, job card, expanded job, parameter form, theme, API client
  cmake/                    NucleoConfig.cmake.in (find_package support)
  docs/                     design.md (this file), api.md, job-folder.md, tools-guide.md (written with the code)
  tests/                    Qt Test: state machine, job folder round trip, recorder, API
```

| Library / program | Links | Used by | Contents |
|---|---|---|---|
| `nucleo-core` (shared lib) | Qt Core | all below | `Job`, `JobState` and the transition table, `JobFolder` (read/write every file of §6), `ToolsRegistration` and `TaskSpec` parsers, JSON schema version constants |
| `nucleo` (service exe) | core, Qt HttpServer, Qt Sql, Qt Network | the server, and the desktop app in "local" mode | §4, §8–§11 |
| `nucleo-tools` (shared lib) | core | each app's tools program | `Task` base class, `ToolsMain` (command line of §7.3), `TaskLog` / `DebugLog`, progress file writer, outputs writer |
| `nucleo-gui` (shared lib) | core, Qt Widgets, Qt Network | each app's window | `NucleoClient` (HTTP client for §11), `ProjectListWidget`, `JobCard`, `JobView` (expanded job with logs), `ParameterForm` (built from task JSON), `Theme` (one colour theme per app) |

Each app repository builds two programs on these: `<app>-tools` (tasks, no window) and `<app>` (Qt window). It also installs its registration file (§7.1). Apps never contain a copy of Nucleo; they find the installed one with `find_package(Nucleo 1.0 REQUIRED)` (§14).

The service does **not** link any app code. It knows an app only through its registration file and starts the app's tools program as a separate process.

## 4. The service

- A Qt program with no window (`QCoreApplication`), run by systemd (`nucleo.service`) on the server.
- One process serves all three apps and all users.
- Started tools programs are child processes (local jobs, quick requests) or SLURM jobs; the service never runs task code in its own process. A crash in a task cannot take the service down.
- Event-driven: one `QTimer` tick per second drives the scheduler (start ready jobs, poll SLURM at its own interval); process signals drive local job completion. No busy loops, no threads for job control (QProcess is asynchronous). Database writes run on the main thread through the single Recorder (§10).
- On start it reads its configuration (§4.1), loads every registration file, opens MariaDB, then **recovers**: it scans the job folders of the registered apps (the truth) for jobs in state `queued`, `running`, `paused` or `finishing`, and
  - local job: if the recorded PID is alive on this host with the same start time, it re-attaches by watching the PID and its `exit_code` file; otherwise it marks the job `failed` with cause `service_restart_lost_process` unless the tools program already wrote `exit_code` (then it finishes it normally);
  - SLURM job: resumes polling with the recorded SLURM job id;
  - job in `finishing`: finishing is done again from the files (it only reads files and writes records, so it can be repeated).
- Lock per project (§12.2) so a "local" Nucleo and the server Nucleo never write the same project.

### 4.1 Configuration

`/etc/nucleo/nucleo.conf` (INI, read with `QSettings`), overridable by `--config`:

```ini
[storage]
root=/mnt/beegfs/processing           ; <processing storage>, asked at first run if missing
[http]
listen=0.0.0.0
port=8740
allowed_networks=10.0.0.0/8, 127.0.0.1/32   ; trusted network only (§11.1)
[mariadb]
host=localhost
port=3306
user=nucleo
password_file=/etc/nucleo/mariadb.secret
[apps]
registration_dirs=/usr/local/share/nucleo/apps, /etc/nucleo/apps
[local]
max_cpus=32                         ; local jobs share this CPU budget
max_jobs=8
[slurm]
poll_interval_s=15
[instruments]
dir=/etc/nucleo/instruments           ; one <name>.json + <name>.key per instrument (docs/instruments.md §1)
[ai]
endpoint=http://127.0.0.1:<port>/api/ai/internal   ; mff-ai's internal endpoint (docs/ai-link.md §13)
token_file=/etc/nucleo/ai.token
allowed_hosts=127.0.0.1
max_jobs=2
```

The storage root is the only location setting for data: Nucleo's own data (service logs, instrument data) is always in `<root>/.nucleo/` (28/11/2026, user's request through master: "keep the root a single setting"). Projects may since 0.11.0 be placed under `[storage] project_parents` (the user's decision of 30/11/2026, for CREMP's old project locations). Such a project is reached through a link `<root>/<user>/<folder>` (`api.md` §6).

"Location given at first run": if `storage.root` is not set, `nucleo --init` asks for it on the command line and writes it; the service refuses to start without it.

## 5. Job states and transitions

States (stored as these lowercase strings in every record; one C++ `enum class JobState` with one string table, not free strings as in CREMP):

| State | Meaning | CREMP state it replaces |
|---|---|---|
| `draft` | Created, parameters editable, not submitted. Has a folder and `job.json`. | `setup`, `waiting_input` |
| `waiting` | Submitted; waiting for parent jobs to succeed. | `waiting_parent` (CREMP's was set before submit) |
| `queued` | Ready to run. Local: in Nucleo's queue waiting for CPU slots. SLURM: submitted, SLURM still pending. | `submitted` |
| `running` | The tools program is running (local process started, or SLURM running). | `running` |
| `paused` | Local jobs only: process group stopped with `SIGSTOP` (§16 Q11). | `paused` |
| `finishing` | The tools program has exited; Nucleo is reading its outputs and writing the records. | — |
| `succeeded` | Exit code 0 and outputs recorded. Terminal. | `completed` |
| `failed` | Non-zero exit, validation failure, SLURM failure, lost process, or a parent failed. Terminal. | `failed` |
| `cancelled` | Cancelled by a user (or by cancelling a parent). Terminal. | `cancelled` |

CREMP's `waiting_input` (an interactive task whose parents are done, waiting for the user to fill the form) is a `draft`: in Nucleo every job starts as a `draft`, and a create request can ask for `"submit": true` to submit it at once. A task marked `"interactive": true` in its task JSON (§7.2) is never submitted automatically.

Transitions (the only ones allowed; `JobState::canMove(from, to)` in `nucleo-core` is the single place they are defined, and every change goes through the Recorder, which appends one line to `events.jsonl`):

| From → To | Trigger (`cause` string written in `events.jsonl`) |
|---|---|
| `draft` → `waiting` | `submit` by a user, or `follow_up:<J>` (§7.2) |
| `draft` → `cancelled` | `cancel` (job discarded before running) |
| `waiting` → `draft`, local `queued` → `draft` | `hold` by a user (a SLURM job already in SLURM cannot be held; cancel it instead) |
| `running` → `paused` → `running` | `pause` / `resume` by a user, local jobs only (§16 Q11) |
| `paused` → `cancelled` | `cancel` |
| `waiting` → `queued` | `parents_succeeded` (scheduler) |
| `waiting` → `failed` | `parent_failed:<J>` / `parent_cancelled:<J>` (scheduler) |
| `queued` → `running` | `process_started` (local) / `slurm_running` (SLURM poll) |
| `queued` → `failed` | `validate_failed`, `submit_failed` (sbatch error), `slurm_<STATE>` before start |
| `running` → `finishing` | `process_exited:<code>` / `slurm_<STATE>` |
| `finishing` → `succeeded` | `outputs_recorded` |
| `finishing` → `failed` | `exit_code:<n>`, `outputs_invalid`, `slurm_<STATE>`, `tables_not_recorded` |
| `draft`/`waiting`/`queued` (not started) → `cancelled` | `cancel` by a user |
| `running`/`queued` (started) → `finishing` → `cancelled` | `cancel` by a user (local: SIGTERM, then SIGKILL after 10 s; SLURM: `scancel`). The job is `finishing` while the app-table rows it committed are applied (0.9.2); a paused job goes `running` first. |
| `succeeded`/`failed`/`cancelled` → `draft` | `rerun` by a user (§5.1) |
| `running`/`paused`/`queued` → `failed` | `service_restart_lost_process` (recovery, §4), `repair_lost_process` (§10.2) |
| `queued` → `finishing` | `slurm_<STATE>`: a SLURM job that started and ended between two polls |

### 5.1 Re-run and children

- A re-run keeps the job name and folder. The previous attempt's files (subfolders included) move to `attempts/<n>/` inside the job folder, `job.json` gets `attempt = n+1`, and the job returns to `draft` (parameters editable). CREMP deleted the files of the job folder instead and kept its subfolders.
- A job whose parent was re-run after the child finished gets `stale: true` in `job.json` (shown on the job card). It is not re-run automatically.
- Cancelling or failing a job fails its `waiting` children with cause `parent_failed:<J>` / `parent_cancelled:<J>`; running children are not touched. (In CREMP such children stayed `waiting_parent` for ever.)
- Parent links form a directed acyclic graph per project. Every `job_picker` parameter value is a parent (as in CREMP), plus any extra parents in the request. Setting parents or parameters refuses a change that would make a cycle (`cycle` error); CREMP had no check. Parents must be in the same project.
- A job adopted from another program's folder (`docs/adopt.md`, 0.18.0) has `origin` (what it was there) and may have `"rerunnable": false`: a re-run is then refused with `409 not_rerunnable`.
- Copy: a new `draft` with the same task, parameters and parents. Delete: only `draft` or terminal jobs. A job with children answers `has_children`, unless `?children=delete` (every job below it goes too) or `?children=keep` (0.10.0, the user's decision of 30/11/2026: only this job goes, as in CREMP; its children still name it, and a waiting child stays waiting). The folder is removed and the rows deleted. Job numbers are never reused: `project.json` keeps `next_job`.
- Notes: `job.json` has a `notes` text editable in any state, kept apart from parameters (CREMP appended lifecycle notes into `params.notes`).
- Each start of a job gets a new `run_id` (UUID) written in `job.json` and passed to the tools program. Nucleo ignores any result whose `run_id` is not the job's current one (CREMP's stale-worker check, kept).

## 6. Disk layout, job folder and logging files

### 6.1 Storage tree

Decided by the user on 28/11/2026: Nucleo saves inside MFF's storage, root `/home/local/nusbf/MFF-core/nucleo` (local ext4 on nusbf, NFS-mounted at the same path on the SLURM nodes GPU2 and GPU5). One folder per user, one folder per project inside it, the jobs inside that:

```
<storage root>/
    .nucleo/                     Nucleo's general data: logs/, instruments/ (the configuration stays in /etc/nucleo, root-owned, §16 Q1)
    <username>/
        .nucleo/                 projects.json (next project number), preferences-<app>.json
        <project folder>/
            project.json         project record (truth for the project; holds its app)
            project.sqlite       the project's SQLite record (§10)
            .nucleo.lock         project lock (§12.2)
            J1/  J2/  ...        job folders
```

A project's app is a field of `project.json`, not a folder level: the projects of all apps of a user are side by side, numbered `P<n>` per user over all apps. A Unix user name cannot start with a dot, so the `.nucleo` folders never clash with a user's folder.

Project folder and job names (§16 Q6): `P<n>_<name>_<ddMMyy>` and `J<n>`, as in CREMP.

Permissions: every user folder, project folder and job folder is created by `nucleo-launch` **as the asking user** (§16 Q1), mode 0770, with an ACL giving the service account `nucleo` rwx and default ACLs (`nucleo` and the user rwx) so that files written by either side stay readable and writable by both. `namlb` has full permission on all folders (ACL on the root, §18).

### 6.2 Files in every job folder

Who writes each file: **N** = Nucleo service (through the Recorder or a runner), **T** = tools program (`nucleo-tools`).

| File | By | Content |
|---|---|---|
| `job.json` | N | The job record, rewritten (write to `job.json.tmp`, fsync, rename) at every state change. **The truth.** Schema below. |
| `params.json` | N | The task parameters as submitted (copy of what was validated). |
| `inputs.json` | N | For each parent: job name, task, state, folder (relative to the storage root) and the parent's `outputs.json`. Written before validation and start. Tasks find their inputs here, not by guessing sibling folder names as CREMP tasks did. |
| `command.txt` | N | The exact command line run, one line, shell-quoted. |
| `rerun.sh` | N | Executable script that re-runs the job by hand with the same environment and command (for debugging). Does not touch the records. |
| `slurm_script.sh` | N | SLURM jobs only: the full `sbatch` script. |
| `slurm.out`, `slurm.err` | SLURM | SLURM jobs only: SLURM's own output files (`#SBATCH -o/-e`). |
| `stdout.log`, `stderr.log` | wrapper | Terminal output of the tools program, each line prefixed `dd/MM/yyyy HH:mm:ss.zzz ` by `nucleo-run` (§6.4). |
| `task.log` | T | The normal log: what the task did, for the user. `nucleo-tools` `TaskLog`. |
| `debug.log` | T | Debug detail, always full (no level filter). `nucleo-tools` `DebugLog`. |
| `events.jsonl` | N | One JSON line per state change: `{"time":"2026-11-27T21:04:05.123Z","from":"queued","to":"running","cause":"process_started","by":"service"}`. |
| `environment.txt` | T | Machine, user, uid/gid, OS, Nucleo version, tools program version and git commit, Qt version, SLURM job id / node list, relevant environment variables, loaded modules. Written at task start. |
| `timing.json` | N | `{"created":…,"submitted":…,"queued":…,"started":…,"ended":…,"recorded":…,"phases":[{"name":"motion correction","start":…,"end":…}]}`. Written by Nucleo only; the tool reports its `phases` in `outputs.json` and Nucleo copies them here at finishing (one writer per file). |
| `resources.json` | N | Requested and used resources: CPUs, memory, GPUs, wall time, disk used by the job folder; local from `/proc` sampling of the job's own process group (peak RSS, CPU time) and `getrusage`; SLURM from `sacct` (`MaxRSS`, `TotalCPU`, `Elapsed`, `AllocTRES`). |
| `progress.json` | T | `{"fraction":0.42,"message":"movie 420/1000","time":…}`, rewritten by the tool; read by Nucleo when a client polls. |
| `live.jsonl` | T | App-specific live data for the window's plots, one line `{"time":…,"type":"movie","data":{…}}` per item. Nucleo does not read it; clients tail it through the API (§11). Replaces CREMP's `live_progress.jsonl` and its task-specific runner signals. |
| `outputs.json` | T | What the task produced: output files (path, kind) and result values. Written at the end; read by Nucleo in `finishing`. |
| `tables.jsonl` | T | Optional: app-table writes with commit points (§16 Q2, `app-tables.md`), applied by the service while the job runs and at its end. |
| `tables_state.json`, `table_input_<name>.jsonl` | N | How far `tables.jsonl` was applied; rows read for the task's `table_inputs` before the start. |
| `exit_code` | wrapper | The tools program's exit code, written by `nucleo-run` when it ends (lets recovery after a service restart and SLURM jobs know the result from a file). |
| `io.json` | wrapper | Bytes read and written by the program and its descendants and the current rates, from `/proc/<pid>/io` sampled every second by `nucleo-run` (as the job's user), written every 5 s and at the end; copied into `resources.json` as `io` (0.5.0, for CREMP's "Selected task" panel). |
| `attempts/<n>/` | N | Previous attempts after a re-run (§5.1). |

Times inside JSON files are ISO 8601 UTC (internal storage). Times shown to people (log line prefixes, GUI, web) use `dd/MM/yyyy`.

`job.json` (schema version 1):

```json
{
  "schema": 1,
  "app": "cremp",
  "user": "namlb",
  "project": "P3_apoferritin_271126",
  "job": "J7",
  "task": "motioncorr",
  "title": "Motion correction, grid 2",
  "state": "running",
  "attempt": 1,
  "run_id": "6f1c2a0e-1d0b-4c35-9a52-0f3b8c1e7a44",
  "parents": ["J5"],
  "stale": false,
  "notes": "",
  "execution": {"mode": "slurm", "slurm_job_id": "123456", "partition": "gpu", "cpus": 8, "mem_mb": 32000, "gpus": 1, "gpu_type": null, "time_limit": "04:00:00", "slurm_state": "RUNNING"},
  "local": null,
  "submitted_by": {"user": "namlb", "client": "desktop", "host": "nusbf-ws3"},
  "created": "2026-11-27T20:59:00Z",
  "updated": "2026-11-27T21:04:05Z",
  "exit_code": null,
  "error": null,
  "nucleo_version": "1.0.0",
  "tools_version": "2.0.0+g1a2b3c4",
  "origin": null,
  "rerunnable": true
}
```

`local` holds `{"host":…, "pid":…, "pid_start_time":…}` for local jobs (used by recovery, §4). `job.json` has exactly one writer (the Recorder) and one shape; CREMP had two writers with different shapes for the same file. No app-specific export format (CREMP's CryoSPARC-like `job.json`, `job_manifest.json`, `workspaces.json`) is written by Nucleo; an app that needs one writes it as a task output.

The window never writes into a job folder (CREMP's `widget_state.json` plot cache moves to the user's local cache folder).

### 6.3 The logging rule

Three separate mechanisms, each in its own file, for every job:

1. **Terminal output** — whatever the tools program and the programs it calls write to stdout/stderr. Captured by the wrapper `nucleo-run` (local and SLURM alike) into `stdout.log` / `stderr.log` with a time stamp per line. Tasks never write their log messages there.
2. **Normal log** — `task.log`, written only through `TaskLog::info/warning/error` in `nucleo-tools`, every line time-stamped, with a header (task, app and versions) and a footer (duration, result) written by `nucleo-tools` as CREMP's footer guard did. Validation errors are written here too (CREMP sent them to the console only). For the user.
3. **Debug detail** — `debug.log`, written only through `DebugLog::d(...)` in `nucleo-tools`; always full, every run (no switch to turn it on or off). For the developer.

`TaskLog` messages are also copied into `debug.log` (so `debug.log` is complete on its own), but never the other way round.

Service-level logs, in `<storage root>/.nucleo/logs`:
- `nucleo-<ddMMyyyy>.log` — the service log (start/stop, configuration, registration files loaded, recovery, SLURM poll errors, record errors), one file per day, kept 90 days.
- `requests-<ddMMyyyy>.jsonl` — every API request: time, client address, user, client type and credential, method, path, job/project touched, HTTP status, duration. One file per day, kept 1 year.

### 6.4 Time-stamping terminal output

Every job, local or SLURM, runs the tools program under `nucleo-run` (a small program installed with Nucleo): it reads the tools program's stdout/stderr as they arrive, prefixes each line with the time and appends it to `stdout.log` / `stderr.log`, writes `exit_code` at the end, and adds the host (and SLURM job id/node) to `environment.txt`. Because the wrapper owns the files, a local job keeps its logs and result if the service restarts while it runs. For SLURM jobs `slurm.out` / `slurm.err` then hold only SLURM's and the wrapper's own messages.

## 7. Apps: registration file, task JSON, tools program contract

### 7.1 Registration file

Each app installs one file, `<prefix>/share/nucleo/apps/<app id>.json`. Nucleo reads every file in `registration_dirs` at start and on `POST /api/v1/admin/reload`.

```json
{
  "schema": 1,
  "app": "cremp",
  "name": "CREMP",
  "version": "2.0.0",
  "nucleo_min_version": "1.0.0",
  "tools_program": "/usr/local/bin/cremp-tools",
  "tasks_dir": "/usr/local/share/cremp/tasks",
  "project_model": "many_jobs",
  "main_task": null,
  "theme": {"primary": "#2b6cb0"},
  "quick_requests": ["list_collections", "read_mrc_header"],
  "slurm_defaults": {"partition": "cpu", "cpus": 4, "mem_mb": 8000, "time_limit": "02:00:00"},
  "environment": {"modules": ["cuda/12.4"], "vars": {"OMP_NUM_THREADS": "${cpus}"}},
  "software": {"motioncor3": {"module": "motioncor3/1.1", "program": "MotionCor3"}},
  "config": "/etc/nucleo/apps/cremp.config.json",
  "app_tables": "tables.json"
}
```

- `software`: external programs the tasks call, with the module that provides them. The tools program checks them where the task runs (on the SLURM node for SLURM jobs) at the start of `run` and fails with a clear message; `<app>-tools describe --check-software` reports them for the admin. (CREMP's `SoftwareRegistry` table was compiled in and its probe was never called, so MotionCor3 was always "not found".)
- `config`: the app's facility settings (microscopes, facility name, ...), read by the tools program and served read-only to the window (`GET /apps/{app}/config`). Replaces parameters CREMP's window injected into every job.

- `project_model`: `many_jobs` (CREMP: job cards) or `main_job` (guida-MX, CrystalEye: one main job of task `main_task` per project, other jobs are its children).
- `tasks_dir`: one task JSON file per task (§7.2). The service lists tasks from this folder; it does not ask the tools program.
- `quick_requests`: the names the API may forward (§8.3); anything else is refused.
- `app_tables`: optional, see §16 Q2.

### 7.2 Task JSON

One file per task, `<tasks_dir>/<task>.json`, installed as a file (not compiled into Qt resources as in CREMP, so the service can read it). The same file drives the GUI parameter form (`nucleo-gui` `ParameterForm`), the web form (MFF module), and validation (Nucleo checks types, ranges and `required` before calling the task's own `validate`). It is CREMP's `resources/tasks_json/*.json` format with its keys kept where they work, and the gaps `cremp` found closed.

```json
{
  "schema": 1,
  "task": "motioncorr",
  "title": "Motion correction",
  "description": "Aligns movie frames and writes summed micrographs.",
  "interactive": false,
  "execution": {"modes": ["slurm", "local"], "default": "slurm",
                "slurm": {"partition": "gpu", "cpus": 8, "mem_mb": 32000, "gpus": 1, "gpu_type": null, "time_limit": "04:00:00"},
                "local": {"cpus": 8, "gpus": 1}},
  "groups": [{"id": "main", "title": "Input"}, {"id": "advanced", "title": "Advanced", "collapsed": true}],
  "params": [
    {"id": "source_job", "type": "job_picker", "label": "Imported movies", "job_types": ["import_epu", "copy_epu"], "status_filter": ["succeeded"], "required": true, "group": "main"},
    {"id": "patch", "type": "integer", "label": "Patches", "default": 5, "min": 1, "max": 20, "group": "advanced"},
    {"id": "dose", "type": "real", "label": "Dose per frame (e/Å²)", "default": 1.0, "min": 0, "max": 100, "decimals": 3, "group": "main"},
    {"id": "gain", "type": "file", "label": "Gain reference", "filter": "*.mrc *.tiff", "dialog_start_dir_from_prefs": "paths.gain", "group": "main"},
    {"id": "collection", "type": "combobox", "label": "Collection", "options_from": {"quick": "list_collections", "args": {"job": "${source_job}"}}, "required": true, "group": "main"},
    {"id": "sample_name", "type": "text", "label": "Sample", "default": "", "default_from_prefs": "sample.name", "group": "main"},
    {"id": "eer_group", "type": "integer", "label": "EER grouping", "default": 32, "visible_if": {"param": "format", "equals": "eer"}, "group": "advanced"}
  ],
  "follow_up": [{"on": "succeeded", "task": "report", "params": {"source_import_job": "${job}"}, "submit": false}]
}
```

- **Parameter types** (one list, used by every reader; the form shows an error for any other type instead of skipping the field as CREMP's form did with `int`/`float`/`enum`/`path`): `checkbox`, `integer`, `real`, `text`, `combobox`, `checklist`, `stringlist`, `file`, `folder`, `folder_list`, `job_picker`.
- **Keys:** `id`, `type`, `label`, `tooltip`, `default`, `default_from_prefs` (dot path into the user's preferences for this app, kept by Nucleo, §11), `required` (enforced, unlike CREMP), `min`, `max`, `decimals`, `options` (`[{label,value}]`), `options_from` (a quick request that returns the options; replaces CREMP's window code that filled `combobox`/`checklist` options by parameter id), `job_types`, `status_filter` (for `job_picker`), `filter`, `dialog_start_dir_from_prefs`, `group`, `visible_if`, `enabled_if` (new: CREMP had no visibility rules).
- **Defaults** live only in the task JSON (CREMP also had a C++ `defaultParams()`, a second source). The form applies `min`/`max` before the default (CREMP set the value first, so Qt's default range could clip it).
- A saved value that is no longer offered (a `job_picker` job deleted, a `combobox` option gone) leaves the field empty (workspace rule; CREMP's `combobox` kept the default instead).
- **Execution:** `modes` (allowed) and `default`; the request may pick another allowed mode and change resources. CREMP's `forced_mode` is `modes` with one entry; its `slurm_target` parameter (`slurm:<node>:<partition>`) becomes the request's `execution` block, not a parameter.
- **No hidden injected parameters.** CREMP's window added `facility_*`, `microscopes_json`, `report_job_dir` and others; in Nucleo facility settings are an app configuration file the tools program reads (§16 Q13), and other jobs' folders come from `inputs.json`.
- **`interactive`:** never submitted automatically (CREMP's `isInteractive`).
- **`follow_up`:** jobs Nucleo creates when this job reaches a state, so it also happens with no window open (CREMP created the report after a copy in its main window only, and only for the project on screen). §16 Q12.

### 7.3 Tools program command line (`nucleo-tools` provides `main()`)

```
<app>-tools run   --job-dir <path>                 run the task named in <path>/job.json with <path>/params.json
<app>-tools validate --task <t> --params <file>    check parameters; prints {"ok":bool,"errors":[{"param":…,"message":…}]}
<app>-tools quick <name> --args <json>             quick request; prints one JSON object on stdout, exit 0/1
<app>-tools describe                               prints {"app":…,"version":…,"tasks":[…]} (for check-and-repair and tests)
<app>-tools --version
```

A task is a C++ class derived from `nucleo::Task`:

```cpp
class Task {
public:
    virtual ~Task();
    virtual QString name() const = 0;                       // matches <task>.json "task"
    virtual ValidationResult validate(const Params&) const; // default: checks against the task JSON
    virtual int run(TaskContext& ctx) = 0;                  // does the work; returns exit code
    // Helpers on TaskContext: params(), jobDir(), log() (task.log), debug() (debug.log),
    // progress(fraction, message), phase(name) (timing.json), runCommand(program, args)
    // (runs an external program, its terminal output goes to stdout.log/stderr.log and
    // the command line into debug.log), addOutputFile(path, kind), setResult(key, value),
    // tableUpsert / tableUpdate / tableCommit (app tables, app-tables.md).
};
```

`run` with `--job-dir` writes `environment.txt` first, then `progress.json`, `task.log`, `debug.log`, `timing.json` phases, and at the end `outputs.json`. Exit codes: `0` success, `1` task failed, `2` invalid parameters, `3` internal error. A tools program never opens a database and never writes `job.json` or `events.jsonl`.

`validate` and `run` receive the parent jobs through `ctx.inputs()` (from `inputs.json`), never through a database or by guessing folder names. Cancel is cooperative first (`ctx.isCancelRequested()`, set when the tools program gets `SIGTERM`), then forced (`SIGKILL` of the process group after 10 s). Tasks never read the user's preferences file; preference values reach a task only as parameters.

How CREMP's `PipelineTask` virtuals map (§15): `type` → `name`; `defaultParams` → task JSON `default`s; `validate(params, graph)` → `validate(params, inputs)`; `buildCommand` + `parseOutput` → `run` (in CREMP three of four tasks returned the command `true` and did all their work in `parseOutput`, in the app's own process; in Nucleo all work runs in the tools program); `executionPolicy`, `requiresGpu`, `minGpuCount`, `buildSlurmConfig` → task JSON `execution`; `isInteractive` → `interactive`; `discoverInputJobs`, `requiredInputTypes`, `inputSpec`, `applyQcFilter` (no callers in CREMP) → not carried over.

## 8. How the service runs work

### 8.1 Scheduler

Every second: for each `waiting` job whose parents all `succeeded` → `queued`; for each `queued` local job, start it if its `cpus` and `gpus` fit in the free local budget (`max_cpus`, `max_jobs`, local GPUs) — first submitted, first started, in the order stored in MariaDB (`queued_at`), so the order survives a restart; a job that does not fit does not block smaller jobs behind it from other users. SLURM jobs go to SLURM as soon as they are `queued` (SLURM does the queuing). Readiness is computed in one place (`Scheduler::isReady`); CREMP computed it in three places and had no CPU budget. Concurrency limits per user: none in version 1 (§16 Q8).

### 8.2 Starting a job

1. Recorder: `params.json` and `inputs.json` written, new `run_id`.
2. `validate` (runs `<app>-tools validate` as the user, on the server); failure → `failed` with the errors in `job.json.error` and `task.log`.
3. Write `command.txt`, `rerun.sh` (and `slurm_script.sh`).
4. Start (§9) as the asking user. Local: Recorder `running`. SLURM: the SLURM job id is recorded at once in `job.json` (CREMP never stored it); the job stays `queued` until SLURM reports it running. If `sbatch` fails, the job goes to `failed` with cause `submit_failed` and the `sbatch` error in `task.log` (CREMP ignored the failure and left the job `running`).
5. Every job, local or SLURM, runs the same entry point: `<app>-tools run --job-dir <dir>`. (In CREMP only `copy_epu` re-ran the app on the SLURM node; other tasks' SLURM jobs never reached their output step.)

### 8.3 Quick requests

`POST /api/v1/apps/{app}/quick/{name}` runs `<app>-tools quick <name> --args '<json>'` as the asking user on the server, timeout 30 s, and returns the JSON it prints. Logged in `requests.jsonl` (and stderr kept in `nucleo.log` on failure). No job, no records. Keeping a tools program warm: §16 Q3.

## 9. Local and SLURM execution

The task JSON gives the allowed modes and the default; the submit request may choose another allowed mode and override resources within the task's limits.

### 9.1 Local

- `QProcess` (asynchronous, on the service's main thread; no thread per job as CREMP's `LocalJobWorker` had) started through the launch step (§16 Q1) as the asking user, in a new process group, working directory = job folder, `stdin` closed. The program and its arguments are passed as a list, never as one `/bin/sh -c` string (CREMP concatenated unquoted paths into a shell string).
- The process is `nucleo-run … -- <app>-tools run --job-dir <dir>` (§6.4): stdout/stderr are written as they arrive, line by line, time-stamped, into `stdout.log` / `stderr.log` (CREMP read them only after exit, into memory, and did not save them). The service follows progress from the files, not from pipes.
- Environment: a clean environment (`PATH`, `HOME`, `USER`, `LANG`, then the registration file's `environment.vars`, with `${cpus}` etc. substituted); `module load` lines from the registration file are put in `rerun.sh` and in the launch command. (CREMP's local jobs inherited the app's environment.)
- Cancel: `SIGTERM` to the process group, `SIGKILL` after 10 s. Pause/resume: `SIGSTOP`/`SIGCONT` to the process group.
- `resources.json`: peak RSS and CPU time sampled from `/proc` for the job's process group every 5 s plus the final rusage (CREMP's `/proc/self` figures mixed all jobs of the process together).

### 9.2 SLURM

`slurm_script.sh`:

```bash
#!/bin/bash
#SBATCH --job-name=cremp_P3_J7
#SBATCH --partition=gpu
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=8
#SBATCH --mem=32000M
#SBATCH --gres=gpu:1
#SBATCH --time=04:00:00
#SBATCH --output=<job dir>/slurm.out
#SBATCH --error=<job dir>/slurm.err
#SBATCH --chdir=<job dir>
module load cuda/12.4
exec /usr/local/bin/nucleo-run --job-dir <job dir> -- /usr/local/bin/cremp-tools run --job-dir <job dir>
```

- The script is generated by Nucleo from the job's `execution` block. Since 0.10.0 (the user's decision of 30/11/2026), a job may instead carry the user's own template (`execution.script_template`, `api.md` §5): Nucleo fills its tokens, and `{{COMMAND}}`, `{{OUTPUT_LINE}}` and `{{ERROR_LINE}}` are required so that the job can be followed. CPUs are requested as `--cpus-per-task` with `--ntasks=1` (CREMP used `--ntasks`). GPUs: `--gres=gpu:N` or `gpu:TYPE:N`. `--account` / `--qos` are added if the task or request sets them (none in CREMP).
- Submitted with `sbatch --parsable <job dir>/slurm_script.sh` **as the asking user** (§16 Q1), so SLURM accounting, GRES limits and fair-share see the real user (requirement 8). The SLURM job id is written into `job.json` at once.
- State list checked against the installed `squeue` man page (SLURM 25.11.6, 27/11/2026).
- Polling every `poll_interval_s` (15 s) with one `squeue --json` call for all of Nucleo's SLURM jobs, and one `sacct --json -j <ids>` for the jobs that left `squeue`; run asynchronously (QProcess), never blocking the service (CREMP polled each job with its own synchronous `squeue`/`sacct` every 5 s on the GUI thread). Mapping (every SLURM state is listed; CREMP treated anything other than `PENDING`/`RUNNING` as finished):
  - `PENDING`, `CONFIGURING`, `REQUEUED`, `REQUEUE_HOLD`, `REQUEUE_FED`, `RESV_DEL_HOLD` → `queued`
  - `RUNNING`, `COMPLETING`, `STAGE_OUT`, `SIGNALING`, `SUSPENDED`, `STOPPED`, `RESIZING` → `running` (the SLURM state is kept in `job.json.execution.slurm_state` and shown)
  - `COMPLETED` → `finishing`; then `succeeded` if `exit_code` is 0 and `outputs.json` is valid, else `failed`
  - `FAILED`, `TIMEOUT`, `OUT_OF_MEMORY`, `NODE_FAIL`, `BOOT_FAIL`, `DEADLINE`, `PREEMPTED`, `SPECIAL_EXIT`, `REVOKED` → `finishing` → `failed` with cause `slurm_<STATE>`
  - `CANCELLED` → `cancelled` if Nucleo asked for it, else `failed` with `slurm_CANCELLED`
  - in neither `squeue` nor `sacct` for 10 minutes: use the `exit_code` file if present; otherwise `failed` with cause `slurm_lost` (CREMP retried `sacct` for ever).
- The node never touches a database and never starts other jobs; only the service records results and promotes children (in CREMP the node-side process reloaded the project's database, marked every running job `failed`, and could start children itself).
- Cancel: `scancel <id>` as the user. Pause is not offered for SLURM jobs (`scontrol suspend` needs an operator; CREMP's SLURM pause changed only its own label).
- `nucleo-run` (installed with Nucleo): time-stamps stdout/stderr into the job's `stdout.log` / `stderr.log`, writes `exit_code`, and adds the SLURM node and job id to `environment.txt`. The same wrapper is used for local jobs started through the launch step, so both modes produce identical files.
- Requires the job folder on storage visible from the nodes (BeeGFS `<storage root>`).

## 10. The three records, the Recorder, check-and-repair

Written only by the service, only in `Recorder` (one class, one place), always all three, in this order:

1. `job.json` in the job folder (and `project.json` for projects) — **the truth**.
2. SQLite, `<project folder>/project.sqlite`.
3. MariaDB, one database per app: `nucleo_<app id>` (`nucleo_cremp`, `nucleo_guida_mx`, `nucleo_crystaleye`).

```cpp
// The only function that changes a job. Validates the transition, then writes the three records.
Result Recorder::apply(JobChange change);   // state, params, slurm id, outputs, error ...
```

If step 2 or 3 fails, the change is still valid (step 1 succeeded); the failure goes to `nucleo.log` and the job is added to an in-memory "behind" list that the next check-and-repair pass (run every 10 minutes and at start) fixes. If step 1 fails, nothing else is written and the change is refused.

### 10.1 Tables

SQLite (per project) and MariaDB (per app) hold the same job columns; MariaDB adds users and projects:

Both records use the same tables with natural keys (`username`, `folder`, `job`), so the same rows are written to either and a project's rows can be compared directly:

```
schema_version(version, applied)
users(username PK, created)
projects(username, folder, name, number, created, updated, archived, next_job, json_sha1)      PK (username, folder)
jobs(username, folder, name, task, title, state, attempt, run_id, stale, notes, parents_json,
     params_json, execution_mode, slurm_job_id, slurm_state, slurm_partition, cpus, mem_mb, gpus,
     exit_code, error, submitted_user, client, created, updated, queued_at, started, ended,
     nucleo_version, tools_version, json_sha1)                                                PK (username, folder, name)
job_events(username, folder, job, seq, time, from_state, to_state, cause, by_who)            PK (..., seq) = line of events.jsonl
job_outputs(username, folder, job, path, kind)                                               PK (..., path)
job_resources(username, folder, job, mode, slurm_job_id, wait_s, wall_s, cpus_req, mem_mb_req,
              gpus_req, cpu_s, mem_mb_max, disk_mb, data_json)                               PK (username, folder, job)
```

- Every field of `job.json` that matters after a restart is a column (CREMP lost the SLURM job id, queue position, commands and logs on reload because they were not stored).
- `json_sha1` records which version of `job.json` (or `project.json`) the row was built from.
- Paths are stored relative to `<storage root>`, so moving the storage root needs no rewrite of rows (CREMP stored absolute paths and rewrote them with SQL `REPLACE` on a move).
- `job_resources` follows CREMP's `job_accounting` columns (which CREMP never filled); here the Recorder fills it at `finishing` from `resources.json`.
- SQLite on BeeGFS: rollback journal (`journal_mode=DELETE`, not WAL, which needs shared memory that network file systems do not give), `busy_timeout=5000`. Only the Nucleo holding the project lock (§12.2) writes it; other readers open it read-only.
- Schema changes: numbered migrations, each run once and recorded in `schema_version` (CREMP's v1 migration ran on every open).

### 10.2 Check-and-repair

`nucleo check [--app A] [--user U] [--project P] [--repair]` (also `POST /api/v1/admin/check`):

1. Walk the storage tree; for every job folder read `job.json` (and `events.jsonl`).
2. Compare with the SQLite row and the MariaDB row (`json_sha1`).
3. Report: missing in SQLite/MariaDB, behind (older sha1), extra rows with no folder, folders with no `job.json` (cannot be rebuilt: reported only), jobs left in a non-terminal state with no live process or SLURM job.
4. With `--repair`: rebuild the missing/behind rows from `job.json`; delete rows with no folder (after listing them); move dead non-terminal jobs to `failed` with cause `repair_lost_process` through the Recorder.

Output: a table on the terminal and `check-<ddMMyyyy-HHmm>.json` in the log folder.

## 11. Web API

HTTP + JSON, Qt HTTP Server, trusted network only, progress by polling. All paths under `/api/v1`. Same API for the desktop app (`nucleo-gui` `NucleoClient`) and the web (MFF module).

### 11.1 Who is asking (trusted network)

- Requests from addresses outside `allowed_networks` are refused (403) before routing.
- Every request names the user (§16 Q1):
  - desktop clients send a MUNGE credential (`Authorization: Munge <cred>`), made by `munge` on the workstation; Nucleo checks it with `unmunge` and takes the uid from it. MUNGE is already running here for SLURM (`AuthType = auth/munge`, checked on nusbf.ncl.ac.uk), so a desktop cannot claim to be someone else;
  - MFF's server sends a service token (`Authorization: Bearer <token>`, in `/etc/nucleo/clients.json`). The token is bound to one Unix account, its apps and tasks, and optionally its networks; `X-Nucleo-On-Behalf-Of` names the MFF user, who is recorded (0.9.0, the user's decision of 30/11/2026: MFF submits the scan jobs; `api.md` §1.1, §3);
  - the local Nucleo (§12) accepts only `127.0.0.1` and only its own user.
- Each request also sends `X-Nucleo-Client: desktop|web|cli` and the client version, recorded in `requests.jsonl` and `job.json.submitted_by`.
- A user sees and changes only their own projects; `namlb` (configured `admins=` list) can see all.

### 11.2 Endpoints

| Method | Path | Does |
|---|---|---|
| GET | `/health` | `{"status":"ok","version":"1.0.0","api":1}` (no auth) |
| GET | `/apps` | registered apps: id, name, version, project_model, theme |
| GET | `/apps/{app}/tasks` | task list (task, title, description) |
| GET | `/apps/{app}/tasks/{task}` | the task JSON (§7.2) |
| POST | `/apps/{app}/quick/{name}` | quick request (§8.3), body = args |
| GET | `/apps/{app}/config` | the app's facility settings (§7.1 `config`), read-only |
| GET, PUT | `/apps/{app}/preferences` | the user's preferences for this app (used by `default_from_prefs`) |
| GET | `/apps/{app}/projects` | the user's projects (`?user=` for admins) |
| POST | `/apps/{app}/projects` | create: `{"name":…}` → project |
| GET | `/apps/{app}/projects/{p}` | project + job summaries |
| PATCH | `/apps/{app}/projects/{p}` | rename (display name only), archive |
| GET | `/apps/{app}/projects/{p}/jobs` | job summaries (`?state=`, `?since=<iso>` for polling) |
| POST | `/apps/{app}/projects/{p}/jobs` | create a `draft`: `{"task":…,"title":…,"params":{…},"parents":[…],"execution":{…},"submit":false}` |
| GET | `/apps/{app}/projects/{p}/jobs/{j}` | full `job.json` + `progress.json` |
| PATCH | `/apps/{app}/projects/{p}/jobs/{j}` | edit params/title/execution/parents (only in `draft`); `notes` in any state |
| DELETE | `/apps/{app}/projects/{p}/jobs/{j}` | delete (§5.1 rules) |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/submit` | `draft` → `waiting` |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/hold` | `waiting` / local `queued` → `draft` |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/pause`, `/resume` | local jobs only |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/cancel` | cancel |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/rerun` | → `draft` (§5.1) |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/copy` | new `draft` with the same task, parameters, parents |
| GET | `/apps/{app}/projects/{p}/jobs/{j}/events` | `events.jsonl` as an array |
| GET | `/apps/{app}/projects/{p}/jobs/{j}/logs/{name}` | one of `stdout`, `stderr`, `task`, `debug`, `live`, `slurm.out`, `slurm.err`; `?from=<byte offset>` returns only new bytes (polling tail) + `X-Next-Offset` |
| GET | `/apps/{app}/projects/{p}/jobs/{j}/files/{path}` | a file inside the job folder (outputs, images, PDFs); path checked to stay inside the folder |
| GET | `/admin/status` | queue, running jobs, SLURM poll state, record errors (admins) |
| POST | `/admin/check` | check-and-repair (§10.2), `{"repair":bool,…}` (admins) |
| POST | `/admin/reload` | reload registration files (admins) |

Job summary: `{"job":"J7","task":"motioncorr","title":…,"state":"running","attempt":1,"parents":["J5"],"stale":false,"progress":{"fraction":0.42,"message":…},"updated":…}`.

Errors: HTTP status + `{"error":{"code":"invalid_transition","message":"J7 is running; only draft jobs can be edited","details":{…}}}`. Codes: `bad_request`, `not_found`, `forbidden`, `invalid_params` (with per-parameter list), `invalid_transition`, `cycle`, `has_children`, `project_locked`, `tools_failed`, `internal`.

Polling: clients poll `GET …/jobs?since=<last updated>` every 2 s while a job they show is active, 15 s otherwise; log tails with `?from=`.

`docs/api.md` (written with the code) holds the full JSON schemas; the MFF module is built from it.

## 12. Desktop app

### 12.1 Server or local

- Default: the window connects to the Nucleo service on the server (`nucleo-gui` setting `server=http://nusbf:8740`).
- "Local" option: the window starts `nucleo --local --port 0 --storage <path>` on the workstation as the logged-in user (it prints its port on stdout; the window reads it), and talks to it over `127.0.0.1`. Same API, same job folders, same records (the server's MariaDB too, §16 Q7, so jobs run locally appear on the web; if MariaDB cannot be reached, the rows are marked behind and check-and-repair writes them later). Local SLURM submission works if the workstation is a SLURM submit host.
- Command line: `<app>-tools run --job-dir …` can always be run by hand (`rerun.sh` does that); for submitting through Nucleo from a terminal, `nucleo-cli` (part of the `nucleo` package) calls the API.

### 12.2 Project lock

`<project>/.nucleo.lock` (JSON: host, pid, nucleo instance id, user, since, heartbeat). A Nucleo writes into a project only while it holds the lock; it refreshes `heartbeat` every 30 s. Another Nucleo treats the lock as stale after 120 s without a heartbeat, takes it, and logs the take-over in `nucleo.log` and in the project's next event. `QLockFile` alone is not used because its stale detection works only on the same host and the storage is shared (BeeGFS). A request on a project locked by another Nucleo gets `409 project_locked` with the holder's host.

## 13. Security notes (trusted network)

- The service never runs tool code as its own account (§10, §16 Q1).
- File access through the API (`/files/`, `/logs/`) resolves the path and refuses anything outside the job folder (no `..`, no symlink escape).
- Quick request names and task names are checked against the registration file; parameters go to the tools program as a JSON file, never through a shell.
- No HTTPS in version 1 (trusted network, as in the plan); MUNGE credentials and the MFF token make the user identity checkable without it. TLS can be added in Qt HTTP Server later without changing the API.

## 14. Build and version scheme

- Qt 6.11 (installed at `/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64`), C++17, CMake ≥ 3.21 (3.31.6 installed), Ninja.
- **Qt HTTP Server is not installed in that Qt** (checked 27/11/2026: no `Qt6HttpServer` in `gcc_64/lib/cmake`; only its source in `6.11.1/Src/qthttpserver`). It must be added with the Qt maintenance tool before the service can be built. Qt Sql with `libqsqlite.so` and `libqsqlmysql.so` is installed.
- Build directory: `build/` (Release) and `build-debug/` (Debug), both git-ignored.
  ```
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<Qt>/gcc_64
  cmake --build build
  cmake --install build --prefix /usr/local
  ```
- One version for the whole repository, `MAJOR.MINOR.PATCH` in `project(Nucleo VERSION …)`:
  - MAJOR: a breaking change to the API, a library's public headers, the job folder format, or the registration/task JSON schema;
  - MINOR: additions that keep old apps working;
  - PATCH: fixes.
  The first approved working version is `1.0.0`. The git tag `v1.0.0` marks each release.
- Installed as a CMake package: `find_package(Nucleo 1.0 REQUIRED COMPONENTS Tools Gui)` in each app; targets `Nucleo::Core`, `Nucleo::Tools`, `Nucleo::Gui`. `NucleoConfigVersion.cmake` uses `SameMajorVersion`.
- The JSON files carry their own `schema` number (job.json, task JSON, registration file); Nucleo reads only the schema numbers it knows and reports anything else as an error (no fallback readers).
- The service reports its version and API version on `/health`; `nucleo-gui` refuses to talk to a service with another API major.

## 15. What is taken from CREMP's frozen runner

Source: the `cremp` session's reading of branch `frozen` (1885eb44), with `file:line` citations, in the shared notes file `cremp-runner-for-nucleo.md` (27/11/2026). Nothing of CREMP was built or run for it. Points marked [INF] there are inferences and are not repeated here as facts.

**Kept (the idea, rewritten generically):**
- Project → jobs `J<n>` with parents → tasks; composite key (project, job name).
- Task base class with a factory by task name; parameters described in a JSON file per task (§7.2 keeps CREMP's keys: `id`, `type`, `label`, `tooltip`, `default`, `default_from_prefs`, `min`, `max`, `options`, `job_types`, `status_filter`, `dialog_start_dir_from_prefs`, `required`, and its widget type names).
- Every `job_picker` value is a parent.
- Stale-worker check (CREMP compared worker identity before accepting a result) → `run_id` (§5.1).
- One log path with header and footer guard → `TaskLog` (§6.3).
- Cooperative cancel and pause flags in tasks → `ctx.isCancelRequested()`, `SIGSTOP`/`SIGCONT` for local jobs.
- Progress through a file as the channel between processes → `progress.json` and `live.jsonl`.
- `timing.json`, `task.log`, `slurm_script.sh` in the job folder; `job_accounting` columns → `job_resources`.
- The one-time re-import of jobs from `job.json` (CREMP migration v14) is the seed of check-and-repair (§10.2).
- Folder naming `P<n>_<name>_<ddMMyy>` and `J<n>` (§16 Q6).

**Changed (CREMP defects that a generic engine must not repeat):**

| CREMP on `frozen` | Nucleo |
|---|---|
| Only `copy_epu` re-ran the app on the SLURM node; other tasks' SLURM jobs never reached their output step and stayed `running` | Every job runs `<app>-tools run --job-dir` (§8.2) |
| A failed `sbatch` was ignored; the job stayed `running` | `failed` / `submit_failed` (§8.2) |
| Any SLURM state other than `PENDING`/`RUNNING` meant finished; `sacct` retried for ever | Full mapping, `slurm_lost` after 10 min (§9.2) |
| SLURM job id never stored; after a restart every `running`/`paused` job was marked `failed` in the database only, including SLURM jobs still running | Id stored in `job.json`; recovery re-attaches (§4) |
| The node-side process loaded the project's database, marked all running jobs `failed`, and could start children | Nodes never touch a database or start jobs (§9.2) |
| `job.json` had two writers and two shapes; the database was the truth; six job fields were not stored | One writer, one shape; `job.json` is the truth; every field stored (§6.2, §10.1) |
| Free-string states; readiness computed in three places; no cycle check; children of a failed parent waited for ever; a deleted parent left dangling ids | Enum and one transition table (§5); one `isReady`; cycle check; children fail; delete refused with children (§5.1) |
| No concurrency limit or resource check; one blocked id stopped the queue | CPU/GPU budget, order stored (§8.1) |
| No project lock (`cs.lock` written, never checked) | Heartbeat lock (§12.2) |
| `/bin/sh -c` with unquoted paths; inherited environment; stdout/stderr kept in memory only after exit | Argument list, clean environment, live time-stamped logs (§9.1) |
| One `QThread` per local job, with `QProcess` touched from two threads | Asynchronous `QProcess` on the service thread (§9.1) |
| Most work ran in-process in `parseOutput` inside the app | All task work in the tools program (§7.3) |
| No debug file, no service log; validation errors only on the console | `debug.log`, `nucleo.log`, `requests.jsonl`; errors in `task.log` (§6.3) |
| Task-to-task data found by guessing sibling folder names; hidden parameters injected by the window; tasks read `preferences.json` | `inputs.json`; app `config`; preferences only through parameters (§7) |
| `required` not enforced; no visibility rules; some types not rendered; C++ `defaultParams` as a second default source | Enforced; `visible_if`/`enabled_if`; one type list; defaults in JSON only (§7.2) |
| Auto-created report only in the window and only for the project on screen | `follow_up` run by the service (§7.2, §16 Q12) |
| Engine library linked Qt Widgets and held results widgets | `nucleo-core`/`nucleo-tools` link Qt Core only (§3) |
| SQLite in the user's local data folder, absolute paths, v1 migration on every open | One SQLite per project, relative paths, numbered migrations (§10.1) |
| `SoftwareRegistry` probe never called | `software` checked where the task runs (§7.1) |

**Left out (CREMP-specific or unused):** task-specific runner signals (movie, per-square limits, AFIS colours, square ranges, phase boundary, MotionCor movie results) — they become `live.jsonl` message types owned by the CREMP app; CryoSPARC-shaped exports (`CryoSparcExporter`, `StarFileWriter`, `job_manifest.json`, `workspaces.json`); microscope/facility parameter injection; `applyQcFilter` / exclusions (no caller); `libMetadata` EPU parsers (CREMP tools code); the `git log` staleness check of the old command line; the project "Archive" (it exported with a query on non-existent columns and then deleted the project; archive/move are not in version 1 and will be designed separately); the window's plot cache written into job folders.

**CREMP-specific tables:** `file_inventory` (275,756 rows in the user's live database, written by earlier CREMP versions; no writer on `frozen`), `file_inventory_stats`, `software_environments` → app tables (§16 Q2), declared by CREMP, not part of Nucleo's schema.

## 16. Decisions on the open questions

Approved by the user through `master` on 27/11/2026: each recommendation below is the decision.

Given by the user through `master` on 28/11/2026 for Q1: facility users group `DomainUsers` (gid 10000); service account `nucleo` (system account, uid 992, group `nucleo` gid 979, home `/var/lib/nucleo`, no login shell). MariaDB account `'nucleo'@'localhost'` with all privileges on `nucleo\_%`.* only; its password is in `/etc/nucleo/mariadb.secret` (folder 0750 root:nucleo, file 0600 nucleo:nucleo), readable by the `nucleo` account only. The sudoers rule for `nucleo-launch` is not installed yet.

**Q1. How a service account starts tools and SLURM jobs as the asking user.**
**Decided:** the service runs as a dedicated unprivileged account `nucleo`. It starts every tools process and every `sbatch`/`scancel` through one small launcher, `nucleo-launch`, allowed by a single sudoers rule (`nucleo ALL=(%DomainUsers) NOPASSWD: /usr/local/libexec/nucleo/nucleo-launch`). `nucleo-launch` accepts only fixed sub-commands (`run-local`, `sbatch`, `scancel`, `quick`, `validate`, `mkdir-job`), checks that the job folder is under `<storage root>/<that user>/`, that the program is a registered tools program, and then executes it as that user (sudo has already switched uid). The user identity it acts for comes only from a checked MUNGE credential (desktop) or the MFF token + user name (§11.1). SLURM then sees the real user, so GRES and fair-share checks work (requirement 8). The local Nucleo (§12.1) runs as the user and needs none of this.
Alternatives considered: running the service as root (too much power in an HTTP server); one Nucleo per user started on demand (many processes, harder MariaDB/queue view); SLURM REST `slurmrestd` with per-user JWT (only covers SLURM, not local jobs).

**Q2. Who fills app-specific tables (e.g. CREMP's file inventory) when tools never write a database.**
**Decided:** the app declares its extra tables in its registration (`app_tables`: table name, columns, types, key). Tools write rows with `ctx.addTableRow(table, row)` into `table_<name>.jsonl` in the job folder (CREMP's `file_inventory` has 275,756 rows in one user's database, too many for `outputs.json`). The Recorder inserts them into SQLite and MariaDB (tables prefixed `app_`) in `finishing`, in the same order as the other records. The files stay the truth, so check-and-repair can rebuild app tables too.
**Built as (0.6.0, 30/11/2026, master's request for guida-mx and CREMP):** the tables live in a database target named in Nucleo's configuration (`[table_target.<name>]`, login file 0600 `nucleo:nucleo`, allowed apps), such as mff-mx's and mff_module_cryoem's raw-data tables, not in Nucleo's own SQLite/MariaDB. The service reads rows for a task before it starts (`table_inputs` → `table_input_<name>.jsonl`) and applies the task's `tables.jsonl` (upsert, update, commit points; `$ref` ids by natural key; hashed keys) while the job runs and at its end. Tools still never open a database. Internal app tables (in SQLite and Nucleo's MariaDB, rebuilt by check-and-repair) are not built: no app asked for them. Details: `app-tables.md`.
**Who starts the scans (the user's decision of 30/11/2026):** MFF, through the job API (`api.md` §3), when a folder is added or Rescan is pressed. A folder watcher built in 0.7.0 was removed in 0.9.0.

**Q3. Keeping a tools program warm for quick requests.**
**Decided:** not in version 1. Start the tools program per quick request and measure (`requests.jsonl` has the duration). If a quick request the GUI waits on takes more than ~300 ms, add a `serve` mode to `nucleo-tools` (one process per app and user, JSON lines over stdin/stdout, closed after 10 minutes idle) without changing the API.

**Q4. How API/library changes are announced to the app sessions.**
**Decided:** `CHANGELOG.md` in this repo, one entry per version with "Breaking", "Added", "Fixed". Every MAJOR or MINOR release: the `nucleo` session messages `master` and the three app sessions with the version and the changelog entry. Apps state the version they need in `find_package` (§14), so a build against a too-old Nucleo fails at configure time.

**Q5. Where Nucleo's documentation lives.**
**Decided:** in this repo, `docs/`: `design.md` (this file), `api.md` (web API, for the MFF module and `nucleo-gui`), `job-folder.md` (every file of §6, for anyone debugging a job), `tools-guide.md` (how to write a tools program and a task, for the app sessions). Installed to `<prefix>/share/doc/nucleo/`.

**Q6. Project and job naming on disk.**
**Decided:** keep CREMP's scheme. Project folder `P<n>_<name>_<ddMMyy>` (`P<n>_<ddMMyy>` with no name; n counted per user per app and never reused, kept in `<storage root>/<user>/<app>/projects.json`; name reduced to letters, digits, `_` and `-`, spaces to `_`, as CREMP's `sanitizeName`; date of creation), fixed at creation; the display name is in `project.json` and can be changed without renaming the folder. Jobs `J<n>`, counted per project, never reused (a deleted job's number is not given again).

Other points found while writing this design, decided the same way:

- **Q7.** Should jobs run by a "local" Nucleo on a workstation also be written to the server's MariaDB — **decided: yes**, so the web sees them. **Not built (29/11/2026):** MariaDB has one account, the service's (`'nucleo'@'localhost'`, Q1), so a local Nucleo running as a person cannot write it; since 0.4.0 a local Nucleo does not try (records: `job.json` and SQLite, one INFO line at start). Reaching the server's MariaDB from a local run needs a way the user decides (for example sending the records to the server Nucleo).
- **Q8.** Per-user limits on local jobs — **decided: none in version 1**; the global CPU budget only.
- **Q9.** Qt HTTP Server must be installed into Qt 6.11.1 with the maintenance tool (§14): the user is adding it (27/11/2026).
- **Q9b.** Qt 6.11.1's MySQL driver links `libmysqlclient.so.21`, which this Debian 13 machine does not have (it has `libmariadb.so.3`); and MariaDB has no account for Nucleo yet. Both are asked of `master`.
- **Q10.** `gh` is not installed on this machine, so the GitHub repo description ("C++ engine core (service, job runner, tools and GUI libraries) for the NUSBF Qt apps") was not set; it still needs setting on github.com or `gh` installing.
- **Q11.** Keep `paused` — **decided: yes for local jobs only**, as `SIGSTOP`/`SIGCONT` of the process group, because CREMP users have it; not for SLURM jobs, where CREMP's pause did nothing.
- **Q12.** `follow_up` in the task JSON, so a job such as CREMP's report after a copy is created by the service even with no window open — **decided: yes**, created as `draft` unless the task JSON says `submit: true`.
- **Q13.** App facility settings (microscopes, facility name) as one `config` file per app on the server, read by the tools program, instead of parameters injected by the window — **decided: yes**.

## 17. Implementation status (version 0.1.0)

Built and tested on nusbf (27–28/11/2026), Qt 6.11.1, SLURM 25.11.6. Tests: `ctest` in `build/`:
- `tst_core`: states and transitions, job.json round trip, names, task JSON validation;
- `tst_engine`: quick request; launcher refusals; another user refused; local job with every job file and SQLite = job.json; follow_up; `describe --check-software`; failing job and its child; pause/resume/cancel; rerun with `attempts/` and `stale`; one real SLURM job; check-and-repair;
- the three suites also pass in an AddressSanitizer/UBSan build (`build-asan/`);
- `tst_gui`: parameter form (types, range before default, visible_if, job_picker filters, preferences, no substitute for a value no longer offered, unknown type reported).

The test app is `examples/demo`: `demo-tools` (tasks `count` and `summary`, quick request `hello`) and `demo-window` (nucleo-gui). Screenshots taken offscreen against the dev service: `docs/images/demo-window-terminal.png`, `docs/images/demo-window-events.png`.

Built:
- `nucleo-core`, `nucleo-tools`, `nucleo-run`;
- `nucleo-launch` (§16 Q1): every job process, validation, quick request, sbatch, scancel, signal and job folder is started through it; directly for the service's own user, through `sudo -n -u <user>` for members of `[access] users_group`. It builds commands, environment and the sbatch script itself from root-owned configuration and registration files, and checks every path against `<storage root>/<user>/`;
- the service `nucleo`: web API (§11), scheduler, local and SLURM runners, recovery (re-attaches to running local processes), Recorder, check-and-repair (`nucleo check`, `POST /admin/check`), project lock, `follow_up`, service logs kept 90 days (requests 365 days), `nucleo --local`;
- `nucleo-gui`: `NucleoClient` (MUNGE credential per request), `Theme`, `ParameterForm`, `JobCard`, `JobView` (actions by state, parameters, log tails, events, outputs), `ProjectList`, `JobBoard`, `NewJobDialog`.

Qt's own MySQL driver needs `libmysqlclient.so.21`, absent on Debian 13, so Nucleo builds the driver from Qt's sources against `libmariadb` (`cmake/MariaDbDriver.cmake`) into its own plugin folder (`[paths] plugins`); the shared Qt installation is not changed.

Instrument channel (28/11/2026): `docs/instruments.md` (API agreed with `mff-cryoem`), `InstrumentHub` and the simulated TemControl in the service; `tests/instruments_smoke.py` (31 checks, run against the dev service, also its AddressSanitizer build).

Instrument log and sessions (28/11/2026): `POST /agent/log` stores the agent's log lines per run (files + SQLite index, ids stored once also across restarts), read back with `/sessions` and `/log` (`docs/instruments.md` §5.1, §6.1); `tests/instrument_log_test.py`.

Generic instruments (28/11/2026): an instrument is a registration file and a key in `[instruments] dir`, with no code (`docs/instruments.md` §1). The agent API for any instrument program is `docs/instrument-agent.md` (written for Scouteum and TemControl). Added at TemControl's request: `/agent/goodbye`, the server clock in every agent `401`, and agent batches up to 4 MiB with a per-line limit (oversized lines `rejected`). `[logs] dir` and `instruments.json`'s `data_dir` were removed: both follow the storage root. Tested with two real agent slots (`temcontrol`, `scouteum`): `instruments_smoke.py` 40/40 each, `instrument_log_test.py` 22/22 + 3/3 after a restart each.

Instrument programs, step 1 of the five-program plan (28/11/2026): the libraries `nucleo-agent` and `nucleo-app` (Qt ≥ 6.8, C++17, Linux and Windows/MSVC, no dependency on the rest of Nucleo), the template instrument `templates/instrument` (`<app>_devices`, `<app>_core`, `<app>d`, `<app>ctl`, `<app>`), and the remote control lease with the local operator first (`docs/instruments.md` §4.1). Design and tests: `docs/instrument-apps.md`.

Instrument records (28/11/2026, user's decision): runs and commands of every instrument in the three records: files (`commands/<id>.json`, session folders), the instrument's SQLite file, and MariaDB `<prefix>instruments`. Log lines are in the files and SQLite only. Check-and-repair covers them (`docs/instruments.md` §7.1); `tests/instrument_records_test.py` 18/18.

AI link (29/11/2026, the user's approval of `docs/ai-link.md`): AI requests become jobs of the `ai` app (skills as tasks, `nucleo-ai` as the tools program); the service relays each call to mff-ai's internal endpoint with the MFF service token; no AI text leaves the job folder. `docs/ai-link.md` §13; `tests/ai_link_test.py` 57/57 against a fake endpoint.

Version 0.2.0 (29/11/2026, for the three app rewrites): nucleo-tools and nucleo-gui finished for CREMP, guida-MX and CrystalEye (CHANGELOG.md): quick requests in a project or job folder, `file_roots`, `environment.source`, `Connection` (server or local), `main_job` helpers, `JobWatcher`, the app's own pages in `JobView`, `options_from` for checklists. Documentation for the apps: `tools-guide.md`, `gui-guide.md`, `api.md`, `job-folder.md`, installed with the example app `examples/app`. Development install `/home/linuxhomes/software/nucleo/0.2.0`; `tests/sdk_check.sh` builds the installed example against it and runs it on a local Nucleo (19/19); a SLURM job of the example with a setup script ran on a node (SLURM 12225).

Not done yet:
- MariaDB record: runs since 28/11/2026 in development (`[mariadb] database_prefix=nucleodev_`, `unix_socket` login of `namlb`); `tst_engine` checks that job.json, SQLite and MariaDB agree for every job and that check-and-repair rebuilds missing and stale MariaDB rows. Production (`'nucleo'@'localhost'`, secret readable by the `nucleo` account only) waits for the production install.
- Production install (sudoers rule, storage root and its ACLs, systemd unit, install paths): waits for the storage root path.
- Other users through sudo: not testable before the sudoers rule exists.
- App tables inside Nucleo's own records (§16 Q2; tables in a database target are built, `app-tables.md`), TLS, re-querying `options_from` when another parameter changes.
- Not exercised by a test: `Bearer` service tokens, `nucleo --local`, `module load` lines, `options_from` against a live quick request.

## 18. Production install

The procedure (for review, nothing installed yet): `docs/install.md`. Recommended: programs in `/opt/nucleo/<version>` (root-owned parents, Qt bundled), exported read-only to the SLURM nodes; storage root `/home/local/nusbf/MFF-core/nucleo` (1730 nucleo:DomainUsers with default ACLs for `namlb` and `nucleo`); `/etc/nucleo/sudoers.d` rule for `nucleo-launch` only; systemd unit with `KillMode=process`; port 8740 opened to 192.168.1.0/24.

## 19. AI training-data store (0.16.0, 01/12/2026)

The user's request of 01/12/2026 (via master): human-marked images build up for later training. Nucleo owns the format and the API, and writes every record; apps, instruments and MFF go through it. The design, format and API are in `docs/training-store.md`. It is built and tested (`tests/training_test.py`, 80 checks) and not deployed.

## 20. Training examples to mff-ai's bank (0.29.0, 12/12/2026)

The user's order of 12/12/2026 (via master; agreed with mff-ai the same day): mff-ai's intake is the only writer of the bank. Apps (`"ai_source"`), instrument agents (`"ai_source"`) and service clients (`"ai_sources"`) send examples through Nucleo, which sets the source, queues each one under `<root>/.nucleo/ai-examples` and sends it to `<[ai] endpoint>/training/examples` with the service token (large files through `/training/uploads`), with retries. `docs/ai-examples.md`; `tests/ai_examples_test.py` against a stand-in of mff-ai's API.

Master's decision of 12/12/2026 on Nucleo's own training store (0.16.0, `docs/training-store.md`): its records are forwarded into the bank (by case: area, task, source; marks in px), apps' `_training_writes` and `training.jsonl` go only to the bank, and the store is kept read only: every write route answers `410 training_moved`, and nothing in it is deleted until the user says so. `docs/ai-examples.md` §8; `tests/training_test.py`.
