#!/usr/bin/env python3
"""Production acceptance test (docs/install.md §7). Run AS A FACILITY USER OTHER THAN namlb, with the
demo app registered:

    python3 acceptance.py http://127.0.0.1:8740 /home/local/nusbf/MFF-core/nucleo

Creates a project, runs a local job, a SLURM job and a cancelled job through the web API with this
user's MUNGE credential, then checks folders, ownership, ACLs, the uid seen by the jobs, the SLURM user.
"""
import json, os, pwd, subprocess, sys, time, urllib.error, urllib.request

BASE = sys.argv[1].rstrip("/") + "/api/v1"
ROOT = sys.argv[2]
ME = pwd.getpwuid(os.getuid()).pw_name
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {detail}"), flush=True)


def call(method, path, body=None):
    cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
    req = urllib.request.Request(BASE + path, data=json.dumps(body).encode() if body is not None else None, method=method)
    req.add_header("Authorization", "Munge " + cred)
    req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def wait_job(project, job, states, secs):
    end = time.time() + secs
    while time.time() < end:
        s, j = call("GET", f"/apps/demo/projects/{project}/jobs/{job}")
        if j.get("state") in states:
            return j
        time.sleep(2)
    return j


print(f"acceptance test as {ME} (uid {os.getuid()})")
check("running as a user other than namlb", ME != "namlb", ME)
s, h = call("GET", "/health")
check("service healthy", s == 200 and h.get("status") == "ok", h)
s, p = call("POST", "/apps/demo/projects", {"name": "nucleo acceptance"})
check("project created", s == 201, p)
project = p["folder"]
pdir = f"{ROOT}/{ME}/{project}"

s, j1 = call("POST", f"/apps/demo/projects/{project}/jobs", {"task": "count", "params": {"n": 5, "delay_ms": 100}, "submit": True})
check("local job created", s == 201, j1)
j1 = wait_job(project, j1["job"], {"succeeded", "failed", "cancelled"}, 120)
check("local job succeeded", j1["state"] == "succeeded", j1)

s, j2 = call("POST", f"/apps/demo/projects/{project}/jobs", {"task": "count", "params": {"n": 5, "delay_ms": 100},
                                                            "execution": {"mode": "slurm"}, "submit": True})
check("SLURM job created", s == 201, j2)
j2 = wait_job(project, j2["job"], {"succeeded", "failed", "cancelled"}, 600)
check("SLURM job succeeded", j2["state"] == "succeeded", j2)

s, j3 = call("POST", f"/apps/demo/projects/{project}/jobs", {"task": "count", "params": {"n": 600, "delay_ms": 100}, "submit": True})
wait_job(project, j3["job"], {"running"}, 120)
s, c = call("POST", f"/apps/demo/projects/{project}/jobs/{j3['job']}/cancel")
j3 = wait_job(project, j3["job"], {"cancelled", "failed", "succeeded"}, 60)
check("running local job cancelled", j3["state"] == "cancelled", j3)

# Folders: owned by this user, private, with nucleo and namlb in the ACL.
for d in [f"{ROOT}/{ME}", pdir, f"{pdir}/{j1['job']}"]:
    st = os.stat(d)
    check(f"{d} owned by {ME}", st.st_uid == os.getuid(), st.st_uid)
    acl = subprocess.run(["getfacl", "-p", d], capture_output=True, text=True).stdout
    check(f"{d} ACL: nucleo rwx, namlb rwx, group ---, other ---",
          "user:nucleo:rwx" in acl and "user:namlb:rwx" in acl and "\ngroup::---" in acl and "\nother::---" in acl, acl)
env1 = open(f"{pdir}/{j1['job']}/environment.txt").read()
check("local job ran with this uid", f"uid={os.getuid()} " in env1, env1[:200])
env2 = open(f"{pdir}/{j2['job']}/environment.txt").read()
check("SLURM job ran with this uid on a node", f"uid={os.getuid()} " in env2 and "SLURM_JOB_ID=" in env2, env2[:300])
sid = j2["execution"]["slurm_job_id"]
user = subprocess.run(["sacct", "-n", "-X", "-P", "-o", "User", "-j", sid], capture_output=True, text=True).stdout.strip()
check(f"sacct shows SLURM job {sid} as {ME}", user == ME, user)
for f in ["job.json", "params.json", "inputs.json", "command.txt", "rerun.sh", "stdout.log", "stderr.log", "task.log",
          "debug.log", "events.jsonl", "environment.txt", "timing.json", "resources.json", "outputs.json", "exit_code"]:
    check(f"local job file {f}", os.path.exists(f"{pdir}/{j1['job']}/{f}"))
for f in ["slurm_script.sh", "slurm.out", "slurm.err"]:
    check(f"SLURM job file {f}", os.path.exists(f"{pdir}/{j2['job']}/{f}"))
s, other = call("GET", "/apps/demo/projects?user=namlb")
check("a non-admin cannot list another user's projects", [x for x in other.get("projects", []) if x.get("user") == "namlb"] == [], other)

print(f"\nproject {pdir}\n{sum(results)}/{len(results)} passed")
sys.exit(0 if all(results) else 1)
