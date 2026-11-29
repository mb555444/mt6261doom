/* ILI9340X panel driver -- controller side only.
 *
 * This file speaks the panel's command set and nothing else.  Everything about
 * *how* bytes reach the glass (pinmux, display PLL, LCDIF serial block, panel
 * RESX wiring, backlight, timing base) lives behind lcdif.h, because those are
 * MT6261/board properties and the panel data sheet says nothing about them.
 *
 * Identification (measured 2026-11-29 through the live channel, see
 * local/tools/panel_status.py; data sheet = ILI_9340_X V101, 209 pp.):
 *
 *   - RDID1 (DAh) returns 0xE3, exactly the reset default the data sheet gives
 *     (8.2.38).  The 0xF1 that an earlier revision read as "the panel will not
 *     answer RDDID" is 04h's *dummy* parameter -- 8.2.3 says "X = Don't care".
 *   - RDDMADCTL (0Bh) = 0x00, RDDCOLMOD (0Ch) = 0x05 (DBI = 101 -> 16 bpp),
 *     RDDST (09h) = 0xC0, RDDPM (0Ah) = 0x9C.
 *   - The IC-model read (ID4) is unusable: ILI934x parts disagree on the opcode
 *     (DDh = Adafruit ILI9340, D3h = mikroSDK ILI9341, D5h = this data sheet)
 *     and all three answer 0xF8 here; the serial path also returns one byte per
 *     command, so a 3-byte model name could not be assembled anyway.
 *   - The family is settled by the vendor command set instead: E4h/E5h are
 *     PGAMCTRL/NGAMCTRL with 15 parameters each (8.3.17/8.3.18) and BAh is a
 *     three-parameter Power Control (8.3.8).  Plain ILI9340/ILI9341 use E0h/E1h
 *     for gamma and a different BAh, so this is the 9340X model.
 *
 * The init table below uses the data sheet's own reset-default values
 * throughout; an A/B test against the earlier Spreadtrum-derived table (vendor
 * extended set plus tuned power/gamma) produced an identical picture, so the
 * tuned values were cosmetic and have been dropped.
 */
#include <stdint.h>
#include "lcdif.h"
#include "log.h"

#define PANEL_W         240
#define PANEL_H         240
#define BAR_COUNT       8

/* MIPI DCS opcodes (data sheet chapter 8.2). */
#define CMD_INVOFF      0x20
#define CMD_SLPOUT      0x11
#define CMD_DISPON      0x29
#define CMD_CASET       0x2A
#define CMD_RASET       0x2B
#define CMD_RAMWR       0x2C

/* --- init table --------------------------------------------------------- */

/* {cmd, count, data...} records, terminated by a zero command.  Every value is
 * a documented reset default, so nothing here is a guess.
 *
 * If a different panel ever needs the vendor extended set, the values measured
 * on this one were:
 *   EF 03 80 02 | B7 FF 44 04 44 04 02 04 | CD 26 26 00 | E8 11 11 33 33 55
 *   E9 40 84 65 70 C0 00 FF 33 88 | EA 02 22 18 82 04 00 00 | F2 00 00
 *   BA 33 0B 20 | BB 56 66 | E4 00 03 06 00 0D 03 25 46 3C 04 0D 0B 21 26 00
 *   E5 00 00 07 01 0D 00 25 46 3C 05 0E 0B 21 26 00
 */
static const uint8_t init_table[] = {
	/* power and inversion, at their documented defaults */
	0xB4,1,0x80,			/* INVTR: DINVA = 00, column inversion (8.3.5) */
	0xBA,3,0x30,0x0B,0x20,		/* Power Control: VCOM 0.9 V, VRH, VDV (8.3.8) */
	0xBB,2,0x34,0x33,		/* Power Control 2: VGH/VGL, DDVDH/DDVDL (8.3.9).
					 * Two parameters only -- a third has no
					 * consumer in the data sheet. */

	/* gamma: 15 parameters each, at the documented defaults (8.3.17/8.3.18) */
	0xE4,15,0x00,0x05,0x12,0x09,0x17,0x08,0x40,0x55,0x50,0x04,0x0A,0x07,0x21,0x24,0x0D,
	0xE5,15,0x00,0x05,0x11,0x09,0x17,0x09,0x40,0x46,0x4E,0x08,0x0F,0x0C,0x21,0x25,0x0D,

	/* MIPI (chapter 8.2) */
	0x36,1,0x00,			/* MADCTL: no mirror/swap, RGB order (8.2.28) */
	0x3A,1,0x55,			/* 16 bits/pixel -- required, the reset default
					 * is 0x66 = 18 bpp (8.2.32) */
	0x35,1,0x00,			/* TE on, V-blank only (8.2.27); 44h unnecessary
					 * because STS = 0 is equivalent (8.2.33) */

	0x00
};

