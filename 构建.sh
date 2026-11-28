#!/bin/bash
# 把本包相机驱动/overlay 集成进用户提供的 AFH02 L4T BSP。
# 不覆盖载板基础 DTB/BCT/conf/pinmux，也不执行刷写；刷写沿用 AFH02 SDK 流程。
#
#   bash 构建.sh <L4T目录> <本包目录> [阶段]
#
#   阶段（不给则从 check 一路做到 verify）：
#     check    检查前置条件
#     clean    清理内核/OOT/相机 overlay 的编译中间产物（保留源码和已安装镜像）
#     rebuild  清理中间产物后完整执行 all
#     place    放源码 + 注册构建
#     kernel   编内核
#     modules  编并装 OOT 模块
#     dtb      编设备树并校验参数
#     rootfs   装进 rootfs（.ko / .dtb / extlinux 的 FDT 行）
#     tools    把板上相机工具装进 rootfs/usr/local/bin
#     userland 装 nvidia-l4t-gstreamer + v4l-utils
#     initrd   把自编内核版本的存储驱动补进 initrd
#     verify   原位自检（直接查 L4T 目录）
#     flash    拒绝执行；请使用 AFH02 SDK 原有刷写流程
#
set -u

# 与 camkit 的使用方式一致，允许 `sudo bash 构建.sh ...` 全程提权执行。
# sudo 通常会清掉 CROSS_COMPILE；若未传入则使用本机常见的 Bootlin 路径。
if [ -z "${CROSS_COMPILE:-}" ] && [ -x /opt/aarch64--glibc--stable-2022.08-1/bin/aarch64-buildroot-linux-gnu-gcc ]; then
    CROSS_COMPILE=/opt/aarch64--glibc--stable-2022.08-1/bin/aarch64-buildroot-linux-gnu-
    export CROSS_COMPILE
fi

R=$'\033[31m'; G=$'\033[32m'; Y=$'\033[33m'; C=$'\033[36m'; O=$'\033[0m'
say(){ printf '\n%s══ %s%s\n' "$C" "$1" "$O"; }
ok(){ printf '  %s✓%s %s\n' "$G" "$O" "$1"; }
wa(){ printf '  %s!%s %s\n' "$Y" "$O" "$1" >&2; }
die(){ printf '  %s✗ %s%s\n' "$R" "$1" "$O" >&2; exit 1; }

[ $# -ge 2 ] || die "用法: bash 构建.sh <L4T目录> <本包目录> [阶段]"
L4T=$(cd "$1" && pwd) || die "L4T 目录不存在：$1"
PKG=$(cd "$2" && pwd) || die "本包目录不存在：$2"
STAGE=${3:-all}
# 阶段名必须查表
case " all check clean rebuild place kernel modules dtb rootfs tools userland initrd verify flash " in
    *" $STAGE "*) : ;;
    *) printf '%s✗%s 不认识的阶段 "%s"。可用：check clean rebuild place kernel modules dtb rootfs tools userland initrd verify flash all\n' "$R" "$O" "$STAGE" >&2; exit 2 ;;
esac
[ $# -le 3 ] && : || { printf '%s✗%s 多余参数 \"%s\"：一次只接受一个阶段，要跑多个请分次调用（或用 all）\n' "$R" "$O" "$4" >&2; exit 2; }

SRC=$L4T/source
KSRC=$SRC/kernel/kernel-jammy-src
OOT=$SRC/nvidia-oot
NVPUB=$SRC/hardware/nvidia/t23x/nv-public
I2CDIR=$OOT/drivers/media/i2c
CAMDIR=$OOT/drivers/media/platform/tegra/camera
BOARD=afh02
STAMP=$(date +%Y%m%d%H%M)

run(){ case "$STAGE" in all|rebuild|"$1") return 0;; *) return 1;; esac; }
# 可选高级覆盖。默认从 AFH02 board conf 的 DTB_FILE / 当前 extlinux FDT 自动定位。
AFH_BASE_DTB=${AFH_BASE_DTB:-}
TARGETS="imx415-j30-u92"

say "0  前置检查"
MISS=0
chk(){ if eval "$2" >/dev/null 2>&1; then ok "$1"; else printf '  %s✗%s %s\n     ⇒ %s\n' "$R" "$O" "$1" "$3" >&2; MISS=$((MISS+1)); fi; }

chk "L4T 目录结构 ($L4T/source)"      "[ -d $SRC ]"          "解压 public_sources.tbz2 并跑 source_sync.sh -k jetson_36.4.3"
chk "内核源码 kernel-jammy-src"        "[ -d $KSRC ]"         "同上"
chk "nvidia-oot 源码树"                "[ -d $I2CDIR ]"       "解压 kernel_oot_modules_src.tbz2"
chk "相机框架目录"                     "[ -d $CAMDIR/vi ]"    "同上"
chk "nv-public/nv-platform"            "[ -d $NVPUB/nv-platform ]" "解压 public_sources 里的 hardware 部分"
chk "nv-public/overlay"                "[ -d $NVPUB/overlay ]"     "同上"
chk "BCT 目录"                         "[ -d $L4T/bootloader/generic/BCT ]" "BSP 主体没解全"
chk "本包 src/"                        "[ -d $PKG/src ]"      "第二个参数要指向本包目录"
chk "本包 src/patches/"                "[ -d $PKG/src/patches ]" "同上"
if [ -n "$AFH_BASE_DTB" ]; then
    chk "手动指定的基础 DTB" "[ -f \"$AFH_BASE_DTB\" ]" "检查 AFH_BASE_DTB 路径"
else
    ok "基础 DTB 将从 AFH02 board conf/extlinux 自动定位"
fi

# 版本检查：R36.4.3 和 R36.4.4 都允许
VER=$(sed -n 's/.*REVISION: *\([0-9.]*\).*/\1/p' "$L4T/rootfs/etc/nv_tegra_release" 2>/dev/null | head -1)
BR=$(sed -n 's/^# R\([0-9]*\).*/\1/p' "$L4T/rootfs/etc/nv_tegra_release" 2>/dev/null | head -1)
if [ -n "$BR$VER" ]; then
    [ "$BR" = 36 ] && { [ "$VER" = 4.3 ] || [ "$VER" = 4.4 ]; } && ok "BSP 版本 R$BR.$VER" \
        || { printf '  %s✗%s BSP 版本 R%s.%s，本包只验证过 R36.4.3 / R36.4.4\n' "$R" "$O" "$BR" "$VER" >&2; MISS=$((MISS+1)); }
