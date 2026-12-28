/*
 * OxyFX QTI HAL hook (ColorOS / Qualcomm AIDL audio HAL)
 *
 * Standalone QTI-only hook library. Loaded ONLY on Qualcomm builds via
 * /vendor/etc/audio/vendor_audio_interfaces.xml (audiohalservice.qti calls
 * oxyfx_qti_register()).  The MediaTek build and libmyfx_aidl.so are NOT
 * touched and contain none of this code.
 *
 * All QTI struct layouts below are disassembled from the OnePlus 15 (PLK110)
 * ColorOS 17 ROM (libaudiocorehal.qti.so):
 *   - StreamOutPrimary::transfer(void*, size_t, size_t*, int*) @0x147c34
 *     args: x0=this, x1=buf, x2=frames (mov x21,x2), x3=consumed (mov x20,x3),
 *           x4=status (mov x22,x4); bytes = frames * [this+0x340]
 *           (0x147e14 ldr x8,[x19,#0x340]; umulh/mul with x21).
 *   - mPortConfig (AudioPortConfig*) at [this+0x728]
 *     (configure @0x14b704 ldr x1,[x20,#0x728] -> getPalStreamAttributes).
 *   - AudioPortConfig fields (getPalStreamAttributes @0x15c40c):
 *       +0x08 uint32_t sampleRate, +0x0c engaged byte
 *       +0x10 uint32_t channelMask, +0x14 tag (2/3/4 valid), +0x18 engaged byte
 *       +0x20 AudioFormatDescription.type (1 == PCM), +0x21 pcm byte, +0x40 engaged byte
 *     pcm byte width from helper 0xfb6b8 / PcmType table 0x4d1c8:
 *       pcm 0..5 -> bytes (1, 2, 4, 4, 4, 3): 0=U8 1=I16 2=I32 3=Q8_24 4=F32 5=I24packed
 *
 * Cross-build adaptation ("same ColorOS family, different build offsets"):
 *   - transfer / thunk addresses come from .dynsym / dlsym at runtime.
 *   - frame_off is decoded from transfer()'s UMULH/MUL + LDR X frame_size sequence.
 *   - cfg_off is decoded from configure()'s LDR X1 (AudioPortConfig*) before BL.
 *   - Every thunk's vtable negative-offset slot (vcall offset) is decoded from
 *     the thunk's own LDUR X instruction, and applied exactly as the thunk does.
 *   - Runtime cross-checks (PCM type, engaged flags, tag, sr, audio channels,
 *     stride_channels * bytes_per_sample == frame_size) gate DSP activation;
 *     any mismatch passes audio through 100% untouched.
 *
 * PKH120 (OPPO Find N5, ColorOS 17.0.1.200) stereo + haptic adaptation:
 *   - libaudiocorehal.qti.so configure() disassembly (0x121ecc) counts audio
 *     channels as popcount(channelMask & 0x1fffffff), and separately handles
 *     haptic slots with channelMask & 0x60000000.  transfer() therefore sees
 *     mask=0x40000003, pcm=I16, frame_size=6 (192 frames -> 1152 bytes), i.e.
 *     [L,R,Haptic] interleaved.  Audio channels must be counted after masking
 *     out bits 29/30, and haptic slots are included in the stride but passed
 *     through byte-for-byte while only L/R are processed.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "myfx_dsp.h"
#include "qqfx.h"
#include "raws_overlay.h"

#define LOG_TAG "OxyFXQti"
#define PRESET_PATH "/data/vendor/audiohal/oxyfx_preset"
#define RAWS_PATH "/data/vendor/audiohal/oxyfx_raws"
#define RAWS_CFG_CAP 8192
#define TUNE_PATH "/data/vendor/audiohal/oxyfx_tune"
#define TUNE_CFG_CAP 16384
#define BYPASS_PATH "/data/vendor/audiohal/oxyfx_bypass"
#define HOOK_LOG_PATH "/data/vendor/audiohal/oxyfx_hook.log"
#define HOOK_STATUS_PATH "/data/vendor/audiohal/oxyfx_hook_status"

#define PRESET_QQ 1000
#define MAX_LAYERS 8
#define SCRATCH_MIN (64u * 1024u)
#define MAX_QTI_THUNKS 16
#define MAX_QTI_DIRECT 8
#define MAX_QTI_VTABLES 8

static const char *kQtiTransferSym = "_ZN3qti5audio4core16StreamOutPrimary8transferEPvmPmPi";
static const char *kQtiConfigureSym = "_ZN3qti5audio4core16StreamOutPrimary9configureEv";
static const char *kQtiThunkFallbackSym = "_ZTv0_n80_N3qti5audio4core16StreamOutPrimary8transferEPvmPmPi";
static const char *kTransferSuffix = "16StreamOutPrimary8transferEPvmPmPi";

typedef int32_t (*qti_transfer_fn_t)(void *self, void *buf, size_t frames,
                                     size_t *consumed, int32_t *status);

static qti_transfer_fn_t g_orig_qti_direct = NULL;
static qti_transfer_fn_t g_orig_qti_thunks[MAX_QTI_THUNKS];
static uintptr_t g_qti_direct_addrs[MAX_QTI_DIRECT];
static int       g_qti_direct_count = 0;
static uintptr_t g_qti_thunk_addrs[MAX_QTI_THUNKS];
static int64_t   g_qti_thunk_vfield[MAX_QTI_THUNKS];
static int       g_qti_thunk_count = 0;
/* Exact StreamOutPrimary vtable / construction-vtable ranges from .dynsym.
 * Only these slots are rewritten (never GOT entries or other modules). */
static uintptr_t g_qti_vt_start[MAX_QTI_VTABLES];
static uintptr_t g_qti_vt_size[MAX_QTI_VTABLES];
static int       g_qti_vt_count = 0;

static uint32_t g_qti_frame_off = 0x340;
static uint32_t g_qti_cfg_off = 0x728;

static atomic_int g_installed = 0;
static atomic_int g_init_started = 0;

/* ------------------------------------------------------------------ */
/* logging / memory-safe read / spinlock (identical semantics to v3.8.16) */
/* ------------------------------------------------------------------ */

static atomic_int g_logfile_lock = 0;
#define LOGQ_CAP 64
typedef struct { int prio; char msg[512]; } log_item_t;
static log_item_t g_logq[LOGQ_CAP];
static atomic_uint g_logq_head = 0, g_logq_tail = 0;
static atomic_int g_logq_lock = 0;

static void hook_log_write_line(int prio, const char *buf)
{
    while (atomic_exchange_explicit(&g_logfile_lock, 1, memory_order_acquire)) {
        sched_yield();
    }
    __android_log_print(prio, LOG_TAG, "%s", buf);
    int fd = open(HOOK_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
    if (fd >= 0) {
        dprintf(fd, "%s\n", buf);
        close(fd);
    }
    atomic_store_explicit(&g_logfile_lock, 0, memory_order_release);
}

static void hook_log(int prio, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    hook_log_write_line(prio, buf);
}

/* Audio-thread logging is queued so the realtime path never opens/writes a file. */
static void hook_log_defer(int prio, const char *fmt, ...)
{
    log_item_t item;
    item.prio = prio;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(item.msg, sizeof(item.msg), fmt, ap);
    va_end(ap);
    while (atomic_exchange_explicit(&g_logq_lock, 1, memory_order_acquire)) {
        sched_yield();
    }
    unsigned tail = atomic_load_explicit(&g_logq_tail, memory_order_relaxed);
    unsigned head = atomic_load_explicit(&g_logq_head, memory_order_acquire);
    if (tail - head < LOGQ_CAP) {
        g_logq[tail % LOGQ_CAP] = item;
        atomic_store_explicit(&g_logq_tail, tail + 1, memory_order_release);
    }
    atomic_store_explicit(&g_logq_lock, 0, memory_order_release);
}

static void hook_log_drain(void)
{
    for (;;) {
        unsigned head = atomic_load_explicit(&g_logq_head, memory_order_relaxed);
        unsigned tail = atomic_load_explicit(&g_logq_tail, memory_order_acquire);
        if (head == tail) break;
        log_item_t item = g_logq[head % LOGQ_CAP];
        hook_log_write_line(item.prio, item.msg);
        atomic_store_explicit(&g_logq_head, head + 1, memory_order_release);
    }
}

static int safe_read(const void *addr, void *out, size_t len)
{
    if (!addr || !out || len == 0) return 0;
    struct iovec local = { .iov_base = out, .iov_len = len };
    struct iovec remote = { .iov_base = (void *)addr, .iov_len = len };
    ssize_t n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    return n == (ssize_t)len;
}

static atomic_int g_lock = 0;

static inline void lock_acquire(void)
{
    while (atomic_exchange_explicit(&g_lock, 1, memory_order_acquire)) {
        sched_yield();
    }
}

static inline void lock_release(void)
{
    atomic_store_explicit(&g_lock, 0, memory_order_release);
}

/* ------------------------------------------------------------------ */
/* preset / config files (same paths and format as v3.8.16 + WebUI)     */
/* ------------------------------------------------------------------ */

static atomic_int g_preset = 3; /* vocal */
static atomic_int g_bypass = 0;
static char g_qq_token[24] = "";
static char g_raws_cfg[RAWS_CFG_CAP] = "";
static uint32_t g_raws_gen = 0;
static char g_tune_cfg[TUNE_CFG_CAP] = "";
static uint32_t g_tune_gen = 0;
static atomic_int g_cfg_started = 0;

static int preset_from_file(char *qq_out, size_t qq_cap)
{
    char buf[64];
    if (qq_out && qq_cap) qq_out[0] = '\0';
    int fd = open(PRESET_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\r' || buf[i] == '\n' || buf[i] == ' ' || buf[i] == '\t') {
            buf[i] = '\0';
            break;
        }
    }
    if (!buf[0]) return -1;
    if (strncmp(buf, "qq:", 3) == 0 && buf[3]) {
        const char *t = buf + 3;
        for (const char *c = t; *c; c++) {
            if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') ||
                  (*c >= 'A' && *c <= 'Z') || *c == '_')) return -1;
        }
        if (!qq_out || strlen(t) >= qq_cap) return -1;
        strcpy(qq_out, t);
        return PRESET_QQ;
    }
    int idx = myfx_preset_find(buf);
    return idx >= 0 ? idx : -1;
}

