#define _GNU_SOURCE
#include "qqfx.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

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
typedef int (*fn_stream2params)(void **, int *, const void *, int, void *);
typedef int (*fn_set_params)(void *, void *, int);
typedef int (*fn_destroy_params)(void *, int, int);

static void *g_lib;
static fn_create g_create;
static fn_setinput g_set_input;
static fn_load g_load;
static fn_pfin g_pfin;
static fn_pfout g_pfout;
static fn_destroy g_destroy;
static fn_stream2params g_stream2params;
static fn_set_params g_set_params;
static fn_destroy_params g_destroy_params;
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
    g_stream2params = dlsym(h, "qmcpcom_ss_stream2params");
    g_set_params = dlsym(h, "qmcpcom_ss_set_params");
    g_destroy_params = dlsym(h, "qmcpcom_ss_destroy_params");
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

static void reset_state(qqfx_t *q)
{
    if (q->inst) { g_destroy(&q->inst); q->inst = NULL; }
    q->loaded = 0;
    q->fifo_len = 0;
    q->primed = 0;
    q->quiet_frames = 0;
    q->mute_tail = 0;
}

static int create_inst_only(qqfx_t *q, void **out)
{
    void *inst = NULL;
    int rc = g_create(&inst);
    if (rc != 0 || !inst) { snprintf(g_err, sizeof(g_err), "create_inst=%d", rc); return -1; }
    struct { float rate; int ch; long long z; } si;
    memset(&si, 0, sizeof(si));
    si.rate = (float)q->rate;
    si.ch = (int)q->ch;
    rc = g_set_input(inst, &si);
    if (rc != 0) {
        snprintf(g_err, sizeof(g_err), "set_input=%d", rc);
        void *p = inst; g_destroy(&p);
        return -1;
    }
    *out = inst;
    return 0;
}

static int load_from_path(qqfx_t *q, const char *path)
{
    reset_state(q);
    void *inst = NULL;
    if (create_inst_only(q, &inst) != 0) return -1;
    int rc = g_load(inst, path);
    if (rc != 0) { snprintf(g_err, sizeof(g_err), "load=%d path=%s", rc, path); void *p = inst; g_destroy(&p); return -1; }
    q->inst = inst;
    q->loaded = 1;
    g_err[0] = '\0';
    return 0;
}

/* ------------------------------------------------------------------ */
/* Official parameter tuning: patch FlatBuffer floats and run real QQ  */
/* engine. Tuning is keyed by the normal token and stored in a sidecar */
/* config, so the active preset token stays exactly qq:<token>.        */
/* ------------------------------------------------------------------ */

static const uint8_t QQ_XOR[256] = {
0x77,0x48,0x32,0x73,0xde,0xf2,0xc0,0xc8,0x95,0xec,0x30,0xb2,0x51,0xc3,0xe1,0xa0,
0x9e,0xe6,0x9d,0xcf,0xfa,0x7f,0x14,0xd1,0xce,0xb8,0xdc,0xc3,0x4a,0x67,0x93,0xd6,
0x28,0xc2,0x91,0x70,0xca,0x8d,0xa2,0xa4,0xf0,0x08,0x61,0x90,0x7e,0x6f,0xa2,0xe0,
0xeb,0xae,0x3e,0xb6,0x67,0xc7,0x92,0xf4,0x91,0xb5,0xf6,0x6c,0x5e,0x84,0x40,0xf7,
0xf3,0x1b,0x02,0x7f,0xd5,0xab,0x41,0x89,0x28,0xf4,0x25,0xcc,0x52,0x11,0xad,0x43,
0x68,0xa6,0x41,0x8b,0x84,0xb5,0xff,0x2c,0x92,0x4a,0x26,0xd8,0x47,0x6a,0x7c,0x95,
0x61,0xcc,0xe6,0xcb,0xbb,0x3f,0x47,0x58,0x89,0x75,0xc3,0x75,0xa1,0xd9,0xaf,0xcc,
0x08,0x73,0x17,0xdc,0xaa,0x9a,0xa2,0x16,0x41,0xd8,0xa2,0x06,0xc6,0x8b,0xfc,0x66,
0x34,0x9f,0xcf,0x18,0x23,0xa0,0x0a,0x74,0xe7,0x2b,0x27,0x70,0x92,0xe9,0xaf,0x37,
0xe6,0x8c,0xa7,0xbc,0x62,0x65,0x9c,0xc2,0x08,0xc9,0x88,0xb3,0xf3,0x43,0xac,0x74,
0x2c,0x0f,0xd4,0xaf,0xa1,0xc3,0x01,0x64,0x95,0x4e,0x48,0x9f,0xf4,0x35,0x78,0x95,
0x7a,0x39,0xd6,0x6a,0xa0,0x6d,0x40,0xe8,0x4f,0xa8,0xef,0x11,0x1d,0xf3,0x1b,0x3f,
0x3f,0x07,0xdd,0x6f,0x5b,0x19,0x30,0x19,0xfb,0xef,0x0e,0x37,0xf0,0x0e,0xcd,0x16,
0x49,0xfe,0x53,0x47,0x13,0x1a,0xbd,0xa4,0xf1,0x40,0x19,0x60,0x0e,0xed,0x68,0x09,
0x06,0x5f,0x4d,0xcf,0x3d,0x1a,0xfe,0x20,0x77,0xe4,0xd9,0xda,0xf9,0xa4,0x2b,0x76,
0x1c,0x71,0xdb,0x00,0xbc,0xfd,0x0c,0x6c,0xa5,0x47,0xf7,0xf6,0x00,0x79,0x4a,0x11
};

