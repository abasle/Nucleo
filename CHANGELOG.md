# Changelog

Nucleo's versions, for the app sessions and master (design §16 Q4). Each MAJOR or MINOR release is announced to master and the app sessions.

## 0.30.1 (12/12/2026)

Fixed (mff-ai and master, 12/12/2026; `docs/ai-examples.md` §5, §8.1):
- **Every UV drop image goes to `mx/crystallisation/uv-drop-class`**: a hit / no-hit as `Positive Hit` / `Negative Hit` (CrystalEye's names), a detailed class as it is, a score only as values. 0.30.0 sent a UV hit / no-hit to `drop-hit`, mixing the two imaging modes.
- **One example at a time to the bank, at most 5 a second** (each one makes mff-ai re-encode its image on the MFF server). 0.30.0 sent 4 at a time with no gap.
- **Tests:** `tests/training_test.py`, 52 checks (the stand-in intake records how many requests overlap and the gaps between them).

## 0.30.0 (12/12/2026)

Added and changed (mff-ai and crystaleye, 12/12/2026; `docs/ai-examples.md` §5, §8.1):
- **crystal_drop split by its answer:** a hit / no-hit `class` (CrystalEye's MARCO) → `mx/crystallisation/drop-hit` as `Crystals` / `No crystals`; a detailed class (`class`, else `score_label`) → `drop-class`, or `uv-drop-class` for a UV image; a score only → `drop-hit` as values. 0.29.1 sent every crystal_drop record to `drop-class` and did not send `score_label`.
- **The backlog is sent up to 4 at a time**, each answer starting the next. Until 0.29.1, one every 2 s (259 000 examples: 6 days).
- **The queue's limit:** `[ai] example_queue_max` (default 5000). A further example is refused `503 queue_full`; a quick request's answer with `training_writes` or `ai_examples` gets `ai_queue` `{queued, max}`, so a backfill feeds the queue in batches. The store forward stops at a full queue and runs again 60 s later.
- **Tests:** `tests/training_test.py`, 50 checks.

## 0.29.1 (12/12/2026)

Fixed (master and mff-ai, 12/12/2026; `docs/ai-examples.md` §8.1):
- **Task names:** `crystal_drop` goes to `mx/crystallisation/drop-class` (was `drop-score`), and a UV drop image (`imaging` or `light` holding "uv") to `mx/crystallisation/uv-drop-class`. `beam_centring` goes to `cryoem/alignment/centering` (was `beam-centring`). mff-ai confirmed every other name; one task per case, all label kinds in it.
- **acquisition:** only an allowlist of imaging settings per case group (numbers, true/false; short text only for `imaging` and `light`), from the image's meta and the subject. 0.29.0 sent every scalar field and left the anonymising to the bank.
- **Boxes:** a box (or a polygon's bounding box) is at least 1 px wide and high, inside the image; the bank refuses an empty box with the whole example.
- A bank `500` (its tables not made yet) is retried like `503`; no change, now documented. `client_id` was already never sent to the bank; now checked by the test.
- **Tests:** `tests/training_test.py`, 42 checks.

## 0.29.0 (12/12/2026)

Added (the user's order of 12/12/2026, via master; agreed with mff-ai): training examples to mff-ai's training-data bank, instrument → Nucleo → AI (`docs/ai-examples.md`). mff-ai's intake is the only writer of the bank; Nucleo follows its API (AI module 0.1.167).
- **Sources:** an app's or instrument's registration `"ai_source"` (`crystaleye`, `scouteum`, `temcontrol`, `cryoem`), and a service client's `"ai_sources"`. Nucleo sets `source.app` from it, never from the example. `source.version` comes from the example or the app's registered version.
- **Ways in:**
  - agents: signed `…/agent/examples/file`, `submit` and `get`;
  - users and service clients: `POST /ai/examples/files`, `POST /ai/examples`, `GET /ai/examples/{id}`, and `GET /ai/examples/status` (admins; also in `/admin/status`);
  - quick requests: `QuickContext::aiExample` (the answer gets `ai_examples`);
  - jobs: `TaskContext::aiExample` (`ai_examples.jsonl`, queued when the job succeeds; `ai_examples_state.json`).
- **The relay:** every example is queued on disc first (`<root>/.nucleo/ai-examples`), then sent to `<[ai] endpoint>/training/examples` with the AI link's service token.
  - Files go inline up to 8 MiB; larger ones go through `/training/uploads` in chunks.
  - Agents and API callers get the first attempt's outcome, waiting at most 60 s, with mff-ai's whole answer (`bank`: id, session, `stripped`, duplicate).
  - 400, 403 and 409 `conflict` are final. 401 pauses the relay for 10 min. 404, 409 `bad_index`, 503 and network errors are retried from the start (1 min doubling to 30 min; given up after 7 days).
  - `client_id` makes a sender's repeat safe.
  - Only the state and mff-ai's answer are kept (30 days), never the label or the images.
- **Settings:** `[ai] example_max_mb` (1–256, default 256). The relay is on wherever `[ai] endpoint` and `token_file` are set, without the `ai` app registration.
- **Tests:** `tests/ai_examples_test.py` (ctest `ai_examples`, 47 checks) against a stand-in of mff-ai's API, with a test app `examplestest` (quick request `send`, task `export`).

Changed (master's decision of 12/12/2026 on Nucleo's own training store, `docs/ai-examples.md` §8). Breaking for writers of the old store (0.x: a MINOR release):
- **The old store's records are forwarded to the bank**, at start and by `POST /ai/examples/forward-store` (admins), each record once per revision (ledger `store-forward.json` in `<root>/.nucleo/ai-examples`). Each case has its source, area and task (`crystal_drop` → `crystaleye` `mx/crystallisation/drop-score`, the Scouteum cases → `scouteum` `mx/xray/...`, `beam_centring` → `temcontrol` `cryoem/alignment/beam-centring`, the cryo-EM cases → `cryoem` `cryoem/processing/...`). One example per image and label kind: marks as points or boxes in px (polygons as their bounding box), the class, the score as `values`. mff-ai's intake anonymises them.
- **Apps' training writes go only to the bank.** A quick request's `_training_writes` and a job's `training.jsonl` keep their format; Nucleo makes each into examples and queues them. `training_writes` now answers `{result: queued|repeat|skipped|failed, key, examples}`; `training_state.json` is `{bank, lines, queued, results}`. An `update` with no image is completed from the old store's record.
- **The old store is read only and kept as it is.** Reads are unchanged. Every write route (`/training/images`, `/training/images/chunks`, `POST /training/records`, `PATCH`, `validation`, `append`, `complete`, and agents' `training/chunks`, `records`, `append`, `complete`) answers `410 training_moved`. The daily check is gone; `POST /training/check` only rebuilds the index, and removes nothing.
- **Tests:** `tests/training_test.py` rewritten (40 checks): an old store laid out on disk, forwarded to a stand-in intake, its files unchanged, the 410s, quick and job writes to the bank, the relay off.

## 0.28.1 (09/12/2026)

Fixed (found in production at 20:35, the first poll of crystaleye 1.0.71): a watch reads the quick request's answer as a screen answer, `{"ok", "message", "result": {"cursor", "items"}}`, which is what crystaleye-tools' `imagings.completed` answers. 0.28.0 looked for `cursor` at the top and logged `poll_failed` "the answer has no "cursor" string" at every poll. `"ok": false` is a failed poll: `refused: <message>`. `docs/watches.md` §2; `tests/watch_test.py`, 27 checks.

## 0.28.0 (09/12/2026)

Added (the user's order via master, 09/12/2026): watches (`docs/watches.md`). The service polls an app's quick request on a timer and posts each new item once to an MFF route.
- `[watch.<name>]` in `nucleo.conf`: `app`, `quick`, `user`, `key`, `every_s`, `url`, `token_file`, `retry_hours`.
- The first: `crystaleye_imaging`. Every 5 min it calls crystaleye-tools `imagings.completed` (crystaleye 1.0.71) as namlb. Each new completed imaging goes to mff-crystaleye's `/mff-api/crystaleye/internal/imaging-completed` with a Bearer service token (`/etc/nucleo/crystaleye-signal.token`), and mff-crystaleye e-mails the owner.
- Starts from now on the first run. A key is posted once. A refused or unanswered post is retried (30 s doubling to 30 min, for 48 h). 400/413/422 are not retried. The queue survives a restart.
- Every event goes to `<root>/.nucleo/watches/<name>/signals.jsonl` and to the service log. `GET /api/v1/watches` (admins) shows the state.
- `tools/production-config.sh` writes the section (`CRYSTALEYE_SIGNAL_URL`, `WATCH_USER`). `update-production.sh` checks the token file.
- **Tests:** `tests/watch_test.py`, 26 checks.

## 0.27.0 (09/12/2026)

Changed: a refused agent WebSocket is closed with a code and a reason, and logged (master's request after TemControl's first live test of 09/12/2026, where all six connections showed only "closed 1000" and the journal had no line; the request log had `401` "ts … more than 120 s from the server clock" for each). `docs/instruments.md` §9.1, §9.5.
- Every upgrade to `…/agent/ws` is accepted; a refused one is closed at once, before `welcome`: `4007` no such (or a simulated) instrument, `4008` address not in `agent_networks`, `4009` signature refused, the reason ending with `server_unix=<Nucleo's clock>`. Until 0.26.0 these were HTTP 401/403/404 before the upgrade.
- Each refusal is one line in the service log (the journal): `instrument <name> socket from <address> refused: <code> <reason>`, and one in the request log.
- **Tests:** `tests/video_test.py`, 70 checks (bad signature, a clock 296 s slow, simulated and unknown instruments, an address outside `agent_networks`, the log lines).

## 0.26.0 (09/12/2026)

Added: one picture from an instrument agent to the local AI, for Scouteum's AI loop centring (master's request of 09/12/2026, user-approved; shape agreed with Scouteum; `docs/instruments.md` §11.7). A MINOR addition: nothing changes for existing agents.
- **`ai_locate`**: `POST …/agent/ai/locate` or `ai_locate` on the socket, body up to 16 MiB. Nucleo forwards the body as it is to mff-ai's `POST <endpoint>/locate` (mff-ai 0.1.152) with `requestedBy` = the registration's `ai_user` and `instrument`, and answers with mff-ai's answer plus `id` and `times_ms`. mff-ai's refusals come back as `ai_error` (4xx passed on; 401, 403 and 5xx as 502); no answer in 60 s is `502 ai_unreachable`.
- Each call is kept in `…/instruments/<name>/ai/locate/<id>/` (the request without image data, the picture, the answer), with an `ai` stream entry `located`.
- **Tests:** `tests/video_test.py` adds 11 checks (66 in all) against a stub of `/locate`.

## 0.25.0 (08/12/2026)

Added: live video from instrument agents to the local AI (the user's request of 08/12/2026, via master; plan `video-transport-nucleo-08-12-2026.md`, agreed with TemControl and mff-ai; `docs/instruments.md` §9–11). A MINOR addition: nothing is removed or changed for existing agents and controllers.
- **The agent's WebSocket, protocol 1** (§9): `GET …/agent/ws`, signed like every agent request. Every message carries a counter and an HMAC (`"<n> <mac>\n" + payload`), both ways. The HTTP agent requests go over it with the same bodies and answers; commands, lease changes, video profiles and AI results are pushed. Close codes 4001–4007; a new socket replaces the last. The HTTP routes stay as the fallback.
- **Live video** (§10): binary frames (`[L][header JSON][image]`, raw 12/16-bit greyscale or PNG/JPEG/WebP, ≤ 16 MiB) sent with credits, kept in memory only (the last 2 s, ≤ 64 MiB). The profile asks the agent for what is needed now (nothing, the AI's rate, a viewer's rate) and steps down a quality ladder when the agent reports drops (raw → JPEG → half size → half rate) and back up after 30 s. Controllers: `GET …/video/frame` (the newest frame, stretched to 8 bits, sized and encoded per viewer, long-poll) and `GET …/video`. HTTP fallback `POST …/agent/video/frame`. `video` stream entries.
- **AI live sessions** (§11) in mff-ai (ai 0.1.141's routes under `[ai] endpoint`): `ai_open`, `ai_turn` by frame reference (`<seq>`, `"next"` = the first frame after the agent's move, or two frames), `ai_close`; each frame made once to the skill's image size, the frame header's measurements passed on, `ai_result` pushed (or with the poll). Turns may be repeated safely; `turn_busy`, `turn_out_of_order`, `frame_gone`. Sessions end on close, the operator taking control in `loop` mode, 60 s offline, or mff-ai. The images the AI saw, each turn and each answer are kept in `…/instruments/<name>/ai/<session>/`. Nucleo never acts on an answer.
- **Registration fields:** `ai_user` (the account sessions are asked for) and `video: {max_fps, ai_fps}`.
- **Simulator:** synthetic 1024 × 1024 12-bit beam frames, the command `beam_shift`, and an AI loop (`POST …/simulator {"ai": {…}}`) that centres the simulated beam through mff-ai.
- **Tests:** `tests/video_test.py` (ctest `video`, 55 checks), on a private service with a fake of mff-ai's live routes.
- Links Qt WebSockets (bundled with the service in production).

Not built: an AI session is not a Nucleo job and has no SQLite or MariaDB rows (its folder is the record).

## 0.24.0 (04/12/2026)

Changed, screens through a service client (`ui-screens.md` §5.7; found in the CrystalEye end-to-end test with mff-core):
- **Top screen only:** `X-Nucleo-Screen` names the page's top screen, also for requests from widgets of the screens it includes or repeats. Under it, `GET …/screens/{screen}` serves the top screen and every screen it includes or repeats, and the client entry's `"screens"` lists only top screens.
- **403, not 401:** a screen the client entry does not list, or a user outside `screen_users`, is answered `403` (was `401`, which read as a bad token).

Added: a quick request that takes more than 1 s is logged with its time in Nucleo's inputs and in the tools process ("slow quick …").

## 0.23.0 (04/12/2026)

Added to the screens' bindings (format 1, for CrystalEye; edit_var agreed with mff-core):
- **`edit_var`** on an item view with editor columns: the var holds the table's rows with the unsaved edits, for a save step (`ui-screens.md` §4.1). `nucleo-uic` checks it:
  - it is a declared var, not the table's selection var;
  - it is on a widget with `rows` and an editor column;
  - nothing but its table writes it, apart from `{"set": var, "value": null}`.
- **`tooltip`**: a tool tip from data, as an expression or a `${…}` text.
- **`shows` text:** `shows` takes a `${…}` text as well as an expression.
- **Fixed:** the `play` client step was refused as a `step` step.
- **`ui-screens.md` §4.4** now states the answer rule that core 0.1.285 applies:
  - every screen request answers `{ok, message, errors, result, events}`;
  - read paths resolve inside `result`;
  - a 200 without `ok` is a program error.

## 0.22.0 (04/12/2026)

Changed, the instrument lease (`instruments.md` §4.1; asked by mff-temcontrol through master, 03/12/2026, so that MFF's `temcontrol` module is only a relay). **Breaking for controllers:**
- **Renew and release by holder:** `POST /instruments/{name}/lease/renew` and `…/lease/release` with `{"on_behalf_of"}`. The routes with a lease id (`…/lease/{id}/renew`, `…/lease/{id}/release`) are gone.
- **Errors:**
  - another holder → `409 lease_held` (was `403`);
  - renew with no lease → `409 lease_required` (was `404`);
  - release with no lease → `200 {"released": false}`, and a release answers `"released": true`.
- **Control commands** are accepted from the holder's MUNGE user and `on_behalf_of`; `lease_id` is no longer sent.
- **Default lease length:** the registration's `lease_ttl_s` (30–3600 s, default 120; was a fixed 300).

Added: `GET /instruments/{name}/stream?tail=N`, the latest N entries at once.

## 0.21.0 (03/12/2026)

Added: Qt `.ui` screens in MFF, phase 1 (`docs/ui-screens.md`, approved by the user on 03/12/2026).
- **`nucleo-uic`** (Qt Core only) converts a program's `.ui` files into screen descriptions (format 1) and checks their bindings.
  - **Kept:** layouts, includes of promoted widgets that have their own `.ui`, menus, actions, icons from `.qrc`.
  - **Dropped:** all Qt styling.
  - **Refused:** unknown classes, credential-like text unless the widget is `private`, and unbound widgets, Qt default names, bad references and expressions.
- **`nucleo_add_screens()`** builds and installs a program's screens in CMake. `nucleo-uic --test-expressions` runs the shared expression cases (`expressions.json`, grammar 1, installed with the docs).
- **Serving.**
  - Registration `screens_dir`; each screen is checked again when loaded, and one that fails is left out with a warning.
  - `GET /apps/{app}/screens`, `…/screens/{screen}` (ETag, 304) and `…/icons/{file}`; `/health` gives `screens.formats`.
- **Clients with `X-Nucleo-Screen`.**
  - The entry's `"screens"` and `"screen_users": {"group"}`: any facility user of that group, only what the screen's served bindings offer.
  - Logged with the screen.
- **`X-Nucleo-Roles`** (`api.md` §1.2): the user's MFF roles, only from a client with `"roles": true`. Quick requests get `QuickContext::roles` and `rolesKnown`.
- **`POST /apps/{app}/quick`** runs up to 20 quick requests side by side.
- **`GET /apps/{app}/events`**: the app's event stream (long-poll), fed by answers' `events` and by job changes (shown to the job's user).
- **`?max=`** gives JPEG previews on file routes.
- **`nucleo/tools/ScreenAnswer.h`.**
- **Tests:** `tests/screens_test.py`, 73 checks.

## 0.20.0 (02/12/2026)

Added to the training store (asked by mff-ai for the user's crystal-volume plan of 02/12/2026):
- Case `crystal_volume`: Scouteum's rotation views of a mounted crystal, one outline per view, and the volume. Labels `crystal` and `loop`; links `centring` → loop_centring and `collection` → data_collection.
- **Verdicts per image:** `POST …/validation` takes `"images": [{"index", "status", "note"?}]`, with or without the record's own `status`. They are kept in `validation.images` and named in the history line. A reviewer's edit keeps them; a writer's change to the reviewed fields clears them, with the status.
- **Marks in appends:** `POST …/append` takes `"marks"`, by index as images, so an episode sends each view with its outline. The answer adds `mark_count`.
- `training_test.py`: a 3-view episode with 200-point outlines, retries and conflicts, verdicts per view, a redrawn outline, and the writer's re-send (100 checks).

## 0.19.0 (01/12/2026)

Added (asked by master for CryoEM's EPU import tab, cryoem 0.1.79):
- A service client's named quick request may give `?project=<folder>`, one of the on-behalf-of user's projects of that app. It then runs in that project's folder, as a window's picker does. CREMP's `atlases.list` and `collections.list` need it: run by hand with cremp-tools 1.0.837 and no folder, `atlases.list` answers "this request needs a project folder and a job name such as J1". `?job=` stays refused (403); a project that is not that user's answers 404.
- `clients_test.py` checks all three, and that a client reads a finished job's `outputs.json` (`GET …/files/outputs.json`, allowed to service clients as any GET under their apps): 39 checks.

Production:
- `tools/production-config.sh` holds MFF's client lists: `MFF_APPS` (now with cremp `import_epu`, `copy_epu`) and `MFF_QUICK` (now with cremp `atlases.list`, `collections.list`). `update-production.sh` writes them into `clients.json`.

## 0.18.0 (01/12/2026)

Added (the user's order of 01/12/2026, via master: port the old CREMP's 48 projects and 356 jobs into the new CREMP; asked by cremp):
- `nucleo --local --storage DIR --apps DIR adopt --manifest FILE [--dry-run]` (`docs/adopt.md`). Another program's project and job folders become Nucleo projects and jobs. The app's converter writes the manifest; Nucleo writes `project.json`, `job.json`, `params.json`, `outputs.json` (when given), `events.jsonl`, `timing.json` and the SQLite record, and owns the numbering.
  - P and J numbers can be kept, gaps included; `next_project` and `next_job` move past them.
  - Files are copied (`cp -a`), hard-linked or moved, into a hidden folder renamed into place when complete. Names Nucleo writes (`job.json`, `timing.json`, `slurm_script.sh`, …) must be renamed by the manifest.
  - Everything is checked before anything is written. A second run skips what was adopted with the same origin, so a stopped run can be run again.
- `job.json` and `project.json`: `origin` (null for what Nucleo made itself). `job.json`: `rerunnable` (true by default); `false` makes `POST …/rerun` answer `409 not_rerunnable`.
- `tests/adopt_test.py` (41 checks).

## 0.17.1 (01/12/2026)

Fixed (found by mff-core):
- Request bodies stopped at 32 MiB, whatever a route allowed. Qt HTTP Server refuses bodies over its own default of 32 MiB before any route sees them. It answered with a raw, wrong text ("431 Request Header Fields Too Large") or reset the connection, and never gave Nucleo's JSON error.
- This affected `/training` edits over 32 MiB (documented 64 MiB), images over 32 MiB when `max_image_mb` is higher, and quick requests near their 32 MiB.
- The service now sets Qt's limit 1 MiB above its largest route limit. Each route keeps its own limit and answers a JSON `413 too_large`.
- `training_test.py` sends a 40 MiB body (it reaches the route) and one over 64 MiB (JSON 413): 85 checks. Checked against 0.17.0: the 40 MiB body resets the connection.

## 0.17.0 (01/12/2026)

Added (asked by crystaleye):
- `nucleo-gui`: `ConnectionOptions::trainingRoot`, which every window takes as `--training-root <dir>`. A local Nucleo started by a window (`--local`) then has a training store; without it the store is off.
- This adds a field to a public struct of `nucleo-gui`, so windows must be rebuilt against 0.17.0.

Fixed (found by crystaleye):
- A quick request's update-only training write with no record answered `{"result": "skipped"}` without its `"reason": "not_found"`. It is now given, as documented. The same applies to a job's `training_state.json`.

Fixed (found by cremp):
- `/api/v1/training` record writes and edits were limited to the API's general 256 KiB body. A reviewer could not edit most real grid squares: 937 hole boxes with their EPU data come to 289 KiB, and the answer was 413. Records written through a job were not affected.
- The `/training` JSON routes now take bodies up to 64 MiB, and `POST /training/images` takes up to `max_image_mb`.
- Instrument agents keep their 256 KiB body, since episodes grow by `append`.
- `training_test.py` writes and edits a 673 KiB record (1500 marks), for 83 checks.

## 0.16.0 (01/12/2026)

Added: the AI training-data store (the user's request of 01/12/2026, via master; `docs/training-store.md`).
- **Format 1.** Images are stored once, by SHA-256. Each record is a folder with `record.json` (the truth), `events.jsonl`, `history.jsonl` and `revisions/<n>.json`, plus a SQLite index rebuilt from the folders (`POST /training/check`).
- **Records.** Ten cases are built in: crystal drops, loop and X-ray centring, diffraction classes, data collections, four cryo-EM levels, and TEM beam centring. A record holds marks (points, boxes, polygons), a 0–9 score, a class, links (by id, by case and key, or to an outside object), validation (unchecked, validated, edited, rejected), and every revision.
- **A writer's re-send.** A write from the record's writer changes only what differs from what that writer sent last time, so re-importing does not undo a reviewer's edit.
- **The API.** `/api/v1/training`: cases, images (whole, chunked and resumable, previews with 16-bit greyscale stretched from the 2nd to the 98th percentile), records (create, upsert, update; list with filters, get, events, history, revisions), reviewers' edits and validation, and appends to and completion of episodes.
- **Service clients.** A `"training": {"read", "write", "review"}` entry in clients.json. They send `X-Nucleo-Actor`, the person, always percent-decoded.
- **Instrument agents.** Signed `…/agent/training/<op>` routes (cases, chunks, records, append, complete, get) for the cases in the instrument's `training_cases`. Every step of an episode's upload can be repeated safely.
- **Apps.** A registration's `training_cases`.
  - Quick requests return `_training_writes` (`QuickContext::trainingWrite`). Images come from a file root (read as the user) and `${actor}` in keys. They are applied with the table writes, and an update-only write that fails does not block the request.
  - Jobs write `training.jsonl` (`TaskContext::trainingWrite`). It is recorded when the job succeeds, with `training_state.json`.
- **Store off.** With no `[training] root`, `/training` answers `404 training_off`, quick requests still run with their training writes reported `skipped`, and jobs get `{"store": "off"}`.
- **Settings.** `[training] root`, `reviewers` and `max_image_mb` in `nucleo.conf`, and `nucleo --local --training-root DIR`.
- **Image plugins.** JPEG, WebP and TIFF plugins are now in Nucleo's own plugin folder. TIFF is built from Qt's sources with Qt's bundled libtiff, because Qt's binary plugin needs libtiff.so.5, which Debian 13 lacks.
- **Tests.** `tests/training_test.py` (81 checks, including 16-bit greyscale PNG and TIFF previews), with a test app `traintest` (quick request `mark`, task `export`).

Not deployed: production has no `[training]` section, so the store is off there until the user decides.

## 0.15.1 (30/11/2026)

Fixed (security; found while answering mff-doppio):
- A user could read any file the service account can read: `/etc/nucleo/mariadb.secret`, `clients.json`, instrument keys, other users' job files. They made a file of their own job folder (for example `stdout.log`) a link to it, then asked for their job's log, events, progress or files through the API. The service read it as `nucleo` and returned it.
  - Every file the service reads under `<root>/<user>/` now goes through one guard (`openForRead`). It doesn't follow a final symlink. The file actually opened, checked on the open file so nothing can be swapped in between, must be that user's or the service's. Every folder between it and the user's folder must be the user's.
  - Production 0.12.0 and 0.1.0 had the hole. Production has had no Nucleo user but namlb, who has root.
- The files route had a narrow race between its path check and the open. It now checks the opened file.
- The folder of placed projects' copies (`.nucleo/placed`) is created as the user.
- `tst_core` checks the guard; a link made of a job's `stdout.log` is refused through the API (checked on the dev service).

## 0.15.0 (30/11/2026)

Added (asked by mff-core and crystaleye: MX's web form uses CrystalEye's live RockMaker lookups):
- A service client may call the quick requests named in its `clients.json` entry (`"quick": {app: [names]}`), as the on-behalf-of user, never in a project or job folder. Anything else stays 403. `clients_test.py` checks it (36 checks).

## 0.14.0 (30/11/2026)

Added (asked by mff-crystaleye):
- `user_columns` in an app table's declaration: text columns written only as `{"$user": true}` (or null). A literal name is refused, so a task, or a hand-edited `tables.jsonl`, cannot write someone else's name in `scored_by`, `marked_by`, `linked_by_name` and the like.

Docs:
- `app-tables.md` §1: with column-level grants, an upsert (`INSERT … ON DUPLICATE KEY UPDATE`) needs UPDATE on every column it inserts (MariaDB error 1143 otherwise, found by mff-crystaleye). §2: the same table may be declared under several targets, for example a read-only one and a write one.

## 0.13.1 (30/11/2026)

Fixed (asked by cremp):
- `DELETE …/projects/{p}` on a placed project whose folder is gone (`folder_missing`) removes its link, its saved copy and its records at once. Before, it answered 404, so its records could not be removed.

Production:
- `tools/update-production.sh` checks every ELF file under an app's prefix, plugins too. Each RUNPATH entry must be `$ORIGIN`-relative or under `/opt` (cremp found an OpenCV build whose RUNPATH pointed at a missing `/tmp` folder that any user could create). Every library each file loads must be root-only.

## 0.13.0 (30/11/2026)

Added (master's decision of 30/11/2026: CrystalEye's projects and sharing come from the Science module's own code, not a SQL copy; `app-tables.md` §3.3):
- `[service_source.<name>]` (url, token_file 0600, apps): an MFF service route. A quick request's `quick_table_inputs` may read `{"service", "as", "args"}`. Nucleo POSTs `{"user", "app", "quick", "args"}` with the Bearer token and passes `rows` on as `args["table_inputs"][<as>]`; any failure fails the request (`502 table_inputs_failed`). `tst_tables` checks it against a route served by the test.

## 0.12.0 (30/11/2026)

Added (master's request, for CrystalEye's screens; `app-tables.md` §3.2, §4.2):
- **Quick requests read tables:** `quick_table_inputs` in the registration. The service reads before the request runs and passes the rows as `args["table_inputs"][<as or table>]` (`QuickContext::tableInput`).
  - `where` takes `${user}` and `${arg:<name>}`.
  - `"as"` names a read, so a table can be read twice.
  - `"admin_sees_all"` drops `${user}` conditions for Nucleo admins.
  - A client-sent `table_inputs` is dropped. A failed read answers `502 table_inputs_failed`.
- **Quick requests write tables:** `QuickContext::tableUpsert` / `tableUpdate`. The service applies them in one transaction before it answers (`"table_writes": {"rows"}`). A refused write writes nothing (`502 tables_not_recorded`).
- **`{"$user": true}`:** a text value the service fills with the job's or request's user (for mff-crystaleye's `linked_by_name`).

## 0.11.1 (30/11/2026)

Fixed (found by cremp):
- A project placed outside the root whose folder was moved by hand disappeared from the project list, so it could not be selected to re-point it. It is now listed with `"folder_missing": true` and its old `dir`, from a copy of its `project.json` in `<root>/<user>/.nucleo/placed/`.

Production:
- `tools/update-production.sh` upgrades production to the current release, in one script run as root with backups:
  - the table targets `cryoem` and `mx` (`users=namlb`);
  - the MFF service client (a token made once into `/etc/nucleo/mff.token`, and `/etc/nucleo/clients.json`);
  - the sudoers rule and the systemd unit;
  - the apps' registrations, each checked to be root-only;
  - restart and checks.
  
  `--rollback` restores the previous version.

## 0.11.0 (30/11/2026)

Added (asked by cremp; the user's decision of 30/11/2026; `api.md` §6):
- **Projects anywhere** under `[storage] project_parents` (a local Nucleo: anywhere the user can write). A project placed outside the root is its folder there plus a link `<root>/<user>/<folder>`. Project answers give `dir` and `location`.
- **Project operations:**
  - `POST …/projects {"location"}` places a new project.
  - `PATCH …/projects/{p} {"dir"}` re-points a project whose folder was moved by hand.
  - Move (rename, or copy then delete across file systems; also back into the root), copy (a new project with the files and no jobs), archive (`<app>_export.json` + `<folder>.tar.gz` beside it) and delete run in the background as the user, with done/total, through `GET /apps/{app}/operations/{id}`. They are refused while a job of the project is active.
- `nucleo-launch project` does the file work as the user. Job and quick folders may be in a placed project.
- `tests/projects_test.py` (ctest `projects`, 19 checks, with a move to another file system).

Fixed (found by cremp):
- In a user's sbatch template, a set `*_LINE` token now carries its own newline and an unset one gives nothing; `{{COMMAND}}` ends with a newline. CREMP's default template puts these tokens back to back, as its old runner expected. In 0.10.0 they ran together on one line.

## 0.10.0 (30/11/2026)

The user's decisions of 30/11/2026, through master.

Changed:
- **Service clients** now act for the user named by `X-Nucleo-On-Behalf-Of`: the job runs as the Unix account of that name. `clients.json` lists the accounts a client may act for (`"users": [...]`, for now only `namlb`), and any other name is refused. This replaces the single `"user"`. `[table_target] users=` takes the same list.

Added (asked by cremp):
- **Keep the children:** `DELETE …/jobs/{j}?children=keep` removes only that job; its children stay, still name it, and a waiting child stays waiting. A waiting job whose parent is missing now waits instead of failing.
- **The user's own sbatch template:** `execution.script_template`, with tokens `{{JOB_NAME}}`, `{{PARTITION_LINE}}`, `{{CPUS}}`, `{{COMMAND}}` and the rest (`api.md` §5). `{{COMMAND}}`, `{{OUTPUT_LINE}}` and `{{ERROR_LINE}}` are required, and unknown tokens are refused. `POST /apps/{app}/slurm/preview` shows the script.

## 0.9.2 (30/11/2026)

Fixed (found by cremp):
- A cancelled job said `cancelled` before the app-table rows it had committed were applied (about a second later), so a page reloading on the final state could read the old rows. A started job that is cancelled now goes `finishing` (cause `cancel`) while those rows are applied, then `cancelled`, as `app-tables.md` §6 says. A paused one goes `running` first. Transition table: `finishing` → `cancelled` is new. After a restart, a job found in `finishing` for a cancel ends `cancelled`. `tst_tables` checks that the committed row is in the table at the moment the job says `cancelled`.

## 0.9.1 (30/11/2026)

Fixed (found by mff-core):
- Query values kept the escapes of reserved characters (Qt's default `PrettyDecoded`), so `GET /apps/{app}/submit?key=mx%3Afolder%3A12` found nothing. Every query value is now fully decoded. `clients_test.py` checks a key holding `/ + : ` and a space.

## 0.9.0 (30/11/2026)

The user's decision (30/11/2026, through master): MFF submits the scan jobs through Nucleo's web API when a folder is added or Rescan is pressed; Nucleo does not watch the folder tables.

Added:
- Service clients (`docs/api.md` §1.1). Each entry in `clients.json` (mode 0600) has a token bound to one Unix account (`user`, a setting the client never chooses), the apps and tasks it may submit, optional source `networks`, and its project name.
  - Requests send `Authorization: Bearer` and `X-Nucleo-On-Behalf-Of` (the MFF user, recorded in `job.json` `submitted_by.on_behalf_of` and in the request log).
  - A service client may only read, submit and cancel in its apps, and is never an admin.
  - `nucleo --local --clients FILE` takes service clients too.
- `POST /apps/{app}/submit` (`docs/api.md` §3): create and submit in one call, in the client's own project. A `key` (e.g. `mx:folder:12`) gives back the job still waiting, queued or running instead of a second one. `GET /apps/{app}/submit?key=` finds the jobs of a key.
- `[table_target.<name>] users=`: only those Unix users' jobs may read or write through the target.
- `tests/clients_test.py` (ctest `clients`, 26 checks).

Removed:
- The folder watch of 0.7.0 (`folder_watch`, `[folder_watch.<app>]`, `max_running`). The `after` condition stays.
- `X-Nucleo-User` with a service token: the token's account is in `clients.json`.

Fixed:
- Applying `tables.jsonl` crashed the service when the job's target was not configured or not allowed (0.6.0 to 0.8.0): an empty session was rolled back. Now the job fails with the reason. `tst_tables` checks it.

## 0.8.0 (30/11/2026)

Added (asked by cremp; `docs/app-tables.md`):
- `TaskContext::readTableNow(table, columns, where, f, &error)`: a fresh read while the task runs. The service answers within about a second; the call returns false when the read fails or times out, never an empty answer. For CREMP's rule that excluded places are read again before every piece of disc work.
- `where` conditions `in_table` / `not_in_table`: a sub-select on another readable table of the same target.
- `[folder_watch.<app>] max_running`: scans of an app at once (CREMP: one).

## 0.7.0 (30/11/2026)

Added (the user's decision through master: scans are started by Nucleo, never by MFF; `docs/app-tables.md` §8):
- Folder watch. A registration's `folder_watch` names the folder table, the scan task and its folder-id parameter, the path column, which folders count (`where`) and when one is due (`due`, any of). Nucleo's `[folder_watch.<app>]` switches it on: the Unix user the scans run as, the project, `interval_s`, `retry_after_s`, and `nightly` (off, or HH:MM).
- Every interval the service reads the folder table and submits a scan job for each due folder, one running scan at a time per file server (the host of an NFS or CIFS mount, from the mount table) across all watchers. A failed scan waits `retry_after_s`. The state is in `<root>/.nucleo/watch/<app>.json`; `GET /admin/status` shows it under `folder_watch`.
- The `where` condition `{"after": "<column>"}`: set, and later than that column (or that column not set).
- `tst_tables`: two folders on one file server scanned one after the other, a rescan request, and a rescan of every folder (13 checks).

## 0.6.0 (30/11/2026)

Added (master's request, for guida-mx's mff-mx raw-data tables and CREMP's mff_module_cryoem tables; `docs/app-tables.md`):
- App tables in a database target. Nucleo's configuration names the targets (`[table_target.<name>]`: a login file, 0600 and readable by the service account only, and the apps allowed). A registration declares its tables in `app_tables`: columns and types, natural key, `id`, `insert_only`, `update_columns`, `read`/`write`, and hashed keys (`UNHEX(SHA2(CONCAT(… CHAR(0) …), 256))`, computed by Nucleo so lookups use the unique index). Tools still never open a database.
- Reads before the start: `table_inputs` in a task JSON. The service writes `table_input_<name>.jsonl` (all or nothing, `[tables] input_max_mb`); placeholders `${user}`, `${project}`, `${job}`, `${param:<id>}`. A failed read fails the job (`table_inputs_failed`) before it starts.
- Writes: `TaskContext::tableUpsert`, `tableUpdate`, `tableCommit`, `ref(table, key)` (the id of a row by its natural key, nested at any depth, `null` allowed) and `now()`. The service applies `tables.jsonl` up to each commit point while the job runs (one transaction per commit group, batched upserts), and the rest when it ends: everything for a job that succeeded; only what was committed for one that failed or was cancelled. A refused batch fails the job (`tables_not_recorded`). `where` takes `ne/lt/le/gt/ge/in/not_in/is_null`; lists over 500 values go through a temporary table. Progress is in `tables_state.json`.
- `nucleo --local --table-targets FILE`, and `ConnectionOptions::tableTargets` / `--table-targets` for windows: test against your own scratch database.
- `tests/tst_tables.cpp`: a scratch database shaped like mff-mx's contract; 11 checks. Measured: 100,000 file rows with nested `$ref`s applied in 8.9 s.

Removed:
- `TaskContext::addTableRow` and `table_<name>.jsonl` (they were never recorded): use `tableUpsert`.

## 0.5.2 (30/11/2026)

Fixed (found by TemControl building on Windows, MSVC 19.51, Qt 6.8.3):
- Template instrument `chillerd`: the one-server-per-user check now runs before the log opens. A refused second start used to replace the running server's session marker with its own, log a false `previous_session_unclean`, and delete the marker on exit, so a later crash of the running server went unreported.
- `tst_chiller`: the run that is killed is now reached through a new client. The old client could still count itself connected to the run that had just quit, so the kill could come before the new run had written its marker (on Linux this was seen once the check above added a probe; it is the likely cause of the Windows failure, not yet confirmed there). The test keeps its folder when it fails and prints its path, the marker and the log kinds; it also checks that a refused second start leaves the marker and the log alone.

## 0.5.1 (30/11/2026)

Fixed (asked by cremp: the old preferences hold the facility logo as base64, and the report job gets it as a parameter):
- Requests under `/apps/...` take bodies up to 8 MiB (was 256 KiB): preferences, job parameters, projects. Quick requests stay at 32 MiB; instrument routes stay at 256 KiB. Checked: preferences of 3 MiB stored and 9 MiB refused (example self-test); a job with a 3 MiB parameter (the demo task's new optional `note`) succeeded with all three records agreeing (check-and-repair: 0 issues).

## 0.5.0 (29/11/2026)

Added (asked by cremp for the exact copy of the old window):
- I/O of every job: `nucleo-run` (as the job's user, local and SLURM) samples `/proc/<pid>/io` of the program and everything it started every second and writes `io.json` every 5 s and at the end (bytes read and written, rates, peak rates); `resources.json` and the resource records get it as `io`.
- `execution.nodelist` pins a SLURM job to nodes (`#SBATCH --nodelist`); the old run mode `slurm:<node>:<partition>` is `{"mode":"slurm","partition":…,"nodelist":…}`.
- `DELETE .../jobs/{j}?children=delete` deletes the job and every job below it (none may be active); without it, a job with children still answers `409 has_children`.

Fixed:
- Building through `/home/linuxhomes/software/nucleo/current`: `find_package` now resolves the link, so a build names the exact version (paths and RPATH) and keeps working when `current` moves to a newer version. A build folder configured through `current` before 0.5.0 needs `cmake` configure run once more (found by guida-mx and crystaleye).
- A window ended by SIGTERM or a crash no longer leaves its `nucleo --local` running (found by crystaleye).

## 0.4.0 (29/11/2026)

Changed (asked by cremp for the old CREMP window, and by master for `nucleo --local`):
- A draft may be incomplete: `POST .../jobs` without `"submit": true` and `PATCH` of a draft accept missing required parameters (types, ranges and options are still checked). They are required at submit: `POST .../submit` (or creating with `"submit": true`) answers `400 invalid_params` with the list.
- Projects keep the app's own fields: `"info": {...}` (any JSON object up to 64 KiB) on `POST /apps/{app}/projects` and `PATCH .../projects/{p}`, returned with the project (CREMP's owner name and notes).
- A local Nucleo (`nucleo --local`) does not use MariaDB: its records are `job.json` and SQLite, said in one INFO line at start; no warning. (MariaDB has the service's account only; design §16 Q7 notes what is not built.)

Breaking: none for code; a client that relied on `400` for an incomplete draft gets it at submit now.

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
