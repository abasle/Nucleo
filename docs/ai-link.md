# Nucleo and the AI — design (draft for the user's approval, 28/11/2026)

**Status:** design only; no code until the user approves it.

**The user's request (28/11/2026):** "we need nucleo as well to communicate with the ai. Requests will be sent to nucleo and nucleo will give some jobs to ai like analysing an image or a video stream or making material and methods or other text. The idea is that nucleo will have the knowledge to build context, and also really be like a skill telling the ai what to do. Possibly also having the ability to build skills."

**What is known of the AI side** comes from the mff-ai session's evidence notes (26–27/11/2026), not yet confirmed with mff-ai:
- the facility's own AI runs on NUSBF-GPU6 with vLLM:
  - Qwen3.6 27B (bf16 or FP8), 262 144 tokens of context;
  - other models switchable one at a time (Mistral Small 3.2 24B, DeepSeek R1 Distill 32B); a switch takes 1–3 min;
- a guard model, Qwen3Guard-Gen-0.6B, checks question, scope and answer;
- mff-ai has chat skills (`SKILL.md` with name and description, plus reference files), a per-answer skill log, a scan that hides IPs, hosts and paths from users, and web tools with address checks;
- whether a vision model and whisper are available is **not known yet** (asked).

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

- `POST /api/v1/ai/requests` takes `{"skill": "<name>", "inputs": {...}, "project": "<folder>"?, "job": "J12"?, "instrument": "<name>"?, "on_behalf_of": "..."}` and returns `202 {"job": {...}}`.
- The job goes into the asking user's project:
  - the given one, for "write the methods of P3";
  - otherwise the user's `AI` project, created on first use: `<root>/<user>/ai/P<n>_AI_<ddmmyy>`.
- It is listed with the project's jobs, with `parents` = the jobs it read. guida-MX and CrystalEye show it as a job behind the scenes.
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
<skill>/SKILL.md        frontmatter + instructions (the same front matter as mff-ai's skills, so one format)
<skill>/skill.json      what Nucleo needs to run it (below)
<skill>/files/...       reference files (tables, examples, templates), read by Nucleo into the context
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
 "guard": {"question": true, "answer": true},
 "limits": {"timeout_s": 300, "context_tokens": 60000}}
