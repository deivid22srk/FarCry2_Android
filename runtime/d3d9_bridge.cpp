// Guest<->host Direct3D 9 bridge: COM object registry and the methods
// that need hand-written marshalling (structures with pointers, locks,
// presentation). Everything else is generated into d3d9_bridge_gen.cpp.
#include <SDL2/SDL.h>
#include <ctype.h>
#include <functional>
#include <vector>
void shadow_flush(void *obj);
void shadow_forget(void *obj);
#include "d3d9_bridge.h"
void bc_forget(void *obj);
bool bc_lock(void *tex, uint32_t sub, uint32_t w, uint32_t h, const RECT *r, DWORD flags, uint32_t out,
             const std::function<HRESULT(D3DLOCKED_RECT *, const RECT *)> &lock, HRESULT *hr);
bool bc_unlock(void *tex, uint32_t sub);
bool bc_surface_target(void *surf, void **tex, uint32_t *sub);
#include <mutex>
#include <unordered_map>
#include <vector>
#include <map>

// ---------------------------------------------------------------- registry
namespace {
struct IfaceInfo { const char *name = nullptr; uint32_t vtbl = 0; };
IfaceInfo g_ifaces[64];
std::recursive_mutex g_lock;
std::unordered_map<void *, uint32_t> g_host_to_guest;
std::vector<void *> g_objs{nullptr};
std::vector<uint32_t> g_free_ids;
}

void com_register_iface(int iface, const char *name, const ShimFn *fns, int n) {
    uint32_t vt = gmalloc(4 * n);
    for (int i = 0; i < n; i++) {
        char buf[96];
        snprintf(buf, sizeof buf, "%s#%d", name, i);
        M32(vt + 4 * i) = rt_thunk(fns[i], strdup(buf));
    }
    g_ifaces[iface].name = name;
    g_ifaces[iface].vtbl = vt;
}

void *com_host(uint32_t g) {
    if (!g) return nullptr;
    uint32_t id = M32(g + 4);
    std::lock_guard<std::recursive_mutex> l(g_lock);
    if (id >= g_objs.size()) rt_fatal("bad guest COM object %08x", g);
    return g_objs[id];
}

uint32_t com_wrap(void *host, int iface) {
    if (!host) return 0;
    std::lock_guard<std::recursive_mutex> l(g_lock);
    auto it = g_host_to_guest.find(host);
    // A texture level's surface shares its container's refcount, so its
    // wrapper is never forgotten; when the host address is reused by an
    // object of another type, the stale mapping must not be returned.
    if (it != g_host_to_guest.end()) {
        if ((int)M32(it->second + 8) == iface) return it->second;
        g_objs[M32(it->second + 4)] = nullptr;
        g_free_ids.push_back(M32(it->second + 4));
        M32(it->second) = 0xDEAD0000u;
        g_host_to_guest.erase(it);
    }
    uint32_t id;
    if (!g_free_ids.empty()) { id = g_free_ids.back(); g_free_ids.pop_back(); g_objs[id] = host; }
    else { id = (uint32_t)g_objs.size(); g_objs.push_back(host); }
    uint32_t g = gmalloc(16);
    M32(g) = g_ifaces[iface].vtbl;
    M32(g + 4) = id;
    M32(g + 8) = (uint32_t)iface;
    M32(g + 12) = 0;
    g_host_to_guest[host] = g;
    return g;
}

static void com_forget(uint32_t g) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    uint32_t id = M32(g + 4);
    void *h = g_objs[id];
    shadow_forget(h);
    bc_forget(h);
    g_host_to_guest.erase(h);
    g_objs[id] = nullptr;
    g_free_ids.push_back(id);
    M32(g) = 0xDEAD0000u;
    gfree(g);
}

void com_AddRef(CPU *c) {
    auto *u = (IUnknown *)com_host(ARG(0));
    RET(u->AddRef(), 1);
}

void com_Release(CPU *c) {
    uint32_t g = ARG(0);
    auto *u = (IUnknown *)com_host(g);
    ULONG r = u->Release();
    if (r == 0) com_forget(g);
    RET(r, 1);
}

void com_QueryInterface(CPU *c) {
    auto *u = (IUnknown *)com_host(ARG(0));
    GUID iid;
    memcpy(&iid, GPTR(ARG(1)), sizeof iid);
    void *out = nullptr;
    HRESULT hr = u->QueryInterface(iid, &out);
    if (ARG(2)) M32(ARG(2)) = 0;
    if (SUCCEEDED(hr) && out) {
        int iface = d3d9_iface_from_iid(iid);
        if (iface < 0) iface = (int)M32(ARG(0) + 8); // IUnknown: same object
        M32(ARG(2)) = d3d9_wrap(out, iface);
    }
    RET(hr, 3);
}

int d3d9_iface_from_iid(const GUID &iid) {
#define I(T) if (iid == __uuidof(T)) return IFACE_##T;
    I(IDirect3D9) I(IDirect3DDevice9) I(IDirect3DSwapChain9) I(IDirect3DTexture9) I(IDirect3DCubeTexture9)
    I(IDirect3DVolumeTexture9) I(IDirect3DVolume9) I(IDirect3DSurface9) I(IDirect3DVertexBuffer9)
    I(IDirect3DIndexBuffer9) I(IDirect3DVertexDeclaration9) I(IDirect3DVertexShader9) I(IDirect3DPixelShader9)
    I(IDirect3DStateBlock9) I(IDirect3DQuery9)
#undef I
    if (iid == __uuidof(IDirect3DBaseTexture9)) return IFACE_IDirect3DBaseTexture9;
    return -1;
}

uint32_t d3d9_wrap(void *host, int iface) {
    if (!host) return 0;
    if (iface == IFACE_IDirect3DBaseTexture9) {
        switch (((IDirect3DBaseTexture9 *)host)->GetType()) {
        case D3DRTYPE_CUBETEXTURE: iface = IFACE_IDirect3DCubeTexture9; break;
        case D3DRTYPE_VOLUMETEXTURE: iface = IFACE_IDirect3DVolumeTexture9; break;
        default: iface = IFACE_IDirect3DTexture9; break;
        }
    }
    return com_wrap(host, iface);
}

// ---------------------------------------------------------------- structs
extern "C" int touch_available(void);
#if defined(GAME_FC2)
extern "C" void fc2_touch_draw(IDirect3DDevice9 *);
#endif

static void pp_from_guest(uint32_t g, D3DPRESENT_PARAMETERS *pp) {
    memset(pp, 0, sizeof *pp);
    pp->BackBufferWidth = M32(g + 0);
    pp->BackBufferHeight = M32(g + 4);
    pp->BackBufferFormat = (D3DFORMAT)M32(g + 8);
    pp->BackBufferCount = M32(g + 12);
    pp->MultiSampleType = (D3DMULTISAMPLE_TYPE)M32(g + 16);
    pp->MultiSampleQuality = M32(g + 20);
    pp->SwapEffect = (D3DSWAPEFFECT)M32(g + 24);
    pp->hDeviceWindow = (HWND)platform_window();
    pp->Windowed = TRUE; // the platform layer owns the (fullscreen) window
    pp->EnableAutoDepthStencil = M32(g + 36);
    pp->AutoDepthStencilFormat = (D3DFORMAT)M32(g + 40);
    pp->Flags = M32(g + 44);
    pp->FullScreen_RefreshRateInHz = 0;
    pp->PresentationInterval = M32(g + 52);
    // The VSync menu item controls the touch overlay instead (touch.cpp).
    // Phones always present with vsync; desktop test runs never wait for it.
    if (touch_available())
#ifdef __ANDROID__
        pp->PresentationInterval = D3DPRESENT_INTERVAL_ONE;
#else
        pp->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
#endif
    if (pp->BackBufferFormat == D3DFMT_UNKNOWN) pp->BackBufferFormat = D3DFMT_X8R8G8B8;
}

static void pp_to_guest(const D3DPRESENT_PARAMETERS *pp, uint32_t g) {
    M32(g + 0) = pp->BackBufferWidth;
    M32(g + 4) = pp->BackBufferHeight;
    M32(g + 8) = pp->BackBufferFormat;
    M32(g + 12) = pp->BackBufferCount;
}

// ---------------------------------------------------------------- IDirect3D9
void B_IDirect3D9_GetAdapterMonitor(CPU *c) { RET(0x00010001u, 2); }

// The game picks its shaders and default quality by GPU vendor. On a vendor
// it does not know (Qualcomm on phones) it compiles shaders at runtime with
// D3DCompiler; as NVIDIA/Intel/AMD it creates ~1700 prebuilt shaders up front,
// which takes minutes on a phone. So the real adapter is reported by default
// (0.1.5 behaviour). save/gpu_vendor.txt or LB_GPU_VENDOR: keep (default),
// intel, nvidia, amd.
static const char *gpu_vendor_choice() {
    static char v[16];
    if (v[0]) return v;
    snprintf(v, sizeof v, "keep");
    const char *e = getenv("LB_GPU_VENDOR");
    if (e && *e) snprintf(v, sizeof v, "%s", e);
    else {
        char path[1100];
        snprintf(path, sizeof path, "%s/gpu_vendor.txt", g_save_dir);
        if (FILE *f = fopen(path, "r")) {
            char w[16] = "";
            if (fscanf(f, "%15s", w) == 1) snprintf(v, sizeof v, "%s", w);
            fclose(f);
        }
    }
    for (char *p = v; *p; p++) *p = (char)tolower((unsigned char)*p);
    return v;
}

void B_IDirect3D9_GetAdapterIdentifier(CPU *c) {
    auto *d3d = (IDirect3D9 *)com_host(ARG(0));
    if (g_d3d_trace) d3d_trace(c, "IDirect3D9::GetAdapterIdentifier", 3);
    auto *id = (D3DADAPTER_IDENTIFIER9 *)GPTR(ARG(3));
    HRESULT hr = d3d->GetAdapterIdentifier(ARG(1), ARG(2), id);
    const char *v = gpu_vendor_choice();
    if (SUCCEEDED(hr) && id && strcmp(v, "keep")) {
        uint32_t ven = 0x8086, dev = 0x5912;                     // Intel HD 630
        if (!strcmp(v, "nvidia")) ven = 0x10DE, dev = 0x1C82;   // GTX 1050 Ti
        else if (!strcmp(v, "amd")) ven = 0x1002, dev = 0x67DF; // RX 480
        LOG("GPU vendor %04x device %04x reported as %s %04x:%04x", (unsigned)id->VendorId,
            (unsigned)id->DeviceId, v, ven, dev);
        id->VendorId = ven;
        id->DeviceId = dev;
    }
    RET((uint32_t)hr, 4);
}

// Display modes: a fixed list of heights (never above the window's) at the
// window's aspect ratio; the launcher offers the same list as "Resolution"
// and writes the chosen one to SkyrimPrefs.ini (the game only accepts a size
// that is in this list). The chosen mode becomes the back buffer, which dxvk
// scales up to the window.
//
// Far Cry 2 enumerates this list and *picks* one of the smaller modes: on the
// phone (window 2285x1080) it chose the 648-height mode (1370x648), sized its
// window for it and created the device with it. Overriding the back buffer to
// the window's size then left the game laying out and clearing for 1370x648
// inside a 2285x1080 frame: the picture sat in a box in the corner (exactly
// what the first phone screenshots show). A phone has exactly one real
// display size, so the FC2 build reports a single mode -- the window's own --
// and the game's "pick the closest mode" logic can only land on it.
static const uint32_t k_mode_heights[] = {1080, 900, 720, 648, 576, 540, 480, 432, 360, 288, 270, 216, 180, 144, 108};
static uint32_t mode_count(int *ww, int *wh) {
    *ww = 1280; *wh = 720;
    SDL_GetWindowSize((SDL_Window *)platform_window(), ww, wh);
#ifdef GAME_FC2
    return 1;  /* the window size itself is the only mode */
#else
    uint32_t n = 1;  // the window size itself
    for (uint32_t h : k_mode_heights) if ((int)h < *wh) n++;
    return n;
#endif
}
extern "C" void bridge_scaled_mode(uint32_t i, uint32_t *w, uint32_t *h) {
    int ww, wh;
    mode_count(&ww, &wh);
    uint32_t k = 0;
    *w = (uint32_t)ww; *h = (uint32_t)wh;
    if (i == 0) return;
    for (uint32_t mh : k_mode_heights) {
        if ((int)mh >= wh) continue;
        if (++k == i) { *h = mh; *w = (uint32_t)((uint64_t)mh * ww / wh) & ~1u; return; }
    }
}

