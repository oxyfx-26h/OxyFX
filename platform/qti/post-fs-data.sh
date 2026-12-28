#!/system/bin/sh
# OxyFX QTI post-fs-data bootstrap (骁龙专用包，固定走 Qualcomm QTI 分支).
# 不再包含/依赖 MTK 分支或 vendor 文件名自动探测，避免一加 Ace 3 等 ColorOS 16 骁龙机型被误判。
# SPDX-License-Identifier: Apache-2.0
MODDIR=${0%/*}

# =============================================================================
# Qualcomm QTI branch (骁龙专用包固定走此分支)
# =============================================================================
WORK="$MODDIR/work"
LOG="${OXYFX_LOG:-$WORK/boot.log}"
mkdir -p "$WORK"
: > "$LOG"
log() { echo "$(date '+%F %T' 2>/dev/null || true) $*" >> "$LOG"; }
PROBE_LOG="$WORK/probe.log"
: > "$PROBE_LOG" 2>/dev/null
probe(){ echo "$*" >> "$PROBE_LOG" 2>/dev/null; }
probe "time=$(date '+%F %T %z' 2>/dev/null)"
probe "self_mnt_ns=$(readlink /proc/self/ns/mnt 2>/dev/null) init_mnt_ns=$(readlink /proc/1/ns/mnt 2>/dev/null)"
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

VER=$(grep '^version=' "$MODDIR/module.prop" 2>/dev/null | cut -d= -f2)
probe "module=${VER:-?} platform=qti"
log "boot platform=QTI module=oxyfx version=${VER:-?} (qti transfer hook)"
for _hf in /vendor/lib64/hw/libaudiocorehal.qti.so /vendor/lib64/libaudiocorehal.qti.so /vendor/bin/hw/audiohalservice.qti /vendor/bin/hw/android.hardware.audio.service-aidl.qti /vendor/bin/hw/android.hardware.audio.service-aidl; do
    [ -e "$_hf" ] && probe "hal_file=$_hf sha256=$(sha256sum "$_hf" 2>/dev/null | awk '{print $1}')"
done
_found_plib=0
for _pl in /system/lib64/android.hardware.audio.effect-V3-ndk.so /system_ext/lib64/android.hardware.audio.effect-V3-ndk.so /vendor/lib64/android.hardware.audio.effect-V3-ndk.so /odm/lib64/android.hardware.audio.effect-V3-ndk.so /product/lib64/android.hardware.audio.effect-V3-ndk.so; do
    if [ -f "$_pl" ]; then
        probe "platform_lib=$_pl sha256=$(sha256sum "$_pl" 2>/dev/null | awk '{print $1}')"
        _found_plib=1
    fi
done
[ "$_found_plib" = "1" ] || probe "platform_lib=MISSING android.hardware.audio.effect-V3-ndk.so"

# Keep WebUI QQ runtime list in sync (identical to MTK helper)
if [ -f "$MODDIR/webroot/manage.sh" ]; then
    sh "$MODDIR/webroot/manage.sh" sync >/dev/null 2>&1 || true
fi

setctx() {
    src="$1"
    dst="$2"
    ctx="$(ls -Zd "$dst" 2>/dev/null | awk '{print $1}')"
    if [ -n "$ctx" ] && [ "$ctx" != "?" ]; then
        chcon "$ctx" "$src" 2>/dev/null || true
    fi
}

# 1. Shared config/status directory at /data/vendor/audiohal
#    On PLK110 vendor_file_contexts this is vendor_ramdump_vendor_data_file,
#    which hal_audio_default can read/write per vendor_sepolicy.cil.
#    NEVER apply MTK's mtk_audiohal_data_file label here.
# Snapshot /data/vendor/audiohal metadata once so uninstall can restore stock permissions.
# PLK110 stock: init.oplus.rootdir.rc creates it 0777 system:audio with vendor_ramdump label;
# old builds changed existing dirs to 0:1005 0770, so map that legacy signature back to stock.
mkdir -p /data/adb/oxyfx 2>/dev/null
_META=/data/adb/oxyfx/audiohal.meta
if [ ! -f "$_META" ]; then
    if [ -d /data/vendor/audiohal ]; then
        _u=$(stat -c %u /data/vendor/audiohal 2>/dev/null)
        _g=$(stat -c %g /data/vendor/audiohal 2>/dev/null)
        _m=$(stat -c %a /data/vendor/audiohal 2>/dev/null)
        _c=$(ls -Zd /data/vendor/audiohal 2>/dev/null | awk '{print $1}')
        if [ "$_u" = "0" ] && [ "$_g" = "1005" ] && { [ "$_m" = "770" ] || [ "$_m" = "0770" ]; } && [ "$_c" = "u:object_r:vendor_ramdump_vendor_data_file:s0" ]; then
            printf 'EXISTED 1000 1005 0777 u:object_r:vendor_ramdump_vendor_data_file:s0\n' > "$_META.tmp" 2>/dev/null && mv -f "$_META.tmp" "$_META" 2>/dev/null
        elif [ -n "$_u" ] && [ -n "$_g" ] && [ -n "$_m" ] && [ -n "$_c" ]; then
            printf 'EXISTED %s %s %s %s\n' "$_u" "$_g" "$_m" "$_c" > "$_META.tmp" 2>/dev/null && mv -f "$_META.tmp" "$_META" 2>/dev/null
        fi
    else
        printf 'CREATED\n' > "$_META" 2>/dev/null
    fi
fi
ADIR=/data/vendor/audiohal
made_dir=0
if [ ! -d "$ADIR" ]; then
    mkdir -p "$ADIR" 2>/dev/null && made_dir=1
fi
# Keep the stock directory owner/mode/context on existing devices. Old builds
# changed existing dirs to root:audio 0770; only initialize a directory that
# this script had to create itself.
if [ "$made_dir" = "1" ]; then
    chown system:audio "$ADIR" 2>/dev/null || true
    chmod 0777 "$ADIR" 2>/dev/null || true
    chcon u:object_r:vendor_ramdump_vendor_data_file:s0 "$ADIR" 2>/dev/null || true
fi
# Apply the directory's real context to every runtime file: files created by
# post-fs-data do not inherit a type_transition on this ROM, and oxyfx.sh used
# to hardcode the MTK label here, which blocks QTI hal_audio_default reads.
ADIR_CTX=$(ls -Zd "$ADIR" 2>/dev/null | awk '{print $1}')
case "$ADIR_CTX" in
    u:object_r:*:s0) ;;
    *) ADIR_CTX="u:object_r:vendor_ramdump_vendor_data_file:s0" ;;
esac
chcon_adir() { [ -e "$1" ] && chcon "$ADIR_CTX" "$1" 2>/dev/null || true; }

DEFAULT_PRESET="qq:u8373"
if [ -s "$MODDIR/preset.conf" ]; then
    PV=$(grep -v '^[[:space:]]*#' "$MODDIR/preset.conf" 2>/dev/null | grep -v '^[[:space:]]*$' | head -n 1 | tr -d ' \t\r')
    [ -n "$PV" ] && DEFAULT_PRESET="$PV"
fi
DST="$ADIR/oxyfx_preset"
if [ ! -s "$DST" ]; then
    printf '%s\n' "$DEFAULT_PRESET" > "$DST" 2>/dev/null
fi
chmod 0666 "$DST" 2>/dev/null || true
chown system:audio "$DST" 2>/dev/null || true
chcon_adir "$DST"

: > "$ADIR/oxyfx_hook.log" 2>/dev/null || true
chmod 0666 "$ADIR/oxyfx_hook.log" 2>/dev/null || true
chown system:audio "$ADIR/oxyfx_hook.log" 2>/dev/null || true
chcon_adir "$ADIR/oxyfx_hook.log"
printf 'hook=0 installed=0 mode=qti_transfer layers=0 streams=0 buffers=0 frames=0 sample_rate=0 format=0 channels=0 preset=%s\n' "$DEFAULT_PRESET" > "$ADIR/oxyfx_hook_status" 2>/dev/null || true
chmod 0666 "$ADIR/oxyfx_hook_status" 2>/dev/null || true
chown system:audio "$ADIR/oxyfx_hook_status" 2>/dev/null || true
chcon_adir "$ADIR/oxyfx_hook_status"
rm -f "$ADIR/oxyfx_bypass" 2>/dev/null

# RawS overlay config: same OXYRAWS1 format/default as MTK v1.0.
RAWS_PKG="$MODDIR/raws.conf"
RAWSDST="$ADIR/oxyfx_raws"
RAWS_DEFAULT="OXYRAWS1,en=0,peq=0,geq=0,lim=0,bass=0,bg=0,bf=100,tre=0,tg=0,tf=8000,gai=0,gdb=0,ppre=0,gpre=0,peqn=10,geqn=10,peqf=0:31.5:0:1.414:0~0:63:0:1.414:0~0:125:0:1.414:0~0:250:0:1.414:0~0:500:0:1.414:0~0:1000:0:1.414:0~0:2000:0:1.414:0~0:4000:0:1.414:0~0:8000:0:1.414:0~0:16000:0:1.414:0,geqg=0:0:0:0:0:0:0:0:0:0,lc=0,lca=35.0,lcb=0.000,adlc=0,adls=100.0,adlr=0.0,adllf=122,adllg=10.00,adlhf=8000,adlhg=4.00,adlhr=2.00"
RAWSCFG=""
if [ -f "$RAWS_PKG" ]; then
    RAWSCFG=$(grep -v '^[[:space:]]*#' "$RAWS_PKG" 2>/dev/null | grep -v '^[[:space:]]*$' | head -n 1 | tr -d '\r\n')
fi
case "$RAWSCFG" in
    OXYRAWS1,*)
        RAWCLEAN=$(printf '%s' "$RAWSCFG" | sed -E 's/,(rvn|sys|bint|alc|alca|moog[a-z]*)=[^,]*//g')
        if [ "$RAWCLEAN" != "$RAWSCFG" ]; then
            RAWSCFG="$RAWCLEAN"
            printf '%s\n' "$RAWSCFG" > "$RAWS_PKG" 2>/dev/null
        fi
        ;;
    *) RAWSCFG="$RAWS_DEFAULT" ;;
