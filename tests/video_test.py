#!/usr/bin/env python3
"""Live video and AI live sessions (docs/instruments.md §9-11) against a service of this build.

    tests/video_test.py BUILD_DIR

Starts its own Nucleo (temporary storage, no MariaDB) with a real-agent instrument "scope" and the simulator
"temcontrol-sim", and a fake of mff-ai's live routes (ai 0.1.141's contract) and a stub of /locate in this process. Checks: the signed
WebSocket upgrade and its refusals, the auth line and mac both ways, close codes 4001 4002 4003 4005, requests on the
socket, pushed commands and leases, frames and credits, the demand profile and the quality ladder, the controller's
video frames, AI sessions (open, turns by frame and by "next", repeats, order, busy, frame_gone, close, the files),
the HTTP fallback (frames, AI turns, results with the poll), and the simulator's AI loop.
"""
import asyncio, base64, hashlib, hmac, io, json, os, shutil, socket, struct, subprocess, sys, tempfile, threading, time
import urllib.error, urllib.request, uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import aiohttp
import numpy as np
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


# ---------------------------------------------------------------- fake mff-ai (live routes)
FAKE_TOKEN = "t" * 48
fake = {"log": [], "sessions": {}, "slow": 0.0, "fail": 0, "n": 0, "locate": []}
flock = threading.Lock()


class FakeAi(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def answer(self, status, body):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def authorised(self):
        if self.headers.get("Authorization") != "Bearer " + FAKE_TOKEN:
            self.answer(401, {"error": {"code": "unauthorised", "message": "bad token"}})
            return False
        return True

    def do_DELETE(self):
        if not self.authorised():
            return
        parts = self.path.strip("/").split("/")
        with flock:
            fake["log"].append({"method": "DELETE", "path": self.path})
            fake["sessions"].pop(parts[-1], None)
        self.answer(200, {})

    def do_POST(self):
        if not self.authorised():
            return
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        parts = self.path.strip("/").split("/")  # api ai internal live [s turns]
        if parts == ["api", "ai", "internal", "locate"]:
            # A stub of mff-ai's /locate: the answer's shape is the stub's, Nucleo passes any shape through.
            pic = body.get("picture", {})
            head, data = pic.get("data", ",").split(",", 1)
            entry = {"body": body, "head": head, "bytes": base64.b64decode(data)}
            with flock:
                fake["locate"].append(entry)
                status = fake["locate_status"].pop(0) if fake.get("locate_status") else 200
            if status != 200:
                self.answer(status, {"error": {"code": "stub", "message": f"stub refusal {status}"}})
                return
            self.answer(200, {"found": True, "picture": {"id": pic.get("id")}, "loop": {"kind": "nylon", "box": [100, 120, 300, 280]},
                              "crystal": {"x": 210, "y": 205}, "size_um": 85.0, "problems": ["low_confidence"]})
            return
        if parts[:4] != ["api", "ai", "internal", "live"]:
            self.answer(404, {"error": {"code": "not_found", "message": self.path}})
            return
        if len(parts) == 4:
            with flock:
                fake["n"] += 1
                sid = f"m-{fake['n']}"
                fake["sessions"][sid] = {"turn": 0, "skill": body.get("skill")}
                fake["log"].append({"method": "POST", "path": self.path, "body": body})
            self.answer(201, {"session": sid, "image": {"max_side": 512, "format": "jpeg", "quality": 90}, "deadline_s": 3,
                              "thinking": "off", "actions": ["beam_shift", "none", "stop"], "limits": {"max_steps": 20}})
            return
        sid = parts[4]
        entry = {"method": "POST", "path": self.path, "body": body, "images": []}
        for f in body.get("frames", []):
            head, data = f["data"].split(",", 1)
            raw = base64.b64decode(data)
            img = Image.open(io.BytesIO(raw))
            entry["images"].append({"head": head, "format": img.format, "size": img.size, "mode": img.mode})
            f["data"] = f"({len(raw)} bytes)"
        with flock:
            fake["log"].append(entry)
            s = fake["sessions"].get(sid)
            fail = fake["fail"] > 0
            if fail:
                fake["fail"] -= 1
        if s is None:
            self.answer(404, {"error": {"code": "not_found", "message": "no session"}})
            return
        if fail:
            self.answer(503, {"error": {"code": "busy", "message": "the model is busy"}})
            return
        time.sleep(fake["slow"])
        m = body.get("measurements", {})
        fr = body["frames"][-1]
        w, h = fr["width"], fr["height"]
        sc = m.get("screen_centre", {"x": 0.5, "y": 0.5})
        tx, ty = sc["x"] * w, sc["y"] * h
        cx, cy = m["centroid"]["x"], m["centroid"]["y"]
        dist = ((tx - cx) ** 2 + (ty - cy) ** 2) ** 0.5
        done = dist < 4
        s["turn"] = body["turn"]
        self.answer(200, {"frame_id": fr["seq"], "skill": s["skill"], "turn": body["turn"],
                          "observation": f"spot {dist:.1f} px from the centre", "advice": "move",
                          "action": {"type": "none" if done else "beam_shift", "dx": round((tx - cx) * 0.8, 2), "dy": round((ty - cy) * 0.8, 2),
                                     "units": "px", "gain": 0.8},
                          "confidence": 0.9, "done": done, "stop_reason": "done" if done else None, "model": "fake", "latency_ms": 5})


fport = free_port()
fsrv = ThreadingHTTPServer(("127.0.0.1", fport), FakeAi)
threading.Thread(target=fsrv.serve_forever, daemon=True).start()

# ---------------------------------------------------------------- the service
work = tempfile.mkdtemp(prefix="video-test-", dir=BUILD)
port = free_port()
instruments = os.path.join(work, "instruments")
os.makedirs(instruments)
os.makedirs(f"{work}/apps")
KEY = os.urandom(32)
with open(f"{instruments}/scope.json", "w") as f:
    json.dump({"title": "Test scope", "agent_networks": ["127.0.0.1/32"], "controllers": [USER], "ai_user": USER,
               "video": {"max_fps": 10, "ai_fps": 5}}, f)
with open(f"{instruments}/scope.key", "w") as f:
    f.write(base64.b64encode(KEY).decode())
os.chmod(f"{instruments}/scope.key", 0o600)
with open(f"{instruments}/far.json", "w") as f:
    json.dump({"title": "Agent elsewhere", "agent_networks": ["10.255.0.0/16"], "controllers": [USER]}, f)
with open(f"{instruments}/far.key", "w") as f:
    f.write(base64.b64encode(KEY).decode())
os.chmod(f"{instruments}/far.key", 0o600)
with open(f"{instruments}/temcontrol-sim.json", "w") as f:
    json.dump({"title": "Sim", "simulator": "tem", "controllers": [USER], "ai_user": USER}, f)
token_file = f"{work}/ai.token"
with open(token_file, "w") as f:
    f.write(FAKE_TOKEN)
os.chmod(token_file, 0o600)
conf = f"{work}/nucleo.conf"
with open(conf, "w") as f:
    f.write(f"""[storage]
root={work}/storage
[http]
listen=127.0.0.1
port={port}
allowed_networks=127.0.0.1/32
[apps]
registration_dirs={work}/apps
[local]
max_cpus=1
max_jobs=1
[access]
admins={USER}
users_group=DomainUsers
[instruments]
dir={instruments}
[mariadb]
host=127.0.0.1
port=1
user={USER}
database_prefix=nucleotest_video_
[ai]
endpoint=http://127.0.0.1:{fport}/api/ai/internal
token_file={token_file}
allowed_hosts=127.0.0.1
[paths]
nucleo_run={BUILD}/src/run/nucleo-run
nucleo_launch={BUILD}/src/launch/nucleo-launch
plugins={BUILD}/plugins
""")
os.makedirs(f"{work}/storage")
log = open(f"{work}/service.log", "w")
svc = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf, "serve"], stdout=log, stderr=subprocess.STDOUT,
                       env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf))
