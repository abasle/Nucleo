#!/usr/bin/env python3
"""Adopting another program's project and job folders (docs/adopt.md): `nucleo --local ... adopt`.

Checks the refusals (nothing written), the dry run, copy / hardlink / move, kept P and J numbers with gaps,
origin, rerunnable, outputs.json, renamed clashing names, resuming a run, then the result through a local
Nucleo's API: listed, job.json as written, rerun refused, the next new job numbered past the adopted ones.

    tests/adopt_test.py <build dir>
"""
import copy, json, os, shutil, socket, sqlite3, subprocess, sys, tempfile, time, urllib.error, urllib.request

BUILD = os.path.abspath(sys.argv[1])
USER = os.environ["USER"]
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:800]}"), flush=True)


work = tempfile.mkdtemp(prefix="adopt-test-", dir=BUILD)
storage = f"{work}/storage"
apps = f"{work}/apps"
old = f"{work}/old"
os.makedirs(storage)
os.makedirs(apps)
# A local Nucleo finds nucleo-run, nucleo-launch and its plugins beside its own program, as installed.
inst = f"{work}/inst"
for d in ("bin", "libexec/nucleo", "lib/nucleo"):
    os.makedirs(f"{inst}/{d}")
shutil.copy(f"{BUILD}/src/service/nucleo", f"{inst}/bin/nucleo")
shutil.copy(f"{BUILD}/src/run/nucleo-run", f"{inst}/bin/nucleo-run")
shutil.copy(f"{BUILD}/src/launch/nucleo-launch", f"{inst}/libexec/nucleo/nucleo-launch")
os.symlink(f"{BUILD}/plugins", f"{inst}/lib/nucleo/plugins")
NUCLEO = f"{inst}/bin/nucleo"
shutil.copy(f"{BUILD}/apps/demo.json", f"{apps}/demo.json")


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


# The old program's tree: P45 with J1 (import), J3 (report, parent J1), J7 (with a SLURM script); P2 with J2.
p45 = f"{old}/P45_katie_051026"
write(f"{p45}/J1/job.json", '{"old": "format"}')
write(f"{p45}/J1/timing.json", '{"old": 1}')
write(f"{p45}/J1/task.log", "old log\n")
write(f"{p45}/J1/atlases/a1/atlas.txt", "atlas 1\n")
write(f"{p45}/J3/job.json", '{"old": "format"}')
write(f"{p45}/J3/report.pdf", "%PDF-1.4 fake\n")
write(f"{p45}/J7/job.json", '{"old": "format"}')
write(f"{p45}/J7/slurm_script.sh", "#!/bin/bash\n")
write(f"{p45}/J7/movie_data.json", "{}")
write(f"{old}/P2_x_011125/J2/job.json", '{"old": "format"}')
write(f"{old}/P2_x_011125/J2/result.txt", "two\n")
write(f"{old}/P2_x_011125/J4/data.txt", "four\n")
os.makedirs(f"{old}/P2_x_011125/J5")
write(f"{old}/P2_x_011125/J5/data.txt", "five\n")


def adopt(manifest, dry=False):
    path = f"{work}/manifest.json"
    with open(path, "w") as f:
        json.dump(manifest, f)
    args = [NUCLEO, "--local", "--storage", storage, "--apps", apps, "adopt", "--manifest", path] + (["--dry-run"] if dry else [])
    p = subprocess.run(args, capture_output=True, text=True)
    try:
        return p.returncode, json.loads(p.stdout)
    except ValueError:
        return p.returncode, {"stdout": p.stdout, "stderr": p.stderr}


def job(name, task, state, files=None, **kw):
    j = {"job": name, "task": task, "state": state, "title": f"old {name}", "params": {"old_param": name},
         "created": "2026-10-05T09:00:00Z", "started": "2026-10-05T09:01:00Z", "ended": "2026-10-05T09:30:00Z",
         "exit_code": 0, "rerunnable": False, "origin": {"old_project": "P45", "old_job": name, "old_id": 100 + int(name[1:])}}
    if files:
        j["files"] = files
    j.update(kw)
    return j


