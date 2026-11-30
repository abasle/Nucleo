# App tables: databases an app reads and writes through Nucleo

Version 0.8.0 (30/11/2026). Design §16 Q2, extended at master's request for guida-mx (mff-mx's raw-data tables) and CREMP (mff_module_cryoem's).

The user's rule stays: **a tools program never opens a database** (design §1, §9.2). An app that needs rows from a facility database, or writes rows into one, declares those tables in its registration. Then:

- the **service** reads the rows a task needs **before it starts** and writes them into the job folder (`table_input_<name>.jsonl`);
- the **task** writes what it wants changed into one file, `tables.jsonl`, with commit points;
- the **service** applies that file, up to each commit point, **while the job runs**, and the rest **when it ends**.

The database login is in a file only the `nucleo` service account can read. No user, task, or job folder ever holds it.

## 1. Targets (Nucleo's configuration, set by master / root)

`/etc/nucleo/nucleo.conf`:

```ini
[table_target.mx]
login_file=/etc/nucleo/db/mx.login
apps=guidamx

[tables]
input_max_mb=4096      ; a larger table input fails the job (default 4096)
```

The login file has `key=value` lines: `host`, `port`, `socket`, `user`, `password`, `database`.

- Its mode must be 0600; Nucleo refuses a file that its group or others may read or write.
- It is owned by `nucleo:nucleo`. Nucleo never prints or copies it.
- `apps` lists the registrations allowed to use the target.

**Rights the MariaDB account needs**, per table:

| Declaration | Grant |
|---|---|
| `"read": true` | `SELECT` |
| `"write": "update"` | `SELECT` and `UPDATE` on the columns in `update_columns` (or every column it may change) |
| `"write": "upsert"` | `SELECT, INSERT, UPDATE` |
| any `in`/`not_in` list over 500 values | `CREATE TEMPORARY TABLES` on the database |

Nucleo never deletes rows, so no `DELETE`.

## 2. Declaring the tables (the registration)

```json
"app_tables": [
  {"name": "dirs", "target": "mx", "table": "mx_rd_dirs", "write": "upsert",
   "columns": {"folder_id": "integer", "path": "text", "member_path": "text", "mtime": "datetime",
               "first_seen_at": "datetime", "last_seen_at": "datetime", "gone_at": "datetime"},
   "key": ["path", "member_path"], "id": "id", "insert_only": ["first_seen_at"],
   "hashed_keys": {"path_key": {"of": ["path", "member_path"]}}},
  {"name": "folders", "target": "mx", "table": "mx_added_folders", "read": true, "write": "update",
   "columns": {"id": "integer", "path": "text", "enabled": "integer", "scan_state": "text"},
   "key": ["id"], "id": "id", "update_columns": ["scan_state"]}
]
```

| Field | |
|---|---|
| `name` | what tasks call the table |
| `target` | a `[table_target.<name>]` of Nucleo's configuration |
| `table` | the table in the target database |
| `columns` | the columns tasks read or write, with their types: `text`, `integer` (64-bit), `real`, `bool`, `datetime`, `json` (stored as text). Generated columns are left out. |
| `key` | the natural key: the columns of a unique index, directly or through a hashed key. Required to write. Values of these columns are compared byte for byte. |
| `id` | the AUTO_INCREMENT column, the value a `$ref` gives |
| `insert_only` | set when a row is inserted, never changed later (for example `first_seen_at`, or fields people edit by hand) |
| `update_columns` | when given: the only columns an update, or the update part of an upsert, may change |
| `read` | task JSON `table_inputs` may read the table |
| `write` | `none` (default), `update` (only `tableUpdate`), `upsert` (both) |
| `hashed_keys` | a generated key column `UNHEX(SHA2(CONCAT(a, CHAR(0), b, ...), 256))` over `of`. Write `{"column": "run", "null_as": ""}` for `IFNULL(run, '')`. Nucleo computes the same hash so that lookups by the natural key use the unique index, never scan the table. Only that form, SHA-256 in binary over a CHAR(0)-separated list, is supported. |

Table and column names must be plain identifiers.

## 3. Reading before the start (`table_inputs` in the task JSON)

```json
"table_inputs": [
  {"table": "folders", "columns": ["id", "path", "scan_started_at"],
   "where": {"enabled": 1, "owner": "${user}", "id": {"in": "${param:folders}"}}}
]
```

- The job stays `queued` while the service reads.
- Each entry gives `table_input_<table>.jsonl` in the job folder: one JSON object per line, written in full or not at all.
- A failed read, or one larger than `input_max_mb`, fails the job with cause `table_inputs_failed` before it starts. So does a target that is not configured or not allowed.
- The `where` conditions are those of §5. A value that is exactly `"${user}"`, `"${project}"`, `"${job}"` or `"${param:<id>}"` is replaced. A parameter that holds a list is fine inside `in`.

In the task:

```cpp
ctx.readTableInput("folders", [&](const QJsonObject &row) { ...; return true; });
```

**A fresh read while the task runs** (CREMP's rule: the excluded places are read again before every piece of disc work, and nothing is looked at if that read fails):

```cpp
QString error;
if (!ctx.readTableNow("places", {"kind", "path"}, {{"removed_at", QJsonValue()}}, [&](const QJsonObject &row) { ...; return true; }, &error))
    return 1; // no rows to trust: stop
```

- The task writes `table_request_<n>.json`.
- The service sees it within about a second, reads the table, and writes `table_reply_<n>.jsonl` and then `table_reply_<n>.json`.
- The call returns false when the read failed, when it timed out (`timeoutS`, 120 by default), or when the job was cancelled. It never gives an empty answer in place of a failed read.
- The files are removed afterwards. Only tables declared `"read": true`.
- This works only for a job the service runs, not for `try`.

## 4. Writing (TaskContext)

| Call | Line in `tables.jsonl` |
|---|---|
| `ctx.tableUpsert(table, row)` | `{"op":"upsert","table":…,"row":{…}}`: inserts the row, or, when its key exists, changes the columns given in this row, except `key`, `insert_only` and those outside `update_columns`. Every key column must be given. |
| `ctx.tableUpdate(table, set, where)` | `{"op":"update","table":…,"set":{…},"where":{…}}`: `set` and `where` must not be empty. |
| `ctx.tableCommit()` | `{"op":"commit"}`: a commit point, flushed to disk at once |

Values may also be:

- `TaskContext::ref("dirs", {{"path", p}, {"member_path", ""}})`, which gives `{"$ref":{"table":"dirs","key":{…}}}`.
  - This is the `id` of the row with that key: from the cache, or looked up once (rows written earlier in the same job are found).
  - Key values may themselves be `$ref`s, at any depth. `null` is a key value too (`IS NULL`).
  - A reference that finds no row, or more than one, refuses the batch.
- `TaskContext::now()`, which gives `{"$now":true}`: the service's UTC time when the line is applied.

**Datetimes:**
- **Written** as `YYYY-MM-DDTHH:MM:SS[.ffffff]` followed by `Z` or `±HH:MM`. They are converted to UTC. A time with no zone is refused.
- **Read back** always as `YYYY-MM-DDTHH:MM:SS.ffffffZ`. The time zone of the connection is UTC.
- A `DATETIME` column without fractional digits keeps whole seconds, so compare at the column's precision.

**Other types:**
- Integers are exact to 64 bits.
- `null` is SQL NULL, both ways.

## 5. Conditions (`where`)

One entry per column:

| Value | SQL |
|---|---|
| a value, `$ref` or `$now` | `= value` (text: byte for byte) |
| `null` | `IS NULL` |
| `{"is_null": false}` | `IS NOT NULL` |
| `{"ne": v}`, `{"lt": v}`, `{"le": v}`, `{"gt": v}`, `{"ge": v}` | `<>`, `<`, `<=`, `>`, `>=` (text compared as bytes). These never match NULL. |
| `{"in": [...]}` | the value is in the list. An empty list matches no row. |
| `{"not_in": [...]}` | the value is not in the list, or is NULL. An empty list matches every row. |
| `{"in_table": {"table": "dirs", "column": "id", "where": {...}}}` | `IN (SELECT column FROM table WHERE ...)`: another `"read": true` table of the same target (e.g. the files of some datasets' directories) |
| `{"not_in_table": {...}}` | the opposite (NULL included) |
| `{"after": "<column>"}` | set, and later than that column (or that column not set) |

`in` and `not_in` take text and integer columns.
- Up to 500 values go inline.
- Longer lists, such as a folder of 100,000 file names, go into a temporary table in batches. They are never split into separate statements, and no list hits `max_allowed_packet`.

**Marking rows gone without deleting** (B in CREMP's list): after a directory was listed completely, the task writes:

```cpp
ctx.tableUpdate("files", {{"gone_at", scanTime}},
                {{"dir_id", dirRef}, {"gone_at", QJsonValue()}, {"name", QJsonObject{{"not_in", namesSeen}}}});
```

The task also upserts the files it saw with `gone_at: null`. A folder that could not be read writes nothing, so nothing changes.

## 6. When rows are applied

- **While the job runs**, about every 5 s, the service applies everything up to the last commit point.
  - Each commit group is one transaction per target.
  - Upserts go in batches of up to 500 rows (and 2 MiB).
  - `tables_state.json` in the job folder holds `offset`, `commits`, `upserted`, `updated`, `time` and `error`.
- **At the end:**
  - a job that **succeeded** applies everything left, including lines after the last commit point;
  - a job that **failed** or was **cancelled** (the task killed, the node lost) applies what it committed and drops the rest; `dropped_bytes` records it.
  - The job reaches its final state only after this.
- **If a batch is refused** (an unknown column, a value of the wrong type, a reference with no row, an SQL error):
  - its transaction is rolled back, and nothing more is applied for the job;
  - a job that would have succeeded fails with cause `tables_not_recorded`;
  - `job.error` and `task.log` say why.
- **If the target cannot be reached**, the service tries again every 30 s, for up to 10 min at the end of the job.
- **After a restart**, the service goes on from `offset`. A group may then be applied a second time: upserts, `insert_only` and these updates give the same rows (tested).
- **Rerunning a job** moves its files into `attempts/<n>/` and starts with a new `tables.jsonl`.

Speed measured on nusbf, 30/11/2026: 100,000 file rows (65 MB of `tables.jsonl`), each with nested `$ref`s and a commit per directory, were applied in 8.9 s, about 11,000 rows/s.

## 7. Testing against your own scratch database

A local Nucleo takes its own targets, with your own login file (0600):

```bash
nucleo --local --storage DIR --apps DIR --table-targets my-targets.conf
```

`my-targets.conf` holds `[table_target.mx]` with `login_file=/home/me/scratch.login` and `apps=guidamx`. The login file can point at a MariaDB of your own, for example with `socket=/path/to/mysqld.sock`.

A window passes the same option through `ConnectionOptions::tableTargets` or `--table-targets`.

Without it, a local Nucleo has no targets: a task with `table_inputs` fails before it starts, and rows it writes fail the job.

Nucleo's own test is `tests/tst_tables.cpp`. It uses a scratch database shaped like mff-mx's contract: generated hash keys, `utf8mb4_bin`, AUTO_INCREMENT ids.

## 8. Folder watch: Nucleo starts the scans (0.7.0)

The user's decision (30/11/2026, through master): scans are started by Nucleo itself, never by MFF. MFF only writes the folder rows and reads the results.

**Registration** (the app declares what a due folder is):

```json
"folder_watch": {
  "table": "folders", "task": "scan", "param": "folder_id", "path_column": "path",
  "where": {"enabled": 1, "role": "scan"},
  "due": [{"scan_state": "never"}, {"rescan_requested_at": {"after": "scan_started_at"}}]
}
```

| Field | |
|---|---|
| `table` | an app table with `"read": true` and an `id` |
| `task`, `param` | the scan task, and its parameter that gets the folder's id (the task reads its folder with `table_inputs` and `"where": {"id": "${param:folder_id}"}`) |
| `path_column` | the folder's path: Nucleo finds its file server from the mount table (the host of an NFS or CIFS mount, otherwise the file system type and device) |
| `where` | the folders that count |
| `due` | any of these conditions means "scan now". The conditions are those of §5, plus `{"after": "<column>"}`: set, and later than that column (or that column not set). |

**Nucleo's configuration** switches the watcher on. It also takes this section from a local Nucleo's `--table-targets` file.

```ini
[folder_watch.guidamx]
user=namlb               ; the Unix user the scans run as (a member of [access] users_group)
project=Folder scans     ; that user's project the scan jobs go into (created when missing)
interval_s=300           ; how often the folder table is read
retry_after_s=3600       ; a folder whose scan failed waits this long before it is due again
nightly=off              ; or HH:MM (local time): every folder is scanned again once a night
max_running=1            ; scans of this app at once (0, the default: no limit beyond one per file server)
```

**Behaviour:**
- Every `interval_s` the service reads the folder table and queues every due folder. A folder is skipped while it already has a scan queued or running, or while it is waiting after a failed scan.
- Each queued folder gets one job, `submit: true`, by `service` / `folder_watch`, titled with the folder's name.
- Only **one scan runs at a time per file server**, across all apps' watchers.
- A folder that is no longer listed (disabled, removed) leaves the queue.
- The queue, the running scans and the failure times are kept in `<root>/.nucleo/watch/<app>.json`, so a restart goes on.
- `GET /admin/status` shows each watcher under `folder_watch`: pending, running, last read and last error.
- The scan task must update the folder's state (`scan_state` and so on) through `tableUpdate`. Otherwise a folder that is still due after a successful scan is scanned again at the next read.

**For the apps:**
- mff-mx's contract has `scan_state` = `never` for a new folder, but no column for "rescan asked". MFF needs one it writes (for example `rescan_requested_at DATETIME`), with the `after` rule above.
- **A scan that is killed or whose node dies:** the job ends `failed` or `cancelled`. What it committed stays, and the uncommitted tail is dropped (§6). The folder row keeps whatever the task last committed, usually `running`. The watcher records the failure, and the folder is due again only if a `due` rule matches it and `retry_after_s` has passed. So add `{"scan_state": "running"}` to `due` for a retry: Nucleo never starts a second scan of a folder while one of its scans is queued or running.
