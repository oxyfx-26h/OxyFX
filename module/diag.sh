#!/system/bin/sh
# OxyFX 统一只读诊断脚本（MTK 天玑 / QTI 骁龙通用）
# 只读取系统与模块信息并输出；WebUI 提交反馈时也会调用本脚本。
# SPDX-License-Identifier: Apache-2.0
#
# 用法：
#   su -c 'sh /data/adb/modules/oxyfx/diag.sh'           整份输出到 stdout
#   sh diag.sh /path/xxx.txt                              整份输出写入该文件（WebUI 反馈用）
#   sh diag.sh --chunk=N                                  只输出反馈文件第 N 块（20 行，换行用 \035 连成单行）
#
# WebUI 反馈为什么要落盘再分块读：KSU/SukiSU 的 JS exec 桥在多行 stdout 时只保留
# 最后一行，直接 sh diag.sh 只会拿回末尾的 "== diag done =="；改成 diag.sh 自己写
# 文件，再按 20 行一块、单行化读回，WebUI 拼接还原换行。
MOD=${OXYFX_MODDIR:-/data/adb/modules/oxyfx}
DIAG_FILE="$MOD/work/feedback_diag.txt"
case "${1:-}" in
    --chunk=*)
        _cn=${1#--chunk=}
        _clo=$(( _cn * 20 + 1 ))
        _chi=$(( _clo + 19 ))
        sed -n "${_clo},${_chi}p" "$DIAG_FILE" 2>/dev/null | tr '\n' '\035'
        exit 0
        ;;
    /?*.txt|/?*.log)
        DIAG_FILE="$1"
        mkdir -p "${DIAG_FILE%/*}" 2>/dev/null
        exec > "$DIAG_FILE" 2>&1
        ;;
    *)
        exec 2>&1
        ;;
esac
ADIR=/data/vendor/audiohal
PLAT=unknown
if [ -f /vendor/lib64/hw/libaudiocorehal.qti.so ] || [ -f /vendor/lib64/libaudiocorehal.qti.so ] || [ -f /vendor/bin/hw/audiohalservice.qti ] || [ -f /vendor/bin/hw/android.hardware.audio.service-aidl.qti ]; then
    PLAT=qti
elif find /vendor/lib64 /vendor/bin/hw -maxdepth 3 -type f -name '*audiocorehal*qti*.so' 2>/dev/null | grep -q .; then
    PLAT=qti
elif [ -f /vendor/bin/hw/android.hardware.audio.service-aidl.mediatek ] || [ -f /proc/1/root/vendor/lib64/soundfx/libmyfx_aidl.so ]; then
    PLAT=mtk
elif [ -f /proc/1/root/vendor/lib64/soundfx/libmyfx_qti.so ]; then
    PLAT=qti
fi

tmo() {
    _tmo_s="$1"; shift
    if command -v timeout >/dev/null 2>&1; then
        timeout "$_tmo_s" "$@"
    else
        "$@"
    fi
}

echo "===== OxyFX FULL DIAG ====="
echo "time=$(date '+%F %T %z' 2>/dev/null)"
echo "platform=$PLAT"
echo "root=$(id 2>&1)"
echo "module_dir=$MOD"
echo "module_version=$(grep '^version=' "$MOD/module.prop" 2>/dev/null | cut -d= -f2)"
echo "module_vcode=$(grep '^versionCode=' "$MOD/module.prop" 2>/dev/null | cut -d= -f2)"
echo ""

echo "== 0. Runtime probe =="
echo "-- work/probe.log --"
cat "$MOD/work/probe.log" 2>/dev/null || echo "(no probe.log)"
echo "-- discovered manifests --"
for _mf in "$MOD/work/aidl_cfgs.list" "$MOD/work/qti_ifaces.list"; do
    echo "--- $_mf ---"
    cat "$_mf" 2>/dev/null || echo "(none)"
done
echo "-- platform libs --"
for _pl in /system/lib64/android.hardware.audio.effect-V3-ndk.so /system_ext/lib64/android.hardware.audio.effect-V3-ndk.so /vendor/lib64/android.hardware.audio.effect-V3-ndk.so /odm/lib64/android.hardware.audio.effect-V3-ndk.so /product/lib64/android.hardware.audio.effect-V3-ndk.so; do
    [ -f "$_pl" ] && echo "platform_lib=$_pl sha256=$(sha256sum "$_pl" 2>/dev/null | awk '{print $1}')"
