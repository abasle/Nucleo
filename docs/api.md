# Nucleo web API (version 0.15.1)

All paths under `/api/v1`, HTTP + JSON, trusted network only, progress by polling. The same API serves the desktop windows (`nucleo-gui` `NucleoClient`) and the web (MFF). Taken from `design.md` §11, with what 0.2.0 added.

## 1. Who is asking (trusted network)

- Requests from addresses outside `allowed_networks` are refused (403) before routing.
- Every request names the user (§16 Q1):
  - desktop clients send a MUNGE credential (`Authorization: Munge <cred>`), made by `munge` on the workstation; Nucleo checks it with `unmunge` and takes the uid from it. MUNGE is already running here for SLURM (`AuthType = auth/munge`, checked on nusbf.ncl.ac.uk), so a desktop cannot claim to be someone else;
  - a service client (MFF's backend) sends its token, `Authorization: Bearer <token>`, and `X-Nucleo-On-Behalf-Of: <its own user>` (§1.1);
  - the local Nucleo (§12) accepts only `127.0.0.1` and only its own user (a service client of `--clients FILE` too: its `users` and `X-Nucleo-On-Behalf-Of` must be that user).
- Each request also sends `X-Nucleo-Client: desktop|web|cli` and the client version, recorded in `requests.jsonl` and `job.json.submitted_by`.
- A user sees and changes only their own projects; `namlb` (configured `admins=` list) can see all.

### 1.1 Service clients (MFF's backend)

**The clients file.** `[access] clients_file` in `nucleo.conf`, for example `/etc/nucleo/clients.json`. It is written by root, mode 0600, owner `nucleo`; a file others may read is refused.

```json
{"clients": [
  {"name": "mff", "token": "<at least 32 random characters>", "users": ["namlb"],
   "apps": {"guidamx": ["rawscan"], "cremp": ["<scan task>"]},
   "networks": ["127.0.0.1/32"], "project": "MFF scans"}
]}
```

- `users`: the Unix accounts this client may act for. A job runs as the account named by `X-Nucleo-On-Behalf-Of`: the MFF user's name is the Unix account's (the user's decision of 30/11/2026). Any other name is refused (401). For now only `namlb`.
- `apps`: app → the tasks it may submit (`["*"]` for every task).
- `networks` (optional): where its requests may come from; otherwise the service's `allowed_networks` apply.
- `project` (optional, default `MFF`): the name of that user's project its jobs go into, one per app, made on first submit.
- `quick` (optional, 0.15.0): app → the quick requests it may call, for example `{"crystaleye": ["formats.list", "screens.list", "barcode.check"]}`. Each runs as the on-behalf-of user, in no folder or (0.19.0) in one of that user's projects, never in a job folder.

A client entry with a missing field is left out, with a warning in the service log.

**Headers on every request:**
- `Authorization: Bearer <token>`.
- `X-Nucleo-On-Behalf-Of: <the MFF user>`: required, and one of the client's `users`. The job runs as that Unix account. It is recorded in `job.json` (`submitted_by.on_behalf_of`) and in `requests-<ddMMyyyy>.jsonl`.
- `X-Nucleo-Client: web` (optional).
- `X-Nucleo-User` is refused with a token: the account is the one named by `X-Nucleo-On-Behalf-Of`.
- `X-Nucleo-Actor: <the person>` (0.16.0, optional; required on `/training`): the person who acts. It is always percent-decoded as UTF-8, and it is recorded, not used for access. On a quick request it is `marked_by` and `${actor}` of the request's training writes.
- On `/api/v1/training/...` a client sends `X-Nucleo-Actor` and no `X-Nucleo-On-Behalf-Of`. Its clients.json entry needs `"training": {"read", "write": [cases], "review"}` (`docs/training-store.md` §4). Since 0.29.0 the store is read only: its write routes answer `410 training_moved` (`docs/ai-examples.md` §8.3).

**What a service client may do:**
- `GET /apps` (only its apps), and any `GET` under its apps;
- `POST /apps/{app}/submit` (§3);
- `POST …/jobs/{j}/cancel`;
- `POST /apps/{app}/quick/{name}` for the quick requests named in its `quick` (0.15.0). The body is the request's arguments. With `?project=<folder>` (0.19.0), one of the on-behalf-of user's projects of that app, it runs in that project's folder, as a window's picker does (`options_from`, for example CREMP's `atlases.list` reading the picked import job). `?job=` is refused (403); a project that is not that user's answers 404. The answer is the tools program's JSON object, or `502 tools_failed`, `502 table_inputs_failed` or `502 tables_not_recorded`, as for any quick request.

Anything else is `403`. A token is never an admin, even when its account is one.

**Screens (0.21.0, `ui-screens.md` §5.6–§5.7).** A request with `X-Nucleo-Screen: <app>/<screen>` is judged by that screen instead of the rules above.
- The client entry names the screens it may use, `"screens": {"crystaleye": ["mainwindow", "setupwindow"]}`, and the Unix group of the users it may act for there, `"screen_users": {"group": "DomainUsers"}`.
- MFF checks the user's page access. Nucleo accepts any member of that group (no system account, uid ≥ 1000) and only what the screen's served bindings offer:
  - its quick requests (also in a batch);
  - its tasks to submit;
  - its file roots;
  - its task JSONs;
  - the screen descriptions the entry names;
  - the app's events and the user's projects (read).
- Anything else is `403`; a screen the entry does not name is `401`. Requests are logged with the screen.

### 1.2 The user's MFF roles (0.21.0)

`X-Nucleo-Roles: developer,facility_manager`: the asking user's roles in MFF, so that a program decides what the user may do (the user's rule of 03/12/2026: features live in Nucleo and the C++ programs, not in MFF's modules).
- **Format.** Comma-separated, at most 32 roles, each `[a-z0-9_]{1,32}`. An empty header means the roles are known and there are none. MFF's role names are passed as they are.
- **Trust.** Accepted only from a service client whose entry has `"roles": true` (MFF's backend, with `X-Nucleo-On-Behalf-Of`). With MUNGE or from any other client the header is refused (`401`). Requests with roles are logged with them.
- **To the program.**
  - A quick request gets them as `QuickContext::roles`, with `QuickContext::rolesKnown` true. For every other caller `rolesKnown` is false, and the program decides with what it knows itself (a desktop window, for example).
  - Nucleo passes them under `"_nucleo"` in the arguments, and first removes any `"_nucleo"` a caller sent.
  - Jobs do not get roles.

## 2. Endpoints

| Method | Path | Does |
|---|---|---|
| GET | `/health` | `{"status":"ok","version":"1.0.0","api":1,"screens":{"formats":[1,1]}}` (no auth) |
| GET | `/apps` | registered apps: id, name, version, project_model, theme |
| GET | `/apps/{app}/tasks` | task list (task, title, description) |
| GET | `/apps/{app}/tasks/{task}` | the task JSON (§7.2) |
| POST | `/apps/{app}/quick/{name}` | quick request, body = args; `?project=<folder>[&job=J<n>]` runs it in that folder (tools-guide.md §7); body up to 32 MiB (other `/apps` requests 8 MiB, the rest 256 KiB); 30 s |
| GET | `/apps/{app}/files/{root}/{path}` | a file under the registration's `file_roots` folder `{root}`, read as the asking user (at most 256 MiB); `?max=256|512|1024|2048` gives a JPEG preview of an image (0.21.0; 16-bit greyscale stretched as in the training store) |
| POST | `/apps/{app}/quick` | several quick requests in one call (0.21.0): `{"requests": [{"id", "name", "args"}]}`, 1–20, run side by side → `{"answers": {id: answer or {"error"}}}`; `?project=` as for one |
| GET | `/apps/{app}/screens` | the program's screens (0.21.0, `ui-screens.md` §5.1): `{"format", "program", "screens": [{"screen", "title", "top", "hash"}]}` |
| GET | `/apps/{app}/screens/{screen}` | `{"description", "bindings", "hash"}`, `ETag` = the hash; `If-None-Match` → `304` |
| GET | `/apps/{app}/screens/{screen}/icons/{file}` | an icon of the screens |
| GET | `/apps/{app}/events?after=<seq>&wait=<s>&limit=<n>` | the app's events for screens (0.21.0, `ui-screens.md` §5.3): `{"epoch", "last_seq", "gap", "entries": [{"seq", "time", "type": "event"|"job", "data"}]}`, held up to `wait` s (max 30); job entries only for the caller's own jobs |
| GET | `/apps/{app}/config` | the app's facility settings (§7.1 `config`), read-only |
| GET, PUT | `/apps/{app}/preferences` | the user's preferences for this app (used by `default_from_prefs`) |
| GET | `/apps/{app}/projects` | the user's projects (`?user=` for admins) |
| POST | `/apps/{app}/projects` | create: `{"name":…, "info":{…}}` → project (`info`: the app's own fields, a JSON object up to 64 KiB) |
| GET | `/apps/{app}/projects/{p}` | project + job summaries |
| PATCH | `/apps/{app}/projects/{p}` | rename (display name only), archive, `info` |
| GET | `/apps/{app}/projects/{p}/jobs` | job summaries (`?state=`, `?since=<iso>` for polling) |
| POST | `/apps/{app}/projects/{p}/jobs` | create a `draft` (required parameters may be missing until submit): `{"task":…,"title":…,"params":{…},"parents":[…],"execution":{…},"submit":false}` |
| GET | `/apps/{app}/projects/{p}/jobs/{j}` | full `job.json` + `progress.json` |
| PATCH | `/apps/{app}/projects/{p}/jobs/{j}` | edit params/title/execution/parents (only in `draft`); `notes` in any state |
| DELETE | `/apps/{app}/projects/{p}/jobs/{j}` | delete (§5.1 rules); a job with children answers `409 has_children` unless `?children=delete`, which deletes the jobs below it too |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/submit` | `draft` → `waiting`; `400 invalid_params` while required parameters are missing |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/hold` | `waiting` / local `queued` → `draft` |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/pause`, `/resume` | local jobs only |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/cancel` | cancel |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/rerun` | → `draft` (§5.1) |
| POST | `/apps/{app}/projects/{p}/jobs/{j}/copy` | new `draft` with the same task, parameters, parents |
| GET | `/apps/{app}/projects/{p}/jobs/{j}/events` | `events.jsonl` as an array |
| GET | `/apps/{app}/projects/{p}/jobs/{j}/logs/{name}` | one of `stdout`, `stderr`, `task`, `debug`, `live`, `slurm.out`, `slurm.err`; `?from=<byte offset>` returns only new bytes (polling tail) + `X-Next-Offset` |
| GET | `/apps/{app}/projects/{p}/jobs/{j}/files/{path}` | a file inside the job folder (outputs, images, PDFs); path checked to stay inside the folder |
| POST | `/ai/requests` | an AI job: `{"skill":…,"inputs":{…}}` → 202 `{"job":…}` (ai-link.md §13) |
| GET | `/ai/requests/{p}/{j}` | the AI job and, once it succeeded, its result |
| GET | `/ai/skills`, `/ai/status` | skills the caller may run; the AI link's status |
| POST | `/ai/examples/files`, `/ai/examples` | a training example for mff-ai's bank: a file's bytes (PNG, TIFF, JPEG, MRC; up to `[ai] example_max_mb`), then the example `{"app", …, "raw": {"file": <sha256>}}` → 201 its state, with mff-ai's answer when it came within 60 s (0.29.0, ai-examples.md §4.2) |
| GET | `/ai/examples/{id}`, `/ai/examples/status` | an example's state (the caller's own); the relay's status and `store_forward` (admins) |
| POST | `/ai/examples/forward-store` | admins: the old training store's records not yet forwarded, sent to the bank → `{records, forwarded, examples, skipped, failed, time}` (0.29.0, ai-examples.md §8.3) |
| … | `/instruments/...` | the instrument channel (docs/instruments.md in the repository) |
| GET | `/admin/status` | queue, running jobs, SLURM poll state, record errors (admins) |
| POST | `/admin/check` | check-and-repair (§10.2), `{"repair":bool,…}` (admins) |
| POST | `/admin/reload` | reload registration files (admins) |

Job summary: `{"job":"J7","task":"motioncorr","title":…,"state":"running","attempt":1,"parents":["J5"],"stale":false,"progress":{"fraction":0.42,"message":…},"updated":…}`.

Errors: HTTP status + `{"error":{"code":"invalid_transition","message":"J7 is running; only draft jobs can be edited","details":{…}}}`. Codes: `bad_request`, `not_found`, `forbidden`, `invalid_params` (with per-parameter list), `invalid_transition`, `cycle`, `has_children`, `project_locked`, `tools_failed`, `internal`.

Polling: clients poll `GET …/jobs?since=<last updated>` every 2 s while a job they show is active, 15 s otherwise; log tails with `?from=`.

`docs/api.md` (written with the code) holds the full JSON schemas; the MFF module is built from it.


## 3. Submit (service clients and desktops)

`POST /apps/{app}/submit` creates and submits a job in one call.

```json
{"task": "rawscan", "params": {"folder_id": 12}, "title": "/data/visit1", "key": "mx:folder:12"}
```

- **`project`:** a project folder (`P<n>_…`). It is required with MUNGE. For a service client it defaults to its own project.
- **`key`** (optional, at most 200 characters):
  - while a job submitted with the same key is still waiting, queued, running, paused or finishing, the answer is `200 {"job": …, "existing": true}`, and no second job starts;
  - otherwise the answer is `201 {"job": …, "existing": false}`.
- **The job object** is that of `GET …/jobs/{j}`:
  - `state`; `progress` (`{fraction, message, time}`, or `{}`);
  - `error` (text or null);
  - `exit_code`;
  - `project`, `job`;
  - `submitted_by` (`user`, `client`, `host`, `on_behalf_of`, `key`);
  - times in ISO 8601 UTC.
- **`GET /apps/{app}/submit?key=…`** gives `{"jobs": [...]}`: the jobs submitted with that key, latest first (20 at most), in the client's project, or in `?project=`.
- **Status:** `GET /apps/{app}/projects/{project}/jobs/{job}`.
- **Cancel:** `POST /apps/{app}/projects/{project}/jobs/{job}/cancel`, which answers `200` with the job.
  - A waiting or queued job is cancelled at once.
  - A running job is sent SIGTERM, then SIGKILL after 10 s, and ends `cancelled`.
  - A job that has already ended answers `409 invalid_transition`.

**Job states:** `draft`, `waiting` (for its parents), `queued`, `running`, `paused`, `finishing`, and the final ones `succeeded`, `failed`, `cancelled`.

**Errors:** HTTP status + `{"error": {"code", "message", "details"}}`. Codes: `bad_request`, `forbidden`, `not_found`, `invalid_params` (400, with `details.errors`), `invalid_transition` (409), `too_large` (413), `internal` (500).

## 4. Deleting a job that has children (0.10.0)

`DELETE /apps/{app}/projects/{p}/jobs/{j}` refuses a job with children: `409 has_children`, with `details.children`. Two options:

- **`?children=delete`:** the job and every job below it go. None of them may be active.
- **`?children=keep`:** only this job goes, as CREMP's old runner did. Its children stay, and still name it as their parent. A waiting child stays waiting.

## 5. The user's own sbatch script (0.10.0)

A SLURM job may carry `execution.script_template`: the user's own sbatch script, at most 64 KiB, starting with `#!`. Nucleo fills these tokens:

| Token | Value |
|---|---|
| `{{JOB_NAME}}` | `<app>_P<n>_J<n>` |
| `{{PARTITION_LINE}}`, `{{ACCOUNT_LINE}}`, `{{QOS_LINE}}`, `{{NODELIST_LINE}}`, `{{WALLTIME_LINE}}` | `#SBATCH --…=…` with its own newline, or nothing at all when not set (as CREMP's templates expect: `{{PARTITION_LINE}}{{NODELIST_LINE}}#SBATCH …`) |
| `{{CPUS}}`, `{{MEM_MB}}`, `{{WALLTIME}}` | the values |
| `{{GRES_LINE}}` | `#SBATCH --gres=gpu:[type:]N` with its newline, or nothing |
| `{{CHDIR_LINE}}`, `{{OUTPUT_LINE}}`, `{{ERROR_LINE}}` | the job folder, `slurm.out`, `slurm.err`, each an `#SBATCH` line with its newline |
| `{{MODULES}}`, `{{ENV_VARS}}` | empty: the registration's modules, scripts and variables are already in the run line and the job's environment |
| `{{COMMAND}}` | `exec` Nucleo's run line (`nucleo-run`), with its newline |

**Required:** `{{COMMAND}}`, `{{OUTPUT_LINE}}` and `{{ERROR_LINE}}`, without which Nucleo cannot follow the job. Any other `{{TOKEN}}` is refused, so an app fills its own parts (such as CREMP's `{{TASK_EXTRA}}`) before sending.

**Preview:** `POST /apps/{app}/slurm/preview` `{"task", "execution": {..., "script_template"}}` gives `{"script", "job_dir"}`: the script an example job `J1` would get. Without a template it shows Nucleo's own script.

## 6. Where projects are, and moving them (0.11.0)

This follows the user's decision of 30/11/2026, which replaces "keep the root a single setting" for projects. The administrator lists in `nucleo.conf` the folders projects may be placed under:

```ini
[storage]
project_parents=/data/cryoem, /data/projects
```

A local Nucleo accepts any folder the user can write. Without `project_parents`, projects stay in the root.

**How a project outside the root is kept:**
- Its folder is `<location>/P<n>_<name>_<ddMMyy>`.
- `<root>/<user>/P<n>_…` is a link to that folder. Records, job folders and the API go through the link, so a job runs the same way wherever its project is. A SLURM job needs the location to be visible on the nodes.
- Every project answer has `dir` (where its folder is) and `location` (the folder it is in).
- **A placed project whose folder was moved by hand** is still listed by `GET /apps/{app}/projects` (0.11.1), from a copy of its `project.json` that Nucleo keeps in `<root>/<user>/.nucleo/placed/`. It carries `"folder_missing": true`, and `dir` is where its folder was. Other calls on it answer 404 until it is re-pointed with `PATCH {"dir"}`, except `DELETE` (0.13.1), which removes its link, that copy and its records at once (the operation answers already `succeeded`). The copy is made when the project is created or changed, and after every move: a project placed with 0.11.0 and not changed since has none yet.

| Method | Path | Does |
|---|---|---|
| POST | `/apps/{app}/projects` | `{"name", "info", "location"}`: `location` is optional; without it the project goes in the root. A location outside `project_parents` gets 400. |
| PATCH | `/apps/{app}/projects/{p}` | `{"dir": "/abs/new/P…"}`: the folder was moved by hand, so point the project at it. The folder must hold this project's `project.json`, and the project must have been placed outside the root. Works while the old link points nowhere. |
| POST | `/apps/{app}/projects/{p}/move` | `{"location"}`: a rename on one file system, or copy then delete across file systems. A location of `<root>/<user>` brings the project back into the root. |
| POST | `/apps/{app}/projects/{p}/copy` | `{"name", "info", "location"}`: a new project (new number) with every file, but no jobs (no `J<n>` folders, no records), as CREMP's old copy did. |
| POST | `/apps/{app}/projects/{p}/archive` | writes `<app>_export.json` (the project and every job record) into the folder, makes `<folder>.tar.gz` beside it, then removes the folder and the project's records |
| DELETE | `/apps/{app}/projects/{p}` | removes the folder (or the link and its folder) and the project's records |
| GET | `/apps/{app}/operations[/{id}]` | the user's operations |

**Move, copy, archive and delete:**
- They answer at once with `202 {"operation": {...}}` (copy also gives `"project"`: the new one), and run in the background as the user.
- An operation is `{id, op, project, state: running|succeeded|failed, done, total, error, archive, new_project, started, ended}`. `done`/`total` count files and folders, and copy plus delete counts each one twice.
- They are refused with `409 project_busy` while a job of the project is waiting, queued, running, paused or finishing, or while another operation on the project runs. Job requests on a project are refused while an operation on it runs.