else
    wa "读不到 rootfs/etc/nv_tegra_release，无法确认 BSP 版本（必须是 R36.4.3 或 R36.4.4）"
fi

# 交叉工具链
case "$STAGE" in
    all|rebuild|place|kernel|modules|dtb) NEED_CC=1 ;;
    *)                            NEED_CC=0 ;;
esac
if [ -n "${CROSS_COMPILE:-}" ] && command -v "${CROSS_COMPILE}gcc" >/dev/null 2>&1; then
    ok "交叉工具链 ${CROSS_COMPILE}gcc（$(${CROSS_COMPILE}gcc -dumpversion)）"
elif [ "$NEED_CC" = 0 ]; then
    wa "未设 CROSS_COMPILE（阶段 $STAGE 不需要编译，继续）"
else
    printf '  %s✗%s 未设置可用的 CROSS_COMPILE\n     ⇒ export CROSS_COMPILE=<Bootlin>/bin/aarch64-buildroot-linux-gnu-\n' "$R" "$O" >&2
    MISS=$((MISS+1))
fi
APT="sudo apt-get install -y build-essential bc flex bison device-tree-compiler \
     libssl-dev libelf-dev dwarves rsync cpio zstd kmod qemu-user-static"
for c in dtc cpp fdtoverlay make bc flex bison rsync cpio zstd; do
    chk "$c" "command -v $c" "$APT"
done
chk "openssl 开发头 (libssl-dev)" "[ -f /usr/include/openssl/bio.h ]" "$APT"
chk "libelf 开发头 (libelf-dev)"  "[ -f /usr/include/libelf.h ]"      "$APT"
chk "pahole (dwarves)"            "command -v pahole"                  "$APT"

chk "rootfs 已 apply_binaries" "[ -d $L4T/rootfs/boot/extlinux ]" \
    "cd $L4T && sudo ./apply_binaries.sh   （先 $APT）"

[ "$MISS" = 0 ] || die "$MISS 项前置条件不满足，先补齐"
ok "前置条件全部满足"
[ "$STAGE" = check ] && exit 0

# 清理仅针对生成物；保留已放入源码树的驱动、补丁、DTS、基础 DTB、BCT、rootfs 和刷机配置。
# rebuild 会先清理，再继续执行后续所有阶段。
if run clean; then
    say "清理内核、OOT 模块和相机 overlay 编译中间产物"
    [ -d "$KSRC" ] || die "内核源码目录不存在：$KSRC"
    make -C "$KSRC" ARCH=arm64 mrproper || die "内核 mrproper 清理失败"
    if [ -d "$OOT" ]; then
        find "$OOT" -type f \( -name '*.o' -o -name '*.ko' -o -name '*.mod' -o -name '*.mod.c' \
            -o -name '*.symvers' -o -name 'modules.order' -o -name '.*.cmd' -o -name '.*.d' \) -delete
        find "$OOT" -type d -name '.tmp_versions' -prune -exec rm -rf -- {} +
    fi
    rm -rf -- "$SRC/out/nvidia-conftest" "$SRC/out/nvidia-linux-header"
    find "$SRC/kernel-devicetree" -type f \
        \( -name 'tegra234-p3767-camera-afh02-imx415-j30.dtbo' -o -name 'tegra234-p3767-camera-afh02-imx415-j26.dtbo' \) \
        -delete 2>/dev/null || true
    ok "已清理编译中间产物；源码、已安装 rootfs、基础 DTB/BCT 和板级配置均保留"
    [ "$STAGE" = clean ] && exit 0
fi

if run place; then
say "1  放源码 + 注册相机 overlay 构建"

# 1a 传感器驱动
for f in nv_imx415.c imx415_mode_tbls.h; do
    [ -f "$PKG/src/$f" ] || die "本包缺 src/$f"
    cp -f "$PKG/src/$f" "$I2CDIR/" || die "复制驱动文件 $f 失败；请用 sudo bash 运行或检查目录权限"
done
ok "IMX415 驱动源文件 -> $I2CDIR"

for o in nv_imx415.o; do
    grep -qE "^obj-m *\+= *$o" "$I2CDIR/Makefile" \
        || printf 'obj-m += %s\n' "$o" >> "$I2CDIR/Makefile"
done
ok "obj-m 已注册（nv_imx415.o /）"

# 1b 相机框架补丁
place_patch(){
    local s="$PKG/src/patches/$1" t="$CAMDIR/$2/$1"
    [ -f "$s" ] || { wa "本包没有 patches/$1，跳过"; return; }
    [ -f "$t" ] || { wa "目标不存在，跳过 $t"; return; }
    [ -f "$t.orig-$STAMP" ] || cp -a "$t" "$t.orig-$STAMP"
    cp "$s" "$t"; ok "patches/$1 -> $2/（原文件备份 .orig-$STAMP）"
}
place_patch vi5_fops.c        vi
place_patch tegracam_ctrls.c  .
place_patch csi5_fops.c       nvcsi
place_patch csi.c             csi
place_patch camera_common.c   .

# 1c/1d AFH02 相机 overlay（保留用户 BSP 的基础载板 DTB/BCT/conf）
for f in tegra234-p3767-camera-afh02-imx415-j30.dts tegra234-p3767-camera-afh02-imx415-j26.dts; do
    [ -f "$PKG/src/$f" ] || die "本包缺 src/$f"
    cp -f "$PKG/src/$f" "$NVPUB/overlay/" || die "复制 overlay $f 失败；请用 sudo bash 运行或检查目录权限"
