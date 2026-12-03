#include <stdint.h>
#include <stddef.h>

typedef struct {
	int (*set_baud)(unsigned baud);
	int unknown[3];
	uint32_t (*get_timer)(void);
	int (*check_timer)(uint32_t start, int delay);
	uint32_t (*timer_to_us)(uint32_t timer);
	uint32_t (*us_to_timer)(uint32_t delay_us);
	uint32_t (*timer_to_ms)(uint32_t timer);
	uint32_t (*ms_to_timer)(uint32_t delay_ms);
	uint32_t (*usleep)(uint32_t delay_us);
	uint32_t (*msleep)(uint32_t delay_ms);
} timer_t;

typedef struct {
	int unknown[4];
	int (*recv8)(void);
	int (*send8)(int val, int /* 1 */);
	int (*recv16)(void);
	int (*send16)(int val, int /* 1 */);
	int (*recv32)(void);
	int (*send32)(int val, int /* 1 */);
	int (*recv_buf)(void *buf, int size, int with_checksum);
	int (*send_buf)(void *buf, int size, int unused /* 0 */);
} usbio_t;

enum {
	CMD_LEGACY_WRITE       = 0xa1,
	CMD_LEGACY_READ        = 0xa2,

	CMD_READ16             = 0xd0,
	CMD_READ32             = 0xd1,
	CMD_WRITE16            = 0xd2,
	CMD_WRITE16_NO_ECHO    = 0xd3,
	CMD_WRITE32            = 0xd4,
	CMD_JUMP_DA            = 0xd5,
	CMD_SEND_DA            = 0xd7,
	CMD_LCD_READ           = 0x5a,
	CMD_DSP_INIT           = 0x57,
	CMD_WHOAMI             = 0x58,
	CMD_DSP_PCM            = 0x60,
	CMD_DSP_MUS            = 0x62,
	CMD_DSP_MUS_BANK       = 0x63,
	CMD_DSP_AUDIO_TEST     = 0x64
};

/* Linker-provided: the address this image was built to run at.
 * 0x70008000 = slot A (resident after a BROM load), 0x70009600 = slot B (hot).
 * hot_reload.sh asks for it so it never uploads over the running image. */
extern char __image_start[] __attribute__((visibility("hidden")));

enum {
	FLAG_32BIT = 1,
	FLAG_LEGACY = 2,
	FLAG_NOECHO = 4
};

static void cmd_read(usbio_t *io, int flags) {
	uint32_t addr, size, i;

	addr = io->recv32(); io->send32(addr, 1);
	size = io->recv32(); io->send32(size, 1);

	if (!(flags & FLAG_LEGACY)) io->send16(0, 1);

	if (flags & FLAG_32BIT)
		for (i = 0; i < size; i++)
			io->send32(((uint32_t*)addr)[i], 1);
	else
		for (i = 0; i < size; i++)
			io->send16(((uint16_t*)addr)[i], 1);

	if (!(flags & FLAG_LEGACY)) io->send16(0, 1);
}

/* Read bytes back from the PANEL (not RAM).
 *
 * Why this has to live in the payload: the ILI9340X answers an identification
 * command (04h RDIDIF, DAh RDID1, D5h RDID4 ...) with several bytes on the same
 * serial data register the pixels go to (0xA0450F90), one byte per read.  A
 * host-side `payload_cli read32` of that register returns a sliding window
 * (`0004_00f1`, `0400_f100`, ...) and never yields byte 2 or 3, so a 3-byte IC
 * name like D5h's `00 93 40` cannot be fetched from outside.  Clocking the reads
 * here, with the payload running, keeps the sequence contiguous.
 *
 * Protocol: recv8 panel command -> echo; recv8 count -> echo; then `count` data
 * bytes, one send8 each.  Delay between reads: the panel needs a little time to
 * put the next byte in the register. */
static void cmd_lcd_read(usbio_t *io) {
	unsigned lcdcmd = io->recv8();
	unsigned n, i;

	io->send8(lcdcmd, 1);
	n = io->recv8();
	io->send8(n, 1);

	*(volatile uint16_t *)0xA0450F80u = lcdcmd;	/* command FIFO */
	for (i = 0; i < n; i++) {
		volatile unsigned d;
		uint8_t b;

		for (d = 0; d < 4000u; d++)
			;
		b = *(volatile uint8_t *)0xA0450F90u;	/* data FIFO */
		io->send8(b, 1);
	}
}

