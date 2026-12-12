# Training examples to mff-ai's training-data bank (Nucleo 0.29.0; task names and allowlist 0.29.1; drop-hit, pacing and queue limit 0.30.0; UV and one at a time 0.30.1)

**The user's order of 12/12/2026, via master.** mff-ai is building a training-data bank. Its sources are:
- CrystalEye (MX crystallisation);
- Scouteum (MX X-ray);
- TemControl (cryo-EM alignment and centring);
- cryoEM (cryoSPARC processing).

Each example is a lossless raw image, a marked image and a `meta.json`. mff-ai's intake is the **only writer** of the bank (`<root>/<area>/<task>/<uuid>/`; `/home/data/proc_1/training` from AI 0.1.170), and it indexes the bank in MFF. Instrument apps that are not MFF modules reach the intake **through Nucleo**: instrument → Nucleo → AI.

**Agreed with mff-ai on 12/12/2026.** Nucleo follows mff-ai's API as written in its `docs/MFF-Module-AI_training-bank.md` (AI module 0.1.167; draft `docs-new-ai-training-bank.md` in the shared notes).

**Tested:** `tests/ai_examples_test.py` (47 checks) and `tests/training_test.py` (40 checks, §8) against a stand-in of that API. Neither has been run against the real AI module.

## 1. Who does what

| | Nucleo | mff-ai's intake |
|---|---|---|
| The source app | sets `source.app` from the sender's registration, never from the example | allows only its sources (`crystaleye`, `scouteum`, `temcontrol`, `cryoem`) |
| Anonymising | adds nothing identifying, and keeps its own ids (`client_id`, owner) out of the example | drops fields that may name a person, sample, project or place and lists them in `stripped`; refuses a label that breaks its rules; turns `session` into a code |
| Images | passes them unchanged (PNG, TIFF, JPEG or MRC, checked by their first bytes; `marked` PNG or JPEG) | decodes and rewrites every image, so no file metadata is stored |
| Delivery | queues each example on disc, sends it, and retries until mff-ai answers | stores it, or refuses it and writes nothing |
| Kept | the example's state and mff-ai's answer (no label, no image), for 30 days | the example |

## 2. The example

The body is mff-ai's example (`schemaVersion` 1: `area`, `task`, `source`, `instrument`, `date`, `session`, `acquisition`, `label`, `labelledBy`, `autoLabel`, `raw`, `marked`, `blank`), with these differences:
- `source.app` is set by Nucleo. `source.version` is kept from the example, else it is the app's registered version.
- `schemaVersion` is 1 when it is missing.
- `session` is required (1–200 characters): the source's own key of the session. Nucleo passes it on as it is, and mff-ai keys it into `S-<16 hex>`.
- `raw` is required and `marked` is optional. How a file is given depends on the way in (§4). Nucleo sends each file inline as `{data, type}` up to 8 MiB; a larger file goes through `/training/uploads` in chunks of mff-ai's `chunkBytes` (at most 16 MiB).
- `client_id` (optional, 1–100 of `A-Z a-z 0-9 . _ : # / -`) is the sender's own id for the example, and is never sent on. A second submit with the same `client_id` from the same sender answers the first example's state with `"repeat": true` (200).
- Larger than 256 MB per file (`[ai] example_max_mb`, default 256), or more than 1 MiB of JSON without the files: `413`.

Never put a project, sample, user, barcode or path in an example. mff-ai drops such fields from `instrument` and `acquisition` and refuses a label that holds one.

## 3. Who may send

