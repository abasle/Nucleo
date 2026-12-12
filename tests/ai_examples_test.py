#!/usr/bin/env python3
"""Training examples relayed to mff-ai's training-data bank (docs/ai-examples.md), against a service of this build.

    tests/ai_examples_test.py <build dir>

Starts a stand-in of mff-ai's intake (POST /api/ai/internal/training/examples, /uploads and their chunks, as in
mff-ai's docs/MFF-Module-AI_training-bank.md) and its own Nucleo ([ai] endpoint and token, clients.json, an instrument
agent slot, the examplestest app), and checks: an instrument agent's files and submit (source set by Nucleo, files
unchanged, the bank's answer returned), repeats by client_id, a large file through uploads, Nucleo's own checks, a
user and service clients through the API, a quick request's _ai_examples, a job's ai_examples.jsonl, the bank's 400
(refused), 503 (retried) and 401 (paused), and a second service with the relay off.
"""
import base64, hashlib, hmac, io, json, os, shutil, socket, subprocess, sys, tempfile, threading, time
import urllib.error, urllib.request, uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from PIL import Image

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


def tiff16(w, h, seed=0):
    img = Image.new("I;16", (w, h))
    img.putdata([(x * 37 + y * 11 + seed) % 4000 for y in range(h) for x in range(w)])
    b = io.BytesIO()
    img.save(b, "TIFF")
    return b.getvalue()


def jpeg(w, h, colour=(10, 120, 200)):
    b = io.BytesIO()
    Image.new("RGB", (w, h), colour).save(b, "JPEG", quality=90)
    return b.getvalue()


def png(w, h, colour=(30, 200, 30)):
    b = io.BytesIO()
    Image.new("RGB", (w, h), colour).save(b, "PNG")
    return b.getvalue()


# ---- the stand-in intake
PREFIX = "/api/ai/internal/training"
INTAKE_TOKEN = "i" * 48
CHUNK = 4 * 1024 * 1024
received = {}   # bank id -> {"example", "raw", "marked", "via"}
dupes = {}      # (sha raw, label json) -> bank id
uploads = {}    # id -> {"bytes", "sha256", "type", "data", "next"}
calls = []      # (path, task or None, http)
busy_seen = set()
lock = threading.Lock()


class Intake(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def answer(self, code, obj):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))) or b"{}")
        if self.headers.get("Authorization") != "Bearer " + INTAKE_TOKEN:
            with lock:
                calls.append((self.path, None, 401))
            return self.answer(401, {"error": "not Nucleo's token", "code": "unauthorized"})
        with lock:
            if self.path == PREFIX + "/uploads":
                up = uuid.uuid4().hex
                uploads[up] = dict(body, data=b"", next=0)
                calls.append((self.path, None, 201))
                return self.answer(201, {"upload": up, "chunkBytes": CHUNK, "expiresInMinutes": 60})
            if self.path.startswith(PREFIX + "/uploads/") and self.path.endswith("/chunks"):
                up = uploads.get(self.path.split("/")[-2])
                if not up:
                    return self.answer(404, {"error": "no such upload", "code": "not_found"})
                if body.get("index") != up["next"]:
                    return self.answer(409, {"error": "chunk out of order", "code": "bad_index"})
                data = base64.b64decode(body["data"])
                if len(data) > CHUNK:
                    return self.answer(400, {"error": "chunk too large", "code": "bad_chunk"})
                up["data"] += data
                up["next"] += 1
                return self.answer(200, {"upload": self.path.split("/")[-2], "received": len(up["data"]), "complete": len(up["data"]) == up["bytes"]})
            if self.path != PREFIX + "/examples":
                return self.answer(404, {"error": "no such path", "code": "not_found"})
            task = body.get("task", "")
            files, via = {}, {}
            for part in ("raw", "marked"):
                f = body.get(part)
                if f is None:
                    continue
                if "data" in f:
                    files[part], via[part] = base64.b64decode(f["data"]), "inline"
                else:
                    up = uploads.pop(f.get("upload"), None)
                    if not up or len(up["data"]) != up["bytes"] or hashlib.sha256(up["data"]).hexdigest() != up["sha256"]:
                        calls.append((self.path, task, 404))
                        return self.answer(404, {"error": "unknown or unfinished upload", "code": "not_found"})
                    files[part], via[part] = up["data"], "upload"
            if task.endswith("/refuse-me"):
                calls.append((self.path, task, 400))
                return self.answer(400, {"error": "label.class names a person", "code": "bad_label"})
            if task.endswith("/conflict"):
                calls.append((self.path, task, 409))
                return self.answer(409, {"error": "this image and label are in the bank under another id", "code": "conflict"})
            if task.endswith("/busy-once") and task not in busy_seen:
                busy_seen.add(task)
                calls.append((self.path, task, 503))
                return self.answer(503, {"error": "the bank's folder cannot be written", "code": "not_writable"})
            key = (hashlib.sha256(files["raw"]).hexdigest(), json.dumps(body.get("label"), sort_keys=True))
            if key in dupes:
                calls.append((self.path, task, 200))
                return self.answer(200, {"id": dupes[key], "duplicate": True})
            bid = str(uuid.uuid4())
            dupes[key] = bid
            ex = {k: v for k, v in body.items() if k not in ("raw", "marked")}
            received[bid] = {"example": ex, "raw": files["raw"], "marked": files.get("marked"), "via": via}
            calls.append((self.path, task, 201))
            session = "S-" + hmac.new(b"bank", (body["source"]["app"] + "\n" + body["session"]).encode(), hashlib.sha256).hexdigest()[:16]
            return self.answer(201, {"id": bid, "area": body.get("area"), "task": task, "session": session,
                                     "stripped": ["acquisition.operator"] if "operator" in body.get("acquisition", {}) else [],
                                     "files": ["raw.png", "marked.jpg"]})