static int bypass_requested(void)
{
    return access(BYPASS_PATH, F_OK) == 0;
}

static int raws_config_from_file(char *out, size_t cap)
{
    if (!out || cap < 2) return -1;
    out[0] = '\0';
    int fd = open(RAWS_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, out, cap - 1);
    close(fd);
    if (n <= 0) { out[0] = '\0'; return -1; }
    out[n] = '\0';
    char *nl = strchr(out, '\n');
    if (nl) *nl = '\0';
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1] == '\r' || out[len - 1] == ' ' ||
                       out[len - 1] == '\t')) {
        out[--len] = '\0';
    }
    return (int)len;
}

static int tune_config_from_file(char *out, size_t cap)
{
    if (!out || cap < 2) return -1;
    out[0] = '\0';
    int fd = open(TUNE_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, out, cap - 1);
    close(fd);
    if (n <= 0) { out[0] = '\0'; return 0; }
    out[n] = '\0';
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r' ||
                       out[len - 1] == ' ' || out[len - 1] == '\t')) {
        out[--len] = '\0';
    }
    return (int)len;
}

/* ------------------------------------------------------------------ */
/* per-stream state and DSP conversion (identical to v3.8.16)          */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t sample_rate;
    uint32_t format;      /* DSP format: 1=s16, 2=u8, 3=s32, 4=q8.23, 5=float, 6=i24p */
    uint32_t channels;
    uint32_t frame_size;  /* input frame size in bytes (ch * bps) */
    /* Raw QTI fields kept for diagnostics even when validation rejects them. */
    uint32_t raw_fmt_type;
    uint32_t raw_pcm;
    uint32_t raw_sr;
    uint32_t raw_mask;
    uint32_t raw_tag;
    uint32_t raw_eng;
    uint64_t raw_fsz;
    uint32_t stride_channels; /* total interleaved channels (stereo + haptic slots) */
    uint32_t haptic_channels; /* bit29/30 haptic slots appended after audio channels */
} qti_stream_params_t;

typedef struct {
    void       *layer;
    myfx_t     *fx;
    void       *qq;
    void       *raws;
    char        qq_token[24];
    char        qq_tried[24];
    uint32_t    qq_tune_gen;
    uint32_t    tune_gen;
    char        raws_text[RAWS_CFG_CAP];
    uint32_t    raws_gen;
    int         raws_on;
    float       raws_gr;
    uint32_t    sample_rate;
    uint32_t    format;
    uint32_t    channels;
    uint32_t    stride_channels;
    uint32_t    frame_size;
    int         fx_preset;
    int         hdr_ok;
    int         stream_off;
    uint64_t    buffers;
    uint64_t    frames_total;
    int         logged_first;
    uint8_t    *scratch;
    size_t      scratch_cap;
} layer_slot_t;

static layer_slot_t g_layers[MAX_LAYERS];
static int g_layer_count = 0;
static atomic_ulong g_bypass_calls = 0;

static uint32_t popcount32(uint32_t v)
{
    uint32_t c = 0;
    while (v) { v &= v - 1; c++; }
    return c;
}

static const uint32_t kStdRates[] = {
    8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000,
    64000, 88200, 96000, 176400, 192000, 352800, 384000
};

static int rate_known(uint32_t r)
{
    for (size_t i = 0; i < sizeof(kStdRates) / sizeof(kStdRates[0]); i++) {
        if (kStdRates[i] == r) return 1;
    }
    return 0;
}

static int format_status_locked(layer_slot_t *s, char *buf, size_t cap)
{
    uint64_t calls = s ? s->buffers : 0;
    uint64_t frames = s ? s->frames_total : 0;
    return snprintf(buf, cap,
                     "hook=1 installed=%d mode=qti_transfer layers=%d streams=%d "
                     "buffers=%llu frames=%llu sample_rate=%u format=%u channels=%u "
                     "preset=%d bypass=%lu raws=%d raw_gr=%.2f\n",
                     atomic_load(&g_installed) ? 1 : 0,
                     g_layer_count,
                     s ? (s->hdr_ok ? 1 : 0) : 0,
                     (unsigned long long)calls,
                     (unsigned long long)frames,
                     s ? s->sample_rate : 0u,
                     s ? s->format : 0u,
                     s ? s->channels : 0u,
                     s ? s->fx_preset : atomic_load(&g_preset),
                     (unsigned long)atomic_load(&g_bypass_calls),
                     s ? s->raws_on : 0,
                     s ? (double)s->raws_gr : 0.0);
}

static void write_status_file(const char *buf, int n)
{
    if (n <= 0) return;
    int fd = open(HOOK_STATUS_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd >= 0) {
        ssize_t ignored = write(fd, buf, (size_t)n);
        (void)ignored;
        close(fd);
    }
}

/* Snapshot the status under the short spinlock, then do the file write after
 * releasing it so the audio thread never waits for disk I/O. */
static void write_status_snapshot(void)
{
    char buf[512];
    lock_acquire();
    layer_slot_t *s = NULL;
    for (int i = 0; i < g_layer_count; i++) {
        if (g_layers[i].hdr_ok) { s = &g_layers[i]; break; }
    }
    if (!s && g_layer_count > 0) s = &g_layers[0];
    int n = format_status_locked(s, buf, sizeof(buf));
    lock_release();
    write_status_file(buf, n);
}

/* Background poller: reads preset/bypass/raws files off the audio thread and
 * publishes snapshots under g_lock. 4 Hz keeps UI hot-switch responsive. */
static void cfg_poll_once(void)
{
    char tok[24] = {0};
    int pf = preset_from_file(tok, sizeof(tok));
    int byp = bypass_requested();
    char rbuf[RAWS_CFG_CAP];
    int rn = raws_config_from_file(rbuf, sizeof(rbuf));
    if (rn < 0) rbuf[0] = '\0';
    char tbuf[TUNE_CFG_CAP];
    int tn = tune_config_from_file(tbuf, sizeof(tbuf));
    if (tn < 0) tbuf[0] = '\0';

    atomic_store_explicit(&g_bypass, byp, memory_order_relaxed);

    int oldp = -1, newp = -1, qq_changed = 0, raws_changed = 0, tune_changed = 0;
    lock_acquire();
    if (pf >= 0) {
        int cur = atomic_load_explicit(&g_preset, memory_order_relaxed);
        if (pf != cur) {
            atomic_store_explicit(&g_preset, pf, memory_order_relaxed);
            oldp = cur; newp = pf;
        }
        if (pf == PRESET_QQ && tok[0] && strcmp(g_qq_token, tok) != 0) {
            strncpy(g_qq_token, tok, sizeof(g_qq_token) - 1);
            g_qq_token[sizeof(g_qq_token) - 1] = 0;
            qq_changed = 1;
        }
    }
    if (strcmp(rbuf, g_raws_cfg) != 0) {
        strncpy(g_raws_cfg, rbuf, sizeof(g_raws_cfg) - 1);
        g_raws_cfg[sizeof(g_raws_cfg) - 1] = 0;
        g_raws_gen++;
        raws_changed = 1;
    }
    if (strcmp(tbuf, g_tune_cfg) != 0) {
        strncpy(g_tune_cfg, tbuf, sizeof(g_tune_cfg) - 1);
        g_tune_cfg[sizeof(g_tune_cfg) - 1] = 0;
        g_tune_gen++;
        tune_changed = 1;
    }
    lock_release();

    if (oldp != -1) hook_log(ANDROID_LOG_INFO, "PRESET_FILE -> %d (was %d)", newp, oldp);
    if (qq_changed) hook_log(ANDROID_LOG_INFO, "PRESET_FILE -> qq:%s", tok);
    if (raws_changed) hook_log(ANDROID_LOG_INFO, "RAWS_CONFIG file_changed len=%zu", strlen(g_raws_cfg));
    if (tune_changed) hook_log(ANDROID_LOG_INFO, "TUNE_CONFIG file_changed len=%zu", strlen(g_tune_cfg));
}

