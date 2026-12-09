# Nucleo instrument channel — API (version 1, agreed with mff-cryoem 28/11/2026)

Purpose: the MFF cryoEM module drives TemControl (the Windows microscope-control program) through Nucleo:

```
cryoEM React GUI ⇄ cryoEM backend (Node, nusbf) ⇄ Nucleo (nusbf) ⇄ instrument agent (TemControl, Windows PC on 192.168.1.0/24)
```

Two kinds of clients:
- **Controllers** (the cryoEM backend; later desktop windows): send commands, read status, follow the stream. Authenticated with MUNGE.
- **Agents** (an instrument's control program: TemControl, Scouteum, …): one per instrument; connects *outbound* to Nucleo, takes commands, sends acknowledgements, replies, state and events. Authenticated with an HMAC key (§6), because MUNGE does not exist on Windows.

Nucleo relays: it does not interpret instrument commands, except for the built-in simulator (§8).

Everything is under `http://<nucleo>:<port>/api/v1/instruments`. JSON in and out, UTF-8. Times are ISO 8601 UTC with milliseconds (internal format); a GUI converts them for display (`dd/MM/yyyy`).

## 1. Instruments

Each instrument is **registered by two files** in the folder `[instruments] dir` of `nucleo.conf` (`/etc/nucleo/instruments` on nusbf, root:nucleo 0750), read when Nucleo starts. Adding an instrument needs no code:

- `<name>.json` (root:nucleo 0640), the registration:
  ```json
  {"title": "TemControl", "agent_networks": ["192.168.1.0/24"], "controllers": ["namlb"],
   "default_timeout_s": 60, "ack_timeout_s": 10, "lease_ttl_s": 120}
  ```
- `<name>.key` (root:nucleo 0640): the agent's HMAC key, one line of base64 (`openssl rand -base64 32`). It is required unless the instrument is a built-in simulator.

- `<name>` comes from the file name: 1–64 characters, `a-z 0-9 _ -`.
- `agent_networks`: the addresses the agent may connect from (required for a real agent).
- `controllers`: the Unix user names allowed to command the instrument (from the MUNGE credential). Nucleo admins (`[access] admins`) may too.
- `lease_ttl_s`: the length of a remote control lease when the request sends no `ttl_s` (§4.1), 30–3600 s, 120 by default.
- `ai_user` (0.25.0): the account AI live sessions are asked for (§11); without it the instrument has no AI sessions.
- `video` (0.25.0): `{"max_fps": 10, "ai_fps": 5}`, the live video's rates (§10).
- `"simulator": "tem"` makes the instrument Nucleo's built-in TEM simulator (§8; no key, no agent).
- Unknown fields are refused, so a misspelt field stops Nucleo with an error naming it.

Everything Nucleo stores for an instrument is in **`<storage root>/.nucleo/instruments/<name>/`**: the stream, messages, commands, state and log. The storage root (`[storage] root`) is the only location setting; on nusbf it is `/home/local/nusbf/MFF-core/nucleo`.

Registered today: `temcontrol` (TemControl, the Tundra), `temcontrol-sim` (simulator). Scouteum's agent uses the same API (`docs/instrument-agent.md`); it is registered once its PC's address is known.

## 2. Controller authentication

- Header `Authorization: Munge <credential>`; a fresh credential per request (`munge -n`, empty payload; the payload is not read).
- The credential's UID must map to a user in the instrument's `controllers` (or an admin).
- Requests must come from an address in `[http] allowed_networks`.
- Errors (HTTP 401, `code: "forbidden"`): message `MUNGE credential refused: <unmunge's reason>`, e.g. `Replayed credential`, `Expired credential` (MUNGE's own TTL, 300 s by default), `Invalid credential`. HTTP 403 `forbidden` when the user is not a controller of that instrument.
- `on_behalf_of` (string, optional, in command bodies, at most 128 printable ASCII characters): the MFF user who clicked. Logged next to the MUNGE user; not used for access.

## 3. Status (cheap; for a connection light)

`GET /instruments` → `{"instruments": [<status>, ...]}`

`GET /instruments/{name}` → `<status>`:

```json
{
  "name": "temcontrol-sim", "title": "TemControl (simulated)", "simulated": true,
  "online": true, "online_since": "2026-11-28T11:02:03.120Z", "last_seen": "2026-11-28T11:05:40.004Z",
  "agent": {"id": "simulator", "version": "0.1.0", "address": "internal"},
  "commands": [{"name": "set_magnification", "description": "...", "args": {...}}],
  "queued": 0, "in_progress": 1,
  "epoch": "6c0f3c2e-...", "last_seq": 1234,
  "nucleo": {"version": "0.1.0", "boot_id": "b1e2...", "time": "2026-11-28T11:05:41.000Z"}
}
```

- `online`: the agent polled within the last 30 s (agents poll at most 25 s apart, §6).
- `commands`: the list the agent published (`/agent/hello`); empty until then. When non-empty, Nucleo refuses commands not in it.
- `epoch`: identifies this instrument's stream; it changes only if the stream is reset (data folder lost). `boot_id` changes at every Nucleo start (information only: sequence numbers continue across restarts).

`GET /instruments/{name}/state` → `{"state": {...}, "time": "...", "seq": 1200}`: the last full state snapshot the agent sent (also in the stream as `state` entries).

## 4. Commands

`POST /instruments/{name}/commands`

```json
{"request_id": "mff-7f3a...", "command": "set_magnification", "args": {"value": 105000},
 "timeout_s": 30, "queue_if_offline": false, "on_behalf_of": "jsmith"}
```

- **Control commands need the remote control lease** (§4.1): their MUNGE user and `on_behalf_of` must be the lease's holder. A control command is any command the agent did not publish with `"control": false`, so every command also when no list is published.

- `request_id` (required, ≤ 128 chars, unique per controller): idempotency key. Repeating a `request_id` returns the existing command (HTTP 200, `"duplicate": true`); it is never executed twice. Kept for 24 h.
- `timeout_s` (optional, 1–3600; default `default_timeout_s`): deadline from acceptance to a reply.
- `queue_if_offline` (default **false**): when the agent is offline the command is refused (`409 instrument_offline`). With `true` it waits in Nucleo's queue until the agent polls or the deadline passes. Default false because a microscope command executed late can be unsafe; the cryoEM backend can choose per command.

Answer `202 Accepted`:

```json
{"id": "c-000042", "request_id": "mff-7f3a...", "status": "queued", "command": "set_magnification", "args": {...},
 "created": "...", "deadline": "...", "by": "namlb", "on_behalf_of": "jsmith", "seq": 1235}
```

Refusals (no command created): `400 bad_request` (missing fields, payload > 256 KiB), `403 forbidden`, `404 not_found` (instrument), `409 instrument_offline`, `409 lease_required` (a control command without the current lease of this controller), `409 local_control` (the local operator has control), `422 unknown_command` (not in the agent's published list). The error's `details` carries the lease state where it applies.

Command states: `queued` → `delivered` (agent took it) → `acknowledged` (agent accepted it) → `succeeded` | `failed`. From any non-final state: `timed_out` (deadline passed) or `cancelled`. If an agent does not acknowledge a delivered command within `ack_timeout_s`, it goes back to `queued` and is delivered again (agents must ignore a command id they have already seen). A reply arriving after `timed_out` is recorded in the stream as a `reply` with `"late": true`; the status stays `timed_out`.

`GET /instruments/{name}/commands/{id}` → the command (with `status`, `reply`, `error`, times).
`GET /instruments/{name}/commands?open=true` → open commands, in order.
`POST /instruments/{name}/commands/{id}/cancel` → cancels a `queued` or `delivered` command (`409 invalid_transition` once acknowledged; stopping an acknowledged action is a command of the instrument, e.g. `abort`).

Nucleo restarts (tested 28/11/2026): `request_id` de-duplication survives (it is kept with the commands on disk); `queued` commands stay queued; `acknowledged` commands stay acknowledged and are **never** delivered again (the agent may still send their reply); a command `delivered` but not yet acknowledged goes back to `queued` and is delivered again **with the same id** (`attempt` + 1), so an agent must ignore a command id it has already received. Deadlines keep running across a restart.

Ordering and concurrency: commands are delivered to the agent in acceptance order. Control commands need the lease (§4.1); read commands may come from any controller in `controllers`. Every command is logged with who sent it. Whether the agent runs commands one at a time is the agent's choice.

### 4.1 Remote control lease, and the local operator first (decided by the user, 28/11/2026)

The local operator always comes first. Remote control, from the web GUI or the AI through Nucleo, is a **lease** that Nucleo grants to one holder at a time and for a limited time. The local operator can take control back at any moment.

Changed in 0.22.0 (asked by mff-temcontrol through master, 03/12/2026): renew and release name the holder, not a lease id, and control commands carry no lease id.

| Request | Answer |
|---|---|
| `GET /instruments/{name}/lease` | `{"remote": <lease> or null, "local": {"taken", "by", "since"}}` |
| `POST /instruments/{name}/lease` `{"on_behalf_of": "jsmith", "ttl_s": 120}` | `201 <lease>` granted; `200 <lease>` renewed when the same holder asks again; `409 lease_held` (held by another holder); `409 local_control` |
| `POST /instruments/{name}/lease/renew` `{"on_behalf_of": "jsmith", "ttl_s": 120}` | `200 <lease>`; `409 lease_held` (held by another holder); `409 lease_required` (no lease held: expired, released or revoked); `409 local_control` |
| `POST /instruments/{name}/lease/release` `{"on_behalf_of": "jsmith"}` (an admin: `{"force": true}`) | `200 {"released": true, "remote": null, "local": …}`; `200 {"released": false, …}` when no lease is held; `409 lease_held` (held by another holder, no `force`) |

`<lease>`: `{"id": "l-…", "by": "<MUNGE user>", "on_behalf_of": "…", "granted": "…", "expires": "…"}`. `ttl_s` is optional in every request; `400 bad_request` when it is outside 30–3600.

- **Holder.** The holder is the MUNGE user plus `on_behalf_of`, because every web user reaches Nucleo as the same Unix user.
  - A request from the same MUNGE user with another `on_behalf_of` is another holder: it gets `409 lease_held`, which names the holder (`error.details.remote.on_behalf_of`).
  - `POST /lease` is atomic: free → granted, same holder → renewed, another holder → `409 lease_held`, local operator → `409 local_control`.
  - A control command (`POST /instruments/{name}/commands`) is accepted only when its `on_behalf_of`, from its MUNGE user, is the current holder. Otherwise it gets `409 lease_required`, or `409 local_control` while the local operator has control. A `lease_id` in the body is ignored. Nucleo records the id of the lease the command was accepted under.
  - Only the holder renews or releases. An admin may release someone else's lease with `"force": true`.
  - Release with nothing held is not an error (`"released": false`), so a sign-out can always release its user's lease.
- **Errors.** Every lease error (`409 lease_held`, `409 local_control`, `409 lease_required`) carries the state in `error.details`. `GET /instruments/{name}` includes it as `lease`.
- **Read commands.** They are not checked for a lease, and no lease is recorded for them.
- **Time.** `ttl_s` is 30–3600 s; without it, the registration's `lease_ttl_s` (120 s by default). A lease not renewed expires. When the lease ends (expired, released or revoked), its control commands still queued are cancelled. Commands already delivered are the agent's to finish or refuse.
- **Local control.** The agent reports whether the local operator has taken control (`POST /agent/lease {"local": true|false, "by": "<operator>"}`, docs/instrument-agent.md §4).
  - While it is taken, the current lease is **revoked** at once, and new leases and control commands are refused with `409 local_control`.
  - A new agent run (`hello`) starts without local control.
- **Visibility.**
  - Every change is a `lease` entry in the stream and in the messages log, and is saved in `lease.json` (it survives a restart).
  - The agent's poll answers carry the state, and a held poll is answered at once when it changes.
  - Stream entries have type `lease`, in two shapes: after every change, the state `{remote, local}`; when a lease ends, also `{state: expired|released|revoked, lease_id, reason}`.
- **Simulator test switch:** `POST /instruments/temcontrol-sim/simulator {"local": true, "by": "…"}` takes local control and `{"local": false}` gives it back. It can be combined with `"online"`.


## 5. The stream (replies, events, state, command changes)

One ordered stream per instrument, sequence numbers strictly increasing by 1, kept across Nucleo restarts.

`GET /instruments/{name}/stream?after=<seq>&wait=<s>&limit=<n>`

- Returns entries with `seq > after`, oldest first, at most `limit` (default 500, max 5000).
- `wait` (0–30 s): if there is nothing yet, the request is held until an entry arrives or `wait` passes (long-poll).
- `GET /instruments/{name}/stream?tail=<n>` (0.22.0): the latest `n` entries (1–5000) at once, oldest first, with `epoch`, `last_seq` and the rest as usual. It is not combined with `after`, `wait` or `limit` (`400`). Then follow with `after=<last_seq>`.

```json
{
  "epoch": "6c0f3c2e-...", "boot_id": "b1e2...", "last_seq": 1240, "oldest_seq": 1,
  "gap": false,
  "entries": [
    {"seq": 1236, "time": "...", "type": "command", "command_id": "c-000042", "data": {"status": "delivered"}},
    {"seq": 1237, "time": "...", "type": "command", "command_id": "c-000042", "data": {"status": "acknowledged"}},
    {"seq": 1238, "time": "...", "type": "event", "data": {"kind": "progress", "fraction": 0.5}, "source": "agent", "command_id": "c-000042"},
    {"seq": 1239, "time": "...", "type": "reply", "command_id": "c-000042", "data": {"ok": true, "result": {"magnification": 105000}}},
    {"seq": 1240, "time": "...", "type": "state", "data": {"magnification": 105000, "...": "..."}}
  ]
}
```

- `type`: `command` (a status change of a command, with `data.status`), `reply` (the agent's answer: `data.ok`, `data.result` or `data.error`, maybe `data.late`), `event` (anything the agent reports: `data.kind` and fields; `command_id` when it belongs to a command), `state` (full state snapshot), `agent` (connection changes: `data.online`, `data.agent`), and since 0.25.0 `video` (§10.5), `ai` and `ai_result` (§11.5).
- History (live stream only; the agent's log lines are stored separately, §5.1): the last 10 000 entries per instrument, and at most 64 MiB of them, are served (older ones stay in the daily log files on the server). With large state snapshots the 64 MiB limit comes first (e.g. about 330 snapshots of 200 KiB). If `after` is older than `oldest_seq - 1`, the answer has `"gap": true` and starts at `oldest_seq`: the client should re-read `/state` and the open commands.
- Restart detection: compare `epoch`. A different `epoch` means the stream was reset: start again from `after=0`. `boot_id` only tells that Nucleo restarted (the stream continues).

### 5.1 Stored log and run sessions (controllers)

- `GET /instruments/{name}/sessions?limit=<≤1000, default 100>&before=<ISO time>` → `{"sessions": [<session>], "total": n}`, newest first. `<session>`: `{session, first_time, last_time, started, ended, unclean, events, has_session_file, session_file_bytes?, start_data?}` (`started`/`ended` null when no `session_start`/`session_end` line was received).
- `GET /instruments/{name}/sessions/{session}` → one `<session>`.
- `GET /instruments/{name}/sessions/{session}/file` → the session file sent with `session_end` (404 if none).
- `GET /instruments/{name}/log?session=<id>&kind=<kind>&after=<seq>&limit=<≤5000, default 500>` → `{"entries": [{seq, id, session, time, received, kind, data}], "last_seq": n}`, oldest first. `seq` rises with each stored line (per instrument); page or follow with `after` = the last `seq` received.

## 6. Agent side

**The agent API (signature, endpoints, sizes, answers, rules) is in `docs/instrument-agent.md`**, the same for every instrument. Summary:

- Authentication, **decided by the user on 28/11/2026**: an HMAC-SHA256 signature on every agent request with the instrument's key, a timestamp window of ±120 s, and a single-use nonce. The source address is limited to `agent_networks`. The key never travels, and a signature is valid once. Every `401` gives Nucleo's clock in `error.details` (`server_time`, `server_unix`, `max_skew_s`).
- Endpoints (`POST /instruments/{name}/agent/...`): `hello`, `poll`, `ack`, `reply`, `events` (live stream), `state` (identical snapshots answered `unchanged`), `log` (§6.1) and `goodbye` (offline at once).

### 6.1 Log lines and run sessions (28/11/2026)

`POST /instruments/{name}/agent/log` `{"events": [{"id", "time", "kind", "data": {"session", ...}}]}` → `{"added", "duplicates", "rejected": [{"id", "reason"}]}`.

- Every line is **stored**, not put in the live stream, with one folder per run: `<storage root>/.nucleo/instruments/<name>/log/sessions/<session>/events.jsonl` (each line as received, with Nucleo's `seq` and `received` time). The index is `log/log.sqlite`, rebuilt from the folders if it is missing. There is no count, size or age limit.
- An `id` is stored once, also across restarts. `session_start`, `session_end` (the whole session file, stored as `session_end.json`) and `previous_session_unclean` (marks the earlier run `unclean`) also put a small notice in the live stream.
- Lines over 256 KiB (2 MiB for `session_end`), or without an `id` or `kind`, are `rejected`, and the rest of the batch is stored.
- Tested: 30 000 lines in batches of 300 stored in 5.2 s on nusbf.

Nothing is lost while either side is offline: Nucleo keeps queued commands (to their deadline) on disk, and the agent keeps its replies, events and log lines and resends them with their ids.

## 7. Logging (who sent what, when)

Every message in either direction is appended to `<storage root>/.nucleo/instruments/<name>/messages-<ddMMyyyy>.jsonl`: time, direction (`controller→nucleo`, `nucleo→agent`, `agent→nucleo`), who (MUNGE user and `on_behalf_of`, or agent id), source address, kind, command id, payload. The stream itself is in `stream-<ddMMyyyy>.jsonl` in the same folder; open commands and the last state are in `commands.json` and `state.json` (rewritten at each change). Errors go to `<storage root>/.nucleo/logs/nucleo-ddMMyyyy.log`; every HTTP request also goes to `requests-<ddMMyyyy>.jsonl`.

### 7.1 Records of runs and commands (three records, 28/11/2026)

Decided by the user on 28/11/2026: instrument runs (sessions) and commands are recorded in MariaDB as well, for every instrument. The rule is the same as for jobs (design §10). There are three records, written only by Nucleo, in one place in its code (`InstrumentLog`), in this order:

1. **Files, the truth.** In `<storage root>/.nucleo/instruments/<name>/`:
   - `commands/<id>.json`: one file per command, rewritten at each change;
   - `log/sessions/<session>/events.jsonl` and `session_end.json` (§6.1).
2. **SQLite**, `log/log.sqlite`, which holds:
   - the tables `events` (every log line), `sessions` and `commands`;
   - schema version 2. Version 1 gets its `commands` table filled from the files when Nucleo starts.
   It is rebuilt from the files when it is missing.
3. **MariaDB**, database `<prefix>instruments` (`nucleo_instruments` in production; the app name `instruments` is reserved). It holds runs and commands only. **Log lines are not in MariaDB.**

| Table | Key | Columns |
|---|---|---|
| `instruments` | `name` | `title`, `simulator`, `registered`, `updated` |
| `instrument_sessions` | `instrument`, `session` | `first_time`, `last_time`, `started`, `ended`, `unclean`, `log_lines`, `has_session_file`, `session_file_bytes`, `start_data_json`, `row_sha1` |
| `instrument_commands` | `instrument`, `id` | who: `by_user`, `on_behalf_of`; what: `command`, `args_json`, `request_id`; when: `created`, `delivered`, `acknowledged`, `finished`, `deadline`; result: `status`, `ok`, `result_json`, `error`; also `attempt`, `session`, `json_sha1` |

- A command's `session` is the agent's run in progress when the command was accepted (the last `session_start` not yet ended).
- Commands that Nucleo refused (400, 409, 422) are not commands. They stay in the messages log (§7).
- A failure in step 2 or 3 does not undo step 1. When MariaDB cannot be reached, the instruments keep working. Nucleo tries again every 60 s and then brings every instrument's rows up to date with SQLite. The same catch-up runs at every start.
- Check-and-repair:
  - `nucleo check [--repair]`, and `POST /admin/check` when it is not limited to an app;
  - compares the command files and the session folders (line counts and session files) with SQLite, and SQLite with MariaDB;
  - repairs by rebuilding from the files: missing or stale rows are written again, rows with no file are deleted, and a wrong log index is rebuilt whole;
  - the report lists, per instrument, `{record, kind, key, issue, repaired}`.
- Tested on 28/11/2026 with `tests/instrument_records_test.py` (18/18), with MariaDB unreachable, and with offline repair.

## 8. Simulated TemControl (`temcontrol-sim`)

Runs inside Nucleo, through the same command path as a real agent (queue, delivery, acknowledgement, reply, stream). Commands (provisional; the real list comes from TemControl):

| command | args | does |
|---|---|---|
| `get_state` | — | replies with the full state |
| `set_magnification` | `value` (int, 50–1 500 000) | sets it, reply after 0.3 s |
| `set_defocus` | `um` (−20…+20) | sets it, reply after 0.2 s |
| `set_spot_size` | `value` (1–11) | |
| `move_stage` | any of `x_um`, `y_um`, `z_um`, `alpha_deg` | moves at 50 µm/s (alpha 5°/s); `progress` events every 0.5 s; reply when there |
| `column_valves` | `open` (bool) | |
| `beam_blank` | `blanked` (bool) | |
| `acquire_image` | `exposure_s` (0.1–60) | needs valves open; `exposure` events; reply with a fake image id after the exposure |
| `abort` | — | stops a stage move or exposure in progress |
| `fail` | `message` | always fails (to test errors) |

State: `magnification`, `defocus_um`, `spot_size`, `stage {x_um, y_um, z_um, alpha_deg}`, `column_valves_open`, `beam_blanked`, `vacuum_pa`, `busy`. A `state` entry is added on every change and every 10 s (vacuum drifts).

Live video and AI (0.25.0):
- The simulator sends synthetic Flucam frames while something asks for them (§10.3): 1024 × 1024, raw 12-bit, a soft-edged disc of radius 110 px at the beam's position on a noisy background, with `centroid`, `screen_centre` (0.5, 0.5), `calibration_id` `sim-1`, `state` and `after_move` in the header.
- The command `beam_shift` (`dx_px`, `dy_px`, −500…500) moves the beam after 0.25 s and tags the next frame with the command's id.
- `POST /instruments/temcontrol-sim/simulator {"ai": {"skill": "beam-centre", "mode": "loop", "max_turns": 10, "operator": "…", "think": false}}` (all optional) runs an AI loop through mff-ai: it opens a live session as an agent would (§11; the registration needs `ai_user`), sends each turn with `frame: "next"`, applies each `beam_shift` of at most 300 px to the simulated beam (refusing larger ones), and ends on `done`, a `stop_reason`, an error or `max_turns`. Answer `202 {started, beam_offset_px}`, or `409` while a loop runs. Its course is in the stream as `event` entries of kind `sim_ai_loop` (started, then ended with the reason, every turn's action and times, and the final `distance_px`).

Log and sessions (§5.1, §6.1): the simulator logs a `session_start` when it starts and one `sim_command` line per command it runs (`data: {session, command, args, command_id}`); going offline sends a `session_end` with a small session file (`started`, `ended`, `state`, `window`) and coming back online starts a new run.

Offline test: `POST /instruments/temcontrol-sim/simulator` `{"online": false}` (controllers only) makes the simulator stop polling; `{"online": true}` brings it back. Queued commands (`queue_if_offline: true`) are then delivered.

## 9. The agent's WebSocket, protocol 1 (0.25.0)

Agreed with TemControl and mff-ai on 08/12/2026 (plan `video-transport-nucleo-08-12-2026.md`; decisions by master: a WebSocket alongside HTTP, a mac on every message). The HTTP routes of §6 stay, and are the fallback.

### 9.1 The upgrade

`GET /api/v1/instruments/<name>/agent/ws` with the standard WebSocket headers and the agent signature of `docs/instrument-agent.md` §3, with method `GET` and an empty body:

```
Authorization: Nucleo-HMAC instrument=<name>, ts=<unix seconds>, nonce=<uuid>, sig=<base64>
sig = Base64( HMAC-SHA256( key, "GET\n" + PATH + "\n" + ts + "\n" + nonce + "\n"
                                + "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" ) )
```

- `PATH`: the path as sent, without host or query. The last line is `hex(SHA-256(""))`.
- The rules are those of every agent request: ±120 s, a nonce used once, the address in `agent_networks`.
- **A refusal (0.27.0):** the upgrade is accepted, then the socket is closed at once, before `welcome`, with a code and a reason the client can read: `4007` (no such instrument, or a simulated one), `4008` (the address is not in `agent_networks`), `4009` (the signature: bad, `ts` more than 120 s from Nucleo's clock, or a nonce already used; the reason ends with `server_unix=<Nucleo's Unix time>`). Each refusal is one line in Nucleo's service log (the journal) and in the request log. Until 0.26.0 a refusal was an HTTP 401/403/404, which WebSocket clients report only as a close with `1000` and no reason (TemControl's first test, 09/12/2026). A `POST` to the path is answered `400`.
- **The clock:** with `4009` and a `ts` reason, take the offset `server_unix` − the PC's own Unix time, sign with the PC's clock corrected by it, and fix the PC's clock (Windows Time).
- One socket per instrument: a new one replaces the last, which is closed with `4005`.

### 9.2 Every message

```
message = ASCII( n + " " + mac ) + "\n" + payload
mac     = Base64( HMAC-SHA256( key, dir + "\n" + conn_id + "\n" + n + "\n" + hex(SHA-256(payload)) ) )
```

- `n`: decimal, counted per direction from 1, up by 1 each message. A new socket starts at 1 again.
- `dir`: `a` for agent → Nucleo, `n` for Nucleo → agent.
- `conn_id`: from `welcome`. `welcome` is Nucleo's message 1 and its mac uses an empty `conn_id`; the agent sends nothing before it.
- `payload`: every byte after the first `\n`. Text messages: one JSON object with a `type`. Binary messages: frames (§10.1), agent → Nucleo only; `SHA-256(payload)` covers the whole frame payload (length, header and image).
- `mac`: standard base64 with padding (44 characters).

### 9.3 Nucleo → agent

| `type` | Fields |
|---|---|
| `welcome` | `protocol: 1, conn_id, server_time, server_unix, nucleo: {version, boot_id}, credits: 2, profile, lease: {remote, local}, max_message_bytes: 16777216, ping_s: 15` |
| `answer` | `to` (the agent's `n`), `status` (the HTTP status), `body` (the HTTP route's answer, or `{"error": {code, message, details}}`) |
| `command` | `command: {id, command, args, deadline, attempt, by, on_behalf_of, lease_id}`, the object `/poll` returns, pushed as soon as the command is accepted (and again after an unacknowledged delivery, §4) |
| `lease` | `lease: {remote, local}`, on every change |
| `credit` | `add: 1, frame: <seq>`: the frame is stored; one more may be sent |
| `profile` | `max_fps, max_side, encoding, quality, reason` (§10.3) |
| `ai_result`, `ai_ended` | §11 |

### 9.4 Agent → Nucleo

Each request is `{"type": "<t>", "body": {…}}` and gets one `answer`.

- `hello`, `ack`, `reply`, `events`, `state`, `log`, `lease`, `goodbye`: the body and the answer of the HTTP route `/agent/<t>` (`docs/instrument-agent.md` §4). There is no `poll`: commands, lease changes, profiles and AI results are pushed. After `goodbye` is answered, Nucleo closes the socket (`1000`).
- `ai_open`, `ai_turn`, `ai_close`: §11; `ai_locate`: §11.7.
- Frames: binary messages, each with a credit (§10.1).
- The agent is online while its socket is open. Requests still unanswered when a socket closes are resent, with their ids, on the next socket or over HTTP (the rules of `docs/instrument-agent.md` §6–7).

### 9.5 Keep-alive and close codes

Nucleo pings every 15 s; a socket with no message and no pong for 45 s is closed (`4006`).

| Code | Meaning | The agent then |
|---|---|---|
| 1000 | normal, after `goodbye` | — |
| 1001 | Nucleo stopping | reconnects with back-off |
| 1009 | message over `max_message_bytes` | fixes it; reconnects |
| 4001 | bad mac | logs it; reconnects with back-off |
| 4002 | `n` out of order or repeated | reconnects |
| 4003 | malformed: no auth line, bad JSON, unknown `type`, a body that is not an object, a malformed frame | logs it; reconnects |
| 4004 | a frame sent without a credit (Nucleo's count went below zero) | reconnects |
| 4005 | replaced by a newer connection of the instrument | does not reconnect from this one |
| 4006 | idle | reconnects |
| 4007 | instrument not registered (or simulated) | long back-off |
| 4008 | the agent's address is not in `agent_networks` | long back-off; needs the facility |
| 4009 | the upgrade's signature refused; the reason says why and ends with `server_unix=` | for a `ts` reason, corrects its clock offset and reconnects; otherwise long back-off |

Back-off 1, 2, 4 … 60 s; after 3 drops in 60 s, the HTTP fallback (§10.4) and a new try every 60 s.

## 10. Live video (0.25.0)

Frames are kept **in memory only**: the newest ones (the last 2 s, at most 64 MiB; the newest frame always). They are not records. A frame reaches the disk only as the image an AI turn sent (§11.5). There is no stream recording (master's decision of 08/12/2026).

Registration: `"video": {"max_fps": 10, "ai_fps": 5}` (both optional, 1–60).

### 10.1 Frames

A frame is `[L: uint32 little-endian][header: L bytes of UTF-8 JSON][image bytes]`, `L` counting the header only, at most 16 MiB with the auth line.

Header fields:
- required: `seq` (the agent's, rising; a seq that does not rise means the agent started again, and the frames kept are dropped), `encoding` (`raw`, `png`, `jpeg`, `webp`), `width`, `height` (1–16384, as read out, never assumed);
- `raw` frames: `bits` (1–16; above 8, little-endian 16-bit words), `stride` (bytes per row; default width × bytes per pixel), `offset` (bytes before the first pixel; default 0);
- `time`, `exposure_ms`, `binning`, `area {x, y, w, h}`, `centroid {x, y, radius, peak}` (in that frame's pixels), `screen_centre {x, y}` (fractions), `calibration_id`, `state {…}` (the microscope at the frame), `after_move` (on the first frame whose exposure starts after a confirmed move: that move's id), `dropped` (frames the agent dropped for want of a credit since its last frame sent);
- anything else is kept and passed on.

A frame is sent only with a credit. The agent starts with 2 (`welcome`); a frame uses one, and each `credit` message gives one back once the frame is stored. Without a credit, the agent drops the frame at the source and later sends its newest frame, never a queued one; it counts the drops in `dropped`.

### 10.2 Controllers: the live view

- `GET /instruments/{name}/video/frame?after=<seq>&wait=<0–30 s>&max_side=<px>&encoding=jpeg|png&quality=<1–100>&fps=<1–60>`
  - The newest frame with `seq` > `after` (default −1: any), made as asked: 8-bit (16-bit greyscale stretched from its 2nd to its 98th percentile), its longer side at most `max_side` (0 or absent: full size), JPEG (quality 85 by default) or PNG.
  - Headers: `X-Frame-Seq`, `X-Frame-Time`, `X-Frame-Width`, `X-Frame-Height`, `X-Frame-Bits`, and `X-Frame-Header`, the frame's header as base64 of its JSON.
  - `204` when no frame arrives within `wait`.
  - A viewer (MUNGE user and address) that asked in the last 5 s is demand at its `fps` (default 10).
- `GET /instruments/{name}/video`: the profile, rung, frames per second in, bytes per second, drops, viewers, the ring, the latest frame, the open AI sessions, and whether the agent's socket is open.
- A slow viewer gets fewer frames; it never slows the agent.

### 10.3 What the agent is asked to send: the profile

`profile: {max_fps, max_side, encoding, quality, reason}`, sent in `welcome`, whenever it changes (socket), and in every HTTP frame answer:
- **Demand.** Nobody asking: `max_fps: 0` (send nothing; an agent may then release its camera if its own view is off). An open AI session: `ai_fps`. A viewer: its `fps`. The highest wins, capped by `max_fps`. `reason`: `idle`, `ai`, `viewer`.
- **The ladder.** When, over 3 s, frames arrive at under 80 % of `max_fps` while the agent reports `dropped` frames, the link cannot carry them: one rung down (`reason: ladder_down`). After 30 s without drops, one rung up (`ladder_up`). Rungs: raw at full size → JPEG q90 at full size → JPEG q90 at half size → half the frame rate, again down to 1 fps. Demand starting again from idle starts at the top rung.
- `max_side` 0 means full size; `encoding` `raw` means as the camera gives it.

### 10.4 The HTTP fallback

`POST /instruments/{name}/agent/video/frame`: the frame payload of §10.1 (no auth line) as the body, signed like any agent request, at most 16 MiB. Answer `200 {credit: {add, frame}, profile}`; `400` for a malformed frame. AI results then come with the poll (§11.6).

### 10.5 What is logged

Frames are not written to the messages log one by one. A `video` stream entry (`fps_in`, `bytes_per_s`, `dropped`, `profile`, `rung`, `viewers`, `ai_sessions`, totals) is added on every profile change and every 10 s while frames arrive. A rejected frame is logged (`frame_rejected`).

## 11. AI live sessions (0.25.0)

Nucleo opens a live session in mff-ai for the agent and sends each turn with the frame it names, made to the skill's image size. mff-ai holds the session, applies the skill and checks the reply (mff-ai's plan `video-ai-plan-08-12-2026.md`, routes of ai 0.1.141). **Nucleo never acts on an answer**: the agent checks and applies every action under its own limits, and the local operator comes first.

Settings: `[ai] endpoint` (mff-ai's internal base; Nucleo calls `<endpoint>/live`, `<endpoint>/live/<session>/turns` and `DELETE <endpoint>/live/<session>`), `[ai] token_file` (the MFF service token, Bearer; read at every call) and `[ai] allowed_hosts`. Live sessions are on when the endpoint and the token file are set, whether or not the AI link's "ai" app is registered. An instrument needs `"ai_user"` in its registration: the account sessions are asked for (`requestedBy`; `namlb` by the decision of 01/12/2026).

### 11.1 Opening a session

`ai_open {skill, mode: "watch" | "suggest" | "loop", operator, model?}` → `201 {session, limits, image: {max_side, format, quality}, deadline_s, thinking}`.
- Nucleo calls `POST <endpoint>/live {skill, instrument, requestedBy: <ai_user>, operator, model?}`; `operator` is free text that mff-ai logs with every turn.
- Errors: `409 ai_off` (no `ai_user`), `503 ai_unavailable` (live sessions off), `400` (skill 1–128 characters `A-Z a-z 0-9 _ . -`, mode, operator ≤ 128 printable ASCII), mff-ai's 4xx as it is, or `502 ai_error` (`details`: `http`, `mff_ai`).
- `session` is Nucleo's id (`a-…`); mff-ai's own id stays in Nucleo.

### 11.2 A turn

`ai_turn {session, turn, frame: <seq> | "next" | [<seq>, <seq>], measurements?, state?, last_action?, text?, think?}` → `202 {turn, pending: true}`, then an `ai_result`.
- `turn` counts from 1. The same number again: its result is sent again without asking mff-ai (`200 {turn, duplicate: true}`), or `202 … duplicate` while it is still answered. Another number than the next: `409 turn_out_of_order` (`details.expected`). A turn while the last is answered: `409 turn_busy`. A failed turn (an `ai_result` with `error`) may be sent again with the same number.
- `frame`: frames in the ring (`404 frame_gone` otherwise), `"next"` (§11.3), or two frames, newest last.
- `measurements`, `state`: when absent, from the newest frame's header: `centroid {x, y}`, `radius`, `peak`, `saturated` (raw frames: `peak` at the top of `bits`), `screen_centre`, `calibration_id`, `exposure_ms`, `binning`, `area`, and C2's `spread_centroid`, `spread_radius`, `intensity_state` when the header has them; `state` from the header's `state`.
- What mff-ai gets: `POST <endpoint>/live/<session>/turns {turn, frames: [{seq, time, width, height, data: "data:image/jpeg;base64,…", image_width, image_height}], measurements, state, last_action, text?, think?}`. Each image is made once per frame to the session's `image` (8-bit, stretched; the longer side at most `max_side`, 1024 by default; JPEG at `quality`, 90 by default, or PNG). `width` and `height` are the frame as measured: the pixels of the measurements and of the reply's `dx`, `dy`.
- The deadline is mff-ai's (`deadline_s`); Nucleo's own wait is `deadline_s` + 15 s (180 s with `think`).

`ai_result`: `{session, turn, frames: [seq…], result: {frame_id, skill, turn, observation, advice, action {type, dx, dy, units, gain}, confidence, done, stop_reason, model, latency_ms}, times_ms: {nucleo, mff_ai, total}}`. On a failure it carries `error: {code, message, http?}` and `result: {action: {type: "none"}, done: false, stop_reason: "error" | "timeout"}`: the agent holds still. mff-ai's `404` or `410` on a turn also ends the session (`ai_ended`, reason `ai_ended`).

### 11.3 `"next"`

The first frame whose header has `after_move` equal to `last_action.move_id`; with no `last_action.move_id`, the first frame to arrive after the turn. Nucleo waits up to `deadline_s`; with no such frame the turn's result is `error: no_frame`, `stop_reason: timeout`. `last_action` is the agent's: `{turn, move_id, type, dx, dy, units: "px", applied, refused}`; a refusal goes back to the AI this way.

### 11.4 Ending a session

`ai_close {session, reason: "done" | "stopped" | "operator"}` → `200 {}`. A session also ends, with an `ai_ended {session, reason}` to the agent, when the local operator takes control of a `loop` session (`operator`), when the agent has been offline for 60 s (`agent_offline`), or when mff-ai no longer knows it (`ai_ended`). Nucleo then calls `DELETE <endpoint>/live/<session>`. One turn at a time per session; mff-ai ends sessions idle for 10 minutes.

### 11.5 What is kept

- `<storage root>/.nucleo/instruments/<name>/ai/<session>/`:
  - `session.json`: skill, mode, operator, `requested_by`, mff-ai's session id, `image`, `limits`, `deadline_s`, the turn count, and `ended` and `reason` once ended;
  - `turns/<n>.jpg` (or `<n>-1.jpg`, `<n>-2.jpg`): the images mff-ai got;
  - `turns/<n>.request.json`: the turn as sent, without image data, with the frames' headers;
  - `turns/<n>.answer.json`: mff-ai's HTTP status, body and time, or Nucleo's error.
- The stream: `ai` entries (`event: opened | ended`) and `ai_result` entries (the whole result, for MFF's GUI). The messages log: every AI message, without images.
- **Not built in 0.25.0:** an AI session is not a Nucleo job (the 01/12 plan's "AI job") and has no SQLite or MariaDB rows; its folder above is the record.

### 11.6 The HTTP form

`POST /instruments/{name}/agent/ai/open`, `…/ai/turn` and `…/ai/close` take the same bodies and give the same answers. `ai_result` and `ai_ended` then come in the poll's answer as `"ai": [ … ]`; a held poll is answered at once when one is ready (at most 100 are kept for the next poll).

### 11.7 One picture: `ai_locate` (0.26.0)

One request, one answer, no session: Scouteum sends one sample-camera picture and mff-ai locates the loop and the crystal in it (mff-ai 0.1.152's `POST <endpoint>/locate`; agreed with Scouteum on 09/12/2026).

- `POST /instruments/{name}/agent/ai/locate`, or `{"type": "ai_locate", "body": {…}}` on the socket. Signed like every agent request; the body may be up to **16 MiB** (a picture as `data:image/jpeg;base64,…`).
- **The body is mff-ai's `/locate` request as mff-ai defines it** (the picture, its angles and scale, the agent's own `measurements`). Nucleo does not read or change it, except that it sets `requestedBy` to the registration's `ai_user` and `instrument` to the instrument's name, whatever the agent sent.
- **200:** mff-ai's answer unchanged (its `picture.id`, `found`, the loop and crystal, `problems`, …), plus `"id"` (Nucleo's record of the call, `l-…`) and `"times_ms": {"nucleo", "mff_ai", "total"}`.
- **Errors:**
  - `409 ai_off`: the registration has no `ai_user`;
  - `503 ai_unavailable`: Nucleo's AI link is off (no `[ai] endpoint` or token);
  - `502 ai_unreachable`: no answer from mff-ai within 60 s;
  - `ai_error`: mff-ai refused. Its 4xx status is passed on, except 401 and 403 (Nucleo's own token), which become 502 like mff-ai's 5xx. `details` holds `http`, mff-ai's body (`mff_ai`), `id` and `times_ms`.
- **Kept** in `<storage root>/.nucleo/instruments/<name>/ai/locate/<id>/`: `request.json` (the request as sent, each picture replaced by a note naming its file), `picture-<n>.<type>` (the picture's bytes) and `answer.json` (mff-ai's status, body and times). The stream gets an `ai` entry `{event: "located", id, http, pictures, times_ms}`; the messages log keeps the call without image data.
- Nucleo never acts on the answer.

## 12. Limits and errors

- Request body ≤ 256 KiB (`413 too_large`); agent `/log` and `/events` batches ≤ 4 MiB, each line ≤ 256 KiB (`session_end` ≤ 2 MiB). A frame, on the socket or `POST …/agent/video/frame`, ≤ 16 MiB (§10.1). Long-poll `wait` ≤ 30 s (controllers), ≤ 25 s (agents).
- Error shape (all Nucleo endpoints): `{"error": {"code": "...", "message": "...", "details": {...}}}`.
- Dev service for testing: `http://127.0.0.1:8741` on nusbf (TCP; started from the `nucleo` session's build). It listens on all addresses so that an agent on 192.168.1.0/24 can reach it; controller endpoints accept only `[http] allowed_networks` (127.0.0.1 and 192.168.1.0/24 in development) and a MUNGE credential.
- Errors for MUNGE give unmunge's own status, e.g. `MUNGE credential refused: Replayed credential (17)`.
