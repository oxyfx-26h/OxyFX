/* qqfx: OxyFX wrapper around Tencent SuperSound3 (libSuperSound3.so).
 * Loads official QQ Music ".aep" and Voyage/达人的 ".qmaep" effects and
 * runs PCM through the real QQ effect engine. SPDX-License-Identifier: Apache-2.0 */
#ifndef OXYFX_QQFX_H
#define OXYFX_QQFX_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct qqfx qqfx_t;
qqfx_t *qqfx_create(uint32_t sample_rate, uint32_t channels);
/* token like "r505"/"u869"/"e4" -> /vendor/lib64/soundfx/qq/<token>.aep|.qmaep */
int qqfx_load_token(qqfx_t *q, const char *token);
/* tune_cfg: multi-line "token|Q,<token>,<ae>.<idx>=<val>,..." (may be NULL/empty) */
int qqfx_load_token_ex(qqfx_t *q, const char *token, const char *tune_cfg);
/* in-place, interleaved float, exactly `frames` frames are replaced */
int qqfx_process(qqfx_t *q, float *buf, int frames);
void qqfx_destroy(qqfx_t *q);
const char *qqfx_last_error(void);
#ifdef __cplusplus
}
#endif
#endif
