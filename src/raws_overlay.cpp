// SPDX-License-Identifier: Apache-2.0
//
// Adapted from QFDY-GZC/RawS-Music (app/src/main/cpp/dsp_engine.cpp,
// auto_peak_limiter.*, experimental_gain.*) for the selected RawS equalizer
// and advanced stages used by OxyFX. Only the needed processors are retained:
// biquad EQ filters, bass/treble shelf boost, RawS AutoPeakLimiter and
// ExperimentalGainProcessor (renamed in the UI).

#include "raws_overlay.h"
#include "raws/auto_peak_limiter.h"
#include "raws/experimental_gain.h"
#include "raws/raw_algorithmic_reverb.h"
#include "raws/raw_fft_convolver.h"
#include "raws/stereo_width_processor.h"
#include "raws/android_binaural_spatial_processor.h"
#include "raws/loudness_balance_processor.h"
#include "raws/adaptive_loudness_compensation.h"
#include "raws/mono_bass_processor.h"
#include "raws/dynamic_eq_processor.h"
#include "raws/speaker_output_effect.h"
#include "raws/raws_extra.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
#include <sys/stat.h>

namespace {

constexpr int kMaxFilters = 40;
constexpr int kMinFilters = 10;
constexpr double kPiD = 3.14159265358979323846;

enum FilterType {
    FILTER_PEAK = 0,
    FILTER_LOW_SHELF = 1,
    FILTER_HIGH_SHELF = 2,
    FILTER_LOW_PASS = 3,
    FILTER_HIGH_PASS = 4,
    FILTER_BAND_PASS = 5,
    FILTER_NOTCH = 6,
    FILTER_PEAK_ANALOG = 7
};

struct FilterParams {
    int type;
    float frequency;
    float gainDB;
    float Q;
    bool enabled;
};

struct BiQuadCoeffs {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a0 = 1.0f, a1 = 0.0f, a2 = 0.0f;
};

static float clampf(float v, float lo, float hi)
{
    if (!std::isfinite(v)) return lo;
    return std::max(lo, std::min(hi, v));
}

static int clampi(int v, int lo, int hi)
{
    return std::max(lo, std::min(hi, v));
}

// RawS BiQuad: two independent channel states, direct form I.
class BiQuad {
public:
    BiQuadCoeffs coeffs;
    float m_state[2][4];

    BiQuad() { reset(); }

    void reset()
    {
        coeffs = BiQuadCoeffs();
        std::memset(m_state, 0, sizeof(m_state));
    }

    void setCoeffs(double b0, double b1, double b2, double a0, double a1, double a2)
    {
        if (!std::isfinite(a0) || std::fabs(a0) < 1e-30) return;
        coeffs.b0 = (float)(b0 / a0);
        coeffs.b1 = (float)(b1 / a0);
        coeffs.b2 = (float)(b2 / a0);
        coeffs.a0 = 1.0f;
        coeffs.a1 = (float)(a1 / a0);
        coeffs.a2 = (float)(a2 / a0);
    }

    inline float processSample(float input, int ch)
    {
        float *s = m_state[ch];
        const float output = coeffs.b0 * input + coeffs.b1 * s[0] + coeffs.b2 * s[1]
                             - coeffs.a1 * s[2] - coeffs.a2 * s[3];
        if (!std::isfinite(output)) {
            std::memset(s, 0, sizeof(m_state[ch]));
            return 0.0f;
        }
        s[1] = s[0];
        s[0] = input;
        s[3] = s[2];
        s[2] = output;
        return output;
    }

    // Mirrors RawS dsp_engine.cpp coefficient formulas. w0 is clamped to
    // [1e-8, 3.0013] like the upstream BiQuad implementation.
    void configure(int type, float frequency, float gainDB, float Q, float sampleRate)
    {
        const double sr = (double)(sampleRate > 0 ? sampleRate : 48000);
        const double w0 = std::max(1e-8, std::min(2.0 * kPiD * (double)frequency / sr, 3.0013));
        const double sinw0 = std::sin(w0);
        const double cosw0 = std::cos(w0);
        const double q = std::max((double)Q, 1e-8);
        const double alpha = sinw0 / (2.0 * q);

        double b0 = 1.0, b1 = 0.0, b2 = 0.0;
        double a0 = 1.0, a1 = 0.0, a2 = 0.0;
        switch (type) {
        case FILTER_PEAK:
        case FILTER_PEAK_ANALOG: {
            const double A = std::pow(10.0, (double)gainDB / 40.0);
            b0 = 1.0 + alpha * A;
            b1 = -2.0 * cosw0;
            b2 = 1.0 - alpha * A;
            a0 = 1.0 + alpha / A;
            a1 = -2.0 * cosw0;
            a2 = 1.0 - alpha / A;
            break;
        }
        case FILTER_LOW_SHELF: {
            const double A = std::pow(10.0, (double)gainDB / 40.0);
            const double sqrtA = std::sqrt(A);
            b0 = A * ((A + 1.0) - (A - 1.0) * cosw0 + 2.0 * sqrtA * alpha);
            b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cosw0);
            b2 = A * ((A + 1.0) - (A - 1.0) * cosw0 - 2.0 * sqrtA * alpha);
            a0 = (A + 1.0) + (A - 1.0) * cosw0 + 2.0 * sqrtA * alpha;
            a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cosw0);
            a2 = (A + 1.0) + (A - 1.0) * cosw0 - 2.0 * sqrtA * alpha;
            break;
        }
        case FILTER_HIGH_SHELF: {
            const double A = std::pow(10.0, (double)gainDB / 40.0);
            const double sqrtA = std::sqrt(A);
            b0 = A * ((A + 1.0) + (A - 1.0) * cosw0 + 2.0 * sqrtA * alpha);
            b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw0);
            b2 = A * ((A + 1.0) + (A - 1.0) * cosw0 - 2.0 * sqrtA * alpha);
            a0 = (A + 1.0) - (A - 1.0) * cosw0 + 2.0 * sqrtA * alpha;
            a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cosw0);
            a2 = (A + 1.0) - (A - 1.0) * cosw0 - 2.0 * sqrtA * alpha;
            break;
        }
        case FILTER_LOW_PASS:
            b0 = (1.0 - cosw0) / 2.0;
            b1 = 1.0 - cosw0;
            b2 = (1.0 - cosw0) / 2.0;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosw0;
            a2 = 1.0 - alpha;
            break;
        case FILTER_HIGH_PASS:
            b0 = (1.0 + cosw0) / 2.0;
            b1 = -(1.0 + cosw0);
            b2 = (1.0 + cosw0) / 2.0;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosw0;
            a2 = 1.0 - alpha;
            break;
        case FILTER_BAND_PASS: {
            // RawS setBP(..., altQ=false): constant 0 dB peak form plus output gain.
            const double linearGain = std::pow(10.0, (double)gainDB / 20.0);
            b0 = (sinw0 / 2.0) * linearGain;
            b1 = 0.0;
            b2 = -(sinw0 / 2.0) * linearGain;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosw0;
            a2 = 1.0 - alpha;
            break;
        }
        case FILTER_NOTCH:
            b0 = 1.0;
            b1 = -2.0 * cosw0;
            b2 = 1.0;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosw0;
            a2 = 1.0 - alpha;
            break;
        default:
            break;
        }
        setCoeffs(b0, b1, b2, a0, a1, a2);
    }
};