esac
printf '%s\n' "$RAWSCFG" > "$RAWSDST" 2>/dev/null
chmod 0666 "$RAWSDST" 2>/dev/null || true
chown system:audio "$RAWSDST" 2>/dev/null || true
chcon_adir "$RAWSDST"

# Per-preset tuning overrides (QQ parameters / built-in DSP tuning).
TUNE_PKG="$MODDIR/tune.conf"
TUNEDST="$ADIR/oxyfx_tune"
if [ -f "$TUNE_PKG" ]; then
    cp -f "$TUNE_PKG" "$TUNEDST" 2>/dev/null || : > "$TUNEDST"
else
    : > "$TUNEDST"
fi
chmod 0666 "$TUNEDST" 2>/dev/null || true
chown system:audio "$TUNEDST" 2>/dev/null || true
chcon_adir "$TUNEDST"
rm -f "$ADIR/oxyfx_qqedit" 2>/dev/null

# FFT convolver impulse response (must match raws_overlay.cpp's path).
rm -f "$ADIR/raws_ir.wav" 2>/dev/null
RAWIR_PKG="$MODDIR/raws_ir.wav"
RAWIRDST="$ADIR/oxyfx_raws_ir.wav"
if [ -f "$RAWIR_PKG" ]; then
    cp -f "$RAWIR_PKG" "$RAWIRDST" 2>/dev/null
    chmod 0666 "$RAWIRDST" 2>/dev/null || true
    chown system:audio "$RAWIRDST" 2>/dev/null || true
    chcon_adir "$RAWIRDST"
    log "raw ir -> restored ($(wc -c < "$RAWIRDST" 2>/dev/null | tr -d ' '))"
