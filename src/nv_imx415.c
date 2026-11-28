// SPDX-License-Identifier: GPL-2.0-only
/*
 * nv_imx415.c - Sony IMX415 sensor driver (NVIDIA Tegra Camera Framework 2.0)
 *
 * Target: Jetson Orin Nano 8GB (P3767-0003) / MiLianKe MLK-AFH02 carrier, J30/J26
 *         3864x2192 RAW10, 2-lane MIPI CSI-2, 891 Mbps/lane, 15 fps
 *
 *   IMX415 模组【没有晶振，INCK 由 Jetson 的 extperiph 输出提供】，
 *   因此 board_setup 必须显式 camera_common_mclk_enable()，否则传感器内部
 *   完全不工作，I2C 一定 -EREMOTEIO / probe failed -121。
 */

/* #include <nvidia/conftest.h>  板上编译：驱动与相机头文件链均未使用其宏 */

#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/gpio.h>
#include <linux/module.h>
#include <linux/seq_file.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/math64.h>	/* div64_s64 / div64_u64 —— OOT 开了 -Werror，别靠间接包含 */
#include <linux/version.h>	/* KERNEL_VERSION / LINUX_VERSION_CODE，同上，别靠间接包含 */

#include <media/tegra_v4l2_camera.h>
#include <media/tegracam_core.h>

/* camera_gpio.h: 驱动零使用，板上编译时移除（模板遗留） */
#include "imx415_mode_tbls.h"

/*
 * IMX415 内部 1H 计数器跑在 PLL 系统时钟 74.25 MHz 上，
 * 与 INCK 取 27 还是 37.125 MHz 无关。
 * 曝光/帧率的全部换算都以它为基准，必须和 DT 里的 pix_clk_hz 一致。
 */
#define IMX415_SENSOR_INTERNAL_CLK_FREQ	74250000

#define IMX415_SENSOR_INFO_ADDR_LSB	0x3F12
#define IMX415_SENSOR_INFO_ADDR_MSB	0x3F13
#define IMX415_SENSOR_INFO_MASK		0x0FFF
#define IMX415_CHIP_ID			0x0514

static const struct of_device_id imx415_of_match[] = {
	{ .compatible = "nvidia,imx415", },
	{ },
};
MODULE_DEVICE_TABLE(of, imx415_of_match);

static const u32 ctrl_cid_list[] = {
	TEGRA_CAMERA_CID_GAIN,
	TEGRA_CAMERA_CID_EXPOSURE,
	TEGRA_CAMERA_CID_FRAME_RATE,
	TEGRA_CAMERA_CID_SENSOR_MODE_ID,
};

struct imx415 {
	struct i2c_client		*i2c_client;
	struct v4l2_subdev		*subdev;
	u32				frame_length;	/* VMAX，单位: 行 */
	u32				coarse_time;	/* 上次生效的积分行数；VMAX 变了要靠它重算 SHR0 */
	bool				group_hold_active;	/* 框架已开 group hold，setter 内不要重复包 */
	struct camera_common_data	*s_data;
	struct tegracam_device		*tc_dev;
};

static const struct regmap_config sensor_regmap_config = {
	.reg_bits	= 16,
	.val_bits	= 8,
	.cache_type	= REGCACHE_RBTREE,
	.use_single_read  = true,
	.use_single_write = true,
};

/* ---- 寄存器拆分小工具 ----------------------------------------------------- */

/* VMAX: 24bit little-endian @ 0x3024/25/26 */
static inline void imx415_get_vmax_regs(imx415_reg *regs, u32 vmax)
{
	regs[0].addr = IMX415_VMAX_ADDR_LSB;
	regs[0].val  = vmax & 0xff;
	regs[1].addr = IMX415_VMAX_ADDR_MID;
	regs[1].val  = (vmax >> 8) & 0xff;
	regs[2].addr = IMX415_VMAX_ADDR_MSB;
	regs[2].val  = (vmax >> 16) & 0x0f;
}

/* SHR0: 24bit little-endian @ 0x3050/51/52，曝光行数 = VMAX - SHR0 */
static inline void imx415_get_shr0_regs(imx415_reg *regs, u32 shr0)
{
	regs[0].addr = IMX415_SHR0_ADDR_LSB;
	regs[0].val  = shr0 & 0xff;
	regs[1].addr = IMX415_SHR0_ADDR_MID;
	regs[1].val  = (shr0 >> 8) & 0xff;
	regs[2].addr = IMX415_SHR0_ADDR_MSB;
	regs[2].val  = (shr0 >> 16) & 0x0f;
}

/* GAIN: 16bit little-endian @ 0x3090/91，0.3 dB/step，0..240 (=72dB) */
static inline void imx415_get_gain_regs(imx415_reg *regs, u16 gain)
{
	regs[0].addr = IMX415_GAIN_ADDR_LSB;
	regs[0].val  = gain & 0xff;
	regs[1].addr = IMX415_GAIN_ADDR_MSB;
	regs[1].val  = (gain >> 8) & 0x07;
}