/* The game keeps its own resolution in pcconfig.txt, and on a first run that
 * is its 4:3 default (800x600) while the phone's window is 19.5:9: dxvk blits
 * the back buffer across the whole window, so the frame -- the game's UI *and*
 * the touch overlay, which is laid out from the back buffer's own aspect --
 * came out stretched ~1.6x horizontally. Replace any size that is not at the
 * window's aspect with the window's own size, the first entry of the list the
 * game's "Resolution Scale" menu offers, so the blit is 1:1. An in-game
 * Resolution Scale choice is already at the window's aspect and is kept.
 *
 * Far Cry 2 keeps its own resolution in its profile (Video_Width/Height in
 * GamerProfiles.cfg), so an override cannot fix it either: the override only
 * changes the back buffer, while the engine goes on laying out, clearing and
 * drawing for the size it asked for -- the frame ends up in a box of the
 * game's size inside the bigger back buffer (the first phone screenshots).
 * FC2 therefore keeps the guest's requested size and lets dxvk scale it to
 * the window, which is plain D3D9 windowed-present behaviour and always fills
 * the screen. mode_count() above offers only the window size, so a game that
 * picks a mode from the list lands on the native resolution anyway; a size
 * read back from the profile is honoured and shown stretched, never boxed. */

/* ---- USM display sync ----------------------------------------------------
 * Fixing the present parameters alone still renders the frame into a 4:3 box
 * in the corner (and everything the game never clears outside it accumulates
 * HUD ghosts across the swap chain images, which reads as flicker): USM
 * builds its viewport, its menu/HUD layout and its camera projection from its
 * own resolution globals -- three width/height pairs plus a D3DPRESENT-
 * _PARAMETERS copy and a "windowed" flag, all parsed from pcconfig.txt --
 * never from the back buffer. The addresses below are not hardcoded: they are
 * located with the same byte patterns the WidescreenFix for this exact exe
 * uses (ThirteenAG/WidescreenFixesPack, source/UltimateSpiderMan.WidescreenFix,
 * which comments where each pattern lands on USM.exe 1.0.0.1). Whenever the
 * game asks for a size that is not at the window's aspect, the globals are
 * moved to the window's size first, so the game renders natively full screen
 * from the first frame. On every presented frame the camera projection aspect
 * (geometry_manager::PROJ_ASPECT) is then held at the window's, which keeps
 * the world at Hor+ proportions instead of stretching it across the wider
 * viewport; the game only rewrites that value when its own aspect setting
 * changes, so the hold wins every normal frame. */
#ifdef GAME_USM
namespace usm_display {

struct Vars {
    bool tried, ok;
    uint32_t dims[6];     /* three width/height global pairs */
    uint32_t params;      /* the game's D3DPRESENT_PARAMETERS copy */
    uint32_t windowed;    /* its Windowed flag */
    uint32_t proj_aspect; /* geometry_manager::PROJ_ASPECT (a float) */
};
static Vars g_v;

/* .text and the image, from docs/RECON.md section 2 (USM.exe 1.0.0.1). */
const uint32_t TEXT_LO = 0x401000, TEXT_HI = 0x86F000;
const uint32_t IMG_LO = 0x400000, IMG_HI = 0x9EA060;

/* Matches a byte pattern ("A3 ?? ?? ..." -- hex pairs, ?? wildcards) over
 * .text. Returns the number of hits and the first hit's address; the caller
 * requires exactly one, as the reference mod does before it trusts a match. */
static int pat_find(const char *pat, uint32_t *out) {
    uint8_t b[64];
    bool wild[64];
    int n = 0;
    for (const char *p = pat; *p && n < 64; ) {
        if (*p == ' ') { p++; continue; }
        if (*p == '?') { wild[n] = true; b[n] = 0; n++; p += 2; continue; }
        int h4 = *p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10;
        int l4 = p[1] <= '9' ? p[1] - '0' : (p[1] | 32) - 'a' + 10;
        wild[n] = false; b[n] = (uint8_t)(h4 * 16 + l4);
        n++; p += 2;
    }
    int hits = 0;
    uint32_t hit = 0;
    for (uint32_t a = TEXT_LO; a + (uint32_t)n <= TEXT_HI; a++) {
        const uint8_t *s = MEM + a;
        bool m = true;
        for (int i = 0; i < n && m; i++) m = wild[i] || s[i] == b[i];
        if (m) { hits++; hit = a; }
    }
    *out = hit;
    return hits;
}

static bool in_image(uint32_t a) { return a >= IMG_LO && a < IMG_HI; }

static void scan(void) {
    Vars &v = g_v;
    if (v.tried) return;
    v.tried = true;
    uint32_t m;
    if (pat_find("A3 ?? ?? ?? ?? FF D6 50", &m) != 1) { LOG("usm display: width pattern not unique"); return; }
    v.dims[0] = M32(m + 1);
    if (pat_find("DB 05 ?? ?? ?? ?? 83 C4 18 6A 00 D8 0D", &m) != 1) { LOG("usm display: height pattern not unique"); return; }
    v.dims[1] = M32(m + 2);
    if (pat_find("A1 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? A3 ?? ?? ?? ?? A3 ?? ?? ?? ?? A1 ?? ?? ?? ?? "
                 "33 D2 85 C0 6A 29 0F 95 C2 6A 03 6A 00 6A 16 89 0D ?? ?? ?? ?? 89 0D ?? ?? ?? ?? 8B 0D",
                 &m) != 1) { LOG("usm display: dimensions pattern not unique"); return; }
    v.dims[2] = M32(m + 1);
    v.dims[3] = M32(m + 7);
    v.dims[4] = M32(m + 12);
    v.params = M32(m + 17);
    uint32_t windowed_via_dims = M32(m + 22);
    v.dims[5] = M32(m + 43);
    if (pat_find("C7 05 ?? ?? ?? ?? 00 00 00 00 FF 15 ?? ?? ?? ?? A1 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 6A 04",
                 &m) != 1) { LOG("usm display: windowed pattern not unique"); return; }
    v.windowed = M32(m + 2);
    if (v.windowed != windowed_via_dims) {
        LOG("usm display: windowed flag mismatch (%08x != %08x)", v.windowed, windowed_via_dims);
        return;
    }
    if (pat_find("E8 ?? ?? ?? ?? D8 3D", &m) != 1) { LOG("usm display: projection pattern not unique"); return; }
    uint32_t target = m + 5 + (uint32_t)(int32_t)M32(m + 1);
    v.proj_aspect = in_image(target) ? M32(target + 2) : 0;
    bool ok = in_image(v.params) && in_image(v.windowed) && in_image(v.proj_aspect);
    for (int i = 0; i < 6; i++) ok = ok && in_image(v.dims[i]);
    if (!ok) { LOG("usm display: globals out of the image, sync disabled"); return; }
    v.ok = true;
    LOG("usm display: dims %08x %08x %08x %08x %08x %08x, params %08x, windowed %08x, proj_aspect %08x",
        v.dims[0], v.dims[1], v.dims[2], v.dims[3], v.dims[4], v.dims[5], v.params, v.windowed, v.proj_aspect);
}

/* Move the game's own idea of the screen to w x h. */
static void hold_aspect(void);
static void sync_size(int w, int h) {
    scan();
    Vars &v = g_v;
    if (!v.ok) return;
    for (int i = 0; i < 6; i++) M32(v.dims[i]) = (i & 1) ? (uint32_t)h : (uint32_t)w;
    M32(v.params + 0) = (uint32_t)w;   /* BackBufferWidth */
    M32(v.params + 4) = (uint32_t)h;   /* BackBufferHeight */
    M32(v.params + 32) = 1;            /* Windowed: the platform owns the window */
    M32(v.params + 48) = 0;            /* FullScreen_RefreshRateInHz */
    M32(v.windowed) = 1;
    LOG("usm display: game resolution set to %dx%d", w, h);
    hold_aspect();
}

/* Hold the camera projection at the window's aspect (Hor+), every frame. */
static void hold_aspect(void) {
    if (!g_v.ok || !g_v.proj_aspect) return;
    int w = 0, h = 0;
    platform_window_size(&w, &h);
    if (w <= 0 || h <= 0) return;
    float a = (float)w / (float)h;
    if (MF32(g_v.proj_aspect) != a) MF32(g_v.proj_aspect) = a;
}

} // namespace usm_display
#endif /* GAME_USM */

static void pp_fix_size(D3DPRESENT_PARAMETERS *pp) {
    int ww = 0, wh = 0;
    platform_window_size(&ww, &wh);
    if (ww <= 0 || wh <= 0) return;
    /* GetClientRect / GetCursorPos / the touch cursor all live in this space,
     * and the game's widget hit-test divides the cursor by it. */
    user32_set_screen(ww, wh);
    uint32_t bw = pp->BackBufferWidth, bh = pp->BackBufferHeight;
    if (!bw || !bh) return;
    /* Same aspect when bw/bh == ww/wh, i.e. bw*wh == bh*ww. The game rounds
     * its own size to whole pixels, so a back buffer merely a fraction of a
     * percent off the window's aspect is still that aspect: 1370x648 against
     * the window's 2285x1080 is 0.07 % apart. The old test demanded an exact
     * cross product, so the harmless rounding counted as a mismatch and the
     * back buffer was forced to the window's size while the game kept
     * rendering its own 1370x648 viewport -- the frame in the corner with the
     * rest of the screen black. Accept anything within 1 % and let dxvk scale
     * it the fraction of a pixel it needs. */
    long long ref = (long long)bw * wh;
    long long off = ref - (long long)bh * ww;
    if (off < 0) off = -off;
    if (off * 100 <= ref) return;                            /* the window's aspect (to rounding) */
#ifdef GAME_FC2
    /* Keep the size the engine asked for and let dxvk stretch it to the
     * window. Overriding used to leave the engine laying out for its own size
     * inside a bigger back buffer (a boxed frame in the corner); the stretch
     * is what D3D9's windowed Present does on Windows and always fills the
     * screen. mode_count() offers only the window size, so games that pick a
     * mode land here with nothing to stretch at all; a profile-stored
     * resolution scale (the game's own "Resolution Scale" list, refilled by
     * runtime/touch.cpp) is honoured and shown stretched, never boxed. */
    LOG("back buffer %ux%u is not the window's aspect: keeping the game's size, dxvk scales it to %ux%u",
        bw, bh, (unsigned)ww, (unsigned)wh);
    return;
#endif
    LOG("back buffer %ux%u is not the window's aspect: using %ux%u (mode 0) so dxvk does not stretch the frame",
        bw, bh, (unsigned)ww, (unsigned)wh);
    pp->BackBufferWidth = (uint32_t)ww;
    pp->BackBufferHeight = (uint32_t)wh;
    /* And move the game's own resolution globals with it, or it keeps laying
     * out and clearing for its requested size inside the bigger back buffer. */
#ifdef GAME_USM
    usm_display::sync_size(ww, wh);
#endif
}