elif [ -e "$RAWIRDST" ]; then
    chmod 0666 "$RAWIRDST" 2>/dev/null || true
    chcon_adir "$RAWIRDST"
fi

# 2. Merge /vendor/lib64/soundfx without unmounting other modules.
#    PKH120 may already have ViPER4Android-RE-AIDL bind-mounted on
#    /vendor/lib64/soundfx (work_mount). Its work_mount can also contain a stale
#    libmyfx_qti.so copied from an older OxyFX boot. Never skip just because a
#    mount or libmyfx exists, and never umount V4A: copy the currently visible
#    directory (stock + V4A), drop OxyFX-owned entries from that copy, copy the
#    current module payload on top, then stack our bind mount above whatever is
#    there.
#
#    v1.0.41: build the mirror directly at its final path and bind from it.
#    Do not rename a directory after chcon (vendor_file label) into place:
#    on some Android 17 / KernelSU builds mv can fail silently, leaving the
#    bind source missing -> mount(2) returns ENOENT. Log every step and retry
#    from a plain /data/adb/oxyfx mirror if the module-work path still fails.
SRC_DIR=/vendor/lib64/soundfx
MODSFX="$MODDIR/system/vendor/lib64/soundfx"
MERGED="$WORK/soundfx_dir_qti_v2"
FALLBACK_MERGED=/data/adb/oxyfx/soundfx_qti_mirror
SOUNDFX_READY=0
# v1.0.43: 清理 OxyFX 自己在 /vendor/lib64/soundfx 上遗留的失效挂载层。
# 旧版把 work/soundfx_dir_qti(_v2) 作为 bind 源；模块在线升级后旧镜像目录被删除，
# 挂载的 root 变成 "...//deleted"（PLR110 实测：work/soundfx_dir_qti//deleted），
# 路径查找直接 ENOENT，之后任何新的 bind 都会失败。
# 只卸载 OxyFX 自己留下的失效镜像层（root 带 /deleted）。
# 仍有效的旧镜像层/临时 root 自己挂载的层都不能卸，否则会把模块挂载弄没。
_cleanup_stale_soundfx_layer() {
    _n=0
    while [ "$_n" -lt 8 ]; do
        _r=$(awk -v m="$SRC_DIR" '$5 == m {r=$4} END {print r}' /proc/self/mountinfo 2>/dev/null)
        [ -n "$_r" ] || break
        case "$_r" in
            *"/oxyfx/"*"/deleted"|*"/oxyfx//deleted") ;;
            *) break ;;
        esac
        log "soundfx stale own layer: umount $SRC_DIR root=$_r"
        if ! umount "$SRC_DIR" 2>>"$LOG"; then
            if ! umount -l "$SRC_DIR" 2>>"$LOG"; then
                log "ERROR soundfx stale layer umount failed root=$_r"
                break
            fi
        fi
        _n=$((_n + 1))
    done
    [ "$_n" -gt 0 ] && log "soundfx stale layers removed: $_n"
}
_cleanup_stale_soundfx_layer
# KernelSU may run module post-fs-data scripts concurrently. If
# ViPER4Android-RE-AIDL is installed, give its mount a short head start so our
# copy includes its library and our bind is stacked on top afterwards; this
# avoids a late V4A mount hiding the new libmyfx_qti.so (or exposing a stale
# copy from its work_mount).
_v4a_present=0
for _d in /data/adb/modules/*ViPER* /adb/modules/*ViPER*; do
    [ -d "$_d" ] && _v4a_present=1 && break
done
if [ "$_v4a_present" = "1" ] && [ ! -e "$SRC_DIR/libv4a_aidl.so" ]; then
    _w=0
    while [ "$_w" -lt 8 ] && [ ! -e "$SRC_DIR/libv4a_aidl.so" ]; do
        sleep 1
        _w=$((_w + 1))
    done
    log "soundfx waited ${_w}s for ViPER4Android mount (visible=$([ -e "$SRC_DIR/libv4a_aidl.so" ] && echo 1 || echo 0))"
fi
_sndfx_mounted=0
if mount 2>/dev/null | grep -q "on $SRC_DIR type "; then
    _sndfx_mounted=1
fi
_had_v4a=0
[ -e "$SRC_DIR/libv4a_aidl.so" ] && _had_v4a=1
_old_src=$(mount 2>/dev/null | grep "on $SRC_DIR type " | tail -n 1 | sed 's/ on .*//')
log "soundfx pre-state mounted=$_sndfx_mounted top_source=${_old_src:-none} v4a_lib=$_had_v4a"
probe "soundfx_pre_mounted=$_sndfx_mounted top_source=${_old_src:-none} v4a_lib=$_had_v4a"
# Idempotent re-activation: if the visible payload is already the module's
# exact copy AND our merged dir is already the topmost mount, skip re-binding
# so repeated temporary-root activation never accumulates bind layers.
_top_root=$(awk -v m="$SRC_DIR" '$5 == m {r=$4} END {print r}' /proc/self/mountinfo 2>/dev/null)
_vis_sha=$(sha256sum "$SRC_DIR/libmyfx_qti.so" 2>/dev/null | awk '{print $1}')
_mod_sha=$(sha256sum "$MODSFX/libmyfx_qti.so" 2>/dev/null | awk '{print $1}')
_stack_done=0
case "$_top_root" in
    */oxyfx/work/soundfx_dir_qti*|*/soundfx_qti_mirror*)
        if [ -n "$_vis_sha" ] && [ "$_vis_sha" = "$_mod_sha" ] && [ -f "$SRC_DIR/libSuperSound3.so" ] && [ -d "$SRC_DIR/qq" ]; then
            _stack_done=1
        fi ;;
