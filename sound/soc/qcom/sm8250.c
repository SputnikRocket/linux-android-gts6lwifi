// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2020, Linaro Limited

#include <dt-bindings/sound/qcom,q6afe.h>
#include <linux/bits.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <linux/soundwire/sdw.h>
#include <sound/jack.h>
#include <linux/input-event-codes.h>
#include <sound/cs48l32.h>
#include "qdsp6/q6afe.h"
#include "common.h"
#include "usb_offload_utils.h"
#include "sdw.h"

#define MI2S_BCLK_RATE		1536000

/*
 * A CS48L32 or CS48L33 on an I2S port runs its SYSCLK from its FLL, locked
 * to the port's bit clock
 */
#define CS48L32_DAI_NAME	"cs48l32-asp1"
#define CS48L32_VOICE_DAI_NAME	"cs48l32-dsp-voicectrl2"
#define CS48L32_FLL_RATE	49152000
#define CS48L32_MCLK1_RATE	32768
#define CS48L32_SYSCLK_RATE	98304000

/*
 * TDM: 8 slots of 32 bits, one slot for each codec of the link, in the
 * order the link lists them, each with a 24-bit sample at its start. The
 * DSP maps channels to slots by their byte offset in the frame.
 */
#define TDM_SLOTS		8
#define TDM_SLOT_WIDTH		32
#define TDM_BCLK_RATE		(48000 * TDM_SLOTS * TDM_SLOT_WIDTH)
#define TDM_INTERFACES		5

static const unsigned int tdm_slot_offset[TDM_SLOTS] = {
	0, 4, 8, 12, 16, 20, 24, 28,
};

struct sm8250_snd_data {
	bool stream_prepared[AFE_PORT_MAX];
	struct snd_soc_card *card;
	struct snd_soc_jack jack;
	struct snd_soc_jack usb_offload_jack;
	bool usb_offload_jack_setup;
	struct snd_soc_jack dp_jack;
	bool jack_setup;
	/* Streams on Quinary MI2S, whose playback and capture share a clock */
	unsigned int quin_mi2s_clk_count;
	unsigned int quin_mi2s_bclk;
	/* The codec's bit clock, and whether its DSP needs a clock without it */
	struct mutex codec_clk_lock;
	unsigned int codec_bclk;
	bool codec_needs_clk;
	/* Streams on each TDM interface, whose ports share a clock */
	unsigned int tdm_clk_count[TDM_INTERFACES];
};

static int sm8250_snd_init(struct snd_soc_pcm_runtime *rtd)
{
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	switch (cpu_dai->id) {
	case DISPLAY_PORT_RX:
		return qcom_snd_dp_jack_setup(rtd, &data->dp_jack, 0);
	case USB_RX:
		return qcom_snd_usb_offload_jack_setup(rtd, &data->usb_offload_jack,
						       &data->usb_offload_jack_setup);
	default:
		return qcom_snd_wcd_jack_setup(rtd, &data->jack, &data->jack_setup);
	}
}

static void sm8250_snd_exit(struct snd_soc_pcm_runtime *rtd)
{
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	if (cpu_dai->id == USB_RX)
		qcom_snd_usb_offload_jack_remove(rtd,
						 &data->usb_offload_jack_setup);

}

/* The bit clock of a TDM interface, or 0 for another port */
static unsigned int sm8250_tdm_ibit_clk(unsigned int id)
{
	switch (id) {
	case PRIMARY_TDM_RX_0 ... PRIMARY_TDM_TX_7:
		return Q6AFE_LPASS_CLK_ID_PRI_TDM_IBIT;
	case SECONDARY_TDM_RX_0 ... SECONDARY_TDM_TX_7:
		return Q6AFE_LPASS_CLK_ID_SEC_TDM_IBIT;
	case TERTIARY_TDM_RX_0 ... TERTIARY_TDM_TX_7:
		return Q6AFE_LPASS_CLK_ID_TER_TDM_IBIT;
	case QUATERNARY_TDM_RX_0 ... QUATERNARY_TDM_TX_7:
		return Q6AFE_LPASS_CLK_ID_QUAD_TDM_IBIT;
	case QUINARY_TDM_RX_0 ... QUINARY_TDM_TX_7:
		return Q6AFE_LPASS_CLK_ID_QUIN_TDM_IBIT;
	default:
		return 0;
	}
}

static bool sm8250_is_cs48l32(struct snd_soc_dai *codec_dai)
{
	return !strcmp(codec_dai->name, CS48L32_DAI_NAME);
}

