#include "mus_synth.h"
#include "dsp_audio.h"
#include "lcdif.h"

#define MUS_SAMPLE_RATE  8000u
#define MUS_TICK_RATE    140u
#define MUS_MAX_VOICES   4u
#define MUS_CHANNELS     16u
#define MUS_PERC_CHAN    15u

enum {
	INST_DIST_GTR = 0,
	INST_OVER_GTR = 1,
	INST_BASS     = 2,
	INST_BRASS    = 3,
	INST_PAD      = 4,
	INST_DRUM_KICK  = 5,
	INST_DRUM_SNARE = 6,
	INST_DRUM_HAT   = 7,
	INST_DRUM_TOM   = 8,
	INST_WTB_SAMPLE = 9
};

typedef struct {
	uint8_t  magic[4];
	uint32_t num_zones;
	uint32_t sample_rate;
	uint32_t reserved;
} wtb_hdr_t;

typedef struct {
	uint8_t  bank;
	uint8_t  prog;
	uint8_t  key_lo;
	uint8_t  key_hi;
	uint8_t  root_key;
	uint8_t  sample_mode;
	int8_t   fine_tune;
	uint8_t  pad;
	uint32_t data_off;
	uint32_t sample_len;
	uint32_t loop_start;
	uint32_t loop_end;
} wtb_zone_t;

static const uint8_t *wtb_base;
static uint32_t wtb_len_bytes;
static uint32_t wtb_num_zones;
static uint32_t wtb_sample_rate;
static const wtb_zone_t *wtb_zones;

void mus_set_bank(const void *wtb_data, uint32_t wtb_len)
{
	const uint8_t *p = (const uint8_t *)wtb_data;
	const wtb_hdr_t *h = (const wtb_hdr_t *)p;

	wtb_base = 0;
	wtb_len_bytes = 0;
	wtb_num_zones = 0;
	wtb_sample_rate = 0;
	wtb_zones = 0;

	if (!p || wtb_len < sizeof(wtb_hdr_t))
		return;
	if (h->magic[0] != 'W' || h->magic[1] != 'T' ||
	    h->magic[2] != 'B' || h->magic[3] != '1')
		return;
	if (sizeof(wtb_hdr_t) + h->num_zones * sizeof(wtb_zone_t) > wtb_len)
		return;

	wtb_base = p;
	wtb_len_bytes = wtb_len;
	wtb_num_zones = h->num_zones;
	wtb_sample_rate = (h->sample_rate == 16000u) ? 16000u : 8000u;
	wtb_zones = (const wtb_zone_t *)(p + sizeof(wtb_hdr_t));
}

static const wtb_zone_t *wtb_find_zone(uint8_t bank, uint8_t prog, uint8_t note)
{
	uint32_t i;
	if (!wtb_zones)
		return 0;
	for (i = 0; i < wtb_num_zones; i++) {
		const wtb_zone_t *z = &wtb_zones[i];
		if (z->bank == bank && z->prog == prog &&
		    note >= z->key_lo && note <= z->key_hi)
			return z;
	}
	return 0;
}

/* Q12 pitch ratio table: 4096 * 2^(s/12) for s = 0..11 */
static const uint16_t semitone_q12[12] = {
	4096, 4340, 4598, 4871, 5161, 5468, 5793, 6137, 6502, 6889, 7298, 7732
};

static uint32_t wtb_pitch_inc(uint8_t note, uint8_t root, int8_t tune, int8_t bend)
{
	int diff = (int)note - (int)root;
	int oct, semi;
	uint32_t inc;

	if (diff >= 0) {
		oct = diff / 12;
		semi = diff % 12;
		inc = (uint32_t)semitone_q12[semi] << oct;
	} else {
		oct = (-diff + 11) / 12;
		semi = diff + oct * 12;
		inc = (uint32_t)semitone_q12[semi] >> oct;
	}
	if (tune != 0) {
		int32_t td = ((int32_t)inc * (int32_t)tune) >> 11;
		inc = (uint32_t)((int32_t)inc + td);
	}
	if (bend != 0) {
		int32_t bd = ((int32_t)inc * (int32_t)bend) >> 10;
		inc = (uint32_t)((int32_t)inc + bd);
	}
	return inc ? inc : 1u;
}

