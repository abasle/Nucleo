#!/bin/bash
# Upgrade production Nucleo on nusbf to the current release build, and switch to it (docs/install.md §9).
# Run AS ROOT on nusbf, after the release build and ctest (as namlb):
#   cmake -S <repo> -B <repo>/build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_PREFIX_PATH=/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64 \
#         -DCMAKE_INSTALL_PREFIX=/opt/nucleo/<version> -DNUCLEO_BUNDLE_QT=ON -DNUCLEO_INSTALL_DEMO=ON
#   cmake --build <repo>/build-release && (cd <repo>/build-release && ctest)
#
#   sudo bash tools/update-production.sh              install the version build-release was built for (its
#                                                     /opt/nucleo/<version> prefix) next to the old one and switch
#   sudo bash tools/update-production.sh --apps-only  keep the installed version: configuration, MFF client and the
#                                                     apps in CREMP_APP / GUIDAMX_APP / CRYSTALEYE_APP only (no build needed)
#   sudo bash tools/update-production.sh --rollback   back to the version before the last switch
#   sudo bash tools/update-production.sh --check-nodes  only the SLURM node check of step 6 (docs/install.md §2)
#
# What it does (each step prints what it did; nothing secret is ever printed):
#   1. installs /opt/nucleo/<version> (root-owned; the old version stays for rollback)
#   2. rewrites /etc/nucleo/nucleo.conf (tools/production-config.sh): table targets cryoem, mx and crystaleye, clients_file,
#      and [training] (its folder made nucleo:nucleo 0750) unless TRAINING_ROOT= is given empty
#   3. the MFF service client: a token in /etc/nucleo/mff.token (root only, made once) and /etc/nucleo/clients.json
#      (with "training" read and review when the store is on)
#   4. the sudoers rule and the systemd unit point at the new version
#   5. the apps' registrations listed in APPS below (each checked: every program and file it names root-owned)
#   6. restart and checks: health and version, check-and-repair, the journal, the MFF token, MUNGE as namlb, and on
#      every SLURM node: /opt/nucleo and /opt/nucleo-apps mounted read-only, nucleo-run and the tools programs runnable
# Backups of everything it changes go to /etc/nucleo/upgrade-<ddMMyyyy-HHMMSS>/; --rollback restores the latest.
set -euo pipefail

REPO=/home/linuxhomes/namlb/Documents/QT/Nucleo
BUILD=$REPO/build-release
ROOT=/home/local/nusbf/MFF-core/nucleo
STAMP=$(date +%d%m%Y-%H%M%S)
URL=http://127.0.0.1:8740/api/v1

# Apps to register: "<app>|<its release build folder>|<its registration file once installed>".
# Given by the app sessions (cremp, guida-mx); an empty or missing entry leaves the app out (run again later).
APPS=(
    ${CREMP_APP:-}
    ${GUIDAMX_APP:-}
    ${CRYSTALEYE_APP:-}
)

say() { printf '\n== %s\n' "$*"; }
die() { echo "STOP: $*"; exit 1; }
[ "$(id -u)" = 0 ] || die "run as root"

check_nodes() {
    # The SLURM nodes (docs/install.md §2): /opt/nucleo and /opt/nucleo-apps mounted read-only, and nucleo-run and
    # every registered tools program there with all its libraries. Checked as namlb through srun on every node that is up.
    local progs nodes np n out
    progs="$PREFIX/bin/nucleo-run $(for f in /etc/nucleo/apps/*.json; do python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("tools_program",""))' "$f"; done | tr '\n' ' ')"
    nodes=$(sinfo -h -N -o '%N %P %t' 2>/dev/null | awk '$3 !~ /down|drain|fail|maint|unk|boot|resv|futr|pow/ && !s[$1]++ {sub(/\*$/, "", $2); print $1 ":" $2}')
    [ -n "$nodes" ] || echo "   WARNING SLURM nodes: sinfo lists none up"
    for np in $nodes; do
        n=${np%%:*}
        out=$(timeout 120 sudo -u namlb srun -p "${np#*:}" -w "$n" -n1 -t 2 -J nucleo-node-check bash -c '
            for m in /opt/nucleo /opt/nucleo-apps; do
                o=$(findmnt -n -o OPTIONS "$m") || { echo "$m not mounted"; continue; }
                case ",$o," in *,ro,*) ;; *) echo "$m mounted read-write";; esac
            done
            for p in "$@"; do
                [ -x "$p" ] || { echo "missing $p"; continue; }
                ldd "$p" 2>&1 | grep -q "not found" && echo "$p: $(ldd "$p" | grep "not found" | tr -s " \t" " " | tr "\n" ";")"
            done; true' _ $progs 2>&1) || out="srun failed: $out"
        if [ -z "$out" ]; then echo "   SLURM node $n: /opt/nucleo, /opt/nucleo-apps and $(echo $progs | wc -w) programs OK"
        else echo "$out" | sed "s#^#   WARNING SLURM node $n: #"; fi
    done
}

