#!/system/bin/sh
# OxyFX v1.5 post-fs-data:
#   1. write the preset config file
#   2. make our AIDL effect lib visible under /vendor/lib64/soundfx
#      (mirror dir + in-memory bind; nothing is written to /vendor or /odm)
#   3. patch the Android 16 AIDL config /odm/etc/audio_effects_config.xml
#      (add library + effect + live <postprocess><stream type="music">)
#      and bind-mount the patched copy over the original path.
# SPDX-License-Identifier: Apache-2.0

MODDIR=${0%/*}
# Snapshot /data/vendor/audiohal metadata once so uninstall can restore stock permissions.
mkdir -p /data/adb/oxyfx 2>/dev/null
_META=/data/adb/oxyfx/audiohal.meta
if [ ! -f "$_META" ]; then
    if [ -d /data/vendor/audiohal ]; then
        _u=$(stat -c %u /data/vendor/audiohal 2>/dev/null)
        _g=$(stat -c %g /data/vendor/audiohal 2>/dev/null)
        _m=$(stat -c %a /data/vendor/audiohal 2>/dev/null)
        _c=$(ls -Zd /data/vendor/audiohal 2>/dev/null | awk '{print $1}')
        if [ -n "$_u" ] && [ -n "$_g" ] && [ -n "$_m" ] && [ -n "$_c" ]; then
            printf 'EXISTED %s %s %s %s\n' "$_u" "$_g" "$_m" "$_c" > "$_META.tmp" 2>/dev/null && mv -f "$_META.tmp" "$_META" 2>/dev/null
        fi
    else
        printf 'CREATED\n' > "$_META" 2>/dev/null
    fi
fi
WORK="$MODDIR/work"
LOG="${OXYFX_LOG:-$WORK/boot.log}"
mkdir -p "$WORK"
: > "$LOG"
# keep WebUI runtime list in sync with the current effect index
[ -f "$MODDIR/system/vendor/lib64/soundfx/qq/index.tsv" ] && sh "$MODDIR/webroot/manage.sh" sync >/dev/null 2>&1
VER=$(grep '^version=' "$MODDIR/module.prop" 2>/dev/null | cut -d= -f2)
PROBE_LOG="$WORK/probe.log"
: > "$PROBE_LOG" 2>/dev/null
probe(){ echo "$*" >> "$PROBE_LOG" 2>/dev/null; }
probe "time=$(date '+%F %T %z' 2>/dev/null)"
probe "module=${VER:-?} platform=mtk"
probe "self_mnt_ns=$(readlink /proc/self/ns/mnt 2>/dev/null) init_mnt_ns=$(readlink /proc/1/ns/mnt 2>/dev/null)"
_found_plib=0
for _pl in /system/lib64/android.hardware.audio.effect-V3-ndk.so /system_ext/lib64/android.hardware.audio.effect-V3-ndk.so /vendor/lib64/android.hardware.audio.effect-V3-ndk.so /odm/lib64/android.hardware.audio.effect-V3-ndk.so /product/lib64/android.hardware.audio.effect-V3-ndk.so; do
    if [ -f "$_pl" ]; then
        probe "platform_lib=$_pl sha256=$(sha256sum "$_pl" 2>/dev/null | awk '{print $1}')"
        _found_plib=1
    fi
done
[ "$_found_plib" = "1" ] || probe "platform_lib=MISSING android.hardware.audio.effect-V3-ndk.so"
for _hf in /vendor/bin/hw/android.hardware.audio.service-aidl.mediatek /vendor/bin/hw/android.hardware.audio.service-aidl /vendor/bin/hw/android.hardware.audio.service /vendor/lib64/hw/android.hardware.audio.effect.aidl-impl-mediatek.so; do
    [ -e "$_hf" ] && probe "hal_file=$_hf sha256=$(sha256sum "$_hf" 2>/dev/null | awk '{print $1}')"
done
_conf=""
for _md in /data/adb/modules/* /adb/modules/*; do
    [ -d "$_md" ] || continue
    _bn=${_md##*/}
    case "$_bn" in
        oxyfx) ;;
        *ViPER*|*viper*|*v4a*|*V4A*) _conf="$_conf $_bn" ;;
    esac
