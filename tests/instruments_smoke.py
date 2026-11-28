#!/usr/bin/env python3
"""End-to-end check of the instrument channel (docs/instruments.md) against a running Nucleo.

Controller side through MUNGE (`munge -n`), and an HTTP agent for the real "temcontrol" slot that
signs its requests with the HMAC key (from 127.0.0.1, allowed in the dev configuration).

    tests/instruments_smoke.py http://127.0.0.1:8741 build/dev-instruments/temcontrol.key
"""
import base64, hashlib, hmac, json, subprocess, sys, threading, time, urllib.error, urllib.request, uuid

BASE = sys.argv[1].rstrip("/") + "/api/v1"
try:  # the agent part needs the "temcontrol" key; it is skipped when the key is not readable (production)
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


def call(method, path, body=None, auth="munge", timeout=40):
    data = json.dumps(body).encode() if body is not None else b""
    req = urllib.request.Request(BASE + path, data=data if method != "GET" else None, method=method)
    req.add_header("Content-Type", "application/json")
    if auth == "munge":
        req.add_header("Authorization", "Munge " + munge())
    elif auth == "agent":
        ts, nonce = str(int(time.time())), str(uuid.uuid4())
        canonical = "\n".join([method, "/api/v1" + path, ts, nonce, hashlib.sha256(data).hexdigest()]).encode()
        sig = base64.b64encode(hmac.new(KEY, canonical, hashlib.sha256).digest()).decode()
        req.add_header("Authorization", f"Nucleo-HMAC instrument=temcontrol, ts={ts}, nonce={nonce}, sig={sig}")
    elif auth is not None:
        req.add_header("Authorization", auth)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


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
s, to = call("POST", SIM + "/commands", {"request_id": rid(), "command": "move_stage", "args": {"y_um": 900}, "timeout_s": 2})
done = wait_status("temcontrol-sim", to["id"], {"timed_out", "succeeded", "failed"}, 6)
check("deadline passes -> timed_out", done["status"] == "timed_out", done)
call("POST", SIM + "/commands", {"request_id": rid(), "command": "abort"})

# --- HTTP agent for "temcontrol" with HMAC signatures
TC = "/instruments/temcontrol"
if KEY is None:
    failed = [n for n, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} passed (agent part skipped)")
    sys.exit(1 if failed else 0)
s, e = call("POST", TC + "/agent/poll", {"agent": "x", "wait": 0}, auth="Nucleo-HMAC instrument=temcontrol, ts=1, nonce=a, sig=AAAA")
check("agent: bad signature -> 401", s == 401, e)
s, h = call("POST", TC + "/agent/hello", {"agent": "smoke-agent", "version": "0", "commands": [{"name": "ping", "description": "test", "args": []}]}, auth="agent")
check("agent hello accepted", s == 200 and h["agent"]["id"] == "smoke-agent", h)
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

failed = [n for n, ok in results if not ok]
print(f"\n{len(results) - len(failed)}/{len(results)} passed")
sys.exit(1 if failed else 0)