class ParametricEQ {
public:
    void init(int sampleRate)
    {
        m_sampleRate = sampleRate > 0 ? sampleRate : 48000;
        reset();
    }

    void reset()
    {
        m_numFilters = 0;
        m_numEnabled = 0;
        m_enabled = false;
        m_preampDB = 0.0f;
        m_preampLinear = 1.0f;
        for (int i = 0; i < kMaxFilters; ++i) {
            m_filters[i].reset();
            m_params[i] = FilterParams{FILTER_PEAK, 1000.0f, 0.0f, 1.0f, false};
            m_enabledIndices[i] = -1;
        }
    }

    void setEnabled(bool enabled) { m_enabled = enabled; }
    bool isEnabled() const { return m_enabled; }

    void configure(const FilterParams *params, int count, float preampDB)
    {
        count = clampi(count, 0, kMaxFilters);
        m_preampDB = clampf(preampDB, -96.0f, 12.0f);
        m_preampLinear = std::pow(10.0f, m_preampDB / 20.0f);
        const int oldCount = m_numFilters;
        const float nyquist = (float)m_sampleRate * 0.5f;
        for (int i = 0; i < count; ++i) {
            FilterParams next = params[i];
            next.type = clampi(next.type, 0, 7);
            // RawS setFilter clamp: 10 Hz .. nyquist * 0.95
            next.frequency = clampf(next.frequency, 10.0f, nyquist * 0.95f);
            next.gainDB = clampf(next.gainDB, -24.0f, 24.0f);
            next.Q = clampf(next.Q, 0.05f, 24.0f);
            const bool existed = i < oldCount;
            const bool unchanged = existed &&
                next.type == m_params[i].type &&
                next.enabled == m_params[i].enabled &&
                next.frequency == m_params[i].frequency &&
                next.gainDB == m_params[i].gainDB &&
                next.Q == m_params[i].Q;
            if (!unchanged) {
                const bool wasEnabled = existed && m_params[i].enabled;
                if (!existed || next.type != m_params[i].type || (!wasEnabled && next.enabled))
                    m_filters[i].reset();
                m_params[i] = next;
                m_filters[i].configure(next.type, next.frequency, next.gainDB, next.Q,
                                       (float)m_sampleRate);
            }
        }
        for (int i = count; i < oldCount; ++i) {
            m_filters[i].reset();
            m_params[i] = FilterParams{FILTER_PEAK, 1000.0f, 0.0f, 1.0f, false};
        }
        m_numFilters = count;
        m_numEnabled = 0;
        for (int i = 0; i < count; ++i) {
            if (m_params[i].enabled) m_enabledIndices[m_numEnabled++] = i;
        }
    }

    // RawS: preamp is applied once per input sample before the enabled filters.
    void process(float *samples, int numFrames)
    {
        if (!m_enabled) return;
        const float gain = m_preampLinear;
        const int numEnabled = m_numEnabled;
        const int *indices = m_enabledIndices;
        for (int i = 0; i < numFrames; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                float sample = samples[i * 2 + ch] * gain;
                for (int f = 0; f < numEnabled; ++f) {
                    sample = m_filters[indices[f]].processSample(sample, ch);
                }
                samples[i * 2 + ch] = sample;
            }
        }
    }

private:
    int m_sampleRate = 48000;
    BiQuad m_filters[kMaxFilters];
    FilterParams m_params[kMaxFilters];
    int m_enabledIndices[kMaxFilters];
    int m_numFilters = 0;
    int m_numEnabled = 0;
    bool m_enabled = false;
    float m_preampDB = 0.0f;
    float m_preampLinear = 1.0f;
};

// RawS BassBoost: LowShelf, Q=0.707, direct cutoff frequency, -12..+12 dB.
class BassBoost {
public:
    void init(int sampleRate)
    {
        m_sampleRate = sampleRate > 0 ? sampleRate : 48000;
        reset();
    }
    void reset() { m_filter.reset(); m_enabled = false; m_gainDB = 0.0f; m_frequency = 100.0f; }
    void configure(bool enabled, float gainDB, float frequency)
    {
        const bool wasEnabled = m_enabled;
        m_enabled = enabled;
        m_gainDB = clampf(gainDB, -12.0f, 12.0f);
        m_frequency = clampf(frequency, 50.0f, 500.0f);
        if (!wasEnabled && m_enabled) m_filter.reset();
        if (m_enabled && m_gainDB != 0.0f) {
            m_filter.configure(FILTER_LOW_SHELF, m_frequency, m_gainDB, 0.707f, (float)m_sampleRate);
        }
    }
    void process(float *samples, int numFrames)
    {
        if (!m_enabled || m_gainDB == 0.0f) return;
        for (int i = 0; i < numFrames; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                samples[i * 2 + ch] = m_filter.processSample(samples[i * 2 + ch], ch);
            }
        }
    }
