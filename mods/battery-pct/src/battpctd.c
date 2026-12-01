/* battpctd.exe - Low-power battery logger & IPC publisher for Zune HD (Project Lyra).
 *
 * Logs UTC battery samples to \Flash2\automation\mods\battery-pct\battery.log
 * every 60 seconds (and immediately on charging-state change or >= 2% jump),
 * rotating to battery.log.1 when > 256 KB. Publishes the latest formatted %
 * string to a shared memory block for battpct_ui.dll (gemstone & servicesd).
 *
 * Low-power design: no busy loops, no CPU clock votes, no power requirements.
 * Blocks on WinCE RequestPowerNotifications msgqueue with a 60 s timeout
 * (falling back to 30 s Sleep if power notifications are unavailable).
 */

#include <windows.h>
#include <pm.h>
#include <msgqueue.h>
#include <string.h>

#include "batt_core.h"
#include "batt_ce_power.h"
#include "batt_ipc.h"

#define LOG_DIR_1     L"\\Flash2"
#define LOG_DIR_2     L"\\Flash2\\automation"
#define LOG_DIR_3     L"\\Flash2\\automation\\mods"
#define LOG_DIR_4     L"\\Flash2\\automation\\mods\\battery-pct"
#define LOG_PATH      L"\\Flash2\\automation\\mods\\battery-pct\\battery.log"
#define LOG_BAK_PATH  L"\\Flash2\\automation\\mods\\battery-pct\\battery.log.1"
#define SINGLETON_MTX L"zune-mod-battpctd-singleton"

#define FALLBACK_POLL_MS 30000U
#define MIN_WAIT_MS       1000U

typedef struct {
    HANDLE           hMap;
    BattSharedState* view;
    HANDLE           hEvtGem;
    HANDLE           hEvtSvc;
    char             last_text[16];
    int              last_hidden;
    int              last_ac;
    int              last_charging;
    int              has_state;
} DaemonIpc;

static void ensure_log_dir(void) {
    CreateDirectoryW(LOG_DIR_1, NULL);
    CreateDirectoryW(LOG_DIR_2, NULL);
    CreateDirectoryW(LOG_DIR_3, NULL);
    CreateDirectoryW(LOG_DIR_4, NULL);
}

static int ce_delete_file(const void* path, void* ctx) {
    (void)ctx;
    return DeleteFileW((const wchar_t*)path) ? 0 : -1;
}

static int ce_rename_file(const void* src, const void* dst, void* ctx) {
    (void)ctx;
    return MoveFileW((const wchar_t*)src, (const wchar_t*)dst) ? 0 : -1;
}

static void append_log_line(const char* line, int len) {
    HANDLE h;
    DWORD sz, written;

    if (!line || len <= 0) return;
    ensure_log_dir();

    h = CreateFileW(LOG_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    sz = GetFileSize(h, NULL);
    if (sz != 0xFFFFFFFFUL && batt_needs_rotation((unsigned long)sz, BATT_LOG_MAX_BYTES)) {
        CloseHandle(h);
        if (batt_rotate_log_ops((unsigned long)sz, BATT_LOG_MAX_BYTES,
                                LOG_PATH, LOG_BAK_PATH,
                                ce_delete_file, ce_rename_file, NULL) == 1) {
            h = CreateFileW(LOG_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) return;
        } else {
            /* Rotation failed; reopen and append anyway so data is not silently lost. */
            h = CreateFileW(LOG_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) return;
        }
    }

    SetFilePointer(h, 0, NULL, FILE_END);
    written = 0;
    WriteFile(h, line, (DWORD)len, &written, NULL);
    FlushFileBuffers(h);
    CloseHandle(h);
}

static void ipc_init(DaemonIpc* ipc) {
    memset(ipc, 0, sizeof(*ipc));
    ipc->hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                   0, (DWORD)sizeof(BattSharedState), BATT_IPC_MAP_NAME);
    if (ipc->hMap) {
        ipc->view = (BattSharedState*)MapViewOfFile(ipc->hMap, FILE_MAP_WRITE,
                                                    0, 0, sizeof(BattSharedState));
        if (ipc->view) {
            memset(ipc->view, 0, sizeof(*ipc->view));
            ipc->view->magic = BATT_IPC_MAGIC;
            ipc->view->version = BATT_IPC_VERSION;
        }
    }
    ipc->hEvtGem = CreateEventW(NULL, FALSE, FALSE, BATT_IPC_EVT_GEMSTONE);
    ipc->hEvtSvc = CreateEventW(NULL, FALSE, FALSE, BATT_IPC_EVT_SERVICESD);
}

static void ipc_publish(DaemonIpc* ipc, const BattSample* s, DWORD now_tick) {
    char text[16];
    int hidden;
    int changed;

    if (!ipc || !s) return;
    hidden = batt_should_hide_ui(s);
    if (batt_format_ui_ascii(s, text, sizeof(text)) < 0) {
        text[0] = '\0';
        hidden = 1;
    }

    if (ipc->view) {
        InterlockedIncrement(&ipc->view->seq); /* odd: writer active */
        ipc->view->magic = BATT_IPC_MAGIC;
        ipc->view->version = BATT_IPC_VERSION;
        ipc->view->pct = s->pct;
        ipc->view->src = (int)s->src;
        ipc->view->ac = s->ac;
        ipc->view->charging = s->charging;
        ipc->view->hidden = hidden;
        ipc->view->mv = (DWORD)s->mv;
        ipc->view->flag = (DWORD)s->flag;
        ipc->view->tick = now_tick;
        memcpy(ipc->view->text, text, sizeof(ipc->view->text));
        InterlockedIncrement(&ipc->view->seq); /* even: snapshot stable */
    }

    changed = (!ipc->has_state ||
               ipc->last_hidden != hidden ||
               ipc->last_ac != s->ac ||
               ipc->last_charging != s->charging ||
               strcmp(ipc->last_text, text) != 0);
    if (changed) {
        memcpy(ipc->last_text, text, sizeof(ipc->last_text));
        ipc->last_hidden = hidden;
        ipc->last_ac = s->ac;
        ipc->last_charging = s->charging;
        ipc->has_state = 1;
        if (ipc->hEvtGem) SetEvent(ipc->hEvtGem);
        if (ipc->hEvtSvc) SetEvent(ipc->hEvtSvc);
    }
}