done
MKO=$NVPUB/overlay/Makefile
for b in tegra234-p3767-camera-afh02-imx415-j30 tegra234-p3767-camera-afh02-imx415-j26; do
    if ! grep -q "dtbo-y += $b.dtbo" "$MKO"; then
        grep -q '^ifneq ($(dtbo-y),)' "$MKO" || die "$MKO 里找不到 dtbo-y 收尾块"
        cp -a "$MKO" "$MKO.bak-$STAMP"
        sed -i "/^ifneq (\$(dtbo-y),)/i dtbo-y += $b.dtbo" "$MKO"
    fi
    lb=$(grep -n "^dtbo-y += $b\.dtbo$" "$MKO" | head -1 | cut -d: -f1)
    lf=$(grep -n '^ifneq ($(dtbo-y),)' "$MKO" | head -1 | cut -d: -f1)
    { [ -n "$lb" ] && [ -n "$lf" ] && [ "$lb" -lt "$lf" ]; } || die "$b.dtbo 注册核对失败"
done
ok "AFH02 J30/J26 camera overlay 已注册；不改基础板级 DTS/BCT/conf"

# 1d2 扩展源码（可选）
EXTRA=$PKG/src/extra
if [ -d "$EXTRA" ]; then
    en=0
    for c in "$EXTRA"/modules/*.c; do
        [ -f "$c" ] || continue
        b=$(basename "$c" .c)
        cp "$c" "$I2CDIR/"
        grep -q "obj-m += $b.o" "$I2CDIR/Makefile" \
            || sed -i "1i obj-m += $b.o" "$I2CDIR/Makefile"
        grep -q "obj-m += $b.o" "$I2CDIR/Makefile" || die "注册 $b.o 失败"
        en=$((en+1))
    done
    [ "$en" -gt 0 ] && ok "扩展模块 $en 个已放置并注册"

    eo=0
    for s in "$EXTRA"/overlays/*.dts; do
        [ -f "$s" ] || continue
        b=$(basename "$s" .dts)
        cp "$s" "$NVPUB/overlay/"
        if ! grep -q "dtbo-y += $b.dtbo" "$MKO"; then
            grep -q '^ifneq ($(dtbo-y),)' "$MKO" || die "$MKO 里找不到收尾块"
            sed -i "/^ifneq (\$(dtbo-y),)/i dtbo-y += $b.dtbo" "$MKO"
        fi
        lb=$(grep -n "^dtbo-y += $b\.dtbo\$" "$MKO" | head -1 | cut -d: -f1)
        lf=$(grep -n '^ifneq ($(dtbo-y),)' "$MKO" | head -1 | cut -d: -f1)
        { [ -n "$lb" ] && [ -n "$lf" ] && [ "$lb" -lt "$lf" ]; } \
            || die "$b.dtbo 注册后核对失败（没落在收尾块之前）"
        eo=$((eo+1))
    done
    [ "$eo" -gt 0 ] && ok "扩展 overlay $eo 份已放置并注册"
fi

# AFH02 的板级 flash conf、BCT 和 pinmux 由用户 SDK 提供，本包不修改。
fi

if run kernel; then
say "2  编内核（OOT 的硬前提：Module.symvers）"
cd "$KSRC" || die "进不去 $KSRC"
if [ ! -f .config ]; then
    make ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE" defconfig || die "defconfig 失败"
fi
# DEVFREQ_GOV_USERSPACE 强制 =y
./scripts/config --file .config -e DEVFREQ_GOV_USERSPACE
sed -i 's/^CONFIG_DEVFREQ_GOV_USERSPACE=m$/CONFIG_DEVFREQ_GOV_USERSPACE=y/' .config
# 版本后缀
./scripts/config --file .config --set-str LOCALVERSION "-prod"
make ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE" olddefconfig || die "olddefconfig 失败"
# 硬校验
grep -q '^CONFIG_DEVFREQ_GOV_USERSPACE=' .config \
    || die "配置里没有 DEVFREQ_GOV_USERSPACE —— VIC/NVDEC/NVJPG/OFA 会全部 probe 失败(-22)"
grep -q '^CONFIG_DEVFREQ_THERMAL=y' .config || wa "没开 DEVFREQ_THERMAL"
grep -q '^CONFIG_TEGRA186_TIMER=y'   .config || wa "没开 TEGRA186_TIMER"
LV=$(sed -n 's/^CONFIG_LOCALVERSION="\(.*\)"$/\1/p' .config)
[ -n "$LV" ] || die "CONFIG_LOCALVERSION 为空 —— 模块目录会和原厂撞车"
ok "内核配置：defconfig + DEVFREQ_GOV_USERSPACE=y，LOCALVERSION=$LV"
make ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE" -j"$(nproc)" Image modules || die "内核编译失败"
[ -s Module.symvers ] || die "Module.symvers 缺失或为空 —— 后面 OOT 必定失败"
ok "内核已编，Module.symvers $(stat -c%s Module.symvers) 字节"

KREL=$(cat include/config/kernel.release 2>/dev/null)
[ -n "$KREL" ] || die "读不到 include/config/kernel.release"
cp -a "$L4T/kernel/Image" "$L4T/kernel/Image.orig-$STAMP" 2>/dev/null || true
cp arch/arm64/boot/Image "$L4T/kernel/Image" || die "装内核 Image -> kernel/ 失败"
cmp -s arch/arm64/boot/Image "$L4T/kernel/Image" || die "Image 写入后比对不一致"
sudo cp arch/arm64/boot/Image "$L4T/rootfs/boot/Image" || die "装 rootfs/boot/Image 失败"
ok "自编内核已装进 kernel/ 与 rootfs/boot/（版本 $KREL）"

# 内核自带模块
sudo make ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE" \
     INSTALL_MOD_PATH="$L4T/rootfs" modules_install >/dev/null 2>&1 \
    || die "内核模块 modules_install 失败"
n=$(find "$L4T/rootfs/lib/modules/$KREL" -name '*.ko' 2>/dev/null | wc -l)
[ "$n" -gt 100 ] || die "rootfs/lib/modules/$KREL 下只有 $n 个模块，装得不对"
ok "内核模块已装进 rootfs（$KREL，$n 个）"
fi

if run modules; then
say "3  编 OOT 模块"
[ -s "$KSRC/Module.symvers" ] || die "先跑 kernel 阶段"
cd "$SRC" || die "进不去 $SRC"
export KERNEL_HEADERS=$KSRC

rm -rf "$SRC/out/nvidia-conftest" "$SRC/out/nvidia-linux-header"
if [ -d "$SRC/nvdisplay" ]; then
    make modules || {
        wa "make modules 报失败（通常是 nvdisplay 不支持 PREEMPT_RT 内核）"
        wa "相机的三个 .ko 在那之前就编好了，本脚本忽略该失败"
        true
    }
else
    wa "没有 nvdisplay/ 源码 —— make modules 会在最后报 'Directory nvdisplay is not found'"
    wa "相机的三个 .ko 在那之前就编好了，本脚本忽略该失败"
    make modules || true
fi
NG=0
for m in nv_imx415; do
    f=$(find "$OOT" -name "$m.ko" | head -1)
    [ -n "$f" ] && ok "$m.ko  $(stat -c%s "$f") 字节" || { wa "没找到 $m.ko"; NG=$((NG+1)); }
done
f=$(find "$OOT" -name 'tegra-camera.ko' | head -1)
[ -n "$f" ] && ok "tegra-camera.ko  $(stat -c%s "$f") 字节（含 VI 孤儿 stream 修复）" \
             || { wa "没找到 tegra-camera.ko"; NG=$((NG+1)); }
[ "$NG" = 0 ] || die "$NG 个模块没编出来"
sudo make modules_install \
     KERNEL_HEADERS="$KSRC" CROSS_COMPILE="$CROSS_COMPILE" \
     INSTALL_MOD_PATH="$L4T/rootfs" || die "modules_install 失败"

KREL=$(cat "$KSRC/include/config/kernel.release" 2>/dev/null)
[ -n "$KREL" ] || die "读不到内核 release，无法确定模块该装到哪"

UPD=$L4T/rootfs/lib/modules/$KREL/updates
NKO=$(find "$UPD" -name '*.ko' 2>/dev/null | wc -l)
[ "$NKO" -ge 100 ] || die "$KREL/updates 下只有 $NKO 个 .ko（应 ~160）—— OOT 模块没装进去"
for m in nvgpu nvmap host1x; do
    find "$UPD" -name "$m.ko" -print -quit | grep -q .         || die "$KREL/updates 下没有 $m.ko —— 相机/GPU 必需"
done
for m in nvidia-drm nvidia-modeset; do
    find "$UPD" -name "$m.ko" -print -quit | grep -q . \
        && ok "$m.ko 已就位" \
        || wa "$m.ko 缺失（显示驱动，PREEMPT_RT 内核下正常，不影响相机；桌面可能不可用）"
done
ok "OOT 模块 $NKO 个已装进 $KREL/updates，nvgpu/nvmap/host1x 均在位"
MD=$L4T/rootfs/lib/modules/$KREL/updates/drivers/media
sudo mkdir -p "$MD/i2c" "$MD/platform/tegra/camera"
for m in nv_imx415; do
    f=$(find "$OOT" -name "$m.ko" | head -1)
    [ -n "$f" ] || die "编译产物里没有 $m.ko"
    v=$(modinfo -F vermagic "$f" | awk '{print $1}')
    [ "$v" = "$KREL" ] || die "$m.ko 的 vermagic=$v，与内核 $KREL 不符 —— 装上去也加载不了"
    sudo install -m 0644 "$f" "$MD/i2c/$m.ko"
done
f=$(find "$OOT" -name 'tegra-camera.ko' | head -1)
[ -n "$f" ] || die "编译产物里没有 tegra-camera.ko"
v=$(modinfo -F vermagic "$f" | awk '{print $1}')
[ "$v" = "$KREL" ] || die "tegra-camera.ko 的 vermagic=$v，与内核 $KREL 不符"
sudo install -m 0644 "$f" "$MD/platform/tegra/camera/tegra-camera.ko"

for m in "$MD/i2c/nv_imx415.ko" "$MD/platform/tegra/camera/tegra-camera.ko"; do
    [ -f "$m" ] || die "$m 装完不存在"
    v=$(modinfo -F vermagic "$m" | awk '{print $1}')
    [ "$v" = "$KREL" ] || die "$m 读回 vermagic=$v"
done
ok "三个相机模块已按 vermagic 装进 $KREL 并核对通过"

# 扩展模块
EXTRA=$PKG/src/extra
if [ -d "$EXTRA/modules" ]; then
    for c in "$EXTRA"/modules/*.c; do
        [ -f "$c" ] || continue
        b=$(basename "$c" .c)
        k=$(find "$L4T/rootfs/lib/modules/$KREL" -name "$b.ko" -print -quit)
        [ -n "$k" ] || die "$KREL 下找不到 $b.ko"
        v=$(modinfo -F vermagic "$k" | awk '{print $1}')
        [ "$v" = "$KREL" ] || die "$b.ko 的 vermagic=$v，与内核 $KREL 不符"
        ok "$b.ko  $(stat -c%s "$k") 字节  vermagic=$v"
    done
fi
fi

if run dtb; then
say "4  编译 AFH02 相机 overlay 并自动定位基础 DTB"
cd "$SRC" || die "进不去 $SRC"
export KERNEL_HEADERS=$KSRC
make dtbs || die "make dtbs 失败"

# 自动识别基础载板 DTB：优先用户显式覆盖，其次 AFH02 board conf 的 DTB_FILE，
# 再查 rootfs/extlinux 当前 FDT，最后查唯一的 AFH02 命名 DTB。
BASE=""
if [ -n "$AFH_BASE_DTB" ]; then
    [ -f "$AFH_BASE_DTB" ] || die "AFH_BASE_DTB 文件不存在：$AFH_BASE_DTB"
    BASE=$(realpath "$AFH_BASE_DTB")
else
    CONF=""
    CONF_DTB_NAMES=""
    CONF_DTB_FILES=""
    mapfile -t CONF_FILES < <(find "$L4T" -maxdepth 3 -type f -name '*.conf' \
        -not -path "$L4T/rootfs/*" -not -path "$L4T/source/*" -print 2>/dev/null)
    for c in "${CONF_FILES[@]}"; do
        if [[ "$(basename "$c")" =~ [Aa][Ff][Hh]02 ]] || grep -qiE 'afh02|mlk-afh02' "$c"; then
            [ -z "$CONF" ] || die "发现多个疑似 AFH02 刷机配置：$CONF 和 $c；请明确保留一个 AFH02 conf"
            CONF=$c
        fi
    done

    DTB_NAME=""
    if [ -n "$CONF" ]; then
        DTB_NAME=$(sed -n 's/^[[:space:]]*DTB_FILE[[:space:]]*=[[:space:]]*"\{0,1\}\([^";]*\).*/\1/p' "$CONF" | tail -1)
        [ -n "$DTB_NAME" ] || wa "$CONF 中没有可解析的 DTB_FILE，继续按 extlinux FDT 查找"
    fi

    # 部分 AFH02 SDK 沿用 P3767-0003 的标准板级 conf，文件名不含 AFH02。
    # 若 AFH02 专用 conf 未标识，尝试读取 P3767-0003 conf 中唯一的 DTB_FILE。
    if [ -z "$DTB_NAME" ]; then
        for c in "${CONF_FILES[@]}"; do
            [[ "$(basename "$c")" =~ p3767-0003 ]] || continue
            [[ "$(basename "$c")" =~ [Ff][Mm][Cc] ]] && continue
            n=$(sed -n 's/^[[:space:]]*DTB_FILE[[:space:]]*=[[:space:]]*"\{0,1\}\([^";]*\).*/\1/p' "$c" | tail -1)
            [ -n "$n" ] || continue
            CONF_DTB_NAMES="$CONF_DTB_NAMES\n$n"
            CONF_DTB_FILES="$CONF_DTB_FILES\n$c -> $n"
        done
        UNIQUE_DTB_NAMES=$(printf '%b\n' "$CONF_DTB_NAMES" | sed '/^$/d' | sort -u)
        N_DTB_NAMES=$(printf '%s\n' "$UNIQUE_DTB_NAMES" | sed '/^$/d' | wc -l)
        if [ "$N_DTB_NAMES" = 1 ]; then
            DTB_NAME=$UNIQUE_DTB_NAMES
            ok "从 P3767-0003 board conf 自动取得 DTB_FILE=$DTB_NAME"
        elif [ "$N_DTB_NAMES" -gt 1 ]; then
            wa "P3767-0003 board conf 指向多个 DTB，暂不猜测：$(printf '%b' "$CONF_DTB_FILES" | tr '\n' ';')"
        fi
    fi

    if [ -n "$DTB_NAME" ]; then
        for d in "$SRC" "$L4T/kernel/dtb" "$L4T/bootloader"; do
            [ -d "$d" ] || continue
            hit=$(find "$d" -type f -name "$(basename "$DTB_NAME")" -print -quit)
            if [ -n "$hit" ]; then BASE=$(realpath "$hit"); break; fi
        done
        [ -n "$BASE" ] || wa "conf 的 DTB_FILE=$DTB_NAME 尚未在 SDK 中找到，继续检查 extlinux FDT"
    fi

    if [ -z "$BASE" ]; then
        EXTL=$L4T/rootfs/boot/extlinux/extlinux.conf
        FDT_PATH=$(awk '/^[[:space:]]*FDT[[:space:]]/{print $2; exit}' "$EXTL" 2>/dev/null)
        if [ -n "$FDT_PATH" ]; then
            FDT_NAME=$(basename "$FDT_PATH")
            for d in "$L4T/rootfs/boot" "$SRC" "$L4T/kernel/dtb" "$L4T/bootloader"; do
                [ -d "$d" ] || continue
                hit=$(find "$d" -type f -name "$FDT_NAME" -print -quit)
                if [ -n "$hit" ]; then BASE=$(realpath "$hit"); break; fi
            done
        fi
    fi

    # 有些厂商 DTB 使用通用文件名，但根节点 model/compatible 标有 AFH02。
    if [ -z "$BASE" ]; then
        for d in "$SRC" "$L4T/kernel/dtb" "$L4T/bootloader" "$L4T/rootfs/boot"; do
            [ -d "$d" ] || continue
            MATCHES=""
            while IFS= read -r f; do
                case "$(basename "$f")" in dtb-imx415-j30.dtb|dtb-imx415-j26.dtb) continue;; esac
                desc="$(fdtget -t s "$f" / model 2>/dev/null) $(fdtget -t s "$f" / compatible 2>/dev/null)"
                printf '%s' "$desc" | grep -qiE 'afh02|mlk-afh02' && MATCHES="$MATCHES\n$f"
            done < <(find "$d" -type f -name '*.dtb' -print 2>/dev/null)
            MATCHES=$(printf '%b\n' "$MATCHES" | sed '/^$/d' | sort -u)
            NMATCH=$(printf '%s\n' "$MATCHES" | sed '/^$/d' | wc -l)
            if [ "$NMATCH" = 1 ]; then BASE=$(realpath "$MATCHES"); break; fi
            if [ "$NMATCH" -gt 1 ]; then
                wa "$d 中发现多个根节点标识 AFH02 的 DTB，继续检查更明确的来源"
            fi
        done
    fi

    # 与 camkit 一样按明确 DTB 文件名从 make dtbs 产物中选基础树。
    # 用户 SDK conf 显示 P3767-0003 的标准 DTB_FILE 为此文件；优先源码编译产物。
    if [ -z "$BASE" ]; then
        DTB_NAME="tegra234-p3768-0000+p3767-0003-nv.dtb"
        for d in "$SRC" "$L4T/kernel/dtb" "$L4T/bootloader" "$L4T/rootfs/boot"; do
            [ -d "$d" ] || continue
            hit=$(find "$d" -type f -name "$DTB_NAME" -print -quit)
            if [ -n "$hit" ]; then
                BASE=$(realpath "$hit")
                ok "按 P3767-0003 SDK 默认 DTB_FILE 选基础树：$BASE"
                break
            fi
        done
    fi

    # 其余 P3767-0003 compatible 仅作最后的自动回退；Super 变体已排除。
    if [ -z "$BASE" ]; then
        for d in "$SRC" "$L4T/kernel/dtb" "$L4T/bootloader" "$L4T/rootfs/boot"; do
            [ -d "$d" ] || continue
            MATCHES=""
            while IFS= read -r f; do
                case "$(basename "$f")" in dtb-imx415-j30.dtb|dtb-imx415-j26.dtb) continue;; esac
                compat=$(fdtget -t s "$f" / compatible 2>/dev/null)
                printf '%s' "$compat" | grep -q 'p3767-0003' || continue
                printf '%s' "$compat" | grep -q 'p3767-0003-super' && continue
                MATCHES="$MATCHES\n$f"
            done < <(find "$d" -type f -name '*.dtb' -print 2>/dev/null)
            MATCHES=$(printf '%b\n' "$MATCHES" | sed '/^$/d' | sort -u)
            NMATCH=$(printf '%s\n' "$MATCHES" | sed '/^$/d' | wc -l)
            if [ "$NMATCH" = 1 ]; then
                BASE=$(realpath "$MATCHES")
                ok "从 P3767-0003 compatible 自动定位基础 DTB：$BASE"
                break
            elif [ "$NMATCH" -gt 1 ]; then
                wa "$d 中有多个 P3767-0003 DTB，继续检查下一来源"
            fi
        done
    fi

    if [ -z "$BASE" ]; then
        CAND=$(find "$SRC" "$L4T/kernel/dtb" "$L4T/bootloader" -type f -iname '*afh02*.dtb' -print 2>/dev/null | sort -u)
        NCAND=$(printf '%s\n' "$CAND" | sed '/^$/d' | wc -l)
        [ "$NCAND" = 1 ] || {
            printf 'AFH02 命名 DTB 候选：\n%s\nP3767-0003 conf 候选：\n%s\n' \
                "${CAND:-（无）}" "$(printf '%b' "$CONF_DTB_FILES" | sed '/^$/d')" >&2
            die "无法自动唯一定位基础 DTB；检查 SDK 是否编译了 P3767-0003 对应 DTB，以及 board conf/extlinux 是否指向该 DTB"
        }
        BASE=$(realpath "$CAND")
    fi