static void cmd_write(usbio_t *io, int flags) {
	uint32_t addr, size, i;

	addr = io->recv32(); io->send32(addr, 1);
	size = io->recv32(); io->send32(size, 1);

	if (!(flags & FLAG_LEGACY)) io->send16(1, 1);

	if (flags & FLAG_32BIT)
		for (i = 0; i < size; i++) {
			uint32_t val = io->recv32();
			io->send32(val, 1);
			((uint32_t*)addr)[i] = val;
		}
	else
		for (i = 0; i < size; i++) {
			uint32_t val = io->recv16();
			if (!(flags & FLAG_NOECHO))
				io->send16(val, 1);
			((uint16_t*)addr)[i] = val;
		}

	if (!(flags & FLAG_LEGACY)) io->send16(1, 1);
}

/* Bounded receive: wait up to `ms` for a byte, servicing USB. Returns -1 on
 * timeout. The unbounded io->recv8() is what wedged the payload when a byte was
 * lost mid-transfer (2026-11-28): the host's tty buffer then filled and the
 * whole upload died. */
static int recv8_bounded(usbio_t *io, uint32_t ms)
{
	volatile uint32_t *count = (volatile uint32_t *)0x700048F0u;
	volatile uint32_t *ostim = (volatile uint32_t *)0xA0180104u;
	uint32_t t0 = *ostim;

	while (!*count) {
		((void (*)(void))0xFFF01795u)();
		if ((uint32_t)(*ostim - t0) > ms * 33u)
			return -1;
	}
	return io->recv8();
}

static void cmd_send_da(usbio_t *io) {
	uint32_t addr, size, sig_len, i, chk;

	addr = io->recv32(); io->send32(addr, 1);
	size = io->recv32(); io->send32(size, 1);
	sig_len = io->recv32(); io->send32(sig_len, 1);
	io->send16(0, 1);
	/* Receive the image OURSELVES, byte by byte.
	 *
	 * This used to be `io->recv_buf((void*)addr, size, 1)` -- a BROM function
	 * pointer. Measured 2026-11-28: sending any data after the header hung the
	 * payload ("sent d1 got nothing" on the next command), i.e. BROM's
	 * recv_buf does not work when called from payload context. `recv8` is the
	 * call the command loop itself uses, and that demonstrably works, so the
	 * transfer is done here instead.
	 *
	 * Size is sanity-checked: a corrupt header must not scribble over RAM. */
	if (size == 0 || size > 0x8000) {
		io->send16(0xFFFF, 1);
		return;
	}
	{
		uint8_t *p = (uint8_t *)addr;
		int b;
		for (i = 0; i < size; i++) {
			b = recv8_bounded(io, 250);
			if (b < 0) {
				/* Drain stale bytes so the retry starts clean. */
				while (*(volatile uint32_t *)0x700048F0u)
					(void)io->recv8();
				io->send16(0xFFFF, 1);
				return;
			}
			p[i] = (uint8_t)b;
		}
	}
	(void)chk;
	io->send16(0, 1);
}

static void cmd_jump_da(usbio_t *io) {
	uint32_t addr;
	addr = io->recv32(); io->send32(addr, 1);
	io->send16(0, 1);
	((void(*)(void*))addr)(io);
}

/* hello-world buffer: written at runtime, read back over USB */
static volatile char g_hello[64];

/* pin mode: 4-bit nibble per pin, 8 pins per word at 0xA0020C00 */
/* MT6261 GPIO: DOUT set/clr at 0xA0020500 + port*0x10; pin = port*32 + bit */
#define MEM4(addr) *(volatile uint32_t*)(addr)

/* Keep the PMU powered from the BATTERY after the charger is removed.
 *
 * Measured 2026-11-28: a normal (MAUI) boot runs on battery, but a BROM/download
 * boot powers off the moment the cable is unplugged. BROM never asserts the
 * baseband power acknowledgement (BBWAKEUP); MAUI does. In RTC_BBPU bit 2
 * ("BBPU - controls the power of PMU") is the latch, and it only takes effect
 * when the RTC power keys hold the documented values:
 *
 *   A0710000  RTC_BBPU       KEY_BBPU[15:8]=0x43, BBPU(bit 2)=1 -> power on
 *   A0710050  RTC_POWERKEY1  = 0xA357
 *   A0710054  RTC_POWERKEY2  = 0x67D2
 *   A0710074  RTC_WRTGR      = 1  (commit the queued RTC write)
 *   A0710068  RTC_PROT       unlock 0x586A then 0x9136 once the keys match;
 *                            the interface is open while they do not match.
 *
 * MAUI's panel power-down path uses the same register with bit 2 CLEARED
 * (value 0x4308) -- which is why this matters and also why it is safe.
 *
 * Call it while the charger is still connected: the charger holds the system
 * during the sequence, and BBPU=1 then keeps it up on battery. Bounded waits
 * only (CBUSY with a guard), per the no-unbounded-loop rule.
 */
