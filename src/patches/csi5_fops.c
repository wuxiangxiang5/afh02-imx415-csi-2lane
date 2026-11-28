// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2024, NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 *
 * Tegra CSI5 device common APIs
 */

#include <media/csi.h>
#include <media/mc_common.h>
#include <media/csi5_registers.h>
#include "nvcsi/nvcsi.h"
#include "csi5_fops.h"
#include <linux/nospec.h>
#include <linux/moduleparam.h>
#include <linux/nvhost.h>
#include <linux/tegra-capture-ivc.h>
#include "soc/tegra/camrtc-capture-messages.h"
#include <media/fusa-capture/capture-vi.h>

/* Referred from capture-scheduler.c defined in rtcpu-fw */
#define NUM_CAPTURE_CHANNELS 64

/* Temporary ids for the clients whose channel-id is not yet allocated */
#define NUM_CAPTURE_TRANSACTION_IDS 64

#define TOTAL_CHANNELS (NUM_CAPTURE_CHANNELS + NUM_CAPTURE_TRANSACTION_IDS)

static inline u32 csi5_port_to_stream(u32 csi_port)
{
	return (csi_port < NVCSI_PORT_E) ?
		csi_port : (((csi_port - NVCSI_PORT_E) >> 1U) + NVCSI_PORT_E);
}

static int csi5_power_on(struct tegra_csi_device *csi)
{
	int err = 0;

	dev_dbg(csi->dev, "%s\n", __func__);

	err = nvhost_module_busy(csi->pdev);
	if (err)
		dev_err(csi->dev, "%s:cannot enable csi\n", __func__);

	return err;
}

static int csi5_power_off(struct tegra_csi_device *csi)
{
	dev_dbg(csi->dev, "%s\n", __func__);

	nvhost_module_idle(csi->pdev);

	return 0;
}

static int verify_capture_control_response(const uint32_t result)
{
	int err = 0;

	switch (result) {
	case CAPTURE_OK:
	{
		err = 0;
		break;
	}
	case CAPTURE_ERROR_INVALID_PARAMETER:
	{
		err = -EINVAL;
		break;
	}
	case CAPTURE_ERROR_NO_MEMORY:
	{
		err = -ENOMEM;
		break;
	}
	case CAPTURE_ERROR_BUSY:
	{
		err = -EBUSY;
		break;
	}
	case CAPTURE_ERROR_NOT_SUPPORTED:
	case CAPTURE_ERROR_NOT_INITIALIZED:
	{
		err = -EPERM;
		break;
	}
	case CAPTURE_ERROR_OVERFLOW:
	{
		err = -EOVERFLOW;
		break;
	}
	case CAPTURE_ERROR_NO_RESOURCES:
	{
		err = -ENODEV;
		break;
	}
	default:
	{
		err = -EINVAL;
		break;
	}
	}

	return err;
}

static int csi5_send_control_message(
	struct tegra_vi_channel *chan,
	struct CAPTURE_CONTROL_MSG *msg,
	uint32_t *result)
{
	int err = 0;
	struct vi_capture_control_msg vi_msg;
	(void) memset(&vi_msg, 0, sizeof(vi_msg));
	vi_msg.ptr = (uint64_t)msg;
	vi_msg.size = sizeof(*msg);
	vi_msg.response = (uint64_t)msg;

	err = vi_capture_control_message(chan, &vi_msg);
	if (err < 0)
		return err;

	return verify_capture_control_response(*result);
}

