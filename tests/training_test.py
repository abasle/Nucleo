#!/usr/bin/env python3
"""The old AI training store, now read only, and its records sent to mff-ai's bank (docs/ai-examples.md §8).

    tests/training_test.py <build dir>

Lays out an old training store on disk (format 1: records of five cases, images, one image no record uses), starts a
stand-in of mff-ai's intake and its own Nucleo ([training] root and [ai]), and checks: the store's records forwarded at
start (area, task and source per case, marks in px, polygons as boxes, score as values, class, session, date,
labelledBy, the image's bytes), the ledger (a second forward sends nothing), the store's files unchanged and nothing
removed by the check, reads still served, every write route answering 410 training_moved, a quick request's
_training_writes and a job's training.jsonl sent to the bank (an "update" with no image completed from the old store),
and a second service with the relay off.
"""
import base64, hashlib, hmac, io, json, os, shutil, socket, subprocess, sys, tempfile, threading, time
import urllib.error, urllib.parse, urllib.request, uuid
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


def png(w, h, colour=(200, 30, 30)):
    b = io.BytesIO()
    Image.new("RGB", (w, h), colour).save(b, "PNG")
    return b.getvalue()


def jpeg(w, h, colour=(10, 120, 200)):
    b = io.BytesIO()
    Image.new("RGB", (w, h), colour).save(b, "JPEG", quality=90)
    return b.getvalue()


# ---- the stand-in intake (examples inline only: the test's images are small)
PREFIX = "/api/ai/internal/training"
INTAKE_TOKEN = "i" * 48
received = []   # {"example", "raw", "t"}
lock = threading.Lock()
active = [0, 0]  # requests being answered now, the most at once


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
        with lock:
            active[0] += 1
            active[1] = max(active[1], active[0])
        try:
            time.sleep(0.05)  # an intake that takes a moment, so overlapping sends would show
            return self.post()
        finally:
            with lock:
                active[0] -= 1

    def post(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))) or b"{}")
        if self.headers.get("Authorization") != "Bearer " + INTAKE_TOKEN:
            return self.answer(401, {"error": "not Nucleo's token", "code": "unauthorized"})
        if self.path != PREFIX + "/examples" or "data" not in body.get("raw", {}):
            return self.answer(404, {"error": "no such path", "code": "not_found"})
        with lock:
            raw = base64.b64decode(body["raw"]["data"])
            received.append({"example": {k: v for k, v in body.items() if k != "raw"}, "raw": raw, "t": time.time()})
            return self.answer(201, {"id": str(uuid.uuid4()), "area": body.get("area"), "task": body.get("task"),
                                     "session": "S-0123456789abcdef", "stripped": [], "files": ["raw.png"]})


def got(pred):
    with lock:
        return [r for r in received if pred(r["example"])]


def wait_for(fn, seconds=30):
    end = time.time() + seconds
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(0.2)
    return fn()


fport = free_port()
intake = ThreadingHTTPServer(("127.0.0.1", fport), Intake)
threading.Thread(target=intake.serve_forever, daemon=True).start()

# ---- the old store, as Nucleo 0.16-0.28 wrote it
work = tempfile.mkdtemp(prefix="training-test-", dir=BUILD)
troot = f"{work}/training"
images = {}


def put_image(data, typ, w, h, ext, first_seen="2026-12-01T10:00:00Z"):
    sha = hashlib.sha256(data).hexdigest()
    d = f"{troot}/images/{sha[:2]}"
    os.makedirs(d, exist_ok=True)
    with open(f"{d}/{sha}.{ext}", "wb") as f:
        f.write(data)
    with open(f"{d}/{sha}.json", "w") as f:
        json.dump({"sha256": sha, "type": typ, "width": w, "height": h, "bytes": len(data), "first_seen": first_seen, "first_by": USER}, f)
    images[sha] = data
    return {"sha256": sha, "type": typ, "width": w, "height": h, "bytes": len(data)}


