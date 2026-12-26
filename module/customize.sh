#!/system/bin/sh
# OxyFX 安装时静默校验赞赏码（不向安装界面输出提示，失败不阻塞模块安装）
if [ -f "$MODPATH/donate_verify.sh" ]; then
  sh "$MODPATH/donate_verify.sh" "$MODPATH" >/dev/null 2>&1 || true
fi