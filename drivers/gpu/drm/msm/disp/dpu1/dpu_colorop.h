/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _DPU_COLOROP_H_
#define _DPU_COLOROP_H_

#include <linux/types.h>

#include "dpu_hw_mdss.h"
#include "dpu_hw_sspp.h"

struct drm_atomic_commit;
struct drm_colorop;
struct drm_plane;
struct drm_plane_state;
struct drm_property_blob;

/**
 * struct dpu_plane_lut - LUT of a plane's color pipeline
 * @blob: contents, owned by the state of the colorop, NULL if not in use
 * @seq:  identifies the contents, to load them into the hardware only once
 */
struct dpu_plane_lut {
	struct drm_property_blob *blob;
	u64 seq;
};

/**
 * struct dpu_plane_color - what the color pipeline of a plane asks for
 * @block:     color block of the SSPP that the plane needs
 * @unpremult: undo the premultiplication by alpha before the color block
 * @has_csc:   whether @csc is in use
 * @csc:       matrix, for the YUV conversion or for the DGM block
 * @lut:       1D LUT, ahead of the DGM block's matrix
 * @gamut_lut: 3D LUT of the gamut block
 * @post_lut:  1D LUT behind the DGM block's matrix
 */
struct dpu_plane_color {
	enum dpu_sspp_color_block block;
	bool unpremult;
	bool has_csc;
	struct dpu_csc_cfg csc;
	struct dpu_plane_lut lut;
	struct dpu_plane_lut gamut_lut;
	struct dpu_plane_lut post_lut;
};

int dpu_colorop_init_pipelines(struct drm_plane *plane, bool gamut, bool dgm);
int dpu_colorop_atomic_check(struct drm_plane_state *plane_state,
			     struct drm_atomic_commit *state, bool yuv,
			     bool has_alpha, struct dpu_plane_color *color);
void dpu_colorop_get_hw_cfg(const struct dpu_plane_color *color,
			    struct dpu_sspp_color_cfg *cfg);

#endif /* _DPU_COLOROP_H_ */
