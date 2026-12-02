#!/usr/bin/env python3
"""Load Doom into the watch and start it.

Uploads the WAD to 0x10000000 and the image to 0x10280000 through the RESIDENT
payload's cmd_send_da (0xd7), then jumps to the image entry. The Doom port's
DG_Init brings the panel up itself.

Robustness: the BROM USB channel can drop mid-upload. After a failed chunk the
loader re-enumerates, checks whether the payload still answers, and if so
re-sends that chunk (idempotent). If the payload does not answer it is wedged
mid-recv and only a power cycle can recover it (PSRAM is lost on power-off).

The watcher must NOT run during the upload: its 3-second peek interleaves with
the cmd_send_da byte stream and corrupts it. Stop it first:
    scripts/stop_supervisor.sh

Usage:
    python3 tools/doom_load.py [--wad PATH] [--image PATH] [--no-jump]

After the jump the same tty is the keyboard: press = byte, release = byte|0x80
('w','a','s','d' = arrows, 'f' = fire, 'e' = use, 'r' = run, digits = weapons).
"""
import importlib.util
import os
import subprocess
import sys
import termios
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PC = os.path.join(HERE, "payload_cli.py")
spec = importlib.util.spec_from_file_location("pc", PC)
pc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pc)

ROOT = os.path.dirname(HERE)
WAD_ADDR = 0x10000000
MUS_BANK_ADDR = 0x10250000   # tail of the WAD window: the 8 kHz wavetable bank
IMG_ADDR = 0x10290000
CHUNK = 0x2000          # small blocks: less to lose if the channel drops

# The transfer used to sleep a fixed 25 ms per 512-byte write, i.e. an
# artificial 20 KB/s ceiling (a 2.6 MB WAD took 128 s).  The BROM ring tolerates
# much more, but too fast a stream wedges the payload's bounded receive and only
# a power cycle recovers it -- so the pacing adapts: back off hard when a chunk
# is rejected, creep back up while chunks are accepted.
PACE_MIN = 0.004        # s per 512-byte write (~128 KB/s)
PACE_MAX = 0.045
# The small image uploads happily at ~90 KB/s, but a 2.6 MB WAD accumulates
# timeouts and eventually wedges the payload at that rate, so start the long
# transfer more conservatively.
PACE_START = float(os.environ.get("DOOM_PACE", "0.005"))
PACE_START_BIG = float(os.environ.get("DOOM_PACE_BIG", "0.020"))  # reliability over speed


def reopen():
    subprocess.run(["bash", "-c",
                    "echo 0e8d 0003 > /sys/bus/usb-serial/drivers/generic/new_id 2>/dev/null"])
    time.sleep(1.0)
    try:
        return pc.Tty()
    except Exception:
        subprocess.run(["bash", "-c",
                        'EXE="/mnt/c/Program Files/usbipd-win/usbipd.exe"; '
                        '"$EXE" detach --busid 1-1 >/dev/null 2>&1; sleep 1; '
                        '"$EXE" attach --wsl --busid 1-1 >/dev/null 2>&1; sleep 2; '
                        'echo 0e8d 0003 > /sys/bus/usb-serial/drivers/generic/new_id'])
        time.sleep(1.5)
        return pc.Tty()


def alive(t):
    try:
        pc.read32(t, 0x70007F00, 1)
        return True
    except Exception:
        return False


def send_chunk(t, addr, data, pace):
    t.expect(bytes([pc.CMD_SEND_DA]), "cmd")
    t.expect(addr.to_bytes(4, "big"), "addr")
    t.expect(len(data).to_bytes(4, "big"), "size")
    t.expect((0).to_bytes(4, "big"), "sig")
    st = t.status("send_da prefix")
    if st >= 0xFF:
        raise RuntimeError(f"send_da rejected (status {st:#06x})")
    for off in range(0, len(data), 512):
        t.wr(data[off:off + 512])
        if pace:
            time.sleep(pace)
    return t.status("send_da suffix")