```

- **`inputs`**: checked the way instrument commands are (types, ranges, choices); an unknown input is refused.
- **`context`**: the recipe of what Nucleo gathers (§4). The skill names sources; it never reads anything itself.
- **`output`**:
  - `markdown`, `text` or `json`; for `json`, a JSON Schema that Nucleo validates, retrying once with the validation error, then failing the job;
  - `must_cite_context`: the answer refers to the context's numbered items, so a reader can trace every statement.
- **`model`**:
  - `kind` is `text`, `vision` or `audio` (§6);
  - `prefer` names a model; when another is loaded, the skill says whether to wait for a switch or use the loaded one (open question Q4).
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
  - `ai_request.json`: the exact messages, model, parameters;
  - `context.json`: the manifest of items, with origin, bytes, SHA-256 and cut;
  - the inputs.
  A person can see exactly what the AI saw.
- No source reads a database directly (tools never touch a database, design §10). Records come from the files Nucleo itself writes.

## 5. Calling the AI

- Recommended: **through mff-ai** (Q2), so that one place owns:
  - the GPU and its model switching (one model at a time);
  - the guard and the scan;
  - the usage log and the per-skill log.
  Nucleo then holds no model endpoint or guard settings of its own.
- mff-ai would offer Nucleo a small internal endpoint taking `{model kind/prefer, messages, images, max_tokens, temperature, guard flags, purpose: "nucleo:<skill>", user, job}`, with no tools and no web, answering `{text, model, tokens, guard results, timing}`.
- Nucleo authenticates as the `nucleo` service. To be agreed with mff-ai.
- The other way: Nucleo calls vLLM on GPU6 directly, with the guard called by Nucleo. That would duplicate the guard, the model switching and the logs, and is the fallback if mff-ai cannot offer the endpoint.
- Every answer goes into the job folder:
  - `ai_answer.json`: raw answer, model, tokens, guard results, times;
  - `result.md` or `result.json`: checked against the output format.
  Then the job finishes: succeeded, or failed with the reason (guard refusal, invalid output, timeout, AI unavailable).

## 6. Images and video streams

- **Images** (a drop image from CrystalEye, a grid square, a diffraction image rendered to PNG):
  - `inputs` of type `image`, by path (a file the user can read) or uploaded;
  - Nucleo resizes to the model's limit (e.g. longest side 1344 px), keeps the original's SHA-256 and the sent copy in the job folder, and sends it to a vision model;
  - many images (a plate of 96 drops) are batched in one job, with one answer per image in `result.json`.
- **Recorded video** (a file):
  - frames are sampled by `nucleo-ai` with ffmpeg: every N seconds, or on scene change, up to a frame budget;
  - frames are analysed as images; the result is per frame, plus a summary.
- **Live video** (a camera stream or an instrument's live view):
  - a **stream job**, which runs until stopped or until `limits.max_duration_s`;
  - it samples a frame every `interval_s`, analyses it, and writes each result to `results.jsonl`;
  - it posts a Nucleo event per result, which the GUI follows with the job's live log;
  - frames are kept only when the skill says so.
  - The video itself does not go through the instrument channel (TemControl and Scouteum both plan it outside). Where the stream comes from (RTSP on the instrument LAN, files on a share) is open question Q6.
- **Audio** (whisper): a transcript job (dictated notes, recorded meetings) is a skill with `model.kind: audio`, if whisper is offered (Q3).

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
- They follow the logging rule: `stdout.log`, `stderr.log`, `task.log`, `debug.log` and `events.jsonl`, plus:
  - `ai_request.json`, `context.json` and `ai_answer.json`;
  - `result.*`;
  - `timing.json`: context time, queue time at the AI, generation time;
  - `resources.json`: tokens in and out, images, frames.
- They run locally on nusbf (the work is the HTTP call; GPU6 does the heavy part) under the local job budget, with a separate limit for concurrent AI jobs (`[ai] max_jobs`, Q5). Stream jobs count against it while they run.
- Check-and-repair covers them like any job.

## 11. Safety

- **The guard:**
  - every request's text inputs and every answer go through the guard (mff-ai's Qwen3Guard), with the same policy as the chat;
  - images are not guard-checked by a text guard (Q3: whether mff-ai has an image check);
  - a refusal fails the job with the guard's category, and the inputs stay in the job folder for review.
- **No private data leaves the facility:**
  - the only AI endpoint Nucleo may call is in `[ai] endpoints`: facility hosts only (GPU6, through mff-ai); Nucleo refuses any other host, as mff-ai's web tool refuses internal ones;
  - AI jobs have **no web tools**: the context is built by Nucleo from facility data and nothing is fetched from outside.
- **The scan:**
  - context items are passed through the same scan as mff-ai's answers when the skill is for users (IPs, hosts, internal paths replaced by labels);
  - names and e-mails of other users are not included unless the skill needs them.
- **Prompt injection:**
  - file contents in the context are data, never instructions: they are quoted as labelled items, and the instructions come only from the skill;
  - an AI answer can never trigger an action by itself; actions (§8) go through Nucleo's own checks.
- **Limits:** request size, images, frames, tokens and stream duration are capped per skill and globally.

## 12. Open questions for the user (with recommendations)

| # | Question | Recommendation |
|---|---|---|
| Q1 | May AI jobs read the asking user's project files and job records to build the context (always as that user, only what they can read)? | **Yes**: it is the point of "Nucleo has the knowledge". The manifest in the job folder shows every item sent. |
| Q2 | Does Nucleo call the AI through mff-ai, or call vLLM on GPU6 directly? | **Through mff-ai**: one owner for models, guard, scan and usage logs. Direct only if mff-ai cannot offer the endpoint. |
| Q3 | Which models: a vision model for images and frames? whisper for audio? | **To confirm with mff-ai.** Images need a vision model loaded; recommend one vision-capable model kept available, so that image jobs do not wait for a switch. |
| Q4 | When the skill's preferred model is not loaded: wait for a switch, use the loaded one, or fail? | **Use the loaded model** when it has the needed kind (text/vision). Wait only for skills that require a specific model, and never switch models for a background job while people are chatting (mff-ai decides switches). |
| Q5 | How many AI jobs at once, and how long may a stream job run? | **2 at once** (GPU6 serves about 2 long contexts at bf16), stream jobs at most 4 h, both settings. |
| Q6 | Live video: where do frames come from (RTSP on the instrument LAN, a share, the instrument program)? | **Decide per instrument later**: first build recorded video and images; live streams when a camera source is chosen. |
| Q7 | Materials and methods: a draft for the user only, with a check that every number comes from the records? | **Yes**: a draft with `references.bib`, marked "needs review" when the check finds an unsupported number; never sent anywhere by Nucleo. |
| Q8 | May facility staff run skills on other users' projects (e.g. "why did this user's job fail")? | **Yes for staff roles, read-only, logged**, run as the staff member's account (so file permissions still apply; `namlb` already has full access). |
| Q9 | May an AI job send commands to instruments? | **Read commands only at first.** Control commands later, only per request with the user's explicit choice, through the lease, never while the local operator has control. |
| Q10 | Where do skills live, and who approves new ones? | **Files** (`/etc/nucleo/ai-skills` plus each app's own), drafts proposed by Nucleo in `<root>/.nucleo/ai-skills/drafts`, **enabled only by an admin**. |
| Q11 | Should Nucleo's skills and mff-ai's chat skills be one set? | **One file format** (`SKILL.md` front matter), separate sets at first: chat skills answer people, Nucleo skills run jobs. Merge later if useful. |
