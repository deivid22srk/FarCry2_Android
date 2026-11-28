/* Custom GPU driver support (libadrenotools, BSD-2-Clause, by Billy Laws).
 *
 * The app links against the system Vulkan loader, so a Turnip (or any other)
 * driver cannot simply be dropped in: the loader only ever loads Qualcomm's
 * vendor driver. libadrenotools opens the system loader inside an isolated
 * linker namespace with a hook in place that makes the loader pick up the
 * user's libvulkan.so instead, and hands back a handle to that patched loader.
 *
 * From there two things have to be told to use it:
 *   - DXVK, which resolves Vulkan through one vkGetInstanceProcAddr, and
 *   - SDL, which would otherwise dlopen a second, stock loader just to create
 *     the Android surface -- a surface that then would not belong to the
 *     instance DXVK created.
 *
 * Loading a driver is only half the job; the other half is finding out that
 * it did not work. Every failure inside the hook lands in logcat (tag
 * "hook_impl"), never in log.txt, and a half-working driver used to end as a
 * black screen or a silent fall back. So this file:
 *   - checks the user's library is really an arm64 ELF before opening it,
 *   - mirrors every decision to logcat (tag "fc2-driver") next to the hook's
 *     own diagnostics, and
 *   - probes the loaded loader with a throwaway VkInstance and enumerates the
 *     devices BEFORE the game starts. The probe is the moment the hook swaps
 *     the ICD, so "no devices" here means the custom driver did not take over
 *     and the system driver is kept instead of presenting a dead screen.
 * The probe's verdict is what the launcher shows as "última execução".
 *
 * With no driver selected none of this runs and everything stays on the
 * system driver, which is the default.
 */
#include "rt.h"

#ifdef __ANDROID__

#include <adrenotools/driver.h>
#include <dlfcn.h>
#include <dirent.h>
#include <string>
#include <unistd.h>
#include <vector>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <android/log.h>

extern "C" void dxvk_vulkan_set_get_instance_proc_addr(void *pfn);
extern "C" void SDL_Vulkan_SetExternalLoader(void *handle, void *gipa);

/* One place for every driver line: log.txt through LOG() (respects the log
 * level) plus logcat, where libadrenotools' own hook diagnostics land too. */
static void drvlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void drvlog(const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    LOG("%s", msg);
    __android_log_print(ANDROID_LOG_INFO, "fc2-driver", "%s", msg);
}

/* The slice of Vulkan this file needs, declared locally so the runtime build
 * does not depend on where (or whether) a vulkan.h is available. */
struct VkInstance_T;
struct VkPhysicalDevice_T;
typedef struct VkInstance_T *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;
typedef int VkResult;
typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (*PFN_vkGetInstanceProcAddr)(VkInstance, const char *);
typedef VkResult (*PFN_vkCreateInstance)(const void *, const void *, VkInstance *);
typedef void (*PFN_vkDestroyInstance)(VkInstance, const void *);
typedef VkResult (*PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef void (*PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice, void *);

#define VK_PROBE_VERSION_1_1 0x00401000u
#define VK_PROBE_VERSION_1_0 0x00400000u

/* VkApplicationInfo — VK_STRUCTURE_TYPE_APPLICATION_INFO == 0. */
typedef struct {
    uint32_t sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} ProbeAppInfo;

/* VkInstanceCreateInfo — VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO == 1.
 * A ordem dos campos importa: flags vem ANTES de pApplicationInfo, e as
 * contagens/arrays de layer e extensão vêm depois. Se esses campos ficarem
 * de fora, o loader caminha por cima deles e lê ponteiros de pilha aleatórios
 * (foi isso que deu SIGSEGV no endereço 0 dentro de libvulkan.so, a partir de
 * usm_driver_open). */
typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t flags;
    const ProbeAppInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} ProbeInstanceInfo;

/* Creates an instance and enumerates the devices the loader sees.
 * Returns 0 (VK_SUCCESS) with devices filled in when the ICD behind the
 * loader is alive; a negative sentinel means "the loader lacks
 * vkCreateInstance" (probe skipped, not a failure). */
static const int PROBE_NO_CREATE = -1;
/* Resolve the instance-level entry points. Modern Android loaders refuse
 * vkGetInstanceProcAddr(VK_NULL_HANDLE, <instance fn>) ("invalid
 * vkGetInstanceProcAddr(VK_NULL_HANDLE,...)" in logcat), and the previous probe
 * did exactly that, got null, and reported "probe unavailable" -- so a driver
 * that enumerates no device was accepted and DXVK then warned "No adapters
 * found" and looped on CreateDevice. Resolve through the loader handle with
 * dlsym for the global entry points, and through the instance for the rest. */
