#!/bin/sh
# Universal BMW / MINI / Supra NBT EVO (ID5/ID6) Installer for NBT-CarLink.
# Built on verified QNX 6.5.0 production practices from NBT-AAD USB Tools:
#   - Auto-forwards from hu-jacinto to /net/hu-omap via `on -f`
#   - Verifies effective UID=0 via `pidin` (no `id` or `printf` required)
#   - Uses exact QNX `mount -o remount rw /fs/sda0` & optional `sync`
#   - Uses `/var/opt` lock dir (never `/dev/shmem` subdirs) + atomic mv swap + rollback
#   - Completely isolated from NBT-AAD (/opt/aa, /var/opt/aa, Plugins/NbtAad)
set -eu
LC_ALL=C
export LC_ALL
umask 077

REMOTE_NODE=/net/hu-omap
FS_ROOT=/fs/sda0
CL_DIR=/opt/carlink
PLUGIN_DIR=/opt/hmi/ID5/data/ro/Plugins/NbtCarlink
SETTINGS_DIR=/var/opt/carlink
BACKUPS=/opt/nbt-carlink-backups
VAR_BACKUPS=/var/opt/nbt-carlink-backups
LOCK=/var/opt/nbt-carlink.lock

ACTION="${1:-status}"
BUNDLE_TAR="${2:-/var/opt/nbt-carlink-bundle.tar.gz}"
RESTART_HMI=0
if [ "${3:-}" = "--restart-hmi" ] || [ "${2:-}" = "--restart-hmi" ]; then
    RESTART_HMI=1
fi

say() { echo "$*"; }
die() { echo "ERROR: $*" >&2; exit 1; }
exists() { [ -e "$1" ] || [ -L "$1" ]; }

# 1. Verify QNX and auto-hop from hu-jacinto -> /net/hu-omap
[ "$(uname -s)" = QNX ] || die 'Run this script on the QNX head unit.'
case "$(uname -n)" in
    hu-omap|hu-omap.*) ;;
    hu-jacinto|hu-jacinto.*)
        [ "${NBT_CARLINK_NODE_HOP:-0}" = 0 ] || die 'on -f did not reach hu-omap; refusing loop.'
        command -v on >/dev/null 2>&1 || die 'QNX on command unavailable.'
        [ -d "$REMOTE_NODE/fs/sda0/opt/hmi/ID5" ] || die 'hu-omap ID5/ID6 filesystem unreachable.'
        [ -f "$0" ] && [ -r "$0" ] || die 'Run saved script file to forward to hu-omap.'
        say 'Entering hu-omap automatically (on -f)...'
        NBT_CARLINK_NODE_HOP=1
        export NBT_CARLINK_NODE_HOP
        exec on -f "$REMOTE_NODE" /bin/sh -s -- "$@" < "$0"
        ;;
    *) die 'Unexpected QNX node; expected hu-omap or hu-jacinto.' ;;
esac

[ -d "$FS_ROOT/opt/hmi/ID5" ] || die 'Expected NBT EVO ID5/ID6 layout not found.'

# 2. Verify root credentials with pidin (id/printf may be absent on stock QNX)
creds=$(pidin -p "$$" -F '%a %W') || die 'Cannot read credentials with pidin.'
root_ok=0
while read -r c_pid c_uid c_extra; do
    [ "$c_pid" = "$$" ] || continue
    if [ "$c_uid" = 0 ] && [ -z "$c_extra" ]; then root_ok=1; fi
done <<EOF
$creds
EOF
[ "$root_ok" -eq 1 ] || die 'Root SSH access required (effective UID must be 0).'

daemon_pids() {
    listing=$(pidin -F '%a %A') || die 'Cannot list processes with pidin.'
    seen=' '
    while read -r p_pid p_name p_args; do
        case "$p_pid" in ''|0|*[!0-9]*) continue ;; esac
        case "$p_name" in
            nbt-carlinkd|*/nbt-carlinkd)
                case "$seen" in *" $p_pid "*) continue ;; esac
                echo "$p_pid"
                seen="$seen$p_pid " ;;
        esac
    done <<EOF
