/*
 * OxyFX - global audio effect for rooted Android (Magisk/KernelSU)
 * DSP core. Single translation unit, no dependencies beyond libm.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Signal chain (all in-place on interleaved stereo float):
 *
 *   preamp -> 10-band peaking EQ -> parallel harmonic bass
 *          -> M/S: dynamic vocal-centre lift + side trim
 *          -> width (bass-centred, all-pass decorrelated side)
 *          -> early reflections (mono send, 6 taps per channel)
 *          -> 4-line FDN reverb (Hadamard feedback, damped)
 *          -> parallel density compressor
 *          -> look-ahead-free peak limiter (instant attack, slow release)
 */
#include "myfx_dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MYFX_NBANDS    10
#define MYFX_ER_TAPS   6
#define MYFX_FDN_LINES 4

/* ------------------------------------------------------------------ */
/* Small DSP blocks                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    float b0, b1, b2, a1, a2;
    float z1, z2;
} bq_t;

static inline float bq_tick(bq_t *q, float x)
{
    float y = q->b0 * x + q->z1;
    q->z1 = q->b1 * x - q->a1 * y + q->z2;
    q->z2 = q->b2 * x - q->a2 * y;
    return y;
}

static void bq_peak(bq_t *q, float sr, float f, float gain_db, float Q)
{
    if (f >= sr * 0.45f) f = sr * 0.45f;
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * (float)M_PI * f / sr;
    float cw = cosf(w0);
    float alpha = sinf(w0) / (2.0f * Q);
    float b0 = 1.0f + alpha * A;
    float b1 = -2.0f * cw;
    float b2 = 1.0f - alpha * A;
    float a0 = 1.0f + alpha / A;
    float a1 = -2.0f * cw;
    float a2 = 1.0f - alpha / A;
    q->b0 = b0 / a0; q->b1 = b1 / a0; q->b2 = b2 / a0;
    q->a1 = a1 / a0; q->a2 = a2 / a0;
}

static void bq_lowshelf(bq_t *q, float sr, float f, float gain_db, float Q)
{
    if (f >= sr * 0.45f) f = sr * 0.45f;
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * (float)M_PI * f / sr;
    float cw = cosf(w0), sw = sinf(w0);
    float alpha = sw / (2.0f * Q);
    float k = 2.0f * sqrtf(A) * alpha;
    float b0 = A * ((A + 1.0f) - (A - 1.0f) * cw + k);
    float b1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * cw);
    float b2 = A * ((A + 1.0f) - (A - 1.0f) * cw - k);
    float a0 = (A + 1.0f) + (A - 1.0f) * cw + k;
    float a1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * cw);
    float a2 = (A + 1.0f) + (A - 1.0f) * cw - k;
    q->b0 = b0 / a0; q->b1 = b1 / a0; q->b2 = b2 / a0;
    q->a1 = a1 / a0; q->a2 = a2 / a0;
}

static void bq_highshelf(bq_t *q, float sr, float f, float gain_db, float Q)
{
    if (f >= sr * 0.45f) f = sr * 0.45f;
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * (float)M_PI * f / sr;
    float cw = cosf(w0), sw = sinf(w0);
    float alpha = sw / (2.0f * Q);
    float k = 2.0f * sqrtf(A) * alpha;
    float b0 = A * ((A + 1.0f) + (A - 1.0f) * cw + k);
    float b1 = -2.0f * A * ((A - 1.0f) + (A + 1.0f) * cw);
    float b2 = A * ((A + 1.0f) + (A - 1.0f) * cw - k);
    float a0 = (A + 1.0f) - (A - 1.0f) * cw + k;
    float a1 = 2.0f * ((A - 1.0f) - (A + 1.0f) * cw);
    float a2 = (A + 1.0f) - (A - 1.0f) * cw - k;
    q->b0 = b0 / a0; q->b1 = b1 / a0; q->b2 = b2 / a0;
    q->a1 = a1 / a0; q->a2 = a2 / a0;
}

typedef struct { float y; } lp_t;

static inline float lp_tick(lp_t *s, float x, float a)
{
    s->y += a * (x - s->y);
    return s->y;
}

typedef struct { float x1, y1, c; } ap_t;

static inline float ap_tick(ap_t *s, float x)
{
    float y = -s->c * x + s->x1 + s->c * s->y1;
    s->x1 = x;
    s->y1 = y;
    return y;
}

static inline float db_to_lin(float db) { return powf(10.0f, db / 20.0f); }

/* ------------------------------------------------------------------ */
/* Instance                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    float dL[MYFX_ER_TAPS];
    float dR[MYFX_ER_TAPS];
    float gL[MYFX_ER_TAPS];
    float gR[MYFX_ER_TAPS];
} er_t;

struct myfx {
    uint32_t sr;
    int      preset;
    myfx_params_t p;            /* active copy (never touched by audio thread
                                   while a switch is pending) */

    /* smoothed scalar gains */
    float    width_g, side_vocal_g, bass_harm_g, er_g, fdn_g, dens_g;
    float    ceiling;

    /* section coefficients */
    float eq_f[MYFX_NBANDS];
    float bass_lp_a, dc_a, width_low_a, vocal_hp_a, vocal_lp_a;
    float dens_thr, dens_exp, dens_makeup;

    /* state */
    bq_t  eqL[MYFX_NBANDS], eqR[MYFX_NBANDS];
    bq_t  filtL[MYFX_MAX_FILT], filtR[MYFX_MAX_FILT];
    lp_t  bsubL, bsubR, bdcL, bdcR;
    lp_t  sideLowL;             /* reused per block (side is one signal)  */
    lp_t  vhpM, vlpM, vhpS, vlpS;
    lp_t  envM;
    ap_t  apSide;
    lp_t  envDens;
    float lim_gain;

    /* delay memory */
    float *er_ring;   size_t er_size, er_w;
    float *fdn_buf[MYFX_FDN_LINES];
    size_t fdn_cap[MYFX_FDN_LINES];
    size_t fdn_len[MYFX_FDN_LINES];
    size_t fdn_w[MYFX_FDN_LINES];
    float  fdn_damp_s[MYFX_FDN_LINES];
    er_t   er;

    /* stop/pause tail control (v3.6.12) */
    uint32_t silence_run;   /* consecutive near-silent input frames */
    int      tail_state;    /* 0 normal, 1 fading tail, 2 clean/silent */
    float    tail_gain;     /* wet tail fade gain */
};