static VkResult probe_devices(PFN_vkGetInstanceProcAddr gipa, void *handle, uint32_t api_version,
                              VkInstance *out_inst, std::vector<VkPhysicalDevice> *out_devs,
                              const char **why) {
    auto vkCreateInstance = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
    if (!vkCreateInstance && handle) vkCreateInstance = (PFN_vkCreateInstance)dlsym(handle, "vkCreateInstance");
    if (!vkCreateInstance) { *why = "no vkCreateInstance"; return PROBE_NO_CREATE; }

    static const char probe_name[] = "fc2-driver-probe";
    ProbeAppInfo ai = {};
    ai.sType = 0;  /* VK_STRUCTURE_TYPE_APPLICATION_INFO */
    ai.pNext = nullptr;
    ai.pApplicationName = probe_name;
    ai.applicationVersion = 1;
    ai.pEngineName = probe_name;
    ai.engineVersion = 1;
    ai.apiVersion = api_version;

    ProbeInstanceInfo ci = {};
    ci.sType = 1;  /* VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO */
    ci.pNext = nullptr;
    ci.flags = 0;
    ci.pApplicationInfo = &ai;
    /* enabledLayerCount/ppEnabledLayerNames/enabledExtensionCount/
     * ppEnabledExtensionNames ficam zero por causa do = {} */

    VkInstance inst = nullptr;
    VkResult r = vkCreateInstance(&ci, nullptr, &inst);
    if (r != 0 || !inst) { *why = "vkCreateInstance failed"; return r; }
    *out_inst = inst;

    /* vkEnumeratePhysicalDevices is an instance function: resolve it through the
     * instance, not VK_NULL_HANDLE. */
    auto vkEnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    if (!vkEnumeratePhysicalDevices) { *why = "no vkEnumeratePhysicalDevices"; return PROBE_NO_CREATE; }

    uint32_t n = 0;
    VkResult er = vkEnumeratePhysicalDevices(inst, &n, nullptr);
    if (er != 0) { *why = "enumerate(count) failed"; return er; }
    if (!n) { *why = "instance reports 0 devices"; return 0; }
    if (n > 8) n = 8;
    out_devs->assign(n, nullptr);
    er = vkEnumeratePhysicalDevices(inst, &n, out_devs->data());
    if (er != 0) { *why = "enumerate(list) failed"; return er; }
    return 0;
}

/* The launcher validates packs on import; this is the last line of defence
 * before a driver for the wrong architecture ends up inside the hook, where
 * it would only show up as an opaque failure in logcat. */
static int usable_arm64_elf(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char h[20];
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n < sizeof h) return 0;
    if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F') return 0;
    if (h[4] != 2 /* 64-bit */ || h[5] != 1 /* little endian */) return 0;
    unsigned machine = h[18] | (h[19] << 8);
    return machine == 183;  /* EM_AARCH64 */
}

/* Copy a file whole. Returns 1 on success. */
static int copy_file(const std::string &from, const std::string &to) {
    FILE *in = fopen(from.c_str(), "rb");
    if (!in) return 0;
    FILE *out = fopen(to.c_str(), "wb");
    if (!out) { fclose(in); return 0; }
    char buf[1 << 16];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { fclose(in); fclose(out); return 0; }
    }
    int ok = !ferror(in);
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    return ok;
}

/* Opens the loader with `driver_dir` swapped in and proves it works.
 * Returns 1 and fills the handle + vkGetInstanceProcAddr on success; 0 means
 * "stay on the system driver", which is always a safe fallback. */
