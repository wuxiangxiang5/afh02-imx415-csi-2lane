#!/usr/bin/env python3
"""camsensor —— 传感器探测与参数表。camcheck / camlight / campreview 共用这一份。

为什么单独一个文件：三个工具原来各自写死 IMX415 的几何与寄存器地址，
装了 IMX678 的板子跑验收会读到错误的几何和错误的寄存器，而且**不报"我不支持这颗"**。
表只放在这一处：多副本必然分叉，加新传感器时只改这一份就够。

用法（Python）:
    import camsensor
    s = camsensor.detect()          # 探测不到会 SystemExit，不会默认 IMX415
    s.name, s.modes, s.GAIN, ...

用法（shell）:
    eval "$(python3 camsensor.py --sh)"     # 导出 CAM_SENSOR / CAM_W / CAM_H / CAM_FMT ...
"""
import os
import re
import sys

DT = "/proc/device-tree/bus@0/cam_i2cmux/i2c@0"

# pixel_phase + csi_pixel_bit_depth -> v4l2 fourcc
_FOURCC = {("gbrg", 10): "GB10", ("gbrg", 12): "GB12",
           ("rggb", 10): "RG10", ("rggb", 12): "RG12",
           ("bggr", 10): "BG10", ("bggr", 12): "BG12",
           ("grbg", 10): "BA10", ("grbg", 12): "BA12"}


class Sensor(object):
    """一颗传感器的全部型号相关常量。值全部取自本包的 DTS 与寄存器表。"""

    def __init__(self, name, modes, gain, blk, blk_len, vmax, shr, one_h_us, argus_modes, note=""):
        self.name = name                  # "imx415" / "imx678"
        self.modes = modes                # [(sensor_mode, w, h, fourcc, 位移, 满量程, 标签)]
        self.GAIN = gain                  # 增益寄存器（16bit LE，0.3 dB/step）
        self.BLKLEVEL = blk               # 黑电平寄存器
        self.BLKLEVEL_LEN = blk_len       # 黑电平字节数（415=2，678=1）
        self.VMAX = vmax                  # 帧长（24bit LE）
        self.SHR0 = shr                   # 曝光（24bit LE），coarse = VMAX - SHR0
        self.ONE_H_US = one_h_us          # mode0 的 1H 时长（µs）= HMAX / 74.25MHz
        self.ARGUS_MODES = argus_modes    # 能走 Argus/ISP 的 sensor_mode 列表
        self.note = note

    @property
    def mode0(self):
        return self.modes[0]

    def __repr__(self):
        return "<Sensor %s, %d modes>" % (self.name, len(self.modes))


# ── 传感器表 ──────────────────────────────────────────────────────────
# 🔴 11 处「同地址不同含义」，绝不能共用。最狠的是 0x3028：
#    IMX415 上是 HMAX，IMX678 上是 VMAX 低字节 —— 照搬会静默毁掉帧长。
TABLE = {
    "imx415": Sensor(
        "imx415",
        [(0, 3864, 2192, "GB10", 6, 1023, "mode0 4K   3864x2192 RAW10"),
         (1, 1944, 1097, "GB12", 4, 4095, "mode1 bin  1944x1097 RAW12")],
        gain=0x3090, blk=0x30E2, blk_len=2, vmax=0x3024, shr=0x3050,
        one_h_us=14.815,                  # HMAX 1100 / 74.25 MHz
        argus_modes=[0],
        note="mode1(binning) 高度 1097 为奇数，Argus 的 NV12 色度二次采样要求偶数 ⇒ 只能走 V4L2"),

    "imx678": Sensor(
        "imx678",
        [(0, 3856, 2180, "RG10", 6, 1023, "mode0 4K   3856x2180 RAW10 @30"),
         (1, 1920, 1080, "RG10", 6, 1023, "mode1 1080 1920x1080 RAW10 @61"),
         (2, 3856, 2180, "RG10", 6, 1023, "mode2 4K60 3856x2180 RAW10 @60")],
        gain=0x3070, blk=0x30DC, blk_len=1, vmax=0x3028, shr=0x3050,
        one_h_us=14.815,                  # mode0 HMAX 1100 / 74.25 MHz
        argus_modes=[0, 1, 2],
        note="三个模式高度全为偶数，IMX415 那条 Argus 限制在这里不存在"),
}


