/* SPDX-License-Identifier: GPL-2.0 */
/*
 * imx415_mode_tbls.h - Sony IMX415 sensor mode tables for NVIDIA Tegra
 *
 * Target: Jetson Orin Nano 8GB (P3767-0003) on MiLianKe MLK-AFH02,
 *         camera on J30/J26 (CSI2/CSI3, 2-lane).
 *
 * 寄存器来源（三方交叉验证）：
 *   [RK]   Rockchip 官方 imx415.c —— imx415_global_10bit_3864x2192_regs
 *          + imx415_linear_10bit_3864x2192_891M_regs（37.125 MHz / 4-lane / 891 Mbps）
 *   [ML]   主线 Linux 6.8 drivers/media/i2c/imx415.c —— imx415_clk_params
 *   [BV]   板验寄存器表（27 MHz 变体）
 *
 * INCK = 37.125 MHz（由 AFH02 对应的 Tegra extperiph 输出提供）。IMX415 内部 1H 计数器 = PLL 系统
 * 时钟 74.25 MHz，与 INCK 取值无关，所以 HMAX/VMAX 不随 INCK 缩放。
 *
 * 4K15 时序（RAW10 / 2-lane / 891 Mbps）：
 *   HMAX = 0x0898 = 2200     -> 1H = 2200 / 74.25 MHz = 29.6296 us
 *   VMAX = 0x08CA = 2250     -> frame = 2250 x 29.6296 us = 66.6667 ms = 15.000 fps
 *   VMAX 下限 = PIX_VWIDTH/2 + 46 = 4384/2 + 46 = 2238  (2250 有 12 行余量)
 *
 * Copyright (c) 2026. Register sequences derived from GPL-2.0 sources above.
 */

#ifndef __IMX415_MODE_TBLS_H__
#define __IMX415_MODE_TBLS_H__

#include <media/camera_common.h>
#include <linux/miscdevice.h>

#define IMX415_TABLE_WAIT_MS	0
#define IMX415_TABLE_END	1
#define IMX415_WAIT_MS		10
#define IMX415_WAIT_MS_START	20	/* XCLR 释放到 I2C 可用 >= 20us，取 20ms 保守 */

/* ---- 单寄存器地址（tegracam set_ctrl 用） ---------------------------------- */
#define IMX415_MODE_ADDR		0x3000	/* STANDBY  bit0: 1=standby 0=operating */
#define IMX415_GROUP_HOLD_ADDR		0x3001	/* REGHOLD  1=hold 0=release          */
#define IMX415_XMSTA_ADDR		0x3002	/* XMSTA    0=master start 1=stop     */

#define IMX415_VMAX_ADDR_LSB		0x3024	/* 24bit, frame length                */
#define IMX415_VMAX_ADDR_MID		0x3025
#define IMX415_VMAX_ADDR_MSB		0x3026
#define IMX415_HMAX_ADDR_LSB		0x3028	/* 16bit, line length                 */
#define IMX415_HMAX_ADDR_MSB		0x3029

#define IMX415_SHR0_ADDR_LSB		0x3050	/* 24bit, 曝光: coarse = VMAX - SHR0  */
#define IMX415_SHR0_ADDR_MID		0x3051
#define IMX415_SHR0_ADDR_MSB		0x3052

#define IMX415_GAIN_ADDR_LSB		0x3090	/* 16bit, 0..0xF0, 0.3 dB/step        */
#define IMX415_GAIN_ADDR_MSB		0x3091

#define IMX415_REVERSE_ADDR		0x3030	/* bit0=HREVERSE bit1=VREVERSE        */
#define IMX415_LANEMODE_ADDR		0x4001	/* 1=2lane 3=4lane                    */

#define IMX415_CHIP_ID_ADDR		0x311A	/* 不可靠，勿用作 ID 校验    */

