/* doomgeneric port for the MT6261 watch payload.
 *
 * The port is SELF-CONTAINED: DG_Init performs the full panel bring-up (clock
 * gates, backlight, PLL, GPIO45 reset, the MAUI init table, DISPON) and the
 * frame path streams 240x240 RGB565 on the CPU SIF path. The WAD must already
 * be resident at 0x10000000 in PSRAM; the image itself is linked at 0x10280000.
 *
 * Input: host keystrokes over the BROM USB ring (press = byte, release =
 * byte|0x80; w/a/s/d/f/e/r and digits 1-9).
 */
#include <stdint.h>
#include <string.h>

#include "doomgeneric.h"
#include "doomkeys.h"
#include "i_video.h"		/* struct color, colors[256] with CMAP256 */
#include "doomstat.h"		/* gamestate, players[] */
#include "w_wad.h"
#include "z_zone.h"
#include "dsp_audio.h"
#include "mus_synth.h"

/* SIF strobe timing: stock uses 0x7700 (0x77 = 119 in each half), which makes a
 * byte take ~8.7 us -- 1.0 s for a 240x240 frame. Lower = faster; see notes. */
#ifndef SIF_TIMING_VAL
#define SIF_TIMING_VAL 0x00000400u
#endif

#define R16(a) (*(volatile uint16_t *)(a))
#define R32(a) (*(volatile uint32_t *)(a))

#define OSTIM        (*(volatile uint32_t *)0xA0180104u)
#define USB_COUNT    (*(volatile uint32_t *)0x700048F0u)
#define LCDIF_BASE   0xA0450000u
#define LCDIF_START  (LCDIF_BASE + 0x0Cu)
#define LCDIF_RSTB   (LCDIF_BASE + 0x10u)
#define LCDIF_SIFT   (LCDIF_BASE + 0x1Cu)
#define LCDIF_SIFCON (LCDIF_BASE + 0x28u)
#define LCDIF_WROICON  (LCDIF_BASE + 0x80u)
#define LCDIF_WROIOFS  (LCDIF_BASE + 0x84u)
#define LCDIF_WROISIZE (LCDIF_BASE + 0x90u)

extern char __bss_start[], __bss_end[];

/* One row of the blit, written so it needs NO literal pool (all addresses are
 * parameters): its bytes are copied into internal SRAM and executed there.
 * Measured 2026-11-28: code runs 42x faster from SRAM than from PSRAM
 * (228 vs 5.4 M instructions/s), because instruction fetch from PSRAM is
 * uncached and very slow. */
__attribute__((noinline))
static void blit_row(const uint8_t *src, const uint16_t *pal,
		     volatile uint8_t *dat, int n, int pace)
{
	/* Panel column -> source column is col = x + x/3, whose increments repeat
	 * 1,1,2.  Computing it frees the 480-byte col_of[] table out of the 2 KiB
	 * executable window (and is no slower: a compare+add instead of a load). */
	int i, col = 0, d = 0;

	for (i = 0; i < n; i++) {
		uint16_t v = pal[src[col]];

		dat[0] = (uint8_t)(v >> 8);
		dat[0] = (uint8_t)(v & 0xFF);
		col += (d == 2) ? 2 : 1;
		if (++d == 3)
			d = 0;
		if (pace && (i & 7) == 0) {
			volatile int k;

			for (k = 0; k < pace; k++)
				;
		}
	}
}

#define SRAM_CODE   0x70009800u	/* verified writable+executable (hot slot) */
#define SRAM_MIX    0x700098A0u	/* mus_mix_block copy (652 B + pool; < 0x70009C00) */
#define SRAM_MIX_LEN 768u
#define SRAM_PAL    (SRAM_CODE + 0x400u)
#define SRAM_CODE_LEN 160u	/* blit_row is 122 B; keep slack -- a short
					 * copy silently truncates it and the first
					 * frame executes garbage */

/* 1 = blit from the SRAM copy, 0 = blit from PSRAM.  Bisect switch: the SRAM
 * blit ran at 2.7 bytes/us against the PSRAM version's 0.7, and the panel then
 * showed a wrapped image -- writes are dropped, not stalled, when the SIF FIFO
 * is full. */
#define USE_SRAM_BLIT 1

/* 0 = the SRAM blit reads the tables from PSRAM (diagnostic), 1 = from the SRAM
 * copies.  The left-band garbage survived every pacing value, so it is neither a
 * rate nor a layout problem; this isolates code-in-SRAM from tables-in-SRAM. */
#define USE_SRAM_TABLES 1

static int sram_blit_ok;
static int dbg_rx;
static uint32_t rx_total;	/* bytes ever received from USB */

/* Pacing for the SRAM blit: the fast copy overruns the panel's SIF FIFO and the
 * overflow is DROPPED (visible as garbage in a band of the panel), so the loop
 * needs deliberate gaps.  Cycled at runtime with 'p' until the picture is clean;
 * value = spin iterations per 8 pixels. */
/* Ordered fastest -> slowest, starting at a value that should already be clean,
 * so 'p' walks *toward* faster until the picture breaks: the step before the
 * breakage is the fastest clean pace. */
static const int pace_tbl[] = { 1024, 768, 512, 384, 256, 192, 128, 96, 64, 32, 0 };
static int pace_idx = 10;	/* 0: unpaced; tables are in SRAM */
static int dbg_keys_shown;

