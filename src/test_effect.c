/* Host test for the AudioEffect HAL glue (no Android runtime needed). */
#include "myfx_hal.h"
#include "myfx_dsp.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

extern const audio_effect_library_t AUDIO_EFFECT_LIBRARY_INFO_SYM;

static const effect_uuid_t kUuid = { 0x7b3e9a12u, 0x4c1du, 0x4f6eu, 0x9a2bu,
                                     { 0x0c, 0x1d, 0x2e, 0x3f, 0x4a, 0x5b } };

int main(void)
{
    const audio_effect_library_t *lib = &AUDIO_EFFECT_LIBRARY_INFO_SYM;
    printf("tag=0x%08x version=0x%06x name=%s\n", lib->tag, lib->version, lib->name);
    if (lib->tag != AUDIO_EFFECT_LIBRARY_TAG) return 1;

    effect_descriptor_t d;
    if (lib->get_descriptor(&kUuid, &d) != 0) { printf("get_descriptor failed\n"); return 1; }
    printf("descriptor: %s / %s flags=0x%x api=0x%x\n", d.name, d.implementor, d.flags, d.apiVersion);
    if ((d.flags & 0xf) != EFFECT_FLAG_TYPE_POST_PROC) { printf("bad type flag\n"); return 1; }

    effect_handle_t h = NULL;
    if (lib->create_effect(&kUuid, 0, 0, &h) != 0 || !h) { printf("create failed\n"); return 1; }

    /* --- float path --- */
    effect_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.inputCfg.samplingRate = 48000;
    cfg.inputCfg.channels = 0xC; /* stereo mask */
    cfg.inputCfg.format = 5;     /* PCM_FLOAT */
    cfg.outputCfg = cfg.inputCfg;
    uint32_t rs = 0;
    int32_t r = h ? (*h)->command(h, EFFECT_CMD_SET_CONFIG, sizeof(cfg), &cfg, &rs, NULL) : -1;
    printf("SET_CONFIG(float) -> %d\n", r);
    (*h)->command(h, EFFECT_CMD_ENABLE, 0, NULL, &rs, NULL);

    enum { N = 512 };
    float fb[N * 2];
    for (int i = 0; i < N; i++) {
        fb[2*i]   = 0.5f * sinf(2.0f * 3.1415926f * 220.0f * i / 48000.0f);
        fb[2*i+1] = 0.5f * sinf(2.0f * 3.1415926f * 330.0f * i / 48000.0f);
    }
    audio_buffer_t b = { .frameCount = N, .f32 = fb };
    r = (*h)->process(h, &b, &b);
    float pk = 0; int nan = 0;
    for (int i = 0; i < N * 2; i++) { if (!isfinite(fb[i])) nan++; if (fabsf(fb[i]) > pk) pk = fabsf(fb[i]); }
    printf("process(float) -> %d peak=%.4f nan=%d\n", r, pk, nan);
    if (r || nan || pk > 0.99f) return 1;

    /* --- SET_PARAM / GET_PARAM --- */
    struct { effect_param_t p; char data[8]; } sp;
    memset(&sp, 0, sizeof(sp));
    sp.p.psize = 4; sp.p.vsize = 4;
    *(int32_t *)sp.p.data = 0;                /* param id = preset */
    *(int32_t *)(sp.p.data + 4) = 4;          /* panorama */
    r = (*h)->command(h, EFFECT_CMD_SET_PARAM, sizeof(sp), &sp, NULL, NULL);
    printf("SET_PARAM(preset=4) -> %d\n", r);

    uint8_t reply[32]; rs = sizeof(reply);
    memset(reply, 0, sizeof(reply));
    r = (*h)->command(h, EFFECT_CMD_GET_PARAM, sizeof(sp), &sp, &rs, reply);
    printf("GET_PARAM -> %d preset=%d\n", r, *(int32_t *)(reply + 16));
    if (r != 0 || *(int32_t *)(reply + 16) != 4) return 1;

    /* --- int16 path --- */
    cfg.inputCfg.format = 1; cfg.outputCfg = cfg.inputCfg;
    (*h)->command(h, EFFECT_CMD_SET_CONFIG, sizeof(cfg), &cfg, &rs, NULL);
    int16_t sb[N * 2];
    for (int i = 0; i < N * 2; i++) sb[i] = (int16_t)(fb[i] * 12000.0f) + (i & 1 ? 3000 : -3000);
    int16_t sb_orig[N * 2]; memcpy(sb_orig, sb, sizeof(sb));
    audio_buffer_t b16 = { .frameCount = N, .s16 = sb };
    r = (*h)->process(h, &b16, &b16);
    int same = memcmp(sb, sb_orig, sizeof(sb)) == 0;
    double mx = 0; for (int i = 0; i < N * 2; i++) if (sb[i] > mx) mx = sb[i];
    printf("process(int16) -> %d changed=%d max=%d\n", r, !same, (int)mx);
    if (r || same) return 1;

    /* --- disable leaves buffer untouched --- */
    (*h)->command(h, EFFECT_CMD_DISABLE, 0, NULL, &rs, NULL);
    memcpy(sb, sb_orig, sizeof(sb));
    (*h)->process(h, &b16, &b16);
    printf("disabled: untouched=%d\n", memcmp(sb, sb_orig, sizeof(sb)) == 0);

    printf("release -> %d\n", lib->release_effect(h));
    printf("ALL OK\n");
    return 0;
}