static void *oxyfx_cfg_poller(void *unused)
{
    (void)unused;
    for (;;) {
        cfg_poll_once();
        hook_log_drain();
        write_status_snapshot();
        struct timespec ts = {0, 250 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    return NULL;
}

static void oxyfx_cfg_start(void)
{
    if (atomic_exchange(&g_cfg_started, 1) != 0) return;
    cfg_poll_once();
    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, oxyfx_cfg_poller, NULL) != 0) {
        atomic_store(&g_cfg_started, 0);
    }
    pthread_attr_destroy(&attr);
}

static size_t pcm_bytes_per_sample(uint32_t fmt)
{
    switch (fmt) {
        case 1: return 2; /* s16 */
        case 2: return 1; /* u8 */
        case 3: return 4; /* s32 */
        case 4: return 4; /* Q8.23 (Android PCM_8_24_BIT, right aligned) */
        case 5: return 4; /* f32 */
        case 6: return 3; /* signed 24-bit packed */
        default: return 0;
    }
}

static float pcm_clamp_unit(float v)
{
    if (!isfinite(v)) return 0.0f;
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return v;
}

static void pcm_to_f32(const uint8_t *p, size_t start, float *out,
                       size_t count, uint32_t fmt)
{
    if (fmt == 1) {
        const int16_t *q = (const int16_t *)p;
        for (size_t i = 0; i < count; i++)
            out[i] = (float)q[start + i] * (1.0f / 32768.0f);
    } else if (fmt == 2) {
        const uint8_t *q = p + start;
        for (size_t i = 0; i < count; i++)
            out[i] = ((float)q[i] - 128.0f) * (1.0f / 128.0f);
    } else if (fmt == 3) {
        const int32_t *q = (const int32_t *)p;
        for (size_t i = 0; i < count; i++)
            out[i] = (float)((double)q[start + i] * (1.0 / 2147483648.0));
    } else if (fmt == 4) {
        /* Android PCM_8_24_BIT is Q8.23 right-aligned (24 significant bits
         * sign-extended in a 32-bit container): 1.0 == 1 << 23. */
        const int32_t *q = (const int32_t *)p;
        for (size_t i = 0; i < count; i++)
            out[i] = (float)((double)q[start + i] * (1.0 / 8388608.0));
    } else if (fmt == 5) {
        memcpy(out, ((const float *)p) + start, count * sizeof(float));
    } else if (fmt == 6) {
        for (size_t i = 0; i < count; i++) {
            const uint8_t *q = p + (start + i) * 3;
            int32_t v = (int32_t)((uint32_t)q[0] |
                                  ((uint32_t)q[1] << 8) |
                                  ((uint32_t)q[2] << 16));
            if (v & 0x800000) v |= ~0xFFFFFF;
            out[i] = (float)((double)v * (1.0 / 8388608.0));
        }
    } else {
        memset(out, 0, count * sizeof(float));
    }
}

static int32_t pcm_round_i32(double v, int32_t lo, int32_t hi)
{
    if (v >= (double)hi) return hi;
    if (v <= (double)lo) return lo;
    return (int32_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

static void f32_to_pcm(uint8_t *p, size_t start, const float *in,
                       size_t count, uint32_t fmt)
{
    if (fmt == 1) {
        int16_t *q = (int16_t *)p;
        for (size_t i = 0; i < count; i++)
            q[start + i] = (int16_t)pcm_round_i32(
                (double)pcm_clamp_unit(in[i]) * 32768.0, -32768, 32767);
    } else if (fmt == 2) {
        uint8_t *q = p + start;
        for (size_t i = 0; i < count; i++)
            q[i] = (uint8_t)pcm_round_i32(
                128.0 + (double)pcm_clamp_unit(in[i]) * 128.0, 0, 255);
    } else if (fmt == 3) {
        int32_t *q = (int32_t *)p;
        for (size_t i = 0; i < count; i++)
            q[start + i] = pcm_round_i32(
                (double)pcm_clamp_unit(in[i]) * 2147483648.0,
                INT32_MIN, INT32_MAX);
    } else if (fmt == 4) {
        int32_t *q = (int32_t *)p;
        for (size_t i = 0; i < count; i++)
            q[start + i] = pcm_round_i32(
                (double)pcm_clamp_unit(in[i]) * 8388608.0, -8388608, 8388607);
    } else if (fmt == 5) {
        memcpy(((float *)p) + start, in, count * sizeof(float));
    } else if (fmt == 6) {
        for (size_t i = 0; i < count; i++) {
            int32_t s = pcm_round_i32(
                (double)pcm_clamp_unit(in[i]) * 8388608.0, -8388608, 8388607);
            uint8_t *q = p + (start + i) * 3;
            q[0] = (uint8_t)(s & 0xFF);
            q[1] = (uint8_t)((s >> 8) & 0xFF);
            q[2] = (uint8_t)((s >> 16) & 0xFF);
        }
    }
}

/* Generic PCM -> float DSP -> PCM adapter for overlay engines. */
static void process_pcm_fmt(int engine, void *ctx, uint8_t *p,
                            size_t frames, uint32_t fmt)
{
    float tmp[512 * 2];
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 512) n = 512;
        size_t start = done * 2;
        size_t count = n * 2;
        pcm_to_f32(p, start, tmp, count, fmt);
        if (engine == 0) myfx_process((myfx_t *)ctx, tmp, n);
        else if (engine == 1) qqfx_process((qqfx_t *)ctx, tmp, (int)n);
        else raws_overlay_process((raws_overlay_t *)ctx, tmp, (int)n);
        f32_to_pcm(p, start, tmp, count, fmt);
        done += n;
    }
}

/* PKH120 ColorOS 17.0.1.200: libaudiocorehal.qti.so configure() counts audio
 * channels with (channelMask & 0x1fffffff) and handles haptic slots separately
 * with (channelMask & 0x60000000).  A stereo stream with AUDIO_CHANNEL_OUT_HAPTIC_B
 * therefore reaches transfer() as mask=0x40000003, frame_size=6 for I16, i.e.
 * 192 frames == 1152 bytes (L,R,haptic per frame).  Process only the two stereo
 * slots and leave every haptic slot byte-for-byte untouched. */
static inline float qti_pcm_read_one(const uint8_t *p, size_t idx, uint32_t fmt)
{
    switch (fmt) {
        case 1: {
            int16_t v;
            memcpy(&v, p + idx * 2, sizeof(v));
            return (float)v * (1.0f / 32768.0f);
        }
        case 2:
            return ((float)p[idx] - 128.0f) * (1.0f / 128.0f);
        case 3: {
            int32_t v;
            memcpy(&v, p + idx * 4, sizeof(v));
            return (float)((double)v * (1.0 / 2147483648.0));
        }
        case 4: {
            int32_t v;
            memcpy(&v, p + idx * 4, sizeof(v));
            return (float)((double)v * (1.0 / 8388608.0));
        }
        case 5: {
            float v;
            memcpy(&v, p + idx * 4, sizeof(v));
            return isfinite(v) ? v : 0.0f;
        }
        case 6: {
            const uint8_t *q = p + idx * 3;
            int32_t v = (int32_t)((uint32_t)q[0] |
                                  ((uint32_t)q[1] << 8) |
                                  ((uint32_t)q[2] << 16));
            if (v & 0x800000) v |= ~0xFFFFFF;
            return (float)((double)v * (1.0 / 8388608.0));
        }
        default:
            return 0.0f;
    }
}

static inline void qti_pcm_write_one(uint8_t *p, size_t idx, uint32_t fmt, float in)
{
    float v = pcm_clamp_unit(in);
    switch (fmt) {
        case 1: {
            int16_t q = (int16_t)pcm_round_i32(
                (double)v * 32768.0, -32768, 32767);
            memcpy(p + idx * 2, &q, sizeof(q));
            break;
        }
        case 2:
            p[idx] = (uint8_t)pcm_round_i32(
                128.0 + (double)v * 128.0, 0, 255);
            break;
        case 3: {
            int32_t q = pcm_round_i32(
                (double)v * 2147483648.0, INT32_MIN, INT32_MAX);
            memcpy(p + idx * 4, &q, sizeof(q));
            break;
        }
        case 4: {
            int32_t q = pcm_round_i32(
                (double)v * 8388608.0, -8388608, 8388607);
            memcpy(p + idx * 4, &q, sizeof(q));
            break;
        }
        case 5:
            memcpy(p + idx * 4, &v, sizeof(v));
            break;
        case 6: {
            int32_t q = pcm_round_i32(
                (double)v * 8388608.0, -8388608, 8388607);
            uint8_t *dst = p + idx * 3;
            dst[0] = (uint8_t)(q & 0xFF);
            dst[1] = (uint8_t)((q >> 8) & 0xFF);
            dst[2] = (uint8_t)((q >> 16) & 0xFF);
            break;
        }
        default:
            break;
    }
}