static inline int imx415_read_reg(struct camera_common_data *s_data,
				  u16 addr, u8 *val)
{
	int err;
	u32 reg_val = 0;

	err = regmap_read(s_data->regmap, addr, &reg_val);
	*val = reg_val & 0xff;

	return err;
}

static inline int imx415_write_reg(struct camera_common_data *s_data,
				   u16 addr, u8 val)
{
	int err;

	err = regmap_write(s_data->regmap, addr, val);
	if (err)
		dev_err(s_data->dev, "%s: i2c write failed, 0x%x = %x",
			__func__, addr, val);

	return err;
}

static int imx415_write_table(struct imx415 *priv, const imx415_reg table[])
{
	return regmap_util_write_table_8(priv->s_data->regmap, table, NULL, 0,
					 IMX415_TABLE_WAIT_MS,
					 IMX415_TABLE_END);
}

static int imx415_write_regs(struct imx415 *priv, imx415_reg *regs, int n)
{
	int i, err;

	for (i = 0; i < n; i++) {
		err = imx415_write_reg(priv->s_data, regs[i].addr, regs[i].val);
		if (err)
			return err;
	}

	return 0;
}

/*
 * 当前模式的像素时钟 —— 取自 DT 的 pix_clk_hz，不用写死的常量。
 *
 * AFH02 mode0 scales HMAX (2200) to a DT line_length of 5280
 * at the 178.2 MHz aggregate pixel rate. Sensor timing uses 74.25 MHz.
 *    混用不会报错，只是帧率算出来偏 4.8 倍、曝光短 4.8 倍。
 *    真正决定结果的是 pix_clk/line_length 这个比值。
 */
static inline u64 imx415_pix_clk(struct camera_common_data *s_data)
{
	const struct sensor_mode_properties *mode =
		&s_data->sensor_props.sensor_modes[s_data->mode_prop_idx];
	u64 v = mode->signal_properties.pixel_clock.val;

	/* DT 没填时退回原常量，行为与改动前一致 */
	return v ? v : IMX415_SENSOR_INTERNAL_CLK_FREQ;
}

/* ---- tegracam control ops ------------------------------------------------- */

static int imx415_set_group_hold(struct tegracam_device *tc_dev, bool val)
{
	struct imx415 *priv = (struct imx415 *)tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	int err;

	err = imx415_write_reg(s_data, IMX415_GROUP_HOLD_ADDR, val ? 1 : 0);
	if (err)
		dev_err(tc_dev->dev, "%s: group hold error\n", __func__);
	else
		priv->group_hold_active = val;

	return err;
}

/*
 * 出流中改多字节寄存器（VMAX / SHR0 各 3 字节）要用 REGHOLD 包住，否则 VSYNC
 * 落在 LSB 与 MSB 之间时传感器会锁存新旧混合值，偶发单帧亮度/帧长跳变。
 * ⚠️ 必须看 group_hold_active：Argus 路径上框架已经开着 group hold，无条件在
 *    setter 末尾写 REGHOLD=0 会提前解除框架那一批的原子性，把
 *    gain+exposure+framerate 拆开。
 */
static inline void imx415_hold_begin(struct imx415 *priv)
{
	if (!priv->group_hold_active)
		imx415_write_reg(priv->s_data, IMX415_GROUP_HOLD_ADDR, 0x01);
}

static inline void imx415_hold_end(struct imx415 *priv)
{
	if (!priv->group_hold_active)
		imx415_write_reg(priv->s_data, IMX415_GROUP_HOLD_ADDR, 0x00);
}

/*
 * 增益。DT 里 gain_factor = 10，即 val 的单位是 0.1 dB。
 * 传感器 0x3090 的单位是 0.3 dB/step  =>  reg = val / 3
 */
static int imx415_set_gain(struct tegracam_device *tc_dev, s64 val)
{
	struct imx415 *priv = (struct imx415 *)tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	struct device *dev = tc_dev->dev;
	const struct sensor_mode_properties *mode =
		&s_data->sensor_props.sensor_modes[s_data->mode_prop_idx];
	imx415_reg gain_regs[2];
	u16 gain;

	if (val < mode->control_properties.min_gain_val)
		val = mode->control_properties.min_gain_val;
	else if (val > mode->control_properties.max_gain_val)
		val = mode->control_properties.max_gain_val;

	gain = (u16)div64_s64(val, 3);

	if (gain > IMX415_MAX_GAIN)
		gain = IMX415_MAX_GAIN;

	dev_dbg(dev, "%s: val=%lld (0.1dB) -> reg=%u (0.3dB step, %u.%u dB)\n",
		__func__, val, gain, gain * 3 / 10, (gain * 3) % 10);

	imx415_get_gain_regs(gain_regs, gain);

	return imx415_write_regs(priv, gain_regs, ARRAY_SIZE(gain_regs));
}