good = {
    "app": "demo", "user": USER, "source": "old program (test)",
    "projects": [
        {"number": 45, "name": "katie", "created": "2026-10-05T08:00:00Z", "info": {"label": "old P45"},
         "origin": {"old_project": "P45_katie_051026", "old_id": 45},
         "jobs": [
             job("J1", "import_epu", "succeeded", {"from": f"{p45}/J1", "mode": "copy", "rename": {"job.json": "old_job.json", "timing.json": "old_timing.json"}},
                 outputs={"results": {"atlases": 1}, "files": [{"path": "atlases/a1/atlas.txt", "kind": "atlas"}]}),
             job("J3", "report", "failed", {"from": f"{p45}/J3", "mode": "copy", "rename": {"job.json": "old_job.json"}},
                 parents=["J1"], exit_code=2, error="old error", started=None, ended=None),
             job("J7", "copy_epu", "cancelled", {"from": f"{p45}/J7", "mode": "hardlink",
                 "rename": {"job.json": "old_job.json", "slurm_script.sh": "old_slurm_script.sh"}},
                 execution={"mode": "slurm", "partition": "gpu", "cpus": 4}, notes="never submitted"),
         ]},
        {"number": 2, "name": "x", "created": "2025-11-01T10:00:00Z", "origin": {"old_project": "P2_x_011125"},
         "jobs": [
             job("J2", "count", "succeeded", {"from": f"{old}/P2_x_011125/J2", "mode": "copy", "rename": {"job.json": "old_job.json"}},
                 rerunnable=True, params={"n": 3}),
             job("J5", "report", "succeeded", {"from": f"{old}/P2_x_011125/J5", "mode": "move"}, parents=["J2"]),
         ]},
    ],
}

# ---- refusals: everything is checked first, nothing is written
def bad(change, expect_at, name):
    m = copy.deepcopy(good)
    change(m)
    rc, r = adopt(m)
    ats = [e.get("at", "") + " " + e.get("error", "") for e in r.get("errors", [])]
    check(f"refused: {name}", rc == 1 and r.get("ok") is False and any(expect_at in a for a in ats), r)


def no_rename(m): del m["projects"][0]["jobs"][0]["files"]["rename"]
bad(no_rename, "holds job.json, which Nucleo writes", "a name Nucleo writes, not renamed")
def unknown_task_rerunnable(m): m["projects"][0]["jobs"][0]["rerunnable"] = True
bad(unknown_task_rerunnable, "has no task import_epu", "an unknown task that could be rerun")
def running(m): m["projects"][0]["jobs"][1]["state"] = "running"
bad(running, "jobs[1].state", "a state that is not terminal")
def ghost_parent(m): m["projects"][0]["jobs"][1]["parents"] = ["J9"]
bad(ghost_parent, "J9 is not a job of this project", "an unknown parent")
def cycle(m): m["projects"][0]["jobs"][0]["parents"] = ["J3"]
bad(cycle, "make a cycle", "parents in a cycle")
def twice(m): m["projects"][1]["number"] = 45
bad(twice, "P45 is twice", "a project number twice")
def no_origin(m): del m["projects"][0]["jobs"][2]["origin"]
bad(no_origin, "jobs[2].origin", "a job with no origin")
def bad_time(m): m["projects"][0]["jobs"][0]["created"] = "05/10/2026"
bad(bad_time, "jobs[0].created", "a time that is not ISO 8601")
def outputs_clash(m): m["projects"][0]["jobs"][0]["files"]["rename"] = {"job.json": "outputs.json", "timing.json": "old_timing.json"}
bad(outputs_clash, "cannot be renamed to 'outputs.json'", "a rename onto outputs.json")
def wrong_user(m): m["user"] = "root"
bad(wrong_user, "adopt runs as the storage's user", "another user")
check("refusals wrote nothing", sorted(os.listdir(storage)) in ([".nucleo"], []), os.listdir(storage))

# ---- dry run
rc, r = adopt(good, dry=True)
check("dry run ok", rc == 0 and r.get("ok") and r.get("dry_run"), r)
check("dry run names P45_katie_051026 and P2_x_011125",
      [p["project"] for p in r.get("projects", [])] == ["P45_katie_051026", "P2_x_011125"], r)
check("dry run wrote nothing", not os.path.exists(f"{storage}/{USER}/P45_katie_051026"))

