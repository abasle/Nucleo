# Nucleo and the AI — design (approved by the user on 29/11/2026)

**Status:** approved by the user on 29/11/2026 with every recommendation Q1–Q13 (relayed by master); §12 holds the decisions. Updated on 28/11/2026 with mff-ai's answers. mff-ai builds the internal endpoint and the job lane (Q2, Q5); mff-core issues Nucleo's service token (Q12).

**The user's request (28/11/2026):** "we need nucleo as well to communicate with the ai. Requests will be sent to nucleo and nucleo will give some jobs to ai like analysing an image or a video stream or making material and methods or other text. The idea is that nucleo will have the knowledge to build context, and also really be like a skill telling the ai what to do. Possibly also having the ability to build skills."

**The AI side**, as mff-ai answered on 28/11/2026 from the live state of GPU6 and its own code:
- **Models** (all on GPU 3 of NUSBF-GPU6; GPUs 0–2 are Slurm's):
  - **Qwen3.6 27B** (bf16, 262 144 tokens, `:8000`, model `qwen`) is loaded, and **it is also the vision model**: images go to it directly, with no separate vision model;
  - other models only by switching, one at a time: `qwen-fp8kv`, `qwen-fp8`, `mistral` (with vision), `deepseek` (no vision);
  - video means frames, sent as images;
  - **Whisper large-v3-turbo** for speech to text on `:8003`;
  - **Qwen3Guard-Gen-0.6B** as the guard on `:8002` (8 192 tokens);
  - about 1.8 GB of GPU memory is left, so nothing else fits on GPU 3.
- **Guard:** it checks **text only**, at most 12 000 characters. Images are not checked.
- **Scan:** a regex redactor in mff-ai that hides:
  - private and loopback IPv4 addresses, with or without a port;
  - host names on `.local`, `.lan`, `.internal`, `.intranet`, `.corp` and `.localdomain`;
  - absolute and `~/` paths;
  - Windows shares and drive paths;
  - the configured hosts, and the AI servers' own names.
  It cannot be called from outside today.
- **Model switches:** started only by an administrator or developer (Setup → Model), one at a time. There is no API for jobs. During a switch new answers wait, and the switch waits up to 15 min for running answers.
- **Answer queue:** one first-in, first-out queue. By default 8 answers run at once, 1 per person, and each person may ask 30 questions per 10 min. There is no priority between chat and jobs today.
- **Limits:**
  - images at most 10 MB each (an admin can raise it to 100), 10 per question;
  - answers 4 096 tokens by default, 8 192 when thinking, 16 384 at most;
  - questions at most 200 KB;
  - at most 120 s to the first token and 900 s per answer.
- **Skills:** `SKILL.md` front matter is exactly `name` (≤ 64 characters) and `description` (≤ 1 024), with a body that must not be empty.
  - Tag, audience (user, staff, developer) and enabled are kept in mff-ai's database, not in the file.
  - Extra files are named with letters, digits, `.`, `-` and `_`, starting with a letter or digit.
  - mff-ai agrees to `skill.json` beside `SKILL.md`.
- **Privacy (the user's rules in mff-ai):**
  - logs never keep question or answer text, only level, stage, result, categories, tool, model and token counts;
  - chats are stored only in the person's own server storage;
  - a user sees data about their own projects only, decided before anything reaches the model;
  - finance details only for developers and facility staff;
  - server and database knowledge only for developers.
- **mff-ai's position:**
  - it recommends that Nucleo go **through mff-ai** (one model-switch lock, one queue, one guard, one log);
  - **no such endpoint exists yet, and building it is the user's decision**;
  - a service identity for Nucleo (a MUNGE user `nucleo` or a service token) is a question for mff-core.

## 1. The idea in one paragraph

A request reaches Nucleo naming a **skill** and its inputs ("describe this drop image", "write the materials and methods for project P3", "watch this grid-square stream"). Nucleo:
1. checks who asks and what they may see;
2. creates a normal Nucleo **AI job**;
3. gathers the **context** the skill asks for, from what Nucleo knows (the project, the job folders and their records, the instrument's state and runs) and only what the asking user may read;
4. sends the skill's instructions, the context and the inputs to the facility AI, through the guard;
5. checks the answer against the skill's output format;
6. keeps everything in the job folder (what was sent, what came back, by which model).

The skill is the "telling the AI what to do" part. It is a file the facility can read, review and improve. Nucleo can propose new skills; a person enables them.

## 2. From a request to an AI job

```
web GUI (MFF) / desktop window / another Nucleo job / an instrument program
        │  POST /api/v1/ai/requests   (MUNGE or service token, as every Nucleo request)
        ▼
Nucleo: access check → AI job (app "ai", task = skill) → context → mff-ai / vLLM (guard) → answer checked → job succeeded
        │  progress by polling the job (design §11), like any job
```

- `POST /api/v1/ai/requests` takes `{"skill": "<name>", "inputs": {...}}` and returns `202 {"job": {...}}`. The project and jobs a skill reads are inputs (types `project` and `jobs`). As built (§13), the request runs as the caller (MUNGE user, or `X-Nucleo-User` for token clients); there is no `on_behalf_of`.
- The job goes into the asking user's `AI` project, created on first use: `<root>/<user>/P<n>_AI_<ddMMyy>` (as built, §13; jobs have parents only inside their own project, so the jobs read are named in the inputs and in `context.json`).
- Quick or long:
  - every AI request is a job (one path, one record);
  - a short text answer finishes in seconds, and the caller polls `GET /jobs/{j}` (or reads `result` when it is done);
  - a stream job (§6) runs until stopped or until its time limit.
- Requests from other places use the same endpoint:
  - an instrument program: through its agent, as a new agent endpoint, later;
  - a Nucleo job: e.g. a processing job's `follow_up` asks for its own summary.

## 3. Skills (Nucleo's)

A skill is a folder of files, registered like an app (design §6), in `[ai] skills_dirs` (`/etc/nucleo/ai-skills`, root-owned) plus each app's own skills shipped with its registration:

```
<skill>/SKILL.md        front matter (name ≤ 64, description ≤ 1 024) + a non-empty body: exactly mff-ai's format
<skill>/skill.json      what Nucleo needs to run it (below)
<skill>/<file>          reference files beside SKILL.md (names: letters, digits, . - _), read by Nucleo into the context
```

`SKILL.md`:

```markdown
---
name: methods-mx
description: Use to write the materials and methods paragraph of an MX project from its job records.
---
Write one materials-and-methods section in the past tense, passive voice ...
Use only the facts in the context; every number must come from it; ...
```

`skill.json`:

```json
{"version": 3, "app": "guida-mx", "title": "Materials and methods (MX)",
 "inputs": [{"name": "jobs", "type": "job_list", "required": false}, {"name": "style", "type": "string", "choices": ["paper", "thesis"]}],
 "context": [
   {"source": "project", "fields": ["name", "created"]},
   {"source": "jobs", "select": "inputs.jobs or project.succeeded", "fields": ["task", "params", "tools_version", "started", "ended"]},
   {"source": "job_files", "pattern": "**/xia2.txt", "max_bytes": 40000},
   {"source": "registration", "fields": ["tasks.*.methods_text", "tasks.*.citations"]},
   {"source": "skill_files", "names": ["journal-style.md"]}
 ],
 "output": {"format": "markdown", "schema": null, "max_tokens": 1500, "must_cite_context": true},
 "model": {"kind": "text", "prefer": "qwen", "temperature": 0.2},
 "who": {"roles": ["user"], "own_data_only": true},
 "limits": {"timeout_s": 300, "context_tokens": 60000}}
```

- **`inputs`**: checked the way instrument commands are (types, ranges, choices); an unknown input is refused.
- **`context`**: the recipe of what Nucleo gathers (§4). The skill names sources; it never reads anything itself.
- **`output`**:
  - `markdown`, `text` or `json`; for `json`, a JSON Schema that Nucleo validates, retrying once with the validation error, then failing the job;
  - `must_cite_context`: the answer refers to the context's numbered items, so a reader can trace every statement.
- **`model`**:
  - `kind` is `text`, `vision` (the loaded Qwen, or `mistral`) or `audio` (Whisper) (§6);
  - `prefer` names a model.
  - Jobs never start a model switch: only an admin does (mff-ai). A job needing vision while a model without vision is loaded (`deepseek`) fails at once with that reason (Q4).
- **`who`**: the roles that may run the skill, and whether the context is limited to the asker's own data (§8).
- **Versions:**
  - `version` is a whole number, raised at every change;
  - the job records the skill's name, version and the SHA-256 of `SKILL.md` and `skill.json`, so an answer can always be traced to the exact instructions.

## 4. How Nucleo builds the context

The context builder is a tools program, `nucleo-ai`, run like any task under `nucleo-run`, **as the asking user** (design §5, nucleo-launch). Only what that user can read on disk can ever enter the context.

Sources, each with its own size budget:

| Source | What | From |
|---|---|---|
| `project` | name, dates, jobs and their states | `project.json`, the project's SQLite |
| `jobs` | for chosen jobs: task, parameters, versions, times, result, outputs list | each `job.json`, `timing.json`, `resources.json` |
| `job_files` | named or matched files of those jobs (tails of logs, result tables), with a size cap per file | the job folders |
| `job_logs` | the last N lines of `task.log` / `stderr.log` (e.g. "why did J7 fail?") | the job folders |
| `registration` | the task's description and parameters, and its `methods_text` and `citations` (a new, optional field of task registrations) | the app's registration file |
| `instrument` | the last state, the current run and its last N log lines, recent commands and replies | `<root>/.nucleo/instruments/<name>/` (only for users in the instrument's `controllers`) |
| `skill_files` | the skill's own reference files | the skill folder |
| `inputs` | the request's inputs, including uploaded images or text | the request (stored in the job folder) |

How it works:
- The sources are gathered in order, each item numbered (`[C1]`, `[C2]` ...) and labelled with its origin: "J7 job.json, params".
- An estimate of tokens keeps the total under the skill's `context_tokens` and the model's context. Items over budget are shortened, never dropped silently: the manifest records each cut.
- Everything sent is written to the job folder before the call:
  - `ai/call-<n>.request.json`: the exact messages of each call (as built, §13);
  - `context.json`: the manifest of items, with origin, bytes, SHA-256 and cut;
  - the inputs.
  A person can see exactly what the AI saw.
- No source reads a database directly (tools never touch a database, design §10). Records come from the files Nucleo itself writes.

## 5. Calling the AI

- Recommended by both mff-ai and Nucleo: **through mff-ai** (Q2), so that one place owns:
  - the GPU and its model switching (one model at a time);
  - the guard and the scan;
  - the usage log and the per-skill log.
  Nucleo then holds no model endpoint or guard settings of its own.
- mff-ai would offer Nucleo a small internal endpoint taking `{model kind/prefer, messages, images, max_tokens, temperature, guard flags, purpose: "nucleo:<skill>", user, job}`, with no tools and no web, answering `{text, model, tokens, guard results, timing}`.
- **The endpoint does not exist yet.** It is the user's decision (Q2), and the service identity Nucleo would use is a question for mff-core (Q12).
- mff-ai proposes that jobs get a **lower-priority lane with their own limit** in its queue, so that chats are not slowed (Q5).
- The endpoint would also apply the guard (text), the scope rules and the output scan, so that Nucleo does not copy them.
- The other way: Nucleo calls vLLM on GPU6 directly. Then the guard, the scope check and the output scan are all Nucleo's job, and a direct caller competes blindly with chats and can meet a model switch in the middle of an answer. Not recommended.
- Every answer goes into the job folder:
  - `ai/call-<n>.answer.json`: the answer, model, tokens, guard results, times (as built, §13);
  - `result.md` or `result.json`: checked against the output format.
  Then the job finishes: succeeded, or failed with the reason (guard refusal, invalid output, timeout, AI unavailable).

## 6. Images and video streams

- **Images** (a drop image from CrystalEye, a grid square, a diffraction image rendered to PNG):
  - `inputs` of type `image`, by path (a file the user can read) or uploaded;
  - Nucleo resizes to the model's limit (e.g. longest side 1344 px, always under mff-ai's 10 MB), keeps the original's SHA-256 and the sent copy in the job folder, and sends it to the loaded vision model (Qwen3.6 27B);
  - many images (a plate of 96 drops) go in one job, in requests of at most 10 images (mff-ai's limit), with one answer per image in `result.json`;
  - images are not checked by the guard (it checks text only), so only images from facility data or the user's own upload are accepted.
- **Recorded video** (a file):
  - frames are sampled by `nucleo-ai` with ffmpeg: every N seconds, or on scene change, up to a frame budget;
  - frames are analysed as images; the result is per frame, plus a summary.
- **Live video** (a camera stream or an instrument's live view):
  - a **stream job**, which runs until stopped or until `limits.max_duration_s`;
  - it samples a frame every `interval_s`, analyses it, and writes each result to `results.jsonl`;
  - it posts a Nucleo event per result, which the GUI follows with the job's live log;
  - frames are kept only when the skill says so.
  - The video itself does not go through the instrument channel (TemControl and Scouteum both plan it outside). Where the stream comes from (RTSP on the instrument LAN, files on a share) is open question Q6.
- **Audio**: a transcript job (dictated notes, recorded meetings) is a skill with `model.kind: audio`, run with Whisper large-v3-turbo. The transcript is text, so it goes through the guard before any further step.

## 7. Long text: materials and methods, reports

The facts come from the records, and the AI does only the writing:
1. Nucleo gathers, for the chosen jobs:
   - the tools and their versions (`environment.txt`, `tools_version`);
   - the parameters that matter;
   - dates;
   - statistics from the result files;
   - each task's `methods_text` (a sentence the app's authors write in the registration, with placeholders such as `{resolution}`);
   - the task's `citations`.
2. Nucleo fills the placeholders itself (no model needed) and numbers every fact.
3. The skill asks the model to write the section from those facts only, citing them, in the requested style.
4. Nucleo checks that every number in the answer appears in the facts, and marks the job "needs review" when one does not (Q7).
5. The result is a draft (`methods.md` plus `references.bib`) for the user to edit. It is never published by Nucleo.

## 8. Who may ask for what

- A request is made by a user (MUNGE or service token with `X-Nucleo-User`) and runs **as that user**:
  - the context can include only what that user's account can read;
  - project and job sources are limited to the user's own projects, unless the skill's `who` allows staff reading for staff roles (open question Q8).
- **Instrument sources:** only for users in the instrument's `controllers`, as for commands.
- **Commands to instruments:**
  - an AI job may send instrument commands only through the remote control lease (`docs/instruments.md` §4.1), as `on_behalf_of: "ai:<skill> for <user>"`;
  - only commands the skill lists, and by default read commands only;
  - a control command from the AI needs the user's explicit choice per request, and never runs while the local operator has control (Q9).
- **Who manages skills:**
  - running a skill: the roles in its `who`;
  - creating and editing: facility admins (Nucleo `[access] admins`, or an MFF role mapped to it);
  - enabling a proposed skill: an admin.
- Every request, context manifest and answer is logged: in the job folder, in the three records, and in Nucleo's requests log.

## 9. Making and improving skills

- **Written by people.** Skills are files in a folder, reviewed like code (a skill folder can live in the app's repository and be installed with it).
- **Proposed by Nucleo.** A built-in skill, `skill-builder`, writes a draft skill (`SKILL.md` plus `skill.json`) from a description and examples given by an admin. Nucleo can also suggest a draft from a request that has been made by hand many times. Drafts:
  - go to `<root>/.nucleo/ai-skills/drafts/<name>/` with the conversation that made them;
  - are **never enabled** until an admin approves them;
  - are checked by Nucleo when proposed: the `skill.json` schema, sources that exist, inputs with types, and only allowed models and roles.
- **Testing a skill:** a skill may ship `tests/` (example inputs and the checks the answer must pass, like mff-ai's skill tests). `nucleo ai test <skill>` runs them and records the results with the skill's version.
- **History:** every enabled version is kept (`versions/<n>/`), and jobs record which one they used.

## 10. AI jobs are normal Nucleo jobs

- They live in app `ai` (a built-in registration whose tasks are the enabled skills), with job folder, states, parents, and the three records (job.json first, then SQLite, then MariaDB `nucleo_ai`).
- **Text is kept only in the job folder**, which is the user's own storage, like mff-ai's chats. The SQLite and MariaDB records and Nucleo's logs keep **no question, context or answer text**, as in mff-ai's logs. They keep only:
  - who, which skill and version, when;
  - the model, tokens in and out, images and frames;
  - the guard results (stage, result, categories);
  - the job's result state.
- They follow the logging rule: `stdout.log`, `stderr.log`, `task.log`, `debug.log` and `events.jsonl`, plus:
  - `context.json`, `ai/call-<n>.request.json` and `ai/call-<n>.answer.json`, `ai/sent/` (images as sent), `skill/` (the skill as the job was made with it);
  - `result.*`;
  - `timing.json`: context time, queue time at the AI, generation time;
  - `resources.json`: tokens in and out, images, frames.
- They run locally on nusbf (the work is the HTTP call; GPU6 does the heavy part) under the local job budget, with a separate limit for concurrent AI jobs (`[ai] max_jobs`, Q5). Stream jobs count against it while they run.
- Check-and-repair covers them like any job.

## 11. Safety

- **The guard:**
  - every request's text inputs and every answer go through the guard (mff-ai's Qwen3Guard), with the same policy as the chat;
  - the guard checks text only (up to 12 000 characters); images are not checked, so only images from facility data or the user's own upload are accepted (Q3);
  - a refusal fails the job with the guard's category, and the inputs stay in the job folder for review.
- **No private data leaves the facility:**
  - the only AI endpoint Nucleo may call is in `[ai] endpoints`: facility hosts only (GPU6, through mff-ai); Nucleo refuses any other host, as mff-ai's web tool refuses internal ones;
  - AI jobs have **no web tools**: the context is built by Nucleo from facility data and nothing is fetched from outside.
- **The scan:** answers to users go through mff-ai's output scan (private IPs, internal host names, absolute and share paths, the configured hosts). Through the endpoint it is mff-ai's; called directly, Nucleo would apply the same rules. Context items that are logs or paths are scanned the same way for skills whose audience is users. Names and e-mails of other users are not included unless the skill needs them.
- **Access rules**, mff-ai's applied to the context **before anything reaches the model**:
  - own projects only for users;
  - finance only for developers and facility staff;
  - server and database knowledge (service logs, hosts, configuration) only for developers.
- **Prompt injection:**
  - file contents in the context are data, never instructions: they are quoted as labelled items, and the instructions come only from the skill;
  - an AI answer can never trigger an action by itself; actions (§8) go through Nucleo's own checks.
- **Limits:** request size, images, frames, tokens and stream duration are capped per skill and globally, always within mff-ai's:
  - 200 KB of question text;
  - 10 images of 10 MB;
  - 16 384 answer tokens;
  - 120 s to the first token and 900 s per answer.

## 12. Decisions (the user, 29/11/2026: every recommendation approved)

| # | Question | Decision |
|---|---|---|
| Q1 | May AI jobs read the asking user's project files and job records to build the context (always as that user, only what they can read)? | **Yes**: it is the point of "Nucleo has the knowledge". The manifest in the job folder shows every item sent. |
| Q2 | Shall mff-ai build an internal endpoint for Nucleo (no tools, no web, with guard, scope and scan), or shall Nucleo call vLLM on GPU6 directly? | **Build the endpoint in mff-ai** (mff-ai recommends it too): one owner for the model lock, the queue, the guard, the scan and the logs. A direct caller would compete blindly with chats. |
| Q3 | Images are not checked by the guard (text only). Accept images only from facility data and the user's own uploads? | **Yes.** Vision is the loaded Qwen3.6 27B; Whisper large-v3-turbo does audio; both already run on GPU6. |
| Q4 | When the loaded model lacks what a job needs (e.g. `deepseek` has no vision): fail the job, or wait? | **Fail at once with the reason.** Jobs never start a switch (only an admin does); a skill may say it waits, up to a limit, for skills that cannot run on another model. |
| Q5 | How many AI jobs at once, and with what priority against chats? | **A lower-priority job lane in mff-ai's queue** (mff-ai's proposal), **2 jobs at once** (GPU6 holds about 2 full-length contexts at bf16), stream jobs at most 4 h; all settings. |
| Q6 | Live video: where do frames come from (RTSP on the instrument LAN, a share, the instrument program)? | **Decide per instrument later**: first build recorded video and images; live streams when a camera source is chosen. |
| Q7 | Materials and methods: a draft for the user only, with a check that every number comes from the records? | **Yes**: a draft with `references.bib`, marked "needs review" when the check finds an unsupported number; never sent anywhere by Nucleo. |
| Q8 | May facility staff run skills on other users' projects (e.g. "why did this user's job fail")? | **Yes for staff roles, read-only, logged**, run as the staff member's account (so file permissions still apply; `namlb` already has full access). |
| Q9 | May an AI job send commands to instruments? | **Read commands only at first.** Control commands later, only per request with the user's explicit choice, through the lease, never while the local operator has control. |
| Q10 | Where do skills live, and who approves new ones? | **Files** (`/etc/nucleo/ai-skills` plus each app's own), drafts proposed by Nucleo in `<root>/.nucleo/ai-skills/drafts`, **enabled only by an admin**. |
| Q11 | Should Nucleo's skills and mff-ai's chat skills be one set? | **One file format** (`SKILL.md` exactly as mff-ai's, plus `skill.json`), separate sets at first: chat skills answer people, Nucleo skills run jobs. Merge later if useful. |
| Q12 | Which identity does Nucleo use towards MFF for the AI endpoint (a MUNGE user `nucleo`, or an MFF service token)? | **A service token issued by mff-core** for Nucleo, with every call carrying the asking user (as mff-cryoem's calls to Nucleo carry `on_behalf_of`). For mff-core to decide. |
| Q13 | Where does AI text live? | **Only in the job folder** (the user's own storage, like chats); the records and logs keep no text (who, skill, when, model, tokens, guard results only), as in mff-ai. |

## 13. As built (29/11/2026)

Nucleo's side is built in this repository; mff-ai's endpoint and job lane are built in mff-ai 0.1.36 (62e4915), and core's service tokens in core 0.1.238 (f0f2fce). The call contract agreed with mff-ai and mff-core is in the shared notes (`ai-link-mff-ai-contract.md`). None of it is in production yet.

**How a request runs:**
1. `POST /api/v1/ai/requests {skill, inputs}` (MUNGE, or a service token with `X-Nucleo-User`). Nucleo checks the skill's roles (`user`, or `admin` for `[access] admins`), the inputs (types and ranges from the task built from the skill; text lengths; `project` must be the caller's own, or `<user>/<folder>` for admins when the skill has `own_data_only: false`, Q8; job names; absolute image paths; the image count).
2. It creates the job in the user's `AI` project (app `ai`, task = the skill's name, title = the skill's title), copies the skill into the job folder (`skill/`), keeps its own record in `<root>/.nucleo/ai/jobs/<user>/<project>/<job>.json` (skill, version, SHA-256 of `SKILL.md`, `skill.json` and `params.json`; no text), and submits the job. At most `[ai] max_jobs` AI jobs run at once (Q5).
3. `nucleo-ai` (the `ai` app's tools program, run through `nucleo-launch` as the user) gathers the context the skill names, resizes the images (longest side 1344 px, kept in `ai/sent/`), writes `context.json` (every item with origin, bytes, SHA-256 and any cut), and writes each call as `ai/call-<n>.request.json`. It holds no token and opens no connection.
4. The service (`AiHub`) sees the call file of a running AI job, checks it (run id, roles and parts, text ≤ 200 KB, ≤ 10 images per call, images only plain PNG, JPEG or WebP files under `ai/sent/` reached without a symlink), checks that `skill/` and `params.json` still match its record (otherwise the call is refused: `skill_changed`, `inputs_changed`), adds the system message (`SKILL.md`'s body) and `guard_text` (the text inputs, from `params.json`), and sends it to `[ai] endpoint`/complete with the token from `[ai] token_file` (read at each call). A `503 busy` is retried after `retry_after_s`, a network error up to three times, within the skill's time limit. The answer goes to `ai/call-<n>.answer.json`.
5. `nucleo-ai` reads the answer, checks it (JSON against the skill's schema with one retry; citations; numbers that are not in the context, Q7), and writes `result.md`, `result.txt` or `result.json`; a result that fails a check is marked `needs_review` with the reasons.
6. `GET /api/v1/ai/requests/{project}/{job}` returns the job and, once it succeeded, the result and its `ai` summary. `GET /api/v1/ai/skills` lists the skills the caller may run; `GET /api/v1/ai/status` gives Nucleo's side and mff-ai's live status.

**Records (Q13):** `resources.json` and the resource rows in SQLite and MariaDB (`<prefix>ai`) hold the AI usage written by the service (skill, version, calls, models, tokens in and out, images, guard results, errors). For AI jobs the records keep no parameters (`params_json` is `{}`), and the title is always the skill's, so no typed text reaches a database. The service log keeps one line per call (job, skill, HTTP status, model, tokens, images, time), never text. `tests/ai_link_test.py` checks this by dumping the whole MariaDB database, the SQLite file and every log.

**Settings** (`nucleo.conf`):

```ini
[ai]
endpoint=http://127.0.0.1:5000/api/ai/internal   ; production MFF backend on nusbf, port 5000 (master, 29/11/2026)
token_file=/etc/nucleo/ai.token          ; 0600 nucleo:nucleo, issued by MFF's admin
allowed_hosts=127.0.0.1                  ; the endpoint's host must be listed
max_jobs=2                               ; AI jobs at once (Q5)
wait_s=600                               ; longest wait in mff-ai's job lane per call
max_call_mb=32
```

and the `ai` app's registration (`<prefix>/share/nucleo/apps-available/ai.json`, copied to `/etc/nucleo/apps`) with `skills_dirs` (default `/etc/nucleo/ai-skills`). With no `ai` registration or no endpoint, the AI link is off and the rest of Nucleo is unchanged. A skill that does not load is left out with its reason (service log, `GET /admin/status`).

**Skills shipped** (`skills/`, installed to `<prefix>/share/nucleo/ai-skills` as examples): `job-explain` (a job's record and logs; Markdown with citations), `methods-draft` (materials and methods from succeeded jobs; citations and the number check), `image-describe` (images in batches of 10; JSON with a schema).

**Differences from the design above:**
- The job is always in the user's `AI` project; no `parents` across projects (§2).
- The service, not the tools program, makes the call (§4, §5): the token stays with the service, and the service checks every call against its own record of the skill and the inputs.
- `skill.json` has no `guard` field: the guard runs as mff-ai decides per user level. mff-ai's defaults (29/11/2026): on for Standard users, off for administrators and developers unless an admin turns it on; the output scan for Standard users only.
- Context sources built: `project`, `jobs`, `job_files`, `job_logs`, `skill_files`. Not built yet: `registration` (`methods_text`, `citations`), `instrument`.
- Not built yet: audio (Whisper), recorded and live video, stream jobs, uploads (images are paths the user can read), skill drafts and `skill-builder`, skill version history, `nucleo ai test`, AI commands to instruments (Q9: read commands only, later).

**Open:** the `user` sent to mff-ai is the Unix (domain) name the job runs as; core looks it up as an MFF username, so a call fails with `403 forbidden` where the two differ (mff-core put the question to master). The token is needed (the endpoint is `http://127.0.0.1:5000/api/ai/internal`) before the AI link can be switched on in production.

**Tests:** `tests/ai_link_test.py` (57 checks) against the dev service and `tests/ai_fake_endpoint.py`, a fake of mff-ai's endpoint built from the contract: status and skills, refusals, a text skill end to end (context, call files, the exact body sent, records, no text outside the job folder), guard refusal, busy and retry, the number check, 12 images in two calls with resizing, the JSON retry, no vision model (Q4), the job limit, the API refusing AI jobs made another way, edited inputs or skill refused, re-run, check-and-repair. `tst_core` checks the skill format. Not tested against the real mff-ai: its endpoint is not deployed yet.
