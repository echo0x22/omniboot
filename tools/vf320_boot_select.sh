#!/usr/bin/env bash
# Select a boot policy on an already-mounted VFBOOT partition. Requires the
# 2026-10-10 dualboot-control loader; factory/older loaders ignore vf320.boot.
# No kernel, DTB, partition table or projector flash is modified.
set -euo pipefail
DISK=""
MODE=""
DRY_RUN=0
usage() {
    echo "Usage: $0 --disk /dev/sdX [--dry-run] auto|hcrtos|previous|trial"
    echo 'auto: current then previous; hcrtos: SPI firmware; previous: previous only; trial: current once, then HCRTOS'
}
die() { echo "boot-select: $*" >&2; exit 1; }
while [ "$#" -gt 0 ]; do
    case "$1" in
        --disk) [ "$#" -ge 2 ] || die '--disk needs a value'; DISK="$2"; shift 2 ;;
        --dry-run) DRY_RUN=1; shift ;;
        -h|--help) usage; exit 0 ;;
        auto|hcrtos|previous|trial) [ -z "$MODE" ] || die 'choose one mode'; MODE="$1"; shift ;;
        debian|buildroot) die 'legacy DTB replacement is retired; use auto, hcrtos, previous or trial' ;;
        *) die "unknown argument: $1" ;;
    esac
done
[ -n "$DISK" ] && [ -n "$MODE" ] || { usage >&2; exit 2; }
[[ "$DISK" =~ ^/dev/sd[a-z]+$ ]] || die 'specify a whole USB /dev/sdX disk'
[ "$(lsblk -dnro TYPE,TRAN "$DISK" | xargs)" = 'disk usb' ] || die 'target is not a USB disk'
PART="${DISK}1"
[ "$(lsblk -dnro FSTYPE,LABEL "$PART" | xargs)" = 'vfat VFBOOT' ] || die 'partition 1 must be vfat VFBOOT'
MNT="$(findmnt -rn -S "$PART" -o TARGET)"
[ -n "$MNT" ] && [[ "$MNT" != *$'\n'* ]] && [ -d "$MNT" ] || die 'VFBOOT must have one existing mount'
[ "$(findmnt -rn -M "$MNT" -o SOURCE)" = "$PART" ] || die 'mount source changed'
[ ! -L "$MNT/vf320.boot" ] || die 'control file must not be a symlink'
[ ! -L "$MNT/vf320.trial" ] || die 'trial marker must not be a symlink'
if [ "$MODE" = previous ]; then
    for name in vmlinux.uImage.prev dtb_prev.bin; do
        [ -f "$MNT/$name" ] && [ ! -L "$MNT/$name" ] || die "previous pair incomplete: $name"
    done
fi
if [ "$MODE" = trial ]; then
    for name in vmlinux.uImage dtb.bin; do
        [ -f "$MNT/$name" ] && [ ! -L "$MNT/$name" ] || die "current pair incomplete: $name"
    done
fi
if [ "$DRY_RUN" -eq 1 ]; then
    echo "Would select $MODE using $MNT/vf320.boot; requires dualboot-control loader."
    exit 0
fi
TMP="$(mktemp "$MNT/.vf320.boot.XXXXXX")"
trap 'rm -f -- "$TMP"' EXIT
printf '%s\n' "$MODE" > "$TMP"
sync -f "$TMP"
# Recheck the mount immediately before publishing the selector.
[ "$(findmnt -rn -M "$MNT" -o SOURCE)" = "$PART" ] || die 'mount source changed'
mv -f -- "$TMP" "$MNT/vf320.boot"
sync -f "$MNT"
[ "$(cat "$MNT/vf320.boot")" = "$MODE" ] || die 'control readback failed'
rm -f -- "$MNT/vf320.trial"
sync -f "$MNT"
echo "Selected $MODE on $PART (requires dualboot-control loader)."