# ---- adopt
rc, r = adopt(good)
check("adopt ok, 5 jobs", rc == 0 and r.get("ok") and r.get("jobs_adopted") == 5, r)
d = f"{storage}/{USER}/P45_katie_051026"
pj = json.load(open(f"{d}/project.json"))
check("project.json: number 45, name, info, origin", pj["number"] == 45 and pj["name"] == "katie" and pj["info"] == {"label": "old P45"}
      and pj["origin"]["kind"] == "adopted" and pj["origin"]["data"] == {"old_project": "P45_katie_051026", "old_id": 45}
      and pj["origin"]["source"] == "old program (test)" and pj["next_job"] == 8, pj)
idx = json.load(open(f"{storage}/{USER}/.nucleo/projects.json"))
check("projects.json next_project 46", idx.get("next_project") == 46, idx)
j1 = json.load(open(f"{d}/J1/job.json"))
check("J1 job.json: state, times, origin, rerunnable false, client adopt",
      j1["state"] == "succeeded" and j1["created"] == "2026-10-05T09:00:00Z" and j1["started"] == "2026-10-05T09:01:00Z"
      and j1["ended"] == "2026-10-05T09:30:00Z" and j1["exit_code"] == 0 and j1["rerunnable"] is False
      and j1["origin"]["data"]["old_id"] == 101 and j1["submitted_by"]["client"] == "adopt" and j1["run_id"] is None, j1)
check("J1 files: old ones copied and renamed, subfolders kept",
      open(f"{d}/J1/old_job.json").read() == '{"old": "format"}' and os.path.exists(f"{d}/J1/old_timing.json")
      and open(f"{d}/J1/atlases/a1/atlas.txt").read() == "atlas 1\n" and open(f"{d}/J1/task.log").read() == "old log\n")
check("J1 params.json and outputs.json as given",
      json.load(open(f"{d}/J1/params.json")) == {"old_param": "J1"}
      and json.load(open(f"{d}/J1/outputs.json")) == {"results": {"atlases": 1}, "files": [{"path": "atlases/a1/atlas.txt", "kind": "atlas"}]})
ev = [json.loads(l) for l in open(f"{d}/J1/events.jsonl")]
check("J1 events.jsonl: one adopted event", len(ev) == 1 and ev[0]["cause"] == "adopted" and ev[0]["to"] == "succeeded", ev)
tm = json.load(open(f"{d}/J1/timing.json"))
check("J1 timing.json: old times", tm.get("created") == "2026-10-05T09:00:00Z" and tm.get("ended") == "2026-10-05T09:30:00Z", tm)
j3 = json.load(open(f"{d}/J3/job.json"))
check("J3: failed, parent J1, no start or end", j3["state"] == "failed" and j3["parents"] == ["J1"] and j3["started"] is None
      and j3["ended"] is None and j3["exit_code"] == 2 and j3["error"] == "old error", j3)
j7 = json.load(open(f"{d}/J7/job.json"))
check("J7: cancelled, execution as given, notes", j7["state"] == "cancelled" and j7["execution"]["mode"] == "slurm"
      and j7["execution"]["partition"] == "gpu" and j7["notes"] == "never submitted", j7)
check("J7 hardlinked (same inode), slurm script renamed",
      os.stat(f"{d}/J7/movie_data.json").st_ino == os.stat(f"{p45}/J7/movie_data.json").st_ino
      and os.path.exists(f"{d}/J7/old_slurm_script.sh") and not os.path.exists(f"{d}/J7/slurm_script.sh"))
check("old folders left as they were (copy, hardlink)", sorted(os.listdir(f"{p45}/J1")) == ["atlases", "job.json", "task.log", "timing.json"]
      and os.path.exists(f"{p45}/J7/job.json"))
check("J5 moved", not os.path.exists(f"{old}/P2_x_011125/J5") and open(f"{storage}/{USER}/P2_x_011125/J5/data.txt").read() == "five\n")
check("no temporary folders left", [n for n in os.listdir(d) if n.startswith(".J")] == [])
con = sqlite3.connect(f"{d}/project.sqlite")
rows = con.execute("select name, state, task from jobs order by name").fetchall()
prow = con.execute("select number, next_job from projects").fetchall()
con.close()
check("project.sqlite: 3 jobs and the project", rows == [("J1", "succeeded", "import_epu"), ("J3", "failed", "report"), ("J7", "cancelled", "copy_epu")]
      and prow == [(45, 8)], (rows, prow))

