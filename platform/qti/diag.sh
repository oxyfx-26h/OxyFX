#!/system/bin/sh
# OxyFX diagnostic helper.  Run: su -c 'sh /data/adb/modules/oxyfx/diag.sh'
echo "== now =="
date '+%F %T'
echo "== module.prop =="
grep -E '^(version|versionCode)=' /data/adb/modules/oxyfx/module.prop 2>&1

echo "== activation state (init namespace) =="
echo "self_mnt_ns=$(readlink /proc/self/ns/mnt 2>/dev/null)"
echo "init_mnt_ns=$(readlink /proc/1/ns/mnt 2>/dev/null)"
echo "soundfx_mountinfo=$(grep -c ' /vendor/lib64/soundfx ' /proc/1/mountinfo 2>/dev/null)"
ls -lZ /proc/1/root/vendor/lib64/soundfx/libmyfx_qti.so 2>&1
for f in /proc/1/root/vendor/etc/audio/vendor_audio_interfaces.xml /proc/1/root/odm/etc/audio/vendor_audio_interfaces.xml /proc/1/root/vendor/etc/vendor_audio_interfaces.xml; do
    [ -f "$f" ] || continue
    echo "--- $f"; grep -n 'oxyfx_qti' "$f" 2>&1 | head -5
done
echo "== activate.log tail =="
tail -n 40 /data/adb/modules/oxyfx/work/activate.log 2>&1
echo "== boot.log =="
cat /data/adb/modules/oxyfx/work/boot.log 2>&1
echo "== audiohal shared dir =="
ls -ldZ /data/vendor/audiohal 2>&1
ls -lZ /data/vendor/audiohal 2>&1
echo "== preset =="
cat /data/vendor/audiohal/oxyfx_preset 2>&1
echo "== HAL process / SELinux domain / maps =="
for p in $(pidof android.hardware.audio.service-aidl.mediatek 2>/dev/null); do
    echo "--- pid=$p"
    tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null; echo
    echo -n "selinux="; cat /proc/$p/attr/current 2>&1
    echo "--- maps (myfx/core/effect)"
    grep -E 'libmyfx_qti|audio\.core-impl|audio\.effect\.aidl-impl|libcutils' /proc/$p/maps 2>&1 | head -20
    echo "--- maps myfx exact lines"
    grep -n 'libmyfx_qti' /proc/$p/maps 2>&1 | head -5
done
echo "== audio processes =="
ps -A 2>/dev/null | grep -iE 'audio.*service|audioserver|effect' | head -15
echo "== hook status (audiohal) =="
ls -lZ /data/vendor/audiohal/oxyfx_hook_status /data/vendor/audiohal/oxyfx_hook.log /data/vendor/audiohal/oxyfx_aidl.log 2>&1
cat /data/vendor/audiohal/oxyfx_hook_status 2>&1
echo "== hook log (audiohal) =="
cat /data/vendor/audiohal/oxyfx_hook.log 2>&1 | tail -100
echo "== aidl log (audiohal) =="
cat /data/vendor/audiohal/oxyfx_aidl.log 2>&1 | tail -40
echo "== lib files =="
ls -lZ /proc/1/root/vendor/lib64/soundfx/libmyfx_qti.so 2>&1
echo "== mounts =="
mount 2>/dev/null | grep -E 'soundfx|audio_effects'
echo "== HAL config actually read (/vendor/etc/audio_effects_config.xml) =="
ls -lZ /proc/1/root/vendor/etc/audio_effects_config.xml 2>&1
grep -n -B1 -A1 -E 'oxyfx_qti|oxyfx_aidl|preset_reverb' /proc/1/root/vendor/etc/audio_effects_config.xml 2>&1 | head -30
echo "== any stale <apply> (must be EMPTY; a stale apply mutes audio) =="
for f in /proc/1/root/vendor/etc/audio_effects_config.xml /proc/1/root/odm/etc/audio_effects_config.xml /proc/1/root/vendor/etc/audio_effects.xml /proc/1/root/system/etc/audio_effects.xml; do
    echo "--- $f"; grep -n 'apply effect="preset_reverb"' "$f" 2>&1 | head -5
done
echo "== hook patch result (must show transfer) =="
grep -E 'symbol transfer|HOOK_INSTALLED|LAYER_READY|LAYER_HDR_WAIT|FIRST_BUFFER|PRESET_FILE|PRESET_SWITCH|DSP_STAT|HOOK_INSTALL_FAILED|symbol NOT FOUND' /data/vendor/audiohal/oxyfx_hook.log 2>&1 | tail -30
echo "== ODM legacy config =="
grep -n -E 'oxyfx_aidl|preset_reverb' /proc/1/root/odm/etc/audio_effects_config.xml 2>&1 | head -12
echo "== framework audio_effects.xml =="
for f in /proc/1/root/vendor/etc/audio_effects.xml /proc/1/root/system/etc/audio_effects.xml; do
    echo "--- $f"; grep -n -B1 -A1 -E 'oxyfx_aidl|preset_reverb' "$f" 2>&1 | head -20
done
echo "== dumpsys media.audio_flinger (effect lines) =="
dumpsys media.audio_flinger 2>/dev/null | grep -iE 'oxyfx|preset_reverb|effect' | head -60
echo "== logcat OxyFXHook (since boot) =="
logcat -d 2>/dev/null | grep -E 'OxyFXHook|OxyFXAidl|HOOK_INSTALLED|STREAM_PATCHED|STREAM_READY|LAYER_READY|FIRST_BUFFER|transfer|VTABLE_PATCH|LIB_LOADED' | tail -120
echo "== logcat EffectFactory / EffectConfig / dlopen errors =="
logcat -d 2>/dev/null | grep -iE 'AHAL_EffectConfig|EffectConfig|can not find type UUID|EffectFactory|audio_effects_config|libmyfx|dlopen failed|cannot locate|OxyFX' | tail -160
echo "== logcat crash/service =="
logcat -d -t 4000 2>/dev/null | grep -iE 'Fatal signal|tombstone|DEBUG  |crash|android.hardware.audio.service|audio.service-aidl' | tail -80
echo "== QTI HAL process (audiohalservice.qti) =="
for p in $(pidof audiohalservice.qti 2>/dev/null); do
    echo "--- QTI pid=$p"
    tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null; echo
    echo -n "selinux="; cat /proc/$p/attr/current 2>&1
    echo "--- maps libmyfx_qti / libaudiocorehal.qti"
    grep -E 'libmyfx_qti|libaudiocorehal.qti|libSuperSound3' /proc/$p/maps 2>&1 | head -20
    echo "--- QTI namespace view of interfaces xml and lib"
    grep -n 'libmyfx_qti' /proc/$p/root/vendor/etc/audio/vendor_audio_interfaces.xml 2>&1
    ls -lZ /proc/$p/root/vendor/lib64/soundfx/libmyfx_qti.so /proc/$p/root/vendor/lib64/soundfx/libSuperSound3.so 2>&1
done
echo "== QTI interfaces mounts =="
echo "-- init /proc/1/mountinfo --"
grep -E 'vendor_audio_interfaces|soundfx' /proc/1/mountinfo 2>/dev/null
echo "-- current shell --"
mount 2>/dev/null | grep -E 'vendor_audio_interfaces|soundfx'
echo "== logcat OxyFXQti (since boot) =="
logcat -d 2>/dev/null | grep -E 'OxyFXQti|libmyfx_qti' | tail -120

echo "== diag done =="
