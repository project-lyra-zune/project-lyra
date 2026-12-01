/* battpct_ui.dll - In-process XUI battery-% overlay for gemstone & servicesd.
 *
 * Design B: loaded into gemstone.exe (NowPlayingMusic/Radio) and servicesd.exe
 * (MediaController HUD + ScreenLock) via lyra.load_module. Chains the host's
 * XuiSceneCreateEx IAT slot (after zuxhook's ModsIconHostInstall), so Lyra's
 * own iconGrid expansion/relayout runs first and untouched.
 *
 * On any created scene carrying iconGrid -> batteryIcon/BatteryIcon, loads the
 * tiny gem://BattPct.xur fragment (containing a single XuiText element),
 * detaches battPctText, attaches it as a child of batteryIcon, and positions
 * it right-aligned directly underneath batteryIcon (-14, +10, 0). Because it is
 * parented under batteryIcon (which has ClipChildren=false), it:
 *   - stays anchored to batteryIcon in portrait & landscape and with any N mod icons,
 *   - never modifies iconGrid Columns or Position timelines,
 *   - fades automatically with HUD show/hide and Immersive mode.
 *
 * Every XUI call is wrapped in SEH (__try/__except); any failure degrades
 * cleanly to "no % drawn" and never hangs or crashes the shell.
 */

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "lyra.h"
#include "batt_core.h"
#include "batt_ce_power.h"
#include "batt_ipc.h"

/* Host XuiSceneCreateEx IAT slots (verified in project-lyra mods_icon_host.h). */
#define ICON_HOST_IAT_GEMSTONE  0x000963f8u
#define ICON_HOST_IAT_SERVICESD 0x419de2c0u

#define LABEL_TRACK_MAX 8
#define ALIVE_FRAGS_MAX 16
#define UI_FALLBACK_MS  60000U

/* Position relative to batteryIcon (24x8 at screen x=235..259, y=8..16 portrait;
 * x=442..466, y=8..16 landscape). Text box is 40x16 right-aligned: x=-16..+24
 * aligns its right edge flush with batteryIcon's right edge, at y=18..34. */
#define LABEL_REL_X (-16.0f)
#define LABEL_REL_Y (10.0f)
#define LABEL_REL_Z (0.0f)

typedef HRESULT (*XuiSceneCreateExFn)(DWORD a1, const wchar_t* uri,
                                      DWORD a3, DWORD a4, DWORD a5, void** out);
typedef HRESULT (*XuiSceneCreateFn)(const wchar_t* base, const wchar_t* path,
                                    void* init, void** out);
typedef HRESULT (*XuiGetDescByIdFn)(void* parent, const wchar_t* id,
                                    void** out, int flags);
typedef HRESULT (*XuiGetParentFn)(DWORD handle, DWORD* outHandle);
typedef HRESULT (*XuiUnlinkFn)(DWORD handle);
typedef HRESULT (*XuiAddChildFn)(void* parent, void* child);
typedef HRESULT (*XuiSetPosFn)(void* elem, const float* xyz);
typedef HRESULT (*XuiSetDirtyFn)(DWORD handle);
typedef BOOL    (*XuiHandleIsValidFn)(DWORD handle);
typedef HRESULT (*XuiTextSetTextFn)(void* elem, const wchar_t* text);

static struct {
    XuiSceneCreateFn   scene_create;
    XuiGetDescByIdFn   get_desc;
    XuiGetParentFn     get_parent;
    XuiUnlinkFn        unlink;
    XuiAddChildFn      add_child;
    XuiSetPosFn        set_pos;
    XuiSetDirtyFn      set_dirty;
    XuiHandleIsValidFn valid_handle;
    XuiTextSetTextFn   set_text;
} g_xui;

static XuiSceneCreateExFn g_next_scene_create = NULL;
static int                g_is_servicesd = 0;

/* Live tracked battPctText element handles (owned by UI thread). */
static DWORD g_labels[LABEL_TRACK_MAX];
static DWORD g_labels_next = 0;
static volatile LONG g_active_labels = 0;

/* Keep loaded BattPct.xur fragment scenes alive so XUI's per-scene databuf
 * pools are not recycled while the extracted XuiText lives in the HUD. */