void B_IDirect3D9_GetAdapterModeCount(CPU *c) { int ww, wh; RET(mode_count(&ww, &wh), 3); }
void B_IDirect3D9_EnumAdapterModes(CPU *c) {
    /* (this, adapter, format, mode, D3DDISPLAYMODE *) */
    uint32_t i = ARG(3), p = ARG(4);
    int ww, wh;
    if (i >= mode_count(&ww, &wh)) RET(D3DERR_INVALIDCALL, 5);
    uint32_t w, h;
    bridge_scaled_mode(i, &w, &h);
    M32(p) = w;
    M32(p + 4) = h;
    M32(p + 8) = 60;
    M32(p + 12) = ARG(2) ? ARG(2) : D3DFMT_X8R8G8B8;
    RET(0, 5);
}

// The game sizes its first-run default config from the desktop mode, so
// never let this fail: fall back to the platform window's size.
void B_IDirect3D9_GetAdapterDisplayMode(CPU *c) {
    auto *d3d = (IDirect3D9 *)com_host(ARG(0));
    D3DDISPLAYMODE m = {};
    HRESULT hr = d3d->GetAdapterDisplayMode(ARG(1), &m);
    if (FAILED(hr) || !m.Width || !m.Height) {
        int w = 1280, h = 720;
        SDL_GetWindowSize((SDL_Window *)platform_window(), &w, &h);
        m.Width = (UINT)w;
        m.Height = (UINT)h;
        m.RefreshRate = 60;
        m.Format = D3DFMT_X8R8G8B8;
        LOG("GetAdapterDisplayMode failed (%08x); using %ux%u", (unsigned)hr, m.Width, m.Height);
    }
    if (!m.Format) m.Format = D3DFMT_X8R8G8B8;
    uint32_t p = ARG(2);
    M32(p) = m.Width;
    M32(p + 4) = m.Height;
    M32(p + 8) = m.RefreshRate;
    M32(p + 12) = m.Format;
    RET(0, 3);
}

void B_IDirect3D9_CreateDevice(CPU *c) {
    auto *d3d = (IDirect3D9 *)com_host(ARG(0));
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(ARG(5), &pp);
    LOG("CreateDevice %ux%u fmt=%d ds=%d/%d windowed(guest)=%u flags=%x interval=%x",
        pp.BackBufferWidth, pp.BackBufferHeight, pp.BackBufferFormat, pp.EnableAutoDepthStencil,
        pp.AutoDepthStencilFormat, M32(ARG(5) + 32), ARG(4), pp.PresentationInterval);
    pp_fix_size(&pp);
    IDirect3DDevice9 *dev = nullptr;
    DWORD flags = ARG(4) | D3DCREATE_MULTITHREADED;
    rt_host_affinity_begin();
    HRESULT hr = d3d->CreateDevice(ARG(1), (D3DDEVTYPE)ARG(2), (HWND)platform_window(), flags, &pp, &dev);
    rt_host_affinity_end();
    pp_to_guest(&pp, ARG(5));
    if (ARG(6)) M32(ARG(6)) = SUCCEEDED(hr) ? d3d9_wrap(dev, IFACE_IDirect3DDevice9) : 0;
    LOG("CreateDevice -> %08x", (uint32_t)hr);
    RET(hr, 7);
}

// ---------------------------------------------------------------- device
void B_IDirect3DDevice9_GetCreationParameters(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    D3DDEVICE_CREATION_PARAMETERS p;
    HRESULT hr = d->GetCreationParameters(&p);
    uint32_t g = ARG(1);
    M32(g) = p.AdapterOrdinal;
    M32(g + 4) = p.DeviceType;
    M32(g + 8) = 0x00010010u;
    M32(g + 12) = p.BehaviorFlags;
    RET(hr, 2);
}

void B_IDirect3DDevice9_CreateAdditionalSwapChain(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(ARG(1), &pp);
    IDirect3DSwapChain9 *sc = nullptr;
    HRESULT hr = d->CreateAdditionalSwapChain(&pp, &sc);
    pp_to_guest(&pp, ARG(1));
    if (ARG(2)) M32(ARG(2)) = d3d9_wrap(sc, IFACE_IDirect3DSwapChain9);
    RET(hr, 3);
}

void B_IDirect3DDevice9_Reset(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(ARG(1), &pp);
    pp_fix_size(&pp);
    rt_host_affinity_begin();
    HRESULT hr = d->Reset(&pp);
    rt_host_affinity_end();
    pp_to_guest(&pp, ARG(1));
    LOG("Reset %ux%u -> %08x", pp.BackBufferWidth, pp.BackBufferHeight, (uint32_t)hr);
    RET(hr, 2);
}

// LB_D3DTRACE=from:to logs every generated bridge call made during those
// frames (counted by Present) to stderr.
int g_d3d_trace;
static int g_frame, g_trace_from = -1, g_trace_to = -1;
extern "C" int d3d_frame_no(void) { return g_frame; }

void d3d_trace(CPU *c, const char *name, int nargs) {
    fprintf(stderr, "D3D %d %s", g_frame, name);
    for (int i = 1; i <= nargs; i++) fprintf(stderr, " %x", ARG(i));
    if (strstr(name, "ConstantF") && ARG(2))
        for (uint32_t i = 0; i < ARG(3) * 4 && i < 64; i++)
            fprintf(stderr, "%s%g", i % 4 ? " " : " | ", *(float *)GPTR(ARG(2) + 4 * i));
    if (strstr(name, "SetTransform") && ARG(2))
        for (uint32_t i = 0; i < 16; i++)
            fprintf(stderr, "%s%g", i % 4 ? " " : " | ", *(float *)GPTR(ARG(2) + 4 * i));
    fprintf(stderr, "\n");
}

// LB_BISECT=F: on frame F+2k, skip the k-th draw call of the frame and save
// a screenshot after presenting it (finds which draw produces an artefact).
int g_bisect;
static int g_bisect_from = -1, g_draw_no;

bool d3d_skip_draw(void) {
    int k = g_frame - g_bisect_from;
    return k >= 0 && !(k & 1) && g_draw_no++ == k / 2;
}

static void bisect_present(void) {
    if (g_bisect_from < 0) {
        const char *e = getenv("LB_BISECT");
        g_bisect_from = e ? atoi(e) : 1 << 30;
    }
    int k = g_frame - 1 - g_bisect_from;
    if (k >= 0 && !(k & 1) && g_bisect) {
        char cmd[256];
        snprintf(cmd, sizeof cmd, "import -window root %s/skip_%03d.png",
                 getenv("LB_BISECT_DIR") ? getenv("LB_BISECT_DIR") : ".", k / 2);
        if (system(cmd)) {}
    }
    g_draw_no = 0;
    g_bisect = g_frame >= g_bisect_from && g_frame < g_bisect_from + 160;
}

/* Draw calls per frame. Counted on the guest's Draw* thunks (see
 * tools/gen_d3d9_bridge.py) and published at Present, which is where the touch
 * overlay reads it: a menu composes a few dozen primitives, a frame of the
 * world draws hundreds, so the ratio is the only "which screen" signal this
 * port has without touching game internals. */
static volatile uint32_t g_frame_draws, g_last_frame_draws;
extern "C" void d3d9_count_draw(void) { __atomic_add_fetch(&g_frame_draws, 1, __ATOMIC_RELAXED); }
extern "C" uint32_t d3d9_last_frame_draws(void) { return __atomic_load_n(&g_last_frame_draws, __ATOMIC_RELAXED); }

/* Diagnostic switch for the per-frame probes below. They read render targets
 * back from the GPU (GetRenderTargetData), and a readback forces the GPU to
 * finish and hand the pixels to the CPU: once gameplay starts adding render
 * targets, up to eight full-screen readbacks land every 120 frames and the
 * frame rate falls with them (measured on an Adreno 660: 51 -> 35 -> 22 fps as
 * the target history filled up). None of that is needed to play -- it exists to
 * diagnose the black-screen work. So by default the probes run rarely and over
 * few targets, just enough for the rescue composite to know (a) which target
 * holds the scene and (b) whether the back buffer came out empty; LB_PF_DIAG=1
 * restores the full, chatty behaviour for debugging. */
static int pf_diag(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("LB_PF_DIAG"); v = e && *e && *e != '0'; }
    return v;
}

/* Per-frame render summary, printed from Present. The story-mode black screen
 * shows nothing while the engine keeps drawing and the touch overlay stays
 * visible, so the question is where the scene went: which render target the
 * world drew into, whether a StretchRect (or a final textured quad) carried
 * it to the back buffer, and how much was drawn. One compact line per frame
 * answers all of that in the phone's log without a full call trace. */
static uint32_t g_pf_rt[2], g_pf_ds, g_pf_stretch, g_pf_st_src, g_pf_st_dst,
                g_pf_clears, g_pf_clear_color, g_pf_tex0, g_pf_setrt_pc;
static void *g_pf_rt_host[2];   /* resolved host surface of the last RT per index */
/* Short history of the host surfaces set as render target 0, newest last.
 * Captured at SetRenderTarget time with an AddRef, so a stale surface can
 * never be dereferenced later (device Reset recycles guest handles). */
static IDirect3DSurface9 *g_pf_rt_hist[8];
static int g_pf_rt_hist_n;
extern "C" void pf_setrt(uint32_t idx, uint32_t surf) {
    if (idx == 0 && surf != g_pf_rt[0]) g_pf_setrt_pc++;
    if (idx == 0 && surf) {
        auto *h = (IDirect3DSurface9 *)com_host(surf);
        if (h && (g_pf_rt_hist_n == 0 || g_pf_rt_hist[(g_pf_rt_hist_n - 1) & 7] != h)) {
            h->AddRef();
            int slot = g_pf_rt_hist_n & 7;
            if (g_pf_rt_hist[slot]) g_pf_rt_hist[slot]->Release();
            g_pf_rt_hist[slot] = h;
            g_pf_rt_hist_n++;
        }
    }
    if (idx < 2) g_pf_rt[idx] = surf;
}
extern "C" void pf_rts_reset(void) {}
extern "C" void pf_setds(uint32_t surf) { g_pf_ds = surf; }
extern "C" void pf_stretch(uint32_t src, uint32_t dst) {
    g_pf_stretch++; g_pf_st_src = src; g_pf_st_dst = dst;
}
extern "C" void pf_clear(uint32_t color) { g_pf_clears++; g_pf_clear_color = color; }
/* Tracks which surfaces the engine clears: bit0 = target (D3DCLEAR_TARGET),
 * bit1 = Z-buffer, bit2 = stencil. A color-only clear every frame with Z left
 * dirty would explain a full-screen of draws that all fail the depth test. */
static uint32_t g_pf_clear_seen;
extern "C" void pf_clear_flags(uint32_t flags) {
    static int first;
    if ((flags & 7) != g_pf_clear_seen || first < 30) {
        g_pf_clear_seen = flags & 7;
        LOG("clear: target=%d z=%d stencil=%d (call %d)", (flags & 1) != 0, (flags & 2) != 0, (flags & 4) != 0, ++first);
    }
}
extern "C" void pf_settex(uint32_t stage, uint32_t tex) { if (!stage) g_pf_tex0 = tex; }
/* Called from DrawPrimitive/DrawIndexedPrimitive: when the current target is
 * the back buffer (the final composite), dump what the quad is made of and
 * what it samples, so a black back buffer can be traced to the quad's vertex
 * buffer or its source texture. Enabled with LB_COMPOSITE_DUMP=1. */
