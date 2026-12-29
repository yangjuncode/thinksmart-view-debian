// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: rickx (https://github.com/rickx/ubuntu-thinksmart)
// SPDX-FileCopyrightText: 2026 Andrea Mattera (modifications, see README.md)
/*
 * snd-soc-tas5782m.c — ASoC CODEC driver for Texas Instruments TAS5782M
 *
 * Target hardware: Lenovo CD-18781Y (ThinkSmart View), APQ8053/MSM8953,
 * TAS5782M at I2C bus 1 address 0x49 (DT: "1-0049").
 *
 * Based on:
 *   - Earlier TI smart-amp ASoC driver patterns by Andy Liu <andy-liu@ti.com>,
 *     Daniel Beer <daniel.beer@igorinstitute.com>,
 *     Felix Kaechele <felix@kaechele.ca>
 *   - TAS5782M reference driver posted by TI on E2E forum
 *   - Lenovo CD-18781Y OSS package (Android kernel DTS)
 *
 * Critical ordering note (root cause of prior -EIO regression)
 * ============================================================
 * The TAS5782M's I2C interface does not respond reliably until BCLK is
 * present on the SCLK pin. Writes issued before BCLK starts are NACK'd
 * (regmap_write returns -EIO). FelixKa's working driver documents this
 * and gates all chip programming behind a 5–10 ms delay scheduled from
 * the codec DAI .trigger(START) callback — by which time the CPU DAI has
 * already called q6afe_port_start() and BCLK is on GPIO 135.
 *
 * An earlier version of this driver used SND_SOC_DAPM_POST_PMU to do the
 * preboot/firmware/volume sequence. In Qualcomm Q6 ASoC, the codec
 * widget's POST_PMU fires during the DAPM bias-level transition that
 * precedes CPU-side trigger(START), so BCLK is not yet running and the
 * first I2C write fails deterministically. That placement was wrong.
 *
 * This driver therefore:
 *   1. Holds the chip in HI-Z after probe (no I2C beyond regulator+PDN).
 *   2. On .trigger(START), schedules priv->work.
 *   3. The work waits 5–10 ms for BCLK to stabilize, sends the preboot
 *      sequence, waits 5–15 ms for the DSP to boot, loads firmware, then
 *      pushes initial volume/unmute.
 *   4. On DAPM PRE_PMD, cancels any pending work and puts the chip into
 *      standby (HIZ, reg 0x02=0x10), sets is_powered=false.
 *   5. mute_stream and volume kcontrol updates call refresh() directly
 *      under priv->lock — they run in process context.
 *
 * Other design points
 * -------------------
 *  - PDN polarity: DT declares GPIO_ACTIVE_LOW (datasheet semantics);
 *    gpiod_set_value(pdn, 1) yields a physical LOW = amplifier active.
 *  - REGCACHE_NONE: Book/Page multiplex makes register caching incorrect.
 *  - Dual build: -DTAS5782M_DEBUG enables dev_info trace + debugfs counters.
 *
 * Changes 2026-11-03 (see README.md):
 *  - volume on the real TAS5782M registers (P0 0x3D/0x3E, or the DSP fine
 *    volume 8C/1E/44,48 + swap with volume_mode=1), not on the TAS5805M
 *    location 8C/2A/24,28; TLV -84..0 dB, 0 = mute;
 *  - PRE_PMD only mutes; standby after standby_ms (point 4 above is now
 *    the delayed standby work).
 *
 * Changes 2026-12-25 (see README.md):
 *  - I2C errors are not ignored any more: a write that fails is repeated, a
 *    load that loses one starts again, the volume is there before the unmute,
 *    and one line in the log says what happened;
 *  - the system waits for a load under way before it goes to sleep;
 *  - no work can be queued after remove().
 */

#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/i2c.h>
#include <linux/regmap.h>
#include <linux/gpio/consumer.h>
#include <linux/regulator/consumer.h>
#include <linux/firmware.h>
#include <linux/delay.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <sound/soc.h>
#include <sound/pcm.h>
#include <sound/initval.h>
#include <sound/tlv.h>

#include "tas5782m_priv.h"

/* Include debug layer AFTER priv struct so non-debug stubs see the full type */
#include "tas5782m_dbg.h"

