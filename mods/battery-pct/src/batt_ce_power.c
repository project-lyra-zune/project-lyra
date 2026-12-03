#include "batt_ce_power.h"

#include <windows.h>
#include <pm.h>
#include <string.h>

int batt_ce_display_on(void) {
    CEDEVICE_POWER_STATE state;
    const wchar_t* display = L"{24327589-6EEA-4fb7-B57E-3C8373CC1C46}\\DSP1:";

    if (GetDevicePower((PVOID)display, POWER_NAME, &state) != ERROR_SUCCESS)
        return -1;
    if (state == D4) return 0;
    return state >= D0 && state <= D3 ? 1 : -1;
}

void batt_ce_query_power(BattRawStatus* out) {
    SYSTEM_POWER_STATUS_EX2 st2;
    SYSTEM_POWER_STATUS_EX  st1;
    DWORD ret2;

    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->api_kind = BATT_API_FAIL;
    out->ac_line_status = AC_LINE_UNKNOWN;
    out->battery_flag = BATTERY_FLAG_UNKNOWN;
    out->battery_life_percent = BATTERY_PERCENTAGE_UNKNOWN;
    out->battery_life_time = BATTERY_LIFE_UNKNOWN;
    out->battery_full_life_time = BATTERY_LIFE_UNKNOWN;
    out->backup_battery_flag = BATTERY_FLAG_UNKNOWN;
    out->backup_battery_life_percent = BATTERY_PERCENTAGE_UNKNOWN;
    out->backup_battery_life_time = BATTERY_LIFE_UNKNOWN;
    out->backup_battery_full_life_time = BATTERY_LIFE_UNKNOWN;
    out->battery_chemistry = BATTERY_CHEMISTRY_UNKNOWN;

    memset(&st2, 0, sizeof(st2));
    ret2 = GetSystemPowerStatusEx2(&st2, (DWORD)sizeof(st2), TRUE);
    if (ret2 > 0) {
        out->api_kind = BATT_API_EX2;
        out->api_ret = (unsigned int)ret2;
        out->ac_line_status = st2.ACLineStatus;
        out->battery_flag = st2.BatteryFlag;
        out->battery_life_percent = st2.BatteryLifePercent;
        out->battery_life_time = st2.BatteryLifeTime;
        out->battery_full_life_time = st2.BatteryFullLifeTime;
        out->backup_battery_flag = st2.BackupBatteryFlag;
        out->backup_battery_life_percent = st2.BackupBatteryLifePercent;
        out->backup_battery_life_time = st2.BackupBatteryLifeTime;
        out->backup_battery_full_life_time = st2.BackupBatteryFullLifeTime;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BatteryVoltage) + sizeof(DWORD))
            out->battery_voltage = st2.BatteryVoltage;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BatteryCurrent) + sizeof(DWORD))
            out->battery_current = (int)(LONG)st2.BatteryCurrent;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BatteryAverageCurrent) + sizeof(DWORD))
            out->battery_average_current = (int)(LONG)st2.BatteryAverageCurrent;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BatteryAverageInterval) + sizeof(DWORD))
            out->battery_average_interval = st2.BatteryAverageInterval;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BatterymAHourConsumed) + sizeof(DWORD))
            out->battery_mah_consumed = st2.BatterymAHourConsumed;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BatteryTemperature) + sizeof(DWORD))
            out->battery_temperature = (int)(LONG)st2.BatteryTemperature;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BackupBatteryVoltage) + sizeof(DWORD))
            out->backup_battery_voltage = st2.BackupBatteryVoltage;
        if (ret2 >= offsetof(SYSTEM_POWER_STATUS_EX2, BatteryChemistry) + sizeof(BYTE))
            out->battery_chemistry = st2.BatteryChemistry;
        return;
    }

    memset(&st1, 0, sizeof(st1));
    if (GetSystemPowerStatusEx(&st1, TRUE)) {
        out->api_kind = BATT_API_EX1;
        out->api_ret = 1U;
        out->ac_line_status = st1.ACLineStatus;
        out->battery_flag = st1.BatteryFlag;
        out->battery_life_percent = st1.BatteryLifePercent;
        out->battery_life_time = st1.BatteryLifeTime;
        out->battery_full_life_time = st1.BatteryFullLifeTime;
        out->backup_battery_flag = st1.BackupBatteryFlag;
        out->backup_battery_life_percent = st1.BackupBatteryLifePercent;
        out->backup_battery_life_time = st1.BackupBatteryLifeTime;
        out->backup_battery_full_life_time = st1.BackupBatteryFullLifeTime;
    }
}

void batt_ce_utc_now(BattTime* out) {
    SYSTEMTIME st;
    if (!out) return;
    GetSystemTime(&st);
    out->year = (int)st.wYear;
    out->month = (int)st.wMonth;
    out->day = (int)st.wDay;
    out->hour = (int)st.wHour;
    out->minute = (int)st.wMinute;
    out->second = (int)st.wSecond;
}
