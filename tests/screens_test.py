#!/usr/bin/env python3
"""Qt .ui screens (docs/ui-screens.md): the converter and its build check (nucleo-uic), the shared expression cases,
and the serving on a local Nucleo of this build: screens with ETag, icons, the client's screen rules
(X-Nucleo-Screen, the facility group, the served bindings as the allow-list), the batch quick call, the app's
event stream (answers' events and job changes, long-poll) and image previews of file roots.

    tests/screens_test.py <build dir>
"""
import base64, grp, json, os, pwd, re, shutil, socket, struct, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request, zlib

BUILD = os.path.abspath(sys.argv[1])
SRC = os.path.dirname(os.path.abspath(__file__))
UIC = f"{BUILD}/src/uic/nucleo-uic"
USER = os.environ["USER"]
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:900]}"), flush=True)


work = tempfile.mkdtemp(prefix="screens-test-", dir=BUILD)

# ---------------------------------------------------------------- the converter and the check
FIX = f"{SRC}/screens/fixtures/ok"


def uic(fix, out, extra=()):
    args = [UIC, "--app", "uitest", "--version", "1.0.0", "--registration", f"{fix}/registration.json", "--tasks-dir", f"{fix}/tasks",
            "--bindings", f"{fix}/bind", "--qrc", f"{fix}/res.qrc", "--out", out, *extra,
            f"{fix}/mainwindow.ui", f"{fix}/leftpanel.ui", f"{fix}/setupdialog.ui"]
    p = subprocess.run(args, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


out = f"{work}/ok"
rc, text = uic(FIX, out)
check("converter: the fixtures build (3 screens)", rc == 0 and "3 screen(s) written" in text, text)
main = json.load(open(f"{out}/mainwindow.screen.json"))
check("description: format 1, window, program version", main["format"] == 1 and main["top"] == "window" and main["program"]["version"] == "1.0.0", main)
lay = main["root"]["layout"]
check("promoted LeftPanel is an include of leftpanel", lay["items"][0]["node"].get("include") == "leftpanel", lay["items"][0])
split = lay["items"][1]["node"]["split"]
tabs = split["children"][0]["pages"]
check("splitter, tab pages with titles", split["orientation"] == "vertical" and [p["title"] for p in tabs] == ["Drop", "Information"], split)
grid = tabs[0]["node"]["layout"]
check("grid layout: spans, alignment, stretch", grid["kind"] == "grid" and grid["items"][0]["col_span"] == 2
      and grid["items"][2]["align"] == "right|vcenter" and grid["stretch"] == {"rows": [0, 1], "cols": [1, 0]}, grid)
form = tabs[1]["node"]["layout"]
check("form layout roles, combo items, table headers", [i["role"] for i in form["items"]] == ["label", "field", "spanning"]
      and form["items"][1]["node"]["items"] == ["A1", "A2"] and form["items"][2]["node"]["columns"] == ["Layer", "pH"], form)
text_all = open(f"{out}/mainwindow.screen.json").read()
check("no Qt styling: styleSheet and font dropped", "styleSheet" not in text_all and "color: red" not in text_all and "font" not in text_all)
check("menu bar, actions with shortcut and icon, status bar, tab order", main["menubar"][0]["items"] == ["actionRefresh", "-", "actionSetup"]
      and main["actions"]["actionRefresh"]["shortcut"] == "F5" and main["actions"]["actionRefresh"]["icon"] == "icons/refresh.svg"
      and main["statusbar"]["name"] == "statusbar" and main["tab_order"] == ["wellCombo", "conditionsTable"], main)
check("icon copied", os.path.exists(f"{out}/icons/refresh.svg"))
setup = open(f"{out}/setupdialog.screen.json").read()
check("a private widget's items are not written", "9f8e7d6c" not in setup and '"items_private": true' in setup.replace(" ", "").replace('"items_private":true', '"items_private": true'))
check("absolute layout kept with its size", json.loads(setup)["root"]["layout"]["kind"] == "absolute", setup[:300])
check("bindings copied next to the descriptions", os.path.exists(f"{out}/mainwindow.bind.json") and os.path.exists(f"{out}/leftpanel.bind.json"))


def mutated(name, change, expect, files=("bind",)):
    """Copies the fixtures, applies change(dir), runs the converter: it must fail with `expect` and write nothing."""
    d = f"{work}/m-{re.sub('[^a-z0-9]+', '-', name.lower())}"
    shutil.copytree(FIX, d)
    change(d)
    o = f"{d}/out"
    rc, text = uic(d, o)
    check(f"refused: {name}", rc == 1 and expect in text and not os.path.exists(o), text)
    return text


def edit_json(path, f):
    o = json.load(open(path))
    f(o)
    json.dump(o, open(path, "w"))


def edit_text(path, a, b):
    s = open(path).read()
    assert a in s, (path, a)
    open(path, "w").write(s.replace(a, b))


text = mutated("a credential in a .ui", lambda d: edit_json(f"{d}/bind/setupdialog.bind.json", lambda o: o["widgets"]["tokenCombo"].pop("private")),
               "looks like a credential")
check("the credential's value is not in the message", "9f8e7d" not in text, text)
mutated("an unbound widget", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json", lambda o: o["widgets"].pop("wellCombo")), "wellCombo")
mutated("an unbound action", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json", lambda o: o["actions"].pop("actionSetup")), "action has no binding")


def default_name(d):
    edit_text(f"{d}/leftpanel.ui", 'name="filterEdit"', 'name="lineEdit_2"')
    edit_json(f"{d}/bind/leftpanel.bind.json", lambda o: o["widgets"].__setitem__("lineEdit_2", o["widgets"].pop("filterEdit")))
mutated("a Qt default name", default_name, "Qt Creator's default name")
mutated("a class format 1 does not draw", lambda d: edit_text(f"{d}/mainwindow.ui", 'class="QLabel" name="dropScoresLabel"', 'class="QWebEngineView" name="dropScoresLabel"'),
        "QWebEngineView is not drawn")
mutated("an expression that does not parse", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["scoreButtonTemplate"].__setitem__("enabled", "$plate ==")), "expression \"$plate ==\"")
mutated("a quick request not in the registration", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["reads"]["wells"].__setitem__("quick", "plates.delete")), "plates.delete is not in the registration")
mutated("an unknown $name", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["dropScoresLabel"].__setitem__("visible", "$nosuch != null")), "$nosuch is not")
mutated("a read that is not declared", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["dropScoresLabel"].__setitem__("shows", "reads.nothing.x")), "reads.nothing is not a declared read")
mutated("set on an undeclared var", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["scoreButtonTemplate"]["on"]["clicked"].append({"set": "nothere", "value": 1})), "nothere is not a declared var")
mutated("a large read in a client-side table", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["reads"]["records"].__setitem__("large", True)), "need \"mode\": \"server\"")
mutated("a file root not in the registration", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["roots"].append("elsewhere")), "elsewhere is not one of the registration's file_roots")
mutated("state. in a program that is no instrument", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["dropScoresLabel"].__setitem__("visible", "state.online")), "for instrument programs")
mutated("a custom widget with no component", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["dropImage"].pop("custom")), "needs \"custom\"")
mutated("a binding for a widget the screen lacks", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"].__setitem__("ghost", {"local": True})), "no widget of that name")
mutated("a var declared twice among included screens", lambda d: edit_json(f"{d}/bind/leftpanel.bind.json",
        lambda o: o["vars"].__setitem__("plate", {"default": None})), "included screens share their vars")
mutated("a play step with an undeclared running var", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["actions"]["actionRefresh"]["on"]["triggered"][2].__setitem__("running", "nosuchvar")), "play: running nosuchvar is not a declared var")
mutated("a tooltip template with a bad expression", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["scoreButtonTemplate"].__setitem__("tooltip", "Score ${$level.level ==}")), "expression")
mutated("edit_var not declared", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["conditionsTable"].__setitem__("edit_var", "nodraft")), "edit_var nodraft is not declared")
mutated("edit_var on a table with no editor", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["conditionsTable"]["columns"][1].pop("editor")), "at least one editor column")
mutated("edit_var written by another step", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["scoreButtonTemplate"]["on"]["clicked"].append({"set": "conditionRows", "value": "$plate"})),
        "edit_var conditionRows is also written by mainwindow.scoreButtonTemplate.set")
