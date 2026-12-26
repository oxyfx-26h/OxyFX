#include "adaptive_loudness_compensation.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kReferenceSpanDb = 60.0f;   // RawS 1.1.1 ALC 的 60 dB 动态范围
constexpr float kSafetyCeiling = 0.985f;

float clampValue(float v, float lo, float hi) {
    if (!std::isfinite(v)) return lo;
    return std::max(lo, std::min(hi, v));
}

float dbToLinear(float db) {
    return std::pow(10.0f, db / 20.0f);
}
} // namespace

void AdaptiveLoudnessCompensator::setSampleRate(int sampleRate) {
    sampleRate_ = std::max(sampleRate, 8000);
    updateShelfCoefficients();
    reset();
}

void AdaptiveLoudnessCompensator::setEnabled(bool enabled) {
    pendingEnabled_.store(enabled, std::memory_order_release);
    parametersDirty_.store(true, std::memory_order_release);
}

void AdaptiveLoudnessCompensator::setParameters(float strengthPercent, float referenceDb,
                                                float lowFreqHz, float lowGainDb,
                                                float highFreqHz, float highGainDb,
                                                float headroomDb) {
    pendingStrength_.store(clampValue(strengthPercent, 0.0f, 100.0f), std::memory_order_relaxed);
    pendingReference_.store(clampValue(referenceDb, -60.0f, 0.0f), std::memory_order_relaxed);
    pendingLowHz_.store(clampValue(lowFreqHz, 20.0f, 500.0f), std::memory_order_relaxed);
    pendingLowDb_.store(clampValue(lowGainDb, 0.0f, 24.0f), std::memory_order_relaxed);
    pendingHighHz_.store(clampValue(highFreqHz, 1000.0f, 20000.0f), std::memory_order_relaxed);
    pendingHighDb_.store(clampValue(highGainDb, 0.0f, 12.0f), std::memory_order_relaxed);
    pendingHeadroom_.store(clampValue(headroomDb, 0.0f, 12.0f), std::memory_order_relaxed);
    parametersDirty_.store(true, std::memory_order_release);
}

bool AdaptiveLoudnessCompensator::isEnabled() const {
    return pendingEnabled_.load(std::memory_order_acquire);
}

void AdaptiveLoudnessCompensator::reset() {
    energy_ = 0.0;
    weight_ = 0.0f;
    lowGainDbSm_ = 0.0f;
    highGainDbSm_ = 0.0f;
    safetyGain_ = 1.0f;
    for (int ch = 0; ch < 2; ++ch) {
        lowState_[ch] = BiquadState();
        highState_[ch] = BiquadState();
    }
    updateShelfCoefficients();
}

