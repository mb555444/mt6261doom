#!/usr/bin/env python3
"""payload_cli -- bidirectional channel to the RESIDENT payload over /dev/ttyUSB0.

Why this works where earlier readers failed
------------------------------------------
`payload/src/entry.c` implements the command protocol, and the reply framing is:

    read32 (0xd1): echo(cmd) echo(addr) echo(size) status(2) data(size*4) status(2)
    write32(0xd4): echo(cmd) echo(addr) echo(size) status(2) [echo(word) ...] status(2)

Earlier readers consumed everything EXCEPT the trailing 2-byte status, so two
bytes stayed in the stream and the next command's echo check failed
("sent d1 got 00"). The channel itself was fine -- proof: a read of g_log_len
returned the correct value 82 before the desync.

No handshake is sent: `mtk_dump connect` begins with the BROM handshake
(A0 0A 50 05), which a resident payload does not implement ("unexpected
response"). This client talks to the payload directly.

Requirements
------------
* The payload must be resident AND still running its monitor loop (entry.c's
  `for(;;)`), i.e. `lcd_init()` returned.
* `/dev/ttyUSB0` must exist. After the jump the usb-serial driver can lose the
  device; re-register it (as root, outside the sandbox):
      echo 0e8d 0003 > /sys/bus/usb-serial/drivers/generic/new_id

Run outside the agent sandbox, as root (the tty is root:dialout):
    wsl.exe -d Ubuntu-Restored -u root -- python3 \
      tools/payload_cli.py peek 0xA0450000

Commands
--------
    peek  <addr>              read one 32-bit word, print hex
    poke  <addr> <value>      write one 32-bit word, read it back
    read  <addr> <bytes>      hex dump
    write <addr> <hexbytes>   write raw bytes
    lcd                       dump the LCDIF register block 0xA0450000..0xA04500D0
    watch <addr> [n]          poll a register n times, printing changes
    log [addr] [bytes]        read payload RAM log (default 0x70008c14, 256 B)
    whoami                    report this image's link address (slot A/B)
    poke16 <addr> <value>     write one 16-bit word (DPRAM-safe), read it back
    peek16 <addr>             read one 16-bit word
    dsp-init                  init FD216 DSP, AFE, and speaker amp
    pcm <addr> <nsamples> [page] [mode]
                              stream mono 8/16 kHz s16 samples through the DSP
                              PCM ring; page = DSP DM page (5 for 8k voice path),
                              mode: 0x10 = 8 kHz, 0x13 = 16 kHz
    mus <addr> <len> [ms]     play a MUS lump from RAM/PSRAM
    mus-bank <addr> <len>     attach a WTB1 wavetable bank in RAM/PSRAM
    audio-test                run built-in 8 kHz PCM audio test
"""
import os
import select
import sys
import termios
import time

CMD_READ32 = 0xD1
CMD_WRITE32 = 0xD4
CMD_JUMP_DA = 0xD5
CMD_SEND_DA = 0xD7
CMD_DSP_INIT = 0x57
CMD_WHOAMI = 0x58
CMD_READ16 = 0xD0
CMD_WRITE16 = 0xD2
CMD_DSP_PCM = 0x60
CMD_DSP_MUS = 0x62
CMD_DSP_MUS_BANK = 0x63
CMD_DSP_AUDIO_TEST = 0x64
PORT = "/dev/ttyUSB0"


def pick_port(preferred=PORT):
    """The usb-serial node is not stable: after a usbipd re-attach the watch can
    land on /dev/ttyUSB1.  Prefer the documented node, else any ttyUSB*."""
    if os.path.exists(preferred):
        return preferred
    import glob
    for p in sorted(glob.glob("/dev/ttyUSB*")):
        return p
    return preferred


class Tty:
    def __init__(self, port=None):
        port = pick_port() if port is None else port
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = 0
        a[1] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[3] = 0
        a[4] = termios.B115200
        a[5] = termios.B115200
        a[6][termios.VMIN] = 0
        a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        time.sleep(0.1)
        while select.select([self.fd], [], [], 0.02)[0]:
            try:
                if not os.read(self.fd, 4096):
                    break
            except OSError:
                break

    def wr(self, b):
        os.write(self.fd, b)

    def rd(self, n, timeout=4.0):
        buf = b""
        end = time.time() + timeout
        while len(buf) < n and time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.2)
            if r:
                try:
                    buf += os.read(self.fd, n - len(buf))
                except OSError:
                    break
        return buf

    def expect(self, data, what=""):
        """Write a field and verify it comes back (the payload echoes)."""
        self.wr(data)
        back = self.rd(len(data))
        if back != data:
            raise RuntimeError(
                f"echo mismatch{(' in ' + what) if what else ''}: "
                f"sent {data.hex()} got {back.hex() or 'nothing'}")
        return back

    def status(self, what=""):
        s = self.rd(2)
        if len(s) != 2:
            raise RuntimeError(f"no status{(' after ' + what) if what else ''}")
        return int.from_bytes(s, "big")

    def close(self):
        os.close(self.fd)


