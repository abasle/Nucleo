#!/usr/bin/env python3
"""Watches (docs/watches.md) against a service of this build.

    tests/watch_test.py BUILD_DIR

Starts its own Nucleo (temporary storage) with one app "watchtest" whose tools program is a script answering the
quick request imagings.completed (a screen answer, {ok, result}) from a file the test rewrites, one [watch.imaging] polling it every 10 s, and a fake
of mff-crystaleye's route in this process. Checks: the first run starts from now (nothing posted), each new item is
posted once with the Bearer token and the item as the body, repeats are not posted again, a 503 is retried and then
sent, a 400 is failed and not retried, duplicate:true is logged, the state survives a restart (cursor, queue), a
failing quick request is logged and shown, GET /watches is for admins, and the service log has a line per event.
"""
import json, os, shutil, socket, stat, subprocess, sys, tempfile, threading, time
import urllib.error, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

BUILD = os.path.abspath(sys.argv[1])
USER = os.environ["USER"]
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:700]}"), flush=True)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


# ---------------------------------------------------------------- fake mff-crystaleye route
TOKEN = "w" * 48
fake = {"posts": [], "status": {}, "seen": set()}
flock = threading.Lock()


class FakeMff(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_POST(self):
        data = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        with flock:
            body = json.loads(data or b"{}")
            fake["posts"].append({"path": self.path, "auth": self.headers.get("Authorization"),
                                  "type": self.headers.get("Content-Type"), "body": body})
            key = body.get("inspection_id")
            queue = fake["status"].get(key, [])
            status = queue.pop(0) if queue else 200
            if self.headers.get("Authorization") != "Bearer " + TOKEN:
                status, answer = 401, {"error": "bad token"}
            elif status == 200:
                answer = {"ok": True, "duplicate": key in fake["seen"]}
                fake["seen"].add(key)
            else:
                answer = {"error": f"status {status}"}
        out = json.dumps(answer).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)


mff_port = free_port()
mff = ThreadingHTTPServer(("127.0.0.1", mff_port), FakeMff)
threading.Thread(target=mff.serve_forever, daemon=True).start()

# ---------------------------------------------------------------- the service, its app and its watch
work = tempfile.mkdtemp(prefix="watch-test-", dir=BUILD)
apps = os.path.join(work, "apps")
os.makedirs(apps)
tools = os.path.join(work, "watch-tools")
answer_file = os.path.join(work, "answer.json")
calls_file = os.path.join(work, "calls.jsonl")
with open(tools, "w") as f:
    f.write(f"""#!/usr/bin/env python3
import json, sys
args = json.loads(sys.stdin.read() or "{{}}")
with open({calls_file!r}, "a") as c:
    c.write(json.dumps({{"argv": sys.argv[1:], "args": args}}) + "\\n")
a = json.load(open({answer_file!r}))
if a.get("fail"):
    print(json.dumps({{"error": a["fail"]}}))
    sys.exit(1)
if a.get("refuse"):
    print(json.dumps({{"ok": False, "message": a["refuse"], "errors": {{}}, "result": None, "events": []}}))
    sys.exit(0)
# A screen answer (docs/tools-guide.md §7), like crystaleye-tools' imagings.completed.
print(json.dumps({{"ok": True, "message": "", "errors": {{}}, "result": a, "events": []}}))
""")
os.chmod(tools, 0o755)
with open(os.path.join(apps, "watchtest.json"), "w") as f:
    json.dump({"schema": 1, "app": "watchtest", "name": "Watch test", "version": "1.0.0", "nucleo_min_version": "0.1.0",
               "tools_program": tools, "project_model": "many_jobs", "main_task": None,
               "quick_requests": ["imagings.completed"]}, f)
token_file = os.path.join(work, "signal.token")
with open(token_file, "w") as f:
    f.write(TOKEN + "\n")
os.chmod(token_file, 0o600)
port = free_port()
conf = os.path.join(work, "nucleo.conf")
with open(conf, "w") as f:
    f.write(f"""[storage]
root={work}/storage
[http]
listen=127.0.0.1
port={port}
allowed_networks=127.0.0.1/32
[apps]
registration_dirs={apps}
[local]
max_cpus=2
max_jobs=2
[access]
admins={USER}
users_group=DomainUsers
[paths]
nucleo_run={BUILD}/src/run/nucleo-run
nucleo_launch={BUILD}/src/launch/nucleo-launch
plugins={BUILD}/plugins
[watch.imaging]
app=watchtest
quick=imagings.completed
user={USER}
key=inspection_id
every_s=10
url=http://127.0.0.1:{mff_port}/mff-api/crystaleye/internal/imaging-completed
token_file={token_file}
retry_hours=1
""")
os.makedirs(f"{work}/storage")
env = dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf)
BASE = f"http://127.0.0.1:{port}/api/v1"
state_dir = f"{work}/storage/.nucleo/watches/imaging"
svc = None
svc_log = os.path.join(work, "service.out")


