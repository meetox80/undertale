#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
zig="${ZIG:-$root/_deps/zig/zig}"
tailwind="${TAILWIND:-$root/_deps/tailwindcss}"
engines_dir="${ENGINES_DIR:-$root/build}"
engines=("psp/EBOOT.PBP:psp" "vita/eboot.bin:vita" "vita/param.sfo:vita" "3ds/undertale.3dsx:3ds" "3ds/undertale-forwarder.elf:3ds"
  "wii/undertale.dol:wii" "wiiu/undertale.rpx:wiiu" "ps3/EBOOT.BIN:ps3" "ps2/UNDERTALE.ELF:ps2" "xenon/xenon.elf:xbox360")
blobs=(embedded_psp_eboot embedded_vita_eboot embedded_vita_sfo embedded_3ds_engine embedded_3ds_forwarder embedded_wii_dol embedded_wiiu_rpx
  embedded_ps3_eboot embedded_ps2_elf embedded_xenon_elf embedded_nds_engine)
src="$root/tools/builder"
shared="$root/shared"
out="$root/build/web"
gen="$root/build/web-gen"
for pair in "${engines[@]}"; do
  [ -f "$engines_dir/${pair%%:*}" ] || { echo "engine not found: $engines_dir/${pair%%:*} (run make engines first)"; exit 1; }
done
[ -x "$tailwind" ] || { echo "tailwindcss not found: $tailwind (run scripts/setup-tailwind.sh first)"; exit 1; }
mkdir -p "$out" "$gen"
find "$out" -mindepth 1 -delete
rm -f "$gen"/embedded_*.c
cc -O2 -o "$gen/embed" "$src/tools/embed.c"
for sym in "${blobs[@]}"; do
  printf '#include <stddef.h>\nconst unsigned char %s[1] = {0};\nconst size_t %s_size = 0;\n' "$sym" "$sym" > "$gen/$sym.c"
done
"$gen/embed" "$src/assets/banner.bin" "$gen/embedded_banner_template.c" embedded_banner_template
"$gen/embed" "$src/assets/usage/undertale.usage" "$gen/embedded_usage_undertale.c" embedded_usage_undertale
"$gen/embed" "$src/assets/usage/deltarune-chapter1.usage" "$gen/embedded_usage_deltarune_chapter1.c" embedded_usage_deltarune_chapter1
"$zig" cc -target wasm32-wasi -std=c99 -O2 -D_DEFAULT_SOURCE -DMINIZ_NO_STDIO -D_WASI_EMULATED_PROCESS_CLOCKS -Dlocaltime=gmtime \
  -I"$src/src" -I"$src/third_party" -I"$shared" "$src"/src/*.c "$src/third_party/miniz.c" "$shared"/buf.c "$shared"/bz.c "$shared"/qoi.c \
  "$gen"/embedded_*.c -lwasi-emulated-process-clocks -Wl,--max-memory=0xFFFF0000 -Wl,-z,stack-size=8388608 -s -o "$out/undertale-builder.wasm"
cp -r "$root"/web/. "$out/"
sizes="\"undertale-builder.wasm\": $(wc -c < "$out/undertale-builder.wasm" | tr -d ' ')"
for pair in "${engines[@]}"; do
  file="${pair%%:*}"
  dest="engines/${pair##*:}/${file##*/}"
  mkdir -p "$out/${dest%/*}"
  cp "$engines_dir/$file" "$out/$dest"
  sizes+=", \"$dest\": $(wc -c < "$out/$dest" | tr -d ' ')"
done
printf '{%s}\n' "$sizes" > "$out/files.json"
"$tailwind" -i "$root/web/style.css" -o "$out/style.css" --minify
ls -la "$out" "$out"/engines/*