/* 256-sample sine table (-127..127) for built-in 2-op FM fallback */
static int8_t sin256[256];
static uint8_t sin_ready;

static void init_sin256(void)
{
	unsigned i;
	if (sin_ready)
		return;
	for (i = 0; i < 256u; i++) {
		unsigned x = i & 127u;
		int32_t p = (int32_t)(x * (128u - x));
		int32_t s = (p * 127) >> 12;
		int32_t s2 = (s * s) / 127;
		int32_t val = (s * 3 + s2) >> 2;
		if (i >= 128u)
			val = -val;
		sin256[i] = (int8_t)val;
	}
	sin_ready = 1u;
}

static const uint16_t semitone_inc_oct0[12] = {
	67, 71, 75, 80, 84, 89, 95, 100, 106, 113, 119, 126
};

static uint32_t note_phase_inc(uint8_t note, int8_t bend)
{
	unsigned oct = note / 12u;
	unsigned semi = note % 12u;
	uint32_t inc = (uint32_t)semitone_inc_oct0[semi] << oct;
	if (bend != 0) {
		int32_t delta = ((int32_t)inc * (int32_t)bend) >> 10;
		inc = (uint32_t)((int32_t)inc + delta);
	}
	return inc;
}

static uint8_t gm_to_inst(uint8_t prog)
{
	if (prog == 30u || (prog >= 80u && prog <= 87u))
		return INST_DIST_GTR;
	if (prog >= 24u && prog <= 31u)
		return INST_OVER_GTR;
	if (prog >= 32u && prog <= 39u)
		return INST_BASS;
	if (prog >= 56u && prog <= 79u)
		return INST_BRASS;
	return INST_PAD;
}

typedef struct {
	uint8_t active;
	uint8_t releasing;
	uint8_t chan;
	uint8_t note;
	uint8_t inst;
	uint8_t vol;
	uint8_t mod_mult;
	uint8_t mod_fb;
	uint8_t mod_depth;
	uint8_t drive;
	uint16_t env;
	uint16_t mod_env;
	uint16_t decay;
	uint16_t mod_decay;
	uint32_t phase;
	uint32_t mod_phase;
	uint32_t inc;
	int16_t prev_mod;
	/* WTB sample fields */
	const int16_t *samples;
	const wtb_zone_t *zone;
} mus_voice_t;

typedef struct {
	const uint8_t *score;
	uint32_t score_len;
	uint32_t pos;
	uint32_t wait_ticks;
	uint32_t tick_acc;
	uint8_t chan_prog[MUS_CHANNELS];
	uint8_t chan_vol[MUS_CHANNELS];
	uint8_t chan_last_vol[MUS_CHANNELS];
	int8_t  chan_bend[MUS_CHANNELS];
	mus_voice_t v[MUS_MAX_VOICES];
	uint32_t lfsr;
	int16_t prev_noise;
	uint16_t sample_cnt;
} mus_state_t;

static void mus_note_off(mus_state_t *st, uint8_t chan, uint8_t note)
{
	unsigned i;
	for (i = 0; i < MUS_MAX_VOICES; i++) {
		if (st->v[i].active && st->v[i].chan == chan && st->v[i].note == note)
			st->v[i].releasing = 1u;
	}
}

static void mus_chan_off(mus_state_t *st, uint8_t chan)
{
	unsigned i;
	for (i = 0; i < MUS_MAX_VOICES; i++) {
		if (st->v[i].active && st->v[i].chan == chan)
			st->v[i].releasing = 1u;
	}
}