# ---- run again: nothing new; then with one more job (resume)
rc, r = adopt(good)
check("run again: 5 skipped, 0 adopted", rc == 0 and r.get("ok") and r.get("jobs_skipped") == 5 and r.get("jobs_adopted") == 0, r)
more = copy.deepcopy(good)
del more["projects"][1]["jobs"][1]  # J5 was moved: its source is gone
more["projects"][1]["jobs"].append(job("J4", "report", "succeeded", {"from": f"{old}/P2_x_011125/J4", "mode": "copy"}))
rc, r = adopt(more)
check("resume: J4 added, the 4 others skipped", rc == 0 and r.get("ok") and r.get("jobs_adopted") == 1 and r.get("jobs_skipped") == 4, r)
check("P2 next_job 6 (past J5)", json.load(open(f"{storage}/{USER}/P2_x_011125/project.json"))["next_job"] == 6)
clash = copy.deepcopy(good)
clash["projects"][0]["origin"] = {"old_project": "something else"}
rc, r = adopt(clash)
check("refused: P45 taken by another origin", rc == 1 and any("P45 is already" in e["error"] for e in r.get("errors", [])), r)
auto = {"app": "demo", "user": USER, "projects": [{"name": "new one", "created": "2026-12-01T12:00:00Z", "origin": {"x": 1}, "jobs": [
    {"task": "report", "state": "succeeded", "created": "2026-12-01T12:00:00Z", "rerunnable": False, "origin": {"y": 1}}]}]}
rc, r = adopt(auto)
check("no number given: P46, job J1", rc == 0 and r["projects"][0]["project"] == "P46_new_one_011226" and r["projects"][0]["jobs"][0]["job"] == "J1", r)

# ---- through a local Nucleo's API
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
svc = subprocess.Popen([NUCLEO, "--local", "--storage", storage, "--apps", apps, "--port", str(port)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
base = f"http://127.0.0.1:{port}/api/v1"


def call(method, path, body=None):
    cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
    req = urllib.request.Request(base + path, method=method, data=None if body is None else json.dumps(body).encode(),
                                 headers={"Authorization": "Munge " + cred, "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            return resp.status, json.loads(resp.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


try:
    for _ in range(80):
        try:
            urllib.request.urlopen(base + "/health", timeout=1)
            break
        except Exception:
            time.sleep(0.25)
    st, o = call("GET", "/apps/demo/projects")
    folders = [p["folder"] for p in o.get("projects", o if isinstance(o, list) else [])]
    check("API lists the adopted projects", st == 200 and {"P2_x_011125", "P45_katie_051026", "P46_new_one_011226"} <= set(folders), o)
    st, o = call("GET", "/apps/demo/projects/P45_katie_051026/jobs/J1")
    check("API job J1 has its origin", st == 200 and o.get("origin", {}).get("data", {}).get("old_job") == "J1" and o.get("rerunnable") is False, o)
    st, o = call("POST", "/apps/demo/projects/P45_katie_051026/jobs/J1/rerun")
    check("rerun refused: 409 not_rerunnable", st == 409 and o.get("error", {}).get("code") == "not_rerunnable", (st, o))
    st, o = call("POST", "/apps/demo/projects/P2_x_011125/jobs/J2/rerun")
    check("rerun of a rerunnable adopted job (count): 200, draft", st == 200 and o.get("state") == "draft", (st, o))
    st, o = call("POST", "/apps/demo/projects/P45_katie_051026/jobs", {"task": "count", "params": {}})
    check("a new job in P45 is J8", st == 201 and o.get("job") == "J8", (st, o))
    st, o = call("POST", "/apps/demo/projects", {"name": "after"})
    check("a new project is P47", st == 201 and o.get("number") == 47, (st, o))
finally:
    svc.terminate()
    svc.wait(timeout=20)

# check-and-repair agrees with what adopt wrote
p = subprocess.run([NUCLEO, "--local", "--storage", storage, "--apps", apps, "check"], capture_output=True, text=True)
try:
    rep = json.loads(p.stdout)
except ValueError:
    rep = {"stdout": p.stdout, "stderr": p.stderr}
check("check-and-repair: no issues", rep.get("issues") == 0, rep)

passed = sum(results)
print(f"{passed}/{len(results)} passed")
if passed == len(results):
    shutil.rmtree(work)
sys.exit(0 if passed == len(results) else 1)