/*
 * Module parameters (2026-11-03).
 *
 * standby_ms: on qcom DPCM back-ends the machine driver sets
 * ignore_pmdown_time (sound/soc/qcom/common.c), so DAPM PRE_PMD runs as soon
 * as the stream closes and the old driver put the chip in standby right away;
 * the next stream then paid the whole preboot + firmware load (~1500 I2C
 * writes, ~550 ms of lost audio). Now PRE_PMD only soft-mutes and the standby
 * (and the firmware reload on the next stream) happens after standby_ms.
 *   > 0: standby after that many ms (default 3000)
 *     0: standby immediately (old behaviour)
 *   < 0: never: the chip stays configured and muted; with no clocks it sits
 *        in the clock-error standby of the datasheet by itself
 * Read at every stream end: can be changed at runtime in
 * /sys/module/snd_soc_tas5782m/parameters/standby_ms.
 *
 * volume_mode: where "Master Playback Volume" (Speaker Amp Master) goes.
 *   0: DAC digital volume, Book 0 / Page 0 regs 0x3D/0x3E (default)
 *   1: DSP fine volume, Book 0x8C / Page 0x1E regs 0x44/0x48 + swap flag,
 *      scaled from the firmware's own value (Lenovo: -4.5 dB)
 * Read when the volume is pushed to the chip.
 */
static int standby_ms = 3000;
module_param(standby_ms, int, 0644);
MODULE_PARM_DESC(standby_ms,
		 "ms before standby after a stream (0 = immediately, <0 = never)");

static int volume_mode;
module_param(volume_mode, int, 0644);
MODULE_PARM_DESC(volume_mode,
		 "volume: 0 = digital volume P0 0x3D/0x3E, 1 = DSP fine volume 8C/1E + swap");

/* ========================================================================= */
/* Register writes                                                            */
/* ========================================================================= */

/* The firmware and the volume are sent this many times at most, with a pause
 * in between: 0.1 s for the bus to come back. */
#define TAS5782M_TRIES     3
#define TAS5782M_RETRY_MS  50

/*
 * One register write. If it fails it is repeated once, a moment later: that is
 * enough for a disturbed transfer. After ten lost in a row the chip is not
 * there, and repeating would only take time. After a timeout the bus is stuck
 * and every write would wait seconds for nothing: the rest is not sent, until
 * somebody clears err.stuck to try again.
 *
 * Caller must hold priv->lock, and end the sequence with tas5782m_report().
 */
static int tas5782m_write(struct tas5782m_priv *priv, u8 reg, u8 val)
{
	struct tas5782m_i2c_errors *err = &priv->err;
	int ret;

	if (err->stuck) {
		err->lost++;
		return -ETIMEDOUT;
	}

	err->writes++;
	ret = tas5782m_write_traced(priv, reg, val);
	if (ret) {
		if (!err->failed++) {
			err->first = err->writes;
			err->first_reg = reg;
			err->first_val = val;
			err->first_err = ret;
		}
		if (ret != -ETIMEDOUT && err->in_a_row < 10) {
			usleep_range(1000, 2000);
			ret = tas5782m_write_traced(priv, reg, val);
		}
	}
	if (!ret) {
		err->in_a_row = 0;
		return 0;
	}

	err->lost++;
	err->in_a_row++;
	err->stuck = ret == -ETIMEDOUT;
	return ret;
}

/* One line in the log for a whole sequence of writes, only if some failed. */
static void tas5782m_report(struct tas5782m_priv *priv, const char *what)
{
	struct tas5782m_i2c_errors *err = &priv->err;
	struct device *dev = &priv->client->dev;

	if (err->lost)
		dev_err_ratelimited(dev,
			"%s: %d of %d I2C writes failed (first: no. %d, 0x%02x=0x%02x, error %d), "
			"%d never got through: going on, the sound may be wrong or missing\n",
			what, err->failed, err->writes, err->first, err->first_reg,
			err->first_val, err->first_err, err->lost);
	else if (err->failed)
		dev_warn_ratelimited(dev,
			"%s: %d of %d I2C writes failed (first: no. %d, 0x%02x=0x%02x, error %d), "
			"all got through when repeated\n",
			what, err->failed, err->writes, err->first, err->first_reg,
			err->first_val, err->first_err);

	memset(err, 0, sizeof(*err));
}

/* ========================================================================= */
/* Book / Page multiplexer helper                                             */
/* ========================================================================= */

static int tas5782m_set_book_page(struct tas5782m_priv *priv,
				  u8 book, u8 page)
{
	int ret;

	ret = tas5782m_write(priv, TAS5782M_REG_PAGE, 0x00);
	if (ret)
		return ret;

	ret = tas5782m_write(priv, TAS5782M_REG_BOOK, book);
	if (ret)
		return ret;

	ret = tas5782m_write(priv, TAS5782M_REG_PAGE, page);
	if (ret)
		return ret;

	tas5782m_trace(priv, TAS5782M_PHASE_REG,
		       "set book=0x%02x page=0x%02x\n", book, page);
	return 0;
}

/* ========================================================================= */
/* Volume                                                                     */
/* ========================================================================= */

/*
 * Volume. "Master Playback Volume" is 0..85, 1 dB per step, 85 = 0 dB,
 * 0 = mute (TLV below). See tas5782m.h for the registers.
 *
 * Caller must hold priv->lock and the chip must be powered (firmware
 * loaded). Leaves the chip on Book 0 / Page 0.
 */
