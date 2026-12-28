/*
 * OxyFX - global audio effect for rooted Android (Magisk/KernelSU)
 * DSP core: dry/wet convolution-free spatial engine + preset table.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * All parameters in myfx_params_t are plain floats so a preset can be
 * edited (or swapped) without touching the AudioEffect glue.
 */
#ifndef MYFX_DSP_H
#define MYFX_DSP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MYFX_MAX_FILT 8

/* Extra biquad filter used by imported app presets.
 * mode: 1 = peaking, 2 = low shelf, 3 = high shelf */
typedef struct {
    uint8_t mode;
    float   freq;
    float   q;
    float   gain;      /* dB */
} myfx_filt_t;

typedef struct {
    const char *id;        /* stable id used in preset.conf            */
    const char *name;      /* display name (UTF-8, Chinese)            */
    const char *note;      /* one-line character description           */

    float preamp_db;       /* input trim before the chain              */

    /* 10-band graphic EQ, dB, bands: 31 63 125 250 500 1k 2k 4k 8k 16k */
    float eq[10];

    /* -- bass section ------------------------------------------------- */
    float bass_harm;       /* 0..1  parallel harmonic bass (2nd harm)  */
    float bass_side_gain;  /* side-channel gain under 120 Hz (0=mono)  */

    /* -- vocal / centre section (M/S domain) --------------------------- */
    float vocal_db;        /* dynamic presence boost on mid (dB, 0..6) */
    float vocal_side_db;   /* static attenuation of side in vocal band */
    float vocal_gate;      /* envelope threshold for the dynamic gate  */

    /* -- width / space ------------------------------------------------- */
    float width;           /* side gain above width_low_hz (1=no change)*/
    float width_low_hz;    /* below this the side signal is centred     */
    float decor;           /* 0..1 diffuse side via allpass chain       */
    float er_mix;          /* 0..1 early-reflection gain                 */
    float fdn_mix;         /* 0..1 small FDN reverb send                 */
    float fdn_size;        /* 0..1  0.4..0.95                           */
    float fdn_damp;        /* 0..1  HF damping in the feedback loop     */

    /* -- dynamics ------------------------------------------------------ */
    float dens_mix;        /* 0..1 parallel compression mix              */
    float dens_thresh_db;  /* -36..-6                                    */
    float dens_ratio;      /* 1..8                                        */
    float ceiling;         /* limiter ceiling (linear, e.g. 0.95)        */

    /* -- imported app-preset extras (zero => unused) -------------------- */
    int         nfilt;     /* 0..MYFX_MAX_FILT                           */
    myfx_filt_t filt[MYFX_MAX_FILT];
} myfx_params_t;

typedef struct myfx myfx_t;

/* Returns a new instance or NULL. preset = -1 keeps factory default. */
myfx_t *myfx_create(uint32_t sample_rate, int preset);
void    myfx_destroy(myfx_t *fx);

/* Preset table access (thread-safe, read only after init). */
int         myfx_preset_count(void);
const char *myfx_preset_id(int index);
const char *myfx_preset_name(int index);
const char *myfx_preset_note(int index);
int         myfx_preset_find(const char *id);

/* Switch preset. Linear crossfade of the audio path is not required:
 * parameters jump, but every filter is re-derived smoothly (biquads are
 * re-designed with state preserved). Returns 0 on success. */
int myfx_set_preset(myfx_t *fx, int index);

/* Apply optional per-preset tuning overrides from a sidecar config:
 * lines "token|D,<preset-id>,key=val,key=val...". Only the line whose
 * preset-id matches the current preset is applied. Realtime-safe after
 * parsing; returns 1 if applied, 0 if no matching line, -1 on error. */
int myfx_apply_tuning(myfx_t *fx, const char *cfg);

/* Process interleaved stereo float frames in place. Realtime safe:
 * no allocation, no locks, no syscalls. */
void myfx_process(myfx_t *fx, float *interleaved, size_t frames);

/* One-pole smoothers / meters exposed for tests. */
float myfx_last_gain_reduction_db(const myfx_t *fx);

#ifdef __cplusplus
}
#endif

#endif /* MYFX_DSP_H */