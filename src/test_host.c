/* Host-side smoke test for the OxyFX DSP core (gcc on x86, no Android). */
#include "myfx_dsp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint32_t rng_state = 0x12345678u;
static float frand(void)
{
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return ((float)(rng_state & 0xFFFFFF) / 8388608.0f) - 1.0f;
}

int main(void)
{
    const uint32_t sr = 48000;
    const size_t frames = sr * 3;
    float *src = malloc(frames * 2 * sizeof(float));
    float *buf = malloc(frames * 2 * sizeof(float));
    const float freqs[] = { 55, 110, 220, 440, 1000, 2500, 6000, 9000, 12000 };
    for (size_t n = 0; n < frames; n++) {
        float t = (float)n / (float)sr;
        float l = 0.0f, r = 0.0f;
        for (int i = 0; i < (int)(sizeof(freqs)/sizeof(freqs[0])); i++) {
            float a = 0.10f / (1.0f + 0.4f * (float)i);
            l += a * sinf(2.0f * (float)M_PI * freqs[i] * t + 0.3f * i);
            r += a * sinf(2.0f * (float)M_PI * freqs[i] * 1.003f * t + 0.3f * i + 0.5f);
        }
        l += 0.02f * frand();
        r += 0.02f * frand();
        src[2*n] = l; src[2*n+1] = r;
    }

    printf("%-14s %-10s %8s %8s %8s %8s %7s %7s\n",
           "id", "name", "peak", "rms_dB", "side/mid", "GRmax_dB", "nan", "clipped");

    int count = myfx_preset_count();
    for (int i = 0; i < count; i++) {
        myfx_t *fx = myfx_create(sr, i);
        if (!fx) { printf("create failed\n"); return 1; }
        memcpy(buf, src, frames * 2 * sizeof(float));
        /* process in odd-sized blocks to prove block-size independence */
        size_t pos = 0, blk = 0;
        const size_t blks[] = { 64, 111, 256, 1009, 480 };
        while (pos < frames) {
            size_t n = blks[blk++ % 5];
            if (pos + n > frames) n = frames - pos;
            myfx_process(fx, buf + pos * 2, n);
            pos += n;
        }
        double peak = 0, sumsq = 0, midE = 0, sideE = 0;
        int bad = 0, clipped = 0;
        for (size_t n = 0; n < frames; n++) {
            float l = buf[2*n], r = buf[2*n+1];
            if (!isfinite(l) || !isfinite(r)) bad++;
            double al = fabs(l), ar = fabs(r);
            if (al > peak) peak = al;
            if (ar > peak) peak = ar;
            if (al >= 0.999 || ar >= 0.999) clipped++;
            sumsq += (double)l * l + (double)r * r;
            double m = 0.5 * (l + r), s = 0.5 * (l - r);
            midE += m * m; sideE += s * s;
        }
        double rms = sqrt(sumsq / (2.0 * frames));
        double sm = (midE > 0) ? sqrt(sideE / midE) : 0.0;
        printf("%-14s %-10s %8.4f %8.2f %8.3f %8.2f %7d %7d\n",
               myfx_preset_id(i), myfx_preset_name(i), peak, 20 * log10(rms + 1e-12),
               sm, myfx_last_gain_reduction_db(fx), bad, clipped);
        if (bad) { printf("  !! non-finite samples detected\n"); return 2; }
        myfx_destroy(fx);
    }

    /* exact passthrough for "off" */
    myfx_t *off = myfx_create(sr, 0);
    memcpy(buf, src, frames * 2 * sizeof(float));
    myfx_process(off, buf, frames);
    if (memcmp(buf, src, frames * 2 * sizeof(float)) != 0) { printf("off: NOT bit exact\n"); return 3; }
    printf("off preset: bit exact passthrough OK\n");

    /* runtime switch + still finite */
    for (int i = 1; i < count; i++) {
        myfx_set_preset(off, i);
        memcpy(buf, src, 1024 * 2 * sizeof(float));
        myfx_process(off, buf, 1024);
        for (int n = 0; n < 2048; n++) if (!isfinite(buf[n])) { printf("switch: non-finite\n"); return 4; }
    }
    printf("runtime preset switch OK\n");
    myfx_destroy(off);
    free(src); free(buf);
    return 0;
}