static u8 tas5782m_dig_vol(int v)
{
	if (v <= TAS5782M_VOLUME_MIN)
		return TAS5782M_DIG_VOL_MUTE;
	/* 0.5 dB per register step */
	return TAS5782M_DIG_VOL_0DB + 2 * (TAS5782M_VOLUME_MAX - v);
}

/* Byte by byte, as the firmware file does (the swap flag too). */
static void tas5782m_put_coef(struct tas5782m_priv *priv, u8 reg, u32 x)
{
	int i;

	for (i = 0; i < 4; i++)
		tas5782m_write(priv, reg + i, (u8)(x >> (24 - 8 * i)));
}

static void tas5782m_set_fine_volume(struct tas5782m_priv *priv)
{
	u8 flag[4];
	u32 c[2];
	int i, tries;

	for (i = 0; i < 2; i++) {
		int v = priv->vol[i];

		c[i] = v <= TAS5782M_VOLUME_MIN ? 0 :
		       (u32)(((u64)priv->fine_vol_base[i] *
			      tas5782m_volume[v]) >> 23);
	}

	/* The host buffer must not be written while the previous swap is
	 * still pending (datasheet 9.3.9.6.2). Without clocks the DSP never
	 * clears it: wait a little, then write anyway. */
	if (tas5782m_set_book_page(priv, TAS5782M_VOL_BOOK, TAS5782M_SWAP_PAGE))
		return;
	for (tries = 0; tries < 5; tries++) {
		if (regmap_bulk_read(priv->regmap, TAS5782M_SWAP_REG, flag, 4) ||
		    !(flag[0] | flag[1] | flag[2] | flag[3]))
			break;
		usleep_range(1000, 2000);
	}

	if (tas5782m_set_book_page(priv, TAS5782M_VOL_BOOK, TAS5782M_VOL_PAGE))
		return;
	tas5782m_put_coef(priv, TAS5782M_VOL_CH_LEFT, c[0]);
	tas5782m_put_coef(priv, TAS5782M_VOL_CH_RIGHT, c[1]);

	if (tas5782m_set_book_page(priv, TAS5782M_VOL_BOOK, TAS5782M_SWAP_PAGE))
		return;
	tas5782m_put_coef(priv, TAS5782M_SWAP_REG, 0x00000001);
}

static void tas5782m_set_volume(struct tas5782m_priv *priv)
{
	tas5782m_trace(priv, TAS5782M_PHASE_VOL,
		       "set volume L=%d R=%d mode=%d\n",
		       priv->vol[0], priv->vol[1], volume_mode);

	if (volume_mode == 1) {
		/* DSP fine volume; the DAC digital volume stays at 0 dB */
		tas5782m_set_fine_volume(priv);
		if (tas5782m_set_book_page(priv, 0x00, 0x00))
			return;	/* still at the coefficients of the DSP */
		tas5782m_write(priv, TAS5782M_DIG_VOL_LEFT,
			       TAS5782M_DIG_VOL_0DB);
		tas5782m_write(priv, TAS5782M_DIG_VOL_RIGHT,
			       TAS5782M_DIG_VOL_0DB);
		return;
	}

	/* DAC digital volume; the DSP fine volume stays as the firmware set it */
	tas5782m_set_book_page(priv, 0x00, 0x00);
	tas5782m_write(priv, TAS5782M_DIG_VOL_CTRL, 0x00);
	tas5782m_write(priv, TAS5782M_DIG_VOL_LEFT,
		       tas5782m_dig_vol(priv->vol[0]));
	tas5782m_write(priv, TAS5782M_DIG_VOL_RIGHT,
		       tas5782m_dig_vol(priv->vol[1]));
}

/*
 * Firmware's own fine volume (Book 0x8C / Page 0x1E / 0x44..0x4B), used as
 * 0 dB reference by volume_mode=1 so the Lenovo headroom is kept.
 */
static void tas5782m_parse_fine_volume(struct tas5782m_priv *priv)
{
	const u8 *d = priv->dsp_cfg_data;
	u8 book = 0, page = 0;
	size_t i;

	priv->fine_vol_base[0] = 0x00800000;
	priv->fine_vol_base[1] = 0x00800000;

	for (i = 0; i + 1 < priv->dsp_cfg_len; i += 2) {
		u8 r = d[i], v = d[i + 1];
		int ch, b;

		if (r == TAS5782M_REG_BOOK) { book = v; continue; }
		if (r == TAS5782M_REG_PAGE) { page = v; continue; }
		if (book != TAS5782M_VOL_BOOK || page != TAS5782M_VOL_PAGE ||
		    r < TAS5782M_VOL_CH_LEFT || r > TAS5782M_VOL_CH_RIGHT + 3)
			continue;
		ch = r >= TAS5782M_VOL_CH_RIGHT;
		b = 3 - (r - (ch ? TAS5782M_VOL_CH_RIGHT : TAS5782M_VOL_CH_LEFT));
		priv->fine_vol_base[ch] &= ~(0xFFu << (8 * b));
		priv->fine_vol_base[ch] |= (u32)v << (8 * b);
	}

	dev_info(&priv->client->dev, "firmware fine volume L=0x%08x R=0x%08x\n",
		 priv->fine_vol_base[0], priv->fine_vol_base[1]);
}