private:
    BiQuad m_filter;
    int m_sampleRate = 48000;
    bool m_enabled = false;
    float m_gainDB = 0.0f;
    float m_frequency = 100.0f;
};

// RawS TrebleBoost: HighShelf, Q=0.707, direct cutoff frequency, -12..+12 dB.
class TrebleBoost {
public:
    void init(int sampleRate)
    {
        m_sampleRate = sampleRate > 0 ? sampleRate : 48000;
        reset();
    }
    void reset() { m_filter.reset(); m_enabled = false; m_gainDB = 0.0f; m_frequency = 8000.0f; }
    void configure(bool enabled, float gainDB, float frequency)
    {
        const bool wasEnabled = m_enabled;
        m_enabled = enabled;
        m_gainDB = clampf(gainDB, -12.0f, 12.0f);
        m_frequency = clampf(frequency, 2000.0f, 16000.0f);
        if (!wasEnabled && m_enabled) m_filter.reset();
        if (m_enabled && m_gainDB != 0.0f) {
            m_filter.configure(FILTER_HIGH_SHELF, m_frequency, m_gainDB, 0.707f, (float)m_sampleRate);
        }
    }
    void process(float *samples, int numFrames)
    {
        if (!m_enabled || m_gainDB == 0.0f) return;
        for (int i = 0; i < numFrames; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                samples[i * 2 + ch] = m_filter.processSample(samples[i * 2 + ch], ch);
            }
        }
    }
private:
    BiQuad m_filter;
    int m_sampleRate = 48000;
    bool m_enabled = false;
    float m_gainDB = 0.0f;
    float m_frequency = 8000.0f;
};

struct RawsConfig {
    bool enabled = false;
    bool peq_enabled = false;
    bool geq_enabled = false;
    bool limiter_enabled = false;
    bool bass_enabled = false;
    bool treble_enabled = false;
    bool gain_enabled = false;
    float peq_preamp = 0.0f;
    float geq_preamp = 0.0f;
    float bass_gain = 0.0f;
    float bass_freq = 100.0f;
    float treble_gain = 0.0f;
    float treble_freq = 8000.0f;
    float gain_db = 0.0f;
    int peq_count = kMinFilters;
    int geq_count = kMinFilters;
    FilterParams peq[kMaxFilters];
    float geq_gains[kMaxFilters];

    // Algorithmic reverb (RawS ReverbSettings).
    bool rv_enabled = false;
    int rv_space = 1;
    float rv_mix = 0.15f;
    float rv_size = 0.35f;
    float rv_decay = 1.2f;
    float rv_pre_delay = 12.0f;
    float rv_damping = 0.45f;
    float rv_diffusion = 0.7f;
    float rv_width = 1.0f;
    float rv_low_cut = 100.0f;
    float rv_high_cut = 12000.0f;
    float rv_early_late = 0.65f;
    float rv_gain_db = 0.0f;

    // FFT convolution.
    bool conv_enabled = false;
    float conv_mix = 1.0f;       // legacy single-mix key (irm)
    float conv_wet = 1.0f;
    float conv_dry = 0.0f;
    float conv_gain_db = -6.0f;
    float conv_pre_delay_ms = 0.0f;
    int ir_token = 0;

    // RawS binaural spatial renderer.
    bool bin_enabled = false;
    float bin_intensity = 55.0f;
    float bin_room = 18.0f;
    bool bin_brir = true;
    float bin_separation = 72.0f;
    float bin_head_cm = 57.0f;
    float bin_pinna = 55.0f;

    // Stereo width (0..100 -> 0..1 amount).
    float stereo_width = 0.0f;

    // Crossfeed.
    bool xf_enabled = false;
    float xf_low_cut = 300.0f;
    float xf_high_cut = 2000.0f;
    float xf_attenuation = 6.0f;

    // 360 surround / panoramic.
    bool s360_enabled = false;
    float s360_intensity = 50.0f;
    float s360_speed = 30.0f;
    bool p360_enabled = false;
    float p360_intensity = 50.0f;

    // Core audio enhancement.
    bool lc_enabled = false;
    float lc_amount = 35.0f;
    float lc_balance = 0.0f;

    // Full adaptive loudness compensation (RawS 1.1.1 ALC parameter set).
    bool alc_enabled = false;
    float alc_strength = 100.0f;    // %
    float alc_reference_db = 0.0f;  // -60..0 dBFS
    float alc_low_hz = 122.0f;      // 20..500 Hz
    float alc_low_db = 10.0f;       // 0..24 dB
    float alc_high_hz = 8000.0f;    // 1000..20000 Hz
    float alc_high_db = 4.0f;       // 0..12 dB
    float alc_headroom_db = 2.0f;   // 0..12 dB
    bool mb_enabled = false;
    float mb_crossover = 160.0f;
    float mb_amount = 70.0f;
    bool deq_enabled = false;
    float deq_intensity = 50.0f;
    float deq_deesser = 45.0f;
    float deq_deesser_freq = 6500.0f;
    bool mono_enabled = false;


    // Speaker output effect (three mutually exclusive profiles).
    bool spk_enabled = false;
    int spk_mode = 0;
    float spke[13] = {82, 85, 1350, 0.35f, 20, 34, 165, 0.3f, 62, 4.2f, -50, -0.2f, 82};
    float spkp[13] = {84, 65, 390, 4, 34, -20, 3.5f, 10, 200, 48, 3.4f, 1.3f, -0.25f};
    float spkw[7] = {76, 760, 3.2f, 18, 58, 70, -0.25f};
};

static void default_freqs(int count, float *out)
{
    static const float kFreq10[kMinFilters] = {
        31.5f, 63.0f, 125.0f, 250.0f, 500.0f,
        1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
    };
    count = clampi(count, 1, kMaxFilters);
    if (count == kMinFilters) {
        for (int i = 0; i < count; ++i) out[i] = kFreq10[i];
        return;
    }
    const double ratio = 18000.0 / 25.0;
    for (int i = 0; i < count; ++i) {
        const double t = (double)i / (double)(count - 1);
        out[i] = (float)(25.0 * std::pow(ratio, t));
    }
}

static float q_for_graphic_band(int count)
{
    if (count <= 10) return 1.41421356f;
    if (count <= 20) return 2.0f;
    if (count <= 31) return 2.8f;
    return 3.2f;
}

