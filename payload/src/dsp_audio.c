/* dsp_audio.c -- MT6261 AFE + speaker amp + FD216 DSP bring-up and PCM ring.
 *
 * AFE / ABBSYS / SPK_CON sequence ported from ALTROM / DZ09.
 * FD216 DSP wakeup / 8k voice PCM ring from MTK l1audio / Wiz-IO
 * (reference: https://code.google.com/archive/p/mtktest/source).
 */
#include <stdint.h>
#include "dsp_audio.h"
#include "lcdif.h"
#include "log.h"

#define R16(a) (*(volatile uint16_t *)(a))
#define R32(a) (*(volatile uint32_t *)(a))

/* Clocks & Modem/2G power gating */
#define CLK_GATE_22C        R16(0xA001022Cu)
#define MDCONFIG_BASE       0x83000000u
#define MODEMSYS_CG_CLR2    R32(MDCONFIG_BASE + 0x0018u)
#define MODEMSYS_CG_CLR4    R32(MDCONFIG_BASE + 0x0098u)
#define MD2GCONFG_BASE      0x82C00000u
#define MD2GSYS_CG_CLR0     R16(MD2GCONFG_BASE + 0x0020u)
#define MD2GSYS_CG_CLR2     R16(MD2GCONFG_BASE + 0x0028u)
#define DSPCLK_CON          R16(MD2GCONFG_BASE + 0x0040u)
#define HWCG_BYPASS         R16(MD2GCONFG_BASE + 0x0058u)
#define MD2GSYS_BUS_CG      R16(MD2GCONFG_BASE + 0x0214u)
#define PDN_VAFE            (1u << 8)

/* PMU Speaker Amplifier */
#define PMU_BASE            0xA0700000u
#define SPK_CON0            R16(PMU_BASE + 0x0D00u)
#define SPK_CON3            R16(PMU_BASE + 0x0D0Cu)
#define SPK_CON6            R16(PMU_BASE + 0x0D18u)
#define SPK_CON7            R16(PMU_BASE + 0x0D1Cu)
#define RG_SPK_EN           (1u << 0)
#define RG_SPK_VCM_SEL      (1u << 7)
#define RG_SPK_IN_FLOAT_B   (1u << 14)
#define SPK_GAIN(v)         (((v) & 0x03u) << 4)

/* Analog Baseband (ABBSYS_BASE = 0xA0720000) */
#define ABBSYS_BASE         0xA0720000u
#define ABBA_VBITX_CON0     R16(ABBSYS_BASE + 0x0050u)
#define ABBA_AUDIODL_CON0   R16(ABBSYS_BASE + 0x0080u)
#define ABBA_AUDIODL_CON1   R16(ABBSYS_BASE + 0x0084u)
#define ABBA_AUDIODL_CON4   R16(ABBSYS_BASE + 0x0090u)
#define ABBA_AUDIODL_CON7   R16(ABBSYS_BASE + 0x009Cu)
#define ABBA_AUDIODL_CON8   R16(ABBSYS_BASE + 0x00A0u)
#define ABBA_AUDIODL_CON9   R16(ABBSYS_BASE + 0x00A4u)
#define ABBA_AUDIODL_CON10  R16(ABBSYS_BASE + 0x00A8u)
#define ABBA_AUDIODL_CON11  R16(ABBSYS_BASE + 0x00ACu)
#define ABBA_AUDIODL_CON12  R16(ABBSYS_BASE + 0x00B0u)
#define ABBA_AUDIODL_CON13  R16(ABBSYS_BASE + 0x00B4u)
#define ABBA_AUDIODL_CON14  R16(ABBSYS_BASE + 0x00B8u)
#define ABBA_AUDIODL_CON15  R16(ABBSYS_BASE + 0x00BCu)

#define RG_AUDHSPWRUP       (1u << 4)
#define RG_AUDDACRPWRUP     (1u << 5)
#define RG_AUDDACLPWRUP     (1u << 6)
#define RG_LCLDO_TBST_EN    (1u << 1)
#define RG_DEPOP_CHARGEOPT  (1u << 5)
#define RG_DEPOP_VCM_EN     (1u << 0)
#define RG_AUDHSBIAS        (1u << 12)
#define AUD_ZCD_ENABLE      (1u << 0)

