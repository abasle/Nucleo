#!/usr/bin/env python3
"""Projects placed anywhere (docs/api.md §6): create under an allowed folder, run jobs there, move (same and another
file system), back into the root, re-point after a move by hand, copy (files, no jobs), refused while a job runs,
archive (export + tar.gz) and delete, with the records.

    tests/projects_test.py <build dir> <folder on another file system>
"""
import glob, json, os, shutil, socket, subprocess, sys, tarfile, tempfile, time, urllib.error, urllib.request

BUILD = os.path.abspath(sys.argv[1])
OTHER_FS = os.path.abspath(sys.argv[2])
USER = os.environ["USER"]
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:600]}"), flush=True)


work = tempfile.mkdtemp(prefix="projects-test-", dir=BUILD)
far = tempfile.mkdtemp(prefix="projects-test-", dir=OTHER_FS)
parents = os.path.join(work, "parents")
for d in ("A", "B", "C"):
    os.makedirs(os.path.join(parents, d))
outside = os.path.join(work, "outside")
os.makedirs(outside)
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
conf = os.path.join(work, "nucleo.conf")
db_prefix = "nucleodev_projects_"
subprocess.run(["mariadb", "-e", f"DROP DATABASE IF EXISTS {db_prefix}demo"], check=True)
with open(conf, "w") as f:
    f.write(f"""[storage]
root={work}/storage
project_parents={parents}, {far}
[http]
listen=127.0.0.1
port={port}
allowed_networks=127.0.0.1/32
[apps]
registration_dirs={BUILD}/apps-projects
[local]
max_cpus=2
max_jobs=2
[access]
users_group=DomainUsers
[mariadb]
user={USER}
socket=/run/mysqld/mysqld.sock
database_prefix={db_prefix}
[paths]
nucleo_run={BUILD}/src/run/nucleo-run
nucleo_launch={BUILD}/src/launch/nucleo-launch
plugins={BUILD}/plugins
""")
os.makedirs(f"{work}/storage")
os.makedirs(f"{BUILD}/apps-projects", exist_ok=True)
shutil.copy(f"{BUILD}/apps/demo.json", f"{BUILD}/apps-projects/demo.json")
log = open(os.path.join(work, "service.log"), "w")
svc = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf, "serve"], stdout=log, stderr=subprocess.STDOUT,
                       env=dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf))
BASE = f"http://127.0.0.1:{port}/api/v1/apps/demo"