static int csi5_stream_open(struct tegra_csi_channel *chan, u32 stream_id,
	u32 csi_port)
{

	struct tegra_csi_device *csi = chan->csi;
	struct tegra_channel *tegra_chan =
			v4l2_get_subdev_hostdata(&chan->subdev);
	struct CAPTURE_CONTROL_MSG msg;
	int vi_port = 0;
	/* If the tegra_vi_channel is NULL it means that is PCL TPG usecase where fusa UMD opens the
	 * VI channel and sends channel messages but for CSI messages it uses this V4L2 path.
	 * In such a case query fusacapture KMD for the tegra_vi_channel associated with the
	 * current stream id/vc id combination.
	 * If still NULL, we are in erroroneous state, exit with error.
	 */
	if (tegra_chan->tegra_vi_channel[0] == NULL) {
		tegra_chan->tegra_vi_channel[0] = get_tegra_vi_channel(stream_id,
								tegra_chan->virtual_channel);
		if (tegra_chan->tegra_vi_channel[0] == NULL) {
			dev_err(csi->dev, "%s: VI channel not found for stream- %d vc- %d\n",
				__func__,stream_id,tegra_chan->virtual_channel);
			return -EINVAL;
		}
	}

	/* Open NVCSI stream */
	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_PHY_STREAM_OPEN_REQ;

	msg.phy_stream_open_req.stream_id = stream_id;
	msg.phy_stream_open_req.csi_port = csi_port;

	if (tegra_chan->valid_ports > 1)
		vi_port = (stream_id > 0) ? 1 : 0;
	else
		vi_port = 0;

	return csi5_send_control_message(tegra_chan->tegra_vi_channel[vi_port], &msg,
							&msg.phy_stream_open_resp.result);
}

static void csi5_stream_close(struct tegra_csi_channel *chan, u32 stream_id,
	u32 csi_port)
{
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_channel *tegra_chan =
			v4l2_get_subdev_hostdata(&chan->subdev);
	int err = 0;
	int vi_port = 0;

	struct CAPTURE_CONTROL_MSG msg;

	/* Close NVCSI stream */
	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_PHY_STREAM_CLOSE_REQ;

	msg.phy_stream_close_req.stream_id = stream_id;
	msg.phy_stream_close_req.csi_port = csi_port;

	if (tegra_chan->valid_ports > 1)
		vi_port = (stream_id > 0) ? 1 : 0;
	else
		vi_port = 0;

	err = csi5_send_control_message(tegra_chan->tegra_vi_channel[vi_port], &msg,
							&msg.phy_stream_open_resp.result);
	if (err < 0) {
		dev_err(csi->dev, "%s: Error in closing stream_id=%u, csi_port=%u\n",
			__func__, stream_id, csi_port);
	}

	return;
}

/* IMX415DBG: 可运行时调的 CIL 参数，免去每次重启一轮 */
static unsigned int imx415dbg_swizzle;      /* brick_config.lane_swizzle，驱动原本恒为 0 */
module_param(imx415dbg_swizzle, uint, 0644);
static int imx415dbg_pol = -1;   /* -1=用 DT 值，0..15=强制极性组合 */
module_param(imx415dbg_pol, int, 0644);
static unsigned int imx415dbg_mipiclk;  /* kHz，0=用 DT 值 */
module_param(imx415dbg_mipiclk, uint, 0644);
static int imx415dbg_phymode = -1;  /* -1=用 DT，0=DPHY，1=CPHY */
module_param(imx415dbg_phymode, int, 0644);
static unsigned int imx415dbg_tclksettle;   /* cil_config.t_clk_settle，驱动原本恒为 0(自动) */
module_param(imx415dbg_tclksettle, uint, 0644);

/* IMX415DBG: 记住最后一次配置的通道，供 dumpregs 触发器使用 */
static struct tegra_csi_channel *imx415dbg_chan;
static u32 imx415dbg_stream_id;
static u32 imx415dbg_csi_port;
static int imx415dbg_vi_port;

