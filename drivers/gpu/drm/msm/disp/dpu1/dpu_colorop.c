// SPDX-License-Identifier: GPL-2.0-only
/*
 * Color pipelines of the planes
 *
 * Some SSPPs can convert the colors of a layer before it is blended. What they
 * have depends on their type:
 *
 *  - VIG SSPPs have a CSC, which converts YUV to RGB, followed by the gamut
 *    block with a 1D and a 3D LUT. This is meant for tone mapping.
 *  - DMA SSPPs have a DGM block with a 1D LUT, a CSC and another 1D LUT. This
 *    is enough to map the gamut or the brightness of an SDR layer.
 *
 * A plane without a fixed SSPP has both pipelines, and gets an SSPP that fits
 * the one in use.
 */

#include <linux/atomic.h>
#include <linux/limits.h>
#include <linux/math.h>
#include <linux/math64.h>
#include <linux/slab.h>

#include <drm/drm_atomic.h>
#include <drm/drm_blend.h>
#include <drm/drm_color_mgmt.h>
#include <drm/drm_colorop.h>
#include <drm/drm_plane.h>
#include <drm/drm_property.h>

#include "dpu_colorop.h"
#include "dpu_kms.h"

#define DPU_COLOR_PIPELINE_OPS		3
#define DPU_MAX_COLOR_PIPELINES		2

/* 1.0 in the matrices of struct dpu_csc_cfg */
#define DPU_CSC_ONE			BIT(16)
/* The hardware's matrices are S4.9 */
#define DPU_CSC_STEP			BIT(7)
#define DPU_CSC_MAX			((s32)(8 * DPU_CSC_ONE - DPU_CSC_STEP))
/* Largest value and zero of the chroma of 10 bit colors */
#define DPU_COLOR_MAX			1023
#define DPU_CHROMA_ZERO			512

static const enum drm_colorop_type dpu_gamut_pipeline[DPU_COLOR_PIPELINE_OPS] = {
	DRM_COLOROP_CTM_3X4,
	DRM_COLOROP_1D_LUT,
	DRM_COLOROP_3D_LUT,
};

static const enum drm_colorop_type dpu_dgm_pipeline[DPU_COLOR_PIPELINE_OPS] = {
	DRM_COLOROP_1D_LUT,
	DRM_COLOROP_CTM_3X4,
	DRM_COLOROP_1D_LUT,
};

static const struct drm_colorop_funcs dpu_colorop_funcs = {
	.destroy = drm_colorop_destroy,
};

static int dpu_colorop_init(struct drm_plane *plane, struct drm_colorop *op,
			    enum drm_colorop_type type)
{
	switch (type) {
	case DRM_COLOROP_1D_LUT:
		return drm_plane_colorop_curve_1d_lut_init(plane->dev, op, plane,
				&dpu_colorop_funcs, DPU_SSPP_LUT_SIZE,
				DRM_COLOROP_LUT1D_INTERPOLATION_LINEAR,
				DRM_COLOROP_FLAG_ALLOW_BYPASS);
	case DRM_COLOROP_CTM_3X4:
		return drm_plane_colorop_ctm_3x4_init(plane->dev, op, plane,
				&dpu_colorop_funcs, DRM_COLOROP_FLAG_ALLOW_BYPASS);
	case DRM_COLOROP_3D_LUT:
		return drm_plane_colorop_3dlut_init(plane->dev, op, plane,
				&dpu_colorop_funcs, DPU_SSPP_GAMUT_LUT_SIZE,
				DRM_COLOROP_LUT3D_INTERPOLATION_TETRAHEDRAL,
				DRM_COLOROP_FLAG_ALLOW_BYPASS);
	default:
		return -EINVAL;
	}
}

/* Colorops that were added to the device are freed along with it */
static int dpu_colorop_init_pipeline(struct drm_plane *plane, const char *name,
				     const enum drm_colorop_type *types,
				     struct drm_prop_enum_list *pipeline)
{
	struct drm_colorop *op, *prev = NULL;
	int i, ret;

	for (i = 0; i < DPU_COLOR_PIPELINE_OPS; i++) {
		op = kzalloc_obj(*op);
		if (!op)
			return -ENOMEM;

		ret = dpu_colorop_init(plane, op, types[i]);
		if (ret) {
			if (!op->dev)
				kfree(op);
			return ret;
		}

		if (prev)
			drm_colorop_set_next_property(prev, op);
		else
			pipeline->type = op->base.id;
		prev = op;
	}

	pipeline->name = name;

	return 0;
}

/**
 * dpu_colorop_init_pipelines - add the color pipelines to a plane
 * @plane: plane to add them to
 * @gamut: whether the plane can use the gamut block of an SSPP
 * @dgm:   whether the plane can use the DGM block of an SSPP
 *
 * Return: 0 on success, a negative error code otherwise
 */