void AdaptiveLoudnessCompensator::updateShelfCoefficients() {
    const float sr = static_cast<float>(sampleRate_);
    auto makeLowShelf = [sr](float freq, float gainDb) -> BiquadCoeffs {
        const float f = clampValue(freq, 20.0f, sr * 0.45f);
        const float A = std::pow(10.0f, clampValue(gainDb, 0.0f, 24.0f) / 40.0f);
        const float w0 = 2.0f * kPi * f / sr;
        const float cw = std::cos(w0);
        const float sw = std::sin(w0);
        const float alpha = sw * 0.5f * 1.41421356f; // shelf slope S = 1
        const float beta = 2.0f * std::sqrt(A) * alpha;
        const float a0 = (A + 1.0f) + (A - 1.0f) * cw + beta;
        const float inv = 1.0f / a0;
        BiquadCoeffs c;
        c.b0 = A * ((A + 1.0f) - (A - 1.0f) * cw + beta) * inv;
        c.b1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * cw) * inv;
        c.b2 = A * ((A + 1.0f) - (A - 1.0f) * cw - beta) * inv;
        c.a1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * cw) * inv;
        c.a2 = ((A + 1.0f) + (A - 1.0f) * cw - beta) * inv;
        return c;
    };
    auto makeHighShelf = [sr](float freq, float gainDb) -> BiquadCoeffs {
        const float f = clampValue(freq, 1000.0f, sr * 0.45f);
        const float A = std::pow(10.0f, clampValue(gainDb, 0.0f, 12.0f) / 40.0f);
        const float w0 = 2.0f * kPi * f / sr;
        const float cw = std::cos(w0);
        const float sw = std::sin(w0);
        const float alpha = sw * 0.5f * 1.41421356f; // shelf slope S = 1
        const float beta = 2.0f * std::sqrt(A) * alpha;
        const float a0 = (A + 1.0f) - (A - 1.0f) * cw + beta;
        const float inv = 1.0f / a0;
        BiquadCoeffs c;
        c.b0 = A * ((A + 1.0f) + (A - 1.0f) * cw + beta) * inv;
        c.b1 = -2.0f * A * ((A - 1.0f) + (A + 1.0f) * cw) * inv;
        c.b2 = A * ((A + 1.0f) + (A - 1.0f) * cw - beta) * inv;
        c.a1 = 2.0f * ((A - 1.0f) - (A + 1.0f) * cw) * inv;
        c.a2 = ((A + 1.0f) - (A - 1.0f) * cw - beta) * inv;
        return c;
    };
    lowCoeffs_ = makeLowShelf(lowHz_, lowGainDbSm_);
    highCoeffs_ = makeHighShelf(highHz_, highGainDbSm_);
}

void AdaptiveLoudnessCompensator::applyPendingParameters() {
    if (!parametersDirty_.exchange(false, std::memory_order_acq_rel)) return;
    const bool nextEnabled = pendingEnabled_.load(std::memory_order_acquire);
    strength_ = pendingStrength_.load(std::memory_order_relaxed) * 0.01f;
    referenceDb_ = pendingReference_.load(std::memory_order_relaxed);
    lowHz_ = pendingLowHz_.load(std::memory_order_relaxed);
    lowDb_ = pendingLowDb_.load(std::memory_order_relaxed);
    highHz_ = pendingHighHz_.load(std::memory_order_relaxed);
    highDb_ = pendingHighDb_.load(std::memory_order_relaxed);
    headroomDb_ = pendingHeadroom_.load(std::memory_order_relaxed);
    if (!enabled_ && nextEnabled) reset();
    enabled_ = nextEnabled;
}

