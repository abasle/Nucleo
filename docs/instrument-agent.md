# Instrument agent — how an instrument program talks to Nucleo (API version 1, 28/11/2026)

For any instrument control program (TemControl, Scouteum, …) that Nucleo relays commands to and stores data from. The program is the instrument's **agent**: it fetches commands from Nucleo, runs them, and sends back acknowledgements, replies, live events, state snapshots and its log. The agent only makes **outbound** HTTP requests to Nucleo; nothing connects to the instrument PC.

```
web GUI (MFF) ⇄ MFF backend ⇄ Nucleo (nusbf) ⇄ agent (instrument PC)
```

Controller side (commands, stream, stored logs): `docs/instruments.md`. Per-instrument values (name, address, key file on the PC): one short page per instrument, e.g. `docs/temcontrol-agent.md`.

The API is the same for every instrument; only `<name>` and the key differ.

## 1. Registration (on the Nucleo server, by the facility)

An instrument is two files in Nucleo's registration folder (`/etc/nucleo/instruments` on nusbf), then a restart of Nucleo. No code changes are needed.

- `<name>.json`: `{"title": "...", "agent_networks": ["<agent PC address>/32"], "controllers": ["<unix user>", ...], "default_timeout_s": 60, "ack_timeout_s": 10}`
- `<name>.key`: the agent's key (one line of base64, 32 random bytes).

`<name>` is 1–64 characters `a-z 0-9 _ -`. Everything Nucleo stores for the instrument goes to `<storage root>/.nucleo/instruments/<name>/` (`/home/local/nusbf/MFF-core/nucleo/.nucleo/instruments/<name>/` today).

## 2. Connection

- Base URL: `http://192.168.1.1:8740` (nusbf, production). Development service: port 8741.
- All agent requests: `POST /api/v1/instruments/<name>/agent/<endpoint>`, a JSON object body (UTF-8), header `Content-Type: application/json`, plus the signature header (§3).
- Accepted only from the addresses in the instrument's `agent_networks`.
- Body size: at most **256 KiB**, except `/events` and `/log`, which take batches up to **4 MiB**. Each line in those is limited separately (§5).

## 3. Signature (decided by the user, 28/11/2026)

```
Authorization: Nucleo-HMAC instrument=<name>, ts=<unix seconds>, nonce=<uuid>, sig=<base64>
sig = Base64( HMAC-SHA256( key, METHOD + "\n" + PATH + "\n" + ts + "\n" + nonce + "\n" + hex(SHA-256(body)) ) )
```

- `key`: the bytes obtained by base64-decoding the key file's content (one line of base64 text). The key file on the PC is readable only by the account the agent runs as. The facility copies it there; it is never sent by message, logged or shown.
- `METHOD`: `POST`. `PATH`: the URL path exactly as sent, without host or query, e.g. `/api/v1/instruments/<name>/agent/poll`.
- `hex(SHA-256(body))`: lower-case hex of the **exact bytes** sent as the body. Serialize the JSON once, hash those bytes, and send the same bytes.
- `ts`: current Unix time in seconds, decimal. It must be within **±120 s** of Nucleo's clock.
- `nonce`: a new value for **every** request (a UUID). Nucleo refuses a nonce it has seen in the last 10 minutes.
- `sig`: standard base64 with padding.

Refusals: `401` with

```json
{"error": {"code": "forbidden", "message": "bad signature | ts missing or more than 120 s from the server clock | nonce missing or already used | ...",
           "details": {"server_time": "2026-11-28T20:43:10.362Z", "server_unix": 1795898590, "max_skew_s": 120}}}
```

`details` gives Nucleo's clock on every 401. An agent can log the offset (`server_unix` − its own clock) and sign with its clock corrected by that offset. It must still keep its own clock synchronised (Windows Time). `403` means the address is not in `agent_networks`.

Test vector (the Nucleo service accepts signatures made this way):

```
key (base64)  AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=   (bytes 0x00..0x1f)
method        POST
path          /api/v1/instruments/temcontrol/agent/poll
ts            1795870000
nonce         00000000-0000-4000-8000-000000000000
body          {"agent":"temcontrol-pc","wait":25}
SHA-256(body) db6205faf9d2332a5356f36aed1b193751e795f2661f51c77156336379952381
sig           LLyh1x54HfbZdboGWlFvzg9p960s+rKDbus6he5oYjY=
```

Qt sketch:

```cpp
QByteArray body = QJsonDocument(obj).toJson(QJsonDocument::Compact);
QByteArray ts = QByteArray::number(QDateTime::currentSecsSinceEpoch() + clockOffsetS);
QByteArray nonce = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
QByteArray canonical = "POST\n" + path + "\n" + ts + "\n" + nonce + "\n"
                     + QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
QByteArray sig = QMessageAuthenticationCode::hash(canonical, key, QCryptographicHash::Sha256).toBase64();
req.setRawHeader("Authorization", "Nucleo-HMAC instrument=" + name + ", ts=" + ts + ", nonce=" + nonce + ", sig=" + sig);
req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
manager.post(req, body);
```