BASE = f"http://127.0.0.1:{port}/api/v1"
WS = f"ws://127.0.0.1:{port}/api/v1/instruments/scope/agent/ws"
DATA = f"{work}/storage/.nucleo/instruments"


def munge():
    return subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()


def http(method, path, body=None, raw=False, timeout=60, headers=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    req.add_header("Authorization", "Munge " + munge())
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            payload = r.read()
            return r.status, (payload if raw else json.loads(payload or b"{}")), r.headers
    except urllib.error.HTTPError as e:
        payload = e.read()
        try:
            return e.code, json.loads(payload or b"{}"), e.headers
        except ValueError:
            return e.code, payload, e.headers


def sign(method, path, body=b"", skew=0):
    ts, nonce = str(int(time.time()) + skew), str(uuid.uuid4())
    canonical = f"{method}\n{path}\n{ts}\n{nonce}\n{hashlib.sha256(body).hexdigest()}".encode()
    sig = base64.b64encode(hmac.new(KEY, canonical, hashlib.sha256).digest()).decode()
    return f"Nucleo-HMAC instrument=scope, ts={ts}, nonce={nonce}, sig={sig}"


def agent_http(op, body, raw=None):
    path = f"/api/v1/instruments/scope/agent/{op}"
    data = raw if raw is not None else json.dumps(body).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=data, method="POST")
    req.add_header("Authorization", sign("POST", path, data))
    req.add_header("Content-Type", "application/octet-stream" if raw is not None else "application/json")
    try:
        with urllib.request.urlopen(req, timeout=40) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def mac(direction, conn_id, n, payload):
    canonical = f"{direction}\n{conn_id}\n{n}\n{hashlib.sha256(payload).hexdigest()}".encode()
    return base64.b64encode(hmac.new(KEY, canonical, hashlib.sha256).digest()).decode()


def frame_payload(header, image):
    h = json.dumps(header, separators=(",", ":")).encode()
    return struct.pack("<I", len(h)) + h + image