/* SRAM layout (hot slot 0x70009800..0x7000AD68, verified writable+executable) */
#define SRAM_DC     0x70009E00u	/* R_DrawColumnLow copy (0x88 B + slack) */
#define SRAM_DS     0x70009EA0u	/* R_DrawSpanLow copy   (0xA4 B + slack) */

/* Renderer bodies, each followed by its own stub pool (a Thumb `b.n` only
 * reaches +-2 KB, so stubs must sit next to the code that branches to them). */
/* MEASURED: usable SRAM ends at 0x7000A000 -- everything that worked lives
 * below it, everything that crashed (the first SRAM probe, the 3-move build,
 * R_MapPlane at 0x70009FB0) crossed it.  The only space left below the line is
 * the gap between the payload image end (0x70009568) and the blit code
 * (0x70009800): 664 bytes, enough for R_MapPlane + its 8 stubs. */
/* The monitor's .bss occupies 0x70008E24..0x7000966C (2,120 bytes) and holds
 * only data -- logs and command state.  Doom may use it while it runs: the
 * monitor only needs it again after `x`/I_Error, and it re-initialises anyway.
 * That window is the last executable SRAM on this part (0x7000966C..0x70009800
 * is monitor scratch and 0x7000A000+ does not execute at all). */
/* With col_of[] gone the window 0x70009800..0x7000A000 has a 896-byte hole where
 * that table was.  R_MapPlane (408+8) goes there.  R_DrawPlanes (624+8) is the
 * only second function that fits anywhere, and only in the monitor's .bss window
 * (data-only; borrowing it costs a possibly-confused monitor after `x`). */
/* MEASURED: the monitor's .bss window executes code, but Doom's code there breaks
 * the USB path -- input dies.  So everything stays inside the proven window
 * 0x70009800..0x7000A000, and two functions fit only by sharing one stub per
 * unique callee (16 call sites, 7 distinct targets). */
/* Layout inside the proven executable window 0x70009800..0x7000A000.
 * (The monitor's .bss window 0x70008E24.. and anything >= 0x7000A000 either
 * break the USB path or do not execute at all -- both measured.) */
#define SRAM_PLANES  0x700099C8u	/* not moved */
#define SRAM_FMUL    0x700098A0u	/* not moved */

/* Stubs for the R_MapPlane move.  These are the slots the SEG move used; SEG is
 * off, so they are free.  Do not enable both without re-laying them out. */
#define SRAM_STUBS   0x70009FD8u	/* pool for allocated (FCS) stubs */


/* Set to 0 to keep the rasteriser in PSRAM.  1 moved R_DrawColumn/R_DrawSpan
 * into SRAM, which produced a horizontal repeat on the right of the panel --
 * the drawers are under investigation, so this is the bisect switch. */
#define USE_SRAM_RENDERER 1
/* Bisect switches for the second renderer tier: R_MapPlane alone first, then
 * add R_DrawPlanes, then R_RenderSegLoop (which redirects its division call to
 * the ARM __aeabi_uidiv and is the likeliest culprit). */
#define USE_SRAM_PLANES 0
/* Bisect: install the copy in SRAM but leave the original entry alone, so the
 * function keeps running from PSRAM.  If the game works like this, the fault is
 * in *executing* the copy; if it still dies, the fault is the act of copying
 * (i.e. writing those SRAM bytes at all). */
/* Fixed: sram_move2 now honours this flag too, and the three colfunc/spanfunc
 * sites use a bare `bx r3` stub.  Entry patched at init (the real config). */
/* Bisect rung 1 (DONE, clean): copy writes only, proven harmless -- engine
 * still deferred to the first key (SEG_COPY_ONLY). */
/* R_MapPlane hung the boot in the MAP-only test, so it is off too while the
 * known-good configuration is restored: blit + R_DrawColumn + R_DrawSpan only,
 * which was verified clean with working input (tick ~200 ms, draw 40 ms). */

extern void R_DrawColumn(void);
extern void I_Error(const char *fmt, ...);
extern void R_DrawSpan(void);

/* 8-byte tail-jump stub: the patched call site is still a `bl` (retargeted
 * here), so LR already points at the next instruction in the moved function;
 * the stub only has to reach a target that is out of `bl` range... it never is,
 * but a ldr/bx pair keeps the address completely unrestricted.
 *
 *   ldr r3, [pc, #0]   ; 4B00   (literal at at+4)
 *   bx  r3             ; 4718
 *   .word target       ; keeps the target's own Thumb/ARM state bit
 */
static void sram_stub_wide(uint32_t at, void *target)
{
	/* r3 is the 4th argument.  The simple stub loads its target through r3,
	 * which destroys that argument -- exactly what produced
	 *   R_MapPlane: <garbage>, 0 at 0x70009FA0
	 * (I_Error's 4th arg arriving as the stub's own address).  Callees that
	 * take more than three arguments therefore need this form:
	 *
	 *   push {r3, lr} ; ldr r3,[pc,#8] ; blx r3 ; pop {r3} ; pop {pc} ; .word
	 */
	uint16_t *p = (uint16_t *)at;

	p[0] = 0xB508;
	p[1] = 0x4B02;
	p[2] = 0x4798;
	p[3] = 0xBC08;
	p[4] = 0xBD00;
	p[5] = 0x46C0;
	*(uint32_t *)(at + 12u) = (uint32_t)(uintptr_t)target;
	(void)*(volatile uint32_t *)at;
}

static void dbg_str(const char *s);
static void dbg_num(uint32_t v);