mutated("edit_var that is also the selection var", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["conditionsTable"].__setitem__("var", "conditionRows")), "edit_var and var are different vars")
mutated("an unknown binding key", lambda d: edit_json(f"{d}/bind/mainwindow.bind.json",
        lambda o: o["widgets"]["wellCombo"].__setitem__("onClick", [])), "unknown key \"onClick\"")


def cycle(d):
    edit_text(f"{d}/leftpanel.ui", '<item><widget class="QComboBox" name="plateCombo"/></item>',
              '<item><widget class="QComboBox" name="plateCombo"/></item><item><widget class="MainWindow" name="loop"/></item>')
    edit_text(f"{d}/leftpanel.ui", "</ui>", "<customwidgets><customwidget><class>MainWindow</class><extends>QWidget</extends><header>m.h</header></customwidget></customwidgets></ui>")
mutated("an include cycle", cycle, "include cycle")
p = subprocess.run([UIC, "--test-expressions", f"{SRC}/screens/expressions.json"], capture_output=True, text=True)
check("expression cases (grammar 1), shared with core's renderer", p.returncode == 0 and "passed" in p.stdout, p.stdout + p.stderr)

# ---------------------------------------------------------------- serving, on a local Nucleo of this build
inst = f"{work}/inst"
for d in ("bin", "libexec/nucleo", "lib/nucleo"):
    os.makedirs(f"{inst}/{d}")
