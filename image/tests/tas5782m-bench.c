// SPDX-License-Identifier: GPL-2.0-only
// SPDX-FileCopyrightText: 2026 Andrea Mattera
/*
 * The real speaker driver (driver/tas5782m/tas5782m.c) as a normal program: a few lines stand in for the kernel, and
 * the chip is an array of registers behind an I2C bus that fails when a test asks for it. Time only passes in writes
 * and pauses. test_tas5782m.py builds it and runs its tests one by one:
 *   bench FIRMWARE TEST
 */
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the kernel, as much of it as the driver uses ---- */

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define READ_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))
#define IS_ERR(p) ((void)(p), 0)
#define PTR_ERR(p) ((void)(p), 0)
#define GFP_KERNEL 0
#define module_param(name, type, mode)
#define MODULE_PARM_DESC(name, text)
#define MODULE_AUTHOR(text)
#define MODULE_DESCRIPTION(text)
#define MODULE_LICENSE(text)
#define MODULE_DEVICE_TABLE(bus, table)
#define module_i2c_driver(d) struct i2c_driver *the_driver = &d

static double now_ms;
static int log_lines, log_errors;		/* warnings and errors, and how many of them are errors */
static char log_last[300];

static void log_line(int error, const char *format, ...)
{
	va_list args;

	va_start(args, format);
	vsnprintf(log_last, sizeof(log_last), format, args);
	va_end(args);
	log_lines++;
	log_errors += error;
}

struct device { void *of_node; };
#define dev_info(dev, ...) ((void)(dev))
#define dev_warn_ratelimited(dev, ...) ((void)(dev), log_line(0, __VA_ARGS__))
#define dev_err_ratelimited(dev, ...) ((void)(dev), log_line(1, __VA_ARGS__))
#define dev_err(dev, ...) ((void)(dev), log_line(1, __VA_ARGS__))
#define dev_err_probe(dev, ret, ...) (log_line(1, __VA_ARGS__), (ret))

struct i2c_client { struct device dev; int addr; void *data; };
struct of_device_id { const char *compatible; };
struct i2c_device_id { const char *name; int data; };
struct i2c_driver {
	struct { const char *name; const struct of_device_id *of_match_table; } driver;
	int (*probe)(struct i2c_client *client);
	void (*remove)(struct i2c_client *client);
	const struct i2c_device_id *id_table;
};
#define i2c_set_clientdata(client, p) ((client)->data = (p))
#define i2c_get_clientdata(client) ((client)->data)
#define of_property_read_string(node, name, out) ((void)(node), *(out) = "test", 0)
#define strscpy(to, from, size) snprintf(to, size, "%s", from)

struct regmap { int unused; };
struct regmap_config { int reg_bits, val_bits, cache_type, max_register; };
#define REGCACHE_NONE 0
static struct regmap the_regmap;
#define devm_regmap_init_i2c(client, config) (&the_regmap)
static int regmap_write(struct regmap *map, unsigned int reg, unsigned int val);
#define regmap_bulk_read(map, reg, to, n) (memset(to, 0, n), 0)

struct regulator { int on; };
struct gpio_desc { int value; };
static struct regulator the_pvdd;
static struct gpio_desc the_pdn;
#define GPIOD_OUT_LOW 0
#define devm_regulator_get(dev, name) (&the_pvdd)
#define regulator_enable(r) ((r)->on++, 0)
#define regulator_disable(r) ((r)->on--)
#define devm_gpiod_get_optional(dev, name, flags) (&the_pdn)
#define gpiod_set_value_cansleep(gpio, v) ((gpio)->value = (v))

struct firmware { size_t size; const u8 *data; };
static struct firmware the_firmware;
#define request_firmware(fw, name, dev) ((void)(name), *(fw) = &the_firmware, 0)
#define release_firmware(fw) ((void)(fw))

static void *devm[8];				/* what the kernel frees after remove() */
static int devm_count;
#define devm_kzalloc(dev, n, flags) (devm[devm_count++] = calloc(1, n))
#define devm_kmemdup(dev, from, n, flags) memcpy(devm_kzalloc(dev, n, flags), from, n)

struct mutex { int held; };
#define mutex_init(m) ((m)->held = 0)
#define mutex_lock(m) ((m)->held++ ? abort() : (void)0)
#define mutex_unlock(m) (--(m)->held ? abort() : (void)0)