static void mus_note_on(mus_state_t *st, uint8_t chan, uint8_t note, uint8_t vol)
{
	unsigned i, slot = 0;
	uint16_t min_env = 0xFFFFu;
	mus_voice_t *v;
	const wtb_zone_t *z;

	for (i = 0; i < MUS_MAX_VOICES; i++) {
		if (!st->v[i].active) {
			slot = i;
			break;
		}
		if (st->v[i].env < min_env) {
			min_env = st->v[i].env;
			slot = i;
		}
	}

	v = &st->v[slot];
	v->active = 1u;
	v->releasing = 0u;
	v->chan = chan;
	v->note = note;
	v->vol = vol;
	v->env = 32768u;
	v->mod_env = 32768u;
	v->phase = 0u;
	v->mod_phase = 0u;
	v->prev_mod = 0;
	v->drive = 0u;
	v->mod_fb = 0u;
	v->mod_mult = 1u;
	v->mod_depth = 0u;
	v->samples = 0;
	v->zone = 0;

	z = wtb_find_zone((chan == MUS_PERC_CHAN) ? 128u : 0u,
			  (chan == MUS_PERC_CHAN) ? 0u : st->chan_prog[chan],
			  note);
	if (z && z->data_off + z->sample_len * 2u <= wtb_len_bytes && z->sample_len > 1u) {
		v->inst = INST_WTB_SAMPLE;
		v->zone = z;
		v->samples = (const int16_t *)(wtb_base + z->data_off);
		if (chan == MUS_PERC_CHAN) {
			v->inc = 4096u;
			v->decay = 0u;		/* drum plays full sample */
		} else {
			v->inc = wtb_pitch_inc(note, z->root_key, z->fine_tune,
					       st->chan_bend[chan]);
			v->decay = 40u;		/* gentle sustain decay */
		}
		return;
	}

	if (chan == MUS_PERC_CHAN) {
		if (note == 35u || note == 36u) {
			v->inst = INST_DRUM_KICK;
			v->inc = 1600u;
			v->decay = 2200u;
			v->mod_decay = 2600u;
		} else if (note == 38u || note == 40u) {
			v->inst = INST_DRUM_SNARE;
			v->inc = 1550u;
			v->decay = 1700u;
			v->mod_decay = 2200u;
		} else if (note == 42u || note == 44u) {
			v->inst = INST_DRUM_HAT;
			v->inc = 0u;
			v->decay = 4200u;
			v->mod_decay = 4200u;
		} else if (note == 46u || note == 49u || note == 51u || note == 57u) {
			v->inst = INST_DRUM_HAT;
			v->inc = 0u;
			v->decay = 1100u;
			v->mod_decay = 1100u;
		} else {
			v->inst = INST_DRUM_TOM;
			v->inc = 1450u;
			v->decay = 1600u;
			v->mod_decay = 2000u;
		}
	} else {
		v->inst = gm_to_inst(st->chan_prog[chan]);
		v->inc = note_phase_inc(note, st->chan_bend[chan]);
		if (v->inst == INST_DIST_GTR) {
			v->mod_mult = 1u;
			v->mod_fb = 2u;
			v->mod_depth = 160u;
			v->mod_decay = 350u;
			v->decay = 160u;
			v->drive = 1u;
		} else if (v->inst == INST_OVER_GTR) {
			v->mod_mult = 2u;
			v->mod_fb = 3u;
			v->mod_depth = 100u;
			v->mod_decay = 420u;
			v->decay = 180u;
		} else if (v->inst == INST_BASS) {
			v->mod_mult = 2u;
			v->mod_fb = 3u;
			v->mod_depth = 140u;
			v->mod_decay = 900u;
			v->decay = 240u;
		} else if (v->inst == INST_BRASS) {
			v->mod_mult = 1u;
			v->mod_fb = 3u;
			v->mod_depth = 110u;
			v->mod_decay = 200u;
			v->decay = 140u;
		} else {
			v->mod_mult = 2u;
			v->mod_fb = 0u;
			v->mod_depth = 70u;
			v->mod_decay = 280u;
			v->decay = 150u;
		}
	}
}

