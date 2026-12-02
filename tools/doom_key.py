#!/usr/bin/env python3
"""Send one Doom key to the running game.

The game reads raw bytes from the same tty it was loaded through
(local/notes/DOOM.md: "byte = press, byte|0x80 = release; w/a/s/d/f/e/r and
digits 1-9"). This writes one press/release pair and nothing else.

    sudo python3 tools/doom_key.py fire          # tap fire (80 ms)
    sudo python3 tools/doom_key.py up 1200       # hold forward for 1.2 s
    sudo python3 tools/doom_key.py 4             # select weapon slot 4
    sudo python3 tools/doom_key.py x             # quit Doom, back to payload
    sudo python3 tools/doom_key.py               # LIVE: type keys, ESC quits

Keys: up/forward=w, down/back=s, left=a, right=d, fire=f, use/e=open, run=r,
digits 1..9 = weapons, x = quit (the port maps 'x' to the payload return).

The tty is the BROM USB ring, so it must be the node in the distro that owns the
device (TA here: /dev/ttyUSB0 inside Ubuntu-Restored, as root).
"""
import os
import sys
import termios
import time
import tty

TTY = "/dev/ttyUSB0"

ALIASES = {
    "up": "w", "forward": "w", "fwd": "w",
    "down": "s", "back": "s", "backward": "s",
    "left": "a", "right": "d",
    "fire": "f", "shoot": "f",
    "use": "e", "open": "e",
    "run": "r",
}


def live(hold_ms):
    """Forward keys typed in this terminal to the game until ESC.

    A terminal gives no key-up events, so each press is followed by an automatic
    release after `hold_ms` -- long enough for the 358 ms game tic to see it,
    short enough that two presses do not cancel each other.
    """
    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd)
    print("live keys: w/a/s/d/f/e/r, 1-9  |  ESC quits  "
          f"(auto-release after {hold_ms} ms)", flush=True)
    n = 0
    try:
        tty.setraw(fd)
        with open(TTY, "wb", buffering=0) as f:
            while True:
                c = os.read(fd, 1)
                if not c:
                    break
                if c == b"\x1b":
                    break
                ch = c.lower()
                if ch not in (b"w", b"a", b"s", b"d", b"f", b"e", b"r",
                              b"1", b"2", b"3", b"4", b"5", b"6", b"7",
                              b"8", b"9", b"x"):
                    continue
                code = ch[0]
                f.write(bytes([code]))
                time.sleep(hold_ms / 1000.0)
                f.write(bytes([code | 0x80]))
                n += 1
                sys.stdout.write(ch.decode())
                sys.stdout.flush()
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old)
        print(f"\n{n} key(s) sent", flush=True)
    return 0


def main(argv):
    if len(argv) < 2:
        # no key given: live mode, so the game is actually playable
        return live(450)
    if argv[1].lower() == "live":
        return live(int(argv[2]) if len(argv) > 2 else 450)
    if len(argv) < 2:
        print(__doc__.strip().splitlines()[0])
        print("usage: doom_key.py <key|alias> [hold_ms]   |   doom_key.py live [hold_ms]")
        return 2
    key = argv[1].lower()
    hold_ms = int(argv[2]) if len(argv) > 2 else 80
    ch = ALIASES.get(key, key)[0]
    code = ord(ch)
    try:
        with open(TTY, "wb", buffering=0) as f:
            f.write(bytes([code]))
            if hold_ms:
                time.sleep(hold_ms / 1000.0)
            f.write(bytes([code | 0x80]))
    except OSError as e:
        print(f"{TTY}: {e}")
        return 1
    print(f"{ch!r}: press 0x{code:02x}, hold {hold_ms} ms, release 0x{code | 0x80:02x}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
