// Far Cry 2 — touch controls and contextual HUD.
//
// Unlike runtime/touch.cpp (the generic overlay inherited from USM/Batman, which
// presses a virtual XInput pad and even writes other games' globals), this file
// is FC2-specific:
//
//   * It reads the game's own state to know the context — a cutscene (a Bink
//     video is open), the pause menu, in-game or in-vehicle — and draws only the
//     controls that make sense there. In a cutscene, a single "skip" control;
//     in gameplay, movement/camera/actions; in a menu, only vertical navigation
//     and confirm.
//
//   * Gameplay controls are delivered through the virtual XInput pad. In menu
//     context, taps outside the HUD buttons drive the game's virtual mouse
//     cursor, so native widgets such as Apply remain directly tappable.
//
// Everything here is additive and can be switched off; the generic overlay and
// the DXVK path are untouched.

#include "d3d9_bridge.h"
#include "art.h"
#include <SDL2/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>

extern "C" {
// Real game state, read from the port's own globals and the video tracker.
int  binkdiag_video_active(void);
void binkdiag_set_skip_opening(int enabled);
void platform_vk_set(uint32_t dik, int down);
void platform_mouse_add(int dx, int dy);
void platform_mouse_take(int *dx, int *dy);
void platform_window_size(int *w, int *h);
void user32_screen(int *w, int *h);
void user32_cursor_set(int x, int y);
void user32_pointer_fingers(int n);
void input_set_virtual(uint16_t buttons, int16_t lx, int16_t ly, int16_t rx, int16_t ry,
                       uint8_t lt, uint8_t rt);
void input_set_nintendo(int enabled);
extern char g_save_dir[1024];
}

