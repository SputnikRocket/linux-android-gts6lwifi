// SPDX-License-Identifier: GPL-2.0-only
/*
 * Samsung Galaxy Tab S6 Wi-Fi (gts6lwifi): the display, from the bootloader
 * to the MSM display driver
 *
 * The bootloader leaves the panel lit, refreshed from its splash framebuffer
 * by the display engine. This driver takes that over early in the boot, and
 * sets the display up again from the start, as the MSM driver does: it stops
 * the bootloader's refresh, switches the panel off, sets up the DSI PHYs and
 * their PLL, the DSI controllers, the display engine (DPU) and the panel,
 * and only then registers the framebuffer for simpledrm. The kernel's
 * console thus never shows on a display in a state the bootloader chose.
 *
 * The MSM driver is a module, loaded much later. As its driver is about to
 * bind to the display subsystem, this one switches the panel off, stops all
 * it started and lets go of every resource, so that the MSM driver always
 * finds the display off and idle.
 *
 * The register sequences are those of the MSM driver (drivers/gpu/drm/msm):
 * dsi/phy/dsi_phy_7nm.c and dsi/dsi_host.c, and disp/dpu1, for this one
 * panel and mode. Autorefresh, which that driver doesn't use, is set up as
 * Qualcomm's driver does.
 */

#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/interconnect.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_data/simplefb.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/regulator/consumer.h>
#include <linux/units.h>

#include <drm/drm_mipi_dsi.h>
#include <video/mipi_display.h>

#include <dt-bindings/clock/qcom,dsi-phy-28nm.h>

static bool keep;
module_param(keep, bool, 0444);
MODULE_PARM_DESC(keep, "Leave the display as the bootloader set it up");

/* The panel's mode: two DSI links, each with one half */
#define WIDTH			2560
#define HEIGHT			1600
#define STRIDE			(WIDTH * 4)
#define VTOTAL			1618
#define HALF			(WIDTH / 2)
#define FB_SIZE			(STRIDE * HEIGHT)

/* Per link: the pixel clock, and the byte and bit clocks for 4 lanes, 24 bpp */
#define PIXEL_RATE		149697000UL
#define BYTE_RATE		(PIXEL_RATE * 24 / 32)
#define BIT_RATE		(BYTE_RATE * 8)
/* The VCO doesn't go below 1 GHz: twice the bit clock */
#define VCO_RATE		(BIT_RATE * 2)
#define VCO_REF_RATE		19200000UL
#define MDP_RATE		460000000UL
#define VSYNC_RATE		19200000UL

/*
 * Commands go to the panel from memory which the display engine is known to
 * reach: the splash region, past the framebuffer
 */
#define CMD_OFFSET		0x1000000
#define CMD_SIZE		SZ_4K

/* The display subsystem, up to the second DSI PHY's PLL */
#define MDSS_BASE		0x0ae00000
#define MDSS_SIZE		0x97000
#define MDP			0x1000
#define DSI(i)			(0x94000 + (i) * 0x2000)
#define PHY(i)			(DSI(i) + 0x400)
#define PHY_LN(i, n)		(DSI(i) + 0x600 + (n) * 0x80)
#define PHY_PLL			(DSI(0) + 0x900)

/* DSI controller */
#define DSI_CTRL		0x004
#define  DSI_CTRL_ENABLE		BIT(0)
#define  DSI_CTRL_CMD_MODE_EN		BIT(2)
#define  DSI_CTRL_LANES			GENMASK(7, 4)
#define  DSI_CTRL_CLK_EN		BIT(8)
#define DSI_CMD_DMA_CTRL	0x03c
#define  DSI_CMD_DMA_CTRL_LOW_POWER	BIT(26)
#define  DSI_CMD_DMA_CTRL_FROM_FB	BIT(28)
#define DSI_CMD_CFG0		0x040
#define DSI_CMD_CFG1		0x044
#define DSI_DMA_BASE		0x048
#define DSI_DMA_LEN		0x04c
#define DSI_STREAM0_CTRL	0x058
#define DSI_STREAM0_TOTAL	0x05c
#define DSI_TRIG_CTRL		0x084
#define DSI_TRIG_DMA		0x090
#define DSI_LANE_CTRL		0x0ac
#define  DSI_LANE_CTRL_HS_REQ_SEL_PHY	BIT(24)
#define  DSI_LANE_CTRL_CLKLN_HS_FORCE	BIT(28)
#define DSI_LANE_SWAP_CTRL	0x0b0
#define DSI_CLKOUT_TIMING_CTRL	0x0c4
#define DSI_EOT_PACKET_CTRL	0x0cc
#define DSI_ERR_INT_MASK0	0x10c
#define DSI_INTR_CTRL		0x110
#define  DSI_INTR_CMD_DMA_DONE		BIT(0)
/* The status bits, cleared by writing them; the rest are the masks */
#define  DSI_INTR_STATUS		(BIT(0) | BIT(8) | BIT(16) | BIT(20) | BIT(24))
#define DSI_RESET		0x118
#define DSI_CLK_CTRL		0x11c
#define  DSI_CLK_CTRL_ENABLE		(GENMASK(5, 0) | BIT(9))
#define DSI_PHY_RESET		0x12c
#define DSI_CMD_MODE_MDP_CTRL2	0x1b8
#define  DSI_MDP_CTRL2_BURST_MODE	BIT(16)

/* DSI PHY, common block */
#define CMN_CLK_CFG0		0x010
#define CMN_CLK_CFG1		0x014
#define  CMN_CLK_CFG1_DSICLK_SEL	GENMASK(1, 0)
#define  CMN_CLK_CFG1_BITCLK_SEL	GENMASK(3, 2)
#define  CMN_CLK_CFG1_CLK_EN		(BIT(4) | BIT(5))
#define CMN_RBUF_CTRL		0x01c
#define CMN_VREG_CTRL_0		0x020
#define CMN_CTRL_0		0x024
#define  CMN_CTRL_0_DIGTOP_PLL		(BIT(6) | BIT(5))
#define CMN_CTRL_2		0x02c
#define CMN_CTRL_3		0x030
#define CMN_LANE_CFG0		0x034
#define CMN_LANE_CFG1		0x038
#define CMN_PLL_CNTRL		0x03c
#define CMN_LANE_CTRL0		0x0a0
#define CMN_LANE_CTRL1		0x0a4
#define CMN_TIMING_CTRL(n)	(0x0b4 + (n) * 4)
#define CMN_HSTX_STR_CTRL_0	0x0ec
#define CMN_RESCODE_TOP_CTRL	0x0f4
#define CMN_RESCODE_BOT_CTRL	0x0f8
#define CMN_LPTX_STR_CTRL	0x100
#define CMN_PEMPH_CTRL_0	0x104
#define CMN_STR_SWI_CAL_SEL	0x10c
#define CMN_VREG_CTRL_1		0x110
#define CMN_DIGTOP_SPARE4	0x128
#define CMN_PHY_STATUS		0x140

/* DSI PHY, per lane */
#define LN_CFG0			0x00
#define LN_CFG1			0x04
#define LN_CFG2			0x08
#define LN_PIN_SWAP		0x10
#define LN_LPRX_CTRL		0x14
#define LN_TX_DCTRL		0x18