static void sram_stub(uint32_t at, void *target)
{
	uint16_t *p = (uint16_t *)at;

	p[0] = 0x4B00;
	p[1] = 0x4718;
	*(uint32_t *)(at + 4u) = (uint32_t)(uintptr_t)target;
	(void)*(volatile uint32_t *)at;
}

/* Copy a Thumb function into SRAM and redirect its original entry to the copy.
 *
 * SRAM code cannot reach PSRAM with a Thumb `bl` (the two regions are ~1.6 GB
 * apart, and `bl` is +-4 MB), so any far call inside the copy is rewritten to a
 * short `b.n` aimed at an 8-byte ldr/bx stub, which *can* take any address. */
static int sram_move_fn(void *fn, uint32_t size, uint32_t dst, uint32_t stub_at,
			void *far_target)
{
	const uint8_t *src = (const uint8_t *)((uintptr_t)fn & ~(uintptr_t)1u);
	uint8_t *out = (uint8_t *)dst;
	uint32_t k, span = size + 8u, bad = 0, patched = 0;

	for (k = 0; k < span; k++)
		out[k] = src[k];
	(void)*(volatile uint32_t *)out;
	for (k = 0; k < span; k++)
		if (out[k] != src[k])
			bad++;
	if (bad || stub_at & 1u)
		return 0;

	{
		uint16_t *w = (uint16_t *)dst;
		uint32_t n = span / 2u, i;
		uint32_t want = (uintptr_t)far_target & ~(uintptr_t)1u;

		for (i = 0; i + 1u < n; i++) {
			uint16_t h1 = w[i], h2 = w[i + 1u];

			if ((h1 & 0xF800u) == 0xF000u &&
			    (h2 & 0xF800u) == 0xF800u) {
				int32_t sg = (h1 >> 10) & 1;
				int32_t j1 = (h2 >> 13) & 1, j2 = (h2 >> 11) & 1;
				int32_t i1 = !(j1 ^ sg), i2 = !(j2 ^ sg);
				int32_t imm = (sg << 24) | (i1 << 23) | (i2 << 22) |
					      ((int32_t)(h1 & 0x3FFu) << 12) |
					      ((int32_t)(h2 & 0x7FFu) << 1);
				int32_t off = (imm << 7) >> 7;
				uint32_t at = dst + i * 2u;
				/* the encoded offset is relative to the instruction's
				 * ORIGINAL (PSRAM) address, not to the SRAM copy */
				uint32_t orig = (uint32_t)(uintptr_t)src + i * 2u;
				uint32_t target =
					(uint32_t)((int32_t)(orig + 4u) + off);
				int32_t delta =
					(int32_t)stub_at - (int32_t)(at + 4u);

				/* Only rewrite a candidate that decodes to the *known*
				 * far callee.  Literal-pool words can look exactly like
				 * a Thumb BL -- the first version patched a pool word and
				 * the drawer then read a bogus pointer (visible as a
				 * repeated right-hand side of the panel). */
				if (target != want)
					continue;
				if (delta < -2048 || delta > 2046 ||
				    stub_at + 12u > 0x7000A000u)
					return 0;	/* cannot redirect safely */
				sram_stub(stub_at, (void *)target);
				w[i] = (uint16_t)(0xE000u |
					(uint16_t)((delta >> 1) & 0x7FF));
				stub_at += 12u;
				patched++;
				i++;
			}
		}
	}

	if (patched != 1u)	/* these drawers have exactly one far call */
		return 0;

	/* redirect the original entry: ldr r3,[pc,#0] ; bx r3 ; .word dst|1 */
	{
		uint16_t *p = (uint16_t *)(uintptr_t)src;

		p[0] = 0x4B00;
		p[1] = 0x4718;
		*(uint32_t *)((uint8_t *)p + 4) = dst | 1u;
	}
	return 1;
}

/* One far call inside a function we move to SRAM: its byte offset in the
 * function, and the callee it must decode to (checked before patching). */
/* Callees referenced by the renderer functions we move.  `__asm__` labels give
 * us the address without redeclaring (and conflicting with) their real
 * prototypes.  A Thumb function's address has bit 0 set; callers mask it off. */
extern void sym_I_Error(void) __asm__("I_Error");
extern void sym_FixedMul(void) __asm__("FixedMul");
extern void sym_R_GetColumn(void) __asm__("R_GetColumn");
extern void sym_R_MakeSpans(void) __asm__("R_MakeSpans");
extern void sym_W_CacheLumpNum(void) __asm__("W_CacheLumpNum");
extern void sym_W_ReleaseLumpNum(void) __asm__("W_ReleaseLumpNum");
extern void sym_uidiv(void) __asm__("__aeabi_uidiv");
extern void sym_R_StoreWallRange(void) __asm__("R_StoreWallRange");
extern void sym_R_MapPlane(void) __asm__("R_MapPlane");
extern void sym_R_DrawPlanes(void) __asm__("R_DrawPlanes");
extern void sym_R_RenderSegLoop(void) __asm__("R_RenderSegLoop");
extern void sym_R_MapPlane(void) __asm__("R_MapPlane");

/* Move a Thumb function into SRAM and redirect every far call inside it.
 *
 * `calls` lists each `bl` in the function by byte offset plus the callee it must
 * decode to.  Every entry is verified before patching: a mismatch (e.g. the
 * function was rebuilt and an offset moved) aborts the whole move, so the port
 * silently keeps that function in PSRAM rather than running broken code. */