/* ========================================================================= */
/* Refresh — apply current vol/mute state to the chip                        */
/* ========================================================================= */

/*
 * Caller must hold priv->lock and priv->is_powered must be true.
 * Volume is pushed first so an unmute does not pop to a stale level. The
 * firmware leaves the chip at 0 dB, full volume: if the volume does not get
 * there the chip stays muted while it is sent again. The last try unmutes in
 * any case, so that an error never leaves the speaker silent for good.
 */
static void tas5782m_refresh(struct tas5782m_priv *priv)
{
	int lost = priv->err.lost;
	int tries = TAS5782M_TRIES;
	bool mute;

	for (;;) {
		priv->err.lost = lost;
		priv->err.stuck = false;
		tas5782m_set_volume(priv);
		mute = priv->is_muted || (priv->err.lost > lost && tries > 1);
		tas5782m_write(priv, TAS5782M_CTRL3,
			       mute ? TAS5782M_MUTE : TAS5782M_NORMAL_VOLUME);
		if (priv->err.lost == lost || --tries == 0)
			break;
		msleep(TAS5782M_RETRY_MS);
	}
}

/* ========================================================================= */
/* Firmware handling                                                          */
/* ========================================================================= */

static int tas5782m_cache_firmware(struct tas5782m_priv *priv)
{
	const struct firmware *fw;
	char fw_name[128];
	int ret;

	snprintf(fw_name, sizeof(fw_name),
		 "tas5728m_dsp_%s.bin", priv->dsp_config_name);

	ret = request_firmware(&fw, fw_name, &priv->client->dev);
	if (ret) {
		dev_err(&priv->client->dev,
			"firmware '%s' not found (%d)\n", fw_name, ret);
		return ret;
	}

	if (fw->size < 2 || (fw->size & 1)) {
		dev_err(&priv->client->dev, "firmware '%s' is invalid\n", fw_name);
		release_firmware(fw);
		return -EINVAL;
	}

	priv->dsp_cfg_data = devm_kmemdup(&priv->client->dev, fw->data,
					  fw->size, GFP_KERNEL);
	if (!priv->dsp_cfg_data) {
		release_firmware(fw);
		return -ENOMEM;
	}
	priv->dsp_cfg_len = fw->size;

	dev_info(&priv->client->dev,
		 "cached DSP firmware '%s' (%zu bytes)\n",
		 fw_name, fw->size);

	release_firmware(fw);
	return 0;
}

/* ========================================================================= */
/* Stream-start work — preboot + firmware + initial refresh                  */
/* ========================================================================= */

/* With @strict it ends at the first write that is lost: many of these pairs
 * select a page, and without one the next would go to the wrong place. */
static int tas5782m_send_cfg(struct tas5782m_priv *priv,
			     const u8 *data, size_t len, bool strict)
{
	size_t i;
	int ret;

	for (i = 0; i + 1 < len; i += 2) {
		ret = tas5782m_write(priv, data[i], data[i + 1]);
		if (ret && strict)
			return ret;
	}

	return 0;
}

/* Reset, DSP boot and firmware. The reset puts right what was lost before. */
static int tas5782m_load(struct tas5782m_priv *priv, bool strict)
{
	int ret;

	priv->err.lost = 0;
	priv->err.stuck = false;

	ret = tas5782m_send_cfg(priv, tas5782m_dsp_init, tas5782m_dsp_init_len,
				strict);
	if (ret)
		return ret;

	/* DSP needs ~5 ms to boot internally before accepting firmware blob */
	usleep_range(5000, 15000);

	ret = tas5782m_send_cfg(priv, priv->dsp_cfg_data, priv->dsp_cfg_len,
				strict);
	if (ret)
		return ret;

#ifdef TAS5782M_DEBUG
	atomic_inc(&priv->dbg.n_firmware_load);
#endif

	/* The firmware's first write (reg 0x02=0x80) triggers an internal
	 * register reload that restores page-0 defaults, including reg 0x59=0x11
	 * (auto-mute enabled for both channels). Disable it here, after firmware
	 * completes, so silence zeros from WP keep-alive don't trigger auto-mute
	 * before real audio arrives. Firmware ends in book 0/page 0 so no
	 * book/page switch is needed, unless it lost some writes. */
	if (priv->err.lost)
		tas5782m_set_book_page(priv, 0x00, 0x00);
	ret = tas5782m_write(priv, TAS5782M_AUTOMUTE_CTRL, 0x00);
	return strict ? ret : 0;
}

