/*
 * idaclinuxffb.dll - out-of-tree FFB bridge proxy for Initial D THE ARCADE on Linux.
 *
 * The stock segatools idachook.dll contains a global "idac_dll" structure
 * whose FFB function pointers are resolved at startup.  This DLL is injected
 * into the same process, finds that structure in idachook's writable data,
 * and replaces only the five FFB pointers.  Steering, pedals, buttons and
 * LEDs remain handled by the original idachook code.
 *
 * No code patching, no IAT hooking, no changes to idachook.dll.
 */

#include <windows.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "bridge.h"
#include "log.h"

#define IDAC_API_VERSION 0x0102

typedef HRESULT (*ffb_init_fn)(void);
typedef void (*ffb_toggle_fn)(bool active);
typedef void (*ffb_constant_force_fn)(uint8_t direction, uint8_t force);
typedef void (*ffb_rumble_fn)(uint8_t force, uint8_t period);
typedef void (*ffb_damper_fn)(uint8_t force);

/* Mirror of struct idac_dll from games/idachook/idac-dll.h.  The non-FFB
   fields are kept as void * because this DLL never calls them. */
struct idac_dll_layout {
    uint16_t api_version;
    uint8_t pad[6];
    void *init;
    void *get_opbtns;
    void *get_gamebtns;
    void *get_shifter;
    void *get_analogs;
    void *led_init;
    void *led_set_fet_output;
    void *led_gs_update;
    void *led_set_leds;
    ffb_init_fn ffb_init;
    ffb_toggle_fn ffb_toggle;
    ffb_constant_force_fn ffb_constant_force;
    ffb_rumble_fn ffb_rumble;
    ffb_damper_fn ffb_damper;
};

_Static_assert(offsetof(struct idac_dll_layout, ffb_init) == 80,
               "idac_dll layout changed");
_Static_assert(sizeof(struct idac_dll_layout) == 120,
               "idac_dll layout changed");

static ffb_init_fn orig_ffb_init;
static ffb_toggle_fn orig_ffb_toggle;
static ffb_constant_force_fn orig_ffb_constant_force;
static ffb_rumble_fn orig_ffb_rumble;
static ffb_damper_fn orig_ffb_damper;

static wchar_t bridge_host[64] = L"127.0.0.1";
static uint16_t bridge_port = 45123;
static uint8_t constant_strength = 100;
static uint8_t damper_strength = 100;
static uint8_t rumble_strength = 100;
static bool bridge_enabled;
static INIT_ONCE bridge_once = INIT_ONCE_STATIC_INIT;

static uint8_t scale_force(uint8_t force, uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }

    return (uint8_t) (((unsigned int) force * percent) / 100);
}

static BOOL CALLBACK start_bridge_once(
        PINIT_ONCE once,
        PVOID parameter,
        PVOID *context)
{
    bool connected;

    (void) once;
    (void) parameter;
    (void) context;

    ffp_bridge_set_strengths(
            constant_strength,
            damper_strength,
            rumble_strength);

    connected = ffp_bridge_start(bridge_host, bridge_port);

    ffp_log("FFB bridge start: host=%ls port=%u connected=%d",
            bridge_host, (unsigned int) bridge_port, connected ? 1 : 0);

    return TRUE;
}

static void ensure_bridge(void)
{
    if (!bridge_enabled) {
        return;
    }

    InitOnceExecuteOnce(&bridge_once, start_bridge_once, NULL, NULL);
}

static HRESULT proxy_ffb_init(void)
{
    HRESULT hr = S_OK;

    if (orig_ffb_init != NULL) {
        hr = orig_ffb_init();
    }

    ffp_log("proxy ffb_init: original hr=%08lx", (unsigned long) hr);
    ensure_bridge();

    return hr;
}

static void proxy_ffb_toggle(bool active)
{
    ensure_bridge();
    ffp_bridge_toggle(active);
}

static void proxy_ffb_constant_force(uint8_t direction, uint8_t force)
{
    ensure_bridge();
    ffp_bridge_constant_force(
            direction,
            scale_force(force, constant_strength));
}

static void proxy_ffb_rumble(uint8_t force, uint8_t period)
{
    ensure_bridge();
    ffp_bridge_rumble(
            scale_force(force, rumble_strength),
            period);
}