/* DSI PHY, PLL */
#define PLL_DECIMAL_DIV_START_1	0x0e0
#define PLL_FRAC_DIV_LOW_1	0x0e4
#define PLL_FRAC_DIV_MID_1	0x0e8
#define PLL_FRAC_DIV_HIGH_1	0x0ec
#define PLL_OUTDIV_RATE		0x154
#define PLL_STATUS_ONE		0x1b0

/* Display engine, relative to MDP */
#define TOP_SSPP_SPARE		0x028
#define TOP_SPLIT_EN		0x2f4
#define TOP_SPLIT_UPPER		0x2f8
#define TOP_SPLIT_LOWER		0x3f0
#define  TOP_SPLIT_CMD			BIT(1)
#define  TOP_SPLIT_INTF_2_SW_TRG	BIT(8)

#define CTL_COUNT		6
#define CTL(n)			(0x1000 + (n) * 0x200)
#define CTL_LAYER(lm)		((lm) == 5 ? 0x024 : (lm) * 4)
#define CTL_LAYER_EXT(lm)	(0x040 + (lm) * 4)
#define CTL_LAYER_EXT2(lm)	(0x070 + (lm) * 4)
#define CTL_LAYER_EXT3(lm)	(0x0a0 + (lm) * 4)
#define CTL_TOP			0x014
#define  CTL_TOP_CMD_MODE		BIT(17)
#define CTL_FLUSH		0x018
#define  CTL_FLUSH_DMA0			BIT(11)
#define  CTL_FLUSH_DMA1			BIT(12)
#define  CTL_FLUSH_LMS			(GENMASK(10, 6) | BIT(20))
#define  CTL_FLUSH_CTL			BIT(17)
#define  CTL_FLUSH_INTF			BIT(31)
#define CTL_SW_RESET		0x030
#define CTL_MERGE_3D_ACTIVE	0x0e4
#define CTL_DSC_ACTIVE		0x0e8
#define CTL_WB_ACTIVE		0x0ec
#define CTL_INTF_ACTIVE		0x0f4
#define CTL_INTF_FLUSH		0x110
#define CTL_INTF_MASTER		0x134

/* The pipes: DMA0 for the left half, DMA1 for the right one */
#define SSPP(i)			(0x24000 + (i) * 0x2000)
#define SSPP_SRC_SIZE		0x000
#define SSPP_SRC_XY		0x008
#define SSPP_OUT_SIZE		0x00c
#define SSPP_OUT_XY		0x010
#define SSPP_SRC_ADDR(n)	(0x014 + (n) * 4)
#define SSPP_SRC_YSTRIDE0	0x024
#define SSPP_SRC_YSTRIDE1	0x028
#define SSPP_SRC_FORMAT		0x030
#define SSPP_SRC_UNPACK		0x034
#define SSPP_SRC_OP_MODE	0x038
#define  SSPP_OP_PE_OVERRIDE		BIT(31)
#define SSPP_DANGER_LUT		0x060
#define SSPP_SAFE_LUT		0x064
#define SSPP_QOS_CTRL		0x06c
#define SSPP_CREQ_LUT_0		0x074
#define SSPP_CREQ_LUT_1		0x078
#define SSPP_PIX_EXT(c)		(0x100 + (c) * 0x10)	/* LR, TB, REQ_PIXELS */
#define SSPP_CDP_CNTL		0x134
#define SSPP_UBWC_ERROR		0x138
#define SSPP_MULTIRECT_OPMODE	0x170
/* XRGB8888: 4 components of 8 bits, tight, in the order B, G, R, X */
#define SSPP_FORMAT_XRGB8888	(BIT(17) | 3 << 12 | 3 << 9 | 0xff)
#define SSPP_UNPACK_XRGB8888	0x03020001

#define LM(i)			(0x44000 + (i) * 0x1000)
#define LM_OP_MODE		0x000
#define  LM_OP_RIGHT			BIT(31)
#define LM_OUT_SIZE		0x004
#define LM_BLEND0_OP		0x020
#define  LM_BLEND_OPAQUE		BIT(8)	/* both alphas constant */
#define LM_BLEND0_CONST_ALPHA	0x024

/* INTF_1 feeds DSI0, INTF_2 feeds DSI1 */
#define INTF(i)			(0x6a800 + (i) * 0x800)
#define INTF_CONFIG2		0x060
#define INTF_MUX		0x25c
#define INTF_TEAR_VSYNC_SEL	0x280
#define INTF_TEAR_CHECK_EN	0x284
#define INTF_TEAR_CONFIG_VSYNC	0x288
#define  INTF_TEAR_COUNTER_EN		BIT(19)
#define  INTF_TEAR_EXTERNAL_TE		BIT(20)
#define INTF_TEAR_CONFIG_HEIGHT	0x28c
#define INTF_TEAR_WRCOUNT	0x290
#define INTF_TEAR_INIT_VAL	0x294
#define INTF_TEAR_THRESH	0x29c
#define INTF_TEAR_START_POS	0x2a0
#define INTF_TEAR_RD_PTR_IRQ	0x2a4
#define INTF_TEAR_AUTOREFRESH	0x2b4
#define  INTF_AUTOREFRESH_EN		BIT(31)

/* Two frames: for a frame in progress to end */
#define REFRESH_SETTLE_MS	34

/* The panel: see drivers/gpu/drm/panel/panel-samsung-amsa05rb06-core.c */
#define PANEL_RESET_MS		70
#define PANEL_ON_DELAY_MS	220
#define PANEL_FIRST_FRAME_MS	50
#define PANEL_OFF_DELAY_MS	100
#define PANEL_GPARA		0xb0
#define PANEL_GPARA_DATA	0xb2

enum { BUS_IFACE, BUS_HF, BUS_SF, BUS_CORE, BUS_VSYNC, BUS_CLKS };
enum { LINK_ESC, LINK_BYTE, LINK_PIXEL, LINK_BYTE_INTF, LINK_CLKS };

struct link {
	struct clk_bulk_data clks[LINK_CLKS];
	struct clk *byte_src;
	struct clk *pixel_src;
};

struct display_init {
	struct device *dev;
	void __iomem *mdss;
	struct resource splash;
	u8 *cmd;

	struct clk_bulk_data bus_clks[BUS_CLKS];
	struct link links[2];
	struct clk_hw *pll_clks[2];
	struct clk *pll_byte;
	struct clk *pll_pixel;
	struct regulator_bulk_data *supplies;
	struct dev_pm_domain_list *pds;
	struct icc_path *paths[2];
	struct gpio_desc *reset;
	struct gpio_desc *tcon_rdy;

	struct platform_device *fb;
	ktime_t reset_released;
	bool bus_on;
	/* What this driver started, for the hand over to stop */
	bool links_on;
	bool phys_on;
	bool panel_on;
};

static const struct regulator_bulk_data display_init_supplies[] = {
	{ .supply = "vddio" },		/* the panel's I/O */
	{ .supply = "vdd" },		/* the panel */
	{ .supply = "vdda" },		/* the DSI controllers */
	{ .supply = "vdds" },		/* the DSI PHYs */
	{ .supply = "refgen" },
};

/* The display is the MSM driver's: leave it alone from then on */
static bool msm_took_over;

static u32 rd(struct display_init *d, u32 reg)
{
	return readl(d->mdss + reg);
}

static void wr(struct display_init *d, u32 reg, u32 val)
{
	writel(val, d->mdss + reg);
}

static void rmw(struct display_init *d, u32 reg, u32 mask, u32 val)
{
	wr(d, reg, (rd(d, reg) & ~mask) | val);
}

/* The display engine */

