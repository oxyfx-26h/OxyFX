/*
 * OxyFX - AudioEffect HAL glue (libmyfx.so).
 *
 * Implements the audio_effect_library_t entry points expected by
 * AudioFlinger's EffectsFactory (AELI symbol).  The effect itself is
 * a post-processing music effect bound through audio_effects.xml:
 *
 *   <library name="oxyfx" path="libmyfx.so"/>
 *   <effect name="oxyfx" library="oxyfx" uuid="7b3e9a12-4c1d-4f6e-9a2b-0c1d2e3f4a5b"/>
 *   <postprocess><stream type="music"><apply effect="oxyfx"/></stream></postprocess>
 *
 * Real-time notes: process() never allocates, never locks.  All scratch
 * memory is reserved in create_effect()/SET_CONFIG.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#define LOG_TAG "OxyFX"
#include "myfx_hal.h"
#include "myfx_dsp.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef MYFX_PRESET_FILE
#define MYFX_PRESET_FILE "/data/misc/audio/oxyfx_preset"
#endif

#define TMP_FRAMES 2048
#define MAX_OUT_CH 2

/* type == uuid for our proprietary effect; text form:
 * 7b3e9a12-4c1d-4f6e-9a2b-0c1d2e3f4a5b */
static const effect_uuid_t kMyfxUuid = {
    0x7b3e9a12u, 0x4c1du, 0x4f6eu, 0x9a2bu,
    { 0x0c, 0x1d, 0x2e, 0x3f, 0x4a, 0x5b }
};

typedef struct {
    const struct effect_interface_s *itfe;
    effect_config_t cfg;
    int32_t  sessionId;
    int32_t  ioId;
    myfx_t  *dsp;
    int      enabled;
    int      preset;
    uint32_t sr;
    float   *tmp;          /* TMP_FRAMES * 2 floats */
    char     preset_txt[64];  /* last text read from the preset file */
    uint32_t poll_acc;        /* frames since last preset file poll */
} myfx_effect;

static const struct effect_interface_s g_interface;

/* ------------------------------------------------------------------ */
/* Preset configuration file                                           */
/* ------------------------------------------------------------------ */

/* Read the one-line preset id (e.g. "vocal") from the file into out.
 * Returns 1 if a non-empty token was read, 0 otherwise. */
static int read_preset_text(char *out, size_t outsz)
{
    char buf[64];
    int fd = open(MYFX_PRESET_FILE, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    char *p = buf;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    char *e = p;
    while (*e && *e != '\n' && *e != '\r' && *e != ' ' && *e != '\t') e++;
    *e = '\0';
    if (*p == '\0' || outsz == 0) return 0;
    size_t i = 0;
    while (p[i] && i + 1 < outsz) { out[i] = p[i]; i++; }
    out[i] = '\0';
    return 1;
}

static int preset_index_from_text(const char *p)
{
    int idx = myfx_preset_find(p);
    if (idx >= 0) return idx;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end != p && v >= 0 && v < myfx_preset_count()) return (int)v;
    return -1;
}

/* One line: preset id (e.g. "vocal") or index.  Written by oxyfx.sh. */
static int load_preset_from_file(void)
{
    char buf[64];
    if (!read_preset_text(buf, sizeof(buf))) return -1;
    return preset_index_from_text(buf);
}

/* Called from process() roughly every 120 ms: hot-apply a preset change
 * written by oxyfx.sh / the WebUI, without restarting audioserver. */
static void poll_preset_file(myfx_effect *e)
{
    char buf[64];
    if (!read_preset_text(buf, sizeof(buf))) return;
    if (strncmp(buf, e->preset_txt, sizeof(e->preset_txt) - 1) == 0) return;
    strncpy(e->preset_txt, buf, sizeof(e->preset_txt) - 1);
    e->preset_txt[sizeof(e->preset_txt) - 1] = '\0';
    int idx = preset_index_from_text(buf);
    if (idx >= 0 && idx != e->preset && e->dsp) {
        e->preset = idx;
        myfx_set_preset(e->dsp, idx);
    }
}

/* ------------------------------------------------------------------ */
/* process                                                             */
/* ------------------------------------------------------------------ */