done
probe "conflict_modules=${_conf:-none}"
echo "boot module version=${VER:-?}  at $(date '+%F %T')" >> "$LOG"
echo "aidl ABI: V3 (android.hardware.audio.effect-V3-ndk.so), platform lib: $(ls /system/lib64/android.hardware.audio.effect-V3-ndk.so 2>/dev/null || echo MISSING)" >> "$LOG"

UUID="7b3e9a12-4c1d-4f6e-9a2b-0c1d2e3f4a5b"
LIBNAME_AIDL=libmyfx_aidl.so
STAGE="$WORK/vendor_lib64_soundfx"

setctx() {
    _ctx=""
    if [ -n "$3" ] && [ -e "$3" ]; then
        _ctx=$(ls -Z "$3" 2>/dev/null | awk '{print $1}')
        case "$_ctx" in
            u:object_r:*:s0) ;;
            *) _ctx="" ;;
        esac
    fi
    [ -z "$_ctx" ] && _ctx="$2"
    chcon "$_ctx" "$1" 2>>"$LOG" || echo "chcon $_ctx $1 failed" >> "$LOG"
}

# ------------------------------------------------- audiohal shared dir
# The audio HAL service runs in SELinux domain mtk_hal_audio (confirmed by
# vendor_file_contexts:843 for android.hardware.audio.service-aidl.mediatek,
# and vendor_sepolicy.cil allows mtk_hal_audio rw/create on
# mtk_audiohal_data_file).  /data/vendor/audiohal is created by the HAL's own
# rc with that label, so it is the only shared dir the HAL can reliably
# read/write for preset, status and logs.
AUDIOHAL=/data/vendor/audiohal
i=0
while [ ! -d "$AUDIOHAL" ] && [ $i -lt 5 ]; do
    sleep 1
    i=$((i + 1))
done
if [ ! -d "$AUDIOHAL" ]; then
    mkdir -p "$AUDIOHAL" 2>>"$LOG"
    chmod 0771 "$AUDIOHAL" 2>/dev/null
    chown system:audio "$AUDIOHAL" 2>/dev/null
    chcon u:object_r:mtk_audiohal_data_file:s0 "$AUDIOHAL" 2>>"$LOG"
fi
echo "audiohal dir: $(ls -ldZ "$AUDIOHAL" 2>&1)" >> "$LOG"

# ---------------------------------------------------------------- preset
PKG="$MODDIR/preset.conf"
DST="$AUDIOHAL/oxyfx_preset"
PRESET=""
if [ -f "$PKG" ]; then
    PRESET=$(grep -v '^[[:space:]]*#' "$PKG" 2>/dev/null | grep -v '^[[:space:]]*$' | head -n 1 | tr -d ' \t\r')
fi
[ -z "$PRESET" ] && PRESET="qq:u8373"
if [ -d "$AUDIOHAL" ]; then
    printf '%s\n' "$PRESET" > "$DST"
    chmod 0666 "$DST"
    chown system:audio "$DST" 2>/dev/null || true
    chcon u:object_r:mtk_audiohal_data_file:s0 "$DST" 2>/dev/null
    # Pre-create HAL-owned debug/status files (HAL can create them anyway via
    # mtk_audiohal_data_file, this also keeps WebUI/root reads simple).
    for L in "$AUDIOHAL/oxyfx_hook.log" "$AUDIOHAL/oxyfx_hook_status" "$AUDIOHAL/oxyfx_aidl.log"; do
        : > "$L" 2>/dev/null || continue
        chmod 0666 "$L" 2>/dev/null
        chown system:audio "$L" 2>/dev/null || true
        chcon u:object_r:mtk_audiohal_data_file:s0 "$L" 2>/dev/null
    done
    rm -f "$AUDIOHAL/oxyfx_bypass" 2>/dev/null
    echo "preset=$PRESET -> $DST" >> "$LOG"
else
    echo "preset: $AUDIOHAL missing, canonical preset not written" >> "$LOG"
