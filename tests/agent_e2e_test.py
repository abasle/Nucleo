#!/usr/bin/env python3
"""nucleo-agent and nucleo-app end to end: the template instrument's server (chillerd) as the agent of
the dev instrument "chiller" in a running Nucleo (docs/instrument-apps.md).

    tests/agent_e2e_test.py http://127.0.0.1:8741 build/dev-instruments/chiller.key build/templates/instrument/bin

Covers:
- the clock correction from a 401 (chillerd started with a clock 400 s wrong);
- hello with the registry's command list (control flags, ranges);
- state with stale handling;
- read and control commands through Nucleo, argument checks in the agent;
- the lease, and the local operator taking control;
- log lines and the run session in Nucleo;
- the outbox kept on disk while the link is off, sent after a restart;
- goodbye.
"""
import json, os, subprocess, sys, tempfile, time, urllib.error, urllib.request, uuid

BASE = sys.argv[1].rstrip("/") + "/api/v1"
KEY = os.path.abspath(sys.argv[2])
BIN = os.path.abspath(sys.argv[3])
CHILLERD, CTL = f"{BIN}/chillerd", f"{BIN}/chillerctl"
I = "/instruments/chiller"
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:600]}"), flush=True)


def call(method, path, body=None):
    req = urllib.request.Request(BASE + path, data=json.dumps(body).encode() if body is not None else None, method=method)
    req.add_header("Content-Type", "application/json")
    req.add_header("Authorization", "Munge " + subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip())
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def ctl(*args):
    p = subprocess.run([CTL, *args], capture_output=True, text=True, timeout=30)
    try:
        return p.returncode, json.loads(p.stdout) if p.stdout.strip() else {}, p.stderr
    except ValueError:
        return p.returncode, {}, p.stdout + p.stderr


def until(fn, secs=15, step=0.2):
    end = time.time() + secs
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(step)
    return fn()


def get_when(path, pred, secs=15, step=0.2):
    """GET path until pred(answer) holds; the answer, or None."""
    def once():
        a = call("GET", path)[1]
        return a if pred(a) else None
    return until(once, secs, step)


def wait_cmd(cid, secs=15):
    return get_when(f"{I}/commands/{cid}", lambda c: c.get("status") in ("succeeded", "failed", "timed_out", "cancelled"), secs) \
        or call("GET", f"{I}/commands/{cid}")[1]


tmp = tempfile.mkdtemp(prefix="chiller-e2e-")
cfg = f"{tmp}/chiller.json"


def write_config(link_at_start):
    json.dump({"data_dir": tmp,
               "device": {"type": "simulated", "call_ms": 0, "poll_ms": 200, "rate_c_per_s": 5},
               "nucleo": {"nucleo_url": sys.argv[1], "instrument": "chiller", "agent_id": "chiller-e2e", "key_file": KEY,
                          "link_at_start": link_at_start, "state_min_interval_ms": 300, "log_flush_ms": 300},
               "log": {"dir": "logs"}}, open(cfg, "w"))


def start(skew=0):
    env = dict(os.environ, NUCLEO_AGENT_CLOCK_SKEW_S=str(skew))
    p = subprocess.Popen([CHILLERD, "--config", cfg], env=env)
    until(lambda: ctl("status")[0] == 0, 10)
    return p


def stop(p):
    ctl("quit")
    p.wait(15)


def log_kinds():
    out = []
    for f in sorted(os.listdir(f"{tmp}/logs")):
        if f.startswith("chillerd-"):
            out += [json.loads(l) for l in open(f"{tmp}/logs/{f}") if l.strip()]
    return out


# Clean start: no lease left by an earlier run.
cur = call("GET", f"{I}/lease")[1]
if cur.get("remote"):
    call("POST", f"{I}/lease/{cur['remote']['id']}/release", {"force": True})

# 1. A clock 400 s wrong: the first requests get 401, the agent adopts the server's clock and goes online.
write_config(True)
server = start(skew=-400)
st = get_when(I, lambda s: s.get("online"), 30)
check("online in Nucleo despite a clock 400 s behind", st and st["online"] and st["agent"]["id"] == "chiller-e2e", st)
rc, status, _ = ctl("status")
check("the agent took the offset from the 401 (about +400 s)", 395 <= status.get("clock_offset_s", 0) <= 405, status)
check("nucleo_clock logged", any(l["kind"] == "nucleo_clock" for l in log_kinds()))
session = status.get("session")

# 2. hello: the registry's list, with control flags and ranges; local-only commands not published.
cmds = {c["name"]: c for c in st["commands"]}
check("published: get_state (read), set_setpoint/start/stop (control); not take_control",
      set(cmds) == {"get_state", "set_setpoint", "start", "stop"} and cmds["get_state"]["control"] is False
      and cmds["set_setpoint"]["control"] is True and cmds["set_setpoint"]["args"][0]["range"] == "4..40", cmds)

# 3. State in Nucleo, without read times.
state = get_when(f"{I}/state", lambda s: s.get("state", {}).get("chiller", {}).get("temperature_c", {}).get("value") is not None)
t = state["state"]["chiller"]["temperature_c"] if state else {}
check("state in Nucleo: temperature with since, no read time", t.get("value") is not None and "since" in t and "read" not in t, state)