fport = free_port()
intake = ThreadingHTTPServer(("127.0.0.1", fport), Intake)
threading.Thread(target=intake.serve_forever, daemon=True).start()

# ---- Nucleo
work = tempfile.mkdtemp(prefix="ai-examples-test-", dir=BUILD)
port = free_port()
TOKEN = "m" * 40
OTHER = "o" * 40
clients = os.path.join(work, "clients.json")
with open(clients, "w") as f:
    json.dump({"clients": [
        {"name": "mff", "token": TOKEN, "users": [USER], "ai_sources": ["crystaleye"]},
        {"name": "other", "token": OTHER, "users": [USER], "ai_sources": ["scouteum"]}]}, f)
os.chmod(clients, 0o600)
token_file = os.path.join(work, "ai.token")
with open(token_file, "w") as f:
    f.write(INTAKE_TOKEN + "\n")
os.chmod(token_file, 0o600)
instruments = os.path.join(work, "instruments")
os.makedirs(instruments)
KEY = os.urandom(32)
with open(os.path.join(instruments, "scope.json"), "w") as f:
    json.dump({"title": "Test scope", "agent_networks": ["127.0.0.1/32"], "controllers": [USER], "ai_source": "temcontrol"}, f)
with open(os.path.join(instruments, "scope.key"), "w") as f:
    f.write(base64.b64encode(KEY).decode())
os.chmod(os.path.join(instruments, "scope.key"), 0o600)
os.makedirs(f"{work}/storage")
pics = os.path.join(BUILD, "examples-pics")
os.makedirs(pics, exist_ok=True)


def write_conf(path, port, ai):
    with open(path, "w") as f:
        f.write(f"""[storage]
root={work}/storage
[http]
listen=127.0.0.1
port={port}
allowed_networks=127.0.0.1/32
[apps]
registration_dirs={BUILD}/apps-examples
[local]
max_cpus=2
max_jobs=2
[access]
admins={USER}
users_group=DomainUsers
clients_file={clients}
[instruments]
dir={instruments}
[mariadb]
user={USER}
socket=/run/mysqld/mysqld.sock
database_prefix=nucleodev_examples_
[paths]
nucleo_run={BUILD}/src/run/nucleo-run
nucleo_launch={BUILD}/src/launch/nucleo-launch
plugins={BUILD}/plugins
""" + (f"[ai]\nendpoint=http://127.0.0.1:{fport}/api/ai/internal\ntoken_file={token_file}\nallowed_hosts=127.0.0.1\nexample_max_mb=32\n" if ai else ""))