fi
# 清理旧版本留在 /data/misc/audio 下的所有残留副本（当前只使用 /data/vendor/audiohal）。
rm -f /data/misc/audio/oxyfx_preset /data/misc/audio/oxyfx_raws /data/misc/audio/oxyfx_raws_ir.wav       /data/misc/audio/oxyfx_hook.log /data/misc/audio/oxyfx_hook_status /data/misc/audio/oxyfx_aidl.log 2>/dev/null

# ------------------------------------------------- RawS overlay config (optional)
RAWS_PKG="$MODDIR/raws.conf"
RAWSDST="$AUDIOHAL/oxyfx_raws"
RAWS_DEFAULT="OXYRAWS1,en=0,peq=0,geq=0,lim=0,bass=0,bg=0,bf=100,tre=0,tg=0,tf=8000,gai=0,gdb=0,ppre=0,gpre=0,peqn=10,geqn=10,peqf=0:31.5:0:1.414:0~0:63:0:1.414:0~0:125:0:1.414:0~0:250:0:1.414:0~0:500:0:1.414:0~0:1000:0:1.414:0~0:2000:0:1.414:0~0:4000:0:1.414:0~0:8000:0:1.414:0~0:16000:0:1.414:0,geqg=0:0:0:0:0:0:0:0:0:0,lc=0,lca=35.0,lcb=0.000,adlc=0,adls=100.0,adlr=0.0,adllf=122,adllg=10.00,adlhf=8000,adlhg=4.00,adlhr=2.00"
RAWSCFG=""
if [ -f "$RAWS_PKG" ]; then
    RAWSCFG=$(grep -v '^[[:space:]]*#' "$RAWS_PKG" 2>/dev/null | grep -v '^[[:space:]]*$' | head -n 1 | tr -d '\r\n')
fi
case "$RAWSCFG" in
    OXYRAWS1,*)
        # 清掉旧版本残留的键，不在磁盘上继续保留（包括旧响度补偿/旧下线功能/旧标记）。
        RAWCLEAN=$(printf '%s' "$RAWSCFG" | sed -E 's/,(rvn|sys|bint|alc|alca|moog[a-z]*)=[^,]*//g')
        if [ "$RAWCLEAN" != "$RAWSCFG" ]; then
            RAWSCFG="$RAWCLEAN"
            printf '%s\n' "$RAWSCFG" > "$RAWS_PKG"
        fi
        ;;
    *) RAWSCFG="$RAWS_DEFAULT" ;;
esac
if [ -d "$AUDIOHAL" ]; then
    printf '%s\n' "$RAWSCFG" > "$RAWSDST"
    chmod 0666 "$RAWSDST"
    chown system:audio "$RAWSDST" 2>/dev/null || true
    chcon u:object_r:mtk_audiohal_data_file:s0 "$RAWSDST" 2>/dev/null
    echo "raws -> $RAWSDST (len=${#RAWSCFG})" >> "$LOG"
fi

# Per-preset tuning overrides (QQ parameters / built-in DSP tuning).
TUNE_PKG="$MODDIR/tune.conf"
TUNEDST="$AUDIOHAL/oxyfx_tune"
if [ -d "$AUDIOHAL" ]; then
    if [ -f "$TUNE_PKG" ]; then
        cp -f "$TUNE_PKG" "$TUNEDST" 2>/dev/null || : > "$TUNEDST"
    else
        : > "$TUNEDST"
    fi
    chmod 0666 "$TUNEDST" 2>/dev/null
    chown system:audio "$TUNEDST" 2>/dev/null || true
    chcon u:object_r:mtk_audiohal_data_file:s0 "$TUNEDST" 2>/dev/null
    rm -f "$AUDIOHAL/oxyfx_qqedit" 2>/dev/null
    echo "tune -> $TUNEDST (len=$(wc -c < "$TUNEDST" 2>/dev/null | tr -d ' '))" >> "$LOG"
fi

