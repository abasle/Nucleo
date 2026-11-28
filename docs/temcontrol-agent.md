# TemControl agent — what TemControl implements to talk to Nucleo (28/11/2026)

For the TemControl session (Qt 6.8.3 C++, Tundra PC 192.168.1.211). Source of truth: `docs/instruments.md` (API version 1). The cryoEM web GUI sends commands to Nucleo; Nucleo queues them; TemControl, as the **agent** of instrument `temcontrol`, fetches them, runs them on the microscope and sends back acknowledgements, replies, events and state. TemControl only makes **outbound** HTTP requests to Nucleo; nothing connects to the PC.

## 1. Connection

- Base URL: `http://192.168.1.1:8740` (nusbf). Instrument name: `temcontrol`.
- All agent requests: `POST`, JSON body (UTF-8), header `Content-Type: application/json`, plus the signature header (§2).
- Nucleo accepts agent requests only from 192.168.1.0/24.
- Body at most 256 KiB (`413 too_large` above). Images and large data do not go through this channel.

## 2. Signature (decided by the user, 28/11/2026)

```
Authorization: Nucleo-HMAC instrument=temcontrol, ts=<unix seconds>, nonce=<uuid>, sig=<base64>
sig = Base64( HMAC-SHA256( key, METHOD + "\n" + PATH + "\n" + ts + "\n" + nonce + "\n" + hex(SHA-256(body)) ) )
```

- `key`: the bytes obtained by base64-decoding the content of the key file (one line of base64 text). Key file on the PC: **`C:\Users\supervisor\AppData\Roaming\TemControl\nucleo.key`**, readable only by the account TemControl runs as (the facility arranges the copy; the key is never sent by message, never logged, never shown).
- `METHOD`: `POST`. `PATH`: the URL path exactly as sent, without host and query, e.g. `/api/v1/instruments/temcontrol/agent/poll`.
- `hex(SHA-256(body))`: lower-case hex of the **exact bytes** sent as the body. Serialize the JSON once to a `QByteArray`, hash those bytes, send those same bytes.
- `ts`: current Unix time in seconds, decimal. Must be within **±120 s** of nusbf's clock: keep the PC's clock synchronised (Windows Time).
- `nonce`: a new value for **every** request (a UUID); Nucleo refuses a nonce seen in the last 10 minutes.
- `sig`: standard base64 with padding.
- Refused requests: `401 {"error":{"code":"forbidden","message":"bad signature" | "ts missing or more than 120 s from the server clock" | "nonce missing or already used" | ...}}`; `403` for an address outside 192.168.1.0/24.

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
QByteArray ts = QByteArray::number(QDateTime::currentSecsSinceEpoch());
QByteArray nonce = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
QByteArray canonical = "POST\n" + path + "\n" + ts + "\n" + nonce + "\n"
                     + QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