/* Digital Audio Front-End (AFE_BASE = 0x82CD0000) */
#define AFE_BASE            0x82CD0000u
#define AFE_VMCU_CON0       R16(AFE_BASE + 0x0000u)
#define AFE_VMCU_CON1       R16(AFE_BASE + 0x000Cu)
#define AFE_VMCU_CON2       R16(AFE_BASE + 0x0010u)
#define AFE_VMCU_CON3       R16(AFE_BASE + 0x001Cu)
#define AFE_AMCU_CON0       R16(AFE_BASE + 0x0020u)
#define AFE_AMCU_CON1       R16(AFE_BASE + 0x0024u)
#define AFE_AMCU_CON2       R16(AFE_BASE + 0x002Cu)
#define AFE_AMCU_CON5       R16(AFE_BASE + 0x0180u)
#define AFE_MCU_CON0        R16(AFE_BASE + 0x0210u)
#define AFE_MCU_CON1        R16(AFE_BASE + 0x0214u)

/* FD216 DSP control & DPRAM */
#define SHARE_DSPCON        R16(0x83030000u)
#define SHARE_M2DI1         R16(0x83030004u)
#define SHARE_BASE          0x82CA0000u
#define DPRAM_BASE          0x82200000u
#define DPRAM_WORD(w)       R16(DPRAM_BASE + ((uint32_t)(w) << 1))
#define DP_DSP_STATUS       0x3A00u  /* 0x82207400 */
#define DP_MCU_STATUS       0x3A01u  /* 0x82207402 */
#define DP_MCU_MTCMOS       0x3A03u  /* 0x82207406 */
#define DP_SLOW_IDLE_DIV    0x3A08u  /* 0x82207410 */
#define DP_TONE_CTRL1       0x3D88u  /* 0x82207B10 */
#define DP_TONE_CTRL2       0x3D89u  /* 0x82207B12 */
#define DP_FORCE_KT_8K      0x3D8Au  /* 0x82207B14 */
#define DP_TONE_AMP2        0x3D90u  /* 0x82207B20 */
#define DP_KT_ATT           0x3D91u  /* 0x82207B22 */
#define DP_SCR_CTRL         0x3E70u  /* 0x82207CE0 */

/* MT6261 PCM ring DPRAM & IDMA DM window */
#define DP_PCM_CTRL         0x3F06u  /* DSP_PCM_CTRL */
#define DP_PCM_W            0x3F07u  /* DSP_PCM_W    */
#define DP_PCM_R            0x3F08u  /* DSP_PCM_R    */
#define DP_PCM_MS           0x3F09u  /* DSP_PCM_MS   */
#define DSP_DM_BASE         0x82200000u
#define IDMA_SHORT_PORT     0x82310000u

static void delay_us(unsigned us)
{
	volatile unsigned n = us * 16u;
	while (n--)
		;
}

static unsigned dsp_wait_word(uint16_t word, uint16_t want, unsigned ms)
{
	unsigned i;

	for (i = 0; i < ms; i++) {
		if (DPRAM_WORD(word) == want)
			return i + 1u;
		lcdif_delay_ms(1);
	}
	return 0;
}