if [ "${1:-}" = "--check-nodes" ]; then
    PREFIX=/opt/nucleo/$(sed -n 's#^ExecStart=/opt/nucleo/\([0-9.]*\)/bin/nucleo .*#\1#p' /etc/systemd/system/nucleo.service)
    say "SLURM nodes (installed $PREFIX)"
    check_nodes
    exit 0
fi

# ---------------------------------------------------------------------------------------------- rollback
if [ "${1:-}" = "--rollback" ]; then
    STATE=$(ls -td /etc/nucleo/upgrade-* 2>/dev/null | head -1) # the newest (names are dd-first)
    [ -n "$STATE" ] && [ -f "$STATE/nucleo.conf" ] || die "no upgrade backup in /etc/nucleo/upgrade-*"
    say "Rollback from $STATE (to $(cat "$STATE/previous-version"))"
    cp -a "$STATE/nucleo.conf" /etc/nucleo/nucleo.conf
    [ -f "$STATE/sudoers.nucleo" ] && { visudo -cf "$STATE/sudoers.nucleo" >/dev/null && cp -a "$STATE/sudoers.nucleo" /etc/sudoers.d/nucleo; }
    cp -a "$STATE/nucleo.service" /etc/systemd/system/nucleo.service
    # Registrations the upgrade added go aside (built for the new version).
    if [ -f "$STATE/added-apps" ]; then
        while read -r app; do [ -n "$app" ] && mv "/etc/nucleo/apps/$app.json" "$STATE/$app.json.removed"; done < "$STATE/added-apps"
    fi
    # Registrations the upgrade replaced come back (saved in step 5 as <app>.json; clients.json is not one).
    for f in "$STATE"/*.json; do
        [ -f "$f" ] || continue
        app=$(basename "$f" .json)
        [ "$app" = clients ] && continue
        install -o root -g root -m 0644 "$f" "/etc/nucleo/apps/$app.json"
        echo "   registration $app restored"
    done
    systemctl daemon-reload
    systemctl restart nucleo
    for i in $(seq 1 40); do curl -sf "$URL/health" >/dev/null && break; sleep 0.5; done
    systemctl is-active nucleo
    curl -s "$URL/health"; echo
    echo "Rolled back. /opt/nucleo/* stays; clients.json and mff.token stay (the old version ignores what it does not use)."
    exit 0
fi

# ---------------------------------------------------------------------------------------------- checks
APPS_ONLY=0
[ "${1:-}" = "--apps-only" ] && APPS_ONLY=1
[ -z "${1:-}" ] || [ $APPS_ONLY = 1 ] || die "unknown option $1 (--apps-only, --rollback, --check-nodes)"
# Each app entry is "<app>|<release build folder>|<installed registration>": checked before anything is changed.
for entry in "${APPS[@]}"; do
    [ -n "$entry" ] || continue
    IFS='|' read -r app build reg extra <<< "$entry"
    case "$app" in ''|*/*) die "app entry '$entry': the first field must be the app's name (\"<app>|<release build folder>|<installed registration>\")" ;; esac
    [ -n "$build" ] && [ -n "$reg" ] && [ -z "$extra" ] \
        || die "app entry '$entry': needs \"<app>|<release build folder>|<installed registration>\""
    [ -f "$build/CMakeCache.txt" ] || die "app entry '$entry': $build/CMakeCache.txt not found (not a configured build folder)"
    case "$reg" in /opt/*.json) ;; *) die "app entry '$entry': the registration must be the installed file under /opt (…/share/<app>/<app>.json)" ;; esac
done
CURRENT=$(sed -n 's#^ExecStart=/opt/nucleo/\([0-9.]*\)/bin/nucleo .*#\1#p' /etc/systemd/system/nucleo.service)
if [ $APPS_ONLY = 1 ]; then
    # The installed version, whatever the repo is at now: no build, no install, no sudoers or unit change.
    [ -n "$CURRENT" ] || die "cannot read the installed version from /etc/systemd/system/nucleo.service"
    VERSION=$CURRENT
    PREFIX=/opt/nucleo/$VERSION
    [ -x "$PREFIX/bin/nucleo" ] || die "$PREFIX/bin/nucleo is missing"
else
    # The version build-release was built for (not the repo's newest): its install prefix, and its program agrees.
    [ -x "$BUILD/src/service/nucleo" ] || die "no release build in $BUILD"
    PREFIX=$(sed -n 's/^CMAKE_INSTALL_PREFIX:PATH=//p' "$BUILD/CMakeCache.txt")
    VERSION=${PREFIX#/opt/nucleo/}
    [[ "$PREFIX" == /opt/nucleo/* && "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "$BUILD is configured for '$PREFIX', not /opt/nucleo/<version>"
    "$BUILD/src/service/nucleo" --version | grep -q "^nucleo $VERSION " || die "$BUILD/src/service/nucleo is not version $VERSION (rebuild it)"
    grep -q 'NUCLEO_BUNDLE_QT:BOOL=ON' "$BUILD/CMakeCache.txt" || die "$BUILD does not bundle Qt"
fi
. "$REPO/tools/production-config.sh"
echo "installed: $CURRENT   now: $VERSION$( [ $APPS_ONLY = 1 ] && echo '   (apps only: Nucleo is not reinstalled)')"
STATE=/etc/nucleo/upgrade-$STAMP
install -d -o root -g root -m 0700 "$STATE"
echo "$CURRENT" > "$STATE/previous-version"
cp -a /etc/nucleo/nucleo.conf "$STATE/nucleo.conf"
cp -a /etc/systemd/system/nucleo.service "$STATE/nucleo.service"
[ -f /etc/sudoers.d/nucleo ] && cp -a /etc/sudoers.d/nucleo "$STATE/sudoers.nucleo"
: > "$STATE/added-apps"

# Group root has no members and no account but root has it as its primary group: group-writable by root is root-only.
ROOT_GROUP_ONLY_ROOT=0
[ -z "$(getent group root | cut -d: -f4)" ] && [ "$(getent passwd | awk -F: '$4 == 0 {print $1}')" = root ] && ROOT_GROUP_ONLY_ROOT=1
# A path, and every folder above it, owned by root and writable by nobody else (docs/install.md §1).
root_only() {
    local p
    p=$(readlink -f "$1") || { echo "   missing: $1"; return 1; }
    [ -e "$p" ] || { echo "   missing: $1"; return 1; }
    while :; do
        [ "$(stat -c %u "$p")" = 0 ] || { echo "   not root-owned: $p"; return 1; }
        local mode=$((8#$(stat -c %a "$p")))
        # Group write is root-only when the group is root and only root is in it (a package may install 0775,
        # e.g. msodbcsql18 18.7.2.1 on 08/12/2026); write for others never is.
        (( mode & 8#002 )) && { echo "   writable by others than root: $p ($(stat -c '%U:%G %a' "$p"))"; return 1; }
        if (( mode & 8#020 )) && ! { [ "$(stat -c %g "$p")" = 0 ] && [ "$ROOT_GROUP_ONLY_ROOT" = 1 ]; }; then
            echo "   writable by others than root: $p ($(stat -c '%U:%G %a' "$p"))"; return 1
        fi
        [ "$p" = / ] && break
        p=$(dirname "$p")
    done
}

# ---------------------------------------------------------------------------------------------- 1
if [ $APPS_ONLY = 0 ]; then
    say "1. Install $PREFIX"
    cmake --install "$BUILD" | tail -1
    chown -R root:root "$PREFIX"
    chmod -R u=rwX,go=rX "$PREFIX"
else
    say "1. Keep $PREFIX"
fi
"$PREFIX/bin/nucleo" --version
root_only "$PREFIX/libexec/nucleo/nucleo-launch" || die "$PREFIX is not root-only"

# ---------------------------------------------------------------------------------------------- 2
say "2. Configuration"
write_conf
write_registrations
for t in cryoem mx crystaleye; do
    f=/etc/nucleo/db/$t.login
    if [ -f "$f" ] && [ "$(stat -c '%U:%G %a' "$f")" = "nucleo:nucleo 600" ]; then
        echo "   table target $t: $f present (nucleo:nucleo 0600)"
    else
        echo "   WARNING table target $t: $f missing or not nucleo:nucleo 0600; jobs writing those tables will fail"
    fi
done

if [ -n "$SCIENCE_PROJECTS_URL" ]; then
    f=/etc/nucleo/science-route.token
    if [ -f "$f" ] && [ "$(stat -c '%U:%G %a' "$f")" = "nucleo:nucleo 600" ]; then
        echo "   service source science_projects: $SCIENCE_PROJECTS_URL, $f present (nucleo:nucleo 0600)"
    else
        echo "   WARNING service source science_projects: $f missing or not nucleo:nucleo 0600; CrystalEye's Plate links will fail"
    fi
else
    echo "   WARNING service source science_projects: SCIENCE_PROJECTS_URL is empty; CrystalEye's Plate links will fail"
fi

if [ -n "$AI_ENDPOINT" ]; then
    f=/etc/nucleo/ai.token
    if [ -f "$f" ] && [ "$(stat -c '%U:%G %a' "$f")" = "nucleo:nucleo 600" ]; then
        echo "   AI live sessions and training examples: $AI_ENDPOINT/live and /training, $f present (nucleo:nucleo 0600)"
    else
        echo "   WARNING AI live sessions: $f missing or not nucleo:nucleo 0600; AI sessions will fail"
    fi
else
    echo "   AI live sessions: off (AI_ENDPOINT is empty)"
fi

if [ -n "$CRYSTALEYE_SIGNAL_URL" ]; then
    f=/etc/nucleo/crystaleye-signal.token
    if [ -f "$f" ] && [ "$(stat -c '%U:%G %a' "$f")" = "nucleo:nucleo 600" ]; then
        echo "   watch crystaleye_imaging: $CRYSTALEYE_SIGNAL_URL as $WATCH_USER, $f present (nucleo:nucleo 0600)"
    else
        echo "   WARNING watch crystaleye_imaging: $f missing or not nucleo:nucleo 0600; imaging signals are queued and retried until it is installed"
    fi
else
    echo "   watch crystaleye_imaging: off (CRYSTALEYE_SIGNAL_URL is empty)"
fi

# ---------------------------------------------------------------------------------------------- 3
say "3. MFF service client"
if [ ! -s /etc/nucleo/mff.token ]; then
    (umask 077; openssl rand -hex 32 > /etc/nucleo/mff.token)
    echo "   made a new token in /etc/nucleo/mff.token"
else
    echo "   keeping the token in /etc/nucleo/mff.token"
fi
chown root:root /etc/nucleo/mff.token; chmod 0600 /etc/nucleo/mff.token
[ -f /etc/nucleo/clients.json ] && cp -a /etc/nucleo/clients.json "$STATE/clients.json"
MFF_USERS="$MFF_USERS" MFF_APPS="$MFF_APPS" MFF_QUICK="$MFF_QUICK" TRAINING_ROOT="$TRAINING_ROOT" \
MFF_SCREENS="$MFF_SCREENS" MFF_SCREEN_GROUP="$MFF_SCREEN_GROUP" MFF_ROLES="$MFF_ROLES" python3 - <<'EOF'
import json, os
token = open("/etc/nucleo/mff.token").read().strip()
users = [u.strip() for u in os.environ["MFF_USERS"].split(",") if u.strip()]
client = {"name": "mff", "token": token, "users": users,
          "apps": json.loads(os.environ["MFF_APPS"]),
          "quick": json.loads(os.environ["MFF_QUICK"]),
          "networks": ["127.0.0.1/32"], "project": "MFF scans"}
# MFF's screens and the users' MFF roles (docs/ui-screens.md §5.6-5.7, docs/api.md §1.2).
screens = json.loads(os.environ["MFF_SCREENS"])
if screens:
    client["screens"] = screens
    client["screen_users"] = {"group": os.environ["MFF_SCREEN_GROUP"]}
client["roles"] = os.environ["MFF_ROLES"] == "true"
# The training store's pages in MFF (mff-ai): read and review every record (docs/training-store.md §5).
if os.environ["TRAINING_ROOT"]:
    client["training"] = {"read": True, "write": [], "review": True}
fd = os.open("/etc/nucleo/clients.json.new", os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
with os.fdopen(fd, "w") as f:
    json.dump({"clients": [client]}, f, indent=1)
os.replace("/etc/nucleo/clients.json.new", "/etc/nucleo/clients.json")
print("   /etc/nucleo/clients.json: client mff for users", users, "apps", client["apps"], "quick", client["quick"], "from 127.0.0.1,",
      "training read and review" if "training" in client else "no training")
print("   screens", client.get("screens", {}), "for group", client.get("screen_users", {}).get("group"), "roles", client["roles"])
EOF
chown nucleo:nucleo /etc/nucleo/clients.json; chmod 0600 /etc/nucleo/clients.json

# ---------------------------------------------------------------------------------------------- 4
say "4. sudoers and systemd point at $VERSION"
if [ $APPS_ONLY = 1 ]; then
    echo "   unchanged (apps only)"
else
cat > /etc/sudoers.d/nucleo.new <<EOF
# Nucleo: the service account starts job processes as the asking facility user, only through
# nucleo-launch, which checks every path and takes programs only from root-owned files.
Defaults:nucleo !requiretty, !use_pty, !lecture, env_reset
nucleo ALL=(%DomainUsers) NOPASSWD: $PREFIX/libexec/nucleo/nucleo-launch
EOF
chmod 0440 /etc/sudoers.d/nucleo.new
visudo -cf /etc/sudoers.d/nucleo.new >/dev/null || { rm -f /etc/sudoers.d/nucleo.new; die "sudoers rule does not parse"; }
mv /etc/sudoers.d/nucleo.new /etc/sudoers.d/nucleo
grep NOPASSWD /etc/sudoers.d/nucleo | sed 's/^/   /'
sed -i "s#^ExecStart=/opt/nucleo/[0-9.]*/bin/nucleo #ExecStart=$PREFIX/bin/nucleo #" /etc/systemd/system/nucleo.service
grep ^ExecStart /etc/systemd/system/nucleo.service | sed 's/^/   /'
systemctl daemon-reload
fi