/*
 * 帧率 -> VMAX
 *   frame_length = pix_clk_hz * framerate_factor / line_length / val
 *   15 fps: 74250000 * 1e6 / 2200 / 15e6 = 2250
 */
static int imx415_set_frame_rate(struct tegracam_device *tc_dev, s64 val)
{
	struct imx415 *priv = (struct imx415 *)tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	struct device *dev = tc_dev->dev;
	const struct sensor_mode_properties *mode =
		&s_data->sensor_props.sensor_modes[s_data->mode_prop_idx];
	imx415_reg vmax_regs[3];
	u32 frame_length;
	int err;

	if (val == 0 || mode->image_properties.line_length == 0)
		return -EINVAL;

	frame_length = (u32)div64_u64(
		imx415_pix_clk(s_data) *
			mode->control_properties.framerate_factor,
		(u64)mode->image_properties.line_length * val);

	if (frame_length < IMX415_MIN_FRAME_LENGTH)
		frame_length = IMX415_MIN_FRAME_LENGTH;
	else if (frame_length > IMX415_MAX_FRAME_LENGTH)
		frame_length = IMX415_MAX_FRAME_LENGTH;

	dev_dbg(dev, "%s: %lld e-6 fps -> VMAX=%u lines\n",
		__func__, val, frame_length);

	imx415_hold_begin(priv);
	imx415_get_vmax_regs(vmax_regs, frame_length);
	err = imx415_write_regs(priv, vmax_regs, ARRAY_SIZE(vmax_regs));
	if (err) {
		imx415_hold_end(priv);
		dev_err(dev, "%s: VMAX write error\n", __func__);
		return err;
	}

	priv->frame_length = frame_length;

	/*
	 * 🔴 VMAX 变了，传感器里的 SHR0 仍是相对【旧 VMAX】的绝对行号，必须重下：
	 *     降帧率 -> 曝光被动变长（v4l2-ctl -l 仍显示旧值，看不出来）
	 *     升帧率 -> SHR0 > VMAX，积分行数为负 -> 全黑 / vi5 syncpt timeout，
	 *               且不会自愈，除非再动一次曝光控件
	 * ⚠️ 这里【绝不能】用 v4l2_ctrl_find() 去读 EXPOSURE 控件：本函数由
	 *    tegracam_s_ctrl 调进来时 ctrl_handler->lock 已被 v4l2 框架持有，
	 *    find_ref_lock() 会再锁同一把非递归 mutex -> 死锁挂死内核。
	 *    所以用 priv->coarse_time 缓存上次生效的积分行数。
	 *    （start_streaming 里那几处是安全的：s_stream 路径不持该锁。）
	 */
	if (priv->coarse_time) {
		imx415_reg shr0_regs[3];
		u32 coarse = priv->coarse_time;
		u32 max_coarse = frame_length - IMX415_MIN_SHR0;

		if (coarse < IMX415_MIN_INTEG_LINES)
			coarse = IMX415_MIN_INTEG_LINES;
		else if (coarse > max_coarse)
			coarse = max_coarse;

		imx415_get_shr0_regs(shr0_regs, frame_length - coarse);
		err = imx415_write_regs(priv, shr0_regs, ARRAY_SIZE(shr0_regs));
		if (err) {
			imx415_hold_end(priv);
			dev_err(dev, "%s: VMAX 变更后重下 SHR0 失败\n", __func__);
			return err;
		}
		dev_dbg(dev, "%s: VMAX %u -> 重下 SHR0=%u (coarse %u 行不变)\n",
			__func__, frame_length, frame_length - coarse, coarse);
	}
	imx415_hold_end(priv);

	return 0;
}

/*
 * 曝光 -> SHR0
 *   coarse[lines] = val[us] * pix_clk_hz / exposure_factor / line_length
 *   SHR0          = VMAX - coarse
 *   约束: SHR0 >= 8  且  coarse >= 4
 */