/* Stereo-only DSP on a strided (possibly stereo+haptic) PCM buffer. */
static void process_pcm_fmt_strided(int engine, void *ctx, uint8_t *p,
                                    size_t frames, uint32_t fmt, uint32_t stride)
{
    float tmp[512 * 2];
    size_t done = 0;
    if (stride < 2) return;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 512) n = 512;
        for (size_t i = 0; i < n; i++) {
            size_t base = (done + i) * (size_t)stride;
            tmp[2 * i] = qti_pcm_read_one(p, base, fmt);
            tmp[2 * i + 1] = qti_pcm_read_one(p, base + 1, fmt);
        }
        if (engine == 0) myfx_process((myfx_t *)ctx, tmp, n);
        else if (engine == 1) qqfx_process((qqfx_t *)ctx, tmp, (int)n);
        else raws_overlay_process((raws_overlay_t *)ctx, tmp, (int)n);
        for (size_t i = 0; i < n; i++) {
            size_t base = (done + i) * (size_t)stride;
            qti_pcm_write_one(p, base, fmt, tmp[2 * i]);
            qti_pcm_write_one(p, base + 1, fmt, tmp[2 * i + 1]);
        }
        done += n;
    }
}

static void process_s16(myfx_t *fx, int16_t *p, size_t frames)
{
    float tmp[512 * 2];
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 512) n = 512;
        size_t ns = n * 2;
        for (size_t i = 0; i < ns; i++) {
            tmp[i] = (float)p[done * 2 + i] * (1.0f / 32768.0f);
        }
        myfx_process(fx, tmp, n);
        for (size_t i = 0; i < ns; i++) {
            float v = tmp[i] * 32768.0f;
            if (v > 32767.0f) v = 32767.0f;
            if (v < -32768.0f) v = -32768.0f;
            p[done * 2 + i] = (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
        }
        done += n;
    }
}

static void process_s32(myfx_t *fx, int32_t *p, size_t frames)
{
    float tmp[512 * 2];
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 512) n = 512;
        size_t ns = n * 2;
        for (size_t i = 0; i < ns; i++) {
            tmp[i] = (float)((double)p[done * 2 + i] * (1.0 / 2147483648.0));
        }
        myfx_process(fx, tmp, n);
        for (size_t i = 0; i < ns; i++) {
            double v = (double)tmp[i] * 2147483648.0;
            if (v > 2147483647.0) v = 2147483647.0;
            if (v < -2147483648.0) v = -2147483648.0;
            p[done * 2 + i] = (int32_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
        }
        done += n;
    }
}

static void process_qq_fmt(layer_slot_t *s, uint8_t *p, size_t frames)
{
    if (s->stride_channels > 2)
        process_pcm_fmt_strided(1, s->qq, p, frames, s->format, s->stride_channels);
    else
        process_pcm_fmt(1, s->qq, p, frames, s->format);
}

static void process_raws_fmt(layer_slot_t *s, uint8_t *p, size_t frames)
{
    if (s->stride_channels > 2)
        process_pcm_fmt_strided(2, s->raws, p, frames, s->format, s->stride_channels);
    else
        process_pcm_fmt(2, s->raws, p, frames, s->format);
}

static uint8_t *ensure_scratch_locked(layer_slot_t *s, size_t bytes)
{
    if (bytes <= s->scratch_cap) return s->scratch;
    size_t cap = bytes < SCRATCH_MIN ? SCRATCH_MIN : bytes;
    uint8_t *p = (uint8_t *)realloc(s->scratch, cap);
    if (!p) return NULL;
    s->scratch = p;
    s->scratch_cap = cap;
    return p;
}

static void pcm_stat(const void *buf, size_t frames, uint32_t fmt,
                     double *peak, double *rms)
{
    double s = 0.0, pk = 0.0;
    *peak = 0.0; *rms = 0.0;
    if (!buf || frames == 0) return;
    if (fmt == 5) {
        const float *p = (const float *)buf;
        size_t n = frames * 2;
        for (size_t i = 0; i < n; i++) {
            double v = p[i]; if (v < 0) v = -v;
            s += v * v; if (v > pk) pk = v;
        }
        *peak = pk;
        *rms = sqrt(s / (double)n);
        return;
    }
    float tmp[512 * 2];
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 512) n = 512;
        size_t count = n * 2;
        pcm_to_f32((const uint8_t *)buf, done * 2, tmp, count, fmt);
        for (size_t i = 0; i < count; i++) {
            double v = tmp[i]; if (v < 0) v = -v;
            s += v * v; if (v > pk) pk = v;
        }
        done += n;
    }
    *peak = pk;
    *rms = sqrt(s / (double)(frames * 2));
}

static void pcm_stat_layout(const void *buf, size_t frames, uint32_t fmt,
                            uint32_t stride, double *peak, double *rms)
{
    if (stride <= 2) {
        pcm_stat(buf, frames, fmt, peak, rms);
        return;
    }
    *peak = 0.0; *rms = 0.0;
    if (!buf || frames == 0 || stride < 2) return;
    const uint8_t *p = (const uint8_t *)buf;
    double s = 0.0, pk = 0.0;
    for (size_t i = 0; i < frames; i++) {
        size_t base = i * (size_t)stride;
        double l = qti_pcm_read_one(p, base, fmt);
        double r = qti_pcm_read_one(p, base + 1, fmt);
        double al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
        if (al > pk) pk = al;
        if (ar > pk) pk = ar;
        s += l * l + r * r;
    }
    *peak = pk;
    *rms = sqrt(s / (double)(frames * 2));
}

static void reset_stream_engines_locked(layer_slot_t *s, uint32_t sr)
{
    if (s->fx) { myfx_destroy(s->fx); s->fx = NULL; }
    s->fx = myfx_create(sr, atomic_load(&g_preset));
    s->fx_preset = -1;
    if (s->qq) {
        qqfx_destroy((qqfx_t *)s->qq);
        s->qq = NULL;
        s->qq_tried[0] = 0;
        s->qq_token[0] = 0;
        s->qq_tune_gen = 0xffffffffu;
    }
    s->tune_gen = 0xffffffffu;
    if (s->raws) {
        raws_overlay_destroy((raws_overlay_t *)s->raws);
        s->raws = NULL;
    }
    s->raws = raws_overlay_create(sr);
    s->raws_text[0] = 0;
    s->raws_gen = 0;
    s->raws_on = 0;
    s->raws_gr = 0.0f;
}

/* DSP dispatch identical to v3.8.16 process_layer_buffer(), with QTI header
 * parameters supplied by qti_read_params() instead of MTK locate_stream(). */