/* --- primitives --------------------------------------------------------- */

/* Address window + memory write.  CASET/RASET take exactly four parameters each
 * (SC/EC, SP/EP); a fifth byte desynchronises the command stream. */
static void lcd_window(unsigned x0, unsigned x1, unsigned y0, unsigned y1)
{
	lcdif_cmd(CMD_CASET);
	lcdif_data(x0 >> 8); lcdif_data(x0 & 0xFF);
	lcdif_data(x1 >> 8); lcdif_data(x1 & 0xFF);
	lcdif_cmd(CMD_RASET);
	lcdif_data(y0 >> 8); lcdif_data(y0 & 0xFF);
	lcdif_data(y1 >> 8); lcdif_data(y1 & 0xFF);
	lcdif_cmd(CMD_RAMWR);
}

/* Fill a rectangle with one colour (8.2.20-8.2.22).  The order pixels land in
 * the window follows MADCTL D7/D6/D5 (9.3); the init table sets 0x00, i.e.
 * left-to-right then top-to-bottom, which is the order written here. */
static void lcd_fill(unsigned x0, unsigned y0, unsigned x1, unsigned y1,
		     uint16_t colour)
{
	unsigned x, y;

	lcd_window(x0, x1, y0, y1);
	for (y = y0; y <= y1; y++)
		for (x = x0; x <= x1; x++) {
			lcdif_data(colour >> 8);
			lcdif_data(colour & 0xFF);
		}
}

/* --- controller bring-up ------------------------------------------------ */

static void panel_upload_init_table(void)
{
	const uint8_t *rec = init_table;

	while (rec[0]) {
		unsigned count = rec[1];

		lcdif_cmd(rec[0]);
		rec += 2;
		while (count--)
			lcdif_data(*rec++);
	}
}

/* After reset the controller is in Sleep In / Display Off (16.1), so Sleep Out
 * is what powers the display up and 12 requires 120 ms after it.  Inversion is
 * left off (8.2.15); the glass renders ~value regardless, which is why callers
 * invert pixel values (HANDOVER 4.1). */
static void panel_display_on(void)
{
	lcdif_cmd(CMD_INVOFF);
	lcdif_delay_ms(20);

	lcdif_cmd(CMD_SLPOUT);
	lcdif_delay_ms(120);			/* spec: 120 ms after Sleep Out (12) */

	lcdif_cmd(CMD_DISPON);
	lcdif_delay_ms(120);			/* >= 2 frames @60Hz */
}

/* --- test pattern ------------------------------------------------------- */

/* Eight vertical colour bars, one window per band: streaming all 240 rows in a
 * single RAMWR pass has stalled this write-out engine before. */
static void draw_colour_bars(void)
{
	static const uint16_t bars[BAR_COUNT] = {
		0xF800, 0x07E0, 0x001F, 0xFFE0, 0xF81F, 0x07FF, 0xFFFF, 0x0000
	};
	const unsigned band = PANEL_W / BAR_COUNT;
	unsigned i;

	for (i = 0; i < BAR_COUNT; i++)
		lcd_fill(i * band, 0, (i + 1) * band - 1, PANEL_H - 1, bars[i]);

	log_str("bars drawn\n");
}

/* --- entry point -------------------------------------------------------- */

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
	lcdif_backlight_on();
	lcdif_pins_init();
	lcdif_clock_init();
	lcdif_init();
	lcdif_set_window_size(PANEL_W, PANEL_H);
	lcdif_reset_panel();
	log_str("reset done\n");

	panel_upload_init_table();
	panel_display_on();
	log_str("init done\n");

	draw_colour_bars();
#else
	log_str("panel init skipped\n");
#endif
}