# FFT convolver impulse response (persisted with the module; restored on boot).
RAWIR_PKG="$MODDIR/raws_ir.wav"
RAWIRDST="$AUDIOHAL/oxyfx_raws_ir.wav"
if [ -f "$RAWIR_PKG" ]; then
    if [ -d "$AUDIOHAL" ]; then
        cp -f "$RAWIR_PKG" "$RAWIRDST" 2>/dev/null
        chmod 0666 "$RAWIRDST" 2>/dev/null
        chown system:audio "$RAWIRDST" 2>/dev/null || true
        chcon u:object_r:mtk_audiohal_data_file:s0 "$RAWIRDST" 2>/dev/null
    fi
    echo "raw ir -> restored ($(wc -c < "$RAWIRDST" 2>/dev/null | tr -d ' '))" >> "$LOG"
fi

# --------------------------------------------- effect libs (self mount)
SRC=/vendor/lib64/soundfx
MODSFX="$MODDIR/system/vendor/lib64/soundfx"
MODLIB_AIDL="$MODSFX/$LIBNAME_AIDL"
MERGED="$WORK/soundfx_dir"
# v1.0.43: 清理 OxyFX 自己在 /vendor/lib64/soundfx 上遗留的失效挂载层。
# 旧版把 work/soundfx_dir 作为 bind 源；模块在线升级后旧镜像目录被删除，挂载的
# root 变成 "...//deleted"，路径查找 ENOENT，之后新的 bind 都会失败。
# 只卸载 OxyFX 自己留下的失效挂载层（root 带 /deleted）。
# 绝不能卸载仍有效的层，也不能按 *"/oxyfx/"* 一刀切：临时 root 的模块
# 挂载/overlay 源路径也可能在模块目录下，卸掉它会把整个模块挂载弄没，
# 表现为模块不生效、配置入口消失。其它层（stock/V4A/临时 root）都不动。
_cleanup_stale_soundfx_layer() {
    _n=0
    while [ "$_n" -lt 8 ]; do
        _r=$(awk -v m="$SRC" '$5 == m {r=$4} END {print r}' /proc/self/mountinfo 2>/dev/null)
        [ -n "$_r" ] || break
        case "$_r" in
            *"/oxyfx/"*"/deleted"|*"/oxyfx//deleted") ;;
            *) break ;;
        esac
        echo "soundfx stale own layer: umount $SRC root=$_r" >> "$LOG"
        if ! umount "$SRC" 2>>"$LOG"; then
            if ! umount -l "$SRC" 2>>"$LOG"; then
                echo "ERROR soundfx stale layer umount failed root=$_r" >> "$LOG"
                break
            fi
        fi
        _n=$((_n + 1))
    done
    [ "$_n" -gt 0 ] && echo "soundfx stale layers removed: $_n" >> "$LOG"
}
_cleanup_stale_soundfx_layer
i=0
while [ ! -d "$SRC" ] && [ $i -lt 10 ]; do
    sleep 1
    i=$((i + 1))
