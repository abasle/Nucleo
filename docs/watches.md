# Watches (0.28.0)

A watch is the service polling an app's quick request on a timer and posting each new item it answers, once, to an MFF route. The first one is CrystalEye's completed imagings. mff-crystaleye receives them and e-mails the plate's owner (the user's order via master, 09/12/2026). The watch runs in the service, so no window needs to be open.

## 1. Configuration (`nucleo.conf`)

```ini
[watch.crystaleye_imaging]
app=crystaleye
quick=imagings.completed
user=namlb
key=inspection_id
every_s=300
url=http://127.0.0.1:5000/mff-api/crystaleye/internal/imaging-completed
token_file=/etc/nucleo/crystaleye-signal.token
retry_hours=48
```

- `user`: the Unix user the quick request runs as, through `nucleo-launch` like any quick request (the service account has no access to the app's databases).
- `key`: the item field that identifies an item: a non-empty string of at most 200 characters.
- `every_s` ≥ 10. The first poll is 5 s after the service starts.
- `url`: one POST per item. The header is `Authorization: Bearer <token>`, the body is the item as the tools program gave it (at most 64 KiB), and the timeout is 15 s.
- `token_file`: issued by MFF and installed by root, mode 0600, owned by the service account. It is read at every post, so a new token needs no restart. If the file is missing, empty or readable by others, the post is not sent and is retried.
- A local Nucleo reads `[watch.*]` from its `--table-targets` file.

## 2. The quick request's contract

Arguments: `{"cursor": <string or null>}`. The answer is a screen answer (`docs/tools-guide.md` §7, built with `ScreenAnswer`): `{"ok": true, "message", "errors", "result": {"cursor": "<string>", "items": [<object>…]}, "events"}`, at most 1000 items. `"ok": false` is a failed poll whose error is `refused: <message>` (for example crystaleye's `not_allowed` for a user who is not staff).

- `cursor` null (the first run): the program answers its current cursor ("now"). Items in that first answer are recorded as seen and never posted (`started` event, `skipped` list). The watch therefore starts from now.
- After that, Nucleo passes the last answer's cursor back. The program may answer items again (an overlap); Nucleo posts only keys it has not seen. Seen keys are kept 90 days.
- A failed request (tools error, time-out, a bad answer) changes nothing; the next poll asks again with the same cursor.

CrystalEye's `imagings.completed` (crystaleye 1.0.71):
- The cursor is a UTC time.
- It reads from the cursor minus 1 h.
- An item is `{inspection_id, barcode, plate_name, completed_at (UTC, Z), image_count, owner_name, owner_email}`.
- "Completed" means a RockImager `ImagingLog` row with ControlState 2 and its EndTime. ControlState 2 meaning a normal finish is CrystalEye's inference.
- Only staff may call it, because the answer holds e-mail addresses.

## 3. Posting and retries

Items are posted one at a time, oldest queued first. The state is written before any new item is posted.

| Answer | Event | Then |
|---|---|---|
| 2xx | `sent`, or `duplicate` when the body has `"duplicate": true` | done |
| 400, 413, 422, or an item over 64 KiB | `failed` | not retried |
| anything else, no answer, time-out, no usable token | `retry` | again after 30 s, doubling to at most 30 min, for `retry_hours` from when it was queued; then `abandoned` |

Never sent twice:
- A key is queued only once.
- A queued item is retried after a restart (the queue is in `state.json`).
- A retry after an answer that was lost relies on the receiver's duplicate check. mff-crystaleye records each `inspection_id` once and answers `duplicate: true` to a repeat.

## 4. Records

- `<root>/.nucleo/watches/<name>/state.json`: `cursor`, `seen` (key → when queued), and `outbox` (key, item, queued_at, next_try, attempts). Written atomically.
- `<root>/.nucleo/watches/<name>/signals.jsonl`: one line per event, with `at` (UTC): `started`, `queued`, `sent`, `duplicate`, `retry` (with `next_try`), `failed`, `abandoned`, `poll_failed`, `poll_ok`, `bad_item`. Lines for posts have `key`, `attempt`, `http`, `ms` and `error` or the answer.
- The service log has one line per event, `watch <name>: <event> key=… http=… attempt=…`. A `poll_failed` is written there only when its error changes; every one goes to `signals.jsonl`.
- `GET /api/v1/watches` (admins): each watch's settings, cursor, last poll, last good poll, current poll error, the number of seen keys, and the queue.

## 5. Tests

`tests/watch_test.py` (ctest `watch`, 26 checks) runs a service of the build with a script as the tools program and a fake of mff-crystaleye's route. It checks:
- the first run;
- one post per new item, with the token and the body;
- that repeats are not posted;
- a 503 retried and then sent;
- a 400 failed and not retried;
- `duplicate`;
- the state across a restart;
- a failing quick request;
- a token file readable by others;
- `GET /watches`;
- the service log lines.