/* --- 1. Analog front-end, DAC, and PMU speaker amplifier bring-up --- */
static void afe_speaker_init(void)
{
	uint16_t restore;
	int16_t targ_gain, curr_gain, gain_step;
	unsigned guard = 64;

	/* audio_chip_init */
	AFE_AMCU_CON1 = (uint16_t)(0x0C00u | (0x08u << 6));
	AFE_AMCU_CON5 = 0x0002u;
	AFE_VMCU_CON3 = 0x0002u;
	AFE_VMCU_CON2 = (uint16_t)((1u << 11) | 0x3Cu);
	AFE_AMCU_CON2 = 0x003Cu;
	AFE_VMCU_CON1 = (1u << 7);

	ABBA_VBITX_CON0 |= (0x02u << 6);
	ABBA_AUDIODL_CON8 |= RG_LCLDO_TBST_EN;
	ABBA_AUDIODL_CON4 = (uint16_t)(0x0198u | RG_DEPOP_CHARGEOPT | RG_DEPOP_VCM_EN);
	delay_us(10);
	ABBA_AUDIODL_CON4 |= 0x0040u;
	ABBA_AUDIODL_CON10 = RG_AUDHSBIAS | 0x0406u;
	ABBA_AUDIODL_CON9 |= 0x0001u;
	SPK_CON0 = (uint16_t)((SPK_CON0 & ~(3u << 4)) | SPK_GAIN(0));

	/* audio_dclk_on */
	CLK_GATE_22C |= 0x0013u;
	ABBA_AUDIODL_CON8 |= RG_LCLDO_TBST_EN;
	ABBA_AUDIODL_CON10 = RG_AUDHSBIAS | 0x0406u;
	ABBA_AUDIODL_CON9 |= 0x0001u;
	ABBA_AUDIODL_CON11 |= 0x0003u;
	delay_us(1);
	ABBA_AUDIODL_CON7 |= 0x0003u;
	ABBA_AUDIODL_CON0 |= (RG_AUDDACRPWRUP | RG_AUDDACLPWRUP);
	ABBA_AUDIODL_CON15 = 0x11A1u;
	ABBA_AUDIODL_CON14 |= 0x0001u;

	MD2GSYS_CG_CLR2 = PDN_VAFE;
	AFE_MCU_CON1 = (uint16_t)((AFE_MCU_CON1 & ~0x000Fu) | 0x000Cu);
	AFE_AMCU_CON0 |= 0x0001u;
	AFE_MCU_CON0 = 0x0001u;
	AFE_AMCU_CON1 &= (uint16_t)~(0x0Fu << 6); /* 8 kHz */

	/* audio_switch_hs_on */
	ABBA_AUDIODL_CON11 |= 0x0003u;
	ABBA_AUDIODL_CON7  |= 0x0003u;
	ABBA_AUDIODL_CON0  |= (RG_AUDDACRPWRUP | RG_AUDDACLPWRUP);
	ABBA_AUDIODL_CON1  |= 0x6000u;
	restore = ABBA_AUDIODL_CON13;
	ABBA_AUDIODL_CON13 = (uint16_t)((restore & ~0x7C00u) | 0x2000u);
	ABBA_AUDIODL_CON12 |= AUD_ZCD_ENABLE;
	ABBA_AUDIODL_CON13 = restore;
	ABBA_AUDIODL_CON1  = (uint16_t)((ABBA_AUDIODL_CON1 & ~0x1FF0u) | 0x0800u);
	ABBA_AUDIODL_CON0  |= RG_AUDHSPWRUP;

	/* audio_switch_int_amp_on */
	SPK_CON3 = 0x4800u;
	SPK_CON6 = 0x0988u;
	SPK_CON7 = 0x0180u;
	lcdif_delay_ms(2);
	SPK_CON7 = 0x0100u;

	ABBA_AUDIODL_CON0 |= RG_AUDHSPWRUP;
	delay_us(10);
	ABBA_AUDIODL_CON1 |= 0x0004u;
	ABBA_AUDIODL_CON12 &= (uint16_t)~AUD_ZCD_ENABLE;

	restore = ABBA_AUDIODL_CON13;
	ABBA_AUDIODL_CON13 = (uint16_t)((restore & ~0x7C00u) | 0x2000u);
	SPK_CON7 |= RG_SPK_VCM_SEL;
	SPK_CON0 |= RG_SPK_EN;
	lcdif_delay_ms(2);
	SPK_CON3 |= RG_SPK_IN_FLOAT_B;
	SPK_CON7 &= (uint16_t)~RG_SPK_VCM_SEL;

	targ_gain = (int16_t)(restore & 0x7C00u);
	curr_gain = (int16_t)(ABBA_AUDIODL_CON13 & 0x7C00u);
	gain_step = (int16_t)(targ_gain >= curr_gain ? 0x0400 : -0x0400);
	while (curr_gain != targ_gain && guard--) {
		curr_gain = (int16_t)(curr_gain + gain_step);
		ABBA_AUDIODL_CON13 = (uint16_t)(curr_gain | (restore & ~0x7C00u));
		delay_us(500);
	}
	ABBA_AUDIODL_CON13 = restore;
	ABBA_AUDIODL_CON1  |= 0x6000u;
	ABBA_AUDIODL_CON12 |= AUD_ZCD_ENABLE;

	SPK_CON0 = (uint16_t)(SPK_GAIN(3) | RG_SPK_EN);
	ABBA_AUDIODL_CON13 = (uint16_t)((0x10u << 10) | (0x1Fu << 5) | 0x1Fu);
	lcdif_delay_ms(5);
}

