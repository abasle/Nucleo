# TemControl agent — TemControl's values (28/11/2026)

For the TemControl session (Qt 6.8.3 C++, Tundra PC 192.168.1.211). **The agent API is the same for every instrument and is in `docs/instrument-agent.md`** (signature, endpoints, sizes, answers, rules). This page gives only TemControl's values.

## 1. Values

| | |
|---|---|
| Instrument name | `temcontrol` |
| Base URL | `http://192.168.1.1:8740` (nusbf) |
| Agent paths | `/api/v1/instruments/temcontrol/agent/{hello,poll,ack,reply,events,state,log,goodbye}` |
| Agent id (in `hello`/`poll`) | `tundra-temcontrol` |
| Key file on the PC | `C:\Users\supervisor\AppData\Roaming\TemControl\nucleo.key` (readable only by TemControl's account) |
| Key on nusbf | `/etc/nucleo/instruments/temcontrol.key` (root:nucleo 0640) |
| Registration on nusbf | `/etc/nucleo/instruments/temcontrol.json` |
| Data on nusbf | `/home/local/nusbf/MFF-core/nucleo/.nucleo/instruments/temcontrol/` (stream, messages, `log/sessions/<session>/`) |
| Simulator for the cryoEM GUI | `temcontrol-sim` (built into Nucleo, `docs/instruments.md` §8) |

Remote control lease (28/11/2026, user's decision): publish `get_state` with `"control": false`, or it is a control command that needs a lease. Report local control with `POST /agent/lease` (`docs/instrument-agent.md` §4).

Added on 28/11/2026 at TemControl's request (`docs/instrument-agent.md`):
- `POST /agent/goodbye {"session"}` on close, after `session_end`: Nucleo shows TemControl offline at once.
- Every `401` gives Nucleo's clock in `error.details` (`server_time`, `server_unix`, `max_skew_s`: 120).
- `/log` and `/events` take bodies up to 4 MiB. Each line may be up to 256 KiB, or 2 MiB for `session_end`. A larger line is listed in `rejected` with its id, and the rest of the batch is stored. TemControl's batches (300 lines / 150 KiB) are fine.

## 2. Commands: TemControl chooses them (corrected 28/11/2026 with the cryoEM session)

The cryoEM GUI has **no command, argument or state names built in**. It shows the list TemControl publishes in `hello` (`name`, `description`, `args[{name, type, range}]` as help text) and sends the chosen name with a JSON object of arguments **typed by the user**. With no published list it shows a free text box. It never sends a command by itself (no automatic `get_state` or `abort`), and it shows `state` as raw JSON without reading any field. So TemControl chooses its own command set and state fields.

**Safety: TemControl must validate every command and every argument itself, and refuse unsafe values.** Nobody upstream does it:
- the cryoEM GUI does not check argument types or ranges (`range` is only display text);
- Nucleo checks only that the command name is in the published list; it does not look at the arguments;
- read commands (published with `"control": false`) can come from any user with access to the cryoEM page; every other command only from the holder of the remote control lease, and never while the local operator has control (`docs/instruments.md` §4.1).

Shapes the cryoEM GUI reads (keep them):
- `reply`: `{"ok": true, "result": {...}}` or `{"ok": false, "error": "text"}` (an object `{"message": "..."}` is also accepted as `error`).
- `events`: `kind` plus any fields in `data`; the GUI shows `kind` and the rest as JSON.
- `state`: any JSON object.

For reference, Nucleo's simulator (used to test the cryoEM module) offers: `get_state`, `set_magnification {value}`, `set_defocus {um}`, `set_spot_size {value}`, `move_stage {x_um, y_um, z_um, alpha_deg}` (with `progress` events), `column_valves {open}`, `beam_blank {blanked}`, `acquire_image {exposure_s}` (with `exposure` events), `abort`. These are an example only; nothing requires them.

