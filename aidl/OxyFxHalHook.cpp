/*
 * OxyFX HAL hook (ColorOS / MTK AIDL audio HAL) -- v3.4.0
 *
 * What changed vs v3.3.0 (all of it driven by the PMB110 diag output):
 *   - v3.3.0 patched start()/pause()/resume()/flush()/standby()/getLatency()
 *     and then tried to reach the legacy audio_stream_out through
 *     [layer+0x60].  On the real device every attempt logged
 *     "stream not found (layout mismatch?)" and streams stayed at 0, i.e.
 *     the DSP never ran.
 *   - So we no longer go through the stream at all.  MTKAdapterStreamOutLayer
 *     itself has a virtual write(const void*, size_t) whose mangled body is a
 *     pure trampoline:
 *         ldr x0,[x0,#0x60] ; ldr x3,[x0,#0x80] ; br x3
 *     We patch *that* vtable slot.  Every buffer AudioFlinger hands to this
 *     stream passes through us, in the stream's own format, no matter how the
 *     stream object is laid out.
 *
 * All offsets below come from disassembling the user's own ROM
 * (android.hardware.audio.core-impl-mediatek.so):
 *   ctor: audio_stream_out* stored at [this+0x60]
 *   write() @0x178140 -> stream->write at [stream+0x80]
 *   getLatency() @0x178110 -> stream->get_latency at [stream+0x70]
 *   legacy audio_stream header: {u32 sample_rate, u32 format,
 *                                u32 channel_mask, pad, size_t frame_size}
 *
 * The effect entry in audio_effects_config.xml is kept *only* so the HAL
 * EffectFactory dlopens this library at boot.  No <apply> is injected any
 * more: an instantiated AIDL effect was what muted the device in v3.3.0.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "myfx_dsp.h"
#include "qqfx.h"
#include "raws_overlay.h"

#define LOG_TAG "OxyFXHook"
#define PRESET_PATH "/data/vendor/audiohal/oxyfx_preset"
#define RAWS_PATH "/data/vendor/audiohal/oxyfx_raws"
#define RAWS_CFG_CAP 8192
#define TUNE_PATH "/data/vendor/audiohal/oxyfx_tune"
#define TUNE_CFG_CAP 16384
#define BYPASS_PATH "/data/vendor/audiohal/oxyfx_bypass"
#define HOOK_LOG_PATH "/data/vendor/audiohal/oxyfx_hook.log"
#define HOOK_STATUS_PATH "/data/vendor/audiohal/oxyfx_hook_status"

#define LAYER_STREAM_OFFSET 0x60
#define STREAM_WRITE_OFFSET 0x80

/* legacy audio_stream getter offsets: the object is a C struct of function
 * pointers (NOT data fields). Offsets proven from the ROM disassembly:
 *   transfer/write: ldr x0,[x0,#0x60] ; ldr x3,[x0,#0x80] ; br x3
 *   getLatency:     ldr x0,[x0,#0x60] ; ldr x8,[x0,#0x70] ; blr x8
 * so write is at [stream+0x80] and get_latency at [stream+0x70] == the standard
 * audio_stream header, hence get_sample_rate@0x00 / get_channels@0x18 /
 * get_format@0x20. */
#define STREAM_GET_SAMPLE_RATE 0x00
#define STREAM_GET_CHANNELS    0x18
#define STREAM_GET_FORMAT      0x20
#define STREAM_GET_LATENCY     0x70
#define STREAM_WRITE           0x80

typedef int32_t (*stream_getter_fn)(void *stream);

#define MAX_LAYERS 8
#define SCRATCH_MIN (64u * 1024u)

/* ------------------------------------------------------------------ */
/* logging / helpers                                                   */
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
    struct iovec local = { .iov_base = out, .iov_len = len };
    struct iovec remote = { .iov_base = (void *)addr, .iov_len = len };
    ssize_t n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    return n == (ssize_t)len;
}

static int g_tramp_stream_off = -1;
static int g_tramp_write_off = -1;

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
/* preset handling (same file as WebUI / oxyfx.sh)                     */
/* ------------------------------------------------------------------ */