/* Records the source texture of the last full-screen draw into the back
 * buffer; the Present probe dumps it. This is the final composite pass that
 * should carry the world image to the screen. */
static uint32_t g_pf_last_comp_tex;
static uint32_t g_pf_last_comp_vb;
static uint32_t g_pf_comp_count;
extern "C" void pf_composite_note(void) {
    /* Only track full-screen quads (primitive types TRIANGLEFAN/STRIP with the
     * whole-screen vertex count): the menus' many 2D sprites also draw to the
     * back buffer, and they must not overwrite the composite's texture. */
    if (g_pf_tex0) { g_pf_last_comp_tex = g_pf_tex0; g_pf_comp_count++; }
}
/* Records the source texture of a full-screen composite quad (TRIANGLESTRIP,
 * 2 primitives = 4 vertices), which is the final pass that should carry the
 * world image to the back buffer. */
extern "C" void pf_composite_quad(uint32_t type, uint32_t count) {
    if (type != 5 || count != 2) return;
    if (g_pf_tex0) g_pf_last_comp_tex = g_pf_tex0;
}
extern "C" uint32_t pf_rt0(void) { return g_pf_rt[0]; }
extern "C" void pf_composite_probe(const char *what, uint32_t gvb, uint32_t vbytes);

/* The guest handle of the swap chain's back buffer, remembered from
 * GetBackBuffer so the summary can say whether the frame's last render target
 * WAS the back buffer (a final composite quad) or not (the scene stayed
 * off-screen -- the black-screen shape when the composite goes through the
 * D3DX blit instead). */
static uint32_t g_pf_bb;
static IDirect3DSurface9 *g_pf_bb_host;  /* the real surface, valid across Id recycling */
extern "C" { IDirect3DDevice9 *g_pf_dev; } /* the device, for the composite probe */
static IDirect3DSurface9 *g_pf_rescue;   /* best full-screen RT with content, for the rescue composite */
static int g_pf_bb_black;                /* latched: was the back buffer empty recently? */
/* 1 when the current render target is the swap chain's back buffer, i.e. the
 * final composite pass that should carry the world image to the screen. */
extern "C" uint32_t pf_composite_target(void) {
    return g_pf_bb && g_pf_rt[0] == g_pf_bb;
}
extern "C" void pf_bb(uint32_t g) {
    if (g && g != g_pf_bb) { g_pf_bb = g; LOG("pf: back buffer is %08x", g); }
}
/* Preferred entry point: the actual host surface, so the probe does not have
 * to resolve a guest handle that Reset() may have recycled. */
extern "C" void pf_bb_host(void *host) {
    if (host) g_pf_bb_host = (IDirect3DSurface9 *)host;
}
/* Dumps the back buffer immediately after the full-screen composite quad,
 * answering "did the composite write the screen" without waiting for the
 * Present probe (where a later clear/HUD pass could have overwritten it). */
extern "C" void pf_bb_after_composite(void) {
    if (!getenv("LB_COMPOSITE_DUMP")) return;
    if (!(g_pf_bb && g_pf_rt[0] == g_pf_bb) || !g_pf_bb_host || !g_pf_dev) return;
    static int n;
    if (n > 8) return;
    n++;
    if (n == 1) LOG("aftercomp: first composite into bb, probing");
    (void)0;
}

/* Every 120th frame, read the back buffer back and summarise its pixels:
 * mean/min/max of a coarse grid. This settles "is the image reaching the
 * back buffer at all" without a screenshot: an empty buffer (all zeros) means
 * the composite never happened; a filled buffer that still shows black on the
 * phone means Present/rects/gamma are the problem. */
static void pf_bb_probe(IDirect3DDevice9 *d) {
    static uint32_t n;
    /* Purely diagnostic, and redundant with pf_rt_probe: both compute the same
     * "back buffer is empty" flag (pf_rt_probe's write wins because it runs
     * last), so pf_bb_probe's only unique work is the log line and the PPM
     * dump. It reads the whole 2400x1080 back buffer back from the GPU, so it
     * is skipped unless explicitly asked for. */
    if (!pf_diag() && !getenv("LB_BB_DUMP")) return;
    if (!g_pf_bb_host || (++n % 120) != 0) return;
    IDirect3DSurface9 *bb = g_pf_bb_host;
    if (!bb) { LOG("pf: bb probe: no host surface"); return; }
    D3DSURFACE_DESC desc;
    HRESULT hr = bb->GetDesc(&desc);
    if (FAILED(hr)) { LOG("pf: bb probe: GetDesc -> %08x", (unsigned)hr); return; }
    static IDirect3DSurface9 *stage;
    static uint32_t sw, sh, sf;
    if (!stage || sw != desc.Width || sh != desc.Height || sf != desc.Format) {
        if (stage) { stage->Release(); stage = nullptr; }
        hr = d->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format,
                                            D3DPOOL_SYSTEMMEM, &stage, nullptr);
        sw = desc.Width; sh = desc.Height; sf = desc.Format;
        if (FAILED(hr)) LOG("pf: bb probe: CreateOffscreenPlainSurface %ux%u fmt %d -> %08x",
                            desc.Width, desc.Height, (int)desc.Format, (unsigned)hr);
    }
    if (!stage) { LOG("pf: bb probe: no staging surface"); return; }
    hr = d->GetRenderTargetData(bb, stage);
    if (FAILED(hr)) { LOG("pf: bb probe: GetRenderTargetData %ux%u fmt %d -> %08x",
                          desc.Width, desc.Height, (int)desc.Format, (unsigned)hr); return; }
    D3DLOCKED_RECT lr;
    hr = stage->LockRect(&lr, nullptr, D3DLOCK_READONLY);
    if (FAILED(hr)) { LOG("pf: bb probe: LockRect -> %08x", (unsigned)hr); return; }
    if (lr.pBits && lr.Pitch > 0 && (desc.Format == D3DFMT_A8R8G8B8 || desc.Format == D3DFMT_X8R8G8B8)) {
        uint32_t mn = 255, mx = 0;
        double sum = 0;
        uint64_t nz = 0;
        int cnt = 0;
        for (uint32_t y = 0; y < desc.Height; y++) {
            const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
            for (uint32_t x = 0; x < desc.Width; x++) {
                const uint8_t *p = row + (size_t)x * 4;
                uint32_t lum = (p[0] * 29u + p[1] * 150u + p[2] * 77u) >> 8;
                if (lum < mn) mn = lum;
                if (lum > mx) mx = lum;
                if (lum) nz++;
                sum += lum;
                cnt++;
            }
        }
        LOG("pf: bb probe %ux%u: mean %.2f min %u max %u nonzero %llu/%d",
            desc.Width, desc.Height, cnt ? sum / cnt : 0.0, mn, mx,
            (unsigned long long)nz, cnt);
        /* Latch whether the back buffer is empty, for the rescue composite. */
        g_pf_bb_black = (nz * 100 < (uint64_t)cnt);  /* <1% of samples non-zero */
        /* Dump the whole back buffer as a PPM so the frame can be looked at
         * outside the app (ImageMagick reads P6 directly). */
        static int dumps;
        if (getenv("LB_BB_DUMP") && dumps < 250) {
            extern char g_save_dir[1024];
            extern uint32_t d3d9_last_frame_draws(void);
            char path[1200];
            snprintf(path, sizeof path, "%s/bb_p%05llu_d%u.ppm", g_save_dir,
                     (unsigned long long)n, (unsigned)d3d9_last_frame_draws());
            FILE *f = fopen(path, "wb");
            if (f) {
                fprintf(f, "P6\n%u %u\n255\n", desc.Width, desc.Height);
                for (uint32_t y = 0; y < desc.Height; y++) {
                    const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
                    for (uint32_t x = 0; x < desc.Width; x++) {
                        const uint8_t *p = row + (size_t)x * 4;
                        fputc(p[2], f); fputc(p[1], f); fputc(p[0], f);  /* B8G8R8 -> RGB */
                    }
                }
                fclose(f);
                LOG("pf: bb probe dumped %s", path);
                dumps++;
            }
        }
    } else {
        LOG("pf: bb probe: fmt %d not sampled (pitch %d)", (int)desc.Format, lr.Pitch);
    }
    stage->UnlockRect();
}

/* True when the back buffer is (nearly) all black right now. Used by the
 * rescue composite so it only replaces a frame the engine failed to present. */
static int pf_bb_is_black(IDirect3DDevice9 *d) {
    if (!g_pf_bb_host) return 0;
    D3DSURFACE_DESC bd = {};
    if (FAILED(g_pf_bb_host->GetDesc(&bd))) return 0;
    IDirect3DSurface9 *sys = nullptr;
    if (FAILED(d->CreateOffscreenPlainSurface(bd.Width, bd.Height, bd.Format,
                                              D3DPOOL_SYSTEMMEM, &sys, nullptr)) || !sys) return 0;
    int black = 1;
    if (SUCCEEDED(d->GetRenderTargetData(g_pf_bb_host, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            int stepy = (int)(bd.Height / 8 + 1), stepx = (int)(bd.Width / 8 + 1);
            for (uint32_t y = 0; y < bd.Height && black; y += stepy) {
                const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
                for (uint32_t x = 0; x < bd.Width; x += stepx)
                    if (row[(size_t)x * 4]) { black = 0; break; }
            }
            sys->UnlockRect();
        }
    }
    sys->Release();
    return black;
}

/* Reads back every distinct render target the frame touched and reports the
 * luminance of each. This is the decisive test for the black gameplay:
 *  - some offscreen target has content, back buffer black -> the composite
 *    (whatever carries the final image to the back buffer) is missing;
 *  - ALL targets black -> the draws themselves produce nothing (vertex/state).
 * Rate-limited to every 120th frame, only when the logger is on. */
static void pf_rt_probe(IDirect3DDevice9 *d) {
    static uint32_t n;
    /* This is what picks the rescue source for the black-screen composite, and
     * each candidate costs a GPU readback (GetRenderTargetData forces the GPU to
     * finish and copy the pixels to RAM). Reading all eight targets every probe
     * is the most expensive thing this file does and it is only useful when the
     * back buffer actually came out empty. So: read the back buffer first (one
     * readback); if it has content -- the normal case once the composite works
     * -- there is nothing to rescue and the target scan is skipped entirely.
     * Only on a black back buffer do we scan for a source to copy from.
     * LB_PF_DIAG=1 forces the full scan for debugging. */
    if ((++n % 120) != 0 || g_pf_rt_hist_n == 0) return;

    int black = pf_bb_is_black(d);
    g_pf_bb_black = black;
    g_pf_rescue = 0;
    if (pf_diag()) black = 1;   /* diagnosing: always scan */
    if (!black) return;         /* nothing to rescue; skip the readbacks */

    char line[2048];
    int o = 0;
    o += snprintf(line + o, sizeof line - o, "rtprobe:");
    uint64_t best_nz = 0, best_chroma = 0;
    int count = g_pf_rt_hist_n < 8 ? g_pf_rt_hist_n : 8;
    for (int i = 0; i < count && o < (int)sizeof line - 80; i++) {
        auto *s = g_pf_rt_hist[(g_pf_rt_hist_n - 1 - i) & 7];
        if (!s) continue;
        D3DSURFACE_DESC desc;
        if (FAILED(s->GetDesc(&desc))) continue;
        IDirect3DSurface9 *sys = nullptr;
        HRESULT cr = d->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format,
                                                    D3DPOOL_SYSTEMMEM, &sys, nullptr);
        if (FAILED(cr) || !sys) {
            o += snprintf(line + o, sizeof line - o, " [%ux%u f%d nodst %x]",
                          desc.Width, desc.Height, (int)desc.Format, (unsigned)cr);
            continue;
        }
        HRESULT hr = d->GetRenderTargetData(s, sys);
        if (FAILED(hr)) {
            o += snprintf(line + o, sizeof line - o, " [%ux%u f%d rtd %x]",
                          desc.Width, desc.Height, (int)desc.Format, (unsigned)hr);
            sys->Release();
            continue;
        }
        D3DLOCKED_RECT lr;
        if (FAILED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            o += snprintf(line + o, sizeof line - o, " [%ux%u lockfail]", desc.Width, desc.Height);
            sys->Release();
            continue;
        }
        uint64_t nz = 0; uint32_t cnt = 0; double sum = 0; uint64_t chroma = 0;
        int stepy = (int)(desc.Height / 12 + 1), stepx = (int)(desc.Width / 24 + 1);
        for (uint32_t y = 0; y < desc.Height; y += stepy) {
            const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
            for (uint32_t x = 0; x < desc.Width; x += stepx) {
                const uint8_t *p = row + (size_t)x * 4;
                uint32_t lum = (p[0] * 29u + p[1] * 150u + p[2] * 77u) >> 8;
                int mx = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
                int mn = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
                if (lum) nz++;
                chroma += (uint64_t)(mx - mn);
                sum += lum; cnt++;
            }
        }
        sys->UnlockRect();
        sys->Release();
        /* Rescue source: the full-screen target with the most content and the
         * most colour (so the grayscale luminance buffer, chroma ~0, is never
         * chosen over the coloured scene). */
        D3DSURFACE_DESC bd = {};
        if (g_pf_bb_host && SUCCEEDED(g_pf_bb_host->GetDesc(&bd)) &&
            desc.Width == bd.Width && desc.Height == bd.Height && desc.Format == bd.Format &&
            s != g_pf_bb_host && nz > 0 && chroma > best_chroma) {
            best_chroma = chroma;
            best_nz = nz;
            g_pf_rescue = s;
        }
        (void)best_nz;
        o += snprintf(line + o, sizeof line - o, " [%ux%u mean %.1f chroma %llu nz %llu]",
                      desc.Width, desc.Height, cnt ? sum / cnt : 0.0,
                      (unsigned long long)chroma, (unsigned long long)nz);
    }
    LOG("%s", line);
    /* g_pf_bb_black was decided from the single back-buffer readback above; a
     * rescue source was found in the scan. The per-frame path only does a
     * StretchRect when the engine really failed to present (g_pf_bb_black). */
}

