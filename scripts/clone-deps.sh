#!/bin/sh
# clone-deps.sh - fetch the µOS++ IIIe SMP packages this project builds on,
# micro-os style: each one a git clone under
#
#     <build>/xpacks/@micro-os-plus/<package>
#
# (the folder `xpm run link-deps` fills in the micro-os-plus-iii-suite tests),
# consumed by CMake as INTERFACE libraries (micro-os-plus::iii, ::cortexm-rp2350,
# ::soc-rp2350, ::riscv). Only the packages the two roots need are cloned.
#
# Then the kernel gets the local patches in patches/micro-os-plus-iii/
# (scheduler::cpu_online() CPU hot-plug, SMP wake placement), applied with
# `git am` on a local branch, so `git log` in the clone shows them.
#
# Usage:
#   scripts/clone-deps.sh [build-folder]       (default: build)
#
# Re-running it is safe: a package already cloned is left alone, and the
# patches are not applied twice. To start over, delete <build>/xpacks.
#
# Branches/URL can be overridden from the environment, e.g.
#   UOS_GIT_BASE=https://github.com/dan-maio UOS_KERNEL_BRANCH=smp scripts/clone-deps.sh

set -e

HERE=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-build}
case "$BUILD" in
  /*) ;;
  *) BUILD="$HERE/$BUILD" ;;
esac
XP="$BUILD/xpacks/@micro-os-plus"

UOS_GIT_BASE=${UOS_GIT_BASE:-https://github.com/dan-maio}
UOS_KERNEL_BRANCH=${UOS_KERNEL_BRANCH:-smp-2026-11-27}
UOS_CORTEXM_BRANCH=${UOS_CORTEXM_BRANCH:-smp}
UOS_RISCV_BRANCH=${UOS_RISCV_BRANCH:-smp}
UOS_RP2XXX_BRANCH=${UOS_RP2XXX_BRANCH:-smp}

# The local branch the kernel patches are committed on.
LOCAL_BRANCH=tlb-smmu-local

clone() { # <repo> <branch>
  dest="$XP/$1"
  if [ -d "$dest/.git" ]; then
    echo "==> $1: already cloned ($(git -C "$dest" rev-parse --abbrev-ref HEAD) $(git -C "$dest" rev-parse --short HEAD))"
    return
  fi
  echo "==> $1: cloning $UOS_GIT_BASE/$1.git ($2)"
  git clone --branch "$2" "$UOS_GIT_BASE/$1.git" "$dest"
}

mkdir -p "$XP"
clone micro-os-plus-iii                "$UOS_KERNEL_BRANCH"
clone micro-os-plus-iii-cortexm        "$UOS_CORTEXM_BRANCH"
clone micro-os-plus-iii-riscv          "$UOS_RISCV_BRANCH"
clone micro-os-plus-iii-devices-rp2xxx "$UOS_RP2XXX_BRANCH"

# --- Local kernel patches --------------------------------------------------
K="$XP/micro-os-plus-iii"
if git -C "$K" rev-parse --verify -q "refs/heads/$LOCAL_BRANCH" >/dev/null; then
  echo "==> micro-os-plus-iii: patches already on branch $LOCAL_BRANCH"
else
  echo "==> micro-os-plus-iii: applying patches/micro-os-plus-iii/*.patch on branch $LOCAL_BRANCH"
  git -C "$K" switch -c "$LOCAL_BRANCH"
  if ! git -C "$K" am "$HERE"/patches/micro-os-plus-iii/*.patch; then
    git -C "$K" am --abort || true
    git -C "$K" switch -q -
    git -C "$K" branch -D "$LOCAL_BRANCH"
    echo "ERROR: the kernel patches do not apply to $UOS_KERNEL_BRANCH" >&2
    exit 1
  fi
fi

echo
echo "Done. Packages in $XP:"
for d in "$XP"/*/; do
  printf '  %-36s %s\n' "$(basename "$d")" "$(git -C "$d" log -1 --format='%h %s')"
done