/* Sum of the moved function's bytes in SRAM: if anything clobbers the copy
 * between installation and execution, this changes. */
/* Redirect a function's entry to its SRAM copy at runtime: ldr r3,[pc,#0] ;
 * bx r3 ; .word dst|1.  Used to switch R_RenderSegLoop over only after the
 * engine is up (booting straight into the copy hangs before the main loop). */

/* Post-mortem trace: the USB text channel dies with the crash, so progress is
 * recorded in free PSRAM instead (just below the zone) and read back
 * through the payload afterwards.
 *   [0] DG_Init stage   [1] frames drawn   [2] key polls
 *   [3] doomgeneric_Create returned (LOOP) [4] last stage byte
 */
/* 0x1036E000: the 10 KiB gap between __image_end (0x1036D6F4) and the zone,
 * which now starts at 0x10370000. It used to be 0x103D0000, which is inside the
 * zone after the layout change. */
#define TRACE ((volatile uint32_t *)0x103F2FE0u)
#define TRACE_STAGE(v) (TRACE[0] = (v))

static void dbg_ch(char c) { ((int (*)(int, int))0xFFF05857u)(c, 1); }
static void dbg_str(const char *s) { while (*s) dbg_ch(*s++); }

static void dbg_num(uint32_t v)
{
	char b[11];
	int i = 0;
	if (!v) { dbg_ch('0'); return; }
	while (v && i < 10) { b[i++] = (char)('0' + v % 10u); v /= 10u; }
	while (i--) dbg_ch(b[i]);
}

/* Performance counters (OSTIM ticks, 32768 Hz). */
static uint32_t perf_draw, perf_frames, perf_tick, perf_ticks;

/* keeps the clock-probe loops from being optimised away */
static volatile uint32_t clk_sink;

/* Identical loop run first from PSRAM (where the image lives) and then from a
 * copy in internal SRAM, to separate "slow core clock" from "slow instruction
 * fetch from PSRAM".  Must stay position independent (no literal pool, only
 * relative branches): verified from the disassembly before flashing. */
__attribute__((noinline))
static uint32_t sram_loop(uint32_t n)
{
	uint32_t i, a = 1;

	for (i = 0; i < n; i++) {
		a = (a << 1) ^ (a >> 31);
		a += 3u;
	}
	return a;
}

/* 0x70009800 is the hot-load slot: notes/LIVE-CHANNEL.md proves it is writable
 * AND executable (payload_hot.bin ran there, __image_end 0x7000AD68).  0x7000A000
 * was never verified -- the RAM map jumps from 0x70009000 to 0x7000a800 -- and
 * executing there crashed the boot. */
#define SRAM_COPY_ADDR 0x70009800u
#define SRAM_COPY_LEN  256u

static inline void st_cmd(uint8_t c) { R16(LCDIF_BASE + 0x0F80u) = c; }
static inline void st_dat(uint8_t d) { *(volatile uint8_t *)(LCDIF_BASE + 0x0F90u) = d; }

static void w32m(uint32_t a, uint32_t v, uint32_t m)
{
	R32(a) = (R32(a) & ~m) | (v & m);
}

static void pin_mode(unsigned pin, unsigned mode)
{
	uint32_t a = 0xA0020C00u + (pin >> 3) * 0x10u;
	unsigned s = (pin & 7) * 4;
	w32m(a, mode << s, 0xFu << s);
}

static void spin(uint32_t n) { volatile uint32_t i; for (i = 0; i < n; i++) ; }

static uint32_t dwait(unsigned ms)
{
	uint32_t t0 = OSTIM, guard = 0, want = ms * 33u;
	while ((OSTIM - t0) < want) { if (++guard > 30000000u) break; }
	return OSTIM - t0;
}

static void pll_init(void)
{
	R16(0xA0170048) = 0x0000;
	R16(0xA017004C) = 0x0000;
	R16(0xA0170700) = 0x0000;
	spin(2000);
	R16(0xA0170140) |= 0x0001;
	R16(0xA0170100) = 0x1400;
	R16(0xA0170104) = 0x0000;
	R16(0xA0170640) = 0x0001;
	R16(0xA0170100) |= 0x0001;
	spin(60000);
	R16(0xA0170050) &= ~0x0004;
	R32(0xA001011C) = 0xD000;
	R32(0xA0010108) = 0x8008;
	spin(4000);
	R32(0xA0010108) = 0xB620;
	spin(60000);
}

static const uint8_t init_tbl[] = {
	0xB4,  1, 0x80,
	0xB7,  7, 0xFF,0x44,0x04,0x44,0x04,0x02,0x04,
	0xBA,  3, 0x33,0x0B,0x20,
	0xBB,  3, 0x56,0x66,0x33,
	0xCD,  3, 0x26,0x26,0x00,
	0xE8,  5, 0x11,0x11,0x33,0x33,0x55,
	0xE9,  9, 0x40,0x84,0x65,0x70,0xC0,0x00,0xFF,0x33,0x88,
	0xEA,  7, 0x02,0x22,0x18,0x82,0x04,0x00,0x00,
	0xF2,  2, 0x00,0x00,
	0xE4, 15, 0x00,0x03,0x06,0x00,0x0D,0x03,0x25,
		  0x46,0x3C,0x04,0x0D,0x0B,0x21,0x26,0x00,
	0xE5, 15, 0x00,0x00,0x07,0x01,0x0D,0x00,0x25,
		  0x46,0x3C,0x05,0x0E,0x0B,0x21,0x26,0x00,
	0x35,  1, 0x00,
	0x44,  2, 0x00,0x8F,
	0x3A,  1, 0x55,
	0x00
};

