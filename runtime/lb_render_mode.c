/* lb_render_mode.c - additive renderer-mode switch for the Far Cry 2 port.
 *
 * This is the integration hook for the offline (ahead-of-time) tool in
 * fc2-aot-vulkan/. It is deliberately *additive*: when the AOT mode is not
 * requested the runtime behaves exactly as before, and the DXVK real-time
 * path (D3D9 -> Vulkan per frame) is never removed.
 *
 * Selection is by environment variable so it can be driven from the launcher,
 * a shell, or a debug build without touching game logic:
 *
 *   LB_RENDERER=dxvk   (default)  DXVK translates D3D9 to Vulkan at run time.
 *   LB_RENDERER=aot               Same DXVK path, but DXVK is told to load the
 *                                 state cache produced offline by aotc, so the
 *                                 shader/pipeline compilation that normally
 *                                 happens during gameplay is skipped.
 *
 * What "aot" means today, honestly: the expensive part of DXVK on a phone is
 * compiling D3D9 (DXSO) shaders to SPIR-V and creating Vulkan pipelines on the
 * first draw. The DXVK state cache records the pipelines already seen, and on
 * later runs DXVK compiles them up front from that file. So a cache that is
 * captured (or synthesised) *before* the user starts the game removes the
 * first-run hitch. This file wires that cache in; it does not (yet) replace
 * D3D9 with hand-written Vulkan calls - see fc2-aot-vulkan/docs/DESIGN.md for
 * why that rewrite is a different order of magnitude.
 */
#include "rt.h"

#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>

typedef enum {
    LB_RENDER_DXVK = 0,  /* default: D3D9 -> Vulkan in real time */
    LB_RENDER_AOT  = 1,  /* DXVK, but warmed from the offline state cache */
} LbRenderMode;

static LbRenderMode g_lb_render_mode = LB_RENDER_DXVK;

LbRenderMode lb_render_mode(void) { return g_lb_render_mode; }

/* True when `path` is an existing regular file. */
static int lb_file_exists(const char *path) {
    struct stat st;
    return path && path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* If LB_RENDERER=aot, look for a pre-built state cache next to the save dir
 * (fc2-aot-vulkan writes <save>/aot/lb.dxvk-cache) and, when present, point
 * DXVK at that directory. Falls back to the normal path with a clear log line
 * if the flag is set but no cache exists, so a missing artefact never bricks
 * the game. `saveDir` is the port's save directory (g_save_dir). */
void lb_render_mode_init(const char *saveDir) {
    const char *mode = getenv("LB_RENDERER");
    if (mode && (!strcmp(mode, "aot") || !strcmp(mode, "AOT")))
        g_lb_render_mode = LB_RENDER_AOT;
    else
        g_lb_render_mode = LB_RENDER_DXVK;

    if (g_lb_render_mode == LB_RENDER_DXVK) {
        LOG("renderer: dxvk (real-time D3D9->Vulkan translation)");
        return;
    }

    /* AOT requested: prefer <save>/aot, else the raw save dir. The cache file
     * name is chosen by DXVK as basename(/proc/self/exe) + ".dxvk-cache"; on
     * this port that is "lb.dxvk-cache", but derive it so the hook keeps
     * working if the process is ever renamed. */
    char aotDir[1100];
    snprintf(aotDir, sizeof aotDir, "%s/aot", saveDir ? saveDir : ".");

    char exeBase[256] = "lb";
    {
        char exePath[1024];
        ssize_t n = readlink("/proc/self/exe", exePath, sizeof exePath - 1);
        if (n > 0) {
            exePath[n] = '\0';
            const char *slash = strrchr(exePath, '/');
            const char *base = slash ? slash + 1 : exePath;
            if (*base) snprintf(exeBase, sizeof exeBase, "%s", base);
        }
    }

    char cacheFile[1400];
    snprintf(cacheFile, sizeof cacheFile, "%s/%s.dxvk-cache", aotDir, exeBase);
    if (!lb_file_exists(cacheFile))
        snprintf(cacheFile, sizeof cacheFile, "%s/lb.dxvk-cache", aotDir);

    if (lb_file_exists(cacheFile)) {
        /* Let DXVK find the warmed cache regardless of the usual working dir. */
        setenv("DXVK_STATE_CACHE_PATH", aotDir, 1);
        LOG("renderer: aot - warming pipelines from %s", cacheFile);
    } else {
        g_lb_render_mode = LB_RENDER_DXVK;
        LOG("renderer: aot requested but no state cache under %s; "
            "falling back to dxvk (run fc2-aot-vulkan's aotc to build one)",
            aotDir);
    }
}