fi
ok "基础载板 DTB 自动定位：$BASE"
mkdir -p "$L4T/rootfs/boot" "$L4T/kernel/dtb"
for target in $TARGETS; do
    case "$target" in
        imx415-j30-u92) suffix=j30; channel=0; port=2; clk=38; gpio="&gpio_aon" ;;
        imx415-j26) suffix=j26; channel=1; port=3; clk=39; gpio="&gpio" ;;
    esac
    overlay="tegra234-p3767-camera-afh02-imx415-$suffix"
    dtbo=$(find "$SRC" -name "$overlay.dtbo" | head -1)
    [ -n "$dtbo" ] || die "未产出 $overlay.dtbo"
    tmp=$(mktemp "/tmp/$target.XXXXXX.dtb")
    fdtoverlay -i "$BASE" -o "$tmp" "$dtbo" || die "$target overlay 合并失败"
    CTRL="/bus@0/i2c@3180000"
    CH="$CTRL/i2c-mux@70/i2c@0"
    P="$CH/imx415_a@1a"
    OLD_STATUS=$(fdtget -t s "$tmp" /bus@0/i2c@3180000/i2c-mux@74 status 2>/dev/null || true)
    [ "$OLD_STATUS" = disabled ] || die "$target 未禁用旧的 PCA9548 @0x74 节点"
    [ "$(fdtget -t s "$tmp" "$P" compatible 2>/dev/null)" = "nvidia,imx415" ] || die "$target sensor 节点缺失或 compatible 不匹配"
    [ "$(fdtget -t s "$tmp" "$CTRL/i2c-mux@70" status)" = okay ] || die "U92 must be enabled"
    [ "$(fdtget -t s "$tmp" "$CTRL/imx415_a@1a" status)" = disabled ] || die "Old direct sensor must be disabled"
    python3 "$PKG/校验U92设备树.py" "$tmp" || die "U92 DT validation failed"
    [ "$(fdtget -t s "$tmp" /tegra-camera-platform/modules/module0/drivernode0 sysfs-device-tree)" = "/sys/firmware/devicetree/base$P" ] || die "Argus sensor path mismatch"
    [ "$(fdtget -t s "$tmp" "$P/mode0" tegra_sinterface 2>/dev/null)" = "serial_$( [ "$port" = 2 ] && echo c || echo d )" ] || die "$target tegra_sinterface 错误"
    [ "$(fdtget -t s "$tmp" "$P/mode0" num_lanes 2>/dev/null)" = 2 ] || die "$target 应为 2 lane"
    [ "$(fdtget -t s "$tmp" "$P/mode0" lane_polarity 2>/dev/null)" = 0 ] || die "$target lane polarity 应为 0"
    sudo install -m 0644 "$tmp" "$L4T/rootfs/boot/dtb-$target.dtb" || die "安装 dtb-$target.dtb 失败"
    sudo install -m 0644 "$tmp" "$L4T/kernel/dtb/dtb-$target.dtb" || die "安装 SDK DTB 副本失败"
    sudo install -m 0644 "$dtbo" "$L4T/kernel/dtb/" || die "安装 $overlay.dtbo 失败"
    rm -f "$tmp"
    ok "$target：CSI port-index=$port / 2 lane / PCA9548 @0x70 channel 0 / MCLK clock-id=$clk"
