/* lcdif.h -- display serial interface, SoC side (MT6261 LCDIF / SLCD).
 *
 * This is the boundary between "how this phone talks to a serial panel" and
 * "what a particular panel wants to hear".  Everything in here is specific to
 * the MT6261 and to nothing about the controller behind the glass:
 *
 *   - pinmux of the serial display pins (LSRSTB/LSCE_B0/LSCK0/LSDA0/LSA0DA0)
 *   - display PLL and the LCD clock divider
 *   - the LCDIF serial-interface block configuration
 *   - panel RESX (wired to a GPIO) and the reset timing the panel data sheet
 *     requires
 *   - backlight enable
 *   - the 32.768 kHz OSTIM tick used for delays
 *
 * A panel driver (payload/src/panel_*.c) uses only this header plus log_str().
 * None of these values come from the panel's data sheet -- the panel data sheet
 * describes the controller, not the host SoC.
 */
#ifndef LCDIF_H
#define LCDIF_H

#include <stdint.h>

/* Backlight on and the clock gates it needs.  Call before lcdif_pins_init(). */
void lcdif_backlight_on(void);

/* Pinmux pins 45..49 to the peripheral function.  Pin 49 must be included: it
 * is the panel's D/C line, and unmuxed every byte goes out as a command. */
void lcdif_pins_init(void);

/* Start the display PLL and select the LCD clock divider. */
void lcdif_clock_init(void);

/* Configure the LCDIF serial interface block (8-bit serial, no RGB interface).
 * Call before the first lcdif_cmd(). */
void lcdif_init(void);

/* Tell the write-out engine the panel's window size (the geometry is the
 * panel's business, so the caller passes it). */
void lcdif_set_window_size(unsigned w, unsigned h);

/* Pulse panel RESX low then high, then wait out the controller's reset time.
 * The pulse/relax durations are the panel's requirement, the wiring is ours. */
void lcdif_reset_panel(void);

/* Write one command byte / one data byte to the panel. */
void lcdif_cmd(uint8_t cmd);
void lcdif_data(uint8_t data);

/* Bounded delay on the OSTIM tick (32.768 kHz), safe against a mis-set timer. */
void lcdif_delay_ms(unsigned ms);

/* Raw OSTIM counter (32.768 kHz).  entry.c uses it for its own timing. */
uint32_t ostim_read(void);

#endif /* LCDIF_H */
