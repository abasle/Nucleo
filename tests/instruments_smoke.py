#!/usr/bin/env python3
"""End-to-end check of the instrument channel (docs/instruments.md) against a running Nucleo.

Controller side through MUNGE (`munge -n`) with the built-in simulator "temcontrol-sim", and an HTTP
agent for the real instrument named by the key file (<name>.key) that signs its requests with that key
(from 127.0.0.1, allowed in the dev configuration). Any registered instrument works the same way.

    tests/instruments_smoke.py http://127.0.0.1:8741 build/dev-instruments/temcontrol.key
    tests/instruments_smoke.py http://127.0.0.1:8741 build/dev-instruments/scouteum.key
"""
import base64, hashlib, hmac, json, os, subprocess, sys, threading, time, urllib.error, urllib.request, uuid
from datetime import datetime, timezone

BASE = sys.argv[1].rstrip("/") + "/api/v1"
AGENT = os.path.basename(sys.argv[2]).removesuffix(".key")
try:  # the agent part needs the instrument's key; it is skipped when the key is not readable (production)
    KEY = base64.b64decode(open(sys.argv[2]).read().strip())
except OSError as e:
    KEY = None
    print(f"note: {e}; the HTTP agent checks are skipped")
results = []


def check(name, cond, detail=""):
    results.append((name, bool(cond)))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {detail}"))


def munge():
    return subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()


LEASES = set()  # instrument paths where the test holds the lease: commands sent there get on_behalf_of "smoketest"


def call(method, path, body=None, auth="munge", timeout=40, ts_offset=0, raw=None):
    if method == "POST" and path.endswith("/commands") and isinstance(body, dict) and "on_behalf_of" not in body:
        if path[: -len("/commands")] in LEASES:
            body = dict(body, on_behalf_of="smoketest")  # the lease holder is the MUNGE user + on_behalf_of
    data = raw if raw is not None else json.dumps(body).encode() if body is not None else b""
    req = urllib.request.Request(BASE + path, data=data if method != "GET" else None, method=method)
    req.add_header("Content-Type", "application/json")
    if auth == "munge":
        req.add_header("Authorization", "Munge " + munge())
    elif auth == "agent":
        ts, nonce = str(int(time.time()) + ts_offset), str(uuid.uuid4())
        canonical = "\n".join([method, "/api/v1" + path, ts, nonce, hashlib.sha256(data).hexdigest()]).encode()
        sig = base64.b64encode(hmac.new(KEY, canonical, hashlib.sha256).digest()).decode()
        req.add_header("Authorization", f"Nucleo-HMAC instrument={AGENT}, ts={ts}, nonce={nonce}, sig={sig}")
    elif auth is not None:
        req.add_header("Authorization", auth)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        body = e.read()
        try:
            return e.code, json.loads(body or b"{}")
        except ValueError:
            return e.code, {"raw": body[:200].decode(errors="replace")}


def wait_status(inst, cid, want, secs=15):
    end = time.time() + secs
    while time.time() < end:
        s, c = call("GET", f"/instruments/{inst}/commands/{cid}")
        if c.get("status") in want:
            return c
        time.sleep(0.2)
    return c


SIM = "/instruments/temcontrol-sim"
rid = lambda: "smoke-" + str(uuid.uuid4())

# --- status and auth
s, st = call("GET", SIM)
check("status 200, simulator online with its command list", s == 200 and st["online"] and len(st["commands"]) == 10, st)
s, e = call("GET", SIM, auth=None)
check("no credential -> 401", s == 401 and e["error"]["code"] == "forbidden", e)
cred = munge()
call("GET", SIM, auth="Munge " + cred)
s, e = call("GET", SIM, auth="Munge " + cred)
check("replayed MUNGE credential -> 401", s == 401 and "Replayed" in e["error"]["message"], e)