static void mus_step_tick(mus_state_t *st)
{
	if (st->wait_ticks > 0u) {
		st->wait_ticks--;
		return;
	}

	while (st->pos < st->score_len) {
		uint8_t ev = st->score[st->pos++];
		uint8_t last = ev & 0x80u;
		uint8_t type = (ev >> 4) & 0x07u;
		uint8_t chan = ev & 0x0Fu;

		if (type == 0u) {
			if (st->pos < st->score_len)
				mus_note_off(st, chan, st->score[st->pos++] & 0x7Fu);
		} else if (type == 1u) {
			if (st->pos < st->score_len) {
				uint8_t b = st->score[st->pos++];
				uint8_t note = b & 0x7Fu;
				uint8_t vol = st->chan_last_vol[chan];
				if ((b & 0x80u) && st->pos < st->score_len) {
					vol = st->score[st->pos++] & 0x7Fu;
					st->chan_last_vol[chan] = vol;
				}
				mus_note_on(st, chan, note, vol);
			}
		} else if (type == 2u) {
			if (st->pos < st->score_len) {
				int8_t bend = (int8_t)((int)st->score[st->pos++] - 128);
				unsigned i;
				st->chan_bend[chan] = bend;
				if (chan != MUS_PERC_CHAN) {
					for (i = 0; i < MUS_MAX_VOICES; i++) {
						mus_voice_t *v = &st->v[i];
						if (!v->active || v->chan != chan)
							continue;
						if (v->inst == INST_WTB_SAMPLE && v->zone)
							v->inc = wtb_pitch_inc(v->note, v->zone->root_key,
									       v->zone->fine_tune, bend);
						else
							v->inc = note_phase_inc(v->note, bend);
					}
				}
			}
		} else if (type == 3u) {
			if (st->pos < st->score_len) {
				uint8_t sys = st->score[st->pos++] & 0x7Fu;
				if (sys >= 10u && sys <= 14u)
					mus_chan_off(st, chan);
			}
		} else if (type == 4u) {
			if (st->pos + 1u < st->score_len) {
				uint8_t ctrl = st->score[st->pos++] & 0x7Fu;
				uint8_t val = st->score[st->pos++] & 0x7Fu;
				if (ctrl == 0u)
					st->chan_prog[chan] = val;
				else if (ctrl == 3u)
					st->chan_vol[chan] = val;
			}
		} else if (type == 6u) {
			st->pos = 0u;
			break;
		} else {
			st->pos = 0u;
			break;
		}

		if (last) {
			uint32_t delay = 0u;
			while (st->pos < st->score_len) {
				uint8_t b = st->score[st->pos++];
				delay = (delay << 7) | (uint32_t)(b & 0x7Fu);
				if (!(b & 0x80u))
					break;
			}
			if (delay > 0u) {
				st->wait_ticks = delay - 1u;
				break;
			}
		}
	}
	if (st->pos >= st->score_len)
		st->pos = 0u;
}

