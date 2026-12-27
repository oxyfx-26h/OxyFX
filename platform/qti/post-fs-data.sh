#!/system/bin/sh
# OxyFX post-fs-data bootstrap.
# MediaTek branch runs the same v1.0 script body.
# Qualcomm QTI branch runs only when QTI core HAL files are present.
MODDIR=${0%/*}
IS_QTI=0
if [ -f /vendor/lib64/hw/libaudiocorehal.qti.so ] || [ -f /vendor/lib64/libaudiocorehal.qti.so ] || [ -f /vendor/bin/hw/audiohalservice.qti ]; then
    IS_QTI=1
fi
if [ -e /vendor/bin/hw/android.hardware.audio.service-aidl.mediatek ] && [ ! -f /vendor/lib64/hw/libaudiocorehal.qti.so ]; then
    IS_QTI=0
fi

if [ "$IS_QTI" != "1" ]; then
# OxyFX MediaTek post-fs-data:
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
i=0
while [ ! -d /vendor/lib64/soundfx ] && [ $i -lt 10 ]; do
    sleep 1
    i=$((i + 1))
done

SRC=/vendor/lib64/soundfx
MODLIB_AIDL="$MODDIR/system/vendor/lib64/soundfx/$LIBNAME_AIDL"
MERGED="$WORK/soundfx_dir"
if mount | grep -q " $SRC "; then
    echo "lib: already mounted on $SRC" >> "$LOG"
elif [ ! -d "$SRC" ]; then
    echo "lib: $SRC not found" >> "$LOG"
elif [ ! -f "$MODLIB_AIDL" ]; then
    echo "lib: MISSING AIDL lib in module ($MODLIB_AIDL)" >> "$LOG"
else
    rm -rf "$MERGED"
    mkdir -p "$MERGED" 2>>"$LOG"
    ORIG_N=$(ls "$SRC" 2>/dev/null | wc -l)
    cp -rf "$SRC"/. "$MERGED"/ 2>>"$LOG"
    # Mirror the whole module soundfx tree (libmyfx_aidl.so, libSuperSound3.so
    # and qq/ effect packages) into the bind-mounted dir.
    MODSFX="$MODDIR/system/vendor/lib64/soundfx"
    cp -rf "$MODSFX"/. "$MERGED"/ 2>>"$LOG"
    find "$MERGED" -type d -exec chmod 0755 {} + 2>/dev/null
    chmod 0644 "$MERGED/$LIBNAME_AIDL" 2>/dev/null
    chmod 0644 "$MERGED/libSuperSound3.so" 2>/dev/null
    NEW_N=$(ls "$MERGED" 2>/dev/null | wc -l)
    if [ "$NEW_N" -lt "$ORIG_N" ] || [ ! -f "$MERGED/$LIBNAME_AIDL" ] || [ ! -f "$MERGED/libSuperSound3.so" ] || [ ! -f "$MERGED/qq/index.tsv" ]; then
        echo "lib: mirror copy FAILED (orig=$ORIG_N new=$NEW_N), skip bind" >> "$LOG"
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
            if [ -e "$SRC/$LIBNAME_AIDL" ]; then
                QQN=0; [ -d "$SRC/qq" ] && QQN=$(ls "$SRC/qq" 2>/dev/null | wc -l)
                echo "lib: bind mounted, $SRC/$LIBNAME_AIDL visible (files=$NEW_N/$ORIG_N, qq=$QQN, ctx=$LCTX)" >> "$LOG"
            else
                echo "lib: bind mounted but $LIBNAME_AIDL still missing" >> "$LOG"
            fi
        else
            echo "lib: bind mount FAILED" >> "$LOG"
        fi
    fi
fi

# ------------------------------------------------- AIDL effects config
# The MTK effect HAL builds its config path as <dir>/audio_effects_config.xml
# and probes these dirs in order: /odm/etc/audio, /vendor/etc,
# /my_product/etc, /system/etc (disassembled from
# android.hardware.audio.effect.aidl-impl-mediatek.so createIEffectMTK).
# ROM has /vendor/etc/audio_effects_config.xml but NOT
# /odm/etc/audio/audio_effects_config.xml, so /vendor/etc is the one actually
# read by the HAL. Patch every existing candidate plus the legacy
# /odm/etc/audio_effects_config.xml path.
patched_any=0
CFG_LIST="/odm/etc/audio/audio_effects_config.xml /vendor/etc/audio_effects_config.xml /my_product/etc/audio_effects_config.xml /system/etc/audio_effects_config.xml /odm/etc/audio_effects_config.xml"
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

exit 0
fi

# =============================================================================
# Qualcomm QTI branch (PLK110 OnePlus 15 ColorOS 17 ROM verified)
# Runs ONLY on Qualcomm devices. MTK path above is 100% untouched.
# =============================================================================
WORK="$MODDIR/work"
LOG="${OXYFX_LOG:-$WORK/boot.log}"
mkdir -p "$WORK"
: > "$LOG"
log() { echo "$(date '+%F %T' 2>/dev/null || true) $*" >> "$LOG"; }

VER=$(grep '^version=' "$MODDIR/module.prop" 2>/dev/null | cut -d= -f2)
log "boot platform=QTI module=oxyfx version=${VER:-?} (qti transfer hook)"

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
#    there. V4A keeps its libraries and its own mount underneath; OxyFX always
#    exposes the library from the installed module version.
SRC_DIR=/vendor/lib64/soundfx
MODSFX="$MODDIR/system/vendor/lib64/soundfx"
MERGED="$WORK/soundfx_dir_qti"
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

if [ -d "$SRC_DIR" ] && [ -f "$MODSFX/libmyfx_qti.so" ] && [ -f "$MODSFX/libSuperSound3.so" ]; then
    rm -rf "$MERGED.tmp" 2>/dev/null
    mkdir -p "$MERGED.tmp"
    cp -rf "$SRC_DIR/." "$MERGED.tmp/" 2>>"$LOG"
    # Remove OxyFX-owned entries copied from V4A work_mount / an earlier mount.
    rm -rf "$MERGED.tmp/libmyfx_qti.so" "$MERGED.tmp/libSuperSound3.so" "$MERGED.tmp/qq" 2>/dev/null
    cp -rf "$MODSFX/." "$MERGED.tmp/" 2>>"$LOG"

    chmod 0755 "$MERGED.tmp" 2>/dev/null
    find "$MERGED.tmp" -type d -exec chmod 0755 {} + 2>/dev/null || true
    find "$MERGED.tmp/qq" -type f -exec chmod 0644 {} + 2>/dev/null || true
    chmod 0644 "$MERGED.tmp/libmyfx_qti.so" "$MERGED.tmp/libSuperSound3.so" 2>/dev/null || true

    # Preserve native vendor library SELinux context from a visible .so
    SAMPLE_SO=$(ls "$SRC_DIR"/*.so 2>/dev/null | head -n 1)
    SO_CTX="u:object_r:vendor_file:s0"
    if [ -n "$SAMPLE_SO" ]; then
        C=$(ls -Zd "$SAMPLE_SO" 2>/dev/null | awk '{print $1}')
        [ -n "$C" ] && [ "$C" != "?" ] && SO_CTX="$C"
    fi
    chcon -R "$SO_CTX" "$MERGED.tmp" 2>/dev/null || true

    if [ ! -f "$MERGED.tmp/libmyfx_qti.so" ] || [ ! -f "$MERGED.tmp/libSuperSound3.so" ] || [ ! -d "$MERGED.tmp/qq" ]; then
        log "ERROR soundfx merge incomplete - will not touch interfaces xml"
    else
        rm -rf "$MERGED" 2>/dev/null
        mv "$MERGED.tmp" "$MERGED" 2>/dev/null
        # Always stack above V4A / any previous bind; do NOT umount them.
        if mount -o bind "$MERGED" "$SRC_DIR" 2>>"$LOG"; then
            _vis_sha=$(sha256sum "$SRC_DIR/libmyfx_qti.so" 2>/dev/null | awk '{print $1}')
            _mod_sha=$(sha256sum "$MODSFX/libmyfx_qti.so" 2>/dev/null | awk '{print $1}')
            if [ -n "$_vis_sha" ] && [ "$_vis_sha" = "$_mod_sha" ]; then
                log "soundfx stacked bind ok (dir mirror $MERGED, ctx=$SO_CTX, top libmyfx_qti matches module sha=$_mod_sha, v4a_lib=$_had_v4a->$( [ -e "$SRC_DIR/libv4a_aidl.so" ] && echo 1 || echo 0 ))"
            else
                log "ERROR soundfx bind present but visible libmyfx_qti.so is not the module copy (vis=${_vis_sha:-none} module=${_mod_sha:-none})"
            fi
        else
            log "ERROR soundfx stacked bind failed (existing mounts left untouched, will not touch interfaces xml)"
        fi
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

    OUT="$WORK/vendor_audio_interfaces.xml.qti"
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

for CFG_PATH in \
    /vendor/etc/audio/vendor_audio_interfaces.xml \
    /odm/etc/audio/vendor_audio_interfaces.xml \
    /vendor/etc/vendor_audio_interfaces.xml; do
    if [ -f "$CFG_PATH" ]; then
        patch_qti_xml "$CFG_PATH"
    fi
done

log "done (QTI path: vendor_audio_interfaces.xml + soundfx dir bind, no effect UUID/apply chain, no framework xml touch)"
exit 0