static atomic_int g_preset = 3; /* vocal */
static atomic_int g_bypass = 0;
#define PRESET_QQ 1000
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
    if (access(BYPASS_PATH, F_OK) == 0) return 1;
    return 0;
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
/* per-layer state                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    void       *layer;
    myfx_t     *fx;
    void       *qq;          /* qqfx_t* */
    void       *raws;        /* raws_overlay_t* */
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
    uint32_t    frame_size;
    int         fx_preset;
    int         hdr_ok;
    int         stream_off;   /* byte offset inside the layer object, -1 = unknown */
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

static uint32_t bytes_per_sample(uint32_t fmt)
{
    switch (fmt) {
        case 1: return 2; /* PCM_16_BIT  */
        case 3: return 4; /* PCM_32_BIT  */
        case 4: return 4; /* PCM_8_24_BIT */
        case 5: return 4; /* PCM_FLOAT   */
        default: return 0;
    }
}

/* Reads sample_rate / format / channels / frame_size from the legacy
 * audio_stream_out behind the layer. Because the stream is a C struct of
 * function pointers, we CALL get_sample_rate / get_channels / get_format the
 * same way the HAL's own getLatency() calls [stream+0x70] and transfer() calls
 * [stream+0x80]. The stream pointer keeps its tag through the call (exactly
 * like the HAL's `br x3`); only safe_read untags it for process_vm_readv. */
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

static int is_code_ptr(uintptr_t p)
{
    p &= 0x00ffffffffffffffULL;
    /* userspace text segments on this device sit between ~0x7000000000 and
     * ~0x8000000000; reject small data values and anything with a high tag. */
    return p >= 0x1000 && p < 0x8000000000ULL;
}

static int read_stream_params(void *layer, uint32_t *sr, uint32_t *fmt,
                              uint32_t *ch, uint32_t *frame_size, const char **why)
{
    *why = "layer";
    uintptr_t lb = (uintptr_t)layer & 0x00ffffffffffffffULL;
    if (!lb) return 0;

    int off = g_tramp_stream_off >= 0 ? g_tramp_stream_off : LAYER_STREAM_OFFSET;
    uint64_t stream_raw = 0;
    *why = "stream_ptr";
    if (!safe_read((char *)lb + off, &stream_raw, sizeof(stream_raw))) return 0;
    uintptr_t stream = stream_raw & 0x00ffffffffffffffULL;
    if (!stream || stream < 0x1000) return 0;

    uint64_t fn_sr = 0, fn_ch = 0, fn_fmt = 0, fn_wr = 0;
    *why = "getter_ptrs";
    if (!safe_read((char *)stream + STREAM_GET_SAMPLE_RATE, &fn_sr, sizeof(fn_sr))) return 0;
    if (!safe_read((char *)stream + STREAM_GET_CHANNELS,    &fn_ch, sizeof(fn_ch))) return 0;
    if (!safe_read((char *)stream + STREAM_GET_FORMAT,      &fn_fmt, sizeof(fn_fmt))) return 0;
    if (!safe_read((char *)stream + STREAM_WRITE,           &fn_wr, sizeof(fn_wr))) return 0;

    if (!is_code_ptr((uintptr_t)fn_sr) || !is_code_ptr((uintptr_t)fn_ch) ||
        !is_code_ptr((uintptr_t)fn_fmt) || !is_code_ptr((uintptr_t)fn_wr)) return 0;

    stream_getter_fn g_sr  = (stream_getter_fn)((uintptr_t)fn_sr  & 0x00ffffffffffffffULL);
    stream_getter_fn g_ch  = (stream_getter_fn)((uintptr_t)fn_ch  & 0x00ffffffffffffffULL);
    stream_getter_fn g_fmt = (stream_getter_fn)((uintptr_t)fn_fmt & 0x00ffffffffffffffULL);

    /* pass the TAGGED pointer through the call (MTE); values are validated
     * afterwards so a wrong offset cannot silently process garbage. */
    int32_t r = g_sr((void *)stream_raw);
    *why = "rate";
    if (r <= 0 || !rate_known((uint32_t)r)) return 0;

    uint32_t mask = (uint32_t)g_ch((void *)stream_raw);
    uint32_t c = popcount32(mask & 0x3fffffffu);
    *why = "channels";
    if (c < 1 || c > 16) return 0;

    uint32_t f = (uint32_t)g_fmt((void *)stream_raw);
    uint32_t bps = bytes_per_sample(f);
    *why = "format";
    if (!bps) return 0;

    *sr = (uint32_t)r;
    *fmt = f;
    *ch = c;
    *frame_size = c * bps;
    return 1;
}