/* --- 2. Modem / 2G TOPSM sleep-controller & clock-domain wake-up --- */
static void topsm_init(void)
{
	unsigned ms;

	/* MD_TOPSM_Init (0xA0180xxx) + ANA_CFGSYS */
	R32(0xA0170094u) = 0x02A0u;
	R32(0xA0180034u) = 6u;
	R32(0xA0180200u) |= 0x1000u;
	R32(0xA0180824u) = 0x02F00010u;
	R32(0xA0180828u) = 0x0FFF0270u;
	R32(0xA0180830u) = 0xFEFEFEFEu;
	R32(0xA0180834u) = 0xFFFFFFFEu;
	R32(0xA0180840u) = 0xFFFEEEEEu;
	R32(0xA0180850u) = 1u;
	R32(0xA0180860u) = 0xFFFFFFFEu;
	R32(0xA01808B0u) = 0xFFFFFFFDu;
	R32(0xA01808C0u) = 0xFFFFFFFFu;
	R32(0xA01808D0u) = 0xFFFFFFFFu;
	R32(0xA0180900u) = 6u;
	R32(0xA0180A38u) = 15u;
	R32(0xA0730030u) |= 0x0500u;
	R32(0xA0730034u) = (R32(0xA0730034u) & 0xFFFFFF00u) + 0x26u;

	/* MODEM_TOPSM_Init (0x83010xxx) */
	R32(0x83010000u) = 0x020200A0u;
	R32(0x83010010u) = 0u;
	R32(0x83010018u) = 1u;
	R32(0x83010200u) |= 0x1000u;
	R32(0x83010824u) = 0x02F00010u;
	R32(0x83010828u) = 0x0FFF0270u;
	R32(0x83010830u) = 0xFEFEFEFEu;
	R32(0x83010840u) = 0xFFFFFEEEu;
	R32(0x83010850u) = 3u;
	R32(0x83010860u) = 0xFFFFFFFFu;
	R32(0x83010890u) = 0xFFFFFFFEu;
	R32(0x830108B0u) = 0xFFFFFFFEu;
	R32(0x830108C0u) = 0xFFFFFFFFu;
	R32(0x830108D0u) = 0xFFFFFFFFu;
	R32(0x83010900u) = 6u;
	R32(0x83010A38u) = 0u;
	for (ms = 0; ms < 200u; ms++) {
		if ((R32(0x83010040u) & 0xFu) == 1u)
			break;
		lcdif_delay_ms(1);
	}
	log_kv("topsm_ms", ms);
	log_kv("topsm", R32(0x83010040u));
}

/* --- 3. DSP Audio Manager (AM) DPRAM gains, speech filters, and IO enables --- */
static void write_pm3_words(uint16_t off, const int16_t *src, unsigned n, unsigned total)
{
	uint32_t base = 0x82130000u + ((uint32_t)off << 1);
	unsigned i;

	for (i = 0; i < n; i++)
		R16(base + (i << 1)) = (uint16_t)src[i];
	for (; i < total; i++)
		R16(base + (i << 1)) = 0u;
}

static void write_pm3_unity_fir(uint16_t off, unsigned total)
{
	static const int16_t unity = 32767;

	write_pm3_words(off, &unity, 1u, total);
}

static void write_dm_words(uint32_t addr, const uint16_t *src, unsigned n, unsigned total)
{
	unsigned i;

	for (i = 0; i < n; i++)
		R16(addr + (i << 1)) = src[i];
	for (; i < total; i++)
		R16(addr + (i << 1)) = 0u;
}

/* Populate DSP PM page 3 speech filters & DM page 5/6 EMP defaults (MT2523 speech_init).
 * Uninitialized SRAM here causes flat-pitch output on cold boot. */
