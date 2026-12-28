#!/system/bin/sh
# OxyFX device-side helper.
#   oxyfx.sh list            list preset ids
#   oxyfx.sh list-qq         list QQ music / Voyage original effects (qq:<token>)
#   oxyfx.sh status          show active preset + patch log
#   oxyfx.sh set <id|index>  switch preset (hot reload, no restart)
#   oxyfx.sh bypass on|off   hard bypass: 'on' = module passes audio through
#                            untouched (instant safety switch, no reboot)
# SPDX-License-Identifier: Apache-2.0
MODDIR=${MODDIR:-/data/adb/modules/oxyfx}
DST=/data/vendor/audiohal/oxyfx_preset
IDS="off bass vocal panorama live zen zenscene power wide hifisurround hall wilderness liyin vinyl studio ktv bathroom alley cinema concert threed night retro diffsurr"
NAMES="关闭 超重低音 清澈人声 全景环绕 现场律动 臻享环绕 臻境声场 澎湃外放 宽敞环绕 模拟HiFi环绕 虚拟音乐厅 VR旷野 3D丽音 黑胶唱片 录音棚 KTV包房 浴室 小巷 电影院 演唱会 3D人声 夜间听感 复古留声机 差分环绕"
FQIDS="fq:smart fq:strong_bass fq:surround fq:clear_voice fq:voice_enhance fq:immersive_panoramic fq:treble_enhancement fq:super_reverb fq:high_resolution_vocals fq:concert fq:hall_concert fq:livehouse fq:surround_360 fq:surround_3d"
FQNAMES="智能音效 超重低音 立体音界 清澈人声 人声增强 震撼全景音 高音增强 超级混响 高解析人声 演唱会 音乐厅 Livehouse 360度环绕 3D环绕"
RAWS_DEFAULT="OXYRAWS1,en=0,peq=0,geq=0,lim=0,bass=0,bg=0,bf=100,tre=0,tg=0,tf=8000,gai=0,gdb=0,ppre=0,gpre=0,peqn=10,geqn=10,peqf=0:31.5:0:1.414:0~0:63:0:1.414:0~0:125:0:1.414:0~0:250:0:1.414:0~0:500:0:1.414:0~0:1000:0:1.414:0~0:2000:0:1.414:0~0:4000:0:1.414:0~0:8000:0:1.414:0~0:16000:0:1.414:0,geqg=0:0:0:0:0:0:0:0:0:0,lc=0,lca=35.0,lcb=0.000,adlc=0,adls=100.0,adlr=0.0,adllf=122,adllg=10.00,adlhf=8000,adlhg=4.00,adlhr=2.00"