# --- remote control lease (docs/instruments.md §4.1)
s, e = call("POST", SIM + "/commands", {"request_id": rid(), "command": "set_spot_size", "args": {"value": 3}})
check("control command without the lease -> 409 lease_required", s == 409 and e["error"]["code"] == "lease_required", e)
s, g = call("POST", SIM + "/commands", {"request_id": rid(), "command": "get_state"})
check("read command (control: false) needs no lease", s == 202, g)
call("POST", SIM + "/lease/release", {"force": True})  # a lease left by an interrupted run (admin)
s, lease = call("POST", SIM + "/lease", {"ttl_s": 300, "on_behalf_of": "smoketest"})
check("lease granted 201", s == 201 and lease["id"].startswith("l-") and lease["on_behalf_of"] == "smoketest", lease)
LEASES.add(SIM)
s, rn = call("POST", SIM + "/lease/renew", {"on_behalf_of": "smoketest"})
check("renew by the holder, no ttl_s -> 200, the registration's default length (120 s)", s == 200 and rn["id"] == lease["id"]
      and 110 <= (datetime.fromisoformat(rn["expires"].replace("Z", "+00:00")) - datetime.now(timezone.utc)).total_seconds() <= 121, rn)
s, rn = call("POST", SIM + "/lease/renew", {"on_behalf_of": "someone-else"})
check("renew by another on_behalf_of -> 409 lease_held", s == 409 and rn["error"]["code"] == "lease_held"
      and rn["error"]["details"]["remote"]["on_behalf_of"] == "smoketest", rn)
s, rn = call("POST", SIM + "/lease/renew", {"on_behalf_of": "smoketest", "ttl_s": 10})
check("renew with ttl_s 10 -> 400", s == 400, rn)
s, again = call("POST", SIM + "/lease", {"ttl_s": 600, "on_behalf_of": "smoketest"})
check("same holder asks again -> 200, same lease renewed", s == 200 and again["id"] == lease["id"] and again["expires"] > lease["expires"], again)
s, other = call("POST", SIM + "/lease", {"ttl_s": 300, "on_behalf_of": "someone-else"})
check("another holder -> 409 lease_held with the holder", s == 409 and other["error"]["code"] == "lease_held"
      and other["error"]["details"]["remote"]["on_behalf_of"] == "smoketest", other)
s, bad = call("POST", SIM + "/commands", {"request_id": rid(), "command": "set_spot_size", "args": {"value": 3}, "on_behalf_of": "intruder"})
check("control command from another on_behalf_of -> 409 lease_required with the state", s == 409 and bad["error"]["code"] == "lease_required"
      and bad["error"]["details"]["remote"]["on_behalf_of"] == "smoketest", bad)
s, cur = call("GET", SIM + "/lease")
check("GET lease shows the holder and no local control", cur["remote"]["id"] == lease["id"] and cur["local"]["taken"] is False, cur)
check("status carries the lease state", call("GET", SIM)[1]["lease"]["remote"]["id"] == lease["id"])

# --- a command through the whole path, and the stream
s0 = st["last_seq"]
r1 = rid()
s, c = call("POST", SIM + "/commands", {"request_id": r1, "command": "set_magnification", "args": {"value": 81000}, "on_behalf_of": "smoketest"})
check("command accepted 202 queued", s == 202 and c["status"] == "queued" and c["id"].startswith("c-"), c)
done = wait_status("temcontrol-sim", c["id"], {"succeeded", "failed"})
check("command succeeded with reply", done["status"] == "succeeded" and done["reply"]["result"]["magnification"] == 81000, done)
s, d = call("POST", SIM + "/commands", {"request_id": r1, "command": "set_magnification", "args": {"value": 1}})
check("repeated request_id returns the same command, not run again", s == 200 and d.get("duplicate") and d["id"] == c["id"], d)
s, stream = call("GET", SIM + f"/stream?after={s0}&limit=100")
mine = [e for e in stream["entries"] if e.get("command_id") == c["id"]]
kinds = [e["type"] + ":" + e["data"].get("status", "") for e in mine]
check("stream: queued, delivered, acknowledged, reply, succeeded in order",
      kinds == ["command:queued", "command:delivered", "command:acknowledged", "reply:", "command:succeeded"], kinds)