conf = os.path.join(work, "nucleo.conf")
write_conf(conf, port, True)
log = open(os.path.join(work, "service.log"), "w")
svc = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf, "serve"], stdout=log, stderr=subprocess.STDOUT,
                       env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf))
BASE = f"http://127.0.0.1:{port}/api/v1"


def http(method, url, data=None, headers=None, timeout=90):
    req = urllib.request.Request(url, data=data, method=method)
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        body = e.read()
        try:
            return e.code, json.loads(body or b"{}")
        except ValueError:
            return e.code, {"raw": body[:200]}
    except urllib.error.URLError as e:
        return 0, {"error": str(e)}


def call(method, path, body=None, who="munge", raw_body=None, ctype="application/json", base=None):
    h = {"Content-Type": ctype}
    if who == "munge":
        cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
        h["Authorization"] = "Munge " + cred
    else:
        h["Authorization"] = "Bearer " + who
        h["X-Nucleo-On-Behalf-Of"] = USER
    data = raw_body if raw_body is not None else (json.dumps(body).encode() if body is not None else None)
    return http(method, (base or BASE) + path, data, h)


def agent(op, body=None, raw=None, inst="scope"):
    path = f"/api/v1/instruments/{inst}/agent/examples/{op}"
    data = raw if raw is not None else json.dumps(body, separators=(",", ":")).encode()
    ts = str(int(time.time()))
    nonce = str(uuid.uuid4())
    canonical = f"POST\n{path}\n{ts}\n{nonce}\n".encode() + hashlib.sha256(data).hexdigest().encode()
    sig = base64.b64encode(hmac.new(KEY, canonical, hashlib.sha256).digest()).decode()
    h = {"Content-Type": "application/octet-stream" if raw is not None else "application/json",
         "Authorization": f"Nucleo-HMAC instrument={inst}, ts={ts}, nonce={nonce}, sig={sig}"}
    return http("POST", f"http://127.0.0.1:{port}{path}", data, h)


def wait_up(base):
    for _ in range(150):
        st, _o = http("GET", base + "/health")
        if st == 200:
            return True
        time.sleep(0.2)
    return False


def wait_state(ex, state, timeout=30, who="munge"):
    end = time.time() + timeout
    o = {}
    while time.time() < end:
        st, o = call("GET", f"/ai/examples/{ex}", who=who)
        if o.get("state") == state:
            return o
        time.sleep(0.3)
    return o


def bank(o):
    return received.get(o.get("bank", {}).get("id"))


LABEL = {"kind": "points", "units": "px", "points": [{"x": 20, "y": 30, "class": "hole"}], "values": {"dx_um": 0.4}}
ACQ = {"magnification": 190, "exposure_ms": 1000, "operator": "someone"}

