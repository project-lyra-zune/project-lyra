#ifndef TEST_PM_H
#define TEST_PM_H

#include "windows.h"

typedef enum { D0, D1, D2, D3, D4 } CEDEVICE_POWER_STATE;

#define POWER_NAME 1u
#define POWER_FORCE 0x1000u
#define POWER_STATE_BACKLIGHTON 0x10000u

HANDLE SetPowerRequirement(PVOID, CEDEVICE_POWER_STATE, ULONG, PVOID, ULONG);
DWORD ReleasePowerRequirement(HANDLE);
DWORD GetDevicePower(PVOID, DWORD, CEDEVICE_POWER_STATE *);
DWORD GetSystemPowerState(WCHAR *, DWORD, DWORD *);

#endif