namespace {

// ---------------------------------------------------------------- context ---
enum class Ctx { Boot, Cutscene, Menu, Game, Vehicle };

// Menu/boot is detected by the frame the engine composes: a menu frame has a
// handful of draws, a world frame has hundreds. Measured on this port (see
// docs/TESTED.md): front end ~25 draws, gameplay ~1100. 200 is clear of both.
const uint32_t MENU_MAX_DRAWS = 200;
// Context hysteresis: the context must hold this many frames before it flips,
// so a fade or a single heavy HUD frame cannot make the controls flicker.
const int CTX_HOLD = 12;

Ctx g_ctx = Ctx::Boot;
Ctx g_ctx_prev = Ctx::Boot;
int g_ctx_frames;

bool touch_on = true;      // from touch.cfg, first field
bool hud_ctx = true;       // contextual HUD (vs. always show gameplay controls)

// --------------------------------------------------------------- bindings ---
// Far Cry 2 reads gameplay input through XInput only: every poll goes to
// XInputGetState(0) (proven with the engine-caller probe: the game calls it
// from 0x102C7A77 and never touches DirectInput/win32 keyboard in-game). So
// the *engine-level* way to deliver touch is the virtual XInput pad the port
// already exposes (runtime/input.c -> input_set_virtual). Each on-screen
// control sets the XInput button/trigger/axis the game's own action map binds;
// no fake keystrokes are involved.
//
// btn: XInput button mask; trig: 0 none, 1 LT, 2 RT.
enum Act {
    A_Fire, A_Aim, A_Reload, A_Jump, A_Crouch, A_Sprint, A_Use, A_Melee,
    A_Grenade, A_Weapon, A_Map, A_Journal, A_Syringe, A_Zoom, A_Skip, A_Pause,
    A_Up, A_Down, A_Left, A_Right, A_Confirm, A_Back, A_Count
};
struct Bind { const char *key; const char *label; uint16_t btn; uint8_t trig; };
const Bind k_bind[A_Count] = {
    {"fire",    "Atirar",        0x0000, 2},  // RT
    {"aim",     "Mirar",         0x0000, 1},  // LT
    {"reload",  "Recarregar/usar",0x4000, 0},  // X (reload/use action in the game map)
    {"jump",    "Pular",         0x1000, 0},  // A
    {"crouch",  "Agachar",       0x2000, 0},  // B
    {"sprint",  "Correr",        0x0040, 0},  // L3
    {"use",     "Usar",          0x4000, 0},  // X (context-sensitive reload/use)
    {"melee",   "Corpo a corpo", 0x0200, 0},  // RB
    {"grenade", "Granada",       0x0200, 0},  // RB
    {"weapon",  "Trocar arma",   0x8000, 0},  // Y
    {"map",     "Mapa",          0x0020, 0},  // Back
    {"journal", "Diário",        0x0080, 0},  // Right thumb
    {"syringe", "Seringa",       0x0100, 0},  // LB / heal
    {"zoom",    "Zoom",          0x0001, 0},  // D-pad up
    {"skip",    "Pular cena",    0x1010, 0},  // A + Start (movie skip / press-any-key)
    {"pause",   "Pausar",        0x0010, 0},  // Start
    {"up",      "Cima",          0x0001, 0},
    {"down",    "Baixo",         0x0002, 0},
    {"left",    "Esquerda",      0x0004, 0},
    {"right",   "Direita",       0x0008, 0},
    {"confirm", "Confirmar",     0x1000, 0},  // A
    {"back",    "Voltar",        0x2000, 0},  // B
};

// Which actions the HUD offers in each context (the whole point of a
// *contextual* HUD: a cutscene shows only "skip", a menu only nav+confirm).
struct Layout { Act act; float x, y, r; };  // x,y in 0..1, r in screen-height units
struct ContextLayout { const Layout *items; int n; };
const Layout k_cutscene[] = { {A_Skip, 0.50f, 0.90f, 0.075f} };
const Layout k_menu[] = {
    {A_Up, 0.10f, 0.55f, 0.050f}, {A_Down, 0.10f, 0.70f, 0.050f},
    {A_Confirm, 0.88f, 0.82f, 0.070f}, {A_Back, 0.88f, 0.62f, 0.055f},
};
const Layout k_game[] = {
    {A_Fire, 0.86f, 0.34f, 0.088f}, {A_Aim, 0.64f, 0.30f, 0.072f},
    {A_Reload, 0.55f, 0.68f, 0.070f}, {A_Jump, 0.70f, 0.82f, 0.070f},
    {A_Crouch, 0.86f, 0.68f, 0.070f},
    {A_Grenade, 0.86f, 0.13f, 0.052f}, {A_Syringe, 0.64f, 0.11f, 0.052f},
    {A_Sprint, 0.14f, 0.48f, 0.050f}, {A_Weapon, 0.70f, 0.54f, 0.070f},
    {A_Map, 0.62f, 0.08f, 0.046f}, {A_Journal, 0.14f, 0.08f, 0.046f},
    {A_Pause, 0.38f, 0.08f, 0.046f},
};
const Layout k_vehicle[] = {
    {A_Use, 0.70f, 0.82f, 0.070f}, {A_Fire, 0.86f, 0.34f, 0.088f},
    {A_Pause, 0.38f, 0.08f, 0.046f},
};

void ctx_items(Ctx c, const Layout **out, int *n) {
    switch (c) {
    case Ctx::Cutscene: *out = k_cutscene; *n = 1; break;
    case Ctx::Menu:     *out = k_menu;     *n = 4; break;
    case Ctx::Vehicle:  *out = k_vehicle;  *n = 3; break;
    default:            *out = k_game;     *n = (int)(sizeof k_game / sizeof k_game[0]); break;
    }
}

// The stick (movement) and camera zone only exist where the game wants them.
bool ctx_has_stick(Ctx c)    { return c == Ctx::Game || c == Ctx::Vehicle; }
bool ctx_has_camera(Ctx c)   { return c == Ctx::Game || c == Ctx::Vehicle; }
Ctx control_context() {
    // Keep game controls available in menus only when the user opts out of
    // the contextual HUD; the default menu layout leaves widgets like Apply clear.
    return !hud_ctx && g_ctx == Ctx::Menu ? Ctx::Game : g_ctx;
}

// --------------------------------------------------------------- detection --
Ctx detect_context() {
    if (binkdiag_video_active() > 0) return Ctx::Cutscene;
    uint32_t d = d3d9_last_frame_draws();
    if (d < MENU_MAX_DRAWS) return Ctx::Menu;
    // In-vehicle and normal gameplay share the draw count; the engine's own
    // "in vehicle" action map (ActionMapInVehicle) is the real signal and will
    // be read once its address is resolved. Until then, gameplay.
    return Ctx::Game;
}

void ctx_tick() {
    Ctx want = detect_context();
    if (want == g_ctx) { g_ctx_frames = 0; return; }
    if (++g_ctx_frames < CTX_HOLD) return;
    g_ctx_prev = g_ctx;
    g_ctx = want;
    g_ctx_frames = 0;
    LOG("touch: context -> %s", g_ctx == Ctx::Cutscene ? "cutscene" :
        g_ctx == Ctx::Menu ? "menu" : g_ctx == Ctx::Vehicle ? "vehicle" : "game");
}

// ---------------------------------------------------------------- fingers ---
struct Finger {
    SDL_FingerID id; bool used;
    int act;              // index into k_bind, or -1
    bool stick, camera, pointer;
    float x, y;           // normalised
    float sx, sy;         // stick origin (normalised)
};
Finger g_f[10];
float g_stick_x, g_stick_y;
float g_aspect = 16.f / 9.f;
uint32_t g_touch_ms;

void menu_pointer(float x, float y) {
    int w = 0, h = 0;
    user32_screen(&w, &h);
    if (w <= 0 || h <= 0) return;
    if (x < 0) x = 0; else if (x > 1) x = 1;
    if (y < 0) y = 0; else if (y > 1) y = 1;
    user32_cursor_set((int)(x * (w - 1) + 0.5f), (int)(y * (h - 1) + 0.5f));
}

void sync_pointer_fingers() {
    int n = 0;
    for (auto &f : g_f) if (f.used && f.pointer) n++;
    user32_pointer_fingers(n);
}

const float STICK_CX = 0.20f, STICK_CY = 0.70f, STICK_R = 0.16f;

void hit_test(float x, float y, int *act, bool *stick, bool *camera) {
    *act = -1; *stick = false; *camera = false;
    Ctx cc = control_context();
    const Layout *items; int n;
    ctx_items(cc, &items, &n);
    for (int i = 0; i < n; i++) {
        float dx = (x - items[i].x) * g_aspect, dy = y - items[i].y, r = items[i].r * 1.35f;
        if (dx * dx + dy * dy < r * r) { *act = items[i].act; return; }
    }
    if (ctx_has_stick(cc) && x < 0.45f) { *stick = true; return; }
    if (ctx_has_camera(cc) && x >= 0.45f) { *camera = true; }
}

void apply_input() {
    // Deliver the touch as the virtual XInput pad the engine polls. This is
    // the engine-level path: the game's own action maps turn these standard
    // XInput controls into in-game actions, so the buttons stay correct even
    // if the player has rebound keys in Options.
    uint16_t b = 0;
    uint8_t lt = 0, rt = 0;
    for (auto &f : g_f) {
        if (!f.used || f.act < 0) continue;
        b |= k_bind[f.act].btn;
        if (k_bind[f.act].trig == 1) lt = 255;
        if (k_bind[f.act].trig == 2) rt = 255;
    }
    // Movement stick -> left analog; camera drag -> right analog (the engine
    // reads the right stick as look, same as a real pad).
    float sx = 0, sy = 0;
    for (auto &f : g_f) {
        if (!f.used || !f.stick) continue;
        sx = (f.x - f.sx) * g_aspect / STICK_R;
        sy = (f.y - f.sy) / STICK_R;
        float l = std::sqrt(sx * sx + sy * sy);
        if (l > 1) { sx /= l; sy /= l; }
    }
    int rx = 0, ry = 0;
    for (auto &f : g_f) {
        if (!f.used || !f.camera) continue;
        /* Absolute deflection from where the finger landed, like a real right
         * stick: holding it deflected turns the camera continuously and it
         * recentres when the finger lifts. Mouse deltas only lasted one event,
         * so a finger that stopped moving stopped turning and the camera felt
         * dead. */
        float cx = (f.x - f.sx) * g_aspect / STICK_R;
        float cy = (f.y - f.sy) / STICK_R;
        float l = std::sqrt(cx * cx + cy * cy);
        if (l > 1) { cx /= l; cy /= l; }
        rx = (int)(cx * 32767);
        ry = (int)(-cy * 32767);
    }
    if (rx > 32767) rx = 32767; if (rx < -32767) rx = -32767;
    if (ry > 32767) ry = 32767; if (ry < -32767) ry = -32767;
    input_set_virtual(b, (int16_t)(sx * 32767), (int16_t)(-sy * 32767),
                      (int16_t)rx, (int16_t)ry, lt, rt);
    g_stick_x = sx; g_stick_y = sy;
    {   /* diagnostic: the XInput state the touch is pushing into the engine */
        static uint16_t last_b; static uint8_t last_t;
        uint8_t t = (lt ? 1 : 0) | (rt ? 2 : 0);
        if (b != last_b || t != last_t) {
            last_b = b; last_t = t;
            LOG("touch: virtual pad buttons=%04x trig=%u", b, t);
        }
    }
}

} // namespace