static int csi5_stream_set_config(struct tegra_csi_channel *chan, u32 stream_id,
	u32 csi_port, int csi_lanes)
{
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_channel *tegra_chan =
			v4l2_get_subdev_hostdata(&chan->subdev);

	struct camera_common_data *s_data = chan->s_data;
	const struct sensor_mode_properties *mode = NULL;

	unsigned int cil_settletime = 0;
	unsigned int lane_polarity = 0;
	int vi_port = 0;

	struct CAPTURE_CONTROL_MSG msg;
	struct nvcsi_brick_config brick_config;
	struct nvcsi_cil_config cil_config;
	struct nvcsi_error_config err_config;
	u32 phy_mode = read_phy_mode_from_dt(chan);
	bool is_cphy = (phy_mode == CSI_PHY_MODE_CPHY);
	dev_dbg(csi->dev, "%s: stream_id=%u, csi_port=%u\n",
		__func__, stream_id, csi_port);

	/* Attempt to find the brick config from the device tree */
	if (s_data) {
		int idx = s_data->mode_prop_idx;

		dev_dbg(csi->dev, "cil_settingtime is pulled from device");
		if (idx < s_data->sensor_props.num_modes) {
			mode = &s_data->sensor_props.sensor_modes[idx];
			cil_settletime = mode->signal_properties.cil_settletime;
			lane_polarity = mode->signal_properties.lane_polarity;
		} else {
			dev_dbg(csi->dev, "mode not listed in DT, use default");
			cil_settletime = 0;
			lane_polarity = 0;
		}
	} else if (chan->of_node) {
		int err = 0;
		const char *str = NULL;

		dev_dbg(csi->dev,
			"cil_settletime is pulled from device of_node");
		err = of_property_read_string(chan->of_node, "cil_settletime",
			&str);
		if (!err) {
			err = kstrtou32(str, 10, &cil_settletime);
			if (err) {
				dev_dbg(csi->dev,
					"no cil_settletime in of_node");
				cil_settletime = 0;
			}
		}
		/* Reset string pointer for the next property */
		str = NULL;
		err = of_property_read_string(chan->of_node, "lane_polarity",
			&str);
		if (!err) {
			err = kstrtou32(str, 10, &lane_polarity);
			if (err) {
				dev_dbg(csi->dev,
					"no lane_polarity in of_node");
				lane_polarity = 0;
			}
		}
	}

	/* Brick config */
	memset(&brick_config, 0, sizeof(brick_config));
	brick_config.phy_mode = (!is_cphy) ?
		NVCSI_PHY_TYPE_DPHY : NVCSI_PHY_TYPE_CPHY;
	if (imx415dbg_phymode >= 0)
		brick_config.phy_mode = imx415dbg_phymode ?
			NVCSI_PHY_TYPE_CPHY : NVCSI_PHY_TYPE_DPHY;
	brick_config.lane_swizzle = imx415dbg_swizzle;

	/* Lane polarity */
	if (!is_cphy) {
		unsigned int index = 0;

		if (imx415dbg_pol >= 0)
			lane_polarity = (unsigned int)imx415dbg_pol;
		for (index = 0; index < NVCSI_BRICK_NUM_LANES; index++)
			brick_config.lane_polarity[index] = (lane_polarity >> index) & (0x1);
	}

	/* CIL config */
	memset(&cil_config, 0, sizeof(cil_config));
	cil_config.num_lanes = csi_lanes;
	cil_config.lp_bypass_mode = is_cphy ? 0 : 1;
	cil_config.t_hs_settle = cil_settletime;
	cil_config.t_clk_settle = imx415dbg_tclksettle;

	if (s_data && !chan->pg_mode)
		cil_config.mipi_clock_rate = read_mipi_clk_from_dt(chan) / 1000;
	else
		cil_config.mipi_clock_rate = csi->clk_freq / 1000;

	if (imx415dbg_mipiclk)
		cil_config.mipi_clock_rate = imx415dbg_mipiclk;

	memset(&err_config, 0, sizeof(err_config));
	/* 原厂代码把 err_config 全部留 0 却仍置 NVCSI_CONFIG_FLAG_ERROR，
	 * 等于告诉 RCE「用我这份全零掩码」，把 CIL/stream 中断全部闸死 ——
	 * RCE irqstat 里 nvcsi 这条中断线因此永远是 0，PHY 层完全不可观测。
	 * 打开 LIC 上报通道，让 D-PHY 错误能浮出水面。 */
	err_config.host1x_intr_mask_lic = NVCSI_INTR_CONFIG_MASK_HOST1X;
	err_config.stream_intr_mask_lic = 0xffU;
	err_config.cil_intr0_mask_lic = NVCSI_INTR_CONFIG_MASK_CIL_INTR0;
	err_config.cil_intr1_mask_lic = NVCSI_INTR_CONFIG_MASK_CIL_INTR1;
	err_config.status2vi_notify_mask = NVCSI_INTR_CONFIG_MASK_STATUS2VI;
	/* IMX415DBG: LIC 之外还有 HSM（硬件安全管理器）这条独立上报路径，
	 * 原厂默认值非零，此处一并打开。 */
	err_config.cil_intr_mask_hsm = NVCSI_ERROR_CFG_DFLT_CIL_INTR_HSM;
	err_config.cil_intr_type_hsm = NVCSI_ERROR_CFG_DFLT_CIL_INTR_TYPE_HSM;
	err_config.stream_intr_mask_hsm = 0xffU;
	err_config.host1x_intr_mask_hsm = NVCSI_INTR_CONFIG_MASK_HOST1X;

	/* Set NVCSI stream config */
	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_CSI_STREAM_SET_CONFIG_REQ;

	msg.csi_stream_set_config_req.stream_id = stream_id;
	msg.csi_stream_set_config_req.csi_port = csi_port;
	msg.csi_stream_set_config_req.brick_config = brick_config;
	msg.csi_stream_set_config_req.cil_config = cil_config;
	msg.csi_stream_set_config_req.error_config = err_config;
	msg.csi_stream_set_config_req.config_flags = NVCSI_CONFIG_FLAG_BRICK |
						NVCSI_CONFIG_FLAG_CIL | NVCSI_CONFIG_FLAG_ERROR;

	if (tegra_chan->valid_ports > 1)
		vi_port = (stream_id > 0) ? 1 : 0;
	else
		vi_port = 0;

	dev_info(csi->dev,
		"IMX415DBG cfg: stream=%u port=%u lanes=%u settle=%u mipiclk=%ukHz pol=%u%u%u%u phy=%u swz=%u tclk=%u errmask=%08x/%08x\n",
		stream_id, csi_port, cil_config.num_lanes, cil_config.t_hs_settle,
		cil_config.mipi_clock_rate,
		brick_config.lane_polarity[0], brick_config.lane_polarity[1],
		brick_config.lane_polarity[2], brick_config.lane_polarity[3],
		brick_config.phy_mode, brick_config.lane_swizzle,
		cil_config.t_clk_settle,
		err_config.cil_intr0_mask_lic, err_config.cil_intr1_mask_lic);

	imx415dbg_chan = chan;
	imx415dbg_stream_id = stream_id;
	imx415dbg_csi_port = csi_port;
	imx415dbg_vi_port = vi_port;

	{
		int dbg_err = csi5_send_control_message(
				tegra_chan->tegra_vi_channel[vi_port], &msg,
				&msg.csi_stream_set_config_resp.result);
		dev_info(csi->dev, "IMX415DBG cfg resp: err=%d result=%u\n",
			dbg_err, msg.csi_stream_set_config_resp.result);
		return dbg_err;
	}
}