static int imx415_set_exposure(struct tegracam_device *tc_dev, s64 val)
{
	struct imx415 *priv = (struct imx415 *)tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	struct device *dev = tc_dev->dev;
	const struct sensor_mode_properties *mode =
		&s_data->sensor_props.sensor_modes[s_data->mode_prop_idx];
	imx415_reg shr0_regs[3];
	u32 coarse_time, shr0;
	u32 max_coarse;
	int err;

	if (mode->control_properties.exposure_factor == 0 ||
	    mode->image_properties.line_length == 0)
		return -EINVAL;

	if (priv->frame_length == 0)
		priv->frame_length = IMX415_MIN_FRAME_LENGTH;

	coarse_time = (u32)div64_u64(
		(u64)val * imx415_pix_clk(s_data),
		(u64)mode->control_properties.exposure_factor *
			mode->image_properties.line_length);

	max_coarse = priv->frame_length - IMX415_MIN_SHR0;

	if (coarse_time < IMX415_MIN_INTEG_LINES)
		coarse_time = IMX415_MIN_INTEG_LINES;
	else if (coarse_time > max_coarse) {
		coarse_time = max_coarse;
		dev_dbg(dev, "%s: exposure clamped by VMAX to %u lines\n",
			__func__, max_coarse);
	}

	/*
	 * 🔴 缓存【积分行数】而不是 SHR0 寄存器值：SHR0 是相对当前 VMAX 的
	 *    绝对行号，VMAX 一变就失效；积分行数才是用户真正要的物理量。
	 *    set_frame_rate 改完 VMAX 后靠它重算 SHR0。
	 */
	priv->coarse_time = coarse_time;
	shr0 = priv->frame_length - coarse_time;

	dev_dbg(dev, "%s: %lld us -> coarse=%u lines, SHR0=%u (VMAX=%u)\n",
		__func__, val, coarse_time, shr0, priv->frame_length);

	imx415_hold_begin(priv);
	imx415_get_shr0_regs(shr0_regs, shr0);
	err = imx415_write_regs(priv, shr0_regs, ARRAY_SIZE(shr0_regs));
	imx415_hold_end(priv);

	return err;
}

static struct tegracam_ctrl_ops imx415_ctrl_ops = {
	.numctrls	= ARRAY_SIZE(ctrl_cid_list),
	.ctrl_cid_list	= ctrl_cid_list,
	.set_gain	= imx415_set_gain,
	.set_exposure	= imx415_set_exposure,
	.set_frame_rate	= imx415_set_frame_rate,
	.set_group_hold	= imx415_set_group_hold,
};

/* ---- 电源 ----------------------------------------------------------------- */
/*
 * 本适配按 AFH02 J30/J26 相机接口供电，
 * 1.1V/1.8V/2.9V 由模组自己产生，Jetson 侧没有可控 regulator。
 * 因此 power_on/off 只操作 XCLR（reset-gpios；具体 GPIO 由 AFH02 overlay 指定）。
 *
 * Sony 要求的顺序：电源稳 -> INCK 起振 -> XCLR 拉高 -> 等待 -> I2C 可用。
 * MCLK 由框架在调用 power_on 之前通过 camera_common_mclk_enable() 打开，
 * 所以这里进来时 INCK 已经在跑。
 */
/* IMX415DBG: MCLK 运行时覆盖（Hz，0=用 DT 值），免重启换 INCK */
static unsigned int imx415dbg_mclk_hz;
module_param(imx415dbg_mclk_hz, uint, 0644);

