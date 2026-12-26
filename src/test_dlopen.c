#include "myfx_hal.h"
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
int main(int argc, char **argv) {
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("dlopen fail: %s\n", dlerror()); return 1; }
    const audio_effect_library_t *lib = (const audio_effect_library_t *)dlsym(h, "AELI");
    if (!lib) { printf("dlsym fail\n"); return 1; }
    effect_descriptor_t d;
    const effect_uuid_t u = lib ? (effect_uuid_t){0x7b3e9a12u,0x4c1du,0x4f6eu,0x9a2bu,{0x0c,0x1d,0x2e,0x3f,0x4a,0x5b}} : (effect_uuid_t){0};
    if (lib->get_descriptor(&u, &d)) return 2;
    printf("loaded: %s flags=0x%x\n", d.name, d.flags);
    effect_handle_t hh = NULL;
    if (lib->create_effect(&u, 0, 0, &hh)) return 3;
    effect_config_t cfg; memset(&cfg, 0, sizeof cfg);
    cfg.inputCfg.samplingRate = 48000; cfg.inputCfg.channels = 0xC; cfg.inputCfg.format = 5; cfg.outputCfg = cfg.inputCfg;
    uint32_t rs = 0;
    (*hh)->command(hh, EFFECT_CMD_SET_CONFIG, sizeof cfg, &cfg, &rs, NULL);
    (*hh)->command(hh, EFFECT_CMD_ENABLE, 0, NULL, &rs, NULL);
    /* set preset 4 (panorama) through SET_PARAM */
    struct { effect_param_t p; char data[8]; } sp; memset(&sp, 0, sizeof sp);
    sp.p.psize = 4; sp.p.vsize = 4; *(int*)sp.p.data = 0; *(int*)(sp.p.data + 4) = 4;
    (*hh)->command(hh, EFFECT_CMD_SET_PARAM, sizeof sp, &sp, NULL, NULL);
    float b[512*2]; for (int i=0;i<1024;i++) b[i] = 0.3f * sinf(i*0.05f);
    audio_buffer_t ab = { .frameCount = 512, .f32 = b };
    (*hh)->process(hh, &ab, &ab);
    float pk = 0; for (int i=0;i<1024;i++) pk = fmaxf(pk, fabsf(b[i]));
    printf("process ok peak=%.3f\n", pk);
    lib->release_effect(hh);
    dlclose(h);
    return 0;
}