#ifdef PMU_HOLD
static void rtc_hold_power(void)
{
	volatile uint16_t *bbpu = (volatile uint16_t *)0xA0710000u;
	volatile uint16_t *wrtgr = (volatile uint16_t *)0xA0710074u;
	unsigned guard;

	*(volatile uint16_t *)0xA0710050u = 0xA357u;	/* POWERKEY1 */
	*(volatile uint16_t *)0xA0710054u = 0x67D2u;	/* POWERKEY2 */
	*wrtgr = 1;
	for (guard = 200000; guard && (*bbpu & 0x40u); guard--) ;

	/* Keys match now, so the RTC write interface is protected: unlock it. */
	*(volatile uint16_t *)0xA0710068u = 0x586Au;	/* PROT */
	*wrtgr = 1;
	for (guard = 200000; guard && (*bbpu & 0x40u); guard--) ;
	*(volatile uint16_t *)0xA0710068u = 0x9136u;	/* PROT */
	*wrtgr = 1;
	for (guard = 200000; guard && (*bbpu & 0x40u); guard--) ;

	*bbpu = 0x4304u;				/* KEY_BBPU=0x43, BBPU=1 */
	*wrtgr = 1;
	for (guard = 200000; guard && (*bbpu & 0x40u); guard--) ;
}
#endif /* PMU_HOLD */

#include "sfi.h"
#include "log.h"
#include "dsp_audio.h"
#ifdef DSP_MUS_SYNTH
#include "mus_synth.h"
#endif

static inline uint32_t comm_check(volatile uint32_t *addr) {
	uint32_t a0 = addr[0], a1 = addr[1];
	// a0 = timer, a1 = usbio
	if ((a0 >> 16) == 0xfff0)
	if (a1 - a0 == sizeof(timer_t) && (uint32_t)addr - a1 == sizeof(usbio_t))
		return (uint32_t)a1;
	return 0;
}

#define METHOD 1

#if METHOD == 1
/* TODO: better to have own USB code, so not depend on the BROM version */
static usbio_t *find_usbio(void) {
	volatile uint32_t *addr = (uint32_t*)0xfff00000;
	volatile uint32_t *end = addr + 0x10000 / 4;
	for (; addr < end; addr++) {
		uint32_t found = comm_check(addr);
		if (found)
			return (usbio_t*)found;
	}
	return NULL;
}
#elif METHOD == 2
// alternative way, how stable is it?
// arg4 = da_arg, arg5 = arg_size
static usbio_t *usbio_from_arg(uint32_t arg4, uint32_t arg5) {
	uint32_t *addr, a0, a1, i;
	do {
		if (arg4 < 0x8e4) break;
		addr = *(uint32_t**)(arg4 + 0x8e0);
		if (((uint32_t)addr >> 16) != 0xfff0) break;
		a0 = addr[0]; a1 = addr[1];
		if ((a0 >> 16) != 0xfff0) break;
		if ((a1 >> 16) != 0xfff0) break;
		for (i = 0; i < sizeof(timer_t); i += 4)
			if ((*(uint32_t*)(a0 + i) >> 16) != 0xfff0) return NULL;
		for (i = 0; i < sizeof(usbio_t); i += 4)
			if ((*(uint32_t*)(a1 + i) >> 16) != 0xfff0) return NULL;
		return (usbio_t*)a1;
	} while (0);
	return NULL;
}
#endif

