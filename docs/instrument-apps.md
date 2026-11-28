# Instrument programs on Nucleo: nucleo-agent, nucleo-app and the template (28/11/2026)

Step 1 of the five-program plan, approved by the user on 28/11/2026, with the user's defaults:
- the libraries need only Qt ≥ 6.8 and C++17, and build on Linux and on Windows/MSVC (the instrument PCs run Qt 6.8.3);
- an instrument's server starts when the PC's account signs in and keeps running when the window closes;
- the local operator always comes first, and remote control (web or AI, through Nucleo) is a lease the local operator can take back;
- a simulated backend only where tests or the template need one;
- no confirmation dialogs;
- Nucleo is the only way in from the network, and instrument PCs open no ports.

Wire protocols: `docs/instrument-agent.md` (agent ⇄ Nucleo) and `docs/instruments.md` (controllers ⇄ Nucleo, the lease in §4.1). This page covers the C++ side.

## 1. Pieces

| Piece | Where | What |
|---|---|---|
| `nucleo-agent` (`Nucleo::Agent`) | `src/agent` | The instrument side of the Nucleo channel: hello, long poll, ack and reply, live events, state, log lines, local control (lease) and goodbye; HMAC signing with the clock offset taken from a 401; the ordered outbox and the handled command ids kept on disk. |
| `nucleo-app` (`Nucleo::App`) | `src/app` | The program skeleton: local link (server and client), command registry with argument checks, typed state with read times, JSON log with sessions, runtime configuration, and devices (Backend → Router → SafetyPolicy allow-list, worker thread per device, core-side polling). |
| Template | `templates/instrument` | A minimal instrument, a simulated chiller, showing the layout of §2. |

Both libraries are static (no export macros on Windows), depend only on Qt Core and Network, and include nothing from the rest of Nucleo.

## 2. Layout of an instrument program (the template)

One top-level CMake project, one build, one Qt Creator project:

| Target | Kind | Role |
|---|---|---|
| `<app>_devices` (`src/devices`) | static library | One **Backend** per device (§9), and its reviewed allow-list (`allowlist.json`, built in as a resource). The simulator is here. |
| `<app>_core` (`src/core`) | static library | Everything the program does, with no window and no network: the device on its worker thread, state, commands, local operator control. |
| `<app>d` (`src/server`) | program (no window) | **The server.** Started when the PC's account signs in; it keeps running when the window closes. Owns the devices, answers the local link, and is the instrument's agent in Nucleo when configured. |
| `<app>ctl` (`src/cli`) | program | Command-line client of the server (`<app>ctl [--start] <command> name=value ...`, `watch`). |
| `<app>` (`src/gui`) | program (window) | **A client only.** It holds no device and no Nucleo link, and starts `<app>d` from its own folder when nothing answers. |
| `tests/` | ctest | The core with the simulated device; the server and the CLI as programs. |

All the programs build into one `bin/` folder, so "next to this program" holds in the build as when installed.

## 3. Configuration (`AppConfig`)

- **One JSON file per program**, found at run time:
  1. `--config FILE`;
  2. the environment variable `<APP>_CONFIG`;
  3. `<AppConfigLocation>/<app>.json`.
- No path is fixed at compile time. Relative paths in the file are relative to the file's folder.
- Top-level sections are declared by the program, and an unknown section is refused.
- The template's sections:
  - `data_dir` (default `<AppDataLocation>`);
  - `device`;
  - `nucleo`: the agent, see §8. Without it, there is no link;
  - `log`.
- Example: `templates/instrument/config/chiller.json.example`.

## 4. Local link (`LocalServer`, `LocalClient`)

- **Transport:** QLocalServer/QLocalSocket named `<app>-<user>`, with `UserAccessOption`: only the user who started the server can connect (a Unix socket's mode, or a Windows pipe's ACL). It is local only and opens no network port.
- **Messages:** one JSON object per line.
  - Request `{"v": 1, "id", "cmd", "args"}`.
  - Answer `{"v": 1, "id", "ok": true, "result"}` or `{"v": 1, "id", "ok": false, "error": {"code", "message"}}`.
  - The server pushes events to every client: `{"v": 1, "event", "data"}`.
  - A line is at most 4 MiB.
