/* Bink diagnostics: logging wrappers around the recompiled binkw32 exports.
 *
 * The game's videos (intro movies, the title screen's background) are Bink
 * files, and when they misbehave the port log used to say nothing at all:
 * the imports are bound straight to the lifted binkw32 code, which never
 * logs. The first phone run showed a green title screen (a video surface
 * whose YUV planes were never filled) and intro text without video, with no
 * way to tell whether BinkOpen failed, whether the movie file was missing,
 * or whether the decoder produced nothing.
 *
 * After the modules are mapped, binkdiag_install() re-points every binkw32
 * export at a wrapper that logs the call (rate-limited for the per-frame
 * ones) and then invokes the lifted original with rt_invoke(). The next
 * import pass binds the game's binkw32 imports to the wrappers (see
 * rt_register_data's override-in-place in runtime/shims.c).
 *
 * Bink is (c) RAD Game Tools; this file only logs calls into the user's own
 * recompiled copy and contains none of it.
 */
#include "rt.h"
#include <string.h>
#include <strings.h>

/* Per-frame functions (Wait/DoFrame/NextFrame/ShouldSkip) are called once or
 * twice per presented video frame: log the first 5, then every 600th call. */
#define PERFRAME_FIRST 5
static int bink_log_gate(uint32_t *n) {
    uint32_t k = (*n)++;
    return k < PERFRAME_FIRST || k % 600 == 0;
}

/* One wrapper per entry point. It snapshots the stdcall args, calls the
 * lifted original through rt_invoke, logs, and returns.
 *
 * The argument description is a formatter, not an extra printf argument list.
 * A list expands into several arguments, and the "%s" below would then take
 * its *format string* as the value and leave the real result and call count
 * unconsumed -- the first version of this file did that and printed the raw
 * pointers in place of the result. */