# ---------------------------------------------------------------------------------------------- 5
say "5. App registrations"
SKIPPED=""
for entry in "${APPS[@]}"; do
    [ -n "$entry" ] || continue
    IFS='|' read -r app build reg <<< "$entry"
    echo " -- $app"
    prefix=$(sed -n 's/^CMAKE_INSTALL_PREFIX:PATH=//p' "$build/CMakeCache.txt")
    case "$prefix" in /opt/*) ;; *) echo "   SKIP $app: its install prefix '$prefix' is not under /opt"; SKIPPED="$SKIPPED $app"; continue ;; esac
    cmake --install "$build" | tail -1
    chown -R root:root "$prefix"; chmod -R u=rwX,go=rX "$prefix"
    # Every path the registration names, and every library its tools program loads, must be root-only.
    ok=1
    paths=$(python3 -c 'import json,sys
r=json.load(open(sys.argv[1]))
for k in ("tools_program","tasks_dir","config"):
    if r.get(k): print(r[k])
for s in r.get("environment",{}).get("source",[]): print(s)' "$reg") || { echo "   SKIP $app: $reg cannot be read"; SKIPPED="$SKIPPED $app"; continue; }
    for p in $reg $paths; do root_only "$p" || ok=0; done
    # Every program and library under the prefix (plugins too, loaded later): its RUNPATH only into /opt or
    # $ORIGIN (a path elsewhere, even a missing one, could be made by any user), and every library it loads root-only.
    while IFS= read -r -d '' f; do
        [ "$(head -c 4 "$f" | od -An -c | tr -d ' ')" = '177ELF' ] || continue
        for e in $(readelf -d "$f" 2>/dev/null | sed -n 's/.*(R[UN]*PATH).*\[\(.*\)\]/\1/p' | tr ':' ' '); do
            case "$e" in '$ORIGIN'*|/opt/*) ;; *) echo "   RUNPATH outside /opt and \$ORIGIN in $f: $e"; ok=0 ;; esac
        done
        for lib in $(ldd "$f" 2>/dev/null | awk '/=> \// {print $3}'); do
            why=$(root_only "$lib") || { echo "   $f loads a library others can change: $lib:$why"; ok=0; }
        done
        # unixODBC loads the drivers named in /etc/odbcinst.ini itself (ldd cannot see them).
        if ldd "$f" 2>/dev/null | grep -q 'libodbc\.so'; then
            why=$(root_only /etc/odbcinst.ini) || { echo "   /etc/odbcinst.ini can be changed by others than root:$why"; ok=0; }
            for drv in $(sed -n 's/^[[:space:]]*Driver[[:space:]]*=[[:space:]]*//p' /etc/odbcinst.ini 2>/dev/null); do
                why=$(root_only "$drv") || { echo "   ODBC driver $drv (from /etc/odbcinst.ini) can be changed by others than root:$why"; ok=0; }
            done
        fi
    done < <(find "$prefix" -type f -print0)
    if [ $ok = 1 ]; then
        [ -f "/etc/nucleo/apps/$app.json" ] && cp -a "/etc/nucleo/apps/$app.json" "$STATE/$app.json" || echo "$app" >> "$STATE/added-apps"
        install -o root -g root -m 0644 "$reg" "/etc/nucleo/apps/$app.json"
        echo "   registered $app"
    else
        echo "   SKIP $app: not root-only (above); fix its install and run again"
        SKIPPED="$SKIPPED $app"
    fi
