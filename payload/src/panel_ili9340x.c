/* 240x240 SPI panel driver for the MT6261 watch (JH_Y36_JS6_ZX_61D module),
 * fitted with an **ILI9340X** controller.
 *
 * How that was settled: the module is dual-sourced and its firmware string lists
 * both parts ("..._ST7789VBOEILI9340X_..."), so the module name proves nothing.
 * The panel will not answer RDDID (0x04): our reads return 0xF1 and the earlier
 * bit-banged attempts in four framings returned 0x00 every time, while control
 * reads on the same port (RDDCOLMOD, RDDPM) work.  The discriminator is the init
 * sequence: this table matches the Spreadtrum ili9340 driver one-for-one, from
 * the stock routine that identifies the panel and prints "ILI9340XID:%x".
 *
 * What this does, in order:
 *   1. backlight on, pinmux the serial display pins, start the display PLL
 *   2. configure the serial display interface (8-bit, 3-wire style)
 *   3. hardware-reset the panel over GPIO45
 *   4. stream the init table, then display-on
 *   5. paint a colour-bar test pattern
 *
 * Every register value here comes from the hardware-verified bring-up sequence.
 */
#include <stdint.h>
#include "log.h"

/* ---- register map ------------------------------------------------------ */

#define R16(a)          (*(volatile uint16_t *)(a))
#define R32(a)          (*(volatile uint32_t *)(a))

#define LCDIF           0xA0450000u     /* display serial interface block */
#define LCDIF_START     (LCDIF + 0x000Cu)
#define LCDIF_RSTB      (LCDIF + 0x0010u)
#define LCDIF_SIFT      (LCDIF + 0x001Cu)   /* serial interface timing */
#define LCDIF_SIFCON    (LCDIF + 0x0028u)   /* serial interface config */
#define LCDIF_WROICON   (LCDIF + 0x0080u)   /* write-out engine */
#define LCDIF_WROIOFS   (LCDIF + 0x0084u)
#define LCDIF_WROISIZE  (LCDIF + 0x0090u)
#define LCDIF_SCMD      (LCDIF + 0x0F80u)   /* command FIFO */
#define LCDIF_SDATA     (LCDIF + 0x0F90u)   /* data FIFO */

#define OSTIM           (*(volatile uint32_t *)0xA0180104u)  /* 32.768 kHz */
#define OSTIM_PER_MS    33u

#define PINMUX_BASE     0xA0020C00u
#define GPIO_MODE_REG   (1u << 13)

#define PANEL_W         240
#define PANEL_H         240

/* ---- timing and pin helpers -------------------------------------------- */

uint32_t ostim_read(void) { return OSTIM; }

static void spin(uint32_t loops)
{
	volatile uint32_t i;

	for (i = 0; i < loops; i++)
		;
}

/* Busy-wait, bounded so a mis-set timer cannot hang start-up. */
static void delay_ms(unsigned ms)
{
	uint32_t start = OSTIM, guard = 0, want = ms * OSTIM_PER_MS;

	while ((OSTIM - start) < want)
		if (++guard > 30000000u)
			break;
}

/* One pinmux nibble per pin: mode 1 = peripheral, 0 = GPIO. */
static void pin_mux(unsigned pin, unsigned mode)
{
	uint32_t reg = PINMUX_BASE + (pin >> 3) * 0x10u;
	unsigned shift = (pin & 7) * 4;

	R32(reg) = (R32(reg) & ~(0xFu << shift)) | (mode << shift);
}

/* ---- serial display interface ------------------------------------------ */

static void sif_cmd(uint8_t cmd)  { *(volatile uint16_t *)LCDIF_SCMD = cmd; }
static void sif_data(uint8_t dat) { *(volatile uint8_t *)LCDIF_SDATA = dat; }

/* ---- display PLL -------------------------------------------------------- */

