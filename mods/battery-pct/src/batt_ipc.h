#ifndef BATT_IPC_H
#define BATT_IPC_H

#include <windows.h>

#define BATT_IPC_MAGIC         0x42504354U /* 'BPCT' */
#define BATT_IPC_VERSION       2U
#define BATT_IPC_MAP_NAME      L"zune-mod-battpct-v1"
#define BATT_IPC_EVT_GEMSTONE  L"zune-mod-battpct-ui-gem"
#define BATT_IPC_EVT_SERVICESD L"zune-mod-battpct-ui-svc"
#define BATT_IPC_EVT_REFRESH   L"zune-mod-battpct-evt-refresh"

typedef struct {
    DWORD         magic;
    DWORD         version;
    volatile LONG seq;       /* even = stable, odd = writer updating */
    int           pct;       /* 0..100 or -1 */
    int           src;       /* BattSrc */
    int           ac;        /* 0/1/2/-1 */
    int           charging;  /* 0/1 */
    int           hidden;    /* 1 = hide overlay (AC/charging/unknown), 0 = show */
    DWORD         mv;
    DWORD         flag;
    DWORD         tick;
    char          text[16];  /* NUL-terminated ASCII: "87%", "82%~", "--%", or "" when hidden */
} BattSharedState;

#endif /* BATT_IPC_H */