def read32(t, addr, words):
    t.expect(bytes([CMD_READ32]), "cmd")
    t.expect(addr.to_bytes(4, "big"), "addr")
    t.expect(words.to_bytes(4, "big"), "size")
    if t.status("prefix") >= 0xFF:
        raise RuntimeError("bad prefix status")
    data = t.rd(words * 4, timeout=6.0)
    if len(data) != words * 4:
        raise RuntimeError(f"short data: {len(data)}/{words * 4}")
    t.status("suffix")          # <-- the byte pair every earlier reader dropped
    # The payload emits each 32-bit word BIG-endian; callers expect little-endian
    # byte order (so int.from_bytes(..., "little") gives the true value).
    out = bytearray()
    for i in range(0, len(data), 4):
        out += int.from_bytes(data[i:i + 4], "big").to_bytes(4, "little")
    return bytes(out)


def write32(t, addr, raw):
    words = (len(raw) + 3) // 4
    raw = raw + b"\x00" * (words * 4 - len(raw))
    t.expect(bytes([CMD_WRITE32]), "cmd")
    t.expect(addr.to_bytes(4, "big"), "addr")
    t.expect(words.to_bytes(4, "big"), "size")
    if t.status("prefix") >= 0xFF:
        raise RuntimeError("bad prefix status")
    for i in range(0, len(raw), 4):
        t.expect(raw[i:i + 4], "word")
    t.status("suffix")


def mtk_checksum(buf):
    """XOR of little-endian 16-bit halfwords, as mediatek_flash computes it."""
    chk = 0
    i = 0
    n = len(buf) & ~1
    while i < n:
        chk ^= buf[i] | (buf[i + 1] << 8)
        i += 2
    if len(buf) & 1:
        chk ^= buf[i]
    return chk & 0xFFFF