/* Two works, as in the driver: one to run at once, one later. */
struct workqueue_struct { int freezable; };
static struct workqueue_struct workqueues[] = { { 0 }, { 1 } };
#define system_wq (&workqueues[0])
#define system_freezable_wq (&workqueues[1])
struct work_struct { void (*run)(struct work_struct *work); int disabled; };
struct delayed_work { struct work_struct work; double at_ms; };
static struct work_struct *queued;
static struct delayed_work *delayed;
static int not_freezable;
static void (*meanwhile)(void);		/* what another program does as soon as remove() has stopped the works */
#define to_delayed_work(w) container_of(w, struct delayed_work, work)
#define INIT_WORK(w, f) (*(w) = (struct work_struct){ .run = (f) })
#define INIT_DELAYED_WORK(w, f) INIT_WORK(&(w)->work, f)
#define schedule_work(w) queue_work(system_wq, w)
#define cancel_work_sync(w) ((void)(w), queued = NULL)
#define cancel_delayed_work(w) ((void)(w), delayed = NULL)
#define cancel_delayed_work_sync(w) ((void)(w), delayed = NULL, meanwhile())
#define disable_work_sync(w) ((w)->disabled = 1, queued = NULL)
#define disable_delayed_work_sync(w) ((w)->work.disabled = 1, delayed = NULL, meanwhile())
#define msecs_to_jiffies(ms) (ms)

static void queue_work(struct workqueue_struct *q, struct work_struct *work)
{
	not_freezable += !q->freezable;
	if (!work->disabled)
		queued = work;
}

static void mod_delayed_work(struct workqueue_struct *q, struct delayed_work *work, int ms)
{
	not_freezable += !q->freezable;
	if (work->work.disabled)
		return;
	work->at_ms = now_ms + ms;
	delayed = work;
}

static void pass(double ms);
static void msleep(int ms);
#define usleep_range(min, max) pass((min) / 1000.0)

struct snd_soc_component { struct i2c_client *client; };
struct snd_soc_dai { struct snd_soc_component *component; };
struct snd_pcm_substream { int unused; };
struct snd_soc_dapm_context { struct snd_soc_component *component; };
struct snd_soc_dapm_widget { const char *name; struct snd_soc_dapm_context *dapm; void *event; };
struct snd_soc_dapm_route { const char *sink, *control, *source; };
struct snd_kcontrol { struct snd_soc_component *component; };
struct snd_ctl_elem_info { int type, count; struct { struct { int min, max; } integer; } value; };
struct snd_ctl_elem_value { struct { struct { long value[2]; } integer; } value; };
struct snd_kcontrol_new {
	int iface, access;
	const char *name;
	int (*info)(struct snd_kcontrol *, struct snd_ctl_elem_info *);
	int (*get)(struct snd_kcontrol *, struct snd_ctl_elem_value *);
	int (*put)(struct snd_kcontrol *, struct snd_ctl_elem_value *);
	struct { const unsigned int *p; } tlv;
};
struct snd_soc_dai_ops {
	int (*trigger)(struct snd_pcm_substream *, int, struct snd_soc_dai *);
	int (*mute_stream)(struct snd_soc_dai *, int, int);
	int no_capture_mute;
};
struct snd_soc_dai_driver {
	const char *name;
	struct { const char *stream_name; int channels_min, channels_max, rates, formats; } playback;
	const struct snd_soc_dai_ops *ops;
};
struct snd_soc_component_driver {
	const struct snd_kcontrol_new *controls;
	const struct snd_soc_dapm_widget *dapm_widgets;
	const struct snd_soc_dapm_route *dapm_routes;
	int num_controls, num_dapm_widgets, num_dapm_routes, use_pmdown_time, endianness;
};
enum { SNDRV_PCM_TRIGGER_STOP, SNDRV_PCM_TRIGGER_START, SNDRV_PCM_TRIGGER_PAUSE_PUSH = 3,
	SNDRV_PCM_TRIGGER_PAUSE_RELEASE, SNDRV_PCM_TRIGGER_SUSPEND, SNDRV_PCM_TRIGGER_RESUME };