static void dpu_log(struct display_init *d, const char *when)
{
	int i;

	dev_info(d->dev, "%s: split %#x/%#x/%#x\n", when,
		 rd(d, MDP + TOP_SPLIT_EN), rd(d, MDP + TOP_SPLIT_UPPER),
		 rd(d, MDP + TOP_SPLIT_LOWER));
	for (i = 0; i < 2; i++)
		dev_info(d->dev,
			 "%s: ctl%d top %#x intf %#x master %#x layers %#x/%#x, intf%d mux %#x te %#x height %#x autorefresh %#x\n",
			 when, i, rd(d, MDP + CTL(i) + CTL_TOP),
			 rd(d, MDP + CTL(i) + CTL_INTF_ACTIVE),
			 rd(d, MDP + CTL(i) + CTL_INTF_MASTER),
			 rd(d, MDP + CTL(i) + CTL_LAYER(0)),
			 rd(d, MDP + CTL(i) + CTL_LAYER(1)),
			 i + 1, rd(d, MDP + INTF(i) + INTF_MUX),
			 rd(d, MDP + INTF(i) + INTF_TEAR_CONFIG_VSYNC),
			 rd(d, MDP + INTF(i) + INTF_TEAR_CONFIG_HEIGHT),
			 rd(d, MDP + INTF(i) + INTF_TEAR_AUTOREFRESH));
}

/*
 * Stop refreshing the panel, which keeps showing the last frame from its own
 * memory, and leave nothing for the display engine to fetch
 */
static void dpu_stop(struct display_init *d)
{
	int i, lm;
	u32 val;

	for (i = 0; i < 2; i++) {
		rmw(d, MDP + INTF(i) + INTF_TEAR_CONFIG_VSYNC, INTF_TEAR_EXTERNAL_TE, 0);
		rmw(d, MDP + INTF(i) + INTF_TEAR_AUTOREFRESH, INTF_AUTOREFRESH_EN, 0);
	}
	msleep(REFRESH_SETTLE_MS);

	for (i = 0; i < CTL_COUNT; i++) {
		u32 ctl = MDP + CTL(i);

		for (lm = 0; lm < 6; lm++) {
			wr(d, ctl + CTL_LAYER(lm), 0);
			wr(d, ctl + CTL_LAYER_EXT(lm), 0);
			wr(d, ctl + CTL_LAYER_EXT2(lm), 0);
			wr(d, ctl + CTL_LAYER_EXT3(lm), 0);
		}
		wr(d, ctl + CTL_INTF_ACTIVE, 0);
		wr(d, ctl + CTL_INTF_MASTER, 0);
		wr(d, ctl + CTL_FLUSH, CTL_FLUSH_LMS | CTL_FLUSH_CTL);

		/* Drop what is still pending in the control path */
		wr(d, ctl + CTL_SW_RESET, 1);
		if (readl_poll_timeout(d->mdss + ctl + CTL_SW_RESET, val,
				       !(val & 1), 20, 2000))
			dev_warn(d->dev, "ctl%d doesn't reset\n", i);
	}

	for (i = 0; i < 2; i++)
		wr(d, MDP + INTF(i) + INTF_TEAR_CHECK_EN, 0);
}

static void dpu_setup_pipe(struct display_init *d, int i)
{
	/* The linear format's lookup tables for SM8150 */
	const u64 creq = 0x0011222222223357ULL;
	const u32 size = HEIGHT << 16 | HALF;
	u32 sspp = MDP + SSPP(i);
	int n;

	wr(d, sspp + SSPP_SRC_ADDR(0), d->splash.start);
	for (n = 1; n < 4; n++)
		wr(d, sspp + SSPP_SRC_ADDR(n), 0);
	wr(d, sspp + SSPP_SRC_YSTRIDE0, STRIDE);
	wr(d, sspp + SSPP_SRC_YSTRIDE1, 0);

	/* The mixers take their halves by the position in the whole picture */
	wr(d, sspp + SSPP_SRC_SIZE, size);
	wr(d, sspp + SSPP_SRC_XY, i * HALF);
	wr(d, sspp + SSPP_OUT_SIZE, size);
	wr(d, sspp + SSPP_OUT_XY, i * HALF);

	for (n = 0; n < 3; n++) {
		wr(d, sspp + SSPP_PIX_EXT(n), 0);
		wr(d, sspp + SSPP_PIX_EXT(n) + 4, 0);
		wr(d, sspp + SSPP_PIX_EXT(n) + 8, size);
	}

	wr(d, sspp + SSPP_MULTIRECT_OPMODE, 0);
	wr(d, sspp + SSPP_SRC_FORMAT, SSPP_FORMAT_XRGB8888);
	wr(d, sspp + SSPP_SRC_UNPACK, SSPP_UNPACK_XRGB8888);
	wr(d, sspp + SSPP_SRC_OP_MODE, SSPP_OP_PE_OVERRIDE);
	wr(d, sspp + SSPP_UBWC_ERROR, BIT(31));
	wr(d, sspp + SSPP_CDP_CNTL, BIT(3) | BIT(0));

	wr(d, sspp + SSPP_DANGER_LUT, 0xf);
	wr(d, sspp + SSPP_SAFE_LUT, 0xfff8);
	wr(d, sspp + SSPP_CREQ_LUT_0, lower_32_bits(creq));
	wr(d, sspp + SSPP_CREQ_LUT_1, upper_32_bits(creq));
	wr(d, sspp + SSPP_QOS_CTRL, 1);
}

static void dpu_setup(struct display_init *d)
{
	/* Stage 0 of the mixers is 2 here: both pipes on it, over the border */
	const u32 layers = BIT(24) | 2 << 18 | 2 << 21;
	u32 ctl = MDP + CTL(0);
	int i;

	/* One control path for both interfaces, started by the first */
	wr(d, MDP + TOP_SSPP_SPARE, 0);
	wr(d, MDP + TOP_SPLIT_LOWER, TOP_SPLIT_CMD | TOP_SPLIT_INTF_2_SW_TRG);
	wr(d, MDP + TOP_SPLIT_UPPER, TOP_SPLIT_CMD | TOP_SPLIT_INTF_2_SW_TRG);
	wr(d, MDP + TOP_SPLIT_EN, 1);

	wr(d, ctl + CTL_TOP, CTL_TOP_CMD_MODE);
	wr(d, ctl + CTL_MERGE_3D_ACTIVE, 0);
	wr(d, ctl + CTL_DSC_ACTIVE, 0);
	wr(d, ctl + CTL_WB_ACTIVE, 0);
	wr(d, ctl + CTL_INTF_ACTIVE, BIT(1) | BIT(2));
	wr(d, ctl + CTL_INTF_MASTER, BIT(1));

	for (i = 0; i < 2; i++) {
		u32 intf = MDP + INTF(i);
		u32 lm = MDP + LM(i);

		dpu_setup_pipe(d, i);

		wr(d, lm + LM_OUT_SIZE, HEIGHT << 16 | HALF);
		wr(d, lm + LM_BLEND0_CONST_ALPHA, 0xff << 16);
		wr(d, lm + LM_BLEND0_OP, LM_BLEND_OPAQUE);
		wr(d, lm + LM_OP_MODE, (i ? LM_OP_RIGHT : 0) | BIT(1));

		wr(d, ctl + CTL_LAYER(i), layers);

		/* From the pingpong block of the same number; not compressed */
		rmw(d, intf + INTF_MUX, 0xf, i);
		rmw(d, intf + INTF_CONFIG2, BIT(0) | BIT(12), 0);

		/*
		 * The external TE only once the first frame is ready. Without
		 * a TE from the panel, the counter wraps at twice the frame's
		 * height, and starts a frame then.
		 */
		wr(d, intf + INTF_TEAR_VSYNC_SEL, 0);
		wr(d, intf + INTF_TEAR_CONFIG_VSYNC,
		   INTF_TEAR_COUNTER_EN | VSYNC_RATE / (VTOTAL * 60));
		wr(d, intf + INTF_TEAR_CONFIG_HEIGHT, VTOTAL * 2);
		wr(d, intf + INTF_TEAR_INIT_VAL, HEIGHT);
		wr(d, intf + INTF_TEAR_RD_PTR_IRQ, HEIGHT + 1);
		wr(d, intf + INTF_TEAR_START_POS, HEIGHT);
		wr(d, intf + INTF_TEAR_THRESH, 4 << 16 | 4);
		wr(d, intf + INTF_TEAR_WRCOUNT, HEIGHT + 4 + 1);
		wr(d, intf + INTF_TEAR_CHECK_EN, 1);
	}
}