static void drain_power_queue(HANDLE hMsgQ) {
    unsigned char buf[sizeof(POWER_BROADCAST) + 128];
    DWORD cb = 0;
    DWORD flags = 0;
    int i;
    if (!hMsgQ) return;
    for (i = 0; i < 16; i++) {
        if (!ReadMsgQueue(hMsgQ, buf, (DWORD)sizeof(buf), &cb, 0, &flags))
            break;
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmd, int nShow) {
    HANDLE       hMutex;
    DaemonIpc    ipc;
    BattLogState log_state;
    BattRawStatus raw;
    BattSample   sample;
    BattTime     now_utc;
    char         line[320];
    int          len;
    DWORD        now_tick;
    HANDLE       hMsgQ = NULL;
    HANDLE       hPowerNotif = NULL;

    (void)hInst; (void)hPrev; (void)lpCmd; (void)nShow;

    hMutex = CreateMutexW(NULL, FALSE, SINGLETON_MTX);
    if (hMutex != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        return 0;
    }

    memset(&log_state, 0, sizeof(log_state));
    ipc_init(&ipc);

    /* Startup banner + one-time raw FIELDS dump + initial sample. */
    batt_ce_utc_now(&now_utc);
    len = batt_format_start_line(&now_utc, BATT_MOD_VERSION, line, sizeof(line));
    if (len > 0) append_log_line(line, len);

    batt_ce_query_power(&raw);
    now_tick = GetTickCount();
    batt_ce_utc_now(&now_utc);
    len = batt_format_fields_line(&now_utc, &raw, line, sizeof(line));
    if (len > 0) append_log_line(line, len);

    batt_resolve_sample(&raw, &sample);
    ipc_publish(&ipc, &sample, now_tick);
    len = batt_format_sample_line(&now_utc, &sample, line, sizeof(line));
    if (len > 0) append_log_line(line, len);
    batt_log_state_record(&log_state, &sample, (unsigned int)now_tick);

    /* Optional event-driven wakeup for immediate AC/charging/battery-info changes.
     * If unavailable, we simply fall back to a 30 s sleep-based poll. */
    {
        MSGQUEUEOPTIONS opt;
        memset(&opt, 0, sizeof(opt));
        opt.dwSize = sizeof(opt);
        opt.dwFlags = MSGQUEUE_NOPRECOMMIT;
        opt.dwMaxMessages = 8;
        opt.cbMaxMessage = sizeof(POWER_BROADCAST) + 64;
        opt.bReadAccess = TRUE;
        hMsgQ = CreateMsgQueue(NULL, &opt);
        if (hMsgQ) {
            hPowerNotif = RequestPowerNotifications(
                hMsgQ, PBT_POWERINFOCHANGE | PBT_POWERSTATUSCHANGE | PBT_TRANSITION);
            if (!hPowerNotif) {
                CloseMsgQueue(hMsgQ);
                hMsgQ = NULL;
            }
        }
    }

    for (;;) {
        if (hMsgQ && hPowerNotif) {
            DWORD elapsed = GetTickCount() - (DWORD)log_state.last_log_tick;
            DWORD wait_ms = (elapsed >= BATT_LOG_PERIOD_MS)
                                ? MIN_WAIT_MS
                                : (BATT_LOG_PERIOD_MS - elapsed);
            DWORD wr;
            if (wait_ms < MIN_WAIT_MS) wait_ms = MIN_WAIT_MS;
            if (wait_ms > BATT_LOG_PERIOD_MS) wait_ms = BATT_LOG_PERIOD_MS;

            wr = WaitForSingleObject(hMsgQ, wait_ms);
            if (wr == WAIT_OBJECT_0) {
                drain_power_queue(hMsgQ);
            } else if (wr == WAIT_FAILED) {
                StopPowerNotifications(hPowerNotif);
                CloseMsgQueue(hMsgQ);
                hPowerNotif = NULL;
                hMsgQ = NULL;
                Sleep(FALLBACK_POLL_MS);
            }
        } else {
            Sleep(FALLBACK_POLL_MS);
        }

        batt_ce_query_power(&raw);
        now_tick = GetTickCount();
        batt_resolve_sample(&raw, &sample);
        ipc_publish(&ipc, &sample, now_tick);

        if (batt_should_log(&log_state, &sample, (unsigned int)now_tick,
                            BATT_LOG_PERIOD_MS, NULL)) {
            batt_ce_utc_now(&now_utc);
            len = batt_format_sample_line(&now_utc, &sample, line, sizeof(line));
            if (len > 0) append_log_line(line, len);
            batt_log_state_record(&log_state, &sample, (unsigned int)now_tick);
        }
    }

    /* Unreachable, kept for completeness. */
    if (hPowerNotif) StopPowerNotifications(hPowerNotif);
    if (hMsgQ) CloseMsgQueue(hMsgQ);
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