/* IMX415DBG：ABI 里有 CAPTURE_PHY_STREAM_DUMPREGS_REQ(0x3C)，让 RCE 代读 NVCSI/CIL
 * 寄存器（不碰 devmem、不会锁总线），但原厂 Linux 侧没有任何代码发它。
 * 挂成 module_param，就能在传感器正在发送的那一刻手动触发：
 *     echo 1 > /sys/module/tegra_camera/parameters/imx415dbg_dumpregs
 * 寄存器内容由 RCE 固件打印，配合 rtcpu-debug 的 log-level 落到 dmesg 的 [RCE] 行。 */
static int imx415dbg_dump_set(const char *val, const struct kernel_param *kp)
{
	struct CAPTURE_CONTROL_MSG msg;
	struct tegra_channel *tegra_chan;
	int err;

	if (!imx415dbg_chan) {
		pr_info("IMX415DBG dumpregs: 还没有配置过任何 stream\n");
		return 0;
	}

	tegra_chan = v4l2_get_subdev_hostdata(&imx415dbg_chan->subdev);
	if (!tegra_chan || !tegra_chan->tegra_vi_channel[imx415dbg_vi_port]) {
		pr_info("IMX415DBG dumpregs: 通道未打开\n");
		return 0;
	}

	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_PHY_STREAM_DUMPREGS_REQ;
	msg.phy_stream_dumpregs_req.stream_id = imx415dbg_stream_id;
	msg.phy_stream_dumpregs_req.csi_port = imx415dbg_csi_port;

	err = csi5_send_control_message(
			tegra_chan->tegra_vi_channel[imx415dbg_vi_port], &msg,
			&msg.phy_stream_dumpregs_resp.result);

	pr_info("IMX415DBG dumpregs: stream=%u port=%u err=%d result=%u\n",
		imx415dbg_stream_id, imx415dbg_csi_port, err,
		msg.phy_stream_dumpregs_resp.result);
	return 0;
}