done
ls -la /etc/nucleo/apps | sed 's/^/   /'

# ---------------------------------------------------------------------------------------------- 6
say "6. Restart and checks"
systemctl restart nucleo
for i in $(seq 1 40); do curl -sf "$URL/health" >/dev/null && break; sleep 0.5; done
systemctl is-active nucleo
running=$(curl -s "$URL/health" | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])')
echo "   health: version $running"
[ "$running" = "$VERSION" ] || echo "   WARNING: the service answers $running, not $VERSION"
echo "   check-and-repair (report only):"
sudo -u nucleo "$PREFIX/bin/nucleo" --config /etc/nucleo/nucleo.conf check | python3 -c 'import json,sys; r=json.load(sys.stdin); print("   issues", r.get("issues"), "jobs checked", r.get("jobs_checked"))' || true
echo "   journal since the restart:"
journalctl -u nucleo --since "-1 min" --no-pager | grep -E "Nucleo [0-9]|web API|service client|registration|cannot|ERROR|WARN|instrument" | tail -20 | sed 's/^/   /'
# The MFF token (read from its file, never printed) and MUNGE as namlb.
hdr=$(mktemp); chmod 600 "$hdr"
printf 'Authorization: Bearer %s\n' "$(cat /etc/nucleo/mff.token)" > "$hdr"
echo "   as MFF (token, on behalf of namlb): $(curl -s -H @"$hdr" -H 'X-Nucleo-On-Behalf-Of: namlb' "$URL/apps" | python3 -c 'import json,sys; print([a["app"] for a in json.load(sys.stdin).get("apps",[])])')"
if [ -n "$TRAINING_ROOT" ]; then
    echo "   training store $TRAINING_ROOT: $(stat -c '%U:%G %a' "$TRAINING_ROOT"); as MFF: $(curl -s -H @"$hdr" -H 'X-Nucleo-Actor: namlb' "$URL/training/cases" | python3 -c 'import json,sys; print(len(json.load(sys.stdin).get("cases",[])), "cases")')"