static int32_t eff_process(effect_handle_t self, audio_buffer_t *inBuffer,
                           audio_buffer_t *outBuffer)
{
    myfx_effect *e = (myfx_effect *)self;
    if (!e || !e->dsp) return -EINVAL;
    if (!inBuffer || !outBuffer || !inBuffer->raw || !outBuffer->raw) return -EINVAL;
    if (!e->enabled) return 0;

    size_t frames = inBuffer->frameCount < outBuffer->frameCount
                        ? inBuffer->frameCount : outBuffer->frameCount;
    if (frames == 0) return 0;

    /* hot reload: check the preset file every ~8192 frames (~0.17 s @48k) */
    e->poll_acc += (uint32_t)frames;
    if (e->poll_acc >= 8192) {
        e->poll_acc = 0;
        poll_preset_file(e);
    }

    uint32_t fmt = e->cfg.outputCfg.format ? e->cfg.outputCfg.format
                                           : e->cfg.inputCfg.format;
    if (fmt == 0) fmt = e->cfg.inputCfg.format;

    /* "off" preset: leave the buffer untouched (bit exact).  Only copy if
     * the framework gave us separate in/out buffers. */
    if (e->preset == 0) {
        if (inBuffer->raw != outBuffer->raw) {
            size_t bps = (fmt == MYFX_FMT_PCM_FLOAT) ? 4 :
                         (fmt == MYFX_FMT_PCM_16) ? 2 :
                         (fmt == MYFX_FMT_PCM_24_PACKED) ? 3 : 4;
            memmove(outBuffer->raw, inBuffer->raw, frames * 2 * bps);
        }
        return 0;
    }

    if (fmt == MYFX_FMT_PCM_FLOAT) {
        if (inBuffer->raw != outBuffer->raw)
            memmove(outBuffer->raw, inBuffer->raw, frames * 2 * sizeof(float));
        myfx_process(e->dsp, outBuffer->f32, frames);
        return 0;
    }

    if (fmt == MYFX_FMT_PCM_16 || fmt == MYFX_FMT_PCM_32) {
        size_t done = 0;
        while (done < frames) {
            size_t n = frames - done;
            if (n > TMP_FRAMES) n = TMP_FRAMES;
            float *t = e->tmp;
            if (fmt == MYFX_FMT_PCM_16) {
                const int16_t *s = inBuffer->s16 + done * 2;
                for (size_t i = 0; i < n * 2; i++) t[i] = (float)s[i] * (1.0f / 32768.0f);
            } else {
                const int32_t *s = inBuffer->s32 + done * 2;
                for (size_t i = 0; i < n * 2; i++)
                    t[i] = (float)((double)s[i] * (1.0 / 2147483648.0));
            }
            myfx_process(e->dsp, t, n);
            if (fmt == MYFX_FMT_PCM_16) {
                int16_t *d = outBuffer->s16 + done * 2;
                for (size_t i = 0; i < n * 2; i++) {
                    float v = t[i] * 32768.0f;
                    if (v > 32767.0f) v = 32767.0f;
                    if (v < -32768.0f) v = -32768.0f;
                    d[i] = (int16_t)lrintf(v);
                }
            } else {
                int32_t *d = outBuffer->s32 + done * 2;
                for (size_t i = 0; i < n * 2; i++) {
                    double v = (double)t[i] * 2147483648.0;
                    if (v > 2147483647.0) v = 2147483647.0;
                    if (v < -2147483648.0) v = -2147483648.0;
                    d[i] = (int32_t)llrint(v);
                }
            }
            done += n;
        }
        return 0;
    }

    /* Unsupported format (8.24, packed 24, ...): pass through untouched.
     * This keeps the chain audible instead of silent on unusual routes. */
    if (inBuffer->raw != outBuffer->raw) {
        size_t bytes = frames * 2 * (fmt == MYFX_FMT_PCM_24_PACKED ? 3 : 4);
        memmove(outBuffer->raw, inBuffer->raw, bytes);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* descriptor                                                          */
/* ------------------------------------------------------------------ */

static void fill_descriptor(effect_descriptor_t *d)
{
    memset(d, 0, sizeof(*d));
    d->type = kMyfxUuid;
    d->uuid = kMyfxUuid;
    d->apiVersion = EFFECT_CONTROL_API_VERSION;
    d->flags = EFFECT_FLAG_TYPE_POST_PROC | EFFECT_FLAG_INSERT_LAST;
    d->cpuLoad = 120;      /* ~1.2 % of one core at 48 kHz stereo */
    d->memoryUsage = 64;   /* units of 1 KB */
    strncpy(d->name, "OxyFX Global", EFFECT_STRING_LEN_MAX - 1);
    strncpy(d->implementor, "OxyFX", EFFECT_STRING_LEN_MAX - 1);
}

/* ------------------------------------------------------------------ */
/* command                                                             */
/* ------------------------------------------------------------------ */

static void set_int_reply(uint32_t *replySize, void *pReplyData, int32_t v, int32_t *status)
{
    if (replySize && pReplyData && *replySize >= sizeof(int32_t)) {
        *(int32_t *)pReplyData = v;
        *replySize = sizeof(int32_t);
    }
    if (status) *status = 0;
}

static int32_t eff_command(effect_handle_t self, uint32_t cmdCode, uint32_t cmdSize,
                           void *pCmdData, uint32_t *replySize, void *pReplyData)
{
    myfx_effect *e = (myfx_effect *)self;
    if (!e) return -EINVAL;

    switch (cmdCode) {
    case EFFECT_CMD_INIT: {
        int32_t st = 0;
        set_int_reply(replySize, pReplyData, 0, &st);
        return st;
    }
    case EFFECT_CMD_SET_CONFIG: {
        if (!pCmdData || cmdSize < sizeof(effect_config_t)) return -EINVAL;
        e->cfg = *(effect_config_t *)pCmdData;
        uint32_t sr = e->cfg.inputCfg.samplingRate;
        if (sr < 8000 || sr > 384000) sr = 48000;
        if (sr != e->sr || !e->dsp) {
            myfx_t *nd = myfx_create(sr, e->preset);
            if (!nd) return -ENOMEM;
            if (e->dsp) myfx_destroy(e->dsp);
            e->dsp = nd;
            e->sr = sr;
        }
        /* pick up an updated preset file (stream open / device switch) */
        char ptxt[64];
        if (read_preset_text(ptxt, sizeof(ptxt))) {
            strncpy(e->preset_txt, ptxt, sizeof(e->preset_txt) - 1);
            e->preset_txt[sizeof(e->preset_txt) - 1] = '\0';
            int p = preset_index_from_text(ptxt);
            if (p >= 0 && p != e->preset) {
                e->preset = p;
                myfx_set_preset(e->dsp, p);
            }
        }
        return 0;
    }
    case EFFECT_CMD_GET_CONFIG: {
        if (!replySize || !pReplyData || *replySize < sizeof(effect_config_t)) return -EINVAL;
        memcpy(pReplyData, &e->cfg, sizeof(effect_config_t));
        *replySize = sizeof(effect_config_t);
        return 0;
    }
    case EFFECT_CMD_RESET: {
        if (e->dsp) {
            myfx_t *nd = myfx_create(e->sr ? e->sr : 48000, e->preset);
            if (nd) { myfx_destroy(e->dsp); e->dsp = nd; }
        }
        return 0;
    }
    case EFFECT_CMD_ENABLE:
        e->enabled = 1;
        if (replySize) *replySize = 0;
        return 0;
    case EFFECT_CMD_DISABLE:
        e->enabled = 0;
        if (replySize) *replySize = 0;
        return 0;
    case EFFECT_CMD_SET_PARAM: {
        if (!pCmdData || cmdSize < sizeof(effect_param_t)) return -EINVAL;
        const effect_param_t *p = (const effect_param_t *)pCmdData;
        if (p->psize < sizeof(int32_t)) return -EINVAL;
        int32_t pid = *(const int32_t *)p->data;
        const char *val = p->data + ((p->psize + 3) & ~3u);
        if (pid == 0 && p->vsize >= sizeof(int32_t)) {
            int32_t idx = *(const int32_t *)val;
            if (idx < 0 || idx >= myfx_preset_count()) return -EINVAL;
            e->preset = idx;
            if (e->dsp) myfx_set_preset(e->dsp, idx);
            return 0;
        }
        return -EINVAL;
    }
    case EFFECT_CMD_GET_PARAM: {
        if (!pCmdData || !replySize || !pReplyData) return -EINVAL;
        const effect_param_t *p = (const effect_param_t *)pCmdData;
        if (p->psize < sizeof(int32_t)) return -EINVAL;
        int32_t pid = *(const int32_t *)p->data;
        if (pid != 0) return -EINVAL;
        uint32_t need = sizeof(effect_param_t) + 4 + 4;
        if (*replySize < need) { *replySize = need; return -EINVAL; }
        effect_param_t *r = (effect_param_t *)pReplyData;
        r->status = 0;
        r->psize = 4;
        r->vsize = 4;
        *(int32_t *)r->data = 0;
        *(int32_t *)(r->data + 4) = e->preset;
        *replySize = need;
        return 0;
    }
    case EFFECT_CMD_SET_DEVICE:
    case EFFECT_CMD_SET_VOLUME:
    case EFFECT_CMD_SET_AUDIO_MODE:
        return 0;
    default:
        return -EINVAL;
    }
}

static int32_t eff_get_descriptor(effect_handle_t self, effect_descriptor_t *pDescriptor)
{
    (void)self;
    if (!pDescriptor) return -EINVAL;
    fill_descriptor(pDescriptor);
    return 0;
}

static const struct effect_interface_s g_interface = {
    .process = eff_process,
    .command = eff_command,
    .get_descriptor = eff_get_descriptor,
    .process_reverse = NULL,
};

/* ------------------------------------------------------------------ */
/* library API                                                         */
/* ------------------------------------------------------------------ */

static int32_t lib_create(const effect_uuid_t *uuid, int32_t sessionId, int32_t ioId,
                          effect_handle_t *pHandle)
{
    if (!pHandle) return -EINVAL;
    if (uuid && memcmp(uuid, &kMyfxUuid, sizeof(kMyfxUuid)) != 0) return -ENOENT;

    myfx_effect *e = (myfx_effect *)calloc(1, sizeof(*e));
    if (!e) return -ENOMEM;
    e->tmp = (float *)calloc(TMP_FRAMES * 2, sizeof(float));
    if (!e->tmp) { free(e); return -ENOMEM; }

    e->itfe = &g_interface;
    e->sessionId = sessionId;
    e->ioId = ioId;

    int preset = load_preset_from_file();
    if (preset < 0) preset = 1;  /* "flat": transparent, limiter only */
    char ptxt0[64];
    if (read_preset_text(ptxt0, sizeof(ptxt0))) {
        strncpy(e->preset_txt, ptxt0, sizeof(e->preset_txt) - 1);
        e->preset_txt[sizeof(e->preset_txt) - 1] = '\0';
    }
    e->preset = preset;
    e->sr = 48000;
    e->dsp = myfx_create(e->sr, preset);
    if (!e->dsp) { free(e->tmp); free(e); return -ENOMEM; }

    e->cfg.inputCfg.samplingRate = e->sr;
    e->cfg.inputCfg.channels = 2;
    e->cfg.inputCfg.format = MYFX_FMT_PCM_FLOAT;
    e->cfg.outputCfg = e->cfg.inputCfg;

    *pHandle = (effect_handle_t)e;
    return 0;
}

static int32_t lib_create_3_1(const effect_uuid_t *uuid, int32_t sessionId, int32_t ioId,
                              int32_t deviceId, effect_handle_t *pHandle)
{
    (void)deviceId;
    return lib_create(uuid, sessionId, ioId, pHandle);
}

static int32_t lib_release(effect_handle_t handle)
{
    myfx_effect *e = (myfx_effect *)handle;
    if (!e) return -EINVAL;
    myfx_destroy(e->dsp);
    free(e->tmp);
    free(e);
    return 0;
}

static int32_t lib_get_descriptor(const effect_uuid_t *uuid, effect_descriptor_t *pDescriptor)
{
    if (!pDescriptor) return -EINVAL;
    if (uuid && memcmp(uuid, &kMyfxUuid, sizeof(kMyfxUuid)) != 0) return -ENOENT;
    fill_descriptor(pDescriptor);
    return 0;
}

__attribute__((visibility("default")))
const audio_effect_library_t AUDIO_EFFECT_LIBRARY_INFO_SYM = {
    .tag = AUDIO_EFFECT_LIBRARY_TAG,
    .version = EFFECT_LIBRARY_API_VERSION,
    .name = "OxyFX",
    .implementor = "OxyFX",
    .create_effect = lib_create,
    .release_effect = lib_release,
    .get_descriptor = lib_get_descriptor,
    .create_effect_3_1 = lib_create_3_1,
};