static void init_default_config(RawsConfig &c)
{
    c = RawsConfig();
    c.peq_count = kMinFilters;
    c.geq_count = kMinFilters;
    float freqs[kMaxFilters];
    default_freqs(kMinFilters, freqs);
    for (int i = 0; i < kMinFilters; ++i) {
        c.peq[i] = FilterParams{FILTER_PEAK, freqs[i], 0.0f, 1.41421356f, false};
        c.geq_gains[i] = 0.0f;
    }
    for (int i = kMinFilters; i < kMaxFilters; ++i) {
        c.peq[i] = FilterParams{FILTER_PEAK, 1000.0f, 0.0f, 1.41421356f, false};
        c.geq_gains[i] = 0.0f;
    }
}

static inline char *trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    size_t len = std::strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    return s;
}

static bool parse_colon_floats(char *val, float *out, int n)
{
    int got = 0;
    char *save = nullptr;
    char *t = strtok_r(val, ":", &save);
    while (t && got < n) {
        out[got++] = std::strtof(t, nullptr);
        t = strtok_r(nullptr, ":", &save);
    }
    return got >= n;
}

static bool parse_config(const char *text, RawsConfig &out)
{
    if (!text) return false;
    char buf[8192];
    const size_t len = std::strlen(text);
    if (len == 0 || len >= sizeof(buf)) return false;
    std::memcpy(buf, text, len + 1);
    char *p = trim(buf);
    if (std::strncmp(p, "OXYRAWS1", 8) != 0) return false;

    RawsConfig c;
    init_default_config(c);
    int peq_parsed = 0;
    int geq_parsed = 0;

    char *outer_save = nullptr;
    (void)strtok_r(p, ",", &outer_save); // skip OXYRAWS1
    char *tok = nullptr;
    while ((tok = strtok_r(nullptr, ",", &outer_save)) != nullptr) {
        char *eq = std::strchr(tok, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *key = tok;
        char *val = eq + 1;
        const bool bval = (val[0] == '1' && val[1] == '\0');
        const float fval = std::strtof(val, nullptr);
        if (std::strcmp(key, "en") == 0) c.enabled = bval;
        else if (std::strcmp(key, "peq") == 0) c.peq_enabled = bval;
        else if (std::strcmp(key, "geq") == 0) c.geq_enabled = bval;
        else if (std::strcmp(key, "lim") == 0) c.limiter_enabled = bval;
        else if (std::strcmp(key, "bass") == 0) c.bass_enabled = bval;
        else if (std::strcmp(key, "tre") == 0) c.treble_enabled = bval;
        else if (std::strcmp(key, "gai") == 0) c.gain_enabled = bval;
        else if (std::strcmp(key, "mono") == 0) c.mono_enabled = bval;
        else if (std::strcmp(key, "bg") == 0) c.bass_gain = clampf(fval, -12.0f, 12.0f);
        else if (std::strcmp(key, "bf") == 0) c.bass_freq = clampf(fval, 50.0f, 500.0f);
        else if (std::strcmp(key, "tg") == 0) c.treble_gain = clampf(fval, -12.0f, 12.0f);
        else if (std::strcmp(key, "tf") == 0) c.treble_freq = clampf(fval, 2000.0f, 16000.0f);
        else if (std::strcmp(key, "gdb") == 0) c.gain_db = clampf(fval, 0.0f, 30.0f);
        else if (std::strcmp(key, "ppre") == 0) c.peq_preamp = clampf(fval, -96.0f, 12.0f);
        else if (std::strcmp(key, "gpre") == 0) c.geq_preamp = clampf(fval, -96.0f, 12.0f);
        else if (std::strcmp(key, "peqn") == 0) c.peq_count = clampi((int)std::strtol(val, nullptr, 10), kMinFilters, kMaxFilters);
        else if (std::strcmp(key, "geqn") == 0) c.geq_count = clampi((int)std::strtol(val, nullptr, 10), kMinFilters, kMaxFilters);
        else if (std::strcmp(key, "peqf") == 0) {
            char *rec_save = nullptr;
            char *rec = strtok_r(val, "~", &rec_save);
            while (rec && peq_parsed < kMaxFilters) {
                char *fs = nullptr;
                char *f_type = strtok_r(rec, ":", &fs);
                char *f_freq = strtok_r(nullptr, ":", &fs);
                char *f_gain = strtok_r(nullptr, ":", &fs);
                char *f_q = strtok_r(nullptr, ":", &fs);
                char *f_en = strtok_r(nullptr, ":", &fs);
                if (f_type && f_freq && f_gain && f_q && f_en) {
                    FilterParams fp;
                    fp.type = clampi((int)std::strtol(f_type, nullptr, 10), 0, 7);
                    fp.frequency = clampf(std::strtof(f_freq, nullptr), 10.0f, 20000.0f);
                    fp.gainDB = clampf(std::strtof(f_gain, nullptr), -24.0f, 24.0f);
                    fp.Q = clampf(std::strtof(f_q, nullptr), 0.05f, 24.0f);
                    fp.enabled = (f_en[0] == '1');
                    c.peq[peq_parsed++] = fp;
                }
                rec = strtok_r(nullptr, "~", &rec_save);
            }
        } else if (std::strcmp(key, "geqg") == 0) {
            char *gs = nullptr;
            char *g = strtok_r(val, ":", &gs);
            while (g && geq_parsed < kMaxFilters) {
                c.geq_gains[geq_parsed++] = clampf(std::strtof(g, nullptr), -12.0f, 12.0f);
                g = strtok_r(nullptr, ":", &gs);
            }
        }
        // Algorithmic reverb
        else if (std::strcmp(key, "rv") == 0) c.rv_enabled = bval;
        else if (std::strcmp(key, "rvs") == 0) c.rv_space = clampi((int)std::strtol(val, nullptr, 10), 0, 4);
        else if (std::strcmp(key, "rvi") == 0) c.rv_mix = clampf(fval, 0.0f, 1.0f);
        else if (std::strcmp(key, "rvz") == 0) c.rv_size = clampf(fval, 0.0f, 1.0f);
        else if (std::strcmp(key, "rvd") == 0) c.rv_decay = clampf(fval, 0.15f, 12.0f);
        else if (std::strcmp(key, "rvp") == 0) c.rv_pre_delay = clampf(fval, 0.0f, 200.0f);
        else if (std::strcmp(key, "rvm") == 0) c.rv_damping = clampf(fval, 0.0f, 1.0f);
        else if (std::strcmp(key, "rvf") == 0) c.rv_diffusion = clampf(fval, 0.0f, 1.0f);
        else if (std::strcmp(key, "rvw") == 0) c.rv_width = clampf(fval, 0.0f, 1.5f);
        else if (std::strcmp(key, "rvl") == 0) c.rv_low_cut = clampf(fval, 20.0f, 1000.0f);
        else if (std::strcmp(key, "rvh") == 0) c.rv_high_cut = clampf(fval, 1000.0f, 20000.0f);
        else if (std::strcmp(key, "rve") == 0) c.rv_early_late = clampf(fval, 0.0f, 1.0f);
        else if (std::strcmp(key, "rvg") == 0) c.rv_gain_db = clampf(fval, -12.0f, 6.0f);
        // FFT convolver
        else if (std::strcmp(key, "ir") == 0) c.conv_enabled = bval;
        else if (std::strcmp(key, "irm") == 0) {
            c.conv_mix = clampf(fval, 0.0f, 1.0f);
            c.conv_wet = c.conv_mix;
            c.conv_dry = 1.0f - c.conv_mix;
        }
        else if (std::strcmp(key, "irw") == 0) c.conv_wet = clampf(fval, 0.0f, 1.0f);
        else if (std::strcmp(key, "ird") == 0) c.conv_dry = clampf(fval, 0.0f, 1.0f);
        else if (std::strcmp(key, "irg") == 0) c.conv_gain_db = clampf(fval, -24.0f, 12.0f);
        else if (std::strcmp(key, "irp") == 0) c.conv_pre_delay_ms = clampf(fval, 0.0f, 500.0f);
        else if (std::strcmp(key, "irt") == 0) c.ir_token = (int)std::strtol(val, nullptr, 10);
        // Spatial
        else if (std::strcmp(key, "bin") == 0) c.bin_enabled = bval;
        else if (std::strcmp(key, "bini") == 0) c.bin_intensity = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "binr") == 0) c.bin_room = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "binb") == 0) c.bin_brir = bval;
        else if (std::strcmp(key, "bins") == 0) c.bin_separation = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "binh") == 0) c.bin_head_cm = clampf(fval, 48.0f, 68.0f);
        else if (std::strcmp(key, "binp") == 0) c.bin_pinna = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "stw") == 0) c.stereo_width = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "xf") == 0) c.xf_enabled = bval;
        else if (std::strcmp(key, "xfl") == 0) c.xf_low_cut = clampf(fval, 50.0f, 1000.0f);
        else if (std::strcmp(key, "xfh") == 0) c.xf_high_cut = clampf(fval, 500.0f, 8000.0f);
        else if (std::strcmp(key, "xfa") == 0) c.xf_attenuation = clampf(fval, 0.0f, 15.0f);
        else if (std::strcmp(key, "s360") == 0) c.s360_enabled = bval;
        else if (std::strcmp(key, "s360i") == 0) c.s360_intensity = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "s360s") == 0) c.s360_speed = clampf(fval, 0.0f, 360.0f);
        else if (std::strcmp(key, "p360") == 0) c.p360_enabled = bval;
        else if (std::strcmp(key, "p360i") == 0) c.p360_intensity = clampf(fval, 0.0f, 100.0f);
        // Core audio enhancement
        else if (std::strcmp(key, "lc") == 0) c.lc_enabled = bval;
        else if (std::strcmp(key, "lca") == 0) c.lc_amount = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "lcb") == 0) c.lc_balance = clampf(fval, -1.0f, 1.0f);
        // Full adaptive loudness compensation
        else if (std::strcmp(key, "adlc") == 0) c.alc_enabled = bval;
        else if (std::strcmp(key, "adls") == 0) c.alc_strength = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "adlr") == 0) c.alc_reference_db = clampf(fval, -60.0f, 0.0f);
        else if (std::strcmp(key, "adllf") == 0) c.alc_low_hz = clampf(fval, 20.0f, 500.0f);
        else if (std::strcmp(key, "adllg") == 0) c.alc_low_db = clampf(fval, 0.0f, 24.0f);
        else if (std::strcmp(key, "adlhf") == 0) c.alc_high_hz = clampf(fval, 1000.0f, 20000.0f);
        else if (std::strcmp(key, "adlhg") == 0) c.alc_high_db = clampf(fval, 0.0f, 12.0f);
        else if (std::strcmp(key, "adlhr") == 0) c.alc_headroom_db = clampf(fval, 0.0f, 12.0f);
        else if (std::strcmp(key, "mb") == 0) c.mb_enabled = bval;
        else if (std::strcmp(key, "mbf") == 0) c.mb_crossover = clampf(fval, 60.0f, 300.0f);
        else if (std::strcmp(key, "mba") == 0) c.mb_amount = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "deq") == 0) c.deq_enabled = bval;
        else if (std::strcmp(key, "deqi") == 0) c.deq_intensity = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "deqd") == 0) c.deq_deesser = clampf(fval, 0.0f, 100.0f);
        else if (std::strcmp(key, "deqf") == 0) c.deq_deesser_freq = clampf(fval, 4000.0f, 10000.0f);
        // Speaker output
        else if (std::strcmp(key, "spk") == 0) c.spk_enabled = bval;
        else if (std::strcmp(key, "spkm") == 0) c.spk_mode = clampi((int)std::strtol(val, nullptr, 10), 0, 2);
        else if (std::strcmp(key, "spke") == 0) parse_colon_floats(val, c.spke, 13);
        else if (std::strcmp(key, "spkp") == 0) parse_colon_floats(val, c.spkp, 13);
        else if (std::strcmp(key, "spkw") == 0) parse_colon_floats(val, c.spkw, 7);
    }

    if (c.peq_enabled && c.geq_enabled) c.geq_enabled = false;

    float freqs[kMaxFilters];
    if (peq_parsed > 0) {
        c.peq_count = clampi(peq_parsed, kMinFilters, kMaxFilters);
        if (peq_parsed < c.peq_count) {
            default_freqs(c.peq_count, freqs);
            for (int i = peq_parsed; i < c.peq_count; ++i)
                c.peq[i] = FilterParams{FILTER_PEAK, freqs[i], 0.0f, 1.41421356f, false};
        }
    } else {
        default_freqs(c.peq_count, freqs);
        for (int i = 0; i < c.peq_count; ++i)
            c.peq[i] = FilterParams{FILTER_PEAK, freqs[i], 0.0f, 1.41421356f, false};
    }
    if (geq_parsed > 0) c.geq_count = clampi(geq_parsed, kMinFilters, kMaxFilters);
    for (int i = geq_parsed; i < c.geq_count; ++i) c.geq_gains[i] = 0.0f;

    out = c;
    return true;
}