## 4. Endpoints (all `POST`, base `/api/v1/instruments/<name>/agent`)

Since 0.25.0 an agent may instead keep one WebSocket open (`GET …/agent/ws`, `docs/instruments.md` §9): the same requests and answers, with commands, lease changes and AI results pushed, and live video frames (§10) and AI live sessions (§11). The routes below stay and are its fallback; `video/frame` and `ai/open`, `ai/turn`, `ai/close` are their HTTP forms. `ai/locate` (0.26.0) sends one picture to the AI and answers with where the loop and crystal are (`docs/instruments.md` §11.7).

Training examples for mff-ai's training-data bank (0.29.0): `examples/file` (a file's bytes), `examples/submit` and `examples/get`, in `docs/ai-examples.md` §4.1. They need `"ai_source"` (e.g. `"temcontrol"`, `"scouteum"`) in the instrument's registration.

The AI training-data routes (`training/cases`, `training/chunks`, `training/records`, `training/append`, `training/complete`, `training/get`; 0.16.0) are in `docs/training-store.md` §6. They need `"training_cases"` in the instrument's registration.

| Path | Body | Answer |
|---|---|---|
| `/hello` | `{"agent": "<agent id>", "version": "<program version>", "commands": [{"name", "description", "args": [{"name", "type", "range"}]}]}` | 200, the instrument status |
| `/poll` | `{"agent": "<agent id>", "wait": 25}` | 200 `{"commands": [{"id", "command", "args", "deadline", "attempt", "by", "on_behalf_of", "lease_id"}], "lease": {"remote", "local"}}`, held up to `wait` s (max 25) when nothing is queued and answered at once when the lease changes; then `{"commands": [], "lease": ...}` |
| `/ack` | `{"ids": ["c-000042"]}` | 200 `{"unknown": [...]}` |
| `/reply` | `{"id": "c-000042", "ok": true, "result": {...}}` or `{"id": "c-000042", "ok": false, "error": "text"}` | 200 `{}`; `{"duplicate": true}` (already recorded); `{"late": true}` (the command had timed out or been cancelled: recorded, status unchanged) |
| `/events` | `{"events": [{"id": "<uuid>", "time": "<ISO 8601 UTC>", "kind": "<name>", "command_id": "<id or empty>", "data": {...}}]}` | 200 `{"added": n, "duplicates": m, "rejected": [{"id", "reason"}]}` |
| `/state` | `{"time": "<ISO 8601 UTC>", "state": {...full snapshot...}}` | 200 `{}`; `{"unchanged": true}` when identical to the previous snapshot (not stored again) |
| `/log` | `{"events": [{"id": "<uuid>", "time": "<ISO 8601 UTC>", "kind": "<name>", "data": {"session": "<run uuid>", ...}}]}` | 200 `{"added": n, "duplicates": m, "rejected": [{"id", "reason"}]}` |
| `/goodbye` | `{"session": "<run uuid>"}` (optional field) | 200 `{}` |
| `/lease` | `{"local": true, "by": "<local operator>"}` or `{"local": false}` | 200 `{"lease": {"remote", "local"}}` |

- `hello`: at start and whenever the command list changes. The list is shown to the GUI and **enforced**: once one is published, Nucleo refuses (422) any command not in it. Publish only the commands that may be sent remotely; an empty list means "no list".
  - Each command has `"control": false` when it only reads (e.g. `get_state`). Every other command is a **control command**: Nucleo accepts it only from the holder of the remote control lease (`docs/instruments.md` §4.1).
  - For read-only use, publish read commands only.
- `lease`: report whether the local operator has taken control. While taken:
  - Nucleo revokes the remote lease and refuses new leases and control commands;
  - the agent must also refuse any remote control command that still reaches it (`ok: false, "local operator has control"`).
  Send it again after every `hello`: a new agent run starts without local control.
- `poll` is the heartbeat. The agent is **online** while a poll is held or its last request is less than 30 s old. Poll again **at once** after each answer, with one poll in flight at a time. Set the HTTP client's transfer timeout above 30 s.
- `goodbye`: send it on close, best effort, with a short timeout, after the last `/log` batch (`session_end`). Nucleo shows the agent offline at once instead of after 30 s, and answers a held poll empty. The next request from the agent brings it online again.
- `args`, `result`, `data` and `state` are free JSON objects; Nucleo relays them as they are.
- Times are ISO 8601 UTC (`2026-11-28T20:43:10.362Z`).

## 5. Live events, state and log: what goes where