/* IMX415DBG: NVCSI 像素解析器看门狗（ABI 有、原厂驱动从不调用）。
 * 它在收不到像素行时超时报错，是本案唯一能自证"中断通路是否工作"的手段。 */
static int imx415dbg_wdt_set(const char *val, const struct kernel_param *kp)
{
	struct CAPTURE_CONTROL_MSG msg;
	struct tegra_channel *tegra_chan;
	unsigned int period;
	int err;

	if (kstrtouint(val, 0, &period))
		return -EINVAL;

	if (!imx415dbg_chan) {
		pr_info("IMX415DBG wdt: 还没有配置过任何 stream\n");
		return 0;
	}

	tegra_chan = v4l2_get_subdev_hostdata(&imx415dbg_chan->subdev);
	if (!tegra_chan || !tegra_chan->tegra_vi_channel[imx415dbg_vi_port]) {
		pr_info("IMX415DBG wdt: 通道未打开\n");
		return 0;
	}

	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_CSI_STREAM_SET_PARAM_REQ;
	msg.csi_stream_set_param_req.stream_id = imx415dbg_stream_id;
	msg.csi_stream_set_param_req.virtual_channel_id = 0;
	msg.csi_stream_set_param_req.param_type = NVCSI_PARAM_TYPE_WATCHDOG;
	msg.csi_stream_set_param_req.watchdog_config.enable = period ? 1 : 0;
	msg.csi_stream_set_param_req.watchdog_config.period = period;

	err = csi5_send_control_message(
			tegra_chan->tegra_vi_channel[imx415dbg_vi_port], &msg,
			&msg.csi_stream_set_param_resp.result);

	pr_info("IMX415DBG wdt: stream=%u period=%u err=%d result=%u\n",
		imx415dbg_stream_id, period, err,
		msg.csi_stream_set_param_resp.result);
	return 0;
}

static const struct kernel_param_ops imx415dbg_wdt_ops = {
	.set = imx415dbg_wdt_set,
};
module_param_cb(imx415dbg_wdt, &imx415dbg_wdt_ops, NULL, 0644);

static const struct kernel_param_ops imx415dbg_dump_ops = {
	.set = imx415dbg_dump_set,
};
module_param_cb(imx415dbg_dumpregs, &imx415dbg_dump_ops, NULL, 0644);

static int csi5_stream_tpg_start(struct tegra_csi_channel *chan, u32 stream_id,
	u32 virtual_channel_id)
{
	int err = 0;
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_csi_port *port = &chan->ports[0];
	struct tegra_channel *tegra_chan =
		v4l2_get_subdev_hostdata(&chan->subdev);

	struct CAPTURE_CONTROL_MSG msg;
	union nvcsi_tpg_config *tpg_config = NULL;

	dev_dbg(csi->dev, "%s: stream_id=%u, virtual_channel_id=%d\n",
		__func__, stream_id, virtual_channel_id);

	/* Set TPG config for a virtual channel */
	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_CSI_STREAM_TPG_SET_CONFIG_REQ;

	tpg_config = &(msg.csi_stream_tpg_set_config_req.tpg_config);

	csi->get_tpg_settings(port, tpg_config);
	err = csi5_send_control_message(tegra_chan->tegra_vi_channel[0], &msg,
			&msg.csi_stream_tpg_set_config_resp.result);
	if (err < 0) {
		dev_err(csi->dev, "%s: Error in TPG set config stream_id=%u, csi_port=%u\n",
			__func__, port->stream_id, port->csi_port);
	}

	/* Enable TPG on a stream */
	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_CSI_STREAM_TPG_START_RATE_REQ;

	msg.csi_stream_tpg_start_rate_req.stream_id = stream_id;
	msg.csi_stream_tpg_start_rate_req.virtual_channel_id = virtual_channel_id;
	msg.csi_stream_tpg_start_rate_req.frame_rate = port->framerate;

	err = csi5_send_control_message(tegra_chan->tegra_vi_channel[0], &msg,
			&msg.csi_stream_tpg_start_resp.result);
	if (err < 0) {
		dev_err(csi->dev, "%s: Error in TPG start stream_id=%u, csi_port=%u\n",
			__func__, port->stream_id, port->csi_port);
	}

	return err;
}