/* ---- 曝光/增益边界 --------------------------------------------------------- */
#define IMX415_MIN_GAIN			0	/*   0 dB, 单位 0.3 dB                */
#define IMX415_MAX_GAIN			240	/*  72 dB                             */
#define IMX415_MIN_FRAME_LENGTH		2250
#define IMX415_MAX_FRAME_LENGTH		0x0FFFFF
#define IMX415_MIN_SHR0			8	/* SHR0 最小值                        */
#define IMX415_MIN_INTEG_LINES		4	/* 最小积分行数 ⚠️ 678 是 2           */
#define IMX415_MAX_COARSE_DIFF		8	/* coarse_max = VMAX - 8              */

#define IMX415_DEFAULT_WIDTH		3864
#define IMX415_DEFAULT_HEIGHT		2192
#define IMX415_DEFAULT_DATAFMT		MEDIA_BUS_FMT_SGBRG10_1X10
#define IMX415_DEFAULT_CLK_FREQ		37125000

typedef struct reg_8 imx415_reg;

/* mode_common: 上电后一次性写入的通用寄存器（[RK] global_10bit + INCK/lane 补齐）
 * INCK 相关寄存器集中在开头，换 INCK 只需改这一段：
 *      reg      37.125MHz   27MHz     24MHz     含义
 *      0x3008     0x7F       0x5D      0x54     BCWAIT_TIME
 *      0x300A     0x5B       0x42      0x3B     CPWAIT_TIME
 *      0x3116     0x24       0x23      0x23     INCKSEL2
 *      0x311E     0x24       0x23      0x23     INCKSEL5
 *      0x4004/5   0x48/0x09  0xC0/0x06 0x00/0x06 TXCLKESC
 * （0x3033 SYS_MODE 与 0x3118 INCKSEL3 属「速率×INCK」组合，见 mode_4k30） */