try:
    check("service is up", wait_up(BASE))
    st, o = call("GET", "/ai/examples/status")
    check("status (admin): relay on, nothing queued", st == 200 and o.get("enabled") is True and o.get("queued") == 0, o)

    # ---- the bank busy once: queued now, retried after a minute (checked at the end)
    st, fr = call("POST", "/ai/examples/files", raw_body=png(8, 8), ctype="image/png")
    st, busy = call("POST", "/ai/examples", {"app": "examplestest", "area": "mx", "task": "crystallisation/busy-once", "session": "b1",
                                             "label": {"kind": "classes", "class": "clear"}, "raw": {"file": fr.get("file")}})
    check("bank 503: Nucleo answers queued, with the bank's error and one try", st == 201 and busy.get("state") == "queued"
          and busy.get("tries") == 1 and "503" in busy.get("last_error", ""), (st, busy))
    busy_at = time.time()

    # ---- an instrument agent: files first, then the example; the bank's answer comes back
    raw = tiff16(64, 48)
    marked = jpeg(64, 48)
    st, fr = agent("file", raw=raw)
    check("agent file: 201 with its sha256 and type", st == 201 and fr.get("file") == hashlib.sha256(raw).hexdigest()
          and fr.get("type") == "image/tiff" and fr.get("bytes") == len(raw), (st, fr))
    st, fm = agent("file", raw=marked)
    ex1 = {"area": "cryoem", "task": "alignment/centering", "session": "grid-42", "label": LABEL, "acquisition": ACQ,
           "instrument": {"name": "Glacios"}, "labelledBy": "person", "date": "2026-12-11",
           "source": {"app": "not-me", "version": "2.3.1"}, "client_id": "ep-1",
           "raw": {"file": fr.get("file")}, "marked": {"file": fm.get("file")}}
    st, o = agent("submit", ex1)
    id1 = o.get("id", "")
    check("agent submit: 201, sent, with the bank's answer (id, session, stripped)", st == 201 and o.get("state") == "sent"
          and o.get("bank", {}).get("session", "").startswith("S-") and o.get("bank", {}).get("stripped") == ["acquisition.operator"], (st, o))
    got = bank(o)
    ex = got["example"] if got else {}
    check("bank got: source set by Nucleo (app from the registration, the example's version)",
          ex.get("source") == {"app": "temcontrol", "version": "2.3.1"}, ex.get("source"))
    check("bank got: schemaVersion 1, session as the source gave it", ex.get("schemaVersion") == 1 and ex.get("session") == "grid-42", ex)
    check("bank got: label, acquisition, instrument, date, labelledBy as sent", ex.get("label") == LABEL and ex.get("acquisition") == ACQ
          and ex.get("instrument") == {"name": "Glacios"} and ex.get("date") == "2026-12-11" and ex.get("labelledBy") == "person", ex)
    check("bank got: no client_id, no owner, no user", "client_id" not in ex and USER not in json.dumps(ex) and "agent:" not in json.dumps(ex), ex)
    check("bank got: raw and marked inline, unchanged", got and got["raw"] == raw and got["marked"] == marked
          and got["via"] == {"raw": "inline", "marked": "inline"}, got and got["via"])
    st, o = agent("get", {"id": id1})
    check("agent get: sent, with the bank's answer, without owner or files", st == 200 and o.get("state") == "sent"
          and o.get("bank", {}).get("id") and "owner" not in o and "files" not in o, o)
    st, o = agent("submit", ex1)
    check("agent submit again with the same client_id: the same id, repeat", st == 200 and o.get("id") == id1 and o.get("repeat") is True, (st, o))
    st, o = agent("submit", dict(ex1, client_id="ep-1b"))
    check("staged files are used once (404 raw)", st == 404 and o["error"]["details"].get("field") == "raw", (st, o))
    # The same image and label again: the bank's duplicate, still "sent".
    st, fr = agent("file", raw=raw)
    st, o = agent("submit", {k: v for k, v in dict(ex1, client_id="ep-2", raw={"file": fr["file"]}).items() if k != "marked"})
    check("bank 200 duplicate: sent, bank answer says duplicate; no marked is fine", st == 201 and o.get("state") == "sent"
          and o.get("bank", {}).get("duplicate") is True, (st, o))

    # ---- a large raw image goes through /uploads in chunks
    big = tiff16(2200, 2100, seed=5)
    check("the large image is over 8 MiB", len(big) > 8 * 1024 * 1024, len(big))
    st, fr = agent("file", raw=big)
    st, fm = agent("file", raw=marked)
    st, o = agent("submit", dict(ex1, client_id="big-1", raw={"file": fr.get("file")}, marked={"file": fm.get("file")}))
    got = bank(o)
    check("large raw: sent through an upload (3 chunks of 4 MiB), unchanged; marked inline", st == 201 and o.get("state") == "sent"
          and got and got["via"] == {"raw": "upload", "marked": "inline"} and got["raw"] == big, (st, o, got and got["via"]))

    # ---- Nucleo's own checks
    st, o = agent("file", raw=b"GIF89a not ours")
    check("a file that is not PNG, TIFF or JPEG: 400", st == 400, (st, o))
    st, fr = agent("file", raw=raw)
    st, fm = agent("file", raw=raw)
    st, o = agent("submit", {"area": "cryoem", "task": "alignment/centering", "label": LABEL, "raw": {"file": fr["file"]}})
    check("no session: 400 session", st == 400 and o["error"]["details"].get("field") == "session", (st, o))
    st, o = agent("submit", {"area": "cryoem", "task": "alignment/centering", "session": "s", "label": LABEL,
                             "raw": {"file": fr["file"]}, "marked": {"file": fm["file"]}})
    check("a TIFF as the marked image: 400 marked", st == 400 and o["error"]["details"].get("field") == "marked", (st, o))
    st, o = agent("submit", {"area": "cryoem", "task": "x", "session": "s", "raw": {"file": "0" * 64}})
    check("an unknown staged file: 404 raw", st == 404 and o["error"]["details"].get("field") == "raw", (st, o))
    st, o = agent("submit", {"area": "cryoem", "task": "x", "session": "s", "raw": "abc"})
    check("raw not {file}: 400 raw", st == 400 and o["error"]["details"].get("field") == "raw", (st, o))

    # ---- the bank refuses one (400): refused, final
    st, fr = agent("file", raw=png(9, 9))
    st, o = agent("submit", {"area": "cryoem", "task": "alignment/refuse-me", "session": "r", "label": LABEL, "raw": {"file": fr["file"]}})
    check("bank 400: refused, with the bank's error and code", st == 201 and o.get("state") == "refused" and o.get("http") == 400
          and o.get("code") == "bad_label" and "person" in o.get("reason", ""), (st, o))
    st, fr = agent("file", raw=png(10, 9))
    st, o = agent("submit", {"area": "cryoem", "task": "alignment/conflict", "session": "c", "label": LABEL, "raw": {"file": fr["file"]}})
    check("bank 409 conflict: refused, final", st == 201 and o.get("state") == "refused" and o.get("http") == 409 and o.get("code") == "conflict", (st, o))

    # ---- an MRC raw image passes as application/x-mrc
    mrc = bytearray(1024)
    mrc[0:16] = (16).to_bytes(4, "little") + (8).to_bytes(4, "little") + (1).to_bytes(4, "little") + (1).to_bytes(4, "little")
    mrc[208:212] = b"MAP "
    mrc[212:214] = b"\x44\x44"
    mrc = bytes(mrc) + bytes(range(256))
    st, fr = agent("file", raw=mrc)
    check("agent file: an MRC is application/x-mrc", st == 201 and fr.get("type") == "application/x-mrc", (st, fr))
    st, o = agent("submit", {"area": "cryoem", "task": "alignment/centering", "session": "m", "label": LABEL, "raw": {"file": fr.get("file")}})
    got = bank(o)
    check("MRC: sent inline as application/x-mrc, unchanged", o.get("state") == "sent" and got and got["raw"] == mrc, (st, o))

    # ---- a user through the API
    upng = png(30, 20)
    st, fr = call("POST", "/ai/examples/files", raw_body=upng, ctype="image/png")
    st, fm = call("POST", "/ai/examples/files", raw_body=jpeg(30, 20), ctype="image/jpeg")
    uex = {"app": "examplestest", "area": "mx", "task": "crystallisation/drop-class", "session": "inspection-7",
           "label": {"kind": "classes", "class": "crystals"}, "acquisition": {"zoom": 2},
           "raw": {"file": fr.get("file")}, "marked": {"file": fm.get("file")}}
    st, o = call("POST", "/ai/examples", uex)
    uid = o.get("id", "")
    got = bank(o)
    check("user (MUNGE): sent; source crystaleye with the app's registered version", st == 201 and o.get("state") == "sent" and got
          and got["example"]["source"].get("app") == "crystaleye" and got["example"]["source"].get("version"), (st, o))
    check("user: the app field is not sent on", got and "app" not in got["example"], got and got["example"])
    st, o = call("GET", f"/ai/examples/{uid}")
    check("user get: sent", st == 200 and o.get("state") == "sent", o)
    st, o = call("POST", "/ai/examples", dict(uex, app="nope"))
    check("an unknown app: 400 app", st == 400 and o["error"]["details"].get("field") == "app", (st, o))

    # ---- service clients: their sources and their own examples
    st, fr = call("POST", "/ai/examples/files", who=TOKEN, raw_body=png(31, 20), ctype="image/png")
    st, o = call("POST", "/ai/examples", {k: v for k, v in dict(uex, raw={"file": fr.get("file")}, session="k2").items() if k != "marked"}, who=TOKEN)
    cid = o.get("id", "")
    check("service client with crystaleye: sent", st == 201 and o.get("state") == "sent", (st, o))
    st, o = call("GET", f"/ai/examples/{cid}", who=TOKEN)
    check("service client: its own example", st == 200 and o.get("id") == cid, o)
    st, o = call("GET", f"/ai/examples/{cid}", who=OTHER)
    check("another client: 404 for it", st == 404, o)
    st, o = call("POST", "/ai/examples", dict(uex, raw={"file": "1" * 64}), who=OTHER)
    check("a client without crystaleye in its ai_sources: 403", st == 403, (st, o))
    st, o = call("GET", "/ai/examples/status", who=TOKEN)
    check("status is for admins only (403 to a client)", st == 403, o)

    # ---- a quick request's _ai_examples: files from a file root; failures do not block the answer
    qraw = tiff16(32, 32, seed=9)
    with open(os.path.join(pics, "q.tif"), "wb") as f:
        f.write(qraw)
    with open(os.path.join(pics, "q.jpg"), "wb") as f:
        f.write(jpeg(32, 32))
    qex = {"area": "mx", "task": "crystallisation/drop-class", "session": "q-session", "label": {"kind": "classes", "class": "clear"},
           "raw": {"root": "pics", "path": "q.tif"}, "marked": {"root": "pics", "path": "q.jpg"}}
    st, o = call("POST", "/apps/examplestest/quick/send", {"examples": [qex, {k: v for k, v in qex.items() if k != "session"},
                                                                         dict(qex, raw={"root": "pics", "path": "missing.tif"})]})
    res = o.get("ai_examples", [])
    check("quick: answered, one outcome per example", st == 200 and o.get("sent") is True
          and [r.get("result") for r in res] == ["queued", "failed", "failed"], (st, o))
    check("quick: the failures name code and field, or the file", len(res) == 3 and res[1].get("field") == "session"
          and "missing.tif" in res[2].get("reason", ""), res)
    o = wait_state(res[0].get("id", ""), "sent") if res else {}
    got = bank(o)
    check("quick: the queued example is sent by the relay, unchanged", o.get("state") == "sent" and got and got["raw"] == qraw, o)

    # ---- a job's ai_examples.jsonl
    st, proj = call("POST", "/apps/examplestest/projects", {"name": "export"})
    folder = proj.get("folder")
    jraw = tiff16(24, 16, seed=3)
    jex = {"area": "mx", "task": "crystallisation/drop-class", "session": "job-session", "label": {"kind": "classes", "class": "precipitate"},
           "raw": {"file": "raw.tif"}, "marked": {"file": "marked.jpg"}}
    spec = {"files": {"raw.tif": base64.b64encode(jraw).decode(), "marked.jpg": base64.b64encode(jpeg(24, 16)).decode()},
            "examples": [jex, dict(jex, raw={"file": "../x.tif"}), {k: v for k, v in jex.items() if k != "session"}]}
    st, j = call("POST", f"/apps/examplestest/projects/{folder}/jobs", {"task": "export", "params": {"spec": json.dumps(spec)}, "submit": True})
    end = time.time() + 60
    while time.time() < end:
        st, j = call("GET", f"/apps/examplestest/projects/{folder}/jobs/{j.get('job')}")
        if j.get("state") in ("succeeded", "failed", "cancelled"):
            break
        time.sleep(0.3)
    jobdir = os.path.join(work, "storage", USER, folder, j.get("job", ""))
    state = {}
    for _ in range(50):
        p = os.path.join(jobdir, "ai_examples_state.json")
        if os.path.exists(p):
            state = json.load(open(p))
            break
        time.sleep(0.2)
    jres = state.get("results", [])
    check("job: succeeded, ai_examples_state.json lists each line", j.get("state") == "succeeded" and state.get("lines") == 3
          and state.get("queued") == 1 and [r.get("result") for r in jres] == ["queued", "failed", "failed"], (j.get("state"), state))
    o = wait_state(jres[0].get("id", ""), "sent") if jres else {}
    got = bank(o)
    check("job: the example is sent, unchanged", o.get("state") == "sent" and got and got["raw"] == jraw, o)
    st, o = call("GET", f"/ai/examples/{jres[0].get('id', '')}" if jres else "/ai/examples/x")
    check("job: client_id job:<run id>#1 is Nucleo's, never sent", st == 200 and o.get("client_id", "").startswith("job:")
          and o.get("client_id", "").endswith("#1") and got and "client_id" not in got["example"], o)

    # ---- the busy one: retried a minute later, then sent
    left = 75 - (time.time() - busy_at)
    o = wait_state(busy.get("id", ""), "sent", timeout=max(left, 5))
    with lock:
        seq = [c[2] for c in calls if c[1] == "crystallisation/busy-once"]
    check("bank 503: retried after about a minute, then sent", o.get("state") == "sent" and seq == [503, 201], (o, seq))

    # ---- the bank refuses Nucleo's token (401): the relay pauses, the example stays queued
    with open(token_file, "w") as f:
        f.write("wrong-token\n")
    st, fr = call("POST", "/ai/examples/files", raw_body=png(7, 7), ctype="image/png")
    st, o = call("POST", "/ai/examples", {k: v for k, v in dict(uex, raw={"file": fr.get("file")}, session="p1").items() if k != "marked"})
    pid = o.get("id", "")
    check("bank 401: queued", st == 201 and o.get("state") == "queued" and "401" in o.get("last_error", ""), (st, o))
    st, o = call("GET", "/ai/examples/status")
    check("bank 401: the relay pauses (paused_until, last_error)", st == 200 and "paused_until" in o and "401" in o.get("last_error", "")
          and o.get("queued") == 1, o)
    st, fr = call("POST", "/ai/examples/files", raw_body=png(6, 6), ctype="image/png")
    st, o = call("POST", "/ai/examples", {k: v for k, v in dict(uex, raw={"file": fr.get("file")}, session="p2").items() if k != "marked"})
    with lock:
        n401 = len([c for c in calls if c[2] == 401])
    check("while paused, a new example is queued without a call", st == 201 and o.get("state") == "queued" and o.get("tries") == 0
          and n401 == 1, (o, n401))