static void* g_alive_frags[ALIVE_FRAGS_MAX];
static DWORD g_alive_next = 0;

/* Worker -> UI thread coordination. */
static volatile LONG g_queued = 0;
static volatile LONG g_scene_gen = 0;
static volatile LONG g_fault_bits = 0;
static volatile LONG g_inject_logged = 0;

/* Shared IPC handle (read-only view of battpctd's state). */
static HANDLE           g_ipc_map = NULL;
static BattSharedState* g_ipc_view = NULL;

static const wchar_t* diag_log_path(void) {
    return g_is_servicesd
        ? L"\\Flash2\\automation\\mods\\battery-pct\\ui-servicesd.log"
        : L"\\Flash2\\automation\\mods\\battery-pct\\ui-gemstone.log";
}

static void diag_log(const char* fmt, ...) {
    char    msg[256];
    char    line[300];
    va_list ap;
    int     n, m;
    HANDLE  h;
    DWORD   written = 0;
    BattTime t;

    CreateDirectoryW(L"\\Flash2", NULL);
    CreateDirectoryW(L"\\Flash2\\automation", NULL);
    CreateDirectoryW(L"\\Flash2\\automation\\mods", NULL);
    CreateDirectoryW(L"\\Flash2\\automation\\mods\\battery-pct", NULL);

    va_start(ap, fmt);
    n = _vsnprintf(msg, sizeof(msg) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)(sizeof(msg) - 1);
    msg[n] = '\0';

    batt_ce_utc_now(&t);
    m = _snprintf(line, sizeof(line) - 1,
                  "%04d-%02d-%02dT%02d:%02d:%02dZ %s\n",
                  t.year, t.month, t.day, t.hour, t.minute, t.second, msg);
    if (m <= 0) return;
    if (m >= (int)sizeof(line)) m = (int)sizeof(line) - 1;

    h = CreateFileW(diag_log_path(), GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (GetFileSize(h, NULL) > 65536UL) {
        SetFilePointer(h, 0, NULL, FILE_BEGIN);
        SetEndOfFile(h);
    } else {
        SetFilePointer(h, 0, NULL, FILE_END);
    }
    WriteFile(h, line, (DWORD)m, &written, NULL);
    CloseHandle(h);
}

static void log_fault_once(LONG bit, const char* where) {
    LONG old;
    do {
        old = InterlockedCompareExchange(&g_fault_bits, 0, 0);
        if (old & bit) return;
    } while (InterlockedCompareExchange(&g_fault_bits, old | bit, old) != old);
    diag_log("SEH fault: %s", where);
}

static void ensure_ipc_mapped(void) {
    if (g_ipc_view) return;
    if (!g_ipc_map) {
        g_ipc_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                       0, (DWORD)sizeof(BattSharedState), BATT_IPC_MAP_NAME);
    }
    if (g_ipc_map) {
        g_ipc_view = (BattSharedState*)MapViewOfFile(g_ipc_map, FILE_MAP_READ,
                                                     0, 0, sizeof(BattSharedState));
    }
}