shutil.copy(f"{BUILD}/src/service/nucleo", f"{inst}/bin/nucleo")
shutil.copy(f"{BUILD}/src/run/nucleo-run", f"{inst}/bin/nucleo-run")
shutil.copy(f"{BUILD}/src/launch/nucleo-launch", f"{inst}/libexec/nucleo/nucleo-launch")
os.symlink(f"{BUILD}/plugins", f"{inst}/lib/nucleo/plugins")
storage, apps = f"{work}/storage", f"{work}/apps"
os.makedirs(storage)
os.makedirs(apps)
shutil.copy(f"{BUILD}/apps-screens/screentest.json", f"{apps}/screentest.json")
# A second app whose screen was edited after its build (a quick request it does not offer): left out, the rest served.
screens2 = f"{work}/screens2"
shutil.copytree(f"{BUILD}/tests/screens/app/screentest-screens", screens2)
for f in os.listdir(screens2):
    if f.endswith(".json"):
        edit_json(f"{screens2}/{f}", lambda o: o.__setitem__("app", "screentest2"))
edit_json(f"{screens2}/extra.bind.json", lambda o: o["widgets"]["otherButton"]["on"]["clicked"].append({"quick": "nosuch", "args": {}}))
reg2 = json.load(open(f"{apps}/screentest.json"))
reg2["app"] = "screentest2"
reg2["screens_dir"] = screens2
json.dump(reg2, open(f"{apps}/screentest2.json", "w"))
pics = f"{BUILD}/screens-pics"