def start():
    global svc
    svc = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf, "serve"],
                           stdout=open(svc_log, "a"), stderr=subprocess.STDOUT, env=env)
    for _ in range(100):
        try:
            with urllib.request.urlopen(BASE + "/health", timeout=2):
                return True
        except Exception:
            time.sleep(0.2)
    return False


def stop():
    svc.terminate()
    svc.wait(timeout=20)


def call(path, munge=True):
    req = urllib.request.Request(BASE + path)
    if munge:
        cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
        req.add_header("Authorization", "Munge " + cred)
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def answer(cursor, items=None, fail=None, refuse=None):
    tmp = answer_file + ".tmp"
    with open(tmp, "w") as f:
        json.dump({"fail": fail} if fail else {"refuse": refuse} if refuse else {"cursor": cursor, "items": items or []}, f)
    os.replace(tmp, answer_file)


def events():
    try:
        with open(f"{state_dir}/signals.jsonl") as f:
            return [json.loads(l) for l in f if l.strip()]
    except FileNotFoundError:
        return []


def calls():
    try:
        with open(calls_file) as f:
            return [json.loads(l) for l in f if l.strip()]
    except FileNotFoundError:
        return []


def wait_for(cond, timeout=40):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.25)
    return False


def item(key, n=96):
    return {"inspection_id": key, "barcode": "BC" + key, "plate_name": "Plate " + key, "completed_at": "2026-12-09T11:34:58Z",
            "image_count": n, "owner_email": "owner@example.org", "owner_name": "Owner"}


def posts_of(key):
    with flock:
        return [p for p in fake["posts"] if p["body"].get("inspection_id") == key]