enum { SNDRV_PCM_RATE_44100 = 1, SNDRV_PCM_RATE_48000 = 2, SNDRV_PCM_FMTBIT_S32_LE = 4 };
enum { SNDRV_CTL_ELEM_TYPE_INTEGER, SNDRV_CTL_ELEM_IFACE_MIXER };
enum { SNDRV_CTL_ELEM_ACCESS_TLV_READ = 1, SNDRV_CTL_ELEM_ACCESS_READWRITE = 2 };
#define SNDRV_PCM_STREAM_PLAYBACK 0
#define SND_SOC_DAPM_PRE_PMD 4
#define SND_SOC_NOPM (-1)
#define SND_SOC_DAPM_AIF_IN(n, stream, slot, reg, shift, invert) { .name = (n) }
#define SND_SOC_DAPM_DAC_E(n, stream, reg, shift, invert, f, flags) { .name = (n), .event = (void *)(f) }
#define SND_SOC_DAPM_OUTPUT(n) { .name = (n) }
#define DECLARE_TLV_DB_SCALE(name, min, step, mute) unsigned int name[] = { 0 }
#define snd_soc_component_get_drvdata(component) ((component)->client->data)
#define snd_soc_dapm_to_component(dapm) ((dapm)->component)
#define snd_kcontrol_chip(control) ((control)->component)
#define devm_snd_soc_register_component(dev, component, dai, n) ((void)(component), 0)

#include "tas5782m.c"
#include "tas5782m_tables.c"

/* ---- the chip and the bus ---- */

struct chip { u8 book, page, reg[2][64][128]; };	/* books 0x00 and 0x8c */
static struct chip chip;
#define R(n) (chip.reg[0][0][n])

struct pair { u8 reg, val; };
static struct pair sent[1 << 14];	/* every transfer, failed ones too */
static int transfers;
static int place;			/* of the write in the start of a stream; the same when it is repeated */
static bool failed, repeated;		/* the last transfer */

/* What goes wrong: transfers from..to; those of a stretch of time; the write in one place, every time; a volume
 * register, for a time; from one transfer on, everything waits for a timeout; one transfer only does. */
static int fail_from, fail_to, refused_place, refused_reg, stuck_from, timeout_at;
static double fail_from_ms, fail_to_ms, refused_until_ms;
static int timeouts;
static double too_loud_ms;		/* heard at 0 dB instead of the level asked for */

static struct i2c_client client;
static struct snd_soc_component component = { &client };
static struct snd_soc_dai dai = { &component };
static struct snd_soc_dapm_context dapm = { &component };
static struct snd_soc_dapm_widget widget = { .dapm = &dapm };

static bool heard(void)
{
	return !R(0x02) && !(R(0x03) & 0x11) && R(0x2a) == 0x11;
}

static void pass(double ms)
{
	if (heard() && (R(0x3d) == 0x30 || R(0x3e) == 0x30))
		too_loud_ms += ms;
	now_ms += ms;
}

static void msleep(int ms)
{
	struct tas5782m_priv *priv = client.data;

	pass(ms);
	if (!priv->is_powered)
		place = 0;		/* the load starts again */
}

static void chip_reset(void)
{
	chip.book = chip.page = 0;
	memset(chip.reg[0][0], 0, sizeof(chip.reg[0][0]));
	R(0x2a) = R(0x59) = 0x11;
	R(0x3d) = R(0x3e) = 0x30;
}

static void chip_write(u8 reg, u8 val)
{
	if (reg == 0x00)
		chip.page = val & 63;
	else if (reg == 0x7f && chip.page == 0)
		chip.book = val != 0;
	else if (reg == 0x01 && chip.book == 0 && chip.page == 0)
		chip_reset();
	else if (chip.book == 0 || reg >= 0x08)		/* the coefficients of the DSP start there */
		chip.reg[chip.book][chip.page][reg & 127] = val;
}

static int regmap_write(struct regmap *map, unsigned int reg, unsigned int val)
{
	int ret = 0;

	(void)map;
	repeated = failed && !repeated && sent[transfers - 1].reg == reg && sent[transfers - 1].val == val;
	place += !repeated;
	sent[transfers++] = (struct pair){ reg, val };
	pass(0.355);		/* measured: the 1543 writes of a start take about 550 ms */

	if ((stuck_from && transfers >= stuck_from) || transfers == timeout_at) {
		pass(15000);
		timeouts++;
		ret = -ETIMEDOUT;
	} else if ((transfers >= fail_from && transfers <= fail_to) || place == refused_place ||
		   (now_ms >= fail_from_ms && now_ms < fail_to_ms) ||
		   (reg == (unsigned int)refused_reg && val != 0x30 && now_ms < refused_until_ms &&
		    !chip.book && !chip.page)) {
		ret = -ENXIO;
	} else {
		chip_write(reg, val);
	}
	failed = ret;
	return ret;
}