$listing
EOF
}

flush_if_available() {
    if command -v sync >/dev/null 2>&1; then sync; fi
}

stop_daemon_cleanly() {
    pids=$(daemon_pids)
    for pid in $pids; do
        say "Stopping nbt-carlinkd PID $pid (SIGTERM)..."
        kill -TERM "$pid" || die "Cannot stop nbt-carlinkd PID $pid"
    done
    rem=15
    while :; do
        pids=$(daemon_pids)
        [ -n "$pids" ] || break
        [ "$rem" -gt 0 ] || die 'nbt-carlinkd did not exit in time.'
        sleep 1
        rem=$((rem - 1))
    done
}

if [ "$ACTION" = status ]; then
    say "NODE=$(uname -n)"
    say "UNAME=$(uname -a)"
    say "AAD_BIN=$([ -x /opt/aa/nbt-aad ] && echo present || echo missing)"
    say "AAD_PLUGIN=$([ -d /opt/hmi/ID5/data/ro/Plugins/NbtAad ] && echo present || echo missing)"
    say "CL_BIN=$([ -x "$CL_DIR/nbt-carlinkd" ] && echo present || echo missing)"
    say "CL_PLUGIN=$([ -d "$PLUGIN_DIR" ] && echo present || echo missing)"
    say "CL_CFG=$([ -f "$SETTINGS_DIR/carlink.ini" ] && echo present || echo missing)"
    say "CARPLAY_INI=$([ -f /var/opt/conn/carplay/carplay.ini ] && echo present || echo missing)"
    pids=$(daemon_pids)
    say "CL_PIDS=${pids:-none}"
    if [ -x "$CL_DIR/pf_carlink" ]; then
        "$CL_DIR/pf_carlink" --check || true
    else
        say "PF_CARLINK=missing"
    fi
    exit 0
fi

if [ "$ACTION" = appreset ]; then
    flush_if_available
    command -v OnOffDSICommander >/dev/null 2>&1 || die 'OnOffDSICommander unavailable.'
    exec OnOffDSICommander appreset
fi

# 3. Acquire atomic lock under /var/opt (QNX /dev/shmem does not support directories)
LOCKED=0
ACTIVE=0
BACKUP=""
release_lock() {
    if [ "$LOCKED" -eq 1 ]; then
        rm -rf "$LOCK" || :
        LOCKED=0
    fi
}
rollback() {
    say 'ERROR encountered; rolling back NBT-CarLink changes...'
    if [ -n "$BACKUP" ] && exists "$BACKUP/carlink" && ! exists "$CL_DIR"; then
        mv "$BACKUP/carlink" "$CL_DIR" || :
    fi
    if [ -n "$BACKUP" ] && exists "$BACKUP/plugin" && ! exists "$PLUGIN_DIR"; then
        mv "$BACKUP/plugin" "$PLUGIN_DIR" || :
    fi
    if [ -n "$BACKUP" ] && [ -f "$BACKUP/pf.conf.before" ]; then
        PF_P="$FS_ROOT/etc/pf.conf"
        [ -f "$PF_P" ] || PF_P=/etc/pf.conf
        cat "$BACKUP/pf.conf.before" > "$PF_P" 2>/dev/null || :
    fi
    flush_if_available || :
}
finish() {
    rc=$1
    trap - 0 1 2 15
    set +e
    if [ "$ACTIVE" -eq 1 ]; then rollback; fi
    release_lock
    exit "$rc"
}
trap 'finish $?' 0
trap 'exit 129' 1
trap 'exit 130' 2
trap 'exit 143' 15

mkdir "$LOCK" 2>/dev/null || die "Another run or stale lock exists: $LOCK"
LOCKED=1
echo "$$" > "$LOCK/pid"

