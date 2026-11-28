#!/usr/bin/env python3
"""Instrument records (docs/instruments.md §7.1) against a running Nucleo: commands and run sessions in
files, SQLite and MariaDB, and check-and-repair. Needs the `mariadb` client with access to the database
(development: namlb's unix_socket login) and admin rights in Nucleo for /admin/check.

    tests/instrument_records_test.py http://127.0.0.1:8741 build/dev-instruments/temcontrol.key \
        build/dev-storage/.nucleo/instruments nucleodev_instruments
"""
import base64, hashlib, hmac, json, os, sqlite3, subprocess, sys, time, urllib.error, urllib.request, uuid

BASE = sys.argv[1].rstrip("/") + "/api/v1"
KEYFILE = sys.argv[2]
AGENT = os.path.basename(KEYFILE).removesuffix(".key")
KEY = base64.b64decode(open(KEYFILE).read().strip())
DATA = sys.argv[3]
DB = sys.argv[4]
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:500]}"), flush=True)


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


def sql(q):
    out = subprocess.run(["mariadb", "-N", "-B", DB, "-e", q], capture_output=True, text=True, check=True).stdout
    return [line.split("\t") for line in out.splitlines()]


def mrow(inst, cid):
    cols = ["by_user", "on_behalf_of", "lease_id", "command", "args_json", "status", "ok", "result_json", "error", "created",
            "delivered", "acknowledged", "finished", "session", "request_id"]
    r = sql(f"SELECT {','.join(cols)} FROM instrument_commands WHERE instrument='{inst}' AND id='{cid}'")
    return dict(zip(cols, r[0])) if r else None


def wait_final(inst, cid, secs=15):
    end = time.time() + secs
    while time.time() < end:
        c = call("GET", f"/instruments/{inst}/commands/{cid}")[1]
        if c.get("status") in ("succeeded", "failed", "timed_out", "cancelled"):
            return c
        time.sleep(0.2)
    return c


def ev(kind, session, **data):
    return {"id": str(uuid.uuid4()), "time": time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime()), "kind": kind,
            "command_id": "", "data": dict(data, session=session)}


# 1. A simulator command: who, when, what, result, run.
sim_session = call("GET", "/instruments/temcontrol-sim/sessions?limit=1")[1]["sessions"][0]["session"]
cur = call("GET", "/instruments/temcontrol-sim/lease")[1]
if cur["remote"]:
    call("POST", f"/instruments/temcontrol-sim/lease/{cur['remote']['id']}/release", {"force": True})
s, lease = call("POST", "/instruments/temcontrol-sim/lease", {"on_behalf_of": "records-test"})
s, c = call("POST", "/instruments/temcontrol-sim/commands",
            {"request_id": str(uuid.uuid4()), "command": "set_magnification", "args": {"value": 81000}, "on_behalf_of": "records-test",
             "lease_id": lease["id"]})
done = wait_final("temcontrol-sim", c["id"])
time.sleep(0.3)
r = mrow("temcontrol-sim", c["id"])
check("simulator command: succeeded, in MariaDB with who/what/result",
      done["status"] == "succeeded" and r and r["by_user"] == os.environ.get("USER") and r["on_behalf_of"] == "records-test"
      and r["command"] == "set_magnification" and json.loads(r["args_json"]) == {"value": 81000}
      and r["status"] == "succeeded" and r["ok"] == "1" and json.loads(r["result_json"]).get("magnification") == 81000, (done, r))
check("simulator command: created, delivered, acknowledged, finished times",
      r and all(r[k].endswith("Z") for k in ("created", "delivered", "acknowledged", "finished")) and r["created"] <= r["finished"], r)
check("simulator command: linked to the simulator's run in progress", r and r["session"] == sim_session, (r and r["session"], sim_session))
check("simulator command: lease recorded", r and r["lease_id"] == lease["id"], r)
call("POST", f"/instruments/temcontrol-sim/lease/{lease['id']}/release", {"on_behalf_of": "records-test"})
f = json.load(open(f"{DATA}/temcontrol-sim/commands/{c['id']}.json"))
check("command file (the truth) holds the same record", f["status"] == "succeeded" and f["on_behalf_of"] == "records-test" and f["reply"]["ok"], f)
con = sqlite3.connect(f"{DATA}/temcontrol-sim/log/log.sqlite")
sq = con.execute("SELECT status, session FROM commands WHERE id=?", (c["id"],)).fetchone()
check("SQLite row matches", sq == ("succeeded", sim_session), sq)

# 2. The HTTP agent: a run, a failed command linked to it, the session row in MariaDB.
run = str(uuid.uuid4())
call("POST", f"/instruments/{AGENT}/agent/hello", {"agent": "records-test", "version": "0", "commands": []}, agent=True)
call("POST", f"/instruments/{AGENT}/agent/log", {"events": [ev("session_start", run, version="t"), ev("note", run, text="a")]}, agent=True)
cur = call("GET", f"/instruments/{AGENT}/lease")[1]
if cur["remote"]:
    call("POST", f"/instruments/{AGENT}/lease/{cur['remote']['id']}/release", {"force": True})
s, lease2 = call("POST", f"/instruments/{AGENT}/lease", {})
s, c2 = call("POST", f"/instruments/{AGENT}/commands", {"request_id": str(uuid.uuid4()), "command": "ping", "args": {"n": 2},
                                                        "lease_id": lease2["id"]})