else
    echo "   training store: off"
fi
rm -f "$hdr"
echo "   as namlb (MUNGE): $(sudo -u namlb bash -c "curl -s -H \"Authorization: Munge \$(munge -n)\" $URL/apps" | python3 -c 'import json,sys; print([a["app"] for a in json.load(sys.stdin).get("apps",[])])')"
# Training examples to mff-ai's bank (docs/ai-examples.md): the relay, its queue and the old store's forward.
echo "   AI examples relay (as namlb): $(sudo -u namlb bash -c "curl -s -H \"Authorization: Munge \$(munge -n)\" $URL/ai/examples/status" | python3 -c 'import json,sys
s=json.load(sys.stdin)
print("enabled" if s.get("enabled") else "OFF: " + str(s.get("reason")), "queued", s.get("queued"), "of", s.get("queue_max"),
      "sent", s.get("sent_since_start"), "refused", s.get("refused_since_start"), "last_error", s.get("last_error"),
      "store forward", s.get("store_forward"))')"
check_nodes

[ -z "$SKIPPED" ] || echo "
WARNING: NOT registered (the old registration, if any, stays):$SKIPPED. See step 5 above."
say "Done: $CURRENT -> $VERSION. Backups in $STATE; to go back: sudo bash $REPO/tools/update-production.sh --rollback"
cat <<EOF

For production MFF-core (core's App_backend/.env):
   NUCLEO_URL=http://127.0.0.1:8740        (the API is under /api/v1)
   NUCLEO_TOKEN=<the contents of /etc/nucleo/mff.token>   (copy it in as root; never into a message)
EOF