static int sm8250_be_hw_params_fixup(struct snd_soc_pcm_runtime *rtd,
				     struct snd_pcm_hw_params *params)
{
	struct snd_interval *rate = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval *channels = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_CHANNELS);
	struct snd_mask *fmt = hw_param_mask(params, SNDRV_PCM_HW_PARAM_FORMAT);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	/* q6asm streams have their 24-bit samples in S32_LE */
	bool is_24_bit = snd_mask_test_format(fmt, SNDRV_PCM_FORMAT_S32_LE);

	/*
	 * DisplayPort: as the stream that starts it, which knows what the
	 * display takes, up to 7.1 at 192 kHz and 24 bits. A compressed stream
	 * has no parameters here (soc_compr_set_params_fe()), and gets those
	 * below.
	 */
	if (cpu_dai->id == DISPLAY_PORT_RX && rate->max) {
		channels->min = max(channels->min, 2U);
		channels->max = max(channels->max, 2U);
		if (is_24_bit) {
			snd_mask_none(fmt);
			snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S24_LE);
		}
		return 0;
	}

	/*
	 * The CS48L32's microphones: 24 bits and 96 kHz for a stream that asks
	 * for them, and otherwise the usual format
	 */
	if (cpu_dai->id == QUINARY_MI2S_TX && sm8250_is_cs48l32(codec_dai)) {
		rate->min = rate->max = rate->min > 48000 ? 96000 : 48000;
		channels->min = channels->max = 2;
		snd_mask_none(fmt);
		snd_mask_set_format(fmt, is_24_bit ? SNDRV_PCM_FORMAT_S24_LE :
						     SNDRV_PCM_FORMAT_S16_LE);
		return 0;
	}

	rate->min = rate->max = 48000;

	/*
	 * TDM: a channel for each codec, in its 32-bit slot, which has room
	 * for 24 bits whatever the streams' samples have
	 */
	if (sm8250_tdm_ibit_clk(cpu_dai->id)) {
		channels->min = channels->max = rtd->dai_link->num_codecs;
		snd_mask_none(fmt);
		snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S24_LE);
		return 0;
	}

	channels->min = channels->max = 2;
	snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S16_LE);

	return 0;
}

/*
 * The codec's clocks, with codec_clk_lock held: locked to the bit clock while
 * that runs, and otherwise to the board's 32 kHz clock while its DSP listens
 * by itself
 */
static int sm8250_cs48l32_set_clk(struct snd_soc_component *component,
				  struct sm8250_snd_data *data)
{
	unsigned int fref, fout = CS48L32_FLL_RATE;
	int ret, source;

	if (data->codec_bclk) {
		source = CS48L32_FLL_SRC_ASP1_BCLK;
		fref = data->codec_bclk;
	} else if (data->codec_needs_clk) {
		source = CS48L32_FLL_SRC_MCLK1;
		fref = CS48L32_MCLK1_RATE;
	} else {
		source = CS48L32_FLL_SRC_NONE;
		fref = 0;
		fout = 0;
	}

	ret = snd_soc_component_set_pll(component, CS48L32_FLL1_REFCLK, source,
					fref, fout);
	if (ret || !fout)
		return ret;

	return snd_soc_component_set_sysclk(component, CS48L32_CLK_SYSCLK_1,
					    CS48L32_CLK_SRC_FLL1,
					    CS48L32_SYSCLK_RATE,
					    SND_SOC_CLOCK_IN);
}

/* The codec's port has a bit clock now, or none (0) */
static int sm8250_cs48l32_set_bclk(struct snd_soc_dai *codec_dai,
				   struct sm8250_snd_data *data,
				   unsigned int bclk)
{
	if (!sm8250_is_cs48l32(codec_dai))
		return 0;

	guard(mutex)(&data->codec_clk_lock);

	data->codec_bclk = bclk;

	return sm8250_cs48l32_set_clk(codec_dai->component, data);
}

static int sm8250_cs48l32_fll_event(struct snd_soc_dapm_widget *w,
				    struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(component->card);

	guard(mutex)(&data->codec_clk_lock);

	data->codec_needs_clk = SND_SOC_DAPM_EVENT_ON(event);

	return sm8250_cs48l32_set_clk(component, data);
}