- **`/events`**: live events a GUI follows, e.g. a command's progress (`kind: "progress"`, `command_id`, `data.fraction`). They enter the instrument's live stream (in memory, the last 10 000 entries and at most 64 MiB, and kept in daily files).
- **`/state`**: one full snapshot of the instrument after every real change. Identical snapshots are acknowledged `unchanged` and not stored. Keep snapshots small (a few KiB) and throttle fast-changing analogue readings (e.g. at most one snapshot every 5 s while a value drifts, and one every 60 s otherwise). Give each device its own time and connection status inside the snapshot, so a GUI can show stale data as unknown.
- **`/log`**: every log line and the run sessions. They are **stored**, not put in the live stream, with one folder per run (`data.session`) and no count, size or age limit. Controllers read them back per instrument and per session (`docs/instruments.md` §5.1).
  - `data.session`: the run's uuid on every line (letters, digits, `-`, `_`, at most 64 characters). Lines without a valid one are stored under `no-session`.
  - `kind: "session_start"` at start; `kind: "session_end"` with the whole session file as `data` (plus `session`); `kind: "previous_session_unclean"` with `data.previous_session` = the uuid of a run that did not close (Nucleo marks that run unclean). These three also put a small notice in the live stream.
  - `id` (1–128 characters) and `kind` (1–64) are required.

Duplicates and rejections, for `/events` and `/log`:
- An `id` is stored once. A resent id is counted in `duplicates` and not stored again, also after a restart of the agent or of Nucleo. Resending is therefore always safe.
- Size per line, measured as the line's compact JSON: at most **256 KiB**, or **2 MiB** for `session_end` in `/log`.
- A line that is too large, or has no `id` or `kind` in `/log`, is returned in `rejected` with its `id` and a `reason`, and the rest of the batch is stored. Log the rejected lines and do not resend them.
- A batch body over 4 MiB is refused whole (`413`). Batches of a few hundred lines are fine (tested: 30 000 lines in batches of 300 stored in 5.2 s).

## 6. Answers: accept, retry or drop

| Answer | Meaning | Agent does |
|---|---|---|
| `200` | accepted (see `duplicates`, `rejected`, `unchanged`, `late` in the body) | remove from its outbox; log `rejected` lines |
| `401` with `ts ... 120 s` | the clock is off | correct by `details.server_unix` and retry after a back-off; never in a tight loop |
| `401` other (`bad signature`, `nonce ...`) | wrong key or a signing bug | log; retry after a back-off (a new nonce each time) |
| `403` | address not in `agent_networks` | log; retry after a long back-off (needs the facility) |
| `400`, `413`, `422` | the request itself is wrong | log and drop; never resend it unchanged |
| `404` on `/reply` | Nucleo does not know that command id | log and drop |
| `404` other | instrument not registered | log; retry after a long back-off |
| `500`, `503`, no answer, timeout | Nucleo or the network failed | keep in the outbox and resend in order, with the same ids |

## 7. Rules the agent must follow

1. **Acknowledge at once**: `ack` a command as soon as it is accepted for execution. A delivered command not acknowledged within `ack_timeout_s` (10 s) is put back in the queue and **delivered again with the same id** (`attempt` + 1).
2. **Never run a command id twice**: keep the ids already received (at least until their `deadline`, also across a restart of the agent) and ignore a command whose id was seen; still `ack` it.
3. **Respect `deadline`** (ISO 8601 UTC): if it has passed before starting, reply `ok: false, error: "deadline passed"` and do not execute.
4. **One reply per command**, with its `id`. Long actions send `events` with `command_id` meanwhile.
5. **Offline queue**: when Nucleo is unreachable, keep replies, events, state and log lines in order and send them when it is back, with their original ids.
6. **Busy or refused** is a reply: `ok: false` with a clear `error` (e.g. `"busy: stage move in progress"`, `"value out of range"`, `"unknown argument"`).
7. **Who asked**: each command carries `by` (the Unix user of the web backend) and `on_behalf_of` (the signed-in MFF user). The agent may show and log them.
8. **Local operator first.** The local operator always may command, with no lease. Remote control commands run only while a remote lease is held and the local operator has not taken control.
9. **Validate everything yourself.** Refuse unknown commands, missing or extra arguments, wrong types, and out-of-range or unsafe values with `ok: false`, and never execute them. Nobody upstream does this: the GUI shows `args[].range` only as help text, and Nucleo checks only that the command name is in the published list. Read commands can come from any user with access to the GUI page; control commands from the holder of the lease.

## 8. Testing

- Status as Nucleo sees it (from nusbf, MUNGE): `GET /api/v1/instruments/<name>`, with fields `online`, `agent`, `last_seen` and `log`.
- A first test: `hello`, then `poll` with `wait: 0` → `{"commands": []}`; then a harmless read-only command sent from the GUI.
- Nucleo logs every message to and from the agent in `<storage root>/.nucleo/instruments/<name>/messages-ddMMyyyy.jsonl` on nusbf, so both sides can be compared when something does not match.
- The C++ library `nucleo-agent` implements all of this (`docs/instrument-apps.md`). The template instrument in `templates/instrument` shows how to use it.
- Reference signer and checks against a running Nucleo: `tests/instruments_smoke.py <url> <name>.key` and `tests/instrument_log_test.py <url> <name>.key store` (the instrument name is taken from the key file's name).
