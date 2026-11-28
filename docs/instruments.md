# Nucleo instrument channel — API (version 1, agreed with mff-cryoem 28/11/2026)

Purpose: the MFF cryoEM module drives TemControl (the Windows microscope-control program) through Nucleo:

```
cryoEM React GUI ⇄ cryoEM backend (Node, nusbf) ⇄ Nucleo (nusbf) ⇄ instrument agent (TemControl, Windows PC on 192.168.1.0/24)
```

Two kinds of clients:
- **Controllers** (the cryoEM backend; later desktop windows): send commands, read status, follow the stream. Authenticated with MUNGE.
- **Agents** (TemControl): one per instrument; connects *outbound* to Nucleo, takes commands, sends acknowledgements, replies, state and events. Authenticated with an HMAC key (§6), because MUNGE does not exist on Windows.

Nucleo relays: it does not interpret instrument commands, except for the built-in simulator (§8).

Everything is under `http://<nucleo>:<port>/api/v1/instruments`. JSON in and out, UTF-8. Times are ISO 8601 UTC with milliseconds (internal format); a GUI converts them for display (`dd/MM/yyyy`).

## 1. Instruments

Configured on the Nucleo server in `instruments.json` (path from `[instruments] config` in `nucleo.conf`):

```json
{
  "data_dir": "/var/lib/nucleo/instruments",
  "instruments": [
    {"name": "temcontrol", "title": "Krios TemControl", "simulated": false,
     "agent_networks": ["192.168.1.0/24"], "key_file": "/etc/nucleo/instruments/temcontrol.key",
     "controllers": ["namlb"], "default_timeout_s": 60, "ack_timeout_s": 10},
    {"name": "temcontrol-sim", "title": "TemControl (simulated)", "simulated": true,
     "controllers": ["namlb"], "default_timeout_s": 60, "ack_timeout_s": 10}
  ]
}
```

`controllers`: Unix user names allowed to command the instrument (from the MUNGE credential). Nucleo admins (`[access] admins`) may too.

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

- `request_id` (required, ≤ 128 chars, unique per controller): idempotency key. Repeating a `request_id` returns the existing command (HTTP 200, `"duplicate": true`); it is never executed twice. Kept for 24 h.
- `timeout_s` (optional, 1–3600; default `default_timeout_s`): deadline from acceptance to a reply.
- `queue_if_offline` (default **false**): when the agent is offline the command is refused (`409 instrument_offline`). With `true` it waits in Nucleo's queue until the agent polls or the deadline passes. Default false because a microscope command executed late can be unsafe; the cryoEM backend can choose per command.

Answer `202 Accepted`:

```json
{"id": "c-000042", "request_id": "mff-7f3a...", "status": "queued", "command": "set_magnification", "args": {...},
 "created": "...", "deadline": "...", "by": "namlb", "on_behalf_of": "jsmith", "seq": 1235}
```