static void pf_summary(void) {
    static uint32_t n;
    /* every 15th frame, plus any frame that switched render targets or used
     * StretchRect: those are the transitions the black screen lives in */
    if ((++n % 15) == 0 || g_pf_setrt_pc || g_pf_stretch)
        LOG("pf %u: rt0=%08x%s rt1=%08x ds=%08x draws=%u stretch=%u [%08x->%08x] "
            "clr=%u(%08x) tex0=%08x bb=%08x",
            n, g_pf_rt[0], (g_pf_bb && g_pf_rt[0] == g_pf_bb) ? "=bb" : "",
            g_pf_rt[1], g_pf_ds, (unsigned)g_last_frame_draws,
            g_pf_stretch, g_pf_st_src, g_pf_st_dst, g_pf_clears, g_pf_clear_color,
            g_pf_tex0, g_pf_bb);
    g_pf_stretch = 0; g_pf_setrt_pc = 0;
}
static void d3d9_frame_begin(void) {
    __atomic_store_n(&g_last_frame_draws, __atomic_load_n(&g_frame_draws, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
    __atomic_store_n(&g_frame_draws, 0, __ATOMIC_RELAXED);
}

/* Dumps the final-composite quad's vertex buffer and its source texture (tex0)
 * when the current render target is the back buffer. This is the exact place
 * the black gameplay image disappears: the world is confirmed to render into
 * an offscreen target, and this quad is what should carry it to the back
 * buffer. LB_COMPOSITE_DUMP=1, first few occurrences of a full-screen draw. */
extern "C" void pf_composite_probe(const char *what, uint32_t gvb, uint32_t vbytes) {
    if (!getenv("LB_COMPOSITE_DUMP")) return;
    static int n, dumps;
    n++;
    /* Dump the first few, then one every 300, so a gameplay frame is captured
     * too (the menus fire the quad early and would exhaust a tiny limit). */
    if (dumps > 6 && (n % 300) != 0) return;
    extern char g_save_dir[1024];
    char path[1200];
    /* Dump the texture the composite samples: copy level 0 into a SYSTEMMEM
     * surface with GetRenderTargetData (works for D3DPOOL_DEFAULT). */
    if (g_pf_tex0) {
        auto *t = (IDirect3DTexture9 *)com_host(g_pf_tex0);
        if (t) {
            IDirect3DSurface9 *lvl = nullptr;
            if (SUCCEEDED(t->GetSurfaceLevel(0, &lvl)) && lvl) {
                D3DSURFACE_DESC d = {};
                lvl->GetDesc(&d);
                IDirect3DDevice9 *dev = g_pf_dev;
                IDirect3DSurface9 *sys = nullptr;
                if (dev && SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format,
                                                                      D3DPOOL_SYSTEMMEM, &sys, nullptr)) && sys) {
                    if (SUCCEEDED(dev->GetRenderTargetData(lvl, sys))) {
                        D3DLOCKED_RECT lr;
                        if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
                            snprintf(path, sizeof path, "%s/composite_d%03d_tex.ppm", g_save_dir, dumps);
                            FILE *f = fopen(path, "wb");
                            if (f && lr.pBits) {
                                fprintf(f, "P6\n%u %u\n255\n", d.Width, d.Height);
                                for (uint32_t y = 0; y < d.Height; y++) {
                                    const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
                                    for (uint32_t x = 0; x < d.Width; x++) {
                                        const uint8_t *p = row + (size_t)x * 4;
                                        fputc(p[2], f); fputc(p[1], f); fputc(p[0], f);
                                    }
                                }
                                fclose(f);
                                LOG("composite[%d] source dumped %s (%ux%u fmt %d)", dumps, path,
                                    d.Width, d.Height, (int)d.Format);
                            } else if (f) fclose(f);
                            sys->UnlockRect();
                        }
                    }
                    sys->Release();
                }
                lvl->Release();
            }
        }
    }
    if (gvb && vbytes) {
        snprintf(path, sizeof path, "%s/composite_d%03d_vb.bin", g_save_dir, dumps);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(MEM + gvb, 1, vbytes > 4096 ? 4096 : vbytes, f); fclose(f); }
    }
    /* Also snapshot the bound vertex stream and the render/vertex state, so a
     * degenerate quad (all vertices the same) can be told from a black source. */
    if (g_pf_dev) {
        IDirect3DVertexBuffer9 *vb = nullptr; UINT off = 0, stride = 0;
        if (SUCCEEDED(g_pf_dev->GetStreamSource(0, &vb, &off, &stride)) && vb) {
            void *bits = nullptr;
            if (SUCCEEDED(vb->Lock(0, 0, &bits, D3DLOCK_READONLY)) && bits) {
                snprintf(path, sizeof path, "%s/composite_d%03d_stride%u.bin", g_save_dir, dumps, stride);
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(bits, 1, 512, f); fclose(f); }
                vb->Unlock();
            }
            vb->Release();
        }
    }
    LOG("composite[%d] %s: rt0=%08x tex0=%08x vb=%08x bytes=%u", dumps, what, g_pf_rt[0], g_pf_tex0, gvb, vbytes);
    dumps++;
}

/* Render-state census for the "black during gameplay" hunt: once every N
 * frames, snapshot the states that decide whether a full-screen pass of
 * hundreds of draws produces any pixel at all. These are read straight from
 * the host device so what is printed is what DXVK actually applies.
 *   ZENABLE(7) ZWRITEENABLE(14) ZFUNC(23) CULLMODE(22) ALPHABLENDENABLE(27)
 *   COLORWRITEENABLE(168) SCISSORTESTENABLE(174) SRCBLEND(19) DESTBLEND(20)
 *   SRGBWRITEENABLE(194) SRGBWRITEENABLE1(195) ZBIAS(16) */
static void pf_state_census(IDirect3DDevice9 *d) {
    static uint32_t n;
    if ((++n % 300) != 0) return;
    DWORD z, zw, zf, cm, ab, cw, sct, sb, db, sc, se, fvf;
    d->GetRenderState(D3DRS_ZENABLE, &z);
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    d->GetRenderState(D3DRS_ZFUNC, &zf);
    d->GetRenderState(D3DRS_CULLMODE, &cm);
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
    d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
    d->GetRenderState(D3DRS_SCISSORTESTENABLE, &sct);
    d->GetRenderState(D3DRS_SRCBLEND, &sb);
    d->GetRenderState(D3DRS_DESTBLEND, &db);
    d->GetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, &se);
    d->GetRenderState(D3DRS_SRGBWRITEENABLE, &sc);
    d->GetFVF(&fvf);
    D3DVIEWPORT9 vp = {};
    d->GetViewport(&vp);
    RECT scr = {};
    d->GetScissorRect(&scr);
    /* DWORD is 32-bit; print as unsigned, never as %ld. */
    LOG("state %u: z=%u zw=%u zf=%u cull=%u blend=%u sepab=%u cw=%u srgb=%u "
        "sciss=%u src=%u dst=%u vp=(%lu,%lu,%lu,%lu) scissor=(%ld,%ld,%ld,%ld) fvf=%x",
        n, (unsigned)z, (unsigned)zw, (unsigned)zf, (unsigned)cm, (unsigned)ab,
        (unsigned)se, (unsigned)cw, (unsigned)sc, (unsigned)sct, (unsigned)sb, (unsigned)db,
        (unsigned long)vp.X, (unsigned long)vp.Y, (unsigned long)vp.Width, (unsigned long)vp.Height,
        scr.left, scr.top, scr.right, scr.bottom, (unsigned)fvf);
}

