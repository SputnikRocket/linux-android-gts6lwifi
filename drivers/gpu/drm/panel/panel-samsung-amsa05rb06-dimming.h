/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PANEL_SAMSUNG_AMSA05RB06_DIMMING_H
#define PANEL_SAMSUNG_AMSA05RB06_DIMMING_H

#include <linux/types.h>

#define ANA38401_DIMMING_LEVELS		65
#define ANA38401_DIMMING_GAMMA_LEN	33	/* 11 bytes for each colour */

struct ana38401_level {
	u16 cd;		/* luminance */
	u16 aor;	/* AMOLED off ratio, in units of 4 lines */
	u8 elvss;	/* at normal temperature */
};

extern const struct ana38401_level ana38401_levels[ANA38401_DIMMING_LEVELS];

/*
 * Samsung's 256 brightness levels (its platform levels, 0 to 255): each
 * has the gamma and ELVSS of one of the levels above and an AOR of its own
 */
#define ANA38401_PLATFORM_LEVELS	256

struct ana38401_platform_level {
	u16 cd;		/* luminance */
	u16 aor;	/* AMOLED off ratio, in units of 4 lines */
	u8 level;	/* in ana38401_levels */
};

extern const struct ana38401_platform_level
	ana38401_platform_levels[ANA38401_PLATFORM_LEVELS];

/*
 * The high brightness mode: its steps above 360 nits, to 500, each for
 * Samsung's platform levels from the given one on (256 to 267 stay at 360
 * nits)
 */
#define ANA38401_HBM_LEVELS		8
#define ANA38401_HBM_PLATFORM_MAX	355

struct ana38401_hbm_level {
	u16 platform;	/* the lowest platform level for it */
	u16 cd;		/* luminance */
	u8 elvss;	/* at normal temperature */
};

extern const struct ana38401_hbm_level ana38401_hbm_levels[ANA38401_HBM_LEVELS];

/* The gamma at 360 nits, from the panel's calibration: its 33 bytes of MTP */
void ana38401_calibrated_gamma(const u8 *mtp, u8 *gamma);

/* The gamma for each level, the top one as ana38401_calibrated_gamma()'s */
int ana38401_dimming_gamma(const u8 *mtp,
			   u8 gamma[][ANA38401_DIMMING_GAMMA_LEN]);

/*
 * The gamma for each HBM level, from the calibration, the DDI's HBM gamma
 * (its 33 bytes) and the gamma at 360 nits
 */
void ana38401_hbm_gamma(const u8 *mtp, const u8 *hbm, const u8 *top,
			u8 gamma[][ANA38401_DIMMING_GAMMA_LEN]);

#endif