extern "C" void fc2_touch_handle_event(const SDL_Event *e) {
    if (!touch_on) return;
    float x, y; SDL_FingerID id; bool down = false, up = false;
    switch (e->type) {
    case SDL_FINGERDOWN: down = true; /* fallthrough */
    case SDL_FINGERMOTION:
        x = e->tfinger.x; y = e->tfinger.y; id = e->tfinger.fingerId; break;
    case SDL_FINGERUP:
        up = true; x = e->tfinger.x; y = e->tfinger.y; id = e->tfinger.fingerId; break;
#ifndef __ANDROID__
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: case SDL_MOUSEMOTION: {
        int w, h;
        SDL_GetWindowSize(SDL_GetWindowFromID(e->button.windowID), &w, &h);
        if (e->type == SDL_MOUSEMOTION && !(e->motion.state & SDL_BUTTON_LMASK)) return;
        x = (float)(e->type == SDL_MOUSEMOTION ? e->motion.x : e->button.x) / w;
        y = (float)(e->type == SDL_MOUSEMOTION ? e->motion.y : e->button.y) / h;
        id = 1; down = e->type == SDL_MOUSEBUTTONDOWN; up = e->type == SDL_MOUSEBUTTONUP;
        break;
    }
#endif
    default: return;
    }
    g_touch_ms = SDL_GetTicks();
    Finger *f = nullptr;
    for (auto &g : g_f) if (g.used && g.id == id) f = &g;
    if (down && !f) {
        for (auto &g : g_f) if (!g.used) { f = &g; break; }
        if (!f) return;
        f->used = true; f->id = id; f->x = x; f->y = y; f->sx = x; f->sy = y;
        bool st, cam;
        hit_test(x, y, &f->act, &st, &cam);
        f->stick = st; f->camera = cam;
#ifdef __ANDROID__
        // In menus, taps outside our control circles click the game's own UI.
        // A virtual navigation button remains XInput-only and cannot double-click.
        f->pointer = g_ctx == Ctx::Menu && f->act < 0 && !st && !cam;
#else
        f->pointer = false;
#endif
    }
    if (!f) return;
    f->x = x; f->y = y;
    if (f->pointer) menu_pointer(x, y);
    if (up) f->used = false;
    sync_pointer_fingers();
    apply_input();
}