static const imx415_reg imx415_mode_common[] = {
	/* --- INCK: 37.125 MHz --------------------------------------------- */
	{0x3008, 0x7F},		/* BCWAIT_TIME  [ML]/[RK]                       */
	{0x300A, 0x5B},		/* CPWAIT_TIME  [ML]/[RK]                       */
	{0x3115, 0x00},		/* INCKSEL1                                     */
	{0x3116, 0x24},		/* INCKSEL2                                     */
	{0x311E, 0x24},		/* INCKSEL5                                     */
	/*
	 * 0x311A / 0x311B (INCKSEL4) = 0x00E7
	 *   该寄存器只跟 INCK 家族走、与 lane rate 无关（主线 clk_params 里
	 *   27 MHz 的三组速率全是 0x0E7，24 MHz 的两组全是 0x0FC），
	 *   37.125 MHz 取 0x00E7，与 [BV] 表一致。
	 *   显式写入而不依赖上电默认值：默认值只在"刚上电且从未被写过"时成立，
	 *   部分重配之后依赖默认值会变成隐性状态依赖，极难复现。
	 */
	{0x311A, 0xE7},		/* INCKSEL4 lo  (=0x00E7, 与 27MHz 组同值)      */
	{0x311B, 0x00},		/* INCKSEL4 hi                                  */

	/*
	 * TXCLKESC_FREQ = INCK[Hz] / 15625
	 *     24 MHz -> 0x0600   27 MHz -> 0x06C0   37.125 MHz -> 0x0948
	 * ⚠️ 【必须】随 INCK 改。它告诉 D-PHY 逃逸模式时钟有多快，填错会让 LP 段
	 *    时序（LPX / escape 进出 / ULPS）整体偏差，症状是"能出图但偶发 CSI 错误"。
	 */
	{0x4004, 0x48},		/* TXCLKESC_FREQ lo  (=0x0948)                  */
	{0x4005, 0x09},		/* TXCLKESC_FREQ hi                             */

	/* --- AFH02 J30/J26 是两 lane 接口 ------------------------------- */
	{0x4001, 0x01},		/* LANEMODE = 2                                 */

	/* --- 输出位宽 RAW10 ------------------------------------------------ */
	{0x3002, 0x00},		/* XMSTA                                        */
	{0x3031, 0x00},		/* ADBIT  = 10 bit                              */
	{0x3032, 0x00},		/* MDBIT  = 10 bit                              */
	{0x30C1, 0x00},		/* DRV                                          */
	{0x30D9, 0x06},

	/* BLKLEVEL = 0（上电默认 0x32 = 50）。Sony 默认输出带 50 LSB 黑电平基座，
	 * 本意是让 ISP 减掉；本系统没有 camera_overrides.isp，Argus 按 0 处理，
	 * 于是黑被垫高、整体发灰。写 0 是代偿：黑电平以下的噪声会被削掉。
	 * 拿到 ISP 调优文件后应改回 0x32，交由 ISP 减除。 */
	{0x30E2, 0x00},		/* BLKLEVEL lo                                  */
	{0x30E3, 0x00},		/* BLKLEVEL hi                                  */

	/* --- 以下为 Sony/[RK] 规定的固定整定值，逐字节照抄，勿改 ----------- */
	{0x32D4, 0x21},
	{0x32EC, 0xA1},
	{0x3452, 0x7F},
	{0x3453, 0x03},
	{0x358A, 0x04},
	{0x35A1, 0x02},
	{0x36BC, 0x0C},
	{0x36CC, 0x53},
	{0x36CD, 0x00},
	{0x36CE, 0x3C},
	{0x36D0, 0x8C},
	{0x36D1, 0x00},
	{0x36D2, 0x71},
	{0x36D4, 0x3C},
	{0x36D6, 0x53},
	{0x36D7, 0x00},
	{0x36D8, 0x71},
	{0x36DA, 0x8C},
	{0x36DB, 0x00},
	{0x3701, 0x00},
	{0x3724, 0x02},
	{0x3726, 0x02},
	{0x3732, 0x02},
	{0x3734, 0x03},
	{0x3736, 0x03},
	{0x3742, 0x03},
	{0x3862, 0xE0},
	{0x38CC, 0x30},
	{0x38CD, 0x2F},
	{0x395C, 0x0C},
	{0x3A42, 0xD1},
	{0x3A4C, 0x77},
	{0x3AE0, 0x02},
	{0x3AEC, 0x0C},
	{0x3B00, 0x2E},
	{0x3B06, 0x29},
	{0x3B98, 0x25},
	{0x3B99, 0x21},
	{0x3B9B, 0x13},
	{0x3B9C, 0x13},
	{0x3B9D, 0x13},
	{0x3B9E, 0x13},
	{0x3BA1, 0x00},
	{0x3BA2, 0x06},
	{0x3BA3, 0x0B},
	{0x3BA4, 0x10},
	{0x3BA5, 0x14},
	{0x3BA6, 0x18},
	{0x3BA7, 0x1A},
	{0x3BA8, 0x1A},
	{0x3BA9, 0x1A},
	{0x3BAC, 0xED},
	{0x3BAD, 0x01},
	{0x3BAE, 0xF6},
	{0x3BAF, 0x02},
	{0x3BB0, 0xA2},
	{0x3BB1, 0x03},
	{0x3BB2, 0xE0},
	{0x3BB3, 0x03},
	{0x3BB4, 0xE0},
	{0x3BB5, 0x03},
	{0x3BB6, 0xE0},
	{0x3BB7, 0x03},
	{0x3BB8, 0xE0},
	{0x3BBA, 0xE0},
	{0x3BBC, 0xDA},
	{0x3BBE, 0x88},
	{0x3BC0, 0x44},
	{0x3BC2, 0x7B},
	{0x3BC4, 0xA2},
	{0x3BC8, 0xBD},
	{0x3BCA, 0xBD},
	{0x4004, 0x48},		/* 重复写一次（[RK] global 尾部也写），无害        */
	{0x4005, 0x09},


	/* === 补齐：与硅上验证过的寄存器表对齐 ===
	 * 原表漏抄 77 个寄存器，其中 0x344C(CSI-2 DT)=0x2B 最关键——
	 * 缺它传感器以 DT=0x00 发包，NVCSI 按 RAW10(0x2B) 过滤永不匹配。 */
	{0x3001, 0x00},
	{0x3003, 0x00},
	{0x3009, 0x00},
	{0x300B, 0xA0},
	{0x301C, 0x00},
	{0x301D, 0x08},
	{0x3023, 0x01},
	{0x3030, 0x00},
	{0x3040, 0x00},
	{0x3041, 0x00},
	{0x3042, 0x18},
	{0x3043, 0x0F},
	{0x3044, 0x00},
	{0x3045, 0x00},
	{0x3046, 0x20},
	{0x3047, 0x11},
	{0x3055, 0x00},
	{0x3056, 0x00},
	{0x3059, 0x00},
	{0x305A, 0x00},
	{0x305C, 0x66},
	{0x305D, 0x00},
	{0x305E, 0x00},
	{0x3061, 0x00},
	{0x3062, 0x00},
	{0x3065, 0x00},
	{0x3066, 0x00},
	{0x3092, 0x00},
	{0x3093, 0x00},
	{0x3094, 0x00},
	{0x3095, 0x00},
	{0x3096, 0x00},
	{0x3097, 0x00},
	{0x30C0, 0x2A},
	{0x30CC, 0x00},
	{0x30CD, 0x00},
	{0x30DA, 0x02},
	{0x30E3, 0x00},
	{0x3119, 0x00},
	{0x32C8, 0x01},
	{0x344C, 0x2B},
	{0x344D, 0x01},
	{0x344E, 0xED},
	{0x344F, 0x01},
	{0x3450, 0xF6},
	{0x3451, 0x02},
	{0x35EC, 0x27},
	{0x35EE, 0x8D},
	{0x35F0, 0x8D},
	{0x35F2, 0x29},
	{0x3720, 0x00},
	{0x39A4, 0x07},
	{0x39A8, 0x32},
	{0x39AA, 0x32},
	{0x39AC, 0x32},
	{0x39AE, 0x32},
	{0x39B0, 0x32},
	{0x39B2, 0x2F},
	{0x39B4, 0x2D},
	{0x39B6, 0x28},
	{0x39B8, 0x30},
	{0x39BA, 0x30},
	{0x39BC, 0x30},
	{0x39BE, 0x30},
	{0x39C0, 0x30},
	{0x39C2, 0x2E},
	{0x39C4, 0x2B},
	{0x39C6, 0x25},
	{0x4000, 0x10},
	{0x4019, 0x00},
	{0x401B, 0x00},
	{0x401D, 0x00},
	{0x4021, 0x00},
	{0x4023, 0x00},
	{0x4025, 0x00},
	{0x4027, 0x00},
	{0x4029, 0x00},
	{IMX415_TABLE_END, 0x00}
};