void DG_Init(void)
{
	TRACE_STAGE(1);
	dbg_str("I\n");
	const uint8_t *q = init_tbl;
	unsigned i;

	R32(0xA0030000u) = 0x2200u;		/* watchdog off */
	R32(0xA0010320u) = 0x0081u;		/* LCD + SLCD clock gates */
	R32(0xA0700C00u) |= 0x0001u;		/* backlight */
	R32(0xA0700C10u) = (R32(0xA0700C10u) & ~0x7Fu) | 0x79u;
	for (i = 45; i <= 49; i++)
		pin_mode(i, 1);
	dbg_str("1\n");

	/* The payload's lcd_init() already ran pll_init() and set the LCD clock
	 * (MPLL/4). Do NOT repeat it here: the Doom image executes FROM PSRAM, and
	 * resetting MPLL glitches the external-memory clock under the running fetch.
	 * Measured 2026-11-28: a re-init hung right after marker "1". */
	/* CPU clock probe: time a tight loop against the 32.768 kHz OSTIM.  The
	 * Thumb-1 body below is add/add/add/cmp/branch -- 5 cycles on
	 * ARM7TDMI (3-stage pipeline, no cache).  Rough, but it separates 26 /
	 * 104 / 208 / 260 MHz immediately. */
	{
		/* A Thumb function pointer carries bit 0 set (AAPCS); masking it off
		 * is essential here, otherwise the copy starts one byte into the
		 * instruction stream and the SRAM copy is garbage. */
		const uint8_t *src =
			(const uint8_t *)((uintptr_t)(void *)sram_loop & ~(uintptr_t)1u);
		uint8_t *dst = (uint8_t *)SRAM_COPY_ADDR;
		uint32_t t0, dt_psram, dt_sram, k;

		/* 1. the same loop as it normally runs: fetched from PSRAM */
		dbg_str("CLKp ");
		t0 = OSTIM;
		clk_sink = sram_loop(200000u);
		dt_psram = OSTIM - t0;

		/* 2. copy its bytes into internal SRAM and run it there.
		 * The copy target stays even, but the *call* address must have bit 0
		 * set: this is Thumb code, and `bx` to an even address switches the
		 * CPU to ARM state and executes the bytes as ARM -> fault. */
		dbg_str("CLKc\n");
		for (k = 0; k < SRAM_COPY_LEN; k++)
			dst[k] = src[k];
		(void)*(volatile uint32_t *)dst;	/* make the copy visible */
		/* Verify the copy before jumping into it: executing a half-written
		 * or unlanded copy faults the CPU with no way back (two boots were
		 * lost that way).  If the bytes do not match, skip the call. */
		{
			uint32_t bad = 0;

			for (k = 0; k < 24; k++)
				if (dst[k] != src[k])
					bad++;
			if (bad) {
				dbg_str("CLKcopyFAIL ");
				dbg_num(bad);
				dbg_str("\n");
				dt_sram = 0;
				goto clk_done;
			}
		}
		dbg_str("CLKs\n");
		t0 = OSTIM;
		clk_sink = ((uint32_t (*)(uint32_t))(SRAM_COPY_ADDR | 1u))(200000u);
		dt_sram = OSTIM - t0;
		dbg_str("CLKd ");
	clk_done:
		(void)dst;

		/* Publish the blit loop into internal SRAM (42x faster instruction
		 * fetch).  Verified after the copy; falls back to PSRAM otherwise. */
		if (USE_SRAM_BLIT) {
			const uint8_t *bsrc = (const uint8_t *)
				((uintptr_t)(void *)blit_row & ~(uintptr_t)1u);
			uint8_t *bdst = (uint8_t *)SRAM_CODE;
			uint32_t k, bad = 0;

			for (k = 0; k < SRAM_CODE_LEN; k++)
				bdst[k] = bsrc[k];
			(void)*(volatile uint32_t *)bdst;
			for (k = 0; k < SRAM_CODE_LEN; k++)
				if (bdst[k] != bsrc[k])
					bad++;
			sram_blit_ok = (bad == 0);
			dbg_str(sram_blit_ok ? "BLITsram\n" : "BLITpsram\n");
		}
		{
			const uint8_t *msrc = (const uint8_t *)mus_get_mixer_code();
			uint8_t *mdst = (uint8_t *)SRAM_MIX;
			uint32_t k, bad = 0;

			for (k = 0; k < SRAM_MIX_LEN; k++)
				mdst[k] = msrc[k];
			(void)*(volatile uint32_t *)mdst;
			for (k = 0; k < SRAM_MIX_LEN; k++)
				if (mdst[k] != msrc[k])
					bad++;
			if (bad == 0)
				mus_set_sram_mixer((mus_mix_fn_t)(SRAM_MIX | 1u));
			dbg_str(bad == 0 ? "MIXsram\n" : "MIXpsram\n");
		}

		/* Renderer inner loops into SRAM. Sizes are the symbol sizes
		 * (literal pools are inside them, verified from the disassembly). */
		if (USE_SRAM_RENDERER) {
			uint32_t stub = SRAM_STUBS;
			/* the tier's 24 shared stubs occupy 0x700094D0..0x70009590,
			 * so the two drawers' stubs go after them */
			uint32_t dcstub = 0x70009F88u;
			uint32_t dstub = 0x70009F90u;
			int n;

/* an interior label in Thumb code: needs bit 0 set */
#define INTERIOR(sym, off) \
	((void *)(((uintptr_t)(sym) & ~(uintptr_t)1u) + (off) + 1u))


			/* R_MapPlane: with FixedMul inlined (m_fixed.h) its ONLY call
			 * is I_Error on the error path, i.e. no stub ever executes --
			 * the same shape as the drawers, which have always been safe.
			 * (Every configuration where a stub *did* execute lost USB
			 * input, which is why R_DrawPlanes/R_RenderSegLoop cannot move.) */



			extern void R_DrawColumnLow(void);
			extern void R_DrawSpanLow(void);
			/* one far call each, so the stub address never advances */
			int okc = sram_move_fn((void *)R_DrawColumnLow, 0x88u,
					       SRAM_DC, dcstub,
					       (void *)I_Error);
			int oks = sram_move_fn((void *)R_DrawSpanLow, 0xA4u,
					       SRAM_DS, dstub,
					       (void *)I_Error);

			dbg_str(okc ? "COLsram " : "COLpsram ");
			dbg_str(oks ? "SPANsram\n" : "SPANpsram\n");

			/* R_MapPlane is the per-span setup inside R_DrawPlanes, which the
			 * phase profile puts at 138 ms -- the largest single phase.  370 B
			 * into the slot the SEG move vacated.  Eight call sites: 6x FixedMul
			 * (one shared stub), I_Error (error path only), and one INDIRECT
			 * spanfunc call through `ldr r3,=ptr ; ldr r3,[r3] ; bl <bx r3>`,
			 * which needs the r3-passing stub. */
#undef FC
#undef LOG
		}

		dbg_str("CLK psram=");
		dbg_num(dt_psram);
		dbg_str(" sram=");
		dbg_num(dt_sram);
		dbg_str("\n");
	}
	TRACE_STAGE(2);
	dbg_str("2\n");

	R16(LCDIF_START) = 1; spin(2000);
	R16(LCDIF_START) = 0; spin(2000);
	R32(LCDIF_BASE + 0x04u) = 0;
	R16(LCDIF_RSTB) = 0;
	R32(LCDIF_BASE + 0x14u) = 0;
	R32(LCDIF_BASE + 0x240u) = 0;
	R32(LCDIF_WROICON) = 0;
	R32(LCDIF_BASE + 0x18u) &= ~0xC0u;
	R32(LCDIF_SIFT) = SIF_TIMING_VAL;
	R32(LCDIF_SIFCON) = 0x11004040u;	/* 8-bit */
	R16(LCDIF_START) = 1; spin(2000);
	R16(LCDIF_START) = 0; spin(2000);
	R32(LCDIF_WROICON) = 0x10u;
	R32(LCDIF_WROIOFS) = 0;
	R32(LCDIF_WROISIZE) = (240u | (240u << 16));
	TRACE_STAGE(3);
	dbg_str("3\n");

	/* panel reset over GPIO45 */
	pin_mode(45, 0);
	R32(0xA0020010u) |= (1u << 13);
	R32(0xA0020310u) &= ~(1u << 13);
	dwait(20);
	R32(0xA0020310u) |= (1u << 13);
	pin_mode(45, 1);
	R16(LCDIF_RSTB) = 1;
	dwait(150);
	dbg_str("4\n");

	while (q[0]) {
		unsigned cnt = q[1];
		st_cmd(q[0]);
		q += 2;
		while (cnt--)
			st_dat(*q++);
	}
	dbg_str("5\n");
	st_cmd(0x20);
	st_cmd(0x3A); st_dat(0x55);
	dwait(20);
	st_cmd(0x11); dwait(120);
	st_cmd(0x29); dwait(200);
	st_cmd(0x2A);
	st_dat(0); st_dat(0); st_dat(239 >> 8); st_dat(239 & 0xFF);
	TRACE_STAGE(4);
	dbg_str("i\n");
}