done
# Merge /vendor/lib64/soundfx without unmounting other modules (e.g. V4A).
# If another module already bind-mounted this directory, copy the currently
# visible contents, strip old OxyFX payload, copy the current module payload,
# then stack a new bind mount above it.
_v4a_present=0
for _d in /data/adb/modules/*ViPER* /adb/modules/*ViPER* /data/adb/modules/*v4a* /data/adb/modules/*V4A*; do
    [ -d "$_d" ] && _v4a_present=1 && break
done
if [ "$_v4a_present" = "1" ] && ! ls "$SRC"/libv4a*.so >/dev/null 2>&1; then
    _w=0
    while [ "$_w" -lt 8 ] && ! ls "$SRC"/libv4a*.so >/dev/null 2>&1; do
        sleep 1
        _w=$((_w + 1))
    done
    echo "soundfx waited ${_w}s for ViPER4Android mount (visible=$(ls "$SRC"/libv4a*.so >/dev/null 2>&1 && echo 1 || echo 0))" >> "$LOG"
fi
_sndfx_mounted=0
if mount 2>/dev/null | grep -q "on $SRC type "; then
    _sndfx_mounted=1
fi
_old_src=$(mount 2>/dev/null | grep "on $SRC type " | tail -n 1 | sed 's/ on .*//')
_had_v4a=0
ls "$SRC"/libv4a*.so >/dev/null 2>&1 && _had_v4a=1
echo "soundfx pre-state mounted=$_sndfx_mounted top_source=${_old_src:-none} v4a_lib=$_had_v4a" >> "$LOG"
probe "soundfx_pre_mounted=$_sndfx_mounted top_source=${_old_src:-none} v4a_lib=$_had_v4a"
# Idempotent re-activation: temporary-root "重新激活" runs this script again.
# If the visible payload is already the module's exact copy AND our merged dir
# is already the topmost mount, skip re-binding so repeated activation never
# accumulates bind layers (uninstall peels layers by mountinfo source).
_top_root=$(awk -v m="$SRC" '$5 == m {r=$4} END {print r}' /proc/self/mountinfo 2>/dev/null)
_vis_sha=$(sha256sum "$SRC/$LIBNAME_AIDL" 2>/dev/null | awk '{print $1}')
_mod_sha=$(sha256sum "$MODLIB_AIDL" 2>/dev/null | awk '{print $1}')
_stack_done=0
case "$_top_root" in
    */oxyfx/work/soundfx_dir*)
        if [ -n "$_vis_sha" ] && [ "$_vis_sha" = "$_mod_sha" ] && [ -f "$SRC/libSuperSound3.so" ] && [ -f "$SRC/qq/index.tsv" ]; then
            _stack_done=1
        fi ;;
esac
if [ "$_stack_done" = "1" ]; then
    echo "lib: already stacked (top=$_top_root, sha match $_mod_sha), skip re-bind" >> "$LOG"
    probe "soundfx_stacked=1 idempotent=1 lib_sha=$_mod_sha"