static int imx415_power_on(struct camera_common_data *s_data)
{
	int err = 0;
	struct camera_common_power_rail *pw = s_data->power;
	struct camera_common_pdata *pdata = s_data->pdata;
	struct device *dev = s_data->dev;

	dev_dbg(dev, "%s: power on\n", __func__);

	if (pdata && pdata->power_on) {
		err = pdata->power_on(pw);
		if (err)
			dev_err(dev, "%s failed.\n", __func__);
		else
			pw->state = SWITCH_ON;
		return err;
	}

	/* IMX415DBG mclk-first: 框架顺序是 power_on() 之后才 mclk_enable()，
	 * 即 XCLR 比 MCLK 早释放 20~30ms，其间传感器无时钟。Sony 内部复位
	 * 状态机靠 INCK 驱动，故在此先把 MCLK 打起来，使顺序变为
	 * 供电 -> MCLK -> XCLR 低 -> 等 -> XCLR 高。
	 * 框架随后再调 mclk_enable 只是 refcount+1，无副作用。 */
	if (pw->mclk) {
		unsigned long mclk_rate = imx415dbg_mclk_hz ?
			imx415dbg_mclk_hz : s_data->def_clk_freq;
		int rate_err = 0;

		/* 🔴 必须查 clk_set_rate 的返回值并打【实测频率】：设备树 clocks 指到
		 *    TEGRA234_CLK_OSC(91) 这类定频时钟时 clk_set_rate 会静默失败，
		 *    MCLK 上没有 37.125MHz 波形，而只打请求值的日志看不出来。
		 *    这是 I2C 不应答(-EREMOTEIO) 的头号根因。
		 */
		if (mclk_rate) {
			rate_err = clk_set_rate(pw->mclk, mclk_rate);
			if (rate_err)
				dev_err(dev,
					"IMX415DBG mclk: clk_set_rate(%lu) 失败 (%d) —— "
					"多半是设备树 clocks 指到了定频时钟（如 OSC），"
					"AFH02 J30/J26 应分别使用对应的可编程 extperiph 时钟。"
					"请核对当前传感器节点的 clocks 与 pinmux。\n",
					mclk_rate, rate_err);
		}
		if (clk_prepare_enable(pw->mclk) == 0) {
			unsigned long actual = clk_get_rate(pw->mclk);

			/* 判据是【相对偏差超阈值】，不是【不完全相等】：EXTPERIPH1 由
			 * PLLP(408MHz) 整数分频，408/11 = 37,090,910 Hz，偏差 0.09%，
			 * 远在 INCK 容差内，不是故障。要抓的是 clocks 指到定频时钟
			 * （如 OSC 38.4MHz，偏差 3.4%）这种真没波形的情形。 */
			unsigned long diff = actual > mclk_rate ?
				actual - mclk_rate : mclk_rate - actual;
			unsigned long bp = mclk_rate ? diff * 10000 / mclk_rate : 0;

			if (mclk_rate && bp > 200)
				dev_err(dev,
					"IMX415DBG mclk-first: 请求 %lu Hz，【实测 %lu Hz】，偏差 %lu.%02lu%% "
					"超过 2%% —— MCLK 上多半没有正确波形，先查设备树 clocks "
					"是不是指到了定频时钟；请核对 AFH02 对应的 extperiph 输出\n",
					mclk_rate, actual, bp / 100, bp % 100);
			else
				dev_info(dev,
					"IMX415DBG mclk-first: MCLK on before XCLR "
					"(请求 %lu Hz, 实测 %lu Hz, 偏差 %lu.%02lu%%)\n",
					mclk_rate, actual, bp / 100, bp % 100);
		}
		usleep_range(1000, 2000);
	}

	/* XCLR 先拉低（保持复位） */
	if (pw->reset_gpio) {
		if (gpiod_cansleep(gpio_to_desc(pw->reset_gpio)))
			gpio_set_value_cansleep(pw->reset_gpio, 0);
		else
			gpio_set_value(pw->reset_gpio, 0);
	}

	/* INCK 稳定时间（Sony 要求 >= 1us，取 1ms 保守） */
	usleep_range(1000, 2000);

	/* XCLR 释放 */
	if (pw->reset_gpio) {
		if (gpiod_cansleep(gpio_to_desc(pw->reset_gpio)))
			gpio_set_value_cansleep(pw->reset_gpio, 1);
		else
			gpio_set_value(pw->reset_gpio, 1);
	}

	/* XCLR -> I2C 可用: Sony 要求 >= 20us，RK 驱动实测取 20~30ms */
	usleep_range(20000, 30000);

	pw->state = SWITCH_ON;

	return 0;
}

static int imx415_power_off(struct camera_common_data *s_data)
{
	int err = 0;
	struct camera_common_power_rail *pw = s_data->power;
	struct camera_common_pdata *pdata = s_data->pdata;
	struct device *dev = s_data->dev;

	dev_dbg(dev, "%s: power off\n", __func__);

	if (pdata && pdata->power_off) {
		err = pdata->power_off(pw);
		if (err) {
			dev_err(dev, "%s failed.\n", __func__);
			return err;
		}
		goto done;
	}

	if (pw->reset_gpio) {
		if (gpiod_cansleep(gpio_to_desc(pw->reset_gpio)))
			gpio_set_value_cansleep(pw->reset_gpio, 0);
		else
			gpio_set_value(pw->reset_gpio, 0);
	}
	usleep_range(10, 20);

done:
	pw->state = SWITCH_OFF;

	return 0;
}

static int imx415_power_put(struct tegracam_device *tc_dev)
{
	struct camera_common_data *s_data = tc_dev->s_data;
	struct camera_common_power_rail *pw = s_data->power;

	if (unlikely(!pw))
		return -EFAULT;

	if (likely(pw->reset_gpio))
		gpio_free(pw->reset_gpio);

	return 0;
}

