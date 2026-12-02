#!/usr/bin/env python3
"""Extract 8 kHz looped int16_t wavetable bank (.wtb) from an SF2 for Doom MUS."""
import math
import struct
import sys


def read_chunks(data, start, end):
    pos = start
    while pos + 8 <= end:
        cid = data[pos:pos + 4].decode("latin1")
        sz = struct.unpack_from("<I", data, pos + 4)[0]
        yield cid, pos + 8, pos + 8 + sz
        pos += 8 + ((sz + 1) & ~1)


def parse_sf2(path):
    data = open(path, "rb").read()
    assert data[:4] == b"RIFF" and data[8:12] == b"sfbk", "not an SF2"
    smpl_raw = b""
    pdta = {}
    for cid, s, e in read_chunks(data, 12, len(data)):
        if cid == "LIST":
            ltype = data[s:s + 4].decode("latin1")
            for subid, ss, se in read_chunks(data, s + 4, e):
                if ltype == "sdta" and subid == "smpl":
                    smpl_raw = data[ss:se]
                elif ltype == "pdta":
                    pdta[subid] = data[ss:se]

    phdrs = [struct.unpack_from("<20sHHHIII", pdta["phdr"], i)
             for i in range(0, len(pdta["phdr"]), 38)]
    pbags = [struct.unpack_from("<HH", pdta["pbag"], i)
             for i in range(0, len(pdta["pbag"]), 4)]
    pgens = [struct.unpack_from("<Hh", pdta["pgen"], i)
             for i in range(0, len(pdta["pgen"]), 4)]
    insts = [struct.unpack_from("<20sH", pdta["inst"], i)
             for i in range(0, len(pdta["inst"]), 22)]
    ibags = [struct.unpack_from("<HH", pdta["ibag"], i)
             for i in range(0, len(pdta["ibag"]), 4)]
    igens = [struct.unpack_from("<Hh", pdta["igen"], i)
             for i in range(0, len(pdta["igen"]), 4)]
    shdrs = [struct.unpack_from("<20sIIIIIBbHH", pdta["shdr"], i)
             for i in range(0, len(pdta["shdr"]), 46)]

    return smpl_raw, phdrs, pbags, pgens, insts, ibags, igens, shdrs


def mus_requirements(mus_paths):
    mel_progs = set()
    drums = set()
    for p in mus_paths:
        mus = open(p, "rb").read()
        slen, sstart = struct.unpack_from("<HH", mus, 4)
        score = mus[sstart:sstart + slen]
        pos = 0
        cur_prog = [0] * 16
        while pos < len(score):
            ev = score[pos]; pos += 1
            last = ev & 0x80
            typ = (ev >> 4) & 7
            ch = ev & 0x0F
            if typ == 0:
                pos += 1
            elif typ == 1:
                b = score[pos]; pos += 1
                note = b & 0x7F
                if b & 0x80:
                    pos += 1
                if ch == 15:
                    drums.add(note)
                else:
                    mel_progs.add(cur_prog[ch])
            elif typ in (2, 3):
                pos += 1
            elif typ == 4:
                c, v = score[pos], score[pos + 1]; pos += 2
                if c == 0:
                    cur_prog[ch] = v
            elif typ == 6:
                break
            if last:
                while pos < len(score):
                    b = score[pos]; pos += 1
                    if not (b & 0x80):
                        break
    return mel_progs, drums


def downsample_linear(samples, src_rate, dst_rate=8000):
    if src_rate == dst_rate:
        return list(samples)
    ratio = src_rate / dst_rate
    out_len = max(1, int(len(samples) / ratio))
    out = []
    for i in range(out_len):
        pos = i * ratio
        idx = int(pos)
        frac = pos - idx
        s0 = samples[idx]
        s1 = samples[idx + 1] if idx + 1 < len(samples) else s0
        out.append(int(round(s0 + (s1 - s0) * frac)))
    return out