/* ---- what happens to it ---- */

static void bus_well(void)
{
	fail_from = fail_to = refused_place = refused_reg = stuck_from = timeout_at = 0;
	fail_from_ms = fail_to_ms = refused_until_ms = 0;
}

static void count_from_here(void)
{
	transfers = place = timeouts = log_lines = log_errors = 0;
	failed = repeated = false;
	now_ms = too_loud_ms = 0;
	log_last[0] = 0;
}

static void volume(int v)
{
	struct snd_kcontrol control = { &component };
	struct snd_ctl_elem_value value = { .value.integer.value = { v, v } };

	tas5782m_vol_put(&control, &value);
}

static void devm_free(void)
{
	while (devm_count)
		free(devm[--devm_count]);
}

static void module_loaded(void)
{
	devm_free();
	queued = NULL;
	delayed = NULL;
	memset(&chip, 0, sizeof(chip));
	chip_reset();
	bus_well();
	if (tas5782m_i2c_probe(&client))
		abort();
	volume(65);		/* -20 dB: thinksmart-audio with 50% */
	count_from_here();
}

static void run_queued(void)
{
	while (queued) {
		struct work_struct *work = queued;

		queued = NULL;
		work->run(work);
	}
}

static void sound_starts(void)
{
	tas5782m_mute_stream(&dai, 0, SNDRV_PCM_STREAM_PLAYBACK);
	tas5782m_trigger(NULL, SNDRV_PCM_TRIGGER_START, &dai);
	run_queued();
}

static void sound_ends(void)
{
	tas5782m_trigger(NULL, SNDRV_PCM_TRIGGER_STOP, &dai);
	tas5782m_mute_stream(&dai, 1, SNDRV_PCM_STREAM_PLAYBACK);
	tas5782m_dac_event(&widget, NULL, SND_SOC_DAPM_PRE_PMD);
}

static void silence(int ms)
{
	struct delayed_work *work = delayed;

	now_ms += ms;
	if (work && work->at_ms <= now_ms) {
		delayed = NULL;
		work->work.run(&work->work);
	}
}

static void next_sound_after(int ms)
{
	sound_ends();
	silence(ms);
	if (delayed)
		delayed->at_ms -= now_ms;
	count_from_here();
	sound_starts();
}

/* ---- the tests ---- */

static int wrong;
#define CHECK(ok, ...) do { \
	if (!(ok) && wrong++ < 10) { \
		printf(__VA_ARGS__); \
		printf(" [line %d, %d lines in the log, the last: \"%s\"]\n", __LINE__, log_lines, log_last); \
	} } while (0)

static struct pair start[1 << 13];	/* what a start without errors sends */
static int all, load;			/* how many writes, and how many of them before the volume and the unmute */
static double all_ms, all_loud_ms;	/* how long it takes, and how long at 0 dB */
static struct chip right;		/* how it leaves the chip */

static bool chip_is(const struct chip *c)
{
	return !memcmp(chip.reg, c->reg, sizeof(chip.reg));
}

static void measure(void)
{
	module_loaded();
	sound_starts();
	memcpy(start, sent, sizeof(start));
	all = transfers;
	load = (tas5782m_dsp_init_len + the_firmware.size) / 2 + 1;
	all_ms = now_ms;
	all_loud_ms = too_loud_ms;
	right = chip;
}

/* Without errors the chip gets what it always got, and the sound does not come later. */
static void test_no_errors(void)
{
	static const u8 end[] = { 0x59, 0, 0x00, 0, 0x7f, 0, 0x00, 0, 0x3c, 0, 0x3d, 0x58, 0x3e, 0x58, 0x03, 0 };
	const u8 *part[] = { tas5782m_dsp_init, the_firmware.data, end };
	size_t size[] = { tas5782m_dsp_init_len, the_firmware.size, sizeof(end) };
	int n = 0;

	module_loaded();
	sound_starts();
	for (int p = 0; p < 3; p++)
		for (size_t i = 0; i < size[p]; i += 2, n++)
			CHECK(sent[n].reg == part[p][i] && sent[n].val == part[p][i + 1], "write %d is another", n + 1);
	CHECK(transfers == n, "%d writes instead of %d", transfers, n);
	CHECK(now_ms < n * 0.355 + 10.01, "the sound comes %.1f ms later", now_ms - n * 0.355 - 10);
	CHECK(heard() && !log_lines, "no sound, or something in the log");

	next_sound_after(500);
	CHECK(heard() && transfers < 20 && now_ms < 10, "a second sound soon after has to wait %.1f ms", now_ms);
	sound_ends();
	silence(3100);
	CHECK(R(0x02) == 0x10, "no standby after 3 s of silence");
	next_sound_after(0);
	CHECK(chip_is(&right) && transfers == n && !log_lines, "a sound after the standby is not like the first");
}