/* ---- Minimal WAV IR decoder (mirrors RawS FftConvolverIrLoader) ---- */
static uint16_t rd_u16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int16_t rd_i16(const unsigned char *p) { return (int16_t)rd_u16(p); }
static int32_t rd_i24(const unsigned char *p) {
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    if (v & 0x00008000u) v |= 0xFF000000u;
    return (int32_t)v;
}

static bool decode_wav_ir(const char *path, int target_rate,
                          std::vector<float> &out, int &out_frames, int &out_channels)
{
    FILE *fp = std::fopen(path, "rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    long sz = std::ftell(fp);
    if (sz < 44 || sz > 32L * 1024L * 1024L) { std::fclose(fp); return false; }
    std::fseek(fp, 0, SEEK_SET);
    std::vector<unsigned char> b((size_t)sz);
    size_t got = std::fread(b.data(), 1, b.size(), fp);
    std::fclose(fp);
    if (got != b.size()) return false;
    if (std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0)
        return false;
    unsigned fmt = 0, ch = 0, sr = 0, bits = 0, block = 0;
    long data_off = -1, data_size = 0;
    size_t cur = 12;
    while (cur + 8 <= b.size()) {
        const unsigned char *h = b.data() + cur;
        long declared = (long)rd_u32(h + 4);
        size_t body = cur + 8;
        if (body > b.size()) break;
        long avail = (long)(b.size() - body);
        long safe = declared < avail ? declared : avail;
        if (std::memcmp(h, "fmt ", 4) == 0 && safe >= 16) {
            fmt = rd_u16(b.data() + body);
            ch = rd_u16(b.data() + body + 2);
            sr = rd_u32(b.data() + body + 4);
            block = rd_u16(b.data() + body + 12);
            bits = rd_u16(b.data() + body + 14);
            if (fmt == 0xFFFE && safe >= 40) fmt = rd_u16(b.data() + body + 24);
        } else if (std::memcmp(h, "data", 4) == 0) {
            data_off = (long)body;
            data_size = safe;
        }
        long next = (long)body + declared + (declared & 1L);
        if (next <= (long)cur) break;
        cur = (size_t)next;
    }
    if ((fmt != 1 && fmt != 3) || ch < 1 || ch > 2 || sr < 8000 || sr > 768000 ||
        bits < 8 || bits > 32 || (bits % 8) != 0 || data_off < 0 || data_size <= 0)
        return false;
    const int bytes = (int)(bits / 8);
    const int stride = (int)ch * bytes;
    if (block && (int)block != stride) return false;
    const long frames_avail = data_size / stride;
    if (frames_avail <= 0) return false;
    const long src_frames = frames_avail > 262144L ? 262144L : frames_avail;
    std::vector<float> src((size_t)src_frames * ch);
    for (long i = 0; i < src_frames; ++i) {
        const unsigned char *f = b.data() + data_off + (size_t)i * stride;
        for (unsigned c = 0; c < ch; ++c) {
            const unsigned char *p = f + c * bytes;
            float v = 0.0f;
            if (fmt == 3 && bits == 32) {
                uint32_t u = rd_u32(p);
                float fv;
                std::memcpy(&fv, &u, 4);
                v = fv;
            } else if (fmt == 1 && bits == 8) {
                v = ((int)p[0] - 128) / 128.0f;
            } else if (fmt == 1 && bits == 16) {
                v = rd_i16(p) / 32768.0f;
            } else if (fmt == 1 && bits == 24) {
                v = rd_i24(p) / 8388608.0f;
            } else if (fmt == 1 && bits == 32) {
                v = (float)((double)(int32_t)rd_u32(p) / 2147483648.0);
            } else {
                return false;
            }
            if (!std::isfinite(v)) v = 0.0f;
            src[(size_t)i * ch + c] = v;
        }
    }
    double target_d = (double)src_frames * (double)target_rate / (double)sr;
    long target_frames = (long)std::llround(target_d);
    if (target_frames < 1) target_frames = 1;
    if (target_frames > RawFftConvolver::kMaxIrFrames) target_frames = RawFftConvolver::kMaxIrFrames;
    out.assign((size_t)target_frames * ch, 0.0f);
    const double step = (double)sr / (double)target_rate;
    for (long i = 0; i < target_frames; ++i) {
        double pos = i * step;
        long lf = (long)std::floor(pos);
        if (lf < 0) lf = 0;
        if (lf >= src_frames - 1) lf = src_frames - 1;
        long rf = lf + 1 < src_frames ? lf + 1 : lf;
        float frac = (float)(pos - (double)lf);
        for (unsigned c = 0; c < ch; ++c) {
            float a = src[(size_t)lf * ch + c], bb = src[(size_t)rf * ch + c];
            out[(size_t)i * ch + c] = a + (bb - a) * frac;
        }
    }
    out_frames = (int)target_frames;
    out_channels = (int)ch;
    return true;
}

} // namespace