/*
 * tas5782m_do_work() — runs all chip programming that requires a live BCLK.
 *
 * Scheduled from .trigger(START) on the codec DAI, which fires after the
 * CPU DAI's trigger has called q6afe_port_start() and brought BCLK up on
 * the I2S pins. We still wait an extra 5–10 ms because BCLK takes a few
 * frames to settle and the chip latches a clock-error flag if the first
 * I2C write straddles that boundary.
 */
static void tas5782m_do_work(struct work_struct *work)
{
	struct tas5782m_priv *priv =
		container_of(work, struct tas5782m_priv, work);
	int tries;

	mutex_lock(&priv->lock);

	/* If chip is already in PLAY mode (e.g. DAPM pmdown_time kept it live),
	 * skip the full 545ms preboot+firmware sequence and just refresh state. */
	if (priv->is_powered) {
		priv->is_muted = false;
		/* Still configured (standby_ms window, or clock-error standby
		 * with RQST=0): the chip resumes by itself once the clocks are
		 * back; PLAY is written again just in case. */
		tas5782m_set_book_page(priv, 0x00, 0x00);
		tas5782m_write(priv, TAS5782M_CTRL2, TAS5782M_MODE_PLAY);
		tas5782m_refresh(priv);
		tas5782m_report(priv, "stream start");
		tas5782m_trace(priv, TAS5782M_PHASE_PLAY,
			       "stream-start: chip already powered, refresh only\n");
		mutex_unlock(&priv->lock);
		return;
	}

	tas5782m_trace(priv, TAS5782M_PHASE_INIT,
		       "stream-start: waiting 5ms for BCLK to stabilize\n");
	usleep_range(5000, 10000);

#ifdef TAS5782M_DEBUG
	atomic_inc(&priv->dbg.n_play_attempted);
#endif

	/* When a write is lost the load starts again from the reset. The last try
	 * goes on to the end whatever happens and the chip plays with what it
	 * got, as it always did: if there is a write that it refuses every time
	 * without harm (just after the reset, for instance), the speaker must not
	 * go silent for that. The next loads of such a chip are not repeated. */
	tries = priv->load_lossy ? 1 : TAS5782M_TRIES;
	while (tas5782m_load(priv, tries > 1)) {
		tries--;
		if (!priv->err.stuck) {
			/* the end of the firmware takes the mute off, at 0 dB */
			tas5782m_set_book_page(priv, 0x00, 0x00);
			tas5782m_write(priv, TAS5782M_CTRL3, TAS5782M_MUTE);
		}
		msleep(TAS5782M_RETRY_MS);
	}
	if (priv->err.stuck && priv->load_lossy) {
		/* that was the only try: one timeout must not cost the stream */
		msleep(TAS5782M_RETRY_MS);
		tas5782m_load(priv, false);
	}
	priv->load_lossy = priv->err.lost > 0;
	if (priv->err.stuck) {
		/* No firmware in the chip: the next stream loads it again. */
		tas5782m_report(priv, "stream start");
		mutex_unlock(&priv->lock);
		return;
	}

	/* Always unmute on stream start — mute_stream handles re-muting.
	 * The preboot sequence set CTRL3=MUTE; this ungate runs after firmware
	 * init. In the PipeWire/DPCM path, mute_stream(0) may not be called. */
	priv->is_muted = false;
	priv->is_powered = true;
	tas5782m_refresh(priv);
	tas5782m_report(priv, "stream start");

#ifdef TAS5782M_DEBUG
	atomic_inc(&priv->dbg.n_play_success);
#endif

	tas5782m_trace(priv, TAS5782M_PHASE_PLAY,
		       "stream-start: chip in PLAY mode, refresh applied\n");

	mutex_unlock(&priv->lock);
}

/* ========================================================================= */
/* DAI callbacks                                                              */
/* ========================================================================= */

static int tas5782m_trigger(struct snd_pcm_substream *substream, int cmd,
			    struct snd_soc_dai *dai)
{
	struct snd_soc_component *comp = dai->component;
	struct tas5782m_priv *priv = snd_soc_component_get_drvdata(comp);

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		tas5782m_trace(priv, TAS5782M_PHASE_PLAY,
			       "trigger(START) — scheduling init work\n");
		/* May run in atomic context: no _sync here. If the standby
		 * work is already running it sees stream_active and backs off;
		 * if it already went to standby, do_work reloads everything. */
		WRITE_ONCE(priv->stream_active, true);
		cancel_delayed_work(&priv->standby_work);
		/* Freezable, like the standby: before it goes to sleep the
		 * system waits for a load under way, or the I2C controller
		 * would lose its clocks in the middle of it. */
		queue_work(system_freezable_wq, &priv->work);
		break;

	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		/* HI-Z teardown is done in DAPM PRE_PMD */
		break;