seqs = [e["seq"] for e in stream["entries"]]
check("stream seq strictly +1", seqs == list(range(seqs[0], seqs[0] + len(seqs))), seqs)
check("stream has epoch (string) and boot_id", isinstance(stream["epoch"], str) and stream["boot_id"], stream.keys())
s, tl = call("GET", SIM + "/stream?tail=5")
check("stream?tail=5: the latest 5 entries, ending at last_seq", s == 200 and len(tl["entries"]) == 5
      and tl["entries"][-1]["seq"] == tl["last_seq"] and tl["entries"][0]["seq"] == tl["last_seq"] - 4, (s, tl.get("last_seq"), [e["seq"] for e in tl.get("entries", [])]))
s, tl = call("GET", SIM + "/stream?tail=5&after=3")
check("stream?tail with after -> 400", s == 400, tl)
s, tl = call("GET", SIM + "/stream?tail=0")
check("stream?tail=0 -> 400", s == 400, tl)
s, state = call("GET", SIM + "/state")
check("state shows the new magnification", state["state"]["magnification"] == 81000, state)

# --- long-poll: held until something arrives; answered at once when after > last_seq
last = call("GET", SIM + "/stream?after=0&limit=1")[1]["last_seq"]
t = time.time()
s, quiet = call("GET", SIM + f"/stream?after={last + 1000}&wait=10")
check("after > last_seq answers at once", time.time() - t < 1.5 and quiet["entries"] == [], time.time() - t)
holder = {}
def waiter():
    holder["t"] = time.time()
    holder["r"] = call("GET", SIM + f"/stream?after={call('GET', SIM)[1]['last_seq']}&wait=20")[1]
    holder["dt"] = time.time() - holder["t"]
th = threading.Thread(target=waiter)
th.start()
time.sleep(1.5)
call("POST", SIM + "/commands", {"request_id": rid(), "command": "get_state"})
th.join()
check("long-poll returns when an entry arrives", holder["dt"] < 5 and holder["r"]["entries"], holder.get("dt"))

# --- errors
s, e = call("POST", SIM + "/commands", {"request_id": rid(), "command": "warp_drive"})
check("unknown command -> 422", s == 422 and e["error"]["code"] == "unknown_command", e)
s, c = call("POST", SIM + "/commands", {"request_id": rid(), "command": "fail", "args": {"message": "smoke"}})
done = wait_status("temcontrol-sim", c["id"], {"succeeded", "failed"})
check("failing command -> failed with the error", done["status"] == "failed" and done["reply"]["error"] == "smoke", done)
s, e = call("POST", SIM + "/commands", {"request_id": "", "command": "get_state"})
check("missing request_id -> 400", s == 400, e)
s, e = call("POST", SIM + "/commands", {"request_id": rid(), "command": "get_state", "on_behalf_of": "x" * 200})
check("on_behalf_of over 128 -> 400", s == 400, e)

# --- stage move with progress events, then abort of a second move
s, mv = call("POST", SIM + "/commands", {"request_id": rid(), "command": "move_stage", "args": {"x_um": 60}})
done = wait_status("temcontrol-sim", mv["id"], {"succeeded", "failed"}, 10)
s, stream = call("GET", SIM + f"/stream?after={s0}&limit=5000")
prog = [e for e in stream["entries"] if e.get("command_id") == mv["id"] and e["type"] == "event"]
check("move_stage: progress events then success", done["status"] == "succeeded" and len(prog) >= 2, (done["status"], len(prog)))
s, mv2 = call("POST", SIM + "/commands", {"request_id": rid(), "command": "move_stage", "args": {"x_um": -500}})
time.sleep(1.0)
s, ab = call("POST", SIM + "/commands", {"request_id": rid(), "command": "abort"})
d2 = wait_status("temcontrol-sim", mv2["id"], {"succeeded", "failed"})
check("abort stops a move (failed: aborted)", d2["status"] == "failed" and d2["reply"]["error"] == "aborted", d2)