#define BINK_WRAPPER(cname, nargs, rare, args_fmt)                             \
    static struct { uint32_t real; uint32_t calls; } g_bk_##cname;             \
    static void shim_bk_##cname(CPU *c) {                                      \
        uint32_t a[nargs ? nargs : 1];                                         \
        for (int i = 0; i < nargs; i++) a[i] = ARG(i);                         \
        if (g_bk_##cname.real && g_bk_##cname.real < GUEST_THUNK_BASE) {       \
            uint32_t r = rt_invoke(c, g_bk_##cname.real, nargs, a);            \
            if (rare || bink_log_gate(&g_bk_##cname.calls)) {                  \
                char abuf[192];                                                \
                args_fmt(abuf, sizeof abuf);                                   \
                LOG("bink: " #cname "(%s) -> %08x (call %u)", abuf, r,         \
                    g_bk_##cname.calls);                                       \
            }                                                                  \
            RET(r, nargs);                                                     \
        }                                                                      \
        LOG("bink: " #cname " has no lifted original; failing");               \
        RET(0, nargs);                                                         \
    }

/* arg formatters (GSTR on a guest pointer is safe: whole sections are copied
 * into guest memory and NUL-padded) */
#define A0_NAME(buf, cap) snprintf(buf, cap, "name=\"%s\" flags=%x",           \
                 GSTR(a[0]) ? GSTR(a[0]) : "?", a[1])
#define A1_PTR(buf, cap)  snprintf(buf, cap, "p=%08x", a[0])
#define A2_PTRS(buf, cap) snprintf(buf, cap, "p=%08x, %08x", a[0], a[1])
#define A3_PTRS(buf, cap) snprintf(buf, cap, "p=%08x, %08x, %08x", a[0], a[1], a[2])
#define A_NONE(buf, cap)  snprintf(buf, cap, "%s", "")
/* The BINK struct starts Width, Height, FrameCount (bink_test reads them
 * there); log them so a dead decoder (all zeros) is visible in the log. */
#define A_BINK(buf, cap)  snprintf(buf, cap, "bink=%08x [w=%u h=%u frames=%u]", \
                 a[0], a[0] >= 0x10000 ? M32(a[0]) : 0u,                       \
                 a[0] >= 0x10000 ? M32(a[0] + 4) : 0u,                         \
                 a[0] >= 0x10000 ? M32(a[0] + 8) : 0u)

/* The 16 binkw32 entry points Dunia.dll imports (from the first phone log).
 * The @N suffixes are the stdcall arg byte counts, matching nargs. */
BINK_WRAPPER(BinkSetSoundSystem,        2, 1, A2_PTRS)
BINK_WRAPPER(BinkShouldSkip,            1, 0, A1_PTR)
BINK_WRAPPER(BinkSetMemory,             2, 1, A2_PTRS)
BINK_WRAPPER(BinkPause,                 2, 1, A2_PTRS)
BINK_WRAPPER(BinkNextFrame,             1, 0, A_BINK)
BINK_WRAPPER(BinkGoto,                  3, 1, A3_PTRS)
BINK_WRAPPER(BinkClose,                 1, 1, A1_PTR)
BINK_WRAPPER(BinkGetFrameBuffersInfo,   2, 1, A2_PTRS)
BINK_WRAPPER(BinkOpen,                  2, 1, A0_NAME)
BINK_WRAPPER(BinkLogoAddress,           0, 1, A_NONE)
BINK_WRAPPER(BinkOpenDirectSound,       1, 1, A1_PTR)
BINK_WRAPPER(BinkWait,                  1, 0, A_BINK)
BINK_WRAPPER(BinkSetVolume,             3, 1, A3_PTRS)
BINK_WRAPPER(BinkSetSoundOnOff,         2, 1, A2_PTRS)

/* --- Bink frame buffers -------------------------------------------------
 *
 * Dunia does not use BinkCopyToBuffer: it asks BinkGetFrameBuffersInfo for
 * the plane geometry, allocates the planes itself and hands them over with
 * BinkRegisterFrameBuffers. Bink then decodes straight into that memory and
 * the engine uploads the planes to A8 textures that a YUV pixel shader
 * samples.
 *
 * A flat green rectangle is what that shader produces from an all-zero YUV
 * triple, so either Bink never wrote the planes or the upload to the
 * textures never happened -- and the log cannot tell those apart today.
 * Dump the BINKFRAMEBUFFERS block and sample every word in it that looks
 * like a pointer: after BinkRegisterFrameBuffers the planes are still blank,
 * after BinkDoFrame they must not be. One run then says which side is at
 * fault.
 *
 * Guest memory is one 4 GB reservation, so any guest pointer below 4 GB is
 * safe to read (untouched pages read as zero), and the 24-word dump also
 * shows the layout if this Bink build orders the fields differently. */
static uint32_t g_bk_fb;

static void bink_probe_fb(const char *why) {
    uint32_t w[24];
    if (!g_bk_fb) return;
    for (int i = 0; i < 24; i++) w[i] = M32(g_bk_fb + (uint32_t)i * 4);
    LOG("bink: fb(%s) %08x +00: %08x %08x %08x %08x %08x %08x %08x %08x", why,
        g_bk_fb, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    LOG("bink: fb %08x +20: %08x %08x %08x %08x %08x %08x %08x %08x",
        g_bk_fb, w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15]);
    LOG("bink: fb %08x +40: %08x %08x %08x %08x %08x %08x %08x %08x",
        g_bk_fb, w[16], w[17], w[18], w[19], w[20], w[21], w[22], w[23]);
    for (int i = 0; i < 24; i++) {
        uint32_t p = w[i];
        if (p < 0x10000) continue;              /* a size or pitch, not a pointer */
        uint32_t nz = 0, sum = 0;
        for (uint32_t k = 0; k < 4096; k++) {
            uint8_t v = M8(p + k);
            if (v) nz++;
            sum += v;
        }
        LOG("bink:   +%02x = %08x: nonzero %u/4096 sum %u", i * 4, p, nz, sum);
    }
}

/* The engine copies Bink's decoded planes into its display textures itself
 * (the unlock census in the D3D9 bridge shows the display shadow already
 * holding the full frame before any help), so no cross-set copy is done
 * here. Filling the *other* plane set from the current one used to look
 * attractive -- Bink only decodes into the set whose index is CurrentFrame --
 * but each set is a rotating buffer whose content must survive to serve as
 * the reference for its own next decode; overwriting it with the newest
 * frame desynchronised every following inter frame and showed up as green
 * blocks and torn colour. The plane locks are persisted instead (see the
 * D3D9 bridge), which gives both sets the Windows behaviour they were
 * built for: a stable buffer that keeps the previous frame's content. */

/* 16x8 luma plus 8x4 chroma thumbnail of the decoded frame, averaged. A flat
 * green screen, a black band on one edge, a wrong value range (0..255 versus
 * 16..235) and swapped chroma all look different here, and the numbers travel
 * in the log -- no screenshot needed to see what the video really contains. */
static void bink_thumb(void) {
    uint32_t fb = g_bk_fb;
    if (!fb) return;
    uint32_t cur = M32(fb + 0x14);
    if (cur > 1) return;
    char out[512];
    int o = 0;
    for (int p = 0; p < 3; p++) {
        uint32_t src   = M32(fb + 0x18 + 12 * (cur * 4 + (uint32_t)p) + 4);
        uint32_t pitch = M32(fb + 0x18 + 12 * (cur * 4 + (uint32_t)p) + 8);
        uint32_t w     = (p == 0) ? M32(fb + 0x04) : M32(fb + 0x0C);
        uint32_t h     = (p == 0) ? M32(fb + 0x08) : M32(fb + 0x10);
        int cw = (p == 0) ? 16 : 8, ch = (p == 0) ? 8 : 4;
        if (!src || !pitch || !w || !h) continue;
        out[o++] = (p == 0) ? 'Y' : (p == 1 ? 'U' : 'V');
        out[o++] = ':';
        for (int j = 0; j < ch; j++)
            for (int i = 0; i < cw; i++) {
                uint32_t x0 = (uint32_t)i * w / (uint32_t)cw;
                uint32_t x1 = (uint32_t)(i + 1) * w / (uint32_t)cw;
                uint32_t y0 = (uint32_t)j * h / (uint32_t)ch;
                uint32_t y1 = (uint32_t)(j + 1) * h / (uint32_t)ch;
                uint32_t sum = 0, n = 0;
                for (uint32_t y = y0; y < y1; y += 4)
                    for (uint32_t x = x0; x < x1; x += 4) { sum += M8(src + y * pitch + x); n++; }
                unsigned v = n ? sum / n : 0;
                out[o++] = "0123456789abcdef"[v >> 4];
                out[o++] = "0123456789abcdef"[v & 15];
            }
        out[o++] = ' ';
    }
    out[o] = 0;
    LOG("bink: thumb %s", out);
}

static struct { uint32_t real; uint32_t calls; } g_bk_BinkRegisterFrameBuffers;
static struct { uint32_t real; uint32_t calls; } g_bk_BinkDoFrame;

/* One green flash per video start: the engine uploads the plane set it is
 * about to display before Bink has ever decoded into it, and an all-zero YUV
 * triple is flat green in the engine's YUV shader. Fill a virgin plane set
 * with its neutral colour (Y = 16 legal black, U = V = 128 grey) so the
 * pre-decode upload shows black, like the video fade-in on Windows. The
 * pointers only materialise at the first BinkDoFrame (the registered block
 * still reads zero there), so the fill runs from the DoFrame wrapper: for the
 * set that was NOT just decoded, if its planes are still all-zero, paint them
 * once. Bink overwrites every block of the set when its keyframe lands there,
 * and the neutral values are closer to real content than zeros for any delta
 * that does read the set, so this cannot break the reference chain. */
static void bink_fill_virgin_set(uint32_t fb, uint32_t decoded) {
    uint32_t yw = M32(fb + 0x04), yh = M32(fb + 0x08);
    uint32_t cw = M32(fb + 0x0c), ch = M32(fb + 0x10);
    if (!yw || !yh || !cw || !ch) return;
    static uint32_t filled_fb;
    static uint32_t filled_mask;
    if (filled_fb != fb) { filled_fb = fb; filled_mask = 0; }
    for (uint32_t set = 0; set < 2; set++) {
        uint32_t bit = 1u << set;
        if (filled_mask & bit) continue;
        uint32_t virgin = 1;
        for (uint32_t p = 0; p < 3 && virgin; p++) {
            uint32_t src = M32(fb + 0x18 + 12 * (set * 4 + p) + 4);
            if (!src) continue;
            for (uint32_t k = 0; k < 2048; k++)
                if (M8(src + k)) { virgin = 0; break; }
        }
        if (!virgin) { filled_mask |= bit; continue; }
        for (uint32_t p = 0; p < 3; p++) {
            uint32_t src   = M32(fb + 0x18 + 12 * (set * 4 + p) + 4);
            uint32_t pitch = M32(fb + 0x18 + 12 * (set * 4 + p) + 8);
            if (!src || !pitch) continue;
            memset((void *)(uintptr_t)(MEM + src), p ? 0x80 : 0x10,
                   (size_t)pitch * (p ? ch : yh));
        }
        filled_mask |= bit;
        LOG("bink: virgin plane set %u pre-filled neutral (decoded set %u)", set, decoded);
    }
    (void)decoded;
}

static void shim_bk_BinkRegisterFrameBuffers(CPU *c) {
    uint32_t a[2] = { ARG(0), ARG(1) };
    g_bk_fb = a[1];
    if (!g_bk_BinkRegisterFrameBuffers.real) { RET(0, 2); }
    uint32_t r = rt_invoke(c, g_bk_BinkRegisterFrameBuffers.real, 2, a);
    LOG("bink: BinkRegisterFrameBuffers(p=%08x, fb=%08x) -> %08x", a[0], a[1], r);
    bink_probe_fb("registered");
    RET(r, 2);
}

static void shim_bk_BinkDoFrame(CPU *c) {
    static uint32_t probes;
    uint32_t a[1] = { ARG(0) };
    if (!g_bk_BinkDoFrame.real) { RET(0, 1); }
    uint32_t r = rt_invoke(c, g_bk_BinkDoFrame.real, 1, a);
    if (bink_log_gate(&g_bk_BinkDoFrame.calls)) {
        char abuf[192];
        A_BINK(abuf, sizeof abuf);
        LOG("bink: BinkDoFrame(%s) -> %08x (call %u)", abuf, r,
            g_bk_BinkDoFrame.calls);
    }
    if (probes < 3) { probes++; bink_probe_fb("decoded"); }
    if (!r && g_bk_fb) {
        static uint32_t frames;
        if ((frames++ % 30) == 0) bink_thumb();
        uint32_t cur = M32(g_bk_fb + 0x14);
        if (cur <= 1) bink_fill_virgin_set(g_bk_fb, cur);
    }
    RET(r, 1);
}

/* The texture bridge asks this to tell whether the buffer it is about to
 * unlock is one of the planes Bink was handed for the current frame. */
uint32_t binkdiag_fb(void) { return g_bk_fb; }

/* Number of non-title movies currently open. press_start.bik is the looping
 * front-end background, not a cutscene; counting it as one would hide menu
 * controls and make taps such as Apply go to the wrong context. */
static int g_bk_open;
void binkdiag_video_open(void) { if (g_bk_open < 1000) g_bk_open++; }
void binkdiag_video_close(void) { if (g_bk_open > 0) g_bk_open--; }
int binkdiag_video_active(void) { return g_bk_open; }

/* Optional launcher setting: skip opening Bink movies until the title loop.
 * The menu background is press_start.bik and must keep normal pacing. */
#define BK_TRACKED_MOVIES 16
static struct { uint32_t handle; int skip; int active; } g_bk_tracked[BK_TRACKED_MOVIES];
static int g_skip_opening;
static int g_opening_sequence = 1;

void binkdiag_set_skip_opening(int enabled) {
    g_skip_opening = enabled != 0;
    g_opening_sequence = 1;
    LOG("bink: automatic opening skip %s (until press_start.bik)",
        g_skip_opening ? "on" : "off");
}

static int is_title_loop_movie(const char *path) {
    if (!path || !*path) return 0;
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    return strcasecmp(base, "press_start.bik") == 0;
}

static int track_bink_open(uint32_t handle, const char *path) {
    if (!handle) return 0;
    int title = is_title_loop_movie(path);
    if (title) g_opening_sequence = 0;
    int skip = g_skip_opening && g_opening_sequence && !title;
    for (int i = 0; i < BK_TRACKED_MOVIES; i++) {
        if (!g_bk_tracked[i].handle || g_bk_tracked[i].handle == handle) {
            g_bk_tracked[i].handle = handle;
            g_bk_tracked[i].skip = skip;
            g_bk_tracked[i].active = !title;
            LOG("bink: opening-sequence policy %s for '%s'", skip ? "skip" : "play",
                path ? path : "(unknown)");
            return !title;
        }
    }
    LOG("bink: tracking table full; leaving '%s' at normal speed", path ? path : "(unknown)");
    return 0; /* no handle to match on close, so do not increment the HUD count */
}

static int bink_should_auto_skip(uint32_t handle) {
    for (int i = 0; i < BK_TRACKED_MOVIES; i++)
        if (g_bk_tracked[i].handle == handle) return g_bk_tracked[i].skip;
    return 0;
}

static int untrack_bink(uint32_t handle) {
    for (int i = 0; i < BK_TRACKED_MOVIES; i++)
        if (g_bk_tracked[i].handle == handle) {
            int active = g_bk_tracked[i].active;
            g_bk_tracked[i].handle = 0;
            g_bk_tracked[i].skip = 0;
            g_bk_tracked[i].active = 0;
            return active;
        }
    return 0;
}

/* Desktop debugging: LB_BINK_FF=1 fast-forwards every video. ShouldSkip
 * answers 1 (the game then calls BinkNextFrame instead of BinkDoFrame, so no
 * plane is decoded) and BinkWait answers 0 (the loop never paces itself), so
 * the timeline burns through at loop speed. The displayed video becomes a
 * still frame; only reaching the world faster matters here. */
static int bink_ff(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("LB_BINK_FF"); v = e && *e && *e != '0'; }
    return v;
}

