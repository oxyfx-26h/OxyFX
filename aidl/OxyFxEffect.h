#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <aidl/android/hardware/audio/effect/BnEffect.h>
#include <aidl/android/hardware/common/fmq/SynchronizedReadWrite.h>
#include <aidl/android/media/audio/common/AudioMode.h>
#include <aidl/android/media/audio/common/AudioSource.h>
#include <fmq/AidlMessageQueue.h>
#include <fmq/EventFlag.h>

#include "myfx_dsp.h"

namespace aidl::android::hardware::audio::effect {

class OxyFxEffect final : public BnEffect {
  public:
    static Descriptor makeDescriptor();

    OxyFxEffect();
    ~OxyFxEffect() override;

    ndk::ScopedAStatus open(const Parameter::Common& common,
                            const std::optional<Parameter::Specific>& specific,
                            IEffect::OpenEffectReturn* ret) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus getDescriptor(Descriptor* desc) override;
    ndk::ScopedAStatus command(CommandId command) override;
    ndk::ScopedAStatus getState(State* state) override;
    ndk::ScopedAStatus setParameter(const Parameter& param) override;
    ndk::ScopedAStatus getParameter(const Parameter::Id& id, Parameter* param) override;
    ndk::ScopedAStatus reopen(IEffect::OpenEffectReturn* ret) override;

  private:
    using StatusMQ = ::android::AidlMessageQueue<
            IEffect::Status,
            ::aidl::android::hardware::common::fmq::SynchronizedReadWrite>;
    using DataMQ = ::android::AidlMessageQueue<
            float, ::aidl::android::hardware::common::fmq::SynchronizedReadWrite>;

    void workerLoop();
    void processOnceLocked();
    void fillOpenReturnLocked(IEffect::OpenEffectReturn* ret);
    void loadPresetLocked(bool force);
    void stopWorkerLocked();
    void startWorkerLocked();
    void wakeWorker();
    void resetQueuesLocked();

    std::mutex mLock;
    std::atomic<State> mState{State::INIT};

    Parameter::Common mCommon{};
    Parameter::VolumeStereo mVolume{};
    std::vector<aidl::android::media::audio::common::AudioDeviceDescription> mDevices;
    aidl::android::media::audio::common::AudioMode mMode =
            aidl::android::media::audio::common::AudioMode::NORMAL;
    aidl::android::media::audio::common::AudioSource mSource =
            aidl::android::media::audio::common::AudioSource::DEFAULT;

    std::shared_ptr<StatusMQ> mStatusMQ;
    std::shared_ptr<DataMQ> mInputMQ;
    std::shared_ptr<DataMQ> mOutputMQ;
    ::android::hardware::EventFlag* mEventFlag = nullptr;
    std::vector<float> mWork;

    int mChannels = 2;
    int mSampleRate = 48000;

    myfx_t* mDsp = nullptr;
    int mPreset = 1;
    char mPresetTxt[32] = {0};
    uint32_t mPollAcc = 0;

    std::thread mThread;
    std::mutex mThreadLock;
    std::condition_variable mThreadCv;
    bool mExit = false;
    bool mThreadStarted = false;
};

}  // namespace aidl::android::hardware::audio::effect
