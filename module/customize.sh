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
