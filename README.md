# AFH02 IMX415 MIPI CSI-2 双 Lane 适配

![AFH02 MIPI CSI-2 从四 Lane 到两 Lane 适配题图](images/afh02-imx415-csi-2lane-cover.png)

本工程把 IMX415 的四 Lane 模式迁移到 AFH02 已布线的双 Lane 接口。J30 接 Orin CSI2，J26 接 Orin CSI3；每个接口各有两组数据差分线和一组时钟差分线。公开图纸来自 `MLK_AFH02_260618` 第 35、36 页的 MIPI CSI 局部。源代码来自 AFH02 单路交付方案，适用基线为 Jetson Linux R36.4.3。

交付记录显示，配套 IMX415 模组和异向 FFC 排线在 J30、J26 上分别完成单路 mode0 取图。双路同时采集、mode1、长时间运行和反复冷启动仍待验证。

## 原理图和连接

| 项目 | J30 | J26 |
| --- | --- | --- |
| CSI 接收端 | CSI2 / `serial_c` | CSI3 / `serial_d` |
| `port-index` | `2` | `3` |
| `num_lanes`、`bus-width` | `2` | `2` |
| `lane_polarity` | `0` | `0` |
| 控制总线 | U92 I²C ch0、IMX415 `0x1a` | U92 I²C ch1、IMX415 `0x1a` |
| MCLK | `extperiph3` / PQ5 | `extperiph4` / PQ6 |

| 差分对 | J30/J26 FPC 引脚 P/N | Orin CSI2 引脚 P/N | Orin CSI3 引脚 P/N |
| --- | --- | --- | --- |
| D0 | 14 / 15 | 24 / 22 | 23 / 21 |
| D1 | 20 / 19 | 36 / 34 | 35 / 33 |
| CLK | 18 / 17 | 30 / 28 | 29 / 27 |

- [J30 相机接口 CSI2 局部图](images/afh02-j30-csi2.png)
- [J26 相机接口 CSI3 局部图](images/afh02-j26-csi3.png)
- [Orin 模组侧 CSI2 / CSI3 局部图](images/afh02-orin-csi2-csi3.png)
- [AFH02 MIPIA 四 Lane 独立走线参考](images/afh02-mipia-4lane-reference.png)

U92 选的是相机 I²C 控制通道。MIPI 数据和时钟按原理图走各自的 CSI 端口。实物用配套的异向排线，两端露铜面相反。完全断电后再插拔，按连接器触点和引脚对应关系确认方向。

## 从 4 Lane 到 2 Lane 改了什么

此前 FMC-ORIN J13 的 mode0 方案使用 RAW10、4 Lane、每 Lane 891 Mb/s、3864 × 2192 @ 30 fps。AFH02 使用 J30 或 J26 的双 Lane 接口，保持相同 Lane 速率，将 mode0 配置为 15 fps。

- IMX415 写入 `LANEMODE (0x4001) = 0x01`，mode0 使用 `HMAX = 2200`、`VMAX = 2250`。
- RAW10 下 `pix_clk_hz = 891e6 × 2 ÷ 10 = 178200000`，配合设备树 `line_length = 5280` 和 2250 行，得到 15 fps。
- 传感器模式的 Lane 数与 Sensor、NVCSI、VI 相关端点一致。每条链路使用对应的 `port-index`，两端通过 `remote-endpoint` 配对。

[Jetson Linux R36.4.3 相机传感器驱动指南](https://docs.nvidia.com/jetson/archives/r36.4.3/DeveloperGuide/SD/CameraDevelopment/SensorSoftwareDriverProgramming.html)

## 编译和部署

使用已经适配 AFH02 的 Jetson Linux BSP 工作副本、相应内核源码和交叉编译工具链。对于新副本，先按需要备份 BSP，配置 PQ5、PQ6、复位 GPIO 对应的 BCT/pinmux。以下路径是示例，按本机目录设置。

```bash
kit="$(pwd)"
sdk="$HOME/jetson/Linux_for_Tegra"
export CROSS_COMPILE="$HOME/tc/bin/aarch64-buildroot-linux-gnu-"

bash "$kit/构建.sh" "$sdk" "$kit" check
sudo python3 "$kit/配置相机引脚.py" "$sdk"
sudo -E bash "$kit/构建.sh" "$sdk" "$kit" all
python3 "$kit/校验U92设备树.py" "$sdk/rootfs/boot/dtb-imx415-j30-u92.dtb"
```

J30 启动项为 `imx415-j30-u92`。需要 J26 时，从同一已准备的 AFH02 SDK 和 J30 构建产物生成 J26 DTB。

```bash
cd "$kit"
bash ./编译J26设备树.sh "$sdk" "$sdk/rootfs/boot/dtb-imx415-j30-u92.dtb"
sudo env AFH_ROOTFS="$sdk/rootfs" \
  python3 ./安装J26启动项.py ./out-j26-u92/dtb-imx415-j26-u92.dtb
sudo install -m 0644 ./out-j26-u92/dtb-imx415-j26-u92.dtb \
  "$sdk/rootfs/boot/dtb-imx415-j26-u92.dtb"
python3 ./校验J26设备树.py "$sdk/rootfs/boot/dtb-imx415-j26-u92.dtb"
```

将目标系统的默认启动项设为 `imx415-j30-u92` 或 `imx415-j26-u92`，并确认对应 FDT 和目标板的 pinmux 配置。初次部署沿用 AFH02 自身的 BSP 与刷机流程，刷机前备份目标数据。两份 DTB 与对应启动项已经部署时，可以关机更换相机接口，再选择对应启动项重启。

## 取图验证

以下命令在目标板执行。先核对当前启动项和相机枚举，再用 Argus 保存 JPEG。JPEG 正常写出后查看画面，确认捕获结果。

```bash
v4l2-ctl --list-devices
media-ctl -d /dev/media0 -p
out_dir="$(mktemp -d /tmp/afh02-imx415.XXXXXX)"
gst-launch-1.0 -e \
  nvarguscamerasrc sensor-id=0 sensor-mode=0 num-buffers=10 \
  ! 'video/x-raw(memory:NVMM),width=3864,height=2192,framerate=15/1' \
  ! nvvidconv ! 'video/x-raw,format=I420' \
  ! jpegenc quality=95 ! multifilesink location="$out_dir/frame-%03d.jpg"
ls -lh "$out_dir"
```

原档案的单路结果来自 2026-11-12 AFH02 相机交付记录。本次发布针对源码和原理图片段，目标板取流依上述步骤复测。NVIDIA 及其他上游源码的原版权与许可声明保留在各文件中，许可正文见 [COPYING](COPYING)。
