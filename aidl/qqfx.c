#include "qqfx.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define QQ_LIB_PATH "/vendor/lib64/soundfx/libSuperSound3.so"
#define QQ_DIR "/vendor/lib64/soundfx/qq"
#define QQ_CACHE "/data/vendor/audiohal"

typedef int (*fn_create)(void **);
typedef int (*fn_setinput)(void *, const void *);
typedef int (*fn_load)(void *, const char *);
typedef int (*fn_pfin)(void *, float *, int, int *, int);
typedef int (*fn_pfout)(void *, float *, int, int *);
typedef int (*fn_destroy)(void **);
typedef int (*fn_i1)(int);
typedef int (*fn_s1)(const char *);
typedef int (*fn_initcfg)(int, void *, void *);

static void *g_lib;
static fn_create g_create;
static fn_setinput g_set_input;
static fn_load g_load;
static fn_pfin g_pfin;
static fn_pfout g_pfout;
static fn_destroy g_destroy;
static char g_err[128] = "not init";

static int file_ok(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

struct qqfx {
    void *inst;
    uint32_t rate, ch;
    float *fifo;
    size_t fifo_cap;   /* samples */
    size_t fifo_len;
    float *tmp;
    size_t tmp_cap;
    char token[32];
    int loaded;
    int primed;
    uint32_t quiet_frames;   /* consecutive silent input frames */
    int mute_tail;           /* suppress engine tail after playback stops */
};

static int dummy_cb(int a, int b, void *c) { (void)a; (void)b; (void)c; return 0; }

static int qq_init_lib(void)
{
    if (g_lib) return 0;
    void *h = dlopen(QQ_LIB_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!h) { snprintf(g_err, sizeof(g_err), "dlopen: %s", dlerror()); return -1; }
    fn_i1 set_platform = (fn_i1)dlsym(h, "qmcpcom_ss_set_platform");
    fn_s1 set_cache = (fn_s1)dlsym(h, "qmcpcom_ss_set_cache_path");
    fn_s1 set_local = (fn_s1)dlsym(h, "qmcpcom_ss_set_local_effect_path");
    fn_s1 set_ugc = (fn_s1)dlsym(h, "qmcpcom_ss_set_ugc_effect_root_dir");
    fn_i1 set_save_eq = (fn_i1)dlsym(h, "qmcpcom_ss_set_save_custom_eq");
    fn_initcfg init_cfg = (fn_initcfg)dlsym(h, "qmcpcom_ss_init_config");
    g_create = dlsym(h, "qmcpcom_ss_create_inst");
    g_set_input = dlsym(h, "qmcpcom_ss_set_input");
    g_load = dlsym(h, "qmcpcom_ss_load_aep_set_params");
    g_pfin = dlsym(h, "qmcpcom_ss_processf_input");
    g_pfout = dlsym(h, "qmcpcom_ss_processf_output");
    g_destroy = dlsym(h, "qmcpcom_ss_destroy_inst");
    if (!init_cfg || !g_create || !g_set_input || !g_load || !g_pfin || !g_pfout || !g_destroy) {
        snprintf(g_err, sizeof(g_err), "dlsym incomplete");
        dlclose(h);
        return -1;
    }
    if (set_platform) set_platform(1);
    if (set_save_eq) set_save_eq(0);
    if (set_cache) set_cache(QQ_CACHE);
    if (set_local) set_local(QQ_DIR);
    if (set_ugc) set_ugc(QQ_DIR);
    int rc = init_cfg(1, (void *)dummy_cb, NULL);
    if (rc != 0) { snprintf(g_err, sizeof(g_err), "init_config=%d", rc); dlclose(h); return -1; }
    g_lib = h;
    g_err[0] = '\0';
    return 0;
}

qqfx_t *qqfx_create(uint32_t sample_rate, uint32_t channels)
{
    if (qq_init_lib() != 0) return NULL;
    qqfx_t *q = (qqfx_t *)calloc(1, sizeof(*q));
    if (!q) return NULL;
    q->rate = sample_rate;
    q->ch = channels ? channels : 2;
    return q;
}

static int load_from_path(qqfx_t *q, const char *path)
{
    if (q->inst) { g_destroy(&q->inst); q->inst = NULL; }
    q->loaded = 0;
    q->fifo_len = 0;
    q->primed = 0;
    q->quiet_frames = 0;
    q->mute_tail = 0;
    void *inst = NULL;
    int rc = g_create(&inst);
    if (rc != 0 || !inst) { snprintf(g_err, sizeof(g_err), "create_inst=%d", rc); return -1; }
    struct { float rate; int ch; long long z; } si;
    memset(&si, 0, sizeof(si));
    si.rate = (float)q->rate;
    si.ch = (int)q->ch;
    rc = g_set_input(inst, &si);
    if (rc != 0) { snprintf(g_err, sizeof(g_err), "set_input=%d", rc); void *p = inst; g_destroy(&p); return -1; }
    rc = g_load(inst, path);
    if (rc != 0) { snprintf(g_err, sizeof(g_err), "load=%d path=%s", rc, path); void *p = inst; g_destroy(&p); return -1; }
    q->inst = inst;
    q->loaded = 1;
    g_err[0] = '\0';
    return 0;
}

int qqfx_load_token(qqfx_t *q, const char *token)
{
    if (!q || !token || !token[0]) return -1;
    if (strlen(token) >= 24) return -1;
    char path[128];
    snprintf(path, sizeof(path), QQ_DIR "/%s.aep", token);
    if (!file_ok(path)) {
        snprintf(path, sizeof(path), QQ_DIR "/%s.qmaep", token);
        if (!file_ok(path)) {
            snprintf(g_err, sizeof(g_err), "effect file not found: %s", token);
            return -1;
        }
    }
    int rc = load_from_path(q, path);
    if (rc == 0) { strncpy(q->token, token, sizeof(q->token) - 1); q->token[sizeof(q->token) - 1] = 0; }
    return rc;
}

static int fifo_reserve(qqfx_t *q, size_t need)
{
    if (need <= q->fifo_cap) return 0;
    size_t cap = q->fifo_cap ? q->fifo_cap : 4096;
    while (cap < need) cap *= 2;
    float *p = (float *)realloc(q->fifo, cap * sizeof(float));
    if (!p) return -1;
    q->fifo = p; q->fifo_cap = cap;
    return 0;
}

int qqfx_process(qqfx_t *q, float *buf, int frames)
{
    if (!q || !q->loaded || !q->inst || frames <= 0) return -1;
    size_t n_in = (size_t)frames * q->ch;
    if (n_in > q->tmp_cap) {
        size_t cap = n_in * 2 + 4096;
        float *p = (float *)realloc(q->tmp, cap * sizeof(float));
        if (!p) { snprintf(g_err, sizeof(g_err), "oom tmp"); return -1; }
        q->tmp = p; q->tmp_cap = cap;
    }
    int in_quiet = 1;
    for (size_t i = 0; i < n_in; i++) {
        if (!isfinite(buf[i])) buf[i] = 0.0f;
        if (fabsf(buf[i]) >= 1.0e-5f) in_quiet = 0;
    }
    if (in_quiet) {
        uint64_t qf = (uint64_t)q->quiet_frames + (uint32_t)frames;
        q->quiet_frames = qf > 0xffffffffu ? 0xffffffffu : (uint32_t)qf;
    } else {
        q->quiet_frames = 0;
        q->mute_tail = 0;
    }
    if (q->quiet_frames > (q->rate / 50)) q->mute_tail = 1; /* >20 ms silence */
    /* engine consumes its own copy of input; never let it scribble on caller */
    memcpy(q->tmp, buf, n_in * sizeof(float));
    int avail = 0;
    int rc = g_pfin(q->inst, q->tmp, (int)n_in, &avail, 0);
    if (rc != 0) { snprintf(g_err, sizeof(g_err), "pfin=%d", rc); return -1; }
    if (avail > 0) {
        if ((size_t)avail > q->tmp_cap) { /* impossible unless engine bug */ avail = (int)q->tmp_cap; }
        int got = avail;
        rc = g_pfout(q->inst, q->tmp, avail, &got);
        if (rc != 0) { snprintf(g_err, sizeof(g_err), "pfout=%d", rc); return -1; }
        if (got > 0) {
            if (fifo_reserve(q, q->fifo_len + (size_t)got) != 0) return -1;
            memcpy(q->fifo + q->fifo_len, q->tmp, (size_t)got * sizeof(float));
            q->fifo_len += (size_t)got;
        }
    }
    /* Hold back a small prefill so bursty effects (qmaep outputs in uneven
     * blocks with a ~50ms startup delay) never produce gaps mid-stream. */
    if (!q->primed && q->fifo_len >= n_in * 12) q->primed = 1;
    if (!q->primed) {
        memset(buf, 0, n_in * sizeof(float));
    } else {
        size_t take = q->fifo_len < n_in ? q->fifo_len : n_in;
        if (take) memcpy(buf, q->fifo, take * sizeof(float));
        if (take < n_in) memset(buf + take, 0, (n_in - take) * sizeof(float));
        if (take > 0) {
            size_t remain = q->fifo_len - take;
            if (remain) memmove(q->fifo, q->fifo + take, remain * sizeof(float));
            q->fifo_len = remain;
        }
    }
    /* guard against unbounded growth if engine produces faster than input */
    if (q->fifo_len > n_in * 16 + 16384) { q->fifo_len = 0; q->primed = 0; }
    /* Stop/reverb tail from the engine's own delay lines would otherwise keep
     * playing after the music ends; keep draining the FIFO but mute output. */
    if (q->mute_tail) memset(buf, 0, n_in * sizeof(float));
    return 0;
}

void qqfx_destroy(qqfx_t *q)
{
    if (!q) return;
    if (q->inst && g_destroy) g_destroy(&q->inst);
    free(q->fifo);
    free(q->tmp);
    free(q);
}

const char *qqfx_last_error(void) { return g_err; }