- **Apps** (quick requests, jobs, a user's desktop window): the registration's `"ai_source": "<source app>"`, e.g. CrystalEye's `"ai_source": "crystaleye"`.
- **Instrument agents:** the instrument registration's `"ai_source"`, e.g. `"temcontrol"` or `"scouteum"`.
- **Service clients** (`clients.json`): `"ai_sources": ["crystaleye", …]`, for the apps whose source is listed.
- Nucleo checks only the name's form (`a-z 0-9 -`). mff-ai refuses a source it does not have (`403`).

## 4. The ways in

### 4.1 Instrument agents (signed like every agent request)

| `POST /api/v1/instruments/<name>/agent/examples/…` | Body | Answer |
|---|---|---|
| `file` | the file's bytes (PNG, TIFF, JPEG or MRC) | `201 {file: <sha256>, type, bytes}`. Kept 24 h; an example uses it once. |
| `submit` | the example, with `raw: {"file": <sha256>}` and `marked: {"file": <sha256>}` | §4.4 |
| `get` | `{"id"}` | the state (§5), for this instrument's own examples |

### 4.2 Users (MUNGE) and service clients

| Route | Body | Answer |
|---|---|---|
| `POST /api/v1/ai/examples/files` | the file's bytes | as `file` above |
| `POST /api/v1/ai/examples` | the example with `"app": "<registered app>"`, files as `{"file": <sha256>}` | §4.4 |
| `GET /api/v1/ai/examples/{id}` | | the state, for the caller's own examples (admins see all) |
| `GET /api/v1/ai/examples/status` | | admins: `{enabled, queued, oldest_queued, sending, paused_until?, last_error?, sent_since_start, refused_since_start}`; also in `GET /admin/status` as `ai_examples` |

A service client sends with `X-Nucleo-On-Behalf-Of` as usual, and not for a screen (`X-Nucleo-Screen`: 403).

### 4.3 Apps' quick requests and jobs (nucleo-tools)

- **Quick request:** `QuickContext::aiExample(example)`, with files `{"root", "path"}` (a `file_roots` file, read as the user). The answer gets `"ai_examples"`, one entry per example: `{"result": "queued", "id"}`, `{"result": "repeat", "id"}`, `{"result": "failed", "reason", "code"?, "field"?}` or `{"result": "skipped", "reason": "examples_off"}`. A failed example never blocks the answer.
- **Job:** `TaskContext::aiExample(example)` appends to the job's `ai_examples.jsonl`, with files `{"file": "<path in the job folder>"}` or `{"root", "path"}`. When the job succeeds, the examples are queued and `ai_examples_state.json` records the outcome per line (`lines`, `queued`, `results`). Each example's `client_id` is `job:<run id>#<line>` unless the line gives one.
- These examples are queued, not waited for: the relay sends them within seconds.

### 4.4 The answer to a submit

`201` with the example's state (§5). For agents and API callers Nucleo makes the first attempt at once and answers with its outcome, waiting at most 60 s:
- `"state": "sent"` and `"bank"`: mff-ai's whole answer (`id`, `area`, `task`, `session`, `stripped`, `files`, or `duplicate: true`).
- `"state": "refused"`: mff-ai's `400` or `403`, with `http`, `reason` (mff-ai's `error`) and `code`.
- `"state": "queued"`: not answered yet (mff-ai away or busy, the relay paused, or 60 s passed), with `tries` and `last_error`. Ask `get` later.

Nucleo's own refusals are errors (`{"error": {code, message, details: {field}}}`): `400 bad_request` (session, raw, marked, client_id, source, app), `404 not_found` (a staged file), `403` (no `ai_source`, or a client's `ai_sources`), `413 too_large`, `404 examples_off`.

## 5. The queue and the relay

- **Where:** `<root>/.nucleo/ai-examples/` (mode 0700):
  - `incoming/<sha256>`: staged files, removed when used or after 24 h;
  - `queue/<id>/`: `example.json` (without files), `raw.<ext>`, `marked.<ext>` and `state.json`;
  - `sent/<id>.json` and `refused/<id>.json`: the final state, kept 30 days.