QQIDX="$MODDIR/system/vendor/lib64/soundfx/qq/index.tsv"
# Paths discovered by post-fs-data.sh; fall back to the original fixed paths
# for an old manifest (or before the first activation after upgrade).
_aidl_cfg_paths() {
    _root="${1:-/proc/1/root}"
    _man="$MODDIR/work/aidl_cfgs.list"
    if [ -s "$_man" ]; then
        while IFS= read -r _p; do
            case "$_p" in
                /odm/*|/vendor/*|/my_product/*|/my_heytap/*|/system/*|/system_ext/*|/product/*) ;;
                *) continue ;;
            esac
            [ -f "$_root$_p" ] && printf '%s\n' "$_root$_p"
        done < "$_man"
    else
        for _p in /vendor/etc/audio_effects_config.xml /odm/etc/audio_effects_config.xml /odm/etc/audio/audio_effects_config.xml /my_product/etc/audio_effects_config.xml /system/etc/audio_effects_config.xml; do
            [ -f "$_root$_p" ] && printf '%s\n' "$_root$_p"
        done
    fi
}
case "$1" in
list)
    i=0
    for id in $IDS; do
        name=$(echo "$NAMES" | cut -d' ' -f$((i+1)))
        printf '%2d  %-14s %s\n' "$i" "$id" "$name"
        i=$((i+1))
    done
    echo "--- 番茄音乐音效: sh $0 list-fq  (使用: sh $0 set fq:<id>) ---"
    echo "--- 银河音效原版音效: sh $0 list-qq  (使用: sh $0 set qq:<token>) ---"
    ;;
list-fq)
    i=0
    set -- $FQIDS
    for id in "$@"; do
        name=$(echo "$FQNAMES" | cut -d' ' -f$((i+1)))
        printf "%-28s %s\n" "$id" "$name"
        i=$((i+1))
    done
    ;;
list-qq)
    if [ -f "$QQIDX" ]; then
        awk -F '\t' '{printf "qq:%-8s [%-9s] %s\n", $1, $2, $3}' "$QQIDX"
    else
        echo "missing $QQIDX"
    fi
    ;;
webinfo)
    _p(){ tr '\n' '\035' | tr -d '\r'; }
    _f(){ printf '\034%s\034' "$1"; shift; "$@" 2>/dev/null | _p; }
    _cfg_n=0
    _cfg_hits=""
    for _cf in $(_aidl_cfg_paths /proc/1/root); do
        if grep -q 'oxyfx_aidl' "$_cf" 2>/dev/null; then
            _cfg_n=$((_cfg_n + 1))
            _cfg_hits="$_cfg_hits ${_cf#/proc/1/root}"
        fi
    done
    printf 'OXYWEB1'
    _f ACT cat "$DST"
    _f CONF tail -n 1 "$MODDIR/preset.conf"
    _f LIB ls /proc/1/root/vendor/lib64/soundfx/libmyfx_aidl.so
    _f BOOT cat "$MODDIR/work/boot.log"
    _f DIS ls "$MODDIR/disable"
    _f VER grep '^version=' "$MODDIR/module.prop"
    _f VCODE grep '^versionCode=' "$MODDIR/module.prop"
    _f ST cat /data/vendor/audiohal/oxyfx_hook_status
    _f BYPASS cat /data/vendor/audiohal/oxyfx_bypass
    _f HLOG tail -n 12 /data/vendor/audiohal/oxyfx_hook.log
    _f VND_C grep -c oxyfx /proc/1/root/vendor/etc/audio_effects_config.xml
    _f ODM_C grep -c oxyfx /proc/1/root/odm/etc/audio_effects_config.xml
    _f ODM_X grep -c oxyfx /proc/1/root/odm/etc/audio_effects.xml
    _f FW_V grep -c oxyfx /proc/1/root/vendor/etc/audio_effects.xml
    _f FW_S grep -c oxyfx /proc/1/root/system/etc/audio_effects.xml
    _f CFG_N printf '%s' "$_cfg_n"
    _f CFG_HITS printf '%s' "$_cfg_hits"
    _f CFG_FOUND cat "$MODDIR/work/aidl_cfgs.list"
    _f PROBE cat "$MODDIR/work/probe.log"
    _f V4A ls /proc/1/root/vendor/lib64/soundfx/libv4a_aidl.so
    _f AF_L grep -c . /data/vendor/audiohal/oxyfx_hook.log
    _f AMNT grep -c ' /vendor/lib64/soundfx ' /proc/1/mountinfo
    _f ACTLOG tail -n 20 "$MODDIR/work/activate.log"
    _f STATE sh "$MODDIR/webroot/manage.sh" state
    _f RAWS sh "$0" raws
    _f IR ls -l /data/vendor/audiohal/oxyfx_raws_ir.wav
    printf '\034END\n'
    ;;
activate)
    # 临时 root 手动激活：进入 init 的全局挂载命名空间后复用开机脚本逻辑。
    MODDIR=${MODDIR:-/data/adb/modules/oxyfx}
    _self="$0"
    case "$_self" in
        /*) ;;
        *) _self="$(pwd)/$_self" ;;
    esac
    _self_ns=$(readlink /proc/self/ns/mnt 2>/dev/null)
    _init_ns=$(readlink /proc/1/ns/mnt 2>/dev/null)
    if [ -z "$_self_ns" ] || [ -z "$_init_ns" ]; then
        echo "激活失败：无法读取挂载命名空间（self=${_self_ns:-?} init=${_init_ns:-?}）"
        exit 1
    fi
    if [ "$_self_ns" != "$_init_ns" ]; then
        if [ "${OXYFX_ACTIVATE_NS:-0}" = "1" ]; then
            echo "激活失败：nsenter 进入后仍不在 init 全局挂载命名空间"
            exit 1
        fi
        if [ ! -x /system/bin/nsenter ]; then
            echo "激活失败：nsenter 不存在（/system/bin/nsenter）"
            exit 1
        fi
        _out=$(OXYFX_ACTIVATE_NS=1 /system/bin/nsenter -t 1 -m -- /system/bin/sh "$_self" activate 2>&1)
        _rc=$?
        [ -n "$_out" ] && printf '%s\n' "$_out"
        case "$_out" in
            *"激活成功"*|*"激活失败："*) exit "$_rc" ;;
        esac
        echo "激活失败：nsenter 进入全局挂载命名空间失败（rc=$_rc）"
        exit 1
    fi

    WORK="$MODDIR/work"
    mkdir -p "$WORK" 2>/dev/null
    LOG="$WORK/activate.log"
    if ! ( : > "$LOG" ) 2>/dev/null; then
        echo "激活失败：无法写入激活日志 $LOG"
        exit 1
    fi
    OXYFX_LOG="$LOG"
    export OXYFX_LOG
    _act_ts=$(date '+%F %T' 2>/dev/null)
    _ps_rc=0
    sh "$MODDIR/post-fs-data.sh" >> "$LOG" 2>&1 || _ps_rc=$?
    # 开机脚本会截断自己的日志文件，这里把手动激活标记写到最前面。
    if { printf 'manual activate at %s\n' "$_act_ts"; cat "$LOG" 2>/dev/null; } > "$LOG.marker" 2>/dev/null && mv -f "$LOG.marker" "$LOG" 2>/dev/null; then
        :
    else
        printf 'manual activate at %s\n' "$_act_ts" >> "$LOG" 2>/dev/null
    fi

    _is_qti=0
    for _qf in /vendor/lib64/hw/libaudiocorehal.qti.so /vendor/lib64/libaudiocorehal.qti.so /vendor/bin/hw/audiohalservice.qti /vendor/bin/hw/android.hardware.audio.service-aidl.qti; do
        [ -f "$_qf" ] && _is_qti=1 && break
    done
    if [ "$_is_qti" != "1" ]; then
        if find /vendor/lib64 /vendor/bin/hw -maxdepth 3 -type f -name '*audiocorehal*qti*.so' 2>/dev/null | grep -q .; then _is_qti=1; fi
    fi
    if [ -e /vendor/bin/hw/android.hardware.audio.service-aidl.mediatek ] && [ ! -f /vendor/lib64/hw/libaudiocorehal.qti.so ] && [ ! -f /vendor/lib64/libaudiocorehal.qti.so ]; then
        _is_qti=0
    fi
    if [ "$_is_qti" = "1" ]; then
        _fx_lib=/proc/1/root/vendor/lib64/soundfx/libmyfx_qti.so
        _xml_list="/proc/1/root/vendor/etc/audio/vendor_audio_interfaces.xml /proc/1/root/odm/etc/audio/vendor_audio_interfaces.xml /proc/1/root/vendor/etc/vendor_audio_interfaces.xml"
        _xml_pat='oxyfx_qti'
    else
        _fx_lib=/proc/1/root/vendor/lib64/soundfx/libmyfx_aidl.so
        _xml_list=$(_aidl_cfg_paths /proc/1/root)
        _xml_pat='oxyfx_aidl'
    fi
    _fx_mnt=0
    grep -q ' /vendor/lib64/soundfx ' /proc/1/mountinfo 2>/dev/null && _fx_mnt=1
    _fx_lib_ok=0
    [ -f "$_fx_lib" ] && _fx_lib_ok=1
    _xml_ok=0
    _xml_hit=""
    for _f in $_xml_list; do
        if [ -f "$_f" ] && grep -q "$_xml_pat" "$_f" 2>/dev/null; then
            _xml_ok=1
            _xml_hit="$_f"
            break
        fi
    done
    {
        echo "verify: platform=$([ "$_is_qti" = "1" ] && echo qti || echo mtk) self_ns=$_self_ns init_ns=$_init_ns"
        echo "verify: soundfx_mountinfo=$_fx_mnt module_lib_visible=$_fx_lib_ok xml_has_oxyfx=$_xml_ok${_xml_hit:+ xml=$_xml_hit}"
    } >> "$LOG" 2>/dev/null

    _fail=""
    if [ "$_ps_rc" -ne 0 ]; then
        _fail="post-fs-data.sh 执行失败（rc=$_ps_rc）"
    elif [ "$_fx_mnt" != "1" ] || [ "$_fx_lib_ok" != "1" ]; then
        _fail="挂载失败：/vendor/lib64/soundfx 未挂载或模块库在全局命名空间不可见"
    elif [ "$_xml_ok" != "1" ]; then
        _fail="配置补丁失败：/proc/1/root 下的音频配置未包含 oxyfx"
    fi
    if [ -n "$_fail" ]; then
        echo "激活失败：$_fail"
        echo "---- activate.log 尾部 ----"
        tail -n 25 "$LOG" 2>/dev/null
        exit 1
    fi

    _sp_out=$(setprop sys.audio.restart.hal 1 2>&1)
    _sp_rc=$?
    [ -n "$_sp_out" ] && echo "setprop: $_sp_out" >> "$LOG" 2>/dev/null
    if [ "$_sp_rc" -ne 0 ]; then
        echo "激活失败：音频服务未起来（设置 sys.audio.restart.hal 失败，rc=$_sp_rc）"
        echo "---- activate.log 尾部 ----"
        tail -n 25 "$LOG" 2>/dev/null
        exit 1
    fi
    sleep 2
    _svc=""; _svc_key=""
    for _k in init.svc.vendor.audio-hal-aidl init.svc.vendor.audio-hal init.svc.audio-hal-aidl init.svc.audio-hal; do
        _v=$(getprop "$_k" 2>/dev/null | tr -d '\r\n')
        if [ "$_v" = "running" ]; then _svc="$_v"; _svc_key="$_k"; break; fi
        if [ -z "$_svc" ] && [ -n "$_v" ]; then _svc="$_v"; _svc_key="$_k"; fi
    done
    echo "hal_service: ${_svc_key:-unknown}=${_svc:-empty}" >> "$LOG" 2>/dev/null
    if [ "$_svc" != "running" ]; then
        echo "激活失败：音频服务未起来（${_svc_key:-audio-hal}=${_svc:-空}）"
        echo "---- activate.log 尾部 ----"
        tail -n 25 "$LOG" 2>/dev/null
        exit 1
    fi
    _hst=$(cat /data/vendor/audiohal/oxyfx_hook_status 2>/dev/null)
    if echo "$_hst" | grep -q 'hook=1' && echo "$_hst" | grep -q 'installed=1'; then
        echo "实际接入：Hook 已安装（播放音频后查看实时处理帧数）"
    else
        echo "实际接入：Hook 尚未完成加载，请播放音频后刷新页面；若持续为 0 请查看诊断日志"
    fi
    echo "激活成功：全局挂载与配置已生效，音频服务已重新加载（running）。"
    echo "---- activate.log 尾部 ----"
    tail -n 25 "$LOG" 2>/dev/null
    exit 0
    ;;
status)
    echo "== preset.conf ==";  cat "$MODDIR/preset.conf" 2>/dev/null
    echo "== active file ==";  cat "$DST" 2>/dev/null
    echo "== raws.conf ==";     cat "$MODDIR/raws.conf" 2>/dev/null || echo "$RAWS_DEFAULT"
    echo "== raws active ==";   cat /data/vendor/audiohal/oxyfx_raws 2>/dev/null
    echo "== namespace / global mount (init) =="
    echo "self_mnt_ns=$(readlink /proc/self/ns/mnt 2>/dev/null)"
    echo "init_mnt_ns=$(readlink /proc/1/ns/mnt 2>/dev/null)"
    _st_mnt=0
    if grep -q ' /vendor/lib64/soundfx ' /proc/1/mountinfo 2>/dev/null; then
        echo "soundfx mount (init): mounted"
        _st_mnt=1
    else
        echo "soundfx mount (init): NOT mounted"
    fi
    _st_xml=0
    for _xf in $(_aidl_cfg_paths /proc/1/root); do
        if [ -f "$_xf" ] && grep -q oxyfx_aidl "$_xf" 2>/dev/null; then _st_xml=1; break; fi
    done
    if [ "$_st_mnt" = "1" ] && [ "$_st_xml" = "1" ]; then
        echo "activation: MOUNTED_CONFIG_READY (init_mount=1 init_xml=1; actual_processing见下)"
    else
        echo "activation: INACTIVE (init_mount=$_st_mnt init_xml=$_st_xml)"
    fi
    echo "== libs (init root) =="
    ls -lZ /proc/1/root/vendor/lib64/soundfx/libmyfx_aidl.so 2>&1 | sed 's/^ls:.*/NOT visible/'
    echo "== discovered aidl configs =="
    if [ -s "$MODDIR/work/aidl_cfgs.list" ]; then cat "$MODDIR/work/aidl_cfgs.list"; else echo "(none)"; fi
    echo "== aidl config binding (init root) =="
    for f in $(_aidl_cfg_paths /proc/1/root); do
        [ -f "$f" ] || continue
        if grep -q 'oxyfx_aidl' "$f" 2>/dev/null; then
            echo "--- $f (PATCHED)"; grep -n 'oxyfx_aidl' "$f" 2>/dev/null | head -5
        else
            echo "--- $f (no oxyfx)"
        fi
    done
    echo "== framework config binding (must be empty) =="
    for f in /proc/1/root/odm/etc/audio_effects.xml /proc/1/root/odm/etc/audio/audio_effects.xml /proc/1/root/vendor/etc/audio_effects.xml /proc/1/root/system/etc/audio_effects.xml; do
        [ -f "$f" ] || continue
        echo "--- $f"; grep -n 'oxyfx' "$f" 2>/dev/null
    done
    echo "== boot.log ==";      cat "$MODDIR/work/boot.log" 2>/dev/null
    echo "== activate.log tail =="
    tail -n 20 "$MODDIR/work/activate.log" 2>/dev/null || echo "(no activate.log)"
    echo "== hook status =="
    _hst=$(cat /data/vendor/audiohal/oxyfx_hook_status 2>/dev/null)
    [ -n "$_hst" ] && echo "$_hst" || echo "(no status yet)"
    case "$_hst" in
        *"hook=1"*"installed=1"*"buffers=0 "*) echo "actual_processing: HOOK_READY_NO_AUDIO_YET" ;;
        *"hook=1"*"installed=1"*) echo "actual_processing: PROCESSING_OR_ACTIVE" ;;
        *) echo "actual_processing: NOT_LOADED" ;;
    esac
    echo "== hook log tail =="
    tail -n 20 /data/vendor/audiohal/oxyfx_hook.log 2>/dev/null || echo "(no hook log)"
    echo "== runtime probe =="
    cat "$MODDIR/work/probe.log" 2>/dev/null || echo "(no probe.log)"
    ;;