done
ok "保留基础 DTB；输出 dtb-imx415-j30-u92.dtb 到 rootfs/boot"
fi

if run rootfs; then
say "5  rootfs：extlinux 必须指向设备树"
KREL=$(cat "$KSRC/include/config/kernel.release" 2>/dev/null)
if [ -n "$KREL" ]; then
    [ -d "$L4T/rootfs/lib/modules/$KREL" ]         && ok "rootfs 模块目录 $KREL 存在"         || die "rootfs 里没有 $KREL 的模块目录 —— 内核与模块版本不一致，刷出去必然不工作"
    for m in nv_imx415 tegra-camera; do
        find "$L4T/rootfs/lib/modules/$KREL" -name "$m.ko" -print -quit | grep -q .             || die "$KREL 下找不到 $m.ko —— modules 阶段没装进去"
    done
    ok "三个相机模块都在 $KREL 下"
fi
# extlinux
EXTL=$L4T/rootfs/boot/extlinux/extlinux.conf
[ -f "$EXTL" ] || die "找不到 $EXTL"
if ! grep -qE '^[[:space:]]*LABEL[[:space:]]+imx415-j30-u92[[:space:]]*$' "$EXTL"; then
    A=$(awk '/^[[:space:]]*APPEND /{sub(/^[[:space:]]*APPEND[[:space:]]+/,""); print; exit}' "$EXTL")
    L=$(awk '/^[[:space:]]*LINUX /{print $2; exit}' "$EXTL")
    I=$(awk '/^[[:space:]]*INITRD /{print $2; exit}' "$EXTL")
    [ -n "$A" ] && [ -n "$L" ] || die "Missing existing APPEND/LINUX"
    sudo cp -a "$EXTL" "$EXTL.bak-$STAMP"
    { printf '\nLABEL imx415-j30-u92\n      MENU LABEL AFH02 J30 U92\n      LINUX %s\n' "$L"
      [ -z "$I" ] || printf '      INITRD %s\n' "$I"
      printf '      FDT /boot/dtb-imx415-j30-u92.dtb\n      APPEND %s\n' "$A"
    } | sudo tee -a "$EXTL" >/dev/null || die "Failed to append boot entry"