static int imx415_power_get(struct tegracam_device *tc_dev)
{
	struct device *dev = tc_dev->dev;
	struct camera_common_data *s_data = tc_dev->s_data;
	struct camera_common_power_rail *pw = s_data->power;
	struct camera_common_pdata *pdata = s_data->pdata;
	struct clk *parent;
	int err = 0;

	if (!pdata) {
		dev_err(dev, "pdata missing\n");
		return -EFAULT;
	}

	/* Sensor MCLK (= INCK, 37.125 MHz) —— 本模组无晶振，必须拿到 */
	if (pdata->mclk_name) {
		pw->mclk = devm_clk_get(dev, pdata->mclk_name);
		if (IS_ERR(pw->mclk)) {
			dev_err(dev, "unable to get clock %s\n",
				pdata->mclk_name);
			return PTR_ERR(pw->mclk);
		}

		if (pdata->parentclk_name) {
			parent = devm_clk_get(dev, pdata->parentclk_name);
			if (IS_ERR(parent))
				dev_err(dev, "unable to get parent clock %s\n",
					pdata->parentclk_name);
			else
				clk_set_parent(pw->mclk, parent);
		}
	} else {
		dev_err(dev,
			"mclk 未在设备树中指定！本模组无板载晶振，必须由 Jetson 提供 INCK。\n");
		return -EINVAL;
	}

	/* XCLR / reset GPIO */
	pw->reset_gpio = pdata->reset_gpio;
	err = gpio_request(pw->reset_gpio, "cam_reset_gpio");
	if (err < 0) {
		dev_err(dev, "%s: unable to request reset_gpio (%d)\n",
			__func__, err);
		goto done;
	}
	/* gpio_request() only claims the line; it does not set its direction.
	 * XCLR is active-low, so drive low to hold reset before power_on(). */
	err = gpio_direction_output(pw->reset_gpio, 0);
	if (err < 0) {
		dev_err(dev, "%s: unable to set reset_gpio as output (%d)\n",
			__func__, err);
		gpio_free(pw->reset_gpio);
		pw->reset_gpio = 0;
		goto done;
	}

done:
	pw->state = SWITCH_OFF;

	return err;
}

static struct camera_common_pdata *imx415_parse_dt(struct tegracam_device *tc_dev)
{
	struct device *dev = tc_dev->dev;
	struct device_node *np = dev->of_node;
	struct camera_common_pdata *board_priv_pdata;
	const struct of_device_id *match;
	struct camera_common_pdata *ret = NULL;
	int err;
	int gpio;

	if (!np)
		return NULL;

	match = of_match_device(imx415_of_match, dev);
	if (!match) {
		dev_err(dev, "Failed to find matching dt id\n");
		return NULL;
	}

	board_priv_pdata = devm_kzalloc(dev, sizeof(*board_priv_pdata),
					GFP_KERNEL);
	if (!board_priv_pdata)
		return NULL;

	gpio = of_get_named_gpio(np, "reset-gpios", 0);
	if (gpio < 0) {
		if (gpio == -EPROBE_DEFER)
			ret = ERR_PTR(-EPROBE_DEFER);
		dev_err(dev, "reset-gpios not found\n");
		goto error;
	}
	board_priv_pdata->reset_gpio = (unsigned int)gpio;

	err = of_property_read_string(np, "mclk", &board_priv_pdata->mclk_name);
	if (err)
		dev_err(dev, "mclk 未指定 —— IMX415 模组无晶振，一定起不来\n");

	err = of_property_read_string(np, "parentclk",
				      &board_priv_pdata->parentclk_name);
	if (err)
		dev_dbg(dev, "parentclk 未指定，使用默认父时钟\n");

	board_priv_pdata->has_eeprom = of_property_read_bool(np, "has-eeprom");

	return board_priv_pdata;

error:
	devm_kfree(dev, board_priv_pdata);

	return ret;
}

/* ---- mode / streaming ----------------------------------------------------- */

static int imx415_set_mode(struct tegracam_device *tc_dev)
{
	struct imx415 *priv = (struct imx415 *)tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	int err;

	dev_info(tc_dev->dev, "IMX415TEST set_mode begin: mode=%d\n", s_data->mode);

	/* 先进 standby 再写表（Sony 要求 STANDBY 下配置） */
	err = imx415_write_reg(s_data, IMX415_MODE_ADDR, 0x01);
	if (err) {
		dev_err(tc_dev->dev, "IMX415TEST set_mode failed: err=%d line=%d\n", err, __LINE__);
		return err;
	}
	usleep_range(1000, 2000);

	err = imx415_write_table(priv, mode_table[IMX415_MODE_COMMON]);
	if (err) {
		dev_err(tc_dev->dev, "IMX415TEST set_mode failed: err=%d line=%d\n", err, __LINE__);
		return err;
	}

	err = imx415_write_table(priv, mode_table[s_data->mode]);
	if (err) {
		dev_err(tc_dev->dev, "IMX415TEST set_mode failed: err=%d line=%d\n", err, __LINE__);
		return err;
	}

	dev_info(tc_dev->dev, "IMX415TEST set_mode tables completed: mode=%d\n", s_data->mode);
	priv->frame_length = IMX415_MIN_FRAME_LENGTH;

	return 0;
}