void DG_SetWindowTitle(const char *title) { (void)title; }

/* RGB565 lookup for the 256 palette entries, rebuilt per frame (256 entries is
 * nothing next to 57,600 pixels) so it follows I_SetPalette changes. */
static uint16_t pal565[256];

/* MEASURED (2026-11-28): the SIF data port pushes exactly ONE byte per store no
 * matter the access width -- packing two pixels into a 32-bit store filled only
 * the top quarter of the panel (28,800 stores = 28,800 bytes of a 115,200-byte
 * frame). So the store count is fixed at 240*240*2 and the only lever on the
 * blit is how long each byte takes, i.e. SIF_TIMING. */
#define ST_DAT(v)  st_dat((uint8_t)(v))

/* Scaling tables: panel x/y -> Doom source x/y (nearest neighbour, no per-pixel
 * arithmetic).  One pass converts 320x200 palette indices straight to RGB565 on
 * the panel -- the old code scaled into DG_ScreenBuffer (160x120, a buffer that
 * lives in PSRAM) and then scaled that again, so every frame paid ~19,200 PSRAM
 * writes plus the reads back.  Idea taken from fpdoom's lcd path, which also
 * converts straight into the destination. */
/* col_of[] is gone: the blit computes x + x/3 (see blit_row). */
static uint8_t  row_of[240];	/* 0..SCREENHEIGHT-1 (200 -> 8 bit is fine) */

static void usb_pump(void);	/* defined below DG_GetKey */