# 4. A read command needs no lease.
s, c = call("POST", f"{I}/commands", {"request_id": str(uuid.uuid4()), "command": "get_state"})
d = wait_cmd(c["id"])
check("get_state through Nucleo succeeds", d["status"] == "succeeded" and "chiller" in d["reply"]["result"], d)

# 5. Control commands: the lease, then the agent's own argument checks.
s, e = call("POST", f"{I}/commands", {"request_id": str(uuid.uuid4()), "command": "set_setpoint", "args": {"value": 18}})
check("control without lease -> 409 lease_required", s == 409 and e["error"]["code"] == "lease_required", e)
s, lease = call("POST", f"{I}/lease", {"on_behalf_of": "e2e"})
check("lease granted", s == 201, lease)
s, c = call("POST", f"{I}/commands", {"request_id": str(uuid.uuid4()), "command": "set_setpoint", "args": {"value": 18}, "lease_id": lease["id"], "on_behalf_of": "e2e"})
d = wait_cmd(c["id"])
check("set_setpoint 18 through Nucleo succeeds", d["status"] == "succeeded" and d["reply"]["result"]["setpoint_c"] == 18, d)
rc, local, _ = ctl("get_state")
check("the local client sees setpoint 18", local["chiller"]["setpoint_c"]["value"] == 18, local)
rc, status, _ = ctl("status")
check("the server shows the remote lease", status["lease"]["remote"]["id"] == lease["id"], status)
s, c = call("POST", f"{I}/commands", {"request_id": str(uuid.uuid4()), "command": "set_setpoint", "args": {"value": 99}, "lease_id": lease["id"], "on_behalf_of": "e2e"})
d = wait_cmd(c["id"])
check("out-of-range value refused by the agent", d["status"] == "failed" and "out of range" in d["reply"]["error"], d)
s, c = call("POST", f"{I}/commands", {"request_id": str(uuid.uuid4()), "command": "set_setpoint", "args": {"value": 12, "x": 1}, "lease_id": lease["id"], "on_behalf_of": "e2e"})
d = wait_cmd(c["id"])
check("unknown argument refused by the agent", d["status"] == "failed" and "unknown argument" in d["reply"]["error"], d)

# 6. The local operator takes control: lease revoked, remote control refused; given back.
rc, _, err = ctl("take_control", "by=operator")
cur = get_when(f"{I}/lease", lambda l: l["local"]["taken"], 10)
check("take_control -> Nucleo: local control, lease revoked", cur and cur["local"]["by"] == "operator" and cur["remote"] is None, cur)
s, e = call("POST", f"{I}/commands", {"request_id": str(uuid.uuid4()), "command": "start", "lease_id": lease["id"], "on_behalf_of": "e2e"})
check("remote control while local control -> 409 local_control", s == 409 and e["error"]["code"] == "local_control", e)
rc, r, _ = ctl("set_setpoint", "value=10")
check("the local operator always may", rc == 0 and r["setpoint_c"] == 10, r)
ctl("release_control")
cur = get_when(f"{I}/lease", lambda l: not l["local"]["taken"], 10)
check("release_control -> Nucleo: local control off", cur is not None, cur)

# 7. The run's log in Nucleo: session_start and command lines, none of the link's own lines.
time.sleep(1.5)
s, sess = call("GET", f"{I}/sessions/{session}")
s, lg = call("GET", f"{I}/log?session={session}&limit=5000")
kinds = [x["kind"] for x in lg.get("entries", [])]
check("the run is a session in Nucleo, started", s == 200 and sess.get("started"), sess)
check("its log has the commands and no nucleo_*/link lines",
      "command" in kinds and "session_start" in kinds and not any(k.startswith("nucleo_") or k == "link" for k in kinds), kinds)

# 8. Link off: lines stay in the outbox on disk; after a restart they arrive with their run's session.
ctl("link", "on=false")
ctl("set_setpoint", "value=21.5")
stop(server)
outbox = json.load(open(f"{tmp}/nucleo/outbox.json"))
check("link off: the outbox on disk holds the lines", any(i["endpoint"] == "log" for i in outbox), outbox)
before = call("GET", f"{I}/log?session={session}&limit=5000")[1]["entries"]
server = start()  # link_at_start: true
ok = until(lambda: any(x["kind"] == "command" and x["data"].get("args", {}).get("value") == 21.5
                       for x in call("GET", f"{I}/log?session={session}&limit=5000")[1]["entries"]), 20)
check("after the restart the queued lines arrive, under the first run's session", ok)
check("and the first run ended (session_end)", call("GET", f"{I}/sessions/{session}")[1].get("ended") is not None)

# 9. goodbye: offline at once.
until(lambda: call("GET", I)[1]["online"], 15)
t0 = time.time()
stop(server)
st = get_when(I, lambda s: not s["online"], 5, 0.1)
check(f"goodbye: offline {time.time() - t0:.1f} s after quit", st is not None and time.time() - t0 < 8, st)
check("no unclean run reported (clean shutdowns)", not any(l["kind"] == "previous_session_unclean" for l in log_kinds()))

print(f"\n{sum(results)}/{len(results)} passed")
sys.exit(0 if all(results) else 1)
