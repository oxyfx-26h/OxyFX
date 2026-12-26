#pragma once

#include <atomic>

// 完整版自适应响度补偿（RawS 1.1.1 参数口径）：
// 强度（0..100%）/ 参考电平（-60..0 dBFS）/ 低音分界频率与增益 /
// 高音分界频率与增益 / 安全余量。按短时 RMS 电平决定补偿权重，
// 安静时平滑地抬高低频与高频搁架增益；声音变响时自动退回原声。
class AdaptiveLoudnessCompensator {
public:
    void setSampleRate(int sampleRate);
    void setEnabled(bool enabled);
    void setParameters(float strengthPercent, float referenceDb,
                       float lowFreqHz, float lowGainDb,
                       float highFreqHz, float highGainDb,
                       float headroomDb);
    bool isEnabled() const;
    void process(float* samples, int numFrames, int channels);
    void reset();

private:
    struct BiquadCoeffs {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
    };
    struct BiquadState {
        float z1 = 0.0f, z2 = 0.0f;
    };

    void applyPendingParameters();
    void updateShelfCoefficients();

    std::atomic<bool> pendingEnabled_{false};
    std::atomic<float> pendingStrength_{100.0f};
    std::atomic<float> pendingReference_{0.0f};
    std::atomic<float> pendingLowHz_{122.0f};
    std::atomic<float> pendingLowDb_{10.0f};
    std::atomic<float> pendingHighHz_{8000.0f};
    std::atomic<float> pendingHighDb_{4.0f};
    std::atomic<float> pendingHeadroom_{2.0f};
    std::atomic<bool> parametersDirty_{true};

    bool enabled_ = false;
    int sampleRate_ = 48000;
    float strength_ = 1.0f;
    float referenceDb_ = 0.0f;
    float lowHz_ = 122.0f;
    float lowDb_ = 10.0f;
    float highHz_ = 8000.0f;
    float highDb_ = 4.0f;
    float headroomDb_ = 2.0f;

    double energy_ = 0.0;
    float weight_ = 0.0f;
    float lowGainDbSm_ = 0.0f;
    float highGainDbSm_ = 0.0f;
    BiquadCoeffs lowCoeffs_;
    BiquadCoeffs highCoeffs_;
    BiquadState lowState_[2];
    BiquadState highState_[2];
    float safetyGain_ = 1.0f;
};