static const void *process_qti_buffer_locked(layer_slot_t *s, const void *buf,
                                             size_t bytes, const qti_stream_params_t *qp)
{
    const void *out_buf = buf;

    if (!s->hdr_ok) {
        s->sample_rate = qp->sample_rate;
        s->format = qp->format;
        s->channels = qp->channels;
        s->stride_channels = qp->stride_channels;
        s->frame_size = qp->frame_size;
        s->hdr_ok = 1;
        reset_stream_engines_locked(s, s->sample_rate);
        hook_log_defer(ANDROID_LOG_INFO,
                 "QTI_LAYER_READY layer=%p sr=%u fmt=%u ch=%u stride=%u frame=%u fx=%s raws=%s",
                 s->layer, s->sample_rate, s->format, s->channels,
                 s->stride_channels, s->frame_size,
                 s->fx ? "ok" : "null", s->raws ? "ok" : "null");
    } else if ((s->buffers & 255u) == 255u) {
        if (qp->sample_rate != s->sample_rate || qp->format != s->format ||
            qp->channels != s->channels || qp->stride_channels != s->stride_channels ||
            qp->frame_size != s->frame_size) {
            hook_log_defer(ANDROID_LOG_WARN,
                     "QTI_STREAM_RECONFIG layer=%p sr=%u->%u fmt=%u->%u ch=%u->%u stride=%u->%u fsz=%u->%u",
                     s->layer, s->sample_rate, qp->sample_rate, s->format, qp->format,
                     s->channels, qp->channels, s->stride_channels, qp->stride_channels,
                     s->frame_size, qp->frame_size);
            s->sample_rate = qp->sample_rate;
            s->format = qp->format;
            s->channels = qp->channels;
            s->stride_channels = qp->stride_channels;
            s->frame_size = qp->frame_size;
            reset_stream_engines_locked(s, s->sample_rate);
        }
    }

    int raw_on = 0;
    s->raws_on = 0;
    s->raws_gr = 0.0f;
    if (s->raws && s->raws_gen != g_raws_gen) {
        int applied = raws_overlay_apply_config((raws_overlay_t *)s->raws, g_raws_cfg);
        strncpy(s->raws_text, g_raws_cfg, sizeof(s->raws_text) - 1);
        s->raws_text[sizeof(s->raws_text) - 1] = 0;
        s->raws_gen = g_raws_gen;
        hook_log_defer(ANDROID_LOG_INFO, "RAWS_CONFIG applied=%d en=%d len=%zu",
                 applied, raws_overlay_enabled((raws_overlay_t *)s->raws),
                 strlen(g_raws_cfg));
    }
    if (s->raws && s->hdr_ok && s->channels == 2)
        raw_on = raws_overlay_enabled((raws_overlay_t *)s->raws);
    s->raws_on = raw_on;

    int p = atomic_load_explicit(&g_preset, memory_order_relaxed);

    if (s->fx && s->hdr_ok && s->channels == 2) {
        int need_base = (p != s->fx_preset);
        if (need_base) {
            s->fx_preset = p;
            hook_log_defer(ANDROID_LOG_INFO, "PRESET_SWITCH -> %d (layer=%p)", p, s->layer);
        }
        if (p != PRESET_QQ && (need_base || s->tune_gen != g_tune_gen)) {
            myfx_set_preset(s->fx, p);
            myfx_apply_tuning(s->fx, g_tune_cfg);
            s->tune_gen = g_tune_gen;
        }
    }

    int base_out = 0;
    if (s->fx && s->hdr_ok && s->channels == 2 && p != 0) {
        size_t frames = s->frame_size ? (bytes / s->frame_size) : 0;
        if (frames > 0) {
            size_t need = frames * (s->frame_size > 8 ? s->frame_size : 8);
            if (need < bytes) need = bytes;
            uint8_t *scratch = ensure_scratch_locked(s, need);
            if (scratch) {
                int do_stat = (s->buffers == 1 || (s->buffers & 255u) == 0);
                double in_pk = 0, in_rms = 0, out_pk = 0, out_rms = 0;
                if (do_stat) pcm_stat_layout(buf, frames, s->format, s->stride_channels, &in_pk, &in_rms);
                int qq_ok = 0;
                if (p == PRESET_QQ) {
                    if (!s->qq) {
                        s->qq = qqfx_create(s->sample_rate, 2);
                        if (!s->qq) hook_log_defer(ANDROID_LOG_WARN, "QQ_ENGINE_FAIL %s", qqfx_last_error());
                    }
                    if (s->qq && g_qq_token[0] &&
                        (strcmp(s->qq_tried, g_qq_token) != 0 || s->qq_tune_gen != g_tune_gen)) {
                        strncpy(s->qq_tried, g_qq_token, sizeof(s->qq_tried) - 1);
                        s->qq_tried[sizeof(s->qq_tried) - 1] = 0;
                        s->qq_tune_gen = g_tune_gen;
                        int qrc = qqfx_load_token_ex((qqfx_t *)s->qq, g_qq_token, g_tune_cfg);
                        if (qrc == 0) {
                            strncpy(s->qq_token, g_qq_token, sizeof(s->qq_token) - 1);
                            s->qq_token[sizeof(s->qq_token) - 1] = 0;
                            hook_log_defer(ANDROID_LOG_INFO, "QQ_LOAD_OK token=%s", g_qq_token);
                        } else {
                            s->qq_token[0] = 0;
                            hook_log_defer(ANDROID_LOG_WARN, "QQ_LOAD_FAIL token=%s err=%s", g_qq_token, qqfx_last_error());
                        }
                    }
                    if (s->qq && s->qq_token[0] && strcmp(s->qq_token, g_qq_token) == 0) qq_ok = 1;
                }
                if (qq_ok) {
                    memcpy(scratch, buf, bytes);
                    process_qq_fmt(s, scratch, frames);
                    out_buf = scratch;
                    base_out = 1;
                    s->frames_total += frames;
                    if (do_stat) {
                        pcm_stat_layout(scratch, frames, s->format, s->stride_channels, &out_pk, &out_rms);
                        hook_log_defer(ANDROID_LOG_INFO,
                                 "QQ_STAT call=%llu frames=%zu in_pk=%.4f out_pk=%.4f "
                                 "in_rms=%.4f out_rms=%.4f token=%s",
                                 (unsigned long long)s->buffers, frames,
                                 in_pk, out_pk, in_rms, out_rms, s->qq_token);
                    }
                } else if (p != PRESET_QQ) {
                    memcpy(scratch, buf, bytes);
                    if (s->stride_channels > 2) {
                        /* stereo + haptic: DSP only L/R, keep haptic slots intact */
                        process_pcm_fmt_strided(0, s->fx, scratch, frames, s->format, s->stride_channels);
                    } else if (s->format == 5) {
                        myfx_process(s->fx, (float *)scratch, frames);
                    } else if (s->format == 1) {
                        process_s16(s->fx, (int16_t *)scratch, frames);
                    } else if (s->format == 3) {
                        process_s32(s->fx, (int32_t *)scratch, frames);
                    } else {
                        process_pcm_fmt(0, s->fx, scratch, frames, s->format);
                    }
                    out_buf = scratch;
                    base_out = 1;
                    s->frames_total += frames;
                    if (do_stat) {
                        pcm_stat_layout(scratch, frames, s->format, s->stride_channels, &out_pk, &out_rms);
                        hook_log_defer(ANDROID_LOG_INFO,
                                 "DSP_STAT call=%llu frames=%zu in_pk=%.4f out_pk=%.4f "
                                 "in_rms=%.4f out_rms=%.4f preset=%d",
                                 (unsigned long long)s->buffers, frames,
                                 in_pk, out_pk, in_rms, out_rms, p);
                    }
                }
            }
        }
    }

    if (raw_on && s->raws && s->hdr_ok && s->channels == 2) {
        size_t frames = s->frame_size ? (bytes / s->frame_size) : 0;
        if (frames > 0) {
            size_t need = frames * (s->frame_size > 8 ? s->frame_size : 8);
            if (need < bytes) need = bytes;
            uint8_t *scratch = ensure_scratch_locked(s, need);
            if (scratch) {
                int do_stat = (s->buffers == 1 || (s->buffers & 255u) == 0);
                double in_pk = 0, in_rms = 0, out_pk = 0, out_rms = 0;
                if (do_stat) pcm_stat_layout(buf, frames, s->format, s->stride_channels, &in_pk, &in_rms);
                if (out_buf != scratch) {
                    memcpy(scratch, buf, bytes);
                    out_buf = scratch;
                }
                process_raws_fmt(s, scratch, frames);
                s->raws_gr = raws_overlay_gain_reduction_db((raws_overlay_t *)s->raws);
                if (!base_out) s->frames_total += frames;
                if (do_stat) {
                    pcm_stat_layout(scratch, frames, s->format, s->stride_channels, &out_pk, &out_rms);
                    hook_log_defer(ANDROID_LOG_INFO,
                             "RAW_STAT call=%llu frames=%zu in_pk=%.4f out_pk=%.4f "
                             "in_rms=%.4f out_rms=%.4f gr=%.2f base=%d",
                             (unsigned long long)s->buffers, frames,
                             in_pk, out_pk, in_rms, out_rms, s->raws_gr, base_out);
                }
            }
        }
    }

    s->buffers++;
    if (!s->logged_first) {
        s->logged_first = 1;
        hook_log_defer(ANDROID_LOG_INFO,
                 "FIRST_BUFFER layer=%p bytes=%zu processed=%d sr=%u fmt=%u ch=%u preset=%d raws=%d",
                 s->layer, bytes, out_buf != buf ? 1 : 0,
                 s->sample_rate, s->format, s->channels, p, raw_on);
    }

    return out_buf;
}

/* ------------------------------------------------------------------ */
/* QTI parameter reader + cross-checks                                 */
/* ------------------------------------------------------------------ */