typedef int32_t (*layer_write_fn)(void *, const void *, size_t);

static layer_write_fn g_orig_layer_write = NULL;

/* The layer's transfer() is a tail trampoline:
 *     ldr xA, [x0, #stream_off]
 *     ldr xB, [xA, #write_off]
 *     br  xB
 * Decoding those two instructions at runtime gives us the exact offsets for
 * whatever build is actually running, instead of trusting a ROM package that
 * may be a different version from the device. */
static void decode_trampoline(void)
{
    uint32_t insn[4] = { 0, 0, 0, 0 };
    int s_off = -1, w_off = -1;
    int reg = -1;

    if (!g_orig_layer_write) return;
    if (!safe_read((void *)g_orig_layer_write, insn, sizeof(insn))) {
        hook_log(ANDROID_LOG_WARN, "TRAMPOLINE unreadable at %p", (void *)g_orig_layer_write);
        return;
    }

    for (int i = 0; i < 3; i++) {
        uint32_t op = insn[i];
        if ((op & 0xFFC00000u) != 0xF9400000u) break;   /* ldr Xt,[Xn,#imm] */
        uint32_t rt = op & 0x1Fu;              /* destination register */
        uint32_t rn = (op >> 5) & 0x1Fu;       /* base register        */
        uint32_t imm = ((op >> 10) & 0xFFFu) * 8u;
        if (s_off < 0 && rn == 0 && rt < 31) {
            s_off = (int)imm;
            reg = (int)rt;
        } else if (s_off >= 0 && (int)rn == reg && rt < 31) {
            w_off = (int)imm;
            break;
        } else {
            break;
        }
    }

    if (s_off >= 0) {
        g_tramp_stream_off = s_off;
        g_tramp_write_off = w_off;
    }
    hook_log(ANDROID_LOG_INFO, "TRAMPOLINE insns=%08x %08x %08x stream_off=%d write_off=%d",
             insn[0], insn[1], insn[2], s_off, w_off);
}

/* Locates and reads the stream parameters. The offset is known from the
 * decoded trampoline (or the confirmed 0x60), so there is no more object scan:
 * a failed read just returns 0 and the caller dumps the object once. */
static int locate_stream(void *layer, int *off_io, uint32_t *sr, uint32_t *fmt,
                         uint32_t *ch, uint32_t *frame_size, const char **why)
{
    if (read_stream_params(layer, sr, fmt, ch, frame_size, why)) {
        *off_io = g_tramp_stream_off >= 0 ? g_tramp_stream_off : LAYER_STREAM_OFFSET;
        return 1;
    }
    return 0;
}

static void dump_stream_once(void *layer, const char *why)
{
    uintptr_t lb = (uintptr_t)layer & 0x00ffffffffffffffULL;
    int off = g_tramp_stream_off >= 0 ? g_tramp_stream_off : LAYER_STREAM_OFFSET;
    uint64_t stream_raw = 0;
    if (!safe_read((char *)lb + off, &stream_raw, sizeof(stream_raw))) {
        hook_log(ANDROID_LOG_WARN, "STREAM_DUMP off=%#x why=%s (layer read failed)",
                 off, why);
        return;
    }
    uintptr_t stream = stream_raw & 0x00ffffffffffffffULL;
    char words[512];
    int wn = 0;
    words[0] = 0;
    for (int i = 0; i < 16 && wn < (int)sizeof(words) - 24; i++) {
        uint64_t v = 0;
        if (!safe_read((char *)stream + i * 8, &v, sizeof(v))) v = 0;
        wn += snprintf(words + wn, sizeof(words) - wn, " %llx", (unsigned long long)v);
    }
    hook_log(ANDROID_LOG_WARN, "STREAM_DUMP stream=%llx off=%#x why=%s words:%s",
             (unsigned long long)stream, off, why, words);
}