def put_record(case, key, imgs, marks=(), score=None, cls=None, marked_by=None, subject=None, status="unchecked", score_label=None,
               instrument=None, time_="2026-11-30T09:00:00Z", revision=1):
    rid = str(uuid.uuid4())
    rec = {"format": 1, "id": rid, "case": case, "key": key, "revision": revision, "complete": True,
           "source": {"app": "traintest" if not instrument else None, "via": "quick:mark" if not instrument else f"agent:{instrument}",
                      "instrument": instrument},
           "marked_by": marked_by, "time": time_, "created": "2026-12-01T10:02:11Z", "updated": "2026-12-01T10:05:40Z",
           "updated_by": marked_by, "subject": subject or {}, "images": imgs, "marks": list(marks), "score": score,
           "score_label": score_label, "class": cls, "data": {}, "event_count": 0, "links": [],
           "validation": {"status": status, "by": None, "at": None, "note": None}}
    d = f"{troot}/records/{case}/2026-12/{rid}"
    os.makedirs(d)
    with open(f"{d}/record.json", "w") as f:
        json.dump(rec, f)
    with open(f"{d}/history.jsonl", "w") as f:
        f.write(json.dumps({"revision": revision, "time": "2026-12-01T10:05:40Z"}) + "\n")
    return rid


os.makedirs(troot)
with open(f"{troot}/format.json", "w") as f:
    json.dump({"format": 1}, f)
imgA = put_image(png(200, 100), "image/png", 200, 100, "png")
imgB = put_image(png(64, 64, (0, 0, 255)), "image/png", 64, 64, "png")
imgC = put_image(jpeg(80, 60), "image/jpeg", 80, 60, "jpg")
unused = put_image(png(10, 10, (1, 2, 3)), "image/png", 10, 10, "png", first_seen="2026-01-01T00:00:00Z")
DROP_KEY = f"plate123/A1_1/b5.png#{USER}"
r1 = put_record("crystal_drop", DROP_KEY, [dict(imgA, role="drop", name="b5.png")],
                marks=[{"image": 0, "kind": "point", "x": 0.5, "y": 0.25, "units": "fraction", "label": "crystal", "number": 1},
                       {"image": 0, "kind": "box", "x": 20, "y": 10, "w": 30, "h": 40, "units": "px", "label": "crystal"}],
                score=7, score_label="Needles", marked_by=USER, revision=2,
                subject={"barcode": "CE00123", "drop": 1, "imaging_date": "2026-11-30", "well": "A1", "imaging": "visible",
                         "Zoom": 2, "crystal": "PiuB-1", "light": "/home/x/y"})
r2 = put_record("diffraction_class", "diff-1", [imgB], cls="protein", status="validated", subject={"mount_id": "M42"})
r3 = put_record("loop_centring", "scope:centring:1", [imgC], instrument="scope", time_="2026-11-29T08:00:00Z",
                marks=[{"image": 0, "kind": "polygon", "points": [[0.1, 0.2], [0.5, 0.2], [0.3, 0.6]], "units": "fraction", "label": "loop"},
                       {"image": 0, "kind": "point", "x": 40, "y": 30, "units": "px", "label": "centre"}])
r4 = put_record("beam_centring", "tem:1", [], cls="centred", instrument="scope", subject={"session": "tem-session-1"})
r5 = put_record("cryoem_atlas", "s1/atlas", [imgB], subject={"session": "s1"})


def tree(root):
    out = {}
    for dp, _dn, fn in os.walk(root):
        for n in fn:
            p = os.path.join(dp, n)
            if os.path.relpath(p, root) == "index.sqlite":
                continue
            out[os.path.relpath(p, root)] = hashlib.sha256(open(p, "rb").read()).hexdigest()
    return out


before = tree(troot)

# ---- Nucleo
port = free_port()
TOKEN = "m" * 40
clients = os.path.join(work, "clients.json")
with open(clients, "w") as f:
    json.dump({"clients": [{"name": "mff", "token": TOKEN, "users": [USER], "quick": {"traintest": ["mark"]},
                            "training": {"read": True, "write": ["crystal_drop"], "review": True}}]}, f)