/* Refresh the panel from the framebuffer at each TE, with no more help */
static void dpu_start(struct display_init *d)
{
	u32 ctl = MDP + CTL(0);
	int i;

	wr(d, ctl + CTL_INTF_FLUSH, BIT(1) | BIT(2));
	wr(d, ctl + CTL_FLUSH, CTL_FLUSH_INTF | CTL_FLUSH_CTL | BIT(6) | BIT(7) |
	   CTL_FLUSH_DMA0 | CTL_FLUSH_DMA1);

	for (i = 0; i < 2; i++)
		wr(d, MDP + INTF(i) + INTF_TEAR_AUTOREFRESH, INTF_AUTOREFRESH_EN | 1);
	for (i = 0; i < 2; i++)
		rmw(d, MDP + INTF(i) + INTF_TEAR_CONFIG_VSYNC, 0, INTF_TEAR_EXTERNAL_TE);
}

/* The DSI PHYs, and the first one's PLL, which clocks both links */

static int linear_inter(int tmax, int tmin, int percent)
{
	return DIV_ROUND_UP((tmax - tmin) * percent, 100) + tmin;
}

/* As msm_dsi_dphy_timing_calc_v4() */
static void phy_setup_timing(struct display_init *d, int i, u32 *clk_pre, u32 *clk_post)
{
	const int ui = NSEC_PER_MSEC * 1000 / (BIT_RATE / 1000);
	const int ui_x8 = ui * 8;
	int clk_prepare, clk_zero, clk_trail, hs_prepare, hs_zero, hs_trail;
	int hs_rqst, hs_exit, tmin, tmax;
	u32 timing[14];
	int n;

	clk_prepare = linear_inter(95000 / ui_x8, DIV_ROUND_UP(38000, ui_x8), 50);

	tmin = DIV_ROUND_UP(300000 - clk_prepare * ui_x8, ui_x8) - 1;
	clk_zero = linear_inter(tmin > 255 ? 511 : 255, tmin, 2);

	tmin = DIV_ROUND_UP(60000 + 3 * ui, ui_x8);
	tmax = (85000 + 15 * ui) / ui_x8;
	clk_trail = linear_inter(tmax, tmin, 30);

	tmin = DIV_ROUND_UP(40000 + 4 * ui, ui_x8);
	tmax = (85000 + 6 * ui) / ui_x8;
	hs_prepare = linear_inter(tmax, tmin, 50);

	tmin = DIV_ROUND_UP(145000 + 10 * ui - hs_prepare * ui_x8, ui_x8) - 1;
	hs_zero = linear_inter(255, tmin, 10);

	tmin = DIV_ROUND_UP(60000 + 4 * ui, ui_x8) - 1;
	tmax = (85000 + 12 * ui) / ui_x8 - 1;
	hs_trail = linear_inter(tmax, tmin, 30);

	hs_rqst = DIV_ROUND_UP(50000 - 8 * ui, ui_x8);
	hs_exit = linear_inter(255, DIV_ROUND_UP(100000, ui_x8) - 1, 10);

	tmin = DIV_ROUND_UP(60000 + 52 * ui + (hs_trail + 1) * ui_x8, 16 * ui) - 1;
	*clk_post = linear_inter(255, tmin, 5);

	tmin = DIV_ROUND_UP(52000 + (clk_prepare + clk_zero + 1) * ui_x8 + 54000,
			    16 * ui) - 1;
	*clk_pre = DIV_ROUND_UP((255 - tmin) * 125, 10000) + tmin;

	timing[0] = 0;
	timing[1] = clk_zero;
	timing[2] = clk_prepare;
	timing[3] = clk_trail;
	timing[4] = hs_exit;
	timing[5] = hs_zero;
	timing[6] = hs_prepare;
	timing[7] = hs_trail;
	timing[8] = hs_rqst;
	timing[9] = 0x02;
	timing[10] = 0x04;
	timing[11] = 0;
	timing[12] = *clk_pre;
	timing[13] = *clk_post;

	for (n = 0; n < ARRAY_SIZE(timing); n++)
		wr(d, PHY(i) + CMN_TIMING_CTRL(n), timing[n]);
}

/* As dsi_7nm_phy_enable(), for SM8150's PHY (4.0) below 1.5 Gbps */
static int phy_enable(struct display_init *d, int i, u32 *clk_pre, u32 *clk_post)
{
	static const u8 tx_dctrl[] = { 0x00, 0x00, 0x00, 0x04, 0x01 };
	u32 phy = PHY(i);
	u32 status;
	int ret, n;

	ret = readl_poll_timeout(d->mdss + phy + CMN_PHY_STATUS, status,
				 status & BIT(0), 5, 1000);
	if (ret) {
		dev_err(d->dev, "PHY%d: no reference\n", i);
		return ret;
	}

	wr(d, phy + CMN_CTRL_0, CMN_CTRL_0_DIGTOP_PLL);
	wr(d, phy + CMN_PLL_CNTRL, 0);
	wr(d, phy + CMN_RBUF_CTRL, 0);
	wr(d, phy + CMN_LANE_CFG0, 0x21);
	wr(d, phy + CMN_LANE_CFG1, 0x84);
	wr(d, phy + CMN_VREG_CTRL_0, 0x5b);
	wr(d, phy + CMN_VREG_CTRL_1, 0x5c);
	wr(d, phy + CMN_CTRL_3, 0);
	wr(d, phy + CMN_STR_SWI_CAL_SEL, 0x03);
	wr(d, phy + CMN_HSTX_STR_CTRL_0, 0x66);
	wr(d, phy + CMN_PEMPH_CTRL_0, 0);
	wr(d, phy + CMN_RESCODE_TOP_CTRL, 0x03);
	wr(d, phy + CMN_RESCODE_BOT_CTRL, 0x3c);
	wr(d, phy + CMN_LPTX_STR_CTRL, 0x55);
	wr(d, phy + CMN_CTRL_0, 0x7f);
	wr(d, phy + CMN_LANE_CTRL0, 0x1f);
	wr(d, phy + CMN_CTRL_2, 0x40);

	/* The second PHY takes its bit clock from the first one's PLL */
	rmw(d, phy + CMN_CLK_CFG1, CMN_CLK_CFG1_BITCLK_SEL,
	    FIELD_PREP(CMN_CLK_CFG1_BITCLK_SEL, i));

	phy_setup_timing(d, i, clk_pre, clk_post);

	for (n = 0; n < 5; n++) {
		u32 lane = PHY_LN(i, n);

		/* Lane 0 also receives */
		wr(d, lane + LN_LPRX_CTRL, n ? 0 : 0x3);
		wr(d, lane + LN_PIN_SWAP, 0);
		wr(d, lane + LN_CFG0, 0);
		wr(d, lane + LN_CFG1, 0);
		wr(d, lane + LN_CFG2, n == 4 ? 0x8a : 0x0a);
		wr(d, lane + LN_TX_DCTRL, tx_dctrl[n]);
	}

	return 0;
}

