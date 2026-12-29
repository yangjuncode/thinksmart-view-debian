// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrea Mattera
/*
 * Stand-in for the kernel in the tests of the camera driver: what driver/s5kc505a/s5kc505a.c meets of runtime PM, of
 * the V4L2 controls and of the V4L2 core, as Linux 7.1.3 does it, and a sensor that is only its registers. driver.h
 * is the driver's own text, cut out by test_s5kc505a.py. Every argument is a step, and gives a line: what it
 * returned, what the driver says of the picture, what the sensor sends. In a step that ends with "!" nothing
 * answers, neither the supplies nor the I2C bus.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;

#define ARRAY_SIZE(a)		(sizeof(a) / sizeof((a)[0]))
#define BIT(n)			(1u << (n))
#define container_of(p, t, m)	((t *)((char *)(p) - offsetof(t, m)))
#define min(a, b)		((a) < (b) ? (a) : (b))
#define HZ_PER_MHZ		1000000
#define USEC_PER_MSEC		1000
#define usleep_range(a, b)	((void)0)
#define dev_err(dev, ...)	((void)0)

static bool broken;

/* The sensor: a CCI register is its width in bytes and its address */
struct regmap { u8 at[0x10000]; };
struct cci_reg_sequence { u32 reg; u64 val; };
#define CCI_REG8(a)		(0x10000 | (a))
#define CCI_REG16(a)		(0x20000 | (a))
#define SENSOR16(map, a)	((map)->at[a] << 8 | (map)->at[(a) + 1])

static int cci_write(struct regmap *map, u32 reg, u64 val, int *err)
{
	int ret = err && *err ? *err : broken ? -EIO : 0;

	for (u32 n = reg >> 16; !ret && n--; val >>= 8)
		map->at[(reg & 0xffff) + n] = val;
	if (err)
		*err = ret;
	return ret;
}

static int cci_multi_reg_write(struct regmap *map, const struct cci_reg_sequence *regs, unsigned int n, int *err)
{
	int ret = err ? *err : 0;

	while (n--) {
		cci_write(map, regs->reg, regs->val, &ret);
		regs++;
	}
	if (err)
		*err = ret;
	return ret;
}

/* Runtime PM: after a power-up that failed it refuses the next ones, until the driver clears the error */
struct device { bool active; int usage, error; };

static int pm_runtime_resume_and_get(struct device *dev)
{
	if (dev->error)
		return -EINVAL;
	if (!dev->active && broken)
		return dev->error = -ETIMEDOUT;
	dev->active = true;
	dev->usage++;
	return 0;
}

static void pm_runtime_set_suspended(struct device *dev)
{
	if (dev->error)
		dev->error = dev->active = 0;
}

#define pm_runtime_get_if_in_use(dev)		((dev)->active && (dev)->usage && (dev)->usage++)
#define pm_runtime_get_if_active(dev)		((dev)->active && ++(dev)->usage)
#define pm_runtime_put(dev)			((void)(dev)->usage--)
#define pm_runtime_put_autosuspend(dev)		((void)(dev)->usage--)

/* Controls: "val" is the value being set, "cur" the one that holds */
enum {
	V4L2_CID_LINK_FREQ, V4L2_CID_PIXEL_RATE, V4L2_CID_HBLANK, V4L2_CID_VBLANK, V4L2_CID_ANALOGUE_GAIN,
	V4L2_CID_EXPOSURE, V4L2_CID_TEST_PATTERN, V4L2_CID_HFLIP, V4L2_CID_VFLIP, CONTROLS
};
enum { V4L2_CTRL_FLAG_READ_ONLY = 1, V4L2_CTRL_FLAG_MODIFY_LAYOUT = 2, V4L2_CTRL_FLAG_GRABBED = 4 };