os.chmod(clients, 0o600)
token_file = os.path.join(work, "ai.token")
with open(token_file, "w") as f:
    f.write(INTAKE_TOKEN + "\n")
os.chmod(token_file, 0o600)
instruments = os.path.join(work, "instruments")
os.makedirs(instruments)
KEY = os.urandom(32)
with open(os.path.join(instruments, "scope.json"), "w") as f:
    json.dump({"title": "Test scope", "agent_networks": ["127.0.0.1/32"], "controllers": [USER],
               "training_cases": ["beam_centring", "loop_centring"]}, f)
with open(os.path.join(instruments, "scope.key"), "w") as f:
    f.write(base64.b64encode(KEY).decode())
os.chmod(os.path.join(instruments, "scope.key"), 0o600)
os.makedirs(f"{work}/storage")
os.makedirs(f"{BUILD}/training-pics", exist_ok=True)


def write_conf(path, port, ai, endpoint_port=None, queue_max=None, storage=None):
    with open(path, "w") as f:
        f.write(f"""[storage]
root={storage or work + "/storage"}
[http]
listen=127.0.0.1
port={port}
allowed_networks=127.0.0.1/32
[apps]
registration_dirs={BUILD}/apps-training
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
database_prefix=nucleodev_training_
[paths]
nucleo_run={BUILD}/src/run/nucleo-run
nucleo_launch={BUILD}/src/launch/nucleo-launch
plugins={BUILD}/plugins
[training]
root={troot}
""" + (f"[ai]\nendpoint=http://127.0.0.1:{endpoint_port or fport}/api/ai/internal\ntoken_file={token_file}\nallowed_hosts=127.0.0.1\n"
       + (f"example_queue_max={queue_max}\n" if queue_max else "") if ai else ""))


conf = os.path.join(work, "nucleo.conf")
write_conf(conf, port, True)
log = open(os.path.join(work, "service.log"), "w")
svc = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf, "serve"], stdout=log, stderr=subprocess.STDOUT,
                       env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf))
BASE = f"http://127.0.0.1:{port}/api/v1"


def http(method, url, data=None, headers=None, raw=False, timeout=60):
    req = urllib.request.Request(url, data=data, method=method)
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            body = r.read()
            return r.status, (body if raw else json.loads(body or b"{}"))
    except urllib.error.HTTPError as e:
        body = e.read()
        try:
            return e.code, json.loads(body or b"{}")
        except ValueError:
            return e.code, {"raw": body[:200]}
    except urllib.error.URLError as e:
        return 0, {"error": str(e)}


def call(method, path, body=None, who="munge", raw_body=None, ctype="application/json", raw=False, base=None):
    h = {"Content-Type": ctype}
    if who == "munge":
        cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
        h["Authorization"] = "Munge " + cred
    else:
        h["Authorization"] = "Bearer " + who
        h["X-Nucleo-Actor"] = "jsmith"
        h["X-Nucleo-On-Behalf-Of"] = USER
    data = raw_body if raw_body is not None else (json.dumps(body).encode() if body is not None else None)
    return http(method, (base or BASE) + path, data, h, raw=raw)


def agent(op, body):
    path = f"/api/v1/instruments/scope/agent/training/{op}"
    data = json.dumps(body, separators=(",", ":")).encode()
    ts = str(int(time.time()))
    nonce = str(uuid.uuid4())
    canonical = f"POST\n{path}\n{ts}\n{nonce}\n".encode() + hashlib.sha256(data).hexdigest().encode()
    sig = base64.b64encode(hmac.new(KEY, canonical, hashlib.sha256).digest()).decode()
    h = {"Content-Type": "application/json", "Authorization": f"Nucleo-HMAC instrument=scope, ts={ts}, nonce={nonce}, sig={sig}"}
    return http("POST", f"http://127.0.0.1:{port}{path}", data, h)