# Exact QNX stock remount syntax verified from NBT-AAD
mount -o remount rw "$FS_ROOT" || die "Cannot remount $FS_ROOT writable."

mkdir -p "$BACKUPS"
stamp=$(date '+%Y%m%d-%H%M%S')
BACKUP="$BACKUPS/$stamp-$$-$ACTION"
mkdir "$BACKUP" || die "Cannot create backup dir $BACKUP"

PF_PATH="$FS_ROOT/etc/pf.conf"
[ -f "$PF_PATH" ] || PF_PATH=/etc/pf.conf
[ -f "$PF_PATH" ] && cp -p "$PF_PATH" "$BACKUP/pf.conf.before" || true

case "$ACTION" in
  install)
    [ -f "$BUNDLE_TAR" ] || die "Bundle not found: $BUNDLE_TAR"
    mkdir -p "$BACKUP/stage"
    tar -xzf "$BUNDLE_TAR" -C "$BACKUP/stage"
    [ -f "$BACKUP/stage/opt/carlink/nbt-carlinkd" ] || die 'Bundle missing /opt/carlink/nbt-carlinkd'
    [ -f "$BACKUP/stage/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so" ] || die 'Bundle missing libNbtCarlink.so'

    stop_daemon_cleanly

    ACTIVE=1
    if exists "$CL_DIR"; then mv "$CL_DIR" "$BACKUP/carlink"; fi
    if exists "$PLUGIN_DIR"; then mv "$PLUGIN_DIR" "$BACKUP/plugin"; fi

    mkdir -p "${PLUGIN_DIR%/*}" "$SETTINGS_DIR"
    mv "$BACKUP/stage/opt/carlink" "$CL_DIR"
    mv "$BACKUP/stage/opt/hmi/ID5/data/ro/Plugins/NbtCarlink" "$PLUGIN_DIR"
    if [ ! -f "$SETTINGS_DIR/carlink.ini" ] && [ -f "$BACKUP/stage/var/opt/carlink/carlink.ini" ]; then
        cp "$BACKUP/stage/var/opt/carlink/carlink.ini" "$SETTINGS_DIR/carlink.ini"
    fi
    chmod 755 "$CL_DIR" "$CL_DIR/nbt-carlinkd" "$PLUGIN_DIR"
    chmod 644 "$PLUGIN_DIR"/*
    if [ -f "$CL_DIR/pf_carlink" ]; then
        chmod 755 "$CL_DIR/pf_carlink"
        "$CL_DIR/pf_carlink" --install
    fi
    rm -rf "$BACKUP/stage" "$BUNDLE_TAR"
    flush_if_available
    ACTIVE=0
    say "INSTALL_OK (backup: $BACKUP)"
    ;;

  uninstall)
    stop_daemon_cleanly
    ACTIVE=1
    if [ -x "$CL_DIR/pf_carlink" ]; then
        "$CL_DIR/pf_carlink" --uninstall || true
    fi
    if exists "$CL_DIR"; then mv "$CL_DIR" "$BACKUP/carlink"; fi
    if exists "$PLUGIN_DIR"; then mv "$PLUGIN_DIR" "$BACKUP/plugin"; fi
    if exists "$SETTINGS_DIR"; then
        mkdir -p "$VAR_BACKUPS"
        mv "$SETTINGS_DIR" "$VAR_BACKUPS/${BACKUP##*/}-carlink"
    fi
    rm -f /dev/shmem/nbt-carlink.log /dev/shmem/nbt-carlink-state 2>/dev/null || true
    flush_if_available
    ACTIVE=0
    say "UNINSTALL_OK (archived to $BACKUP)"
    ;;

  *)
    die "Unknown action: $ACTION (expected status|install|uninstall|appreset)"
    ;;
esac

if [ "$RESTART_HMI" -eq 1 ]; then
    release_lock
    flush_if_available || true
    OnOffDSICommander appreset || die 'Installed OK, but appreset failed; reboot manually.'
fi