static int imx415_start_streaming(struct tegracam_device *tc_dev)
{
	struct imx415 *priv = (struct imx415 *)tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	int err;

	dev_info(tc_dev->dev, "IMX415TEST start_streaming begin\n");

	/* IMX415DBG apply-ctrls-on-stream:
	 * set_mode() 写完模式表后 GAIN(0x3090)/SHR0(0x3050) 回到表内默认值，而
	 * tegracam 的 synchronize_ctrls 只同步 ALTERNATING_EXPOSURE 一个控件
	 * ⇒ 设备树的 default_gain / default_exp_time 只体现在控件的 default=
	 * 字段上，从不写进传感器，V4L2 路径开箱接近全黑。
	 * 这里在开流前把控件当前值补写下去。 */
	if (s_data != NULL && s_data->tegracam_ctrl_hdl != NULL) {
		struct v4l2_ctrl_handler *h =
			&s_data->tegracam_ctrl_hdl->ctrl_handler;
		struct v4l2_ctrl *c;
		int e;

		c = v4l2_ctrl_find(h, TEGRA_CAMERA_CID_GAIN);
		if (c != NULL) {
			e = imx415_set_gain(tc_dev, *c->p_cur.p_s64);
			if (e)
				dev_warn(tc_dev->dev, "开流时应用增益失败 %d\n", e);
		}

		c = v4l2_ctrl_find(h, TEGRA_CAMERA_CID_EXPOSURE);
		if (c != NULL) {
			e = imx415_set_exposure(tc_dev, *c->p_cur.p_s64);
			if (e)
				dev_warn(tc_dev->dev, "开流时应用曝光失败 %d\n", e);
		}
	}

	err = imx415_write_table(priv, mode_table[IMX415_START_STREAM]);
	dev_info(tc_dev->dev, "IMX415TEST start_streaming table result=%d\n", err);
	return err;
}

static int imx415_stop_streaming(struct tegracam_device *tc_dev)
{
	struct imx415 *priv = (struct imx415 *)tegracam_get_privdata(tc_dev);
	int err;

	dev_info(tc_dev->dev, "IMX415TEST stop_streaming begin\n");
	err = imx415_write_table(priv, mode_table[IMX415_STOP_STREAM]);
	dev_info(tc_dev->dev, "IMX415TEST stop_streaming table result=%d\n", err);
	return err;
}

static struct camera_common_sensor_ops imx415_common_ops = {
	.numfrmfmts		= ARRAY_SIZE(imx415_frmfmt),
	.frmfmt_table		= imx415_frmfmt,
	.power_on		= imx415_power_on,
	.power_off		= imx415_power_off,
	.write_reg		= imx415_write_reg,
	.read_reg		= imx415_read_reg,
	.parse_dt		= imx415_parse_dt,
	.power_get		= imx415_power_get,
	.power_put		= imx415_power_put,
	.set_mode		= imx415_set_mode,
	.start_streaming	= imx415_start_streaming,
	.stop_streaming		= imx415_stop_streaming,
};

static int imx415_board_setup(struct imx415 *priv)
{
	struct camera_common_data *s_data = priv->s_data;
	struct device *dev = s_data->dev;
	u8 lsb = 0, msb = 0;
	u16 chip_id;
	int err;

	/*
	 * ★ 必须先开 MCLK。IMX415 模组没有晶振，INCK 不跑则内部逻辑不工作，
	 *   I2C 一定没有 ACK。（nv_imx477.c 在这里跳过是因为 RPi HQ 相机自带晶振。）
	 */
	err = camera_common_mclk_enable(s_data);
	if (err) {
		dev_err(dev, "error turning on mclk (%d)\n", err);
		goto done;
	}

	err = imx415_power_on(s_data);
	if (err) {
		dev_err(dev, "error during power on sensor (%d)\n", err);
		goto err_power_on;
	}

	err = imx415_read_reg(s_data, IMX415_SENSOR_INFO_ADDR_LSB, &lsb);
	if (err) {
		dev_err(dev,
			"%s: I2C 读失败 (%d)。排查顺序：①测 AFH02 相机口 XCLK 是否有 37.125MHz "
			"②对应 RESET/XCLR 是否已释放 ③在正确的 PCA9548 channel 上检查 0x1a/0x1b "
			"④排线方向是否插反\n", __func__, err);
		goto err_reg_probe;
	}
	err = imx415_read_reg(s_data, IMX415_SENSOR_INFO_ADDR_MSB, &msb);
	if (err)
		goto err_reg_probe;

	chip_id = ((msb << 8) | lsb) & IMX415_SENSOR_INFO_MASK;
	if (chip_id == 0) {
		/*
		 * 走到这里说明两次 I2C 读都成功（否则上面已 goto），即模组插着、
		 * 供电正常、MCLK 够用。但有的 IMX415 模组这两个寄存器就是 0 却能
		 * 正常出流，所以只陈述事实、不拿它当型号判据。
		 */
		dev_warn(dev,
			 "%s: I2C 有应答，但 0x3F12/0x3F13 读回全 0（预期 0x%03x）。"
			 "部分 IMX415 模组不填这两个寄存器，仍能正常出流，"
			 "因此不能据此判定型号；请直接用 v4l2-ctl 取一次流验证。"
			 "（继续，不阻断 probe）\n", __func__, IMX415_CHIP_ID);
	} else if (chip_id != IMX415_CHIP_ID) {
		dev_warn(dev,
			 "%s: sensor info 0x%03x != 预期 0x%03x（继续，不阻断 probe）\n",
			 __func__, chip_id, IMX415_CHIP_ID);
	} else {
		dev_info(dev, "%s: IMX415 detected (sensor info 0x%03x)\n",
			 __func__, chip_id);
	}

err_reg_probe:
	imx415_power_off(s_data);
err_power_on:
	camera_common_mclk_disable(s_data);
done:
	return err;
}

