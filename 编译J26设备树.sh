#!/usr/bin/env bash
# Compile only the J30 U92-channel0 overlay and merge into a known board DTB.
set -euo pipefail
[ "$#" -ge 1 ] && [ "$#" -le 2 ] || { echo 'Usage: bash 编译J26设备树.sh <Linux_for_Tegra> [known-working-base.dtb]' >&2; exit 2; }
L4T=$(realpath "$1")
PKG=$(cd -- "$(dirname -- "$0")" && pwd)
BASE=${2:-$L4T/rootfs/boot/dtb-imx415-j30-u92.dtb}
[ -f "$BASE" ] || { echo "Missing base DTB: $BASE. Supply the DTB from the currently working AFH02 BSP." >&2; exit 1; }
BASE=$(realpath "$BASE")
INC=$L4T/source/hardware/nvidia/t23x/nv-public/include
[ -f "$INC/kernel/dt-bindings/clock/tegra234-clock.h" ] || { echo "Missing BSP headers: $INC/kernel" >&2; exit 1; }
for tool in cpp dtc fdtoverlay fdtget; do command -v "$tool" >/dev/null || { echo "Missing $tool; install device-tree-compiler and cpp" >&2; exit 1; }; done
OUT=$PKG/out-j26-u92
mkdir -p "$OUT"
SRC=$PKG/src/tegra234-p3767-camera-afh02-imx415-j26.dts
cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I "$INC/kernel" -I "$INC/nvidia-oot" -I "$INC/platforms" "$SRC" > "$OUT/j26-u92.preprocessed.dts"
dtc -@ -I dts -O dtb -o "$OUT/j26-u92.dtbo" "$OUT/j26-u92.preprocessed.dts"
TMP=$(mktemp "$OUT/merged.XXXXXX.dtb")
trap 'rm -f -- "$TMP"' EXIT
fdtoverlay -i "$BASE" -o "$TMP" "$OUT/j26-u92.dtbo"
CTRL=/bus@0/i2c@3180000
P=$CTRL/i2c-mux@70/i2c@1/imx415_a@1a
[ "$(fdtget -t s "$TMP" "$CTRL" status)" = okay ]
[ "$(fdtget -t s "$TMP" "$P" compatible)" = nvidia,imx415 ]
[ "$(fdtget -t s "$TMP" "$P" status)" = okay ]
[ "$(fdtget -t s "$TMP" "$P/mode0" num_lanes)" = 2 ]
[ "$(fdtget -t s "$TMP" "$P/mode0" tegra_sinterface)" = serial_d ]
for mux in "$CTRL/i2c-mux@74" /bus@0/cam_i2cmux; do
 [ "$(fdtget -t s "$TMP" "$mux" status)" = disabled ]
done
[ "$(fdtget -t s "$TMP" /tegra-camera-platform/modules/module0/drivernode0 sysfs-device-tree)" = "/sys/firmware/devicetree/base$P" ]
python3 "$PKG/校验J26设备树.py" "$TMP"

mv -- "$TMP" "$OUT/dtb-imx415-j26-u92.dtb"
trap - EXIT
dtc -I dtb -O dts "$OUT/dtb-imx415-j26-u92.dtb" > "$OUT/merged-review.dts"
sha256sum "$BASE" "$OUT/dtb-imx415-j26-u92.dtb" > "$OUT/SHA256SUMS.txt"
printf 'PASS: U92 channel1 IMX415, direct sensor disabled, Argus path consistent.\nOutput: %s\n' "$OUT/dtb-imx415-j26-u92.dtb"