int dpu_colorop_init_pipelines(struct drm_plane *plane, bool gamut, bool dgm)
{
	struct drm_prop_enum_list pipelines[DPU_MAX_COLOR_PIPELINES];
	int num_pipelines = 0;
	int ret;

	if (gamut) {
		ret = dpu_colorop_init_pipeline(plane, "Gamut", dpu_gamut_pipeline,
						&pipelines[num_pipelines++]);
		if (ret)
			return ret;
	}

	if (dgm) {
		ret = dpu_colorop_init_pipeline(plane, "DGM", dpu_dgm_pipeline,
						&pipelines[num_pipelines++]);
		if (ret)
			return ret;
	}

	if (!num_pipelines)
		return 0;

	return drm_plane_create_color_pipeline_property(plane, pipelines,
							num_pipelines);
}

static u32 dpu_csc_round(s32 val)
{
	return round_down(val + (s32)DPU_CSC_STEP / 2, (s32)DPU_CSC_STEP);
}

static void dpu_csc_init(struct dpu_csc_cfg *csc)
{
	int i;

	memset(csc, 0, sizeof(*csc));

	for (i = 0; i < DPU_CSC_CLAMP_SIZE; i += 2) {
		csc->csc_pre_lv[i + 1] = DPU_COLOR_MAX;
		csc->csc_post_lv[i + 1] = DPU_COLOR_MAX;
	}
}

/* Get the matrix as S15.16, with a column for the offsets */
static int dpu_colorop_get_matrix(const struct drm_property_blob *blob,
				  s32 matrix[3][4])
{
	const struct drm_color_ctm_3x4 *ctm = blob->data;
	int i;

	for (i = 0; i < ARRAY_SIZE(ctm->matrix); i++) {
		s32 val = drm_color_ctm_s31_32_to_qm_n(ctm->matrix[i], 16, 16);

		if (val < -DPU_CSC_MAX || val > DPU_CSC_MAX)
			return -EINVAL;

		matrix[i / 4][i % 4] = val;
	}

	return 0;
}

/*
 * The colors of a YUV framebuffer are Cr, Y and Cb in the place of R, G and B.
 *
 * The CSC adds an offset to its input. It could also add one to its output, but
 * by then it has clipped the colors. So only accept what the input's offsets
 * can do: those of the chroma are known, and that of the luma follows from the
 * matrix.
 */
static int dpu_colorop_get_yuv_csc(const struct drm_property_blob *blob,
				   struct dpu_csc_cfg *csc)
{
	s64 min = S64_MAX, max = S64_MIN;
	s32 matrix[3][4];
	int i, ret;

	ret = dpu_colorop_get_matrix(blob, matrix);
	if (ret)
		return ret;

	dpu_csc_init(csc);

	for (i = 0; i < 3; i++) {
		s32 cr = matrix[i][0], y = matrix[i][1], cb = matrix[i][2];
		s64 offset;

		if (y <= 0)
			return -EINVAL;

		csc->csc_mv[i * 3] = dpu_csc_round(y);
		csc->csc_mv[i * 3 + 1] = dpu_csc_round(cb);
		csc->csc_mv[i * 3 + 2] = dpu_csc_round(cr);

		offset = (s64)matrix[i][3] * DPU_COLOR_MAX +
			 ((s64)cr + cb) * DPU_CHROMA_ZERO;
		offset = div_s64(offset * 16, y);
		min = min(min, offset);
		max = max(max, offset);
	}

	/* In 1/16 of a 10 bit step */
	if (max - min > 8 || min < -16 * DPU_COLOR_MAX || max > 16 * DPU_COLOR_MAX)
		return -EINVAL;

	csc->csc_pre_bv[0] = (u16)div_s64(min + max + (min < 0 ? -16 : 16), 32);
	csc->csc_pre_bv[1] = (u16)-DPU_CHROMA_ZERO;
	csc->csc_pre_bv[2] = (u16)-DPU_CHROMA_ZERO;

	return 0;
}

static int dpu_colorop_get_rgb_csc(const struct drm_property_blob *blob,
				   struct dpu_csc_cfg *csc)
{
	s32 matrix[3][4];
	int i, j, ret;

	ret = dpu_colorop_get_matrix(blob, matrix);
	if (ret)
		return ret;

	dpu_csc_init(csc);

	for (i = 0; i < 3; i++) {
		if (matrix[i][3])
			return -EINVAL;

		for (j = 0; j < 3; j++)
			csc->csc_mv[i * 3 + j] = dpu_csc_round(matrix[i][j]);
	}

	return 0;
}

static void dpu_colorop_set_lut(struct dpu_plane_lut *lut,
				struct drm_property_blob *blob)
{
	static atomic64_t last_seq = ATOMIC64_INIT(0);

	if (lut->blob == blob)
		return;

	lut->blob = blob;
	lut->seq = blob ? atomic64_inc_return(&last_seq) : 0;
}