Refusals (no command created): `400 bad_request` (missing fields, payload > 256 KiB), `403 forbidden`, `404 not_found` (instrument), `409 instrument_offline`, `422 unknown_command` (not in the agent's published list).

Command states: `queued` → `delivered` (agent took it) → `acknowledged` (agent accepted it) → `succeeded` | `failed`. From any non-final state: `timed_out` (deadline passed) or `cancelled`. If an agent does not acknowledge a delivered command within `ack_timeout_s`, it goes back to `queued` and is delivered again (agents must ignore a command id they have already seen). A reply arriving after `timed_out` is recorded in the stream as a `reply` with `"late": true`; the status stays `timed_out`.

`GET /instruments/{name}/commands/{id}` → the command (with `status`, `reply`, `error`, times).
`GET /instruments/{name}/commands?open=true` → open commands, in order.
`POST /instruments/{name}/commands/{id}/cancel` → cancels a `queued` or `delivered` command (`409 invalid_transition` once acknowledged; stopping an acknowledged action is a command of the instrument, e.g. `abort`).

Nucleo restarts (tested 28/11/2026): `request_id` de-duplication survives (it is kept with the commands on disk); `queued` commands stay queued; `acknowledged` commands stay acknowledged and are **never** delivered again (the agent may still send their reply); a command `delivered` but not yet acknowledged goes back to `queued` and is delivered again **with the same id** (`attempt` + 1), so an agent must ignore a command id it has already received. Deadlines keep running across a restart.

Ordering and concurrency: commands are delivered to the agent in acceptance order. Nucleo has no control lock: any controller in `controllers` may command; every command is logged with who sent it. Whether the agent runs commands one at a time is the agent's choice.

## 5. The stream (replies, events, state, command changes)

One ordered stream per instrument, sequence numbers strictly increasing by 1, kept across Nucleo restarts.

`GET /instruments/{name}/stream?after=<seq>&wait=<s>&limit=<n>`

- Returns entries with `seq > after`, oldest first, at most `limit` (default 500, max 5000).
- `wait` (0–30 s): if there is nothing yet, the request is held until an entry arrives or `wait` passes (long-poll).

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

- `type`: `command` (a status change of a command, with `data.status`), `reply` (the agent's answer: `data.ok`, `data.result` or `data.error`, maybe `data.late`), `event` (anything the agent reports: `data.kind` and fields; `command_id` when it belongs to a command), `state` (full state snapshot), `agent` (connection changes: `data.online`, `data.agent`).
- History (live stream only; the agent's log lines are stored separately, §5.1): the last 10 000 entries per instrument, and at most 64 MiB of them, are served (older ones stay in the daily log files on the server). With large state snapshots the 64 MiB limit comes first (e.g. about 330 snapshots of 200 KiB). If `after` is older than `oldest_seq - 1`, the answer has `"gap": true` and starts at `oldest_seq`: the client should re-read `/state` and the open commands.
- Restart detection: compare `epoch`. A different `epoch` means the stream was reset: start again from `after=0`. `boot_id` only tells that Nucleo restarted (the stream continues).

### 5.1 Stored log and run sessions (controllers)

- `GET /instruments/{name}/sessions?limit=<≤1000, default 100>&before=<ISO time>` → `{"sessions": [<session>], "total": n}`, newest first. `<session>`: `{session, first_time, last_time, started, ended, unclean, events, has_session_file, session_file_bytes?, start_data?}` (`started`/`ended` null when no `session_start`/`session_end` line was received).
- `GET /instruments/{name}/sessions/{session}` → one `<session>`.
- `GET /instruments/{name}/sessions/{session}/file` → the session file sent with `session_end` (404 if none).
- `GET /instruments/{name}/log?session=<id>&kind=<kind>&after=<seq>&limit=<≤5000, default 500>` → `{"entries": [{seq, id, session, time, received, kind, data}], "last_seq": n}`, oldest first. `seq` rises with each stored line (per instrument); page or follow with `after` = the last `seq` received.

## 6. Agent side (TemControl)

Authentication, **decided by the user on 28/11/2026**: HMAC-SHA256 signature on every agent request with a per-instrument key, a timestamp window of ±120 s, a single-use nonce, and the source address limited to `agent_networks` (192.168.1.0/24 for `temcontrol`). The key (32 random bytes, base64) is in `key_file` on nusbf (root:nucleo 0640) and in a file on the Windows PC readable only by TemControl's account. The key never travels; a signature is valid once.

```
Authorization: Nucleo-HMAC instrument=<name>, ts=<unix seconds>, nonce=<uuid>, sig=<base64>
sig = HMAC-SHA256(key, METHOD + "\n" + PATH + "\n" + ts + "\n" + nonce + "\n" + hex(SHA-256(body)))
```

Refused (401) when `ts` is more than 120 s from Nucleo's clock, or the nonce was seen in the last 10 minutes. (.NET: `System.Security.Cryptography.HMACSHA256`.) TLS can be added later without changing this.

Details for the agent's implementation:
- `PATH` is the URL path exactly as sent, without the query string (agent requests have none), e.g. `/api/v1/instruments/temcontrol/agent/poll`.
- `hex(SHA-256(body))` is lower-case hex of the exact bytes sent as the body (an empty body hashes the empty string).
- `ts` is decimal Unix seconds (UTC); `nonce` any unique string, a new UUID per request is fine; `sig` standard base64 with padding. The PC's clock must be within 120 s of nusbf's (Windows Time service).
- The key file holds the key in base64; the key bytes are the decoded value.
- Test vector (made with the reference signer in `tests/instruments_smoke.py`, which the service accepts):
  key (base64) `AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=` (bytes 0..31), method `POST`, path `/api/v1/instruments/temcontrol/agent/poll`, ts `1795870000`, nonce `00000000-0000-4000-8000-000000000000`, body `{"agent":"temcontrol-pc","wait":25}` →
  SHA-256(body) `db6205faf9d2332a5356f36aed1b193751e795f2661f51c77156336379952381`,
  sig `LLyh1x54HfbZdboGWlFvzg9p960s+rKDbus6he5oYjY=`.
- Agent duties: keep replies and events (with their ids) while Nucleo is unreachable and resend them in order; ignore a command id already received (a command delivered but not acknowledged is delivered again with the same id); acknowledge a command as soon as it is accepted; poll again at once after each answer.

Endpoints (all `POST`, JSON body):
- `/instruments/{name}/agent/hello` `{"agent": "<id>", "version": "...", "commands": [{"name", "description", "args"}]}` — at start and when the command list changes.
- `/instruments/{name}/agent/poll` `{"agent": "<id>", "wait": 25}` → `{"commands": [{"id", "command", "args", "deadline", "attempt"}]}`; held up to `wait` (max 25) s when nothing is queued. Polling keeps the agent `online`.
- `/instruments/{name}/agent/ack` `{"ids": ["c-000042"]}`
- `/instruments/{name}/agent/reply` `{"id": "c-000042", "ok": true, "result": {...}}` or `{"id": ..., "ok": false, "error": "..."}`. Idempotent by `id`.
- `/instruments/{name}/agent/events` `{"events": [{"id": "<uuid>", "time": "...", "kind": "...", "command_id": "...", "data": {...}}]}` — batched; duplicates (same `id`) are dropped, so an agent can resend its offline queue safely.
- `/instruments/{name}/agent/state` `{"time": "...", "state": {...}}` — full snapshot. A snapshot identical to the previous one is answered `{"unchanged": true}`, logged as unchanged, and adds no stream entry.
- `/instruments/{name}/agent/log` — the agent's log lines and run sessions (§6.1).

### 6.1 Log lines and run sessions (28/11/2026)

`POST /instruments/{name}/agent/log` `{"events": [{"id": "<uuid>", "time": "<ISO 8601 UTC>", "kind": "<name>", "data": {"session": "<run uuid>", ...}}]}` → `{"added": n, "duplicates": m, "rejected": [{"id", "reason"}]}`.

- Every line is **stored**, not put in the live stream: one folder per run, `<data_dir>/<name>/log/sessions/<session>/events.jsonl` (each line as received, with Nucleo's `seq` and `received` time), indexed in `<data_dir>/<name>/log/log.sqlite` (rebuilt from the folders if missing). No count, size or age limit.
- `data.session` (letters, digits, `-`, `_`, at most 64) names the run; lines without a valid one go to `no-session`.
- `id` (1–128 characters) is stored once: a resent id is counted in `duplicates` and not stored again, **also after a restart of Nucleo or of the agent** (the index keeps every id). `kind` 1–64 characters. Lines without an id or kind are `rejected`; the rest of the batch is stored.
- Run sessions, by `kind`:
  - `session_start`: the run started (its `data` is kept as `start_data`);
  - `session_end`: the run closed; `data` is the whole session file, stored as `session_end.json` in the run's folder (the line itself points to it);
  - `previous_session_unclean`: `data.previous_session` names an earlier run that ended without closing; that run is marked `unclean`.
  These three also put a small notice in the live stream (`type: event`, `data: {kind, session, log_seq}`), so a GUI sees runs start and end.
- Body ≤ 256 KiB (§9); batches of a few hundred lines. Tested: 30 000 lines in batches of 300 stored in 5.2 s on nusbf.
- `/agent/events` stays for live events that a GUI follows (e.g. a command's progress); they go to the stream.

Nothing is lost while either side is offline: Nucleo keeps queued commands (to their deadline) on disk; the agent keeps its replies and events and resends them with their ids when Nucleo is reachable again.

## 7. Logging (who sent what, when)

Every message in either direction is appended to `<data_dir>/<name>/messages-<ddMMyyyy>.jsonl`: time, direction (`controller→nucleo`, `nucleo→agent`, `agent→nucleo`), who (MUNGE user and `on_behalf_of`, or agent id), source address, kind, command id, payload. The stream itself is in `<data_dir>/<name>/stream-<ddMMyyyy>.jsonl`; open commands and the last state are in `commands.json` and `state.json` (rewritten at each change). Errors go to `nucleo.log`; every HTTP request also goes to `requests-<ddMMyyyy>.jsonl`.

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

Log and sessions (§5.1, §6.1): the simulator logs a `session_start` when it starts and one `sim_command` line per command it runs (`data: {session, command, args, command_id}`); going offline sends a `session_end` with a small session file (`started`, `ended`, `state`, `window`) and coming back online starts a new run.

Offline test: `POST /instruments/temcontrol-sim/simulator` `{"online": false}` (controllers only) makes the simulator stop polling; `{"online": true}` brings it back. Queued commands (`queue_if_offline: true`) are then delivered.

## 9. Limits and errors

- Request body ≤ 256 KiB (`413 too_large`). Long-poll `wait` ≤ 30 s (controllers), ≤ 25 s (agents).
- Error shape (all Nucleo endpoints): `{"error": {"code": "...", "message": "...", "details": {...}}}`.
- Dev service for testing: `http://127.0.0.1:8741` on nusbf (TCP; started from the `nucleo` session's build). It listens on all addresses so that a TemControl agent on 192.168.1.0/24 can reach it; controller endpoints accept only `[http] allowed_networks` (127.0.0.1 and 192.168.1.0/24 in development) and a MUNGE credential.
- Errors for MUNGE give unmunge's own status, e.g. `MUNGE credential refused: Replayed credential (17)`.