/* A transfer that fails, wherever it is: that write is sent again and nothing else. */
static void test_one_error(void)
{
	for (int n = 1; n <= all; n++) {
		module_loaded();
		fail_from = fail_to = n;
		sound_starts();
		CHECK(chip_is(&right), "transfer %d fails: the chip is not as it should be", n);
		CHECK(now_ms < all_ms + 2, "transfer %d fails: the sound comes %.0f ms later", n, now_ms - all_ms);
		CHECK(log_lines == 1 && !log_errors, "transfer %d fails: not one warning in the log", n);
	}
}

/* A write that does not get through when repeated either: all is sent again, from the reset. */
static void test_lost_write(void)
{
	for (int n = 1; n <= all; n++) {
		module_loaded();
		fail_from = n;
		fail_to = n + 1;
		sound_starts();
		CHECK(chip_is(&right), "write %d is lost: the chip is not as it should be", n);
		CHECK(now_ms < 2 * all_ms + 60, "write %d is lost: the sound comes %.0f ms later", n, now_ms - all_ms);
		CHECK(log_lines == 1 && !log_errors, "write %d is lost: not one warning in the log", n);
	}
}

/* The bus is away for 50 ms, whenever that is. */
static void test_away(void)
{
	for (double ms = 0; ms < all_ms; ms += 0.5) {
		module_loaded();
		fail_from_ms = ms;
		fail_to_ms = ms + 50;
		sound_starts();
		CHECK(chip_is(&right), "the bus is away from %.1f ms: the chip is not as it should be", ms);
		CHECK(log_lines == 1 && !log_errors, "the bus is away from %.1f ms: not one warning in the log", ms);
	}
}

/* A write that the chip refuses every time. It may do no harm, and nobody would know: this driver used to say nothing.
 * So the chip must end as when the rest is sent straight through, and only the first sound may come later for that. */
static void test_refused(void)
{
	static struct chip straight;

	for (int n = 1; n <= load; n++) {
		memset(&chip, 0, sizeof(chip));
		chip_reset();
		for (int i = 1; i <= all; i++) {
			if (i == load)
				chip.page = 0;		/* 0x59: the driver sees to its page now */
			if (i != n)
				chip_write(start[i - 1].reg, start[i - 1].val);
		}
		straight = chip;

		module_loaded();
		refused_place = n;
		sound_starts();
		CHECK(chip_is(&straight), "write %d is refused: the chip is not as it always was", n);
		CHECK(log_lines == 1 && log_errors == 1, "write %d is refused: not one error in the log", n);
		CHECK(n != load || too_loud_ms < all_loud_ms + 15, "the last write is refused: %.0f ms more at 0 dB",
		      too_loud_ms - all_loud_ms);
		next_sound_after(3100);
		CHECK(chip_is(&straight), "write %d is refused again: the chip is not as it always was", n);
		CHECK(now_ms < all_ms + 3, "write %d is refused again: the sound comes %.0f ms later", n, now_ms - all_ms);
	}
}

/* The firmware leaves the chip at 0 dB: no sound until the volume is there, but a sound in the end in any case. */
static void test_volume(void)
{
	for (int reg = 0x3d; reg <= 0x3e; reg++) {
		module_loaded();
		refused_place = 5;	/* after the reset, without harm: the volume is sent again on such a chip too */
		sound_starts();
		refused_reg = reg;
		refused_until_ms = all_ms + 60;
		next_sound_after(3100);
		CHECK(chip_is(&right), "volume refused for 60 ms: the chip is not as it should be");
		CHECK(too_loud_ms < all_loud_ms + 2, "volume refused for 60 ms: %.0f ms more at 0 dB",
		      too_loud_ms - all_loud_ms);

		module_loaded();
		refused_reg = reg;
		refused_until_ms = 1e9;
		sound_starts();
		CHECK(heard(), "volume refused every time: no sound at all");
		CHECK(log_lines == 1 && log_errors == 1, "volume refused every time: not one error in the log");
		bus_well();
		volume(60);
		CHECK(heard() && R(reg) == 0x62, "the volume is not changed when the bus is well again");
	}
}