fi
ok "保留原启动项；已添加 imx415-j30-u92（需手动选择或设置 DEFAULT）"

fi

if run tools; then
say "5b 板上相机工具装进 rootfs"
BIN=$L4T/rootfs/usr/local/bin
sudo mkdir -p "$BIN" || die "建不出 $BIN"

n=0
for t in camsensor.py campreview afh02-camera-check; do
    [ -f "$PKG/tools/$t" ] || { wa "本包里没有 tools/$t"; continue; }
    sudo install -m 0755 "$PKG/tools/$t" "$BIN/$t" || die "装 $t 失败"
    n=$((n+1))
done

[ "$n" -eq 3 ] || die "只装进 $n 个工具（应 3 个），本包不完整"
m=$(ls "$BIN" 2>/dev/null | wc -l)
for t in campreview camsensor.py; do
    [ -x "$BIN/$t" ] || die "$BIN/$t 不存在或不可执行"
done
ok "板上工具 $n 个已装进 rootfs/usr/local/bin（目录内共 $m 项）"
fi

if run userland; then
say "5c 用户态相机组件（ISP 通路 + v4l2-ctl）"
RFS=$L4T/rootfs
QEMU=/usr/bin/qemu-aarch64-static
GSTPLUG=$RFS/usr/lib/aarch64-linux-gnu/gstreamer-1.0/libgstnvarguscamerasrc.so

