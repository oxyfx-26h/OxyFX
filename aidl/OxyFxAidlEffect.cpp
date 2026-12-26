// OxyFX AIDL effect front-end for ColorOS 16 (Android 16, effect HAL V3).
//
// Architecture is matched to the ColorOS ROM's own Oplus effect libraries
// (libOplusAudioxAidl.so / libOplusSpatializerAidl.so), not to a generic AOSP
// effect built against the platform stub:
//   * self-contained AIDL V3 stubs (BnEffect/IEffect + parcel marshalling are
//     compiled into this .so; no NEEDED on platform effect-V3-ndk.so);
//   * BnEffect carries handleShellCommand + getInterfaceVersion/hash, giving
//     the same 0x98 vtable size as the ROM's platform effect-V3 library;
//   * IEffect state machine, worker thread and FMQ queues come from EffectImpl.
//
// OxyFX only supplies the descriptor, the vendor parameter pass-through and the
// DSP process callback.  Preset hot-switch reads /data/vendor/audiohal/oxyfx_preset.

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <unistd.h>
#include <cmath>

#include <android/log.h>

#include <aidl/android/hardware/audio/effect/DefaultExtension.h>
#include <aidl/android/hardware/audio/effect/Descriptor.h>
#include <aidl/android/hardware/audio/effect/Flags.h>
#include <aidl/android/hardware/audio/effect/Parameter.h>
#include <aidl/android/hardware/audio/effect/VendorExtension.h>
#include <aidl/android/media/audio/common/AudioUuid.h>

#include "Utils.h"
#include "effect-impl/EffectContext.h"
#include "effect-impl/EffectImpl.h"

extern "C" {
#include "myfx_dsp.h"
}

#ifndef MYFX_PRESET_FILE
#define MYFX_PRESET_FILE "/data/vendor/audiohal/oxyfx_preset"
#endif

using ::aidl::android::hardware::audio::common::getChannelCount;
using ::aidl::android::hardware::audio::effect::CommandId;
using ::aidl::android::hardware::audio::effect::DefaultExtension;
using ::aidl::android::hardware::audio::effect::Descriptor;
using ::aidl::android::hardware::audio::effect::EffectContext;
using ::aidl::android::hardware::audio::effect::EffectImpl;
using ::aidl::android::hardware::audio::effect::Flags;
using ::aidl::android::hardware::audio::effect::IEffect;
using ::aidl::android::hardware::audio::effect::Parameter;
using ::aidl::android::hardware::audio::effect::RetCode;
using ::aidl::android::hardware::audio::effect::VendorExtension;
using ::aidl::android::media::audio::common::AudioUuid;