esac
_build_soundfx_mirror() {
    _dst="$1"
    # Never delete a directory that is currently an active bind source; that
    # turns the mount root into "//deleted" and makes the next bind fail ENOENT.
    _top_now=$(awk -v m="$SRC_DIR" '$5 == m {r=$4} END {print r}' /proc/self/mountinfo 2>/dev/null)
    _dst_mnt="${_dst#/data}"
    case "$_top_now" in
        "$_dst"|"$_dst//deleted"|"$_dst_mnt"|"$_dst_mnt//deleted")
            log "ERROR refusing to rebuild active soundfx mirror: $_dst"
            return 1 ;;
    esac
    rm -rf "$_dst" 2>>"$LOG"
    if ! mkdir -p "$_dst" 2>>"$LOG"; then
        log "ERROR soundfx mirror mkdir failed: $_dst"
        return 1
    fi
    if ! cp -rf "$SRC_DIR/." "$_dst/" 2>>"$LOG"; then
        log "ERROR soundfx mirror copy stock failed: $_dst"
        return 1
    fi
    # Remove OxyFX-owned entries copied from V4A work_mount / an earlier mount.
    rm -rf "$_dst/libmyfx_qti.so" "$_dst/libSuperSound3.so" "$_dst/qq" 2>/dev/null
    if ! cp -rf "$MODSFX/." "$_dst/" 2>>"$LOG"; then
        log "ERROR soundfx mirror copy module failed: $_dst"
        return 1
    fi
    chmod 0755 "$_dst" 2>/dev/null
    find "$_dst" -type d -exec chmod 0755 {} + 2>/dev/null || true
    find "$_dst/qq" -type f -exec chmod 0644 {} + 2>/dev/null || true
    chmod 0644 "$_dst/libmyfx_qti.so" "$_dst/libSuperSound3.so" 2>/dev/null || true

    # Preserve native vendor library SELinux context from a visible .so
    SAMPLE_SO=$(ls "$SRC_DIR"/*.so 2>/dev/null | head -n 1)
    SO_CTX="u:object_r:vendor_file:s0"
    if [ -n "$SAMPLE_SO" ]; then
        C=$(ls -Zd "$SAMPLE_SO" 2>/dev/null | awk '{print $1}')
        [ -n "$C" ] && [ "$C" != "?" ] && SO_CTX="$C"
    fi
    chcon -R "$SO_CTX" "$_dst" 2>/dev/null || true

    if [ ! -d "$_dst" ] || [ ! -f "$_dst/libmyfx_qti.so" ] || [ ! -f "$_dst/libSuperSound3.so" ] || [ ! -d "$_dst/qq" ]; then
        log "ERROR soundfx mirror incomplete: $_dst dir=$([ -d "$_dst" ] && echo 1 || echo 0) lib=$([ -f "$_dst/libmyfx_qti.so" ] && echo 1 || echo 0) super=$([ -f "$_dst/libSuperSound3.so" ] && echo 1 || echo 0) qq=$([ -d "$_dst/qq" ] && echo 1 || echo 0)"
        return 1
    fi
    return 0
}
_mount_soundfx_bind() {
    _src="$1"
    _merr=$(mount -o bind "$_src" "$SRC_DIR" 2>&1); _mrc=$?
    if [ "$_mrc" -eq 0 ]; then
        log "soundfx bind ok via mount: src=$_src"
        return 0
    fi
    log "ERROR soundfx bind failed via mount: src=$_src rc=$_mrc err=$_merr"
    if [ -x /system/bin/mount ]; then
        _merr=$(/system/bin/mount -o bind "$_src" "$SRC_DIR" 2>&1); _mrc=$?
        if [ "$_mrc" -eq 0 ]; then
            log "soundfx bind ok via /system/bin/mount: src=$_src"
            return 0
        fi
        log "ERROR soundfx bind failed via /system/bin/mount: src=$_src rc=$_mrc err=$_merr"
    fi
    return 1
}
if [ "$_stack_done" = "1" ]; then
    SOUNDFX_READY=1
    log "soundfx already stacked (top=$_top_root, sha match $_mod_sha), skip re-bind"
    probe "soundfx_stacked=1 idempotent=1 lib_sha=$_mod_sha"
elif [ -d "$SRC_DIR" ] && [ -f "$MODSFX/libmyfx_qti.so" ] && [ -f "$MODSFX/libSuperSound3.so" ]; then
    # Reuse stable mirror paths when they are not bind sources in this boot
    # (normal reboot rebuild, no disk accumulation). If a path is still mounted
    # (same-boot temp-root reactivation with changed payload), use fresh paths
    # and stack on top instead of deleting an active mount source.
    MERGED="$WORK/soundfx_dir_qti_v2"
    FALLBACK_MERGED=/data/adb/oxyfx/soundfx_qti_mirror
    _need_new=0
    for _r in $(awk -v m="$SRC_DIR" '$5 == m {print $4}' /proc/self/mountinfo 2>/dev/null); do
        for _b in "$MERGED" "$FALLBACK_MERGED"; do
            _bm="${_b#/data}"
            case "$_r" in
                "$_b"|"$_bm"|"$_b//deleted"|"$_bm//deleted") _need_new=1 ;;
            esac
        done
    done
    if [ "$_need_new" = "1" ]; then
        _bt=$(date +%s 2>/dev/null || echo 0)
        MERGED="$WORK/soundfx_dir_qti_${_bt}_$$"
        _mi=0
        while [ -e "$MERGED" ]; do _mi=$((_mi + 1)); MERGED="$WORK/soundfx_dir_qti_${_bt}_$$_${_mi}"; done
        FALLBACK_MERGED="/data/adb/oxyfx/soundfx_qti_mirror_${_bt}_$$"
        _mi=0
        while [ -e "$FALLBACK_MERGED" ]; do _mi=$((_mi + 1)); FALLBACK_MERGED="/data/adb/oxyfx/soundfx_qti_mirror_${_bt}_$$_${_mi}"; done
    fi
    log "soundfx build start: src=$SRC_DIR mirror=$MERGED top=${_top_root:-none}"
    if _build_soundfx_mirror "$MERGED"; then
        log "soundfx mirror ready: dir=$(ls -ldZ "$MERGED" 2>&1 | tr '\n' ' ') lib=$(ls -lZ "$MERGED/libmyfx_qti.so" 2>&1 | tr '\n' ' ') ctx=${SO_CTX:-?}"
        _mounted_ok=0
        if _mount_soundfx_bind "$MERGED"; then
            _mounted_ok=1
        fi
        if [ "$_mounted_ok" != "1" ]; then
            log "WARN soundfx primary mirror bind failed - retry from $FALLBACK_MERGED"
            mkdir -p /data/adb/oxyfx 2>/dev/null
            if _build_soundfx_mirror "$FALLBACK_MERGED"; then
                log "soundfx fallback mirror ready: dir=$(ls -ldZ "$FALLBACK_MERGED" 2>&1 | tr '\n' ' ') lib=$(ls -lZ "$FALLBACK_MERGED/libmyfx_qti.so" 2>&1 | tr '\n' ' ')"
                if _mount_soundfx_bind "$FALLBACK_MERGED"; then
                    _mounted_ok=1
                fi
            fi
        fi
        if [ "$_mounted_ok" = "1" ]; then
            _vis_sha=$(sha256sum "$SRC_DIR/libmyfx_qti.so" 2>/dev/null | awk '{print $1}')
            _mod_sha=$(sha256sum "$MODSFX/libmyfx_qti.so" 2>/dev/null | awk '{print $1}')
            if [ -n "$_vis_sha" ] && [ "$_vis_sha" = "$_mod_sha" ]; then
                SOUNDFX_READY=1
                log "soundfx stacked bind ok (dir mirror $([ -f /proc/self/mountinfo ] && awk -v m="$SRC_DIR" '$5==m{r=$4} END{print r}' /proc/self/mountinfo), top libmyfx_qti matches module sha=$_mod_sha, v4a_lib=$_had_v4a->$( [ -e "$SRC_DIR/libv4a_aidl.so" ] && echo 1 || echo 0 ))"
                probe "soundfx_stacked=1 lib_sha=$_mod_sha ctx=${SO_CTX:-?} v4a_visible=$([ -e "$SRC_DIR/libv4a_aidl.so" ] && echo 1 || echo 0)"
            else
                log "ERROR soundfx bind present but visible libmyfx_qti.so is not the module copy (vis=${_vis_sha:-none} module=${_mod_sha:-none})"
            fi
        else
            log "ERROR soundfx stacked bind failed after retries (mirror=$MERGED fallback=$FALLBACK_MERGED, existing mounts left untouched, will not touch interfaces xml)"
        fi
    else
        log "ERROR soundfx mirror build failed (existing mounts left untouched, will not touch interfaces xml)"
    fi
else
    log "ERROR: $SRC_DIR or module soundfx payload missing"
fi

# 3. Hook loading through vendor_audio_interfaces.xml (native QTI loader dlopen+method)
#    Never touches audio_effects_config.xml (so MTK libmyfx_aidl.so is NEVER loaded
#    by QTI EffectFactory) and never touches framework audio_effects.xml.
setctx_ifaces() {
    src="$1"
    dst="$2"
    setctx "$src" "$dst"
}

patch_qti_xml() {
    CFG="$1"
    [ -f "$CFG" ] || return 0
    grep -q '<library' "$CFG" 2>/dev/null || return 0
    if grep -q 'libmyfx_qti\.so' "$CFG" 2>/dev/null; then
        log "already has oxyfx_qti: $CFG"
        return 0
    fi

    OUT="$WORK/$(echo "$CFG" | tr '/' '_').qti.patched"
    awk '
        !done && /<\/libraries>/ {
            print "    <library name=\"oxyfx_qti\" libraryName=\"/vendor/lib64/soundfx/libmyfx_qti.so\" method=\"oxyfx_qti_register\" mandatory=\"false\"/>"
            done=1
        }
        { print }
        END {
            if (!done) {
                print "    <library name=\"oxyfx_qti\" libraryName=\"/vendor/lib64/soundfx/libmyfx_qti.so\" method=\"oxyfx_qti_register\" mandatory=\"false\"/>"
            }
        }
    ' "$CFG" > "$OUT.tmp" 2>/dev/null

    ORIG_N=$(grep -c '<library' "$CFG" 2>/dev/null)
    NEW_N=$(grep -c '<library' "$OUT.tmp" 2>/dev/null)
    [ -z "$ORIG_N" ] && ORIG_N=0
    [ -z "$NEW_N" ] && NEW_N=0
    EXPECT=$((ORIG_N + 1))

    if [ "$NEW_N" -ne "$EXPECT" ] || ! grep -q 'libraryName="/vendor/lib64/soundfx/libmyfx_qti.so"' "$OUT.tmp" || ! grep -q 'method="oxyfx_qti_register"' "$OUT.tmp"; then
        log "ERROR: xml patch verify failed $CFG orig=$ORIG_N new=$NEW_N (not mounting)"
        rm -f "$OUT.tmp" 2>/dev/null
        return 0
    fi

    rm -f "$OUT" 2>/dev/null
    mv "$OUT.tmp" "$OUT" 2>/dev/null
    chmod 0644 "$OUT" 2>/dev/null
    setctx_ifaces "$OUT" "$CFG"

    # Fail-safe: only bind XML if libmyfx_qti.so is actually accessible at /vendor path
    if [ ! -f /vendor/lib64/soundfx/libmyfx_qti.so ]; then
        log "ERROR: /vendor/lib64/soundfx/libmyfx_qti.so not visible - not mounting $CFG"
        return 0
    fi

    mount -o bind "$OUT" "$CFG" 2>>"$LOG"
    if mount 2>/dev/null | grep -q "on $CFG type "; then
        log "aidl patched ok: QTI vendor_audio_interfaces.xml entry $CFG (libraries $ORIG_N -> $NEW_N, in-process transfer hook, audio_effects_config.xml untouched, no <apply>, no muted chain)"
    else
        log "ERROR: mount bind failed on $CFG"
    fi
}

discover_qti_ifaces() {
    for _f in /vendor/etc/audio/vendor_audio_interfaces.xml \
              /odm/etc/audio/vendor_audio_interfaces.xml \
              /vendor/etc/vendor_audio_interfaces.xml \
              /odm/etc/vendor_audio_interfaces.xml \
              /vendor/etc/audio/sku_*/vendor_audio_interfaces.xml; do
        [ -f "$_f" ] && printf '%s\n' "$_f"
    done
    for _d in /odm/etc /vendor/etc /my_product/etc /my_heytap/etc /system_ext/etc /product/etc; do
        [ -d "$_d" ] || continue
        find "$_d" -maxdepth 5 \( -type f -o -type l \) -name 'vendor_audio_interfaces.xml' 2>/dev/null
    done
}
# Remove only a topmost XML bind whose source was deleted (module update
# replaced work/) so it cannot hide the original vendor XML path.
for _m in $(awk '$4 ~ /\/oxyfx\// && $4 ~ /\/deleted$/ && $5 ~ /\.xml$/ {print $5}' /proc/self/mountinfo 2>/dev/null | sort -u); do
    _tr=$(awk -v m="$_m" '$5 == m {r=$4} END {print r}' /proc/self/mountinfo 2>/dev/null)
    case "$_tr" in
        *"/oxyfx/"*"/deleted")
            umount "$_m" 2>/dev/null || umount -l "$_m" 2>/dev/null
            log "unmounted stale deleted QTI xml: $_m (root=$_tr)"
            ;;
    esac