if [ -e "$GSTPLUG" ] && [ -e "$RFS/usr/bin/v4l2-ctl" ]; then
    ok "nvarguscamerasrc 与 v4l2-ctl 都已在 rootfs 里"
else
    [ -x "$QEMU" ] || die "缺 $QEMU —— apt-get install -y qemu-user-static"

    CORE=$(sudo chroot "$RFS" /usr/bin/dpkg-query -W -f='${Version}' nvidia-l4t-core 2>/dev/null)
    [ -n "$CORE" ] || die "读不到 nvidia-l4t-core 版本 —— apply_binaries.sh 没跑？"

    UL_MNT=""
    ul_cleanup(){
        for m in $UL_MNT; do sudo umount -l "$RFS$m" 2>/dev/null; done
        sudo rm -f "$RFS$QEMU"
        [ -f "$RFS/etc/resolv.conf.l4tcam-bak" ] \
            && sudo mv -f "$RFS/etc/resolv.conf.l4tcam-bak" "$RFS/etc/resolv.conf"
        return 0
    }
    trap ul_cleanup RETURN 2>/dev/null || true

    sudo cp "$QEMU" "$RFS$QEMU" || die "拷 qemu 进 rootfs 失败"

    L=$(sudo grep -rl '<SOC>' "$RFS/etc/apt/sources.list.d/" 2>/dev/null | head -1)
    [ -n "$L" ] && sudo sed -i 's|<SOC>|t234|g' "$L"

    if sudo test -L "$RFS/etc/resolv.conf" || ! sudo test -s "$RFS/etc/resolv.conf"; then
        sudo mv -f "$RFS/etc/resolv.conf" "$RFS/etc/resolv.conf.l4tcam-bak" 2>/dev/null
        printf 'nameserver 223.5.5.5\nnameserver 8.8.8.8\n' | sudo tee "$RFS/etc/resolv.conf" >/dev/null
    fi

    for m in /proc /sys /dev /dev/pts; do
        sudo mkdir -p "$RFS$m"
        sudo mount --bind "$m" "$RFS$m" || die "挂 $m 失败"
        UL_MNT="$m $UL_MNT"
    done

    sudo chroot "$RFS" /usr/bin/apt-get update -o Acquire::Retries=3 >/dev/null 2>&1 \
        || { ul_cleanup; die "chroot 里 apt-get update 失败 —— 编译主机需要能访问 ports.ubuntu.com 与 repo.download.nvidia.com"; }

    sudo chroot "$RFS" /usr/bin/env DEBIAN_FRONTEND=noninteractive \
        /usr/bin/apt-get install -y --no-install-recommends \
        "nvidia-l4t-gstreamer=$CORE" v4l-utils >/dev/null 2>&1 \
        || { ul_cleanup; die "装 nvidia-l4t-gstreamer=$CORE / v4l-utils 失败"; }

    ul_cleanup
    trap - RETURN 2>/dev/null || true
fi

for f in /usr/lib/aarch64-linux-gnu/gstreamer-1.0/libgstnvarguscamerasrc.so \
         /usr/lib/aarch64-linux-gnu/gstreamer-1.0/libgstnvvidconv.so \
         /usr/lib/aarch64-linux-gnu/gstreamer-1.0/libgstnvvideo4linux2.so \
         /usr/bin/v4l2-ctl; do
    [ -e "$RFS$f" ] || die "rootfs 里仍然缺 $f"
