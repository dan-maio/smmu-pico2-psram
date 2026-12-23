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
#   sudo ./format-sdcard.sh /dev/sdj
set -euo pipefail

DEV="${1:-}"
SWAP_MIB="${2:-1024}"

if [ -z "$DEV" ] || [ ! -b "$DEV" ]; then
    echo "Usage: sudo $0 /dev/sdX [swap_mib=1024]" >&2
    exit 1
fi

if [ "$(id -u)" -ne 0 ]; then
    echo "Error: run with sudo:  sudo $0 $DEV" >&2
    exit 1
fi

if [ "$SWAP_MIB" -lt 16 ] || [ "$SWAP_MIB" -gt 1024 ]; then
    echo "Error: swap_mib must be between 16 and 1024 (max 1 GB)." >&2
    exit 1
fi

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
echo "  ${DEV}1 : FAT32 data    start=${P1_START} size=${P1_SIZE} ($(( P1_SIZE / 2048 )) MiB)"
echo "  ${DEV}2 : smmu raw swap start=${P2_START} size=${SWAP_SECTORS} (${SWAP_MIB} MiB, type 0x82)"

if [ "${YES:-0}" != "1" ]; then
    read -r -p "ALL DATA ON $DEV WILL BE ERASED. Type 'YES' to continue: " ANS
    if [ "$ANS" != "YES" ]; then
        echo "Aborted."
        exit 1
    fi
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