try:
    answer("2026-12-09T12:00:00Z", [item("old1"), item("old2")])
    check("service is up with a watch", start())
    # 1. First run: the cursor is null, the answer's items are not signalled.
    check("the first poll runs within 15 s", wait_for(lambda: any(e["event"] == "started" for e in events()), 20), events())
    c = calls()
    check("the quick request ran as the watch's user with cursor null", c and c[0]["args"] == {"cursor": None}
          and "imagings.completed" in c[0]["argv"], c)
    st = [e for e in events() if e["event"] == "started"]
    check("first run: started, the items of that answer skipped, none posted",
          st and st[0]["skipped"] == ["old1", "old2"] and st[0]["cursor"] == "2026-12-09T12:00:00Z" and not fake["posts"], (st, fake["posts"]))

    # 2. New items: each posted once, Bearer token, the item as the body.
    answer("C1", [item("old1"), item("A"), item("B", 288)])
    check("A and B posted after the next poll", wait_for(lambda: posts_of("A") and posts_of("B"), 20), fake["posts"])
    pa = posts_of("A")
    check("the post: path, Bearer token, JSON, the item as it is", pa and pa[0]["path"] == "/mff-api/crystaleye/internal/imaging-completed"
          and pa[0]["auth"] == "Bearer " + TOKEN and pa[0]["type"] == "application/json" and pa[0]["body"] == item("A"), pa)
    check("the second poll was asked with the first answer's cursor", any(x["args"] == {"cursor": "2026-12-09T12:00:00Z"} for x in calls()), calls())
    check("old1 (seen on the first run) is never posted", not posts_of("old1"), fake["posts"])
    check("sent events for A and B", wait_for(lambda: {e.get("key") for e in events() if e["event"] == "sent"} >= {"A", "B"}, 5), events())

    # 3. Repeats are not posted; 503 is retried, 400 failed, duplicate:true logged.
    with flock:
        fake["status"]["C"] = [503]
        fake["status"]["D"] = [400]
        fake["seen"].add("E")
    answer("C2", [item("A"), item("B"), item("C"), item("D"), item("E")])
    check("C, D and E posted once each", wait_for(lambda: posts_of("C") and posts_of("D") and posts_of("E"), 20), fake["posts"])
    check("A and B not posted again", wait_for(lambda: len([x for x in calls() if x["args"].get("cursor") == "C2"]) >= 1, 20)
          and len(posts_of("A")) == 1 and len(posts_of("B")) == 1, fake["posts"])
    ev = events()
    r = [e for e in ev if e["event"] == "retry" and e.get("key") == "C"]
    check("C: 503 -> retry with next_try about 30 s later", r and r[0]["http"] == 503 and r[0]["attempt"] == 1 and "next_try" in r[0], ev)
    check("D: 400 -> failed", any(e["event"] == "failed" and e.get("key") == "D" and e["http"] == 400 for e in ev), ev)
    check("E: duplicate:true -> duplicate", any(e["event"] == "duplicate" and e.get("key") == "E" for e in ev), ev)
    st, w = call("/watches")
    q = w["watches"][0]["queue"] if st == 200 else []
    check("GET /watches (admin): C queued with 1 attempt, cursor C2", st == 200 and [x["key"] for x in q] == ["C"] and q[0]["attempts"] == 1
          and w["watches"][0]["cursor"] == "C2", w)

    # 4. Restart while C waits: the queue and the cursor are kept; C is sent after the backoff.
    stop()
    saved = json.load(open(f"{state_dir}/state.json"))
    check("state.json holds the cursor, the keys and the queue", saved["cursor"] == "C2" and [o["key"] for o in saved["outbox"]] == ["C"]
          and set(saved["seen"]) >= {"old1", "old2", "A", "B", "C", "D", "E"}, saved)
    n_calls = len(calls())
    check("service restarts", start())
    check("after the restart, the first poll uses the saved cursor", wait_for(lambda: len(calls()) > n_calls, 20)
          and calls()[n_calls]["args"] == {"cursor": "C2"}, calls()[n_calls:])
    check("C is sent after its backoff, on attempt 2", wait_for(lambda: any(e["event"] == "sent" and e.get("key") == "C" for e in events()), 45)
          and len(posts_of("C")) == 2 and [e for e in events() if e["event"] == "sent" and e.get("key") == "C"][0]["attempt"] == 2, events())
    check("D was not retried", len(posts_of("D")) == 1, posts_of("D"))

    # 5. A failing quick request: logged, shown, nothing posted; then it recovers.
    answer(None, fail="Formulatrix database unreachable")
    check("poll_failed logged with the tools' error", wait_for(lambda: any(e["event"] == "poll_failed" and "unreachable" in e.get("error", "") for e in events()), 20), events())
    st, w = call("/watches")
    check("GET /watches shows the poll error", st == 200 and "unreachable" in (w["watches"][0]["poll_error"] or ""), w)
    answer(None, refuse="not_allowed: staff only")
    check("ok:false is poll_failed with the program's message", wait_for(lambda: any(e["event"] == "poll_failed" and e.get("error") == "refused: not_allowed: staff only" for e in events()), 20), events())
    answer("C3", [item("F")])
    check("after recovery F is sent and poll_ok logged", wait_for(lambda: any(e["event"] == "sent" and e.get("key") == "F" for e in events()), 20)
          and any(e["event"] == "poll_ok" for e in events()), events())

    # 6. Token file readable by others: not sent, retried.
    os.chmod(token_file, 0o644)
    answer("C4", [item("G")])
    check("a token file readable by others: G not posted, retried", wait_for(lambda: any(e["event"] == "retry" and e.get("key") == "G" and "0600" in e.get("error", "") for e in events()), 20)
          and not posts_of("G"), events())
    os.chmod(token_file, 0o600)

    # 7. Access and the service log.
    st, _ = call("/watches", munge=False)
    check("GET /watches without credentials: refused", st in (401, 403), st)
    out = open(svc_log).read()
    check("the service log has the watch's lines", all(s in out for s in ["watch imaging on:", "watch imaging: started", "watch imaging: sent key=A",
                                                                            "watch imaging: retry key=C", "watch imaging: failed key=D",
                                                                            "watch imaging: duplicate key=E", "watch imaging: poll_failed"]), out[-3000:])
finally:
    if svc and svc.poll() is None:
        stop()
    mff.shutdown()

ok = all(results)
print(f"{sum(results)}/{len(results)} checks passed")
if ok:
    shutil.rmtree(work, ignore_errors=True)
sys.exit(0 if ok else 1)