def call(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
    req.add_header("Authorization", "Munge " + cred)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")
    except urllib.error.URLError as e:
        return 0, {"error": str(e)}


def wait_op(op_id, secs=120):
    end = time.time() + secs
    o = {}
    while time.time() < end:
        st, o = call("GET", f"/operations/{op_id}")
        if o.get("state") in ("succeeded", "failed"):
            return o
        time.sleep(0.3)
    return o


def run_job(folder, n=2, delay=10, wait=True):
    st, j = call("POST", f"/projects/{folder}/jobs", {"task": "count", "params": {"n": n, "delay_ms": delay}, "submit": True})
    if not wait:
        return j
    end = time.time() + 60
    while time.time() < end:
        st, j = call("GET", f"/projects/{folder}/jobs/{j.get('job')}")
        if j.get("state") in ("succeeded", "failed", "cancelled"):
            break
        time.sleep(0.3)
    return j


def counts(p):
    # The demo task count makes a summary draft after it (follow_up): count only the count jobs.
    return len([j for j in p.get("jobs", []) if j.get("task") == "count"])


def maria(sql):
    return subprocess.run(["mariadb", "-N", "-B", "-e", sql, f"{db_prefix}demo"], capture_output=True, text=True).stdout.strip()


try:
    for _ in range(100):
        try:
            urllib.request.urlopen(f"http://127.0.0.1:{port}/api/v1/health", timeout=2)
            break
        except Exception:
            time.sleep(0.2)
    root_user = os.path.join(work, "storage", USER)

    st, o = call("POST", "/projects", {"name": "x", "location": outside})
    check("a location outside project_parents: 400", st == 400 and "not under a folder" in o["error"]["message"], o)
    st, p = call("POST", "/projects", {"name": "placed", "location": os.path.join(parents, "A"), "info": {"owner": "me"}})
    folder = p.get("folder")
    check("created under an allowed folder: dir and location", st == 201 and p.get("dir") == os.path.join(parents, "A", folder)
          and p.get("location") == os.path.join(parents, "A") and p.get("info", {}).get("owner") == "me", p)
    check("its link in the root", os.path.islink(os.path.join(root_user, folder)), os.listdir(root_user) if os.path.isdir(root_user) else "")
    j = run_job(folder)
    check("a job runs in a project placed elsewhere", j.get("state") == "succeeded"
          and os.path.isfile(os.path.join(parents, "A", folder, j.get("job", "?"), "count.txt")), j)
    st, lst = call("GET", "/projects")
    check("listed with its dir", any(x["folder"] == folder and x["dir"].startswith(parents) for x in lst.get("projects", [])), lst)

    # Move on the same file system, then to another one (copy, then delete), then back into the root.
    st, o = call("POST", f"/projects/{folder}/move", {"location": os.path.join(parents, "B")})
    op = wait_op(o.get("operation", {}).get("id"))
    st, p = call("GET", f"/projects/{folder}")
    check("move (same file system)", op.get("state") == "succeeded" and p.get("dir") == os.path.join(parents, "B", folder)
          and not os.path.exists(os.path.join(parents, "A", folder)) and counts(p) == 1, (op, p))
    st, o = call("POST", f"/projects/{folder}/move", {"location": far})
    op = wait_op(o.get("operation", {}).get("id"))
    st, p = call("GET", f"/projects/{folder}")
    check("move to another file system, with progress", op.get("state") == "succeeded" and op.get("total", 0) > 0 and op.get("done") == op.get("total")
          and p.get("dir") == os.path.join(far, folder) and not os.path.exists(os.path.join(parents, "B", folder)), (op, p))
    j = run_job(folder)
    check("a job runs after the move", j.get("state") == "succeeded", j)
    st, o = call("POST", f"/projects/{folder}/move", {"location": root_user})
    op = wait_op(o.get("operation", {}).get("id"))
    st, p = call("GET", f"/projects/{folder}")
    check("move back into the root: a real folder again", op.get("state") == "succeeded" and p.get("dir") == os.path.join(root_user, folder)
          and not os.path.islink(os.path.join(root_user, folder)) and counts(p) == 2, (op, p))
    st, o = call("POST", f"/projects/{folder}/move", {"location": root_user})
    check("move to where it already is: 400", st == 400, o)

    # Re-point after a move by hand.
    st, o = call("POST", f"/projects/{folder}/move", {"location": os.path.join(parents, "A")})
    wait_op(o.get("operation", {}).get("id"))
    shutil.move(os.path.join(parents, "A", folder), os.path.join(parents, "C", folder))
    st, gone = call("GET", f"/projects/{folder}")
    st0, lst = call("GET", "/projects")
    missing = [x for x in lst.get("projects", []) if x["folder"] == folder]
    check("a project whose folder was moved by hand is still listed, with folder_missing and its old dir",
          len(missing) == 1 and missing[0].get("folder_missing") is True and missing[0].get("dir") == os.path.join(parents, "A", folder)
          and missing[0].get("name") == "placed" and missing[0].get("info", {}).get("owner") == "me", lst)
    # A second placed project whose folder is gone for good: DELETE removes its link, copy and records.
    stl, lost = call("POST", "/projects", {"name": "lost", "location": os.path.join(parents, "B")})
    shutil.rmtree(os.path.join(parents, "B", lost["folder"]))
    std, od = call("DELETE", f"/projects/{lost['folder']}")
    st2l, lst2 = call("GET", "/projects")
    check("DELETE of a project whose folder is gone: link, copy and records go", std == 202 and od["operation"]["state"] == "succeeded"
          and not os.path.lexists(os.path.join(root_user, lost["folder"])) and all(x["folder"] != lost["folder"] for x in lst2.get("projects", []))
          and maria(f"SELECT COUNT(*) FROM projects WHERE folder='{lost['folder']}'") == "0", (od, lst2))
    st2, p = call("PATCH", f"/projects/{folder}", {"dir": os.path.join(parents, "C", folder)})
    st3, p3 = call("GET", f"/projects/{folder}")
    check("re-point after a move by hand", st == 404 and st2 == 200 and p3.get("dir") == os.path.join(parents, "C", folder)
          and counts(p3) == 2 and "folder_missing" not in p3, (gone, p, p3))
    st, o = call("PATCH", f"/projects/{folder}", {"dir": os.path.join(parents, "B")})
    check("re-point to a folder without its project.json: 400", st == 400, o)

    # Copy: a new project with the files and no jobs.
    with open(os.path.join(parents, "C", folder, "notes.txt"), "w") as f:
        f.write("kept\n")
    os.makedirs(os.path.join(parents, "C", folder, "collect", "reports"))
    st, o = call("POST", f"/projects/{folder}/copy", {"name": "the copy", "info": {"owner": "you"}, "location": os.path.join(parents, "B")})
    op = wait_op(o.get("operation", {}).get("id"))
    copy = o.get("project", {}).get("folder", "")
    st, cp = call("GET", f"/projects/{copy}")
    cdir = os.path.join(parents, "B", copy)
    check("copy: a new project with the files, no jobs", op.get("state") == "succeeded" and copy != folder and cp.get("jobs") == []
          and cp.get("name") == "the copy" and cp.get("info", {}).get("owner") == "you"
          and open(os.path.join(cdir, "notes.txt")).read() == "kept\n" and os.path.isdir(os.path.join(cdir, "collect", "reports"))
          and not any(e.startswith("J") for e in os.listdir(cdir)), (op, cp, os.listdir(cdir) if os.path.isdir(cdir) else ""))

    # Refused while a job is active.
    running = run_job(copy, n=60, delay=100, wait=False)
    time.sleep(1)
    st, o = call("POST", f"/projects/{copy}/archive")
    st2, o2 = call("DELETE", f"/projects/{copy}")
    check("archive and delete refused while a job is active", st == 409 and st2 == 409 and o["error"]["code"] == "project_busy", (o, o2))
    call("POST", f"/projects/{copy}/jobs/{running.get('job')}/cancel")
    time.sleep(2)

    # Archive: <app>_export.json, <folder>.tar.gz beside it, then project and records gone.
    st, o = call("POST", f"/projects/{folder}/archive")
    op = wait_op(o.get("operation", {}).get("id"))
    archive = os.path.join(parents, "C", folder + ".tar.gz")
    names = tarfile.open(archive).getnames() if os.path.isfile(archive) else []
    st, gone = call("GET", f"/projects/{folder}")
    check("archive: tar.gz with the export, project gone", op.get("state") == "succeeded" and op.get("archive") == archive
          and f"{folder}/demo_export.json" in names and any(n.endswith("/count.txt") for n in names) and st == 404
          and not os.path.exists(os.path.join(parents, "C", folder)) and not os.path.lexists(os.path.join(root_user, folder)), (op, names[:5]))
    exp = json.load(tarfile.open(archive).extractfile(f"{folder}/demo_export.json"))
    check("the export holds the project and its job records", exp["project"]["folder"] == folder and len(exp["jobs"]) == 4
          and len([j for j in exp["jobs"] if j["task"] == "count" and j["state"] == "succeeded"]) == 2, exp.get("project"))
    check("archive: its MariaDB rows are gone", maria(f"SELECT COUNT(*) FROM projects WHERE folder='{folder}'") == "0"
          and maria(f"SELECT COUNT(*) FROM jobs WHERE folder='{folder}'") == "0", maria("SELECT folder FROM projects"))

    # Delete.
    st, o = call("DELETE", f"/projects/{copy}")
    op = wait_op(o.get("operation", {}).get("id"))
    st, gone = call("GET", f"/projects/{copy}")
    check("delete: files, link and records gone", op.get("state") == "succeeded" and st == 404 and not os.path.exists(cdir)
          and not os.path.lexists(os.path.join(root_user, copy)) and maria(f"SELECT COUNT(*) FROM jobs WHERE folder='{copy}'") == "0", op)
    st, ops = call("GET", "/operations")
    check("GET operations lists them", st == 200 and len(ops.get("operations", [])) >= 7, ops)
finally:
    svc.terminate()
    svc.wait(10)
    log.close()

print(f"{sum(results)}/{len(results)} passed")
if all(results):
    shutil.rmtree(work)
    shutil.rmtree(far, ignore_errors=True)
sys.exit(0 if all(results) else 1)