def png(w, h):
    rows = b"".join(b"\x00" + b"".join(bytes([(x * 7) % 256, (y * 5) % 256, 90]) for x in range(w)) for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


open(f"{pics}/a.png", "wb").write(png(600, 400))
open(f"{BUILD}/screens-private/b.png", "wb").write(png(10, 10))
TOKEN = "s" * 40
OTHER = "o" * 40
clients = f"{work}/clients.json"
json.dump({"clients": [{"name": "mff", "token": TOKEN, "users": [USER], "networks": ["127.0.0.1/32"],
                        "quick": {"screentest": ["items", "whoami"]}, "roles": True,
                        "screens": {"screentest": ["main"]}, "screen_users": {"group": grp.getgrgid(pwd.getpwnam(USER).pw_gid).gr_name}}]},
          open(clients, "w"))
cl = json.load(open(clients))
cl["clients"].append({"name": "other", "token": OTHER, "users": [USER], "networks": ["127.0.0.1/32"], "quick": {"screentest": ["whoami"]}})
json.dump(cl, open(clients, "w"))
os.chmod(clients, 0o600)
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
svc = subprocess.Popen([f"{inst}/bin/nucleo", "--local", "--storage", storage, "--apps", apps, "--clients", clients, "--port", str(port)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
base = f"http://127.0.0.1:{port}/api/v1"


def call(method, path, body=None, who="munge", screen=None, behalf=USER, headers=None, raw=False):
    h = {"Content-Type": "application/json"}
    if who == "munge":
        h["Authorization"] = "Munge " + subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
    elif who in ("token", "other"):
        h["Authorization"] = "Bearer " + (TOKEN if who == "token" else OTHER)
        if behalf:
            h["X-Nucleo-On-Behalf-Of"] = behalf
        if screen:
            h["X-Nucleo-Screen"] = screen
    h.update(headers or {})
    req = urllib.request.Request(base + path, method=method, data=None if body is None else json.dumps(body).encode(), headers=h)
    try:
        with urllib.request.urlopen(req, timeout=40) as r:
            data = r.read()
            return r.status, (data if raw else json.loads(data or b"{}")), {k.lower(): v for k, v in r.headers.items()}
    except urllib.error.HTTPError as e:
        data = e.read()
        try:
            return e.code, json.loads(data or b"{}"), {k.lower(): v for k, v in e.headers.items()}
        except ValueError:
            return e.code, data, {k.lower(): v for k, v in e.headers.items()}


try:
    for _ in range(80):
        try:
            urllib.request.urlopen(base + "/health", timeout=1)
            break
        except Exception:
            time.sleep(0.25)
    st, o, _ = call("GET", "/health", who=None)
    check("/health gives the screen formats", o.get("screens") == {"formats": [1, 1]}, o)
    st, o, _ = call("GET", "/apps/screentest/screens")
    names = [x["screen"] for x in o.get("screens", [])]
    check("GET …/screens lists the program's screens with hashes", st == 200 and names == ["extra", "main", "side"]
          and all(len(x["hash"]) == 64 for x in o["screens"]) and o["program"]["name"] == "screentest", o)
    st, o, h = call("GET", "/apps/screentest/screens/main")
    etag = h.get("etag")
    check("GET …/screens/main: description, bindings, hash and ETag", st == 200 and o["description"]["screen"] == "main"
          and o["bindings"]["screen"] == "main" and etag == f'"{o["hash"]}"', (st, h, str(o)[:200]))
    st, o, h = call("GET", "/apps/screentest/screens/main", headers={"If-None-Match": etag}, raw=True)
    check("the same ETag again: 304, no body", st == 304 and not o, (st, o))
    st, o, _ = call("GET", "/apps/screentest2/screens")
    check("a screen edited after its build is left out; the others are served", st == 200 and [x["screen"] for x in o["screens"]] == ["main", "side"], o)
    st, o, _ = call("GET", "/apps/screentest/screens/nosuch")
    check("an unknown screen: 404", st == 404, o)

    # A service client acting for a screen.
    S = "screentest/main"
    st, o, _ = call("GET", "/apps/screentest/screens/main", who="token", screen=S)
    check("client with X-Nucleo-Screen reads its screen", st == 200 and o["description"]["screen"] == "main", (st, o))
    st, o, _ = call("GET", "/apps/screentest/screens/extra", who="token", screen=S)
    check("…but not a screen its entry does not name: 403", st == 403, (st, o))
    st, o, _ = call("GET", "/apps/screentest/screens/side", who="token", screen=S)
    check("a screen the page includes is served under the page's screen (0.24.0)", st == 200 and o["description"]["screen"] == "side", (st, o))
    st, o, _ = call("GET", "/apps/screentest/screens/main", who="token", screen="screentest/side")
    check("X-Nucleo-Screen naming an included screen, not the page: 403", st == 403 and "may not use screen" in o["error"]["message"], (st, o))
    st, o, _ = call("GET", "/apps/screentest/screens/main", who="token", screen="screentest/extra")
    check("X-Nucleo-Screen naming a screen the client lacks: 403", st == 403 and "may not use screen" in o["error"]["message"], (st, o))
    st, o, _ = call("GET", "/apps/screentest/screens/main", who="token", screen=S, behalf="root")
    # Refused either by the screen rule (403) or, on a Nucleo that serves only its own user, before it (401).
    check("a system account through a screen: refused", st in (401, 403), (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/ping", {"item": 2}, who="token", screen=S)
    check("a quick request the screen offers: 200 with ok, result and events", st == 200 and o.get("ok") is True
          and o["result"]["echo"] == {"item": 2} and o.get("events") == ["screentest.pinged"], (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/refuse", {}, who="token", screen=S)
    check("a refusal is an answer: 200, ok false, errors by objectName", st == 200 and o.get("ok") is False
          and o.get("errors") == {"nameEdit": "already taken"} and o.get("message") == "Not saved.", (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/secret", {}, who="token", screen=S)
    check("a quick request no served binding of the screen names: 403 (even if the program has it)", st == 403 and "does not offer" in o["error"]["message"], (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/items", {}, who="token", screen=S)
    check("a quick request of an included screen's read: 200", st == 200 and len(o["result"]["items"]) == 2, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/ping?job=J1", {}, who="token", screen=S)
    check("?job= through a screen: 403", st == 403, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick", {"requests": [{"id": "a", "name": "items", "args": {}}, {"id": "b", "name": "ping", "args": {"x": 1}}]},
                    who="token", screen=S)
    check("batch quick: both answers by id", st == 200 and set(o.get("answers", {})) == {"a", "b"} and o["answers"]["b"]["result"]["echo"] == {"x": 1}, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick", {"requests": [{"id": "a", "name": "items"}, {"id": "b", "name": "secret"}]}, who="token", screen=S)
    check("batch quick with a request the screen does not offer: 403, nothing run", st == 403, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick", {"requests": [{"id": "a", "name": "items"}, {"id": "a", "name": "items"}]})
    check("batch quick: ids must differ (400)", st == 400, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick", {"requests": [{"id": "a", "name": "items"}]}, who="token")
    check("batch quick without a screen: the client's own quick list applies (items: 200)", st == 200 and "a" in o.get("answers", {}), (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick", {"requests": [{"id": "a", "name": "ping"}]}, who="token")
    check("…ping is not in that list: 403", st == 403, (st, o))

    # Events: the answers' events and job changes, long-poll.
    st, o, _ = call("GET", "/apps/screentest/events?after=0", who="token", screen=S)
    evs = [e for e in o.get("entries", []) if e["type"] == "event"]
    check("events: the pings' event is in the app's stream", st == 200 and any(e["data"]["name"] == "screentest.pinged" for e in evs) and o.get("epoch"), (st, o))
    last = o.get("last_seq", 0)
    got = {}
    def waiter():
        got["r"] = call("GET", f"/apps/screentest/events?after={last}&wait=15", who="token", screen=S)
    t = threading.Thread(target=waiter)
    t0 = time.time()
    t.start()
    time.sleep(1.0)
    call("POST", "/apps/screentest/quick/ping", {}, who="token", screen=S)
    t.join(20)
    st, o, _ = got.get("r", (0, {}, {}))
    check("long-poll: a held read answers when an event comes", st == 200 and time.time() - t0 < 10
          and [e["data"].get("name") for e in o.get("entries", [])] == ["screentest.pinged"], (st, o, time.time() - t0))
    st, o, _ = call("POST", "/apps/screentest/submit", {"task": "noop", "params": {}}, who="token", screen=S)
    check("submit of a task the screen offers: 201", st == 201, (st, o))
    job = o.get("job", {})
    st, o, _ = call("POST", "/apps/screentest/submit", {"task": "other", "params": {}}, who="token", screen=S)
    check("submit of a task only another screen offers: 403", st == 403, (st, o))
    time.sleep(3)
    st, o, _ = call("GET", f"/apps/screentest/events?after={last}", who="token", screen=S)
    jobs = [e["data"] for e in o.get("entries", []) if e["type"] == "job" and e["data"]["job"] == job.get("job")]
    check("job changes are in the user's event stream", bool(jobs) and jobs[-1]["state"] in ("succeeded", "running", "queued", "finishing")
          and jobs[0]["project"] == job.get("project"), (job, o))

    # Files: previews, and the roots a screen names.
    st, o, h = call("GET", "/apps/screentest/files/pics/a.png?max=256", who="token", screen=S, raw=True)
    check("file root preview ?max=256: a JPEG", st == 200 and h.get("content-type") == "image/jpeg" and o[:2] == b"\xff\xd8", (st, h))
    st, o, h = call("GET", "/apps/screentest/files/pics/a.png", raw=True)
    check("the file itself without ?max", st == 200 and o[:4] == b"\x89PNG", (st, h))
    st, o, _ = call("GET", "/apps/screentest/files/pics/a.png?max=300")
    check("?max must be 256, 512, 1024 or 2048", st == 400, (st, o))
    st, o, _ = call("GET", "/apps/screentest/files/private/b.png", who="token", screen=S)
    check("a file root the screen does not name: 403", st == 403, (st, o))
    st, o, _ = call("GET", "/apps/screentest/tasks/other", who="token", screen=S)
    check("a task JSON the screen does not offer: 403", st == 403, (st, o))
    st, o, _ = call("GET", "/apps/screentest/tasks/noop", who="token", screen=S)
    check("…one it offers: 200", st == 200 and o.get("task") == "noop", (st, o))
    st, o, _ = call("GET", "/apps", who="token")
    check("without a screen, the client works as before (its users list)", st == 200, (st, o))

    # MFF roles (docs/api.md §1.2): a fact for the app, only from a client trusted for roles.
    st, o, _ = call("POST", "/apps/screentest/quick/whoami", {"x": 1}, who="token", headers={"X-Nucleo-Roles": "developer, facility_manager"})
    check("roles from the trusted client reach the program (ctx.roles)", st == 200 and o.get("roles") == ["developer", "facility_manager"]
          and o.get("roles_known") is True and o.get("args") == {"x": 1}, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/whoami", {"_nucleo": {"roles": ["administrator"]}}, who="token")
    check("roles a caller puts in the arguments are dropped", st == 200 and o.get("roles_known") is False and o.get("roles") == [] and o.get("args") == {}, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/whoami", {}, who="token", headers={"X-Nucleo-Roles": ""})
    check("an empty X-Nucleo-Roles: known, no roles", st == 200 and o.get("roles_known") is True and o.get("roles") == [], (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/whoami", {}, who="other", headers={"X-Nucleo-Roles": "developer"})
    check("X-Nucleo-Roles from a client not trusted for roles: 401", st == 401 and "trusted for roles" in o["error"]["message"], (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/whoami", {}, headers={"X-Nucleo-Roles": "developer"})
    check("X-Nucleo-Roles with MUNGE (a desktop): 401", st == 401, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/whoami", {}, who="token", headers={"X-Nucleo-Roles": "Developer"})
    check("a role name outside a-z0-9_: 401", st == 401, (st, o))
    st, o, _ = call("POST", "/apps/screentest/quick/whoami", {})
    check("a desktop call: roles not known", st == 200 and o.get("roles_known") is False, (st, o))
finally:
    svc.terminate()
    try:
        out_text = svc.communicate(timeout=20)[0]
    except Exception:
        out_text = ""
log = "".join(open(f).read() for f in [os.path.join(storage, ".nucleo/logs", x) for x in os.listdir(os.path.join(storage, ".nucleo/logs"))] if f.endswith(".log"))
check("the left-out screen is named in the service log", "screen left out" in log and "nosuch" in log, log[-1500:])
reqlogs = [os.path.join(storage, ".nucleo/logs", x) for x in os.listdir(os.path.join(storage, ".nucleo/logs")) if x.startswith("requests-")]
lines = [json.loads(l) for f in reqlogs for l in open(f) if l.strip()]
check("requests through a screen are logged with the screen", any(l.get("screen") == "screentest/main" and l.get("on_behalf_of") == USER for l in lines), lines[-3:])

passed = sum(results)
print(f"{passed}/{len(results)} passed")
if passed == len(results):
    shutil.rmtree(work)
sys.exit(0 if passed == len(results) else 1)