done
echo "-- HAL fingerprints --"
for _hf in /vendor/lib64/hw/libaudiocorehal.qti.so /vendor/lib64/libaudiocorehal.qti.so /vendor/bin/hw/audiohalservice.qti /vendor/bin/hw/android.hardware.audio.service-aidl.mediatek /vendor/bin/hw/android.hardware.audio.service-aidl.qti /vendor/lib64/hw/android.hardware.audio.effect.aidl-impl-mediatek.so; do
    [ -e "$_hf" ] && echo "hal_file=$_hf sha256=$(sha256sum "$_hf" 2>/dev/null | awk '{print $1}')"
done
echo "-- other audio modules --"
for _md in /data/adb/modules/* /adb/modules/*; do
    [ -d "$_md" ] || continue
    _bn=${_md##*/}
    case "$_bn" in
        oxyfx) ;;
        *ViPER*|*viper*|*v4a*|*V4A*) echo "conflict_module=$_bn" ;;
    esac
done
echo ""

echo "== 1. Device =="
for p in ro.product.model ro.product.brand ro.product.device ro.product.name ro.board.platform ro.boot.hardware ro.boot.hardware.platform ro.product.cpu.abi ro.product.cpu.abilist ro.build.version.release ro.build.version.sdk ro.build.display.id ro.build.version.incremental ro.build.fingerprint ro.build.version.security_patch ro.build.date ro.build.version.oplusrom ro.build.version.opporom ro.build.version.realmeui ro.build.version.rom ro.build.version.oneui ro.vendor.api_level; do
    v=$(getprop "$p" 2>/dev/null)
    [ -n "$v" ] && echo "$p=$v"
done
echo "uname=$(uname -a 2>&1)"
echo "selinux=$(getenforce 2>/dev/null || echo unknown)"
echo "kernel_cmdline=$(cat /proc/cmdline 2>/dev/null)"
echo "uptime=$(cat /proc/uptime 2>/dev/null)"
echo ""

echo "== 2. Root manager =="
ps -A 2>/dev/null | grep -iE 'ksu|kernelsu|sukisu|magisk|apatch|kpatch' | grep -v grep
ls -ldZ /data/adb/ksu /data/adb/magisk /data/adb/ap /data/adb/modules /data/adb/modules_update 2>/dev/null
getprop 2>/dev/null | grep -iE 'ksu|kernelsu|sukisu|magisk' | head -40
echo ""

echo "== 3. Module files =="
ls -laZ "$MOD" 2>&1 | head -80
echo "-- module.prop --"
cat "$MOD/module.prop" 2>/dev/null
echo "-- preset.conf --"
cat "$MOD/preset.conf" 2>/dev/null
echo "-- tune.conf --"
cat "$MOD/tune.conf" 2>/dev/null
echo "-- disable / update dirs --"
ls -ld "$MOD/disable" /data/adb/modules_update/oxyfx 2>/dev/null
echo "-- module soundfx dir --"
ls -laZ "$MOD/system/vendor/lib64/soundfx" 2>&1 | head -60
echo "-- module qq count/index --"
ls "$MOD/system/vendor/lib64/soundfx/qq" 2>/dev/null | wc -l
head -n 5 "$MOD/system/vendor/lib64/soundfx/qq/index.tsv" 2>/dev/null
echo "-- module webroot --"
ls -lZ "$MOD/webroot" 2>&1 | head -60
echo "-- module key hashes --"
sha256sum "$MOD/system/vendor/lib64/soundfx/"*.so "$MOD/webroot/index.html" "$MOD/webroot/fqtomato.js" "$MOD/webroot/tune.js" "$MOD/oxyfx.sh" "$MOD/post-fs-data.sh" "$MOD/diag.sh" "$MOD/update.sh" 2>/dev/null
echo "-- module work dir --"
ls -laZ "$MOD/work" 2>&1 | head -80
echo ""

echo "== 4. Libraries =="
for f in /vendor/lib64/soundfx/libmyfx_aidl.so /vendor/lib64/soundfx/libmyfx_qti.so /vendor/lib64/soundfx/libSuperSound3.so /proc/1/root/vendor/lib64/soundfx/libmyfx_aidl.so /proc/1/root/vendor/lib64/soundfx/libmyfx_qti.so /proc/1/root/vendor/lib64/soundfx/libSuperSound3.so; do
    ls -lZ "$f" 2>/dev/null
    [ -f "$f" ] && sha256sum "$f" 2>/dev/null