static void proxy_ffb_damper(uint8_t force)
{
    ensure_bridge();
    ffp_bridge_damper(scale_force(force, damper_strength));
}

static void get_config_path(wchar_t *path, size_t size)
{
    HMODULE idachook;
    wchar_t *slash;

    if (GetEnvironmentVariableW(
            L"SEGATOOLS_CONFIG_PATH", path, (DWORD) size) != 0) {
        return;
    }

    /* The game process changes its current directory during startup, so a
       relative .\\segatools.ini can resolve to the wrong place.  idachook.dll
       always sits next to segatools.ini in AMDaemon. */
    idachook = GetModuleHandleW(L"idachook.dll");

    if (idachook != NULL &&
        GetModuleFileNameW(idachook, path, (DWORD) size) != 0) {
        slash = wcsrchr(path, L'\\');

        if (slash != NULL) {
            slash[1] = L'\0';
            wcsncat(path, L"segatools.ini", size - wcslen(path) - 1);
            return;
        }
    }

    wcsncpy(path, L".\\segatools.ini", size - 1);
    path[size - 1] = L'\0';
}

static void load_config(void)
{
    wchar_t path[MAX_PATH];
    wchar_t host[64];

    get_config_path(path, _countof(path));

    ffp_log("config path: %ls", path);

    bridge_enabled = GetPrivateProfileIntW(
            L"ffb", L"bridge", 0, path) != 0;

    GetPrivateProfileStringW(
            L"ffb", L"bridgeHost", L"127.0.0.1",
            host, _countof(host), path);
    wcsncpy(bridge_host, host, _countof(bridge_host) - 1);
    bridge_host[_countof(bridge_host) - 1] = L'\0';

    bridge_port = (uint16_t) GetPrivateProfileIntW(
            L"ffb", L"bridgePort", 45123, path);

    constant_strength = (uint8_t) GetPrivateProfileIntW(
            L"dinput", L"constantForceStrength", 100, path);
    damper_strength = (uint8_t) GetPrivateProfileIntW(
            L"dinput", L"damperStrength", 100, path);
    rumble_strength = (uint8_t) GetPrivateProfileIntW(
            L"dinput", L"rumbleStrength", 100, path);

    ffp_log("config: bridge=%d host=%ls port=%u strengths=%u/%u/%u",
            bridge_enabled ? 1 : 0,
            bridge_host,
            (unsigned int) bridge_port,
            constant_strength, damper_strength, rumble_strength);
}

static bool find_idac_dll(HMODULE idachook, struct idac_dll_layout **out)
{
    static const char *export_names[14] = {
        "idac_io_init",
        "idac_io_get_opbtns",
        "idac_io_get_gamebtns",
        "idac_io_get_shifter",
        "idac_io_get_analogs",
        "idac_io_led_init",
        "idac_io_led_set_fet_output",
        "idac_io_led_gs_update",
        "idac_io_led_set_leds",
        "idac_io_ffb_init",
        "idac_io_ffb_toggle",
        "idac_io_ffb_constant_force",
        "idac_io_ffb_rumble",
        "idac_io_ffb_damper",
    };
    void *exports[14];
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS64 *nt;
    IMAGE_SECTION_HEADER *section;
    unsigned int i;

    *out = NULL;

    for (i = 0; i < _countof(exports); i++) {
        exports[i] = (void *) GetProcAddress(idachook, export_names[i]);

        if (exports[i] == NULL) {
            ffp_log("idachook export %s not found", export_names[i]);
            return false;
        }
    }

    dos = (IMAGE_DOS_HEADER *) idachook;

    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }

    nt = (IMAGE_NT_HEADERS64 *) ((uint8_t *) idachook + dos->e_lfanew);

    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }

    section = IMAGE_FIRST_SECTION(nt);

    for (i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        uint8_t *start;
        size_t size;
        uint8_t *p;

        if (!(section[i].Characteristics & IMAGE_SCN_MEM_WRITE)) {
            continue;
        }

        start = (uint8_t *) idachook + section[i].VirtualAddress;
        size = section[i].Misc.VirtualSize;

        if (size < sizeof(struct idac_dll_layout)) {
            continue;
        }

        for (p = start;
             p + sizeof(struct idac_dll_layout) <= start + size;
             p += 8) {
            struct idac_dll_layout *candidate =
                    (struct idac_dll_layout *) p;

            if (candidate->api_version != IDAC_API_VERSION) {
                continue;
            }

            if (candidate->init != exports[0] ||
                candidate->get_opbtns != exports[1] ||
                candidate->get_gamebtns != exports[2] ||
                candidate->get_shifter != exports[3] ||
                candidate->get_analogs != exports[4] ||
                candidate->led_init != exports[5] ||
                candidate->led_set_fet_output != exports[6] ||
                candidate->led_gs_update != exports[7] ||
                candidate->led_set_leds != exports[8] ||
                candidate->ffb_init != (ffb_init_fn) exports[9] ||
                candidate->ffb_toggle != (ffb_toggle_fn) exports[10] ||
                candidate->ffb_constant_force !=
                        (ffb_constant_force_fn) exports[11] ||
                candidate->ffb_rumble != (ffb_rumble_fn) exports[12] ||
                candidate->ffb_damper != (ffb_damper_fn) exports[13]) {
                continue;
            }

            *out = candidate;
            return true;
        }
    }

    return false;
}