elif [ -d "$SRC" ] && [ -f "$MODLIB_AIDL" ] && [ -f "$MODSFX/libSuperSound3.so" ] && [ -d "$MODSFX/qq" ]; then
    # Build into the stable mirror path when it is not a bind source in this
    # boot (normal reboot rebuild, no accumulation); if it is still mounted
    # (same-boot temp-root reactivation with changed payload), use a fresh
    # path and stack on top instead of deleting an active mount source.
    MERGED="$WORK/soundfx_dir"
    _need_new=0
    for _r in $(awk -v m="$SRC" '$5 == m {print $4}' /proc/self/mountinfo 2>/dev/null); do
        _rmnt="${MERGED#/data}"
        case "$_r" in
            "$MERGED"|"$_rmnt"|"$MERGED//deleted"|"$_rmnt//deleted") _need_new=1 ;;
        esac
    done
    if [ "$_need_new" = "1" ]; then
        _bt=$(date +%s 2>/dev/null || echo 0)
        MERGED="$WORK/soundfx_dir_${_bt}_$$"
        _mi=0
        while [ -e "$MERGED" ]; do _mi=$((_mi + 1)); MERGED="$WORK/soundfx_dir_${_bt}_$$_${_mi}"; done
    else
        rm -rf "$MERGED" 2>/dev/null
    fi
    mkdir -p "$MERGED" 2>>"$LOG"
    cp -rf "$SRC"/. "$MERGED"/ 2>>"$LOG"
    # Drop OxyFX-owned entries copied from an older mount, keep other modules.
    rm -rf "$MERGED/$LIBNAME_AIDL" "$MERGED/libSuperSound3.so" "$MERGED/qq" 2>/dev/null
    cp -rf "$MODSFX"/. "$MERGED"/ 2>>"$LOG"
    find "$MERGED" -type d -exec chmod 0755 {} + 2>/dev/null
    chmod 0644 "$MERGED/$LIBNAME_AIDL" "$MERGED/libSuperSound3.so" 2>/dev/null
    if [ ! -f "$MERGED/$LIBNAME_AIDL" ] || [ ! -f "$MERGED/libSuperSound3.so" ] || [ ! -f "$MERGED/qq/index.tsv" ]; then
        echo "lib: mirror copy FAILED (payload incomplete), skip bind" >> "$LOG"
    else
        REF=""
        for f in "$SRC"/*.so; do [ -e "$f" ] && REF="$f" && break; done
        LCTX=""
        if [ -n "$REF" ]; then
            LCTX=$(ls -Z "$REF" 2>/dev/null | awk '{print $1}')
        fi
        case "$LCTX" in u:object_r:*:s0) ;; *) LCTX="u:object_r:vendor_file:s0" ;; esac
        chcon -R "$LCTX" "$MERGED" 2>>"$LOG" || echo "chcon lib ctx $LCTX failed" >> "$LOG"
        if mount -o bind "$MERGED" "$SRC" 2>>"$LOG"; then
            _vis_sha=$(sha256sum "$SRC/$LIBNAME_AIDL" 2>/dev/null | awk '{print $1}')
            _mod_sha=$(sha256sum "$MODLIB_AIDL" 2>/dev/null | awk '{print $1}')
            if [ -n "$_vis_sha" ] && [ "$_vis_sha" = "$_mod_sha" ] && [ -f "$SRC/libSuperSound3.so" ] && [ -d "$SRC/qq" ]; then
                QQN=$(ls "$SRC/qq" 2>/dev/null | wc -l)
                echo "lib: stacked bind ok, $SRC/$LIBNAME_AIDL visible (sha=$_mod_sha, qq=$QQN, ctx=$LCTX, v4a=$_had_v4a->$(ls "$SRC"/libv4a*.so >/dev/null 2>&1 && echo 1 || echo 0), mirror=$MERGED)" >> "$LOG"
                probe "soundfx_stacked=1 lib_sha=$_mod_sha qq=$QQN ctx=$LCTX v4a_visible=$(ls "$SRC"/libv4a*.so >/dev/null 2>&1 && echo 1 || echo 0)"
            else
                echo "ERROR soundfx bind present but visible libmyfx_aidl.so mismatch (vis=${_vis_sha:-none} module=${_mod_sha:-none})" >> "$LOG"
            fi
        else
            echo "lib: bind mount FAILED (mirror=$MERGED, existing mounts left untouched)" >> "$LOG"
        fi
    fi
else
    echo "lib: $SRC or module soundfx payload missing" >> "$LOG"
fi

# ------------------------------------------------- AIDL effects config
# The MTK effect HAL builds its config path as <dir>/audio_effects_config.xml.
# Keep the proven PMB110 paths first, then discover the real file on other
# ColorOS/MTK layouts (for example older OPPO devices upgraded to ColorOS 17).
discover_aidl_configs() {
    # Runtime discovery: fixed known locations first, then scan active ROM config roots.
    for _f in /vendor/etc/audio_effects_config.xml \
              /odm/etc/audio_effects_config.xml \
              /odm/etc/audio/audio_effects_config.xml \
              /vendor/etc/audio/audio_effects_config.xml \
              /my_product/etc/audio_effects_config.xml \
              /my_heytap/etc/audio_effects_config.xml \
              /system_ext/etc/audio_effects_config.xml \
              /product/etc/audio_effects_config.xml \
              /system/etc/audio_effects_config.xml \
              /system/product/etc/audio_effects_config.xml; do
        [ -f "$_f" ] && printf '%s\n' "$_f"
    done
    for _d in /odm/etc /vendor/etc /my_product/etc /my_heytap/etc /system_ext/etc /product/etc /system/etc /system/product/etc; do
        [ -d "$_d" ] || continue
        find "$_d" -maxdepth 5 \( -type f -o -type l \) -name 'audio_effects_config.xml' 2>/dev/null
    done
}
# Remove only a topmost XML bind whose source was deleted (e.g. module update
# replaced work/) and that would otherwise hide the original config path.
for _m in $(awk '$4 ~ /\/oxyfx\// && $4 ~ /\/deleted$/ && $5 ~ /\.xml$/ {print $5}' /proc/self/mountinfo 2>/dev/null | sort -u); do
    _tr=$(awk -v m="$_m" '$5 == m {r=$4} END {print r}' /proc/self/mountinfo 2>/dev/null)
    case "$_tr" in
        *"/oxyfx/"*"/deleted")
            umount "$_m" 2>/dev/null || umount -l "$_m" 2>/dev/null
            echo "unmounted stale deleted aidl xml: $_m (root=$_tr)" >> "$LOG"
            ;;
    esac
done
# Deduplicate and keep a manifest for activation/status/WebUI and uninstall.
CFG_LIST=$(discover_aidl_configs | awk '!seen[$0]++' | tr '\n' ' ')
: > "$WORK/aidl_cfgs.list" 2>/dev/null
if [ -n "$CFG_LIST" ]; then
    for _f in $CFG_LIST; do printf '%s\n' "$_f"; done > "$WORK/aidl_cfgs.list" 2>/dev/null
    echo "aidl configs discovered: $CFG_LIST" >> "$LOG"
fi
patched_any=0
for CFG in $CFG_LIST; do
    [ -f "$CFG" ] || continue
    if mount 2>/dev/null | grep -q " $CFG " && grep -q 'library="oxyfx_aidl"' "$CFG" 2>/dev/null; then
        echo "aidl already mounted: $CFG" >> "$LOG"
        patched_any=1
        continue
    fi
    OUT="$WORK/$(echo "$CFG" | tr '/' '_').patched"
    cp -f "$CFG" "$OUT" 2>>"$LOG" || continue
    chmod 0644 "$OUT"
    if grep -q 'library="oxyfx_aidl"' "$OUT" 2>/dev/null; then
        echo "aidl: $CFG already has oxyfx_aidl" >> "$LOG"
    else
        awk -v uuid="$UUID" -v eff_name=preset_reverb -f "$MODDIR/patcher_aidl.awk" "$OUT" > "$OUT.new" 2>>"$LOG"
        if [ -s "$OUT.new" ] && grep -q 'library="oxyfx_aidl"' "$OUT.new" && grep -q 'effect name="preset_reverb"' "$OUT.new"; then
            mv -f "$OUT.new" "$OUT"
            echo "aidl patched ok: $CFG" >> "$LOG"
        else
            echo "aidl patch FAILED: $CFG" >> "$LOG"
            rm -f "$OUT.new"
            continue
        fi
    fi
    if grep -q 'apply effect="preset_reverb"' "$OUT" 2>/dev/null; then
        echo "aidl WARNING: stale <apply> still present in $CFG (would mute audio)" >> "$LOG"
    fi
    setctx "$OUT" "u:object_r:vendor_configs_file:s0" "$CFG"
    if mount -o bind "$OUT" "$CFG" 2>>"$LOG"; then
        echo "aidl bind mounted: $CFG" >> "$LOG"
    else
        echo "aidl bind FAILED: $CFG" >> "$LOG"
    fi
    patched_any=1
done
[ "$patched_any" = "1" ] || echo "no audio_effects_config.xml found" >> "$LOG"
if [ -n "$CFG_LIST" ]; then
    for _f in $CFG_LIST; do
        probe "aidl_cfg=$_f oxyfx=$(grep -c 'oxyfx_aidl' "$_f" 2>/dev/null || true)"
    done
else
    probe "aidl_cfg=NONE"
fi
probe "soundfx_mountinfo=$(grep -c ' /vendor/lib64/soundfx ' /proc/1/mountinfo 2>/dev/null || true)"

# -------------------------------------- framework audio_effects.xml
# v3.4.0: the framework config is left COMPLETELY untouched on purpose.
#
# v3.3.0 injected <apply effect="preset_reverb"/> into
# /vendor/etc/audio_effects.xml, so AudioPolicyEffects instantiated our AIDL
# effect inside AudioFlinger.  The diag shows createEffect() succeeding and
# then the device going silent: the EffectImpl/FMQ worker of this library
# never reports buffer status back, so AudioFlinger stalls the output chain.
# That is where "没有声音" came from.
#
# The DSP does not need an effect instance at all: the library only has to be
# loaded into the HAL process so its constructor can patch the MTK adapter's
# write().  The <effect> entry in audio_effects_config.xml above already
# forces EffectFactory to dlopen() it at boot.
echo "framework audio_effects.xml: untouched (no <apply>, avoids muted audio)" >> "$LOG"

echo "done" >> "$LOG"