static int imx415_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct i2c_client *client = v4l2_get_subdevdata(sd);

	dev_dbg(&client->dev, "%s:\n", __func__);

	return 0;
}

static const struct v4l2_subdev_internal_ops imx415_subdev_internal_ops = {
	.open = imx415_open,
};

#if defined(NV_I2C_DRIVER_STRUCT_PROBE_WITHOUT_I2C_DEVICE_ID_ARG) /* Linux 6.3 */
static int imx415_probe(struct i2c_client *client)
#else
static int imx415_probe(struct i2c_client *client,
			const struct i2c_device_id *id)
#endif
{
	struct device *dev = &client->dev;
	struct tegracam_device *tc_dev;
	struct imx415 *priv;
	int err;

	dev_dbg(dev, "probing v4l2 sensor at addr 0x%0x\n", client->addr);

	if (!IS_ENABLED(CONFIG_OF) || !client->dev.of_node)
		return -EINVAL;

	priv = devm_kzalloc(dev, sizeof(struct imx415), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	tc_dev = devm_kzalloc(dev, sizeof(struct tegracam_device), GFP_KERNEL);
	if (!tc_dev)
		return -ENOMEM;

	priv->i2c_client = tc_dev->client = client;
	tc_dev->dev = dev;
	strncpy(tc_dev->name, "imx415", sizeof(tc_dev->name));
	tc_dev->dev_regmap_config = &sensor_regmap_config;
	tc_dev->sensor_ops = &imx415_common_ops;
	tc_dev->v4l2sd_internal_ops = &imx415_subdev_internal_ops;
	tc_dev->tcctrl_ops = &imx415_ctrl_ops;

	err = tegracam_device_register(tc_dev);
	if (err) {
		dev_err(dev, "tegra camera driver registration failed\n");
		return err;
	}
	priv->tc_dev = tc_dev;
	priv->s_data = tc_dev->s_data;
	priv->subdev = &tc_dev->s_data->subdev;
	priv->frame_length = IMX415_MIN_FRAME_LENGTH;
	tegracam_set_privdata(tc_dev, (void *)priv);

	err = imx415_board_setup(priv);
	if (err) {
		dev_err(dev, "board setup failed\n");
		tegracam_device_unregister(tc_dev);
		return err;
	}

	err = tegracam_v4l2subdev_register(tc_dev, true);
	if (err) {
		tegracam_device_unregister(tc_dev);
		dev_err(dev, "tegra camera subdev registration failed\n");
		return err;
	}

	dev_info(dev, "detected imx415 sensor\n");

	return 0;
}

#if (KERNEL_VERSION(6, 1, 0) > LINUX_VERSION_CODE)	/* <6.1: .remove 返回 int */
static int imx415_remove(struct i2c_client *client)
#else
static void imx415_remove(struct i2c_client *client)
#endif
{
	struct camera_common_data *s_data = to_camera_common_data(&client->dev);
	struct imx415 *priv;

	if (!s_data) {
		dev_err(&client->dev, "camera common data is NULL\n");
#if (KERNEL_VERSION(6, 1, 0) > LINUX_VERSION_CODE)	/* <6.1: .remove 返回 int */
		return -EINVAL;
#else
		return;
#endif
	}
	priv = (struct imx415 *)s_data->priv;

	tegracam_v4l2subdev_unregister(priv->tc_dev);
	tegracam_device_unregister(priv->tc_dev);
#if (KERNEL_VERSION(6, 1, 0) > LINUX_VERSION_CODE)	/* <6.1: .remove 返回 int */
	return 0;
#endif
}

static const struct i2c_device_id imx415_id[] = {
	{ "imx415", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, imx415_id);

static struct i2c_driver imx415_i2c_driver = {
	.driver = {
		.name = "imx415",
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(imx415_of_match),
	},
	.probe = imx415_probe,
	.remove = imx415_remove,
	.id_table = imx415_id,
};

module_i2c_driver(imx415_i2c_driver);

MODULE_DESCRIPTION("Media Controller driver for Sony IMX415");
MODULE_AUTHOR("FMC-AI-ORIN camera bring-up");
MODULE_LICENSE("GPL v2");
