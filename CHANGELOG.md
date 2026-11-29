# Changelog

Nucleo's versions, for the app sessions and master (design §16 Q4). Each MAJOR or MINOR release is announced to master and the app sessions.

## 0.3.2 (29/11/2026)

Fixed (found by cremp): a `ConnectionOptions` filled by hand gets the defaults of `fromArguments()` for every empty field (the nucleo program was left empty). tools-guide.md §9: the `--apps` folder of a local Nucleo holds registrations only.

## 0.3.1 (29/11/2026)

Installed at `/home/linuxhomes/software/nucleo/0.3.1`; `/home/linuxhomes/software/nucleo/current` points to the newest version.

Fixed: quick request arguments are passed on stdin (`<tools> quick <name> --args-stdin`), not as one command-line argument, which Linux limits to 128 KiB; the API takes quick request bodies up to 32 MiB (guida-MX saves its results table this way). `--args <json>` stays for running a quick request by hand.

## 0.3.0 (29/11/2026)

Development install: `/home/linuxhomes/software/nucleo/0.3.0` (0.2.0 stays installed).

Added: `ProjectWatcher` (a project's jobs) and `LogTail` (a job's log), widget-free, so an app keeping its old windows (the user's rule: the new windows are exact copies of the old ones) can feed them from Nucleo; gui-guide.md §0 says which parts of nucleo-gui are plumbing and which draw.

Breaking: none.

## 0.2.0 (29/11/2026)

Development install: `/home/linuxhomes/software/nucleo/0.2.0`. Documentation: `<prefix>/share/doc/nucleo/` (tools-guide.md, gui-guide.md, api.md, job-folder.md, design.md); example app: `<prefix>/share/doc/nucleo/examples/app`.

Added, for apps:
- nucleo-tools: `TaskContext` typed parameter calls, `appConfig()`, `userAppDir()`, `addTableRow()` (files only); quick requests with a `QuickContext` (project or job folder, app config, user); the `try` command; `exec()` uses a `QApplication` made by `main()`.
- Registration: `environment.source` (setup scripts) and `environment.modules` applied to run, validate and quick, local and SLURM; `file_roots`; `NUCLEO_APP` and `NUCLEO_APP_CONFIG` in the tools environment; `tasks_dir` optional (quick-request-only apps); `main_task` checked for `main_job` apps.
- API: `POST /apps/{app}/quick/{name}?project=&job=`; `GET /apps/{app}/files/{root}/{path}`.
- nucleo-gui: `Connection` (`--server` / `--local`), `NucleoClient::quick`, `getBytes`, `appFile`; `JobWatcher` (state, progress, `live.jsonl`); `mainjob::findOrCreate`, `mainjob::submitChild`; `JobBoard` without "New job", as a tree, with a filter, `jobsChanged`/`jobSelected`; `JobView::addTaskTab` (`JobTab`, the app's own pages); `ParameterForm::setProject`, `options_from` for `checklist`, asked again when its arguments change and run in the project folder.
- Install: the SQLite driver always (for `nucleo --local`); documentation and the example app; `find_package(Nucleo 0.2 COMPONENTS Core Tools Gui Agent App)`.

Added since 0.1.0 (service; production still runs 0.1.0 at 6199224):
- Instruments: generic registrations and keys, the agent API, records in files, SQLite and MariaDB, the remote control lease with the local operator first (docs/instruments.md).
- Instrument programs: `nucleo-agent`, `nucleo-app` and the template instrument (docs/instrument-apps.md).
- The AI link: the `ai` app, `nucleo-ai`, the relay to mff-ai's endpoint (docs/ai-link.md).

Breaking: none for apps (0.1.0 headers keep working).

## 0.1.0 (27/11/2026)

First working version: service, quick request, local and SLURM jobs, the three records, all job files, check-and-repair, nucleo-tools, nucleo-gui.