static int qti_read_params(void *real_self, uint32_t *out_frame_size,
                           qti_stream_params_t *qp, const char **why)
{
    memset(qp, 0, sizeof(*qp));
    *why = "";
    uint64_t cfg_ptr = 0, fsz64 = 0;
    if (!safe_read((const char *)real_self + g_qti_cfg_off, &cfg_ptr, 8) ||
        cfg_ptr < 0x10000 || (cfg_ptr & 7) != 0) {
        *why = "cfg_ptr_unreadable";
        return 0;
    }
    uint8_t cfg[0x48];
    memset(cfg, 0, sizeof(cfg));
    if (!safe_read((const void *)cfg_ptr, cfg, sizeof(cfg))) {
        *why = "cfg_read_fail";
        return 0;
    }
    if (!safe_read((const char *)real_self + g_qti_frame_off, &fsz64, 8)) {
        *why = "framesz_unreadable";
        return 0;
    }

    uint8_t fmt_eng = cfg[0x40];
    uint8_t fmt_type = cfg[0x20];
    uint8_t pcm = cfg[0x21];
    uint8_t sr_eng = cfg[0x0c];
    uint8_t ch_eng = cfg[0x18];
    uint32_t sr = *(uint32_t *)(cfg + 0x08);
    uint32_t mask = *(uint32_t *)(cfg + 0x10);
    uint32_t tag = *(uint32_t *)(cfg + 0x14);
    qp->raw_fsz = fsz64;

    qp->raw_fmt_type = fmt_type;
    qp->raw_pcm = pcm;
    qp->raw_sr = sr;
    qp->raw_mask = mask;
    qp->raw_tag = tag;
    qp->raw_eng = (uint32_t)((fmt_eng ? 4u : 0u) | (sr_eng ? 2u : 0u) |
                             (ch_eng ? 1u : 0u));

    if (fmt_type != 1) { *why = "non_pcm_type"; return 0; }
    if (!fmt_eng || !sr_eng || !ch_eng) { *why = "optional_not_engaged"; return 0; }
    if (tag != 2 && tag != 3 && tag != 4) { *why = "bad_ch_tag"; return 0; }

    /* PKH120/ColorOS 17 QTI AudioPortConfig carries Android haptic output
     * slots in bits 29/30 (AUDIO_CHANNEL_OUT_HAPTIC_A/B).  The vendor HAL's
     * own configure() counts real audio channels as
     * popcount(channelMask & 0x1fffffff) and handles (mask & 0x60000000)
     * separately.  Count only audio slots for stereo, and account for the
     * haptic slots in frame_size/stride so L,R are processed while the
     * haptic sample(s) are passed through byte-for-byte. */
    uint32_t haptic_mask = mask & 0x60000000u;
    uint32_t audio_mask = mask & 0x1fffffffu;
    uint32_t ch = popcount32(audio_mask);
    uint32_t hch = popcount32(haptic_mask);
    uint32_t bps = 0, dsp_fmt = 0;
    /* The QTI PcmType table (0x4d1c8) is zero-based: 0=U8, 1=I16, 2=I32,
     * 3=Q8_24, 4=F32, 5=I24 packed. Map to the internal DSP format IDs. */
    static const uint8_t kPcmBps[6] = {1, 2, 4, 4, 4, 3};
    static const uint8_t kPcmDspFmt[6] = {2, 1, 3, 4, 5, 6};
    if (pcm >= 6) { *why = "unsupported_pcm_subtype"; return 0; }
    bps = kPcmBps[pcm];
    dsp_fmt = kPcmDspFmt[pcm];
    if (pcm_bytes_per_sample(dsp_fmt) != bps) {
        *why = "pcm_subtype_map_error";
        return 0;
    }
    if (!rate_known(sr)) { *why = "bad_sample_rate"; return 0; }
    if (ch < 1 || ch > 24) { *why = "bad_channels"; return 0; }
    if (ch != 2) { *why = "non_stereo_passthrough"; return 0; }
    uint32_t stride = ch + hch;
    if (fsz64 == 0 || fsz64 != (uint64_t)stride * bps || fsz64 > 64) {
        *why = "frame_size_crosscheck_failed";
        return 0;
    }

    qp->sample_rate = sr;
    qp->format = dsp_fmt;
    qp->channels = ch;
    qp->stride_channels = stride;
    qp->haptic_channels = hch;
    qp->frame_size = (uint32_t)fsz64;
    *out_frame_size = (uint32_t)fsz64;
    return 1;
}

static int32_t qti_transfer_process(void *real_self, void *buf, size_t frames,
                                    size_t *consumed, int32_t *status)
{
    if (!buf || frames == 0 || frames > (1u << 20)) {
        return g_orig_qti_direct(real_self, buf, frames, consumed, status);
    }

    uint32_t frame_size = 0;
    qti_stream_params_t qp;
    const char *why = "";
    int ok = qti_read_params(real_self, &frame_size, &qp, &why);
    size_t bytes = ok ? frames * (size_t)frame_size : 0;
    if (ok && (frame_size == 0 || bytes / frame_size != frames)) {
        ok = 0;
        why = "size_overflow";
    }

    const void *out_buf = buf;
    if (ok) {
        /* Realtime path: snapshots come from the background poller. */
        if (atomic_load_explicit(&g_bypass, memory_order_relaxed)) {
            atomic_fetch_add_explicit(&g_bypass_calls, 1UL, memory_order_relaxed);
            return g_orig_qti_direct(real_self, buf, frames, consumed, status);
        }
        lock_acquire();
        layer_slot_t *s = NULL;
        for (int i = 0; i < g_layer_count; i++) {
            if (g_layers[i].layer == real_self) { s = &g_layers[i]; break; }
        }
        if (!s && g_layer_count < MAX_LAYERS) {
            s = &g_layers[g_layer_count];
            memset(s, 0, sizeof(*s));
            s->layer = real_self;
            s->fx_preset = -1;
            s->stream_off = -1;
            g_layer_count++;
        }
        if (s) {
            out_buf = process_qti_buffer_locked(s, buf, bytes, &qp);
        }
        lock_release();
    } else {
        static atomic_uint g_pt_log = 0;
        unsigned cnt = atomic_fetch_add(&g_pt_log, 1u);
        if (cnt < 8 || (cnt & 1023u) == 0) {
            hook_log_defer(ANDROID_LOG_INFO,
                     "QTI_PASSTHROUGH self=%p frames=%zu reason=%s pcm=%u fmt_type=%u "
                     "sr=%u ch_mask=%#x tag=%u fsz=%llu eng=%u cfg_off=%#x fs_off=%#x",
                     real_self, frames, why, qp.raw_pcm, qp.raw_fmt_type,
                     qp.raw_sr, qp.raw_mask, qp.raw_tag,
                     (unsigned long long)qp.raw_fsz, qp.raw_eng,
                     g_qti_cfg_off, g_qti_frame_off);
        }
    }

    /* Pass processed buffer to the real transfer() via its direct (non-vtable)
     * symbol address, so there is zero re-entry and consumed/status are exact. */
    return g_orig_qti_direct(real_self, (void *)out_buf, frames, consumed, status);
}

static int32_t hook_qti_direct(void *self, void *buf, size_t frames,
                               size_t *consumed, int32_t *status)
{
    return qti_transfer_process(self, buf, frames, consumed, status);
}

static int32_t qti_transfer_common_thunk(int idx, void *self_sub, void *buf,
                                         size_t frames, size_t *consumed, int32_t *status)
{
    void *real_self = NULL;
    uintptr_t vptr = 0;
    int64_t adj = 0;
    if (self_sub && safe_read(self_sub, &vptr, sizeof(vptr)) && vptr != 0 &&
        safe_read((const void *)((intptr_t)vptr + (intptr_t)g_qti_thunk_vfield[idx]),
                  &adj, sizeof(adj))) {
        real_self = (void *)((intptr_t)self_sub + (intptr_t)adj);
    }
    if (!real_self) {
        /* Exact original behavior fallback (thunk jumps straight to transfer@plt). */
        if (g_orig_qti_thunks[idx]) {
            return g_orig_qti_thunks[idx](self_sub, buf, frames, consumed, status);
        }
        return -22;
    }
    return qti_transfer_process(real_self, buf, frames, consumed, status);
}

#define MAKE_THUNK_HOOK(N) \
static int32_t hook_qti_thunk_##N(void *s, void *b, size_t f, size_t *c, int32_t *st) \
{ return qti_transfer_common_thunk(N, s, b, f, c, st); }

MAKE_THUNK_HOOK(0)  MAKE_THUNK_HOOK(1)  MAKE_THUNK_HOOK(2)  MAKE_THUNK_HOOK(3)
MAKE_THUNK_HOOK(4)  MAKE_THUNK_HOOK(5)  MAKE_THUNK_HOOK(6)  MAKE_THUNK_HOOK(7)
MAKE_THUNK_HOOK(8)  MAKE_THUNK_HOOK(9)  MAKE_THUNK_HOOK(10) MAKE_THUNK_HOOK(11)
MAKE_THUNK_HOOK(12) MAKE_THUNK_HOOK(13) MAKE_THUNK_HOOK(14) MAKE_THUNK_HOOK(15)

static void *const kThunkHooks[MAX_QTI_THUNKS] = {
    (void *)&hook_qti_thunk_0,  (void *)&hook_qti_thunk_1,
    (void *)&hook_qti_thunk_2,  (void *)&hook_qti_thunk_3,
    (void *)&hook_qti_thunk_4,  (void *)&hook_qti_thunk_5,
    (void *)&hook_qti_thunk_6,  (void *)&hook_qti_thunk_7,
    (void *)&hook_qti_thunk_8,  (void *)&hook_qti_thunk_9,
    (void *)&hook_qti_thunk_10, (void *)&hook_qti_thunk_11,
    (void *)&hook_qti_thunk_12, (void *)&hook_qti_thunk_13,
    (void *)&hook_qti_thunk_14, (void *)&hook_qti_thunk_15,
};

/* ------------------------------------------------------------------ */
/* ARM64 layout decoders (masks verified against PLK110 opcodes)       */
/* ------------------------------------------------------------------ */

static int decode_ldr_x_uimm(uint32_t w, uint32_t *imm, uint32_t *rn, uint32_t *rt)
{
    if ((w & 0xffc00000u) != 0xf9400000u) return 0; /* 64-bit LDR X unsigned imm12*8 */
    *imm = ((w >> 10) & 0xfffu) * 8u;
    *rn = (w >> 5) & 31u;
    *rt = w & 31u;
    return 1;
}

