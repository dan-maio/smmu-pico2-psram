#!/usr/bin/env bash
# format-sdcard.sh - Format a microSD card for RP2350-PiZero smmu SD swap.
#
# Layout (MBR, 4 MiB aligned for optimal SD erase-block alignment):
#   Partition 1: FAT32 (type 0x0c), 32 KB clusters, PC-readable data volume
#                (all remaining space from 4 MiB up to -1024 MiB)
#   Partition 2: Raw smmu swap (type 0x82), 1024 MiB (1 GB) exact
#                found at boot by the OS (tests/rp2350-unix-lite) from MBR sector 0
#
# Usage:
#   Linux: sudo ./format-sdcard.sh /dev/sdj
#   macOS: sudo ./format-sdcard.sh /dev/disk11    (the whole disk, not disk11s2;
#          find it with `diskutil list external`)
set -euo pipefail

OS="$(uname -s)"

DEV="${1:-}"
SWAP_MIB="${2:-1024}"

if [ -z "$DEV" ] || [ ! -b "$DEV" ]; then
    echo "Usage: sudo $0 /dev/sdX [swap_mib=1024]    (macOS: /dev/diskN)" >&2
    exit 1
fi

# ALLOW_IMAGE=1 (macOS): accept an attached disk image, to test this script
# without a card and without root (the user owns the image's device nodes).
if [ "$(id -u)" -ne 0 ] && [ "${ALLOW_IMAGE:-0}" != "1" ]; then
    echo "Error: run with sudo:  sudo $0 $DEV" >&2
    exit 1
fi

if [ "$SWAP_MIB" -lt 16 ] || [ "$SWAP_MIB" -gt 1024 ]; then
    echo "Error: swap_mib must be between 16 and 1024 (max 1 GB)." >&2
    exit 1
fi

if [ "$OS" = "Darwin" ]; then
    # One value of `diskutil info` for a device; empty if it is not there.
    disk_info() {
        diskutil info -plist "$1" | plutil -extract "$2" raw -o - - 2>/dev/null || true
    }

    if [ "$(disk_info "$DEV" WholeDisk)" != "true" ]; then
        echo "Refusing to format $DEV: it is a partition; give the whole disk," \
             "/dev/$(disk_info "$DEV" ParentWholeDisk)." >&2
        exit 1
    fi
    if [ "$(disk_info "$DEV" RemovableMedia)" != "true" ]; then
        echo "Refusing to format $DEV: not a removable disk!" >&2
        exit 1
    fi
    if [ "$(disk_info "$DEV" VirtualOrPhysical)" != "Physical" ] \
        && [ "${ALLOW_IMAGE:-0}" != "1" ]; then
        echo "Refusing to format $DEV: a disk image or a synthesized disk, not a card!" >&2
        exit 1
    fi

    RAW="/dev/r$(basename "$DEV")"
    P1="${DEV}s1"
    P2="${DEV}s2"
    SECTORS=$(( $(disk_info "$DEV" TotalSize) / 512 ))
    SIZE_MIB=$(( SECTORS / 2048 ))
    MODEL="$(disk_info "$DEV" MediaName)"

    # macOS mounts a card as soon as it is inserted: show what is on it now;
    # it is unmounted below, after the confirmation.
    diskutil list "$DEV"
else
    BASE="$(basename "$DEV")"
    RM_FILE="/sys/block/${BASE}/removable"
    if [ ! -f "$RM_FILE" ] || [ "$(cat "$RM_FILE")" != "1" ]; then
        echo "Refusing to format $DEV: not a removable whole-disk block device!" >&2
        exit 1
    fi

    if mount | grep -q "^${DEV}"; then
        echo "Refusing to format $DEV: one or more partitions are currently mounted." >&2
        echo "Unmount them first (e.g. sudo umount ${DEV}*)." >&2
        exit 1
    fi

    SECTORS="$(blockdev --getsz "$DEV")"
    SIZE_MIB=$(( SECTORS / 2048 ))
    MODEL="$(lsblk -dn -o MODEL "$DEV" | xargs)"

    P1="${DEV}1"
    P2="${DEV}2"
fi

echo "Target device : $DEV ($MODEL, ${SIZE_MIB} MiB, ${SECTORS} sectors)"
if [ "$SIZE_MIB" -lt $(( SWAP_MIB + 64 )) ]; then
    echo "Error: disk too small for ${SWAP_MIB} MiB swap + FAT32 partition." >&2
    exit 1
fi