def wait_up(base):
    for _ in range(150):
        st, _o = http("GET", base + "/health")
        if st == 200:
            return True
        time.sleep(0.2)
    return False


def code(o):
    e = o.get("error")
    return e.get("code") if isinstance(e, dict) else o.get("code")


try:
    check("service is up", wait_up(BASE))
    up_at = time.time()

    # ---- the old store's records, forwarded at start
    def forwarded():
        st, o = call("GET", "/ai/examples/status")
        return o.get("store_forward", {}).get("last_run") and len(received) >= 6 and o
    st_all = wait_for(forwarded)
    check("the backlog is sent without waiting 2 s per example (6 in under 6 s)", len(received) == 6 and time.time() - up_at < 6, time.time() - up_at)
    gaps = [b["t"] - a["t"] for a, b in zip(received, received[1:])]
    check("one example at a time to the bank, at most 5 a second", active[1] == 1 and gaps and min(gaps) >= 0.18, (active, gaps))
    run = (st_all or {}).get("store_forward", {}).get("last_run", {})
    check("forward at start: 5 records, 4 forwarded with examples, 2 with none (no image, no label)",
          run.get("records") == 5 and run.get("forwarded") == 5 and run.get("examples") == 6 and run.get("skipped") == 2
          and run.get("failed") == 0, st_all)
    drop = got(lambda e: e.get("task") == "crystallisation/drop-class")
    pts = [r for r in drop if r["example"]["label"]["kind"] == "points"]
    bxs = [r for r in drop if r["example"]["label"]["kind"] == "boxes"]
    p = pts[0]["example"] if pts else {}
    check("crystal_drop: mx, crystaleye, points in px (fraction x width), class from the mark label, score as values",
          len(drop) == 3 and p.get("area") == "mx" and p.get("source", {}).get("app") == "crystaleye"
          and p["label"] == {"kind": "points", "units": "px", "points": [{"x": 100, "y": 25, "class": "crystal"}], "values": {"score": 7}}, drop)
    cl = [r["example"] for r in drop if r["example"]["label"]["kind"] == "classes"]
    check("crystal_drop: the detailed class (score_label) as a classes example in drop-class, with the score",
          cl and cl[0]["label"] == {"kind": "classes", "class": "Needles", "values": {"score": 7}}, drop)
    check("crystal_drop: a px box kept as it is, with the score",
          bxs and bxs[0]["example"]["label"] == {"kind": "boxes", "units": "px", "boxes": [{"x": 20, "y": 10, "w": 30, "h": 40, "class": "crystal"}],
                                                 "values": {"score": 7}}, bxs)
    check("crystal_drop: session = barcode/imaging date, date of the image, person, the stored image's bytes",
          p.get("session") == "CE00123/2026-11-30" and p.get("date") == "2026-11-30" and p.get("labelledBy") == "person"
          and pts[0]["raw"] == images[imgA["sha256"]] and p.get("schemaVersion") == 1, p)
    check("crystal_drop: acquisition holds only the case's allowed imaging settings (no barcode, well, neutral-key names, paths)",
          p.get("acquisition") == {"imaging": "visible", "zoom": 2}, p)
    check("no client_id in what reaches the bank", all("client_id" not in r["example"] for r in received), received)
    d = got(lambda e: e.get("task") == "xray/diffraction-class")
    check("diffraction_class: scouteum, a class, validated counts as a person, session = mount_id",
          len(d) == 1 and d[0]["example"]["source"]["app"] == "scouteum" and d[0]["example"]["label"] == {"kind": "classes", "class": "protein"}
          and d[0]["example"]["labelledBy"] == "person" and d[0]["example"]["session"] == "M42", d)
    lc = got(lambda e: e.get("task") == "xray/loop-centring")
    lcb = [r["example"] for r in lc if r["example"]["label"]["kind"] == "boxes"]
    lcp = [r["example"] for r in lc if r["example"]["label"]["kind"] == "points"]
    check("loop_centring: a polygon as its bounding box in px", lcb and lcb[0]["label"]["boxes"] == [{"x": 8, "y": 12, "w": 32, "h": 24, "class": "loop"}], lc)
    check("loop_centring: auto (nobody marked it), the instrument's name, the key as session, the JPEG's bytes",
          lcp and lcp[0]["labelledBy"] == "auto" and lcp[0]["instrument"] == {"name": "scope"} and lcp[0]["session"] == "scope:centring:1"
          and lcp[0]["date"] == "2026-11-29" and lc[0]["raw"] == images[imgC["sha256"]], lc)
    check("nothing for beam_centring (no image) or the atlas with no label",
          not got(lambda e: e.get("task") in ("alignment/centering", "processing/atlas")), received)
    ledger = json.load(open(f"{work}/storage/.nucleo/ai-examples/store-forward.json")) if os.path.exists(f"{work}/storage/.nucleo/ai-examples/store-forward.json") else {}
    if not ledger:
        for dp, _dn, fn in os.walk(work):
            if "store-forward.json" in fn:
                ledger = json.load(open(os.path.join(dp, "store-forward.json")))
    check("ledger: each record with its revision, notes for those with none",
          ledger.get("records", {}).get(r1, {}).get("revision") == 2 and ledger["records"][r1].get("examples") == 3
          and "no label" in " ".join(ledger["records"].get(r5, {}).get("notes", [])), ledger)
    st, o = call("POST", "/ai/examples/forward-store")
    check("a second forward sends nothing (ledger)", st == 200 and o.get("records") == 5 and o.get("forwarded") == 0 and len(received) == 6, (st, o))
    st, o = call("POST", "/ai/examples/forward-store", who=TOKEN)
    check("forward-store: admins only", st == 403, (st, o))

    # ---- the store: read only, kept as it is
    st, o = call("GET", "/training/records", who=TOKEN)
    check("reads still served: the 5 records", st == 200 and len(o.get("records", [])) == 5, o)
    st, o = call("GET", f"/training/records/{r1}", who=TOKEN)
    check("reads still served: a record", st == 200 and o.get("score") == 7, o)
    st, b = call("GET", f"/training/images/{imgA['sha256']}", who=TOKEN, raw=True)
    check("reads still served: an image", st == 200 and b == images[imgA["sha256"]], st)
    for name, (m, path, body, raw) in {
        "POST /training/records": ("POST", "/training/records", {"case": "crystal_drop", "key": "x"}, None),
        "POST /training/images": ("POST", "/training/images", None, png(5, 5)),
        "POST /training/images/chunks": ("POST", "/training/images/chunks", {"sha256": "0" * 64}, None),
        "PATCH /training/records/<id>": ("PATCH", f"/training/records/{r1}", {"revision": 2, "score": 1}, None),
        "POST .../validation": ("POST", f"/training/records/{r1}/validation", {"revision": 2, "status": "validated"}, None),
        "POST .../append": ("POST", f"/training/records/{r1}/append", {"images": []}, None),
    }.items():
        st, o = call(m, path, body, who=TOKEN, raw_body=raw, ctype="image/png" if raw else "application/json")
        check(f"{name}: 410 training_moved", st == 410 and code(o) == "training_moved", (st, o))
    st, o = agent("records", {"case": "loop_centring", "key": "k2"})
    check("agent training/records: 410 training_moved", st == 410 and code(o) == "training_moved", (st, o))
    st, o = agent("append", {"case": "loop_centring", "key": "scope:centring:1", "images": []})
    check("agent training/append: 410 training_moved", st == 410 and code(o) == "training_moved", (st, o))
    st, o = agent("cases", {})
    check("agent training/cases still answers", st == 200 and len(o.get("cases", [])) == 2, (st, o))
    st, o = call("POST", "/training/check")
    check("the check rebuilds the index and removes nothing", st == 200 and o.get("records") == 5 and "images_removed" not in o, o)

    # ---- a quick request's _training_writes: to the bank
    pic = png(300, 200, (5, 60, 5))
    with open(f"{BUILD}/training-pics/q1.png", "wb") as f:
        f.write(pic)
    qw = {"op": "upsert", "case": "crystal_drop", "key": "q1.png#${actor}", "image": {"root": "pics", "path": "q1.png"},
          "subject": {"barcode": "CE009", "drop": 2}, "score": 3,
          "marks": [{"image": 0, "kind": "point", "x": 0.1, "y": 0.5, "units": "fraction", "label": "crystal"}]}
    n = len(received)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [qw]})
    tw = (o.get("training_writes") or [{}])[0]
    check("quick: the write queued for the bank (1 example)", st == 200 and o.get("marked") is True and tw.get("result") == "queued"
          and tw.get("key") == f"q1.png#{USER}" and len(tw.get("examples", [])) == 1 and tw["examples"][0].get("kind") == "points", o)
    q = wait_for(lambda: got(lambda e: e.get("session") == "CE009"))
    qe = q[0]["example"] if q else {}
    check("quick: crystaleye's example, the app's version, the file's bytes, x in px",
          qe.get("source", {}).get("app") == "crystaleye" and qe.get("source", {}).get("version") and q[0]["raw"] == pic
          and qe["label"]["points"] == [{"x": 30, "y": 100, "class": "crystal"}] and qe["label"]["values"] == {"score": 3}
          and qe.get("labelledBy") == "person", q)
    st, s = call("GET", f"/ai/examples/{tw['examples'][0]['id']}") if tw.get("examples") else (0, {})
    check("quick: the example's state, for its user", st == 200 and s.get("state") in ("queued", "sent") and s.get("task") == "crystallisation/drop-hit", (st, s))
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [{"op": "update", "case": "crystal_drop", "key": DROP_KEY, "score": 9}]})
    tw = (o.get("training_writes") or [{}])[0]
    up = wait_for(lambda: len(got(lambda e: e.get("label", {}).get("values") == {"score": 9})) >= 3 and got(lambda e: e.get("label", {}).get("values") == {"score": 9}))
    check("quick: an update with no image is completed from the old store's record (its image and marks, the new score)",
          st == 200 and tw.get("result") == "queued" and len(up) == 3 and all(r["raw"] == images[imgA["sha256"]] for r in up)
          and before == tree(troot), (o, up))
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [{"op": "update", "case": "crystal_drop", "key": "none#${actor}", "score": 1}]})
    check("quick: an update of nothing: skipped not_found, the request still answers",
          st == 200 and (o.get("training_writes") or [{}])[0].get("reason") == "not_found", o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, image={"root": "pics", "path": "missing.png"})]})
    check("quick: an upsert whose image cannot be read: 502 training_not_recorded", st == 502 and code(o) == "training_not_recorded", o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, case="loop_centring")]})
    check("quick: a case the app does not declare: 502", st == 502 and code(o) == "training_not_recorded", o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, image={"root": "pics", "path": "q1.png"}, marks=[], score=None)]})
    check("quick: nothing to label: skipped", st == 200 and (o.get("training_writes") or [{}])[0].get("result") == "skipped", o)

    hit = dict(qw, subject={"barcode": "CE011", "drop": 1}, **{"class": "hit"}, score=8, marks=[])
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [hit, dict(hit, subject={"barcode": "CE012", "drop": 1}, **{"class": "no_hit"})]})
    h = wait_for(lambda: len(got(lambda e: e.get("session") in ("CE011", "CE012"))) >= 2 and got(lambda e: e.get("session") in ("CE011", "CE012")))
    labels = sorted((r["example"]["task"], r["example"]["label"]["class"]) for r in (h or []))
    check("quick: a hit / no-hit answer (class) goes to drop-hit as Crystals / No crystals, with the score",
          st == 200 and labels == [("crystallisation/drop-hit", "Crystals"), ("crystallisation/drop-hit", "No crystals")]
          and all(r["example"]["label"]["values"] == {"score": 8} for r in h), (o, h))
    check("quick: the answer says how full the queue is (ai_queue)", o.get("ai_queue", {}).get("max") == 5000
          and isinstance(o.get("ai_queue", {}).get("queued"), int), o)
    uvh = dict(hit, subject={"barcode": "CE013", "drop": 1, "imaging": "UV"}, **{"class": "Positive Hit"})
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [uvh, dict(uvh, subject={"barcode": "CE014", "drop": 1, "imaging": "UV"}, **{"class": "no_hit"})]})
    h2 = wait_for(lambda: len(got(lambda e: e.get("session") in ("CE013", "CE014"))) >= 2 and got(lambda e: e.get("session") in ("CE013", "CE014")))
    labels = sorted((r["example"]["task"], r["example"]["label"]["class"]) for r in (h2 or []))
    check("quick: a UV hit / no-hit goes to uv-drop-class as Positive Hit / Negative Hit (never drop-hit)",
          st == 200 and labels == [("crystallisation/uv-drop-class", "Negative Hit"), ("crystallisation/uv-drop-class", "Positive Hit")], (o, h2))
    q0 = got(lambda e: e.get("session") == "CE009")
    check("quick: a score only goes to drop-hit as values", q0 and q0[0]["example"]["task"] == "crystallisation/drop-hit", q0)
    uv = dict(qw, subject={"barcode": "CE010", "drop": 1, "imaging": "UV"}, score=None, score_label="Clear",
              marks=[{"image": 0, "kind": "box", "x": 1.0, "y": 0.5, "w": 0, "h": 0, "units": "fraction", "label": "crystal"}])
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [uv]})
    u = wait_for(lambda: got(lambda e: e.get("session") == "CE010"))
    check("quick: a UV image goes to crystallisation/uv-drop-class; an empty box is sent 1 px wide and high, inside the image",
          st == 200 and u and all(r["example"]["task"] == "crystallisation/uv-drop-class" for r in u)
          and [r["example"]["label"].get("boxes") for r in u if r["example"]["label"]["kind"] == "boxes"] == [[{"x": 299, "y": 100, "w": 1, "h": 1, "class": "crystal"}]], (o, u))

    # ---- a job's training.jsonl: to the bank
    st, proj = call("POST", "/apps/traintest/projects", {"name": "export"})
    folder = proj.get("folder")
    atlas = png(200, 150, (90, 90, 90))
    lines = [
        {"op": "upsert", "case": "cryoem_atlas", "key": "s2/atlas", "image": {"file": "atlas.png"}, "subject": {"session": "s2"}, "score": 5,
         "marks": [{"image": 0, "kind": "polygon", "points": [[10, 10], [50, 10], [50, 40]], "units": "px", "label": "square"}]},
        {"op": "upsert", "case": "loop_centring", "key": "nope", "image": {"file": "atlas.png"}},
        {"op": "upsert", "case": "cryoem_atlas", "key": "s2/escape", "image": {"file": "../x.png"}, "subject": {"session": "s2"}},
    ]
    spec = {"files": {"atlas.png": base64.b64encode(atlas).decode()}, "lines": lines}
    st, j = call("POST", f"/apps/traintest/projects/{folder}/jobs", {"task": "export", "params": {"spec": json.dumps(spec)}, "submit": True})
    end = time.time() + 60
    while time.time() < end:
        st, j = call("GET", f"/apps/traintest/projects/{folder}/jobs/{j.get('job')}")
        if j.get("state") in ("succeeded", "failed", "cancelled"):
            break
        time.sleep(0.3)
    jobdir = os.path.join(work, "storage", USER, folder, j.get("job", ""))
    state = wait_for(lambda: os.path.exists(os.path.join(jobdir, "training_state.json")) and json.load(open(os.path.join(jobdir, "training_state.json"))))
    state = state or {}
    res = [x.get("result") for x in state.get("results", [])]
    check("job: training_state.json lists each line (bank on, 1 queued)", j.get("state") == "succeeded" and state.get("bank") == "on"
          and state.get("lines") == 3 and state.get("queued") == 1 and res == ["queued", "failed", "failed"], (j.get("state"), state))
    a = wait_for(lambda: got(lambda e: e.get("session") == "s2"))
    check("job: cryoem processing/atlas, the polygon as a box, score as values, the job's file",
          a and a[0]["example"]["area"] == "cryoem" and a[0]["example"]["task"] == "processing/atlas" and a[0]["example"]["source"]["app"] == "cryoem"
          and a[0]["example"]["label"] == {"kind": "boxes", "units": "px", "boxes": [{"x": 10, "y": 10, "w": 40, "h": 30, "class": "square"}],
                                           "values": {"score": 5}} and a[0]["raw"] == atlas, a)

    after = tree(troot)
    check("the old store's files are unchanged, none removed (the unused image too)", after == before
          and any(k.endswith(unused["sha256"] + ".png") for k in after), set(before) ^ set(after))