static int music_on;

/* Top up the 8 kHz DSP PCM ring at most once every ~25 ms (819 OSTIM ticks at
 * 32768 Hz). Called from DG_DrawFrame (start, mid-blit, end) and DG_GetTicksMs
 * (which NetUpdate calls 4x inside R_RenderPlayerView) so the 235 ms ring
 * never drains across a ~344 ms frame. */
static void mus_service(void)
{
	static uint32_t last_mus_pump;
	int i;

	if (!music_on)
		return;
	if ((uint32_t)(OSTIM - last_mus_pump) < 819u)
		return;
	last_mus_pump = OSTIM;
	for (i = 0; i < 32; i++)
		if (!mus_pump(0u))
			break;
}

void DG_DrawFrame(void)
{
	/* Music: D_E1M1 from the resident WAD, played through the 8 kHz PCM ring by
	 * the wavetable synth. The bank is uploaded to 0x10250000 by doom_load.py
	 * (it lives in the unused tail of the WAD window). */
	{
		static int music_started;

		if (!music_started) {
			int lump = W_CheckNumForName("D_E1M1");
			music_started = 1;
			if (lump >= 0) {
				const void *lump_p = W_CacheLumpNum(lump, PU_STATIC);
				uint32_t lump_len = (uint32_t)W_LumpLength(lump);
				dsp_audio_init();
				mus_set_bank((const void *)0x10250000u, 87388u);
				music_on = mus_start(lump_p, lump_len);
				dbg_str("music:");
				dbg_num((uint32_t)music_on);
				dbg_str("\n");
				mus_service();
			}
		} else {
			mus_service();
		}
	}

	int x, y;
	uint32_t t_draw = OSTIM;

	TRACE[1]++;
	TRACE[4] = 0;

	for (x = 0; x < 256; x++) {
		struct color c = colors[x];
		uint16_t v = (uint16_t)(((c.r >> 3) << 11) |
					((c.g >> 2) << 5) | (c.b >> 3));
		pal565[x] = (uint16_t)~v;	/* panel renders ~value */
	}

	st_cmd(0x2A);
	st_dat(0); st_dat(0); st_dat(239 >> 8); st_dat(239 & 0xFF);
	st_cmd(0x2B);
	st_dat(0); st_dat(0); st_dat(239 >> 8); st_dat(239 & 0xFF);
	st_cmd(0x2C);

	/* Tables for the SRAM blit are (re)published every frame: a one-time copy in
	 * main() is clobbered during panel bring-up, which showed up as a garbage
	 * band in the left third at every pacing value. */
	for (x = 0; x < 256; x++)
		((uint16_t *)SRAM_PAL)[x] = pal565[x];

	uint32_t last_pump = OSTIM - 33u;

	for (y = 0; y < 240; y++) {
		const uint8_t *row = I_VideoBuffer + row_of[y] * SCREENWIDTH;
		volatile uint8_t *dat = (volatile uint8_t *)(LCDIF_BASE + 0x0F90u);

		/* Keep input flowing during the blit, but no faster than ~1 ms: the
		 * BROM USB service cannot be hammered.  At a 42 ms frame the row loop
		 * hits every ~175 us, and servicing at that rate stopped the ring from
		 * accepting data at all (no bytes arrived -> dead input). */
		TRACE[4]++;
		if ((uint32_t)(OSTIM - last_pump) >= 33u) {
			last_pump = OSTIM;
			usb_pump();
			mus_service();
		}

		if (sram_blit_ok) {
			((void (*)(const uint8_t *, const uint16_t *,
				   volatile uint8_t *, int, int))
			 (SRAM_CODE | 1u))
				(row, (const uint16_t *)SRAM_PAL, dat, 240,
				 pace_tbl[pace_idx]);
		} else {
			blit_row(row, pal565, dat, 240, pace_tbl[pace_idx]);
		}
	}
	mus_service();
	perf_draw += OSTIM - t_draw;
	perf_frames++;
}

void DG_SleepMs(uint32_t ms)
{
	uint32_t t0 = OSTIM;
	while ((uint32_t)(OSTIM - t0) < ms * 33u)
		;
}

uint32_t DG_GetTicksMs(void)
{
	mus_service();
	return (uint32_t)(((uint64_t)OSTIM * 1000u) >> 15);
}

/* Keystrokes must survive the ~0.2 s blit: servicing the BROM USB ring drains
 * it into the hardware FIFO, which only holds a byte or two, so the bytes are
 * moved into this ring immediately and DG_GetKey pops from here. (Calling the
 * service alone during the blit swallowed the keystrokes entirely.) */
#define KEYRING 32
static uint8_t keyring[KEYRING];
static unsigned kr_head, kr_tail;

static int dbg_rx_shown;