finally:
    svc.terminate()
    svc.wait(10)

# ---- a second service with the relay off
port2 = free_port()
conf2 = os.path.join(work, "nucleo-off.conf")
write_conf(conf2, port2, False)
log2 = open(os.path.join(work, "service-off.log"), "w")
svc2 = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf2, "serve"], stdout=log2, stderr=subprocess.STDOUT,
                        env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf2))
BASE2 = f"http://127.0.0.1:{port2}/api/v1"
try:
    check("relay off: service is up", wait_up(BASE2))
    st, o = call("POST", "/ai/examples/files", raw_body=png(5, 5), ctype="image/png", base=BASE2)
    check("relay off: /ai/examples answers 404 examples_off", st == 404 and o["error"]["code"] == "examples_off", o)
    st, o = call("POST", "/apps/examplestest/quick/send", {"examples": [{"area": "mx"}]}, base=BASE2)
    check("relay off: the quick request runs, its examples skipped", st == 200
          and [r.get("reason") for r in o.get("ai_examples", [])] == ["examples_off"], o)
finally:
    svc2.terminate()
    svc2.wait(10)
    intake.shutdown()

print(f"{sum(results)}/{len(results)} passed")
if all(results):
    shutil.rmtree(work, ignore_errors=True)
sys.exit(0 if all(results) else 1)
