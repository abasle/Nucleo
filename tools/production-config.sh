# Production configuration of Nucleo on nusbf (docs/install.md §4), sourced by install-production.sh
# and update-production.sh (as root). Needs PREFIX, ROOT and STAMP set by the caller.
# The storage root is the only data location: logs and instrument data go to $ROOT/.nucleo/.

write_conf() {
    [ -f /etc/nucleo/nucleo.conf ] && cp -a /etc/nucleo/nucleo.conf "/etc/nucleo/nucleo.conf.bak-$STAMP"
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
[instruments]
dir=/etc/nucleo/instruments
[access]
admins=namlb
users_group=DomainUsers
[paths]
nucleo_run=$PREFIX/bin/nucleo-run
nucleo_launch=$PREFIX/libexec/nucleo/nucleo-launch
plugins=$PREFIX/lib/nucleo/plugins
EOF
    chown root:root /etc/nucleo/nucleo.conf; chmod 0644 /etc/nucleo/nucleo.conf
}

# Registers the instruments Nucleo ships with (docs/instruments.md §1); an existing registration is kept.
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
    [ -f /etc/nucleo/instruments/temcontrol-sim.json ] || cat > /etc/nucleo/instruments/temcontrol-sim.json <<EOF
{"title": "TemControl (simulated)", "simulator": "tem", "controllers": ["namlb"],
 "default_timeout_s": 60, "ack_timeout_s": 10}
EOF
    chown root:nucleo /etc/nucleo/instruments/*; chmod 0640 /etc/nucleo/instruments/*
    # The single instruments.json of earlier versions is no longer read.
    [ -f /etc/nucleo/instruments.json ] && mv /etc/nucleo/instruments.json "/etc/nucleo/instruments.json.bak-$STAMP"
    install -d -o nucleo -g nucleo -m 0770 "$ROOT/.nucleo" "$ROOT/.nucleo/logs" "$ROOT/.nucleo/instruments"
    ls -la /etc/nucleo /etc/nucleo/instruments | sed 's/^/   /'
}