	default:
		return -EINVAL;
	}
	return 0;
}

static int tas5782m_mute_stream(struct snd_soc_dai *dai, int mute, int stream)
{
	struct snd_soc_component *comp = dai->component;
	struct tas5782m_priv *priv = snd_soc_component_get_drvdata(comp);

	if (stream != SNDRV_PCM_STREAM_PLAYBACK)
		return 0;

	tas5782m_trace(priv, TAS5782M_PHASE_MUTE,
		       "mute_stream mute=%d\n", mute);

	mutex_lock(&priv->lock);
	priv->is_muted = mute;
	if (priv->is_powered) {
		tas5782m_refresh(priv);
		tas5782m_report(priv, "mute");
	}
	mutex_unlock(&priv->lock);

	return 0;
}

/* ========================================================================= */
/* DAPM event — PRE_PMD only, for HI-Z teardown                              */
/* ========================================================================= */

/* Caller must hold priv->lock. */
static void tas5782m_enter_standby(struct tas5782m_priv *priv)
{
	priv->is_powered = false;
	tas5782m_write(priv, TAS5782M_REG_PAGE, 0x00);
	tas5782m_write(priv, TAS5782M_REG_BOOK, 0x00);
	tas5782m_write(priv, TAS5782M_CTRL2, TAS5782M_MODE_HIZ);
	/* Errors are not fatal: is_powered=false makes the next stream redo
	 * reset + firmware anyway. */
	tas5782m_report(priv, "standby");
	tas5782m_trace(priv, TAS5782M_PHASE_DAPM, "chip to standby (HIZ)\n");
}

static void tas5782m_standby_work(struct work_struct *work)
{
	struct tas5782m_priv *priv =
		container_of(to_delayed_work(work), struct tas5782m_priv,
			     standby_work);

	mutex_lock(&priv->lock);
	if (priv->is_powered && !READ_ONCE(priv->stream_active))
		tas5782m_enter_standby(priv);
	mutex_unlock(&priv->lock);
}

static int tas5782m_dac_event(struct snd_soc_dapm_widget *w,
			      struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp = snd_soc_dapm_to_component(w->dapm);
	struct tas5782m_priv *priv = snd_soc_component_get_drvdata(comp);
	int delay = READ_ONCE(standby_ms);

	if (event & SND_SOC_DAPM_PRE_PMD) {
		WRITE_ONCE(priv->stream_active, false);
		cancel_work_sync(&priv->work);

		mutex_lock(&priv->lock);
		if (!priv->is_powered) {
			tas5782m_trace(priv, TAS5782M_PHASE_DAPM,
				       "PRE_PMD: chip was not powered, no action\n");
		} else if (delay == 0) {
			tas5782m_enter_standby(priv);
		} else {
			/* Soft mute now, while BCLK is still running (the
			 * chip ramps down); keep DSP and firmware loaded. */
			priv->is_muted = true;
			tas5782m_set_book_page(priv, 0x00, 0x00);
			tas5782m_write(priv, TAS5782M_CTRL3, TAS5782M_MUTE);
			tas5782m_report(priv, "stream end");
			if (delay > 0)
				mod_delayed_work(system_freezable_wq,
						 &priv->standby_work,
						 msecs_to_jiffies(delay));
			tas5782m_trace(priv, TAS5782M_PHASE_DAPM,
				       "PRE_PMD: muted, standby in %d ms\n", delay);
		}
		mutex_unlock(&priv->lock);
	}

	return 0;
}

/* ========================================================================= */
/* DAPM topology                                                              */
/* ========================================================================= */

