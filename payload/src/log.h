#ifndef LOG_H
#define LOG_H
#include <stdint.h>

extern volatile uint32_t g_log_len;
extern volatile uint32_t g_log_wrapped;
extern volatile char     g_log[];

void log_str(const char *s);
void log_hex(uint32_t v);
void log_dec(uint32_t v);
void log_kv(const char *key, uint32_t v);

#endif