- **One server** per app and user: a second one is refused, and a socket left by a crashed server is removed.
- `LocalClient::connectToServer(app, timeout, &error, program, args)` starts the server **detached** when nothing answers, then waits for it. `callSync` is for command-line tools.
- **Template server commands, local only:**
  - `status`: link, lease, local control, session, queue, clock offset;
  - `commands`;
  - `link {on}`;
  - `quit`;
  - plus every registry command.

## 5. Commands (`CommandRegistry`)

- **A command:**
  - `{name, description, args: [{name, type: int|number|bool|string|object|array, required, min, max, choices, maxLength}], control, remote}`;
  - a handler that answers exactly once.
- **Every check is in the program:**
  - an unknown command, or an unknown, missing or wrongly typed argument, is refused;
  - so is a value out of range or not in `choices`.
  Nobody upstream checks arguments.
- **`remote`:** offered through Nucleo. `published()` is the list sent in hello, with `control` and a `range` text per argument.
- **`control`:** the command changes the instrument. A **remote** control command runs only while a remote lease is held **and** the local operator has not taken control (`setRemoteControlAllowed`). A **local** command always runs: the local operator comes first.
- **Local operator control** (`take_control` and `release_control` in the template) is a local-only command. Taking it:
  - tells Nucleo (`Agent::setLocalControl`), which revokes the lease and refuses remote control;
  - makes the agent refuse any remote control command that still reaches it.

## 6. State (`StateStore`)

- **Typed values** with the time each was read, keyed `<device>.<field>`.
- **Stale values:** a value not read again within its stale time, or explicitly unknown (a read that failed), reads as `null`, with `stale: true`.
- **Two views:**
  - `snapshot()` (for Nucleo) has `{value, since, stale}`, with no read times. A value read again unchanged doesn't change the snapshot, and Nucleo stores every snapshot that differs.
  - `detailed()` (for local clients) also has `read`.
- `changed(key)` is emitted only for a real change.

## 7. Log (`JsonLog`)

- **Format:** one JSON object per line in `<dir>/<app>-ddMMyyyy.jsonl`: `{time (UTC), level, kind, session, data}`.
- **Sessions:**
  - every run is a session: `session_start` at open (version, host, pid), `session_end` at close;
  - a marker file `<app>.session` that is still there at the next start is reported as `previous_session_unclean`.
- **Sinks** receive the lines too, each with its own minimum level and excluded kind prefixes. The template forwards info and above to Nucleo, except:
  - the agent's own `nucleo_*` lines and `link` (no feedback loop);
  - the session lines, which the server sends itself;
  - the kinds listed in `nucleo.log_exclude`.
- `captureQtMessages()` routes qDebug/qWarning into the log.

## 8. The agent (`nucleo::agent::Agent`)

Configuration (the `nucleo` section; unknown fields are refused):

```json
{"nucleo_url": "http://192.168.1.1:8740", "instrument": "<name>", "agent_id": "<pc>", "key_file": "nucleo.key",
 "state_dir": "<data_dir>/nucleo", "poll_wait_s": 25, "request_timeout_ms": 15000, "log_batch_lines": 300,
 "log_batch_bytes": 153600, "log_flush_ms": 3000, "max_queued_lines": 50000, "state_min_interval_ms": 5000,
 "state_idle_interval_ms": 60000, "max_state_bytes": 204800}
```

The template adds `link_at_start` (default **false**: the link is off at every start until switched on) and `log_exclude`.