QByteArray sig = QMessageAuthenticationCode::hash(canonical, key, QCryptographicHash::Sha256).toBase64();
req.setRawHeader("Authorization", "Nucleo-HMAC instrument=temcontrol, ts=" + ts + ", nonce=" + nonce + ", sig=" + sig);
req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
manager.post(req, body);
```

## 3. Endpoints (all `POST`, base `/api/v1/instruments/temcontrol/agent`)

| Path | Body | Answer |
|---|---|---|
| `/hello` | `{"agent": "tundra-temcontrol", "version": "<TemControl version>", "commands": [{"name", "description", "args": [{"name", "type", "range"}]}]}` | 200, the instrument status |
| `/poll` | `{"agent": "tundra-temcontrol", "wait": 25}` | 200 `{"commands": [{"id", "command", "args", "deadline", "attempt", "by", "on_behalf_of"}]}` — held up to `wait` s (max 25) when nothing is queued; then `{"commands": []}` |
| `/ack` | `{"ids": ["c-000042"]}` | 200 `{"unknown": [...]}` |
| `/reply` | `{"id": "c-000042", "ok": true, "result": {...}}` or `{"id": "c-000042", "ok": false, "error": "text"}` | 200 `{}`; `{"duplicate": true}` (already recorded); `{"late": true}` (the command had timed out or been cancelled: recorded, status unchanged) |
| `/events` | `{"events": [{"id": "<uuid>", "time": "<ISO 8601 UTC>", "kind": "<name>", "command_id": "<id or empty>", "data": {...}}]}` | 200 `{"added": n, "duplicates": m}` |
| `/state` | `{"time": "<ISO 8601 UTC>", "state": {...full snapshot...}}` | 200 `{}`; `{"unchanged": true}` when identical to the previous snapshot (not stored again) |
| `/log` | `{"events": [{"id": "<uuid>", "time": "<ISO 8601 UTC>", "kind": "<name>", "data": {"session": "<run uuid>", ...}}]}` | 200 `{"added": n, "duplicates": m, "rejected": [{"id", "reason"}]}` |

- `hello`: at start and whenever the command list changes. The list is shown to the GUI and **enforced**: once published, Nucleo refuses (422) any command not in it.
- `poll` is the heartbeat: the agent is "online" while a poll is held or the last request is less than 30 s old. Poll again **at once** after each answer (one poll in flight at a time). Set the HTTP client's transfer timeout above 30 s.
- `args` / `result` / `data` / `state` are free JSON objects (Nucleo relays them as they are).
- `/log` (added 28/11/2026): **log lines and run sessions go here, not to `/events`.** Nucleo stores them per run (one folder per `data.session`, no size or count limit) and they can be read back per instrument and per session; they do not enter the live stream. `/events` is only for live events a GUI follows, such as a command's progress.
  - `data.session`: the run's uuid on every line (letters, digits, `-`, `_`, at most 64 characters).
  - `kind: "session_start"` at start; `kind: "session_end"` with the whole session file as `data` (plus `session`); `kind: "previous_session_unclean"` with `data.previous_session` = the uuid of the run that did not close (Nucleo marks that run unclean).
  - An `id` is stored once, even when it is resent after a restart of TemControl or of Nucleo (counted in `duplicates`). Lines without `id` or `kind` are returned in `rejected` and the rest of the batch is stored: drop the rejected ones, do not resend them.
  - Batches up to 256 KiB per body (your 300 lines / 150 KiB is fine).

## 4. Rules the agent must follow

1. **Acknowledge at once**: `ack` a command as soon as it is accepted for execution. A delivered command not acknowledged within 10 s is put back in the queue and **delivered again with the same id** (`attempt` + 1).
2. **Never run a command id twice**: keep the ids already received (at least until their `deadline`, also across a TemControl restart) and ignore a command whose id was seen; still `ack` it.
3. **Respect `deadline`** (ISO 8601 UTC): if it has passed before starting, reply `ok: false, error: "deadline passed"` and do not execute.
4. **One reply per command**, with its `id`. Long actions send `events` with `command_id` meanwhile (e.g. `kind: "progress"` with `fraction`).
5. **Errors**: a `401` caused by the clock (`ts ... 120 s`) is retried after a back-off (fix the clock), never in a tight loop; a `404` on `/reply` (Nucleo does not know the command id) is logged and dropped like 400/413/422.
6. **Offline queue**: when Nucleo is unreachable, keep replies, events and state in order and send them when it is back, with their original ids (duplicates are dropped by Nucleo, so resending is safe).
7. **Event ids**: every event has a unique `id` (UUID); a resent event keeps its id.
8. **State**: send a full snapshot at start and after every change. Every state that differs from the last one is kept by Nucleo (the last 10 000 stream entries and at most 64 MiB in memory, everything in daily files), so avoid fields that change at every snapshot unless the value itself changed (e.g. a reading time), and keep snapshots small (a few KiB).
9. **Busy / refusal** is a reply: `ok: false` with a clear `error` (e.g. `"busy: stage move in progress"`, `"value out of range"`, `"unknown argument"`).
10. Who asked: each command carries `by` (the Unix user of the web backend) and `on_behalf_of` (the signed-in MFF user); TemControl may show and log them.
11. **Validate everything** (§5): unknown commands, missing or extra arguments, wrong types, out-of-range or unsafe values are refused with a reply `ok: false`; never executed.

## 5. Commands: TemControl chooses them (corrected 28/11/2026 with the cryoEM session)

The cryoEM GUI has **no command, argument or state names built in**. It shows the list TemControl publishes in `hello` (`name`, `description`, `args[{name, type, range}]` as help text) and sends the chosen name with a JSON object of arguments **typed by the user**. With no published list it shows a free text box. It never sends a command by itself (no automatic `get_state` or `abort`), and it shows `state` as raw JSON without reading any field. So TemControl chooses its own command set and state fields.

**Safety: TemControl must validate every command and every argument itself, and refuse unsafe values.** Nobody upstream does it:
- the cryoEM GUI does not check argument types or ranges (`range` is only display text);
- Nucleo checks only that the command name is in the published list; it does not look at the arguments;
- any user with access to the cryoEM page can send commands; there is no control lock.

Shapes the cryoEM GUI reads (keep them):
- `reply`: `{"ok": true, "result": {...}}` or `{"ok": false, "error": "text"}` (an object `{"message": "..."}` is also accepted as `error`).
- `events`: `kind` plus any fields in `data`; the GUI shows `kind` and the rest as JSON.
- `state`: any JSON object.

For reference, Nucleo's simulator (used to test the cryoEM module) offers: `get_state`, `set_magnification {value}`, `set_defocus {um}`, `set_spot_size {value}`, `move_stage {x_um, y_um, z_um, alpha_deg}` (with `progress` events), `column_valves {open}`, `beam_blank {blanked}`, `acquire_image {exposure_s}` (with `exposure` events), `abort`. These are an example only; nothing requires them.

## 6. Testing

- Status as Nucleo sees it (from nusbf, for the facility): `GET /api/v1/instruments/temcontrol` (MUNGE), field `online`, `agent`, `last_seen`.
- A first test: `hello`, then `poll` with `wait: 0` → `{"commands": []}`; then a harmless read-only command sent from the cryoEM GUI.
- Nucleo logs every message to and from the agent (`messages-ddMMyyyy.jsonl` on nusbf), so both sides can be compared when something does not match.