static struct drm_property_blob *
dpu_colorop_get_data(struct drm_atomic_commit *state, struct drm_colorop *op)
{
	const struct drm_colorop_state *op_state;

	op_state = drm_atomic_get_new_colorop_state(state, op);
	if (!op_state)
		op_state = op->state;

	return op_state->bypass ? NULL : op_state->data;
}

static int dpu_colorop_check_gamut(struct drm_property_blob *data[],
				   bool yuv, struct dpu_plane_color *color)
{
	int ret;

	/* The planes are blended as RGB */
	if (yuv != !!data[0])
		return -EINVAL;

	if (data[0]) {
		ret = dpu_colorop_get_yuv_csc(data[0], &color->csc);
		if (ret)
			return ret;
		color->has_csc = true;
	}

	dpu_colorop_set_lut(&color->lut, data[1]);
	dpu_colorop_set_lut(&color->gamut_lut, data[2]);
	dpu_colorop_set_lut(&color->post_lut, NULL);

	if (data[1] || data[2])
		color->block = DPU_SSPP_COLOR_GAMUT;

	return 0;
}

static int dpu_colorop_check_dgm(struct drm_property_blob *data[],
				 bool yuv, struct dpu_plane_color *color)
{
	int ret;

	if (yuv)
		return -EINVAL;

	/* The channels share the LUTs of this block */
	if (drm_color_lut32_check(data[0], DRM_COLOR_LUT_EQUAL_CHANNELS) ||
	    drm_color_lut32_check(data[2], DRM_COLOR_LUT_EQUAL_CHANNELS))
		return -EINVAL;

	if (data[1]) {
		ret = dpu_colorop_get_rgb_csc(data[1], &color->csc);
		if (ret)
			return ret;
		color->has_csc = true;
	}

	dpu_colorop_set_lut(&color->lut, data[0]);
	dpu_colorop_set_lut(&color->gamut_lut, NULL);
	dpu_colorop_set_lut(&color->post_lut, data[2]);

	if (data[0] || data[1] || data[2])
		color->block = DPU_SSPP_COLOR_DGM;

	return 0;
}

/**
 * dpu_colorop_atomic_check - check the color pipeline of a plane
 * @plane_state: new state of the plane
 * @state:       commit that the state belongs to
 * @yuv:         whether the framebuffer is YUV
 * @has_alpha:   whether the framebuffer has an alpha channel
 * @color:       filled in with what the pipeline asks for. Has to hold what the
 *               plane's previous state asked for.
 *
 * Return: 0 on success, a negative error code otherwise
 */
int dpu_colorop_atomic_check(struct drm_plane_state *plane_state,
			     struct drm_atomic_commit *state, bool yuv,
			     bool has_alpha, struct dpu_plane_color *color)
{
	struct drm_property_blob *data[DPU_COLOR_PIPELINE_OPS] = { };
	struct drm_colorop *pipeline = plane_state->color_pipeline;
	struct drm_colorop *op;
	int i, ret;

	if (!pipeline || !plane_state->visible) {
		memset(color, 0, sizeof(*color));
		return 0;
	}

	for (op = pipeline, i = 0; op && i < ARRAY_SIZE(data); op = op->next, i++)
		data[i] = dpu_colorop_get_data(state, op);

	color->block = DPU_SSPP_COLOR_NONE;
	color->has_csc = false;

	/* The type of the first colorop tells the pipelines apart */
	if (pipeline->type == dpu_gamut_pipeline[0])
		ret = dpu_colorop_check_gamut(data, yuv, color);
	else
		ret = dpu_colorop_check_dgm(data, yuv, color);
	if (ret) {
		drm_dbg_atomic(plane_state->plane->dev,
			       "[PLANE:%d:%s] unsupported color pipeline\n",
			       plane_state->plane->base.id,
			       plane_state->plane->name);
		return ret;
	}

	color->unpremult = color->block != DPU_SSPP_COLOR_NONE && has_alpha &&
		plane_state->pixel_blend_mode == DRM_MODE_BLEND_PREMULTI;

	return 0;
}

static void dpu_colorop_get_hw_lut(const struct dpu_plane_lut *lut,
				   struct dpu_sspp_lut *hw_lut)
{
	hw_lut->entries = lut->blob ? lut->blob->data : NULL;
	hw_lut->seq = lut->seq;
}

/**
 * dpu_colorop_get_hw_cfg - get the configuration of an SSPP's color block
 * @color: what the color pipeline of a plane asks for
 * @cfg:   filled in with the configuration
 */
void dpu_colorop_get_hw_cfg(const struct dpu_plane_color *color,
			    struct dpu_sspp_color_cfg *cfg)
{
	cfg->block = color->block;
	cfg->unpremult = color->unpremult;
	cfg->csc = color->has_csc ? &color->csc : NULL;
	dpu_colorop_get_hw_lut(&color->lut, &cfg->lut);
	dpu_colorop_get_hw_lut(&color->gamut_lut, &cfg->gamut_lut);
	dpu_colorop_get_hw_lut(&color->post_lut, &cfg->post_lut);
}
