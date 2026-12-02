/* Doom-image stand-ins for the payload's log and delay, so dsp_audio.c (PCM
 * ring) and mus_synth.c can be linked into the game without pulling the whole
 * payload in. Nothing here prints: the game's own dbg_* goes to the USB ring. */
#include <stdint.h>

volatile char     g_log[1];
volatile uint32_t g_log_len;

void log_str(const char *s) { (void)s; }
void log_hex(uint32_t v) { (void)v; }
void log_dec(uint32_t v) { (void)v; }
void log_kv(const char *k, uint32_t v) { (void)k; (void)v; }

/* OSTIM at 32.768 kHz; the port's panel bring-up has the clock ungated by the
 * time anything calls this. */
#define OSTIM (*(volatile uint32_t *)0xA0180104u)
void lcdif_delay_ms(unsigned ms)
{
	uint32_t start = OSTIM;
	uint32_t ticks = ms * 33u;
	while ((uint32_t)(OSTIM - start) < ticks)
		;
}
