/* Tiny RAM log for the BROM payload. Host reads it with read32 via mtk_dump. */
#include <stdint.h>

/* Overridable: the two hot slots are 0x1800 apart, and a 2 KiB log buffer can be
 * most of the difference between fitting in a slot and not. */
/* The resident image has a hard 10 KiB window (simple.ld).  At 2 KiB the ring
 * pushed the image 356 bytes past it; 1 KiB still holds ~20 lines of the debug
 * log, which is what the log channel is read in.  Override with -DLOG_BUF_SIZE. */
#ifndef LOG_BUF_SIZE
#define LOG_BUF_SIZE 256
#endif

/* Keep these first in .bss so their addresses are stable and easy to find. */
volatile uint32_t g_log_len = 0;
volatile uint32_t g_log_wrapped = 0;
volatile char     g_log[LOG_BUF_SIZE];

static void log_putc(char c)
{
	uint32_t n = g_log_len;
	if (n >= LOG_BUF_SIZE) { g_log_wrapped = 1; n = 0; }
	g_log[n] = c;
	g_log_len = n + 1;
}

void log_str(const char *s)
{
	while (*s) log_putc(*s++);
}

void log_hex(uint32_t v)
{
	static const char hx[] = "0123456789abcdef";
	int i;
	log_str("0x");
	for (i = 28; i >= 0; i -= 4) log_putc(hx[(v >> i) & 0xF]);
}

void log_dec(uint32_t v)
{
	char tmp[11];
	int i = 0;
	if (!v) { log_putc('0'); return; }
	while (v && i < 10) { tmp[i++] = '0' + (v % 10); v /= 10; }
	while (i--) log_putc(tmp[i]);
}

void log_kv(const char *key, uint32_t v)
{
	log_str(key);
	log_str("=");
	log_hex(v);
	log_putc('\n');
}