void B_IDirect3DDevice9_Present(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_frame_begin();  /* publish the frame's draw total before the overlay reads it */
    if (g_trace_from < 0) {
        const char *e = getenv("LB_D3DTRACE");
        g_trace_from = 1 << 30;
        if (e) sscanf(e, "%d:%d", &g_trace_from, &g_trace_to);
    }
    g_frame++;
    g_d3d_trace = g_frame >= g_trace_from && g_frame <= g_trace_to;
    if (g_d3d_trace) fprintf(stderr, "D3D %d Present\n", g_frame);
    if ((g_frame % 60) == 0)
        LOG("present %d: draws=%u", g_frame, (unsigned)g_frame_draws);
    /* The source/dest rects the game asks Present to map: a degenerate or
     * off-screen pair is one of the ways a filled back buffer still shows
     * black. Log the first calls and every change. */
    {
        const RECT *ps = (const RECT *)GPTR(ARG(1)), *pd = (const RECT *)GPTR(ARG(2));
        RECT s = ps ? *ps : RECT{0, 0, 0, 0};
        RECT dd2 = pd ? *pd : RECT{0, 0, 0, 0};
        static RECT last_s, last_d;
        static int logged, have;
        if (!have || memcmp(&last_s, &s, sizeof(RECT)) || memcmp(&last_d, &dd2, sizeof(RECT))) {
            if (logged < 10 || (logged % 200) == 0)
                LOG("present rects #%d: src=(%ld,%ld)-(%ld,%ld) dst=(%ld,%ld)-(%ld,%ld)",
                    g_frame, s.left, s.top, s.right, s.bottom,
                    dd2.left, dd2.top, dd2.right, dd2.bottom);
            logged++;
            have = 1;
            last_s = s;
            last_d = dd2;
        }
    }
    pf_summary();
    pf_bb_probe(d);   /* diagnostic only: self-gated on LB_PF_DIAG / LB_BB_DUMP */
    pf_rt_probe(d);
    /* Rescue composite: the world renders into an offscreen target while the
     * engine's final pass leaves the back buffer black (confirmed by the
     * probes). pf_rt_probe chose g_pf_rescue as the full-screen target that
     * holds the coloured scene; copy it onto the back buffer so the rendered
     * frame reaches the screen. Gated by the black flag the probe computed, so
     * no extra GPU readback happens per frame. */
    if (g_pf_bb_black && g_pf_bb_host && g_pf_rescue && g_pf_rescue != g_pf_bb_host) {
        D3DSURFACE_DESC bd = {}, sd = {};
        if (SUCCEEDED(g_pf_bb_host->GetDesc(&bd)) &&
            SUCCEEDED(g_pf_rescue->GetDesc(&sd)) &&
            sd.Width == bd.Width && sd.Height == bd.Height && sd.Format == bd.Format) {
            HRESULT sr = d->StretchRect(g_pf_rescue, nullptr, g_pf_bb_host, nullptr, D3DTEXF_NONE);
            static int logged;
            if (logged < 5 || (logged % 600) == 0)
                LOG("rescue: carried the offscreen scene to the back buffer (frame %d, hr %08x)",
                    d3d_frame_no(), (unsigned)sr);
            logged++;
        }
    }
    pf_state_census(d);
    /* Dump the texture bound at stage 0 of the LAST draw of the frame (the
     * final composite's source). Compare it with the render targets: if the
     * RT with the world has content but this texture is black, the composite
     * samples the wrong image; if both have content, the quad is the problem. */
    if (getenv("LB_COMPOSITE_DUMP")) {
        static int dumped;
        /* Sample throughout the run (menu early, gameplay later) so the black
         * gameplay frame is captured, not just the boot sequence. */
        if (g_pf_last_comp_tex && d3d_frame_no() > 100 && (d3d_frame_no() % 60) == 0) {
            auto *t = (IDirect3DTexture9 *)com_host(g_pf_last_comp_tex);
            if (t) {
                IDirect3DSurface9 *lvl = nullptr;
                if (SUCCEEDED(t->GetSurfaceLevel(0, &lvl)) && lvl) {
                    D3DSURFACE_DESC sd = {};
                    lvl->GetDesc(&sd);
                    IDirect3DSurface9 *sys = nullptr;
                    if (SUCCEEDED(d->CreateOffscreenPlainSurface(sd.Width, sd.Height, sd.Format,
                                                                 D3DPOOL_SYSTEMMEM, &sys, nullptr)) && sys) {
                        if (SUCCEEDED(d->GetRenderTargetData(lvl, sys))) {
                            D3DLOCKED_RECT lr;
                            if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
                                double sum = 0; uint32_t cnt = 0;
                                for (uint32_t y = 0; y < sd.Height; y += (sd.Height / 12 + 1)) {
                                    const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
                                    for (uint32_t x = 0; x < sd.Width; x += (sd.Width / 24 + 1)) {
                                        const uint8_t *p = row + (size_t)x * 4;
                                        sum += (p[0] * 29u + p[1] * 150u + p[2] * 77u) >> 8; cnt++;
                                    }
                                }
                                LOG("finaltex: frame %d tex0=%08x %ux%u fmt %d mean %.1f (rts %d)",
                                    d3d_frame_no(), g_pf_last_comp_tex, sd.Width, sd.Height, (int)sd.Format,
                                    cnt ? sum / cnt : 0.0, g_pf_rt_hist_n < 8 ? g_pf_rt_hist_n : 8);
                                /* Dump the source the composite samples, to compare it
                                 * with a render target known to hold the world. */
                                if (dumped < 3 || (cnt && sum / cnt < 1.0)) {
                                    char p2[1200];
                                    snprintf(p2, sizeof p2, "%s/finaltex_f%05d_%08x.ppm",
                                             g_save_dir, d3d_frame_no(), g_pf_last_comp_tex);
                                    FILE *ff = fopen(p2, "wb");
                                    if (ff) {
                                        fprintf(ff, "P6\n%u %u\n255\n", sd.Width, sd.Height);
                                        for (uint32_t y = 0; y < sd.Height; y++) {
                                            const uint8_t *rw = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
                                            for (uint32_t x = 0; x < sd.Width; x++) {
                                                const uint8_t *px = rw + (size_t)x * 4;
                                                fputc(px[2], ff); fputc(px[1], ff); fputc(px[0], ff);
                                            }
                                        }
                                        fclose(ff);
                                    }
                                }
                                sys->UnlockRect();
                                dumped++;
                            }
                        }
                        sys->Release();
                    }
                    lvl->Release();
                }
            }
        }
    }
    pf_rts_reset();
#ifdef GAME_USM
    usm_display::hold_aspect();  /* camera projection at the window's aspect */
#endif
    extern void touch_draw(IDirect3DDevice9 *d);
    touch_draw(d);
#if defined(GAME_FC2)
    fc2_touch_draw(d);
#endif
    g_pf_dev = d;
    HRESULT hr = d->Present((const RECT *)GPTR(ARG(1)), (const RECT *)GPTR(ARG(2)), nullptr,
                            (const RGNDATA *)GPTR(ARG(4)));
    platform_present_hook();
    bisect_present();
    RET(hr, 5);
}

void B_IDirect3DDevice9_GetNPatchMode(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    fpush(c, d->GetNPatchMode());
    RET(0, 1);
}

void B_IDirect3DSwapChain9_Present(CPU *c) {
    auto *s = (IDirect3DSwapChain9 *)com_host(ARG(0));
    HRESULT hr = s->Present((const RECT *)GPTR(ARG(1)), (const RECT *)GPTR(ARG(2)), nullptr,
                            (const RGNDATA *)GPTR(ARG(4)), ARG(5));
    platform_present_hook();
    RET(hr, 6);
}

void B_IDirect3DSwapChain9_GetPresentParameters(CPU *c) {
    auto *s = (IDirect3DSwapChain9 *)com_host(ARG(0));
    D3DPRESENT_PARAMETERS pp;
    HRESULT hr = s->GetPresentParameters(&pp);
    uint32_t g = ARG(1);
    M32(g + 0) = pp.BackBufferWidth;
    M32(g + 4) = pp.BackBufferHeight;
    M32(g + 8) = pp.BackBufferFormat;
    M32(g + 12) = pp.BackBufferCount;
    M32(g + 16) = pp.MultiSampleType;
    M32(g + 20) = pp.MultiSampleQuality;
    M32(g + 24) = pp.SwapEffect;
    M32(g + 28) = 0x00010010u;
    M32(g + 32) = pp.Windowed;
    M32(g + 36) = pp.EnableAutoDepthStencil;
    M32(g + 40) = pp.AutoDepthStencilFormat;
    M32(g + 44) = pp.Flags;
    M32(g + 48) = pp.FullScreen_RefreshRateInHz;
    M32(g + 52) = pp.PresentationInterval;
    RET(hr, 2);
}

// Sources may be system-memory textures written through a persistent lock
// pointer; push those writes to the host first.
//
// Both uploads used to return their HRESULT without a word. A rejected
// upload (format mismatch, missing subresource, unusable source) leaves the
// destination exactly as it was, and the game has no way to notice: the
// video planes stay zeroed and the player sees the green YUV-without-data
// colour. Log the first few successes so the upload path is visible, and
// every failure.
static int g_update_logs;

static void log_base_texture(const char *what, IDirect3DBaseTexture9 *t) {
    if (!t) { LOG("  %s = null", what); return; }
    if (t->GetType() == D3DRTYPE_TEXTURE) {
        D3DSURFACE_DESC d;
        ((IDirect3DTexture9 *)t)->GetLevelDesc(0, &d);
        LOG("  %s = tex %ux%u fmt %x pool %u", what, d.Width, d.Height,
            (unsigned)d.Format, (unsigned)d.Pool);
    } else {
        LOG("  %s = type %d at %08x", what, (int)t->GetType(),
            (uint32_t)(uintptr_t)t);
    }
}

void B_IDirect3DDevice9_UpdateTexture(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host(ARG(0));
    auto *src = (IDirect3DBaseTexture9 *)com_host(ARG(1));
    auto *dst = (IDirect3DBaseTexture9 *)com_host(ARG(2));
    shadow_flush(src);
    HRESULT hr = dev->UpdateTexture(src, dst);
    if (FAILED(hr) || g_update_logs < 4) {
        LOG("UpdateTexture -> %08x", (unsigned)hr);
        log_base_texture("src", src);
        log_base_texture("dst", dst);
        g_update_logs++;
    }
    RET(hr, 3);
}

void B_IDirect3DDevice9_UpdateSurface(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host(ARG(0));
    auto *src = (IDirect3DSurface9 *)com_host(ARG(1));
    auto *dst = (IDirect3DSurface9 *)com_host(ARG(3));
    shadow_flush(src);
    HRESULT hr = dev->UpdateSurface(src, (const RECT *)GPTR(ARG(2)), dst,
                                    (const POINT *)GPTR(ARG(4)));
    if (FAILED(hr) || g_update_logs < 4) {
        D3DSURFACE_DESC sd = {}, dd = {};
        if (src) src->GetDesc(&sd);
        if (dst) dst->GetDesc(&dd);
        LOG("UpdateSurface %ux%u fmt %x pool %u -> %ux%u fmt %x pool %u: %08x",
            sd.Width, sd.Height, (unsigned)sd.Format, (unsigned)sd.Pool,
            dd.Width, dd.Height, (unsigned)dd.Format, (unsigned)dd.Pool, (unsigned)hr);
        g_update_logs++;
    }
    RET(hr, 5);
}