static void csi5_stream_tpg_stop(struct tegra_csi_channel *chan, u32 stream_id,
	u32 virtual_channel_id)
{
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_channel *tegra_chan =
		v4l2_get_subdev_hostdata(&chan->subdev);
	int err = 0;

	struct CAPTURE_CONTROL_MSG msg;

	dev_dbg(csi->dev, "%s: stream_id=%u, virtual_channel_id=%d\n",
		__func__, stream_id, virtual_channel_id);

	/* Disable TPG on a stream */
	memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_CSI_STREAM_TPG_STOP_REQ;

	msg.csi_stream_tpg_stop_req.stream_id = stream_id;
	msg.csi_stream_tpg_stop_req.virtual_channel_id = virtual_channel_id;

	err = csi5_send_control_message(tegra_chan->tegra_vi_channel[0], &msg,
			&msg.csi_stream_tpg_stop_resp.result);
	if (err < 0) {
		dev_err(csi->dev, "%s: Error in TPG stop stream_id=%u\n",
			__func__, stream_id);
	}
}

/* Transform the user mode setting to TPG recoginzable equivalent. Gain ratio
 * supported by TPG is in range of 0.125 to 8. From userspace we multiply the
 * gain setting by 8, before v4l2 ioctl call. It is tranformed before
 * IVC message
 */
static int get_tpg_gain_ratio_setting(int gain_ratio_tpg,
					uint32_t *apply_gain_ratio)
{
	uint8_t idx;
	const uint32_t tpg_gain_ratio_settings[] = {
		CAPTURE_CSI_STREAM_TPG_GAIN_RATIO_ONE_EIGHTH,
		CAPTURE_CSI_STREAM_TPG_GAIN_RATIO_ONE_FOURTH,
		CAPTURE_CSI_STREAM_TPG_GAIN_RATIO_HALF,
		CAPTURE_CSI_STREAM_TPG_GAIN_RATIO_NONE,
		CAPTURE_CSI_STREAM_TPG_GAIN_RATIO_TWO_TO_ONE,
		CAPTURE_CSI_STREAM_TPG_GAIN_RATIO_FOUR_TO_ONE,
		CAPTURE_CSI_STREAM_TPG_GAIN_RATIO_EIGHT_TO_ONE};

	idx = order_base_2(gain_ratio_tpg);
	if (idx >= ARRAY_SIZE(tpg_gain_ratio_settings))
		return -EINVAL;

	*apply_gain_ratio = tpg_gain_ratio_settings[idx];
	return 0;
}

int csi5_tpg_set_gain(struct tegra_csi_channel *chan, int gain_ratio_tpg)
{
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_csi_port *port = &chan->ports[0];
	struct tegra_channel *tegra_chan =
		v4l2_get_subdev_hostdata(&chan->subdev);
	int err = 0;
	struct CAPTURE_CONTROL_MSG msg;

	if (!chan->pg_mode) {
		dev_err(csi->dev, "Gain to be set only in TPG mode\n");
		return -EINVAL;
	}

	if (tegra_chan->tegra_vi_channel[0] == NULL) {
		/* We come here during initial v4l2 ctrl setup during TPG LKM
		 * loading
		 */
		dev_dbg(csi->dev, "VI channel is not setup yet\n");
		return 0;
	}

	(void)memset(&msg, 0, sizeof(msg));
	msg.header.msg_id = CAPTURE_CSI_STREAM_TPG_APPLY_GAIN_REQ;
	msg.csi_stream_tpg_apply_gain_req.stream_id = port->stream_id;
	msg.csi_stream_tpg_apply_gain_req.virtual_channel_id =
		port->virtual_channel_id;
	err = get_tpg_gain_ratio_setting(gain_ratio_tpg,
		&msg.csi_stream_tpg_apply_gain_req.gain_ratio);
	if (err < 0) {
		dev_err(csi->dev, "%s: Error in setting TPG gain ratio\n",
			__func__);
		return err;
	}

	err = csi5_send_control_message(tegra_chan->tegra_vi_channel[0], &msg,
			&msg.csi_stream_tpg_apply_gain_resp.result);
	if (err < 0) {
		dev_err(csi->dev, "%s: Error in setting TPG gain stream_id=%u, csi_port=%u\n",
			__func__, port->stream_id, port->csi_port);
	}

	return err;
}

