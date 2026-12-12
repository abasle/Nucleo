# AI training-data store — format and API (format 1, Nucleo 0.16.0)

> **Read only since Nucleo 0.29.0 (12/12/2026, master's decision).** Training data goes to mff-ai's training-data bank, which is its only writer. This store's records are forwarded to the bank, and apps' `_training_writes` and `training.jsonl` (§7) are sent to the bank instead of here. Every write route below answers `410 training_moved`; reads are unchanged. Nothing in the store is deleted until the user says so: the check (§2.3) only rebuilds the index. See `docs/ai-examples.md` §8. The rest of this page describes the store as it was written until 0.28.1.

**Purpose (the user's request, 01/12/2026, via master).** Human-marked images build up over time so that they can be used for training later. The AI starts with skills only; fine-tuning or a detector comes later, and only if skills are not enough. Nucleo leads the store and owns its format and API.

**Who writes.** Nucleo writes every record. Apps send theirs through this API in three ways:
- a quick request's `_training_writes`;
- a job's `training.jsonl`;
- an instrument agent's signed calls.

Service clients (MFF) do the same through the routes below. mff-ai's pages browse, show, edit and validate the records through the same API.

**Status:** built in Nucleo 0.16.0 (01/12/2026), tested by `tests/training_test.py` (81 checks). It is not deployed: production has no `[training]` section, so the store is off there until the user decides.

## 1. Where it lives

- **Production (proposed):** `/home/local/nusbf/MFF-core/ai-training/`, next to Nucleo's own `nucleo/` folder.
  - It is on the same 67 TB volume (46 TB free on 01/12/2026), in the MFF app's data folder.
  - The folder is owned by `nucleo:nucleo`, mode `0750`. Only Nucleo's service reads and writes it, and everyone else goes through the API.
- **Configuration:** `nucleo.conf`:

  ```ini
  [training]
  root=/home/local/nusbf/MFF-core/ai-training
  reviewers=namlb             ; Unix users who may validate and edit any record (admins may too)
  max_image_mb=64             ; largest image
  ```

  With no `root`, the store is off: every `/training` route answers `404 training_off`.
- **A local Nucleo** (desktop and tests): `nucleo --local ... --training-root DIR`, or a window started with `--local --training-root DIR` (0.17.0). The local user is then the only reviewer. Keep `DIR` outside the storage root.

## 2. Layout on disk

```
<root>/
  format.json                         {"format": 1}
  index.sqlite                        the index (rebuilt from the folders, §2.3)
  images/<aa>/<sha256>.<ext>          every image once, named by the SHA-256 of its bytes (<aa> = first 2 hex digits)
  images/<aa>/<sha256>.json           {sha256, type, width, height, bytes, first_seen, first_by}
  previews/<aa>/<sha256>-<max>.jpg    scaled copies made on request (§4.3)
  incoming/<sha256>.part / .json      chunked uploads in progress (§4.2)
  records/<case>/<yyyy-mm>/<id>/
      record.json                     the record: the truth (§3)
      events.jsonl                    the record's events, appended in order (episodes, §3.4)
      history.jsonl                   one line per change (§3.5)
      revisions/<n>.json              the record as it was at revision n
```

- `<yyyy-mm>` is internal (the month the record was created); nothing shows it to people.
- Identical images are stored once. A record refers to its images by SHA-256, so the same picture can be in several records.

### 2.3 The records and the index

- `record.json` is **the truth**.
  - It is written first, atomically (a temporary file, then a rename).
  - Then come `revisions/<n>.json` and the line in `history.jsonl`.
  - Then the SQLite index.
- If the index is missing or behind, `POST /api/v1/training/check` (admin) rebuilds it from the folders. So does the service at start when `index.sqlite` is missing.
- The same check deletes two kinds of leftover:
  - images that no record uses, 24 h after their upload;
  - chunked uploads left unfinished for 24 h.
- There is no MariaDB copy. Readers go through the API, and the index exists only to make the API fast.

## 3. A record (`record.json`, format 1)

```json
{
  "format": 1,
  "id": "0193b2c4-5e2a-7c1d-9a0b-3f4e5d6c7b8a",
  "case": "crystal_drop",
  "key": "plate123/A1_1/b5_p2_ef.jpg#jsmith",
  "revision": 3,
  "complete": true,
  "source": {"app": "crystaleye", "via": "quick:score.add", "instrument": null},
  "marked_by": "jsmith",
  "time": "2026-12-01T09:12:00Z",
  "created": "2026-12-01T10:02:11Z",
  "updated": "2026-12-01T10:05:40Z",
  "updated_by": "jsmith",
  "subject": {"barcode": "CE00123", "plate_id": 5521, "well_drop_id": 88123, "well": "A1", "drop": 1,
              "batch_id": 991, "profile_id": 2, "imaging": "visible", "imaging_date": "2026-11-30"},
  "images": [{"sha256": "…", "type": "image/jpeg", "width": 1280, "height": 960, "bytes": 412331,
              "role": "drop", "name": "b5_p2_ef.jpg", "time": null, "meta": {}}],
  "marks": [{"image": 0, "kind": "point", "x": 0.312, "y": 0.507, "units": "fraction", "label": "crystal", "number": 1}],
  "score": 7,
  "score_label": "Needles",
  "class": null,
  "data": {},
  "event_count": 0,
  "links": [],
  "validation": {"status": "unchecked", "by": null, "at": null, "note": null}
}
```

| Field | Meaning |
|---|---|
| `id` | made by Nucleo (UUID version 7, so ids sort by creation time) |
| `case` | one of the cases (§3.1); it decides what is allowed in the other fields |
| `key` | the writer's own identity for the record, unique within its case, at most 256 characters. Writing the same case and key again updates the same record (§4.1). Optional: without a key, every write makes a new record. |
| `revision` | 1 at creation, +1 at every change except appends (§3.4) |
| `complete` | `false` while an episode is still being uploaded (§3.4) |
| `source` | filled by Nucleo: the app, how it came (`quick:<name>`, `job:<user>/<project>/<job>`, `client:<name>`, `agent:<instrument>`) and the instrument |
| `marked_by` | the person who marked it, filled by Nucleo (§5) |
| `time` | when the image was taken, if the writer knows (ISO 8601 UTC) |
| `created`, `updated`, `updated_by` | filled by Nucleo |
| `subject` | what the image is of: flat JSON, at most 32 keys, values are strings, numbers, booleans or null. A case may require some keys. |
| `images` | at most 5 000 per record, each at most 16 KiB of `meta`. `role`, `name` and `time` are optional. |
| `marks` | at most 10 000. See §3.2. |
| `score` | a whole number in the case's range, or null. `score_label` is the text of that score at the time, at most 128 characters. |
| `class` | one of the case's classes, or null |
| `data` | free JSON, at most 1 MiB: whatever else the case needs (goniometer angles, results, calibration) |
| `links` | links to other records or to outside objects (§3.3) |
| `validation` | the review status (§3.5) |

### 3.1 Cases (built into Nucleo; a new case is a MINOR release)

`GET /api/v1/training/cases` returns the list in full.

| Case | For | Score | Classes | Mark labels | Subject required | Links (rel → target) |
|---|---|---|---|---|---|---|
| `crystal_drop` | CrystalEye drop images marked by users | 0–9 | — | `crystal` | `barcode`, `drop` | — |
| `loop_centring` | Scouteum: every optical loop centring | — | — | `click`, `centre`, `loop`, `crystal` | — | `best_xray` → xray_centring |
| `xray_centring` | Scouteum: X-ray centring (grid scan) | 0–9 | — | free | — | `optical` → loop_centring |
| `diffraction_class` | screening diffraction images | — | `salt`, `nothing`, `protein` | free | — | `centring` → xray_centring or loop_centring; `collection` → data_collection |
| `data_collection` | a data collection and what it gave | 0–9 | — | free | — | `centring` → xray_centring or loop_centring; `diffraction` → diffraction_class; `result` → outside (guida-MX job) |
| `cryoem_atlas` | atlases (cremp) | 0–9 | — | free | `session` | — |
| `cryoem_square` | grid squares (cremp) | 0–9 | — | free | `session` | `atlas` → cryoem_atlas |
| `cryoem_hole` | holes (later) | 0–9 | — | free | `session` | `square` → cryoem_square |
| `cryoem_micrograph` | micrographs (later) | 0–9 | `good`, `bad`, `empty`, `ice`, `drift`, `other` | free | `session` | `hole` → cryoem_hole; `square` → cryoem_square |
| `beam_centring` | TemControl beam-centring episodes | — | `centred`, `failed`, `stopped`, `refused` | free | `session` | — |
| `crystal_volume` | Scouteum: a mounted crystal's outline in each rotation view, and its volume (0.20.0) | — | — | `crystal`, `loop` | — | `centring` → loop_centring; `collection` → data_collection |

- "Free" mark labels are plain names: `[a-z0-9_]`, 1–32 characters.
- `beam_centring` classes:
  - `centred`, `failed`;
  - `stopped`: the operator stopped or turned down the AI's proposals;
  - `refused`: the instrument program's own safety checks refused them.
  - The details go in `data`.
- Subject values are free text or numbers, chosen by the writer, for example `{"session": "<TemControl session file>", "experiment": "…"}` or `{"mount_id": "…", "sample": "…"}`. They need not match any Nucleo or MFF id.
- Cases with no image required: `data_collection` and `beam_centring`, which may start with none. Every other case needs at least one image.

### 3.2 Marks

```json
{"image": 0, "kind": "point",   "x": 0.31, "y": 0.52, "units": "fraction", "label": "crystal", "number": 1}
{"image": 0, "kind": "box",     "x": 0.20, "y": 0.40, "w": 0.10, "h": 0.08, "units": "fraction", "label": "loop"}
{"image": 2, "kind": "polygon", "points": [[0.1,0.1],[0.2,0.1],[0.2,0.2]], "units": "fraction", "label": "square"}
```

- `image` is the index in `images`.
- A point is `x`, `y`. A box is `x`, `y` (its top-left corner) and `w`, `h`. Every coordinate may reach the edge: 0–1 for fractions, 0–width and 0–height for px.
- `units`:
  - `fraction`: from the top-left corner, as fractions of the width and height, 0–1;
  - `px`: pixels of that image, within its size.
- Optional fields:
  - `label`, which must be one of the case's labels when the case lists them;
  - `number` (whole, 0–100 000);
  - `score` (in the case's range);
  - `note` (≤ 1 000 characters);
  - `data` (≤ 16 KiB).
- A record with no marks is valid. CrystalEye uses this for a crystal score with no position.

### 3.3 Links

```json
{"rel": "optical", "to": "0193b2c4-…"}
{"rel": "optical", "case": "loop_centring", "key": "scouteum:centring:7f3e…"}
{"rel": "result",  "ref": {"app": "guidamx", "project": "P12_lyso_011226", "job": "J4"}}
```

- `rel` must be one the case allows (§3.1).
- The target can be given in three ways:
  - by `to` (an id);
  - by `case` and `key`, so that a writer that knows only its own keys can link. The target need not exist yet: the link resolves once it does.
  - by `ref`, an outside object (flat JSON, at most 8 keys), only for rels marked "outside".
- `GET /training/records?linked_to=<id>` finds the records that link to a record, in whichever way they named it.

### 3.4 Episodes (many frames, built over time)

An episode is one record that grows while it is uploaded (`"complete": false`). Examples are a TemControl beam-centring attempt and a Scouteum centring with many frames.

1. **Create** it with `"complete": false`, its key, subject and `data` (skill, version, mode, calibration...).
2. **Upload frames** (§4.2) and **append** them in batches: `POST …/append {"images": [{"index": 12, "sha256": "…", "meta": {...}}, ...]}`.
   - `index` is the frame's position.
   - Appending an index that already holds the same entry is accepted again, so retries are safe.
   - An index that holds something else, or one past the end, is refused with `409`.
3. **Append the steps** the same way: `{"events": [{"index": 0, "time": "…", "kind": "ai_proposal", "data": {...}}]}`.
   - Events are at most 32 KiB each and 100 000 per record, kept in `events.jsonl`.
   - `kind` is a plain name chosen by the writer, for example `ai_proposal`, `operator_choice`, `applied`, `refused` or `result`.
   - **Marks** (0.20.0) are appended the same way, by their index in `marks`: `{"marks": [{"index": 4, "image": 4, "kind": "polygon", ...}]}`. An episode can send each view with its outline in one append, which keeps every request small (an instrument agent's body is at most 256 KiB, §6). Each mark is checked as in §3.2, against the record's images including those of the same append.
4. **Update** marks, class, score and `data` (the result) as for any record.
5. **Complete** it: `POST …/complete`. A complete record takes no more appends.

Appends do not change `revision` or make a revision copy. `history.jsonl` gets one line per append, with the counts.

### 3.5 Validation and history

- **`validation.status`:**
  - `unchecked`: new, or changed by its writer since it was checked;
  - `validated`: a reviewer agrees;
  - `edited`: a reviewer corrected it, which counts as checked;
  - `rejected`: a reviewer says it must not be used.
  - With the status, Nucleo records `by`, `at` and `note`.
- **Who sets it.** Only reviewers set `validated` or `rejected` (`POST …/validation`). A reviewer's edit (`PATCH`) sets `edited`.
- **A verdict per image** (0.20.0), for an episode of many views such as `crystal_volume`: `POST …/validation {"revision", "images": [{"index": 3, "status": "rejected", "note": "cuts the crystal"}, ...]}`, with or without the record's own `status`.
  - The verdicts are kept in `validation.images`: `[{"index", "status", "by", "at", "note"}]`, one per image that has one, in index order. `unchecked` removes an image's verdict.
  - Without `status`, the record's own status, `by`, `at` and `note` stay as they were.
  - The history line names the images changed: `"images": [{"index", "status"}]`.
  - A reviewer's edit (`PATCH`, for example one redrawn outline) keeps them.
- **A writer's change.** When the record's own writer changes marks, score, class, images or subject of a checked record (validated, edited or rejected, or with verdicts on images), the status goes back to `unchecked` and the verdicts on images are cleared. The previous status stays in the history.
- **Records are never deleted.** A wrong one is `rejected`.
- **`history.jsonl`.** One line per change: `{revision, at, by, via, op, fields, note}`. `op` is one of `create`, `update`, `review_edit`, `validate`, `append` or `complete`. `fields` lists what changed.
- **`revisions/<n>.json`.** The whole record at revision `n`, so any earlier state can be shown.

## 4. API (`/api/v1/training`)

Callers are MUNGE users and service clients. A request body on these routes may be up to 64 MiB (0.17.0), and `POST /training/images` up to `max_image_mb`. Instrument agents have their own signed routes (§6), and apps write through their quick requests and jobs (§7). Errors use the usual `{"error": {"code", "message", "details"}}`.

### 4.1 Records

| Route | Body / query | Answer |
|---|---|---|
| `GET /training/cases` | | `{"cases": [{name, title, score: [min, max] \| null, classes: [...], labels: [...] (empty: free labels), subject_required, images_min, links: {rel: [target cases or "outside"]}}]}` |
| `POST /training/records` | `{"op": "create" \| "upsert" \| "update", "case", "key", ...fields}` | `201 {"result": "created", "record"}` · `200 {"result": "updated" \| "unchanged", "record"}` · `200 {"result": "skipped"}` |
| `GET /training/records` | `case, key, status, app, instrument, marked_by, complete=true\|false, linked_to, rel, subject.<k>=<v>, since, until` (ISO, `updated`), `after` (the previous page's `next`), `limit` (≤ 500, default 100), `full=true` | `{"records": [...], "next": "<id>" \| null}`; summaries unless `full=1` |
| `GET /training/records/{id}` | | the record (without events) |
| `GET /training/records/{id}/events` | `after` (index), `limit` (≤ 5 000) | `{"events": [...], "count"}` |
| `PATCH /training/records/{id}` | `{"revision", "note"?, ...fields}`, the fields at the top level: a reviewer's edit (status `edited`) | the record; `409 revision_conflict` when `revision` is not the current one |
| `POST /training/records/{id}/append` | `{"images"?: [...], "events"?: [...], "marks"?: [...]}` | `{"image_count", "event_count", "mark_count"}` |
| `POST /training/records/{id}/complete` | `{}` | the record |
| `POST /training/records/{id}/validation` | `{"revision", "status"?: "validated" \| "rejected" \| "unchecked", "note"?, "images"?: [{"index", "status", "note"?}]}` (status, images or both) | the record |
| `GET /training/records/{id}/history` | | `{"history": [...]}` |
| `GET /training/records/{id}/revisions/{n}` | | the record at revision n |
| `POST /training/check` | admin | `{"records", "indexed", "repaired", "images_removed", "parts_removed"}` |

**A summary** (from `GET /training/records` without `full`) has these fields:
- `id`, `case`, `key`, `revision`, `complete`;
- `source` (`app`, `via`, `instrument`, `client`);
- `marked_by`, `validation` (`status` only), `time`, `created`, `updated`;
- `subject`, `score`, `class`;
- `image_count`, `mark_count`, `event_count`;
- `first_image` (its SHA-256, for a thumbnail).

**`op`:**
- `create`: makes a new record, or answers `409 key_exists` if the key is taken.
- `upsert`: makes the record, or updates the one with this case and key.
- `update`: updates the one with this case and key. If there is none it does nothing and answers `skipped`. Writers use it to keep a saved record up to date without making new ones; CrystalEye uses it with its tick box off.

**Fields in a write.** These are `subject`, `time`, `images`, `marks`, `score`, `score_label`, `class`, `data`, `links` and `complete`.
- A field given replaces the old value. A field left out is kept.
- `images` in a write is the whole list; growing an episode uses `append`.
- Images are named by `sha256` and must already be in the store (§4.2), or come from a file root or job file (§7).
- A write that changes nothing answers `unchanged` and makes no revision.

**A writer's re-send does not undo a review.**
- Nucleo keeps the SHA-256 of each field as the writer last sent it (`writer_sent` in `record.json`).
- A write from the record's writer changes only the fields whose value differs from what that writer sent last time.
- So re-importing the same data after a reviewer's edit leaves the reviewer's version and status alone (`unchanged`). New data from the writer replaces the field and sets the status back to `unchecked`.

**When the store is off** (no `[training] root`):
- A quick request's `_training_writes` are not applied, and its table writes still are. The answer reports each write as `{"result": "skipped", "reason": "training_off"}`.
- A job's `training.jsonl` is not read, and `training_state.json` says `{"store": "off"}`.
- Registrations with `training_cases` are accepted either way.
- A task cannot ask whether the store is on. An app that wants to avoid preparing images for nothing makes saving for training its own option.

### 4.2 Images

| Route | Body | Answer |
|---|---|---|
| `POST /training/images` | the raw image bytes (`Content-Type: image/png`, `image/jpeg`, `image/webp` or `image/tiff`), at most `max_image_mb` | `200 {"sha256", "type", "width", "height", "bytes", "new"}` |
| `POST /training/images/chunks` | `{"sha256", "type", "size", "offset", "b64"}` (each chunk ≤ 192 KiB decoded; through an agent's 256 KiB body that leaves about 190 KiB, so send 180 KiB) | `{"received", "size", "complete"}` and, once complete, `"image": {...}` |
| `POST /training/images/chunks` | `{"sha256"}` (no `b64`) | `{"received", "size", "complete"}`: where to resume |
| `GET /training/images/{sha256}` | `?max=256\|512\|1024\|2048` for a scaled JPEG; a 16-bit greyscale image (PNG or TIFF) is stretched from its 2nd to its 98th percentile | the bytes |

**Checks:**
- The type comes from the bytes, not from `Content-Type`, and must be one of the four.
- The size is read from the image header and must be at most 400 Mpx.
- The SHA-256 must match.
- Uploading an image already stored is accepted (`"new": false`).

**Chunks:**
- They go to `incoming/<sha256>.part` at `offset`. Sending the same chunk again is accepted, and a gap is refused with `409` and the received size.
- When `received == size`, Nucleo checks the SHA-256 and the image, then moves it into `images/`.

### 4.3 Who may do what

| Caller | Read | Write records (create, upsert, update, append, complete) | Review (PATCH review, validation) |
|---|---|---|---|
| MUNGE user | the records they marked | no: through their app (§7) | no |
| MUNGE reviewer (`[training] reviewers`, admins) | all | no | yes |
| Service client (MFF) with a `training` entry in clients.json | if `"read": true`: all | the cases in `"write"` | if `"review": true` |
| Instrument agent | the records of its own instrument (§6) | the cases in its registration's `training_cases` | no |
| An app's quick request or job | — | the cases in its registration's `training_cases` | no |

A service client's `training` entry in `clients.json`:

```json
"training": {"read": true, "write": [], "review": true}
```

## 5. Who "marked_by" is

| Way in | `marked_by` |
|---|---|
| quick request or job | the Unix user it runs as; for a service client's quick request, the `X-Nucleo-Actor` header if it is sent |
| service client on `/training` | `X-Nucleo-Actor` (required): the person in MFF |
| instrument agent | `marked_by` in the body: the local operator, or `null` when it is not known |

- **`X-Nucleo-Actor`:** a service client's header naming the person who acts.
  - It is **always percent-decoded** as UTF-8, so a `%` in a name is sent as `%25`.
  - After decoding it is 1–128 characters, with no control characters.
  - It is recorded, not used for access.
- **X-Nucleo-On-Behalf-Of on `/training` routes:** not needed, because nothing runs as a Unix account there.
- **Same person on two windows.** When the same person marks the same picture from two places (CrystalEye's window and MFF), both must send the same `key`. Use `${actor}` in the key of a quick write: Nucleo fills it with the person above.

## 6. Instrument agents (signed, body ≤ 256 KiB)

Every route is `POST /api/v1/instruments/<name>/agent/training/<op>`, signed as in `instrument-agent.md` §3.
- A record is named by `"id"`, or by `"case"` and `"key"`.
- Agents may read and change only their own instrument's records.

| `<op>` | Body | Answer |
|---|---|---|
| `cases` | `{}` | the cases this instrument may write |
| `chunks` | as `POST /training/images/chunks` | as there |
| `records` | as `POST /training/records`, plus `"marked_by"` | as there |
| `append` | `{"id" \| "case"+"key", "images"?, "events"?}` | `{"image_count", "event_count"}` |
| `complete` | `{"id" \| "case"+"key"}` | the record |
| `get` | `{"id" \| "case"+"key"}` | the record (without events) |

The instrument's registration (`/etc/nucleo/instruments/<name>.json`) adds `"training_cases": ["beam_centring"]`.

**An episode's upload with retries** (TemControl, Scouteum):
1. `records {"op": "upsert", "case", "key": "<the agent's episode id>", "complete": false, ...}`.
2. For each frame: `chunks` until `complete`. Send chunks of 180 KiB decoded: in base64 that keeps the body under 256 KiB (192 KiB is the most a chunk may hold, but in base64 it would fill the whole body). After a failure, `chunks {"sha256"}` tells where to resume.
3. `append` the frames and steps by index, in batches that fit 256 KiB.
4. `records {"op": "update", ...}` with the result.
5. `complete`.

Each step can be repeated safely.

## 7. Apps: quick requests and jobs

The app's registration declares `"training_cases": ["crystal_drop"]`.

**A quick request** puts its writes in its result, next to `_table_writes`:

```json
"_training_writes": [
  {"op": "upsert", "case": "crystal_drop", "key": "plate123/A1_1/b5_p2_ef.jpg#${actor}",
   "image": {"root": "wellimages", "path": "plate123/A1_1/b5_p2_ef.jpg"},
   "subject": {...}, "score": 7, "score_label": "Needles", "marks": [...], "time": "..."}
]
```

- **The image:**
  - `"image"` (one) or `"images"` (a list). Each entry is either `{"root", "path"}` or `{"sha256"}` (already stored).
  - `root` must be one of the app's `file_roots`. Nucleo reads the file **as the asking user** (through `nucleo-launch`, as `GET /apps/<app>/files/...`) and stores its own copy.
  - The copy stays if the original file is later removed.
  - When the record already has an image with the same bytes, nothing is copied again.
- **The order, all or nothing as far as files and a database allow:**
  1. Nucleo checks every training write and reads its images.
  2. It applies the table writes in one transaction.
  3. It writes the training records.
  - If step 1 fails for a `create` or `upsert`, nothing is written: `502 training_not_recorded`.
  - An `update` that fails does not block the request (asked by crystaleye). Its entry is `{"result": "failed", "reason"}`, and the rest goes on.
  - If step 2 fails, no training record is written: `502 tables_not_recorded`.
  - The answer adds `"training_writes": [{"result", "id", "key"}]`.
- **A job** writes `training.jsonl` in its job folder: one write per line, the same as above. An image is `{"file": "<path relative to the job folder>"}`, `{"root", "path"}` or `{"sha256"}`.
  - Nucleo applies the lines after the job has **succeeded**, as the job's user.
  - The results go to `training_state.json` in the job folder. A line that fails is listed there with its reason, and the others are still applied.
  - Keys make re-running the job safe.

## 8. For each app (summary)

- **CrystalEye:**
  - Its registration adds `"training_cases": ["crystal_drop"]` and needs `nucleo_min_version` `0.16.0`.
  - `score.add` and `mark.add`/`mark.remove` return `_training_writes`: `upsert` with the tick on, `update` with it off. The key is `<image_path>#${actor}`.
  - `marks` is the person's crystals as points (`number`, `x`, `y` as fractions), possibly empty. The rest goes in `subject` and `score_label`.
- **mff-crystaleye:** MFF stores nothing and needs no table. Marks made on the web go through CrystalEye's quick requests, with `X-Nucleo-Actor` naming the person. mff-core's `coreApi.nucleo.quick` must allow those writing quick requests, and MFF's client entry must name them.
- **Scouteum:** registration `training_cases: ["loop_centring", "xray_centring", "diffraction_class", "data_collection"]`.
  - Every centring is one `loop_centring` record: the optical image(s), `marks` with the clicked or centre points, goniometer angles in each image's `meta`, and `marked_by` the operator.
  - X-ray centrings, diffraction classes and collections link to it by key (§3.3).
- **Scouteum, crystal volume (0.20.0):** `training_cases` adds `"crystal_volume"`. One episode per rotation run:
  - each view is an image with `"role": "view"` and `"meta": {"angle_deg": …}`, in rotation order;
  - its outline is one polygon mark on that image, `label` `crystal`, with `data` such as `{"source": "vlm+sam" | "opencv" | "human", "prompt": {…}, "agreement": 0.93}`. A mark's `score` is the case's score scale, and this case has none, so a per-view agreement goes in `data`;
  - each view and its outline go in one append (§3.4);
  - the result goes in `data`, for example `{"volume_um3", "calibration": {"um_per_px", "axis": {"x_px", "tilt_deg"}, "centre_px"}, "agreement", "views", "outliers"}`, then `complete`;
  - in MFF, a verdict per view and one for the record (§3.5). 72 outlines of 300 points each are about 0.44 MB as compact JSON (measured). A polygon may have up to 10 000 points and a record up to 10 000 marks; records of 1500 and 3000 marks were tested (0.17.0, mff-ai).
- **TemControl:** `training_cases: ["beam_centring"]`. One episode per centring attempt (§3.4, §6):
  - the 808×608 frames with camera settings, measurements and microscope state in each frame's `meta`;
  - the steps as events;
  - skill, version, mode and calibration in `data`;
  - the outcome as `class`.
- **cremp:** registration `training_cases: ["cryoem_atlas", "cryoem_square", "cryoem_hole", "cryoem_micrograph"]`. Jobs write `training.jsonl`; squares link to their atlas by key.
- **mff-ai:** MFF's client entry gets `"training": {"read": true, "review": true}`. The pages use:
  - `GET /training/records` to browse and filter;
  - `GET /training/images/{sha}?max=1024` to show images, with the marks drawn from `marks`;
  - `PATCH` to edit (a reviewer's edit);
  - `POST …/validation` to validate;
  - `GET …/history` and `…/revisions/{n}` for the edit history.

  Every call carries `X-Nucleo-Actor`.

## 9. Testing on a scratch local Nucleo

```bash
nucleo --local --storage DIR --apps APPS_DIR --training-root DIR/training [--clients clients.json] [--port N]
```

- A local Nucleo serves only its own user, who is also its only reviewer.
- Quick requests and jobs of a registered app write through §7.
- `tests/training_test.py` in Nucleo's repository shows every route in use.
