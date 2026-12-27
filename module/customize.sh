#!/system/bin/sh
# OxyFX 安装时静默校验赞赏码（不向安装界面输出提示，失败不阻塞模块安装）
if [ -f "$MODPATH/donate_verify.sh" ]; then
  sh "$MODPATH/donate_verify.sh" "$MODPATH" >/dev/null 2>&1 || true
fi
# 安装 / 更新时写入随机壁纸预设种子（1-10，等概率）；WebUI 仅在用户未自定义壁纸时读取
seed=$(od -An -N4 -tu4 /dev/urandom 2>/dev/null | tr -d ' \r\n')
case "$seed" in
  ''|*[!0-9]*) seed=$(( (${RANDOM:-0} % 10) + 1 )) ;;
  *) seed=$(( seed % 10 + 1 )) ;;
esac
case "$seed" in
  1|2|3|4|5|6|7|8|9|10) ;;
  *) seed=1 ;;
esac
mkdir -p "$MODPATH/webroot"
printf '%s\n' "$seed" > "$MODPATH/webroot/wall_seed.txt"
# 升级/重装时沿用旧模块已选音效；仅首次安装使用包内新默认音效（qq:u8373 纯氧动态环绕人声）
OLD_PRESET=""
if [ -f /data/adb/modules/oxyfx/preset.conf ]; then
  OLD_PRESET=$(grep -v '^[[:space:]]*#' /data/adb/modules/oxyfx/preset.conf 2>/dev/null | grep -v '^[[:space:]]*$' | head -n 1 | tr -d ' \t\r')
fi
case "$OLD_PRESET" in
  qq:*|fq:*)
    _t=${OLD_PRESET#*:}
    case "$_t" in ''|*[!A-Za-z0-9_]*) OLD_PRESET="" ;; esac
    ;;
  off|bass|vocal|panorama|live|zen|zenscene|power|wide|hifisurround|hall|wilderness|liyin|vinyl|studio|ktv|bathroom|alley|cinema|concert|threed|night|retro|diffsurr) ;;
  *) OLD_PRESET="" ;;
esac
if [ -n "$OLD_PRESET" ]; then
  printf '# preserved existing preset on upgrade\n%s\n' "$OLD_PRESET" > "$MODPATH/preset.conf"
fi