- **State:** `{id, state: queued|sent|refused, source, area, task, queued, tries, next_try?, last_error?, sent?|refused?, http?, bank?, reason?, code?, client_id?}`. `id` is Nucleo's; the bank's id is `bank.id`.
- **Sending:** each example is written to the queue before anything is sent. Nucleo sends **one example at a time, at most 5 a second** (0.30.1, mff-ai and master: each example makes mff-ai re-encode its image on the MFF server, which serves every MFF user). The backlog goes oldest first, each answer starting the next after at least 200 ms (259 000 examples: under a day at most). An agent or API caller that sends one example waits for its first attempt's outcome (at most 60 s) when no other example is due before it; behind a backlog it gets "queued" at once. Until 0.29.1 the backlog went one every 2 s; 0.30.0 sent 4 at a time.
- **The queue's limit** (0.30.0): at most `[ai] example_queue_max` examples (default 5000) wait to be sent. A further example is refused `503 queue_full` (`{queued, max}`), and the sender sends it again later. A quick request whose answer has `training_writes` or `ai_examples` also gets `"ai_queue": {"queued", "max"}`. The store forward (§8.3) stops when the queue is full and runs again 60 s later.
- **Disk:** each queued example holds a copy of its raw (and marked) file until it is sent. 5000 drop images of about 140 KB are about 0.7 GB.
- **A backfill** (many thousands of examples, for example CrystalEye's 259 000 drop images): send them from a quick request in batches (a few hundred per call, as `_training_writes` or `_ai_examples`), and send the next batch when `ai_queue.queued` is well below `max`. Resend those that failed with `queue_full`. Not from a job: a job's lines are all queued when it ends, so a large job fills the queue and the rest fail.
- **mff-ai's answers:**

| mff-ai | Nucleo |
|---|---|
| `201`, or `200` with `duplicate: true` | sent |
| `400`, `403`, `409` with code `conflict` (the id, or this image and label, already in the bank with other content) | refused: final, nothing is written by mff-ai |
| `401` | the relay pauses 10 min (service log warning); the example stays queued |
| `404` (an upload expired after 60 min), `409` with code `bad_index` (a chunk out of order), `503` (the bank's folder cannot be written), `500` (for example the bank's tables not yet made by the AI module's Apply Schema), any other answer or none | tried again from the start after 1 min, doubling to 30 min |
| no delivery in 7 days | refused, "not delivered in 7 days" |

- **The token:** the same `[ai] token_file` as the AI link (the MFF service token for `nucleo`). It is read at each call, never logged and never sent anywhere else.
- **Logs:** each queued, sent and refused example is one line in the service log: id, area/task, source and the bank's id. No label and no image.

## 6. Settings

```ini
[ai]
endpoint=http://127.0.0.1:<port>/api/ai/internal   ; the same as the AI link: examples go to <endpoint>/training/...
token_file=/etc/nucleo/ai.token
allowed_hosts=127.0.0.1
example_max_mb=256                                  ; largest file, 1-256 (mff-ai's limit is 256 MB)
example_queue_max=5000                              ; examples waiting to be sent, 1-1000000 (0.30.0)
```

With no `endpoint` or `token_file`, the relay is off. Then the `/ai/examples` and agent `examples` routes answer `404 examples_off`, and quick requests and jobs record their examples as `skipped` (`examples_off`). The relay does not need the `ai` app registration that AI jobs need.

## 7. Open questions (for the user, via master)

1. **The old training store** (§8): decided by master on 12/12/2026 (forward its records, send new training writes only to the bank, keep the store). Still for the user: when the old store may be deleted. Until then Nucleo deletes nothing in it.
2. **cryoSPARC processing (`cryoem`)** comes from the mff-cryoem module straight to mff-ai, not through Nucleo (mff-ai, 12/12/2026). Should CREMP's jobs also send `cryoem` examples (registration `"ai_source": "cryoem"`) once CREMP is on Nucleo? The old store's cryo-EM cases (atlas, square, hole, micrograph) are sent as `cryoem` `processing/...` (§8.1).
3. **Production:** `[ai] endpoint` and `token_file` are already set for the AI link, so deploying 0.29.0 switches the relay on. Each app (CrystalEye) and instrument (TemControl, Scouteum) then needs its `ai_source` before it can send through §4. An app's `_training_writes` need no `ai_source`: the case decides the source (§8.1).
4. **Retention:** Nucleo keeps sent and refused states 30 days and gives up after 7 days of failed delivery. Are these right?
5. **Settled with mff-ai (12/12/2026):** one task per case with several label kinds; a changed score is a new example; polygons go as their bounding box (the old store keeps the outlines). A `client_id` stays on Nucleo's side: it is never in the body sent to the bank.

## 8. Nucleo's old training store and app training writes (12/12/2026)

Master's decision of 12/12/2026: the old training store (`docs/training-store.md`, Nucleo 0.16.0–0.28.1) forwards its records into the bank; new training records go only to the bank; the old store is kept as it is, and nothing in it is deleted until the user says so.

### 8.1 A record as bank examples (`src/engine/TrainingBank.cpp`)

- **Source, area and task, by case:**

  | Case | `source.app` | `area` | `task` |
  |---|---|---|---|
  | `crystal_drop` | `crystaleye` | `mx` | by the record's answer (0.30.0, mff-ai): **every UV image** (`imaging` or `light` holding "uv", in the image's `meta` or the subject) → `crystallisation/uv-drop-class`: a hit / no-hit as `Positive Hit` / `Negative Hit` (CrystalEye's names), a detailed class as it is, a score only as `values` (0.30.1). A visible image: a hit / no-hit `class` (`hit`, `crystals`, `yes`, `positive hit` / `no_hit`, `no hit`, `no crystals`, `no`, `miss`, `negative hit`; CrystalEye's MARCO) → `crystallisation/drop-hit`, class `Crystals` / `No crystals`; a detailed class (another `class`, else `score_label`: clear, precipitate, needles, crystals, ...) → `crystallisation/drop-class`; a score only → `crystallisation/drop-hit` as `values` |
  | `loop_centring` | `scouteum` | `mx` | `xray/loop-centring` |
  | `xray_centring` | `scouteum` | `mx` | `xray/xray-centring` |
  | `diffraction_class` | `scouteum` | `mx` | `xray/diffraction-class` |
  | `data_collection` | `scouteum` | `mx` | `xray/data-collection` |
  | `crystal_volume` | `scouteum` | `mx` | `xray/crystal-volume` |
  | `cryoem_atlas`, `cryoem_square`, `cryoem_hole`, `cryoem_micrograph` | `cryoem` | `cryoem` | `processing/atlas`, `processing/square`, `processing/hole`, `processing/micrograph` |
  | `beam_centring` | `temcontrol` | `cryoem` | `alignment/centering` |

  The bank registers only each source's prefix; the names below it were confirmed by mff-ai and master on 12/12/2026 (0.29.1). One task per case: its points, boxes, classes and values examples share it, and the bank keeps the kind on each example.
- **One example per image and label kind** (the bank's example is one image with one label):
  - the image's point marks → `points`, its box marks → `boxes`, its polygons → `boxes` (their bounding box); each mark's `label` is the point's or box's `class`;
  - the record's `class` → `classes` (for `crystal_drop`, the class chosen above; its text keeps only letters, digits, space and `_ . + -`, at most 40 characters);
  - the record's `score` → `values: {"score": n}` on each of those, or alone (`values`) when the image has no marks and the record no class;
  - an image with none of these gives no example. A record with no image gives none (`beam_centring` episodes with no frames, `data_collection` without images).
  - Fractions are turned into pixels of the image (`x × width`, `y × height`, to 0.01 px); px marks are kept.
  - A box is at least 1 px wide and high, kept inside the image (0.29.1): the bank refuses an empty box, and the whole example with it.
- **Other fields:**
  - `session`: the subject's `session`; else `barcode/imaging_date` (a plate inspection), or `barcode`; else `mount_id`; else the record's key; else its id. The bank turns it into its own code and never stores it.
  - `date`: the image's `time`, else the record's `time`, else its creation day.
  - `labelledBy`: `person` when the record has a `marked_by` or a reviewer validated or edited it; else `auto`.
  - `instrument`: `{"name": <the writing instrument>}` when there is one.
  - `acquisition` (0.29.1): an allowlist of imaging settings per case group, taken from the image's `meta` and the record's `subject` (keys matched without case, sent in lower case). Values are numbers or true/false; text only for `imaging` and `light`, at most 32 characters of letters, digits, space and `_ . + -`. Nothing else is sent, so a sample or construct name under a neutral key never leaves Nucleo (mff-ai's request: its own anonymising is the second layer).
    - `crystal_drop`: imaging, light, uv, zoom, focus, exposure_ms, exposure_s, exposure, z_slices, slices, binning, inspection, inspection_number, days_since_setup, temperature, temperature_c, temperature_k, wavelength_nm.
    - the Scouteum cases: zoom, light, exposure_ms, exposure_s, exposure, binning, wavelength, wavelength_a, energy_ev, energy_kev, transmission, transmission_percent, beam_size_um, beam_width_um, beam_height_um, flux, oscillation_deg, omega_deg, phi_deg, kappa_deg, chi_deg, detector_distance_mm, resolution_a, temperature, temperature_k.
    - the cryo-EM cases and `beam_centring`: magnification, pixel_size_a, pixel_size_nm, binning, exposure_s, exposure_ms, dose, dose_e_a2, defocus_um, voltage_kv, spot_size, intensity, c2_aperture_um, objective_aperture_um, tilt_deg, frames, temperature, temperature_k.
  - `raw`: the image's stored bytes. A WebP image (which the old store accepted) is sent as PNG, decoded once; the bank takes PNG, TIFF, JPEG and MRC only. No `marked` image: the bank draws the label.

### 8.2 App training writes go to the bank

A quick request's `_training_writes` and a job's `training.jsonl` (`docs/training-store.md` §7) keep their format. Nucleo makes each write into examples (§8.1) and queues them for the bank (§5), as the app's user:

- The images are read as before: `{root, path}` as the user, `{file}` in the job folder, or `{sha256}` from the old store.
- An `update` with no image is completed from the old store's record of that case and key (its images, and its fields that the write does not give). With no such record it is `skipped` `not_found`.
- The order is unchanged: every write is checked and its images read first, then the table writes, then the examples queued. A `create` or `upsert` that fails stops the request (`502 training_not_recorded`, nothing written); an `update` that fails does not.
- `source.app` comes from the case (§8.1), `source.version` from the app's registration. The app needs its `training_cases`, not an `ai_source`.
- The answer's `training_writes`: `[{"result": "queued"|"repeat"|"skipped"|"failed", "key", "examples": [{"image", "kind", "result", "id", "state"}], "reason"?}]`. `id` is the example's id for `GET /api/v1/ai/examples/{id}`.
- A job's `training_state.json`: `{"bank": "on", "lines", "queued", "results": [... with "line"]}`; `{"bank": "off", "reason"}` when the relay is off. A job's examples have `client_id` `job:<run>#<line>/<image>/<kind>`, so a repeat of the same run sends nothing twice.
- With the relay off (§6), the writes are `skipped` `examples_off` and the request still answers.

### 8.3 Forwarding the old store, and the store read only

- **At start**, when both `[training] root` and the relay are on, Nucleo forwards every record not yet forwarded at its revision. `POST /api/v1/ai/examples/forward-store` (admins) runs the same at any time and answers `{records, forwarded, examples, skipped, failed, time}`; `409` while one runs.
  - The ledger is `<root>/.nucleo/ai-examples/store-forward.json`: `{records: {<id>: {revision, examples, notes?}}, last_run}`, outside the store. `GET /api/v1/ai/examples/status` shows `store_forward` (`last_run`, `running`).
  - Each example's `client_id` is `store:<record id>:r<revision>/<image>/<kind>`, its owner `store:forward` (admins read its state).
- **The store is read only.** Its reads are unchanged (`GET /training/records`, `…/<id>`, events, history, revisions, images, cases; agents' `cases` and `get`). Every write answers `410 training_moved`: `POST /training/images`, `/training/images/chunks`, `POST /training/records`, `PATCH /training/records/<id>`, `…/validation`, `…/append`, `…/complete`, and agents' `training/chunks`, `records`, `append`, `complete`. Instruments send examples through `examples/file` and `examples/submit` (§4.1); service clients through `/ai/examples` (§4.2).
- **Nothing is deleted.** The daily check is gone; `POST /training/check` (admins) only rebuilds the index. Until 0.28.1 the check also removed images no record used and unfinished uploads after 24 h.