# --- simulator offline: refusal, queue, delivery on reconnect
call("POST", SIM + "/simulator", {"online": False})
s, e = call("POST", SIM + "/commands", {"request_id": rid(), "command": "get_state"})
check("offline -> 409 instrument_offline", s == 409 and e["error"]["code"] == "instrument_offline", e)
s, q = call("POST", SIM + "/commands", {"request_id": rid(), "command": "set_spot_size", "args": {"value": 5}, "queue_if_offline": True})
time.sleep(1)
check("queue_if_offline: stays queued while offline", wait_status("temcontrol-sim", q["id"], {"queued"}, 1)["status"] == "queued")
s, cq = call("POST", SIM + "/commands", {"request_id": rid(), "command": "get_state", "queue_if_offline": True})
s, cc = call("POST", SIM + f"/commands/{cq['id']}/cancel")
check("cancel a queued command", s == 200 and cc["status"] == "cancelled", cc)
call("POST", SIM + "/simulator", {"online": True})
done = wait_status("temcontrol-sim", q["id"], {"succeeded", "failed"})
check("queued command delivered after reconnect", done["status"] == "succeeded", done)
y_now = call("GET", SIM + "/state")[1]["state"]["stage"]["y_um"]
s, to = call("POST", SIM + "/commands", {"request_id": rid(), "command": "move_stage", "args": {"y_um": -900 if y_now > 0 else 900}, "timeout_s": 2})
done = wait_status("temcontrol-sim", to["id"], {"timed_out", "succeeded", "failed"}, 6)
check("deadline passes -> timed_out", done["status"] == "timed_out", done)
s, ab = call("POST", SIM + "/commands", {"request_id": rid(), "command": "abort"})
wait_status("temcontrol-sim", ab["id"], {"succeeded", "failed"})
# Releasing the lease cancels the control commands still queued under it.
call("POST", SIM + "/simulator", {"online": False})
s, q2 = call("POST", SIM + "/commands", {"request_id": rid(), "command": "set_spot_size", "args": {"value": 4}, "queue_if_offline": True})
s, nope = call("POST", SIM + "/lease/release", {"on_behalf_of": "someone-else"})
check("release by another on_behalf_of -> 409 lease_held", s == 409 and nope["error"]["code"] == "lease_held", nope)
s, rel = call("POST", SIM + "/lease/release", {"on_behalf_of": "smoketest"})
gone = call("GET", SIM + f"/commands/{q2['id']}")[1]
check("release -> released: true, lease gone, its queued command cancelled",
      s == 200 and rel["released"] is True and rel["remote"] is None and gone["status"] == "cancelled", (rel, gone["status"]))
s, rel = call("POST", SIM + "/lease/release", {"on_behalf_of": "smoketest"})
check("release with nothing held -> 200 released: false", s == 200 and rel["released"] is False and rel["remote"] is None, rel)
s, rn = call("POST", SIM + "/lease/renew", {"on_behalf_of": "smoketest"})
check("renew with nothing held -> 409 lease_required", s == 409 and rn["error"]["code"] == "lease_required", rn)
call("POST", SIM + "/simulator", {"online": True})
LEASES.discard(SIM)
# The simulator's local-operator switch (test aid).
s, l2 = call("POST", SIM + "/lease", {"on_behalf_of": "smoketest"})
s, st2 = call("POST", SIM + "/simulator", {"local": True, "by": "sim-operator"})
check("simulator local switch: lease revoked, local control shown", s == 200 and st2["lease"]["remote"] is None
      and st2["lease"]["local"] == {"taken": True, "by": "sim-operator", "since": st2["lease"]["local"]["since"]}, st2.get("lease"))
s, e = call("POST", SIM + "/lease", {"on_behalf_of": "smoketest"})
check("lease while local control -> 409 local_control with the state", s == 409 and e["error"]["code"] == "local_control"
      and e["error"]["details"]["local"]["taken"], e)