/* ===========================================================================
 * mode_3864x2192_15fps: 4K15 / RAW10 / 2-lane / 891 Mbps/lane
 *   [RK] imx415_linear_10bit_3864x2192_891M_regs
 * =========================================================================== */
static const imx415_reg imx415_mode_3864x2192_15fps[] = {
	{0x3020, 0x00},		/* HADD    = 0（不合并）                        */
	{0x3021, 0x00},		/* VADD    = 0                                  */
	{0x3022, 0x00},		/* ADDMODE = 全像素                             */

	{0x3024, 0xCA},		/* VMAX = 0x0008CA = 2250  -> 15.000 fps        */
	{0x3025, 0x08},
	{0x3026, 0x00},

	{0x3028, 0x98},		/* HMAX = 0x0898 = 2200                         */
	{0x3029, 0x08},

	{0x302C, 0x00},		/* WDSEL                                        */
	{0x302D, 0x00},		/* WDMODE                                       */

	{0x3033, 0x05},		/* SYS_MODE = 891 Mbps/lane                     */

	{0x3050, 0x08},		/* SHR0 = 8（最短曝光，运行时由 set_exposure 改）*/
	{0x3051, 0x00},
	{0x3052, 0x00},

	{0x3054, 0x19},		/* SHR1                                         */
	{0x3058, 0x3E},		/* SHR2                                         */
	{0x3060, 0x25},		/* RHS1                                         */
	{0x3064, 0x4A},		/* RHS2                                         */

	{0x30CF, 0x00},		/* 线性模式（非 HDR）                            */
	{0x3118, 0xC0},		/* INCKSEL3 = 891 Mbps @ 37.125 MHz             */
	{0x3260, 0x01},		/* 线性模式必须为 0x01（HDR 时为 0x00）          */

	/* --- D-PHY HS 时序：只随 lane rate（891 Mbps），与 INCK 无关 -------- */
	{0x400C, 0x00},		/* INCKSEL6                                     */
	{0x4018, 0x7F},		/* TCLKPOST                                     */
	{0x401A, 0x37},		/* TCLKPREPARE                                  */
	{0x401C, 0x37},		/* TCLKTRAIL                                    */
	{0x401E, 0xF7},		/* TCLKZERO lo                                  */
	{0x401F, 0x00},		/* TCLKZERO hi                                  */
	{0x4020, 0x3F},		/* THSPREPARE                                   */
	{0x4022, 0x6F},		/* THSZERO                                      */
	{0x4024, 0x3F},		/* THSTRAIL                                     */
	{0x4026, 0x5F},		/* THSEXIT                                      */
	{0x4028, 0x2F},		/* TLPX                                         */
	{0x4074, 0x01},		/* INCKSEL7                                     */

	{IMX415_TABLE_END, 0x00}
};

