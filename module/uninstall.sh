#!/system/bin/sh
# OxyFX uninstall cleanup: undo runtime bind mounts, restore audiohal dir metadata and remove runtime files.
# Unmount/cleanup must run in init's global mount namespace, not a WebUI/root shell private namespace.
_SELF="$0"
case "$_SELF" in /*) ;; *) _SELF="$(pwd)/$_SELF" ;; esac
MODDIR=${_SELF%/*}
if [ "${OXYFX_UNINSTALL_NS:-0}" != "1" ]; then
    _self_ns=$(readlink /proc/self/ns/mnt 2>/dev/null)
    _init_ns=$(readlink /proc/1/ns/mnt 2>/dev/null)
    if [ "$_self_ns" != "$_init_ns" ] && [ -x /system/bin/nsenter ]; then
        OXYFX_UNINSTALL_NS=1 exec /system/bin/nsenter -t 1 -m -- /system/bin/sh "$_SELF" "$@"
    fi
fi
# Only unmount the soundfx overlay when it exists; the module never writes vendor/odm/system partitions.
if mount | grep -q ' /vendor/lib64/soundfx '; then
    umount /vendor/lib64/soundfx 2>/dev/null
fi
# Unmount only config bind mounts whose source is this module's work directory.
for f in /odm/etc/audio_effects_config.xml /vendor/etc/audio_effects_config.xml /system/etc/audio_effects_config.xml /odm/etc/audio_effects.xml /vendor/etc/audio_effects.xml /system/etc/audio_effects.xml /vendor/etc/audio/vendor_audio_interfaces.xml /vendor/etc/vendor_audio_interfaces.xml /odm/etc/audio/vendor_audio_interfaces.xml; do
    if mount | grep " $f " | grep -q "$MODDIR/work/"; then
        umount "$f" 2>/dev/null
    fi
done
# Also unmount config files discovered at arbitrary OEM paths (field 5 is mount point,
# field 4 contains the bind source path under $MODDIR/work/).
for f in $(grep -F "$MODDIR/work/" /proc/self/mountinfo 2>/dev/null | awk '{print $5}'); do
    umount "$f" 2>/dev/null
done
# Remove every module runtime / legacy / pending-update file outside the module directory.
rm -f /data/vendor/audiohal/oxyfx_preset /data/vendor/audiohal/oxyfx_bypass /data/vendor/audiohal/oxyfx_raws /data/vendor/audiohal/oxyfx_raws_ir.wav /data/vendor/audiohal/raws_ir.wav /data/vendor/audiohal/oxyfx_hook.log /data/vendor/audiohal/oxyfx_hook_status /data/vendor/audiohal/oxyfx_aidl.log
rm -f /data/misc/audio/oxyfx_preset /data/misc/audio/oxyfx_raws /data/misc/audio/oxyfx_raws_ir.wav /data/misc/audio/raws_ir.wav /data/misc/audio/oxyfx_aidl.log /data/misc/audio/oxyfx_hook.log /data/misc/audio/oxyfx_hook_status /data/local/tmp/oxyfx_aidl.log /data/local/tmp/oxyfx_update.zip /data/local/tmp/oxyfx_update.log /data/vendor/audio/oxyfx_aidl.log
rm -f /data/adb/oxyfx_update.zip /data/adb/oxyfx_update.log
rm -rf /data/adb/modules_update/oxyfx 2>/dev/null
# Restore /data/vendor/audiohal metadata captured at first boot (or remove it if this module created it).
_META=/data/adb/oxyfx/audiohal.meta
if [ -f "$_META" ]; then
    set -- $(cat "$_META" 2>/dev/null)
    case "$1" in
        CREATED)
            rmdir /data/vendor/audiohal 2>/dev/null
            ;;
        EXISTED)
            if [ -d /data/vendor/audiohal ] && [ -n "$2" ] && [ -n "$3" ] && [ -n "$4" ] && [ -n "$5" ]; then
                chown "$2:$3" /data/vendor/audiohal 2>/dev/null
                chmod "$4" /data/vendor/audiohal 2>/dev/null
                chcon "$5" /data/vendor/audiohal 2>/dev/null
            fi
            ;;
    esac
fi
rm -rf /data/adb/oxyfx 2>/dev/null
rm -rf "$MODDIR/work" 2>/dev/null
# Stop the audio HAL too: unmounting files alone can leave the old hooked library in its process memory until reboot.
killall android.hardware.audio.service-aidl.mediatek 2>/dev/null
killall android.hardware.audio.service-aidl.qti 2>/dev/null
killall audiohalservice.qti 2>/dev/null
killall audioserver 2>/dev/null
exit 0