static void dsp_speech_init(void)
{
	static const int16_t st_flt[10] = {
		-4678, 11792, 407, 204, 407, -6978, 12257, 2929, -2945, 2929
	};
	static const int16_t src_flt[82] = {
		0, 96, 162, -92, -488, -302, 408, 372, -660, -780,
		782, 1272, -958, -2094, 1088, 3458, -1200, -6426, 1266, 20318,
		30834, 20318, 1266, -6426, -1200, 3458, 1088, -2094, -958, 1272,
		782, -780, -660, 372, 408, -302, -488, -92, 162, 96, 0,
		0, 0, -36, -175, -262, -51, 277, 146, -376, -317,
		489, 595, -597, -1034, 689, 1777, -744, -3351, 727, 10500,
		15852, 10500, 727, -3351, -744, 1777, 689, -1034, -597, 595,
		489, -317, -376, 146, 277, -51, -262, -175, -36, 0, 0
	};
	static const int16_t agc_flt[40] = {
		-7358, 15521, 7644, -15288, 7644, -7960, 16132, 8192, -16383, 8192,
		-7831, 15995, 7579, -15158, 7579, -7347, 15512, 8192, -16384, 8192,
		-8009, 16194, 7884, -15768, 7884, -7758, 15943, 8192, -16384, 8192,
		-6450, 14504, 7030, -14060, 7030, -7685, 15779, 8193, -16384, 8193
	};
	static const uint16_t emp_common[5] = {
		6u, 55997u, 31000u, 10752u, 32769u
	};
	static const uint16_t emp_nb_mode[48] = {
		0u, 253u, 10756u, 31u, 53255u, 31u, 400u, 0u, 80u, 4325u,
		611u, 0u, 20488u, 0u, 0u, 86u, 0u, 0u, 0u, 0u,
		0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
		0u, 0u, 54740u, 44461u, 44461u, 44461u, 11693u, 44461u, 2580u, 3858u,
		39951u, 1295u, 521u, 51u, 2599u, 20600u, 22904u, 36216u
	};
	static const uint16_t emp_wb_mode[48] = {
		0u, 253u, 10756u, 31u, 53511u, 31u, 400u, 0u, 80u, 4325u,
		611u, 0u, 16392u, 0u, 0u, 86u, 0u, 0u, 0u, 0u,
		0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
		0u, 0u, 54740u, 44461u, 44461u, 44461u, 11693u, 44461u, 2580u, 3858u,
		39951u, 1295u, 521u, 51u, 2599u, 20600u, 22904u, 36216u
	};
	uint16_t emp_off = R16(0x82207B06u);

	write_pm3_unity_fir(R16(0x82207AFAu), 45u);	/* BKF_NB_UL */
	write_pm3_unity_fir(R16(0x82207AFCu), 45u);	/* BKF_NB_DL */
	write_pm3_unity_fir(R16(0x82207AFEu), 90u);	/* BKF_WB_UL */
	write_pm3_unity_fir(R16(0x82207B00u), 90u);	/* BKF_WB_DL */
	write_pm3_words(R16(0x82207B02u), st_flt, 10u, 31u);	/* ST */
	write_pm3_words(R16(0x82207B04u), src_flt, 82u, 82u);	/* SRC */
	write_pm3_words(0x011Au, agc_flt, 40u, 40u);		/* AGC */

	write_dm_words(DSP_DM_BASE + (5u << 16) + ((uint32_t)emp_off << 1),
		       emp_common, 5u, 12u);
	write_dm_words(DSP_DM_BASE + (6u << 16), emp_nb_mode, 48u, 48u);
	write_dm_words(DSP_DM_BASE + (6u << 16) + (0x30u << 1), emp_wb_mode, 48u, 48u);
}

static void dsp_am_init(void)
{
	DPRAM_WORD(0x0010u) = 0u;	/* DP_Melody_Control */
	DPRAM_WORD(0x0060u) = 95u;	/* DP_ASP_DEL_W */
	DPRAM_WORD(0x0061u) = 95u;	/* DP_ASP_DEL_M */
	R16(0x82207DF4u) = 0x005Fu;
	R16(0x82207DF8u) = 0x005Fu;
	R16(0x82207CAAu) = 0x000Eu;	/* DSP_SPH_HR_FR_CTRL */
	R16(0x82207CAEu) = 0x4405u;	/* DSP_SPH_SCH_IMPROVE_CTRL */
	R16(0x82207AEAu) = 0x2000u;	/* SPH_DL_VOL */
	R16(0x82207AF4u) = 0x2000u;	/* SPH_UL_VOL */
	R16(0x82207AE4u) &= (uint16_t)~0x0020u;	/* SPH_MUTE_CTRL */
	R16(0x82207CACu) = 0u;
	R16(0x82207AECu) = 0x8000u;
	R16(0x82207DF0u) = 0u;
	R16(0x82207DF2u) = 0u;
	R16(0x82207DF6u) = 0u;
	DPRAM_WORD(DP_FORCE_KT_8K) = 0x8000u;
	R16(0x82207C6Au) = 0u;		/* DP2_EC_SUPP */
	R16(0x82207C6Cu) = 0u;		/* DP_AEC_CTRL */
	R16(0x82207C72u) = 0u;		/* DP_AEC_CONTROL_WORD */
	R16(SHARE_BASE + 0x000Cu) |= 0x00F0u;	/* DSP_IO4/5/6 + D2MCON */
	R16(SHARE_BASE + 0x0078u) |= 0x0001u;	/* SHARE_D2M_WAKEUP_CTL */
	DPRAM_WORD(DP_TONE_AMP2) = 0x3FFFu;
	DPRAM_WORD(DP_KT_ATT) = 0u;
	DPRAM_WORD(DP_TONE_CTRL1) = 0u;
	DPRAM_WORD(DP_TONE_CTRL2) = 0u;
	R16(0x82207E72u) = 0u;
	R16(0x82207E74u) = 0u;
	dsp_speech_init();
}

