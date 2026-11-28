#!/bin/bash
# Production install of Nucleo on nusbf (docs/install.md). Run AS ROOT on nusbf, after the release
# build and ctest (as namlb):
#   cmake -S <repo> -B <repo>/build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_PREFIX_PATH=/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64 \
#         -DCMAKE_INSTALL_PREFIX=/opt/nucleo/0.1.0 -DNUCLEO_BUNDLE_QT=ON -DNUCLEO_INSTALL_DEMO=ON
#   cmake --build <repo>/build-release && (cd <repo>/build-release && ctest)
#
#   sudo bash tools/install-production.sh [TEST_USER]
#
# TEST_USER: a facility user other than namlb, with a SLURM association, who agreed to the acceptance
# test running as them. Without it the acceptance part as a second user is skipped.
# The nodes' part (§2b) runs over ssh as root when that works; otherwise it prints the commands.
# Secrets (MariaDB password, instrument key) are never printed.
set -euo pipefail

VERSION=0.1.0
REPO=/home/linuxhomes/namlb/Documents/QT/Nucleo
BUILD=$REPO/build-release
PREFIX=/opt/nucleo/$VERSION
ROOT=/home/local/nusbf/MFF-core/nucleo
NODES="NUSBF-GPU2 NUSBF-GPU5"
NODE_IPS="192.168.1.12 192.168.1.15"
SERVER_IP=192.168.1.1
STAMP=$(date +%d%m%Y-%H%M%S)
TEST_USER=${1:-}

say() { printf '\n== %s\n' "$*"; }
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
[ -x "$BUILD/src/service/nucleo" ] || { echo "no release build in $BUILD"; exit 1; }
grep -q "CMAKE_INSTALL_PREFIX:PATH=$PREFIX" "$BUILD/CMakeCache.txt" || { echo "$BUILD is not configured for $PREFIX"; exit 1; }
grep -q 'NUCLEO_BUNDLE_QT:BOOL=ON' "$BUILD/CMakeCache.txt" || { echo "$BUILD does not bundle Qt"; exit 1; }
id nucleo >/dev/null && getent group DomainUsers >/dev/null

say "1. Install $PREFIX (root-owned)"
cmake --install "$BUILD"
chown -R root:root /opt/nucleo
chmod -R u=rwX,go=rX /opt/nucleo
ldd "$PREFIX/bin/nucleo" "$PREFIX/libexec/nucleo/nucleo-launch" "$PREFIX/bin/nucleo-run" | grep -E 'libQt6Core|not found'

say "2a. NFS export of /opt/nucleo, read-only, to the SLURM nodes"
cp -a /etc/exports "/etc/exports.bak-nucleo-$STAMP"
for ip in $NODE_IPS; do
    grep -qE "^/opt/nucleo[[:space:]]+$ip\(" /etc/exports || echo "/opt/nucleo $ip(ro,sync,root_squash,no_subtree_check)" >> /etc/exports
done
exportfs -ra
exportfs -v | grep -E '^/opt/nucleo' -A1

say "2b. Mount on the nodes (read-only)"
NODE_CMDS="set -e; cp -a /etc/fstab /etc/fstab.bak-nucleo-$STAMP; mkdir -p /opt/nucleo; \
grep -qE '^$SERVER_IP:/opt/nucleo[[:space:]]' /etc/fstab || echo '$SERVER_IP:/opt/nucleo /opt/nucleo nfs ro,_netdev,nofail 0 0' >> /etc/fstab; \
mountpoint -q /opt/nucleo || mount /opt/nucleo; findmnt -T /opt/nucleo -o SOURCE,FSTYPE,OPTIONS | tail -1; \
ldd $PREFIX/bin/nucleo-run | grep -E 'libQt6Core|not found'"
for n in $NODES; do
    if ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$n" true 2>/dev/null; then
        echo "-- $n"; ssh "root@$n" "$NODE_CMDS"
    else
        echo "-- $n: no root ssh from here; run as root on $n:"; echo "$NODE_CMDS"
    fi
done

say "3. Storage root $ROOT"
install -d -o nucleo -g DomainUsers -m 1730 "$ROOT"
setfacl -m u:namlb:rwx,d:u::rwx,d:g::---,d:o::---,d:u:namlb:rwx,d:u:nucleo:rwx "$ROOT"
install -d -o nucleo -g nucleo -m 0770 "$ROOT/.nucleo" "$ROOT/.nucleo/logs" "$ROOT/.nucleo/instruments"
getfacl -p "$ROOT"

say "4. /etc/nucleo"
chmod 0755 /etc/nucleo
install -d -o root -g root -m 0755 /etc/nucleo/apps
install -d -o root -g nucleo -m 0750 /etc/nucleo/instruments
[ -f /etc/nucleo/mariadb.secret ] || { echo "missing /etc/nucleo/mariadb.secret"; exit 1; }
if [ ! -f /etc/nucleo/instruments/temcontrol.key ]; then
    (umask 077; openssl rand -base64 32 > /etc/nucleo/instruments/temcontrol.key)