done
GV=$(sudo chroot "$RFS" /usr/bin/dpkg-query -W -f='${Version}' nvidia-l4t-gstreamer 2>/dev/null)
ok "ISP 通路已就位（nvidia-l4t-gstreamer $GV + v4l-utils）"
fi

if run initrd; then
say "5d initrd：必须带上自编内核版本的存储驱动"
KREL=$(cat "$KSRC/include/config/kernel.release" 2>/dev/null) \
    || die "读不到 kernel.release —— 先跑 kernel 阶段"
MODS=$L4T/rootfs/lib/modules/$KREL
[ -d "$MODS" ] || die "找不到 $MODS —— 先跑 kernel 阶段的 modules_install"

IMGS="$L4T/bootloader/l4t_initrd.img $L4T/rootfs/boot/initrd"
for f in $IMGS; do [ -f "$f" ] || die "找不到 $f（apply_binaries.sh 没跑？）"; done

NEED=
for f in $IMGS; do
    gzip -dc "$f" 2>/dev/null | grep -qa "modules/$KREL/kernel/" || NEED="$NEED $f"
done

if [ -z "$NEED" ]; then
    ok "两份 initrd 都已带 $KREL 的模块"
else
    REF=$L4T/bootloader/l4t_initrd.img
    STOCK=$(gzip -dc "$REF" 2>/dev/null | cpio -t 2>/dev/null \
            | sed -n 's|.*usr/lib/modules/\([^/]*\)/.*|\1|p' | sort -u | head -1)
    [ -n "$STOCK" ] || die "initrd 里没有 usr/lib/modules/<版本>/ 目录，结构与预期不符，不敢改"
    wa "initrd 里是 $STOCK 的模块，而你的内核是 $KREL —— 现在按同一份清单换成 $KREL"

    LST=$(mktemp); W=$(mktemp -d); APP=$(mktemp /tmp/initrd-mods.XXXXXX.cpio.gz)
    gzip -dc "$REF" 2>/dev/null | cpio -t 2>/dev/null \
        | sed -n "s|.*usr/lib/modules/$STOCK/\(.*\.ko\)$|\1|p" | sort -u > "$LST"
    [ -s "$LST" ] || die "从 initrd 里列不出 .ko 清单"

    n=0; miss=
    mkdir -p "$W/usr/lib/modules/$KREL"
    while read -r rel; do
        if [ -f "$MODS/$rel" ]; then
            mkdir -p "$W/usr/lib/modules/$KREL/$(dirname "$rel")"
            cp "$MODS/$rel" "$W/usr/lib/modules/$KREL/$rel"
            n=$((n+1))
        else
            miss="$miss $(basename "$rel")"
        fi
    done < "$LST"
    [ -n "$miss" ] && wa "$KREL 下没有这些（与挂根无关的可忽略）:$miss"

    BI=$MODS/modules.builtin
    for k in kernel/drivers/nvme/host/nvme-core.ko \
             kernel/drivers/nvme/host/nvme.ko \
             kernel/drivers/pci/controller/dwc/pcie-tegra194.ko \
             kernel/drivers/phy/tegra/phy-tegra194-p2u.ko; do
        [ -f "$W/usr/lib/modules/$KREL/$k" ] && continue
        grep -qF "$k" "$BI" 2>/dev/null && continue
        die "initrd 里放不进 $k，$KREL 下也不是 built-in —— 根分区必然挂不上"
    done

    cp "$MODS"/modules.* "$W/usr/lib/modules/$KREL/" 2>/dev/null
    [ -f "$W/usr/lib/modules/$KREL/modules.dep.bin" ] \
        || die "$MODS 下没有 modules.dep.bin —— modules_install 后的 depmod 没跑成"

    ( cd "$W" && find . | cpio -o -H newc -R 0:0 2>/dev/null ) | gzip -9 > "$APP"
    [ -s "$APP" ] || die "打包模块段失败"

    for f in $NEED; do
        sudo cp -a "$f" "$f.orig-$STAMP" || die "备份 $f 失败"
        cat "$f.orig-$STAMP" "$APP" | sudo tee "$f" >/dev/null || die "写 $f 失败"
        gzip -dc "$f" 2>/dev/null | grep -qa "modules/$KREL/kernel/drivers/nvme" \
            || die "追加后核对失败：$f 里读不到 $KREL 的 nvme"
        ok "$(basename "$f") 已追加 $n 个 $KREL 模块（原件 $(basename "$f").orig-$STAMP）"
    done
    rm -rf "$W" "$LST" "$APP"
fi
fi

if run verify; then
say "6  AFH02 相机包本地自检"
for target in $TARGETS; do
    [ -s "$L4T/rootfs/boot/dtb-$target.dtb" ] || die "缺 rootfs/boot/dtb-$target.dtb"
    grep -q "LABEL[[:space:]]\+$target" "$L4T/rootfs/boot/extlinux/extlinux.conf" || die "extlinux 缺少 $target 启动项"
done
KREL=$(cat "$KSRC/include/config/kernel.release" 2>/dev/null)
find "$L4T/rootfs/lib/modules/$KREL" -name nv_imx415.ko -print -quit | grep -q . || die "nv_imx415.ko 未安装到 rootfs"
ok "J30 U92 相机 DTB、extlinux 启动项与 IMX415 驱动均已就位"
cat <<EOF

切换启动项：
  sudo sed -i 's/^DEFAULT .*/DEFAULT imx415-j30-u92/' $L4T/rootfs/boot/extlinux/extlinux.conf
  # 本版本使用标准 U92 channel 0 相机通路

本工具不替换 AFH02 BSP 的板级 DTB、pinmux、BCT 和刷机 conf。请沿用你 SDK 中 AFH02 原有刷机流程。
EOF
fi

if [ "$STAGE" = flash ]; then
    die "AFH02_IMX415_CameraKit 不执行刷写；请使用 AFH02 SDK 自带的刷写 conf/流程"
fi