/* --- 4. FD216 DSP reset, boot handshake (0x5555 / 0x6666), and AFE init --- */
__attribute__((noinline)) int dsp_audio_init(void)
{
	unsigned try, ms = 0, ms2 = 0;
	uint16_t st = 0;

	MODEMSYS_CG_CLR2 = 0xFFFFFFFFu;
	MODEMSYS_CG_CLR4 = 0xFFFFFFFFu;
	R32(0x83000400u) |= 4u;
	HWCG_BYPASS &= (uint16_t)~0x0020u;
	MD2GSYS_BUS_CG |= 0x0200u;
	R32(0x83010800u) = (R32(0x83010800u) & 0xFFFFE0FFu) | 0x0100u;
	R32(0x83010800u) &= 0xFFFFDFFFu;
	MD2GSYS_CG_CLR0 = 0xFFFFu;
	MD2GSYS_CG_CLR2 = 0xFFFFu;
	DSPCLK_CON &= (uint16_t)~0x7100u;
	R16(0x83030018u) = 7u;	/* SHARE_1TDMAEN: T1EN | T2EN | T3EN */

	topsm_init();

	log_str("dsp:rst\n");
	SHARE_DSPCON = 0x0006u;
	MD2GSYS_CG_CLR0 = 64u;
	lcdif_delay_ms(100);
	SHARE_DSPCON = 0x0007u;
	R16(0x82207E92u) = 0x5555u;
	R16(0x82207E94u) = 0x6666u;
	R16(0x82207E92u) = 0xAAAAu;
	DPRAM_WORD(DP_DSP_STATUS) = 0u;
	DPRAM_WORD(DP_MCU_MTCMOS) = 0u;
	R16(SHARE_BASE + 0x0074u) = 2u;
	R32(0x82000000u) = 0u; /* fd216_dsp_init */

	for (try = 1u; try <= 3u; try++) {
		ms = dsp_wait_word(DP_DSP_STATUS, 0x5555u, 200);
		if (ms)
			break;
		SHARE_DSPCON = 0x0006u;
		lcdif_delay_ms(50);
		SHARE_DSPCON = 0x0007u;
	}
	st = DPRAM_WORD(DP_DSP_STATUS);
	log_kv("dsp_st", st);
	log_kv("dsp_ms", ms);
	log_kv("dsp_try", try);
	if (st == 0x5555u) {
		DPRAM_WORD(DP_DSP_STATUS) = 0u;
		DPRAM_WORD(DP_MCU_STATUS) = 0x6666u;
		ms2 = dsp_wait_word(DP_DSP_STATUS, 0x5555u, 200);
		log_kv("dsp_ms2", ms2);
		log_kv("dsp_rom", DPRAM_WORD(0x3A09u));
		dsp_am_init();
	}

	afe_speaker_init();
	return st == 0x5555u && ms2 != 0u;
}

/* --- 5. 8/16 kHz voice-path PCM ring (DM page 5, IDMA auto-inc port) --- */
static unsigned pcm_page;
static uint16_t pcm_base, pcm_ring, pcm_w;
static unsigned pcm_mode;
static unsigned pcm_w_shift;

void dsp_pcm_set_page(unsigned page)
{
	pcm_page = page & 0x0Fu;
}

void dsp_pcm_set_mode(unsigned mode)
{
	pcm_mode    = mode & 0x0Fu;
	pcm_w_shift = (mode & 0x10u) ? 0u : 1u;
}

