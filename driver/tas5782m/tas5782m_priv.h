/* SPDX-License-Identifier: GPL-2.0-only */
/* SPDX-FileCopyrightText: rickx (https://github.com/rickx/ubuntu-thinksmart) */
/* SPDX-FileCopyrightText: 2026 Andrea Mattera (modifications, see README.md) */
#ifndef _TAS5782M_PRIV_H
#define _TAS5782M_PRIV_H

#include <linux/i2c.h>
#include <linux/regmap.h>
#include <linux/gpio/consumer.h>
#include <linux/regulator/consumer.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>

#include "tas5782m.h"

/* The I2C errors of the sequence of writes under way: tas5782m_report() makes one line of them. */
struct tas5782m_i2c_errors {
	int                       writes;          /* so far */
	int                       failed;          /* did not get through at first */
	int                       lost;            /* did not get through at all */
	int                       in_a_row;        /* the last ones, lost one after the other */
	bool                      stuck;           /* a timeout: the rest is not sent */
	int                       first;           /* the first that failed: its place, */
	u8                        first_reg;       /* register, value and error */
	u8                        first_val;
	int                       first_err;
};

/* Private per-chip state shared by core and debug translation units. */
struct tas5782m_priv {
	struct i2c_client        *client;
	struct regmap            *regmap;
	struct regulator         *pvdd;
	struct gpio_desc         *gpio_pdn;

	char                      dsp_config_name[64];
	u8                       *dsp_cfg_data;
	size_t                    dsp_cfg_len;

	int                       vol[2];
	bool                      is_powered;
	bool                      is_muted;
	bool                      stream_active;   /* trigger(START) .. DAPM PRE_PMD */
	bool                      load_lossy;      /* the last load lost writes to the end */
	u32                       fine_vol_base[2]; /* fine volume of the firmware (Q9.23) */

	struct work_struct        work;
	struct delayed_work       standby_work;    /* delayed standby after the stream */
	struct mutex              lock;
	struct tas5782m_i2c_errors err;
	struct tas5782m_dbg_state dbg;
};

#endif /* _TAS5782M_PRIV_H */