set)
    v="$2"
    [ -z "$v" ] && { echo "usage: $0 set <id|index>"; exit 1; }
    found=0
    case "$v" in
    qq:*)
        tok=${v#qq:}
        if [ -f "$QQIDX" ] && awk -F '\t' -v t="$tok" '$1==t{ok=1} END{exit !ok}' "$QQIDX"; then found=1; fi
        ;;
    fq:*)
        for id in $FQIDS; do
            if [ "$v" = "$id" ]; then found=1; break; fi
        done
        ;;
    *)
        i=0
        for id in $IDS; do
            if [ "$v" = "$id" ] || [ "$v" = "$i" ]; then found=1; v="$id"; break; fi
            i=$((i+1))
        done
        ;;
    esac
    [ "$found" = "1" ] || { echo "unknown preset: $2"; exit 1; }
    grep -v '^[[:space:]]*#' "$MODDIR/preset.conf" 2>/dev/null | grep -v '^[[:space:]]*$' >/dev/null
    { echo "# written by oxyfx.sh"; echo "$v"; } > "$MODDIR/preset.conf"
    if [ -f "$DST" ]; then
        # existing file already has owner/mode/context set at boot; just
        # overwrite in place (preserves label mtk_audiohal_data_file)
        printf '%s\n' "$v" > "$DST"
    else
        printf '%s\n' "$v" > "$DST"
        chmod 0666 "$DST"
        chown system:audio "$DST" 2>/dev/null || true
        chcon u:object_r:mtk_audiohal_data_file:s0 "$DST" 2>/dev/null
    fi
    # HAL hook polls this file and hot-applies it, so no audioserver restart
    # (and no audio cut) is needed.
    echo "preset -> $v (hot reload)"
    ;;