extern "C" int fc2_touch_available(void) {
#ifdef __ANDROID__
    return 1;
#else
    const char *e = getenv("LB_TOUCH");
    return e && atoi(e);
#endif
}

// ---------------------------------------------------------------- drawing ---
namespace {
IDirect3DTexture9 *g_tex;
IDirect3DStateBlock9 *g_state;

struct Vtx { float x, y, z, w; uint32_t color; float u, v; };

void make_disc(IDirect3DDevice9 *d) {
    const int N = 64;
    if (FAILED(d->CreateTexture(N, N, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_tex, nullptr))) return;
    D3DLOCKED_RECT lr;
    if (FAILED(g_tex->LockRect(0, &lr, nullptr, 0))) return;
    for (int y = 0; y < N; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
        for (int x = 0; x < N; x++) {
            float dx = (x + 0.5f) / N * 2 - 1, dy = (y + 0.5f) / N * 2 - 1;
            float r = std::sqrt(dx * dx + dy * dy);
            float a = r > 1 ? 0 : r > 0.86f ? 1 - (r - 0.86f) / 0.14f * 0.3f : 0.45f;
            if (r > 0.97f) a *= (1 - r) / 0.03f;
            row[x] = (uint32_t)(a * 255) << 24 | 0xFFFFFF;
        }
    }
    g_tex->UnlockRect(0);
}

void quad(Vtx *v, float cx, float cy, float r, float w, float h, uint32_t color, float u0=0, float v0=0, float u1=1, float v1=1) {
    float px = cx * w, py = cy * h, s = r * h;
    Vtx q[4] = {{px - s, py - s, 0, 1, color, u0, v0}, {px + s, py - s, 0, 1, color, u1, v0},
                {px - s, py + s, 0, 1, color, u0, v1}, {px + s, py + s, 0, 1, color, u1, v1}};
    v[0] = q[0]; v[1] = q[1]; v[2] = q[2];
    v[3] = q[2]; v[4] = q[1]; v[5] = q[3];
}

// ---- icon textures: one PNG per action (hud_<action>_off/on.png) -----------
// The artist's pack lives in <game>/port/icons (or port itself). Each file is a
// 256x256 RGBA PNG. Missing art just falls back to the plain disc.
IDirect3DTexture9 *g_icon[A_Count][2];   // [action][0=off 1=on]
// Special, non-action art: the stick base and knob (always on).
enum { SP_STICK, SP_KNOB, SP_COUNT };
IDirect3DTexture9 *g_special[SP_COUNT][2];
bool g_icons_tried;

IDirect3DTexture9 *load_one(IDirect3DDevice9 *d, const char *dir, const char *file) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    FILE *f = fopen(path, "rb");
    if (!f) return nullptr;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (1 << 24)) { fclose(f); return nullptr; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    size_t got = buf ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    if (!buf || got != (size_t)sz) { free(buf); return nullptr; }
    int iw = 0, ih = 0;
    uint8_t *px = png_decode(buf, (size_t)sz, &iw, &ih);
    free(buf);
    if (!px || iw <= 0 || ih <= 0) { free(px); return nullptr; }
    IDirect3DTexture9 *t = nullptr;
    const int N = 256;
    if (FAILED(d->CreateTexture(N, N, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)) || !t) {
        free(px); return nullptr;
    }
    D3DLOCKED_RECT lr;
    if (FAILED(t->LockRect(0, &lr, nullptr, 0))) { t->Release(); free(px); return nullptr; }
    for (int y = 0; y < N; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
        int sy = (int)((int64_t)y * ih / N);
        for (int x = 0; x < N; x++) {
            int sx = (int)((int64_t)x * iw / N);
            const uint8_t *s = px + ((size_t)sy * iw + sx) * 4;
            row[x] = (uint32_t)s[3] << 24 | (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
        }
    }
    t->UnlockRect(0);
    free(px);
    return t;
}

void load_icons(IDirect3DDevice9 *d) {
    g_icons_tried = true;
    std::string port(g_save_dir);
    size_t l = port.size();
    if (l > 5 && port.compare(l - 5, 5, "/save") == 0) port.resize(l - 5);
    const char *dirs[3] = { nullptr, nullptr, nullptr };
    std::string a = port + "/icons", b = port;
    dirs[0] = a.c_str(); dirs[1] = b.c_str(); dirs[2] = "icons";
    int found = 0;
    for (int a2 = 0; a2 < A_Count; a2++) {
        for (int on = 0; on < 2; on++) {
            char file[64];
            snprintf(file, sizeof file, "hud_%s_%s.png", k_bind[a2].key, on ? "on" : "off");
            for (int di = 0; di < 3 && !g_icon[a2][on]; di++) {
                if (!dirs[di]) continue;
                g_icon[a2][on] = load_one(d, dirs[di], file);
                if (g_icon[a2][on]) found++;
            }
        }
    }
    static const char *const special[SP_COUNT] = {"stick", "stick_knob"};
    for (int s2 = 0; s2 < SP_COUNT; s2++) {
        for (int on = 0; on < 2; on++) {
            char file[64];
            snprintf(file, sizeof file, "hud_%s_%s.png", special[s2], on ? "on" : "off");
            for (int di = 0; di < 3 && !g_special[s2][on]; di++) {
                if (!dirs[di]) continue;
                g_special[s2][on] = load_one(d, dirs[di], file);
                if (g_special[s2][on]) found++;
            }
        }
    }
    LOG("touch(fc2): %d icon textures loaded from %s", found, dirs[0]);
}
} // namespace