struct v4l2_ctrl {
	struct v4l2_ctrl_handler *handler;
	const struct v4l2_ctrl_ops { int (*s_ctrl)(struct v4l2_ctrl *ctrl); } *ops;
	u32 id, flags;
	s64 minimum, maximum, step, default_value, val, cur;
};
struct v4l2_ctrl_handler { struct v4l2_ctrl list[CONTROLS]; int error; };
struct v4l2_fwnode_device_properties { int none; };

static struct v4l2_ctrl *v4l2_ctrl_new_std(struct v4l2_ctrl_handler *hdl, const struct v4l2_ctrl_ops *ops, u32 id,
					   s64 min, s64 max, u64 step, s64 def)
{
	hdl->list[id] = (struct v4l2_ctrl){ hdl, ops, id, 0, min, max, step, def, def, def };
	return &hdl->list[id];
}

#define v4l2_ctrl_new_int_menu(hdl, ops, id, max, def, menu) v4l2_ctrl_new_std(hdl, ops, id, 0, max, 1, def)
#define v4l2_ctrl_new_std_menu_items(hdl, ops, id, max, skip, def, menu) v4l2_ctrl_new_std(hdl, ops, id, 0, max, 1, def)
#define v4l2_ctrl_new_fwnode_properties(hdl, ops, props) 0
#define v4l2_fwnode_device_parse(dev, props)	0
#define v4l2_ctrl_handler_init(hdl, n)		((void)0)
#define v4l2_ctrl_handler_free(hdl)		((void)0)

static int __v4l2_ctrl_s_ctrl(struct v4l2_ctrl *ctrl, s64 val)
{
	int ret;

	ctrl->val = val < ctrl->minimum ? ctrl->minimum : min(val, ctrl->maximum);
	if (ctrl->flags & V4L2_CTRL_FLAG_GRABBED)
		return -EBUSY;
	ret = ctrl->val == ctrl->cur ? 0 : ctrl->ops->s_ctrl(ctrl);
	if (!ret)
		ctrl->cur = ctrl->val;
	return ret;
}
#define __v4l2_ctrl_s_ctrl_int64 __v4l2_ctrl_s_ctrl

static int __v4l2_ctrl_modify_range(struct v4l2_ctrl *ctrl, s64 min, s64 max, u64 step, s64 def)
{
	ctrl->minimum = min;
	ctrl->maximum = max;
	ctrl->default_value = def;
	return __v4l2_ctrl_s_ctrl(ctrl, ctrl->cur);
}

static int __v4l2_ctrl_handler_setup(struct v4l2_ctrl_handler *hdl)
{
	int ret = 0;

	for (int i = 0; i < CONTROLS && !ret; i++) {
		hdl->list[i].val = hdl->list[i].cur;
		if (!(hdl->list[i].flags & V4L2_CTRL_FLAG_READ_ONLY))
			ret = hdl->list[i].ops->s_ctrl(&hdl->list[i]);
	}
	return ret;
}

static void __v4l2_ctrl_grab(struct v4l2_ctrl *ctrl, bool grabbed)
{
	ctrl->flags = (ctrl->flags & ~V4L2_CTRL_FLAG_GRABBED) | (grabbed ? V4L2_CTRL_FLAG_GRABBED : 0);
}

/* The subdevice */
enum { V4L2_SUBDEV_FORMAT_TRY, V4L2_SUBDEV_FORMAT_ACTIVE };
enum { V4L2_FIELD_NONE, V4L2_COLORSPACE_RAW, V4L2_YCBCR_ENC_601, V4L2_QUANTIZATION_FULL_RANGE, V4L2_XFER_FUNC_NONE };
enum {
	MEDIA_BUS_FMT_SGRBG10_1X10, MEDIA_BUS_FMT_SRGGB10_1X10, MEDIA_BUS_FMT_SBGGR10_1X10, MEDIA_BUS_FMT_SGBRG10_1X10
};
struct clk;
struct gpio_desc;
struct regulator_bulk_data { int none; };
struct media_pad { int none; };
struct v4l2_rect { int left, top; u32 width, height; };
struct v4l2_mbus_framefmt { u32 width, height, code, field, colorspace, ycbcr_enc, quantization, xfer_func; };
struct v4l2_subdev_format { u32 which, pad; struct v4l2_mbus_framefmt format; };
struct v4l2_subdev_state { struct v4l2_mbus_framefmt format; struct v4l2_rect crop; };
struct v4l2_subdev { struct v4l2_ctrl_handler *ctrl_handler; struct v4l2_subdev_state state; bool enabled; };

