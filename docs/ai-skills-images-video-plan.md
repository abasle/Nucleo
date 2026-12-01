# Plan: AI conversations from instruments, skills in mff-ai, frames (01/12/2026)

**Status:** a plan only. Nothing here is built. The first version was written on 01/12/2026. It was rewritten the same day with the user's decisions (relayed by master), listed in §1.

Once built, it replaces `docs/ai-link.md` §3, §6, §9 and §13. Each statement is marked as follows:
- **(as built)** for what is in Nucleo 0.15.1 today;
- **(mff-ai)** for what mff-ai answered on 28/11/2026, not re-checked;
- **(estimate)** for a guess not yet measured.

## 0. Where things stand today (as built)

- **Skills.** Nucleo holds skills as folders (`SKILL.md` and `skill.json`) under the `ai` registration's `skills_dirs`, by default `/etc/nucleo/ai-skills`.
  - It builds the system message from `SKILL.md`, gathers the context from the skill's recipe, and checks the answer: JSON schema, citations, numbers.
  - The job keeps a copy of the skill and its SHA-256 (`skill_changed`).
- **Images.**
  - Images are absolute paths on nusbf that the asking user can read. They must be PNG, JPEG or WebP, at most 10 MB each, and at most 10 per call.
  - Only MUNGE users may call `POST /api/v1/ai/requests`.
- **Calls.** Each call to mff-ai is one question and one answer. There is no conversation, no video and no upload.
- **Production.** The AI link is off. There is no `ai.json` registration and no `[ai]` section. mff-ai's internal endpoint is not deployed.
- **Instrument agents** (TemControl, Scouteum):
  - They sign requests with an HMAC key and make outbound HTTP calls only.
  - JSON bodies are at most 256 KiB (4 MiB for `/events` and `/log`).
  - Agents long-poll `/agent/poll` for up to 25 s.

## 1. The user's decisions (01/12/2026)

