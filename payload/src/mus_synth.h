#ifndef MUS_SYNTH_H
#define MUS_SYNTH_H

#include <stdint.h>

/* Optional: attach a WTB1 8 kHz wavetable bank in RAM/PSRAM (extracted by
 * tools/sf2_to_bank.py). Pass NULL/0 to revert to built-in 2-op FM. */
void mus_set_bank(const void *wtb_data, uint32_t wtb_len);

/* Play a Doom MUS lump from memory (`mus_data`, `mus_len` bytes) for up to
 * `duration_ms` milliseconds in real time via the 8 kHz DM page 5 PCM ring.
 * Returns 1 on success, 0 if the MUS header or PCM ring failed to open. */
int mus_play_realtime(const void *mus_data, uint32_t mus_len, uint32_t duration_ms);

/* Non-blocking form (for a game loop): mus_start() opens the ring, mus_pump()
 * renders what fits now (<= max_samples, 0 = whatever fits), mus_stop() closes.
 * At 8 kHz the ring holds 235 ms -- see local/notes/DOOM.md. */
int mus_start(const void *mus_data, uint32_t mus_len);
uint32_t mus_pump(uint32_t max_samples);
void mus_stop(void);

typedef void (*mus_mix_fn_t)(void *st, int16_t *out, uint32_t count,
			     const int8_t *sin_tbl, uint32_t sr);
const void *mus_get_mixer_code(void);
void mus_set_sram_mixer(mus_mix_fn_t fn);

#endif