static void phy_disable(struct display_init *d, int i)
{
	wr(d, PHY_LN(i, 0) + LN_LPRX_CTRL, 0);
	rmw(d, PHY(i) + CMN_CTRL_0, GENMASK(4, 0), 0);
	wr(d, PHY(i) + CMN_LANE_CTRL0, 0);
	wr(d, PHY(i) + CMN_CTRL_0, 0);
}

static int pll_enable(struct display_init *d)
{
	/* What doesn't depend on the rate (dsi_pll_config_hzindep_reg()) */
	static const struct {
		u16 reg;
		u8 val;
	} fixed[] = {
		{ 0x258, 0x01 },	/* ANALOG_CONTROLS_FIVE_1 */
		{ 0x240, 0x00 },	/* VCO_CONFIG_1 */
		{ 0x018, 0x01 },	/* ANALOG_CONTROLS_FIVE */
		{ 0x004, 0x03 },	/* ANALOG_CONTROLS_TWO */
		{ 0x010, 0x00 },	/* ANALOG_CONTROLS_THREE */
		{ 0x020, 0x00 },	/* DSM_DIVIDER */
		{ 0x024, 0x4e },	/* FEEDBACK_DIVIDER */
		{ 0x044, 0x40 },	/* CALIBRATION_SETTINGS */
		{ 0x068, 0xba },	/* BAND_SEL_CAL_SETTINGS_THREE */
		{ 0x078, 0x0c },	/* FREQ_DETECT_SETTINGS_ONE */
		{ 0x0a8, 0x00 },	/* OUTDIV */
		{ 0x0b8, 0x00 },	/* CORE_OVERRIDE */
		{ 0x0c8, 0x08 },	/* PLL_DIGITAL_TIMERS_TWO */
		{ 0x160, 0x0a },	/* PLL_PROP_GAIN_RATE_1 */
		{ 0x168, 0xc0 },	/* PLL_BAND_SEL_RATE_1 */
		{ 0x170, 0x84 },	/* PLL_INT_GAIN_IFILT_BAND_1 */
		{ 0x170, 0x82 },
		{ 0x178, 0x4c },	/* PLL_FL_INT_GAIN_PFILT_BAND_1 */
		{ 0x190, 0x80 },	/* PLL_LOCK_OVERRIDE */
		{ 0x090, 0x29 },	/* PFILT */
		{ 0x090, 0x2f },
		{ 0x094, 0x2a },	/* IFILT */
		{ 0x094, 0x22 },
	};
	u32 dec, frac, status;
	int ret, i;

	dec = div_u64_rem(div_u64((u64)VCO_RATE << 18, 2 * VCO_REF_RATE), 1 << 18, &frac);

	/*
	 * The VCO's rate halved is the bit clock; halved again, and divided by
	 * three, it is the pixel clock
	 */
	rmw(d, PHY_PLL + PLL_OUTDIV_RATE, 0x3, 1);
	wr(d, PHY(0) + CMN_CLK_CFG0, 3 << 4 | 1);
	rmw(d, PHY(0) + CMN_CLK_CFG1, CMN_CLK_CFG1_DSICLK_SEL, 1);

	wr(d, PHY_PLL + 0x0bc, 0x12);	/* CORE_INPUT_OVERRIDE */
	wr(d, PHY_PLL + PLL_DECIMAL_DIV_START_1, dec);
	wr(d, PHY_PLL + PLL_FRAC_DIV_LOW_1, frac & 0xff);
	wr(d, PHY_PLL + PLL_FRAC_DIV_MID_1, (frac >> 8) & 0xff);
	wr(d, PHY_PLL + PLL_FRAC_DIV_HIGH_1, (frac >> 16) & 0x3);
	wr(d, PHY_PLL + 0x158, 0x40);	/* PLL_LOCKDET_RATE_1 */
	wr(d, PHY_PLL + 0x194, 0x06);	/* PLL_LOCK_DELAY */
	wr(d, PHY_PLL + 0x250, 0x10);	/* CMODE_1 */
	wr(d, PHY_PLL + 0x248, 0x28);	/* CLOCK_INVERTERS_1 */
	for (i = 0; i < ARRAY_SIZE(fixed); i++)
		wr(d, PHY_PLL + fixed[i].reg, fixed[i].val);

	wr(d, PHY(0) + CMN_PLL_CNTRL, BIT(0));
	ret = readl_poll_timeout(d->mdss + PHY_PLL + PLL_STATUS_ONE, status,
				 status & BIT(0), 100, 5000);
	if (ret) {
		dev_err(d->dev, "the PLL doesn't lock: %#x\n", status);
		return ret;
	}

	for (i = 0; i < 2; i++) {
		wr(d, PHY(i) + CMN_DIGTOP_SPARE4, BIT(0));
		wr(d, PHY(i) + CMN_DIGTOP_SPARE4, 0);
	}
	for (i = 0; i < 2; i++) {
		wr(d, PHY(i) + CMN_CTRL_3, 0x04);
		rmw(d, PHY(i) + CMN_CLK_CFG1, 0, CMN_CLK_CFG1_CLK_EN);
	}
	for (i = 0; i < 2; i++)
		wr(d, PHY(i) + CMN_RBUF_CTRL, 1);

	return 0;
}

static void pll_disable(struct display_init *d)
{
	rmw(d, PHY(0) + CMN_CLK_CFG1, BIT(5), 0);
	wr(d, PHY(0) + CMN_PLL_CNTRL, 0);
	wr(d, PHY(0) + CMN_RBUF_CTRL, 0);
	rmw(d, PHY(1) + CMN_CLK_CFG1, BIT(5), 0);
	wr(d, PHY(1) + CMN_RBUF_CTRL, 0);
}

/* The DSI links */

/* The clock lane in HS all the time, as the panel needs once it is ready */
static void dsi_continuous_clock(struct display_init *d, bool on)
{
	int i;

	for (i = 0; i < 2; i++) {
		if (on) {
			rmw(d, PHY(i) + CMN_LANE_CTRL1, 0, BIT(5) | BIT(6));
			rmw(d, DSI(i) + DSI_LANE_CTRL, DSI_LANE_CTRL_HS_REQ_SEL_PHY,
			    DSI_LANE_CTRL_CLKLN_HS_FORCE);
		} else {
			rmw(d, PHY(i) + CMN_LANE_CTRL1, BIT(5) | BIT(6), 0);
			rmw(d, DSI(i) + DSI_LANE_CTRL, DSI_LANE_CTRL_CLKLN_HS_FORCE, 0);
		}
	}
}