gettune)
    tok="$2"
    TUNEMAP="$MODDIR/tune.conf"
    if [ -z "$tok" ] || [ ! -f "$TUNEMAP" ]; then echo "-"; exit 0; fi
    awk -F '|' -v t="$tok" '$1 == t { print $2; found=1; exit } END { if (!found) print "-" }' "$TUNEMAP"
    ;;
settune)
    tok="$2"; cfg="$3"
    [ -z "$tok" ] || [ -z "$cfg" ] && { echo "usage: $0 settune <token> <cfg|->"; exit 1; }
    case "$tok" in
    qq:*|fq:*|p:*) ;;
    *) echo "invalid tune token"; exit 1 ;;
    esac
    case "$tok" in
    *[!A-Za-z0-9_:]*) echo "invalid tune token"; exit 1 ;;
    esac
    [ "$cfg" = "-" ] && cfg=""
    if [ -n "$cfg" ]; then
        case "$cfg" in
        Q,*|D,*) ;;
        *) echo "invalid tune config"; exit 1 ;;
        esac
        case "$cfg" in
        *[!A-Za-z0-9_,.:=+-]*) echo "invalid tune config"; exit 1 ;;
        esac
        [ ${#cfg} -lt 1200 ] || { echo "invalid tune config"; exit 1; }
    fi
    TUNEMAP="$MODDIR/tune.conf"
    TUNEDST=/data/vendor/audiohal/oxyfx_tune
    mkdir -p "$MODDIR" /data/vendor/audiohal 2>/dev/null
    if [ -f "$TUNEMAP" ]; then
        awk -F '|' -v t="$tok" '$1 != t' "$TUNEMAP" > "$TUNEMAP.tmp" 2>/dev/null || : > "$TUNEMAP.tmp"
    else
        : > "$TUNEMAP.tmp"
    fi
    if [ -n "$cfg" ]; then
        printf '%s|%s\n' "$tok" "$cfg" >> "$TUNEMAP.tmp"
    fi
    mv -f "$TUNEMAP.tmp" "$TUNEMAP" || { echo "tune -> failed"; exit 1; }
    if [ -f "$TUNEDST" ]; then
        cp -f "$TUNEMAP" "$TUNEDST" || { echo "tune -> failed"; exit 1; }
    else
        cp -f "$TUNEMAP" "$TUNEDST" || { echo "tune -> failed"; exit 1; }
        chmod 0666 "$TUNEDST" 2>/dev/null
        chown system:audio "$TUNEDST" 2>/dev/null || true
        chcon u:object_r:mtk_audiohal_data_file:s0 "$TUNEDST" 2>/dev/null
    fi
    chmod 0666 "$TUNEDST" 2>/dev/null
    chown system:audio "$TUNEDST" 2>/dev/null || true
    # applying a tune is also the normal hot-switch of the same token
    ptok="$tok"
    case "$tok" in p:*) ptok="${tok#p:}" ;; esac
    { echo "# written by oxyfx.sh"; echo "$ptok"; } > "$MODDIR/preset.conf"
    if [ -f "$DST" ]; then
        if ! printf '%s\n' "$ptok" > "$DST"; then echo "preset -> failed"; exit 1; fi
    else
        if ! printf '%s\n' "$ptok" > "$DST"; then echo "preset -> failed"; exit 1; fi
        chmod 0666 "$DST"
        chown system:audio "$DST" 2>/dev/null || true
        chcon u:object_r:mtk_audiohal_data_file:s0 "$DST" 2>/dev/null
    fi
    echo "tune -> saved"
    echo "preset -> $ptok (hot reload)"
    ;;
raws)
    RAWSDST=/data/vendor/audiohal/oxyfx_raws
    case "$2" in
    "")
        if [ -f "$RAWSDST" ]; then
            cat "$RAWSDST"
        elif [ -f "$MODDIR/raws.conf" ]; then
            cat "$MODDIR/raws.conf"
        else
            echo "$RAWS_DEFAULT"
        fi
        ;;
    OXYRAWS1,*)
        printf '%s\n' "$2" > "$MODDIR/raws.conf"
        if [ -f "$RAWSDST" ]; then
            printf '%s\n' "$2" > "$RAWSDST"
        else
            mkdir -p /data/vendor/audiohal 2>/dev/null
            printf '%s\n' "$2" > "$RAWSDST"
            chmod 0666 "$RAWSDST" 2>/dev/null
            chown system:audio "$RAWSDST" 2>/dev/null || true
            chcon u:object_r:mtk_audiohal_data_file:s0 "$RAWSDST" 2>/dev/null
        fi
        echo "raws -> saved"
        ;;
    *)
        echo "invalid raws config"
        exit 1
        ;;
    esac
    ;;