1. **Nucleo holds no skills.**
   - There is no skill fetching, no cache, no `/etc/nucleo/ai-skills` and no skill check route in Nucleo.
   - Nucleo passes the skill's **name** with the images and data. **mff-ai applies the skill and checks its output.**
   - Skills are stored, edited and listed in the MFF AI module (mff-ai's database).
2. **Instrument AI jobs run as `namlb`**, with the local operator recorded.
3. **One conversation per task.**
   - An AI request from an instrument holds **one AI conversation for the whole task**, until it is finished: several frames, back and forth.
   - **Thinking mode first; fast mode later.**

## 2. What Nucleo does, and what it no longer does

**Nucleo does:**
- relays an instrument's request to mff-ai;
- passes the instrument's frames, measurements and state;
- keeps the conversation's turns in a job folder;
- writes the three records (no text, Q13);
- delivers the answers to the agent and to MFF's instrument GUI;
- enforces access: which instrument, whose account, the limits.

**Nucleo no longer does:**
- read, store or check skills;
- build a system message from `SKILL.md`;
- check answers against a schema, citations or numbers (mff-ai does, per decision 1).

**Removed from Nucleo when this is built** (a breaking change, **0.16.0**, with no fallback):
- `Skill.h/.cpp`;
- `skills_dirs` in the `ai` registration;
- the `skills/` examples, to be given to mff-ai to import if wanted;
- the `skill_changed` check;
- `nucleo-ai`'s schema, citation and number checks;
- the skill-folder parts of `ai-link.md`.

**Open point for master and mff-ai: Nucleo's own data as context.**
- Today, a skill's recipe tells Nucleo which project and job data to gather (`job-explain`, `methods-draft`). With no skills in Nucleo, the recipe cannot come from a skill file.
- Proposed: the **request** names the data as typed inputs (`project`, `jobs`, `job_files`).
  - Nucleo gathers a fixed, documented set for each type: the job record, parameters, times, and log tails within a size cap. It checks that the asker may read it, and sends the items numbered and labelled.
  - mff-ai's skill decides what to do with them.
- This keeps the user's rule that a user sees only their own data, decided in Nucleo before anything reaches the model.
- Instrument conversations (§3) need none of this: their context is what the agent sends.

## 3. AI conversations from instruments

### 3.1 The skill list (from the MFF AI module)

- **`POST /api/v1/instruments/{name}/agent/ai/skills {}`** (signed) returns mff-ai's list as it is.
  - Nucleo asks mff-ai each time and keeps nothing.
  - It passes the instrument's name, so **mff-ai decides which skills an instrument may use** (for example a skill audience `instrument:temcontrol`), and Nucleo holds no list of its own.
- **mff-ai adds** `GET /api/ai/internal/skills?instrument=<name>`, returning `[{name, title, description, version, inputs, output_schema, thinking}]`, called with Nucleo's service token.
- MFF's own pages read the same list from mff-ai directly.
- If mff-ai cannot be reached, the answer is `503 ai_unavailable`.

### 3.2 Opening a conversation

```
POST /api/v1/instruments/temcontrol/agent/ai/conversations
{"skill": "beam-centre", "mode": "suggest" | "loop", "on_behalf_of": "<local operator>",
 "task": "<short text from the operator, optional, ≤ 2 000 chars>",
 "limits": {"max_turns": 40, "max_duration_s": 1800, "idle_s": 300}}
→ 201 {"conversation": "c-…", "job": "AI/J12", "skill": "beam-centre", "skill_version": 7}
```

1. Nucleo checks:
   - the agent's signature and network;
   - the instrument's `ai_user` (today `namlb`, decision 2) and that the AI link is on;
   - the limits, against the instrument's and the service's maxima.
2. Nucleo creates **one AI job** in `ai_user`'s `AI` project and records `on_behalf_of` (the operator) in the job and the records.
   - The job runs until the conversation ends.
   - It counts against `[ai] max_jobs`.
3. Nucleo asks mff-ai to open the conversation:
   - **mff-ai adds** `POST /api/ai/internal/conversations {skill, thinking, user: "namlb", on_behalf_of, purpose: "nucleo:temcontrol/<job>", task}`, answering `{conversation, skill_version}`.
   - **mff-ai holds the conversation** (the messages, the skill as the system message, the model). It returns the skill version it used, which Nucleo records.
   - Nucleo never sees or keeps the skill text.

### 3.3 A turn: one frame (or none) and the agent's data

There is **one turn at a time.** The agent sends a turn, waits for the answer, acts within its own limits, then sends the next turn. This is the "back and forth" of decision 3.

```
POST /api/v1/instruments/temcontrol/agent/ai/conversations/c-…/turns
{"turn": 5, "time": "<ISO 8601 UTC>",
 "image": {"type": "image/jpeg", "b64": "..."},          // optional; at most one frame per turn
 "measurements": {"beam_centroid": [x, y], "offset": [dx, dy], "radius": r, "brightness": b, "saturation": s},
 "state": {...microscope state...},
 "last_action": {"type": "shift_beam", "dx": 12, "dy": -4, "units": "px", "done": true, "error": null},
 "text": "<operator's or agent's note, optional, ≤ 2 000 chars>",
 "wait_s": 0..60}
```

- **`turn`** counts up from 1.
  - Sending the same number again returns the same answer without asking the AI again, so a turn is safe to retry after a network error.
  - A number out of order is refused with `409 turn_out_of_order`.
  - A turn sent while the previous one is still being answered is refused with `409 turn_busy`.
- **Limits.**
  - The body is at most 1 MiB, so a 150 KB JPEG in base64 fits with room to spare.
  - One image per turn: PNG, JPEG or WebP, decoded and checked by Nucleo, at most 10 MB (mff-ai's limit) and 50 Mpx.
  - `measurements`, `state` and `last_action` are free JSON, at most 32 KiB each.
  - Text is checked by mff-ai's guard as mff-ai decides per user level (mff-ai's rule today: off for administrators, which `namlb` is).
- **What Nucleo sends to mff-ai:**
  - **mff-ai adds** `POST /api/ai/internal/conversations/{id}/turns {image, data: {measurements, state, last_action}, text}`.
  - The data goes as labelled data, never as instructions.
  - The answer is `{answer, valid, errors, model, thinking, tokens, times}`.
- **Answers to the turn POST:**
  - `202 {"turn": 5, "pending": true}`, then the answer through `/poll` (below);
  - or, with `wait_s` > 0 and the answer ready in time, `200 {"result": …}` directly.

**The result of a turn:**

```
{"conversation": "c-…", "turn": 5, "skill": "beam-centre", "skill_version": 7,
 "answer": {"frame_id": "…", "observation": "…", "advice": "…",
            "action": {"type": "shift_beam", "dx": 12, "dy": -4, "units": "px"},
            "confidence": "high", "done": false, "stop_reason": null},
 "valid": true, "errors": [],
 "times_ms": {"nucleo": …, "ai_queue": …, "thinking": …, "answer": …, "total": …}}
```

- **The answer's shape is the skill's**, defined and checked in mff-ai. TemControl's proposal (`frame_id, skill, observation, advice, action{type,dx,dy,units}, confidence, done, stop_reason`) is the `beam-centre` skill's output schema.
- An answer mff-ai finds invalid comes with `"valid": false` and its `errors`. Nucleo passes on what mff-ai says.
- **Nucleo never acts on `action`.** It does not interpret it and never sends it as an instrument command. TemControl applies its own allow-list and limits, and the local operator comes first.
- **Thinking.** The thinking text stays in mff-ai, like chats.
  - Nucleo receives and keeps only the final answer and the thinking time and tokens.
  - If mff-ai prefers to return the thinking, it goes only to the job folder, never to the records or logs.
- **Delivery.** In the agent's `/poll` answer as `"ai_results": [...]`. `/poll` is answered at once when a result is ready, as it already is for lease changes. Also into the instrument's stream as an `ai_result` entry, for MFF's TemControl GUI.

### 3.4 Ending a conversation

A conversation ends when:
- the agent closes it (`POST …/conversations/c-…/close {"reason": "done" | "stopped" | "operator"}`);
- a limit is reached (`max_turns`, `max_duration_s`, or `idle_s` with no turn);
- the local operator takes control (§4.1 of instruments.md), when the conversation was in `loop` mode;
- mff-ai ends it.

An answer with `done: true` does not close it. The agent decides, because only the agent knows whether the action worked.

Nucleo then:
- closes mff-ai's conversation;
- writes the job's result (the turns, the reason, and the time of each turn);
- finishes the job: succeeded, cancelled (stopped), or failed with the reason.

### 3.5 The job folder and the records

- **The job folder** (owned by `namlb`, decision 2) holds:
  - `conversation.json` (skill, version, mode, operator, limits);
  - per turn, `turns/<n>.request.json`, `turns/<n>.answer.json` and `turns/<n>.jpg` (the frame as sent);
  - the usual `job.json`, `events.jsonl`, `timing.json` and `resources.json`.
- **The records and logs** keep no text (Q13): instrument, operator, skill and version, turns, tokens, thinking tokens, images, times, the end reason.
- **Frames.** Kept by default, because they are the material for the detector's labels (§4.3). An instrument may set `ai_keep_frames: false`.

### 3.6 One-off questions

A single image with a single answer is a conversation of one turn that the agent closes after it. No separate upload route is needed for instruments.

## 4. Latency, and who closes the centring loop

### 4.1 What to expect (estimate, to be replaced by mff-ai's measurements)

- **Image size.** An 808×608 greyscale frame is roughly 600–1 000 image tokens; 404×304 is about a quarter of that.
- **Thinking mode** (decision 3) adds hundreds to a few thousand tokens before the answer. mff-ai allows 8 192 tokens when thinking.
  - At the speed a 27B model at bf16 produces tokens on one GPU, a thinking turn is likely **about 5–30 s**, not 1–2 s.
  - So **suggest at ≤ 2 s and a loop at ~1 s per step are not reachable in thinking mode.** They become targets for fast mode later.
- **Context.** The conversation's context grows with every turn: a frame is about 1 000 tokens, plus the answers.
  - The 262 144-token context holds many turns. Each turn's reading time grows unless vLLM's prefix caching reuses the earlier turns (mff-ai's setting, not checked).
  - Proposed to mff-ai: keep only the last few frames as images in the conversation, and replace older ones by their `observation` text.
- **Queue.** Jobs share one FIFO queue with chats (8 at once, 1 per person, no priority: mff-ai). A conversation holds one place for its whole life. Whether it needs a lane of its own is mff-ai's decision.

### 4.2 Recommendation

- **First (thinking mode):**
  - suggest mode, the operator in charge, one turn every several seconds;
  - the AI explains and advises;
  - TemControl moves only within its own limits.
- **The closed loop:** TemControl closes it on its **own measured centroid and offset**, which need no AI. The AI conversation advises, checks progress and says `done`. The AI drives each step only when fast mode and mff-ai's timings show about 1 s per turn.
- **Scouteum's loop centring:** a **small detector on the PC** (YOLO-type, tens of ms per frame on CPU: estimate) drives the motion. A conversation with the large model does the slower checks, such as "is there a crystal?", "is it centred?" or "which candidate?". The local operator keeps control, and the loop works when nusbf, GPU6 or the network is busy.

### 4.3 Training the PC detector (later; for the user to decide)

- **Labels.** The saved frames, with each turn's `observation` and `action`, plus the final centred position the agent reports in `last_action`, form a labelled set in the job folders.
- **Pre-labelling.** The large model proposing boxes for unlabelled frames is **not known to work: it must be measured** before relying on it.
- **Training.** An ordinary Nucleo SLURM job on GPUs 0–2, as a task of the instrument app's tools program. Nucleo needs nothing new for it. The output is an ONNX model with its metrics.
- **Getting the model to the PC:** a new signed agent route, `GET …/agent/models/{name}/{version}`.

## 5. Web users (unchanged proposal, not yet decided)

MFF web users who want an AI answer about Nucleo's own data (a failed job, a draft of materials and methods) would use:
- `POST /api/v1/ai/requests {skill, inputs}`, with the skill name passed to mff-ai as in §2;
- and `POST /api/v1/ai/uploads` for an image from their PC.

Both are opened to MFF's service client and run as the `X-Nucleo-On-Behalf-Of` account. Chats about anything else are mff-ai's own and do not involve Nucleo.

## 6. Who builds what

| Who | What |
|---|---|
| mff-ai | skills (store, editor, versions, which instrument may use which); the skill list route; conversations (open, turn, close) with the skill applied and the output checked; thinking now, fast mode later; vision timings; prefix caching and a lane for conversations if needed |
| Nucleo | removal of its skill handling (0.16.0); the agent routes (skills, conversations, turns, close); `ai_user` and limits in the instrument registration; the job folder and records of a conversation; delivery through `/poll` and the stream; typed data inputs for web requests (§2); docs and tests |
| TemControl, Scouteum | the conversation calls; their own action allow-list and limits; TemControl's closed loop on its own measurements; Scouteum's detector; the labels |
| User / master | the open points in §7 |

**Suggested order:**
1. mff-ai's conversation and skill-list routes, with Nucleo's removal of skills, together.
2. Nucleo's agent conversation routes, tried with TemControl in suggest mode, thinking on.
3. Fast mode and the closed loop, once timings are known.
4. Detector, labels and training.

## 7. Still open (for master, mff-ai or the user)

1. **Nucleo's own data as context without skill recipes** (§2): the request names typed data inputs and Nucleo gathers a fixed set for each type? *(Recommended: yes.)*
2. **Which skills an instrument may use:** decided in mff-ai (a skill audience per instrument) rather than in Nucleo's registration? *(Recommended: in mff-ai, so Nucleo holds no list.)*
3. **Conversation limits by default:** 40 turns, 30 min, 5 min idle, one turn at a time? *(Recommended: yes, revisit after the first trials.)*
4. **Frames kept by default** in the job folder for labels (§3.5)? *(Recommended: yes.)*
5. **Thinking text:** kept only in mff-ai (Nucleo gets the final answer only)? *(Recommended: yes.)*
6. **Older frames in a long conversation** replaced by their text (mff-ai's side, §4.1)? *(Recommended: yes, last 3 frames kept as images.)*
7. **Scouteum's loop centring** by a small detector on the PC, with the conversation for checks? *(Recommended: yes.)*