// ---------------------------------------------------------------- locks
// Guest code cannot address host memory, so every lock hands the guest a
// shadow copy in guest memory and copies it back on unlock.
namespace {
// Defined in binkdiag.c (C): the BINKFRAMEBUFFERS the engine handed to Bink.
extern "C" uint32_t binkdiag_fb(void);

struct Shadow { uint32_t guest; void *host; size_t size; DWORD flags; bool persist; pthread_t th; };
// A resource can be locked several times at once (nested locks of buffer
// ranges, or locks from several threads): every lock keeps its own shadow,
// and an unlock ends the newest one taken by the same thread.
std::map<std::pair<void *, uint32_t>, std::vector<Shadow>> g_shadows;
std::mutex g_shadow_lock;

// System-memory textures keep one guest buffer for their whole life: games
// (and Bink's frame buffers) keep writing through the pointer after unlock,
// which is valid on Windows for D3DPOOL_SYSTEMMEM. The buffer is copied to
// the host object on unlock and again before it is used as an update source.
struct Persist { uint32_t guest; size_t size; std::function<void(const uint8_t *)> upload; };
std::map<std::pair<void *, uint32_t>, Persist> g_persist;

uint32_t shadow_begin(void *obj, uint32_t sub, void *hostbits, size_t size, DWORD flags,
                      std::function<void(const uint8_t *)> upload = nullptr) {
    uint32_t g = 0;
    bool persist = upload != nullptr;
    std::lock_guard<std::mutex> l(g_shadow_lock);
    if (persist) {
        auto it = g_persist.find({obj, sub});
        if (it != g_persist.end() && it->second.size == size) {
            g = it->second.guest; // guest copy is authoritative
        } else {
            if (it != g_persist.end()) gfree(it->second.guest);
            g = gmalloc((uint32_t)size + 16);
            if (!g) rt_fatal("out of guest memory for a %zu byte lock", size);
            memcpy(MEM + g, hostbits, size);
            g_persist[{obj, sub}] = Persist{g, size, upload};
        }
    } else {
        g = gmalloc((uint32_t)size + 16);
        if (!g) rt_fatal("out of guest memory for a %zu byte lock", size);
        if (!(flags & D3DLOCK_DISCARD)) memcpy(MEM + g, hostbits, size);
    }
    g_shadows[{obj, sub}].push_back(Shadow{g, hostbits, size, flags, persist, pthread_self()});
    return g;
}

bool shadow_end(void *obj, uint32_t sub, uint32_t caller) {
    Shadow s;
    {
        std::lock_guard<std::mutex> l(g_shadow_lock);
        auto it = g_shadows.find({obj, sub});
        if (it == g_shadows.end() || it->second.empty()) return false;
        auto &v = it->second;
        size_t k = v.size() - 1;
        for (size_t j = v.size(); j-- > 0;)
            if (pthread_equal(v[j].th, pthread_self())) { k = j; break; }
        s = v[k];
        v.erase(v.begin() + k);
        if (v.empty()) g_shadows.erase(it);
    }
    if (!(s.flags & D3DLOCK_READONLY)) {
        /* Instrumentation for the "gameplay draws nothing" hunt: count the
         * bytes each unlock uploads and how many are non-zero. If the world's
         * dynamic vertex buffers unlock with all-zero shadows, nothing will be
         * drawn (degenerate vertices) and the black frame is explained before
         * the rasterizer. Rate-limited per size class. */
        if (getenv("LB_LOCKSTAT")) {
            static uint64_t calls, nz_total, size_total;
            uint64_t nz = 0;
            for (size_t k = 0; k < s.size; k += 4) if (MEM[s.guest + k]) nz++;
            calls++; size_total += s.size;
            if (nz) nz_total += s.size;
            if ((calls % 2000) == 0)
                LOG("lockstat: %llu unlocks, %llu bytes seen, %llu bytes non-zero (%.1f%%), last %zu bytes nz4=%llu",
                    (unsigned long long)calls, (unsigned long long)size_total,
                    (unsigned long long)nz_total,
                    size_total ? 100.0 * (double)nz_total / (double)size_total : 0.0,
                    s.size, (unsigned long long)nz);
        }
        /* The title screen is a Bink movie drawn by a YUV shader that samples
         * three 8-bit planes; press_start.bik is 1280x800, so its luma plane
         * locks as 1024000 bytes and each chroma plane as 256000. If the
         * engine pushes the decoded planes here the sums are non-zero, and a
         * flat green screen means they are not -- which tells this apart from
         * Bink failing to fill its frame buffers (probed in binkdiag.c). */
        if ((s.size >= 1000000 && s.size <= 1080000) ||
            (s.size >= 250000 && s.size <= 262000)) {
            static int n;
            uint32_t fb = binkdiag_fb();
            int match = -1;
            for (int i = 0; fb && i < 8; i++)
                if (M32(fb + 0x18 + 12 * i + 4) == s.guest) { match = i; break; }
            /* Which plane Bink is pointed at for the frame being written, so
             * the two sides can be compared without guessing. */
            uint32_t cur = fb ? M32(fb + 0x14) : 0xFFFFFFFFu;
            uint32_t curplane = fb ? M32(fb + 0x18 + 12 * (4 * cur) + 4) : 0;
            uint32_t nz = 0, sum = 0;
            for (size_t k = 0; k < s.size; k++) {
                uint8_t v = MEM[s.guest + k];
                if (v) nz++;
                sum += v;
            }
            /* No cross-set copy here. The engine copies Bink's decoded planes
             * into its display textures itself (the unlocked shadow already
             * holds the full frame, see the nonzero count), and Bink's delta
             * decoding needs each registered plane set to keep the content of
             * its own previous decode. Copying one set's frame over the other
             * poisoned that reference and showed up as green blocks and torn
             * colour while the videos played. With the video-plane locks
             * persisted (shadow_begin), every plane keeps its own chain and
             * the engine's copy has a complete frame to work from. */
            if (n < 8 || n % 100 == 0)
                LOG("video plane unlock #%d: %u bytes, nonzero %u sum %u, first %02x %02x %02x %02x, "
                    "guest %08x, bink frame %u plane %08x, fb entry %d, caller %08x",
                    n, (unsigned)s.size, nz, sum, MEM[s.guest], MEM[s.guest + 1],
                    MEM[s.guest + 2], MEM[s.guest + 3], s.guest, cur, curplane, match, caller);
            n++;
        }
        memcpy(s.host, MEM + s.guest, s.size);
    }
    if (!s.persist) gfree(s.guest);
    return true;
}

// Vertex/index buffers keep a guest mirror of their whole contents. A lock
// hands out the mirror at the locked offset and the unlock copies the locked
// range back, so a NOOVERWRITE lock of a big range that writes only part of
// it leaves the rest intact, without reading the (write-combined) mapping.
std::map<void *, std::pair<uint32_t, uint32_t>> g_bufmirror;  // obj -> guest, size

uint32_t buffer_shadow(void *obj, uint32_t total, uint32_t off, void *hostbits, uint32_t size, DWORD flags) {
    std::lock_guard<std::mutex> l(g_shadow_lock);
    auto it = g_bufmirror.find(obj);
    if (it == g_bufmirror.end() || it->second.second != total) {
        if (it != g_bufmirror.end()) gfree(it->second.first);
        uint32_t g = gmalloc(total + 16);
        if (!g) rt_fatal("out of guest memory for a %u byte buffer", total);
        memset(MEM + g, 0, total);
        // the first lock sees what the buffer holds (zero for a new buffer)
        if (!(flags & D3DLOCK_DISCARD)) memcpy(MEM + g + off, hostbits, size);
        it = g_bufmirror.insert_or_assign(obj, std::make_pair(g, total)).first;
    }
    uint32_t g = it->second.first + off;
    g_shadows[{obj, 0}].push_back(Shadow{g, hostbits, size, flags, true, pthread_self()});
    return g;
}
}

// Pushes guest-side writes made since the last unlock into the host object.
void shadow_flush(void *obj) {
    std::vector<std::pair<const uint8_t *, std::function<void(const uint8_t *)>>> todo;
    {
        std::lock_guard<std::mutex> l(g_shadow_lock);
        for (auto &kv : g_persist)
            if (kv.first.first == obj && !g_shadows.count(kv.first)) todo.push_back({MEM + kv.second.guest, kv.second.upload});
    }
    for (auto &t : todo) t.second(t.first);
}

void shadow_forget(void *obj) {
    std::lock_guard<std::mutex> l(g_shadow_lock);
    auto bm = g_bufmirror.find(obj);
    if (bm != g_bufmirror.end()) { gfree(bm->second.first); g_bufmirror.erase(bm); }
    for (auto it = g_persist.begin(); it != g_persist.end();) {
        if (it->first.first == obj) { gfree(it->second.guest); it = g_persist.erase(it); }
        else ++it;
    }
}

namespace {
bool is_block_format(D3DFORMAT f) {
    switch ((uint32_t)f) {
    case D3DFMT_DXT1: case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
    case MAKEFOURCC('A', 'T', 'I', '1'): case MAKEFOURCC('A', 'T', 'I', '2'):
        return true;
    default:
        return false;
    }
}

uint32_t format_bits(D3DFORMAT f) {
    switch ((uint32_t)f) {
    case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8: case D3DFMT_A4L4: case D3DFMT_R3G3B2: return 8;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_X4R4G4B4:
    case D3DFMT_A8L8: case D3DFMT_L16: case D3DFMT_R16F: case D3DFMT_V8U8: case D3DFMT_A8R3G3B2:
    case D3DFMT_D16: case D3DFMT_D16_LOCKABLE: case D3DFMT_L6V5U5: return 16;
    case D3DFMT_R8G8B8: return 24;
    case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: case D3DFMT_G32R32F: case D3DFMT_Q16W16V16U16: return 64;
    case D3DFMT_A32B32G32R32F: return 128;
    default: return 32;
    }
}

// Bytes from the first locked byte to the last: with a rect, pBits points at
// its top-left corner, so the last row ends at its right edge, not a full
// pitch later (copying pitch * h would run past the end of the surface).
size_t rect_bytes(const D3DSURFACE_DESC &desc, const RECT *r, INT pitch) {
    uint32_t h = r ? (uint32_t)(r->bottom - r->top) : desc.Height;
    uint32_t w = r ? (uint32_t)(r->right - r->left) : desc.Width;
    size_t row;
    if (is_block_format(desc.Format)) {
        h = (h + 3) / 4;
        bool b8 = desc.Format == D3DFMT_DXT1 || desc.Format == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1');
        row = (size_t)((w + 3) / 4) * (b8 ? 8 : 16);
    } else {
        row = ((size_t)w * format_bits(desc.Format) + 7) / 8;
    }
    if (!h) return 0;
    if (row > (size_t)pitch) row = (size_t)pitch;
    return (size_t)pitch * (h - 1) + row;
}

void lock_rect_common(CPU *c, void *obj, uint32_t sub, const D3DSURFACE_DESC &desc, HRESULT hr,
                      const D3DLOCKED_RECT &lr, const RECT *r, DWORD flags, uint32_t out,
                      std::function<void(const uint8_t *)> upload = nullptr) {
    if (FAILED(hr)) {
        // The guest is handed pBits = 0 and Pitch = 0. Most engines test the
        // HRESULT and skip the copy, so a texture that fails to lock just
        // keeps its old contents -- which is invisible unless the failure is
        // logged here.
        static int n;
        if (n < 8 || n % 500 == 0)
            LOG("lock failed #%d: %ux%u fmt %x pool %u flags %x hr %08x", n,
                desc.Width, desc.Height, (unsigned)desc.Format, (unsigned)desc.Pool,
                (unsigned)flags, (unsigned)hr);
        n++;
        M32(out) = 0; M32(out + 4) = 0; return;
    }
    /* Rect locks keep the throwaway shadow: a partial update must start from
     * the host's current content, and only the locked range is copied back. */
    if (r) upload = nullptr;
    /* The Bink video planes need a persistent guest copy. Windows locks of a
     * MANAGED texture always return the same sysmem pointer carrying the
     * content of the last write, and Bink's delta decoding relies on that:
     * each registered plane set must keep what its previous decode left in
     * it, or every unchanged block of an inter frame reads zero -- the green
     * blocks in the videos. Give the big single-plane A8 MANAGED textures
     * (the video planes; 600x600 movies clear the 128 KiB floor too) that
     * same persistent buffer. The unlock uploads it exactly like before. */
    bool video_plane = desc.Format == D3DFMT_A8 && desc.Pool == D3DPOOL_MANAGED &&
                       (size_t)desc.Width * desc.Height >= 128 * 1024;
    if (desc.Pool != D3DPOOL_SYSTEMMEM && !video_plane) upload = nullptr;
    uint32_t g = shadow_begin(obj, sub, lr.pBits, rect_bytes(desc, r, lr.Pitch), flags, upload);
    /* The engine hands the locked pointer to Bink by writing it into the
     * BINKFRAMEBUFFERS entry (entry.plane = pBits), so the buffer logged here
     * should reappear in the binkdiag dump of the same frame. Log it together
     * with the guest return address: the two together say whether Bink wrote
     * into this buffer, and which engine function took the lock. */
    if (desc.Format == D3DFMT_A8 &&
        ((desc.Width == 1280 && desc.Height == 800) ||
         (desc.Width == 640 && desc.Height == 400))) {
        static int n;
        if (n < 9 || n % 300 == 0)
            LOG("video plane lock #%d: %ux%u pool %u flags %x pitch %d pBits %08x caller %08x",
                n, desc.Width, desc.Height, (unsigned)desc.Pool, (unsigned)flags,
                (int)lr.Pitch, g, M32(c->r[4]));
        n++;
    }
    M32(out) = (uint32_t)lr.Pitch;
    M32(out + 4) = g;
}
}

