#!/system/bin/sh
# OxyFX 在线更新安装脚本（由 WebUI 调用：sh update.sh <zip-url> <sha256>）
URL="$1"
SHA="$2"
ZIP=/data/adb/oxyfx_update.zip
LOG=/data/adb/oxyfx_update.log
: > "$LOG"
say() { echo "$@" >> "$LOG"; }
fail() { say "OXYFX_UPDATE_ERR:$1"; exit 1; }

say "开始准备更新"
rm -f "$ZIP"

BB=""
for x in /data/adb/ksu/bin/busybox /data/adb/magisk/busybox /data/adb/ap/bin/busybox /system/bin/busybox; do
  if [ -x "$x" ]; then BB="$x"; break; fi
done

if [ -z "$URL" ]; then fail "no_url"; fi

DL=0
if command -v curl >/dev/null 2>&1; then
  say "尝试 curl 下载"
  curl -fsSL --connect-timeout 15 --max-time 300 -o "$ZIP" "$URL" >>"$LOG" 2>&1 && DL=1
fi
if [ "$DL" != 1 ] && command -v wget >/dev/null 2>&1; then
  say "尝试 wget 下载"
  wget -q -O "$ZIP" "$URL" >>"$LOG" 2>&1 && DL=1
fi
if [ "$DL" != 1 ] && [ -n "$BB" ]; then
  say "尝试 busybox wget 下载"
  "$BB" wget -q -O "$ZIP" "$URL" >>"$LOG" 2>&1 && DL=1
fi
if [ "$DL" != 1 ] && command -v toybox >/dev/null 2>&1; then
  say "尝试 toybox wget 下载"
  toybox wget -O "$ZIP" "$URL" >>"$LOG" 2>&1 && DL=1
fi
if [ "$DL" != 1 ] || [ ! -s "$ZIP" ]; then fail "download_failed"; fi
say "下载完成"

if [ -n "$SHA" ]; then
  GOT=""
  if command -v sha256sum >/dev/null 2>&1; then
    GOT=$(sha256sum "$ZIP" | awk '{print $1}')
  elif [ -n "$BB" ]; then
    GOT=$("$BB" sha256sum "$ZIP" | awk '{print $1}')
  elif command -v toybox >/dev/null 2>&1; then
    GOT=$(toybox sha256sum "$ZIP" | awk '{print $1}')
  fi
  if [ -n "$GOT" ]; then
    if [ "$GOT" != "$SHA" ]; then fail "sha_mismatch"; fi
    say "SHA-256 校验通过"
  else
    say "未找到校验工具，跳过 SHA-256 校验"
  fi
fi

if command -v unzip >/dev/null 2>&1; then
  unzip -t "$ZIP" >/dev/null 2>&1 || fail "zip_invalid"
elif [ -n "$BB" ]; then
  "$BB" unzip -t "$ZIP" >/dev/null 2>&1 || fail "zip_invalid"
fi

say "开始安装模块"
if command -v ksud >/dev/null 2>&1; then
  ksud module install "$ZIP" >>"$LOG" 2>&1 || fail "install_failed"
elif [ -x /data/adb/ksud ]; then
  /data/adb/ksud module install "$ZIP" >>"$LOG" 2>&1 || fail "install_failed"
elif command -v magisk >/dev/null 2>&1; then
  magisk --install-module "$ZIP" >>"$LOG" 2>&1 || fail "install_failed"
elif [ -x /data/adb/magisk/magisk64 ]; then
  /data/adb/magisk/magisk64 --install-module "$ZIP" >>"$LOG" 2>&1 || fail "install_failed"
else
  if command -v unzip >/dev/null 2>&1; then
    rm -rf /data/adb/modules_update/oxyfx
    mkdir -p /data/adb/modules_update/oxyfx
    unzip -qo "$ZIP" -d /data/adb/modules_update/oxyfx >>"$LOG" 2>&1 || fail "install_failed"
    if [ -f /data/adb/modules_update/oxyfx/donate_verify.sh ]; then
      sh /data/adb/modules_update/oxyfx/donate_verify.sh /data/adb/modules_update/oxyfx >>"$LOG" 2>&1 || true
    fi
    say "已解压到 modules_update"
  else
    fail "no_installer"
  fi
fi
say "OXYFX_UPDATE_OK"
exit 0