void AdaptiveLoudnessCompensator::process(float* samples, int numFrames, int channels) {
    applyPendingParameters();
    if (!enabled_ || samples == nullptr || numFrames <= 0 || channels <= 0) return;

    const int processedChannels = std::min(channels, 2);
    const float sr = static_cast<float>(sampleRate_);
    const float smoothDb = 1.0f - std::exp(-1.0f / (0.030f * sr));
    const float safetyAttack = 1.0f - std::exp(-1.0f / (0.0015f * sr));
    const float safetyRelease = 1.0f - std::exp(-1.0f / (0.120f * sr));
    const float maxGainDb = std::max(lowDb_, highDb_);

    // 每 32 帧更新一次响度检测、权重与搁架系数，避免逐样本重复计算。
    constexpr int kControlBlock = 32;
    for (int blockStart = 0; blockStart < numFrames; blockStart += kControlBlock) {
        const int blockFrames = std::min(kControlBlock, numFrames - blockStart);
        const float blockSeconds = static_cast<float>(blockFrames) / sr;

        double blockPower = 0.0;
        for (int f = 0; f < blockFrames; ++f) {
            const int base = (blockStart + f) * channels;
            for (int ch = 0; ch < processedChannels; ++ch) {
                float x = samples[base + ch];
                if (!std::isfinite(x)) x = 0.0f;
                blockPower += static_cast<double>(x) * static_cast<double>(x);
            }
        }
        blockPower /= static_cast<double>(blockFrames * processedChannels);

        // 短时 RMS：感知上升约 30 ms，回落约 350 ms。句子间的安静不会让
        // 补偿忽大忽小，突然变响时也会及时退回原声。
        const float energySmooth = blockPower > energy_
            ? 1.0f - std::exp(-blockSeconds / 0.030f)
            : 1.0f - std::exp(-blockSeconds / 0.350f);
        energy_ += (blockPower - energy_) * static_cast<double>(energySmooth);

        const float levelDb = 10.0f * std::log10(static_cast<float>(energy_) + 1e-12f);
        const float deficit = clampValue((referenceDb_ - levelDb) / kReferenceSpanDb, 0.0f, 1.0f);
        const float targetWeight = deficit * strength_;
        // 权重平滑：上升约 20 ms（及时补足），回落约 260 ms（自然收尾）。
        const float weightSmooth = targetWeight > weight_
            ? 1.0f - std::exp(-blockSeconds / 0.020f)
            : 1.0f - std::exp(-blockSeconds / 0.260f);
        weight_ += (targetWeight - weight_) * weightSmooth;

        const float targetLowDb = weight_ * lowDb_;
        const float targetHighDb = weight_ * highDb_;
        // 增益与搁架系数也平滑过渡，拖动滑块时不会有“咔哒”声。
        const float dbSmooth = 1.0f - std::exp(-blockSeconds / 0.030f);
        lowGainDbSm_ += (targetLowDb - lowGainDbSm_) * dbSmooth;
        highGainDbSm_ += (targetHighDb - highGainDbSm_) * dbSmooth;
        updateShelfCoefficients();

        // 安全余量：补偿越深，预先多留一点空间；补偿为 0 时不加衰减。
        const float activeAmount = maxGainDb > 0.0001f
            ? clampValue(weight_ * maxGainDb / 12.0f, 0.0f, 1.0f)
            : 0.0f;
        const float headroomGain = dbToLinear(-headroomDb_ * activeAmount);

        const BiquadCoeffs& lc = lowCoeffs_;
        const BiquadCoeffs& hc = highCoeffs_;
        for (int f = 0; f < blockFrames; ++f) {
            const int base = (blockStart + f) * channels;
            float out[2] = {0.0f, 0.0f};
            for (int ch = 0; ch < processedChannels; ++ch) {
                float x = samples[base + ch];
                if (!std::isfinite(x)) x = 0.0f;
                // 低音搁架
                BiquadState& ls = lowState_[ch];
                float yLow = lc.b0 * x + ls.z1;
                ls.z1 = lc.b1 * x - lc.a1 * yLow + ls.z2;
                ls.z2 = lc.b2 * x - lc.a2 * yLow;
                // 高音搁架
                BiquadState& hs = highState_[ch];
                float yHigh = hc.b0 * yLow + hs.z1;
                hs.z1 = hc.b1 * yLow - hc.a1 * yHigh + hs.z2;
                hs.z2 = hc.b2 * yLow - hc.a2 * yHigh;
                out[ch] = yHigh * headroomGain;
            }

            // 内部峰值保护：只在补偿把峰值推过 0.985 时快速收一点，平时不动作。
            float peak = 0.0f;
            for (int ch = 0; ch < processedChannels; ++ch) peak = std::max(peak, std::fabs(out[ch]));
            const float desiredSafety = peak > kSafetyCeiling ? (kSafetyCeiling / peak) : 1.0f;
            const float safetyCoef = desiredSafety < safetyGain_ ? safetyAttack : safetyRelease;
            safetyGain_ += (desiredSafety - safetyGain_) * safetyCoef;

            for (int ch = 0; ch < processedChannels; ++ch) {
                float y = out[ch] * safetyGain_;
                if (!std::isfinite(y)) y = 0.0f;
                if (y > kSafetyCeiling) y = kSafetyCeiling;
                else if (y < -kSafetyCeiling) y = -kSafetyCeiling;
                samples[base + ch] = y;
            }
        }
    }
}