static void shim_ff_BinkShouldSkip(CPU *c) {
    if (bink_ff() || bink_should_auto_skip(ARG(0))) { RET(1, 1); }
    shim_bk_BinkShouldSkip(c);
}

/* BinkOpen/BinkClose wrappers that also track how many movies are open, for
 * the touch HUD's cutscene context (see binkdiag_video_active). */
void binkdiag_video_open(void);
void binkdiag_video_close(void);
static void shim_v_BinkOpen(CPU *c) {
    char path[512] = {0};
    const char *guest_path = GSTR(ARG(0));
    if (guest_path) snprintf(path, sizeof path, "%s", guest_path);
    shim_bk_BinkOpen(c);                     /* sets c->r[0] to the handle */
    if (c->r[0]) {
        if (track_bink_open(c->r[0], path)) binkdiag_video_open();
    }
}
static void shim_v_BinkClose(CPU *c) {
    if (untrack_bink(ARG(0))) binkdiag_video_close();
    shim_bk_BinkClose(c);
}

static void shim_ff_BinkWait(CPU *c) {
    if (bink_ff() || bink_should_auto_skip(ARG(0))) {
        /* Yield instead of hot-spinning: the loop still burns through the
         * timeline at ~500 frames/s (far above any video rate), but the
         * loading screen's looping video stops starving the streamer. */
        struct timespec ts = {0, 2 * 1000 * 1000};
        nanosleep(&ts, NULL);
        RET(0, 1);
    }
    shim_bk_BinkWait(c);
}