extern "C" void fc2_touch_draw(IDirect3DDevice9 *d) {
    if (!touch_on || !fc2_touch_available()) return;
    ctx_tick();
    Ctx cc = control_context();
    apply_input();   /* keep the pad in sync every frame (camera hold + release) */

    IDirect3DSurface9 *bb = nullptr;
    if (FAILED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    D3DSURFACE_DESC desc; bb->GetDesc(&desc);
    float w = (float)desc.Width, h = (float)desc.Height;
    { int pw = 0, ph = 0; extern void platform_window_size(int *, int *);
      platform_window_size(&pw, &ph);
      g_aspect = (pw > 0 && ph > 0) ? (float)pw / (float)ph : w / h; }
    if (!(g_aspect > 0.1f)) g_aspect = 16.f / 9.f;

    if (!g_tex) make_disc(d);
    if (!g_state) d->CreateStateBlock(D3DSBT_ALL, &g_state);
    if (!g_tex || !g_state) { bb->Release(); return; }

    IDirect3DSurface9 *old = nullptr;
    d->GetRenderTarget(0, &old);
    g_state->Capture();
    d->SetRenderTarget(0, bb);
    D3DVIEWPORT9 vp = {0, 0, desc.Width, desc.Height, 0, 1};
    d->SetViewport(&vp);
    d->BeginScene();
    d->SetVertexShader(nullptr); d->SetPixelShader(nullptr);
    d->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    d->SetTexture(0, g_tex);
    for (int s = 1; s < 8; s++) d->SetTexture(s, nullptr);
    d->SetRenderState(D3DRS_ZENABLE, FALSE); d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE); d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_LIGHTING, FALSE); d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE); d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF); d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);

    // Fade after 2.5 s of no touch, so the controls stop covering the game.
    uint32_t idle = SDL_GetTicks() - g_touch_ms;
    float dim = idle < 2500 ? 1.f : idle < 3000 ? 1.f - 0.55f * (idle - 2500) / 500.f : 0.45f;
    auto dimc = [&](uint32_t c) {
        uint32_t a = (c >> 24) & 0xFF; return (c & 0xFFFFFFu) | ((uint32_t)(a * dim) << 24);
    };
    if (!g_icons_tried) load_icons(d);

    // Pass 1: the disc/texture quads (stick base, knob, and every button whose
    // icon is missing). Pass 2: the icon quads, one draw per textured button so
    // each uses its own full 0..1 UVs.
    Vtx v[6 * 40];
    int n = 0;
    IDirect3DTexture9 *stick_tex = g_special[SP_STICK][0];
    IDirect3DTexture9 *knob_tex  = g_special[SP_KNOB][0];
    if (ctx_has_stick(cc)) {
        float px = STICK_CX, py = STICK_CY;
        if (stick_tex) {
            Vtx q[6];
            quad(q, px, py, STICK_R * 1.05f, w, h, dimc(0xE8FFFFFF));
            d->SetTexture(0, stick_tex);
            d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, q, sizeof(Vtx));
            d->SetTexture(0, g_tex);
        } else {
            quad(v + 6 * (n++), px, py, STICK_R, w, h, dimc(0x80FFFFFF));
        }
        float kx = px + g_stick_x * STICK_R / g_aspect, ky = py + g_stick_y * STICK_R;
        if (knob_tex) {
            Vtx q[6];
            quad(q, kx, ky, STICK_R * 0.50f, w, h, dimc(0xE8FFFFFF));
            d->SetTexture(0, knob_tex);
            d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, q, sizeof(Vtx));
            d->SetTexture(0, g_tex);
        } else {
            quad(v + 6 * (n++), kx, ky, STICK_R * 0.45f, w, h, dimc(0xD0FFFFFF));
        }
    }
    // Contextual buttons.
    const Layout *items; int ni;
    ctx_items(cc, &items, &ni);
    static const uint32_t col[] = {0xE0C8CCD4, 0xE0D4AD5B, 0xE08CA9C8, 0xE0BFC4CB};
    for (int i = 0; i < ni; i++) {
        bool pressed = false;
        for (auto &f : g_f) if (f.used && f.act == items[i].act) pressed = true;
        IDirect3DTexture9 *tex = g_icon[items[i].act][pressed ? 1 : 0];
        if (!tex) tex = g_icon[items[i].act][0];
        if (tex) {
            // textured button: its quad goes in pass 2 (see below), skip here
            continue;
        }
        uint32_t c = (col[i & 3] & 0xFFFFFF) | (pressed ? 0xF0u : 0x90u) << 24;
        quad(v + 6 * (n++), items[i].x, items[i].y, items[i].r, w, h, dimc(c));
    }
    if (n) { d->SetTexture(0, g_tex); d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2 * n, v, sizeof(Vtx)); }
    // Pass 2: re-draw the textured buttons. Rebuild their quads here (cheap) so
    // the vertex buffer above stays a single untextured batch.
    for (int i = 0, k = 0; i < ni; i++) {
        bool pressed = false;
        for (auto &f : g_f) if (f.used && f.act == items[i].act) pressed = true;
        IDirect3DTexture9 *tex = g_icon[items[i].act][pressed ? 1 : 0];
        if (!tex) tex = g_icon[items[i].act][0];
        if (!tex) continue;
        Vtx q[6];
        quad(q, items[i].x, items[i].y, items[i].r * 1.35f, w, h, dimc(pressed ? 0xFFFFFFFF : 0xE0FFFFFF));
        d->SetTexture(0, tex);
        d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, q, sizeof(Vtx));
    }
    d->EndScene();
    d->SetRenderTarget(0, old);
    if (old) old->Release();
    g_state->Apply();
    bb->Release();
}

extern "C" void fc2_touch_setup(void) {
    // touch.cfg: touch, layout, skip-cutscenes, log, contextual-HUD, skip-opening.
    std::string p = std::string(g_save_dir) + "/touch.cfg";
    int skip_opening = 0;
    if (FILE *f = fopen(p.c_str(), "r")) {
        int t = 1, nn = 0, skip_cutscenes = 0, lg = 1, hc = 1, so = 0;
        int got = fscanf(f, "%d %d %d %d %d %d", &t, &nn, &skip_cutscenes, &lg, &hc, &so);
        if (got >= 1) {
            touch_on = t != 0;
            hud_ctx = hc != 0;
            skip_opening = got >= 6 && so != 0;
            input_set_nintendo(nn != 0);
        }
        fclose(f);
    }
    binkdiag_set_skip_opening(skip_opening);
    LOG("touch(fc2): %s, hud %s, opening skip %s", touch_on ? "on" : "off",
        hud_ctx ? "contextual" : "static", skip_opening ? "on" : "off");
}