Behaviour (generalised from TemControl's nucleoagent, with its pitfalls avoided):
- **Requests:**
  - signed per `docs/instrument-agent.md` §3: the body is serialised once, and the same bytes are hashed, signed and sent;
  - no proxy (`QNetworkProxy::NoProxy`);
  - per-request transfer timeouts, the poll's being `wait` + 10 s.
- **Clock:** on a 401 the offset is taken from `error.details.server_unix` when it differs by more than 2 s, and the request is retried after 5 s (30 s otherwise). It is never retried in a tight loop.
- **Outbox** (`<state_dir>/outbox.json`, saved atomically 10 s after a change and at shutdown):
  - strictly in order, one request in flight, and item 0 is never changed while in flight;
  - log lines are batched (300 lines or 150 KiB) every 3 s;
  - `state` and `lease` hold one unsent item each, a newer one replacing it in place; both are dropped at load (the program sends fresh ones);
  - beyond `max_queued_lines`, the oldest whole log batches are dropped and logged.
- **Answers:**
  - 2xx: removed (`rejected` lines logged);
  - 401: kept, with the clock rule above;
  - 408, 429, 503: kept, retried after `Retry-After` (or 10 s);
  - 404 on a reply: dropped;
  - 403 or 404 otherwise: kept, retried after 60 s;
  - other 4xx: dropped and logged, so one bad item never blocks the queue;
  - 5xx or unreachable: kept, retried after 5 s.
  - A poll whose kept-alive connection the server had closed is retried at once (once).
- **Commands:**
  - every delivered id is acknowledged at once, including a repeat;
  - ids are kept in `<state_dir>/handled.json` until deadline + 1 h (24 h without a deadline), and a repeat is not run again;
  - a passed deadline gets the reply `deadline passed`;
  - a control command while the local operator has control gets `local operator has control`;
  - everything else goes to the handler: the registry, from the server.
- **State:** sent when it differs from the last one sent, at most once per `state_min_interval_ms`, again after `state_idle_interval_ms`, and never over `max_state_bytes`.
- **Lease:** poll answers carry `{remote, local}`, and `leaseChanged` fires when it changes. `setLocalControl(taken, by)` reports the local operator.
- **Shutdown** (`shutdown(maxMs)`):
  - everything is persisted first;
  - the held poll is abandoned so that no new command arrives;
  - the outbox is sent for up to 60% of the time;
  - then `goodbye {session}` goes with what is left.
  It never blocks longer than `maxMs`.
- **Diagnostics** go to the `message(level, kind, data)` signal (kinds `nucleo_*`). The key is never logged, only its byte count.
- **Test aid:** the environment variable `NUCLEO_AGENT_CLOCK_SKEW_S` makes the agent's clock that many seconds wrong, to test the 401 correction.

## 9. Devices: Backend → Router → SafetyPolicy (`Devices.h`, `Worker`)

Generalised from TemControl's pattern (28/11/2026). Every action on hardware is a request to a Backend, checked by an allow-list, and run on that device's own thread with a timeout. GUI, server and Nucleo commands all pass the same checks. Out-of-process bridges (such as TemControl's loading station) are Backends too.

- **Request and response.**
  - `DeviceRequest {op: read|write|call, target: "Chiller.Setpoint", value (write), args (call)}`.
  - `DeviceResponse {ok, value, code, message, source}`. `source` ("simulated", "com", …) means a simulated value can never pass as a real one.
  - Codes are stable: `unknown_target`, `wrong_kind`, `bad_value`, `bad_argument`, `not_allowed_now`, `too_soon`, `not_connected`, `stuck`, `timeout`, `device_error`, `not_implemented`.
- **Backend.**
  - `source()`, `open(&error)`, and `execute(request)`, which is synchronous and may block.
  - It is created by a factory **on its worker thread**, used there, and destroyed there (a COM apartment, a serial port). The destructor closes the device.
  - Errors are failure responses; an exception becomes `device_error`.
- **SafetyPolicy** is the allow-list, one reviewed JSON file per backend, and everything not listed is refused. Each entry has:
  - `target` and `kind` (read, write, call);
  - for a write, a `value` spec (type, min, max, choices);
  - for a call, `args` specs;
  - `min_interval_ms`, a rate limit;
  - `when`, the interlocks: a StateStore key that must equal a value or lie between min and max. An unknown or stale value never satisfies a condition.
  A refusal never reaches the backend. Unknown fields in the file are refused.
- **DeviceRouter**, one per backend:
  - it owns the backend's `Worker` thread and the policy, and gives every request a timeout;
  - while a call is stuck (it cannot be cancelled), every request is refused at once with `stuck`; when the call returns, the router recovers, so no restart is needed;
  - `reopen()` closes and opens the backend again on the same thread;
  - the backend is destroyed on its own thread, and the jobs already queued run before the thread stops.
- **Poller:** reads targets regularly into the StateStore in the core, never in a window. A failed or timed-out read makes the value unknown at once, and a read is skipped while the previous one is pending.
- **Worker:**
  - one thread, with jobs run one at a time in order and answers coming back on the owner's thread;
  - on a timeout it answers with an error at once, emits `stuck`, drops the late result, and emits `recovered` when the call returns;
  - the destructor runs the queued jobs and waits 3 s in all; a driver that never returns is left behind.
- **The template:**
  - `SimulatedChiller` is the Backend, and `allowlist.json` lists 7 entries, with the interlock "Chiller.Start only when chiller.temperature_c ≤ 35";
  - the core polls three reads every `poll_ms`, and a value not read for 5 polls goes stale;
  - commands map to device requests, and a refusal answers `"<code>: <message>"`;
  - the local command `allowlist` shows the list.

## 10. A new instrument from the template

1. Copy `templates/instrument` to the new repository. Rename `chiller` (files, targets, `app` names, the config's `instrument`).
2. Write the real driver as a Backend (one per device, or per subsystem that can block on its own). List every target it may read, write or call in its `allowlist.json`, with ranges, rate limits and interlocks, and have the list reviewed. Keep the simulator only if tests need it.
3. Put the program's state and commands in `<app>_core`. Mark read commands `control: false`, and set `remote: true` only on what may come from Nucleo.
4. Register the instrument in Nucleo: `<name>.json` and `<name>.key` in `/etc/nucleo/instruments` (`docs/instruments.md` §1). Copy the key to the PC, readable only by the program's account.
5. Start `<app>d` at sign-in:
   - Windows: Task Scheduler, "At log on" of that account, or a shortcut in `shell:startup`;
   - Linux: a `systemd --user` unit or an XDG autostart entry.
   Not yet tried on the instrument PCs.

## 11. Building

- **Inside Nucleo (Linux):** the normal build includes the libraries, their tests and the template (`NUCLEO_BUILD_TEMPLATE=ON`).
- **Instrument libraries only** (Windows, or a PC without the service):
  ```
  cmake -S Nucleo -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DNUCLEO_BUILD_SERVICE=OFF -DCMAKE_PREFIX_PATH=<Qt 6.8+>
  cmake --build build && ctest --test-dir build && cmake --install build --prefix <prefix>
  ```
  `NUCLEO_BUILD_SERVICE` defaults to OFF on Windows. It needs Qt Core, Network, Widgets (template window) and Test only.
- **The template on its own:** `cmake -S templates/instrument -B build -DCMAKE_PREFIX_PATH="<Qt>;<Nucleo prefix>"`. It finds `Nucleo 0.1` with `find_package`.

## 12. Tests (28/11/2026, Linux, Qt 6.11.1)

- `tst_agent` (8): the signature test vector, the key file, outbox order/coalescing/persistence/limits, handled ids across a restart, configuration.
- `tst_app` (9): registry checks (local and remote, control while not allowed), stale state, the local link round trip and a refused second server, JSON log sessions and an unclean run, configuration lookup, worker timeout and recovery. The devices test covers:
  - every refusal code: unknown target, wrong kind, bad value, too soon, interlock unknown or false, bad and unknown argument;
  - a device error;
  - a hanging call: timeout, then `stuck`, then recovery;
  - the poller, including a failed read becoming unknown;
  - the backend created and destroyed on its own thread.
- `tst_chiller` (6):
  - the core with the simulator (lease, local control first, published list);
  - the allow-list interlock (start refused at 38 °C, stop allowed);
  - a hanging device;
  - `chillerd` and `chillerctl` as programs (refusals, second server refused, clean and killed runs).
- `tests/agent_e2e_test.py` (24, against the dev Nucleo): `chillerd` as the agent of dev instrument `chiller`. It covers:
  - the 401 clock correction from a clock 400 s wrong;
  - hello, state, read and control commands through the lease, and the agent's own argument checks;
  - the local operator taking control (lease revoked, 409 local_control);
  - the run's log lines in Nucleo without the link's own lines;
  - the outbox on disk with the link off, delivered after a restart under the first run's session;
  - goodbye, offline 0.2 s after quit.
- The libraries-only build (`NUCLEO_BUILD_SERVICE=OFF`), its install, and the template built on its own against the installed libraries: built, and its test passes.
- **Not tested yet:**
  - Qt 6.8 and Windows/MSVC: there is no complete Qt 6.8 on nusbf, so TemControl will build them;
  - autostart at sign-in;
  - the window beyond starting `chillerd` (checked offscreen).
