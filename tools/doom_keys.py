#!/usr/bin/env python3
"""Send keys to a running Doom on the watch.

DG_GetKey reads raw bytes from the BROM USB ring: a *press* is the byte, a
*release* is the byte | 0x80. Doom's tic loop drains at most a few bytes per
frame, so a tap is sent as press -> hold -> release (one tic of movement per
tap); short taps tend to be swallowed.

Keys (see DG_GetKey in doom/port/doomgeneric_mtk.c):
    w / a / s / d   arrows (forward, strafe left, back, strafe right)
    e               use (open doors, switches)
    f               fire
    r               run (hold)
    1 .. 9          weapon slots
    x               quit Doom -> back to the payload (no power cycle)

Usage:
    python3 tools/doom_keys.py            # interactive: your keystrokes -> watch
    python3 tools/doom_keys.py w w f      # one-shot taps, then exit
"""
import importlib.util
import os
import select
import sys
import termios
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PC = os.path.join(HERE, "payload_cli.py")
spec = importlib.util.spec_from_file_location("pc", PC)
pc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pc)

HOLD = 0.6          # seconds a tap stays "pressed"; the game is ~1-2 fps


def tap(t, ch, hold=HOLD):
    b = ord(ch) & 0x7F
    t.wr(bytes([b]))
    time.sleep(hold)
    t.wr(bytes([b | 0x80]))


def main():
    keys = sys.argv[1:]
    t = pc.Tty()
    try:
        if keys:
            for k in keys:
                if k == "space":
                    k = " "
                if len(k) != 1:
                    print(f"skip {k!r}: single characters only")
                    continue
                print(f"tap {k!r}")
                tap(t, k)
            return 0

        fd = sys.stdin.fileno()
        old = termios.tcgetattr(fd)
        new = termios.tcgetattr(fd)
        new[3] &= ~(termios.ICANON | termios.ECHO)
        new[6][termios.VMIN] = 0
        new[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, new)
        print("keys: wasd=move e=use f=fire r=run 1-9=weapon x=quit  (Ctrl-C to stop)")
        sys.stdout.flush()

        held = {}       # byte -> release deadline
        buf = b""
        try:
            while True:
                timeout = 0.05
                if held:
                    timeout = max(0.0, min(timeout, min(held.values()) - time.time()))
                r, _, _ = select.select([fd], [], [], timeout)
                if r:
                    buf += os.read(fd, 64)
                    while buf:
                        ch = chr(buf[0])
                        buf = buf[1:]
                        if ch == "\x03":        # Ctrl-C
                            raise KeyboardInterrupt
                        if ch == "\x1b":        # ESC: leave the menu/screen
                            ch = "\x1b"
                        b = ord(ch) & 0x7F
                        if b in held:           # already down: extend
                            held[b] = time.time() + HOLD
                            continue
                        t.wr(bytes([b]))
                        held[b] = time.time() + HOLD
                now = time.time()
                for b in [b for b, due in held.items() if due <= now]:
                    t.wr(bytes([b | 0x80]))
                    del held[b]
        except KeyboardInterrupt:
            pass
        finally:
            for b in held:
                try:
                    t.wr(bytes([b | 0x80]))
                except Exception:
                    pass
            termios.tcsetattr(fd, termios.TCSADRAIN, old)
    finally:
        t.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
