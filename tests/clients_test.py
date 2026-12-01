#!/usr/bin/env python3
"""Service clients (docs/api.md §2-3): MFF's backend submitting a scan job through the web API.

    tests/clients_test.py <build dir>

Starts its own Nucleo service on a free port (storage in a temporary folder under the build folder, the demo
app, a clients.json) and checks: refused credentials, the fixed account, X-Nucleo-On-Behalf-Of recorded, what a
service client may and may not do, submit with a key (the running job again, not a second one), the job's
state and progress, cancel, a network-limited client, a token that is never an admin, and the request log.
"""
import glob, json, os, shutil, socket, subprocess, sys, tempfile, time, urllib.error, urllib.parse, urllib.request

BUILD = os.path.abspath(sys.argv[1])
USER = os.environ["USER"]
results = []


def check(name, cond, detail=""):
    results.append(bool(cond))
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f"  -- {str(detail)[:600]}"), flush=True)


work = tempfile.mkdtemp(prefix="clients-test-", dir=BUILD)
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
TOKEN = "t" * 40
OTHER = "o" * 40
clients = os.path.join(work, "clients.json")
with open(clients, "w") as f:
    json.dump({"clients": [
        {"name": "mff", "token": TOKEN, "users": [USER], "apps": {"demo": ["count"]}, "quick": {"demo": ["hello"]}, "project": "MFF scans"},
        {"name": "far", "token": OTHER, "users": [USER], "apps": {"demo": ["*"]}, "networks": ["10.255.255.254/32"]},
        {"name": "bad", "token": "short", "users": [USER], "apps": {"demo": ["*"]}}]}, f)
os.chmod(clients, 0o600)
conf = os.path.join(work, "nucleo.conf")
with open(conf, "w") as f:
    f.write(f"""[storage]
root={work}/storage
[http]
listen=127.0.0.1
port={port}
allowed_networks=127.0.0.1/32
[apps]
registration_dirs={BUILD}/apps-clients
[local]
max_cpus=2
max_jobs=2
[access]
admins={USER}
users_group=DomainUsers
clients_file={clients}
[mariadb]
user={USER}
socket=/run/mysqld/mysqld.sock
database_prefix=nucleodev_clients_
[paths]
nucleo_run={BUILD}/src/run/nucleo-run
nucleo_launch={BUILD}/src/launch/nucleo-launch
plugins={BUILD}/plugins
""")
os.makedirs(f"{work}/storage")
os.makedirs(f"{BUILD}/apps-clients", exist_ok=True)
shutil.copy(f"{BUILD}/apps/demo.json", f"{BUILD}/apps-clients/demo.json")
env = dict(os.environ, NUCLEO_LAUNCH_CONFIG=conf)
log = open(os.path.join(work, "service.log"), "w")
svc = subprocess.Popen([f"{BUILD}/src/service/nucleo", "--config", conf, "serve"], stdout=log, stderr=subprocess.STDOUT, env=env)
BASE = f"http://127.0.0.1:{port}/api/v1"


def call(method, path, body=None, token=TOKEN, behalf=USER, user=None, munge=False):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    if munge:
        cred = subprocess.run(["munge", "-n"], capture_output=True, text=True, check=True).stdout.strip()
        req.add_header("Authorization", "Munge " + cred)
    elif token:
        req.add_header("Authorization", "Bearer " + token)
    if behalf and not munge:
        req.add_header("X-Nucleo-On-Behalf-Of", behalf)
    if user:
        req.add_header("X-Nucleo-User", user)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")
    except urllib.error.URLError as e:
        return 0, {"error": str(e)}