static uint16_t fb_u16(const uint8_t *b, size_t len, size_t off, int *ok)
{
    if (!*ok || off + 2 > len) { *ok = 0; return 0; }
    return (uint16_t)(b[off] | ((uint16_t)b[off + 1] << 8));
}
static uint32_t fb_u32(const uint8_t *b, size_t len, size_t off, int *ok)
{
    if (!*ok || off + 4 > len) { *ok = 0; return 0; }
    return (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) |
           ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24);
}
static int32_t fb_i32(const uint8_t *b, size_t len, size_t off, int *ok)
{
    return (int32_t)fb_u32(b, len, off, ok);
}
/* Resolve AEP FlatBuffer:
 * root[vtable field2] -> vector of AE tables -> AE[vtable field1] ->
 * vector of PARAM tables -> PARAM[vtable field1] -> byte-vector len 4
 * containing one little-endian float. Matches QQ's QMAEP schema. */
static int fb_patch_ae_param(uint8_t *b, size_t len, int ae_idx, int param_idx, float val)
{
    int ok = 1;
    if (len < 12) return -1;
    uint32_t root = fb_u32(b, len, 0, &ok);
    if (!ok || root + 4 > len) return -1;
    int32_t rvt_off = fb_i32(b, len, root, &ok);
    if (!ok || rvt_off <= 0 || (size_t)rvt_off > root) return -1;
    size_t rvt = root - (size_t)rvt_off;
    uint16_t rvtsz = fb_u16(b, len, rvt, &ok);
    if (!ok || rvtsz < 10) return -1;
    uint16_t f2 = fb_u16(b, len, rvt + 8, &ok);
    if (!ok || !f2) return -1;
    size_t vp = (size_t)root + f2;
    uint32_t voff = fb_u32(b, len, vp, &ok);
    if (!ok) return -1;
    size_t va = vp + voff;
    uint32_t acount = fb_u32(b, len, va, &ok);
    if (!ok || acount > 4096 || (size_t)ae_idx >= acount) return -1;
    size_t ep = va + 4 + (size_t)ae_idx * 4;
    uint32_t eoff = fb_u32(b, len, ep, &ok);
    if (!ok) return -1;
    size_t ae = ep + eoff;
    if (ae + 4 > len) return -1;
    int32_t avt_off = fb_i32(b, len, ae, &ok);
    if (!ok || avt_off <= 0 || (size_t)avt_off > ae) return -1;
    size_t avt = ae - (size_t)avt_off;
    uint16_t avtsz = fb_u16(b, len, avt, &ok);
    if (!ok || avtsz < 8) return -1;
    uint16_t af1 = fb_u16(b, len, avt + 6, &ok);   /* AE field1 = PARAM vector */
    if (!ok || !af1) return -1;
    size_t pvp = ae + af1;
    uint32_t pvoff = fb_u32(b, len, pvp, &ok);
    if (!ok) return -1;
    size_t pva = pvp + pvoff;
    uint32_t pcount = fb_u32(b, len, pva, &ok);
    if (!ok || pcount > 4096 || (size_t)param_idx >= pcount) return -1;
    size_t pp = pva + 4 + (size_t)param_idx * 4;
    uint32_t poff = fb_u32(b, len, pp, &ok);
    if (!ok) return -1;
    size_t pt = pp + poff;
    if (pt + 4 > len) return -1;
    int32_t pvt_off = fb_i32(b, len, pt, &ok);
    if (!ok || pvt_off <= 0 || (size_t)pvt_off > pt) return -1;
    size_t pvt = pt - (size_t)pvt_off;
    uint16_t pvtsz = fb_u16(b, len, pvt, &ok);
    if (!ok || pvtsz < 8) return -1;
    uint16_t pf1 = fb_u16(b, len, pvt + 6, &ok);   /* PARAM field1 = value byte-vector */
    if (!ok || !pf1) return -1;
    size_t valp = pt + pf1;
    uint32_t valoff = fb_u32(b, len, valp, &ok);
    if (!ok) return -1;
    size_t vec = valp + valoff;
    uint32_t vlen = fb_u32(b, len, vec, &ok);
    if (!ok || vlen != 4 || vec + 8 > len) return -1;
    uint32_t bits;
    memcpy(&bits, &val, 4);
    b[vec + 4] = (uint8_t)(bits & 0xff);
    b[vec + 5] = (uint8_t)((bits >> 8) & 0xff);
    b[vec + 6] = (uint8_t)((bits >> 16) & 0xff);
    b[vec + 7] = (uint8_t)((bits >> 24) & 0xff);
    return 0;
}