static int format_status_locked(layer_slot_t *s, char *buf, size_t cap)
{
    uint64_t calls = s ? s->buffers : 0;
    uint64_t frames = s ? s->frames_total : 0;
    return snprintf(buf, cap,
                     "hook=1 installed=1 mode=layer_write layers=%d streams=%d "
                     "buffers=%llu frames=%llu sample_rate=%u format=%u channels=%u "
                     "preset=%d bypass=%lu raws=%d raw_gr=%.2f\n",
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

/* Run a float-chunk through the QQ SuperSound3 engine, converting from/to
 * the stream's native format. s->qq is qqfx_t*, always stereo. */
static void process_qq_fmt(layer_slot_t *s, uint8_t *p, size_t frames)
{
    float tmp[512 * 2];
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 512) n = 512;
        size_t ns = n * 2;
        if (s->format == 5) {
            memcpy(tmp, ((float *)p) + done * 2, ns * sizeof(float));
        } else if (s->format == 1) {
            const int16_t *q = (const int16_t *)p;
            for (size_t i = 0; i < ns; i++) tmp[i] = (float)q[done * 2 + i] * (1.0f / 32768.0f);
        } else {
            const int32_t *q = (const int32_t *)p;
            for (size_t i = 0; i < ns; i++) tmp[i] = (float)((double)q[done * 2 + i] * (1.0 / 2147483648.0));
        }
        qqfx_process((qqfx_t *)s->qq, tmp, (int)n);
        if (s->format == 5) {
            memcpy(((float *)p) + done * 2, tmp, ns * sizeof(float));
        } else if (s->format == 1) {
            int16_t *q = (int16_t *)p;
            for (size_t i = 0; i < ns; i++) {
                float v = tmp[i] * 32768.0f;
                if (v > 32767.0f) v = 32767.0f;
                if (v < -32768.0f) v = -32768.0f;
                q[done * 2 + i] = (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
            }
        } else {
            int32_t *q = (int32_t *)p;
            for (size_t i = 0; i < ns; i++) {
                double v = (double)tmp[i] * 2147483648.0;
                if (v > 2147483647.0) v = 2147483647.0;
                if (v < -2147483648.0) v = -2147483648.0;
                q[done * 2 + i] = (int32_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
            }
        }
        done += n;
    }
}

/* Run a float-chunk through the optional RawS overlay, converting from/to
 * the stream's native format (same conversion convention as QQ engine). */
static void process_raws_fmt(layer_slot_t *s, uint8_t *p, size_t frames)
{
    float tmp[512 * 2];
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 512) n = 512;
        size_t ns = n * 2;
        if (s->format == 5) {
            memcpy(tmp, ((float *)p) + done * 2, ns * sizeof(float));
        } else if (s->format == 1) {
            const int16_t *q = (const int16_t *)p;
            for (size_t i = 0; i < ns; i++) tmp[i] = (float)q[done * 2 + i] * (1.0f / 32768.0f);
        } else {
            const int32_t *q = (const int32_t *)p;
            for (size_t i = 0; i < ns; i++) tmp[i] = (float)((double)q[done * 2 + i] * (1.0 / 2147483648.0));
        }
        raws_overlay_process((raws_overlay_t *)s->raws, tmp, (int)n);
        if (s->format == 5) {
            memcpy(((float *)p) + done * 2, tmp, ns * sizeof(float));
        } else if (s->format == 1) {
            int16_t *q = (int16_t *)p;
            for (size_t i = 0; i < ns; i++) {
                float v = tmp[i] * 32768.0f;
                if (v > 32767.0f) v = 32767.0f;
                if (v < -32768.0f) v = -32768.0f;
                q[done * 2 + i] = (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
            }
        } else {
            int32_t *q = (int32_t *)p;
            for (size_t i = 0; i < ns; i++) {
                double v = (double)tmp[i] * 2147483648.0;
                if (v > 2147483647.0) v = 2147483647.0;
                if (v < -2147483648.0) v = -2147483648.0;
                q[done * 2 + i] = (int32_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
            }
        }
        done += n;
    }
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

/* ------------------------------------------------------------------ */
/* MTKAdapterStreamOutLayer::write hook                                */
/* ------------------------------------------------------------------ */

/* AIDL core HAL hands every buffer to StreamOutWorkerLogic, which calls the
 * IStreamOut vtable entry `transfer(const void*, size_t)` -> status_t.  That
 * slot is relocated at vtable+0x28 (0x1c6268 in the user's core-impl lib) and
 * its body is a plain trampoline into the legacy stream write at
 * [stream+0x80].  `MTKAdapterStreamOutLayer::write` itself has no callers and
 * no vtable slot in this build, so `transfer` is the one to patch. */

/* RMS/peak of a PCM buffer, normalized to 0..1, used only for one-line
 * diagnostic proof that the DSP really changed the samples. */
static void pcm_stat(const void *buf, size_t frames, uint32_t fmt,
                     double *peak, double *rms)
{
    size_t n = frames * 2;
    double s = 0.0, pk = 0.0;
    if (!buf || n == 0) { *peak = 0; *rms = 0; return; }
    if (fmt == 5) {
        const float *p = (const float *)buf;
        for (size_t i = 0; i < n; i++) {
            double v = p[i]; if (v < 0) v = -v;
            s += v * v; if (v > pk) pk = v;
        }
    } else if (fmt == 1) {
        const int16_t *p = (const int16_t *)buf;
        for (size_t i = 0; i < n; i++) {
            double v = (double)p[i] * (1.0 / 32768.0); if (v < 0) v = -v;
            s += v * v; if (v > pk) pk = v;
        }
    } else {
        const int32_t *p = (const int32_t *)buf;
        for (size_t i = 0; i < n; i++) {
            double v = (double)p[i] * (1.0 / 2147483648.0); if (v < 0) v = -v;
            s += v * v; if (v > pk) pk = v;
        }
    }
    *peak = pk;
    *rms = sqrt(s / (double)n);
}

static int32_t hook_layer_write(void *layer, const void *buf, size_t bytes)
{
    if (!g_orig_layer_write) return -1;
    if (!buf || bytes == 0) return g_orig_layer_write(layer, buf, bytes);

    /* Realtime path: preset/bypass/raws snapshots are refreshed by the
     * background poller; no file I/O happens on the audio thread. */
    if (atomic_load_explicit(&g_bypass, memory_order_relaxed)) {
        atomic_fetch_add_explicit(&g_bypass_calls, 1UL, memory_order_relaxed);
        return g_orig_layer_write(layer, buf, bytes);
    }

    const void *out_buf = buf;

    lock_acquire();

    layer_slot_t *s = NULL;
    for (int i = 0; i < g_layer_count; i++) {
        if (g_layers[i].layer == layer) { s = &g_layers[i]; break; }
    }
    if (!s && g_layer_count < MAX_LAYERS) {
        s = &g_layers[g_layer_count];
        memset(s, 0, sizeof(*s));
        s->layer = layer;
        s->fx_preset = -1;
        s->stream_off = -1;
        g_layer_count++;
    }

    if (s) {
        if (!s->hdr_ok && (s->buffers < 4 || (s->buffers & 15u) == 0)) {
            uint32_t sr = 0, fmt = 0, ch = 0, fsz = 0;
            const char *why = "";
            if (locate_stream(layer, &s->stream_off, &sr, &fmt, &ch, &fsz, &why)) {
                s->sample_rate = sr;
                s->format = fmt;
                s->channels = ch;
                s->frame_size = fsz;
                s->hdr_ok = 1;
                if (!s->fx) s->fx = myfx_create(sr, atomic_load(&g_preset));
                if (!s->raws) s->raws = raws_overlay_create(sr);
                hook_log_defer(ANDROID_LOG_INFO,
                         "LAYER_READY layer=%p stream_off=%#x sr=%u fmt=%u ch=%u frame=%u fx=%s raws=%s",
                         layer, s->stream_off, sr, fmt, ch, fsz,
                         s->fx ? "ok" : "null", s->raws ? "ok" : "null");
            } else if (s->buffers == 16) {
                /* one-shot dump of the stream object: a single diag line is
                 * enough to pin the real layout if the getters still fail */
                dump_stream_once(layer, why);
            } else if ((s->buffers & 255u) == 0) {
                hook_log_defer(ANDROID_LOG_WARN,
                         "LAYER_HDR_WAIT layer=%p call=%llu bytes=%zu why=%s",
                         layer, (unsigned long long)s->buffers, bytes, why);
            }
        }

        /* Some tracks make the HAL layer reconfigure its output stream
         * (rate/format switch). Re-check the stream header periodically so
         * a stale format/frame_size can never turn the next song into
         * mis-scaled noise. */
        if (s->hdr_ok && (s->buffers & 255u) == 255u) {
            uint32_t sr2 = 0, fmt2 = 0, ch2 = 0, fsz2 = 0;
            const char *why2 = "";
            if (locate_stream(layer, &s->stream_off, &sr2, &fmt2, &ch2, &fsz2, &why2)) {
                if (sr2 != s->sample_rate || fmt2 != s->format ||
                    ch2 != s->channels || fsz2 != s->frame_size) {
                    hook_log_defer(ANDROID_LOG_WARN,
                             "STREAM_RECONFIG layer=%p sr=%u->%u fmt=%u->%u ch=%u->%u fsz=%u->%u",
                             layer, s->sample_rate, sr2, s->format, fmt2,
                             s->channels, ch2, s->frame_size, fsz2);
                    s->sample_rate = sr2;
                    s->format = fmt2;
                    s->channels = ch2;
                    s->frame_size = fsz2;
                    if (s->fx) { myfx_destroy(s->fx); s->fx = NULL; }
                    s->fx = myfx_create(sr2, atomic_load(&g_preset));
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
                    s->raws = raws_overlay_create(sr2);
                    s->raws_text[0] = 0;
                    s->raws_gen = 0;
                    s->raws_on = 0;
                    s->raws_gr = 0.0f;
                }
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
                hook_log_defer(ANDROID_LOG_INFO, "PRESET_SWITCH -> %d (layer=%p)", p, layer);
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
                    if (do_stat) pcm_stat(buf, frames, s->format, &in_pk, &in_rms);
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
                            pcm_stat(scratch, frames, s->format, &out_pk, &out_rms);
                            hook_log_defer(ANDROID_LOG_INFO,
                                     "QQ_STAT call=%llu frames=%zu in_pk=%.4f out_pk=%.4f "
                                     "in_rms=%.4f out_rms=%.4f token=%s",
                                     (unsigned long long)s->buffers, frames,
                                     in_pk, out_pk, in_rms, out_rms, s->qq_token);
                        }
                    } else if (p != PRESET_QQ) {
                        memcpy(scratch, buf, bytes);
                        if (s->format == 5) {
                            myfx_process(s->fx, (float *)scratch, frames);
                        } else if (s->format == 1) {
                            process_s16(s->fx, (int16_t *)scratch, frames);
                        } else {
                            process_s32(s->fx, (int32_t *)scratch, frames);
                        }
                        out_buf = scratch;
                        base_out = 1;
                        s->frames_total += frames;
                        if (do_stat) {
                            pcm_stat(scratch, frames, s->format, &out_pk, &out_rms);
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

        /* Optional RawS overlay: runs after the base preset (or standalone
         * when the base preset is 原声/off). Disabled means the base path
         * above remains byte-for-byte unchanged. */
        if (raw_on && s->raws && s->hdr_ok && s->channels == 2) {
            size_t frames = s->frame_size ? (bytes / s->frame_size) : 0;
            if (frames > 0) {
                size_t need = frames * (s->frame_size > 8 ? s->frame_size : 8);
                if (need < bytes) need = bytes;
                uint8_t *scratch = ensure_scratch_locked(s, need);
                if (scratch) {
                    int do_stat = (s->buffers == 1 || (s->buffers & 255u) == 0);
                    double in_pk = 0, in_rms = 0, out_pk = 0, out_rms = 0;
                    if (do_stat) pcm_stat(buf, frames, s->format, &in_pk, &in_rms);
                    if (out_buf != scratch) {
                        memcpy(scratch, buf, bytes);
                        out_buf = scratch;
                    }
                    process_raws_fmt(s, scratch, frames);
                    s->raws_gr = raws_overlay_gain_reduction_db((raws_overlay_t *)s->raws);
                    if (!base_out) s->frames_total += frames;
                    if (do_stat) {
                        pcm_stat(scratch, frames, s->format, &out_pk, &out_rms);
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
                     layer, bytes, out_buf != buf ? 1 : 0,
                     s->sample_rate, s->format, s->channels, p, raw_on);
        }
    }

    lock_release();

    return g_orig_layer_write(layer, out_buf, bytes);
}

/* ------------------------------------------------------------------ */
/* vtable slot patching inside android.hardware.audio.core-impl-*.so   */
/* ------------------------------------------------------------------ */

static char g_core_lib_name[512] = {0};

typedef struct {
    void  *orig;
    void  *replacement;
    int    patched;
} patch_req_t;

static int patch_vtable_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    patch_req_t *req = (patch_req_t *)data;
    if (!info->dlpi_name || !info->dlpi_name[0]) return 0;
    if (g_core_lib_name[0]) {
        const char *want = strrchr(g_core_lib_name, '/');
        want = want ? want + 1 : g_core_lib_name;
        const char *got = strrchr(info->dlpi_name, '/');
        got = got ? got + 1 : info->dlpi_name;
        if (strcmp(want, got) != 0) return 0;
    } else if (!strstr(info->dlpi_name, "audio.core-impl")) {
        return 0;
    }

    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;

    /* The vtable slot lives in a RELRO page: the linker makes it read-only
     * after relocations.  Restore PROT_READ after patching instead of leaving
     * the page writable for the rest of the process lifetime. */
    uintptr_t relro_start = 0, relro_end = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_GNU_RELRO) continue;
        relro_start = (uintptr_t)info->dlpi_addr + ph->p_vaddr;
        relro_end = relro_start + ph->p_memsz;
        break;
    }
    uintptr_t relro_pg_start = relro_start & ~(uintptr_t)(page - 1);
    uintptr_t relro_pg_end = (relro_end + (uintptr_t)page - 1) & ~(uintptr_t)(page - 1);

    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        if (!(ph->p_flags & PF_W)) continue;

        uintptr_t start = (uintptr_t)info->dlpi_addr + ph->p_vaddr;
        uintptr_t end = start + ph->p_memsz;
        uintptr_t cur = (start + 7) & ~(uintptr_t)7;
        for (; cur + 8 <= end; cur += 8) {
            if (*(uintptr_t *)cur != (uintptr_t)req->orig) continue;

            uintptr_t pg = cur & ~(uintptr_t)(page - 1);
            if (mprotect((void *)pg, (size_t)page, PROT_READ | PROT_WRITE) != 0) {
                hook_log(ANDROID_LOG_ERROR, "mprotect(%p) failed errno=%d", (void *)pg, errno);
                continue;
            }
            *(uintptr_t *)cur = (uintptr_t)req->replacement;
            __builtin___clear_cache((char *)cur, (char *)cur + 8);
            req->patched++;
            if (relro_pg_end > relro_pg_start &&
                pg >= relro_pg_start && pg < relro_pg_end) {
                if (mprotect((void *)pg, (size_t)page, PROT_READ) != 0) {
                    hook_log(ANDROID_LOG_WARN,
                             "mprotect restore(%p) failed errno=%d", (void *)pg, errno);
                }
            }
            hook_log(ANDROID_LOG_INFO, "VTABLE_PATCH slot=%p orig=%p -> hook=%p",
                     (void *)cur, req->orig, req->replacement);
        }
    }
    return 0;
}

static int patch_vtable_pointer(void *orig, void *replacement)
{
    patch_req_t req = { .orig = orig, .replacement = replacement, .patched = 0 };
    dl_iterate_phdr(patch_vtable_cb, &req);
    return req.patched;
}

/* ------------------------------------------------------------------ */
/* installation                                                        */
/* ------------------------------------------------------------------ */

static int find_core_lib_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size; (void)data;
    if (!info->dlpi_name || !info->dlpi_name[0]) return 0;
    if (strstr(info->dlpi_name, "audio.core-impl") &&
        (strstr(info->dlpi_name, "mediatek") || strstr(info->dlpi_name, "mtk"))) {
        snprintf(g_core_lib_name, sizeof(g_core_lib_name), "%s", info->dlpi_name);
        return 1;
    }
    if (!g_core_lib_name[0] && strstr(info->dlpi_name, "audio.core-impl")) {
        snprintf(g_core_lib_name, sizeof(g_core_lib_name), "%s", info->dlpi_name);
    }
    return 0;
}

static void *open_loaded_lib(void)
{
    dl_iterate_phdr(find_core_lib_cb, NULL);
    if (!g_core_lib_name[0]) {
        static const char *libs[] = {
            "android.hardware.audio.core-impl-mediatek.so",
            "android.hardware.audio.core-impl-mtk.so",
            "android.hardware.audio.core-impl.so",
            NULL
        };
        for (int i = 0; libs[i]; i++) {
            void *h = dlopen(libs[i], RTLD_NOW | RTLD_NOLOAD);
            if (h) {
                snprintf(g_core_lib_name, sizeof(g_core_lib_name), "%s", libs[i]);
                return h;
            }
        }
        return NULL;
    }
    void *h = dlopen(g_core_lib_name, RTLD_NOW | RTLD_NOLOAD);
    if (!h) {
        const char *base = strrchr(g_core_lib_name, '/');
        if (base) h = dlopen(base + 1, RTLD_NOW | RTLD_NOLOAD);
    }
    return h;
}

static const char *kWriteSym =
    "_ZN4aidl7android8hardware5audio4core24MTKAdapterStreamOutLayer8transferEPvm";

static int install_hook_once(void)
{
    static atomic_int installed_started = 0;
    if (atomic_exchange(&installed_started, 1) != 0) return 0;

    char qqtok[24];
    int p = preset_from_file(qqtok, sizeof(qqtok));
    if (p == PRESET_QQ && qqtok[0]) {
        strncpy(g_qq_token, qqtok, sizeof(g_qq_token) - 1);
        g_qq_token[sizeof(g_qq_token) - 1] = 0;
    }
    hook_log(ANDROID_LOG_INFO, "LIB_LOADED pid=%d preset_file=%d qq=%s core_lib=%s",
             (int)getpid(), p, g_qq_token[0] ? g_qq_token : "-",
             g_core_lib_name[0] ? g_core_lib_name : "(unknown)");
    if (p < 0) p = 3;
    atomic_store(&g_preset, p);

    void *h = open_loaded_lib();
    if (!h) {
        hook_log(ANDROID_LOG_ERROR,
                 "core-impl mediatek HAL library is NOT loaded in this process");
        return -1;
    }

    void *orig = dlsym(h, kWriteSym);
    if (!orig) orig = dlsym(RTLD_DEFAULT, kWriteSym);
    if (!orig) {
        hook_log(ANDROID_LOG_ERROR, "symbol NOT FOUND: %s", kWriteSym);
        return -1;
    }

    g_orig_layer_write = (layer_write_fn)orig;
    decode_trampoline();
    int n = patch_vtable_pointer(orig, (void *)&hook_layer_write);
    hook_log(ANDROID_LOG_INFO, "symbol transfer @%p -> patched %d slot(s)", orig, n);

    if (n > 0) {
        hook_log(ANDROID_LOG_INFO, "HOOK_INSTALLED mode=layer_write slots=%d preset=%d", n, p);
        write_status_snapshot();
        return 0;
    }

    hook_log(ANDROID_LOG_ERROR, "HOOK_INSTALL_FAILED: write vtable slot not patched");
    return -1;
}

__attribute__((constructor))
static void oxyfx_hal_hook_ctor(void)
{
    if (install_hook_once() == 0) oxyfx_cfg_start();
}
