# Installing Nucleo on nusbf (production) — procedure for review

Status: approved by the user (28/11/2026); the root steps are in `tools/install-production.sh` (run as root on nusbf). Version 0.1.0. Every command marked `#` runs as root. The acceptance test as a second user is `tests/acceptance.py`.

## 0. Facts checked on nusbf (28/11/2026)

| Item | Value |
|---|---|
| Storage root (user's decision) | `/home/local/nusbf/MFF-core/nucleo` (does not exist yet); parent `MFF-core` is `namlb:DomainUsers` 0755, local ext4 (ACLs work), NFS-mounted at the same path on GPU2 and GPU5 |
| Service account | `nucleo` uid 992, gid 979, home `/var/lib/nucleo`, no login shell; only in group `nucleo` |
| Facility group | `DomainUsers` gid 10000 |
| MariaDB | `'nucleo'@'localhost'`, all on `nucleo\_%`.*; password in `/etc/nucleo/mariadb.secret` (0600 nucleo); `/etc/nucleo` is 0750 root:nucleo |
| SLURM | 25.11.6, `PrivateData = none` (the service, as `nucleo`, sees every job in `squeue`/`sacct`), MUNGE active |
| sudo | 1.9.16p2 |
| Firewall | `ufw` active |
| Qt 6.11.1 | `/home/linuxhomes/software/qt-dynamic-6.8/6.11.1` is **world-writable** (`drwxrwxrwx`) |
| Ownership of shared trees | `/home/linuxhomes` and `/home/local` are owned by `namlb` (not root) |

## 1. Where the programs go, and why

Through sudo, `nucleo-launch` runs as any facility user. Whoever can change it, the libraries it loads, or the programs it starts (`nucleo-run`, the apps' tools programs, on nusbf and on the nodes) can run code as any facility user. Two consequences:

1. **Qt is bundled** (`-DNUCLEO_BUNDLE_QT=ON`): Qt's runtime libraries and the SQLite driver are copied into Nucleo's prefix, the RPATH points only there, and the service loads plugins only from Nucleo's own plugin folder. Checked on a test install: every program resolves `libQt6Core.so.6` from the prefix.
2. **The prefix must have only root-owned parents.** Under `/home/linuxhomes` (owned by `namlb`), root-owned files can still be renamed or replaced by `namlb`, so anything running as `namlb` (all MFF backends) could act as any user.

**Recommended:** install to `/opt/nucleo/<version>` on nusbf (parents `/`, `/opt` are root's) and export `/opt/nucleo` **read-only** by NFS to the SLURM nodes at the same path. The jobs on the nodes then run `nucleo-run` and the tools from root-owned files too.

Alternative (simpler, weaker): install under `/home/linuxhomes/software/nucleo/<version>`, which the nodes already see; then `namlb` (and every process running as `namlb`) is in effect an administrator of Nucleo and of every facility user's jobs. The storage root is under `namlb`'s folder in either case; that only exposes the data tree, which `namlb` may access anyway (user's rule).

The rest of this document uses the recommended layout.

## 2. Build (as namlb) and install (as root)

```
cmake -S /home/linuxhomes/namlb/Documents/QT/Nucleo -B /home/linuxhomes/namlb/Documents/QT/Nucleo/build-release -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64 \
      -DCMAKE_INSTALL_PREFIX=/opt/nucleo/0.1.0 -DNUCLEO_BUNDLE_QT=ON -DNUCLEO_INSTALL_DEMO=ON
cmake --build /home/linuxhomes/namlb/Documents/QT/Nucleo/build-release
(cd /home/linuxhomes/namlb/Documents/QT/Nucleo/build-release && ctest)

# cmake --install /home/linuxhomes/namlb/Documents/QT/Nucleo/build-release
# chown -R root:root /opt/nucleo && chmod -R u=rwX,go=rX /opt/nucleo
```

Read-only NFS exports to the SLURM nodes. Every node of every partition Nucleo submits to (today GPU2 192.168.1.12, GPU5 192.168.1.15 and GPU6 192.168.1.16, all in `cpu` and `gpu`) must see, at the same paths:

- `/opt/nucleo` (Nucleo's `nucleo-run` and its bundled Qt);
- `/opt/nucleo-apps` (the apps' tools programs, installed there by `update-production.sh` step 5);
- the storage root `/home/local/nusbf` (already exported to all three).

A node that lacks one fails the job at its start (`nucleo-run: cannot start /opt/nucleo-apps/...: execve: No such file or directory`, CREMP job 12407 on GPU2, 03/12/2026).

On nusbf, `/etc/exports` (addresses, as the other exports use), then reload:

```
/opt/nucleo       192.168.1.12(ro,sync,root_squash,no_subtree_check) 192.168.1.15(ro,sync,root_squash,no_subtree_check) 192.168.1.16(ro,sync,root_squash,no_subtree_check)
/opt/nucleo-apps  192.168.1.12(ro,sync,root_squash,no_subtree_check) 192.168.1.15(ro,sync,root_squash,no_subtree_check) 192.168.1.16(ro,sync,root_squash,no_subtree_check)

# exportfs -ra && exportfs -v | grep nucleo
```

On each node, `/etc/fstab` (the style of its other lines from nusbf), then mount:

```
192.168.1.1:/opt/nucleo       /opt/nucleo       nfs ro,_netdev,nofail 0 0
192.168.1.1:/opt/nucleo-apps  /opt/nucleo-apps  nfs ro,_netdev,nofail 0 0

# mkdir -p /opt/nucleo /opt/nucleo-apps && systemctl daemon-reload && mount /opt/nucleo && mount /opt/nucleo-apps
# findmnt /opt/nucleo; findmnt /opt/nucleo-apps
```

A new node gets the same three lines (export on nusbf, fstab and mount on the node). `update-production.sh` step 6 checks, as namlb through `srun`, on every node SLURM lists as up: both mounts are there and read-only, and `nucleo-run` and every registered app's tools program can be run there.

## 3. Storage root

```
# install -d -o nucleo -g DomainUsers -m 1730 /home/local/nusbf/MFF-core/nucleo
# setfacl -m u:namlb:rwx,d:u::rwx,d:g::---,d:o::---,d:u:namlb:rwx,d:u:nucleo:rwx /home/local/nusbf/MFF-core/nucleo
# install -d -o nucleo -g nucleo -m 0770 /home/local/nusbf/MFF-core/nucleo/.nucleo \
      /home/local/nusbf/MFF-core/nucleo/.nucleo/logs /home/local/nusbf/MFF-core/nucleo/.nucleo/instruments
```

- `1730` (sticky, owner `nucleo`, group `DomainUsers` write+search): a facility user can create their own folder (through `nucleo-launch`, as themselves) but cannot list or remove anyone else's.
- The default ACL gives `namlb` and `nucleo` rwx on everything created below, and the owning group and others nothing. `nucleo-launch` also sets `nucleo` rwx and the group/other entries to none on every folder it creates (user, project and job folders), so user folders stay private.
- `<root>/.nucleo/` holds Nucleo's general data (logs, instrument data). A Unix user name cannot start with a dot, so it never clashes with a user's folder.

## 4. Configuration (`/etc/nucleo`)

`nucleo-launch` reads `nucleo.conf` and the registration files **as the asking user**, so they must be readable by everyone and writable by root only; they hold no secrets. The folder `/etc/nucleo` must then be searchable by all. The instrument registrations and keys (`/etc/nucleo/instruments`) are read only by the service (`nucleo`).

```
# chmod 0755 /etc/nucleo
# install -d -o root -g root -m 0755 /etc/nucleo/apps
# install -d -o root -g nucleo -m 0750 /etc/nucleo/instruments
```

(`mariadb.secret` stays 0600 nucleo:nucleo. The TemControl key is copied to the Windows PC by the user, into a file readable only by TemControl's account.)

`/etc/nucleo/nucleo.conf` (root:root 0644):

```ini
[storage]
root=/home/local/nusbf/MFF-core/nucleo
[http]
listen=0.0.0.0
port=8740
allowed_networks=127.0.0.1/32, 192.168.1.0/24
[mariadb]
host=localhost
port=3306
user=nucleo
password_file=/etc/nucleo/mariadb.secret
database_prefix=nucleo_
[apps]
registration_dirs=/etc/nucleo/apps
[local]
max_cpus=32
max_jobs=8
max_gpus=0
[slurm]
poll_interval_s=15
lost_after_s=600
[instruments]
dir=/etc/nucleo/instruments
[access]
admins=namlb
users_group=DomainUsers
[paths]
nucleo_run=/opt/nucleo/0.1.0/bin/nucleo-run
nucleo_launch=/opt/nucleo/0.1.0/libexec/nucleo/nucleo-launch
plugins=/opt/nucleo/0.1.0/lib/nucleo/plugins
```

The storage root is the only data location: Nucleo writes its service logs to `<root>/.nucleo/logs` and instrument data to `<root>/.nucleo/instruments/<name>/`. Moving the data means changing `[storage] root` only.

Instruments (`docs/instruments.md` §1): one `<name>.json` and one `<name>.key` per instrument in `/etc/nucleo/instruments` (root:nucleo 0640 each). Adding one needs no code; Nucleo reads them when it starts.

```
# openssl rand -base64 32 > /etc/nucleo/instruments/temcontrol.key
# cat > /etc/nucleo/instruments/temcontrol.json <<'EOF'
{"title": "TemControl", "agent_networks": ["192.168.1.0/24"], "controllers": ["namlb"],
 "default_timeout_s": 60, "ack_timeout_s": 10}
EOF
# cat > /etc/nucleo/instruments/temcontrol-sim.json <<'EOF'
{"title": "TemControl (simulated)", "simulator": "tem", "controllers": ["namlb"],
 "default_timeout_s": 60, "ack_timeout_s": 10}
EOF
# chown root:nucleo /etc/nucleo/instruments/* && chmod 0640 /etc/nucleo/instruments/*
# systemctl restart nucleo
```

The key is copied by the user to the instrument PC, into a file readable only by the agent's account (`docs/instrument-agent.md` §3).

`tools/production-config.sh` writes `nucleo.conf` and these registrations for `install-production.sh` and `update-production.sh`.

AI link (`docs/ai-link.md` §13), when the user switches it on: MFF's admin issues the service token and installs it as `/etc/nucleo/ai.token` (0600 nucleo:nucleo, never printed or copied into messages); the skills go to `/etc/nucleo/ai-skills` (root:root 0755; the shipped examples are in `/opt/nucleo/<version>/share/nucleo/ai-skills`); `/opt/nucleo/<version>/share/nucleo/apps-available/ai.json` is copied to `/etc/nucleo/apps/ai.json`; `nucleo.conf` gets an `[ai]` section with the endpoint MFF's backend serves on nusbf (`http://127.0.0.1:5000/api/ai/internal`: production backend port 5000, checked by master 29/11/2026; core's mount `/api` plus mff-ai's `/ai/internal`), `token_file`, `allowed_hosts=127.0.0.1` and `max_jobs=2`; then `systemctl restart nucleo`. Without `/etc/nucleo/apps/ai.json` or an `[ai] endpoint` the AI link stays off.

AI training-data store (`docs/training-store.md`, 0.16.0; switched on by the user on 01/12/2026). `tools/production-config.sh` and `update-production.sh` do it unless `TRAINING_ROOT=` is given empty:
- `install -d -o nucleo -g nucleo -m 0750 /home/local/nusbf/MFF-core/ai-training`;
- `nucleo.conf` gets `[training]` with `root=/home/local/nusbf/MFF-core/ai-training`, `reviewers=` (`TRAINING_REVIEWERS`; admins review anyway) and `max_image_mb=64`;
- MFF's client entry in `clients.json` gets `"training": {"read": true, "write": [], "review": true}`.

An instrument's registration gets `"training_cases": [...]` by hand (root), then `systemctl restart nucleo`.

Without `[training] root` the store is off. The image plugins it needs (JPEG, WebP, TIFF) are in `/opt/nucleo/<version>/lib/nucleo/plugins/imageformats`.

No app is registered yet (`/etc/nucleo/apps` empty) until CrystalEye's tools exist; the demo app is used only for the acceptance test (§7).

## 5. sudoers

`/etc/sudoers.d/nucleo` (root:root 0440; check with `visudo -cf /etc/sudoers.d/nucleo` before it is live):

```
# Nucleo: the service account starts job processes as the asking facility user, only through
# nucleo-launch, which checks every path and takes programs only from root-owned files.
Defaults:nucleo !requiretty, !use_pty, !lecture, env_reset
nucleo ALL=(%DomainUsers) NOPASSWD: /opt/nucleo/0.1.0/libexec/nucleo/nucleo-launch
```

- `(%DomainUsers)`: only as members of `DomainUsers` (never root). sudo logs every use to the journal.
- `!use_pty`: keeps `nucleo-launch`'s own process group (cancel and pause signal the job's group) and plain output for `sbatch --parsable`.
- At each upgrade the versioned path changes here and in `nucleo.conf`; nothing else.

## 6. systemd unit and firewall

`/etc/systemd/system/nucleo.service`:

```ini
[Unit]
Description=Nucleo (NUSBF job engine and instrument channel)
After=network-online.target mariadb.service munge.service slurmctld.service
Wants=network-online.target

[Service]
Type=simple
User=nucleo
Group=nucleo
UMask=0007
Environment=LANG=C.UTF-8
ExecStart=/opt/nucleo/0.1.0/bin/nucleo --config /etc/nucleo/nucleo.conf serve
# Only the service process is stopped: running local jobs keep running and are re-attached on start.
KillMode=process
Restart=on-failure
RestartSec=5
LimitNOFILE=65536

[Install]
WantedBy=multi-user.target
```

```
# ufw allow from 192.168.1.0/24 to any port 8740 proto tcp comment 'Nucleo API and TemControl agent'
# systemctl daemon-reload && systemctl enable --now nucleo
```

(The MFF backends reach it on `127.0.0.1:8740`; the dev service stays on 8741.)

## 7. Acceptance test (after install; then the demo app is removed)

```
# cp /opt/nucleo/0.1.0/share/nucleo/demo/demo.json /etc/nucleo/apps/ && systemctl restart nucleo
curl -s http://127.0.0.1:8740/api/v1/health
sudo -u nucleo /opt/nucleo/0.1.0/bin/nucleo --config /etc/nucleo/nucleo.conf check
```

Then, as a second facility user (not namlb), through the API with that user's MUNGE credential: create a project, run a `count` job locally and one on SLURM, cancel one. Check:
- folders `/home/local/nusbf/MFF-core/nucleo/<user>/P1_…/J1` owned by that user, `getfacl` shows `user:nucleo:rwx`, `user:namlb:rwx`, `group::---`, `other::---`;
- `environment.txt` shows that user's uid; `sacct -j <id> -o User` shows that user;
- the job's three records agree (`nucleo check` reports 0 issues);
- `journalctl -u nucleo` and `<root>/.nucleo/logs/nucleo-ddMMyyyy.log` show no error; `journalctl -t sudo` shows the `nucleo-launch` calls.

Instruments: `tests/instruments_smoke.py http://127.0.0.1:8740 /etc/nucleo/instruments/temcontrol.key` (needs read access to the key: run as root, or skip the agent part). The instrument is named by the key file.

Then `# rm /etc/nucleo/apps/demo.json && systemctl restart nucleo`.

## 8. Rollback

```
# systemctl disable --now nucleo
# rm /etc/sudoers.d/nucleo /etc/systemd/system/nucleo.service && systemctl daemon-reload
# ufw delete allow from 192.168.1.0/24 to any port 8740 proto tcp
```

The storage root and `/opt/nucleo` can stay (no process uses them once the service is stopped).

## 9. Update

After a release build for `/opt/nucleo/<version>` and ctest (as namlb), run `sudo bash tools/update-production.sh` (0.11.1). It:

- installs the programs into `/opt/nucleo/<version>`, root-owned; the old version stays;
- rewrites `nucleo.conf` from `tools/production-config.sh`, with the table targets `cryoem`, `mx` and `crystaleye`, `users=namlb`, `clients_file` and `[training]` (§4);
- writes the MFF service client: a token made once into `/etc/nucleo/mff.token` (root, 0600) and `/etc/nucleo/clients.json` (nucleo, 0600), with `"training"` read and review, the screens in `MFF_SCREENS` (top screens only, for users of `MFF_SCREEN_GROUP`) and `"roles": true` (`MFF_ROLES`), and `[service_source.science_projects]` from `SCIENCE_PROJECTS_URL` with its token in `/etc/nucleo/science-route.token` (nucleo, 0600, issued by MFF); and `[watch.crystaleye_imaging]` from `CRYSTALEYE_SIGNAL_URL` and `WATCH_USER` (`docs/watches.md`) with its token in `/etc/nucleo/crystaleye-signal.token` (nucleo, 0600, issued by MFF: service nucleo, module crystaleye);
- points the sudoers rule (checked with `visudo -cf`) and the systemd unit at the new version;
- registers the apps given in `CREMP_APP` / `GUIDAMX_APP` / `CRYSTALEYE_APP` (`"<app>|<release build>|<installed registration>"`), only when every program, file and library they name is root-owned with root-owned folders above it;
- restarts and checks: health and version, check-and-repair, the journal, a call with the MFF token, one with namlb's MUNGE credential, and on every SLURM node that is up (as namlb, through `srun`) that `/opt/nucleo` and `/opt/nucleo-apps` are mounted read-only and `nucleo-run` and each registered tools program can be run there (§2).

`--apps-only` keeps the installed version, read from the systemd unit, whatever the repo is at. It needs no build and installs no Nucleo, and leaves the sudoers rule and the unit as they are. It does the configuration, the MFF client, the apps in `CREMP_APP` / `GUIDAMX_APP`, the restart and the checks, so registering an app never depends on the repo's version.

Everything it changes is first copied to `/etc/nucleo/upgrade-<ddMMyyyy-HHMMSS>/`. `sudo bash tools/update-production.sh --rollback` puts back the latest backup (configuration, sudoers rule, unit, the registrations it replaced, and the registrations it added are set aside) and restarts. `/opt/nucleo/<old version>` is still there.