def extract_zones(sf2, target_bank, target_prog, key_filter=None, dst_rate=16000):
    smpl_raw, phdrs, pbags, pgens, insts, ibags, igens, shdrs = sf2
    zones = []
    for pi in range(len(phdrs) - 1):
        name, prog, bank, pbag_idx, _, _, _ = phdrs[pi]
        if bank != target_bank or prog != target_prog:
            continue
        pbag_end = phdrs[pi + 1][3]
        global_inst = None
        for bi in range(pbag_idx, pbag_end):
            g_start = pbags[bi][0]
            g_end = pbags[bi + 1][0] if bi + 1 < len(pbags) else len(pgens)
            k_lo, k_hi = 0, 127
            inst_id = None
            for gi in range(g_start, g_end):
                op, val = pgens[gi]
                if op == 43:  # keyRange
                    k_lo, k_hi = val & 0xFF, (val >> 8) & 0xFF
                elif op == 41:  # instrument
                    inst_id = val
            if inst_id is None:
                continue
            ib_start = insts[inst_id][1]
            ib_end = insts[inst_id + 1][1]
            g_root = None
            g_mode = 0
            g_tune = 0
            for ibi in range(ib_start, ib_end):
                ig_s = ibags[ibi][0]
                ig_e = ibags[ibi + 1][0] if ibi + 1 < len(ibags) else len(igens)
                ik_lo, ik_hi = k_lo, k_hi
                root = g_root
                mode = g_mode
                tune = g_tune
                sh_id = None
                for igi in range(ig_s, ig_e):
                    op, val = igens[igi]
                    if op == 43:
                        ik_lo = max(ik_lo, val & 0xFF)
                        ik_hi = min(ik_hi, (val >> 8) & 0xFF)
                    elif op == 54:  # sampleModes
                        mode = val & 3
                    elif op == 58:  # overridingRootKey
                        root = val
                    elif op == 52:  # fineTune
                        tune = val
                    elif op == 53:  # sampleID
                        sh_id = val
                if sh_id is None:
                    g_root, g_mode, g_tune = root, mode, tune
                    continue
                if key_filter is not None and not any(ik_lo <= k <= ik_hi for k in key_filter):
                    continue
                sh = shdrs[sh_id]
                _, s_start, s_end, l_start, l_end, s_rate, orig_pitch, pitch_corr, _, stype = sh
                if stype not in (1, 2, 4):
                    continue
                if root is None or root < 0:
                    root = orig_pitch
                raw = struct.unpack_from(f"<{s_end - s_start}h", smpl_raw, s_start * 2)
                # Trim tail past loop_end for looped samples to save RAM
                ls = max(0, l_start - s_start)
                le = max(ls, l_end - s_start)
                if (mode & 1) and le > ls and le + 64 < len(raw):
                    raw = raw[:le + 8]
                # Cap one-shot drums at 0.8s
                if not (mode & 1) and len(raw) > int(s_rate * 0.8):
                    raw = raw[:int(s_rate * 0.8)]
                ds = downsample_linear(raw, s_rate, dst_rate)
                ratio = float(dst_rate) / s_rate
                ds_ls = min(len(ds) - 1, int(round(ls * ratio)))
                ds_le = min(len(ds), int(round(le * ratio)))
                if (mode & 1) and ds_le <= ds_ls + 4:
                    mode = 0
                zones.append({
                    "bank": target_bank,
                    "prog": target_prog,
                    "key_lo": ik_lo,
                    "key_hi": ik_hi,
                    "root": root,
                    "mode": 1 if (mode & 1) else 0,
                    "tune": max(-100, min(100, tune + pitch_corr)),
                    "samples": ds,
                    "loop_start": ds_ls,
                    "loop_end": ds_le,
                })
    return zones


def main():
    args = sys.argv[1:]
    dst_rate = 16000
    if len(args) >= 2 and args[0] == "--rate":
        dst_rate = int(args[1])
        args = args[2:]
    if len(args) < 3:
        print("usage: sf2_to_bank.py [--rate 8000|16000] <in.sf2> <out.wtb> <mus1> [mus2 ...]")
        return 1
    sf2 = parse_sf2(args[0])
    out_path = args[1]
    mel_progs, drums = mus_requirements(args[2:])
    print(f"Extracted requirements: progs={sorted(mel_progs)}, drums={sorted(drums)}, rate={dst_rate}")

    zones = []
    for p in sorted(mel_progs):
        zones.extend(extract_zones(sf2, 0, p, dst_rate=dst_rate))
    zones.extend(extract_zones(sf2, 128, 0, key_filter=drums, dst_rate=dst_rate))

    # Deduplicate overlapping identical key ranges per (bank, prog, key_lo, key_hi)
    seen = set()
    uniq = []
    for z in zones:
        k = (z["bank"], z["prog"], z["key_lo"], z["key_hi"])
        if k not in seen:
            seen.add(k)
            uniq.append(z)
    zones = uniq

    hdr_size = 16
    tbl_size = len(zones) * 24
    data_off = (hdr_size + tbl_size + 3) & ~3
    blob = bytearray(data_off)
    struct.pack_into("<4sIII", blob, 0, b"WTB1", len(zones), dst_rate, 0)

    for idx, z in enumerate(zones):
        cur_off = len(blob)
        pcm = struct.pack(f"<{len(z['samples'])}h", *z["samples"])
        blob.extend(pcm)
        while len(blob) & 3:
            blob.append(0)
        struct.pack_into(
            "<BBBBBBbBIIII",
            blob,
            hdr_size + idx * 24,
            z["bank"],
            z["prog"],
            z["key_lo"],
            z["key_hi"],
            z["root"],
            z["mode"],
            z["tune"],
            0,
            cur_off,
            len(z["samples"]),
            z["loop_start"],
            z["loop_end"],
        )

    open(out_path, "wb").write(blob)
    print(f"Wrote {out_path}: {len(zones)} zones, {len(blob)} bytes ({len(blob)/1024:.1f} KiB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