static int pcm_open(void)
{
	unsigned guard, i;
	uint16_t ctl = 0xFFFFu, sized = 0;

	pcm_base = 0;
	pcm_ring = 0;

	DPRAM_WORD(DP_PCM_CTRL) = 0u;
	DPRAM_WORD(DP_PCM_MS) = (uint16_t)(DPRAM_WORD(DP_PCM_MS) | 1u);
	DPRAM_WORD(DP_SLOW_IDLE_DIV) = 0xFFFFu;

	/* AM_DSP_PCM8K_PlaybackOn(): 8k / 16k voice path */
	AFE_VMCU_CON1 &= (uint16_t)~0x0200u;
	AFE_AMCU_CON0 &= (uint16_t)~0x0001u;
	AFE_VMCU_CON3 |= 0x0020u;
	AFE_MCU_CON1 |= 0x000Cu;
	AFE_VMCU_CON0 |= 0x0001u;
	AFE_MCU_CON0 = 0x0001u;
	DPRAM_WORD(DP_SCR_CTRL) &= (uint16_t)~0x0001u;
	DPRAM_WORD(DP_TONE_CTRL1) = 0u;
	DPRAM_WORD(DP_TONE_CTRL2) = 0u;
	if (pcm_mode == 3u)
		R16(0x82207AECu) |= 0x0008u;	/* VOICE_WB_AMR_FLAG (16k) */
	else
		R16(0x82207AECu) &= (uint16_t)~0x0008u;

	R16(0x82207ADAu) = 0x000Au;
	R16(0x82207ADCu) = 0x000Au;
	R16(0x82207ADEu) = (pcm_mode == 3u) ? 0x4228u : 0x424Fu;
	R16(0x82207AE6u) = 0x0000u;
	SHARE_M2DI1 = 0x0838u;			/* VBI_Reset */

	DPRAM_WORD(DP_PCM_CTRL) = 1u;

	for (guard = 400u; guard; guard--) {
		ctl = DPRAM_WORD(DP_PCM_CTRL);
		if (ctl == 8u)
			break;
		if (ctl == 2u && !sized) {
			pcm_base = (uint16_t)(DPRAM_WORD(DP_PCM_W) >> pcm_w_shift);
			pcm_ring = (uint16_t)(DPRAM_WORD(DP_PCM_R) >> pcm_w_shift);
			DPRAM_WORD(DP_PCM_W) = 0u;
			DPRAM_WORD(DP_PCM_R) = 0u;
			for (i = 0; i < pcm_ring; i++)
				R16((DSP_DM_BASE + (pcm_page << 16)) +
				    ((uint32_t)(pcm_base + i) << 1)) = 0u;
			DPRAM_WORD(DP_PCM_CTRL) = 4u;
			sized = 1;
		}
		lcdif_delay_ms(1);
	}

	log_kv("pcm_st", ctl);
	log_kv("pcm_base", pcm_base);
	log_kv("pcm_ring", pcm_ring);

	if (ctl != 8u || !pcm_ring)
		return 0;
	return 1;
}

static void pcm_close(uint16_t how)
{
	unsigned guard;
	uint16_t ctl;

	DPRAM_WORD(DP_PCM_CTRL) = how;
	for (guard = 100u; guard; guard--) {
		ctl = DPRAM_WORD(DP_PCM_CTRL);
		if (ctl == 0u)
			break;
		if (ctl == 8u)
			DPRAM_WORD(DP_PCM_CTRL) = how;
		lcdif_delay_ms(1);
	}
	DPRAM_WORD(DP_PCM_CTRL) = 0u;
	SHARE_M2DI1 = 0x0839u;			/* VBI_End */
	R16(0x82207AECu) &= (uint16_t)~0x0008u;
	DPRAM_WORD(DP_SLOW_IDLE_DIV) = 11u;
}

/* Non-blocking ring API used by mus_synth; dsp_pcm_play() wraps it synchronously. */
int dsp_pcm_open(void)
{
	if (!pcm_open())
		return 0;
	pcm_w = (uint16_t)(DPRAM_WORD(DP_PCM_W) >> pcm_w_shift);
	return 1;
}

uint16_t dsp_pcm_avail(void)
{
	uint16_t ctl = DPRAM_WORD(DP_PCM_CTRL);
	uint16_t r;

	if (ctl == 0u || !pcm_ring)
		return 0u;
	if (ctl == 2u) {
		uint32_t k;
		for (k = 0; k < pcm_ring; k++)
			R16((DSP_DM_BASE + (pcm_page << 16)) +
			    ((uint32_t)(pcm_base + k) << 1)) = 0u;
		DPRAM_WORD(DP_PCM_CTRL) = 4u;
		return 0u;
	}
	r = (uint16_t)(DPRAM_WORD(DP_PCM_R) >> pcm_w_shift);
	if (r >= pcm_ring)
		r = 0u;
	return (r > pcm_w) ? (uint16_t)(r - pcm_w - 1u)
			   : (uint16_t)(pcm_ring - pcm_w + r - 1u);
}

