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
# The project's former local patches (kernel, ports, SCL, common-elf-reader;
# patches.md) are on these branches since 30 December 2026: the clones are
# used as they are.
#
# It also clones SCL, the Shared-Code Loader (its scl::reloc loads the .ELF
# apps, docs/cpp_apps_design.md), into
#
#     <build>/xpacks/@dan-maio/SCL-shared-new
#
# with its common-elf-reader submodule.
#
# Usage:
#   scripts/clone-deps.sh [build-folder]       (default: build)
#
# Re-running it is safe: a package already cloned is left alone. To start
# over, delete <build>/xpacks.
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
# The commits used, not the branch tips (a tip moves, the build must not):
# the branch tips of 30 December 2026, with the project's changes; SCL's
# pins its common-elf-reader submodule at 6dce2509. Moving one means
# re-testing on the boards.
UOS_KERNEL_COMMIT=${UOS_KERNEL_COMMIT:-3824ea3ce6320a6fa61292c577bfc9fa2f708f75}
UOS_CORTEXM_COMMIT=${UOS_CORTEXM_COMMIT:-c515893df65b47a4acb2dbd76242d331f5f1c0d3}
UOS_RISCV_COMMIT=${UOS_RISCV_COMMIT:-b524aa7221cda5712839e0ab7a0607c4ad803404}
UOS_RP2XXX_COMMIT=${UOS_RP2XXX_COMMIT:-45fb301bbc4885b80918575db2a9d7ab5a1e2421}
SCL_COMMIT=${SCL_COMMIT:-4605693c2ef8615ba20621703733553cc36f5e56}

clone() { # <repo> <branch> <commit> [<base-url> [<parent-folder>]]
  base=${4:-$UOS_GIT_BASE}
  dest="${5:-$XP}/$1"
  if [ -d "$dest/.git" ]; then
    echo "==> $1: already cloned ($(git -C "$dest" rev-parse --abbrev-ref HEAD) $(git -C "$dest" rev-parse --short HEAD))"
    git -C "$dest" merge-base --is-ancestor "$3" HEAD 2>/dev/null ||
      echo "WARNING: $1 is not built on the pinned commit $3 (delete $BUILD/xpacks and re-run)" >&2
    return
  fi
  echo "==> $1: cloning $base/$1.git ($2 at ${3%"${3#????????}"})"
  # --recurse-submodules: SCL's common-elf-reader is a submodule.
  git clone --recurse-submodules --branch "$2" "$base/$1.git" "$dest"
  git -C "$dest" checkout -q --detach "$3"
  git -C "$dest" submodule update -q --init --recursive
}

mkdir -p "$XP"
clone micro-os-plus-iii                "$UOS_KERNEL_BRANCH"  "$UOS_KERNEL_COMMIT"
clone micro-os-plus-iii-cortexm        "$UOS_CORTEXM_BRANCH" "$UOS_CORTEXM_COMMIT"
clone micro-os-plus-iii-riscv          "$UOS_RISCV_BRANCH"   "$UOS_RISCV_COMMIT"
clone micro-os-plus-iii-devices-rp2xxx "$UOS_RP2XXX_BRANCH"  "$UOS_RP2XXX_COMMIT"

# --- SCL (the .ELF app loader) -----------------------------------------------
SCL_XP="$BUILD/xpacks/@dan-maio"
mkdir -p "$SCL_XP"
clone SCL-shared-new "$SCL_BRANCH" "$SCL_COMMIT" "$SCL_GIT_BASE" "$SCL_XP"
# A clone made before submodules were fetched: fetch them now.
[ -e "$SCL_XP/SCL-shared-new/common-elf-reader/.git" ] ||
  git -C "$SCL_XP/SCL-shared-new" submodule update --init --recursive

echo
echo "Done. Packages in $BUILD/xpacks:"
for d in "$XP"/*/ "$SCL_XP"/*/; do
  printf '  %-36s %s\n' "$(basename "$d")" "$(git -C "$d" log -1 --format='%h %s')"
done