def upload(t, addr, data, name):
    print(f"uploading {name}: {len(data)} bytes -> {addr:#010x}"
          f"  (pace {PACE_START_BIG if len(data) > (1 << 20) else PACE_START:.0f} ms/512B)")
    t0 = time.time()
    off = 0
    retries = 0
    pace = PACE_START_BIG if len(data) > (1 << 20) else PACE_START
    while off < len(data):
        chunk = data[off:off + CHUNK]
        try:
            st = send_chunk(t, addr + off, chunk, pace)
        except Exception as e:
            print(f"\n  channel lost at {off:#x}: {type(e).__name__}: {e}")
            try:
                t.close()
            except Exception:
                pass
            t = reopen()
            if not alive(t):
                print("  payload does NOT answer -> wedged mid-recv.")
                print("  Power-cycle the watch (unplug -> off, plug -> BROM),")
                print("  let the watcher reload, stop the watcher, run again.")
                raise SystemExit(1)
            pace = min(PACE_MAX, pace * 2.0)
            print(f"  reconnected; re-sending chunk at {off:#x}, "
                  f"pace {pace*1000:.1f} ms")
            continue
        if st == 0xFFFF:
            # the payload timed out mid-chunk and drained the stream
            termios.tcflush(t.fd, termios.TCIFLUSH)
            retries += 1
            pace = min(PACE_MAX, pace * 2.0)     # the ring is being overrun
            if retries > 8:
                raise SystemExit(f"chunk at {off:#x} keeps failing")
            print(f"  chunk at {off:#x} rejected; retry {retries}, "
                  f"pace {pace*1000:.1f} ms")
            continue
        retries = 0
        off += len(chunk)
        if pace > PACE_MIN:
            pace = max(PACE_MIN, pace * 0.995)   # accepted: creep a little faster
        # a short settle every few chunks has proven kind to the ring
        if (off // CHUNK) % 8 == 0:
            time.sleep(0.01)
        if (off // CHUNK) % 5 == 0:
            pct = 100.0 * off / len(data)
            print(f"  {pct:5.1f}%  {time.time() - t0:5.0f}s")
    dt = time.time() - t0
    print(f"  done in {dt:.0f}s  ({len(data) / max(dt, 0.001) / 1024:.1f} KB/s, "
          f"final pace {pace*1000:.1f} ms/512B)")
    return t


def main():
    args = sys.argv[1:]
    wad_path = os.path.join(ROOT, "wad/mini.wad")
    if not os.path.exists(wad_path):
        wad_path = os.path.join(ROOT, "local/wad/mini.wad")
    img_path = os.path.join(ROOT, "doom/build/doom.bin")
    if not os.path.exists(img_path):       # build.sh may write outside the tracked tree
        img_path = os.path.join(ROOT, "local/doom-build/build/doom.bin")
    do_jump = True
    skip_wad = False
    i = 0
    while i < len(args):
        if args[i] == "--wad":
            wad_path = args[i + 1]; i += 1
        elif args[i] == "--image":
            img_path = args[i + 1]; i += 1
        elif args[i] == "--no-jump":
            do_jump = False
        elif args[i] == "--skip-wad":
            skip_wad = True
        i += 1

    wad = open(wad_path, "rb").read()
    img = open(img_path, "rb").read()

    print("NOTE: the watcher must NOT be running during the upload --")
    print("      its 3-second peek interleaves with the cmd_send_da stream.")

    t = pc.Tty()
    if not alive(t):
        # The previous image may still be running.  Doom's 'x' key calls
        # _exit(), which jumps back to the resident payload: no power cycle.
        print("payload not answering; sending 'x' to leave a running image")
        for _ in range(3):
            try:
                t.wr(b"x")
            except Exception:
                pass
            time.sleep(1.5)
        try:
            t.close()
        except Exception:
            pass
        t = reopen()
    if not alive(t):
        print("still not answering; power-cycle and let the watcher reload it")
        t.close()
        return 1
    print(f"payload answering, stage byte = "
          f"{int.from_bytes(pc.read32(t, 0x70007F00, 1), 'little'):#x}")

    # The WAD lives at 0x10000000 and survives anything short of a power cycle
    # (the engine's 'x' quit returns to the payload with RAM intact), so a
    # rebuild-and-reload only needs the 433 KB image.  That also avoids the
    # 2.6 MB upload, which is where most of the flaky mid-receive failures came
    # from.  --skip-wad trusts the resident copy, but VERIFIES it: header, lump
    # count and the length implied by the directory must match the local file.
    wad_hdr = pc.read32(t, WAD_ADDR, 12)
    wad_magic = wad_hdr[:4]
    wad_lumps = int.from_bytes(wad_hdr[4:8], "little")
    wad_diroff = int.from_bytes(wad_hdr[8:12], "little")
    want_lumps = int.from_bytes(wad[4:8], "little")
    want_len = len(wad)

    resident_ok = (wad_magic == b"IWAD" and wad_lumps == want_lumps
                   and wad_diroff + wad_lumps * 16 == want_len)

    if skip_wad:
        if not resident_ok:
            print(f"--skip-wad refused: resident WAD does not match "
                  f"(magic={wad_magic!r} lumps={wad_lumps} "
                  f"len={wad_diroff + wad_lumps * 16}, want {want_lumps} "
                  f"/ {want_len}) -- re-upload without --skip-wad")
            t.close()
            return 1
        print(f"--skip-wad: resident WAD verified (magic={wad_magic!r} "
              f"lumps={wad_lumps} length={want_len}); uploading the image only")
    else:
        t = upload(t, WAD_ADDR, wad, "WAD")
        bank_path = os.path.join(ROOT, "local/state/e1m1_8k.wtb")
        if os.path.exists(bank_path):
            with open(bank_path, "rb") as f:
                bank = f.read()
            t = upload(t, MUS_BANK_ADDR, bank, "music bank")
        hdr = pc.read32(t, WAD_ADDR, 12)
        print(f"WAD header: magic={hdr[:4]!r} lumps={int.from_bytes(hdr[4:8], 'little')} "
              f"diroff={int.from_bytes(hdr[8:12], 'little'):#x}")
    t = upload(t, IMG_ADDR, img, "image")
    entry = pc.read32(t, IMG_ADDR, 1)
    print(f"image entry word: {entry.hex()} "
          f"({'mov sp,#0x10400000' if entry == bytes.fromhex('41d5a0e3') else 'UNEXPECTED'})")

    if not do_jump:
        print("--no-jump: images are in place")
        t.close()
        return 0

    print("jumping to Doom...")
    t.expect(bytes([pc.CMD_JUMP_DA]), "cmd")
    t.expect(IMG_ADDR.to_bytes(4, "big"), "addr")
    try:
        t.status("jump")
    except Exception:
        pass
    print("started; monitoring debug output for 20 s...")
    deadline = time.time() + 20
    buf = bytearray()
    while time.time() < deadline:
        try:
            b = t.rd(64, timeout=0.5)
        except Exception:
            try:
                t.close()
            except Exception:
                pass
            try:
                t = reopen()
            except Exception:
                break
            continue
        if b:
            buf += b
    if buf:
        print("DEBUG:")
        print(bytes(buf).decode("latin1", "replace"))
    else:
        print("(no debug bytes)")
    t.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