uint32_t entry_main(uint32_t arg0, uint32_t arg1, uint32_t arg2, uint32_t arg3,
		uint32_t arg4, uint32_t arg5) {
	/* The PMU battery latch is OPT-IN (-DPMU_HOLD). It keeps the watch running
	 * after the cable is removed, but it also blocks the power-cycle/BROM
	 * procedure and left the watch unpowerable when the USB stack failed to
	 * re-enumerate after a replug. Off by default. */
#ifdef PMU_HOLD
	rtc_hold_power();
#endif
	log_kv("bbpu", (uint32_t)*(volatile uint16_t *)0xA0710000u);
#if METHOD == 1
	usbio_t *io = find_usbio();
#elif METHOD == 2
	usbio_t *io = usbio_from_arg(arg4, arg5);
#else
	usbio_t *io = ((usbio_t**)(arg4 + 0x8e0))[1];
#endif
	if (!io) for (;;);

	/* Capture the LCDIF/layer state BROM left behind BEFORE lcd_init() touches
	 * anything: this is MAUI's operating (engine) configuration if the block
	 * retains it, and is the reference the engine path needs. Only the clock
	 * gate is written (to make the block readable); no LCDIF register is
	 * modified. Read-only otherwise. */
	*(volatile uint32_t *)0xA0010320u = 0xFFFFFFFFu;
	{
		unsigned i;
		log_str("pre_lcdif\n");
		for (i = 0; i < 0xD0u; i += 4)
			log_kv("if", *(volatile uint32_t *)(0xA0450000u + i));
		for (i = 0; i < 0x30u; i += 4)
			log_kv("l0", *(volatile uint32_t *)(0xA04500B0u + i));
	}

	/* hello world: prove we are executing, by writing a string into SRAM */
	{
		const char *msg = "Hello, world! Running in MT6261 RAM.";
		int i;
		for (i = 0; msg[i] && i < 63; i++)
			g_hello[i] = msg[i];
		g_hello[i] = 0;
	}

	extern uint32_t ostim_read(void);

	/* clock init, then LCD power + panel init; report completion in the marker. */
	{
		void (*lcd_pmu_init)(void) = (void (*)(void))0x3D51u;
		extern void lcd_init(void);
		lcd_pmu_init();
		lcd_init();
		*(volatile unsigned *)(void *)g_hello = 0xCAFED00Du;
	}

	// io->send32(0x12345678, 1);
	// io->send32(arg4, 1);
	// io->send32(arg5, 1);

	// enable flash ROM
	// MEM4(0xa0510000) |= 2;


	{

		for (;;) {
			unsigned cmd;

			/* Non-blocking receive: service the USB controller, then take a
			 * command only if a whole OUT packet has been copied into the ring
			 * at 0x700048F0. See notes/LCD-WORKING.md, "Non-blocking USB --
			 * SOLVED". Between commands, tick the live clock once a second. */
			((void (*)(void))0xFFF01795u)();
			if (*(volatile uint32_t *)0x700048F0u) {
				cmd = io->recv8();
				io->send8(cmd, 1);
				switch (cmd) {
		case CMD_LEGACY_READ:
			cmd_read(io, FLAG_LEGACY);
			break;
		case CMD_READ16:
			cmd_read(io, 0);
			break;
		case CMD_READ32:
			cmd_read(io, FLAG_32BIT);
			break;

		case CMD_LEGACY_WRITE:
			cmd_write(io, FLAG_LEGACY);
			break;
		case CMD_WRITE16:
			cmd_write(io, 0);
			break;
		case CMD_WRITE16_NO_ECHO:
			cmd_write(io, FLAG_NOECHO);
			break;
		case CMD_WRITE32:
			cmd_write(io, FLAG_32BIT);
			break;

		case CMD_JUMP_DA:
			cmd_jump_da(io);
			break;
		case CMD_SEND_DA:
			cmd_send_da(io);
			break;

		case CMD_LCD_READ:
			cmd_lcd_read(io);
			break;

		case 0x55: // custom command
			cmd_custom_sfi(io);
			break;

		case CMD_DSP_INIT: {
			int ok = dsp_audio_init();
			io->send16((uint16_t)ok, 1);
			break;
		}

#ifdef DSP_PCM_TONE
		case CMD_DSP_PCM: {
			uint32_t saddr = io->recv32(); io->send32(saddr, 1);
			uint32_t n     = io->recv32(); io->send32(n, 1);
			uint16_t page  = (uint16_t)io->recv16();
			uint16_t mode  = (uint16_t)io->recv16();
			io->send16(page, 1);
			io->send16(mode, 1);
			dsp_pcm_set_page(page);
			dsp_pcm_set_mode(mode);
			int ok = dsp_pcm_play((const void *)saddr, n);
			io->send16((uint16_t)ok, 1);
			break;
		}
		case CMD_DSP_AUDIO_TEST: {
			int ok = dsp_play_audio_test();
			io->send16((uint16_t)ok, 1);
			break;
		}
#endif

#ifdef DSP_MUS_SYNTH
		case CMD_DSP_MUS: {
			uint32_t maddr = io->recv32(); io->send32(maddr, 1);
			uint32_t mlen  = io->recv32(); io->send32(mlen, 1);
			uint32_t ms    = io->recv32(); io->send32(ms, 1);
			int ok = mus_play_realtime((const void *)maddr, mlen, ms);
			io->send16((uint16_t)ok, 1);
			break;
		}

		case CMD_DSP_MUS_BANK: {
			uint32_t baddr = io->recv32(); io->send32(baddr, 1);
			uint32_t blen  = io->recv32(); io->send32(blen, 1);
			mus_set_bank((const void *)baddr, blen);
			io->send16(1u, 1);
			break;
		}
#endif

		case CMD_WHOAMI:
			/* Report the link address of THIS image so the host can pick
			 * the slot that is not executing before a hot reload. */
			io->send32((int)(uintptr_t)__image_start, 1);
			io->send16(0, 1);
			break;
				}
			}
		}
	}
}