s, polled = call("POST", f"/instruments/{AGENT}/agent/poll", {"agent": "records-test", "wait": 5}, agent=True)
call("POST", f"/instruments/{AGENT}/agent/ack", {"ids": [c2["id"]]}, agent=True)
call("POST", f"/instruments/{AGENT}/agent/reply", {"id": c2["id"], "ok": False, "error": "busy: test"}, agent=True)
call("POST", f"/instruments/{AGENT}/lease/{lease2['id']}/release", {})
time.sleep(0.3)
r2 = mrow(AGENT, c2["id"])
check("agent command: failed, error recorded, linked to the agent's run",
      r2 and r2["status"] == "failed" and r2["ok"] == "0" and r2["error"] == "busy: test" and r2["session"] == run, r2)
srow = sql(f"SELECT log_lines, started IS NOT NULL, ended IS NULL FROM instrument_sessions WHERE instrument='{AGENT}' AND session='{run}'")
check("run session in MariaDB (2 lines, started, not ended)", srow == [["2", "1", "1"]], srow)
call("POST", f"/instruments/{AGENT}/agent/log", {"events": [ev("session_end", run, state={"x": 1})]}, agent=True)
time.sleep(0.2)
srow = sql(f"SELECT log_lines, ended IS NOT NULL, has_session_file FROM instrument_sessions WHERE instrument='{AGENT}' AND session='{run}'")
check("session_end updates the MariaDB row (3 lines, ended, session file)", srow == [["3", "1", "1"]], srow)
check("log lines are not in MariaDB", sql("SHOW TABLES") == [["instrument_commands"], ["instrument_sessions"], ["instruments"], ["schema_version"]], sql("SHOW TABLES"))

# 3. Check-and-repair rebuilds MariaDB and SQLite from the files.
s, rep = call("POST", "/admin/check", {})
base = rep.get("issues")
check("check before damage: no instrument issues", s == 200 and all(i["issue_count"] == 0 for i in rep["instruments"]),
      [i for i in rep.get("instruments", []) if i["issue_count"]])
sql(f"DELETE FROM instrument_commands WHERE instrument='{AGENT}' AND id='{c2['id']}'")
sql(f"UPDATE instrument_sessions SET log_lines=99, row_sha1='x' WHERE instrument='{AGENT}' AND session='{run}'")
sql("INSERT INTO instrument_commands (instrument,id,command,status,by_user,created,attempt,json_sha1) "
    f"VALUES ('{AGENT}','c-999999','ghost','succeeded','nobody','2026-01-01T00:00:00.000Z',0,'x')")
con = sqlite3.connect(f"{DATA}/{AGENT}/log/log.sqlite")
con.execute("DELETE FROM commands WHERE id=?", (c2["id"],))
con.commit()
con.close()
s, rep = call("POST", "/admin/check", {})
mine = [i for i in rep["instruments"] if i["instrument"] == AGENT][0]
found = sorted((x["record"], x["kind"], x["key"], x["issue"]) for x in mine["issues"])
check("check finds: SQLite command missing, MariaDB command missing, session behind, ghost row",
      ("sqlite", "command", c2["id"], "missing") in found and ("mariadb", "command", "c-999999", "row with no command file") in found
      and ("mariadb", "session", run, "behind") in found and not any(x["repaired"] for x in mine["issues"]), found)
s, rep = call("POST", "/admin/check", {"repair": True})
mine = [i for i in rep["instruments"] if i["instrument"] == AGENT][0]
check("check --repair repairs every issue", mine["issue_count"] > 0 and mine["repaired"] == mine["issue_count"], mine)
s, rep = call("POST", "/admin/check", {})
check("check after repair: no instrument issues", all(i["issue_count"] == 0 for i in rep["instruments"]),
      [i for i in rep["instruments"] if i["issue_count"]])
r2 = mrow(AGENT, c2["id"])
check("repaired MariaDB row equals the file", r2 and r2["status"] == "failed" and r2["error"] == "busy: test"
      and not sql(f"SELECT 1 FROM instrument_commands WHERE id='c-999999'"), r2)

# 4. The SQLite log index against the session folders: rebuilt whole by the repair.
con = sqlite3.connect(f"{DATA}/{AGENT}/log/log.sqlite")
other = con.execute("SELECT session FROM sessions WHERE events > 0 AND session != ? LIMIT 1", (run,)).fetchone()[0]
con.execute("DELETE FROM sessions WHERE session=?", (run,))
con.execute("UPDATE sessions SET events = events + 5 WHERE session=?", (other,))
con.commit()
con.close()
s, rep = call("POST", "/admin/check", {})
mine = [i for i in rep["instruments"] if i["instrument"] == AGENT][0]
found = [(x["record"], x["kind"], x["key"], x["issue"]) for x in mine["issues"] if x["record"] == "sqlite"]
check("check finds the SQLite session missing and a wrong line count",
      ("sqlite", "session", run, "missing") in found and any(k == other and "indexed" in w for _, _, k, w in found), found)
t = time.time()
s, rep = call("POST", "/admin/check", {"repair": True})
mine = [i for i in rep["instruments"] if i["instrument"] == AGENT][0]
check(f"repair rebuilds the log index ({time.time() - t:.1f} s)", mine["repaired"] == mine["issue_count"] > 0, mine)
s, rep = call("POST", "/admin/check", {})
check("check after the rebuild: no instrument issues", all(i["issue_count"] == 0 for i in rep["instruments"]),
      [i for i in rep["instruments"] if i["issue_count"]])
s, one = call("GET", f"/instruments/{AGENT}/sessions/{run}")
check("the rebuilt index serves the run again", s == 200 and one["events"] == 3 and one["ended"], one)

print(f"\n{sum(results)}/{len(results)} passed")
sys.exit(0 if all(results) else 1)