static void dsi_setup(struct display_init *d, int i, u32 clk_pre, u32 clk_post)
{
	u32 dsi = DSI(i);

	/* The data, and one byte for the write memory command */
	wr(d, dsi + DSI_STREAM0_CTRL, (HALF * 3 + 1) << 16 | MIPI_DSI_DCS_LONG_WRITE);
	wr(d, dsi + DSI_STREAM0_TOTAL, HEIGHT << 16 | HALF);

	/* It resets only while disabled and clocked */
	rmw(d, dsi + DSI_CTRL, DSI_CTRL_ENABLE, 0);
	wr(d, dsi + DSI_CLK_CTRL, DSI_CLK_CTRL_ENABLE);
	wr(d, dsi + DSI_RESET, 1);
	msleep(20);
	wr(d, dsi + DSI_RESET, 0);

	wr(d, dsi + DSI_CMD_CFG0, 8);	/* RGB888 */
	wr(d, dsi + DSI_CMD_CFG1, BIT(16) | MIPI_DCS_WRITE_MEMORY_CONTINUE << 8 |
	   MIPI_DCS_WRITE_MEMORY_START);
	rmw(d, dsi + DSI_CMD_MODE_MDP_CTRL2, 0, DSI_MDP_CTRL2_BURST_MODE);
	wr(d, dsi + DSI_CMD_DMA_CTRL, DSI_CMD_DMA_CTRL_FROM_FB);
	/* A dedicated TE pin; commands by software, and between frames */
	wr(d, dsi + DSI_TRIG_CTRL, BIT(31) | BIT(12) | 4);
	wr(d, dsi + DSI_CLKOUT_TIMING_CTRL, (clk_post & 0x3f) << 8 | (clk_pre & 0x3f));
	wr(d, dsi + DSI_EOT_PACKET_CTRL, 1);
	wr(d, dsi + DSI_ERR_INT_MASK0, 0x13ff3fe0);
	/* No interrupts: this driver polls */
	wr(d, dsi + DSI_INTR_CTRL, DSI_INTR_STATUS);
	wr(d, dsi + DSI_CLK_CTRL, DSI_CLK_CTRL_ENABLE);
	wr(d, dsi + DSI_LANE_SWAP_CTRL, 0);
}

static int links_enable(struct display_init *d)
{
	u32 clk_pre[2], clk_post[2];
	int ret, i;

	/*
	 * Both links on the first PLL. The bootloader's may still run both:
	 * switch over while the current sources are on.
	 */
	for (i = 0; i < 2; i++) {
		ret = clk_set_parent(d->links[i].byte_src, d->pll_byte);
		if (!ret)
			ret = clk_set_parent(d->links[i].pixel_src, d->pll_pixel);
		if (ret)
			return dev_err_probe(d->dev, ret, "DSI%d: clock parents\n", i);
	}

	d->phys_on = true;
	for (i = 0; i < 2; i++) {
		wr(d, DSI(i) + DSI_PHY_RESET, 1);
		usleep_range(1000, 1100);
		wr(d, DSI(i) + DSI_PHY_RESET, 0);
		usleep_range(100, 200);
	}
	for (i = 0; i < 2; i++) {
		ret = phy_enable(d, i, &clk_pre[i], &clk_post[i]);
		if (ret)
			return ret;
	}
	ret = pll_enable(d);
	if (ret)
		return ret;

	for (i = 0; i < 2; i++) {
		struct link *link = &d->links[i];

		ret = clk_set_rate(link->clks[LINK_BYTE].clk, BYTE_RATE);
		if (!ret)
			ret = clk_set_rate(link->clks[LINK_PIXEL].clk, PIXEL_RATE);
		if (!ret)
			ret = clk_set_rate(link->clks[LINK_BYTE_INTF].clk, BYTE_RATE / 2);
		if (!ret)
			ret = clk_bulk_prepare_enable(LINK_CLKS, link->clks);
		if (ret) {
			if (i)
				clk_bulk_disable_unprepare(LINK_CLKS, d->links[0].clks);
			dev_err(d->dev, "DSI%d: clocks: %d\n", i, ret);
			return ret;
		}
	}
	d->links_on = true;

	for (i = 0; i < 2; i++)
		dsi_setup(d, i, clk_pre[i], clk_post[i]);
	dsi_continuous_clock(d, false);
	for (i = 0; i < 2; i++)
		wr(d, DSI(i) + DSI_CTRL, DSI_CTRL_CLK_EN | DSI_CTRL_LANES |
		   DSI_CTRL_CMD_MODE_EN | DSI_CTRL_ENABLE);

	return 0;
}

static void links_disable(struct display_init *d)
{
	int i;

	if (d->links_on) {
		dsi_continuous_clock(d, false);
		for (i = 0; i < 2; i++)
			wr(d, DSI(i) + DSI_CTRL, 0);
		for (i = 0; i < 2; i++)
			clk_bulk_disable_unprepare(LINK_CLKS, d->links[i].clks);
		d->links_on = false;
	}
	if (d->phys_on) {
		pll_disable(d);
		phy_disable(d, 1);
		phy_disable(d, 0);
		d->phys_on = false;
	}
}

/* The panel: commands go to it over the first link, in HS */

static int panel_write(struct display_init *d, u8 type, const u8 *buf, size_t len)
{
	const struct mipi_dsi_msg msg = { .type = type, .tx_buf = buf, .tx_len = len };
	struct mipi_dsi_packet packet;
	u32 status;
	u8 *cmd = d->cmd;
	size_t size;
	int ret;

	ret = mipi_dsi_create_packet(&packet, &msg);
	if (ret)
		return ret;

	size = ALIGN(packet.size, 4);
	if (size > CMD_SIZE)
		return -EINVAL;

	/* The controller's own order; then the payload, padded with 0xff */
	memset(cmd, 0xff, size);
	cmd[0] = packet.header[1];
	cmd[1] = packet.header[2];
	cmd[2] = packet.header[0];
	cmd[3] = BIT(7);		/* the last packet */
	if (mipi_dsi_packet_format_is_long(type))
		cmd[3] |= BIT(6);
	if (packet.payload_length)
		memcpy(cmd + 4, packet.payload, packet.payload_length);

	wr(d, DSI(0) + DSI_INTR_CTRL, DSI_INTR_STATUS);
	wr(d, DSI(0) + DSI_DMA_BASE, d->splash.start + CMD_OFFSET);
	wr(d, DSI(0) + DSI_DMA_LEN, size);
	wr(d, DSI(0) + DSI_TRIG_DMA, 1);

	ret = readl_poll_timeout(d->mdss + DSI(0) + DSI_INTR_CTRL, status,
				 status & DSI_INTR_CMD_DMA_DONE, 20, 200000);
	if (ret)
		dev_err(d->dev, "the panel's command %*ph isn't sent\n",
			(int)min_t(size_t, len, 4), buf);

	return ret;
}

static int panel_dcs(struct display_init *d, const u8 *buf, size_t len)
{
	u8 type = len == 1 ? MIPI_DSI_DCS_SHORT_WRITE :
		  len == 2 ? MIPI_DSI_DCS_SHORT_WRITE_PARAM : MIPI_DSI_DCS_LONG_WRITE;

	return panel_write(d, type, buf, len);
}

/* A global parameter: its offset, then its value, always in a long write */
static int panel_gpara(struct display_init *d, u8 offset, u8 val)
{
	const u8 sel[] = { PANEL_GPARA, offset };
	const u8 data[] = { PANEL_GPARA_DATA, val };
	int ret;

	ret = panel_dcs(d, sel, sizeof(sel));

	return ret ?: panel_write(d, MIPI_DSI_DCS_LONG_WRITE, data, sizeof(data));
}