/* --- 启停 ------------------------------------------------------------------ */
static const imx415_reg imx415_start[] = {
	{0x3000, 0x00},			/* STANDBY -> operating                 */
	{IMX415_TABLE_WAIT_MS, IMX415_WAIT_MS},
	{0x3002, 0x00},			/* XMSTA   -> master start              */
	{IMX415_TABLE_WAIT_MS, IMX415_WAIT_MS},
	{IMX415_TABLE_END, 0x00}
};

static const imx415_reg imx415_stop[] = {
	{0x3002, 0x01},			/* XMSTA   -> stop                      */
	{0x3000, 0x01},			/* STANDBY                              */
	{IMX415_TABLE_WAIT_MS, IMX415_WAIT_MS},
	{IMX415_TABLE_END, 0x00}
};

/* 内建测试图（bring-up 时用来把 sensor 阵列排除在外） */
static const imx415_reg imx415_tpg_en[] = {
	{0x30E4, 0x0A},			/* TPG: BLKLEVEL / PATSEL 相关          */
	{0x30E2, 0x01},
	{0x30E6, 0x01},			/* PATSEL = 1 (color bar)               */
	{0x3110, 0x01},			/* TESTCLKEN_MIPI                       */
	{IMX415_TABLE_END, 0x00}
};

static const imx415_reg imx415_tpg_dis[] = {
	{0x30E2, 0x00},
	{0x3110, 0x00},
	{IMX415_TABLE_END, 0x00}
};

/* mode1: retained RAW12 2x2 binning register table; unverified on AFH02.
 * 移植自 [RK] imx415_linear_12bit_1932x1096_594M_regs；INCK 与 mode0 相同，
 * 公共表 imx415_mode_common 完全复用。
 * 0x3020/21/22 开启 2x2 合并：4 个感光单元相加，收光量 4 倍，分辨率减半。
 *
 * 时序自洽（改 HMAX/VMAX 必须重算）：
 *   HMAX = 0x030E = 782   -> 1H = 782 / 74.25MHz = 10.532 us
 *   VMAX = 0x0C5D = 3165  -> 帧 = 33.33 ms = 30.00 fps
 * 位深：0x3031(ADBIT)=0x00 为 10bit AD，配合 0x3032(MDBIT)=0x01 输出 12bit。 */