static void usb_pump(void)
{
	((void (*)(void))0xFFF01795u)();	/* BROM USB service */
	while (USB_COUNT) {
		unsigned next = (kr_head + 1u) % KEYRING;

		if (next == kr_tail)		/* full: leave it in hardware */
			break;
		keyring[kr_head] = (uint8_t)((int (*)(void))0xFFF05843u)();
		rx_total++;
		if (dbg_rx < 40) {
			dbg_str("rx=");
			dbg_num((uint32_t)keyring[kr_head]);
			dbg_str(" ");
			dbg_rx++;
		}
		/* Dump the post-mortem trace through the USB pump: the pump still
		 * runs when the engine is stuck, so this is readable even from a hang.
		 *   s=DG_Init stage  f=frames  k=key polls  L=0xD00D once LOOP reached
		 *   b=blit rows drawn in the current frame (240 = a full frame)
		 */
		if ((rx_total & 31u) == 0) {
			dbg_str("\n[s=");
			dbg_num(TRACE[0]);
			dbg_str(" f=");
			dbg_num(TRACE[1]);
			dbg_str(" k=");
			dbg_num(TRACE[2]);
			dbg_str(" L=");
			dbg_num(TRACE[3]);
			dbg_str(" b=");
			dbg_num(TRACE[4]);
			dbg_str("]\n");
		}
		if (dbg_rx_shown < 24) {	/* diagnose a dead input path */
			dbg_str("rx=");
			dbg_num((uint32_t)keyring[kr_head]);
			dbg_str(" ");
			dbg_rx_shown++;
		}
		kr_head = next;
	}
}

static int usb_byte(void)
{
	if (kr_head == kr_tail)
		usb_pump();
	if (kr_head == kr_tail)
		return -1;
	{
		int b = keyring[kr_tail];

		kr_tail = (kr_tail + 1u) % KEYRING;
		return b;
	}
}

int DG_GetKey(int *pressed, unsigned char *key)
{
	static const struct { unsigned char in, out; } map[] = {
		{ 'w', KEY_UPARROW }, { 's', KEY_DOWNARROW },
		{ 'a', KEY_LEFTARROW }, { 'd', KEY_RIGHTARROW },
		{ 'f', KEY_FIRE }, { 'e', KEY_USE }, { 'r', KEY_RSHIFT },
	};
	extern void _exit(int);
	int b = usb_byte();
	unsigned i;

	TRACE[2]++;

	if (b < 0)
		return 0;


	/* First key press switches R_RenderSegLoop to its SRAM copy: the engine has
	 * booted and is rendering by then, so the switch happens on a live frame. */

	/* 'p' = cycle the blit pacing (diagnostic: find the fastest clean rate) */
	if ((b & 0x7F) == 'p') {
		pace_idx = (pace_idx + 1) % (int)(sizeof(pace_tbl) / sizeof(pace_tbl[0]));
		dbg_str("\npace=");
		dbg_num((uint32_t)pace_tbl[pace_idx]);
		dbg_str("\n");
		return 0;
	}

	/* 'x' = quit: _exit() jumps back to the resident payload at 0x70008000,
	 * which restores the command channel so the next image can be uploaded
	 * without a power cycle.  Doom's own loop never returns. */
	if ((b & 0x7F) == 'x') {
		if (music_on)
			dsp_pcm_close();
		dsp_audio_init();
		dbg_str("\nDOOM exit -> payload\n");
		_exit(0);
	}
	*pressed = (b & 0x80) ? 0 : 1;
	b &= 0x7F;
	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		if (b == map[i].in) {
			*key = map[i].out;
			return 1;
		}
	}
	if (b >= '1' && b <= '9') {		/* weapon slots */
		*key = (unsigned char)b;
		return 1;
	}
	return 0;
}

int main(void)
{
	static char *argv[] = { "doom", "-iwad", "MEMWAD", NULL };
	unsigned long ticks = 0;

	/* PSRAM is not zeroed by the loader; Doom's 244 KB of statics assume zero. */
	memset(__bss_start, 0, (size_t)(__bss_end - __bss_start));

	{
		int i;
		for (i = 0; i < 240; i++) {
			row_of[i] = (uint8_t)((i * SCREENHEIGHT) / 240);
		}
	}

	/* The upload can leave bytes in the BROM USB ring; a stray 0x78 ('x' =
	 * quit) exited the engine the instant it reached the main loop.  Drain the
	 * ring before the game starts. */
	usb_pump();
	kr_head = kr_tail = 0;

	dbg_str("DOOM\n");
	doomgeneric_Create(3, argv);
	TRACE[3] = 0xD00D;
	dbg_str("LOOP\n");
	for (;;) {
		uint32_t t_tick = OSTIM;

		doomgeneric_Tick();
		perf_tick += OSTIM - t_tick;
		perf_ticks++;
		if ((ticks % 60) == 0)
			dbg_ch('.');
		if ((++ticks % 32) == 0) {
			/* average ms per engine tick, per LCD frame, and frames/tick */
			dbg_str("\nS tick_ms=");
			dbg_num(((perf_tick / perf_ticks) * 1000u) >> 15);
			dbg_str(" draw_ms=");
			dbg_num(perf_frames
				? ((perf_draw / perf_frames) * 1000u) >> 15 : 0);
			dbg_str(" frames=");
			dbg_num(perf_frames);
			dbg_str(" state=");
			dbg_num((uint32_t)gamestate);
			dbg_str(" px=");
			dbg_num(players[0].mo ? (uint32_t)(players[0].mo->x >> 16) : 0xFFFFFFFFu);
			dbg_str(" py=");
			dbg_num(players[0].mo ? (uint32_t)(players[0].mo->y >> 16) : 0xFFFFFFFFu);
			dbg_str(" ang=");
			dbg_num(players[0].mo ? (uint32_t)(players[0].mo->angle >> 16) : 0);
			dbg_str(" ticks=");
			dbg_num(perf_ticks);
			dbg_str(" rx=");
			dbg_num(rx_total);
			dbg_str("\n");
			perf_draw = perf_frames = perf_tick = perf_ticks = 0;
		}
	}
}