static const struct snd_soc_dapm_widget sm8250_cs48l32_widgets[] = {
	SND_SOC_DAPM_SUPPLY("FLL1", SND_SOC_NOPM, 0, 0, sm8250_cs48l32_fll_event,
			    SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
};

static const struct snd_soc_dapm_route sm8250_cs48l32_routes[] = {
	{ "SYSCLK", NULL, "FLL1" },
};

/* The codec's hotword stream, from its own DSP, which the ADSP has no part in */
static int sm8250_cs48l32_voice_init(struct snd_soc_pcm_runtime *rtd)
{
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	struct snd_soc_dapm_context *dapm;
	int ret;

	if (strcmp(codec_dai->name, CS48L32_VOICE_DAI_NAME))
		return 0;

	dapm = snd_soc_component_to_dapm(codec_dai->component);
	ret = snd_soc_dapm_new_controls(dapm, sm8250_cs48l32_widgets,
					ARRAY_SIZE(sm8250_cs48l32_widgets));
	if (ret)
		return ret;

	return snd_soc_dapm_add_routes(dapm, sm8250_cs48l32_routes,
				       ARRAY_SIZE(sm8250_cs48l32_routes));
}

static int sm8250_quin_mi2s_clk_enable(struct snd_pcm_substream *substream,
				       struct sm8250_snd_data *data,
				       unsigned int bclk)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	int ret;

	ret = snd_soc_dai_set_sysclk(cpu_dai, Q6AFE_LPASS_CLK_ID_QUI_MI2S_IBIT,
				     bclk, substream->stream);
	if (ret)
		return ret;

	ret = sm8250_cs48l32_set_bclk(codec_dai, data, bclk);
	if (ret) {
		dev_err(rtd->dev, "cannot clock the codec: %d\n", ret);
		sm8250_cs48l32_set_bclk(codec_dai, data, 0);
		snd_soc_dai_set_sysclk(cpu_dai, Q6AFE_LPASS_CLK_ID_QUI_MI2S_IBIT,
				       0, substream->stream);
		return ret;
	}

	data->quin_mi2s_bclk = bclk;

	return 0;
}

static void sm8250_quin_mi2s_clk_disable(struct snd_pcm_substream *substream,
					 struct sm8250_snd_data *data)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	if (!data->quin_mi2s_bclk)
		return;

	sm8250_cs48l32_set_bclk(snd_soc_rtd_to_codec(rtd, 0), data, 0);
	snd_soc_dai_set_sysclk(cpu_dai, Q6AFE_LPASS_CLK_ID_QUI_MI2S_IBIT, 0,
			       substream->stream);
	data->quin_mi2s_bclk = 0;
}

/*
 * Quinary MI2S: the bit clock runs from the first stream's start to the
 * last one's end, and the codec's clocks with it
 */
static int sm8250_quin_mi2s_start(struct snd_pcm_substream *substream,
				  struct sm8250_snd_data *data)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	int ret;

	snd_soc_dai_set_fmt(cpu_dai, SND_SOC_DAIFMT_BP_FP);
	snd_soc_dai_set_fmt(codec_dai, SND_SOC_DAIFMT_BC_FC |
			    SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S);

	if (data->quin_mi2s_clk_count++)
		return 0;

	ret = sm8250_quin_mi2s_clk_enable(substream, data, MI2S_BCLK_RATE);
	if (ret)
		data->quin_mi2s_clk_count--;

	return ret;
}

/*
 * The bit clock follows the format: two slots, of 32 bits for 24-bit samples.
 * That of a stream in the other direction can't change.
 */
static int sm8250_quin_mi2s_hw_params(struct snd_pcm_substream *substream,
				      struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	unsigned int bclk = params_rate(params) * 2 *
			    params_physical_width(params);

	if (!sm8250_is_cs48l32(snd_soc_rtd_to_codec(rtd, 0)) ||
	    bclk == data->quin_mi2s_bclk)
		return 0;

	if (data->quin_mi2s_clk_count > 1)
		return -EBUSY;

	sm8250_quin_mi2s_clk_disable(substream, data);

	return sm8250_quin_mi2s_clk_enable(substream, data, bclk);
}

static void sm8250_quin_mi2s_stop(struct snd_pcm_substream *substream,
				  struct sm8250_snd_data *data)
{
	if (--data->quin_mi2s_clk_count)
		return;

	sm8250_quin_mi2s_clk_disable(substream, data);
}

/* The streams on a TDM port's interface. Its bit clock IDs are in pairs. */
static unsigned int *sm8250_tdm_clk_count(struct sm8250_snd_data *data,
					  unsigned int clk_id)
{
	unsigned int i = (clk_id - Q6AFE_LPASS_CLK_ID_PRI_TDM_IBIT) / 2;

	return &data->tdm_clk_count[i];
}

/*
 * TDM: the bit clock runs from the start of the interface's first stream to
 * the end of its last one
 */