static bool patch_idachook(void)
{
    HMODULE idachook;
    struct idac_dll_layout *dll;
    DWORD old_protect;

    idachook = GetModuleHandleW(L"idachook.dll");

    if (idachook == NULL) {
        return false;
    }

    if (!find_idac_dll(idachook, &dll)) {
        return false;
    }

    if (dll->ffb_init == proxy_ffb_init) {
        ffp_log("idac_dll already patched");
        return true;
    }

    if (!VirtualProtect(
            dll, sizeof(*dll), PAGE_READWRITE, &old_protect)) {
        ffp_log("VirtualProtect failed: %lu", GetLastError());
        return false;
    }

    orig_ffb_init = dll->ffb_init;
    orig_ffb_toggle = dll->ffb_toggle;
    orig_ffb_constant_force = dll->ffb_constant_force;
    orig_ffb_rumble = dll->ffb_rumble;
    orig_ffb_damper = dll->ffb_damper;

    dll->ffb_init = proxy_ffb_init;
    dll->ffb_toggle = proxy_ffb_toggle;
    dll->ffb_constant_force = proxy_ffb_constant_force;
    dll->ffb_rumble = proxy_ffb_rumble;
    dll->ffb_damper = proxy_ffb_damper;

    VirtualProtect(dll, sizeof(*dll), old_protect, &old_protect);

    ffp_log("patched idac_dll at %p (originals %p %p %p %p %p)",
            (void *) dll,
            (void *) orig_ffb_init,
            (void *) orig_ffb_toggle,
            (void *) orig_ffb_constant_force,
            (void *) orig_ffb_rumble,
            (void *) orig_ffb_damper);

    return true;
}

static DWORD WINAPI patch_thread(LPVOID parameter)
{
    unsigned int i;

    (void) parameter;

    /* Let the loader lock clear and give idachook time to resolve its exports. */
    Sleep(1000);

    ffp_log_init();

    /* If this DLL is loaded before idachook, wait for its module so the config
       path can be resolved from the module directory instead of the (possibly
       already changed) current directory. */
    for (i = 0; i < 100; i++) {
        if (GetModuleHandleW(L"idachook.dll") != NULL) {
            break;
        }

        Sleep(100);
    }

    load_config();

    if (!bridge_enabled) {
        ffp_log("bridge=0, leaving idachook untouched");
        return 0;
    }

    ffp_log("bridge=1, waiting for idachook idac_dll");

    for (i = 0; i < 600; i++) {
        if (patch_idachook()) {
            return 0;
        }

        Sleep(100);
    }

    ffp_log("timed out waiting for idachook idac_dll");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    HANDLE thread;

    (void) reserved;

    if (reason != DLL_PROCESS_ATTACH) {
        return TRUE;
    }

    DisableThreadLibraryCalls(instance);

    thread = CreateThread(NULL, 0, patch_thread, NULL, 0, NULL);

    if (thread != NULL) {
        CloseHandle(thread);
    }

    return TRUE;
}
