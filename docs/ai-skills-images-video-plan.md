# Plan: skills from mff-ai, image upload from a PC, live frames (01/12/2026)

**Status:** a plan only, for the user's decision. Nothing here is built. It is requested by master on 01/12/2026.

It changes `docs/ai-link.md` §3, §6 and §13 once approved. Each statement is marked as follows:
- **(as built)** for what is in Nucleo 0.15.1 today;
- **(mff-ai)** for what mff-ai answered on 28/11/2026, not re-checked;
- **(estimate)** for a guess not yet measured.

## 0. Where things stand today (as built)

- **Skills.** A skill is a folder of `SKILL.md` and `skill.json` under the `ai` registration's `skills_dirs`, by default `/etc/nucleo/ai-skills`.
  - Skills are loaded when the service starts. `Skill::load` checks each one.
  - An AI job copies its skill into `<job>/skill/`. The job record keeps the name, the version, and the SHA-256 of `SKILL.md`, `skill.json` and `params.json`.
  - At every call, `AiHub` checks that the job's copy still matches its record. If not, the call fails with `skill_changed`.
- **Images.**
  - Images are absolute paths the asking user can read on nusbf. There is no upload.
  - They must be PNG, JPEG or WebP, at most 10 MB each, and at most 10 per call. `nucleo-ai` resizes them to 1344 px on the longest side.
  - Only MUNGE users may call `POST /api/v1/ai/requests`. A service client (clients.json) is refused there.
- **Video.** Neither recorded nor live video is built.
- **Production.** The AI link is off. There is no `ai.json` in `/etc/nucleo/apps` and no `[ai]` section in `nucleo.conf`. mff-ai's internal endpoint is not deployed.
- **Instrument agents** (TemControl, Scouteum):
  - They sign requests with an HMAC key, make outbound HTTP calls only, and send JSON bodies of at most 256 KiB (4 MiB for `/events` and `/log`).
  - Nothing connects to the instrument PC.

## 1. Skills stored, edited and read in mff-ai

### 1.1 The rule

mff-ai's database is the only place skills live.
- People write and edit them in the MFF AI module.
- Nucleo keeps no skill folder of its own. `skills_dirs` and `/etc/nucleo/ai-skills` are removed, with no fallback to them.
- The `skills/` examples in this repository are imported into mff-ai once and then deleted from the repository.

The file format stays as agreed in `ai-link.md` Q11. It is mff-ai's `SKILL.md` plus Nucleo's `skill.json`, plus reference files.

### 1.2 What mff-ai keeps (mff-ai builds it)

- **One row per skill.** It holds the name, a kind (`chat` or `nucleo`), enabled, the audience, and the current version.
- **One row per version.** It holds `SKILL.md`, `skill.json`, the reference files, `sha256` (of the bundle, defined below), who saved it, and when.
  - Versions are **immutable**: every save makes a new version number.
  - A version is never deleted, so any old job can be traced and re-run.
- **Enabling.** Only an admin enables a skill (Q10). A disabled skill is not offered and is refused if asked for.

### 1.3 How Nucleo gets them: on use, with a cache by version

mff-ai adds two routes to its internal API, called with the same Nucleo service token as `/complete`:

| Route | Answer |
|---|---|
| `GET /api/ai/internal/skills?kind=nucleo` | `[{name, version, sha256, enabled, title, roles}]`, the list only |
| `GET /api/ai/internal/skills/{name}/versions/{version}` | `{name, version, sha256, skill_md, skill_json, files: {<name>: <base64>}}` |

How Nucleo uses them:

1. **On each AI request**, Nucleo reads the list.
   - It keeps the list for at most 30 s (a setting), so a burst of requests makes one call.
   - The skill must be listed, enabled, and of kind `nucleo`.
2. **If that version is not in Nucleo's cache**, Nucleo fetches it.
   - It checks the SHA-256 and runs `Skill::load`'s checks, the same checks as today.
   - It then writes the version to `<root>/.nucleo/ai/skills/<name>/<version>/`.
   - The cache is write-once per version. A version that fails the checks is refused with its reason, and the reason is sent back to the caller.
