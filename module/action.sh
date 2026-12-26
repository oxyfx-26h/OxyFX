#!/system/bin/sh
# OxyFX 模块卡片「执行」按钮：每次点一下切到下一个预设（WebUI 不可用时的兜底）
# SPDX-License-Identifier: Apache-2.0
MODDIR=${0%/*}
IDS="off bass vocal panorama live zen zenscene power wide hifisurround hall wilderness liyin"
NAMES="关闭 原声 超重低音 清澈人声 全景环绕 现场律动 臻享环绕 臻境声场 澎湃外放 宽敞环绕 模拟HiFi环绕 虚拟音乐厅 VR旷野 3D丽音"

cur=$(grep -v '^[[:space:]]*#' "$MODDIR/preset.conf" 2>/dev/null | grep -v '^[[:space:]]*$' | head -n 1 | tr -d ' \t\r')
[ -z "$cur" ] && cur="vocal"

n=0; idx=-1
for id in $IDS; do
    [ "$id" = "$cur" ] && idx=$n
    n=$((n+1))
done
next=$(( (idx + 1) % n ))
nid=$(echo "$IDS" | cut -d' ' -f$((next+1)))

sh "$MODDIR/oxyfx.sh" set "$nid"
echo "OxyFX: $cur -> $nid"
echo "下次点击切到下一个；要直接选请用模块 WebUI，或终端 oxyfx.sh set <id>"
