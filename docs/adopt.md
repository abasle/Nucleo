# Adopting another program's projects and jobs (0.18.0)

The user's order of 01/12/2026: port the old CREMP's projects and jobs (SQLite and folders) into the new CREMP. Nucleo owns `project.json`, `job.json`, the records and the numbering, so the converter (the app's) does not write them. It writes a **manifest** and Nucleo adopts the folders:

```
nucleo --local --storage DIR --apps DIR adopt --manifest FILE [--dry-run]
```

- It runs as the storage's user: the manifest's `user` must be the user running it.
- It works on a local storage (`--local`) only. Stop the window's local Nucleo on that storage first. A project already adopted is locked while it is changed, and the command stops if another Nucleo holds the lock.
- It checks the whole manifest first and writes nothing if any part is wrong. The answer (JSON on stdout) lists every error with where it is (`projects[2].jobs[5].state`), and the exit code is 1.
- `--dry-run` only checks, and lists the folders and numbers it would use.
- Running it again is safe. A project or job already adopted with the same `origin` is skipped (`"exists"`), so a run that stopped halfway can be run again, and jobs can be added to an adopted project later.

## 1. The manifest

```json
{
  "app": "cremp",
  "user": "namlb",
  "source": "old CREMP 1.0.x, /home/linuxhomes/namlb/CREMP/cremp.db",
  "projects": [
    {
      "number": 45,
      "name": "katie",
      "created": "2026-10-05T08:00:00Z",
      "archived": false,
      "info": {"label": "old P45"},
      "origin": {"old_project": "P45_katie_051026", "old_id": 45},
      "jobs": [
        {
          "job": "J1",
          "task": "import_epu",
          "title": "Import EPU",
          "state": "succeeded",
          "params": {"…": "…"},
          "parents": [],
          "created": "2026-10-05T09:00:00Z",
          "started": "2026-10-05T09:01:00Z",
          "ended": "2026-10-05T09:30:00Z",
          "exit_code": 0,
          "error": null,
          "notes": "",
          "tools_version": "1.0.700",
          "execution": {"mode": "local", "cpus": 4},
          "submitted_by": "namlb",
          "rerunnable": false,
          "origin": {"old_job": "J1", "old_id": 101},
          "outputs": {"results": {"…": "…"}, "files": [{"path": "atlases/a1/atlas.mrc", "kind": "atlas"}]},
          "files": {"from": "/home/linuxhomes/namlb/CREMP/namlb/P45_katie_051026/J1", "mode": "copy",
                    "rename": {"job.json": "old_job.json", "timing.json": "old_timing.json"}}
        }
      ]
    }
  ]
}
```

**Project:**

| Field | |
|---|---|
| `number` | The P-number to keep. It is refused if any project of the user (any app) has it, or if it is twice in the manifest. Without it, the next free number is taken. `projects.json` `next_project` is moved past the highest number. |
| `name` | The display name. The folder is `P<number>_<name>_<ddMMyy>`, as always, with the date of `created` (local time): 45, `katie` and 05/10/2026 give `P45_katie_051026`. |
| `created` | Required, ISO 8601. |
| `info` | The app's own fields, as for `POST …/projects` (object, at most 64 KiB). |
| `origin` | Required: what the project was in the old program (object, at most 16 KiB). |
| `archived` | Optional, `false` by default. |

**Job:**

| Field | |
|---|---|
| `job` | `J<n>` to keep the old number (gaps allowed); without it, the next number after the highest. `next_job` is set past the highest, so a job made later never reuses one. |
| `task` | The task's name. If the app's registration has no such task, `rerunnable` must be `false`. |
| `state` | `succeeded`, `failed` or `cancelled` only. A job never submitted in the old program is best given as `cancelled` with a note. |
| `params` | Written to `params.json` as given. It is not checked against the task: an adopted job never runs as it is. |
| `parents` | Jobs of the same project (in the manifest or adopted before). A cycle is refused. |
| `created` | Required, ISO 8601. |
| `started`, `ended` | ISO 8601 or null. |
| `exit_code`, `error`, `notes`, `title`, `tools_version` | As given, or null. |
| `execution` | Optional, as in `job.json` (`mode` `local` or `slurm`); `{"mode": "local"}` by default. |
| `submitted_by` | The user who submitted it in the old program; the manifest's `user` by default. `client` is `adopt`. |
| `rerunnable` | `false`: `POST …/rerun` answers `409 not_rerunnable`. `true` by default. Copy makes a new job through the task as usual, so a task the app no longer has is refused there. |
| `origin` | Required: what the job was in the old program (object, at most 16 KiB). Re-running the command matches adopted jobs by this. |
| `outputs` | Optional: written as `outputs.json`, the shape a task writes (`results`, `files`), **with no `run_id`**. Child jobs read it through `inputs.json`. |
| `files` | Optional: the old folder and how its files come. |

## 2. Files

`files`: `{"from": "<absolute folder>", "mode": "copy" | "hardlink" | "move", "rename": {"<old name>": "<new name>"}}`.

- `copy`: `cp -a` (file times kept). `hardlink`: `cp -al`. This is instant and takes no space, but the two folders then share the files; same file system only. `move`: the folder is renamed into the project; same file system only, and the old folder is gone.
- The folder must not be inside the storage root, and must not be a link.
- The job is prepared in a hidden folder, `.J<n>.adopting`, inside the project, and renamed to `J<n>` only when it is complete. A run that fails leaves no half-made job: the next run starts that job again.

## 3. Names Nucleo writes

An old folder must not bring files with the names Nucleo writes: `job.json`, `params.json`, `inputs.json`, `events.jsonl`, `timing.json`, `resources.json`, `command.txt`, `rerun.sh`, `slurm_script.sh`, `exit_code`, `tables_state.json`, `training_state.json`, `attempts/`. Each must be renamed with `rename` (top level only), or the manifest is refused. The same goes for `outputs.json` when `outputs` is given.

Other names (`task.log`, `report.pdf`, subfolders) come as they are. An old `task.log` is then shown as the job's log.

## 4. What Nucleo writes

- **`project.json`**, with `"origin": {"kind": "adopted", "time", "by", "source", "nucleo_version", "data": <the project's origin>}`.
- **Each job folder:**
  - `job.json`, with the same `origin` (its `data` is the job's), `rerunnable`, `run_id` null and `attempt` 1;
  - `params.json`, and `outputs.json` when given;
  - `events.jsonl`: one event, `{"from": "", "to": <state>, "cause": "adopted"}`;
  - `timing.json`: the old `created`, `started` and `ended`, and `recorded` (the adoption).
- The project's `project.sqlite`, from these files.

The records are those of any job, so `nucleo check` reports no issue on an adopted project. Tested in `tests/adopt_test.py` (41 checks).