uint32_t dsp_pcm_write(const int16_t *samples, uint32_t n)
{
	uint32_t avail = dsp_pcm_avail(), i;

	if (!samples || !n || !avail)
		return 0u;
	if (n > avail)
		n = avail;

	pcm_w = (uint16_t)(DPRAM_WORD(DP_PCM_W) >> pcm_w_shift);
	if (pcm_w >= pcm_ring)
		pcm_w = 0u;

	for (i = 0; i < n; i++) {
		uint16_t v = (uint16_t)samples[i];
		if (i == 0u || pcm_w == 0u)
			R16((DSP_DM_BASE + (pcm_page << 16)) +
			    ((uint32_t)(pcm_base + pcm_w) << 1)) = v;
		else
			R16(IDMA_SHORT_PORT) = v;
		if (++pcm_w >= pcm_ring)
			pcm_w = 0;
	}
	DPRAM_WORD(DP_PCM_W) = (uint16_t)(pcm_w << pcm_w_shift);
	return n;
}

void dsp_pcm_close(void)
{
	unsigned guard;

	for (guard = 400u; guard; guard--) {
		uint16_t r = (uint16_t)(DPRAM_WORD(DP_PCM_R) >> pcm_w_shift);
		if (r == pcm_w || DPRAM_WORD(DP_PCM_CTRL) == 0u)
			break;
		lcdif_delay_ms(1);
	}
	pcm_close(0x10u);
}

int dsp_pcm_play(const void *samples, uint32_t n)
{
	const int16_t *s = (const int16_t *)samples;
	uint32_t done = 0, guard;

	if (!s || !n)
		return 0;
	if (!dsp_pcm_open())
		return 0;

	for (guard = 0; guard < 60000u && done < n; guard++) {
		uint16_t avail = dsp_pcm_avail();
		if (DPRAM_WORD(DP_PCM_CTRL) == 0u)
			break;
		if (avail) {
			uint32_t chunk = n - done;
			if (chunk > avail)
				chunk = avail;
			done += dsp_pcm_write(s + done, chunk);
		}
		lcdif_delay_ms(1);
	}

	dsp_pcm_close();
	return 1;
}

int dsp_play_audio_test(void)
{
	/* Public-domain melody: Beethoven's "Ode to Joy" (1824). */
	static const struct {
		uint16_t freq;
		uint16_t ms;
	} notes[] = {
		{ 330u, 190u }, {   0u,  30u }, { 330u, 190u }, {   0u,  30u },
		{ 349u, 190u }, {   0u,  30u }, { 392u, 190u }, {   0u,  30u },
		{ 392u, 190u }, {   0u,  30u }, { 349u, 190u }, {   0u,  30u },
		{ 330u, 190u }, {   0u,  30u }, { 294u, 190u }, {   0u,  30u },
		{ 262u, 190u }, {   0u,  30u }, { 262u, 190u }, {   0u,  30u },
		{ 294u, 190u }, {   0u,  30u }, { 330u, 190u }, {   0u,  30u },
		{ 330u, 300u }, {   0u,  30u }, { 294u, 110u }, {   0u,  20u },
		{ 294u, 420u }
	};
	int16_t buf[64];
	unsigned n, guard;

	if (!dsp_audio_init())
		return 0;
	dsp_pcm_set_page(5u);
	dsp_pcm_set_mode(0x10u);
	if (!dsp_pcm_open())
		return 0;

	for (n = 0; n < sizeof(notes) / sizeof(notes[0]); n++) {
		uint32_t total = (uint32_t)notes[n].ms * 8u;
		uint32_t done = 0, phase = 0;
		uint32_t step = ((uint32_t)notes[n].freq << 16) / 8000u;

		for (guard = 0; guard < 10000u && done < total; guard++) {
			uint16_t avail = dsp_pcm_avail();
			unsigned k, chunk;

			if (!avail) {
				lcdif_delay_ms(1);
				continue;
			}
			chunk = total - done;
			if (chunk > 64u)
				chunk = 64u;
			if (chunk > avail)
				chunk = avail;
			for (k = 0; k < chunk; k++) {
				int16_t s = 0;
				if (step) {
					uint32_t env = 12000u - (done * 8000u) / total;
					s = (phase & 0x8000u) ? (int16_t)env : (int16_t)-(int32_t)env;
					phase = (phase + step) & 0xFFFFu;
				}
				buf[k] = s;
				done++;
			}
			dsp_pcm_write(buf, chunk);
		}
	}
	dsp_pcm_close();
	return 1;
}