3. **The job copies that version** into `<job>/skill/` as today.
   - The record keeps name, version and SHA-256s, as today.
   - `skill_changed` keeps working unchanged.
4. **A re-run** uses the version the job was made with. It comes from the cache, or is fetched by version number.
5. **If mff-ai cannot be reached**, the request is refused with `ai_unavailable`.
   - No stale skill is used, and no call could be made anyway.
   - Running jobs already hold their copy.
6. **`GET /api/v1/ai/skills`** returns mff-ai's list, filtered by the caller's roles as today.

**Why on use and not mirrored:** an edit in MFF takes effect for the next request, within 30 s, with no restart and no sync job. The cache by version means a given version is fetched only once.

**`SHA-256` of the bundle:** the SHA-256 of the canonical JSON `{skill_md, skill_json, files}`, with keys sorted and files sorted by name. The definition is shared by both sides, so either one can check it.

### 1.4 One check, written once

mff-ai's editor should show Nucleo's own errors on save, so that a skill saved in MFF never fails later in Nucleo.
- **New route:** `POST /api/v1/ai/skills/check {skill_md, skill_json, files}` returns `{ok, errors[]}`.
  - It is the same code as the cache's check.
  - Its only effect is the answer.
- The MFF service client gets this route in clients.json, in an `ai` entry. Today's client gate allows only app routes, so this is a gate addition.

### 1.5 Apps' own skills and drafts

- **App skills.** An app that needs a skill (CrystalEye drop scoring, Scouteum loop finding) ships its `SKILL.md` and `skill.json` in its repository.
  - An admin imports them into mff-ai, or the app's install does it through an mff-ai admin route.
  - From then on, MFF is where they are edited.
  - Proposed: this import route is mff-ai's.
- **`skill-builder` drafts** (not built). They become disabled versions in mff-ai, kind `nucleo`, which an admin reviews and enables in MFF. The drafts folder under `.nucleo/ai-skills/drafts` is dropped from the design.

### 1.6 Version and records

- **Version.** The change removes `skills_dirs` from the `ai` registration, a breaking configuration change. It would be **0.16.0** (MINOR while Nucleo is 0.x).
- **Records.** They are unchanged: name, version and SHA-256, never text.

## 2. Image upload from a PC (TemControl, Scouteum, the web)

There are two kinds of caller. Neither can give a path on nusbf.

### 2.1 Instrument agents (HMAC, Windows)

- **New: `POST /api/v1/instruments/{name}/agent/ai/images`.**
  - The body is JSON, like every other agent route: `{"image": {"type": "image/jpeg|image/png|image/webp", "b64": "..."}, "meta": {...}}`.
  - It is signed with the same HMAC over the whole body, so the image, its measurements and its state are all covered by one signature.
  - The limit is 14 MiB on this route only (a 10 MB image in base64, plus `meta` up to 64 KiB). The other agent routes keep 256 KiB and 4 MiB.
  - Answer: `201 {"image": "<id>", "sha256", "width", "height"}`. The SHA-256 is of the decoded image bytes.
- **Checks.**
  - The image is decoded (`QImage`): anything that does not decode is refused.
  - At most 50 Mpx (estimate of a safe ceiling against decompression bombs).
  - The image is stored as received. Metadata goes with it, so the SHA-256 matches the PC's.
- **Storage.**
  - Uploads go to `<root>/.nucleo/instruments/<name>/ai-uploads/<ddMMyyyy>/<id>.<ext>`, owned by `nucleo`.
  - An upload not used by a job within 24 h is deleted.
  - A job that uses it gets its own copy in the job folder, owned by the job's user, through `nucleo-launch` as today's job files.
- **New: `POST /api/v1/instruments/{name}/agent/ai/requests {"skill", "inputs": {"images": [{"upload": "<id>"}], ...}, "request_id"}`.**
  - It returns the job.
  - When the job ends, the result is put in the instrument's stream as an `ai_result` entry. The agent already polls, so it needs no second poll loop.
- **Which skills.** A new field in the instrument's registration, `ai_skills: [...]`, lists the only skills its agent may ask for.

