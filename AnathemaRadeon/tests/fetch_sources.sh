#!/bin/bash
# What the host tests need from elsewhere, at the commits they were written for: drm-kmod and freebsd-src (compiled
# against) into OUT/drm-kmod and OUT/freebsd-src, AMD's firmware for the pretend Cezanne (linux-firmware 20261019,
# redistributable under its LICENSE.amdgpu) into OUT/linux-firmware. None of it is committed. A tree already there
# (CI's cache) is only checked: right commit, no file changed, missing or added.
#   AnathemaRadeon/tests/fetch_sources.sh OUT
set -euo pipefail
DRMKMOD_REV=a6dd136bda189c218af82fb446a7f3f7b1ae32ab
FBSD_REV=be7ed462ef97d6dc30c842169a634bacd1972f58
FIRMWARE_REV=a2dcb924f0897368b0b4f305cbf9808cdda90ce0
out=${1:?usage: fetch_sources.sh OUT}

# tree NAME URL COMMIT [arguments of sparse-checkout set]
tree() {
  local name=$1 d=$out/$1 url=$2 rev=$3
  shift 3
  if [ ! -d "$d/.git" ]; then
    git init -q "$d"
    git -C "$d" remote add origin "$url"
    if [ $# -gt 0 ]; then
      git -C "$d" sparse-checkout set "$@"
      git -C "$d" fetch -q --depth 1 --filter=blob:none origin "$rev"
    else
      git -C "$d" fetch -q --depth 1 origin "$rev"
    fi
    git -C "$d" checkout -q --detach "$rev"
  fi
  local head changed
  head=$(git -C "$d" rev-parse HEAD)
  changed=$(git -C "$d" status --porcelain --untracked-files=all --ignored)
  if [ "$head" != "$rev" ] || [ -n "$changed" ]; then
    echo "$d is not a clean checkout of $rev (HEAD $head)" >&2
    printf '%s\n' "$changed" | head -5 >&2
    exit 1
  fi
  echo "$name: $rev"
}

mkdir -p "$out"
tree drm-kmod https://github.com/freebsd/drm-kmod "$DRMKMOD_REV"
tree freebsd-src https://github.com/freebsd/freebsd-src "$FBSD_REV" \
  sys/sys sys/amd64 sys/x86 sys/compat/linuxkpi sys/kern sys/libkern sys/vm sys/dev/pci sys/dev/acpica sys/dev/fb \
  sys/dev/iicbus sys/dev/backlight sys/dev/agp sys/dev/vt sys/contrib/ck sys/contrib/dev/acpica/include \
  sys/net sys/netinet sys/netinet6 sys/net80211 sys/netlink sys/tools sys/conf sys/bsm sys/security sys/fs/pseudofs sys/teken
# from git, not file by file over HTTP: gitlab answers that with "too many requests"
tree linux-firmware https://gitlab.com/kernel-firmware/linux-firmware.git "$FIRMWARE_REV" --no-cone '/amdgpu/green_sardine_*'