__attribute__((noinline, optimize("no-jump-tables")))
static void mus_mix_block(void *st_p, int16_t *out, uint32_t count,
			  const int8_t *sin_tbl, uint32_t sr)
{
	mus_state_t *st = (mus_state_t *)st_p;
	uint32_t n;
	uint32_t env_mask = (sr == 16000u) ? 63u : 31u;

	for (n = 0; n < count; n++) {
		int32_t mix = 0;
		unsigned i;
		uint8_t do_env = ((st->sample_cnt++ & env_mask) == 0u);
		int16_t noise, hp_noise;

		st->lfsr = (st->lfsr >> 1) ^ (-(int32_t)(st->lfsr & 1u) & 0xB400u);
		noise = (int16_t)((int32_t)(st->lfsr & 0xFFu) - 128);
		hp_noise = (int16_t)(noise - st->prev_noise);
		st->prev_noise = noise;

		for (i = 0; i < MUS_MAX_VOICES; i++) {
			mus_voice_t *v = &st->v[i];
			int32_t s = 0;
			uint32_t gain;

			if (!v->active)
				continue;

			if (do_env) {
				uint16_t step = v->releasing ? 2200u : v->decay;
				if (v->env <= step) {
					v->active = 0u;
					continue;
				}
				v->env = (uint16_t)(v->env - step);
				if (v->mod_env > v->mod_decay)
					v->mod_env = (uint16_t)(v->mod_env - v->mod_decay);
				else
					v->mod_env = 0u;

				if (v->inst == INST_DRUM_KICK && v->inc > 600u)
					v->inc -= 140u;
				else if (v->inst == INST_DRUM_TOM && v->inc > 480u)
					v->inc -= 75u;
			}

			gain = ((uint32_t)v->vol * (uint32_t)st->chan_vol[v->chan]) >> 7;
			gain = (gain * (uint32_t)(v->env >> 7)) >> 8;

			if (v->inst == INST_WTB_SAMPLE) {
				const wtb_zone_t *z = v->zone;
				uint32_t pos = v->phase >> 12;

				if (z->sample_mode && pos >= z->loop_end && z->loop_end > z->loop_start) {
					uint32_t llen = z->loop_end - z->loop_start;
					while (pos >= z->loop_end)
						pos -= llen;
					v->phase = (pos << 12) | (v->phase & 0xFFFu);
				} else if (!z->sample_mode && pos >= z->sample_len) {
					v->active = 0u;
					continue;
				}
				s = (int32_t)v->samples[pos];
				v->phase += v->inc;
				if (z->sample_mode && (v->phase >> 12) >= z->loop_end &&
				    z->loop_end > z->loop_start) {
					v->phase -= (z->loop_end - z->loop_start) << 12;
				} else if (!z->sample_mode && (v->phase >> 12) >= z->sample_len) {
					v->active = 0u;
				}
				mix += (s * (int32_t)gain) >> 9;
				continue;
			}

			if (v->inst <= INST_PAD) {
				int32_t fb = v->mod_fb ? ((int32_t)v->prev_mod >> v->mod_fb) : 0;
				uint32_t midx = ((v->mod_phase >> 8) + (uint32_t)fb) & 255u;
				int32_t mod = (int32_t)sin_tbl[midx];
				int32_t mscaled = (mod * (int32_t)v->mod_depth * (int32_t)(v->mod_env >> 8)) >> 13;
				uint32_t cidx = ((v->phase >> 8) + (uint32_t)mscaled) & 255u;

				v->prev_mod = (int16_t)mod;
				s = (int32_t)sin_tbl[cidx];
				if (v->drive) {
					s = (s * 5) >> 2;
					if (s > 110)
						s = 110 + ((s - 110) >> 2);
					else if (s < -110)
						s = -110 + ((s + 110) >> 2);
				}
				v->phase += v->inc;
				v->mod_phase += v->inc * v->mod_mult;
			} else if (v->inst == INST_DRUM_KICK || v->inst == INST_DRUM_TOM) {
				s = (int32_t)sin_tbl[(v->phase >> 8) & 255u];
				v->phase += v->inc;
			} else if (v->inst == INST_DRUM_SNARE) {
				int32_t body = (int32_t)sin_tbl[(v->phase >> 8) & 255u];
				s = ((body * (int32_t)(v->mod_env >> 8)) >> 7) + (noise >> 1);
				v->phase += v->inc;
			} else {
				s = hp_noise >> 1;
			}

			mix += (s * (int32_t)gain) >> 3;
		}

		if (mix > 32767)
			mix = 32767;
		else if (mix < -32768)
			mix = -32768;
		out[n] = (int16_t)mix;
	}
}

static mus_mix_fn_t g_sram_mixer;

const void *mus_get_mixer_code(void)
{
	return (const void *)((uintptr_t)mus_mix_block & ~(uintptr_t)1u);
}

void mus_set_sram_mixer(mus_mix_fn_t fn)
{
	g_sram_mixer = fn;
}