static const struct snd_soc_dapm_widget tas5782m_dapm_widgets[] = {
	SND_SOC_DAPM_AIF_IN("DAC IN", "Playback", 0, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_DAC_E("DAC", NULL, SND_SOC_NOPM, 0, 0,
			   tas5782m_dac_event, SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_OUTPUT("OUT"),
};

static const struct snd_soc_dapm_route tas5782m_dapm_routes[] = {
	{ "DAC", NULL, "DAC IN" },
	{ "OUT", NULL, "DAC"    },
};

/* ========================================================================= */
/* Volume kcontrol                                                            */
/* ========================================================================= */

static int tas5782m_vol_info(struct snd_kcontrol *kcontrol,
			     struct snd_ctl_elem_info *uinfo)
{
	uinfo->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	uinfo->count = 2;
	uinfo->value.integer.min = TAS5782M_VOLUME_MIN;
	uinfo->value.integer.max = TAS5782M_VOLUME_MAX;
	return 0;
}

static int tas5782m_vol_get(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_kcontrol_chip(kcontrol);
	struct tas5782m_priv *priv = snd_soc_component_get_drvdata(comp);

	mutex_lock(&priv->lock);
	ucontrol->value.integer.value[0] = priv->vol[0];
	ucontrol->value.integer.value[1] = priv->vol[1];
	mutex_unlock(&priv->lock);
	return 0;
}

static int tas5782m_vol_put(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_kcontrol_chip(kcontrol);
	struct tas5782m_priv *priv = snd_soc_component_get_drvdata(comp);
	int v0 = ucontrol->value.integer.value[0];
	int v1 = ucontrol->value.integer.value[1];
	int changed = 0;

	if (v0 < TAS5782M_VOLUME_MIN || v0 > TAS5782M_VOLUME_MAX ||
	    v1 < TAS5782M_VOLUME_MIN || v1 > TAS5782M_VOLUME_MAX)
		return -EINVAL;

	mutex_lock(&priv->lock);
	if (priv->vol[0] != v0 || priv->vol[1] != v1) {
		priv->vol[0] = v0;
		priv->vol[1] = v1;
		changed = 1;
		if (priv->is_powered) {
			tas5782m_refresh(priv);
			tas5782m_report(priv, "volume");
		}

		tas5782m_trace(priv, TAS5782M_PHASE_VOL,
			       "vol_put L=%d R=%d\n", v0, v1);
	}
	mutex_unlock(&priv->lock);
	return changed;
}

/* 0 = mute, 1..85 = -84..0 dB */
static const DECLARE_TLV_DB_SCALE(tas5782m_vol_tlv, -8500, 100, 1);

static const struct snd_kcontrol_new tas5782m_controls[] = {
	{
		.iface  = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name   = "Master Playback Volume",
		.access = SNDRV_CTL_ELEM_ACCESS_TLV_READ |
			  SNDRV_CTL_ELEM_ACCESS_READWRITE,
		.info   = tas5782m_vol_info,
		.get    = tas5782m_vol_get,
		.put    = tas5782m_vol_put,
		.tlv.p  = tas5782m_vol_tlv,
	},
};

static const struct snd_soc_dai_ops tas5782m_dai_ops = {
	.trigger         = tas5782m_trigger,
	.mute_stream     = tas5782m_mute_stream,
	.no_capture_mute = 1,
};

struct snd_soc_dai_driver tas5782m_dai = {
	/* Name kept as "tas5805m-amplifier" for ABI compatibility with the
	 * existing machine-driver/DT setup that was wired for the legacy
	 * tas5805m driver fork. The chip is a TAS5782M; only the DAI string
	 * is preserved. */
	.name           = "tas5805m-amplifier",
	.playback = {
		.stream_name  = "Playback",
		.channels_min = 2,
		.channels_max = 2,
		.rates        = SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000,
		.formats      = SNDRV_PCM_FMTBIT_S32_LE,
	},
	.ops = &tas5782m_dai_ops,
};

const struct snd_soc_component_driver tas5782m_component = {
	.controls         = tas5782m_controls,
	.num_controls     = ARRAY_SIZE(tas5782m_controls),
	.dapm_widgets     = tas5782m_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(tas5782m_dapm_widgets),
	.dapm_routes      = tas5782m_dapm_routes,
	.num_dapm_routes  = ARRAY_SIZE(tas5782m_dapm_routes),
	.use_pmdown_time  = 1,
	.endianness       = 1,
};

/* ========================================================================= */
/* I2C probe / remove                                                         */
/* ========================================================================= */

static int tas5782m_i2c_probe(struct i2c_client *i2c)
{
	struct device *dev = &i2c->dev;
	struct tas5782m_priv *priv;
	const char *config_name;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->client = i2c;
	mutex_init(&priv->lock);
	INIT_WORK(&priv->work, tas5782m_do_work);
	INIT_DELAYED_WORK(&priv->standby_work, tas5782m_standby_work);
	priv->vol[0] = TAS5782M_VOLUME_MIN;
	priv->vol[1] = TAS5782M_VOLUME_MIN;
	priv->is_muted = true;
	priv->is_powered = false;

#ifdef TAS5782M_DEBUG
	priv->dbg.trace_mask = TAS5782M_PHASE_PROBE | TAS5782M_PHASE_INIT |
			       TAS5782M_PHASE_DAPM  | TAS5782M_PHASE_PLAY |
			       TAS5782M_PHASE_MUTE;
	atomic_set(&priv->dbg.n_probe, 1);
#endif

	tas5782m_trace(priv, TAS5782M_PHASE_PROBE,
		       "probe start (i2c 0x%02x)\n", i2c->addr);

	ret = of_property_read_string(dev->of_node,
				      "ti,dsp-config-name", &config_name);
	if (ret) {
		dev_info(dev, "no ti,dsp-config-name; using 'default'\n");
		config_name = "default";
	}
	strscpy(priv->dsp_config_name, config_name,
		sizeof(priv->dsp_config_name));

	priv->pvdd = devm_regulator_get(dev, "pvdd");
	if (IS_ERR(priv->pvdd))
		return dev_err_probe(dev, PTR_ERR(priv->pvdd),
				     "failed to get pvdd supply\n");

	priv->gpio_pdn = devm_gpiod_get_optional(dev, "pdn", GPIOD_OUT_LOW);
	if (IS_ERR(priv->gpio_pdn))
		return dev_err_probe(dev, PTR_ERR(priv->gpio_pdn),
				     "failed to get pdn gpio\n");

	priv->regmap = devm_regmap_init_i2c(i2c, &tas5782m_regmap_config);
	if (IS_ERR(priv->regmap))
		return dev_err_probe(dev, PTR_ERR(priv->regmap),
				     "failed to create regmap\n");

	i2c_set_clientdata(i2c, priv);

	ret = tas5782m_cache_firmware(priv);
	if (ret)
		return ret;
	tas5782m_parse_fine_volume(priv);

	ret = regulator_enable(priv->pvdd);
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable pvdd\n");

	/*
	 * FelixKa note: hold the chip in PDN for ~100 ms after PVDD comes up
	 * so the ADR pin samples cleanly. Otherwise the I2C address can come
	 * up unpredictable.
	 */
	usleep_range(100000, 150000);

	if (priv->gpio_pdn)
		gpiod_set_value_cansleep(priv->gpio_pdn, 1);

	/* Allow internal regulator/PLL domains to settle after PDN release. */
	usleep_range(10000, 15000);

	tas5782m_trace(priv, TAS5782M_PHASE_INIT,
		       "probe: firmware cached, deferring chip init until trigger(START)\n");

	tas5782m_dbg_init(priv);

	ret = devm_snd_soc_register_component(dev, &tas5782m_component,
					      &tas5782m_dai, 1);
	if (ret) {
		dev_err(dev, "failed to register ASoC component: %d\n", ret);
		tas5782m_dbg_remove(priv);
		goto err_disable_pvdd;
	}

	dev_info(dev, "TAS5782M ready (i2c=0x%02x config='%s')\n",
		 i2c->addr, priv->dsp_config_name);
	return 0;

err_disable_pvdd:
	if (priv->gpio_pdn)
		gpiod_set_value_cansleep(priv->gpio_pdn, 0);
	regulator_disable(priv->pvdd);
	return ret;
}

static void tas5782m_i2c_remove(struct i2c_client *i2c)
{
	struct tas5782m_priv *priv = i2c_get_clientdata(i2c);

	/* devm takes the card away only after this function: a stream that is
	 * still open is closed then, and its trigger or PRE_PMD would queue the
	 * work again, to run on freed memory. Disabled, it cannot be queued. */
	disable_work_sync(&priv->work);
	disable_delayed_work_sync(&priv->standby_work);

	/* From here on nothing writes to the chip, which goes off now. */
	mutex_lock(&priv->lock);
	priv->is_powered = false;
	mutex_unlock(&priv->lock);

	if (priv->gpio_pdn)
		gpiod_set_value_cansleep(priv->gpio_pdn, 0);

	tas5782m_dbg_remove(priv);

	regulator_disable(priv->pvdd);
	dev_info(&i2c->dev, "TAS5782M removed\n");
}

/* ========================================================================= */
/* Module scaffolding                                                         */
/* ========================================================================= */

static const struct of_device_id tas5782m_of_ids[] = {
	{ .compatible = "ti,tas5782m" },
	{ }
};
MODULE_DEVICE_TABLE(of, tas5782m_of_ids);

static const struct i2c_device_id tas5782m_id[] = {
	{ "tas5782m", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tas5782m_id);

static struct i2c_driver tas5782m_driver = {
	.driver = {
		.name           = "tas5782m",
		.of_match_table = tas5782m_of_ids,
	},
	.probe    = tas5782m_i2c_probe,
	.remove   = tas5782m_i2c_remove,
	.id_table = tas5782m_id,
};

/*
 * Only register the module entry points in the production build.
 * The debug build (tas5782m_dbgbuild.c, compiled with -DTAS5782M_DEBUG)
 * #includes this file and must define its own module_init/module_exit so
 * that the KCFI type hash for init_module matches what the running kernel
 * expects.  If module_i2c_driver() were expanded here under
 * -DTAS5782M_DEBUG, the altered compilation environment changes the KCFI
 * annotation and causes a CFI failure at do_one_initcall.
 */
#ifndef TAS5782M_DEBUG
module_i2c_driver(tas5782m_driver);

MODULE_AUTHOR("Based on FelixKa / Andy Liu / Daniel Beer");
MODULE_DESCRIPTION("TAS5782M Smart Amplifier ASoC CODEC Driver");
MODULE_LICENSE("GPL v2");
#endif /* !TAS5782M_DEBUG */