/* Each transfer waits 15 s for a timeout: not one for each write (it was hours), with the volume and the end of the
 * stream waiting too. When the bus is well again the next sound is right. */
static void test_stuck(void)
{
	const int from[] = { 1, 5, load / 2, load, load + 1, all - 1 };

	for (size_t i = 0; i < ARRAY_SIZE(from); i++) {
		module_loaded();
		stuck_from = from[i];
		sound_starts();
		CHECK(timeouts <= 4, "bus stuck from transfer %d: %d timeouts", from[i], timeouts);
		CHECK(log_lines == 1 && log_errors == 1, "bus stuck from transfer %d: not one error in the log", from[i]);
		bus_well();
		next_sound_after(100);
		CHECK(chip_is(&right), "bus stuck from transfer %d, then well: the next sound is not right", from[i]);
	}
}

/* On a chip that refuses a write every time the load is tried once: one timeout must not leave the stream silent. */
static void test_one_timeout(void)
{
	for (int n = 6; n <= load; n += 47) {
		module_loaded();
		refused_place = 5;
		sound_starts();
		timeout_at = n;		/* the transfers are counted again from the next sound */
		next_sound_after(3100);
		CHECK(timeouts == 1, "timeout at write %d: %d timeouts", n, timeouts);
		CHECK(heard(), "timeout at write %d: no sound", n);
	}
}

/* The chip never answers: the program that plays is not kept waiting more than it always was. */
static void test_dead(void)
{
	module_loaded();
	fail_from = 1;
	fail_to = INT_MAX;
	sound_starts();
	CHECK(now_ms < all_ms + 300, "the chip never answers: %.0f ms instead of %.0f", now_ms, all_ms);
	CHECK(log_lines == 1 && log_errors == 1, "the chip never answers: not one error in the log");
	sound_ends();
	silence(3100);
	bus_well();
	next_sound_after(0);
	CHECK(chip_is(&right), "the chip answers again: the next sound is not right");
}

static void nothing(void)
{
}

/* The driver is taken away while a program plays (AddressSanitizer looks at the memory). */
static void test_remove(void)
{
	void (*const what[])(void) = { nothing, sound_ends };

	for (size_t i = 0; i < ARRAY_SIZE(what); i++) {
		module_loaded();
		sound_starts();
		meanwhile = what[i];
		tas5782m_i2c_remove(&client);
		transfers = 0;
		/* only now devm takes the card away: the program is stopped, and may try to go on */
		sound_ends();
		CHECK(!delayed, "standby queued after remove()");
		tas5782m_mute_stream(&dai, 0, SNDRV_PCM_STREAM_PLAYBACK);
		tas5782m_trigger(NULL, SNDRV_PCM_TRIGGER_START, &dai);
		CHECK(!queued, "load queued after remove()");
		CHECK(!transfers, "%d writes to a chip that is switched off", transfers);
		devm_free();
		run_queued();
		silence(3100);
	}
}

/* The system waits for work of a freezable queue before it goes to sleep. */
static void test_sleep(void)
{
	module_loaded();
	sound_starts();
	sound_ends();
	CHECK(!not_freezable, "work queued where the system does not wait for it before it goes to sleep");
}

static const struct { const char *name; void (*run)(void); } tests[] = {
	{ "no_errors", test_no_errors }, { "one_error", test_one_error }, { "lost_write", test_lost_write },
	{ "away", test_away }, { "refused", test_refused }, { "volume", test_volume }, { "stuck", test_stuck },
	{ "timeout", test_one_timeout },
	{ "dead", test_dead }, { "remove", test_remove }, { "sleep", test_sleep },
};

int main(int argc, char **argv)
{
	static u8 firmware[1 << 13];
	FILE *file = argc > 2 ? fopen(argv[1], "rb") : NULL;

	if (!file)
		return 2;
	the_firmware.size = fread(firmware, 1, sizeof(firmware), file);
	the_firmware.data = firmware;
	fclose(file);
	if (argc > 3)
		volume_mode = atoi(argv[3]);
	measure();
	for (size_t i = 0; i < ARRAY_SIZE(tests); i++)
		if (!strcmp(argv[2], tests[i].name)) {
			tests[i].run();
			devm_free();
			return wrong != 0;
		}
	printf("no test %s\n", argv[2]);
	return 2;
}