DT_ROOT = "/proc/device-tree"

# 一个节点算不算"信号源"，由 compatible 决定，不由节点名、也不由它挂在哪决定。
# 接 FPGA MIPI / GMSL 时在这里补正则即可（例如 r"^milianke,fpga-tpg$"）。
SOURCE_COMPAT = re.compile(r"^nvidia,(imx\d+)$")


def _compat_of(path):
    try:
        raw = open(os.path.join(path, "compatible"), "rb").read()
    except Exception:
        return []
    return [x for x in raw.decode("utf-8", "replace").split("\0") if x]


def find_sources(root=DT_ROOT):
    """在活设备树里【全树搜索】所有 status=okay 的信号源节点。

    🔴 不要按固定路径 /bus@0/cam_i2cmux/i2c@0 去找 ——
       那是 IMX415/678 这块载板的挂法。FPGA MIPI 没有 cam_i2cmux，
       GMSL 是解串器下挂多路，路径都不同。按 compatible 搜索才通用。

    返回 [(完整路径, 节点名, 型号)]，按路径排序（多路时顺序稳定）。
    """
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        # An unavailable ancestor makes its entire subtree unavailable.
        try:
            with open(os.path.join(dirpath, "status"), "rb") as f:
                status = f.read().rstrip(b"\x00")
        except FileNotFoundError:
            status = b"okay"
        if status not in (b"okay", b"ok"):
            dirnames[:] = []
            continue
        if "compatible" not in filenames:
            continue
        m = None
        for c in _compat_of(dirpath):
            m = SOURCE_COMPAT.match(c)
            if m:
                break
        if not m:
            continue
        try:
            st = open(os.path.join(dirpath, "status"), "rb").read()
            if st.rstrip(b"\x00") not in (b"okay", b"ok"):
                continue          # 原厂占位节点是 disabled，跳过
        except Exception:
            pass                  # 没有 status 属性视为 okay
        out.append((dirpath, os.path.basename(dirpath), m.group(1)))
    return sorted(out)


def node_path():
    """唯一信号源的完整路径；没有或多于一个都返回 None。"""
    s = find_sources()
    return s[0][0] if len(s) == 1 else None


def node():
    """唯一信号源的节点名（保持旧接口）。

    ⚠️ 判断"是不是相机节点"用的是 compatible，不是名字 ——
       原厂 DTB 里的 rbpcv2_imx219_a@10 / rbpcv3_imx477_a@1a 是 disabled 的
       占位节点，靠 status 过滤掉；而 IMX678 的节点名故意仍叫 imx415_a@1a，
       靠名字判会认错型号。
    """
    p = node_path()
    return os.path.basename(p) if p else None


def dtprop(name, mode=None, sensor_node=None):
    """读设备树属性。mode 为 None 时读节点级属性。

    sensor_node 可以是节点名（兼容旧调用）或完整路径。
    """
    if sensor_node:
        base = sensor_node if sensor_node.startswith("/") else "%s/%s" % (DT, sensor_node)
    else:
        base = node_path()
    if not base:
        return None
    p = "%s/%s/%s" % (base, mode, name) if mode else "%s/%s" % (base, name)
    try:
        return open(p, "rb").read().rstrip(b"\x00").decode()
    except Exception:
        return None


def sensor_name(n):
    """由 compatible 判定型号，【不能】用节点名。

    🔴 IMX678 的设备树里节点名【故意】仍是 imx415_a@1a —— 保持节点名不变，
       QSPI 里可能存在的旧 overlay 才有地方合并，vi/nvcsi 的媒体图不会被拆断。
       型号写在 compatible = "nvidia,imx678" 里。
       按节点名判型号会把 IMX678 认成 IMX415，于是拿 3864x2192 去配 3856x2180
       的传感器，Argus caps 对不上，一帧图都出不来。
    """
    c = dtprop("compatible", sensor_node=node_path() or n) or ""
    m = re.search(r"nvidia,(imx\d+)", c)
    if m:
        return m.group(1)
    return n.split("_a@")[0]