/* ------------------------------------------------------------------ */
/* Presets                                                             */
/* ------------------------------------------------------------------ */

/* every preset starts from this baseline so that a field left out is
 * neutral rather than "mono" or "silent" */
#define BASE_TIMBRE \
    .preamp_db = 0.0f, .eq = {0}, .bass_harm = 0.0f, .bass_side_gain = 0.0f, \
    .vocal_db = 0.0f, .vocal_side_db = 0.0f, .vocal_gate = 0.02f, \
    .width = 1.0f, .width_low_hz = 130.0f, .decor = 0.0f, \
    .er_mix = 0.0f, .fdn_mix = 0.0f, .fdn_size = 0.5f, .fdn_damp = 0.5f, \
    .dens_mix = 0.0f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f, \
    .ceiling = 0.95f

static const myfx_params_t g_presets[] = {
    [0] = { .id = "off", .name = "关闭", .note = "原样直通，逐样本不变",
            BASE_TIMBRE, .ceiling = 1.0f },
    [1] = { .id = "flat", .name = "原声", .note = "平直响应，只挂限幅防破音",
            BASE_TIMBRE },
    [2] = { .id = "bass", .name = "超重低音", .note = "下潜扎实、量感适中，并行谐波低音保持弹性",
            BASE_TIMBRE,
            .preamp_db = -2.2f,
            .eq = { 2.5f, 5.0f, 4.5f, 2.2f, 0.5f, 0.0f, 0.0f, 0.4f, 1.0f, 1.2f },
            .bass_harm = 0.30f, .width = 1.06f, .decor = 0.04f,
            .er_mix = 0.05f, .fdn_mix = 0.06f, .fdn_size = 0.42f, .fdn_damp = 0.65f,
            .dens_mix = 0.12f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [3] = { .id = "vocal", .name = "清澈人声", .note = "人声靠前通透，轻空间托底，久听不刺耳",
            BASE_TIMBRE,
            .preamp_db = -0.8f,
            .eq = { -1.2f, -1.2f, -0.4f, 0.0f, 0.4f, 1.2f, 2.2f, 1.8f, 1.8f, 1.0f },
            .vocal_db = 2.8f, .vocal_side_db = -2.4f, .width = 1.0f, .decor = 0.08f,
            .er_mix = 0.08f, .fdn_mix = 0.08f, .fdn_size = 0.42f, .fdn_damp = 0.65f,
            .dens_mix = 0.10f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [4] = { .id = "panorama", .name = "全景环绕", .note = "低频居中，中高频舒展，轻早反射与自然混响",
            BASE_TIMBRE,
            .preamp_db = -0.8f,
            .eq = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.8f, 1.2f, 1.0f },
            .width = 1.36f, .width_low_hz = 160.0f, .decor = 0.26f,
            .er_mix = 0.18f, .fdn_mix = 0.16f, .fdn_size = 0.50f, .fdn_damp = 0.56f,
            .dens_mix = 0.06f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [5] = { .id = "live", .name = "现场律动", .note = "现场早期反射 + 自然短混响，人声靠前有层次",
            BASE_TIMBRE,
            .preamp_db = -1.6f,
            .eq = { 1.2f, 2.2f, 1.6f, 0.7f, 0.0f, 0.4f, 1.2f, 1.5f, 1.5f, 1.0f },
            .vocal_db = 1.6f, .vocal_side_db = -1.2f, .width = 1.12f, .decor = 0.15f,
            .er_mix = 0.24f, .fdn_mix = 0.20f, .fdn_size = 0.52f, .fdn_damp = 0.54f,
            .dens_mix = 0.16f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [6] = { .id = "zen", .name = "臻享环绕", .note = "均衡耐听，温和展宽与厅堂混响",
            BASE_TIMBRE,
            .preamp_db = -2.0f,
            .eq = { 1.5f, 2.8f, 2.2f, 0.8f, 0.0f, 0.0f, 0.5f, 1.2f, 1.5f, 1.8f },
            .bass_harm = 0.10f, .width = 1.32f, .width_low_hz = 130.0f, .decor = 0.26f,
            .er_mix = 0.20f, .fdn_mix = 0.22f, .fdn_size = 0.62f, .fdn_damp = 0.50f,
            .dens_mix = 0.08f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [7] = { .id = "zenscene", .name = "臻境声场", .note = "通透明亮、中频饱满的均衡声场",
            BASE_TIMBRE,
            .preamp_db = -2.0f,
            .eq = { 1.5f, 2.5f, 1.8f, 0.5f, 0.0f, 0.8f, 1.2f, 1.2f, 1.5f, 1.8f },
            .vocal_db = 1.4f, .width = 1.10f, .decor = 0.16f,
            .er_mix = 0.12f, .fdn_mix = 0.10f, .fdn_size = 0.44f, .fdn_damp = 0.60f,
            .dens_mix = 0.10f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [8] = { .id = "power", .name = "澎湃外放", .note = "小扬声器温和补低频，人声不压、外放不破",
            BASE_TIMBRE,
            .preamp_db = -2.4f,
            .eq = { 2.2f, 4.2f, 3.8f, 1.8f, 0.6f, 0.6f, 1.6f, 1.8f, 1.6f, 1.2f },
            .bass_harm = 0.30f, .vocal_db = 1.4f, .width = 1.08f, .decor = 0.10f,
            .er_mix = 0.10f, .fdn_mix = 0.10f, .fdn_size = 0.46f, .fdn_damp = 0.58f,
            .dens_mix = 0.24f, .dens_thresh_db = -18.0f, .dens_ratio = 2.2f },
    [9] = { .id = "wide", .name = "宽敞环绕", .note = "大房间包围感，早反射与混响比例自然",
            BASE_TIMBRE,
            .preamp_db = -1.2f,
            .eq = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.8f, 1.2f, 1.4f },
            .width = 1.40f, .width_low_hz = 150.0f, .decor = 0.28f,
            .er_mix = 0.24f, .fdn_mix = 0.24f, .fdn_size = 0.70f, .fdn_damp = 0.50f,
            .dens_mix = 0.05f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [10] = { .id = "hifisurround", .name = "模拟HiFi环绕", .note = "轻度加宽 + 通透高频，不夸张",
            BASE_TIMBRE,
            .preamp_db = -0.8f,
            .eq = { 0.8f, 1.5f, 0.8f, 0.0f, 0.0f, 0.5f, 0.8f, 1.2f, 1.2f, 0.8f },
            .width = 1.30f, .decor = 0.24f, .er_mix = 0.16f, .fdn_mix = 0.14f,
            .fdn_size = 0.46f, .fdn_damp = 0.60f,
            .dens_mix = 0.06f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [11] = { .id = "hall", .name = "虚拟音乐厅", .note = "柔和厅堂混响与宽声场，氛围不糊",
            BASE_TIMBRE,
            .preamp_db = -1.4f,
            .eq = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.3f, 0.6f, 0.8f },
            .width = 1.28f, .decor = 0.26f, .er_mix = 0.22f,
            .fdn_mix = 0.28f, .fdn_size = 0.72f, .fdn_damp = 0.52f,
            .dens_mix = 0.04f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [12] = { .id = "wilderness", .name = "VR旷野", .note = "宽阔开放空气感，湿声清晰不发虚",
            BASE_TIMBRE,
            .preamp_db = -1.4f,
            .eq = { 0.0f, 0.8f, 0.8f, 0.0f, 0.0f, 0.0f, 0.4f, 0.8f, 1.0f, 1.0f },
            .width = 1.38f, .width_low_hz = 180.0f, .decor = 0.30f,
            .er_mix = 0.22f, .fdn_mix = 0.26f, .fdn_size = 0.74f, .fdn_damp = 0.48f,
            .dens_mix = 0.04f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [13] = { .id = "liyin", .name = "3D丽音", .note = "中高频柔美，人声微润，轻空间包裹",
            BASE_TIMBRE,
            .preamp_db = -0.8f,
            .eq = { 0.0f, 0.8f, 0.8f, 0.4f, 0.4f, 0.8f, 1.6f, 1.6f, 1.8f, 1.4f },
            .vocal_db = 2.0f, .vocal_side_db = -1.3f, .width = 1.20f, .decor = 0.22f,
            .er_mix = 0.16f, .fdn_mix = 0.14f, .fdn_size = 0.50f, .fdn_damp = 0.56f,
            .dens_mix = 0.07f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    /* ---- v3.5.0 timbre pack (15..25) ---- */
    [14] = { .id = "vinyl", .name = "黑胶唱片", .note = "高频柔化 + 温暖中低频，留声机质感",
            BASE_TIMBRE,
            .preamp_db = -1.0f,
            .eq = { 1.8f, 2.0f, 1.4f, 1.0f, 0.6f, 0.3f, 0.0f, -1.2f, -2.5f, -4.0f },
            .width = 0.98f, .decor = 0.12f, .er_mix = 0.10f, .fdn_mix = 0.10f,
            .fdn_size = 0.44f, .fdn_damp = 0.70f,
            .dens_mix = 0.12f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [15] = { .id = "studio", .name = "录音棚", .note = "干声紧致、人声靠前，微量房间混响",
            BASE_TIMBRE,
            .preamp_db = -0.6f,
            .eq = { -0.4f, -0.4f, -0.4f, 0.0f, 0.0f, 0.8f, 1.2f, 0.8f, 0.5f, 0.3f },
            .vocal_db = 1.6f, .vocal_side_db = -1.6f, .width = 1.04f, .decor = 0.05f,
            .er_mix = 0.06f, .fdn_mix = 0.05f, .fdn_size = 0.40f, .fdn_damp = 0.75f,
            .dens_mix = 0.14f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [16] = { .id = "ktv", .name = "KTV包房", .note = "中频饱满，人声与包房混响平衡",
            BASE_TIMBRE,
            .preamp_db = -1.8f,
            .eq = { 1.4f, 2.6f, 2.0f, 0.8f, 0.0f, 0.4f, 1.5f, 1.8f, 1.5f, 0.8f },
            .vocal_db = 2.2f, .vocal_side_db = -1.4f, .width = 1.14f, .decor = 0.20f,
            .er_mix = 0.22f, .fdn_mix = 0.24f, .fdn_size = 0.52f, .fdn_damp = 0.52f,
            .dens_mix = 0.12f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [17] = { .id = "bathroom", .name = "浴室", .note = "明亮小空间，短促湿声不刺耳",
            BASE_TIMBRE,
            .preamp_db = -1.5f,
            .eq = { 0.0f, 0.6f, 0.6f, 0.0f, 0.0f, 0.6f, 1.2f, 1.5f, 1.2f, 0.6f },
            .width = 1.15f, .decor = 0.22f, .er_mix = 0.22f, .fdn_mix = 0.24f,
            .fdn_size = 0.40f, .fdn_damp = 0.40f,
            .dens_mix = 0.05f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [18] = { .id = "alley", .name = "小巷", .note = "窄长回声空间，中频自然突出",
            BASE_TIMBRE,
            .preamp_db = -1.4f,
            .eq = { 0.8f, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.3f, 0.6f, 0.6f },
            .width = 1.18f, .decor = 0.22f, .er_mix = 0.30f, .fdn_mix = 0.20f,
            .fdn_size = 0.48f, .fdn_damp = 0.52f,
            .dens_mix = 0.04f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [19] = { .id = "cinema", .name = "电影院", .note = "低频厚实 + 环绕混响，影院包围不轰头",
            BASE_TIMBRE,
            .preamp_db = -2.0f,
            .eq = { 2.0f, 3.0f, 2.5f, 1.2f, 0.0f, 0.0f, 0.8f, 1.4f, 1.6f, 1.2f },
            .width = 1.36f, .width_low_hz = 150.0f, .decor = 0.28f,
            .er_mix = 0.20f, .fdn_mix = 0.26f, .fdn_size = 0.68f, .fdn_damp = 0.52f,
            .dens_mix = 0.10f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [20] = { .id = "concert", .name = "演唱会", .note = "大场合混响 + 人声靠前，临场不糊",
            BASE_TIMBRE,
            .preamp_db = -2.0f,
            .eq = { 1.4f, 2.0f, 1.5f, 0.8f, 0.0f, 0.4f, 1.2f, 1.5f, 1.6f, 1.2f },
            .vocal_db = 1.8f, .width = 1.32f, .decor = 0.26f,
            .er_mix = 0.22f, .fdn_mix = 0.28f, .fdn_size = 0.72f, .fdn_damp = 0.50f,
            .dens_mix = 0.12f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [21] = { .id = "threed", .name = "3D人声", .note = "人声居中前置，侧向自然加宽",
            BASE_TIMBRE,
            .preamp_db = -1.0f,
            .eq = { 0.0f, 0.8f, 0.8f, 0.4f, 0.4f, 0.8f, 1.5f, 1.5f, 1.7f, 1.3f },
            .vocal_db = 2.4f, .vocal_side_db = -2.0f, .width = 1.28f, .decor = 0.25f,
            .er_mix = 0.14f, .fdn_mix = 0.13f, .fdn_size = 0.46f, .fdn_damp = 0.56f,
            .dens_mix = 0.07f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [22] = { .id = "night", .name = "夜间听感", .note = "柔和耐听，轻压动态，低音量也清晰",
            BASE_TIMBRE,
            .preamp_db = -1.2f,
            .eq = { 0.8f, 1.0f, 0.8f, 0.4f, 0.0f, 0.0f, -0.5f, -1.0f, -1.5f, -1.8f },
            .width = 1.0f, .decor = 0.06f, .er_mix = 0.05f, .fdn_mix = 0.06f,
            .fdn_size = 0.40f, .fdn_damp = 0.72f,
            .dens_mix = 0.20f, .dens_thresh_db = -22.0f, .dens_ratio = 1.9f },
    [23] = { .id = "retro", .name = "复古留声机", .note = "温暖中频与柔和空气感，老旧留声机风",
            BASE_TIMBRE,
            .preamp_db = -1.5f,
            .eq = { 0.0f, 1.4f, 2.6f, 2.6f, 1.4f, 0.8f, 0.0f, -1.2f, -3.0f, -4.5f },
            .width = 0.96f, .decor = 0.10f, .er_mix = 0.14f, .fdn_mix = 0.14f,
            .fdn_size = 0.42f, .fdn_damp = 0.62f,
            .dens_mix = 0.12f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
    [24] = { .id = "diffsurr", .name = "差分环绕", .note = "轻量差分环绕 + 自然宽声场",
            BASE_TIMBRE,
            .preamp_db = -1.0f,
            .eq = { 0.6f, 1.0f, 0.8f, 0.0f, 0.0f, 0.0f, 0.4f, 0.8f, 1.0f, 1.0f },
            .width = 1.34f, .width_low_hz = 150.0f, .decor = 0.30f,
            .er_mix = 0.18f, .fdn_mix = 0.14f, .fdn_size = 0.50f, .fdn_damp = 0.56f,
            .dens_mix = 0.06f, .dens_thresh_db = -18.0f, .dens_ratio = 2.0f },
};

#define MYFX_PRESET_COUNT ((int)(sizeof(g_presets) / sizeof(g_presets[0])))

/* 番茄音乐预设属于本地私有数据，不随公开仓库分发。
 * 本地存在 src/ox_presets.inc 时自动编入；没有该文件时番茄预设数量为 0。 */
#ifdef __has_include
#  if __has_include("ox_presets.inc")
#    define MYFX_HAVE_OX_PRESETS 1
#  endif
#endif
#ifdef MYFX_HAVE_OX_PRESETS
static const myfx_params_t g_ox_presets[] = {
#include "ox_presets.inc"
};
#define MYFX_OX_COUNT ((int)(sizeof(g_ox_presets) / sizeof(g_ox_presets[0])))
#else
static const myfx_params_t g_ox_presets[1];
#define MYFX_OX_COUNT 0
#endif
#define MYFX_TOTAL_COUNT (MYFX_PRESET_COUNT + MYFX_OX_COUNT)

static const myfx_params_t *preset_ptr(int i)
{
    if (i >= 0 && i < MYFX_PRESET_COUNT) return &g_presets[i];
    if (i >= MYFX_PRESET_COUNT && i < MYFX_TOTAL_COUNT) return &g_ox_presets[i - MYFX_PRESET_COUNT];
    return NULL;
}

int myfx_preset_count(void) { return MYFX_TOTAL_COUNT; }
const char *myfx_preset_id(int i)   { const myfx_params_t *p = preset_ptr(i); return p ? p->id : ""; }
const char *myfx_preset_name(int i) { const myfx_params_t *p = preset_ptr(i); return p ? p->name : ""; }
const char *myfx_preset_note(int i) { const myfx_params_t *p = preset_ptr(i); return p ? p->note : ""; }

int myfx_preset_find(const char *id)
{
    if (!id) return -1;
    for (int i = 0; i < MYFX_TOTAL_COUNT; i++) {
        const myfx_params_t *p = preset_ptr(i);
        if (p && strcmp(p->id, id) == 0) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* State management / safety helpers                                   */
/* ------------------------------------------------------------------ */

static inline void clear_stream_state(myfx_t *fx)
{
    for (int b = 0; b < MYFX_NBANDS; b++) {
        fx->eqL[b].z1 = fx->eqL[b].z2 = 0.0f;
        fx->eqR[b].z1 = fx->eqR[b].z2 = 0.0f;
    }
    for (int i = 0; i < MYFX_MAX_FILT; i++) {
        fx->filtL[i].z1 = fx->filtL[i].z2 = 0.0f;
        fx->filtR[i].z1 = fx->filtR[i].z2 = 0.0f;
    }
    fx->bsubL.y = fx->bsubR.y = 0.0f;
    fx->bdcL.y = fx->bdcR.y = 0.0f;
    fx->sideLowL.y = 0.0f;
    fx->vhpM.y = fx->vlpM.y = 0.0f;
    fx->vhpS.y = fx->vlpS.y = 0.0f;
    fx->envM.y = 0.0f;
    fx->envDens.y = 0.0f;
    fx->apSide.x1 = fx->apSide.y1 = 0.0f;
    fx->lim_gain = 1.0f;

    if (fx->er_ring && fx->er_size) {
        memset(fx->er_ring, 0, fx->er_size * sizeof(float));
    }
    fx->er_w = 0;
    for (int i = 0; i < MYFX_FDN_LINES; i++) {
        if (fx->fdn_buf[i] && fx->fdn_cap[i]) {
            memset(fx->fdn_buf[i], 0, fx->fdn_cap[i] * sizeof(float));
        }
        fx->fdn_w[i] = 0;
        fx->fdn_damp_s[i] = 0.0f;
    }
}

static void reset_all_state(myfx_t *fx)
{
    clear_stream_state(fx);
    fx->silence_run = 0;
    fx->tail_state = 0;
    fx->tail_gain = 1.0f;
}

/* Avoid ARM denormal arithmetic in filter/reverb states after quiet tails. */
static void flush_small_states(myfx_t *fx)
{
#define ZERO_TINY(v) do { if (fabsf(v) < 1e-18f) (v) = 0.0f; } while (0)
    for (int b = 0; b < MYFX_NBANDS; b++) {
        ZERO_TINY(fx->eqL[b].z1); ZERO_TINY(fx->eqL[b].z2);
        ZERO_TINY(fx->eqR[b].z1); ZERO_TINY(fx->eqR[b].z2);
    }
    for (int i = 0; i < MYFX_MAX_FILT; i++) {
        ZERO_TINY(fx->filtL[i].z1); ZERO_TINY(fx->filtL[i].z2);
        ZERO_TINY(fx->filtR[i].z1); ZERO_TINY(fx->filtR[i].z2);
    }
    ZERO_TINY(fx->bsubL.y); ZERO_TINY(fx->bsubR.y);
    ZERO_TINY(fx->bdcL.y); ZERO_TINY(fx->bdcR.y);
    ZERO_TINY(fx->sideLowL.y);
    ZERO_TINY(fx->vhpM.y); ZERO_TINY(fx->vlpM.y);
    ZERO_TINY(fx->vhpS.y); ZERO_TINY(fx->vlpS.y);
    ZERO_TINY(fx->envM.y); ZERO_TINY(fx->envDens.y);
    ZERO_TINY(fx->apSide.x1); ZERO_TINY(fx->apSide.y1);
    for (int i = 0; i < MYFX_FDN_LINES; i++) ZERO_TINY(fx->fdn_damp_s[i]);
#undef ZERO_TINY
}

/* ------------------------------------------------------------------ */
/* Parameter derivation                                                */
/* ------------------------------------------------------------------ */

static const float k_eq_freq[MYFX_NBANDS] = {
    31.0f, 63.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

static float onepole_a(float sr, float f)
{
    float x = 1.0f - expf(-2.0f * (float)M_PI * f / sr);
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

static void derive(myfx_t *fx, const myfx_params_t *p)
{
    float sr = (float)fx->sr;

    for (int b = 0; b < MYFX_NBANDS; b++) {
        fx->eq_f[b] = k_eq_freq[b];
        bq_peak(&fx->eqL[b], sr, k_eq_freq[b], p->eq[b], 1.2f);
        bq_peak(&fx->eqR[b], sr, k_eq_freq[b], p->eq[b], 1.2f);
    }
    int nf = p->nfilt;
    if (nf < 0) nf = 0;
    if (nf > MYFX_MAX_FILT) nf = MYFX_MAX_FILT;
    for (int i = 0; i < MYFX_MAX_FILT; i++) {
        if (i < nf) {
            const myfx_filt_t *f = &p->filt[i];
            float fq = f->freq > 20.0f ? f->freq : 20.0f;
            float qq = f->q > 0.2f ? f->q : 0.7f;
            if (f->mode == 2) {
                bq_lowshelf(&fx->filtL[i], sr, fq, f->gain, qq);
                bq_lowshelf(&fx->filtR[i], sr, fq, f->gain, qq);
            } else if (f->mode == 3) {
                bq_highshelf(&fx->filtL[i], sr, fq, f->gain, qq);
                bq_highshelf(&fx->filtR[i], sr, fq, f->gain, qq);
            } else {
                bq_peak(&fx->filtL[i], sr, fq, f->gain, qq);
                bq_peak(&fx->filtR[i], sr, fq, f->gain, qq);
            }
        } else {
            memset(&fx->filtL[i], 0, sizeof(fx->filtL[i]));
            memset(&fx->filtR[i], 0, sizeof(fx->filtR[i]));
            fx->filtL[i].b0 = fx->filtR[i].b0 = 1.0f;
        }
    }
    fx->bass_lp_a  = onepole_a(sr, 110.0f);
    fx->dc_a       = onepole_a(sr, 30.0f);
    fx->width_low_a = onepole_a(sr, p->width_low_hz > 20.0f ? p->width_low_hz : 20.0f);
    fx->vocal_hp_a = onepole_a(sr, 1200.0f);
    fx->vocal_lp_a = onepole_a(sr, 4500.0f);
    fx->sideLowL.y = 0.0f;

    fx->width_g     = p->width;
    fx->side_vocal_g = db_to_lin(p->vocal_side_db);
    fx->bass_harm_g = p->bass_harm;
    fx->er_g        = p->er_mix;
    fx->fdn_g       = p->fdn_mix;
    fx->dens_g      = p->dens_mix;
    fx->ceiling     = p->ceiling > 0.0f && p->ceiling <= 1.0f ? p->ceiling : 0.95f;

    fx->dens_thr    = db_to_lin(p->dens_thresh_db);
    fx->dens_exp    = 1.0f / (p->dens_ratio > 1.0f ? p->dens_ratio : 1.0f) - 1.0f;
    fx->dens_makeup = powf(fx->dens_thr, fx->dens_exp);

    /* ER / FDN geometry */
    static const float er_t[MYFX_ER_TAPS] = { 0.0129f, 0.0193f, 0.0277f, 0.0331f, 0.0419f, 0.0493f };
    static const float er_gL[MYFX_ER_TAPS] = { 0.50f, -0.42f, 0.36f, -0.30f, 0.26f, -0.22f };
    static const float er_gR[MYFX_ER_TAPS] = { 0.46f, -0.40f, 0.34f, -0.28f, 0.24f, -0.20f };
    for (int i = 0; i < MYFX_ER_TAPS; i++) {
        fx->er.dL[i] = er_t[i] * sr;
        fx->er.dR[i] = (er_t[i] + 0.0026f) * sr;
        fx->er.gL[i] = er_gL[i];
        fx->er.gR[i] = er_gR[i];
    }

    static const float fdn_base[MYFX_FDN_LINES] = { 0.0297f, 0.0371f, 0.0411f, 0.0437f };
    float size = 0.6f + 0.8f * (p->fdn_size < 0.0f ? 0.0f : (p->fdn_size > 1.0f ? 1.0f : p->fdn_size));
    for (int i = 0; i < MYFX_FDN_LINES; i++) {
        size_t len = (size_t)(fdn_base[i] * size * sr);
        if (len < 8) len = 8;
        if (len > fx->fdn_cap[i]) len = fx->fdn_cap[i];   /* never exceed allocation */
        fx->fdn_len[i] = len;
        if (fx->fdn_w[i] >= len) fx->fdn_w[i] = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

myfx_t *myfx_create(uint32_t sample_rate, int preset)
{
    if (sample_rate < 8000 || sample_rate > 384000) return NULL;
    myfx_t *fx = (myfx_t *)calloc(1, sizeof(*fx));
    if (!fx) return NULL;
    fx->sr = sample_rate;

    size_t er_size = (size_t)(0.085 * sample_rate) + 16;
    fx->er_ring = (float *)calloc(er_size, sizeof(float));
    if (!fx->er_ring) { free(fx); return NULL; }
    fx->er_size = er_size;

    for (int i = 0; i < MYFX_FDN_LINES; i++) {
        size_t cap = (size_t)(0.075 * sample_rate) + 32;
        fx->fdn_buf[i] = (float *)calloc(cap, sizeof(float));
        if (!fx->fdn_buf[i]) { myfx_destroy(fx); return NULL; }
        fx->fdn_cap[i] = cap;   /* capacity; effective length set by derive() */
        fx->fdn_len[i] = cap;
        fx->fdn_w[i] = 0;
        fx->fdn_damp_s[i] = 0.0f;
    }

    fx->lim_gain = 1.0f;
    fx->apSide.c = 0.5f;
    fx->envM.y = 0.0f;
    fx->envDens.y = 0.0f;

    if (preset < 0 || preset >= MYFX_TOTAL_COUNT) preset = 2;
    fx->preset = preset;
    fx->p = *preset_ptr(preset);
    derive(fx, &fx->p);
    reset_all_state(fx);
    return fx;
}

void myfx_destroy(myfx_t *fx)
{
    if (!fx) return;
    free(fx->er_ring);
    for (int i = 0; i < MYFX_FDN_LINES; i++) free(fx->fdn_buf[i]);
    free(fx);
}

int myfx_set_preset(myfx_t *fx, int index)
{
    const myfx_params_t *pp = preset_ptr(index);
    if (!fx || !pp) return -1;
    fx->preset = index;
    fx->p = *pp;
    derive(fx, &fx->p);
    /* Drop the previous preset's EQ/reverb/limiter memory so its tail cannot
     * bleed into the new sound (and filter coefficient jumps stay click-free). */
    reset_all_state(fx);
    return 0;
}

int myfx_apply_tuning(myfx_t *fx, const char *cfg)
{
    if (!fx || !fx->p.id || !fx->p.id[0]) return 0;
    if (!cfg || !cfg[0]) return 0;
    const char *id = fx->p.id;
    size_t idl = strlen(id);
    const char *p = cfg;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        while (len && p[len - 1] == '\r') len--;
        if (len < idl + 4) { if (!e) break; p = e + 1; continue; }
        const char *bar = memchr(p, '|', len);
        if (!bar) { if (!e) break; p = e + 1; continue; }
        char line[1536];
        size_t ll = len;
        if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll);
        line[ll] = 0;
        char *rest = strchr(line, '|');
        if (!rest) { if (!e) break; p = e + 1; continue; }
        *rest++ = 0;
        char *save = NULL;
        char *kind = strtok_r(rest, ",", &save);
        char *pid = strtok_r(NULL, ",", &save);
        if (kind && strcmp(kind, "D") == 0 && pid && strcmp(pid, id) == 0) {
            int applied = 0;
            char *tok;
            while ((tok = strtok_r(NULL, ",", &save)) != NULL) {
                char *eq = strchr(tok, '=');
                if (!eq) continue;
                *eq = 0;
                char *endp = NULL;
                float v = strtof(eq + 1, &endp);
                if (!endp || *endp || !isfinite(v)) continue;
                if (strncmp(tok, "eq", 2) == 0 && tok[2] >= '0' && tok[2] <= '9' && tok[3] == 0) {
                    int bi = tok[2] - '0';
                    if (v < -18.0f) v = -18.0f;
                    if (v > 18.0f) v = 18.0f;
                    fx->p.eq[bi] = v;
                    applied = 1;
                } else if (strcmp(tok, "preamp") == 0) {
                    if (v < -12.0f) v = -12.0f;
                    if (v > 12.0f) v = 12.0f;
                    fx->p.preamp_db = v;
                    applied = 1;
                } else if (strcmp(tok, "bass") == 0) {
                    if (v < 0.0f) v = 0.0f;
                    if (v > 1.0f) v = 1.0f;
                    fx->p.bass_harm = v;
                    applied = 1;
                } else if (strcmp(tok, "vocal") == 0) {
                    if (v < 0.0f) v = 0.0f;
                    if (v > 12.0f) v = 12.0f;
                    fx->p.vocal_db = v;
                    applied = 1;
                } else if (strcmp(tok, "width") == 0) {
                    if (v < 0.0f) v = 0.0f;
                    if (v > 3.0f) v = 3.0f;
                    fx->p.width = v;
                    applied = 1;
                } else if (strcmp(tok, "er") == 0) {
                    if (v < 0.0f) v = 0.0f;
                    if (v > 0.9f) v = 0.9f;
                    fx->p.er_mix = v;
                    applied = 1;
                } else if (strcmp(tok, "fdn") == 0) {
                    if (v < 0.0f) v = 0.0f;
                    if (v > 0.9f) v = 0.9f;
                    fx->p.fdn_mix = v;
                    applied = 1;
                } else if (strcmp(tok, "fdn_size") == 0) {
                    if (v < 0.2f) v = 0.2f;
                    if (v > 0.98f) v = 0.98f;
                    fx->p.fdn_size = v;
                    applied = 1;
                } else if (strcmp(tok, "dens") == 0) {
                    if (v < 0.0f) v = 0.0f;
                    if (v > 1.0f) v = 1.0f;
                    fx->p.dens_mix = v;
                    applied = 1;
                }
            }
            if (applied) {
                derive(fx, &fx->p);
                reset_all_state(fx);
                return 1;
            }
            return 0;
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

float myfx_last_gain_reduction_db(const myfx_t *fx)
{
    if (!fx) return 0.0f;
    return 20.0f * log10f(fx->lim_gain > 1e-6f ? fx->lim_gain : 1e-6f);
}

/* ------------------------------------------------------------------ */
/* Process                                                             */
/* ------------------------------------------------------------------ */

static inline float tanhf_fast(float x)
{
    if (x > 4.0f) return 1.0f;
    if (x < -4.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

void myfx_process(myfx_t *fx, float *buf, size_t frames)
{
    if (!fx || !buf || frames == 0) return;
    const myfx_params_t *p = &fx->p;
    if (fx->preset == 0 || strcmp(p->id, "fq:origin") == 0) return; /* 原样直通 */

    const float pre = db_to_lin(p->preamp_db);
    const float sr = (float)fx->sr;
    const float lim_rel = 1.0f - expf(-1.0f / (0.080f * sr));
    const float tail_fade = 1.0f - expf(-1.0f / (0.004f * sr));
    const float tail_restore = 1.0f - expf(-1.0f / (0.012f * sr));
    const uint32_t silence_flush = (uint32_t)(sr / 50.0f); /* 20 ms */
    const float env_a = 1.0f - expf(-1.0f / (0.010f * (float)fx->sr));
    const float env_r = 1.0f - expf(-1.0f / (0.120f * (float)fx->sr));
    const float damp_a = 1.0f - 0.85f * (p->fdn_damp < 0 ? 0 : (p->fdn_damp > 1 ? 1 : p->fdn_damp));
    const float fb_gain = 0.55f + 0.30f * (p->fdn_size < 0 ? 0 : (p->fdn_size > 1 ? 1 : p->fdn_size));
    const float dens_thr = fx->dens_thr;
    const float dens_exp = fx->dens_exp;
    const float dens_makeup = fx->dens_makeup;
    const float dens_mix = fx->dens_g;
    const float ceiling = fx->ceiling;

    for (size_t n = 0; n < frames; n++) {
        float inL = buf[2 * n];
        float inR = buf[2 * n + 1];
        if (!isfinite(inL)) inL = 0.0f;
        if (!isfinite(inR)) inR = 0.0f;
        int quiet = (fabsf(inL) < 1.0e-5f && fabsf(inR) < 1.0e-5f);

        if (fx->tail_state == 2) {
            if (quiet) {
                if (fx->silence_run < 0xffffffffu) fx->silence_run++;
                buf[2 * n] = 0.0f;
                buf[2 * n + 1] = 0.0f;
                continue;
            }
            /* fresh audio after digital silence: states are already clean */
            fx->tail_state = 0;
            fx->tail_gain = 1.0f;
            fx->silence_run = 0;
        }
        if (quiet) {
            if (fx->silence_run < 0xffffffffu) fx->silence_run++;
        } else {
            fx->silence_run = 0;
        }
        if (fx->tail_state == 1) {
            if (!quiet) fx->tail_state = 0;   /* audio resumed mid-fade */
        } else if (fx->silence_run >= silence_flush) {
            fx->tail_state = 1;               /* start fast wet-tail fade */
        }
        float tg = fx->tail_gain;
        if (fx->tail_state == 1) {
            tg += (0.0f - tg) * tail_fade;
            if (tg < 0.0008f) {
                fx->tail_gain = 0.0f;
                fx->tail_state = 2;
                fx->silence_run = silence_flush;
                clear_stream_state(fx);
                buf[2 * n] = 0.0f;
                buf[2 * n + 1] = 0.0f;
                continue;
            }
        } else {
            tg += (1.0f - tg) * tail_restore;
        }
        fx->tail_gain = tg;

        float L = inL * pre;
        float R = inR * pre;

        /* ---- 10-band peaking EQ ---------------------------------- */
        for (int b = 0; b < MYFX_NBANDS; b++) {
            if (p->eq[b] != 0.0f) {
                L = bq_tick(&fx->eqL[b], L);
                R = bq_tick(&fx->eqR[b], R);
            }
        }

        /* ---- imported preset extra biquads ------------------------ */
        for (int i = 0; i < p->nfilt && i < MYFX_MAX_FILT; i++) {
            if (p->filt[i].gain != 0.0f) {
                L = bq_tick(&fx->filtL[i], L);
                R = bq_tick(&fx->filtR[i], R);
            }
        }

        /* ---- parallel harmonic bass ------------------------------ */
        if (fx->bass_harm_g > 0.0f) {
            float lowL = lp_tick(&fx->bsubL, L, fx->bass_lp_a);
            float lowR = lp_tick(&fx->bsubR, R, fx->bass_lp_a);
            /* 2nd harmonic + DC block */
            float hL = lowL * lowL * 3.0f;
            float hR = lowR * lowR * 3.0f;
            hL -= lp_tick(&fx->bdcL, hL, fx->dc_a);
            hR -= lp_tick(&fx->bdcR, hR, fx->dc_a);
            L += fx->bass_harm_g * hL;
            R += fx->bass_harm_g * hR;
        }

        /* ---- M/S -------------------------------------------------- */
        float mid  = 0.5f * (L + R);
        float side = 0.5f * (L - R);

        /* dynamic vocal centre lift (band-limited, envelope gated) */
        if (p->vocal_db != 0.0f || fx->side_vocal_g != 1.0f) {
            float mh = mid - lp_tick(&fx->vhpM, mid, fx->vocal_hp_a);
            float bandM = lp_tick(&fx->vlpM, mh, fx->vocal_lp_a);
            float a = fabsf(bandM);
            float e = fx->envM.y;
            e += (a > e) ? env_a * (a - e) : env_r * (a - e);
            fx->envM.y = e;
            float gate = e / (e + p->vocal_gate + 1e-9f);
            if (p->vocal_db != 0.0f && gate > 1e-4f) {
                float g = db_to_lin(p->vocal_db * gate);
                mid += (g - 1.0f) * bandM;
            }
            if (fx->side_vocal_g != 1.0f) {
                float sh = side - lp_tick(&fx->vhpS, side, fx->vocal_hp_a);
                float bandS = lp_tick(&fx->vlpS, sh, fx->vocal_lp_a);
                side += (fx->side_vocal_g - 1.0f) * bandS;
            }
        }

        /* ---- width: bass centred, mid/high side scaled ------------ */
        if (fx->width_g != 1.0f) {
            float sideLow = lp_tick(&fx->sideLowL, side, fx->width_low_a);
            float sideHigh = side - sideLow;
            side = sideHigh * fx->width_g + sideLow * p->bass_side_gain;
        }
        if (p->decor > 0.0f) {
            float d = ap_tick(&fx->apSide, side);
            side = side * (1.0f - p->decor) + d * p->decor;
        }

        L = mid + side;
        R = mid - side;

        /* ---- early reflections (mono send) ------------------------ */
        if (fx->er_g > 0.0f) {
            fx->er_ring[fx->er_w] = 0.5f * (L + R);
            float l = 0.0f, r = 0.0f;
            for (int i = 0; i < MYFX_ER_TAPS; i++) {
                int dL = (int)fx->er.dL[i], dR = (int)fx->er.dR[i];
                size_t iL = (fx->er_w + fx->er_size - (size_t)dL) % fx->er_size;
                size_t iR = (fx->er_w + fx->er_size - (size_t)dR) % fx->er_size;
                l += fx->er.gL[i] * fx->er_ring[iL];
                r += fx->er.gR[i] * fx->er_ring[iR];
            }
            fx->er_w = (fx->er_w + 1) % fx->er_size;
            L += fx->er_g * l * tg;
            R += fx->er_g * r * tg;
        }

        /* ---- small FDN reverb ------------------------------------- */
        if (fx->fdn_g > 0.0f) {
            float d[MYFX_FDN_LINES];
            for (int i = 0; i < MYFX_FDN_LINES; i++) {
                d[i] = fx->fdn_buf[i][fx->fdn_w[i]];
            }
            /* 4x4 Hadamard (normalised by 0.5) */
            float h0 = d[0] + d[1] + d[2] + d[3];
            float h1 = d[0] - d[1] + d[2] - d[3];
            float h2 = d[0] + d[1] - d[2] - d[3];
            float h3 = d[0] - d[1] - d[2] + d[3];
            float src = 0.5f * (L + R);
            float s[MYFX_FDN_LINES] = { h0, h1, h2, h3 };
            for (int i = 0; i < MYFX_FDN_LINES; i++) {
                fx->fdn_damp_s[i] += damp_a * (0.5f * s[i] * fb_gain - fx->fdn_damp_s[i]);
                float v = src + fx->fdn_damp_s[i];
                fx->fdn_buf[i][fx->fdn_w[i]] = v;
                fx->fdn_w[i]++;
                if (fx->fdn_w[i] >= fx->fdn_len[i]) fx->fdn_w[i] = 0;
            }
            L += fx->fdn_g * 0.5f * (d[0] - d[2]) * tg;
            R += fx->fdn_g * 0.5f * (d[1] - d[3]) * tg;
        }

        /* ---- parallel density compressor -------------------------- */
        if (dens_mix > 0.0f) {
            float a = fmaxf(fabsf(L), fabsf(R));
            float e = fx->envDens.y;
            e += (a > e) ? env_a * (a - e) : env_r * (a - e);
            fx->envDens.y = e;
            if (e > dens_thr) {
                float g = powf(e / dens_thr, dens_exp) * dens_makeup;
                L += dens_mix * (L * g - L);
                R += dens_mix * (R * g - R);
            }
        }

        /* ---- peak limiter (original behaviour, unchanged) ---------- */
        {
            float pk = fmaxf(fabsf(L), fabsf(R));
            float need = (pk > ceiling) ? ceiling / pk : 1.0f;
            if (need < fx->lim_gain) fx->lim_gain = need;
            else fx->lim_gain += (need - fx->lim_gain) * lim_rel;
            L *= fx->lim_gain;
            R *= fx->lim_gain;
            /* final safety clip (should never be reached) */
            if (L > 1.0f) L = 1.0f; else if (L < -1.0f) L = -1.0f;
            if (R > 1.0f) R = 1.0f; else if (R < -1.0f) R = -1.0f;
            if (!isfinite(L) || !isfinite(R)) {
                clear_stream_state(fx);
                L = 0.0f;
                R = 0.0f;
            }
        }

        buf[2 * n] = L;
        buf[2 * n + 1] = R;
    }
    flush_small_states(fx);
    (void)tanhf_fast;
}