call("POST", SIM + "/simulator", {"local": False})
s, l3 = call("POST", SIM + "/lease", {"on_behalf_of": "smoketest"})
check("local switch off -> lease granted again", s == 201, l3)
call("POST", SIM + "/lease/release", {"on_behalf_of": "smoketest"})

# --- HTTP agent for AGENT with HMAC signatures
TC = f"/instruments/{AGENT}"
if KEY is None:
    failed = [n for n, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} passed (agent part skipped)")
    sys.exit(1 if failed else 0)
s, e = call("POST", TC + "/agent/poll", {"agent": "x", "wait": 0}, auth=f"Nucleo-HMAC instrument={AGENT}, ts=1, nonce=a, sig=AAAA")
check("agent: bad signature -> 401", s == 401, e)
d = e.get("error", {}).get("details", {})
check("401 carries the server clock and the allowed skew", abs(d.get("server_unix", 0) - time.time()) < 5 and d.get("max_skew_s") == 120 and d.get("server_time", "").endswith("Z"), e)
s, e = call("POST", TC + "/agent/poll", {"agent": "x", "wait": 0}, auth="agent", ts_offset=-300)
check("agent: ts 300 s behind -> 401 naming the clock", s == 401 and "120 s" in e["error"]["message"], e)
s, h = call("POST", TC + "/agent/hello", {"agent": "smoke-agent", "version": "0", "commands": [
    {"name": "ping", "description": "test", "args": []}, {"name": "read", "description": "reads", "control": False, "args": []}]}, auth="agent")
check("agent hello accepted", s == 200 and h["agent"]["id"] == "smoke-agent", h)
cur = call("GET", TC + "/lease")[1]
if cur["remote"]:
    call("POST", TC + "/lease/release", {"force": True})
s, lease = call("POST", TC + "/lease", {"on_behalf_of": "smoketest"})
LEASES.add(TC)
s, c = call("POST", TC + "/commands", {"request_id": rid(), "command": "ping", "args": {"n": 1}, "on_behalf_of": "smoketest"})
check("controller command for the HTTP agent accepted", s == 202, c)
s, polled = call("POST", TC + "/agent/poll", {"agent": "smoke-agent", "wait": 5}, auth="agent")
ids = [x["id"] for x in polled.get("commands", [])]
check("agent poll receives it", c["id"] in ids, polled)
call("POST", TC + "/agent/ack", {"ids": ids}, auth="agent")
ev = {"id": str(uuid.uuid4()), "kind": "progress", "command_id": c["id"], "data": {"fraction": 0.5}}
s, r = call("POST", TC + "/agent/events", {"events": [ev, ev]}, auth="agent")
check("agent events: duplicate id dropped", r.get("added") == 1 and r.get("duplicates") == 1, r)
call("POST", TC + "/agent/reply", {"id": c["id"], "ok": True, "result": {"pong": 1}}, auth="agent")
s, again = call("POST", TC + "/agent/reply", {"id": c["id"], "ok": True, "result": {"pong": 2}}, auth="agent")
done = call("GET", TC + f"/commands/{c['id']}")[1]
check("agent reply -> succeeded; a resent reply is not applied twice", done["status"] == "succeeded" and done["reply"]["result"]["pong"] == 1 and again.get("duplicate"), (done, again))
s, e = call("POST", TC + "/commands", {"request_id": rid(), "command": "not_in_list"})
check("HTTP agent's published list enforced -> 422", s == 422, e)
s, stp = call("POST", TC + "/agent/state", {"state": {"magnification": 1}}, auth="agent")
check("agent state accepted", s == 200 and call("GET", TC + "/state")[1]["state"]["magnification"] == 1, stp)
before = call("GET", TC)[1]["last_seq"]
s, same = call("POST", TC + "/agent/state", {"state": {"magnification": 1}}, auth="agent")
check("identical state: 'unchanged', no new stream entry", same.get("unchanged") and call("GET", TC)[1]["last_seq"] == before, (same, before))

