#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
zig="${ZIG:-$root/_deps/zig/zig}"
engines_dir="${ENGINES_DIR:-$root/build}"
engines=("psp/EBOOT.PBP:embedded_psp_eboot" "vita/eboot.bin:embedded_vita_eboot" "vita/param.sfo:embedded_vita_sfo"
  "3ds/undertale.3dsx:embedded_3ds_engine" "3ds/undertale-forwarder.elf:embedded_3ds_forwarder" "wii/undertale.dol:embedded_wii_dol"
  "wiiu/undertale.rpx:embedded_wiiu_rpx" "ps3/EBOOT.BIN:embedded_ps3_eboot" "ps2/UNDERTALE.ELF:embedded_ps2_elf" "xenon/xenon.elf:embedded_xenon_elf")
src="$root/tools/builder"
shared="$root/shared"
out="$root/build/builder"
gen="$out/gen"
for pair in "${engines[@]}"; do
  [ -f "$engines_dir/${pair%%:*}" ] || { echo "engine not found: $engines_dir/${pair%%:*} (run make engines first)"; exit 1; }
done
mkdir -p "$gen"
rm -f "$gen"/embedded_*.c
cc -O2 -o "$gen/embed" "$src/tools/embed.c"
for pair in "${engines[@]}"; do
  "$gen/embed" "$engines_dir/${pair%%:*}" "$gen/${pair##*:}.c" "${pair##*:}"
done
"$gen/embed" "$src/assets/banner.bin" "$gen/embedded_banner_template.c" embedded_banner_template
"$gen/embed" "$src/assets/usage/undertale.usage" "$gen/embedded_usage_undertale.c" embedded_usage_undertale
"$gen/embed" "$src/assets/usage/deltarune-chapter1.usage" "$gen/embedded_usage_deltarune_chapter1.c" embedded_usage_deltarune_chapter1
printf '#include <stddef.h>\nconst unsigned char %s[1] = {0};\nconst size_t %s_size = 0;\n' embedded_nds_engine embedded_nds_engine > "$gen/embedded_nds_engine.c"

flags=(-std=c99 -O2 -D_DEFAULT_SOURCE -D_FILE_OFFSET_BITS=64 -DMINIZ_NO_STDIO -I"$src/src" -I"$src/third_party" -I"$shared")
sources=("$src"/src/*.c "$src/third_party/miniz.c" "$shared"/buf.c "$shared"/bz.c "$shared"/qoi.c "$gen"/embedded_*.c)

targets=("$@")
[ ${#targets[@]} -gt 0 ] || targets=(x86_64-linux-musl aarch64-linux-musl x86_64-windows-gnu aarch64-windows-gnu x86_64-macos aarch64-macos)
for t in "${targets[@]}"; do
  name="undertale-builder-$t"
  libs=(-lm)
  case "$t" in
    *windows*) name="$name.exe"; libs=(-lole32 -lshell32 -luser32 -lgdi32 -ladvapi32 -luuid -lcomctl32) ;;
    *linux*) libs=(-lm -lpthread -static) ;;
  esac
  "$zig" cc -target "$t" "${flags[@]}" "${sources[@]}" "${libs[@]}" -s -o "$out/$name"
  rm -f "$out/${name%.exe}.pdb"
  echo "built $out/$name"
done