static int sm8250_tdm_start(struct snd_pcm_substream *substream,
			    struct sm8250_snd_data *data)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	unsigned int clk_id = sm8250_tdm_ibit_clk(cpu_dai->id);
	unsigned int *count = sm8250_tdm_clk_count(data, clk_id);
	struct snd_soc_dai *codec_dai;
	int i, ret;

	/* DSP_A: the frame sync pulse one bit clock before slot 0 */
	for_each_rtd_codec_dais(rtd, i, codec_dai)
		snd_soc_dai_set_fmt(codec_dai, SND_SOC_DAIFMT_BC_FC |
				    SND_SOC_DAIFMT_NB_NF |
				    SND_SOC_DAIFMT_DSP_A);

	if (*count == 0) {
		ret = snd_soc_dai_set_sysclk(cpu_dai, clk_id, TDM_BCLK_RATE,
					     substream->stream);
		if (ret)
			return ret;
	}
	(*count)++;

	return 0;
}

static void sm8250_tdm_stop(struct snd_pcm_substream *substream,
			    struct sm8250_snd_data *data)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	unsigned int clk_id = sm8250_tdm_ibit_clk(cpu_dai->id);

	if (--*sm8250_tdm_clk_count(data, clk_id))
		return;

	snd_soc_dai_set_sysclk(cpu_dai, clk_id, 0, substream->stream);
}

static int sm8250_snd_startup(struct snd_pcm_substream *substream)
{
	unsigned int fmt = SND_SOC_DAIFMT_BP_FP;
	unsigned int codec_dai_fmt = SND_SOC_DAIFMT_BC_FC;
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	int ret;

	if (sm8250_tdm_ibit_clk(cpu_dai->id)) {
		ret = sm8250_tdm_start(substream, data);
		if (ret)
			return ret;
		return qcom_snd_sdw_startup(substream);
	}

	switch (cpu_dai->id) {
	case PRIMARY_MI2S_RX:
		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_PRI_MI2S_IBIT,
			MI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		snd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
		break;
	case SECONDARY_MI2S_RX:
		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_SEC_MI2S_IBIT,
			MI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		snd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
		break;
	case TERTIARY_MI2S_RX:
		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_TER_MI2S_IBIT,
			MI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		snd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
		break;
	case QUINARY_MI2S_RX:
	case QUINARY_MI2S_TX:
		ret = sm8250_quin_mi2s_start(substream, data);
		if (ret)
			return ret;
		break;
	case LPI_MI2S_RX_0:
		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_INT0_MI2S_IBIT,
			MI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		snd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
		break;
	case LPI_MI2S_TX_3:
		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_INT3_MI2S_IBIT,
			MI2S_BCLK_RATE, SNDRV_PCM_STREAM_CAPTURE);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		snd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
		break;
	default:
		break;
	}

	return qcom_snd_sdw_startup(substream);
}

static void sm8250_snd_shutdown(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);

	if (sm8250_tdm_ibit_clk(cpu_dai->id))
		sm8250_tdm_stop(substream, data);

	switch (cpu_dai->id) {
	case QUINARY_MI2S_RX:
	case QUINARY_MI2S_TX:
		sm8250_quin_mi2s_stop(substream, data);
		break;
	default:
		break;
	}

	qcom_snd_sdw_shutdown(substream);
}

static int sm8250_tdm_hw_params(struct snd_pcm_substream *substream,
				struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	bool playback = substream->stream == SNDRV_PCM_STREAM_PLAYBACK;
	unsigned int channels = params_channels(params);
	unsigned int mask = GENMASK(channels - 1, 0);
	struct snd_soc_dai *codec_dai;
	unsigned int slot;
	int i, ret;

	if (channels > TDM_SLOTS)
		return -EINVAL;

	ret = snd_soc_dai_set_tdm_slot(cpu_dai, playback ? 0 : mask,
				       playback ? mask : 0, TDM_SLOTS,
				       TDM_SLOT_WIDTH);
	if (ret)
		return ret;

	if (playback)
		ret = snd_soc_dai_set_channel_map(cpu_dai, 0, NULL, channels,
						  tdm_slot_offset);
	else
		ret = snd_soc_dai_set_channel_map(cpu_dai, channels,
						  tdm_slot_offset, 0, NULL);
	if (ret)
		return ret;

	/*
	 * Each codec on its slot, clocked by the bit clock. The codecs take
	 * the samples' width from hw_params: tell them the slots' too.
	 */
	for_each_rtd_codec_dais(rtd, i, codec_dai) {
		slot = i;

		ret = snd_soc_dai_set_tdm_slot(codec_dai,
					       playback ? 0 : BIT(slot),
					       playback ? BIT(slot) : 0,
					       TDM_SLOTS, TDM_SLOT_WIDTH);
		if (ret && ret != -ENOTSUPP)
			return ret;

		ret = snd_soc_dai_set_sysclk(codec_dai, 0, TDM_BCLK_RATE,
					     SND_SOC_CLOCK_IN);
		if (ret && ret != -ENOTSUPP)
			return ret;

		ret = snd_soc_component_set_sysclk(codec_dai->component, 0, 0,
						   TDM_BCLK_RATE,
						   SND_SOC_CLOCK_IN);
		if (ret && ret != -ENOTSUPP)
			return ret;

		if (playback)
			ret = snd_soc_dai_set_channel_map(codec_dai, 0, NULL,
							  1, &slot);
		else
			ret = snd_soc_dai_set_channel_map(codec_dai, 1, &slot,
							  0, NULL);
		if (ret && ret != -ENOTSUPP)
			return ret;
	}

	return 0;
}