# 4 MiB alignment = 8192 x 512-byte sectors.
ALIGN=8192
P1_START=$ALIGN
SWAP_SECTORS=$(( SWAP_MIB * 2048 ))
# Align end down to 4 MiB boundary, reserve exact SWAP_SECTORS at the end.
END_ALIGNED=$(( (SECTORS / ALIGN) * ALIGN ))
P2_START=$(( END_ALIGNED - SWAP_SECTORS ))
P1_SIZE=$(( P2_START - P1_START ))

echo "Planned MBR layout (4 MiB aligned):"
echo "  ${P1} : FAT32 data    start=${P1_START} size=${P1_SIZE} ($(( P1_SIZE / 2048 )) MiB)"
echo "  ${P2} : smmu raw swap start=${P2_START} size=${SWAP_SECTORS} (${SWAP_MIB} MiB, type 0x82)"

if [ "${YES:-0}" != "1" ]; then
    read -r -p "ALL DATA ON $DEV WILL BE ERASED. Type 'YES' to continue: " ANS
    if [ "$ANS" != "YES" ]; then
        echo "Aborted."
        exit 1
    fi
fi

if [ "$OS" = "Darwin" ]; then
    diskutil unmountDisk "$DEV"

    # Wipe the old MBR / GPT (and the backup GPT, the last 33 sectors).
    dd if=/dev/zero of="$RAW" bs=1048576 count=4 2>/dev/null
    dd if=/dev/zero of="$RAW" bs=512 seek=$(( SECTORS - 33 )) count=33 2>/dev/null

    # Write clean MBR partition table (start,size,type).
    printf '%s\n' "${P1_START},${P1_SIZE},0x0C,-" "${P2_START},${SWAP_SECTORS},0x82,-" \
        | fdisk -y -r "$RAW"

    # The old partitions have the same names: go on only when macOS shows the
    # new ones, or the format would land at the old offsets.
    for (( i = 0; ; i++ )); do
        if [ "$(disk_info "$P1" PartitionMapPartitionOffset)" = "$(( P1_START * 512 ))" ] \
            && [ "$(disk_info "$P1" TotalSize)" = "$(( P1_SIZE * 512 ))" ] \
            && [ "$(disk_info "$P2" PartitionMapPartitionOffset)" = "$(( P2_START * 512 ))" ] \
            && [ "$(disk_info "$P2" TotalSize)" = "$(( SWAP_SECTORS * 512 ))" ]; then
            break
        fi
        if [ "$i" -ge 20 ]; then
            echo "Error: macOS does not show the new partitions of $DEV;" \
                 "take the card out, insert it and run this script again." >&2
            exit 1
        fi
        sleep 0.5
    done
    diskutil unmountDisk "$DEV"

    # Format Partition 1 as FAT32 with 32 KB clusters (-c 64 sectors/cluster).
    newfs_msdos -F 32 -c 64 -o "$P1_START" -v RP2350DATA "/dev/r$(basename "$P1")"

    # Zero the first 1 MiB of Partition 2 (clean swap start + persistent test slot).
    dd if=/dev/zero of="/dev/r$(basename "$P2")" bs=1048576 count=1 2>/dev/null
    sync

    echo ""
    echo "Done! Verified layout:"
    fdisk "$RAW"
    diskutil mount "$P1"
    diskutil list "$DEV"
    echo "Before taking the card out: diskutil eject $DEV"
    exit 0
fi

# Wipe old partition signatures at start of disk.
wipefs -a "$DEV"

# Write clean DOS/MBR partition table.
sfdisk --unit S --force "$DEV" <<EOF
label: dos
${DEV}1 : start=${P1_START}, size=${P1_SIZE}, type=0c
${DEV}2 : start=${P2_START}, size=${SWAP_SECTORS}, type=82
EOF

partprobe "$DEV" || true
sleep 1

# Format Partition 1 as FAT32 with 32 KB clusters (-s 64 sectors/cluster).
mkfs.vfat -F 32 -s 64 -n RP2350DATA "${DEV}1"

# Zero the first 1 MiB of Partition 2 (clean swap start + persistent test slot).
dd if=/dev/zero of="${DEV}2" bs=4096 count=256 status=none
sync

echo ""
echo "Done! Verified layout:"
lsblk -o NAME,SIZE,FSTYPE,LABEL,PARTTYPE "$DEV"
sfdisk -l "$DEV"


# Optional full-partition zeroing (uncomment to erase all 1 GiB of Partition 2):
# dd if=/dev/zero of="${DEV}2" bs=1M status=progress