static uint32_t decode_frame_off(void *orig_direct)
{
    uint32_t ins[400];
    if (!orig_direct || !safe_read(orig_direct, ins, sizeof(ins))) return 0x340u;
    for (int i = 0; i < 390; i++) {
        /* UMULH Xd, Xn, Xm: mask verified on 0x9bc87ea9 (umulh x9,x21,x8) */
        if ((ins[i] & 0xffe0fc00u) != 0x9bc07c00u) continue;
        uint32_t rm = (ins[i] >> 16) & 31u;
        uint32_t rn_frames = (ins[i] >> 5) & 31u;
        /* Find matching MUL Xd, Xn, Xm sharing Rn and Rm within +-12 insns */
        int mul_ok = 0;
        for (int j = (i - 12 > 0 ? i - 12 : 0); j < i + 12 && j < 399; j++) {
            if ((ins[j] & 0xffe0fc00u) == 0x9b007c00u &&
                ((ins[j] >> 16) & 31u) == rm &&
                ((ins[j] >> 5) & 31u) == rn_frames) {
                mul_ok = 1;
                break;
            }
        }
        if (!mul_ok) continue;
        /* Walk back <=32 insns for LDR X(Rm), [xSelf, #frame_off] */
        for (int k = i - 1; k >= 0 && k >= i - 32; k--) {
            uint32_t imm = 0, rn = 0, rt = 0;
            if (decode_ldr_x_uimm(ins[k], &imm, &rn, &rt) && rt == rm &&
                imm >= 0x40u && imm <= 0x8000u && (imm & 7u) == 0) {
                return imm;
            }
        }
    }
    return 0x340u;
}

static uint32_t decode_cfg_off(void *orig_configure)
{
    uint32_t ins[200];
    if (!orig_configure || !safe_read(orig_configure, ins, sizeof(ins))) return 0x728u;
    for (int i = 0; i < 190; i++) {
        uint32_t imm = 0, rn = 0, rt = 0;
        if (!decode_ldr_x_uimm(ins[i], &imm, &rn, &rt)) continue;
        if (rt != 1 || imm < 0x100u || imm > 0x8000u || (imm & 7u) != 0) continue;
        /* ldr x1, [xThis, #imm] followed within 16 insns by BL (function call taking cfg*) */
        for (int j = i + 1; j <= i + 16 && j < 200; j++) {
            if ((ins[j] & 0xfc000000u) == 0x94000000u) return imm;
        }
    }
    return 0x728u;
}

static int decode_thunk_vfield(uintptr_t thunk_addr, int64_t *vfield_out)
{
    uint32_t ins[16];
    if (!thunk_addr || !safe_read((const void *)thunk_addr, ins, sizeof(ins))) return 0;
    for (int i = 0; i < 16; i++) {
        uint32_t w = ins[i];
        /* 64-bit LDUR Xt, [Xn, #simm9] : mask verified on 0xf85b0108 (ldur x8,[x8,#-0x50]) */
        if ((w & 0xffe00000u) != 0xf8400000u) continue;
        int32_t simm9 = (int32_t)((w >> 12) & 0x1ffu);
        if (simm9 & 0x100) simm9 -= 512;
        if (simm9 < 0 && simm9 >= -1024) {
            *vfield_out = (int64_t)simm9;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Vtable slot patching across loaded ELF modules                      */
/* ------------------------------------------------------------------ */

typedef struct {
    int n_direct;
    int n_thunk;
} patch_stats_t;

static int patch_slot_word(uintptr_t cur, uintptr_t val, uintptr_t relro_s,
                           uintptr_t relro_e, long page, patch_stats_t *st)
{
    void *repl = NULL;
    int is_thunk = 0;

    if (val == (uintptr_t)&hook_qti_direct) return 0;
    for (int j = 0; j < MAX_QTI_THUNKS; j++) {
        if (val == (uintptr_t)kThunkHooks[j]) return 0;
    }
    for (int j = 0; j < g_qti_direct_count; j++) {
        if (g_qti_direct_addrs[j] && val == g_qti_direct_addrs[j]) {
            repl = (void *)&hook_qti_direct;
            break;
        }
    }
    if (!repl) {
        for (int j = 0; j < g_qti_thunk_count; j++) {
            if (g_qti_thunk_addrs[j] && val == g_qti_thunk_addrs[j]) {
                repl = kThunkHooks[j];
                is_thunk = 1;
                break;
            }
        }
    }
    if (!repl) return 0;

    uintptr_t pg = cur & ~(uintptr_t)(page - 1);
    size_t span = (size_t)page;
    if ((cur + 8) - pg > span) span = (size_t)page * 2;
    if (mprotect((void *)pg, span, PROT_READ | PROT_WRITE) != 0) {
        hook_log(ANDROID_LOG_ERROR, "QTI mprotect(%p) errno=%d", (void *)pg, errno);
        return 0;
    }
    *(uintptr_t *)cur = (uintptr_t)repl;
    __builtin___clear_cache((char *)cur, (char *)cur + 8);
    /* The StreamOutPrimary vtable lives in PT_GNU_RELRO (made read-only by the
     * linker after relocation). Restore read-only protection once patched so
     * RELRO is not left silently disabled. */
    if (relro_e > relro_s && pg >= relro_s && pg + span <= relro_e) {
        if (mprotect((void *)pg, span, PROT_READ) != 0) {
            hook_log(ANDROID_LOG_WARN, "QTI mprotect restore(%p) errno=%d", (void *)pg, errno);
        }
    }
    if (is_thunk) st->n_thunk++; else st->n_direct++;
    return 1;
}

static int patch_slots_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    patch_stats_t *st = (patch_stats_t *)data;
    if (!info->dlpi_name || !info->dlpi_name[0]) return 0;
    /* Never scan our own image: g_orig_qti_direct / g_orig_qti_thunks[] and
     * g_qti_direct_addrs[] / g_qti_thunk_addrs[] legitimately hold the real
     * transfer/thunk addresses. Rewriting them to our hook stubs would make
     * g_orig_qti_direct() recurse into hook_qti_direct() forever. */
    if (strstr(info->dlpi_name, "libmyfx_qti.so")) return 0;
    /* Only the QTI audio core module owns StreamOutPrimary; skip everything
     * else (GOT entries of other libraries, our own data, etc.). */
    if (!strstr(info->dlpi_name, "libaudiocorehal.qti.so")) return 0;

    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;

    uintptr_t base = (uintptr_t)info->dlpi_addr;
    uintptr_t relro_s = 0, relro_e = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_GNU_RELRO) {
            relro_s = base + ph->p_vaddr;
            relro_e = relro_s + ph->p_memsz;
            break;
        }
    }

    if (g_qti_vt_count > 0) {
        /* Precise mode: patch only transfer entries inside StreamOutPrimary's
         * own vtable / construction-vtable symbol ranges. */
        for (int r = 0; r < g_qti_vt_count; r++) {
            uintptr_t start = g_qti_vt_start[r];
            uintptr_t end = start + g_qti_vt_size[r];
            uintptr_t cur = (start + 7u) & ~(uintptr_t)7u;
            for (; cur + 8 <= end; cur += 8) {
                patch_slot_word(cur, *(uintptr_t *)cur, relro_s, relro_e, page, st);
            }
        }
        return 0;
    }

    /* Fallback for an unexpected ROM where the vtable symbol is missing:
     * scan only the QTI core module's writable load segments. */
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_W)) continue;
        uintptr_t start = base + ph->p_vaddr;
        uintptr_t end = start + ph->p_memsz;
        uintptr_t cur = (start + 7u) & ~(uintptr_t)7u;
        for (; cur + 8 <= end; cur += 8) {
            patch_slot_word(cur, *(uintptr_t *)cur, relro_s, relro_e, page, st);
        }
    }
    return 0;
}

static void add_direct_addr(uintptr_t addr)
{
    if (!addr) return;
    for (int i = 0; i < g_qti_direct_count; i++) {
        if (g_qti_direct_addrs[i] == addr) return;
    }
    if (g_qti_direct_count < MAX_QTI_DIRECT) {
        g_qti_direct_addrs[g_qti_direct_count++] = addr;
    }
}

static void add_thunk_addr(uintptr_t addr)
{
    if (!addr || g_qti_thunk_count >= MAX_QTI_THUNKS) return;
    int64_t vf = 0;
    if (!decode_thunk_vfield(addr, &vf)) {
        hook_log(ANDROID_LOG_WARN, "QTI_THUNK_SKIP decode failed @%p", (void *)addr);
        return;
    }
    for (int i = 0; i < g_qti_thunk_count; i++) {
        if (g_qti_thunk_addrs[i] == addr) return;
    }
    int idx = g_qti_thunk_count++;
    g_qti_thunk_addrs[idx] = addr;
    g_qti_thunk_vfield[idx] = vf;
    g_orig_qti_thunks[idx] = (qti_transfer_fn_t)addr;
}