/*
 * The panel driver's sequence, at 360 nits with the placeholder gamma of
 * Samsung's init commands and the panel's own colour mode
 */
static int panel_on(struct display_init *d)
{
	static const u8 aor[] = { 0x90, 0x00, 0x00, 0x0e };
	static const u8 gamma[] = {
		0x83,
		0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x80, 0x80, 0x00,
		0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x80, 0x80, 0x00,
		0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x80, 0x80, 0x00,
	};
	static const u8 tear_on[] = { MIPI_DCS_SET_TEAR_ON, MIPI_DSI_DCS_TEAR_MODE_VBLANK };
	int ret, val;

	/* Out of reset with the clock lane in LP-11, in HS once it is ready */
	gpiod_direction_output(d->reset, 1);
	msleep(PANEL_RESET_MS);
	gpiod_set_value_cansleep(d->reset, 0);
	d->reset_released = ktime_get();
	if (read_poll_timeout(gpiod_get_value_cansleep, val, val, 1000, 200000,
			      false, d->tcon_rdy))
		dev_warn(d->dev, "TCON_RDY did not go high, continuing\n");
	dsi_continuous_clock(d, true);

	ret = panel_gpara(d, 0x7f, 0x15);		/* TSP_SYNC */
	ret = ret ?: panel_gpara(d, 0xbc, 0x04);	/* gamma offset index */
	ret = ret ?: panel_dcs(d, aor, sizeof(aor));
	ret = ret ?: panel_gpara(d, 0x67, 0x0f);	/* ELVSS */
	ret = ret ?: panel_dcs(d, gamma, sizeof(gamma));
	ret = ret ?: panel_gpara(d, 0x35, 0x01);	/* update */
	ret = ret ?: panel_gpara(d, 0x4d, 0x04);	/* ACL off */
	ret = ret ?: panel_gpara(d, 0x49, 0x99);
	ret = ret ?: panel_gpara(d, 0x36, 0x10);
	ret = ret ?: panel_gpara(d, 0x35, 0x01);
	ret = ret ?: panel_dcs(d, tear_on, sizeof(tear_on));
	if (!ret)
		d->panel_on = true;

	return ret;
}

static int panel_show(struct display_init *d)
{
	static const u8 display_on[] = { MIPI_DCS_SET_DISPLAY_ON };
	s64 delay = PANEL_ON_DELAY_MS - ktime_ms_delta(ktime_get(), d->reset_released);

	msleep(max_t(s64, delay, PANEL_FIRST_FRAME_MS));

	return panel_dcs(d, display_on, sizeof(display_on));
}

/* Dark before anything else changes: held in reset while lit, it shows bars */
static void panel_hide(struct display_init *d)
{
	static const u8 display_off[] = { MIPI_DCS_SET_DISPLAY_OFF };

	if (!panel_dcs(d, display_off, sizeof(display_off)))
		msleep(PANEL_OFF_DELAY_MS);
}

/* From the bootloader's display to this driver's */
static int display_start(struct display_init *d)
{
	int ret;

	dpu_log(d, "bootloader");
	dpu_stop(d);

	ret = links_enable(d);
	if (ret)
		return ret;

	/* The bootloader's panel is running, and takes commands in HS only */
	dsi_continuous_clock(d, true);
	panel_hide(d);
	dsi_continuous_clock(d, false);

	dpu_setup(d);
	ret = panel_on(d);
	if (ret)
		return ret;

	dpu_start(d);
	ret = panel_show(d);
	dpu_log(d, "running");

	return ret;
}

static void display_stop(struct display_init *d)
{
	dpu_stop(d);
	if (d->panel_on)
		panel_hide(d);
	links_disable(d);
	gpiod_direction_output(d->reset, 1);
	usleep_range(5000, 6000);
}

/* Resources */

static int get_link(struct display_init *d, int i)
{
	static const char * const names[2][LINK_CLKS] = {
		{ "esc0", "byte0", "pixel0", "byte0_intf" },
		{ "esc1", "byte1", "pixel1", "byte1_intf" },
	};
	struct link *link = &d->links[i];
	int n, ret;

	for (n = 0; n < LINK_CLKS; n++)
		link->clks[n].id = names[i][n];
	ret = devm_clk_bulk_get(d->dev, LINK_CLKS, link->clks);
	if (ret)
		return ret;

	link->byte_src = devm_clk_get(d->dev, i ? "byte1_src" : "byte0_src");
	if (IS_ERR(link->byte_src))
		return PTR_ERR(link->byte_src);
	link->pixel_src = devm_clk_get(d->dev, i ? "pixel1_src" : "pixel0_src");

	return PTR_ERR_OR_ZERO(link->pixel_src);
}

/*
 * The clocks of the first PHY's PLL, which the display clock controller
 * takes, are the MSM driver's PHY driver's to register: stand in for it
 */