/* --- non-blocking player ---------------------------------------------------
 * The game loop cannot afford a blocking 30 s call, so the player is split:
 * mus_start() parses the MUS header and opens the ring, mus_pump() renders as
 * much as the ring will take right now, mus_stop() closes it. At 8 kHz the ring
 * holds 235 ms (DSP reports 0x758 words), so a caller that pumps once per frame
 * must expect a gap at ~3 fps -- see local/notes/DOOM.md.
 */
static mus_state_t g_st;
static uint32_t    g_sr;
static int         g_active;

int mus_start(const void *mus_data, uint32_t mus_len)
{
	const uint8_t *raw = (const uint8_t *)mus_data;
	uint16_t score_len, score_start;
	unsigned i;

	g_active = 0;
	if (!raw || mus_len < 16u)
		return 0;
	if (raw[0] != 'M' || raw[1] != 'U' || raw[2] != 'S' || raw[3] != 0x1Au)
		return 0;
	score_len   = (uint16_t)(raw[4] | ((uint16_t)raw[5] << 8));
	score_start = (uint16_t)(raw[6] | ((uint16_t)raw[7] << 8));
	if ((uint32_t)score_start + (uint32_t)score_len > mus_len || !score_len)
		return 0;

	g_sr = wtb_sample_rate ? wtb_sample_rate : MUS_SAMPLE_RATE;
	init_sin256();
	for (i = 0; i < sizeof(g_st); i++)
		((uint8_t *)&g_st)[i] = 0u;
	g_st.score = raw + score_start;
	g_st.score_len = score_len;
	g_st.lfsr = 0xACE1u;
	for (i = 0; i < MUS_CHANNELS; i++) {
		g_st.chan_vol[i] = 100u;
		g_st.chan_last_vol[i] = 100u;
	}

	dsp_pcm_set_page(5u);
	dsp_pcm_set_mode((g_sr == 16000u) ? 0x13u : 0x10u);
	if (!dsp_pcm_open())
		return 0;
	g_active = 1;
	return 1;
}

uint32_t mus_pump(uint32_t max_samples)
{
	int16_t blk[128];
	uint16_t avail;
	uint32_t chunk, done = 0u;
	mus_mix_fn_t mixer = g_sram_mixer ? g_sram_mixer : mus_mix_block;

	if (!g_active)
		return 0u;
	avail = dsp_pcm_avail();
	if (!avail)
		return 0u;
	chunk = avail;
	if (chunk > 128u)
		chunk = 128u;
	if (max_samples && chunk > max_samples)
		chunk = max_samples;
	while (done < chunk) {
		uint32_t rem_tick = (g_sr - g_st.tick_acc + MUS_TICK_RATE - 1u) / MUS_TICK_RATE;
		uint32_t n = chunk - done;
		if (n > rem_tick)
			n = rem_tick;
		mixer(&g_st, blk + done, n, sin256, g_sr);
		done += n;
		g_st.tick_acc += n * MUS_TICK_RATE;
		if (g_st.tick_acc >= g_sr) {
			g_st.tick_acc -= g_sr;
			mus_step_tick(&g_st);
		}
	}
	dsp_pcm_write(blk, chunk);
	return chunk;
}

void mus_stop(void)
{
	if (g_active) {
		dsp_pcm_close();
		g_active = 0;
	}
}

int mus_play_realtime(const void *mus_data, uint32_t mus_len, uint32_t duration_ms)
{
	uint32_t sr, total_samples, done = 0u, guard;

	if (!mus_start(mus_data, mus_len))
		return 0;
	sr = g_sr;
	total_samples = duration_ms * (sr / 1000u);
	for (guard = 0; guard < duration_ms + 2000u && done < total_samples; guard++) {
		uint32_t n = mus_pump(total_samples - done);
		if (n)
			done += n;
		else
			lcdif_delay_ms(1);
	}
	mus_stop();
	return 1;
}