#define v4l2_subdev_state_get_format(state, pad)	(&(state)->format)
#define v4l2_subdev_state_get_crop(state, pad)		(&(state)->crop)
#define v4l2_subdev_get_locked_active_state(sd)		(&(sd)->state)
#define v4l2_subdev_is_streaming(sd)			((sd)->enabled)

#define AWAY(a, b)	((a) < (b) ? (b) - (a) : (a) - (b))
#define v4l2_find_nearest_size(modes, n, w_field, h_field, w, h) ({ \
	const __typeof__((modes)[0]) *best = (modes); \
	for (unsigned int i = 1; i < (n); i++) \
		if (AWAY((modes)[i].w_field, w) + AWAY((modes)[i].h_field, h) < \
		    AWAY(best->w_field, w) + AWAY(best->h_field, h)) \
			best = &(modes)[i]; \
	best; })

#include "driver.h"

/* The V4L2 core counts the stream as enabled until the driver says that it has stopped, but not to who stops it */
static int s_stream(struct v4l2_subdev *sd, bool on)
{
	int ret = -EALREADY;

	if (sd->enabled != on)
		ret = on ? s5kc505a_enable_streams(sd, &sd->state, 0, 1) : s5kc505a_disable_streams(sd, &sd->state, 0, 1);
	if (!ret)
		sd->enabled = on;
	return on ? ret : 0;
}

int main(int argc, char **argv)
{
	static struct device dev;
	static struct regmap map;
	static struct s5kc505a s = { .dev = &dev, .regmap = &map, .mode = s5kc505a_supported_modes };
	const struct v4l2_mbus_framefmt *declared = &s.sd.state.format;
	struct v4l2_subdev_format fmt = { V4L2_SUBDEV_FORMAT_TRY };

	s5kc505a_init_controls(&s);
	fmt.format.width = s.mode->width;
	fmt.format.height = s.mode->height;
	s5kc505a_set_pad_format(&s.sd, &s.sd.state, &fmt);

	for (int i = 1; i < argc; i++) {
		int ret = 0, val;

		broken = argv[i][strlen(argv[i]) - 1] == '!';
		if (!strncmp(argv[i], "start", 5)) {
			ret = s_stream(&s.sd, true);
		} else if (!strncmp(argv[i], "stop", 4)) {
			ret = s_stream(&s.sd, false);
		} else if (!strcmp(argv[i], "wait")) {	/* the second after which an unused sensor loses its power */
			if (!dev.usage) {
				dev.active = false;
				memset(&map, 0, sizeof(map));
			}
		} else if (sscanf(argv[i], "hflip=%d", &val) == 1) {
			ret = __v4l2_ctrl_s_ctrl(s.hflip, val);
		} else if (sscanf(argv[i], "vflip=%d", &val) == 1) {
			ret = __v4l2_ctrl_s_ctrl(s.vflip, val);
		} else if (sscanf(argv[i], "%ux%u", &fmt.format.width, &fmt.format.height) == 2) {
			fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
			ret = s5kc505a_set_pad_format(&s.sd, &s.sd.state, &fmt);
		} else {
			return 2;
		}

		printf("%d,%ux%u order %u exposure %d,", ret, declared->width, declared->height, declared->code,
		       (int)s.exposure->cur);
		if (map.at[0x0100])
			printf("%dx%d order %d exposure %d", SENSOR16(&map, 0x034c), SENSOR16(&map, 0x034e),
			       map.at[0x0101], SENSOR16(&map, 0x0202));
		printf("\n");
	}
	return 0;
}