namespace {

void dbg(const char* fmt, ...) {
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    __android_log_print(ANDROID_LOG_ERROR, "OxyFXAidl", "%s", line);
    // The audio HAL runs in a vendor domain; logcat is sometimes unreadable from
    // a root shell, so also append to the pre-created world-writable debug files.
    static const char* kFiles[] = {
            "/data/vendor/audiohal/oxyfx_aidl.log",
    };
    for (const char* path : kFiles) {
        int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
        if (fd < 0) continue;
        char out[360];
        int m = snprintf(out, sizeof(out), "%.*s\n", n > 255 ? 255 : n, line);
        if (m > 0) (void)write(fd, out, (size_t)m);
        close(fd);
    }
}

AudioUuid makeOxyUuid() {
    AudioUuid u;
    u.timeLow = 0x7b3e9a12;
    u.timeMid = 0x4c1d;
    u.timeHiAndVersion = 0x4f6e;
    u.clockSeq = 0x9a2b;
    u.node = {0x0c, 0x1d, 0x2e, 0x3f, 0x4a, 0x5b};
    return u;
}

// Type UUID for effect name "preset_reverb" as defined by the ROM effect HAL's
// getEffectTypeUuidPresetReverb()/Descriptor::EFFECT_TYPE_UUID_PRESET_REVERB
// (read from this ROM: 47382d60-ddd8-11db-bf3a-0002a5d5c51b).  HAL's config
// parser looks up <effect name="preset_reverb"> in its name->type map and
// validates the descriptor's Identity.type against this value.
AudioUuid makePresetReverbTypeUuid() {
    AudioUuid u;
    u.timeLow = 0x47382d60;
    u.timeMid = 0xddd8;
    u.timeHiAndVersion = 0x11db;
    u.clockSeq = 0xbf3a;
    u.node = {0x00, 0x02, 0xa5, 0xd5, 0xc5, 0x1b};
    return u;
}

Descriptor makeDescriptor() {
    Descriptor d;
    const AudioUuid uuid = makeOxyUuid();
    d.common.id.type = makePresetReverbTypeUuid();
    d.common.id.uuid = uuid;
    d.common.id.proxy = std::nullopt;
    d.common.flags.type = Flags::Type::POST_PROC;
    d.common.flags.insert = Flags::Insert::LAST;
    d.common.flags.bypass = false;
    d.common.cpuLoad = 5;
    d.common.memoryUsage = 5;
    d.common.name = "OxyFX Global";
    d.common.implementor = "OxyFX";
    return d;
}

bool readPresetText(char* out, size_t outsz) {
    char buf[32];
    int fd = open(MYFX_PRESET_FILE, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    char* p = buf;
    char* e;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    e = p;
    while (*e && *e != '\n' && *e != '\r' && *e != ' ' && *e != '\t') e++;
    *e = '\0';
    if (*p == '\0' || outsz == 0) return false;
    size_t i = 0;
    while (p[i] && i + 1 < outsz) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
    return true;
}

int presetIndexFromText(const char* p) {
    int idx = myfx_preset_find(p);
    if (idx >= 0) return idx;
    char* end = nullptr;
    long v = strtol(p, &end, 10);
    if (end != p && v >= 0 && v < myfx_preset_count()) return (int)v;
    return -1;
}

class OxyContext final : public EffectContext {
  public:
    explicit OxyContext(const Parameter::Common& common)
        : EffectContext(1 /* statusMqDepth */, common) {
        const auto& in = common.input.base;
        const auto& out = common.output.base;
        const int inCh = static_cast<int>(getChannelCount(in.channelMask));
        const int outCh = static_cast<int>(getChannelCount(out.channelMask));
        sampleRate_ = in.sampleRate > 0 ? in.sampleRate : 48000;
        dbg("ctx: sr=%d ch=%d/%d frames=%lld/%lld pcm=%d/%d", sampleRate_, inCh,
            outCh, (long long)common.input.frameCount, (long long)common.output.frameCount,
            (int)in.format.pcm, (int)out.format.pcm);
        // Process on the stereo output buffer even if ColorOS reports a different
        // input channel layout; only a non-stereo output is unsupported.
        channels_ = (outCh == 2) ? 2 : 0;
        if (inCh != outCh) {
            dbg("ctx: channel layout mismatch in=%d out=%d -> %s", inCh, outCh,
                channels_ == 2 ? "stereo out" : "passthrough");
        }

        // Default to 清澈人声 (3), never to 0 ("off"): if reading the preset
        // file is blocked by SELinux in the vendor HAL domain, the effect must
        // still do something audible instead of silently bypassing.
        preset_ = 3;
        char text[32] = {0};
        if (readPresetText(text, sizeof(text))) {
            int idx = presetIndexFromText(text);
            if (idx >= 0) {
                preset_ = idx;
                strncpy(presetText_, text, sizeof(presetText_) - 1);
                dbg("ctx: preset file '%s' -> index %d", presetText_, preset_);
            } else {
                dbg("ctx: preset file '%s' unknown, fallback %d", text, preset_);
            }
        } else {
            dbg("ctx: preset read failed errno=%d, fallback %d", errno, preset_);
        }
        if (channels_ == 2) {
            dsp_ = myfx_create(static_cast<uint32_t>(sampleRate_), preset_);
            dbg("ctx: dsp=%p preset=%d (%s)", (void*)dsp_, preset_, myfx_preset_id(preset_));
        } else {
            dbg("ctx: channels=%d unsupported, passthrough", channels_);
        }
    }

    ~OxyContext() override {
        if (dsp_) {
            myfx_destroy(dsp_);
            dsp_ = nullptr;
        }
    }

    void process(float* buf, int samples) {
        if (dsp_ == nullptr || buf == nullptr || samples <= 0 || channels_ != 2) {
            if (blocks_ < 3) {
                ++blocks_;
                dbg("proc: skip dsp=%p buf=%p samples=%d ch=%d", (void*)dsp_, (void*)buf,
                    samples, channels_);
            }
            return;  // in-place buffer already carries input = passthrough
        }
        // Hot-switch: check the preset file once every few blocks, RT-safe enough
        // at this cadence and avoids missing a user tap from the WebUI.
        if ((++blocks_ & 15) == 0) refreshPreset();
        const size_t frames = static_cast<size_t>(samples) / 2;
        if (blocks_ <= 3 || (blocks_ & 255) == 0) {
            double in_energy = 0.0;
            const int n = samples < 256 ? samples : 256;
            for (int i = 0; i < n; ++i) in_energy += (double)buf[i] * buf[i];
            dbg("proc: #%d samples=%d preset=%d(%s) rms0=%.5f", blocks_, samples, preset_,
                myfx_preset_id(preset_), sqrt(in_energy / (n > 0 ? n : 1)));
        }
        myfx_process(dsp_, buf, frames);
    }

  private:
    void refreshPreset() {
        char text[32] = {0};
        if (!readPresetText(text, sizeof(text))) return;
        if (strncmp(text, presetText_, sizeof(presetText_) - 1) == 0) return;
        const int idx = presetIndexFromText(text);
        if (idx < 0) return;
        strncpy(presetText_, text, sizeof(presetText_) - 1);
        presetText_[sizeof(presetText_) - 1] = '\0';
        if (idx != preset_) {
            preset_ = idx;
            myfx_set_preset(dsp_, preset_);
            dbg("preset -> %s (%d)", myfx_preset_id(preset_), preset_);
        }
    }

    int channels_ = 0;
    int sampleRate_ = 48000;
    int preset_ = 0;
    int blocks_ = 0;
    char presetText_[32] = {0};
    myfx_t* dsp_ = nullptr;
};

class OxyFxAidlEffect final : public EffectImpl {
  public:
    ~OxyFxAidlEffect() override { cleanUp(); }

    ndk::ScopedAStatus open(const Parameter::Common& common,
                            const std::optional<Parameter::Specific>& specific,
                            OpenEffectReturn* ret) override {
        dbg("open: in frames=%lld sr=%d pcm=%d", (long long)common.input.frameCount,
            common.input.base.sampleRate, (int)common.input.base.format.pcm);
        ndk::ScopedAStatus st = EffectImpl::open(common, specific, ret);
        if (!st.isOk()) {
            dbg("open failed: %s", st.getDescription().c_str());
            return st;
        }
        // ColorOS's postprocess path can insert the effect without sending an
        // explicit START.  Self-start so the worker is PROCESSING immediately;
        // a later framework START is a harmless no-op.
        ndk::ScopedAStatus cs = EffectImpl::command(CommandId::START);
        dbg("open ok, self-start=%s", cs.isOk() ? "ok" : cs.getDescription().c_str());
        return st;
    }

    ndk::ScopedAStatus getDescriptor(Descriptor* descriptor) override {
        if (descriptor == nullptr) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
        }
        *descriptor = makeDescriptor();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setParameterSpecific(const Parameter::Specific& specific)
            REQUIRES(mImplMutex) override {
        // Accept every specific parameter.  Presets are driven by the preset file;
        // rejecting an unknown tag here would fail IEffect::open() on some HALs
        // and mute the postprocess chain.
        dbg("setParamSpecific tag=%d", (int)specific.getTag());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getParameterSpecific(const Parameter::Id& id,
                                            Parameter::Specific* specific)
            REQUIRES(mImplMutex) override {
        if (specific == nullptr) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
        }
        VendorExtension vendor;
        DefaultExtension extension;
        (void)vendor.extension.setParcelable(extension);
        specific->set<Parameter::Specific::vendorEffect>(vendor);
        (void)id;
        return ndk::ScopedAStatus::ok();
    }

    std::shared_ptr<EffectContext> createContext(const Parameter::Common& common)
            REQUIRES(mImplMutex) override {
        if (context_) return context_;
        auto candidate = std::make_shared<OxyContext>(common);
        context_ = std::move(candidate);
        return context_;
    }

    RetCode releaseContext() REQUIRES(mImplMutex) override {
        context_.reset();
        return RetCode::SUCCESS;
    }

    std::string getEffectName() override { return "OxyFX"; }

    IEffect::Status effectProcessImpl(float* input, float* output, int samples)
            REQUIRES(mImplMutex) override {
        if (context_ == nullptr || input == nullptr || output == nullptr || samples <= 0) {
            return {STATUS_OK, 0, 0};
        }
        if (input != output) {
            std::memmove(output, input, sizeof(float) * static_cast<size_t>(samples));
        }
        // v3.0: the DSP now runs in the HAL write hook (OxyFxHalHook.cpp).
        // Keep this AIDL effect as a pure passthrough so audio is never
        // processed twice when AudioFlinger does create this effect.
        return {STATUS_OK, samples, samples};
    }

  private:
    std::shared_ptr<OxyContext> context_ GUARDED_BY(mImplMutex);
};

}  // namespace

extern "C" __attribute__((visibility("default"))) binder_exception_t createEffect(
        const AudioUuid* implementationUuid, std::shared_ptr<IEffect>* instance) {
    if (implementationUuid == nullptr || instance == nullptr) {
        return EX_ILLEGAL_ARGUMENT;
    }
    if (*implementationUuid != makeOxyUuid()) {
        return EX_ILLEGAL_ARGUMENT;
    }
    dbg("createEffect: constructing EffectImpl-based OxyFX");
    *instance = ndk::SharedRefBase::make<OxyFxAidlEffect>();
    dbg("createEffect: ok");
    return EX_NONE;
}

extern "C" __attribute__((visibility("default"))) binder_exception_t queryEffect(
        const AudioUuid* implementationUuid, Descriptor* descriptor) {
    if (implementationUuid == nullptr || descriptor == nullptr ||
        *implementationUuid != makeOxyUuid()) {
        dbg("queryEffect: UUID mismatch (got %08x-%04x-%04x-%04x) -> reject",
            implementationUuid ? implementationUuid->timeLow : 0,
            implementationUuid ? implementationUuid->timeMid : 0,
            implementationUuid ? implementationUuid->timeHiAndVersion : 0,
            implementationUuid ? implementationUuid->clockSeq : 0);
        return EX_ILLEGAL_ARGUMENT;
    }
    dbg("queryEffect: ok");
    *descriptor = makeDescriptor();
    return EX_NONE;
}