# Local operator first: taking local control revokes the lease and refuses remote control.
s, lc = call("POST", TC + "/agent/lease", {"local": True, "by": "operator"}, auth="agent")
cur = call("GET", TC + "/lease")[1]
check("agent reports local control -> lease revoked", s == 200 and cur["remote"] is None and cur["local"]["taken"] and cur["local"]["by"] == "operator", cur)
s, e = call("POST", TC + "/commands", {"request_id": rid(), "command": "ping"})
check("control command while local control -> 409 local_control", s == 409 and e["error"]["code"] == "local_control", e)
s, e = call("POST", TC + "/lease", {"on_behalf_of": "smoketest"})
check("new lease while local control -> 409 local_control", s == 409 and e["error"]["code"] == "local_control", e)
s, rd = call("POST", TC + "/commands", {"request_id": rid(), "command": "read"})
check("read command still accepted while local control", s == 202, rd)
s, p = call("POST", TC + "/agent/poll", {"agent": "smoke-agent", "wait": 0}, auth="agent")
check("poll answer carries the lease state", p.get("lease", {}).get("local", {}).get("taken") is True, p.get("lease"))
call("POST", TC + "/agent/ack", {"ids": [x["id"] for x in p.get("commands", [])]}, auth="agent")
for x in p.get("commands", []):
    call("POST", TC + "/agent/reply", {"id": x["id"], "ok": True, "result": {}}, auth="agent")
s, lc = call("POST", TC + "/agent/lease", {"local": False}, auth="agent")
s, lease = call("POST", TC + "/lease", {"on_behalf_of": "smoketest"})
check("local control released -> a lease can be granted again", s == 201, lease)
call("POST", TC + "/lease/release", {"on_behalf_of": "smoketest"})

# Sizes: one oversized event is rejected and the rest of the batch stored; batches up to 4 MiB.
small = [{"id": str(uuid.uuid4()), "kind": "note", "command_id": "", "data": {"text": "x" * 1000}} for _ in range(300)]
big = {"id": str(uuid.uuid4()), "kind": "note", "command_id": "", "data": {"text": "y" * (300 * 1024)}}
s, r = call("POST", TC + "/agent/events", {"events": small + [big]}, auth="agent")
check("events: 600 KiB batch accepted, the one line over 256 KiB rejected by id",
      s == 200 and r.get("added") == 300 and [x["id"] for x in r.get("rejected", [])] == [big["id"]], (s, {k: v for k, v in r.items() if k != "rejected"}))
s, r = call("POST", TC + "/agent/events", raw=json.dumps({"events": [big] * 14}).encode(), auth="agent")
check("events: body over 4 MiB -> 413", s == 413 and r["error"]["code"] == "too_large", (s, r))
s, r = call("POST", TC + "/agent/state", raw=json.dumps({"state": {"pad": "z" * (300 * 1024)}}).encode(), auth="agent")
check("state: body over 256 KiB -> 413", s == 413, (s, r))

# goodbye: offline at once, back online at the next request.
poller = threading.Thread(target=lambda: call("POST", TC + "/agent/poll", {"agent": "smoke-agent", "wait": 20}, auth="agent"))
t0 = time.time()
poller.start()
time.sleep(0.5)
check("agent online while polling", call("GET", TC)[1]["online"])
s, g = call("POST", TC + "/agent/goodbye", {"session": "smoke-session"}, auth="agent")
poller.join(5)
st = call("GET", TC)[1]
check("goodbye -> offline at once; the held poll answered", s == 200 and not st["online"] and not poller.is_alive() and time.time() - t0 < 5, (s, g, st["online"]))
call("POST", TC + "/agent/poll", {"agent": "smoke-agent", "wait": 0}, auth="agent")
check("next poll -> online again", call("GET", TC)[1]["online"])

failed = [n for n, ok in results if not ok]
print(f"\n{len(results) - len(failed)}/{len(results)} passed")
sys.exit(1 if failed else 0)