static void pll_setup(void)
{
	R16(0xA0170048) = 0x0000; R16(0xA017004C) = 0x0000; R16(0xA0170700) = 0x0000;
	spin(2000);
	R16(0xA0170140) |= 0x0001; R16(0xA0170100) = 0x1400; R16(0xA0170104) = 0x0000;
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

/* ---- start-up stages ---------------------------------------------------- */

static void backlight_on(void)
{
	R32(0xA0030000u) = 0x2200u;		/* watchdog off */
	R32(0xA0010320u) = 0x0081u;		/* LCD + SLCD clock gates */
	R32(0xA0700C00u) |= 0x0001u;		/* backlight enable */
	R32(0xA0700C10u) = (R32(0xA0700C10u) & ~0x7Fu) | 0x79u;	/* sink level */
}

static void pins_to_peripheral(void)
{
	unsigned pin;

	/* 45..48 = LSRSTB / LSCE_B0 / LSCK0 / LSDA0, 49 = LSA0DA0 (D/C).
	 * Pin 49 unmuxed was a long-standing fault: the panel then receives every
	 * byte as a command. */
	for (pin = 45; pin <= 49; pin++)
		pin_mux(pin, 1);
}

static void sif_setup(void)
{
	R16(LCDIF_START) = 1; spin(2000);
	R16(LCDIF_START) = 0; spin(2000);
	R32(LCDIF + 0x0004u) = 0;
	R16(LCDIF_RSTB) = 0;
	R32(LCDIF + 0x0014u) = 0;
	R32(LCDIF + 0x0240u) = 0;
	R32(LCDIF_WROICON) = 0;
	R32(LCDIF + 0x0018u) &= ~0xC0u;
	R32(LCDIF_SIFT) = 0x00007700u;
	R32(LCDIF_SIFCON) = 0x11004040u;	/* 8-bit serial */
	R16(LCDIF_START) = 1; spin(2000);
	R16(LCDIF_START) = 0; spin(2000);
	R32(LCDIF_WROICON) = 0x10u;
	R32(LCDIF_WROIOFS) = 0;
	R32(LCDIF_WROISIZE) = (PANEL_W | (PANEL_H << 16));
}

static void panel_reset(void)
{
	R32(0xA0010320u) = 0xFFFFFFFFu;		/* all clock gates on */
	delay_ms(20);

	pin_mux(45, 0);				/* RESX low over GPIO45 */
	R32(0xA0020010u) |= GPIO_MODE_REG;
	R32(0xA0020310u) &= ~GPIO_MODE_REG;
	delay_ms(30);
	R32(0xA0020310u) |= GPIO_MODE_REG;
	pin_mux(45, 1);
	R16(LCDIF_RSTB) = 1;
	delay_ms(150);
}

/* Panel init: {cmd, count, data...} records, terminated by a zero command. */
static const uint8_t init_table[] = {
	0xB4,1,0x80,  0xB7,7,0xFF,0x44,0x04,0x44,0x04,0x02,0x04,  0xBA,3,0x33,0x0B,0x20,
	0xBB,3,0x56,0x66,0x33,  0xCD,3,0x26,0x26,0x00,  0xE8,5,0x11,0x11,0x33,0x33,0x55,
	0xE9,9,0x40,0x84,0x65,0x70,0xC0,0x00,0xFF,0x33,0x88,
	0xEA,7,0x02,0x22,0x18,0x82,0x04,0x00,0x00,  0xF2,2,0x00,0x00,
	0xE4,15,0x00,0x03,0x06,0x00,0x0D,0x03,0x25,0x46,0x3C,0x04,0x0D,0x0B,0x21,0x26,0x00,
	0xE5,15,0x00,0x00,0x07,0x01,0x0D,0x00,0x25,0x46,0x3C,0x05,0x0E,0x0B,0x21,0x26,0x00,
	0x35,1,0x00,  0x44,2,0x00,0x8F,  0x3A,1,0x55,
	0x00
};

static void panel_upload_init_table(void)
{
	const uint8_t *rec = init_table;

	while (rec[0]) {
		unsigned count = rec[1];

		sif_cmd(rec[0]);
		rec += 2;
		while (count--)
			sif_data(*rec++);
	}
}

static void display_on(void)
{
	sif_cmd(0x20);				/* inversion off */
	sif_cmd(0x3A); sif_data(0x55);		/* 16-bit colour */
	delay_ms(20);
	sif_cmd(0x11); delay_ms(120);		/* sleep out */
	sif_cmd(0x29); delay_ms(200);		/* display on */
}

/* ---- test pattern ------------------------------------------------------- */

/* Eight vertical colour bars.  One window per band: streaming all 240 rows in a
 * single RAMWR pass has stalled the write-out engine before. */
static void draw_colour_bars(void)
{
	static const uint16_t bars[8] = {
		0xF800, 0x07E0, 0x001F, 0xFFE0, 0xF81F, 0x07FF, 0xFFFF, 0x0000
	};
	const unsigned band_width = PANEL_W / 8;
	unsigned band, x, y;

	for (band = 0; band < PANEL_W; band += band_width) {
		sif_cmd(0x2A);			/* column window */
		sif_data(band >> 8); sif_data(band & 0xFF);
		sif_data((band + band_width - 1) >> 8); sif_data((band + band_width - 1) & 0xFF);
		sif_cmd(0x2B);			/* row window */
		sif_data(0); sif_data(0);
		sif_data((PANEL_H - 1) >> 8); sif_data((PANEL_H - 1) & 0xFF);
		sif_cmd(0x2C);			/* memory write */
		for (y = 0; y < PANEL_H; y++)
			for (x = 0; x < band_width; x++) {
				uint16_t colour = bars[band / band_width];

				sif_data((uint8_t)(colour >> 8));
				sif_data((uint8_t)(colour & 0xFF));
			}
	}
	log_str("bars drawn\n");
}

/* ---- entry point -------------------------------------------------------- */

/* PANEL_INIT=0 builds a channel-only payload: it brings up the BROM command
 * channel but never touches the panel.  Used to tell "the panel bring-up kills
 * the payload" apart from "the payload is fine". */
#ifndef PANEL_INIT
#define PANEL_INIT 1
#endif

void lcd_init(void)
{
	log_str("lcd init\n");
#if PANEL_INIT
	backlight_on();
	pins_to_peripheral();

	pll_setup();
	R32(0xA001011Cu) = (R32(0xA001011Cu) & ~0x70u);	/* LCD clock = MPLL/4 */

	sif_setup();
	panel_reset();
	log_str("reset done\n");

	panel_upload_init_table();
	display_on();
	log_str("init done\n");

	draw_colour_bars();
#else
	log_str("panel init skipped\n");
#endif
}
