#!/usr/bin/env python3
"""AI training-data store (docs/training-store.md), against a service of this build.

    tests/training_test.py <build dir>

Starts its own Nucleo (storage, training store, clients.json, an instrument agent slot, the traintest app) and checks:
cases, images (whole, chunked, previews, 16-bit stretch), records (create, upsert, update, unchanged, key_exists,
checks of marks, subject, links), reviewers' edits and validation, the writer's re-send after a review, history and
revisions, a service client with X-Nucleo-Actor, quick requests' _training_writes (file root image, ${actor},
update-only failures that do not block), a job's training.jsonl, an instrument agent's episode (chunks, append, retry,
complete), the check, and a second service with the store off.
"""
import base64, hashlib, hmac, io, json, os, shutil, socket, struct, subprocess, sys, tempfile, time, urllib.error, urllib.parse, urllib.request, uuid, zlib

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


def png16(w, h, lo, hi):
    # A 16-bit greyscale PNG using only lo..hi (CREMP's images): dark unless stretched.
    img = Image.new("I;16", (w, h))
    img.putdata([lo + (x * (hi - lo)) // max(1, w - 1) for y in range(h) for x in range(w)])
    b = io.BytesIO()
    img.save(b, "PNG")
    return b.getvalue()


def tiff16(w, h, lo, hi):
    # A 16-bit greyscale TIFF using only lo..hi: dark unless stretched.
    img = Image.new("I;16", (w, h))
    img.putdata([lo + (x * (hi - lo)) // max(1, w - 1) for y in range(h) for x in range(w)])
    b = io.BytesIO()
    img.save(b, "TIFF")
    return b.getvalue()


work = tempfile.mkdtemp(prefix="training-test-", dir=BUILD)
port = free_port()
TOKEN = "m" * 40
READER = "r" * 40
clients = os.path.join(work, "clients.json")
with open(clients, "w") as f:
    json.dump({"clients": [
        {"name": "mff", "token": TOKEN, "users": [USER], "quick": {"traintest": ["mark"]},
         "training": {"read": True, "write": ["crystal_drop"], "review": True}},
        {"name": "reader", "token": READER, "users": [USER], "training": {"read": True}}]}, f)
os.chmod(clients, 0o600)
instruments = os.path.join(work, "instruments")
os.makedirs(instruments)
KEY = os.urandom(32)
with open(os.path.join(instruments, "scope.json"), "w") as f:
    json.dump({"title": "Test scope", "agent_networks": ["127.0.0.1/32"], "controllers": [USER],
               "training_cases": ["beam_centring", "loop_centring", "xray_centring", "crystal_volume"]}, f)
with open(os.path.join(instruments, "scope.key"), "w") as f:
    f.write(base64.b64encode(KEY).decode())
with open(os.path.join(instruments, "other.json"), "w") as f:
    json.dump({"title": "Other", "agent_networks": ["127.0.0.1/32"], "controllers": [USER], "training_cases": ["beam_centring"]}, f)
OTHER_KEY = os.urandom(32)
with open(os.path.join(instruments, "other.key"), "w") as f:
    f.write(base64.b64encode(OTHER_KEY).decode())
os.chmod(os.path.join(instruments, "scope.key"), 0o600)
os.chmod(os.path.join(instruments, "other.key"), 0o600)
os.makedirs(f"{work}/storage")
troot = f"{work}/training"


def write_conf(path, port, training):
    with open(path, "w") as f:
        f.write(f"""[storage]
root={work}/storage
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
""" + (f"[training]\nroot={training}\nmax_image_mb=8\n" if training else ""))


conf = os.path.join(work, "nucleo.conf")
write_conf(conf, port, troot)
env = dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf)
log = open(os.path.join(work, "service.log"), "w")
svc = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf, "serve"], stdout=log, stderr=subprocess.STDOUT, env=env)
BASE = f"http://127.0.0.1:{port}/api/v1"


def http(method, url, data=None, headers=None, raw=False, timeout=60):
    req = urllib.request.Request(url, data=data, method=method)
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            body = r.read()
            return r.status, (body if raw else json.loads(body or b"{}")), r.headers.get("Content-Type")
    except urllib.error.HTTPError as e:
        body = e.read()
        try:
            return e.code, json.loads(body or b"{}"), None
        except ValueError:
            return e.code, {"raw": body[:200]}, None
    except urllib.error.URLError as e:
        return 0, {"error": str(e)}, None


def munge_headers():
    cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
    return {"Authorization": "Munge " + cred}


def call(method, path, body=None, who="munge", actor="jsmith", behalf=None, raw_body=None, ctype="application/json", raw=False, base=None):
    h = {"Content-Type": ctype}
    if who == "munge":
        h.update(munge_headers())
    else:
        h["Authorization"] = "Bearer " + who
        if actor is not None:
            h["X-Nucleo-Actor"] = urllib.parse.quote(actor, safe="")
        if behalf:
            h["X-Nucleo-On-Behalf-Of"] = behalf
    data = raw_body if raw_body is not None else (json.dumps(body).encode() if body is not None else None)
    st, o, ct = http(method, (base or BASE) + path, data, h, raw=raw)
    return (st, o, ct) if raw else (st, o)


def agent(op, body, inst="scope", key=None):
    path = f"/api/v1/instruments/{inst}/agent/training/{op}"
    data = json.dumps(body, separators=(",", ":")).encode()
    ts = str(int(time.time()))
    nonce = str(uuid.uuid4())
    canonical = f"POST\n{path}\n{ts}\n{nonce}\n".encode() + hashlib.sha256(data).hexdigest().encode()
    sig = base64.b64encode(hmac.new(key or KEY, canonical, hashlib.sha256).digest()).decode()
    h = {"Content-Type": "application/json", "Authorization": f"Nucleo-HMAC instrument={inst}, ts={ts}, nonce={nonce}, sig={sig}"}
    st, o, _ = http("POST", f"http://127.0.0.1:{port}{path}", data, h)
    return st, o


def wait_up(base):
    for _ in range(150):
        st, _o, _ = http("GET", base + "/health")
        if st == 200:
            return True
        time.sleep(0.2)
    return False


try:
    check("service is up", wait_up(BASE))

    # ---- cases and access
    st, o = call("GET", "/training/cases", who=TOKEN)
    names = [c["name"] for c in o.get("cases", [])]
    check("cases: 11, built in", st == 200 and len(names) == 11 and "crystal_volume" in names and "beam_centring" in names, o)
    st, o = call("GET", "/training/cases", who=TOKEN, actor=None)
    check("a service client without X-Nucleo-Actor: 401", st == 401 and "X-Nucleo-Actor" in o["error"]["message"], o)

    # ---- images
    p1 = png(100, 80)
    st, img = call("POST", "/training/images", who=TOKEN, raw_body=p1, ctype="image/png")
    sha1 = hashlib.sha256(p1).hexdigest()
    check("image stored: sha256, type, size", st == 200 and img.get("sha256") == sha1 and img.get("type") == "image/png"
          and img.get("width") == 100 and img.get("height") == 80 and img.get("new") is True, img)
    st, img2 = call("POST", "/training/images", who=TOKEN, raw_body=p1, ctype="image/png")
    check("the same image again: not new", st == 200 and img2.get("new") is False, img2)
    st, o = call("POST", "/training/images", who=TOKEN, raw_body=b"not an image at all", ctype="image/png")
    check("bytes that are not an image: 400", st == 400, o)
    st, o = call("POST", "/training/images", who=READER, raw_body=p1, ctype="image/png")
    check("a read-only client may not upload: 403", st == 403, o)
    st, data, ct = call("GET", f"/training/images/{sha1}", who=TOKEN, raw=True)
    check("the image comes back as stored", st == 200 and data == p1 and ct == "image/png", (st, ct))
    st, data, ct = call("GET", f"/training/images/{sha1}?max=256", who=TOKEN, raw=True)
    check("a preview is a JPEG", st == 200 and ct == "image/jpeg" and data[:2] == b"\xff\xd8", (st, ct))
    t16 = tiff16(64, 32, 1000, 1100)
    st, timg = call("POST", "/training/images", who=TOKEN, raw_body=t16, ctype="image/tiff")
    st2, data, ct = call("GET", f"/training/images/{timg.get('sha256')}?max=256", who=TOKEN, raw=True)
    prev = Image.open(io.BytesIO(data)).convert("L") if st2 == 200 else None
    lo, hi = prev.getextrema() if prev else (0, 0)
    check("16-bit TIFF: stored, and its preview stretched (not black)", st == 200 and timg.get("type") == "image/tiff" and st2 == 200
          and lo < 40 and hi > 215, (st, timg, st2, lo, hi))

    p16 = png16(64, 32, 1000, 1100)
    st, pimg = call("POST", "/training/images", who=TOKEN, raw_body=p16, ctype="image/png")
    st2, data, ct = call("GET", f"/training/images/{pimg.get('sha256')}?max=256", who=TOKEN, raw=True)
    prev = Image.open(io.BytesIO(data)).convert("L") if st2 == 200 else None
    lo, hi = prev.getextrema() if prev else (0, 0)
    check("16-bit PNG: stored, and its preview stretched (not black)", st == 200 and pimg.get("type") == "image/png" and st2 == 200
          and lo < 40 and hi > 215, (st, pimg, st2, lo, hi))

    # ---- records through the service client
    subject = {"barcode": "CE001", "plate_id": 5521, "drop": 1, "well": "A1"}
    rec = {"op": "create", "case": "crystal_drop", "key": "plate1/A1_1.png#jsmith", "subject": subject,
           "images": [{"sha256": sha1, "role": "drop"}], "score": 7, "score_label": "Needles",
           "marks": [{"image": 0, "kind": "point", "x": 0.3, "y": 0.5, "units": "fraction", "label": "crystal", "number": 1}]}
    st, o = call("POST", "/training/records", rec, who=TOKEN)
    r1 = o.get("record", {})
    rid = o.get("id")
    check("create: 201, revision 1, unchecked, marked_by the actor, source client", st == 201 and o.get("result") == "created"
          and r1.get("revision") == 1 and r1.get("validation", {}).get("status") == "unchecked" and r1.get("marked_by") == "jsmith"
          and r1.get("source", {}).get("client") == "mff" and r1["images"][0]["width"] == 100, o)
    check("writer_sent is not shown", "writer_sent" not in r1, r1.keys())
    st, o = call("POST", "/training/records", rec, who=TOKEN)
    check("create with a key taken: 409 key_exists", st == 409 and o["error"]["code"] == "key_exists", o)
    st, o = call("POST", "/training/records", dict(rec, op="upsert"), who=TOKEN)
    check("upsert of the same values: unchanged, no revision", st == 200 and o.get("result") == "unchanged" and o["record"]["revision"] == 1, o)
    st, o = call("POST", "/training/records", dict(rec, op="upsert", score=8, score_label="Plates"), who=TOKEN)
    check("upsert with a new score: updated, revision 2", st == 200 and o.get("result") == "updated" and o["record"]["revision"] == 2
          and o["record"]["score"] == 8, o)
    st, o = call("POST", "/training/records", {"op": "update", "case": "crystal_drop", "key": "nothing-here", "score": 3}, who=TOKEN)
    check("update of a key not there: skipped", st == 200 and o.get("result") == "skipped", o)
    bad_cases = [
        ("a point outside the image", {"marks": [{"image": 0, "kind": "point", "x": 1.2, "y": 0.5}]}),
        ("a label the case does not have", {"marks": [{"image": 0, "kind": "point", "x": 0.2, "y": 0.5, "label": "loop"}]}),
        ("a mark on an image that is not there", {"marks": [{"image": 3, "kind": "point", "x": 0.2, "y": 0.5}]}),
        ("a box running off the image (px)", {"marks": [{"image": 0, "kind": "box", "x": 90, "y": 10, "w": 20, "h": 5, "units": "px"}]}),
        ("a score out of range", {"score": 10}),
        ("a class the case does not have", {"class": "salt"}),
        ("subject without drop", {"subject": {"barcode": "CE001"}}),
        ("an image not in the store", {"images": [{"sha256": "0" * 64}]}),
        ("a link the case does not allow", {"links": [{"rel": "optical", "to": rid}]}),
        ("an unknown field", {"colour": "red"}),
    ]
    for name, change in bad_cases:
        st, o = call("POST", "/training/records", dict(rec, op="upsert", **change), who=TOKEN)
        check(f"refused: {name} (400)", st == 400, o)
    st, o = call("POST", "/training/records", dict(rec, op="upsert", marks=[{"image": 0, "kind": "box", "x": 80, "y": 0, "w": 20, "h": 80, "units": "px", "label": "crystal"}]), who=TOKEN)
    check("a box touching the edge (px) is accepted", st == 200 and o.get("result") == "updated", o)
    st, o = call("POST", "/training/records", dict(rec, case="cryoem_atlas", key="x", subject={"session": "s"}), who=TOKEN)
    check("a case the client may not write: 403", st == 403, o)
    st, o = call("POST", "/training/records", rec, who="munge")
    check("a MUNGE user does not write records directly: 403", st == 403, o)

    # ---- list and get
    st, o = call("GET", "/training/records?case=crystal_drop&subject.barcode=CE001", who=READER)
    s0 = (o.get("records") or [{}])[0]
    check("list: summaries with counts and validation.status", st == 200 and len(o["records"]) == 1 and s0.get("id") == rid
          and s0.get("mark_count") == 1 and s0.get("image_count") == 1 and s0.get("validation", {}).get("status") == "unchecked"
          and s0.get("first_image") == sha1, o)
    st, o = call("GET", "/training/records?subject.plate_id=5521&full=true", who=READER)
    check("list: a number in subject, full records", st == 200 and len(o["records"]) == 1 and "marks" in o["records"][0], o)
    st, o = call("GET", "/training/records?case=crystal_drop&subject.barcode=NOPE", who=READER)
    check("list: no match", st == 200 and o["records"] == [], o)
    st, o = call("GET", f"/training/records/{rid}", who=READER)
    check("get", st == 200 and o.get("id") == rid and o.get("revision") == 3, o)

    # ---- review
    marks_fixed = [{"image": 0, "kind": "point", "x": 0.31, "y": 0.52, "units": "fraction", "label": "crystal", "number": 1}]
    st, o = call("PATCH", f"/training/records/{rid}", {"revision": 3, "marks": marks_fixed, "note": "moved"}, who=TOKEN, actor="Ann Reviewer")
    check("a reviewer's edit: edited, by the actor, revision 4", st == 200 and o.get("validation", {}).get("status") == "edited"
          and o["validation"]["by"] == "Ann Reviewer" and o.get("revision") == 4, o)
    st, o = call("PATCH", f"/training/records/{rid}", {"revision": 3, "score": 6}, who=TOKEN)
    check("a stale revision: 409 revision_conflict", st == 409 and o["error"]["code"] == "revision_conflict", o)
    st, o = call("PATCH", f"/training/records/{rid}", {"revision": 4, "score": 6}, who=READER)
    check("a read-only client may not edit: 403", st == 403, o)
    box_marks = [{"image": 0, "kind": "box", "x": 80, "y": 0, "w": 20, "h": 80, "units": "px", "label": "crystal"}]
    st, o = call("POST", "/training/records", dict(rec, op="upsert", marks=box_marks), who=TOKEN)
    check("the writer re-sends what it sent before: unchanged, the reviewer's marks and status stay", st == 200 and o.get("result") == "unchanged"
          and o["record"]["marks"] == marks_fixed and o["record"]["validation"]["status"] == "edited", o)
    st, o = call("POST", "/training/records", dict(rec, op="upsert", score=9, score_label="Crystals 3D", marks=box_marks), who=TOKEN)
    check("the writer sends a new score: updated, back to unchecked, reviewer's marks kept", st == 200 and o.get("result") == "updated"
          and o["record"]["score"] == 9 and o["record"]["validation"]["status"] == "unchecked" and o["record"]["marks"] == marks_fixed, o)
    rev = o["record"]["revision"]
    st, o = call("POST", f"/training/records/{rid}/validation", {"revision": rev, "status": "validated", "note": "ok"})
    check("an admin (MUNGE) validates", st == 200 and o.get("validation", {}).get("status") == "validated" and o["validation"]["by"] == USER, o)
    st, o = call("POST", f"/training/records/{rid}/validation", {"revision": rev + 1, "status": "maybe"})
    check("an unknown status: 400", st == 400, o)
    st, h = call("GET", f"/training/records/{rid}/history", who=TOKEN)
    ops = [x.get("op") for x in h.get("history", [])]
    check("history: every change, in order", st == 200 and ops == ["create", "update", "update", "review_edit", "update", "validate"], ops)
    st, o = call("GET", f"/training/records/{rid}/revisions/1", who=TOKEN)
    check("revision 1 is the record as created", st == 200 and o.get("score") == 7 and o.get("revision") == 1, o)
    st, o = call("GET", f"/training/records/{rid}/revisions/99", who=TOKEN)
    check("a revision that does not exist: 404", st == 404, o)

    # ---- large records (cremp: a real grid square's hole boxes are 289 KiB): written and edited through the API
    many = [{"image": 0, "kind": "box", "x": (i % 50) * 1.9, "y": (i // 50) * 2.4, "w": 1.5, "h": 1.5, "units": "px", "label": "crystal",
             "number": i, "data": {"epu": "x" * 300, "i": i}} for i in range(1500)]
    big = {"op": "create", "case": "crystal_drop", "key": "big#1", "subject": {"barcode": "CE009", "drop": 1},
           "images": [{"sha256": sha1}], "marks": many}
    st, o = call("POST", "/training/records", big, who=TOKEN)
    bigid = o.get("id")
    check(f"a record of 1500 marks ({len(json.dumps(big)) // 1024} KiB) written by a service client", st == 201 and len(o.get("record", {}).get("marks", [])) == 1500, (st, str(o)[:300]))
    st, o = call("PATCH", f"/training/records/{bigid}", {"revision": 1, "note": "one removed", "marks": many[1:]}, who=TOKEN)
    check("... and a reviewer's edit of it (all marks but one)", st == 200 and len(o.get("marks", [])) == 1499 and o.get("validation", {}).get("status") == "edited", (st, str(o)[:300]))

    # ---- bodies over Qt HTTP Server's own 32 MiB default (mff-core): the route's limit (64 MiB) applies, with a JSON answer
    pad = b'{"revision": 1, "note": "' + b"x" * (40 * 1024 * 1024) + b'"}'
    st, o = call("PATCH", "/training/records/00000000-0000-7000-8000-000000000000", who=TOKEN, raw_body=pad)
    check("a 40 MiB body reaches the route (404 for a record that is not there)", st == 404 and o.get("error", {}).get("code") == "not_found", (st, str(o)[:200]))
    pad = b"x" * (64 * 1024 * 1024 + 512 * 1024)
    st, o = call("PATCH", "/training/records/00000000-0000-7000-8000-000000000000", who=TOKEN, raw_body=pad)
    check("a body over the route's 64 MiB: a JSON 413 too_large", st == 413 and o.get("error", {}).get("code") == "too_large", (st, str(o)[:200]))
    del pad

    # ---- quick requests (_training_writes)
    pic = png(120, 90, (10, 200, 10))
    with open(f"{BUILD}/training-pics/q1.png", "wb") as f:
        f.write(pic)
    qw = {"op": "upsert", "case": "crystal_drop", "key": "q1.png#${actor}", "image": {"root": "pics", "path": "q1.png"},
          "subject": {"barcode": "CE002", "drop": 2}, "score": 7, "score_label": "Needles", "marks": []}
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [qw]})
    tw = (o.get("training_writes") or [{}])[0]
    check("quick: the picture read from the file root, created, key with the user", st == 200 and o.get("marked") is True
          and tw.get("result") == "created" and tw.get("key") == f"q1.png#{USER}", o)
    st, qrec = call("GET", f"/training/records/{tw.get('id')}")
    check("quick record: marked_by the user, via quick:mark, the image's bytes copied", st == 200 and qrec.get("marked_by") == USER
          and qrec.get("source", {}).get("via") == "quick:mark" and qrec["images"][0]["sha256"] == hashlib.sha256(pic).hexdigest()
          and qrec["images"][0]["name"] == "q1.png", qrec)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, image={"root": "pics", "path": "missing.png"})]})
    check("quick: an upsert whose picture is missing stops the request (502 training_not_recorded)", st == 502
          and o["error"]["code"] == "training_not_recorded", o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, op="update", score=8, image={"root": "pics", "path": "missing.png"})]})
    tw = (o.get("training_writes") or [{}])[0]
    check("quick: an update that fails does not block the request (failed, with a reason)", st == 200 and tw.get("result") == "failed"
          and tw.get("reason"), o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, op="update", key="none#${actor}")]})
    check("quick: an update with no record: skipped, reason not_found", st == 200 and o["training_writes"][0]["result"] == "skipped"
          and o["training_writes"][0].get("reason") == "not_found", o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, case="loop_centring")]})
    check("quick: a case the app does not declare: 502", st == 502, o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [dict(qw, score=8)]}, who=TOKEN, actor="Jane Doé", behalf=USER)
    tw = (o.get("training_writes") or [{}])[0]
    check("quick through a service client: ${actor} is X-Nucleo-Actor (UTF-8)", st == 200 and tw.get("result") == "created"
          and tw.get("key") == "q1.png#Jane Doé", o)
    st, o = call("GET", f"/training/records/{tw.get('id')}", who=TOKEN)
    check("... and marked_by is that person", st == 200 and o.get("marked_by") == "Jane Doé", o)

    # ---- a job's training.jsonl
    st, proj = call("POST", "/apps/traintest/projects", {"name": "export"})
    folder = proj.get("folder")
    atlas = png(200, 150, (90, 90, 90))
    lines = [
        {"op": "upsert", "case": "cryoem_atlas", "key": "s1/atlas", "image": {"file": "atlas.png"}, "subject": {"session": "s1"}, "score": 5,
         "marks": [{"image": 0, "kind": "polygon", "points": [[10, 10], [50, 10], [50, 40]], "units": "px", "label": "square"}]},
        {"op": "upsert", "case": "cryoem_square", "key": "s1/sq1", "images": [{"file": "atlas.png", "role": "square"}], "subject": {"session": "s1"},
         "links": [{"rel": "atlas", "case": "cryoem_atlas", "key": "s1/atlas"}]},
        {"op": "upsert", "case": "loop_centring", "key": "nope", "image": {"file": "atlas.png"}},
        {"op": "upsert", "case": "cryoem_atlas", "key": "s1/escape", "image": {"file": "../x.png"}, "subject": {"session": "s1"}},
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
    state = {}
    for _ in range(50):
        if os.path.exists(os.path.join(jobdir, "training_state.json")):
            state = json.load(open(os.path.join(jobdir, "training_state.json")))
            break
        time.sleep(0.2)
    res = [x.get("result") for x in state.get("results", [])]
    check("job: succeeded, training_state.json lists each line", j.get("state") == "succeeded" and state.get("store") == "on"
          and state.get("lines") == 4 and state.get("applied") == 2 and res == ["created", "created", "failed", "failed"], (j.get("state"), state))
    st, o = call("GET", "/training/records?case=cryoem_atlas")
    atlas_id = (o.get("records") or [{}])[0].get("id")
    st, o = call("GET", f"/training/records?linked_to={atlas_id}")
    check("job: the square links to its atlas by key (linked_to)", st == 200 and [r["key"] for r in o.get("records", [])] == ["s1/sq1"], o)
    st, o = call("GET", f"/training/records/{atlas_id}")
    check("job: via job:<user>/<project>/<job>, marked_by the user", o.get("source", {}).get("via") == f"job:{USER}/{folder}/{j.get('job')}"
          and o.get("marked_by") == USER, o)

    # ---- an instrument agent's episode
    frames = [png(80, 60, (i * 40, 0, 0)) for i in range(3)]
    shas = [hashlib.sha256(fr).hexdigest() for fr in frames]
    big = frames[0]
    half = len(big) // 2
    st, o = agent("chunks", {"sha256": shas[0], "type": "image/png", "size": len(big), "offset": 0, "b64": base64.b64encode(big[:half]).decode()})
    check("agent chunk 1 of 2: received, not complete", st == 200 and o.get("received") == half and o.get("complete") is False, o)
    st, o = agent("chunks", {"sha256": shas[0]})
    check("agent: where to resume", st == 200 and o.get("received") == half, o)
    st, o = agent("chunks", {"sha256": shas[0], "type": "image/png", "size": len(big), "offset": half + 5, "b64": base64.b64encode(big[half:]).decode()})
    check("agent: a gap is refused (409, with received)", st == 409 and o["error"]["details"].get("received") == half, o)
    st, o = agent("chunks", {"sha256": shas[0], "type": "image/png", "size": len(big), "offset": 0, "b64": base64.b64encode(big[:half]).decode()})
    check("agent: the same chunk again is fine", st == 200 and o.get("received") == half, o)
    st, o = agent("chunks", {"sha256": shas[0], "type": "image/png", "size": len(big), "offset": half, "b64": base64.b64encode(big[half:]).decode()})
    check("agent chunk 2 of 2: complete, image stored", st == 200 and o.get("complete") is True and o.get("image", {}).get("sha256") == shas[0], o)
    for fr, sh in zip(frames[1:], shas[1:]):
        agent("chunks", {"sha256": sh, "type": "image/png", "size": len(fr), "offset": 0, "b64": base64.b64encode(fr).decode()})
    st, o = agent("chunks", {"sha256": shas[2]})
    check("agent: an image already stored is complete", st == 200 and o.get("complete") is True, o)
    ep = {"op": "upsert", "case": "beam_centring", "key": "ep-1", "complete": False, "marked_by": None,
          "subject": {"session": "sess-A", "experiment": "test"}, "data": {"skill": "beam-centre", "skill_version": 3}}
    st, o = agent("records", ep)
    check("agent: episode created open, marked_by null, source instrument", st == 201 and o["record"]["complete"] is False
          and o["record"]["marked_by"] is None and o["record"]["source"]["instrument"] == "scope", o)
    st, o = agent("cases", {})
    check("agent: its cases", st == 200 and sorted(c["name"] for c in o["cases"]) == ["beam_centring", "crystal_volume", "loop_centring", "xray_centring"], o)
    appended = {"case": "beam_centring", "key": "ep-1",
                "images": [{"index": i, "sha256": shas[i], "meta": {"exposure_ms": 10 * i}} for i in range(3)],
                "events": [{"index": 0, "time": "2026-12-01T10:00:00.000Z", "kind": "ai_proposal", "data": {"dx": 3}},
                           {"index": 1, "time": "2026-12-01T10:00:01.000Z", "kind": "applied", "data": {}}]}
    st, o = agent("append", appended)
    check("agent: append 3 frames and 2 events", st == 200 and o == {"image_count": 3, "event_count": 2, "mark_count": 0}, o)
    st, o = agent("append", appended)
    check("agent: the same append again (a retry): nothing duplicated", st == 200 and o == {"image_count": 3, "event_count": 2, "mark_count": 0}, o)
    st, o = agent("append", {"case": "beam_centring", "key": "ep-1", "images": [{"index": 1, "sha256": shas[0]}]})
    check("agent: another entry at an index taken: 409", st == 409 and o["error"]["details"].get("image_count") == 3, o)
    st, o = agent("append", {"case": "beam_centring", "key": "ep-1", "events": [{"index": 5, "kind": "x"}]})
    check("agent: an index past the end: 409", st == 409, o)
    st, o = agent("records", dict(ep, op="update", **{"class": "centred"}, marks=[{"image": 2, "kind": "point", "x": 40, "y": 30, "units": "px"}]))
    check("agent: update with the result", st == 200 and o.get("result") == "updated" and o["record"]["class"] == "centred", o)
    st, o = agent("complete", {"case": "beam_centring", "key": "ep-1"})
    check("agent: complete", st == 200 and o.get("complete") is True, o)
    # A retry of the whole order after it was complete: accepted, nothing changes.
    st1, o1 = agent("records", ep)
    st2, o2 = agent("append", appended)
    st3, o3 = agent("records", dict(ep, op="update", **{"class": "centred"}, marks=[{"image": 2, "kind": "point", "x": 40, "y": 30, "units": "px"}]))
    st4, o4 = agent("complete", {"case": "beam_centring", "key": "ep-1"})
    check("agent: the whole upload repeated after complete: no error, nothing duplicated", (st1, st2, st3, st4) == (200, 200, 200, 200)
          and o1.get("result") == "unchanged" and o2 == {"image_count": 3, "event_count": 2, "mark_count": 1} and o3.get("result") == "unchanged"
          and o4.get("revision") == o["revision"], (o1, o2, o3, o4))
    st, o = agent("append", {"case": "beam_centring", "key": "ep-1", "events": [{"index": 2, "kind": "late"}]})
    check("agent: a new entry after complete: 409", st == 409, o)
    st, o = agent("get", {"case": "beam_centring", "key": "ep-1"}, inst="other", key=OTHER_KEY)
    check("another instrument does not see it: 404", st == 404, o)
    st, o = agent("records", dict(ep, key="ep-2"), inst="scope", key=OTHER_KEY)
    check("a bad signature: 401", st == 401, o)
    st, o = agent("records", {"op": "upsert", "case": "crystal_drop", "key": "x", "subject": {"barcode": "a", "drop": 1}})
    check("agent: a case not in its training_cases: 403", st == 403, o)
    st, o = call("GET", f"/training/records?case=beam_centring", who=READER)
    epid = (o.get("records") or [{}])[0].get("id")
    st, o = call("GET", f"/training/records/{epid}/events?after=0", who=READER)
    check("events after index 0", st == 200 and o.get("count") == 2 and [e["kind"] for e in o["events"]] == ["applied"], o)

    # ---- a crystal-volume episode (0.20.0): views with their outlines appended together, verdicts per view
    def outline(i, n=200):
        import math
        return [[round(0.5 + 0.2 * math.cos(2 * math.pi * k / n) * (1 + 0.1 * i), 6), round(0.5 + 0.15 * math.sin(2 * math.pi * k / n), 6)] for k in range(n)]
    cv = {"op": "upsert", "case": "crystal_volume", "key": "rot-1", "complete": False, "marked_by": "operator1",
          "subject": {"sample": "lyso-3", "puck": "P7", "pin": 4}}
    st, o = agent("records", cv)
    check("crystal_volume: episode created", st == 201 and o["record"]["case"] == "crystal_volume", o)
    for i in range(3):
        view = {"case": "crystal_volume", "key": "rot-1",
                "images": [{"index": i, "sha256": shas[i], "role": "view", "meta": {"angle_deg": 120 * i}}],
                "marks": [{"index": i, "image": i, "kind": "polygon", "points": outline(i), "units": "fraction", "label": "crystal",
                           "data": {"source": "vlm+sam", "agreement": 0.9, "prompt": {"kind": "point", "x": 0.5, "y": 0.5}}}]}
        st, o = agent("append", view)
    check("crystal_volume: 3 views appended, each with its 200-point outline", st == 200 and o == {"image_count": 3, "event_count": 0, "mark_count": 3}, o)
    st, o = agent("append", view)
    check("crystal_volume: the last view again (a retry): nothing duplicated", st == 200 and o.get("mark_count") == 3, o)
    bad_view = dict(view, marks=[dict(view["marks"][0], label="crystal", points=outline(9))])
    st, o = agent("append", bad_view)
    check("crystal_volume: another outline at a mark index taken: 409", st == 409 and o["error"]["details"].get("mark_count") == 3, o)
    st, o = agent("append", {"case": "crystal_volume", "key": "rot-1", "marks": [{"index": 3, "image": 7, "kind": "point", "x": 0.1, "y": 0.1}]})
    check("crystal_volume: a mark on an image the record does not have: 400", st == 400, o)
    st, o = agent("append", {"case": "crystal_volume", "key": "rot-1", "marks": [{"index": 3, "image": 0, "kind": "point", "x": 0.1, "y": 0.1, "label": "drop"}]})
    check("crystal_volume: a label not of the case: 400", st == 400, o)
    st, o = agent("records", dict(cv, op="update", data={"volume_um3": 1.2e5, "agreement": 0.88, "views": 3, "outliers": [],
                                                       "calibration": {"um_per_px": 1.6, "axis": {"x_px": 400, "tilt_deg": 0.3}, "centre_px": [400, 300]}}))
    check("crystal_volume: volume and calibration in data", st == 200 and o.get("result") == "updated", o)
    st, o = agent("complete", {"case": "crystal_volume", "key": "rot-1"})
    check("crystal_volume: complete", st == 200 and o.get("complete") is True and len(o.get("marks", [])) == 3, o)
    cvid, cvrev = o.get("id"), o.get("revision")
    st, o = call("POST", f"/training/records/{cvid}/validation", {"revision": cvrev, "images": [{"index": 0, "status": "validated"},
                 {"index": 2, "status": "rejected", "note": "outline cuts the crystal"}]})
    vi = o.get("validation", {}).get("images", [])
    check("verdicts per view: kept in validation.images, the record's own status unchanged",
          st == 200 and o["validation"]["status"] == "unchecked" and [(v["index"], v["status"]) for v in vi] == [(0, "validated"), (2, "rejected")]
          and vi[1].get("note") == "outline cuts the crystal" and vi[0].get("by") == USER, o)
    cvrev = o.get("revision")
    st, o = call("POST", f"/training/records/{cvid}/validation", {"revision": cvrev, "images": [{"index": 3, "status": "validated"}]})
    check("a verdict on an image the record does not have: 400", st == 400, o)
    st, o = call("POST", f"/training/records/{cvid}/validation", {"revision": cvrev, "images": [{"index": 0, "status": "validated"}, {"index": 0, "status": "rejected"}]})
    check("the same view twice in one call: 400", st == 400, o)
    st, o = call("POST", f"/training/records/{cvid}/validation", {"revision": cvrev, "images": [{"index": 2, "status": "unchecked"}, {"index": 1, "status": "validated"}], "status": "validated"})
    vi = o.get("validation", {}).get("images", [])
    check("unchecked removes a view's verdict; the record and a view validated in one call",
          st == 200 and o["validation"]["status"] == "validated" and [(v["index"], v["status"]) for v in vi] == [(0, "validated"), (1, "validated")], o)
    cvrev = o.get("revision")
    st, o = call("GET", f"/training/records/{cvid}/history")
    last = (o.get("history") or o.get("lines") or [{}])[-1]
    check("history: the validation line names the views changed", st == 200 and last.get("op") == "validate"
          and last.get("images") == [{"index": 2, "status": "unchecked"}, {"index": 1, "status": "validated"}], last)
    st, rec = call("GET", f"/training/records/{cvid}")
    marks = rec.get("marks", [])
    marks[2] = dict(marks[2], points=outline(2, 150), data={"source": "human"})
    st, o = call("PATCH", f"/training/records/{cvid}", {"revision": cvrev, "marks": marks, "note": "redrew view 2"})
    check("a reviewer redraws one outline: edited, the per-view verdicts stay", st == 200 and o["validation"]["status"] == "edited"
          and len(o["validation"].get("images", [])) == 2, o)
    st, o = agent("records", dict(cv, op="update", marks=[dict(m, points=outline(5)) for m in rec["marks"]]))
    check("the writer sends new outlines: back to unchecked, the per-view verdicts cleared", st == 200 and o["record"]["validation"]["status"] == "unchecked"
          and "images" not in o["record"]["validation"], o)

    # ---- check
    st, o = call("POST", "/training/check")
    check("check: every record indexed, nothing to repair", st == 200 and o.get("records") == 8 and o.get("repaired") == 0, o)
    st, o = call("POST", "/training/check", who=TOKEN)
    check("check: only an admin", st == 403, o)
    recfiles = [os.path.join(dp, "record.json") for dp, _dn, fn in os.walk(f"{troot}/records") if "record.json" in fn]
    check("one record.json per record on disk", len(recfiles) == 8, recfiles)
finally:
    svc.terminate()
    svc.wait(10)

# ---- a second service with the store off
port2 = free_port()
conf2 = os.path.join(work, "nucleo-off.conf")
write_conf(conf2, port2, None)
log2 = open(os.path.join(work, "service-off.log"), "w")
svc2 = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf2, "serve"], stdout=log2, stderr=subprocess.STDOUT,
                        env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf2))
BASE2 = f"http://127.0.0.1:{port2}/api/v1"
try:
    check("store off: service is up", wait_up(BASE2))
    st, o = call("GET", "/training/cases", who=TOKEN, base=BASE2)
    check("store off: /training answers 404 training_off", st == 404 and o["error"]["code"] == "training_off", o)
    st, o = call("POST", "/apps/traintest/quick/mark", {"writes": [{"op": "upsert", "case": "crystal_drop", "key": "k#${actor}"},
                                                                    {"op": "update", "case": "crystal_drop", "key": "k2"}]}, base=BASE2)
    check("store off: the quick request runs, its training writes skipped (training_off)", st == 200
          and [w.get("reason") for w in o.get("training_writes", [])] == ["training_off", "training_off"], o)
finally:
    svc2.terminate()
    svc2.wait(10)

print(f"{sum(results)}/{len(results)} passed")
if all(results):
    shutil.rmtree(work, ignore_errors=True)
sys.exit(0 if all(results) else 1)