done
for f in /vendor/lib64/soundfx/libmyfx_aidl.so /vendor/lib64/soundfx/libmyfx_qti.so; do
    [ -f "$f" ] || continue
    echo "-- ELF $f --"
    if command -v readelf >/dev/null 2>&1; then
        tmo 3 readelf -d "$f" 2>/dev/null | grep -E 'NEEDED|SONAME|RPATH|RUNPATH' | head -30
    elif command -v objdump >/dev/null 2>&1; then
        tmo 3 objdump -p "$f" 2>/dev/null | grep -E 'NEEDED|SONAME|RPATH|RUNPATH' | head -30
    else
        echo "readelf/objdump not available"
    fi
done
echo "-- /vendor/lib64/soundfx files --"
ls /vendor/lib64/soundfx 2>/dev/null | wc -l
ls -laZ /vendor/lib64/soundfx 2>/dev/null | grep -iE 'myfx|SuperSound|qq' | head -40
echo ""

echo "== 5. Mounts / namespaces =="
echo "self_mnt_ns=$(readlink /proc/self/ns/mnt 2>/dev/null)"
echo "init_mnt_ns=$(readlink /proc/1/ns/mnt 2>/dev/null)"
echo "-- init mountinfo --"
grep -E ' /vendor/lib64/soundfx |vendor_audio_interfaces|audio_effects_config|audio_effects\.xml' /proc/1/mountinfo 2>/dev/null
echo "-- self mountinfo --"
grep -E ' /vendor/lib64/soundfx |vendor_audio_interfaces|audio_effects_config|audio_effects\.xml' /proc/self/mountinfo 2>/dev/null
echo "-- mount --"
mount 2>/dev/null | grep -E 'soundfx|vendor_audio_interfaces|audio_effects'
echo ""

echo "== 6. Audio XML config files =="
CFG_CANDIDATES="/vendor/etc/audio/vendor_audio_interfaces.xml /odm/etc/audio/vendor_audio_interfaces.xml /vendor/etc/vendor_audio_interfaces.xml /odm/etc/vendor_audio_interfaces.xml /vendor/etc/audio_effects_config.xml /odm/etc/audio_effects_config.xml /odm/etc/audio/audio_effects_config.xml /vendor/etc/audio/audio_effects_config.xml /my_product/etc/audio_effects_config.xml /my_heytap/etc/audio_effects_config.xml /system_ext/etc/audio_effects_config.xml /product/etc/audio_effects_config.xml /system/etc/audio_effects_config.xml /vendor/etc/audio_effects.xml /system/etc/audio_effects.xml"
for _mf in "$MOD/work/aidl_cfgs.list" "$MOD/work/qti_ifaces.list"; do
    [ -s "$_mf" ] && CFG_CANDIDATES="$CFG_CANDIDATES $(tr '\n' ' ' < "$_mf" 2>/dev/null)"
done
DISC=$(tmo 8 find /odm/etc /vendor/etc /my_product/etc /my_heytap/etc /system_ext/etc /product/etc /system/etc -maxdepth 5 \( -type f -o -type l \) \( -name 'audio_effects_config.xml' -o -name 'vendor_audio_interfaces.xml' \) 2>/dev/null)
echo "-- discovered audio configs --"
[ -n "$DISC" ] && printf '%s\n' "$DISC"
[ -n "$DISC" ] && CFG_CANDIDATES="$CFG_CANDIDATES $DISC"
echo "-- audio related dir listing --"
for d in /vendor/etc/audio /odm/etc/audio /vendor/etc /odm/etc /my_product/etc /vendor/etc/vintf; do
    [ -d "$d" ] || continue
    echo "--- $d ---"
    ls -laZ "$d" 2>/dev/null | grep -iE 'audio|interface|myfx|effect|xml' | head -80
