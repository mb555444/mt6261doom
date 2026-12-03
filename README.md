# Doom on an MT6261 feature-phone watch

A port of [doomgeneric](https://github.com/ozkl/doomgeneric) to a MediaTek
MT6261 kids' smartwatch -- most likely a **Wonlex A10**, though the seller
listing was generic. Hardware: an ARM7EJ-S core (ARMv5TEJ, no MMU, no cache), a
240x240 SPI panel, 4 MB of external PSRAM, and 44 KiB of internal SRAM at
`0x70000000..0x7000B000` (measured: writes above `0x7000B000` are discarded).
Doom runs from PSRAM with its hot loops relocated into internal SRAM, and plays
at 320x200 scaled to 160x120.

The SRAM is tight and shared: the BROM download mode uses the low part, the
resident payload sits at `0x70008000`, and the BROM's USB interrupt stack lives
at the top growing down from `0x7000B000` -- which is why the panel driver, the
payload and the relocated Doom code all have to stay inside address ranges that
were individually verified as writable and executable.

Nothing here comes from a vendor SDK. Every register value, memory address and
protocol was derived from the stock firmware and from probing the hardware, which
is why the notes behind it are unusually explicit about what was measured.

## Media

![Panel colour-bar test](media/panel-colour-bars.jpg)

*The resident payload's panel self-test: eight colour bars. This is how the display path
was verified, before any game code ran -- and it is what you get after a payload install.*

![Doom running on the watch](media/doom-on-watch.jpg)

*Doom on the watch.*

Gameplay videos:
* **[media/doom-gameplay-music.mp4](media/doom-gameplay-music.mp4)** -- Doom E1M1 on the watch with live 8 kHz wavetable music (~4.4 fps).
* **[media/doom-gameplay.mp4](media/doom-gameplay.mp4)** -- earlier 16 s, 720p silent gameplay clip.

Two properties worth stating plainly:

* **Non-destructive.** Everything runs out of RAM. The payload is uploaded into internal SRAM
  and the game into PSRAM over the BROM download mode; the watch's flash is never written, so
  nothing is flashed, no bootloader is unlocked, and the stock firmware boots normally again
  after a power cycle.
* **Music (no SFX).** E1M1 music (`D_E1M1`) plays in real time via an 8 kHz wavetable synth
  (`payload/src/mus_synth.c` + SF2 `.wtb` bank) over the FD216 DSP's 8 kHz voice PCM ring
  (`payload/src/dsp_audio.c`). Sound effects are not mixed.

## Major steps

Three separate problems had to be solved, in this order, and they are still the
three layers of the design:

1. **Getting code onto the watch at all** — the SoC's BROM exposes a USB download
   mode for a brief window after power-on. A small tool (`mtk_dump`) speaks that
   protocol, which is how everything else gets delivered. See *BROM access*.
2. **Driving the panel** — the display hangs off the LCDIF serial interface with
   the pinmux, PLL, panel reset and an init table that has to be exactly right.
   The result is `payload/src/panel_ili9340x.c`: backlight, init, colour bars.
3. **Porting Doom** — doomgeneric needed a video backend, input over the BROM USB
   ring, a linker layout for PSRAM, WAD-from-memory instead of a filesystem, and
   the discovery that instruction fetch from PSRAM is ~40x slower than from
   internal SRAM, so hot code (blit, column/span drawers, and the audio mixer)
   is relocated into SRAM before the game starts.
4. **Audio / music** — bringing up the AFE, PMU speaker amplifier, TOPSM, and
   FD216 DSP (`payload/src/dsp_audio.c`), plus a 4-voice 8 kHz wavetable MUS
   synthesizer (`payload/src/mus_synth.c`) fed from a trimmed SF2 bank
   (`tools/sf2_to_bank.py`) into the DSP's DM page 5 PCM ring.

## Prerequisites

Host side:

* `arm-none-eabi-gcc` (plus `objcopy`, `size`) -- cross-toolchain for both builds
* `python3` -- the upload tools are stdlib-only
* [`mtk_dump`](https://github.com/ilyakurdyukov/mediatek_flash) built from upstream --
  needed once per boot to install the payload
* `usbipd-win` if the host is Windows/WSL; on native Linux only the usb-serial bind is
  needed (see below)

Watch side: the watch itself, plus an IWAD -- shareware `DOOM1.WAD` or Freedoom, trimmed
with `tools/make_miniwad.py` so it fits under 2.6 MB.

## BROM access

The BROM download mode is **one-shot per power cycle**: every command must go in
a single session, and a killed run consumes the window. A watchdog reset boots
the stock firmware, not the BROM.

Entering it:

* **Shut down while holding the button** — hold the button, let the watch power
  off, then release. This is the reliable way.
* Holding the button while inserting the cable also works, but the window stays
  open only ~1-3 s, which a polling loop usually misses.

Reaching it from Linux/WSL:

```sh
# mtk_dump talks over a serial node, not libusb: 115200 8N1. Bind the
# usb-serial driver to the device's id -- needed after EVERY boot of the host.
# (The node is created by option/usbserial, not by ftdi_sio.)
echo 0e8d 0003 | sudo tee /sys/bus/usb-serial/drivers/generic/new_id

# the device is a MediaTek 0e8d:0003; attach it to WSL (the busid is not stable)
usbipd list | grep 0e8d
usbipd attach --wsl --busid <busid>
ls /dev/ttyUSB0            # must exist before mtk_dump is started
```

`mtk_dump` itself must run as root (or with udev rules for the node).

Installing the resident payload, as one BROM session:

```sh
sudo /path/to/mtk_dump connect \
    write32 0x70007F00 0 4 st.bin \
    simple_da payload/src/payload.bin 0x70008000   # write it, then jump to it
```

`simple_da` is `send_da` + `jump_da`, so the payload starts running as the session
ends -- there is no separate jump step. All commands must be in that one session
(the window is one-shot), and the payload only lives in RAM: **every power cycle
needs this install again**. Nothing else does -- once the payload is up, Doom
images are uploaded over its own command channel.

One input is deliberately **not** in this repository:

* `st.bin` -- four bytes, the stage byte written to `0x70007F00`. Current payloads ignore it,
  but the loader still writes it for older builds; create it with `printf '\0\0\0\0' > st.bin`.

Nothing else is needed. In particular the watch's preloader image is **not** required: an
install using only `write32` + `show_flash 1` + `simple_da` loads and runs (measured 2026-11-29,
see below).

Earlier versions of this loader also copied a ~7 KB preloader blob to `0x70006000`. That was
inherited from a different payload layout, and the payload here links at `0x70008000` and
never references it -- an install without the blob verifies and runs, so the step is gone and
you do not need to extract anything from your watch's flash.

`mtk_dump` itself is **not** vendored here -- it is third-party code under its
own licence, so build it from
[ilyakurdyukov/mediatek_flash](https://github.com/ilyakurdyukov/mediatek_flash)
(`make`, needs libusb). The `--tty` variant used here is the serial-node build
described in that project. What this repository carries is the part specific to
this watch: the upload chain in `payload_cli.py` and `doom_load.py`, and the
helper scripts that automate the window-catching loop (local tooling, kept
outside the repository).

## Resident payload

`payload/` is a small image that is loaded once into internal SRAM at
`0x70008000` and stays there. Its linker script (`simple.ld`) allows 10 KiB
(`IMAGE_SIZE = 0x2800`); it currently links at ~5.5 KiB.

What it provides:

* **A command channel** over the same USB path the BROM uses: `peek`, `poke`,
  `read32`, `write32` and `send_da` block writes. `tools/payload_cli.py`
  implements the framing; everything else is built on it.
* **A debug log ring** in RAM (256 bytes, `LOG_BUF_SIZE` in `log.c`) that the
  host reads to see how far a load got — `lcd init`, `reset done`, `init done`,
  `bars drawn`.
* **Panel bring-up** — backlight, PLL, serial interface setup, hardware reset,
  init table and display-on for the ILI9340X, followed by a colour-bar test
  pattern. That is all `panel_ili9340x.c` does: it is a driver, not a demo.
* **A way back** — `_exit()` and the `x` key jump to the payload, so a new Doom
  image can be uploaded without touching the BROM again. The WAD stays in RAM
  across such a swap, which is what makes an image-only reload take seconds.

The payload does not survive a power cycle, and it is installed by the same BROM
session that installs anything else.

## Step by step

The whole flow, from a fresh checkout to Doom running. Steps 1-2 are one-time per
build; steps 3-7 are per power cycle of the watch, except that steps 6-7 can be
repeated as often as you like while the payload is up.

**1. Build both images**

```sh
bash doom/build.sh                          # doom image (-Os + -O2 on hot renderer files)
make -C payload/src TOOLCHAIN=arm-none-eabi # resident payload
```

**2. Trim an IWAD** (once -- the watch's window is 2.6 MB, the shareware IWAD is 4.0 MB)

```sh
python3 tools/make_miniwad.py DOOM1.WAD mini_e1m1_music.wad
# keeps E1M1 + D_E1M1 music; use --no-audio for an engine-only WAD
```

**3. Enter BROM** -- hold the button until the watch powers off and release, then
plug in USB to land in the BROM download window (see *BROM access* above).

**4. Install the payload**, in one `mtk_dump` session (see *BROM access* for the
`ttyUSB0` and `new_id` prerequisites):

```sh
sudo mtk_dump connect \
    write32 0x70007F00 0 4 st.bin \
    simple_da payload/src/payload.bin 0x70008000
```

**5. Confirm the payload is answering and init DSP** (it takes over the USB channel):

```sh
python3 tools/payload_cli.py whoami         # -> image_start 0x70008000
python3 tools/payload_cli.py dsp-init       # -> 1 (DSP_STATUS 0x5555 OK)
```

**6. Load Doom** -- WAD first, then the 8 kHz `.wtb` music bank (if present), then the image, then jump:

```sh
python3 tools/doom_load.py --wad mini_e1m1_music.wad
# uploading WAD: 2420558 bytes -> 0x10000000
# uploading music bank: 87388 bytes -> 0x10250000
# WAD header: magic=b'IWAD' lumps=1036 diroff=0x24ae8e
# uploading image: 404700 bytes -> 0x10290000
# image entry word: 41d5a0e3 (mov sp,#0x10400000)
# LOOP
```

**7. Play / iterate** -- the WAD and bank stay in RAM, so a rebuild only needs the image:

```sh
python3 tools/payload_cli.py audio-test     # built-in 8 kHz PCM audio test
python3 tools/doom_load.py --wad mini_e1m1_music.wad --skip-wad   # image only, ~4 s
python3 tools/doom_key.py w                 # forward (a/s/d, f=fire, e=use, r=run)
```

If a load dies mid-transfer you get `payload does NOT answer`; power cycle and start
from step 3. `--skip-wad` refuses to run if RAM does not hold a valid WAD (that is what a
power cycle leaves behind), which is a feature: it stops you loading an image against
garbage.

## Repository layout

| path | what |
|---|---|
| `payload/src/` | resident payload: `panel_ili9340x.c` (panel bring-up), `dsp_audio.c` (DSP/PCM), `mus_synth.c` (wavetable MUS synth), `entry.c` (command loop), logging |
| `doom/port/` | the port: hardware init, panel, input, startup, linker script, syscalls, WAD-from-memory, `log_stub.c` |
| `doom/build.sh` | cross-build with `arm-none-eabi-gcc` (`OPT`, `FAST`, `SMALL`, `SRC_DIR`, `OUT_DIR`) |
| `tools/` | `doom_load.py`, `payload_cli.py`, `doom_key.py`, `make_miniwad.py`, `sf2_to_bank.py` |
| `third_party/doomgeneric/` | **only the files this port patches** — see `.gitignore` |

## Building

Requires `arm-none-eabi-gcc`. This repository ships only the twelve doomgeneric
files the port modifies, so fetch upstream doomgeneric into
`third_party/doomgeneric/doomgeneric/` and let these replace theirs.

```sh
bash doom/build.sh                          # -> doom.bin (OUT_DIR overrides the location)
make -C payload/src TOOLCHAIN=arm-none-eabi # -> payload.bin (resident payload)
```

The twelve patched files correspond to doomgeneric at commit **e257a09**; a much newer or
older upstream tree may not match the hooks they expect. `build.sh` takes `SRC_DIR` if the
pristine sources live somewhere other than `third_party/doomgeneric/doomgeneric/`.

Material that is not distributed with this repository -- firmware dumps,
datasheets, WAD files, lab notes, the pristine upstream doomgeneric sources the
local build compiles against, and build outputs -- lives outside the tracked
tree, so the working tree and the repository are the same set of files.

## References

**Datasheets** (MediaTek documents, not redistributed with this repository):

* *MT6261A GSM GPRS EDGE-RX SOC Processor Data Sheet, v0.2* -- the reference this
  port actually relies on: the pin table (GPIO45-49 =
  LSRSTB/LSCE_B0/LSCK0/LSDA0/LSA0DA0), the GPIO and OSTIMER registers, and the
  memory map.
* *MT6261M GSM GPRS SOC Processor Data Sheet, v1.0* -- **a different part, not a
  revision**: same family, but without EDGE-RX. Kept for cross-checking register
  addresses; the pin and register facts above come from the MT6261A document.

Which of the two is fitted is **not established**. Nothing exposes a variant ID --
the BROM reports the family, and the stock firmware identifies itself only as
`MT6261` with a GPRS application (no EDGE symbols anywhere in the image), which
is consistent with the M part but not proof. Everything this port depends on is
family-common, so the distinction does not affect any code here.

**Projects used**

* [ozkl/doomgeneric](https://github.com/ozkl/doomgeneric) -- the engine this is a
  port of. Only the twelve files we patch are in `third_party/`.
* [ilyakurdyukov/mediatek_flash](https://github.com/ilyakurdyukov/mediatek_flash)
  -- the BROM tool (`mtk_dump`). Not vendored: build it from upstream. This is how
  the payload gets onto the watch.
* [MediatekInfo/DZ09](https://github.com/MediatekInfo/DZ09) -- DZ09-family board
  values used as a starting point: PLL block `0xA0170000`, serial display timings,
  `WROICON`, backlight registers. `pll_setup()` derives from here.
* [linux-dev-arch/ALTROM](https://github.com/linux-dev-arch/ALTROM) -- an MT6261
  OS (Nokia 130) used to cross-check the LCD and helper paths.
* [bkerler/mtkclient](https://github.com/bkerler/mtkclient) -- reference for the
  BROM protocol and download-agent behaviour.
* [xobs/fernly](https://github.com/xobs/fernly) -- MT6260 reverse-engineering
  notes, useful for the register map.
* [ilyakurdyukov/fpdoom](https://github.com/ilyakurdyukov/fpdoom) -- Doom on
  Spreadtrum feature phones; its panel-config layout and the
  convert-straight-into-the-destination blit informed ours.
* [mtktest](https://code.google.com/archive/p/mtktest/source) -- MediaTek `l1audio`
  reference for the FD216 DSP PCM ring (`DSP_PCM_CTRL`/`W`/`R`) and Audio Manager.
* [zhcg/linkit_sdk](https://github.com/zhcg/linkit_sdk) -- MediaTek MT2523 LinkIt SDK
  (`hal_audio_enhancement.c`, `hal_audio_internal_service.c`), used as reference for the
  `speech_init()` PM/DM tables and `SHARE_D2MCON`/`SHARE_D2M_WAKEUP_CTL` DSP init.

**WAD files** (not distributed here)

The port was developed against id Software's **DOOM shareware** IWAD
(`DOOM1.WAD`, 4,196,020 bytes, from the DOOM 1.9 shareware release, `doom19s.zip`
on the idgames mirror). For the watch it is trimmed to a one-map IWAD
(`mini.wad`, maps E1M2-E1M9 and the sound lumps dropped) to fit the 4 MB of
PSRAM alongside the code.

You need to supply an IWAD yourself:

* **DOOM shareware** -- freely redistributable and the easiest match to what this
  port was tested against: the `doom19s.zip` archive from the idgames archive or
  any of the classic Doom mirrors (e.g. `classicdoom.com`).
* **Freedoom** ([freedoom/freedoom](https://github.com/freedoom/freedoom)) -- a
  freely licensed IWAD if you would rather not use id's assets.

## Licence

doomgeneric is GPLv2, and this port follows it. `mtk_dump`
([mediatek_flash](https://github.com/ilyakurdyukov/mediatek_flash)) is third-party
code under its own licence and is not distributed here.