struct raws_overlay {
    int sampleRate = 48000;
    RawsConfig cfg;
    ParametricEQ peq;
    ParametricEQ geq;
    BassBoost bass;
    TrebleBoost treble;
    AutoPeakLimiter limiter;
    ExperimentalGainProcessor gain;
    rawsmusic::dsp::AlgorithmicReverb reverb;
    RawFftConvolver convolver;
    StereoWidthProcessor width;
    AndroidBinauralSpatialProcessor binaural;
    LoudnessBalanceProcessor loudness;
    AdaptiveLoudnessCompensator adaptiveLoudness;
    MonoBassProcessor monoBass;
    DynamicEqProcessor dynEq;
    SpeakerOutputEffect speaker;
    oxy_extra::Crossfeed crossfeed;
    oxy_extra::Surround360 surround360;
    oxy_extra::Panoramic360 panoramic360;
    int loaded_ir_token = -1;
    float s360_azimuth = 0.0f;
};

static void apply_parsed(raws_overlay_t *o, const RawsConfig &c)
{
    const bool was_s360 = o->cfg.s360_enabled;
    o->cfg = c;
    o->peq.configure(c.peq, c.peq_count, c.peq_preamp);
    o->peq.setEnabled(c.peq_enabled);

    FilterParams gf[kMaxFilters];
    float freqs[kMaxFilters];
    default_freqs(c.geq_count, freqs);
    const float gq = q_for_graphic_band(c.geq_count);
    for (int i = 0; i < c.geq_count; ++i) {
        gf[i] = FilterParams{
            FILTER_PEAK, freqs[i], c.geq_gains[i], gq,
            std::fabs(c.geq_gains[i]) > 0.0001f
        };
    }
    o->geq.configure(gf, c.geq_count, c.geq_preamp);
    o->geq.setEnabled(c.geq_enabled);

    o->bass.configure(c.bass_enabled, c.bass_gain, c.bass_freq);
    o->treble.configure(c.treble_enabled, c.treble_gain, c.treble_freq);

    o->loudness.setParameters(c.lc_amount, c.lc_balance);
    o->loudness.setEnabled(c.lc_enabled);
    o->adaptiveLoudness.setParameters(c.alc_strength, c.alc_reference_db,
                                      c.alc_low_hz, c.alc_low_db,
                                      c.alc_high_hz, c.alc_high_db,
                                      c.alc_headroom_db);
    o->adaptiveLoudness.setEnabled(c.alc_enabled);
    o->monoBass.setParameters(c.mb_crossover, c.mb_amount);
    o->monoBass.setEnabled(c.mb_enabled);
    o->dynEq.setParameters(c.deq_intensity, c.deq_deesser, c.deq_deesser_freq);
    o->dynEq.setEnabled(c.deq_enabled);

    // Algorithmic reverb
    {
        rawsmusic::dsp::ReverbParams p;
        p.space = c.rv_space;
        p.mix = c.rv_mix;
        p.size = c.rv_size;
        p.decay = c.rv_decay;
        p.preDelay = c.rv_pre_delay;
        p.damping = c.rv_damping;
        p.diffusion = c.rv_diffusion;
        p.width = c.rv_width;
        p.lowCut = c.rv_low_cut;
        p.highCut = c.rv_high_cut;
        p.earlyLate = c.rv_early_late;
        p.gainDb = c.rv_gain_db;
        o->reverb.setParams(p);
        o->reverb.setEnabled(c.rv_enabled);
    }

    // FFT convolver IR reload (only when enabled and token changed)
    if (!c.conv_enabled) {
        o->loaded_ir_token = -1;
    } else if (o->loaded_ir_token != c.ir_token) {
        std::vector<float> ir;
        int frames = 0, ch = 0;
        const char *envIr = std::getenv("OXYRAWS_IR_PATH");
        bool ok = (envIr && *envIr &&
                   decode_wav_ir(envIr, o->sampleRate, ir, frames, ch)) ||
                  decode_wav_ir("/data/vendor/audiohal/oxyfx_raws_ir.wav", o->sampleRate, ir, frames, ch);
        if (ok && frames > 0 && ch >= 1 && ch <= 2) {
            bool loaded = o->convolver.loadIr(ir.data(), frames, ch);
            if (std::getenv("OXYRAWS_DEBUG")) {
                std::fprintf(stderr, "RAWIR load=%d inFrames=%d ch=%d irFrames=%d latency=%d ready=%d\n",
                             loaded ? 1 : 0, frames, ch, o->convolver.irFrames(),
                             o->convolver.latencyFrames(), o->convolver.isReady() ? 1 : 0);
            }
        } else {
            o->convolver.clearIr();
            if (std::getenv("OXYRAWS_DEBUG")) std::fprintf(stderr, "RAWIR decode failed ok=%d frames=%d ch=%d\n", ok ? 1 : 0, frames, ch);
        }
        o->loaded_ir_token = c.ir_token;
    }
    o->convolver.setMix(c.conv_wet, c.conv_dry, c.conv_gain_db, c.conv_pre_delay_ms);
    o->convolver.setEnabled(c.conv_enabled);

    // Spatial processors
    o->binaural.setParameters(c.bin_intensity, c.bin_room);
    o->binaural.setAdvancedParameters(c.bin_brir, c.bin_separation, c.bin_head_cm, c.bin_pinna);
    o->binaural.setEnabled(c.bin_enabled);

    o->width.setParameter(0, c.stereo_width / 100.0f);
    o->crossfeed.setLowCutFreq(c.xf_low_cut);
    o->crossfeed.setHighCutFreq(c.xf_high_cut);
    o->crossfeed.setAttenuationDB(c.xf_attenuation);
    o->crossfeed.setEnabled(c.xf_enabled);

    if (!was_s360 && c.s360_enabled) o->s360_azimuth = 0.0f;
    o->surround360.setParams(c.s360_intensity, o->s360_azimuth);
    o->surround360.setEnabled(c.s360_enabled);
    o->panoramic360.setParams(c.p360_intensity, 0.0f, 0.0f);
    o->panoramic360.setEnabled(c.p360_enabled);

    // Speaker output
    auto ceilingLin = [](float db) {
        float lin = std::pow(10.0f, clampf(db, -12.0f, 0.0f) / 20.0f);
        return clampf(lin, 0.70f, 0.995f);
    };
    const float elastSens = 0.25f * std::pow(12.0f, clampf(c.spke[12], 0.0f, 100.0f) / 100.0f);
    o->speaker.setElasticityParameters(
        c.spke[0], c.spke[1], c.spke[2], c.spke[3], c.spke[4], c.spke[5], c.spke[6],
        c.spke[7], c.spke[8], c.spke[9], c.spke[10], ceilingLin(c.spke[11]), 70.0f, elastSens);
    o->speaker.setPowerfulParameters(
        c.spkp[0], c.spkp[1], c.spkp[2], c.spkp[3], c.spkp[4], c.spkp[5], c.spkp[6],
        c.spkp[7], c.spkp[8], c.spkp[9], c.spkp[10], c.spkp[11], ceilingLin(c.spkp[12]));
    o->speaker.setWideParameters(
        c.spkw[0], c.spkw[1], c.spkw[2], c.spkw[3], c.spkw[4], c.spkw[5], ceilingLin(c.spkw[6]));
    o->speaker.setMode((SpeakerOutputEffect::Mode)clampi(c.spk_mode, 0, 2));
    o->speaker.setEnabled(c.spk_enabled);

    o->limiter.setEnabled(c.limiter_enabled);
    o->gain.setEnabled(c.gain_enabled);
    o->gain.setGainDb(c.gain_db);
}