fi
chown root:nucleo /etc/nucleo/instruments/temcontrol.key; chmod 0640 /etc/nucleo/instruments/temcontrol.key
for f in nucleo.conf instruments.json; do [ -f /etc/nucleo/$f ] && cp -a /etc/nucleo/$f "/etc/nucleo/$f.bak-$STAMP"; done
cat > /etc/nucleo/nucleo.conf <<EOF
[storage]
root=$ROOT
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
[logs]
dir=$ROOT/.nucleo/logs
[instruments]
config=/etc/nucleo/instruments.json
[access]
admins=namlb
users_group=DomainUsers
[paths]
nucleo_run=$PREFIX/bin/nucleo-run
nucleo_launch=$PREFIX/libexec/nucleo/nucleo-launch
plugins=$PREFIX/lib/nucleo/plugins
EOF
chown root:root /etc/nucleo/nucleo.conf; chmod 0644 /etc/nucleo/nucleo.conf
cat > /etc/nucleo/instruments.json <<EOF
{
  "data_dir": "$ROOT/.nucleo/instruments",
  "instruments": [
    {"name": "temcontrol", "title": "TemControl", "simulated": false,
     "agent_networks": ["192.168.1.0/24"], "key_file": "/etc/nucleo/instruments/temcontrol.key",
     "controllers": ["namlb"], "default_timeout_s": 60, "ack_timeout_s": 10},
    {"name": "temcontrol-sim", "title": "TemControl (simulated)", "simulated": true,
     "controllers": ["namlb"], "default_timeout_s": 60, "ack_timeout_s": 10}
  ]
}
EOF
chown root:nucleo /etc/nucleo/instruments.json; chmod 0640 /etc/nucleo/instruments.json
ls -la /etc/nucleo /etc/nucleo/instruments | sed 's/^/   /'

say "5. sudoers"
TMP=$(mktemp)
cat > "$TMP" <<EOF
# Nucleo: the service account starts job processes as the asking facility user, only through
# nucleo-launch, which checks every path and takes programs only from root-owned files.
Defaults:nucleo !requiretty, !use_pty, !lecture, env_reset
nucleo ALL=(%DomainUsers) NOPASSWD: $PREFIX/libexec/nucleo/nucleo-launch
EOF
visudo -cf "$TMP"
install -o root -g root -m 0440 "$TMP" /etc/sudoers.d/nucleo
rm -f "$TMP"
visudo -c

say "6. systemd unit and firewall"
cat > /etc/systemd/system/nucleo.service <<EOF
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
ExecStart=$PREFIX/bin/nucleo --config /etc/nucleo/nucleo.conf serve
# Only the service process is stopped: running local jobs keep running and are re-attached on start.
KillMode=process
Restart=on-failure
RestartSec=5
LimitNOFILE=65536

[Install]
WantedBy=multi-user.target
EOF
ufw allow from 192.168.1.0/24 to any port 8740 proto tcp comment 'Nucleo API and TemControl agent'
systemctl daemon-reload
systemctl enable --now nucleo
sleep 3
systemctl is-active nucleo
curl -s http://127.0.0.1:8740/api/v1/health

say "7. Acceptance test"
cp "$PREFIX/share/nucleo/demo/demo.json" /etc/nucleo/apps/demo.json
chmod 0644 /etc/nucleo/apps/demo.json
systemctl restart nucleo
sleep 3
systemctl is-active nucleo
sudo -u nucleo "$PREFIX/bin/nucleo" --config /etc/nucleo/nucleo.conf check | grep -E '"(issues|repaired|jobs_checked)"'
if [ -n "$TEST_USER" ]; then
    install -m 0755 "$REPO/tests/acceptance.py" /tmp/nucleo-acceptance.py
    sudo -u "$TEST_USER" python3 /tmp/nucleo-acceptance.py http://127.0.0.1:8740 "$ROOT" || echo "ACCEPTANCE FAILED"
    rm -f /tmp/nucleo-acceptance.py
    sudo -u nucleo "$PREFIX/bin/nucleo" --config /etc/nucleo/nucleo.conf check | grep -E '"(issues|repaired|jobs_checked)"'
else
    echo "no TEST_USER given: second-user acceptance skipped"
fi
journalctl -u nucleo --since "-10 min" -p warning --no-pager | tail -20
journalctl -t sudo --since "-10 min" --no-pager | grep -c nucleo-launch || true
rm -f /etc/nucleo/apps/demo.json
systemctl restart nucleo
sleep 2
systemctl is-active nucleo

say "Done. Rollback (if needed):"
cat <<EOF
systemctl disable --now nucleo
rm /etc/sudoers.d/nucleo /etc/systemd/system/nucleo.service && systemctl daemon-reload
ufw delete allow from 192.168.1.0/24 to any port 8740 proto tcp
cp -a /etc/exports.bak-nucleo-$STAMP /etc/exports && exportfs -ra
on each node: umount /opt/nucleo; cp -a /etc/fstab.bak-nucleo-$STAMP /etc/fstab
(/opt/nucleo, $ROOT and /etc/nucleo/{nucleo.conf,instruments.json,apps,instruments} can stay; nothing uses them once the service is stopped)
EOF
