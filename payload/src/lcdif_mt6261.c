/* lcdif_mt6261.c -- MT6261 LCDIF / SLCD serial display interface.
 *
 * All register addresses and magic values in this file are properties of the
 * MT6261 SoC (or of this board's wiring), NOT of the panel controller.  They
 * were established by the earlier bring-up work and are documented in
 * local/HANDOVER.md; the ILI9340X data sheet says nothing about any of them.
 *
 * Implemented here: pinmux of pins 45..49, the display PLL, the LCD clock
 * divider, the serial-interface block, panel RESX over GPIO45, backlight
 * enable, and the OSTIM tick that all delays are based on.
 */
#include <stdint.h>
#include "lcdif.h"

/* ---- register map (MT6261) --------------------------------------------- */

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

#define PANEL_RESET_PIN 45              /* LSRSTB, driven as GPIO by lcdif_reset_panel */
#define PANEL_RESET_MS  30              /* panel spec: RESX low >= 10 us (13.1) */
#define PANEL_SETTLE_MS 120             /* panel spec: 120 ms after RESX high (13) */

/* ---- timing ------------------------------------------------------------- */

uint32_t ostim_read(void) { return OSTIM; }

/* Busy-wait, bounded so a mis-set timer cannot hang start-up. */
void lcdif_delay_ms(unsigned ms)
{
	uint32_t start = OSTIM, guard = 0, want = ms * OSTIM_PER_MS;

	while ((OSTIM - start) < want)
		if (++guard > 30000000u)
			break;
}

static void spin(uint32_t loops)
{
	volatile uint32_t i;

	for (i = 0; i < loops; i++)
		;
}

/* ---- pinmux ------------------------------------------------------------- */

/* One nibble per pin: mode 1 = peripheral function, 0 = GPIO. */
static void pin_mux(unsigned pin, unsigned mode)
{
	uint32_t reg = PINMUX_BASE + (pin >> 3) * 0x10u;
	unsigned shift = (pin & 7) * 4;

	R32(reg) = (R32(reg) & ~(0xFu << shift)) | (mode << shift);
}

void lcdif_pins_init(void)
{
	unsigned pin;

	/* 45..48 = LSRSTB / LSCE_B0 / LSCK0 / LSDA0, 49 = LSA0DA0 (D/C).
	 * Pin 49 unmuxed was a long-standing fault: the panel then receives every
	 * byte as a command. */
	for (pin = 45; pin <= 49; pin++)
		pin_mux(pin, 1);
}

/* ---- clocks ------------------------------------------------------------- */

/* Display PLL bring-up.  Values from the MT6261 bring-up work (HANDOVER 3). */
void lcdif_clock_init(void)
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

	R32(0xA001011Cu) = (R32(0xA001011Cu) & ~0x70u);	/* LCD clock = MPLL/4 */
}

void lcdif_backlight_on(void)
{
	R32(0xA0030000u) = 0x2200u;		/* watchdog off */
	R32(0xA0010320u) = 0x0081u;		/* LCD + SLCD clock gates */
	R32(0xA0700C00u) |= 0x0001u;		/* backlight enable */
	R32(0xA0700C10u) = (R32(0xA0700C10u) & ~0x7Fu) | 0x79u;	/* sink level */
}

/* ---- serial interface --------------------------------------------------- */

void lcdif_init(void)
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
}

/* The panel's window size is the panel's business, so the caller sets it. */
void lcdif_set_window_size(unsigned w, unsigned h)
{
	R32(LCDIF_WROISIZE) = (w | (h << 16));
}

void lcdif_cmd(uint8_t cmd)  { *(volatile uint16_t *)LCDIF_SCMD = cmd; }
void lcdif_data(uint8_t dat) { *(volatile uint8_t *)LCDIF_SDATA = dat; }

/* ---- panel reset -------------------------------------------------------- */

/* RESX is wired to a GPIO on this board, so the pulse is ours; the durations
 * are the panel's requirement (data sheet 13.1 / 13). */
void lcdif_reset_panel(void)
{
	R32(0xA0010320u) = 0xFFFFFFFFu;		/* all clock gates on */
	lcdif_delay_ms(20);

	pin_mux(PANEL_RESET_PIN, 0);		/* RESX low over GPIO */
	R32(0xA0020010u) |= GPIO_MODE_REG;
	R32(0xA0020310u) &= ~GPIO_MODE_REG;
	lcdif_delay_ms(PANEL_RESET_MS);
	R32(0xA0020310u) |= GPIO_MODE_REG;
	pin_mux(PANEL_RESET_PIN, 1);
	R16(LCDIF_RSTB) = 1;
	lcdif_delay_ms(PANEL_SETTLE_MS);
}