struct qq_ov {
    int ae, idx;
    float val;
};

/* Find the matching tune line ("<token>|Q,<token>,<ae>.<idx>=<val>,...") */
/* and collect parameter overrides. Returns 0 with *n_out=0 if none. */
static int read_tune_for_token(const char *cfg, const char *token, struct qq_ov *ov, int maxov)
{
    if (!cfg || !cfg[0] || !token || !token[0]) return 0;
    size_t tl = strlen(token);
    const char *p = cfg;
    int n = 0;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        while (len && p[len - 1] == '\r') len--;
        if (len > tl + 4 && p[0] == 'q' && p[1] == 'q' && p[2] == ':' &&
            p[tl + 3] == '|' && strncmp(p + 3, token, tl) == 0) {
            char line[1536];
            if (len >= sizeof(line)) len = sizeof(line) - 1;
            memcpy(line, p, len);
            line[len] = 0;
            char *rest = line + tl + 4;
            char *save = NULL;
            char *kind = strtok_r(rest, ",", &save);
            if (!kind || strcmp(kind, "Q") != 0) return 0;
            char *id = strtok_r(NULL, ",", &save);
            if (!id || strcmp(id, token) != 0) return 0;
            char *tok;
            while ((tok = strtok_r(NULL, ",", &save)) != NULL && n < maxov) {
                char *eq = strchr(tok, '=');
                if (!eq) continue;
                *eq = 0;
                char *dot = strchr(tok, '.');
                if (!dot) continue;
                *dot = 0;
                char *e1 = NULL, *e2 = NULL, *e3 = NULL;
                long ae = strtol(tok, &e1, 10);
                long idx = strtol(dot + 1, &e2, 10);
                float v = strtof(eq + 1, &e3);
                if (!e1 || *e1 || !e2 || *e2 || !e3 || *e3 || !isfinite(v)) continue;
                if (ae < 0 || ae > 64 || idx < 0 || idx > 128) continue;
                ov[n].ae = (int)ae;
                ov[n].idx = (int)idx;
                ov[n].val = v;
                n++;
            }
            return n;
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

static int load_tuned(qqfx_t *q, const char *token, const char *path, int is_qmaep,
                      const struct qq_ov *ov, int nov)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(g_err, sizeof(g_err), "open %s failed", path); return -1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz <= 0 || sz > (1 << 20)) {
        snprintf(g_err, sizeof(g_err), "effect file size=%ld", sz);
        fclose(f);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return -1; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); return -1;
    }
    fclose(f);
    if (is_qmaep) {
        for (size_t i = 0; i < (size_t)sz; i++) {
            uint64_t x = (uint64_t)(i % 0x20005u);
            buf[i] ^= QQ_XOR[(unsigned)((x * x + 0x13c1bu) & 0xffu)];
        }
    }
    for (int k = 0; k < nov; k++) {
        if (fb_patch_ae_param(buf, (size_t)sz, ov[k].ae, ov[k].idx, ov[k].val) != 0) {
            snprintf(g_err, sizeof(g_err), "patch %s ae=%d idx=%d failed", token, ov[k].ae, ov[k].idx);
            free(buf);
            return -1;
        }
    }

    reset_state(q);
    void *inst = NULL;
    if (create_inst_only(q, &inst) != 0) { free(buf); return -1; }
    int rc = -1;
    if (is_qmaep) {
        if (g_stream2params && g_set_params && g_destroy_params) {
            void *effects = NULL;
            int count = 0;
            rc = g_stream2params(&effects, &count, buf, (int)sz, NULL);
            if (rc == 0 && effects && count > 0) {
                rc = g_set_params(inst, effects, count);
                g_destroy_params(effects, count, 0);
            } else {
                if (effects) g_destroy_params(effects, count, 0);
                rc = -1;
            }
        }
    } else {
        /* Prefer in-memory stream2params; fall back to loading a memfd path
         * through the normal g_load entry (known to accept plain .aep). */
        if (g_stream2params && g_set_params && g_destroy_params) {
            void *effects = NULL;
            int count = 0;
            int src = g_stream2params(&effects, &count, buf, (int)sz, NULL);
            if (src == 0 && effects && count > 0) {
                src = g_set_params(inst, effects, count);
                g_destroy_params(effects, count, 0);
                if (src == 0) rc = 0;
            } else if (effects) {
                g_destroy_params(effects, count, 0);
            }
        }
        if (rc != 0) {
            int mfd = memfd_create("oxyfx_aep", 0);
            if (mfd >= 0) {
                ssize_t off = 0;
                while (off < (ssize_t)sz) {
                    ssize_t w = write(mfd, buf + off, (size_t)sz - (size_t)off);
                    if (w <= 0) break;
                    off += w;
                }
                if (off == (ssize_t)sz) {
                    char mpath[64];
                    snprintf(mpath, sizeof(mpath), "/proc/self/fd/%d", mfd);
                    int grc = g_load(inst, mpath);
                    if (grc == 0) rc = 0;
                    else snprintf(g_err, sizeof(g_err), "tuned load=%d token=%s", grc, token);
                }
                close(mfd);
            }
        }
    }
    free(buf);
    if (rc != 0) {
        snprintf(g_err, sizeof(g_err), "tuned apply failed token=%s rc=%d", token, rc);
        void *p = inst; g_destroy(&p);
        return -1;
    }
    q->inst = inst;
    q->loaded = 1;
    g_err[0] = '\0';
    return 0;
}

int qqfx_load_token_ex(qqfx_t *q, const char *token, const char *tune_cfg)
{
    if (!q || !token || !token[0]) return -1;
    if (strlen(token) >= 24) return -1;
    char path[160];
    int is_qmaep = 0;
    snprintf(path, sizeof(path), QQ_DIR "/%s.aep", token);
    if (!file_ok(path)) {
        snprintf(path, sizeof(path), QQ_DIR "/%s.qmaep", token);
        if (!file_ok(path)) {
            snprintf(g_err, sizeof(g_err), "effect file not found: %s", token);
            return -1;
        }
        is_qmaep = 1;
    }
    struct qq_ov ov[96];
    int nov = read_tune_for_token(tune_cfg, token, ov, 96);
    int rc;
    if (nov > 0) {
        rc = load_tuned(q, token, path, is_qmaep, ov, nov);
    } else {
        rc = load_from_path(q, path);
    }
    if (rc == 0) {
        strncpy(q->token, token, sizeof(q->token) - 1);
        q->token[sizeof(q->token) - 1] = 0;
    }
    return rc;
}

int qqfx_load_token(qqfx_t *q, const char *token)
{
    return qqfx_load_token_ex(q, token, NULL);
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