def beam_frame(seq, cx, cy, extra=None, w=1024, h=1024):
    yy, xx = np.mgrid[0:h, 0:w]
    d = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2)
    img = (180 + 2620 / (1 + np.exp((d - 110) / 4))).astype("<u2")
    header = {"seq": seq, "time": time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime()), "encoding": "raw", "width": w, "height": h,
              "bits": 12, "stride": w * 2, "offset": 0, "exposure_ms": 100, "centroid": {"x": cx, "y": cy, "radius": 110, "peak": 2800},
              "screen_centre": {"x": 0.5, "y": 0.5}, "calibration_id": "cal-1", "state": {"magnification": 2600}}
    header.update(extra or {})
    return frame_payload(header, img.tobytes())


class Agent:
    def __init__(self, session):
        self.session, self.ws, self.n_out, self.n_in, self.conn_id, self.inbox = session, None, 0, 0, "", []
        self.welcome = None

    async def connect(self, auth=None):
        self.ws = await self.session.ws_connect(WS, headers={"Authorization": auth or sign("GET", "/api/v1/instruments/scope/agent/ws")},
                                                autoping=True, max_msg_size=32 * 1024 * 1024)
        self.welcome = await self.recv_raw(welcome=True)
        self.conn_id = self.welcome["conn_id"]
        return self.welcome

    async def recv_raw(self, welcome=False, timeout=10):
        msg = await self.ws.receive(timeout=timeout)
        if msg.type in (aiohttp.WSMsgType.CLOSE, aiohttp.WSMsgType.CLOSED, aiohttp.WSMsgType.CLOSING):
            return {"_closed": self.ws.close_code}
        data = msg.data.encode() if msg.type == aiohttp.WSMsgType.TEXT else msg.data
        line, payload = data.split(b"\n", 1)
        n, m = line.decode().split(" ")
        n = int(n)
        assert n == self.n_in + 1, f"server n {n} after {self.n_in}"
        assert m == mac("n", "" if welcome else self.conn_id, n, payload), "server mac"
        self.n_in = n
        return json.loads(payload)

    async def send(self, obj, bad_mac=False, n=None):
        payload = json.dumps(obj, separators=(",", ":")).encode()
        self.n_out += 1
        nn = self.n_out if n is None else n
        m = mac("a", self.conn_id, nn, payload)
        if bad_mac:
            m = base64.b64encode(b"x" * 32).decode()
        await self.ws.send_str(f"{nn} {m}\n".encode().decode() + payload.decode())
        return nn

    async def send_frame(self, payload):
        self.n_out += 1
        await self.ws.send_bytes(f"{self.n_out} {mac('a', self.conn_id, self.n_out, payload)}\n".encode() + payload)

    async def expect(self, pred, timeout=10):
        for i, m in enumerate(self.inbox):
            if pred(m):
                return self.inbox.pop(i)
        end = time.time() + timeout
        while time.time() < end:
            m = await self.recv_raw(timeout=max(0.1, end - time.time()))
            if pred(m) or "_closed" in m:
                return m
            self.inbox.append(m)
        return None

    async def request(self, type_, body, timeout=10):
        n = await self.send({"type": type_, "body": body})
        return await self.expect(lambda m: m.get("type") == "answer" and m.get("to") == n, timeout)


async def closed_code(ws, timeout=5):
    try:
        while True:
            msg = await ws.receive(timeout=timeout)
            if msg.type in (aiohttp.WSMsgType.CLOSE, aiohttp.WSMsgType.CLOSED, aiohttp.WSMsgType.CLOSING):
                return ws.close_code
    except asyncio.TimeoutError:
        return None


def stream(name, after=0):
    st, o, _ = http("GET", f"/instruments/{name}/stream?after={after}&limit=5000")
    return o.get("entries", [])


