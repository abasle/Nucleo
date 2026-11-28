#!/usr/bin/env python3
"""Instrument log and sessions (docs/instruments.md §5.1, §6.1) against a running Nucleo.

    tests/instrument_log_test.py http://127.0.0.1:8741 build/dev-instruments/temcontrol.key store
    (restart Nucleo, optionally after deleting <data_dir>/temcontrol/log/log.sqlite)
    tests/instrument_log_test.py http://127.0.0.1:8741 build/dev-instruments/temcontrol.key after-restart

`store` keeps the ids it sent in /tmp (or $NUCLEO_TEST_STATE) for `after-restart`.
"""
import base64, hashlib, hmac, json, os, subprocess, sys, time, urllib.error, urllib.request, uuid

BASE = sys.argv[1].rstrip("/") + "/api/v1"
AGENT = os.path.basename(sys.argv[2]).removesuffix(".key")  # the instrument named by its key file
KEY = base64.b64decode(open(sys.argv[2]).read().strip())
PHASE = sys.argv[3]
STATE = os.environ.get("NUCLEO_TEST_STATE", "/tmp/nucleo-log-test-%s-%d.json" % (AGENT, os.getuid()))
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:400]}"), flush=True)


def call(method, path, body=None, agent=False):
    data = json.dumps(body).encode() if body is not None else b""
    req = urllib.request.Request(BASE + path, data=data if method != "GET" else None, method=method)
    req.add_header("Content-Type", "application/json")
    if agent:
        ts, nonce = str(int(time.time())), str(uuid.uuid4())
        canonical = "\n".join([method, "/api/v1" + path, ts, nonce, hashlib.sha256(data).hexdigest()]).encode()
        sig = base64.b64encode(hmac.new(KEY, canonical, hashlib.sha256).digest()).decode()
        req.add_header("Authorization", f"Nucleo-HMAC instrument={AGENT}, ts={ts}, nonce={nonce}, sig={sig}")
    else:
        cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
        req.add_header("Authorization", "Munge " + cred)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def ev(kind, session, **data):
    now = time.time()
    stamp = time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime(now)) + ".%03dZ" % int((now % 1) * 1000)
    time.sleep(0.002)
    return {"id": str(uuid.uuid4()), "time": stamp, "kind": kind,
            "command_id": "", "data": dict(data, session=session)}


TC = f"/instruments/{AGENT}"
LOG = TC + "/agent/log"