static const struct { const char *name; ShimFn fn; } k_wrapped[] = {
    { "_BinkSetSoundSystem@8",       shim_bk_BinkSetSoundSystem },
    { "_BinkShouldSkip@4",           shim_ff_BinkShouldSkip },
    { "_BinkSetMemory@8",            shim_bk_BinkSetMemory },
    { "_BinkPause@8",                shim_bk_BinkPause },
    { "_BinkNextFrame@4",            shim_bk_BinkNextFrame },
    { "_BinkGoto@12",                shim_bk_BinkGoto },
    { "_BinkClose@4",                shim_v_BinkClose },
    { "_BinkRegisterFrameBuffers@8", shim_bk_BinkRegisterFrameBuffers },
    { "_BinkGetFrameBuffersInfo@8",  shim_bk_BinkGetFrameBuffersInfo },
    { "_BinkOpen@8",                 shim_v_BinkOpen },
    { "_BinkLogoAddress@0",          shim_bk_BinkLogoAddress },
    { "_BinkDoFrame@4",              shim_bk_BinkDoFrame },
    { "_BinkOpenDirectSound@4",      shim_bk_BinkOpenDirectSound },
    { "_BinkWait@4",                 shim_ff_BinkWait },
    { "_BinkSetVolume@12",           shim_bk_BinkSetVolume },
    { "_BinkSetSoundOnOff@8",        shim_bk_BinkSetSoundOnOff },
};