static int register_pll_clks(struct display_init *d)
{
	struct clk_hw_onecell_data *data;
	struct device_node *np;
	int ret;

	d->pll_clks[DSI_BYTE_PLL_CLK] =
		devm_clk_hw_register_fixed_rate(d->dev, "dsi0_phy_pll_out_byteclk",
						NULL, 0, BYTE_RATE);
	if (IS_ERR(d->pll_clks[DSI_BYTE_PLL_CLK]))
		return PTR_ERR(d->pll_clks[DSI_BYTE_PLL_CLK]);
	d->pll_clks[DSI_PIXEL_PLL_CLK] =
		devm_clk_hw_register_fixed_rate(d->dev, "dsi0_phy_pll_out_dsiclk",
						NULL, 0, PIXEL_RATE);
	if (IS_ERR(d->pll_clks[DSI_PIXEL_PLL_CLK]))
		return PTR_ERR(d->pll_clks[DSI_PIXEL_PLL_CLK]);

	d->pll_byte = devm_clk_hw_get_clk(d->dev, d->pll_clks[DSI_BYTE_PLL_CLK], "display-init");
	if (IS_ERR(d->pll_byte))
		return PTR_ERR(d->pll_byte);
	d->pll_pixel = devm_clk_hw_get_clk(d->dev, d->pll_clks[DSI_PIXEL_PLL_CLK], "display-init");
	if (IS_ERR(d->pll_pixel))
		return PTR_ERR(d->pll_pixel);

	data = devm_kzalloc(d->dev, struct_size(data, hws, 2), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	data->num = 2;
	data->hws[DSI_BYTE_PLL_CLK] = d->pll_clks[DSI_BYTE_PLL_CLK];
	data->hws[DSI_PIXEL_PLL_CLK] = d->pll_clks[DSI_PIXEL_PLL_CLK];

	np = of_parse_phandle(d->dev->of_node, "samsung,dsi-phy", 0);
	if (!np)
		return -ENODEV;
	ret = of_clk_add_hw_provider(np, of_clk_hw_onecell_get, data);
	of_node_put(np);

	return ret;
}

static void unregister_pll_clks(void *data)
{
	struct display_init *d = data;
	struct device_node *np = of_parse_phandle(d->dev->of_node, "samsung,dsi-phy", 0);

	of_clk_del_provider(np);
	of_node_put(np);
}

static void disable_supplies(void *data)
{
	struct display_init *d = data;

	regulator_bulk_disable(ARRAY_SIZE(display_init_supplies), d->supplies);
}

static int get_resources(struct display_init *d)
{
	static const char * const bus_names[] = { "iface", "bus", "nrt_bus", "core", "vsync" };
	const struct dev_pm_domain_attach_data pd_data = {
		.pd_flags = PD_FLAG_DEV_LINK_ON,
	};
	struct device *dev = d->dev;
	int ret, i;

	ret = of_reserved_mem_region_to_resource(dev->of_node, 0, &d->splash);
	if (ret)
		return dev_err_probe(dev, ret, "no splash memory\n");
	if (resource_size(&d->splash) < CMD_OFFSET + CMD_SIZE)
		return -EINVAL;

	/* Not requested: the MSM driver's, and simpledrm's, to request */
	d->mdss = devm_ioremap(dev, MDSS_BASE, MDSS_SIZE);
	if (!d->mdss)
		return -ENOMEM;
	d->cmd = devm_memremap(dev, d->splash.start + CMD_OFFSET, CMD_SIZE, MEMREMAP_WC);
	if (IS_ERR(d->cmd))
		return PTR_ERR(d->cmd);

	for (i = 0; i < BUS_CLKS; i++)
		d->bus_clks[i].id = bus_names[i];
	ret = devm_clk_bulk_get(dev, BUS_CLKS, d->bus_clks);
	if (ret)
		return dev_err_probe(dev, ret, "clocks\n");
	for (i = 0; i < 2; i++) {
		ret = get_link(d, i);
		if (ret)
			return dev_err_probe(dev, ret, "DSI%d: clocks\n", i);

		d->paths[i] = devm_of_icc_get(dev, i ? "mdp1-mem" : "mdp0-mem");
		if (IS_ERR(d->paths[i]))
			return dev_err_probe(dev, PTR_ERR(d->paths[i]), "interconnect\n");
	}

	/* As they are, until this driver changes them */
	d->reset = devm_gpiod_get(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(d->reset))
		return dev_err_probe(dev, PTR_ERR(d->reset), "reset-gpios\n");
	d->tcon_rdy = devm_gpiod_get(dev, "tcon-rdy", GPIOD_IN);
	if (IS_ERR(d->tcon_rdy))
		return dev_err_probe(dev, PTR_ERR(d->tcon_rdy), "tcon-rdy-gpios\n");

	ret = devm_regulator_bulk_get_const(dev, ARRAY_SIZE(display_init_supplies),
					    display_init_supplies, &d->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "supplies\n");

	ret = devm_pm_domain_attach_list(dev, &pd_data, &d->pds);
	if (ret < 0)
		return dev_err_probe(dev, ret, "power domains\n");

	/*
	 * Last, with nothing left to defer the probe: letting go of them again
	 * would switch the bootloader's panel off
	 */
	ret = regulator_bulk_enable(ARRAY_SIZE(display_init_supplies), d->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable the supplies\n");

	return devm_add_action_or_reset(dev, disable_supplies, d);
}

static int bus_enable(struct display_init *d)
{
	int ret, i;

	/* The whole picture, 60 times a second, is 1 GB/s */
	for (i = 0; i < 2; i++) {
		ret = icc_set_bw(d->paths[i], MBps_to_icc(1200), MBps_to_icc(2400));
		if (ret)
			return ret;
	}

	ret = clk_bulk_prepare_enable(BUS_CLKS, d->bus_clks);
	if (ret)
		return ret;
	d->bus_on = true;

	if (keep)
		return 0;

	ret = clk_set_rate(d->bus_clks[BUS_VSYNC].clk, VSYNC_RATE);

	return ret ?: clk_set_rate(d->bus_clks[BUS_CORE].clk, MDP_RATE);
}

static void display_init_remove(struct platform_device *pdev)
{
	struct display_init *d = platform_get_drvdata(pdev);

	/* The console, and what else draws, first */
	if (!IS_ERR_OR_NULL(d->fb))
		platform_device_unregister(d->fb);

	/* Also with the bootloader's display: idle is what the MSM driver gets */
	if (d->bus_on) {
		display_stop(d);
		clk_bulk_disable_unprepare(BUS_CLKS, d->bus_clks);
	}
}

static int display_init_probe(struct platform_device *pdev)
{
	static const struct simplefb_platform_data fb_data = {
		.width = WIDTH,
		.height = HEIGHT,
		.stride = STRIDE,
		.format = "a8r8g8b8",
	};
	struct device *dev = &pdev->dev;
	struct display_init *d;
	struct resource res;
	int ret;

	if (READ_ONCE(msm_took_over))
		return -ENODEV;

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->dev = dev;
	platform_set_drvdata(pdev, d);

	ret = get_resources(d);
	if (ret)
		return ret;

	ret = bus_enable(d);
	if (ret) {
		if (d->bus_on)
			clk_bulk_disable_unprepare(BUS_CLKS, d->bus_clks);
		return dev_err_probe(dev, ret, "bus\n");
	}

	/*
	 * From here on, never fail: without the display, the framebuffer still
	 * takes the console, and the MSM driver may yet bring the panel up
	 */
	if (!keep) {
		ret = register_pll_clks(d);
		if (!ret)
			ret = devm_add_action_or_reset(dev, unregister_pll_clks, d);
		if (!ret)
			ret = display_start(d);
		if (ret)
			dev_err(dev, "failed to set the display up: %d\n", ret);
		else
			dev_info(dev, "display set up\n");
	}

	res = DEFINE_RES_MEM(d->splash.start, FB_SIZE);
	d->fb = platform_device_register_resndata(NULL, "simple-framebuffer", 0, &res, 1,
						  &fb_data, sizeof(fb_data));
	if (IS_ERR(d->fb))
		dev_err(dev, "failed to register the framebuffer: %pe\n", d->fb);

	return 0;
}

static const struct of_device_id display_init_of_match[] = {
	{ .compatible = "samsung,gts6lwifi-display-init" },
	{ }
};
MODULE_DEVICE_TABLE(of, display_init_of_match);

static struct platform_driver display_init_driver = {
	.probe = display_init_probe,
	.remove = display_init_remove,
	.driver = {
		.name = "gts6lwifi-display-init",
		.of_match_table = display_init_of_match,
		.suppress_bind_attrs = true,
	},
};

/*
 * A driver is about to probe the display subsystem: it is the MSM driver's.
 * Unbinding this driver stops the display and releases all it holds, the
 * GPIOs, pins and PLL clocks which the MSM driver takes among them.
 */
static int display_init_bus_notify(struct notifier_block *nb, unsigned long action,
				   void *data)
{
	struct device *dev = data;

	if (action != BUS_NOTIFY_BIND_DRIVER || !dev->of_node ||
	    !of_device_is_compatible(dev->of_node, "qcom,sm8150-mdss"))
		return NOTIFY_DONE;

	if (!xchg(&msm_took_over, true))
		driver_unregister(&display_init_driver.driver);

	return NOTIFY_OK;
}

static struct notifier_block display_init_nb = {
	.notifier_call = display_init_bus_notify,
};

static int __init display_init_init(void)
{
	int ret;

	ret = platform_driver_register(&display_init_driver);
	if (ret)
		return ret;

	return bus_register_notifier(&platform_bus_type, &display_init_nb);
}
device_initcall(display_init_init);

MODULE_DESCRIPTION("Samsung Galaxy Tab S6 (gts6lwifi) early display setup");
MODULE_LICENSE("GPL");