rawir)
    # Impulse response WAV for the FFT convolver. Chunked base64 upload avoids
    # any shell redirection / quoting in the SukiSU WebUI exec bridge.
    RAWIRDST=/data/vendor/audiohal/oxyfx_raws_ir.wav
    RAWTMP="$MODDIR/work/rawir.b64"
    mkdir -p "$MODDIR/work" /data/vendor/audiohal 2>/dev/null
    case "$2" in
    reset)
        : > "$RAWTMP"
        echo "OK ir reset"
        ;;
    append)
        case "$3" in
            ''|*[!A-Za-z0-9+/=]*) echo "ERR bad base64"; exit 1 ;;
        esac
        printf '%s' "$3" >> "$RAWTMP"
        wc -c < "$RAWTMP" | tr -d ' '
        ;;
    done)
        if [ ! -s "$RAWTMP" ] || ! base64 -d "$RAWTMP" > "$RAWIRDST.tmp" 2>/dev/null; then
            rm -f "$RAWIRDST.tmp"; echo "ERR decode"; exit 1
        fi
        mv -f "$RAWIRDST.tmp" "$RAWIRDST"
        cp -f "$RAWIRDST" "$MODDIR/raws_ir.wav" 2>/dev/null
        chmod 0666 "$RAWIRDST" 2>/dev/null; chown system:audio "$RAWIRDST" 2>/dev/null || true
        chcon u:object_r:mtk_audiohal_data_file:s0 "$RAWIRDST" 2>/dev/null || true
        rm -f "$RAWTMP"
        echo "OK ir $(wc -c < "$RAWIRDST" | tr -d ' ')"
        ;;
    from)
        [ -f "$3" ] || { echo "ERR file not found"; exit 1; }
        cp -f "$3" "$RAWIRDST" 2>/dev/null || { echo "ERR copy"; exit 1; }
        cp -f "$RAWIRDST" "$MODDIR/raws_ir.wav" 2>/dev/null
        chmod 0666 "$RAWIRDST" 2>/dev/null; chown system:audio "$RAWIRDST" 2>/dev/null || true
        chcon u:object_r:mtk_audiohal_data_file:s0 "$RAWIRDST" 2>/dev/null || true
        echo "OK ir $(wc -c < "$RAWIRDST" | tr -d ' ')"
        ;;
    clear)
        rm -f "$RAWIRDST" "$MODDIR/raws_ir.wav" "$RAWTMP"
        echo "OK ir 0"
        ;;
    *)
        echo "ERR usage: rawir reset|append <b64>|done|from <path>|clear"
        exit 1
        ;;
    esac
    ;;
bypass)
    case "$2" in
    on)
        printf '1\n' > /data/vendor/audiohal/oxyfx_bypass
        chmod 0666 /data/vendor/audiohal/oxyfx_bypass 2>/dev/null
        chown system:audio /data/vendor/audiohal/oxyfx_bypass 2>/dev/null
        chcon u:object_r:mtk_audiohal_data_file:s0 /data/vendor/audiohal/oxyfx_bypass 2>/dev/null
        echo "bypass ON (原声透传，音效不参与)"
        ;;
    off)
        rm -f /data/vendor/audiohal/oxyfx_bypass
        echo "bypass OFF (音效恢复处理)"
        ;;
    *)
        [ -f /data/vendor/audiohal/oxyfx_bypass ] && echo "bypass ON" || echo "bypass OFF"
        ;;
    esac
    ;;
*)
    echo "usage: $0 {list|list-qq|list-fq|status|activate|set <id|index|qq:token|fq:id>|settune <token> <cfg|->|raws [OXYRAWS1,...]|bypass on|off}"
    ;;
esac