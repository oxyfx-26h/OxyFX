#include "OxyFxEffect.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <unistd.h>

#include <android/log.h>

#include <aidl/android/hardware/audio/effect/DefaultExtension.h>
#include <aidl/android/media/audio/common/AudioUuid.h>
#include <Utils.h>

extern "C" void oxyfx_dbg(const char* fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;
    __android_log_print(ANDROID_LOG_ERROR, "OxyFXAidl", "%s", line);
}

#ifndef MYFX_PRESET_FILE
#define MYFX_PRESET_FILE "/data/misc/audio/oxyfx_preset"
#endif

using aidl::android::hardware::audio::effect::DefaultExtension;
using aidl::android::hardware::audio::effect::Descriptor;
using aidl::android::hardware::audio::effect::OxyFxEffect;
using aidl::android::hardware::audio::effect::Flags;
using aidl::android::hardware::audio::effect::IEffect;
using aidl::android::hardware::audio::effect::Parameter;
using aidl::android::hardware::audio::effect::VendorExtension;
using aidl::android::media::audio::common::AudioDeviceDescription;
using aidl::android::media::audio::common::AudioMode;
using aidl::android::media::audio::common::AudioSource;
using aidl::android::media::audio::common::AudioUuid;

static AudioUuid makeOxyUuid() {
    AudioUuid u;
    u.timeLow = 0x7b3e9a12;
    u.timeMid = 0x4c1d;
    u.timeHiAndVersion = 0x4f6e;
    u.clockSeq = 0x9a2b;
    u.node = {0x0c, 0x1d, 0x2e, 0x3f, 0x4a, 0x5b};
    return u;
}