extern "C" int usm_driver_open(const char *driver_dir, const char *native_lib_dir,
                               void **out_handle, void **out_gipa) {
    *out_handle = nullptr;
    *out_gipa = nullptr;

    if (!driver_dir || !driver_dir[0]) {
        drvlog("driver: system (no imported driver selected)");
        return 0;
    }
    if (!native_lib_dir || !native_lib_dir[0]) {
        drvlog("driver: no nativeLibraryDir, keeping the system driver");
        return 0;
    }

    /* libadrenotools stats customDriverDir + customDriverName, so the trailing
     * slash is not optional. */
    std::string dir(driver_dir);
    if (dir.back() != '/') dir += '/';

    /* The bug that made every Turnip pack fail with DXVK's "No adapters found"
     * (and logcat's "couldn't find symbol 'HMI' in HAL library: undefined
     * symbol: HMI"):
     *
     *   The launcher used to rename the user's driver to libvulkan.so. The app
     *   already has the system Vulkan loader libvulkan.so mapped (DXVK and SDL
     *   link against it -- see `readelf -d libdxvk_d3d9.so`: NEEDED
     *   libvulkan.so.1). The Android linker keys shared libraries by SONAME, so
     *   android_dlopen_ext("libvulkan.so") in the driver namespace found the
     *   already-loaded system loader and returned *its* handle instead of the
     *   custom driver. The system loader has no HMI symbol, and the hook's
     *   loader (a copy of the same /system/lib64/libvulkan.so with a patched
     *   SONAME) then reported "undefined symbol: HMI". No HMI -> no device -> 0
     *   adapters -> CreateDevice 8876086c forever.
     *
     *   The drivers that work (Winlator, LibertyRecomp) always load the pack by
     *   its own soname (libvulkan_freedreno.so, custom_vulkan.so); none of them
     *   ever call it libvulkan.so. So: load <driver_dir>/<real>.so and keep the
     *   real name. libadrenotools namespaces isolate it from the system loader,
     *   so the collision cannot happen.
     *
     * Pick the most driver-looking .so: a name with "vulkan" first, else the
     * largest arm64 ELF (a pack may also carry libc++_shared.so and friends). */
    std::string lib, biggest;
    long long biggest_size = -1;
    {
        DIR *d = opendir(dir.c_str());
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != nullptr) {
                std::string name = e->d_name;
                if (name.size() < 4 || name.compare(name.size() - 3, 3, ".so") != 0) continue;
                std::string full = dir + name;
                struct stat st2;
                if (stat(full.c_str(), &st2) != 0 || !S_ISREG(st2.st_mode)) continue;
                if (!usable_arm64_elf(full.c_str())) continue;
                /* libvulkan.so is the collision trap: never choose it first. */
                if (name != "libvulkan.so" && name.find("vulkan") != std::string::npos) {
                    if (lib.empty()) lib = full;
                } else if (name != "libvulkan.so") {
                    if (st2.st_size > biggest_size) { biggest_size = st2.st_size; biggest = full; }
                } else if (lib.empty()) {
                    lib = full;   /* last resort; renamed below so it cannot collide */
                }
            }
            closedir(d);
        }
    }
    if (lib.empty()) lib = biggest;
    if (lib.empty()) {
        drvlog("driver: no usable .so found in %s, keeping the system driver", dir.c_str());
        return 0;
    }

    struct stat st;
    if (stat(lib.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        drvlog("driver: %s is missing, keeping the system driver", lib.c_str());
        return 0;
    }
    if (!usable_arm64_elf(lib.c_str())) {
        drvlog("driver: %s is not an arm64 ELF library, keeping the system driver", lib.c_str());
        return 0;
    }

    /* libadrenotools resolves customDriverName through the driver namespace,
     * which searches customDriverDir (default_library_path) as a directory.
     * Pass the bare file name, together with the trailing-slash dir. */
    const char *lib_name = strrchr(lib.c_str(), '/');
    lib_name = lib_name ? lib_name + 1 : lib.c_str();

    /* If the file is literally named libvulkan.so, the Android linker will
     * still deduplicate it against the already-loaded system loader (same
     * SONAME), so give the copy a name that cannot collide before handing it
     * to libadrenotools. This is exactly what a real driver pack ships. */
    if (strcmp(lib_name, "libvulkan.so") == 0) {
        std::string safe = dir + "libvulkan_custom.so";
        remove(safe.c_str());   /* ignore "no such file" */
        if (copy_file(lib, safe)) {
            drvlog("driver: %s collides with the system loader; using %s",
                   lib.c_str(), safe.c_str());
            lib = safe;
            lib_name = "libvulkan_custom.so";
        } else {
            drvlog("driver: could not rename %s away from libvulkan.so; the system loader will "
                   "shadow it (this is the \"undefined symbol: HMI\" case)", lib.c_str());
        }
    }

    drvlog("driver: using %s", lib.c_str());

    /* Writable dir for the loader copies adrenotools patches (the official
     * example always passes one; below API 29 memfd may not exist and the
     * minSdk here is 28). */
    std::string tmp = std::string(g_save_dir) + "/driver-tmp";
    mkdir(tmp.c_str(), 0777);

    dlerror();
    void *handle = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL, ADRENOTOOLS_DRIVER_CUSTOM,
                                              tmp.c_str(), native_lib_dir, dir.c_str(),
                                              lib_name, nullptr, nullptr);
    if (!handle) {
        /* Missing hook libraries, a namespace the kernel refuses, or a driver
         * built for another ABI all land here. The reason itself is only
         * visible in logcat (dlerror or the hook_impl tag). */
        const char *err = dlerror();
        drvlog("driver: libadrenotools could not open %s, keeping the system driver%s%s",
               lib.c_str(), err ? ": " : " (logcat tag hook_impl has the reason)", err ? err : "");
        return 0;
    }

    auto gipa = (PFN_vkGetInstanceProcAddr)dlsym(handle, "vkGetInstanceProcAddr");
    if (!gipa) {
        drvlog("driver: %s has no vkGetInstanceProcAddr, keeping the system driver", lib.c_str());
        return 0;
    }

    /* The decisive check: does the hook actually serve the custom ICD?
     * 1.1 first, then 1.0 for old system loaders (a loader older than the
     * requested apiVersion refuses to create the instance outright). */
    VkInstance inst = nullptr;
    std::vector<VkPhysicalDevice> devs;
    const char *why = "";
    VkResult r = probe_devices(gipa, handle, VK_PROBE_VERSION_1_1, &inst, &devs, &why);
    if (r != 0 && r != PROBE_NO_CREATE && inst == nullptr)
        r = probe_devices(gipa, handle, VK_PROBE_VERSION_1_0, &inst, &devs, &why);

    if (inst) {
        auto vdi = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
        if (r == 0 && !devs.empty()) {
            auto gpdp = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
            if (gpdp) {
                /* The real VkPhysicalDeviceProperties is ~560 bytes; the pad
                 * keeps the callee's write inside this object. */
                struct { uint32_t apiVersion, driverVersion, vendorID, deviceID, deviceType;
                         char deviceName[256]; uint8_t uuid[16]; char pad[768]; } p;
                gpdp(devs[0], &p);
                drvlog("driver: ACTIVE %s (vulkan %u.%u.%u, driver %u.%u.%u) from %s",
                       p.deviceName,
                       p.apiVersion >> 22, (p.apiVersion >> 12) & 0x3ff, p.apiVersion & 0xfff,
                       p.driverVersion >> 22, (p.driverVersion >> 12) & 0x3ff, p.driverVersion & 0xfff,
                       lib.c_str());
                for (size_t i = 1; i < devs.size(); i++) {
                    gpdp(devs[i], &p);
                    /* not "driver: " so the launcher's status parser keeps
                     * showing the ACTIVE line */
                    drvlog("driver-dev: device %d: %s", (int)i, p.deviceName);
                }
            } else {
                drvlog("driver: ACTIVE (devices enumerated) from %s", lib.c_str());
            }
        } else {
            drvlog("driver: probe found no working device (VkResult %d) -- the custom driver did "
                   "not take over (logcat tag hook_impl), keeping the system driver", (int)r);
            if (vdi) vdi(inst, nullptr);
            return 0;
        }
        if (vdi) vdi(inst, nullptr);
    } else if (r == PROBE_NO_CREATE) {
        /* Loader so bare the probe cannot run. We cannot prove the driver
         * works, and a driver whose ICD never comes up is the "black screen /
         * CreateDevice 8876086c loop" shape. Only accept it when the user
         * explicitly forces it (LB_DRIVER_FORCE=1); otherwise stay on the
         * system driver, which always enumerates a device. */
        const char *force = getenv("LB_DRIVER_FORCE");
        if (!(force && *force == '1')) {
            drvlog("driver: probe unavailable (%s) and LB_DRIVER_FORCE is not set -- keeping the "
                   "system driver (set LB_DRIVER_FORCE=1 to use %s anyway)",
                   why && *why ? why : "no detail", lib.c_str());
            return 0;
        }
        drvlog("driver: ACTIVE (probe unavailable: %s, forced) from %s",
               why && *why ? why : "no detail", lib.c_str());
    } else {
        /* vkCreateInstance failed through the custom loader on both tries:
         * the game would not get a device either. */
        drvlog("driver: probe vkCreateInstance failed (VkResult %d, %s) -- keeping the system driver",
               (int)r, why && *why ? why : "no detail");
        return 0;
    }

    *out_handle = handle;
    *out_gipa = (void *)gipa;
    return 1;
}

#else

extern "C" int usm_driver_open(const char *, const char *, void **out_handle, void **out_gipa) {
    *out_handle = nullptr;
    *out_gipa = nullptr;
    return 0;
}

#endif