static int csi5_start_streaming(struct tegra_csi_channel *chan, int port_idx)
{
	int err = 0, num_lanes;
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_csi_port *port = &chan->ports[port_idx];
	u32 csi_pt, st_id, vc_id;

	if (chan->pg_mode) {
		csi_pt = NVCSI_PORT_UNSPECIFIED;
		st_id = port->stream_id;
	} else {
		csi_pt = port->csi_port;
		st_id = csi5_port_to_stream(port->csi_port);
	}
	vc_id = port->virtual_channel_id;
	num_lanes = port->lanes;

	dev_dbg(csi->dev, "%s: csi_pt=%u, st_id=%u, vc_id=%u, pg_mode=0x%x\n",
		__func__, csi_pt, st_id, vc_id, chan->pg_mode);

	if (!chan->pg_mode)
		csi5_stream_set_config(chan, st_id, csi_pt, num_lanes);

	csi5_stream_open(chan, st_id, csi_pt);

	/* IMX415DBG: 原厂顺序是先 0x40(SET_CONFIG) 后 0x36(PHY_STREAM_OPEN)。
	 * 若 RCE 在 open 时复位 CIL，先下发的配置就被冲掉了 —— open 之后再补发一次。 */
	if (!chan->pg_mode)
		csi5_stream_set_config(chan, st_id, csi_pt, num_lanes);

	if (chan->pg_mode) {
		err = csi5_stream_tpg_start(chan, st_id, vc_id);
		if (err)
			return err;
	}

	return err;
}

static void csi5_stop_streaming(struct tegra_csi_channel *chan, int port_idx)
{
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_csi_port *port = &chan->ports[port_idx];
	u32 csi_pt, st_id, vc_id;

	if (chan->pg_mode) {
		csi_pt = NVCSI_PORT_UNSPECIFIED;
		st_id = port->stream_id;
	} else {
		csi_pt = port->csi_port;
		st_id = csi5_port_to_stream(port->csi_port);
	}
	vc_id = port->virtual_channel_id;

	dev_dbg(csi->dev, "%s: csi_pt=%u, st_id=%u, vc_id=%u, pg_mode=0x%x\n",
		__func__, csi_pt, st_id, vc_id, chan->pg_mode);

	if (chan->pg_mode)
		csi5_stream_tpg_stop(chan, st_id, vc_id);

	csi5_stream_close(chan, st_id, csi_pt);
}

static int csi5_error_recover(struct tegra_csi_channel *chan, int port_idx)
{
	int err = 0;
	struct tegra_csi_device *csi = chan->csi;
	struct tegra_csi_port *port = &chan->ports[0];

	csi5_stop_streaming(chan, port_idx);

	err = csi5_start_streaming(chan, port_idx);
	if (err) {
		dev_err(csi->dev, "failed to restart csi stream %d\n",
			csi5_port_to_stream(port->csi_port));
	}

	return err;
}

static int csi5_mipi_cal(struct tegra_csi_channel *chan)
{
	/* Camera RTCPU handles MIPI calibration */
	return 0;
}

static int csi5_hw_init(struct tegra_csi_device *csi)
{
	dev_dbg(csi->dev, "%s\n", __func__);

	csi->iomem[0] = csi->iomem_base + CSI5_TEGRA_CSI_STREAM_0_BASE;
	csi->iomem[1] = csi->iomem_base + CSI5_TEGRA_CSI_STREAM_2_BASE;
	csi->iomem[2] = csi->iomem_base + CSI5_TEGRA_CSI_STREAM_4_BASE;

	return 0;
}

struct tegra_csi_fops csi5_fops = {
	.csi_power_on = csi5_power_on,
	.csi_power_off = csi5_power_off,
	.csi_start_streaming = csi5_start_streaming,
	.csi_stop_streaming = csi5_stop_streaming,
	.csi_error_recover = csi5_error_recover,
	.mipical = csi5_mipi_cal,
	.hw_init = csi5_hw_init,
	.tpg_set_gain = csi5_tpg_set_gain,
};
EXPORT_SYMBOL(csi5_fops);