static void add_vtable_range(uintptr_t start, uintptr_t sz)
{
    if (!start || sz < 16 || sz > 0x40000) return;
    for (int i = 0; i < g_qti_vt_count; i++) {
        if (g_qti_vt_start[i] == start && g_qti_vt_size[i] == sz) return;
    }
    if (g_qti_vt_count < MAX_QTI_VTABLES) {
        g_qti_vt_start[g_qti_vt_count] = start;
        g_qti_vt_size[g_qti_vt_count] = sz;
        g_qti_vt_count++;
    }
}

/* Enumerate all StreamOutPrimary::transfer direct + thunk symbols from the
 * on-disk ELF .dynsym (no relocation table needed: runtime addr = dlpi_addr + st_value). */
static int collect_symbols_from_elf(const char *path, uintptr_t base)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    Elf64_Ehdr eh;
    int ok = -1;
    if (pread(fd, &eh, sizeof(eh), 0) != (ssize_t)sizeof(eh)) { close(fd); return -1; }
    if (eh.e_ident[0] != 0x7f || eh.e_ident[1] != 'E' || eh.e_shoff == 0 ||
        eh.e_shnum == 0 || eh.e_shnum > 8192) { close(fd); return -1; }

    size_t sht_sz = (size_t)eh.e_shnum * sizeof(Elf64_Shdr);
    Elf64_Shdr *sht = (Elf64_Shdr *)malloc(sht_sz);
    if (!sht) { close(fd); return -1; }
    if (pread(fd, sht, sht_sz, (off_t)eh.e_shoff) != (ssize_t)sht_sz) {
        free(sht); close(fd); return -1;
    }

    for (int i = 0; i < eh.e_shnum; i++) {
        if (sht[i].sh_type != SHT_DYNSYM || sht[i].sh_link >= (unsigned)eh.e_shnum) continue;
        size_t symsz = (size_t)sht[i].sh_size;
        size_t strsz = (size_t)sht[sht[i].sh_link].sh_size;
        if (symsz == 0 || symsz > (64u << 20) || strsz == 0 || strsz > (64u << 20)) continue;
        Elf64_Sym *syms = (Elf64_Sym *)malloc(symsz);
        char *strs = (char *)malloc(strsz);
        if (!syms || !strs) { free(syms); free(strs); continue; }
        ssize_t r1 = pread(fd, syms, symsz, (off_t)sht[i].sh_offset);
        ssize_t r2 = pread(fd, strs, strsz, (off_t)sht[sht[i].sh_link].sh_offset);
        if (r1 == (ssize_t)symsz && r2 == (ssize_t)strsz) {
            ok = 0;
            size_t n = symsz / sizeof(Elf64_Sym);
            for (size_t k = 0; k < n; k++) {
                if (syms[k].st_name >= strsz || syms[k].st_value == 0) continue;
                const char *nm = strs + syms[k].st_name;
                size_t left = strsz - syms[k].st_name;
                if (strnlen(nm, left) >= left) continue;
                uintptr_t addr = base + (uintptr_t)syms[k].st_value;
                /* Exact vtable ranges for StreamOutPrimary (primary vtable plus
                 * construction vtables of the virtual bases). */
                if (nm[0] == '_' && nm[1] == 'Z' && nm[2] == 'T' &&
                    (nm[3] == 'V' || nm[3] == 'C') &&
                    strstr(nm, "16StreamOutPrimaryE")) {
                    add_vtable_range(addr, (uintptr_t)syms[k].st_size);
                }
                if (!strstr(nm, kTransferSuffix)) continue;
                if (nm[0] == '_' && nm[1] == 'Z' && nm[2] == 'T') {
                    add_thunk_addr(addr);
                } else if (nm[0] == '_' && nm[1] == 'Z' && nm[2] == 'N') {
                    add_direct_addr(addr);
                }
            }
        }
        free(syms);
        free(strs);
    }
    free(sht);
    close(fd);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Async installer (never blocks audiohalservice.qti main thread)      */
/* ------------------------------------------------------------------ */

typedef struct {
    uintptr_t base;
    const char *path;
    int found;
} core_lookup_t;

static int find_core_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    core_lookup_t *cl = (core_lookup_t *)data;
    if (!info->dlpi_name) return 0;
    if (strstr(info->dlpi_name, "libaudiocorehal.qti.so") ||
        (info->dlpi_name[0] == '\0' && strstr(cl->path ? cl->path : "", "libaudiocorehal.qti.so"))) {
        cl->base = (uintptr_t)info->dlpi_addr;
        cl->path = info->dlpi_name;
        cl->found = 1;
        return 1;
    }
    return 0;
}

static void *qti_worker(void *unused)
{
    (void)unused;
    hook_log(ANDROID_LOG_INFO, "QTI_INIT begin pid=%d (async worker)", getpid());

    void *core_h = NULL;
    for (int iter = 0; iter < 300; iter++) {
        core_lookup_t cl = {0, "/vendor/lib64/hw/libaudiocorehal.qti.so", 0};
        dl_iterate_phdr(find_core_cb, &cl);
        if (cl.found) {
            core_h = dlopen(cl.path && cl.path[0] ? cl.path : "libaudiocorehal.qti.so",
                            RTLD_NOW | RTLD_NOLOAD);
            if (!core_h) core_h = dlopen("libaudiocorehal.qti.so", RTLD_NOW | RTLD_NOLOAD);
            if (core_h) {
                g_orig_qti_direct = (qti_transfer_fn_t)dlsym(core_h, kQtiTransferSym);
                if (g_orig_qti_direct) break;
            }
        }
        struct timespec ts = {0, 100 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }

    if (!g_orig_qti_direct) {
        hook_log(ANDROID_LOG_ERROR, "QTI_INIT failed: transfer symbol not found within 30s");
        return NULL;
    }

    void *orig_cfg = dlsym(core_h, kQtiConfigureSym);
    g_qti_frame_off = decode_frame_off((void *)g_orig_qti_direct);
    g_qti_cfg_off = decode_cfg_off(orig_cfg);
    add_direct_addr((uintptr_t)g_orig_qti_direct);

    if (core_h) {
        core_lookup_t cl = {0, "/vendor/lib64/hw/libaudiocorehal.qti.so", 0};
        dl_iterate_phdr(find_core_cb, &cl);
        collect_symbols_from_elf(cl.path && cl.path[0] ? cl.path : "/vendor/lib64/hw/libaudiocorehal.qti.so", cl.base);
    }
    if (g_qti_thunk_count == 0) {
        void *th = dlsym(core_h, kQtiThunkFallbackSym);
        if (th) add_thunk_addr((uintptr_t)th);
    }
    hook_log(ANDROID_LOG_INFO,
             "QTI_SYMBOLS direct=%d thunks=%d vtables=%d vt0=%#lx/%#lx",
             g_qti_direct_count, g_qti_thunk_count, g_qti_vt_count,
             (unsigned long)g_qti_vt_start[0], (unsigned long)g_qti_vt_size[0]);

    /* Patch now, then re-scan at +2s and +5s for any late-loaded module vtables.
     * patch_slots_cb is idempotent. */
    int pass = 0, total_direct = 0, total_thunk = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt == 1) { struct timespec ts = {2, 0}; nanosleep(&ts, NULL); }
        if (attempt == 2) { struct timespec ts = {3, 0}; nanosleep(&ts, NULL); }
        patch_stats_t st = {0, 0};
        dl_iterate_phdr(patch_slots_cb, &st);
        total_direct += st.n_direct;
        total_thunk += st.n_thunk;
        int inst = (total_direct + total_thunk) > 0;
        if (inst) atomic_store(&g_installed, 1);
        hook_log(ANDROID_LOG_INFO,
                 "QTI_HOOK installed=%d pass=%d direct_slots=%d thunk_slots=%d "
                 "direct_sym=%p thunks=%d frame_off=%#x cfg_off=%#x vtables=%d",
                 inst ? 1 : 0, pass++, total_direct, total_thunk,
                 (void *)g_orig_qti_direct, g_qti_thunk_count,
                 g_qti_frame_off, g_qti_cfg_off, g_qti_vt_count);
        write_status_snapshot();
    }
    if (total_direct + total_thunk == 0) {
        hook_log(ANDROID_LOG_ERROR,
                 "QTI_HOOK_INSTALL_FAILED: no StreamOutPrimary transfer vtable slot patched "
                 "(direct=%d thunks=%d vtables=%d)",
                 g_qti_direct_count, g_qti_thunk_count, g_qti_vt_count);
    }
    return NULL;
}

extern "C" __attribute__((visibility("default"))) int oxyfx_qti_register(void)
{
    oxyfx_cfg_start();
    if (atomic_exchange(&g_init_started, 1) == 0) {
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, qti_worker, NULL) != 0) {
            atomic_store(&g_init_started, 0);
            pthread_attr_destroy(&attr);
            return -1;
        }
        pthread_attr_destroy(&attr);
    }
    return 0;
}