async def main():
    async with aiohttp.ClientSession() as session:
        # ---- the upgrade: a refused one is accepted, then closed at once with a code and a reason, and logged
        async def refused(url, auth):
            ws = await session.ws_connect(url, headers={"Authorization": auth})
            msg = await ws.receive(timeout=5)
            return (msg.data, msg.extra or "") if msg.type == aiohttp.WSMsgType.CLOSE else (None, str(msg))
        code, reason = await refused(WS, sign("GET", "/api/v1/instruments/scope/agent/wx"))
        check("upgrade with a bad signature: closed 4009 with the reason and Nucleo's clock",
              code == 4009 and "signature" in reason and "server_unix=" in reason, (code, reason))
        code, reason = await refused(WS, sign("GET", "/api/v1/instruments/scope/agent/ws", skew=-296))
        su = int(reason.split("server_unix=")[1]) if "server_unix=" in reason else 0
        check("upgrade signed with a clock 296 s slow: closed 4009 'more than 120 s', server_unix within 5 s of now",
              code == 4009 and "120 s" in reason and abs(su - time.time()) < 5, (code, reason))
        code, reason = await refused(f"ws://127.0.0.1:{port}/api/v1/instruments/temcontrol-sim/agent/ws", sign("GET", "/x"))
        check("upgrade to a simulated instrument: closed 4007", code == 4007 and "temcontrol-sim" in reason, (code, reason))
        code, reason = await refused(f"ws://127.0.0.1:{port}/api/v1/instruments/nosuch/agent/ws", sign("GET", "/x"))
        check("upgrade to an unknown instrument: closed 4007", code == 4007, (code, reason))
        code, reason = await refused(f"ws://127.0.0.1:{port}/api/v1/instruments/far/agent/ws", sign("GET", "/api/v1/instruments/far/agent/ws"))
        check("upgrade from an address outside agent_networks: closed 4008", code == 4008 and "127.0.0.1" in reason, (code, reason))
        time.sleep(0.3)
        svc_log = open(f"{work}/service.log").read()
        check("each refusal is one line in the service log with its code and reason",
              svc_log.count("refused: 4009") == 2 and svc_log.count("refused: 4007") == 2 and svc_log.count("refused: 4008") == 1, svc_log[-2000:])
        st, o = agent_http("ws", {})
        check("POST /agent/ws (not an upgrade): 400", st == 400, o)

        a = Agent(session)
        w = await a.connect()
        check("welcome: protocol 1, conn_id, 2 credits, idle profile, ping_s 15, max 16 MiB",
              w.get("protocol") == 1 and w["conn_id"].startswith("w-") and w["credits"] == 2 and w["profile"]["max_fps"] == 0
              and w["ping_s"] == 15 and w["max_message_bytes"] == 16 * 1024 * 1024 and "lease" in w, w)
        ans = await a.request("hello", {"agent": "test-agent", "version": "1", "commands": [{"name": "get_state", "control": False, "args": []},
                                                                                             {"name": "beam_shift", "args": []}]})
        check("hello on the socket: answer 200 with the status", ans and ans["status"] == 200 and ans["body"]["name"] == "scope", ans)
        st, o, _ = http("GET", "/instruments/scope")
        check("the agent is online while its socket is open", st == 200 and o["online"] is True and o["agent"]["id"] == "test-agent", o)

        # ---- commands and leases are pushed
        st, c, _ = http("POST", "/instruments/scope/commands", {"request_id": str(uuid.uuid4()), "command": "get_state", "args": {}})
        cmd = await a.expect(lambda m: m.get("type") == "command")
        check("a command is pushed on the socket at once", st == 202 and cmd and cmd["command"]["id"] == c["id"], (st, c, cmd))
        ans = await a.request("ack", {"ids": [c["id"]]})
        ans2 = await a.request("reply", {"id": c["id"], "ok": True, "result": {"magnification": 2600}})
        st, o, _ = http("GET", f"/instruments/scope/commands/{c['id']}")
        check("ack and reply on the socket: the command succeeded", ans["status"] == 200 and ans2["status"] == 200 and o["status"] == "succeeded", (ans, ans2, o))
        st, o, _ = http("POST", "/instruments/scope/lease", {"on_behalf_of": "web-user"})
        lm = await a.expect(lambda m: m.get("type") == "lease")
        check("a lease change is pushed on the socket", st == 201 and lm and lm["lease"]["remote"]["on_behalf_of"] == "web-user", (st, lm))
        http("POST", "/instruments/scope/lease/release", {"on_behalf_of": "web-user"})
        ans = await a.request("events", {"events": [{"id": str(uuid.uuid4()), "time": "2026-12-08T10:00:00.000Z", "kind": "progress", "data": {"f": 1}}]})
        check("events on the socket: added 1", ans["status"] == 200 and ans["body"]["added"] == 1, ans)
        ans = await a.request("state", {"state": "x"})
        check("a bad request on the socket: its HTTP error as the answer (400)", ans["status"] == 400 and ans["body"]["error"]["code"] == "bad_request", ans)

        # ---- demand and frames
        st, o, hd = http("GET", "/instruments/scope/video/frame?wait=0", raw=True)
        check("no frame yet: 204", st == 204, (st, o))
        prof = await a.expect(lambda m: m.get("type") == "profile")
        check("a viewer makes demand: profile 10 fps raw, reason viewer", prof and prof["max_fps"] == 10 and prof["encoding"] == "raw"
              and prof["reason"] == "viewer" and prof["max_side"] == 0, prof)
        await a.send_frame(beam_frame(1, 600.0, 450.0))
        cr = await a.expect(lambda m: m.get("type") == "credit")
        check("a frame is stored: credit {add 1, frame 1}", cr and cr["add"] == 1 and cr["frame"] == 1, cr)
        st, img, hd = http("GET", "/instruments/scope/video/frame?after=-1", raw=True)
        im = Image.open(io.BytesIO(img)) if st == 200 else None
        hdr = json.loads(base64.b64decode(hd.get("X-Frame-Header", ""))) if st == 200 else {}
        check("the viewer gets the frame as JPEG with its headers (seq 1, 1024 x 1024, 12 bits, the header)",
              st == 200 and im.format == "JPEG" and im.size == (1024, 1024) and hd.get("X-Frame-Seq") == "1" and hd.get("X-Frame-Bits") == "12"
              and hdr.get("centroid", {}).get("x") == 600.0, (st, hd))
        st, img, hd = http("GET", "/instruments/scope/video/frame?after=-1&max_side=256&encoding=png", raw=True)
        im = Image.open(io.BytesIO(img)) if st == 200 else None
        check("max_side=256 and encoding=png: a 256 x 256 PNG", st == 200 and im.format == "PNG" and im.size == (256, 256), (st, hd))
        # The stretch: the disc is bright and the background dark in 8 bits.
        st, img, hd = http("GET", "/instruments/scope/video/frame?after=-1", raw=True)
        arr = np.asarray(Image.open(io.BytesIO(img)).convert("L"))
        check("12-bit frames are stretched to 8 bits (disc bright, background dark)", arr[450, 600] > 200 and arr[20, 20] < 40, (arr[450, 600], arr[20, 20]))
        box = {}
        t = threading.Thread(target=lambda: box.update(r=http("GET", "/instruments/scope/video/frame?after=1&wait=5", raw=True)))
        t.start()
        await asyncio.sleep(0.5)
        await a.send_frame(beam_frame(2, 600.0, 450.0))
        await a.expect(lambda m: m.get("type") == "credit")
        await asyncio.get_running_loop().run_in_executor(None, t.join)
        check("a waiting viewer gets the next frame (long-poll)", box["r"][0] == 200 and box["r"][2].get("X-Frame-Seq") == "2", box["r"][0])
        st, o, _ = http("GET", "/instruments/scope/video")
        check("GET video: profile, ring, latest, socket", st == 200 and o["socket"] is True and o["latest"]["seq"] == 2 and o["ring"]["frames"] >= 1, o)

        # ---- the ladder: frames short of the profile while the agent drops for want of credit
        stop = threading.Event()

        def viewer():
            while not stop.is_set():
                http("GET", "/instruments/scope/video/frame?wait=1&fps=10&after=999999", raw=True)
        vt = threading.Thread(target=viewer)
        vt.start()
        seq = 2
        down = None
        end = time.time() + 9
        while time.time() < end and not down:
            seq += 1
            await a.send_frame(beam_frame(seq, 600.0, 450.0, {"dropped": 4}))
            m = await a.expect(lambda m: m.get("type") in ("credit", "profile"), 2)
            if m and m.get("type") == "profile" and m.get("reason") == "ladder_down":
                down = m
            await asyncio.sleep(0.45)
        check("ladder: short of 10 fps with drops -> one rung down (JPEG q90 at full size)", down and down["encoding"] == "jpeg" and down["max_side"] == 0
              and down["max_fps"] == 10, down)
        stop.set()
        vt.join()
        a.inbox = [m for m in a.inbox if m.get("type") not in ("credit", "profile")]

        # ---- a second socket replaces the first
        b = Agent(session)
        await b.connect()
        code = await closed_code(a.ws)
        check("a second socket of the instrument: the first is closed 4005", code == 4005, code)
        a = b

        # ---- AI sessions
        ans = await a.request("ai_open", {"skill": "beam-centre", "mode": "loop", "operator": "tester"})
        opened = [e for e in fake["log"] if e["path"].endswith("/live")]
        check("ai_open: 201 with the session, the skill's image, deadline_s", ans["status"] == 201 and ans["body"]["session"].startswith("a-")
              and ans["body"]["image"]["max_side"] == 512 and ans["body"]["deadline_s"] == 3, ans)
        check("mff-ai's /live got skill, instrument, requestedBy (ai_user) and operator",
              opened and opened[-1]["body"] == {"skill": "beam-centre", "instrument": "scope", "requestedBy": USER, "operator": "tester"}, opened)
        sid = ans["body"]["session"]
        seq += 1
        await a.send_frame(beam_frame(seq, 600.0, 450.0))
        await a.expect(lambda m: m.get("type") == "credit")
        ans = await a.request("ai_turn", {"session": sid, "turn": 1, "frame": seq})
        res = await a.expect(lambda m: m.get("type") == "ai_result")
        sent = [e for e in fake["log"] if e["path"].endswith("/turns")][-1]
        check("ai_turn by frame: 202 pending, then ai_result with mff-ai's reply", ans["status"] == 202 and ans["body"]["pending"] is True
              and res and res["turn"] == 1 and res["frames"] == [seq] and res["result"]["action"]["type"] == "beam_shift"
              and abs(res["result"]["action"]["dx"] - (512 - 600) * 0.8) < 0.01, (ans, res))
        check("the turn sent to mff-ai: one JPEG data URL at the skill's 512 px, width/height of the measured frame",
              sent["images"] == [{"head": "data:image/jpeg;base64", "format": "JPEG", "size": (512, 512), "mode": "L"}]
              and sent["body"]["frames"][0]["width"] == 1024 and sent["body"]["frames"][0]["height"] == 1024, sent)
        check("measurements from the frame header: centroid {x,y}, radius, peak, saturated, screen_centre, calibration_id",
              sent["body"]["measurements"] == {"centroid": {"x": 600.0, "y": 450.0}, "radius": 110, "peak": 2800, "saturated": False,
                                               "screen_centre": {"x": 0.5, "y": 0.5}, "calibration_id": "cal-1", "exposure_ms": 100}
              and sent["body"]["state"] == {"magnification": 2600}, sent["body"])
        check("times_ms: nucleo, mff_ai, total", set(res["times_ms"]) == {"nucleo", "mff_ai", "total"}, res)
        ans = await a.request("ai_turn", {"session": sid, "turn": 1, "frame": seq})
        again = await a.expect(lambda m: m.get("type") == "ai_result")
        n_turns = len([e for e in fake["log"] if e["path"].endswith("/turns")])
        check("the same turn again: 200 duplicate, the same result, mff-ai not asked again", ans["status"] == 200 and ans["body"]["duplicate"] is True
              and again["result"] == res["result"] and n_turns == 1, (ans, n_turns))
        ans = await a.request("ai_turn", {"session": sid, "turn": 3, "frame": seq})
        check("a turn out of order: 409 turn_out_of_order", ans["status"] == 409 and ans["body"]["error"]["code"] == "turn_out_of_order", ans)
        ans = await a.request("ai_turn", {"session": sid, "turn": 2, "frame": 999999})
        check("a frame no longer in the ring: 404 frame_gone", ans["status"] == 404 and ans["body"]["error"]["code"] == "frame_gone", ans)
        # "next": the first frame tagged with the last action's move_id
        ans = await a.request("ai_turn", {"session": sid, "turn": 2, "frame": "next",
                                          "last_action": {"turn": 1, "move_id": "mv-1", "type": "beam_shift", "dx": -70, "dy": 50, "units": "px", "applied": True}})
        seq += 1
        await a.send_frame(beam_frame(seq, 530.0, 500.0))
        seq += 1
        await a.send_frame(beam_frame(seq, 530.0, 460.0, {"after_move": "mv-1"}))
        res2 = await a.expect(lambda m: m.get("type") == "ai_result")
        sent = [e for e in fake["log"] if e["path"].endswith("/turns")][-1]
        check("frame \"next\": the first frame tagged after_move = last_action.move_id", ans["status"] == 202 and res2["frames"] == [seq]
              and sent["body"]["measurements"]["centroid"] == {"x": 530.0, "y": 460.0}
              and sent["body"]["last_action"]["move_id"] == "mv-1", (res2, sent["body"].get("measurements")))
        # two frames, newest last
        ans = await a.request("ai_turn", {"session": sid, "turn": 3, "frame": [seq - 1, seq]})
        res3 = await a.expect(lambda m: m.get("type") == "ai_result")
        sent = [e for e in fake["log"] if e["path"].endswith("/turns")][-1]
        check("two frames in one turn, newest last", res3["frames"] == [seq - 1, seq] and len(sent["images"]) == 2
              and [f["seq"] for f in sent["body"]["frames"]] == [seq - 1, seq], res3)
        # busy
        fake["slow"] = 1.5
        await a.request("ai_turn", {"session": sid, "turn": 4, "frame": seq})
        ans = await a.request("ai_turn", {"session": sid, "turn": 5, "frame": seq})
        check("a turn while the last is answered: 409 turn_busy", ans["status"] == 409 and ans["body"]["error"]["code"] == "turn_busy", ans)
        await a.expect(lambda m: m.get("type") == "ai_result", 6)
        fake["slow"] = 0
        # mff-ai busy: the turn fails and may be sent again with the same number
        fake["fail"] = 1
        await a.request("ai_turn", {"session": sid, "turn": 5, "frame": seq})
        r5 = await a.expect(lambda m: m.get("type") == "ai_result")
        ans = await a.request("ai_turn", {"session": sid, "turn": 5, "frame": seq})
        r5b = await a.expect(lambda m: m.get("type") == "ai_result")
        check("mff-ai busy (503): ai_result with error and no action; the same turn number sent again works",
              r5["error"]["http"] == 503 and r5["result"]["action"]["type"] == "none" and ans["status"] == 202 and "error" not in r5b, (r5, r5b))
        # "next" with no frame: timeout after the session's deadline
        ans = await a.request("ai_turn", {"session": sid, "turn": 6, "frame": "next", "last_action": {"move_id": "never"}})
        r6 = await a.expect(lambda m: m.get("type") == "ai_result", 6)
        check("\"next\" and no such frame within deadline_s: stop_reason timeout, error no_frame",
              r6 and r6["error"]["code"] == "no_frame" and r6["result"]["stop_reason"] == "timeout", r6)
        sdir = f"{DATA}/scope/ai/{sid}"
        req1 = json.load(open(f"{sdir}/turns/1.request.json"))
        check("the session's folder: session.json, turns/1.jpg, 1.request.json (no image data), 1.answer.json",
              os.path.exists(f"{sdir}/session.json") and Image.open(f"{sdir}/turns/1.jpg").size == (512, 512)
              and "data:image" not in json.dumps(req1) and req1["frame_headers"][0]["seq"] == res["frames"][0]
              and json.load(open(f"{sdir}/turns/1.answer.json"))["http"] == 200, os.listdir(f"{sdir}/turns"))
        ans = await a.request("ai_close", {"session": sid, "reason": "done"})
        await asyncio.sleep(0.3)
        sj = json.load(open(f"{sdir}/session.json"))
        check("ai_close: 200; mff-ai's session deleted; session.json ended with the reason", ans["status"] == 200
              and any(e["method"] == "DELETE" for e in fake["log"]) and sj["reason"] == "done" and sj["turns"] == 5, (ans, sj))
        ents = stream("scope")
        types = [e["type"] for e in ents]
        check("the stream: ai (opened, ended), ai_result and video entries", "ai_result" in types and "video" in types
              and any(e["type"] == "ai" and e["data"].get("event") == "opened" for e in ents), sorted(set(types)))
        ans = await a.request("ai_turn", {"session": sid, "turn": 7, "frame": seq})
        check("a turn of a closed session: 404 session_not_found", ans["status"] == 404, ans)

        # ---- ai_locate on the socket (§11.7)
        cl = Agent(session)
        await cl.connect()
        buf = io.BytesIO()
        Image.new("RGB", (1624, 1234), (40, 90, 160)).save(buf, "JPEG", quality=90)
        ans = await cl.request("ai_locate", {"picture": {"id": "ws-1", "data": "data:image/jpeg;base64," + base64.b64encode(buf.getvalue()).decode()}},
                               timeout=15)
        check("ai_locate on the socket: answer 200 with mff-ai's answer, id and times_ms",
              ans and ans["status"] == 200 and ans["body"].get("picture") == {"id": "ws-1"} and "times_ms" in ans["body"], ans)

        # ---- the socket's own errors (each on a new connection, which replaces the last)
        c2 = Agent(session)
        await c2.connect()
        await c2.send({"type": "hello", "body": {}}, bad_mac=True)
        check("a bad mac: closed 4001", await closed_code(c2.ws) == 4001)
        c3 = Agent(session)
        await c3.connect()
        await c3.send({"type": "hello", "body": {}}, n=5)
        check("n out of order: closed 4002", await closed_code(c3.ws) == 4002)
        c4 = Agent(session)
        await c4.connect()
        await c4.send({"type": "nonsense", "body": {}})
        check("an unknown type: closed 4003", await closed_code(c4.ws) == 4003)
        c5 = Agent(session)
        await c5.connect()
        await c5.send_frame(b"\x05\x00\x00\x00{bad}")
        check("a malformed frame: closed 4003", await closed_code(c5.ws) == 4003)
        c6 = Agent(session)
        await c6.connect()
        ans = await c6.request("goodbye", {})
        check("goodbye: answered, then closed 1000", ans and ans["status"] == 200 and await closed_code(c6.ws) == 1000, ans)

    # ---- the HTTP fallback
    st, o = agent_http("video/frame", None, raw=beam_frame(500, 512.0, 512.0))
    check("POST /agent/video/frame: 200 {credit, profile}", st == 200 and o["credit"] == {"add": 1, "frame": 500} and "max_fps" in o["profile"], o)
    st, o = agent_http("video/frame", None, raw=b"\x01\x00")
    check("a malformed frame over HTTP: 400", st == 400, o)
    st, o = agent_http("ai/open", {"skill": "beam-centre", "mode": "watch"})
    hsid = o.get("session")
    check("POST /agent/ai/open: 201", st == 201 and hsid, o)
    st, o = agent_http("ai/turn", {"session": hsid, "turn": 1, "frame": 500})
    check("POST /agent/ai/turn: 202", st == 202, o)
    got = None
    end = time.time() + 10
    while time.time() < end and not got:
        st, p = agent_http("poll", {"agent": "test-agent", "wait": 5})
        got = next((m for m in p.get("ai", []) if m.get("type") == "ai_result"), None)
    check("the HTTP agent gets the ai_result with its poll", got and got["session"] == hsid and got["result"]["done"] is True, got)
    st, o = agent_http("ai/close", {"session": hsid, "reason": "stopped"})
    check("POST /agent/ai/close: 200", st == 200, o)

    # ---- one picture to mff-ai's /locate (§11.7), over HTTP: a body above 256 KiB
    rng = np.random.default_rng(1)
    buf = io.BytesIO()
    Image.fromarray(rng.integers(0, 255, (1234, 1624, 3), dtype=np.uint8)).save(buf, "JPEG", quality=90)
    jpeg = buf.getvalue()
    loc = {"picture": {"id": "centring-7", "data": "data:image/jpeg;base64," + base64.b64encode(jpeg).decode(), "width": 1624, "height": 1234},
           "angles": {"omega_deg": 90.0}, "scale": {"um_per_px": 1.2}, "measurements": {"fit": {"x": 1.5, "nested": [1, 2]}},
           "requestedBy": "intruder", "instrument": "elsewhere"}
    t0 = time.time()
    st, o = agent_http("ai/locate", loc)
    check(f"POST /agent/ai/locate with a {len(jpeg) * 4 // 3 // 1024} KiB body: 200 in {int((time.time() - t0) * 1000)} ms", st == 200, (st, o))
    check("the reply is mff-ai's answer unchanged plus id and times_ms",
          o.get("found") is True and o.get("picture") == {"id": "centring-7"} and o.get("problems") == ["low_confidence"]
          and o.get("crystal") == {"x": 210, "y": 205} and str(o.get("id", "")).startswith("l-")
          and set(o.get("times_ms", {})) == {"nucleo", "mff_ai", "total"}, o)
    sent = fake["locate"][-1] if fake["locate"] else {}
    sb = sent.get("body", {})
    check("mff-ai got the agent's body with requestedBy = ai_user and instrument set by Nucleo",
          sb.get("requestedBy") == USER and sb.get("instrument") == "scope" and sb.get("angles") == loc["angles"]
          and sb.get("scale") == loc["scale"] and sb.get("measurements") == loc["measurements"], {k: v for k, v in sb.items() if k != "picture"})
    check("mff-ai got the same picture bytes", sent.get("bytes") == jpeg and sent.get("head") == "data:image/jpeg;base64")
    ldir = f"{work}/storage/.nucleo/instruments/scope/ai/locate/{o.get('id')}"
    req_text = open(f"{ldir}/request.json").read() if os.path.exists(f"{ldir}/request.json") else ""
    check("the call is kept: request.json without image data, picture-1.jpeg, answer.json",
          req_text and "data:image" not in req_text and "picture-1.jpeg" in req_text
          and open(f"{ldir}/picture-1.jpeg", "rb").read() == jpeg and json.load(open(f"{ldir}/answer.json"))["http"] == 200, ldir)
    msgs = "".join(open(os.path.join(dp, fn), errors="replace").read() for dp, _, fns in os.walk(f"{work}/storage/.nucleo/instruments/scope")
                   for fn in fns if fn.endswith((".jsonl", ".log")))
    check("no image data in the instrument's logs", "data:image" not in msgs and base64.b64encode(jpeg[:300]).decode()[:200] not in msgs)
    fake["locate_status"] = [422, 401, 503]
    st, o = agent_http("ai/locate", loc)
    check("mff-ai's 422 reaches the agent as 422 ai_error with mff-ai's body", st == 422 and o["error"]["code"] == "ai_error"
          and o["error"]["details"]["mff_ai"]["error"]["message"] == "stub refusal 422" and "id" in o["error"]["details"], o)
    st, o = agent_http("ai/locate", loc)
    check("mff-ai's 401 (Nucleo's token) reaches the agent as 502", st == 502 and o["error"]["details"]["http"] == 401, o)
    st, o = agent_http("ai/locate", loc)
    check("mff-ai's 503 reaches the agent as 502", st == 502 and o["error"]["details"]["http"] == 503, o)
    st, o = agent_http("ai/locate", {**loc, "picture": {**loc["picture"], "data": "x" * (17 * 1024 * 1024)}})
    check("a locate body over 16 MiB: 413", st == 413, (st, o))

    # ---- the simulator's frames and AI loop
    st, img, hd = http("GET", "/instruments/temcontrol-sim/video/frame?wait=3", raw=True)
    check("the simulator sends frames while a viewer asks (raw 12-bit 1024 x 1024)", st == 200 and hd.get("X-Frame-Bits") == "12"
          and hd.get("X-Frame-Width") == "1024", (st, hd))
    after = max([e["seq"] for e in stream("temcontrol-sim")] + [0])
    st, o, _ = http("POST", "/instruments/temcontrol-sim/simulator", {"ai": {"max_turns": 8}})
    check("simulator AI loop: 202 started", st == 202 and o.get("started") is True, (st, o))
    end, ended = time.time() + 30, None
    while time.time() < end and not ended:
        time.sleep(0.5)
        ended = next((e for e in stream("temcontrol-sim", after) if e["type"] == "event" and e["data"].get("kind") == "sim_ai_loop"
                      and e["data"].get("ended")), None)
    d = ended["data"] if ended else {}
    check("the simulator's loop centres the beam with the (fake) AI: done, under 4 px, in at most 8 turns",
          d.get("reason") == "done" and d.get("distance_px", 99) < 4 and 2 <= len(d.get("turns", [])) <= 8, d)
    check("each loop turn used a frame tagged after the move (frames rise)",
          all(t["frames"][0] < u["frames"][0] for t, u in zip(d.get("turns", []), d.get("turns", [])[1:])), d.get("turns"))


try:
    up = False
    for _ in range(100):
        try:
            urllib.request.urlopen(f"http://127.0.0.1:{port}/api/v1/health", timeout=1).read()
            up = True
            break
        except Exception:
            time.sleep(0.1)
    check("service is up", up)
    asyncio.run(main())
except Exception as e:
    import traceback
    traceback.print_exc()
    check("no exception", False, e)
finally:
    svc.terminate()
    svc.wait(10)
    fsrv.shutdown()

print(f"{sum(results)}/{len(results)} passed")
if all(results):
    shutil.rmtree(work, ignore_errors=True)
else:
    print("kept:", work)
sys.exit(0 if all(results) else 1)