if PHASE == "store":
    s0, s1, s2 = str(uuid.uuid4()), str(uuid.uuid4()), str(uuid.uuid4())
    stream_before = call("GET", TC)[1]["last_seq"]
    call("POST", TC + "/agent/hello", {"agent": "log-test", "version": "0", "commands": []}, agent=True)
    # A run that never closed (s0), then a clean run (s1), then a run reporting s0 as unclean (s2).
    batch0 = [ev("session_start", s0, version="test"), ev("sky_command", s0, text="first run")]
    s, r = call("POST", LOG, {"events": batch0}, agent=True)
    check("batch stored", s == 200 and r["added"] == 2 and r["duplicates"] == 0, r)
    lines = [ev("session_start", s1, version="test")] + [ev("sky_command", s1, n=i, text="x" * 200) for i in range(3)]
    s, r = call("POST", LOG, {"events": lines}, agent=True)
    check("4 lines added", s == 200 and r["added"] == 4, r)
    s, r = call("POST", LOG, {"events": lines[1:3] + [{"kind": "x", "data": {}}, {"id": "y", "data": {}}]}, agent=True)
    check("resent ids are duplicates; lines without id or kind are rejected",
          r.get("added") == 0 and r.get("duplicates") == 2 and len(r.get("rejected", [])) == 2, r)
    big = {"window": {"geometry": [0, 0, 1920, 1080]}, "tabs": ["a"] * 50, "samples": [{"slot": i, "name": "s" * 50} for i in range(400)]}
    end = ev("session_end", s1, **big)
    s, r = call("POST", LOG, {"events": [end]}, agent=True)
    check("session_end with a session file stored", s == 200 and r["added"] == 1, r)
    s, r = call("POST", LOG, {"events": [ev("session_start", s2), ev("previous_session_unclean", s2, previous_session=s0)]}, agent=True)
    check("previous_session_unclean stored", s == 200 and r["added"] == 2, r)

    huge = ev("note", s2, text="h" * (300 * 1024))
    s, r = call("POST", LOG, {"events": [huge, ev("note", s2, text="small")]}, agent=True)
    check("a line over 256 KiB is rejected by id, the rest stored",
          s == 200 and r.get("added") == 1 and [x["id"] for x in r.get("rejected", [])] == [huge["id"]], (s, r.get("added"), r.get("rejected")))

    s, sess = call("GET", TC + "/sessions?limit=10")
    by = {x["session"]: x for x in sess["sessions"]}
    check("sessions listed newest first", s == 200 and [x["session"] for x in sess["sessions"][:3]] == [s2, s1, s0], [x["session"] for x in sess["sessions"][:3]])
    check("clean run: started, ended, 5 lines, session file", by[s1]["ended"] and by[s1]["events"] == 5 and by[s1]["has_session_file"] and not by[s1]["unclean"], by[s1])
    check("unclean run marked, never ended", by[s0]["unclean"] and by[s0]["ended"] is None, by[s0])
    s, one = call("GET", TC + f"/sessions/{s1}")
    check("GET one session", s == 200 and one["session"] == s1, one)
    s, f = call("GET", TC + f"/sessions/{s1}/file")
    check("session file returned whole", s == 200 and f == dict(big, session=s1), (s, len(json.dumps(f))))
    s, lg = call("GET", TC + f"/log?session={s1}")
    kinds = [x["kind"] for x in lg["entries"]]
    check("log of one session, in order", kinds == ["session_start", "sky_command", "sky_command", "sky_command", "session_end"], kinds)
    seqs = [x["seq"] for x in lg["entries"]]
    check("log seq increasing", seqs == sorted(seqs) and len(set(seqs)) == len(seqs), seqs)
    check("session_end line points to the file", lg["entries"][-1]["data"].get("session_file") == "session_end.json", lg["entries"][-1])
    s, k = call("GET", TC + f"/log?kind=previous_session_unclean&after={seqs[0] - 1}")
    check("filter by kind", [x["session"] for x in k["entries"]] == [s2], k)
    s, tail = call("GET", TC + f"/log?after={lg['last_seq']}")
    check("after = last_seq gives nothing new", tail["entries"] == [], tail)
    s, st = call("GET", TC + f"/stream?after={stream_before}&limit=100")
    notices = [(e["data"].get("kind"), e["data"].get("session")) for e in st["entries"] if e["type"] == "event"]
    check("live stream has session notices only (no log lines)",
          (("session_start", s1) in notices and ("session_end", s1) in notices and not any(k == "sky_command" for k, _ in notices)), notices)
    s, status = call("GET", TC)
    check("status reports log counts", status["log"]["events"] >= 10 and status["log"]["sessions"] >= 3, status.get("log"))

    bigend = ev("session_end", str(uuid.uuid4()), samples=["s" * 1000] * 1500)
    s, r = call("POST", LOG, {"events": [bigend]}, agent=True)
    check("session_end up to 2 MiB accepted (1.5 MB session file)", s == 200 and r.get("added") == 1, (s, r))

    # Simulator: its runs and command lines are in its own log.
    call("POST", "/instruments/temcontrol-sim/commands", {"request_id": str(uuid.uuid4()), "command": "get_state"})
    time.sleep(1.5)
    s, simlog = call("GET", "/instruments/temcontrol-sim/log?kind=sim_command&limit=5000")
    check("simulator logs its commands", s == 200 and any(x["data"].get("command") == "get_state" for x in simlog["entries"]), simlog.get("entries", [])[-1:])

    # Volume: 30 000 lines in batches of 300 (TemControl's batch size).
    s3 = str(uuid.uuid4())
    t = time.time()
    sent = 0
    for b in range(100):
        stamp = time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime())
        batch = [{"id": str(uuid.uuid4()), "time": stamp, "kind": "sky_change", "command_id": "",
                  "data": {"session": s3, "n": b * 300 + i, "text": "reading " + "y" * 150}} for i in range(300)]
        s, r = call("POST", LOG, {"events": batch}, agent=True)
        if s != 200 or r["added"] != 300:
            check("volume batch", False, r)
            break
        sent += 300
    dt = time.time() - t
    check(f"30 000 lines stored in {dt:.1f} s ({sent / dt:.0f} lines/s)", sent == 30000, sent)
    s, one = call("GET", TC + f"/sessions/{s3}")
    check("volume session has 30 000 lines", one.get("events") == 30000, one)
    json.dump({"s1": s1, "lines": lines, "end": end, "s3": s3}, open(STATE, "w"))

elif PHASE == "after-restart":
    st = json.load(open(STATE))
    s, r = call("POST", LOG, {"events": st["lines"] + [st["end"]]}, agent=True)
    check("after a restart, resent ids are duplicates", r.get("added") == 0 and r.get("duplicates") == 5, r)
    s, one = call("GET", TC + f"/sessions/{st['s1']}")
    check("session still has 5 lines", one.get("events") == 5 and one.get("has_session_file"), one)
    s, one = call("GET", TC + f"/sessions/{st['s3']}")
    check("volume session still has 30 000 lines", one.get("events") == 30000, one)

print(f"\n{sum(results)}/{len(results)} passed")
sys.exit(0 if all(results) else 1)
