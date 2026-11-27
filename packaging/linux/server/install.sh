#!/usr/bin/env bash
set -euo pipefail

usage() {
    printf '%s\n' 'Usage: bash install.sh USER@HOST /path/to/TeleForge' \
        'Use a dedicated non-root systemd user and a verified SSH host key.' \
        'Installs only: does not enable or start the service.'
}

if [[ ${1:-} == --help && $# == 1 ]]; then
    usage
    exit 0
fi
if [[ $# != 2 || ! $1 =~ ^[a-zA-Z_][a-zA-Z0-9_.-]*@[a-zA-Z0-9][a-zA-Z0-9.-]*$ ]]; then
    usage >&2
    exit 2
fi
host=$1
binary=$2
if [[ ! -f $binary || ! -r $binary ]] ||
    [[ $(od -An -tx1 -N4 < "$binary" | tr -d '[:space:]') != 7f454c46 ]]; then
    printf '%s\n' 'Expected a readable Linux ELF executable.' >&2
    exit 2
fi

checksum=$(sha256sum < "$binary")
checksum=${checksum%% *}

remote=$(cat <<'REMOTE'
set -euo pipefail
umask 077

if (( EUID == 0 )); then
    printf '%s\n' 'Use a dedicated non-root SSH account.' >&2
    exit 1
fi
for program in systemctl loginctl flock /usr/bin/xvfb-run Xvfb xauth sha256sum; do
    command -v "$program" >/dev/null || {
        printf 'Required command missing: %s\n' "$program" >&2
        exit 1
    }
done
if [[ $(loginctl show-user "$(id -u)" --property=Linger --value) != yes ]]; then
    printf '%s\n' 'Enable systemd lingering for the dedicated user before installation.' >&2
    exit 1
fi
export XDG_RUNTIME_DIR="/run/user/$(id -u)"
unset DBUS_SESSION_BUS_ADDRESS
systemctl --user show-environment >/dev/null

base="$HOME/.local/share/teleforge-server"
units="$HOME/.config/systemd/user"
mkdir -p -- "$base/profile" "$units"
chmod 700 -- "$base" "$base/profile"
exec 9>"$base/install.lock"
flock -x 9

# Refuse to replace an active or automatically started deployment.
active=$(systemctl --user show teleforge.service --property=ActiveState --value)
unit_state=$(systemctl --user show teleforge.service --property=UnitFileState --value)
if [[ $active != inactive || ( -n $unit_state && $unit_state != disabled ) ]]; then
    printf '%s\n' 'Stop and disable teleforge.service before installing.' >&2
    exit 1
fi

new_binary=
new_unit=
cleanup() {
    [[ -z $new_binary ]] || rm -f -- "$new_binary"
    [[ -z $new_unit ]] || rm -f -- "$new_unit"
}
trap cleanup EXIT

new_binary=$(mktemp "$base/.TeleForge.XXXXXXXX")
cat > "$new_binary"
received=$(sha256sum < "$new_binary")
if [[ ${received%% *} != "$1" ]]; then
    printf '%s\n' 'Upload checksum mismatch.' >&2
    exit 1
fi
chmod 700 -- "$new_binary"

# Secrets stay out of the unit file and out of the repository: the service
# reads this file when it exists, and only the owning user can read it.
env_file="$base/server.env"
if [[ ! -e $env_file ]]; then
    (umask 077; printf '%s\n' \
        '# Environment for teleforge.service (0600, not versioned).' \
        '# The client does not read these names yet; keep DB and archive' \
        '# passwords here instead of the unit file once it does.' \
        '# TELEFORGE_PG_PASSWORD=' \
        '# TELEFORGE_ARCHIVE_PASSWORD=' > "$env_file")
fi
chmod 600 -- "$env_file"

new_unit=$(mktemp "$units/.teleforge.XXXXXXXX")
cat > "$new_unit" <<'UNIT'
[Unit]
Description=TeleForge in a private virtual display
StartLimitIntervalSec=120
StartLimitBurst=5

[Service]
Type=exec
WorkingDirectory=%h/.local/share/teleforge-server/profile
Environment=QT_QPA_PLATFORM=xcb
EnvironmentFile=-%h/.local/share/teleforge-server/server.env
ExecStart=/usr/bin/xvfb-run -a -s "-screen 0 1280x800x24 -nolisten tcp" %h/.local/share/teleforge-server/TeleForge -workdir %h/.local/share/teleforge-server/profile
Restart=on-failure
RestartSec=5s
NoNewPrivileges=yes
UMask=0077
StandardOutput=journal
StandardError=journal

[Install]
WantedBy=default.target
UNIT

# Keep exactly one previous build so a bad upgrade can be rolled back without
# a network round-trip.
if [[ -f $base/TeleForge ]]; then
    mv -fT -- "$base/TeleForge" "$base/TeleForge.prev"
fi
mv -fT -- "$new_binary" "$base/TeleForge"
mv -fT -- "$new_unit" "$units/teleforge.service"
systemctl --user daemon-reload
printf '%s\n' \
    'TeleForge installed. Service not enabled or started.' \
    'Roll back with: mv -fT ~/.local/share/teleforge-server/TeleForge.prev ~/.local/share/teleforge-server/TeleForge && systemctl --user restart teleforge.service'
REMOTE
)

# OpenSSH passes the remote command through the remote login shell.
quoted=${remote//\'/\'\\\'\'}
ssh -T -o StrictHostKeyChecking=yes -o ClearAllForwardings=yes \
    -o ForwardAgent=no -o ForwardX11=no -- "$host" "bash -c '$quoted' teleforge-install $checksum" < "$binary"
