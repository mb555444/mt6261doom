#ifndef DSP_AUDIO_H
#define DSP_AUDIO_H

#include <stdint.h>

/* Initialize the MT6261 FD216 DSP, AFE, and speaker amplifier.
 * Returns 1 if the DSP answered its boot handshake (DSP_STATUS 0x5555), 0 on
 * timeout. Always bounded; safe to call even if the DSP does not respond. */
int dsp_audio_init(void);

/* Stream mono 8 kHz signed-16-bit samples through the DSP's PCM ring.
 * Returns 1 if the DSP accepted the open and the stream completed, 0 otherwise. */
int dsp_pcm_play(const void *samples, uint32_t n);

/* Non-blocking PCM ring API (used by real-time music synth). */
int dsp_pcm_open(void);
uint16_t dsp_pcm_avail(void);
uint32_t dsp_pcm_write(const int16_t *samples, uint32_t n);
void dsp_pcm_close(void);

/* DSP data-memory page used for the ring (MT6261 8k voice path uses page 5). */
void dsp_pcm_set_page(unsigned page);

/* Mode flags: 0x10 = raw word offsets (8 kHz voice path), 0x13 = 16 kHz voice path. */
void dsp_pcm_set_mode(unsigned mode);

/* Built-in 8 kHz PCM audio test: initializes DSP and plays Ode to Joy (public domain). */
int dsp_play_audio_test(void);

#endif /* DSP_AUDIO_H */