extern "C" raws_overlay_t *raws_overlay_create(uint32_t sample_rate)
{
    raws_overlay_t *o = new (std::nothrow) raws_overlay();
    if (!o) return nullptr;
    o->sampleRate = sample_rate > 0 ? (int)sample_rate : 48000;
    const int sr = o->sampleRate;
    o->peq.init(sr);
    o->geq.init(sr);
    o->bass.init(sr);
    o->treble.init(sr);
    o->limiter.setSampleRate(sr);
    o->reverb.init(sr);
    o->convolver.setFormat(sr, 2);
    o->width.setSampleRate(sr);
    o->binaural.setSampleRate(sr);
    o->loudness.setSampleRate(sr);
    o->adaptiveLoudness.setSampleRate(sr);
    o->monoBass.setSampleRate(sr);
    o->dynEq.setSampleRate(sr);
    o->speaker.setSampleRate(sr);
    o->crossfeed.setSampleRate(sr);
    o->surround360.setSampleRate(sr);
    o->panoramic360.setSampleRate(sr);
    RawsConfig c;
    init_default_config(c);
    apply_parsed(o, c);
    return o;
}

extern "C" void raws_overlay_destroy(raws_overlay_t *o)
{
    delete o;
}

extern "C" int raws_overlay_apply_config(raws_overlay_t *o, const char *text)
{
    if (!o) return 0;
    RawsConfig c;
    if (!parse_config(text, c)) {
        o->cfg.enabled = false;
        return 0;
    }
    const bool wasEnabled = o->cfg.enabled;
    const bool wasLimiter = o->cfg.limiter_enabled;
    apply_parsed(o, c);
    if ((!wasEnabled && c.enabled) || (!wasLimiter && c.limiter_enabled)) {
        o->limiter.setEnabled(false);
        o->limiter.setEnabled(c.limiter_enabled);
    }
    return 1;
}

