#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
target="${TARGET:-psp}"
[ -d "$root/build/desktop-$target" ] && cmake --build "$root/build/desktop-$target" -j"$(nproc)" 2>&1 | grep -E "error|warning:" || true
make -C "$root" --no-print-directory "$target" 2>&1 | grep -E "error|warning:" || true
[ -d "$root/build/builder-native" ] || cmake -S "$root/tools/builder" -B "$root/build/builder-native" >/dev/null
cmake --build "$root/build/builder-native" -j"$(nproc)" 2>&1 | grep -E "error|warning:" || true
case "$target" in
  vita) rel="*.vpk" engine="$root/build/vita/eboot.bin" ;;
  3ds) rel="3ds/undertale/undertale.3dsx" engine="$root/build/3ds/undertale.3dsx" ;;
  wii) rel="apps/undertale/boot.dol" engine="$root/build/wii/undertale.dol" ;;
  wiiu) rel="wiiu/apps/undertale/undertale.wuhb" engine="$root/build/wiiu/undertale.rpx" ;;
  ps2) rel="*.iso" engine="$root/build/ps2/UNDERTALE.ELF" ;;
  ps3) rel="*.pkg" engine="$root/build/ps3/EBOOT.BIN" ;;
  xbox360) rel="xenon.elf" engine="$root/build/xenon/xenon.elf" ;;
  *) rel="PSP/GAME/UNDERTALE/EBOOT.PBP" engine="$root/build/psp/EBOOT.PBP" ;;
esac
for d in "$root/_work/dist" "$root/dist"; do
  while IFS= read -r build; do
    [ -f "$build" ] && "$root/build/builder-native/undertale-builder" --update-engine "$build" --engine "$engine" >/dev/null
  done < <(compgen -G "$d/$rel" || true)
  [ "$target" = ps2 ] && [ -f "$d/undertale/UNDERTALE.ELF" ] && cp "$engine" "$d/undertale/UNDERTALE.ELF"
done
echo rebuilt