def send_da(t, addr, image):
    """Upload an image to RAM through a RESIDENT payload -- no reboot.

    entry.c's cmd_send_da (0xd7): addr, size, sig_len, a status, then the raw
    bytes, then a trailing status.

    There is NO checksum on the wire any more. The payload used to delegate the
    receive to BROM's recv_buf(), which does not work from payload context (it
    hung the payload the moment data was sent), and it now receives byte by byte
    with recv8(). Verification is therefore done by reading the image back out of
    RAM -- stronger than a checksum, since it proves the bytes are where the
    image will actually execute.

    The image is NOT started here; call jump_da() for that.
    """
    if len(image) > 0x4000:
        for off in range(0, len(image), 0x4000):
            send_da(t, addr + off, image[off:off + 0x4000])
        return mtk_checksum(image)

    t.expect(bytes([CMD_SEND_DA]), "cmd")
    t.expect(addr.to_bytes(4, "big"), "addr")
    t.expect(len(image).to_bytes(4, "big"), "size")
    t.expect((0).to_bytes(4, "big"), "sig")
    st = t.status("send_da prefix")
    if st >= 0xFF:
        raise RuntimeError(
            f"send_da rejected (status {st:#06x}) -- payload refused the size")

    # Pace the transfer: a 115200 tty will not take a whole image in one write.
    for off in range(0, len(image), 1024):
        t.wr(image[off:off + 1024])
        time.sleep(0.02)

    t.status("send_da suffix")

    # Read it back in small chunks: one huge read has to fit in a single
    # timeout, and a mismatch is far easier to localise this way.
    off = 0
    while off < len(image):
        n = min(256, len(image) - off)
        back = read32(t, addr + off, (n + 3) // 4)[:n]
        want = image[off:off + n]
        if back != want:
            i = next(k for k in range(n) if back[k] != want[k])
            raise RuntimeError(
                f"readback mismatch at {addr + off + i:#010x}: "
                f"wrote {want[i]:#04x} read {back[i]:#04x}")
        off += n
    return mtk_checksum(image)


def jump_da(t, addr):
    """Start the uploaded image. The payload does not come back after this."""
    t.expect(bytes([CMD_JUMP_DA]), "cmd")
    t.expect(addr.to_bytes(4, "big"), "addr")
    try:
        t.status("jump")
    except Exception:
        pass        # the old payload is gone; that is expected


def diag(t, log_addr=None, log_len=2048):
    """Full state dump: LCDIF registers, panel readbacks, and the RAM log."""
    print("=== LCDIF registers")
    for name, a in (("STA", 0xA0450000), ("RSTB", 0xA0450010),
                    ("PIX18", 0xA0450018), ("SIFT", 0xA045001C),
                    ("SIFCON", 0xA0450028), ("WROICON", 0xA0450080),
                    ("WROICADD", 0xA0450088), ("WROIDADD", 0xA045008C),
                    ("WROISIZE", 0xA0450090)):
        v = int.from_bytes(read32(t, a, 1), "little")
        print(f"  {name:<9} {a:#010x} = {v:#010x}")

    print("=== panel readbacks (command -> first byte)")
    for c, name in ((0x04, "RDDID"), (0x09, "RDDST"), (0x0A, "RDDPM"),
                    (0x0C, "RDDCOLMOD"), (0x0B, "RDDMADCTL"), (0xD3, "ID4")):
        t.expect(bytes([CMD_WRITE32]), "cmd")
        t.expect((0xA0450F80).to_bytes(4, "big"), "addr")
        t.expect((1).to_bytes(4, "big"), "size")
        t.status("poke prefix")
        t.expect(c.to_bytes(4, "big"), "word")
        t.status("poke suffix")
        time.sleep(0.03)
        v = int.from_bytes(read32(t, 0xA0450F90, 1), "little") & 0xFF
        print(f"  {c:#04x} {name:<10} -> {v:#04x}")

    if log_addr:
        print(f"=== RAM log at {log_addr:#010x}")
        raw = read32(t, log_addr, (log_len + 3) // 4)
        txt = raw.split(b"\x00")[0].decode("latin1", "replace")
        print(txt if txt.strip() else "<empty>")


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    cmd = sys.argv[1]

    try:
        t = Tty()
    except Exception as e:
        print("open failed:", type(e).__name__, e)
        return 3

    try:
        if cmd == "peek":
            addr = int(sys.argv[2], 0)
            v = int.from_bytes(read32(t, addr, 1), "little")
            print(f"{addr:#010x} = {v:#010x}")
        elif cmd == "poke":
            addr = int(sys.argv[2], 0)
            val = int(sys.argv[3], 0)
            write32(t, addr, val.to_bytes(4, "big"))
            v = int.from_bytes(read32(t, addr, 1), "little")
            print(f"{addr:#010x} <- {val:#010x} (readback {v:#010x})")
        elif cmd == "read":
            addr = int(sys.argv[2], 0)
            n = int(sys.argv[3], 0)
            data = read32(t, addr, (n + 3) // 4)[:n]
            for o in range(0, len(data), 16):
                chunk = data[o:o + 16]
                print(f"{addr + o:08x}  {' '.join(f'{b:02x}' for b in chunk)}")
        elif cmd == "write":
            addr = int(sys.argv[2], 0)
            raw = bytes.fromhex(sys.argv[3])
            write32(t, addr, raw)
            print(f"wrote {len(raw)} bytes at {addr:#010x}")
        elif cmd == "upload":
            addr = int(sys.argv[2], 0)
            with open(sys.argv[3], "rb") as f:
                image = f.read()
            chk = send_da(t, addr, image)
            print(f"uploaded {len(image)} bytes to {addr:#010x} (read back and compared byte for byte)")
            print(f"  checksum {chk:#06x} (informational; the readback is the verification)")
        elif cmd == "jump":
            addr = int(sys.argv[2], 0)
            jump_da(t, addr)
            print(f"jumped to {addr:#010x} -- the old payload is gone")
        elif cmd == "diag":
            log_addr = int(sys.argv[2], 0) if len(sys.argv) > 2 else None
            diag(t, log_addr)
        elif cmd == "lcd":
            base = 0xA0450000
            data = read32(t, base, 0xD0 // 4)
            for o in range(0, len(data), 4):
                v = int.from_bytes(data[o:o + 4], "little")
                if v:
                    print(f"  {base + o:#010x} = {v:#010x}")
        elif cmd == "watch":
            addr = int(sys.argv[2], 0)
            n = int(sys.argv[3], 0) if len(sys.argv) > 3 else 40
            last = None
            for _ in range(n):
                v = int.from_bytes(read32(t, addr, 1), "little")
                if v != last:
                    print(f"{time.strftime('%T')} {addr:#010x} = {v:#010x}")
                    last = v
                time.sleep(0.1)
        elif cmd == "log":
            addr = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x70008C14
            n = int(sys.argv[3], 0) if len(sys.argv) > 3 else 256
            raw = read32(t, addr, (n + 3) // 4)
            txt = raw.split(b"\x00")[0].decode("latin1", "replace")
            print("=== payload log ===")
            print(txt if txt.strip() else "<empty>")
        elif cmd == "pcm":
            saddr = int(sys.argv[2], 0)
            n = int(sys.argv[3], 0)
            page = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0
            mode = int(sys.argv[5], 0) if len(sys.argv) > 5 else 0
            # entry.c echoes saddr, n and page, then sends the result -- no
            # status bytes in between (same framing as dsp-load).
            t.expect(bytes([CMD_DSP_PCM]), "cmd")
            for v in (saddr, n):
                t.expect(v.to_bytes(4, "big"), "pcm hdr")
            # entry.c reads page AND mode before echoing either, so send both
            # and then read both echoes (expecting them one by one deadlocks).
            t.wr(page.to_bytes(2, "big") + mode.to_bytes(2, "big"))
            back = t.rd(4)
            want = page.to_bytes(2, "big") + mode.to_bytes(2, "big")
            if back != want:
                raise RuntimeError(
                    f"echo mismatch in pcm page/mode: sent {want.hex()} "
                    f"got {back.hex() or 'nothing'}")
            ok = int.from_bytes(t.rd(2, timeout=60.0), "big")
            print(f"pcm {n} samples from {saddr:#010x} page={page} mode={mode} -> {ok} "
                  f"({'streamed' if ok else 'DSP refused'})")
        elif cmd == "mus":
            maddr = int(sys.argv[2], 0)
            mlen = int(sys.argv[3], 0)
            ms = int(sys.argv[4], 0) if len(sys.argv) > 4 else 12000
            t.expect(bytes([CMD_DSP_MUS]), "cmd")
            for v in (maddr, mlen, ms):
                t.expect(v.to_bytes(4, "big"), "mus hdr")
            ok = int.from_bytes(t.rd(2, timeout=ms / 1000.0 + 10.0), "big")
            print(f"mus {mlen} bytes from {maddr:#010x} for {ms} ms -> {ok}")
        elif cmd == "mus-bank":
            baddr = int(sys.argv[2], 0)
            blen = int(sys.argv[3], 0)
            t.expect(bytes([CMD_DSP_MUS_BANK]), "cmd")
            for v in (baddr, blen):
                t.expect(v.to_bytes(4, "big"), "bank hdr")
            ok = int.from_bytes(t.rd(2, timeout=2.0), "big")
            print(f"mus-bank {blen} bytes at {baddr:#010x} -> {ok}")
        elif cmd == "poke16":
            addr = int(sys.argv[2], 0)
            val = int(sys.argv[3], 0)
            t.expect(bytes([CMD_WRITE16]), "cmd")
            t.expect(addr.to_bytes(4, "big"), "addr")
            t.expect((1).to_bytes(4, "big"), "size")
            t.status("w16 prefix")
            t.expect(val.to_bytes(2, "big"), "word")
            t.status("w16 suffix")
            print(f"{addr:#010x} <- {val:#06x}")
        elif cmd == "peek16":
            addr = int(sys.argv[2], 0)
            t.expect(bytes([CMD_READ16]), "cmd")
            t.expect(addr.to_bytes(4, "big"), "addr")
            t.expect((1).to_bytes(4, "big"), "size")
            t.status("r16 prefix")
            v = int.from_bytes(t.rd(2), "big")
            t.status("r16 suffix")
            print(f"{addr:#010x} = {v:#06x}")
        elif cmd == "whoami":
            t.expect(bytes([CMD_WHOAMI]), "cmd")
            v = int.from_bytes(t.rd(4, timeout=2.0), "big")
            t.status("whoami")
            print(f"whoami: image_start {v:#010x}")
        elif cmd == "dsp-init":
            t.expect(bytes([CMD_DSP_INIT]), "cmd")
            ok = int.from_bytes(t.rd(2), "big")
            print(f"dsp-init -> {ok} ({'DSP_STATUS 0x5555 OK' if ok else 'handshake timeout'})")
        elif cmd == "audio-test":
            t.expect(bytes([CMD_DSP_AUDIO_TEST]), "cmd")
            raw = t.rd(2, timeout=15.0)
            if len(raw) != 2:
                raise RuntimeError("timeout waiting for audio-test reply (old payload resident?)")
            ok = int.from_bytes(raw, "big")
            print(f"audio-test -> {ok} ({'played' if ok else 'failed'})")
        else:
            sys.exit(f"unknown command {cmd}")
        return 0
    except Exception as e:
        print("error:", type(e).__name__, str(e)[:100])
        return 4
    finally:
        t.close()


if __name__ == "__main__":
    sys.exit(main())
