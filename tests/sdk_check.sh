#!/bin/bash
# SDK check: builds the example app installed with Nucleo against the installed Nucleo, as an app session
# would, and runs it against a local Nucleo (no server, no root).
#   tests/sdk_check.sh /home/linuxhomes/software/nucleo/0.2.0 [work folder]
set -euo pipefail
PREFIX=$1
WORK=${2:-$(mktemp -d)}
QT=/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64
mkdir -p "$WORK"
rm -rf "$WORK/app" "$WORK/build" "$WORK/storage" "$WORK/try"
cp -r "$PREFIX/share/doc/nucleo/examples/app" "$WORK/app"
cmake -S "$WORK/app" -B "$WORK/build" -G Ninja -DCMAKE_PREFIX_PATH="$QT;$PREFIX" >/dev/null
cmake --build "$WORK/build" | tail -1
echo '{"n": 3, "delay_ms": 0}' > "$WORK/p.json"
NUCLEO_APP=sample "$WORK/build/sample-tools" try --task work --params "$WORK/p.json" --dir "$WORK/try" | tail -1
grep -q '"square": 9' "$WORK/try/outputs.json" && echo "PASS try: work ran by hand without Nucleo" || { echo "FAIL try"; exit 1; }
QT_QPA_PLATFORM=offscreen timeout 120 "$WORK/build/sample" --selftest --local --apps "$WORK/build/apps" --storage "$WORK/storage" \
    --nucleo "$PREFIX/bin/nucleo"
# The same with ConnectionOptions filled by hand (the installed nucleo program by default).
rm -rf "$WORK/storage2"
QT_QPA_PLATFORM=offscreen timeout 120 "$WORK/build/sample" --selftest --selftest-manual-options --local --apps "$WORK/build/apps" --storage "$WORK/storage2" | tail -1
# A local Nucleo does not use MariaDB and says so once, with no warning.
grep -h 'MariaDB is not used by a local Nucleo' "$WORK"/storage/.nucleo/logs/nucleo-*.log | head -1 >/dev/null && echo "PASS local Nucleo: records job.json and SQLite (INFO line)" || echo "FAIL no INFO line about MariaDB"
if grep -h 'WARNING' "$WORK"/storage/.nucleo/logs/nucleo-*.log; then echo "FAIL warnings in the local Nucleo's log"; else echo "PASS no warning in the local Nucleo's log"; fi
# A window ended by SIGTERM takes its local Nucleo with it.
rm -rf "$WORK/storage3"
QT_QPA_PLATFORM=offscreen "$WORK/build/sample" --local --apps "$WORK/build/apps" --storage "$WORK/storage3" >/dev/null 2>&1 &
WPID=$!
for i in $(seq 1 50); do NPID=$(pgrep -P $WPID -f 'nucleo --local' || true); [ -n "$NPID" ] && break; sleep 0.2; done
kill -TERM $WPID; sleep 2
if [ -n "$NPID" ] && ! kill -0 "$NPID" 2>/dev/null; then echo "PASS local Nucleo stopped with the window (SIGTERM)"; else echo "FAIL local Nucleo left running"; [ -n "$NPID" ] && kill "$NPID"; fi
