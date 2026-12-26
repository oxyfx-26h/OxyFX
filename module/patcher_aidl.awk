# OxyFX AIDL audio_effects_config.xml patcher (v3.4.0).
#
# Adds ONLY the library + effect entry so that the HAL EffectFactory dlopens
# libmyfx_aidl.so at boot (that is what installs the PCM hook).
#
# No <apply> / <postprocess> is injected any more: an instantiated AIDL effect
# was what muted the device on v3.3.0.  The effect entry alone never creates an
# instance, but it does force the library to be loaded.
#
# Usage: awk -v uuid=<uuid> -f patcher_aidl.awk <config> > patched.xml
# SPDX-License-Identifier: Apache-2.0
BEGIN {
    added_lib = 0; added_eff = 0
    if (eff_name == "") eff_name = "preset_reverb"
    lib_line = "        <library name=\"oxyfx_aidl\" path=\"libmyfx_aidl.so\"/>"
    eff_line = "        <effect name=\"" eff_name "\" library=\"oxyfx_aidl\" uuid=\"" uuid "\"/>"
}
{
    # drop any stale injection from earlier versions (including <apply> lines)
    if ($0 ~ /oxyfx_aidl/) next
    if ($0 ~ ("effect=\"" eff_name "\"")) next

    if (!added_lib && $0 ~ /<\/libraries>/) { print lib_line; added_lib = 1 }
    if (!added_eff && $0 ~ /<\/effects>/)   { print eff_line; added_eff = 1 }
    print
}
END {
    if (!added_lib) print "ERROR: </libraries> not found" > "/dev/stderr"
    if (!added_eff) print "ERROR: </effects> not found" > "/dev/stderr"
}
