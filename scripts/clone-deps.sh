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
# It also clones SCL, the Shared-Code Loader (its scl::reloc loads the .ELF
# apps, docs/cpp_apps_design.md), into
#
#     <build>/xpacks/@dan-maio/SCL-shared-new
#
# with the patches in patches/SCL-shared-new/, the same way.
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
SCL_GIT_BASE=${SCL_GIT_BASE:-$UOS_GIT_BASE}
SCL_BRANCH=${SCL_BRANCH:-master}

# The local branch the kernel patches are committed on.
LOCAL_BRANCH=tlb-smmu-local

clone() { # <repo> <branch> [<base-url> [<parent-folder>]]
  base=${3:-$UOS_GIT_BASE}
  dest="${4:-$XP}/$1"
  if [ -d "$dest/.git" ]; then
    echo "==> $1: already cloned ($(git -C "$dest" rev-parse --abbrev-ref HEAD) $(git -C "$dest" rev-parse --short HEAD))"
    return
  fi
  echo "==> $1: cloning $base/$1.git ($2)"
  # --recurse-submodules: SCL's common-elf-reader is a submodule.
  git clone --recurse-submodules --branch "$2" "$base/$1.git" "$dest"
}

patch_clone() { # <clone-folder> <patches-folder> <what, for messages>
  if git -C "$1" rev-parse --verify -q "refs/heads/$LOCAL_BRANCH" >/dev/null; then
    echo "==> $3: patches already on branch $LOCAL_BRANCH"
    return
  fi
  echo "==> $3: applying $2/*.patch on branch $LOCAL_BRANCH"
  git -C "$1" switch -c "$LOCAL_BRANCH"
  if ! git -C "$1" am "$2"/*.patch; then
    git -C "$1" am --abort || true
    git -C "$1" switch -q -
    git -C "$1" branch -D "$LOCAL_BRANCH"
    echo "ERROR: the patches in $2 do not apply" >&2
    exit 1
  fi
}

mkdir -p "$XP"
clone micro-os-plus-iii                "$UOS_KERNEL_BRANCH"
clone micro-os-plus-iii-cortexm        "$UOS_CORTEXM_BRANCH"
clone micro-os-plus-iii-riscv          "$UOS_RISCV_BRANCH"
clone micro-os-plus-iii-devices-rp2xxx "$UOS_RP2XXX_BRANCH"

# --- SCL (the .ELF app loader) -----------------------------------------------
SCL_XP="$BUILD/xpacks/@dan-maio"
mkdir -p "$SCL_XP"
clone SCL-shared-new "$SCL_BRANCH" "$SCL_GIT_BASE" "$SCL_XP"
# A clone made before submodules were fetched: fetch them now.
git -C "$SCL_XP/SCL-shared-new" submodule update --init --recursive

# --- Local patches ------------------------------------------------------------
patch_clone "$XP/micro-os-plus-iii" "$HERE/patches/micro-os-plus-iii" micro-os-plus-iii
patch_clone "$SCL_XP/SCL-shared-new" "$HERE/patches/SCL-shared-new" SCL-shared-new

echo
echo "Done. Packages in $BUILD/xpacks:"
for d in "$XP"/*/ "$SCL_XP"/*/; do
  printf '  %-36s %s\n' "$(basename "$d")" "$(git -C "$d" log -1 --format='%h %s')"
done