done
QTI_IFACE_LIST=$(discover_qti_ifaces | awk '!seen[$0]++' | tr '\n' ' ')
: > "$WORK/qti_ifaces.list" 2>/dev/null
if [ -n "$QTI_IFACE_LIST" ]; then
    for _f in $QTI_IFACE_LIST; do printf '%s\n' "$_f" >> "$WORK/qti_ifaces.list" 2>/dev/null; done
    log "qti interfaces discovered: $QTI_IFACE_LIST"
    probe "qti_ifaces_discovered=$QTI_IFACE_LIST"
else
    log "ERROR: no vendor_audio_interfaces.xml discovered"
    probe "qti_ifaces_discovered=NONE"
fi
if [ "$SOUNDFX_READY" = "1" ]; then
    for CFG_PATH in $QTI_IFACE_LIST; do
        [ -f "$CFG_PATH" ] || continue
        patch_qti_xml "$CFG_PATH"
        probe "qti_iface=$CFG_PATH oxyfx=$(grep -c 'oxyfx_qti' "$CFG_PATH" 2>/dev/null || true) mounted=$(awk -v p="$CFG_PATH" '$5==p {n++} END{print n+0}' /proc/1/mountinfo 2>/dev/null)"
    done
else
    log "ERROR soundfx module lib not ready - skip QTI interfaces xml patch"
fi
probe "soundfx_mounts=$(awk '$5=="/vendor/lib64/soundfx" {n++} END{print n+0}' /proc/1/mountinfo 2>/dev/null)"
probe "soundfx_top_root=$(awk '$5=="/vendor/lib64/soundfx" {r=$4} END{print r}' /proc/1/mountinfo 2>/dev/null)"
probe "soundfx_module_lib_visible=$([ -f "$SRC_DIR/libmyfx_qti.so" ] && echo 1 || echo 0)"
log "done (QTI path: vendor_audio_interfaces.xml + soundfx dir bind, no effect UUID/apply chain, no framework xml touch)"
exit 0