done
SEEN=""
for f in $CFG_CANDIDATES; do
    case " $SEEN " in *" $f "*) continue;; esac
    SEEN="$SEEN $f"
    echo "--- $f ---"
    ls -lZ "$f" 2>/dev/null
    [ -f "$f" ] || continue
    echo "size=$(wc -c < "$f" 2>/dev/null) sha=$(sha256sum "$f" 2>/dev/null | awk '{print $1}')"
    echo "oxyfx_hits=$(grep -c -E 'oxyfx|libmyfx' "$f" 2>/dev/null)"
    grep -n -C 1 -E 'oxyfx|libmyfx' "$f" 2>/dev/null | head -40
    echo "stale_apply=$(grep -c 'apply effect="preset_reverb"' "$f" 2>/dev/null)"
    case "$f" in
        *vendor_audio_interfaces.xml)
            echo "library_count=$(grep -c '<library' "$f" 2>/dev/null)"
            echo "--- xml content ---"
            head -n 240 "$f" 2>/dev/null
            ;;
        *audio_effects_config.xml)
            echo "library_count=$(grep -c '<library' "$f" 2>/dev/null)"
            echo "--- xml content (max 48KB) ---"
            head -c 48000 "$f" 2>/dev/null
            echo
            ;;
    esac
done
echo ""

echo "== 7. Audio HAL processes =="
ps -A 2>/dev/null | grep -iE 'audio|sound|effect|qti' | grep -v grep
PIDS=""
for n in audiohalservice.qti audiohalservice android.hardware.audio.service-aidl.qti android.hardware.audio.service-aidl android.hardware.audio.service-aidl.mediatek android.hardware.audio.service audioserver; do
    for p in $(pidof "$n" 2>/dev/null); do
        case " $PIDS " in *" $p "*) ;; *) PIDS="$PIDS $p";; esac
    done
done
echo "audio_pids=$PIDS"
for p in $PIDS; do
    echo "--- pid=$p ---"
    echo -n "cmdline="; tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null; echo
    echo -n "selinux="; cat /proc/$p/attr/current 2>/dev/null
    echo -n "uid="; grep '^Uid:' /proc/$p/status 2>/dev/null
    echo "mnt_ns=$(readlink /proc/$p/ns/mnt 2>/dev/null)"
    echo "-- maps myfx/core/audio --"
    grep -E 'libmyfx|libaudiocorehal|audiohalservice|libaudiohal|soundfx|vendor_audio_interfaces|audioserver' /proc/$p/maps 2>/dev/null | head -100
    echo "-- fd myfx/xml/audio --"
    ls -l /proc/$p/fd 2>/dev/null | grep -iE 'vendor_audio|audio_interfaces|audio_effects|myfx|audiohal' | head -80
    echo "-- process mountinfo --"
    grep -E 'soundfx|vendor_audio_interfaces|audio_effects' /proc/$p/mountinfo 2>/dev/null | head -40
    echo "-- process root view --"
    ls -lZ /proc/$p/root/vendor/lib64/soundfx/libmyfx_aidl.so /proc/$p/root/vendor/lib64/soundfx/libmyfx_qti.so /proc/$p/root/vendor/lib64/soundfx/libSuperSound3.so 2>/dev/null
    grep -n 'oxyfx' /proc/$p/root/vendor/etc/audio/vendor_audio_interfaces.xml /proc/$p/root/vendor/etc/audio_effects_config.xml 2>/dev/null | head -20