static bool readPresetText(char* out, size_t outsz) {
    char buf[32];
    int fd = open(MYFX_PRESET_FILE, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    char* p = buf;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    char* e = p;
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

static int presetIndexFromText(const char* p) {
    int idx = myfx_preset_find(p);
    if (idx >= 0) return idx;
    char* end = nullptr;
    long v = strtol(p, &end, 10);
    if (end != p && v >= 0 && v < myfx_preset_count()) return (int)v;
    return -1;
}

extern "C" binder_exception_t createEffect(const AudioUuid* in_impl_uuid,
                                           std::shared_ptr<IEffect>* instanceSpp) {
    const AudioUuid uuid = makeOxyUuid();
    if (!in_impl_uuid || *in_impl_uuid != uuid || !instanceSpp) return EX_ILLEGAL_ARGUMENT;
    oxyfx_dbg("createEffect: constructing V3 self-contained object\n");
    *instanceSpp = ndk::SharedRefBase::make<OxyFxEffect>();
    oxyfx_dbg("createEffect: object ready\n");
    return EX_NONE;
}

extern "C" binder_exception_t queryEffect(const AudioUuid* in_impl_uuid,
                                          Descriptor* _aidl_return) {
    const AudioUuid uuid = makeOxyUuid();
    if (!in_impl_uuid || *in_impl_uuid != uuid || !_aidl_return) return EX_ILLEGAL_ARGUMENT;
    *_aidl_return = OxyFxEffect::makeDescriptor();
    return EX_NONE;
}

extern "C" binder_exception_t destroyEffect(const std::shared_ptr<IEffect>& instanceSp) {
    return instanceSp ? EX_NONE : EX_ILLEGAL_ARGUMENT;
}

namespace aidl::android::hardware::audio::effect {

Descriptor OxyFxEffect::makeDescriptor() {
    Descriptor d;
    const AudioUuid uuid = makeOxyUuid();
    d.common.id.type = uuid;
    d.common.id.uuid = uuid;
    d.common.id.proxy = std::nullopt;
    d.common.flags.type = Flags::Type::POST_PROC;
    d.common.flags.insert = Flags::Insert::LAST;
    d.common.flags.bypass = false;
    d.common.name = "OxyFX Global";
    d.common.implementor = "OxyFX";
    return d;
}

OxyFxEffect::OxyFxEffect() {
    // Keep construction side-effect free: no file I/O, no locking, no threads
    // here. createEffect() runs in the audio HAL's binder thread; anything that
    // blocks here freezes AudioFlinger's createEffect_l() and the player.
    mVolume.left = 1.0f;
    mVolume.right = 1.0f;
}

OxyFxEffect::~OxyFxEffect() {
    {
        std::lock_guard lg(mLock);
        stopWorkerLocked();
        if (mEventFlag) {
            ::android::hardware::EventFlag::deleteEventFlag(&mEventFlag);
            mEventFlag = nullptr;
        }
        if (mDsp) {
            myfx_destroy(mDsp);
            mDsp = nullptr;
        }
    }
}

void OxyFxEffect::loadPresetLocked(bool force) {
    char buf[32] = {0};
    if (!readPresetText(buf, sizeof(buf))) return;
    if (!force && strncmp(buf, mPresetTxt, sizeof(mPresetTxt) - 1) == 0) return;
    strncpy(mPresetTxt, buf, sizeof(mPresetTxt) - 1);
    mPresetTxt[sizeof(mPresetTxt) - 1] = '\0';
    int idx = presetIndexFromText(buf);
    if (idx >= 0 && idx != mPreset) mPreset = idx;
    if (mDsp) myfx_set_preset(mDsp, mPreset);
}

void OxyFxEffect::wakeWorker() {
    if (mEventFlag) {
        // kEventFlagNotEmpty (bit0) for old HALs, kEventFlagDataMqNotEmpty (bit11) for v2+
        (void)mEventFlag->wake(1u | (1u << 11));
    }
    mThreadCv.notify_all();
}

void OxyFxEffect::startWorkerLocked() {
    if (mThreadStarted) return;
    mExit = false;
    mThreadStarted = true;
    mThread = std::thread(&OxyFxEffect::workerLoop, this);
}

void OxyFxEffect::stopWorkerLocked() {
    if (!mThreadStarted) return;
    {
        std::lock_guard lg(mThreadLock);
        mExit = true;
    }
    wakeWorker();
    if (mThread.joinable()) mThread.join();
    mThreadStarted = false;
}

void OxyFxEffect::fillOpenReturnLocked(IEffect::OpenEffectReturn* ret) {
    if (!ret || !mStatusMQ || !mInputMQ || !mOutputMQ) return;
    ret->statusMQ = mStatusMQ->dupeDesc();
    ret->inputDataMQ = mInputMQ->dupeDesc();
    ret->outputDataMQ = mOutputMQ->dupeDesc();
}

void OxyFxEffect::resetQueuesLocked() {
    if (!mStatusMQ || !mInputMQ || !mOutputMQ) return;
    IEffect::Status st{};
    while (mStatusMQ->availableToRead()) {
        if (!mStatusMQ->read(&st, 1)) break;
    }
    size_t avail = mInputMQ->availableToRead();
    if (avail && !mWork.empty()) {
        while (avail) {
            size_t n = std::min(avail, mWork.size());
            if (!mInputMQ->read(mWork.data(), n)) break;
            avail -= n;
        }
    }
}

ndk::ScopedAStatus OxyFxEffect::open(const Parameter::Common& common,
                                     const std::optional<Parameter::Specific>& specific,
                                     IEffect::OpenEffectReturn* ret) {
    if (!ret) return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
    std::lock_guard lg(mLock);
    oxyfx_dbg("open: state=%d inFrames=%d outFrames=%d pcm=%d/%d\n", (int)mState.load(),
              common.input.frameCount, common.output.frameCount,
              (int)common.input.base.format.pcm, (int)common.output.base.format.pcm);
    if (mState.load() != State::INIT) {
        fillOpenReturnLocked(ret);
        return ndk::ScopedAStatus::ok();
    }

    mCommon = common;
    int inCh = aidl::android::hardware::audio::common::getChannelCount(
            common.input.base.channelMask);
    int outCh = aidl::android::hardware::audio::common::getChannelCount(
            common.output.base.channelMask);
    if (inCh <= 0) inCh = 2;
    if (outCh <= 0) outCh = inCh;
    mChannels = inCh;
    int sr = (int)common.input.base.sampleRate;
    mSampleRate = sr > 0 ? sr : 48000;

    size_t inSamples = (size_t)std::max<int64_t>(common.input.frameCount, 1) * (size_t)inCh;
    size_t outSamples = (size_t)std::max<int64_t>(common.output.frameCount, 1) * (size_t)outCh;
    if (inSamples < 1024) inSamples = 1024;
    if (outSamples < 1024) outSamples = 1024;
    mWork.assign(std::max(inSamples, outSamples), 0.0f);

    mStatusMQ = std::make_shared<StatusMQ>(1, true);
    mInputMQ = std::make_shared<DataMQ>(inSamples);
    mOutputMQ = std::make_shared<DataMQ>(outSamples);
    if (!mStatusMQ->isValid() || !mInputMQ->isValid() || !mOutputMQ->isValid()) {
        oxyfx_dbg("open: FMQ invalid s=%d i=%d o=%d\n", mStatusMQ->isValid(),
                  mInputMQ->isValid(), mOutputMQ->isValid());
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    if (!mEventFlag) {
        ::android::status_t es = ::android::hardware::EventFlag::createEventFlag(
                mStatusMQ->getEventFlagWord(), &mEventFlag);
        if (es != ::android::OK) mEventFlag = nullptr;
    }
    loadPresetLocked(true);
    if (!mDsp) mDsp = myfx_create((uint32_t)mSampleRate, mPreset);
    loadPresetLocked(false);
    fillOpenReturnLocked(ret);
    // ColorOS 16's postprocess chain can skip/vary the legacy ENABLE semantics.
    // Report PROCESSING as soon as queues are live so EffectHalAidl::process()
    // never bails out with -ENODATA (which mutes the entire chain), and keep
    // the worker already running; ENABLE/STOP still transition state normally.
     mState.store(State::PROCESSING);
    startWorkerLocked();
    oxyfx_dbg("open: done state=PROCESSING sr=%d ch=%d dsp=%p\n", mSampleRate, mChannels, (void*)mDsp);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus OxyFxEffect::close() {
    std::lock_guard lg(mLock);
    oxyfx_dbg("close: state=%d\n", (int)mState.load());
    if (mState.load() == State::INIT) return ndk::ScopedAStatus::ok();
    mState.store(State::INIT);
    stopWorkerLocked();
    resetQueuesLocked();
    if (mEventFlag) {
        ::android::hardware::EventFlag::deleteEventFlag(&mEventFlag);
        mEventFlag = nullptr;
    }
    mStatusMQ.reset();
    mInputMQ.reset();
    mOutputMQ.reset();
    if (mDsp) {
        myfx_destroy(mDsp);
        mDsp = nullptr;
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus OxyFxEffect::getDescriptor(Descriptor* desc) {
    if (!desc) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    *desc = makeDescriptor();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus OxyFxEffect::command(CommandId command) {
    std::lock_guard lg(mLock);
    oxyfx_dbg("command: id=%d state=%d\n", (int)command, (int)mState.load());
    switch (command) {
        case CommandId::START:
            if (mState.load() != State::INIT) {
                mState.store(State::PROCESSING);
                wakeWorker();
            }
            break;
        case CommandId::STOP:
            if (mState.load() != State::INIT) {
                mState.store(State::IDLE);
                wakeWorker();
            }
            break;
        case CommandId::RESET:
            if (mState.load() != State::INIT) {
                mState.store(State::IDLE);
                resetQueuesLocked();
                wakeWorker();
            }
            break;
        default:
            break;
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus OxyFxEffect::getState(State* state) {
    if (!state) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    *state = mState.load();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus OxyFxEffect::setParameter(const Parameter& param) {
    std::lock_guard lg(mLock);
    switch (param.getTag()) {
        case Parameter::common:
            mCommon = param.get<Parameter::common>();
            break;
        case Parameter::volumeStereo:
            mVolume = param.get<Parameter::volumeStereo>();
            break;
        case Parameter::deviceDescription:
            mDevices = param.get<Parameter::deviceDescription>();
            break;
        case Parameter::mode:
            mMode = param.get<Parameter::mode>();
            break;
        case Parameter::source:
            mSource = param.get<Parameter::source>();
            break;
        case Parameter::specific:
            // Accept the default/vendor extension payload without rejecting it:
            // a rejected parameter aborts the whole postprocess chain on ColorOS.
            break;
        default:
            break;
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus OxyFxEffect::getParameter(const Parameter::Id& id, Parameter* param) {
    if (!param) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    std::lock_guard lg(mLock);
    if (id.getTag() == Parameter::Id::commonTag) {
        switch (id.get<Parameter::Id::commonTag>()) {
            case Parameter::common:
                param->set<Parameter::common>(mCommon);
                return ndk::ScopedAStatus::ok();
            case Parameter::volumeStereo:
                param->set<Parameter::volumeStereo>(mVolume);
                return ndk::ScopedAStatus::ok();
            case Parameter::deviceDescription:
                param->set<Parameter::deviceDescription>(mDevices);
                return ndk::ScopedAStatus::ok();
            case Parameter::mode:
                param->set<Parameter::mode>(mMode);
                return ndk::ScopedAStatus::ok();
            case Parameter::source:
                param->set<Parameter::source>(mSource);
                return ndk::ScopedAStatus::ok();
            default:
                break;
        }
    }
    VendorExtension ext;
    DefaultExtension def;
    def.bytes = {};
    if (ext.extension.setParcelable(def) != STATUS_OK) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    Parameter::Specific specific;
    specific.set<Parameter::Specific::vendorEffect>(ext);
    param->set<Parameter::specific>(specific);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus OxyFxEffect::reopen(IEffect::OpenEffectReturn* ret) {
    if (!ret) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    std::lock_guard lg(mLock);
    if (mState.load() == State::INIT || !mStatusMQ || !mInputMQ || !mOutputMQ) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    fillOpenReturnLocked(ret);
    return ndk::ScopedAStatus::ok();
}

void OxyFxEffect::workerLoop() {
    pthread_setname_np(pthread_self(), "OxyFX");
    while (true) {
        {
            std::lock_guard lg(mThreadLock);
            if (mExit) return;
        }
        bool did = false;
        {
            std::lock_guard lg(mLock);
            State s = mState.load();
            if ((s == State::PROCESSING || s == State::DRAINING) && mInputMQ && mOutputMQ &&
                mStatusMQ) {
                did = false;
                size_t inAvail = mInputMQ->availableToRead();
                size_t outAvail = mOutputMQ->availableToWrite();
                size_t n = std::min({inAvail, outAvail, mWork.size()});
                if (n > 0) {
                    if (mInputMQ->read(mWork.data(), n)) {
                        // Always pass the input through unchanged first; DSP only
                        // modifies it when enabled and stereo.
                        if (mDsp && mPreset != 0 && mChannels == 2 && (n % 2) == 0) {
                            mPollAcc += (uint32_t)n;
                            if (mPollAcc >= 16384) {
                                mPollAcc = 0;
                                loadPresetLocked(false);
                            }
                            myfx_process(mDsp, mWork.data(), n / 2);
                        }
                        if (!mOutputMQ->write(mWork.data(), n)) {
                            oxyfx_dbg("worker: output write failed n=%zu\n", n);
                        }
                        IEffect::Status st;
                        st.status = STATUS_OK;
                        st.fmqConsumed = (int32_t)n;
                        st.fmqProduced = (int32_t)n;
                        (void)mStatusMQ->write(&st, 1);
                        did = true;
                    }
                }
            }
        }
        if (did) continue;
        if (mEventFlag) {
            uint32_t efState = 0;
            // Wait for either legacy or v2+ "data MQ not empty" bit, with a short
            // timeout so correctness never depends on the signal reaching us.
            (void)mEventFlag->wait(1u | (1u << 11), &efState, 2'000'000, false);
        } else {
            usleep(1000);
        }
    }
}

}  // namespace aidl::android::hardware::audio::effect
