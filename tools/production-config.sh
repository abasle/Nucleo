# Production configuration of Nucleo on nusbf (docs/install.md §4), sourced by install-production.sh
# and update-production.sh (as root). Needs PREFIX, ROOT and STAMP set by the caller, and the settings below.
# The storage root is the only location of Nucleo's own data: logs and instrument data go to $ROOT/.nucleo/.

# Folders projects may be placed under besides the root ([storage] project_parents, api.md §6). Empty: projects
# stay in the root. They must be visible on the SLURM nodes at the same path.
PROJECT_PARENTS="${PROJECT_PARENTS:-}"
# The Unix accounts MFF may act for, and whose jobs may write the facility tables (the user's decision of
# 30/11/2026: for now only namlb).
MFF_USERS="${MFF_USERS:-namlb}"
# What MFF's service client may submit (app: tasks) and which quick requests it may call (app: names), as JSON.
# CryoEM's EPU import tab (cryoem 0.1.79 and 0.1.81, 01/12/2026): CREMP's import_epu, copy_epu and epu_scan, and
# the pickers atlases.list and collections.list (called with ?project=, Nucleo 0.19.0). epu_scan writes the table
# cryoem_epu_sessions through [table_target.cryoem] below (apps=cremp): that target needs no change, only the grant.
MFF_APPS='{"guidamx": ["rawscan"], "cremp": ["rawdata_scan", "import_epu", "copy_epu", "epu_scan"]}'
# CrystalEye's quick requests called by MFF's crystaleye module pages (mff-crystaleye, 04/12/2026); writes (setup.save,
# usermap.set) stay governed by crystaleye-tools' own checks and the user's MFF roles.
MFF_QUICK='{"crystaleye": ["formats.list", "screens.list", "barcode.check", "user.current", "setup.saved", "setup.save", "usermap.list", "usermap.set", "plates.list", "plate.inspections", "plate.wells", "plate.scores", "plate.conditions", "plate.location", "links.plates"], "cremp": ["atlases.list", "collections.list"]}'
# MFF's screens (docs/ui-screens.md §5.6-5.7; master, 04/12/2026): the screens MFF's client may show as top screens, for any user
# of MFF_SCREEN_GROUP (no system account); every request through a screen is limited to that screen's served bindings.
# (crystaleye: all 12 since 09/12/2026, for mff-crystaleye 0.1.46, which draws each of the window's screens on its own)
# MFF_ROLES=true: Nucleo accepts the users' MFF roles from this client (X-Nucleo-Roles, docs/api.md §1.2).
MFF_SCREENS='{"crystaleye": ["mainwindow", "setupwindow", "leftpanel", "platemapview", "wholeplateview", "dropview", "historyview", "dropinfoview", "platelistview", "locationview", "platelinksview", "scoringview"]}'
MFF_SCREEN_GROUP="${MFF_SCREEN_GROUP:-DomainUsers}"
MFF_ROLES="${MFF_ROLES:-true}"
# The old AI training-data store (docs/training-store.md; switched on by the user's decision of 01/12/2026). Read only
# since 0.29.0: its records are forwarded to mff-ai's bank at each start (those not yet forwarded), and nothing in it
# is deleted (master's decision of 12/12/2026, docs/ai-examples.md §8). Set TRAINING_ROOT= (empty) to leave it off.
TRAINING_ROOT="${TRAINING_ROOT-/home/local/nusbf/MFF-core/ai-training}"
TRAINING_REVIEWERS="${TRAINING_REVIEWERS:-}"
# Science's projects route (docs/app-tables.md §3.3; master, 04/12/2026): the projects a user may see, for CrystalEye's
# Plate links (links.projects, links.view). Its token is issued by MFF and installed by root as
# /etc/nucleo/science-route.token (nucleo:nucleo 0600). The URL is mff-science's route on the production backend (port 5000, API base /mff-api).
# SCIENCE_PROJECTS_URL= (empty): the section is not written and Plate links fail.
SCIENCE_PROJECTS_URL="${SCIENCE_PROJECTS_URL-http://127.0.0.1:5000/mff-api/science/service/projects}"
# mff-ai's internal routes for AI live sessions (docs/instruments.md §11; master, 08/12/2026): Nucleo calls
# <AI_ENDPOINT>/live. Its token is issued by MFF and installed by root as /etc/nucleo/ai.token (nucleo:nucleo 0600).
# The "ai" app of the AI link is not registered, so only live sessions use it. AI_ENDPOINT= (empty): no [ai] section,
# AI sessions answer 503 ai_unavailable.
AI_ENDPOINT="${AI_ENDPOINT-http://127.0.0.1:5000/mff-api/ai/internal}"
# CrystalEye's completed imagings, signalled to mff-crystaleye, which e-mails the plate's owner (docs/watches.md; the user's
# order via master, 09/12/2026). Nucleo runs crystaleye-tools' quick request imagings.completed as WATCH_USER every 5 min
# and posts each new imaging once. The token is issued by MFF (service nucleo, module crystaleye) and installed by root
# as /etc/nucleo/crystaleye-signal.token (nucleo:nucleo 0600). CRYSTALEYE_SIGNAL_URL= (empty): no watch.
CRYSTALEYE_SIGNAL_URL="${CRYSTALEYE_SIGNAL_URL-http://127.0.0.1:5000/mff-api/crystaleye/internal/imaging-completed}"
WATCH_USER="${WATCH_USER:-namlb}"