done
echo "-- HAL binaries / init --"
ls -lZ /vendor/bin/hw 2>/dev/null | grep -iE 'audio|qti' | head -60
ls -lZ /vendor/lib64/hw 2>/dev/null | grep -iE 'audio|qti|corehal' | head -60
ls -lZ /vendor/lib64 2>/dev/null | grep -iE 'libaudiocorehal|audio.*qti' | head -60
ls -lZ /vendor/etc/init 2>/dev/null | grep -iE 'audio' | head -40
grep -n -E 'service .*audio|interface aidl audio|interface aidl.*audio' /vendor/etc/init/*audio* 2>/dev/null | head -60
echo ""

echo "== 8. Audio HAL properties =="
getprop 2>/dev/null | grep -iE 'init\.svc.*(audio|sound)|vendor\.audio|ro\.vendor\.audio|audio.*hal|persist\.vendor\.audio' | head -160
echo ""

echo "== 9. OxyFX runtime logs =="
ls -laZ "$ADIR" 2>/dev/null
for f in "$ADIR/oxyfx_hook_status" "$ADIR/oxyfx_preset" "$ADIR/oxyfx_tune" "$ADIR/oxyfx_bypass" "$ADIR/oxyfx_raws" "$ADIR/oxyfx_raws_ir.wav" "$ADIR/oxyfx_hook.log" "$ADIR/oxyfx_aidl.log" "$MOD/work/boot.log" "$MOD/work/activate.log" "$MOD/work/aidl_cfgs.list" "$MOD/work/qti_ifaces.list" "$MOD/work/probe.log"; do
    echo "--- $f ---"
    ls -lZ "$f" 2>/dev/null
    [ -f "$f" ] || continue
    case "$f" in
        *hook.log|*aidl.log)
            echo "lines=$(wc -l < "$f" 2>/dev/null)"
            tail -n 400 "$f" 2>/dev/null
            ;;
        *boot.log)
            tail -n 300 "$f" 2>/dev/null
            ;;
        *audiohal/oxyfx_preset|*audiohal/oxyfx_tune|*audiohal/oxyfx_bypass|*audiohal/oxyfx_raws)
            head -c 12000 "$f" 2>/dev/null; echo
            ;;
        *)
            tail -n 160 "$f" 2>/dev/null
            ;;
    esac
done
echo "-- /data/adb/oxyfx --"
ls -laZ /data/adb/oxyfx 2>/dev/null | head -60
echo ""

echo "== 10. AudioFlinger =="
tmo 10 dumpsys media.audio_flinger 2>/dev/null | grep -iE 'oxyfx|preset_reverb|effect|Audio Session|Output thread|Track' | head -180
echo ""

echo "== 11. Logcat / dmesg =="
echo "-- OxyFX / audio / loader / avc --"
tmo 12 logcat -d -v time -t 15000 2>/dev/null | grep -iE 'oxyfx|vendor_audio_interfaces|libmyfx|libaudiocorehal|audiohalservice|audiohal|AHAL|EffectFactory|dlopen|cannot locate|can.t find|avc: denied|audio\.service|audioserver' | tail -n 900
echo "-- crash buffer --"
tmo 6 logcat -b crash -d -v time -t 800 2>/dev/null | tail -n 160
echo "-- crash / service --"
tmo 8 logcat -d -v time -t 8000 2>/dev/null | grep -iE 'Fatal signal|tombstone|DEBUG|crash|audio.*service.*(died|started|restart)|audio_hal|audioserver' | tail -n 260
echo "-- dmesg avc/audio --"
tmo 5 dmesg 2>/dev/null | grep -iE 'avc.*denied|oxyfx|audio.*(hal|qti|mtk)' | tail -n 220
echo ""

echo "== 12. Summary =="
echo "soundfx_mounted_init=$(grep -c ' /vendor/lib64/soundfx ' /proc/1/mountinfo 2>/dev/null)"
for f in /proc/1/root/vendor/etc/audio/vendor_audio_interfaces.xml /proc/1/root/odm/etc/audio/vendor_audio_interfaces.xml /proc/1/root/vendor/etc/vendor_audio_interfaces.xml /proc/1/root/vendor/etc/audio_effects_config.xml /proc/1/root/odm/etc/audio_effects_config.xml; do
    [ -f "$f" ] || continue
    echo "xml_oxyfx $(printf '%s' "$f" | sed 's#^/proc/1/root##')=$(grep -c -E 'oxyfx|libmyfx' "$f" 2>/dev/null)"
done
echo "hook_status=$(cat "$ADIR/oxyfx_hook_status" 2>/dev/null)"
_hst=$(cat "$ADIR/oxyfx_hook_status" 2>/dev/null)
case "$_hst" in
    *"hook=1"*"installed=1"*"buffers=0 "*) echo "actual_processing=HOOK_READY_NO_AUDIO_YET" ;;
    *"hook=1"*"installed=1"*) echo "actual_processing=PROCESSING_OR_ACTIVE" ;;
    *) echo "actual_processing=NOT_LOADED" ;;
esac
echo "hook_log_lines=$(wc -l < "$ADIR/oxyfx_hook.log" 2>/dev/null)"
echo "activate_last=$(tail -n 1 "$MOD/work/activate.log" 2>/dev/null)"
echo "boot_last=$(tail -n 1 "$MOD/work/boot.log" 2>/dev/null)"
echo "== diag done =="