static int read_ipc_snapshot(char* out, size_t cap, int* hidden_out) {
    int tries;
    ensure_ipc_mapped();
    if (!g_ipc_view || cap < 1) return 0;

    __try {
        for (tries = 0; tries < 4; tries++) {
            LONG s1 = g_ipc_view->seq;
            DWORD magic, ver;
            int hidden;
            char tmp[16];
            LONG s2;
            if (s1 <= 0 || (s1 & 1) != 0) return 0;
            magic = g_ipc_view->magic;
            ver = g_ipc_view->version;
            hidden = g_ipc_view->hidden;
            memcpy(tmp, g_ipc_view->text, sizeof(tmp));
            s2 = g_ipc_view->seq;
            if (s1 == s2 && magic == BATT_IPC_MAGIC && ver == BATT_IPC_VERSION) {
                if (hidden) {
                    out[0] = '\0';
                    if (hidden_out) *hidden_out = 1;
                    return 1;
                }
                if (tmp[0] != '\0') {
                    size_t i;
                    for (i = 0; i + 1 < cap && i < sizeof(tmp) - 1 && tmp[i]; i++)
                        out[i] = tmp[i];
                    out[i] = '\0';
                    if (hidden_out) *hidden_out = 0;
                    return 1;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(8192, "read_ipc_snapshot");
    }
    return 0;
}

static void read_display_text_ascii(char* out, size_t cap) {
    int hidden = 0;
    if (!out || cap == 0) return;
    if (read_ipc_snapshot(out, cap, &hidden)) return;
    /* Fallback if battpctd has not published yet: query CE directly. */
    {
        BattRawStatus raw;
        BattSample sample;
        batt_ce_query_power(&raw);
        batt_resolve_sample(&raw, &sample);
        if (batt_format_ui_ascii(&sample, out, cap) < 0)
            out[0] = '\0';
    }
}

static void widen_ascii(const char* src, wchar_t* dst, int cap) {
    int i = 0;
    if (!dst || cap <= 0) return;
    if (src) {
        for (; src[i] && i + 1 < cap; i++)
            dst[i] = (wchar_t)(unsigned char)src[i];
    }
    dst[i] = 0;
}

static int handle_is_valid(DWORD h) {
    if (!h) return 0;
    if (!g_xui.valid_handle) return 1;
    __try {
        return g_xui.valid_handle(h) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(1, "XuiHandleIsValid");
        return 0;
    }
}

static void track_label(DWORD h) {
    int i, active = 0;
    DWORD slot;
    for (i = 0; i < LABEL_TRACK_MAX; i++) {
        if (g_labels[i] == h) return;
        if (g_labels[i] && !handle_is_valid(g_labels[i]))
            g_labels[i] = 0;
    }
    for (i = 0; i < LABEL_TRACK_MAX; i++) {
        if (g_labels[i] == 0) {
            g_labels[i] = h;
            h = 0;
            break;
        }
    }
    if (h != 0) {
        slot = g_labels_next % LABEL_TRACK_MAX;
        g_labels[slot] = h;
        g_labels_next++;
    }
    for (i = 0; i < LABEL_TRACK_MAX; i++)
        if (g_labels[i]) active++;
    InterlockedExchange(&g_active_labels, active);
}

static void keep_frag_alive(void* frag) {
    g_alive_frags[g_alive_next % ALIVE_FRAGS_MAX] = frag;
    g_alive_next++;
}

static void apply_text_to_label(DWORD h, const wchar_t* wtext) {
    __try {
        g_xui.set_text((void*)h, wtext);
        if (g_xui.set_dirty) g_xui.set_dirty(h);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(2, "XuiTextElementSetText");
    }
}

static void inject_into_scene(void* scene) {
    void*   grid = NULL;
    void*   batt = NULL;
    void*   existing = NULL;
    void*   frag = NULL;
    void*   lbl = NULL;
    DWORD   parent = 0;
    HRESULT hr = (HRESULT)-1;
    char    atext[16];
    wchar_t wtext[16];
    float   pos[3];

    if (!scene) return;

    __try {
        if (g_xui.get_desc(scene, L"iconGrid", &grid, 0) != 0) grid = NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(4, "get_desc iconGrid");
        return;
    }
    if (!grid) return;

    __try {
        if (g_xui.get_desc(grid, L"batteryIcon", &batt, 0) != 0) batt = NULL;
        if (!batt && g_xui.get_desc(grid, L"BatteryIcon", &batt, 0) != 0) batt = NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(8, "get_desc batteryIcon");
        return;
    }
    if (!batt) return;

    /* Guard against duplicate injection on the same batteryIcon. */
    __try {
        if (g_xui.get_desc(batt, L"battPctText", &existing, 0) != 0) existing = NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        existing = NULL;
    }
    if (existing) {
        read_display_text_ascii(atext, sizeof(atext));
        widen_ascii(atext, wtext, 16);
        apply_text_to_label((DWORD)existing, wtext);
        track_label((DWORD)existing);
        InterlockedIncrement(&g_scene_gen);
        return;
    }

    __try {
        hr = g_xui.scene_create(L"", L"gem://BattPct.xur", NULL, &frag);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(16, "XuiSceneCreate BattPct.xur");
        return;
    }
    if (FAILED(hr) || !frag) {
        log_fault_once(32, "BattPct.xur load failed");
        return;
    }
    keep_frag_alive(frag);

    __try {
        if (g_xui.get_desc(frag, L"battPctText", &lbl, 0) != 0) lbl = NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(64, "get_desc battPctText");
        return;
    }
    if (!lbl) {
        log_fault_once(128, "battPctText missing in fragment");
        return;
    }

    __try {
        if (g_xui.get_parent((DWORD)lbl, &parent) == 0 && parent)
            g_xui.unlink((DWORD)lbl);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(256, "XuiElementUnlink");
        return;
    }

    __try {
        hr = g_xui.add_child(batt, lbl);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(512, "XuiElementAddChild");
        return;
    }
    if (FAILED(hr)) {
        log_fault_once(1024, "AddChild returned failure");
        return;
    }

    pos[0] = LABEL_REL_X;
    pos[1] = LABEL_REL_Y;
    pos[2] = LABEL_REL_Z;
    __try {
        g_xui.set_pos(lbl, pos);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(2048, "XuiElementSetPosition");
    }

    read_display_text_ascii(atext, sizeof(atext));
    widen_ascii(atext, wtext, 16);
    apply_text_to_label((DWORD)lbl, wtext);
    track_label((DWORD)lbl);
    InterlockedIncrement(&g_scene_gen);

    if (InterlockedCompareExchange(&g_inject_logged, 1, 0) == 0) {
        diag_log("injected battPctText=0x%08lx under batt=0x%08lx text=[%s]",
                 (unsigned long)(DWORD)lbl, (unsigned long)(DWORD)batt, atext);
    }
}

static HRESULT scene_create_proxy(DWORD a1, const wchar_t* uri,
                                  DWORD a3, DWORD a4, DWORD a5, void** out) {
    HRESULT hr = (HRESULT)0x80004005L;
    void*   scene = NULL;

    __try {
        hr = g_next_scene_create(a1, uri, a3, a4, a5, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_fault_once(4096, "next XuiSceneCreateEx");
        return hr;
    }

    if (SUCCEEDED(hr) && out) {
        __try { scene = *out; } __except (EXCEPTION_EXECUTE_HANDLER) { scene = NULL; }
        if (scene) inject_into_scene(scene);
    }
    return hr;
}

static void ui_refresh_cb(void* ctx) {
    char    atext[16];
    wchar_t wtext[16];
    int     i, active = 0;
    (void)ctx;

    read_display_text_ascii(atext, sizeof(atext));
    widen_ascii(atext, wtext, 16);

    for (i = 0; i < LABEL_TRACK_MAX; i++) {
        DWORD h = g_labels[i];
        if (!h) continue;
        if (!handle_is_valid(h)) {
            g_labels[i] = 0;
            continue;
        }
        apply_text_to_label(h, wtext);
        active++;
    }
    InterlockedExchange(&g_active_labels, active);
    InterlockedExchange(&g_queued, 0);
}

static DWORD WINAPI worker_thread(void* param) {
    HANDLE hEvt;
    char   last_text[16];
    LONG   last_gen = -1;
    int    has_last = 0;
    (void)param;

    last_text[0] = '\0';
    hEvt = CreateEventW(NULL, FALSE, FALSE,
                        g_is_servicesd ? BATT_IPC_EVT_SERVICESD : BATT_IPC_EVT_GEMSTONE);

    for (;;) {
        if (hEvt) {
            if (WaitForSingleObject(hEvt, UI_FALLBACK_MS) == WAIT_FAILED) {
                CloseHandle(hEvt);
                hEvt = NULL;
                Sleep(UI_FALLBACK_MS);
            }
        } else {
            Sleep(UI_FALLBACK_MS);
        }

        if (InterlockedCompareExchange(&g_active_labels, 0, 0) <= 0) {
            has_last = 0;
            continue;
        }

        {
            char cur[16];
            LONG cur_gen = InterlockedCompareExchange(&g_scene_gen, 0, 0);
            read_display_text_ascii(cur, sizeof(cur));
            if (has_last && cur_gen == last_gen && strcmp(last_text, cur) == 0)
                continue;
            if (InterlockedCompareExchange(&g_queued, 1, 0) == 0) {
                if (lyra_ui_post(ui_refresh_cb, NULL) == 0) {
                    memcpy(last_text, cur, sizeof(last_text));
                    last_gen = cur_gen;
                    has_last = 1;
                } else {
                    InterlockedExchange(&g_queued, 0);
                }
            }
        }
    }
    return 0;
}

static int resolve_xui(void) {
    HMODULE x = GetModuleHandleW(L"xuidll.dll");
    if (!x) return 0;

    g_xui.scene_create = (XuiSceneCreateFn)  GetProcAddress(x, L"XuiSceneCreate");
    g_xui.get_desc     = (XuiGetDescByIdFn)  GetProcAddress(x, L"XuiElementGetDescendantById");
    g_xui.get_parent   = (XuiGetParentFn)    GetProcAddress(x, L"XuiElementGetParent");
    g_xui.unlink       = (XuiUnlinkFn)       GetProcAddress(x, L"XuiElementUnlink");
    g_xui.add_child    = (XuiAddChildFn)     GetProcAddress(x, L"XuiElementAddChild");
    g_xui.set_pos      = (XuiSetPosFn)       GetProcAddress(x, L"XuiElementSetPosition");
    g_xui.set_dirty    = (XuiSetDirtyFn)     GetProcAddress(x, L"XuiElementSetDirty");
    g_xui.valid_handle = (XuiHandleIsValidFn)GetProcAddress(x, L"XuiHandleIsValid");
    g_xui.set_text     = (XuiTextSetTextFn)  GetProcAddress(x, L"XuiTextElementSetText");

    return g_xui.scene_create && g_xui.get_desc && g_xui.get_parent &&
           g_xui.unlink && g_xui.add_child && g_xui.set_pos && g_xui.set_text;
}

static int hook_iat_slot(DWORD slot_addr) {
    MEMORY_BASIC_INFORMATION mbi;
    DWORD orig = 0;

    __try {
        if (!VirtualQuery((void*)slot_addr, &mbi, sizeof(mbi)))
            return -1;
        if (mbi.Protect != PAGE_READWRITE && mbi.Protect != PAGE_EXECUTE_READWRITE)
            return -2;
        orig = *(volatile DWORD*)slot_addr;
        if (orig < 0x00010000u)
            return -3;
        g_next_scene_create = (XuiSceneCreateExFn)orig;
        if ((DWORD)InterlockedCompareExchange((volatile LONG*)slot_addr,
                                              (LONG)(DWORD)&scene_create_proxy,
                                              (LONG)orig) != orig) {
            g_next_scene_create = NULL;
            return -4;
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_next_scene_create = NULL;
        return -5;
    }
}

__declspec(dllexport) int BattPctUiInstall(void) {
    DWORD  iat_slot;
    int    rc;
    HANDLE th;

    g_is_servicesd = (GetModuleHandleW(L"zhud_serv.dll") != NULL);
    if (!resolve_xui()) {
        diag_log("BattPctUiInstall: required xuidll exports missing (is_sd=%d)", g_is_servicesd);
        return -1;
    }

    iat_slot = g_is_servicesd ? ICON_HOST_IAT_SERVICESD : ICON_HOST_IAT_GEMSTONE;
    rc = hook_iat_slot(iat_slot);
    if (rc != 0) {
        diag_log("BattPctUiInstall: IAT hook failed rc=%d slot=0x%08lx is_sd=%d",
                 rc, (unsigned long)iat_slot, g_is_servicesd);
        return -1;
    }

    th = CreateThread(NULL, 0, worker_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);

    diag_log("BattPctUiInstall OK version=%s is_sd=%d slot=0x%08lx next=0x%08lx lyra=%d",
             BATT_MOD_VERSION, g_is_servicesd, (unsigned long)iat_slot,
             (unsigned long)(DWORD)g_next_scene_create, lyra_runtime_available());
    return 0;
}

BOOL WINAPI DllMain(HANDLE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}
