/*
 * OxyFX - optional RawS Music equalizer/advanced processing overlay.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Implements the subset of RawS Music selected for OxyFX:
 *   BassBoost -> TrebleBoost -> ParametricEQ (or GraphicEQ) ->
 *   AutoPeakLimiter -> ExperimentalGain soft-clip stage.
 * Portions are adapted from QFDY-GZC/RawS-Music (Apache-2.0); see
 * third_party/RawS-Music/LICENSE and NOTICE.
 */
#ifndef OXYFX_RAWS_OVERLAY_H
#define OXYFX_RAWS_OVERLAY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct raws_overlay raws_overlay_t;

/* Creates an instance with the default (disabled) configuration. */
raws_overlay_t *raws_overlay_create(uint32_t sample_rate);
void raws_overlay_destroy(raws_overlay_t *o);

/* Applies an OXYRAWS1 config line. Empty or invalid input disables the
 * overlay while keeping the previously parsed settings. Returns 1 when a
 * valid config was applied, 0 otherwise. */
int raws_overlay_apply_config(raws_overlay_t *o, const char *text);

/* Process interleaved stereo float frames in place. No allocation/locks. */
void raws_overlay_process(raws_overlay_t *o, float *samples, int frames);

int raws_overlay_enabled(const raws_overlay_t *o);
float raws_overlay_gain_reduction_db(const raws_overlay_t *o);

#ifdef __cplusplus
}
#endif

#endif /* OXYFX_RAWS_OVERLAY_H */