try:
    for _ in range(100):
        st, _o = call("GET", "/health", token=None, behalf=None)
        if st == 200:
            break
        time.sleep(0.2)
    check("service is up", st == 200, st)

    st, o = call("GET", "/apps", token="x" * 40)
    check("unknown token: 401", st == 401, o)
    st, o = call("GET", "/apps", token="short")
    check("a client with a short token is not loaded: 401", st == 401, o)
    st, o = call("GET", "/apps", behalf=None)
    check("no X-Nucleo-On-Behalf-Of: 401", st == 401 and "On-Behalf-Of" in o["error"]["message"], o)
    st, o = call("GET", "/apps", behalf="root")
    check("acting for a user not in the client's users: 401", st == 401 and "may not act for root" in o["error"]["message"], o)
    st, o = call("GET", "/apps", user="root")
    check("X-Nucleo-User with a token: 401 (the account is the client's)", st == 401 and "X-Nucleo-User" in o["error"]["message"], o)
    st, o = call("GET", "/apps", token=OTHER)
    check("client limited to another network: 401", st == 401 and "may not call from" in o["error"]["message"], o)

    st, o = call("GET", "/apps")
    check("GET /apps lists only the client's apps", st == 200 and [a["app"] for a in o["apps"]] == ["demo"], o)

    st, o = call("POST", "/apps/demo/submit", {"task": "count", "params": {"n": 40, "delay_ms": 100}, "key": "demo:folder:1", "title": "folder 1"})
    job = o.get("job", {})
    check("submit: 201, a new job", st == 201 and o.get("existing") is False and job.get("state") in ("waiting", "queued"), o)
    project = job.get("project")
    sb = job.get("submitted_by", {})
    check("the job runs as the account named by X-Nucleo-On-Behalf-Of; it and the key are recorded",
          job.get("user") == USER and sb.get("on_behalf_of") == USER and sb.get("key") == "demo:folder:1"
          and sb.get("client") == "web", sb)
    st, p = call("GET", f"/apps/demo/projects/{project}")
    check("the client's project, made on first submit", st == 200 and p.get("name") == "MFF scans", p)

    st, o2 = call("POST", "/apps/demo/submit", {"task": "count", "params": {"n": 40}, "key": "demo:folder:1"})
    check("same key while it runs: 200, the same job, no second one",
          st == 200 and o2.get("existing") is True and o2["job"]["job"] == job.get("job"), o2)

    end = time.time() + 20
    j = {}
    while time.time() < end:
        st, j = call("GET", f"/apps/demo/projects/{project}/jobs/{job.get('job')}")
        if j.get("state") == "running" and j.get("progress", {}).get("fraction"):
            break
        time.sleep(0.3)
    check("status: state running with a progress object", j.get("state") == "running" and "fraction" in j.get("progress", {}), j)

    st, k = call("GET", "/apps/demo/submit?key=demo:folder:1")
    check("GET submit?key= finds it", st == 200 and len(k["jobs"]) == 1 and k["jobs"][0]["job"] == job.get("job"), k)
    st, k = call("GET", "/apps/demo/submit?key=" + urllib.parse.quote("demo:folder:1", safe=""))
    check("GET submit?key= with the key URL-encoded (%3A) finds it too", st == 200 and len(k["jobs"]) == 1, k)
    st, o = call("POST", "/apps/demo/submit", {"task": "count", "params": {"n": 1, "delay_ms": 0}, "key": "a/b+c d:e"})
    st, k = call("GET", "/apps/demo/submit?key=" + urllib.parse.quote("a/b+c d:e", safe=""))
    check("a key with / + space : round-trips through ?key=", st == 200 and len(k["jobs"]) == 1 and k["jobs"][0]["submitted_by"]["key"] == "a/b+c d:e", k)
    small = k["jobs"][0]["job"] if k.get("jobs") else ""
    end = time.time() + 30
    while time.time() < end:
        st, sj = call("GET", f"/apps/demo/projects/{project}/jobs/{small}")
        if sj.get("state") in ("succeeded", "failed", "cancelled"):
            break
        time.sleep(0.3)
    st, out = call("GET", f"/apps/demo/projects/{project}/jobs/{small}/files/outputs.json")
    check("the client reads a finished job's outputs.json (GET …/files/outputs.json): 200 with its results",
          sj.get("state") == "succeeded" and st == 200 and out.get("run_id") == sj.get("run_id") and "results" in out, (sj.get("state"), st, out))

    st, o = call("POST", "/apps/demo/quick/hello", {"name": "web"})
    check("a named quick request: 200 with its answer, run as the on-behalf-of user", st == 200 and o.get("hello") == "web" and o.get("user") == USER, o)
    st, o = call("POST", "/apps/demo/quick/other", {})
    check("a quick request not named for the client: 403", st == 403, o)
    st, o = call("POST", f"/apps/demo/quick/hello?project={project}", {"name": "picker"})
    check("a named quick request in the user's project folder: 200, run there (0.19.0)",
          st == 200 and o.get("hello") == "picker" and os.path.basename(o.get("cwd", "")) == project, o)
    st, o = call("POST", f"/apps/demo/quick/hello?project={project}&job={job.get('job')}", {})
    check("a named quick request in a job folder: 403", st == 403, o)
    st, o = call("POST", "/apps/demo/quick/hello?project=P999_none_010126", {})
    check("a named quick request in a project that is not the user's: 404", st == 404, o)
    st, o = call("POST", "/apps/demo/submit", {"task": "summary", "params": {}})
    check("a task the client may not submit: 403", st == 403, o)
    st, o = call("POST", f"/apps/demo/projects/{project}/jobs", {"task": "count"})
    check("creating a job other than by submit: 403", st == 403, o)
    st, o = call("POST", f"/apps/demo/projects/{project}/jobs/{job.get('job')}/hold")
    check("other job actions: 403", st == 403, o)
    st, o = call("DELETE", f"/apps/demo/projects/{project}/jobs/{job.get('job')}")
    check("delete: 403", st == 403, o)
    st, o = call("GET", "/admin/status")
    check("a token is never an admin (its account is one): 403", st == 403, o)
    st, o = call("GET", "/instruments")
    check("instruments: 403", st == 403, o)

    st, o = call("POST", f"/apps/demo/projects/{project}/jobs/{job.get('job')}/cancel")
    check("cancel: 200", st == 200, o)
    end = time.time() + 20
    while time.time() < end:
        st, j = call("GET", f"/apps/demo/projects/{project}/jobs/{job.get('job')}")
        if j.get("state") == "cancelled":
            break
        time.sleep(0.3)
    check("the job ends cancelled", j.get("state") == "cancelled", j)

    st, o3 = call("POST", "/apps/demo/submit", {"task": "count", "params": {"n": 2, "delay_ms": 10}, "key": "demo:folder:1"})
    check("same key after it ended: a new job", st == 201 and o3.get("existing") is False and o3["job"]["job"] != job.get("job"), o3)
    end = time.time() + 30
    while time.time() < end:
        st, j = call("GET", f"/apps/demo/projects/{project}/jobs/{o3['job']['job']}")
        if j.get("state") in ("succeeded", "failed"):
            break
        time.sleep(0.3)
    check("it succeeds", j.get("state") == "succeeded", j)

    st, o = call("POST", "/apps/demo/submit", {"task": "count", "params": {"n": 1}}, munge=True)
    check("MUNGE caller: submit needs a project", st == 400 and "project" in o["error"]["message"], o)
    st, o = call("POST", "/apps/demo/submit", {"task": "count", "params": {"n": 1, "delay_ms": 0}, "project": project}, munge=True)
    check("MUNGE caller: submit into a project", st == 201, o)

    tpl = "#!/bin/bash\n{{PARTITION_LINE}}\n{{OUTPUT_LINE}}\n{{ERROR_LINE}}\n# mine\n{{COMMAND}}\n"
    st, o = call("POST", "/apps/demo/slurm/preview", {"task": "count", "execution": {"script_template": tpl}}, munge=True)
    check("slurm preview fills the user's template", st == 200 and "#SBATCH --output=" in o.get("script", "") and "# mine\nexec " in o.get("script", "")
          and "{{" not in o.get("script", ""), o)
    st, o = call("POST", "/apps/demo/slurm/preview", {"task": "count", "execution": {"script_template": "#!/bin/bash\n{{COMMAND}}\n"}}, munge=True)
    check("slurm preview refuses a template without {{OUTPUT_LINE}}", st == 400 and "OUTPUT_LINE" in o["error"]["message"], o)
    st, o = call("POST", "/apps/demo/slurm/preview", {"task": "count"}, munge=True)
    check("slurm preview without a template: Nucleo's own script", st == 200 and o.get("script", "").startswith("#!/bin/bash\n#SBATCH --job-name="), o)
    st, o = call("POST", "/apps/demo/slurm/preview", {"task": "count"})
    check("slurm preview with a service token: 403", st == 403, o)
    lines = [json.loads(l) for p in glob.glob(os.path.join(work, "storage", ".nucleo", "logs", "requests-*.jsonl")) for l in open(p)]
    check("requests.jsonl records the client and on_behalf_of",
          any(l.get("via") == "token:mff" and l.get("on_behalf_of") == USER and l.get("user") == USER for l in lines), lines[-3:])
finally:
    svc.terminate()
    svc.wait(10)
    log.close()

print(f"{sum(results)}/{len(results)} passed")
if all(results):
    shutil.rmtree(work)
sys.exit(0 if all(results) else 1)
