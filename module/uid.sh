#!/system/bin/sh
# OxyFX 本机匿名用户 ID 持久化（仅用于去重统计；卸载模块时随 /data/adb/oxyfx 一并删除）
F=/data/adb/oxyfx/uid
case "$1" in
    get)
        cat "$F" 2>/dev/null
        ;;
    set)
        _u="$2"
        _t="$3"
        [ -n "$_u" ] || exit 1
        case "$_u" in *[!A-Za-z0-9_-]*) exit 1 ;; esac
        [ -n "$_t" ] || _t="-"
        case "$_t" in *[!A-Za-z0-9_-]*) exit 1 ;; esac
        mkdir -p /data/adb/oxyfx 2>/dev/null
        umask 077
        printf '%s|%s\n' "$_u" "$_t" > "$F.tmp" 2>/dev/null && mv "$F.tmp" "$F" 2>/dev/null
        ;;
    *)
        exit 1
        ;;
esac
