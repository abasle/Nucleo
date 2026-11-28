#!/bin/bash
# Update the installed Nucleo on nusbf to the current release build (docs/install.md §9). Run AS ROOT on
# nusbf, after the release build and ctest (as namlb):
#   cmake --build /home/linuxhomes/namlb/Documents/QT/Nucleo/build-release && (cd .../build-release && ctest)
#
#   sudo bash tools/update-production.sh
#
# Installs the programs, rewrites /etc/nucleo/nucleo.conf from tools/production-config.sh (a backup is
# kept), registers the shipped instruments if not registered yet, restarts the service and checks it.
# Secrets (MariaDB password, instrument keys) are never printed.
set -euo pipefail

VERSION=0.1.0
REPO=/home/linuxhomes/namlb/Documents/QT/Nucleo
BUILD=$REPO/build-release
PREFIX=/opt/nucleo/$VERSION
ROOT=/home/local/nusbf/MFF-core/nucleo
STAMP=$(date +%d%m%Y-%H%M%S)

say() { printf '\n== %s\n' "$*"; }
. "$REPO/tools/production-config.sh"
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
[ -x "$BUILD/src/service/nucleo" ] || { echo "no release build in $BUILD"; exit 1; }
grep -q "CMAKE_INSTALL_PREFIX:PATH=$PREFIX" "$BUILD/CMakeCache.txt" || { echo "$BUILD is not configured for $PREFIX"; exit 1; }
grep -q 'NUCLEO_BUNDLE_QT:BOOL=ON' "$BUILD/CMakeCache.txt" || { echo "$BUILD does not bundle Qt"; exit 1; }

say "1. Install $PREFIX"
cmake --install "$BUILD" | tail -1
chown -R root:root /opt/nucleo
chmod -R u=rwX,go=rX /opt/nucleo
"$PREFIX/bin/nucleo" --version

say "2. Configuration"
write_conf
write_registrations

say "3. Restart"
systemctl restart nucleo
for i in $(seq 1 20); do curl -sf http://127.0.0.1:8740/api/v1/health >/dev/null && break; sleep 0.5; done
systemctl is-active nucleo
curl -s http://127.0.0.1:8740/api/v1/health; echo
journalctl -u nucleo --since "-2 min" --no-pager | grep -E "instrument|web API|cannot|ERROR|WARN" | tail -20

say "Done. Backups of the previous configuration: /etc/nucleo/nucleo.conf.bak-$STAMP (and instruments.json.bak-$STAMP if it existed)"