write_conf() {
    [ -f /etc/nucleo/nucleo.conf ] && cp -a /etc/nucleo/nucleo.conf "/etc/nucleo/nucleo.conf.bak-$STAMP"
    cat > /etc/nucleo/nucleo.conf <<EOF
[storage]
root=$ROOT
${PROJECT_PARENTS:+project_parents=$PROJECT_PARENTS}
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
clients_file=/etc/nucleo/clients.json
[paths]
nucleo_run=$PREFIX/bin/nucleo-run
nucleo_launch=$PREFIX/libexec/nucleo/nucleo-launch
plugins=$PREFIX/lib/nucleo/plugins
; Facility tables the apps' tasks read and write through the service (docs/app-tables.md §1).
[table_target.cryoem]
login_file=/etc/nucleo/db/cryoem.login
apps=cremp
users=$MFF_USERS
[table_target.mx]
login_file=/etc/nucleo/db/mx.login
apps=guidamx
users=$MFF_USERS
[table_target.crystaleye]
login_file=/etc/nucleo/db/crystaleye.login
apps=crystaleye
users=$MFF_USERS
EOF
    if [ -n "$SCIENCE_PROJECTS_URL" ]; then
        cat >> /etc/nucleo/nucleo.conf <<EOF
; Science's projects route: the projects a user may see (docs/app-tables.md §3.3).
[service_source.science_projects]
url=$SCIENCE_PROJECTS_URL
token_file=/etc/nucleo/science-route.token
apps=crystaleye
EOF
    fi
    if [ -n "$AI_ENDPOINT" ]; then
        cat >> /etc/nucleo/nucleo.conf <<EOF
; mff-ai's internal routes: AI live sessions of the instruments (docs/instruments.md §11), and training examples
; to mff-ai's training-data bank, <endpoint>/training/... (docs/ai-examples.md, 0.29.0): one at a time, at most
; 5 a second, at most example_queue_max waiting (each with a copy of its image under $ROOT/.nucleo/ai-examples).
[ai]
endpoint=$AI_ENDPOINT
token_file=/etc/nucleo/ai.token
allowed_hosts=127.0.0.1
example_max_mb=256
example_queue_max=5000
EOF
    fi
    if [ -n "$CRYSTALEYE_SIGNAL_URL" ]; then
        cat >> /etc/nucleo/nucleo.conf <<EOF
; CrystalEye's completed imagings to mff-crystaleye (docs/watches.md).
[watch.crystaleye_imaging]
app=crystaleye
quick=imagings.completed
user=$WATCH_USER
key=inspection_id
every_s=300
url=$CRYSTALEYE_SIGNAL_URL
token_file=/etc/nucleo/crystaleye-signal.token
retry_hours=48
EOF
    fi
    if [ -n "$TRAINING_ROOT" ]; then
        install -d -o nucleo -g nucleo -m 0750 "$TRAINING_ROOT"
        cat >> /etc/nucleo/nucleo.conf <<EOF
; The AI training-data store (docs/training-store.md).
[training]
root=$TRAINING_ROOT
reviewers=$TRAINING_REVIEWERS
max_image_mb=64
EOF
    fi
    chown root:root /etc/nucleo/nucleo.conf; chmod 0644 /etc/nucleo/nucleo.conf
}

# Registers the instruments Nucleo ships with (docs/instruments.md §1); an existing registration is kept, except the
# simulator's, which is Nucleo's own and is rewritten (0.25.0: ai_user for its AI loop, §8).
# Another instrument is registered by hand: /etc/nucleo/instruments/<name>.json and <name>.key.
write_registrations() {
    install -d -o root -g nucleo -m 0750 /etc/nucleo/instruments
    if [ ! -f /etc/nucleo/instruments/temcontrol.key ]; then
        (umask 077; openssl rand -base64 32 > /etc/nucleo/instruments/temcontrol.key)
    fi
    [ -f /etc/nucleo/instruments/temcontrol.json ] || cat > /etc/nucleo/instruments/temcontrol.json <<EOF
{"title": "TemControl", "agent_networks": ["192.168.1.0/24"], "controllers": ["namlb"],
 "default_timeout_s": 60, "ack_timeout_s": 10}
EOF
    cat > /etc/nucleo/instruments/temcontrol-sim.json <<EOF
{"title": "TemControl (simulated)", "simulator": "tem", "controllers": ["namlb"],
 "default_timeout_s": 60, "ack_timeout_s": 10, "ai_user": "namlb"}
EOF
    chown root:nucleo /etc/nucleo/instruments/*; chmod 0640 /etc/nucleo/instruments/*
    # The single instruments.json of earlier versions is no longer read.
    [ -f /etc/nucleo/instruments.json ] && mv /etc/nucleo/instruments.json "/etc/nucleo/instruments.json.bak-$STAMP"
    install -d -o nucleo -g nucleo -m 0770 "$ROOT/.nucleo" "$ROOT/.nucleo/logs" "$ROOT/.nucleo/instruments"
    ls -la /etc/nucleo /etc/nucleo/instruments | sed 's/^/   /'
}