static int sm8250_snd_hw_params(struct snd_pcm_substream *substream,
				struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	if (sm8250_tdm_ibit_clk(cpu_dai->id))
		return sm8250_tdm_hw_params(substream, params);

	switch (cpu_dai->id) {
	case QUINARY_MI2S_RX:
	case QUINARY_MI2S_TX:
		return sm8250_quin_mi2s_hw_params(substream, params);
	default:
		return 0;
	}
}

static int sm8250_snd_prepare(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);

	return qcom_snd_sdw_prepare(substream, &data->stream_prepared[cpu_dai->id]);
}

static int sm8250_snd_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	return qcom_snd_sdw_hw_free(substream, &data->stream_prepared[cpu_dai->id]);
}

static const struct snd_soc_ops sm8250_be_ops = {
	.startup = sm8250_snd_startup,
	.hw_params = sm8250_snd_hw_params,
	.shutdown = sm8250_snd_shutdown,
	.hw_free = sm8250_snd_hw_free,
	.prepare = sm8250_snd_prepare,
};

static void sm8250_add_be_ops(struct snd_soc_card *card)
{
	struct snd_soc_dai_link *link;
	int i;

	for_each_card_prelinks(card, i, link) {
		if (link->no_pcm == 1) {
			link->init = sm8250_snd_init;
			link->exit = sm8250_snd_exit;
			link->be_hw_params_fixup = sm8250_be_hw_params_fixup;
			link->ops = &sm8250_be_ops;
		} else if (!link->dynamic) {
			link->init = sm8250_cs48l32_voice_init;
		}
	}
}

static int sm8250_platform_probe(struct platform_device *pdev)
{
	struct snd_soc_card *card;
	struct sm8250_snd_data *data;
	struct device *dev = &pdev->dev;
	int ret;

	card = devm_kzalloc(dev, sizeof(*card), GFP_KERNEL);
	if (!card)
		return -ENOMEM;

	card->owner = THIS_MODULE;
	/* Allocate the private data */
	data = devm_kzalloc(dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	ret = devm_mutex_init(dev, &data->codec_clk_lock);
	if (ret)
		return ret;

	card->dev = dev;
	dev_set_drvdata(dev, card);
	snd_soc_card_set_drvdata(card, data);
	ret = qcom_snd_parse_of(card);
	if (ret)
		return ret;

	card->driver_name = of_device_get_match_data(dev);
	sm8250_add_be_ops(card);
	return devm_snd_soc_register_card(dev, card);
}

static const struct of_device_id snd_sm8250_dt_match[] = {
	{ .compatible = "fairphone,fp4-sndcard", .data = "sm7225" },
	{ .compatible = "fairphone,fp5-sndcard", .data = "qcm6490" },
	{ .compatible = "qcom,qrb2210-sndcard", .data = "qcm2290" },
	{ .compatible = "qcom,qrb4210-rb2-sndcard", .data = "sm4250" },
	{ .compatible = "qcom,qrb5165-rb5-sndcard", .data = "sm8250" },
	{ .compatible = "qcom,sdm660-sndcard", .data = "sdm660" },
	{ .compatible = "qcom,sm8150-sndcard", .data = "sm8150" },
	{ .compatible = "qcom,sm8250-sndcard", .data = "sm8250" },
	{}
};

MODULE_DEVICE_TABLE(of, snd_sm8250_dt_match);

static struct platform_driver snd_sm8250_driver = {
	.probe  = sm8250_platform_probe,
	.driver = {
		.name = "snd-sm8250",
		.of_match_table = snd_sm8250_dt_match,
	},
};
module_platform_driver(snd_sm8250_driver);
MODULE_AUTHOR("Srinivas Kandagatla <srinivas.kandagatla@linaro.org");
MODULE_DESCRIPTION("SM8250 ASoC Machine Driver");
MODULE_LICENSE("GPL");