static const imx415_reg imx415_mode_1932x1096_binning[] = {
	{0x3020, 0x01},		/* HADD    = 水平 2 合 1                        */
	{0x3021, 0x01},		/* VADD    = 垂直 2 合 1                        */
	{0x3022, 0x01},		/* ADDMODE = 相加模式（非抽点）                 */

	{0x3024, 0x5D},		/* VMAX lo (=0x0C5D = 3165)                     */
	{0x3025, 0x0C},		/* VMAX hi                                      */
	{0x3028, 0x0E},		/* HMAX lo (=0x030E = 782)                      */
	{0x3029, 0x03},		/* HMAX hi                                      */
	{0x302C, 0x00},
	{0x302D, 0x00},

	{0x3031, 0x00},		/* ADBIT = 10bit AD（合并后输出 12bit）         */
	{0x3032, 0x01},		/* MDBIT = 12bit 输出                           */
	{0x3033, 0x07},		/* SYS_MODE = 594 Mbps/lane                     */

	{0x3050, 0x08},		/* SHR0（运行时由 set_exposure 覆盖）           */
	{0x3051, 0x00},
	{0x3054, 0x19},
	{0x3058, 0x3E},
	{0x3060, 0x25},
	{0x3064, 0x4A},
	{0x30CF, 0x00},
	{0x30D9, 0x02},
	{0x30DA, 0x01},

	/* ⚠️ binning 下输出【1097 行（奇数）】，改 PIX_VWIDTH(0x3046/47) 也改不掉
	 * —— 该寄存器在 binning 下不参与输出行数计算。
	 * Argus/ISP 要求模式高度为偶数（NV12 色度二次采样），奇数会在
	 * NvBufSurfaceFromFd 阶段失败 => 本模式【只能走 V4L2 路径】。 */

	{0x3118, 0x80},		/* INCKSEL3 = 594Mbps @ 37.125MHz               */
	{0x3260, 0x01},
	{0x3701, 0x00},
	{0x400C, 0x00},

	/* --- D-PHY HS 时序：594 Mbps 组 --------------------------------- */
	{0x4018, 0x67},		/* TCLKPOST                                     */
	{0x401A, 0x27},		/* TCLKPREPARE                                  */
	{0x401C, 0x27},		/* TCLKTRAIL                                    */
	{0x401E, 0xB7},		/* TCLKZERO                                     */
	{0x401F, 0x00},
	{0x4020, 0x2F},		/* THSPREPARE                                   */
	{0x4022, 0x4F},		/* THSZERO                                      */
	{0x4024, 0x2F},		/* THSTRAIL                                     */
	{0x4026, 0x47},		/* THSEXIT                                      */
	{0x4028, 0x27},		/* TLPX                                         */
	{0x4074, 0x01},		/* INCKSEL7                                     */

	{IMX415_TABLE_WAIT_MS, IMX415_WAIT_MS},
	{IMX415_TABLE_END, 0x00}
};

enum {
	IMX415_MODE_3864X2192_15FPS,
	IMX415_MODE_1932X1096_BINNING,
	IMX415_MODE_COMMON,
	IMX415_START_STREAM,
	IMX415_STOP_STREAM,
	IMX415_TPG_ENABLE,
	IMX415_TPG_DISABLE,
};

static const imx415_reg *mode_table[] = {
	[IMX415_MODE_3864X2192_15FPS]  = imx415_mode_3864x2192_15fps,
	[IMX415_MODE_1932X1096_BINNING] = imx415_mode_1932x1096_binning,
	[IMX415_MODE_COMMON]          = imx415_mode_common,
	[IMX415_START_STREAM]         = imx415_start,
	[IMX415_STOP_STREAM]          = imx415_stop,
	[IMX415_TPG_ENABLE]           = imx415_tpg_en,
	[IMX415_TPG_DISABLE]          = imx415_tpg_dis,
};

static const int imx415_15fps[] = { 15 };
static const int imx415_30fps[] = { 30 };

static const struct camera_common_frmfmt imx415_frmfmt[] = {
	{ {3864, 2192}, imx415_15fps, 1, 0, IMX415_MODE_3864X2192_15FPS },
	{ {1944, 1097}, imx415_30fps, 1, 0, IMX415_MODE_1932X1096_BINNING },
};

#endif /* __IMX415_MODE_TBLS_H__ */