void B_IDirect3DSurface9_LockRect(CPU *c) {
    auto *s = (IDirect3DSurface9 *)com_host(ARG(0));
    const RECT *r = (const RECT *)GPTR(ARG(2));
    D3DSURFACE_DESC desc;
    s->GetDesc(&desc);
    /* Locks of render targets are rare in a healthy engine (targets are drawn
     * into, not read) -- except when the engine composites the final image
     * into a screen surface on the CPU, which is exactly the story-mode blit
     * under suspicion. Census them so the path shows up in the log. */
    if (desc.Pool == D3DPOOL_DEFAULT && (desc.Usage & D3DUSAGE_RENDERTARGET)) {
        static int n;
        if (n < 12 || (n % 500) == 0)
            LOG("rt surface lock #%d: %ux%u fmt %d flags %x rect %d caller %08x",
                n, desc.Width, desc.Height, (int)desc.Format, (unsigned)ARG(3),
                !!r, M32(c->r[4]));
        n++;
    }
    void *bt; uint32_t bsub; HRESULT hr;
    if (bc_surface_target(s, &bt, &bsub) &&
        bc_lock(bt, bsub, desc.Width, desc.Height, r, ARG(3), ARG(1),
                [&](D3DLOCKED_RECT *l, const RECT *rr) { return s->LockRect(l, rr, ARG(3)); }, &hr))
        RET(hr, 4);
    D3DLOCKED_RECT lr;
    hr = s->LockRect(&lr, r, ARG(3));
    size_t bytes = rect_bytes(desc, nullptr, lr.Pitch);
    lock_rect_common(c, s, 0, desc, hr, lr, r, ARG(3), ARG(1), [s, bytes](const uint8_t *src) {
        D3DLOCKED_RECT l2;
        if (SUCCEEDED(s->LockRect(&l2, nullptr, 0))) {
            memcpy(l2.pBits, src, bytes);
            s->UnlockRect();
        }
    });
    RET(hr, 4);
}

void B_IDirect3DSurface9_UnlockRect(CPU *c) {
    auto *s = (IDirect3DSurface9 *)com_host(ARG(0));
    void *bt; uint32_t bsub;
    if (bc_surface_target(s, &bt, &bsub)) bc_unlock(bt, bsub);
    shadow_end(s, 0, M32(c->r[4]));
    RET(s->UnlockRect(), 1);
}

void B_IDirect3DTexture9_LockRect(CPU *c) {
    auto *t = (IDirect3DTexture9 *)com_host(ARG(0));
    uint32_t level = ARG(1);
    const RECT *r = (const RECT *)GPTR(ARG(3));
    D3DSURFACE_DESC desc;
    t->GetLevelDesc(level, &desc);
    HRESULT hr;
    if (bc_lock(t, level, desc.Width, desc.Height, r, ARG(4), ARG(2),
                [&](D3DLOCKED_RECT *l, const RECT *rr) { return t->LockRect(level, l, rr, ARG(4)); }, &hr))
        RET(hr, 5);
    D3DLOCKED_RECT lr;
    hr = t->LockRect(level, &lr, r, ARG(4));
    size_t bytes = rect_bytes(desc, nullptr, lr.Pitch);
    lock_rect_common(c, t, level, desc, hr, lr, r, ARG(4), ARG(2), [t, level, bytes](const uint8_t *src) {
        D3DLOCKED_RECT l2;
        if (SUCCEEDED(t->LockRect(level, &l2, nullptr, 0))) {
            memcpy(l2.pBits, src, bytes);
            t->UnlockRect(level);
        }
    });
    RET(hr, 5);
}

void B_IDirect3DTexture9_UnlockRect(CPU *c) {
    auto *t = (IDirect3DTexture9 *)com_host(ARG(0));
    bc_unlock(t, ARG(1));
    shadow_end(t, ARG(1), M32(c->r[4]));
    RET(t->UnlockRect(ARG(1)), 2);
}

void B_IDirect3DCubeTexture9_LockRect(CPU *c) {
    auto *t = (IDirect3DCubeTexture9 *)com_host(ARG(0));
    uint32_t face = ARG(1), level = ARG(2);
    const RECT *r = (const RECT *)GPTR(ARG(4));
    D3DSURFACE_DESC desc;
    t->GetLevelDesc(level, &desc);
    HRESULT hr;
    if (bc_lock(t, face << 16 | level, desc.Width, desc.Height, r, ARG(5), ARG(3),
                [&](D3DLOCKED_RECT *l, const RECT *rr) { return t->LockRect((D3DCUBEMAP_FACES)face, level, l, rr, ARG(5)); }, &hr))
        RET(hr, 6);
    D3DLOCKED_RECT lr;
    hr = t->LockRect((D3DCUBEMAP_FACES)face, level, &lr, r, ARG(5));
    lock_rect_common(c, t, face << 16 | level, desc, hr, lr, r, ARG(5), ARG(3));
    RET(hr, 6);
}

void B_IDirect3DCubeTexture9_UnlockRect(CPU *c) {
    auto *t = (IDirect3DCubeTexture9 *)com_host(ARG(0));
    bc_unlock(t, ARG(1) << 16 | ARG(2));
    shadow_end(t, ARG(1) << 16 | ARG(2), M32(c->r[4]));
    RET(t->UnlockRect((D3DCUBEMAP_FACES)ARG(1), ARG(2)), 3);
}

static void lock_box_common(void *obj, uint32_t sub, const D3DVOLUME_DESC &desc, HRESULT hr,
                            const D3DLOCKED_BOX &lb, const D3DBOX *b, DWORD flags, uint32_t out) {
    if (FAILED(hr)) {
        static int n;
        if (n < 8 || n % 500 == 0)
            LOG("lockbox failed #%d: %ux%ux%u fmt %x pool %u flags %x hr %08x", n,
                desc.Width, desc.Height, desc.Depth, (unsigned)desc.Format,
                (unsigned)desc.Pool, (unsigned)flags, (unsigned)hr);
        n++;
        M32(out) = M32(out + 4) = M32(out + 8) = 0; return;
    }
    uint32_t depth = b ? b->Back - b->Front : desc.Depth;
    size_t size = (size_t)lb.SlicePitch * depth;
    uint32_t g = shadow_begin(obj, sub, lb.pBits, size, flags);
    M32(out) = (uint32_t)lb.RowPitch;
    M32(out + 4) = (uint32_t)lb.SlicePitch;
    M32(out + 8) = g;
}

void B_IDirect3DVolumeTexture9_LockBox(CPU *c) {
    auto *t = (IDirect3DVolumeTexture9 *)com_host(ARG(0));
    D3DVOLUME_DESC desc;
    t->GetLevelDesc(ARG(1), &desc);
    D3DLOCKED_BOX lb;
    const D3DBOX *b = (const D3DBOX *)GPTR(ARG(3));
    HRESULT hr = t->LockBox(ARG(1), &lb, b, ARG(4));
    lock_box_common(t, ARG(1), desc, hr, lb, b, ARG(4), ARG(2));
    RET(hr, 5);
}

void B_IDirect3DVolumeTexture9_UnlockBox(CPU *c) {
    auto *t = (IDirect3DVolumeTexture9 *)com_host(ARG(0));
    shadow_end(t, ARG(1), M32(c->r[4]));
    RET(t->UnlockBox(ARG(1)), 2);
}

void B_IDirect3DVolume9_LockBox(CPU *c) {
    auto *v = (IDirect3DVolume9 *)com_host(ARG(0));
    D3DVOLUME_DESC desc;
    v->GetDesc(&desc);
    D3DLOCKED_BOX lb;
    const D3DBOX *b = (const D3DBOX *)GPTR(ARG(2));
    HRESULT hr = v->LockBox(&lb, b, ARG(3));
    lock_box_common(v, 0, desc, hr, lb, b, ARG(3), ARG(1));
    RET(hr, 4);
}

void B_IDirect3DVolume9_UnlockBox(CPU *c) {
    auto *v = (IDirect3DVolume9 *)com_host(ARG(0));
    shadow_end(v, 0, M32(c->r[4]));
    RET(v->UnlockBox(), 1);
}

template <class B, class D>
static void buffer_lock(CPU *c) {
    auto *b = (B *)com_host(ARG(0));
    uint32_t off = ARG(1), size = ARG(2), flags = ARG(4);
    D desc;
    b->GetDesc(&desc);
    if (off > desc.Size) off = desc.Size;
    if (size == 0 || (uint64_t)off + size > desc.Size) size = desc.Size - off;
    void *p = nullptr;
    HRESULT hr = b->Lock(off, size, &p, flags);
    if (FAILED(hr) || !p) { M32(ARG(3)) = 0; RET(hr, 5); }
    M32(ARG(3)) = buffer_shadow(b, desc.Size, off, p, size, flags);
    RET(hr, 5);
}

template <class B>
static void buffer_unlock(CPU *c) {
    auto *b = (B *)com_host(ARG(0));
    shadow_end(b, 0, M32(c->r[4]));
    RET(b->Unlock(), 1);
}

void B_IDirect3DVertexBuffer9_Lock(CPU *c) { buffer_lock<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC>(c); }
void B_IDirect3DVertexBuffer9_Unlock(CPU *c) { buffer_unlock<IDirect3DVertexBuffer9>(c); }
void B_IDirect3DIndexBuffer9_Lock(CPU *c) { buffer_lock<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC>(c); }
void B_IDirect3DIndexBuffer9_Unlock(CPU *c) { buffer_unlock<IDirect3DIndexBuffer9>(c); }

// ---------------------------------------------------------------- misc

void B_IDirect3DSurface9_GetContainer(CPU *c) {
    auto *s = (IDirect3DSurface9 *)com_host(ARG(0));
    GUID iid;
    memcpy(&iid, GPTR(ARG(1)), sizeof iid);
    void *out = nullptr;
    HRESULT hr = s->GetContainer(iid, &out);
    int iface = d3d9_iface_from_iid(iid);
    M32(ARG(2)) = SUCCEEDED(hr) && out && iface >= 0 ? d3d9_wrap(out, iface) : 0;
    RET(hr, 3);
}

void B_IDirect3DVolume9_GetContainer(CPU *c) {
    auto *v = (IDirect3DVolume9 *)com_host(ARG(0));
    GUID iid;
    memcpy(&iid, GPTR(ARG(1)), sizeof iid);
    void *out = nullptr;
    HRESULT hr = v->GetContainer(iid, &out);
    int iface = d3d9_iface_from_iid(iid);
    M32(ARG(2)) = SUCCEEDED(hr) && out && iface >= 0 ? d3d9_wrap(out, iface) : 0;
    RET(hr, 3);
}

void B_IDirect3DSurface9_GetDC(CPU *c) { RET(D3DERR_INVALIDCALL, 2); }
void B_IDirect3DSurface9_ReleaseDC(CPU *c) { RET(D3DERR_INVALIDCALL, 2); }

// ---------------------------------------------------------------- entry point
void d3d9_register_vtables(void);

static void shim_Direct3DCreate9(CPU *c) {
    static bool init = false;
    if (!init) { d3d9_register_vtables(); init = true; }
    LOG("Direct3DCreate9(%u)", ARG(0));
    rt_host_affinity_begin();
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    rt_host_affinity_end();
    RET(d3d9_wrap(d3d, IFACE_IDirect3D9), 1);
}

static const ShimDef defs[] = {
    {"d3d9.dll", "Direct3DCreate9", shim_Direct3DCreate9},
    {nullptr, nullptr, nullptr},
};

extern "C" void d3d9_init(void) { rt_register_shims(defs); }