**For the user to decide: whose job is it?**
- Requirement 8 says every job runs as a real Unix user, but an agent has no MUNGE user.
- Proposed: the instrument's registration names `ai_user` (a Unix account, today `namlb`), the same idea as MFF's users list.
- `on_behalf_of` (the local operator's name) is recorded, not used for access, as for commands.

### 2.2 Web users (through MFF)

- **New: `POST /api/v1/ai/uploads`.** It takes raw image bytes, with the same checks, limits and 24 h expiry as §2.1.
  - The upload is kept for the asking user in `<root>/.nucleo/ai/uploads/<user>/`.
  - A job may use only the asking user's own uploads.
- **The MFF service client** gets `ai/uploads` and `ai/requests` for the skills listed in its clients.json `ai` entry, run as the `X-Nucleo-On-Behalf-Of` account as for submit.
  - Today `ai-link.md` §13 still says token clients use `X-Nucleo-User`. That is out of date: 0.15.0 refuses it. This plan replaces it.
- **Inputs.** Paths on nusbf stay possible as an input type for MUNGE users (desktop apps on nusbf).

## 3. Live frames to the AI, and who does live loop centring

### 3.1 Latency, honestly

- **Large model (estimate, to be replaced by mff-ai's measurements).**
  - Qwen3.6 27B at bf16 on GPU 3 sees one image of 1344 px as roughly 1 000–2 500 image tokens.
  - With a short JSON answer (≤ 50 tokens) on an idle GPU, that is probably **about 1–3 s per frame**.
  - The model shares one FIFO queue with chats: 8 answers at once, no priority (mff-ai). When people are chatting, add seconds to minutes.
  - About 1.8 GB of GPU 3 is free (mff-ai), so a second vision model cannot be loaded beside it.
- **What live centring needs (estimate):** a loop step every 50–200 ms, steady, with no network or queue in the loop. Even an idle large model is about 10× too slow, and it is not steady.

**Recommendation: two tiers.** This is my earlier idea, now with the reason above.

| Tier | Where | Does | Speed (estimate) |
|---|---|---|---|
| 1. Small detector | on the instrument PC, inside Scouteum or TemControl | finds the loop and the crystal and gives the pixel position; drives the centring loop | tens of ms per frame on CPU for a nano-size YOLO-type model at 640 px |
| 2. Large model | GPU6 through Nucleo | slow checks: "is there a crystal?", "is it centred?", "which candidate?", "describe the loop"; also labelling help for tier 1 | 1–3 s idle, more when busy |

Why the detector belongs on the PC, beyond speed:
- the local operator keeps control (instruments.md §4.1), and motion decisions stay on the instrument;
- the loop keeps working when nusbf, GPU6 or the network is busy or down.

### 3.2 Frames to Nucleo: sessions with only the latest frame

There is no continuous video to Nucleo or to the AI. The agent sends only the frames that need the large model:

- `POST /api/v1/instruments/{name}/agent/ai/sessions {"skill", "min_interval_s": 2, "max_duration_s": 3600}` returns `{session}`.
- `POST …/agent/ai/sessions/{id}/frame` takes one frame. Its exact shape is in §3.4.
  - **At most one frame is analysed at a time, and at most one waits.** A new frame replaces the waiting one, so stale frames are dropped, never queued.
  - Frames closer together than `min_interval_s` are refused with `429` and `retry_after_s`.
- Each result goes into the instrument's stream as `ai_result` with the frame id. It carries the times: upload, wait in Nucleo, wait in mff-ai's queue, generation. The tiers can then be judged on measured numbers.
- `POST …/sessions/{id}/stop`, or the time limit, ends the session.
  - A session is one Nucleo AI job, so it gets the job folder, the records and `results.jsonl`, as in the stream job design (ai-link.md §6).
  - Frames are kept only if the skill says so.
- **Not proposed:** Nucleo pulling RTSP from the PC. It would make Nucleo connect into the instrument network, against the agent rule. It would also send far more frames than the model can take.
- **mff-ai's side:** jobs share the chat queue. A priority lane for short vision jobs (Q5 asked for a lower-priority job lane) is mff-ai's decision. Measured times from §3.2 will show whether it is needed.

### 3.4 TemControl's frames and answers

TemControl's proposal (via master, 01/12/2026):
- frames of 808×608 greyscale JPEG, 30–150 KB, with a 404×304 option;
- single frames, or 1–2 fps;
- its own measurements (beam centroid, offset, radius, brightness, saturation) and the microscope state;
- an answer `{frame_id, skill, observation, advice, action{type,dx,dy,units}, confidence, done, stop_reason}`, with TemControl enforcing its own action allow-list and limits.

**Confirmed, with the following shape.**

**The skill list.** The list a TemControl GUI shows comes from the MFF AI module, through Nucleo:
- `POST /api/v1/instruments/{name}/agent/ai/skills {}` returns `{"skills": [{name, version, title, description, inputs, output_schema}]}`.
  - The list is mff-ai's enabled skills of kind `nucleo` (§1.3) that are also in the instrument's `ai_skills`.
  - It is signed like every agent call.
- MFF's own pages read the same list from mff-ai directly. Nucleo's `GET /api/v1/ai/skills` gives the same list, filtered by the caller's roles.

**Opening a session:**

```
POST /api/v1/instruments/temcontrol/agent/ai/sessions
{"skill": "beam-centre", "mode": "suggest" | "loop", "on_behalf_of": "<local operator>",
 "min_interval_s": 0.5, "max_duration_s": 1800, "keep_frames": false}
→ 201 {"session": "s-…", "skill": "beam-centre", "skill_version": 3, "job": "AI/J12"}
```

`mode` is recorded and passed to the skill as an input. It does not change how Nucleo treats the frames.

**One frame:**

```
POST /api/v1/instruments/temcontrol/agent/ai/sessions/s-…/frame
{"frame_id": "<agent's id, ≤ 64 chars>", "time": "<ISO 8601 UTC>",
 "image": {"type": "image/jpeg", "b64": "..."},
 "measurements": {"beam_centroid": [x, y], "offset": [dx, dy], "radius": r, "brightness": b, "saturation": s},
 "state": {...microscope state...},
 "wait_s": 0..5}
```

- **Limits.** The body is at most 1 MiB on this route (150 KB in base64 is about 200 KB). `measurements` and `state` are at most 32 KiB each, as free JSON.
- **What the model sees.** `measurements` and `state` go into the context as numbered, labelled items, as data and never as instructions.
- **No resize.** An image of 808×608 is under the 1344 px limit, so it is sent as it is.
- **Answers to the frame POST:**
  - `202 {"frame_id", "queued": true, "replaced": "<frame_id dropped>" | null}`: at most one frame is analysed and one waits; a newer frame replaces the waiting one.
  - With `wait_s` > 0, if the result is ready within that time, `200 {"result": …}` (below), which saves a round trip in a loop.
  - `429 {"retry_after_s"}`: closer than `min_interval_s`.
  - `409 session_ended`.

**The result, one per analysed frame:**

```
{"session": "s-…", "frame_id": "…", "skill": "beam-centre", "skill_version": 3,
 "answer": {"frame_id": "…", "skill": "beam-centre", "observation": "…", "advice": "…",
            "action": {"type": "shift_beam", "dx": 12, "dy": -4, "units": "px"},
            "confidence": "high", "done": false, "stop_reason": null},
 "valid": true, "errors": [],
 "times_ms": {"upload": …, "wait_nucleo": …, "wait_ai": …, "generation": …, "total": …}}
```

- **The answer.** It is the skill's own output, checked against the skill's `output.schema`. TemControl's shape above becomes that schema in the `beam-centre` skill.
  - An answer that fails the schema, after the one retry, comes with `"valid": false`, the reasons in `errors`, and no `answer`.
  - Nucleo **never acts** on `action`: it neither interprets it nor sends it as a command. TemControl applies its own allow-list and limits, and the local operator comes first.
- **Delivery.**
  - Results come inline (`wait_s`) or in the agent's `/poll` answer as `"ai_results": [...]`.
    - `/poll` is answered at once when a result is ready, as it already is for lease changes.
    - An agent that asked with `wait_s` gets that result only inline: it is not delivered again in `/poll`.
  - Results also go into the instrument's stream as `ai_result` entries, for MFF's TemControl GUI.

**Latency against TemControl's needs (estimate).**
- At 808×608 grey, the image is roughly 600–1 000 image tokens. The answer is about 100 tokens of JSON with short text.
- On an idle GPU 3 that is probably **about 1–2 s**, so **suggest mode at ≤ 2 s looks reachable when idle**.
- A **closed loop at about 1 s per step is not assured**: it sits at the low edge even when idle, and chats share one FIFO queue with no priority.
- 404×304 roughly quarters the image tokens and should help; mff-ai's measurements will tell by how much.

Recommendation:
- **suggest:** the large model, as above.
- **loop:** TemControl closes the loop on its own measured centroid and offset, which need no AI. The large model's `advice` or `done` checks every few steps, or when the measurement is unsure (saturated, beam off the screen).
- Running the loop on every AI answer only if mff-ai's timings show it, and only with a priority lane in mff-ai for short vision calls (mff-ai's decision).

### 3.5 Training the PC detector (later; for the user to decide)

- **Labels.**
  - A session can keep each frame with tier 1's box, tier 2's verdict, and the operator's final centred position, which the agent sends as the label.
  - They are kept as a dataset in Scouteum's project folder, as ordinary job outputs.
- **Pre-labelling.** The large model could propose boxes for unlabelled frames. Whether Qwen3.6 gives usable boxes is **not known: it must be measured** before relying on it.
- **Training.**
  - It is an ordinary Nucleo SLURM job on GPUs 0–2, a task of Scouteum's tools program, run as the user. Nucleo needs nothing new for it.
  - The output is an ONNX model with a version and its metrics.
- **Getting the model to the PC.** A new agent route, `GET …/agent/models/{name}/{version}`, signed as usual. The PC never reaches into nusbf's file system.

## 4. Who builds what

| Who | What |
|---|---|
| mff-ai | skill and version tables, editor, the two internal skill routes, the import route, enabling; vision timings; whether there is a priority lane |
| Nucleo | skills fetched by version and cached (§1.3); the check route (§1.4); `skills_dirs` removed; uploads for agents and users (§2); agent AI requests and results in the stream; frame sessions (§3.2); the agent skill list and TemControl frames (§3.4); the model route (§3.5); docs and tests |
| Scouteum, TemControl | the tier 1 detector and the centring loop; calls to the upload, request and session routes; the labels |
| User / master | the decisions in §5 |

**Suggested order:**
1. Skills from mff-ai, which needs mff-ai's routes first.
2. Uploads (web and agent).
3. Frame sessions, once mff-ai's timings are in.
4. Dataset, training and model download.

## 5. Decisions for the user

1. Is mff-ai the only skill store, with `/etc/nucleo/ai-skills` and `skills_dirs` removed? *(Recommended: yes.)*
2. Are skills fetched on use with a 30 s list cache and an immutable cache by version? *(Recommended: yes.)*
3. Whose account runs AI jobs from an instrument agent: a fixed `ai_user` per instrument, `namlb` today? *(Recommended: yes, with the operator recorded as `on_behalf_of`.)*
4. Is the upload limit 10 MB per image with a 24 h expiry for unused uploads? *(Recommended: yes, matching mff-ai's limit.)*
5. Live loop centring by a small detector on the PC, with the large model for slower checks and labelling help? *(Recommended: yes.)*
6. Frame sessions that keep only the latest frame, at least 2 s apart, at most 1 h? *(Recommended: yes; revisit once mff-ai's timings are known.)*
7. Detector training as a Scouteum SLURM task, and model download through the agent API? *(Recommended: yes, as a later step.)*
8. TemControl's frames and answers as in §3.4: JSON with a base64 JPEG and its measurements, the answer as the skill's schema, and Nucleo never acting on `action`? *(Recommended: yes.)* Is suggest mode the first target, with the closed loop on TemControl's own measurements until mff-ai's timings show ~1 s per AI step? *(Recommended: yes.)*