finally:
    svc.terminate()
    svc.wait(10)

# ---- a second service with the relay off (the store on)
port2 = free_port()
conf2 = os.path.join(work, "nucleo-off.conf")
write_conf(conf2, port2, False)
log2 = open(os.path.join(work, "service-off.log"), "w")
svc2 = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf2, "serve"], stdout=log2, stderr=subprocess.STDOUT,
                        env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf2))
BASE2 = f"http://127.0.0.1:{port2}/api/v1"
try:
    check("relay off: service is up", wait_up(BASE2))
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [{"op": "upsert", "case": "crystal_drop", "key": "k#${actor}"}]}, base=BASE2)
    check("relay off: the quick request runs, its training writes skipped (examples_off)", st == 200
          and [w.get("reason") for w in o.get("training_writes", [])] == ["examples_off"], o)
    st, o = call("GET", "/training/records", who=TOKEN, base=BASE2)
    check("relay off: the store is still read", st == 200 and len(o.get("records", [])) == 5, o)
finally:
    svc2.terminate()
    svc2.wait(10)

# ---- a third service whose bank does not answer, with a queue of 1
port3 = free_port()
conf3 = os.path.join(work, "nucleo-full.conf")
os.makedirs(f"{work}/storage3")
write_conf(conf3, port3, True, endpoint_port=free_port(), queue_max=2, storage=f"{work}/storage3")
log3 = open(os.path.join(work, "service-full.log"), "w")
svc3 = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf3, "serve"], stdout=log3, stderr=subprocess.STDOUT,
                        env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf3))
