#!/usr/bin/env python3
"""Trim a Doom IWAD so it fits the watch's PSRAM.

The image is linked at 0x10280000 and the WAD is loaded at 0x10000000, so the WAD
must stay below 2.6 MB.  The shareware DOOM1.WAD is 4.0 MB, which overlaps the
image.  This keeps every lump the engine needs at start-up (PLAYPAL, COLORMAP,
TEXTURE1, PNAMES, the status bar and its font, TITLEPIC) but drops the maps after
E1M1, the sound effects (DS*) and the music (D*), which this port does not play.

By default the audio lumps ARE kept now (the port is gaining a sound backend)
and a set of prefixes that E1M1 cannot use is dropped: the boss sprites, the
chainsaw/chaingun pickups, the intermission level-name/map graphics and the
demo screens. Pass --no-audio for the old behaviour (engine-only WAD).

Usage:
    python3 tools/make_miniwad.py DOOM1.WAD mini.wad [--no-audio] [--no-sfx]

The result is a valid IWAD; hand it to doom_load.py with --wad.
"""
import struct
import sys

# Sprite/graphic prefixes that E1M1 never needs. BOSS* = shareware bosses (only
# reachable in E1M8), SAWG/CHGG = chainsaw and chaingun pickups (neither is in
# E1M1), DEM* = demo playback screens, M_EP* = the menu's episode graphics.
# WILV/WIMA are deliberately NOT dropped: they are the intermission screens and
# a missing one is a hard error when the level ends.
DROP_PREFIXES = ("BOSS", "SAWG", "CHGG", "DEM1", "DEM2", "DEM3", "DEM4", "M_EP")

# music tracks worth keeping: one per map that survives (E1M1 only)
KEEP_MUSIC = {"D_E1M1"}


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    keep_audio = "--no-audio" not in argv
    keep_sfx = "--no-sfx" not in argv
    if len(args) != 2:
        print(__doc__.strip().splitlines()[0])
        print("usage: make_miniwad.py <in.wad> <out.wad> [--no-audio]")
        return 2
    src, dst = args

    data = open(src, "rb").read()
    magic, count, diroff = struct.unpack_from("<4sII", data, 0)
    if magic not in (b"IWAD", b"PWAD"):
        print(f"{src}: not a WAD (magic {magic!r})")
        return 1

    lumps = []
    for i in range(count):
        off, size, name = struct.unpack_from("<II8s", data, diroff + i * 16)
        lumps.append([name.rstrip(b"\x00").decode("latin1"), off, size])

    keep, dropped = [], 0
    i = 0
    while i < len(lumps):
        name = lumps[i][0]
        # a map is E1Mx followed by its ten marker lumps
        if len(name) == 4 and name.startswith("E1M"):
            block = lumps[i:i + 11]
            if name == "E1M1":
                keep.extend(block)
            else:
                dropped += len(block)
            i += len(block)
            continue
        # audio: kept unless --no-audio was given. Only the tracks belonging to
        # the maps we keep are useful: E1M1 is the only map in this WAD, so the
        # other twelve D_* lumps could never be played.
        if name.startswith("DS"):
            if keep_audio and keep_sfx:
                keep.append(lumps[i])
            else:
                dropped += 1
            i += 1
            continue
        if name.startswith("D_") and len(name) > 2:
            if keep_audio and name in KEEP_MUSIC:
                keep.append(lumps[i])
            else:
                dropped += 1
            i += 1
            continue
        if any(name.startswith(p) for p in DROP_PREFIXES):
            dropped += 1
            i += 1
            continue
        keep.append(lumps[i])
        i += 1

    out = bytearray(12)
    entries = []
    for name, off, size in keep:
        entries.append((len(out), size, name.encode("latin1")[:8].ljust(8, b"\x00")))
        out += data[off:off + size]
    new_diroff = len(out)
    for e in entries:
        out += struct.pack("<II8s", *e)
    struct.pack_into("<4sII", out, 0, b"IWAD", len(entries), new_diroff)

    with open(dst, "wb") as f:
        f.write(out)

    print(f"{dst}: {len(entries)} lumps ({dropped} dropped), "
          f"{len(out)} bytes ({len(out) / 1048576:.2f} MiB)")

    names = {k[0] for k in keep}
    missing = [n for n in ("PLAYPAL", "COLORMAP", "TEXTURE1", "PNAMES",
                           "TITLEPIC", "STBAR", "STCFN033") if n not in names]
    if missing:
        print("  warning: missing " + ", ".join(missing))
    if len(out) >= 0x280000:
        print("  warning: still larger than the 2.6 MB window at 0x10000000")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
