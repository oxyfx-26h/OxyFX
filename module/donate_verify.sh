#!/system/bin/sh
# OxyFX 安装时云端校验赞赏码（校验失败只隐藏赞赏码，不阻塞模块安装）
MOD="$1"
if [ -z "$MOD" ]; then
  MOD="${MODPATH:-$(cd "$(dirname "$0")" 2>/dev/null && pwd)}"
fi
API="https://oxyfx-api.pages.dev/donate.json"
ENC="$MOD/webroot/donate.enc"
OUT="$MOD/webroot/donate.verify"
META="$MOD/.donate_meta.tmp"
say() {
  # Installer runs silently by default. Set OXYFX_DONATE_VERBOSE=1 only when
  # debugging the verification script manually.
  [ "${OXYFX_DONATE_VERBOSE:-0}" = "1" ] || return 0
  if command -v ui_print >/dev/null 2>&1; then
    ui_print "OxyFX: $*"
  else
    echo "OxyFX: $*"
  fi
}
if [ -z "$MOD" ] || [ ! -d "$MOD" ]; then
  say "donate verify skipped (no module dir)"
  exit 0
fi
mkdir -p "$MOD/webroot" 2>/dev/null
if [ ! -f "$ENC" ]; then
  printf 'MISSING\n' > "$OUT" 2>/dev/null
  say "赞赏码文件不存在，跳过安装时校验"
  exit 0
fi
sha_file() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" 2>/dev/null | awk '{print $1}'
    return
  fi
  for b in /data/adb/ksu/bin/busybox /data/adb/magisk/busybox /data/adb/ap/bin/busybox /system/bin/busybox; do
    if [ -x "$b" ]; then
      "$b" sha256sum "$1" 2>/dev/null | awk '{print $1}'
      return
    fi
  done
  if command -v toybox >/dev/null 2>&1; then
    toybox sha256sum "$1" 2>/dev/null | awk '{print $1}'
    return
  fi
}
LOCAL="$(sha_file "$ENC")"
if [ -z "$LOCAL" ]; then
  printf 'UNKNOWN no_sha_tool\n' > "$OUT" 2>/dev/null
  say "未找到 sha256 工具，赞赏码将在打开配置时校验"
  exit 0
fi
rm -f "$META" 2>/dev/null
fetch_meta() {
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL --connect-timeout 8 --max-time 20 -o "$META" "$API" 2>/dev/null && return 0
  fi
  if command -v wget >/dev/null 2>&1; then
    wget -q -T 20 -O "$META" "$API" 2>/dev/null && return 0
  fi
  for b in /data/adb/ksu/bin/busybox /data/adb/magisk/busybox /data/adb/ap/bin/busybox /system/bin/busybox; do
    if [ -x "$b" ]; then
      "$b" wget -q -O "$META" "$API" 2>/dev/null && return 0
    fi
  done
  if command -v toybox >/dev/null 2>&1; then
    toybox wget -O "$META" "$API" 2>/dev/null && return 0
  fi
  return 1
}
if ! fetch_meta || [ ! -s "$META" ]; then
  rm -f "$META" 2>/dev/null
  printf 'UNKNOWN offline\n' > "$OUT" 2>/dev/null
  say "无法连接云端，赞赏码将在打开配置时校验"
  exit 0
fi
CLOUD="$(sed -n 's/.*"encSha256":"\([a-f0-9]*\)".*/\1/p' "$META" 2>/dev/null | head -n 1)"
HAS_SIG=0
if grep -q '"sig":"' "$META" 2>/dev/null; then HAS_SIG=1; fi
rm -f "$META" 2>/dev/null
if [ -z "$CLOUD" ] || [ "$HAS_SIG" != "1" ]; then
  printf 'UNKNOWN bad_cloud_meta\n' > "$OUT" 2>/dev/null
  say "云端校验数据或签名缺失，赞赏码将在打开配置时校验"
  exit 0
fi
if [ "$LOCAL" = "$CLOUD" ]; then
  printf 'OK %s %s\n' "$(date +%s 2>/dev/null || echo 0)" "$LOCAL" > "$OUT" 2>/dev/null
  say "赞赏码云端校验通过"
else
  printf 'FAIL %s %s\n' "$LOCAL" "$CLOUD" > "$OUT" 2>/dev/null
  rm -f "$ENC" 2>/dev/null
  say "赞赏码校验失败，已移除本地被篡改文件"
fi
exit 0