BASE3 = f"http://127.0.0.1:{port3}/api/v1"
try:
    check("queue of 1: service is up", wait_up(BASE3))
    st3 = wait_for(lambda: call("GET", "/ai/examples/status", base=BASE3)[1].get("store_forward", {}).get("last_run") and
                   call("GET", "/ai/examples/status", base=BASE3)[1], 10) or {}
    lr = st3.get("store_forward", {}).get("last_run", {})
    check("forward into a full queue (2): stops, says queue_full, leaves the rest for its next run",
          lr.get("queue_full") is True and lr.get("forwarded", 0) < 5 and st3.get("queued") == 2 and st3.get("queue_max") == 2, st3)
    w = {"op": "upsert", "case": "crystal_drop", "image": {"root": "pics", "path": "q1.png"}, "score": 2}
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(w, key="f1", subject={"barcode": "F1", "drop": 1})]}, base=BASE3)
    tw = (o.get("training_writes") or [{}])[0]
    check("a full queue: the write fails (example_queue_max), the request answers, ai_queue 2 of 2",
          st == 200 and tw.get("result") == "failed" and "example_queue_max" in tw.get("reason", "")
          and o.get("ai_queue") == {"queued": 2, "max": 2}, o)
finally:
    svc3.terminate()
    svc3.wait(10)

print(f"{sum(results)}/{len(results)} passed")
if all(results):
    shutil.rmtree(work, ignore_errors=True)
sys.exit(0 if all(results) else 1)
