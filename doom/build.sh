#!/bin/bash
# Cross-build doomgeneric for the MT6261 watch (PSRAM image at 0x10280000).
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC=${SRC_DIR:-$ROOT/third_party/doomgeneric/doomgeneric}
# the repository tracks only the patched files; the pristine upstream tree is
# kept (untracked) outside the tracked tree so the build still works locally
[ -f "$SRC/Makefile" ] || SRC="$ROOT/local/upstream/doomgeneric/doomgeneric"
# our patched files live here; any file we did not touch comes from $SRC
PATCHED="$ROOT/third_party/doomgeneric/doomgeneric"
# Build output is a private artefact: keep it outside the tracked tree when that
# exists (this workspace), otherwise fall back to the conventional location.
OUT=${OUT_DIR:-$ROOT/local/doom-build/build}
[ -d "$ROOT/local" ] || OUT=${OUT_DIR:-$ROOT/doom/build}
CC=arm-none-eabi-gcc
# OPT and CODEGEN are overridable so optimisation levels can be measured:
#   OPT=-O2 bash doom/build.sh        (also: -O3; CODEGEN="-marm" for ARM mode)
OPT=${OPT:--Os}
CODEGEN=${CODEGEN:--mthumb}
# Thumb-1 costs ~20-30% on ARM7TDMI; build the rasteriser in ARM mode (mixed
# ARM/Thumb links fine, ARM7TDMI has BX).  Space is paid back from the zone.
# MEASURED: -marm made it *slower* (465 ms vs ~430 ms).  Code executes from
# PSRAM with no cache, so 32-bit instructions double the instruction-fetch
# traffic; Thumb-1 wins here.  Switch kept for experiments, default empty.
HOT_ARM=${HOT_ARM:-}
# Files compiled for SIZE instead of speed: their functions are moved into
# internal SRAM, where instruction fetch is cheap, so -Os costs almost nothing
# and the smaller image is what lets more of them fit in the 2 KiB window.
SMALL=${SMALL:-"r_plane r_segs r_draw"}
FAST=${FAST:-"r_bsp r_things r_main"}
# -mcpu=arm7tdmi (ARMv4T), which is what every verified build used.  -march=
# armv5te was tried for SMULL and is NOT needed: FixedMul is plain C now.
FLAGS=($OPT $CODEGEN -mcpu=arm7tdmi -DNORMALUNIX -DDOOM_MTK -DCMAP256
       -DDOOM_NO_DEMO -DDOOMGENERIC_RESX=160 -DDOOMGENERIC_RESY=120
       -I"$PATCHED" -I"$SRC" -I"$ROOT/doom/port" -I"$ROOT/payload/src")

mkdir -p "$OUT"
LIST=$(sed -n 's/^SRC_DOOM = //p' "$SRC/Makefile")
fail=0

for o in $LIST; do
  case "$o" in
    doomgeneric_xlib.o|w_file_stdc.o) continue;;
  esac
  c=${o%.o}.c
  f="$PATCHED/$c"
  [ -f "$f" ] || f="$SRC/$c"
  [ -f "$f" ] || continue
  extra=""
  base=$(basename "$c" .c)
  for h in $HOT_ARM; do
    [ "$base" = "$h" ] && extra="-marm"
  done
  for h in $FAST; do
    [ "$base" = "$h" ] && extra="$extra -O2"
  done
  for h in $SMALL; do
    # NOTE: -mlong-calls does NOT work for moved code -- on Thumb-1/ARMv5 GCC
    # emits `bl` to a linker veneer whose offset is relative to the LINK address,
    # so a copy in SRAM branches into nowhere.  Size only.
    [ "$base" = "$h" ] && extra="$extra -Os"
  done
  "$CC" "${FLAGS[@]}" $extra -c "$f" -o "$OUT/$o" 2>"$OUT/$o.err" \
    || { echo "FAIL $c"; fail=1; }
done

for c in doomgeneric_mtk w_file_memory syscalls log_stub; do
  "$CC" "${FLAGS[@]}" -c "$ROOT/doom/port/$c.c" -o "$OUT/$c.o" 2>"$OUT/$c.err" \
    || { echo "FAIL $c.c"; fail=1; }
done

# Payload code reused by the game: the 8 kHz PCM ring and the wavetable synth.
# --gc-sections drops everything the port does not call (tone, sine, record...).
for c in dsp_audio mus_synth; do
  "$CC" "${FLAGS[@]}" -I"$ROOT/payload/src" -DDSP_PCM_TONE -DDSP_MUS_SYNTH \
    -c "$ROOT/payload/src/$c.c" -o "$OUT/$c.o" 2>"$OUT/$c.err" \
    || { echo "FAIL payload/$c.c"; fail=1; }
done

"$CC" "${FLAGS[@]}" -c "$ROOT/doom/port/start.s" -o "$OUT/start.o" 2>"$OUT/start.err" \
  || { echo "FAIL start.s"; fail=1; }


if [ "$fail" != 0 ]; then
  echo "compile errors:"
  grep -l . "$OUT"/*.err 2>/dev/null | while read -r f; do
    echo "== $f"; head -6 "$f"
  done
  exit 1
fi

"$CC" -nostartfiles -T "$ROOT/doom/port/link.ld" "$OUT"/*.o \
  -o "$OUT/doom.elf" -Wl,--gc-sections -lc -lgcc -lm \
  || { echo "link failed"; exit 1; }

arm-none-eabi-objcopy -O binary -R .bss "$OUT/doom.elf" "$OUT/doom.bin" || exit 1
echo "=== doom.elf"
arm-none-eabi-size "$OUT/doom.elf"
ls -l "$OUT/doom.bin"