def detect(quiet=False):
    """探测当前生效的传感器。探测不到就【硬失败】，绝不默认 IMX415。"""
    n = node()
    if not n:
        found = find_sources()
        cams = ["%s (%s)" % (x[1], x[2]) for x in found]
        sys.stderr.write(
            "\033[31m✗ 探测不到唯一的信号源节点。\033[0m\n"
            "  全树搜索 compatible 匹配 %s 且 status=okay 的节点，找到 %d 个：\n"
            % (SOURCE_COMPAT.pattern, len(found)) +
            "".join("    %s  (%s)\n" % (p, k) for p, _n, k in found) +
            ("\n  多于一个 ⇒ 存在多个可用信号源，单路工具无法唯一选择；不等同于已发生地址冲突。\n"
             "     常见原因：刷机 conf 的 OVERLAY_DTB_FILE 里挂了相机 overlay，\n"
             "     它被叠加到 extlinux 的 FDT 之上，凭空多出一个节点。\n"
             "     （多路方案如 GMSL 本来就该有多个 —— 那需要改用 find_sources()，\n"
             "      本工具的单路假设不适用。）\n"
             if len(found) > 1 else
             "\n  一个都没有 ⇒ 当前启动的设备树里没有信号源节点。先查两件事：\n"
             "     1) grep -c FDT /boot/extlinux/extlinux.conf   —— 0 表示你的设备树根本没被加载\n"
             "     2) 新接的信号源，其 compatible 是否已加进 camsensor.py 的 SOURCE_COMPAT\n") +
            "  定位：sudo bash 相机诊断.sh\n")
        raise SystemExit(2)
    name = sensor_name(n)
    s = TABLE.get(name)
    if s is None:
        sys.stderr.write(
            "\033[31m✗ 不支持的传感器：%s\033[0m\n" % name +
            "  本工具只覆盖 %s。\n" % " / ".join(sorted(TABLE)) +
            "  加新传感器：在 camsensor.py 的 TABLE 里补一条（几何、寄存器地址、1H、Argus 支持的模式）。\n"
            "  🔴 不要沿用别的传感器的寄存器地址 —— Sony 之间有 11 处「同地址不同含义」。\n")
        raise SystemExit(2)
    if not quiet:
        pass
    return s


def _sh():
    """给 bash 用：打印一串可 eval 的赋值。"""
    s = detect()
    m0 = s.mode0
    out = [
        "CAM_SENSOR=%s" % s.name,
        "CAM_NODE=%s" % (node() or ""),
        "CAM_W=%d" % m0[1], "CAM_H=%d" % m0[2], "CAM_FMT=%s" % m0[3],
        "CAM_NMODES=%d" % len(s.modes),
        "CAM_ARGUS_MODES='%s'" % " ".join(str(x) for x in s.ARGUS_MODES),
        "CAM_GAIN_REG=0x%04X" % s.GAIN,
        "CAM_BLK_REG=0x%04X" % s.BLKLEVEL,
        "CAM_ONE_H_US=%s" % s.ONE_H_US,
    ]
    for i, (sm, w, h, f, sft, full, lab) in enumerate(s.modes):
        out.append("CAM_MODE%d='%d %d %d %s %d %d'" % (i, sm, w, h, f, sft, full))
    print("\n".join(out))


if __name__ == "__main__":
    if "--sh" in sys.argv:
        _sh()
    else:
        s = detect()
        print("传感器: %s  节点: %s" % (s.name, node()))
        for sm, w, h, f, sft, full, lab in s.modes:
            print("  mode%d  %dx%-6d %s  %s" % (sm, w, h, f,
                  "Argus ✓" if sm in s.ARGUS_MODES else "Argus ✗（只能走 V4L2）"))
        print("  GAIN=0x%04X  BLKLEVEL=0x%04X(%dB)  VMAX=0x%04X  SHR0=0x%04X  1H=%sµs"
              % (s.GAIN, s.BLKLEVEL, s.BLKLEVEL_LEN, s.VMAX, s.SHR0, s.ONE_H_US))
        if s.note:
            print("  注: %s" % s.note)