void binkdiag_install(void) {
    int wrapped = 0;
    for (unsigned i = 0; i < sizeof k_wrapped / sizeof k_wrapped[0]; i++) {
        uint32_t real = rt_import("binkw32.dll", k_wrapped[i].name);
        if (!real || real >= GUEST_THUNK_BASE) continue;  /* not lifted: leave the stub in place */
        /* remember the lifted original, then re-point the export at the wrapper */
        switch (i) {
        case 0:  g_bk_BinkSetSoundSystem.real = real; break;
        case 1:  g_bk_BinkShouldSkip.real = real; break;
        case 2:  g_bk_BinkSetMemory.real = real; break;
        case 3:  g_bk_BinkPause.real = real; break;
        case 4:  g_bk_BinkNextFrame.real = real; break;
        case 5:  g_bk_BinkGoto.real = real; break;
        case 6:  g_bk_BinkClose.real = real; break;
        case 7:  g_bk_BinkRegisterFrameBuffers.real = real; break;
        case 8:  g_bk_BinkGetFrameBuffersInfo.real = real; break;
        case 9:  g_bk_BinkOpen.real = real; break;
        case 10: g_bk_BinkLogoAddress.real = real; break;
        case 11: g_bk_BinkDoFrame.real = real; break;
        case 12: g_bk_BinkOpenDirectSound.real = real; break;
        case 13: g_bk_BinkWait.real = real; break;
        case 14: g_bk_BinkSetVolume.real = real; break;
        case 15: g_bk_BinkSetSoundOnOff.real = real; break;
        }
        {   char nm[96];
            snprintf(nm, sizeof nm, "binkw32!%s", k_wrapped[i].name);
            rt_register_data("binkw32.dll", k_wrapped[i].name, rt_thunk(k_wrapped[i].fn, strdup(nm)));
        }
        wrapped++;
    }
    LOG("bink: %d of %d entry points wrapped with logging", wrapped,
        (int)(sizeof k_wrapped / sizeof k_wrapped[0]));
}