extern "C" void raws_overlay_process(raws_overlay_t *o, float *samples, int frames)
{
    if (!o || !samples || frames <= 0 || !o->cfg.enabled) return;
    // Exact RawS DSPChain ordering for the audio-effect features exposed in UI.
    if (o->cfg.bass_enabled) o->bass.process(samples, frames);
    if (o->cfg.treble_enabled) o->treble.process(samples, frames);
    if (o->cfg.peq_enabled) o->peq.process(samples, frames);
    else if (o->cfg.geq_enabled) o->geq.process(samples, frames);
    if (o->cfg.lc_enabled) o->loudness.process(samples, frames, 2);
    if (o->cfg.alc_enabled) o->adaptiveLoudness.process(samples, frames, 2);
    if (o->cfg.mb_enabled) o->monoBass.process(samples, frames, 2);
    if (o->cfg.deq_enabled) o->dynEq.process(samples, frames, 2);
    if (o->cfg.conv_enabled && o->convolver.isReady()) o->convolver.process(samples, frames, 2);

    if (o->cfg.bin_enabled) {
        o->binaural.process(samples, frames, 2);
    } else {
        if (o->cfg.s360_enabled) {
            if (o->cfg.s360_speed > 0.0f) {
                o->s360_azimuth += o->cfg.s360_speed * (float)frames / (float)o->sampleRate;
                if (o->s360_azimuth >= 360.0f) o->s360_azimuth = std::fmod(o->s360_azimuth, 360.0f);
                o->surround360.setParams(o->cfg.s360_intensity, o->s360_azimuth);
            }
            o->surround360.process(samples, frames, 2);
        }
        if (o->cfg.p360_enabled) o->panoramic360.process(samples, frames, 2);
        if (o->cfg.xf_enabled) o->crossfeed.process(samples, frames, 2);
        if (o->width.isEnabled()) o->width.process(samples, frames, 2);
    }

    if (o->reverb.isActive()) o->reverb.process(samples, frames, 2);
    if (o->cfg.spk_enabled) o->speaker.process(samples, frames, 2);
    if (o->cfg.limiter_enabled) o->limiter.process(samples, frames, 2);
    if (o->cfg.gain_enabled) o->gain.process(samples, frames * 2);
    if (o->cfg.mono_enabled) {
        for (int f = 0; f < frames; ++f) {
            float l = samples[f * 2], r = samples[f * 2 + 1];
            float m = (std::isfinite(l) && std::isfinite(r)) ? (l + r) * 0.5f : 0.0f;
            samples[f * 2] = m; samples[f * 2 + 1] = m;
        }
    }

    const int n = frames * 2;
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(samples[i])) samples[i] = 0.0f;
    }
}

extern "C" int raws_overlay_enabled(const raws_overlay_t *o)
{
    return (o && o->cfg.enabled) ? 1 : 0;
}

extern "C" float raws_overlay_gain_reduction_db(const raws_overlay_t *o)
{
    if (!o || !o->cfg.enabled || !o->cfg.limiter_enabled) return 0.0f;
    return o->limiter.getCurrentGainReductionDb();
}