/* battpctd.exe - Low-power battery logger & IPC publisher for Zune HD (Project Lyra).
 *
 * While the display is on, logs UTC battery samples to \Flash2\automation\mods\battery-pct\battery.log
 * every 60 seconds (and immediately on charging-state change or >= 2% jump),
 * rotating to battery.log.1 when > 256 KB. Publishes the latest formatted %
 * string to a shared memory block for battpct_ui.dll (gemstone & servicesd).
 *
 * Low-power design: no busy loops, no CPU clock votes, no power requirements.
 * Waits on power notifications and scene refresh requests. While the display
 * is off, the five-minute timeout only rechecks its device power state.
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
#define SCREEN_OFF_RECHECK_MS 300000U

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

static void append_log_line(const char* line, int len, int screen_on) {
    HANDLE h;
    DWORD sz, written;

    if (!line || len <= 0) return;
    if (screen_on) ensure_log_dir();

    h = CreateFileW(LOG_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, screen_on ? OPEN_ALWAYS : OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    if (screen_on) {
        sz = GetFileSize(h, NULL);
        if (sz != INVALID_FILE_SIZE && batt_needs_rotation(sz, BATT_LOG_MAX_BYTES)) {
            CloseHandle(h);
            (void)batt_rotate_log_ops(sz, BATT_LOG_MAX_BYTES, LOG_PATH, LOG_BAK_PATH,
                                      ce_delete_file, ce_rename_file, NULL);
            h = CreateFileW(LOG_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) return;
        }
    }

    SetFilePointer(h, 0, NULL, FILE_END);
    written = 0;
    WriteFile(h, line, (DWORD)len, &written, NULL);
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
    char text[16] = {0};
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

static int wait_for_wake(BattScreenState screen, const BattLogState* log_state,
                         HANDLE* msg_queue, HANDLE* power_notif, HANDLE* refresh) {
    HANDLE handles[2];
    DWORD count = 0;
    DWORD wait_ms = SCREEN_OFF_RECHECK_MS;
    DWORD result;

    if (screen == SCREEN_ON) {
        DWORD elapsed;
        if (!*msg_queue) {
            Sleep(FALLBACK_POLL_MS);
            return 0;
        }
        elapsed = GetTickCount() - (DWORD)log_state->last_log_tick;
        wait_ms = elapsed < BATT_LOG_PERIOD_MS ? BATT_LOG_PERIOD_MS - elapsed : 0;
        if (wait_ms < MIN_WAIT_MS) wait_ms = MIN_WAIT_MS;
    }

    if (*msg_queue) handles[count++] = *msg_queue;
    if (*refresh) handles[count++] = *refresh;
    if (count == 0) {
        Sleep(wait_ms);
        return 0;
    }

    result = WaitForMultipleObjects(count, handles, FALSE, wait_ms);
    if (result == WAIT_FAILED) {
        if (*msg_queue) {
            StopPowerNotifications(*power_notif);
            CloseMsgQueue(*msg_queue);
            *power_notif = NULL;
            *msg_queue = NULL;
        } else {
            CloseHandle(*refresh);
            *refresh = NULL;
        }
        return 0;
    }
    return *msg_queue && result == WAIT_OBJECT_0;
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
    HANDLE       hRefresh;
    BattScreenState screen = SCREEN_ON;
    unsigned int off_tick = 0;
    int          last_pct = -1;
    int          queue_ready = 0;

    (void)hInst; (void)hPrev; (void)lpCmd; (void)nShow;

    hMutex = CreateMutexW(NULL, FALSE, SINGLETON_MTX);
    if (hMutex != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        return 0;
    }

    memset(&log_state, 0, sizeof(log_state));
    ipc_init(&ipc);

    hRefresh = CreateEventW(NULL, FALSE, FALSE, BATT_IPC_EVT_REFRESH);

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
                hMsgQ, PBT_POWERINFOCHANGE | PBT_POWERSTATUSCHANGE | PBT_TRANSITION | PBT_RESUME);
            if (!hPowerNotif) {
                CloseMsgQueue(hMsgQ);
                hMsgQ = NULL;
            }
        }
    }

    for (;;) {
        BattScreenAction action = batt_screen_action(screen, batt_ce_display_on());
        if (queue_ready) drain_power_queue(hMsgQ);

        if (action == BATT_SCREEN_ENTER_OFF) {
            screen = SCREEN_OFF;
            off_tick = (unsigned int)GetTickCount();
            batt_ce_utc_now(&now_utc);
            len = batt_format_screen_off_line(&now_utc, last_pct, line, sizeof(line));
            append_log_line(line, len, 0);
        } else if (action != BATT_SCREEN_STAY_OFF) {
            unsigned int resumed_after_s = 0;
            if (action == BATT_SCREEN_RESUME)
                resumed_after_s = batt_screen_off_seconds(off_tick, (unsigned int)GetTickCount());

            screen = SCREEN_ON;
            batt_ce_query_power(&raw);
            now_tick = GetTickCount();
            batt_resolve_sample(&raw, &sample);
            last_pct = sample.pct;
            ipc_publish(&ipc, &sample, now_tick);

            if (batt_should_log_screen_sample(action, &log_state, &sample, (unsigned int)now_tick)) {
                batt_ce_utc_now(&now_utc);
                if (!log_state.has_prev) {
                    len = batt_format_start_line(&now_utc, BATT_MOD_VERSION, line, sizeof(line));
                    append_log_line(line, len, 1);
                    len = batt_format_fields_line(&now_utc, &raw, line, sizeof(line));
                    append_log_line(line, len, 1);
                }
                if (action == BATT_SCREEN_RESUME) {
                    len = batt_format_screen_on_line(&now_utc, resumed_after_s, line, sizeof(line));
                    append_log_line(line, len, 1);
                }
                len = batt_format_sample_line(&now_utc, &sample, line, sizeof(line));
                append_log_line(line, len, 1);
                batt_log_state_record(&log_state, &sample, (unsigned int)now_tick);
            }
        }

        queue_ready = wait_for_wake(screen, &log_state, &hMsgQ, &hPowerNotif, &hRefresh);
    }

    /* Unreachable, kept for completeness. */
    if (hPowerNotif) StopPowerNotifications(hPowerNotif);
    if (hMsgQ) CloseMsgQueue(hMsgQ);
    if (hRefresh) CloseHandle(hRefresh);
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
