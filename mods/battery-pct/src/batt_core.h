#ifndef BATT_CORE_H
#define BATT_CORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BATT_MOD_VERSION    "1.0.2"
#define BATT_LOG_MAX_BYTES  262144UL   /* 256 KB */
#define BATT_LOG_PERIOD_MS  60000U     /* 60 s normal logging cadence */
#define BATT_JUMP_THRESHOLD 2          /* immediate log on >= 2% jump */

#define BATT_FLAG_CHARGING  0x08U
#define BATT_FLAG_UNKNOWN   0xFFU

typedef enum {
    BATT_API_FAIL = 0,
    BATT_API_EX1  = 1,
    BATT_API_EX2  = 2
} BattApiKind;

typedef enum {
    BATT_SRC_NONE = 0,
    BATT_SRC_API  = 1,
    BATT_SRC_VOLT = 2
} BattSrc;

typedef struct {
    int year;
    int month;
    int day;
    int hour;
    int minute;
    int second;
} BattTime;

typedef struct {
    BattApiKind  api_kind;
    unsigned int api_ret;
    unsigned int ac_line_status;
    unsigned int battery_flag;
    unsigned int battery_life_percent;
    unsigned int battery_life_time;
    unsigned int battery_full_life_time;
    unsigned int backup_battery_flag;
    unsigned int backup_battery_life_percent;
    unsigned int backup_battery_life_time;
    unsigned int backup_battery_full_life_time;
    unsigned int battery_voltage;          /* mV */
    int          battery_current;          /* mA (signed) */
    int          battery_average_current;  /* mA (signed) */
    unsigned int battery_average_interval; /* ms */
    unsigned int battery_mah_consumed;     /* mAh */
    int          battery_temperature;      /* 0.1 deg C (signed) */
    unsigned int backup_battery_voltage;   /* mV */
    unsigned int battery_chemistry;
} BattRawStatus;

typedef struct {
    int          pct;      /* 0..100, or -1 if unknown */
    BattSrc      src;
    int          raw_pct;  /* raw BatteryLifePercent (0..255) */
    int          ac;       /* 0=offline, 1=online, 2=backup, -1=unknown */
    int          charging; /* 0 or 1 */
    unsigned int mv;       /* BatteryVoltage in mV (0 if unavailable) */
    unsigned int flag;     /* raw BatteryFlag (0..255) */
} BattSample;

typedef struct {
    int          has_prev;
    int          prev_pct;
    BattSrc      prev_src;
    int          prev_ac;
    int          prev_charging;
    unsigned int last_log_tick;
} BattLogState;

typedef enum { SCREEN_ON, SCREEN_OFF } BattScreenState;

typedef enum {
    BATT_SCREEN_SAMPLE,
    BATT_SCREEN_ENTER_OFF,
    BATT_SCREEN_STAY_OFF,
    BATT_SCREEN_RESUME
} BattScreenAction;

/* An unknown display read (-1) retains the previous screen state. */
BattScreenAction batt_screen_action(BattScreenState previous, int display_on);
unsigned int batt_screen_off_seconds(unsigned int off_tick, unsigned int now_tick);

/* Estimate Li-ion state of charge (0..100) from cell voltage in mV using a
 * piecewise-linear single-cell 3.7V/4.2V open-circuit discharge curve.
 * Returns -1 if mv is 0 or outside the plausible single-cell range (2500..4600 mV). */
int batt_voltage_to_percent(unsigned int mv);

/* Resolve raw WinCE power status into a normalized BattSample (handling
 * BatteryLifePercent==255 or >100 via voltage fallback, and guarding against
 * BatteryFlag==0xFF having the charging bit set). */
void batt_resolve_sample(const BattRawStatus* raw, BattSample* out);

/* Return 1 if the status-bar % overlay should be hidden:
 * - sample is NULL (no sample yet),
 * - on AC power (ac == 1) or charging flag set (charging != 0; unknown flag
 *   0xFF is already excluded by batt_resolve_sample), or
 * - battery data is unavailable (src == BATT_SRC_NONE) while AC/charging state
 *   is unknown (ac < 0).
 * Returns 0 otherwise (including unplugged with no usable battery data, which
 * renders as "--%"). */
int batt_should_hide_ui(const BattSample* sample);

/* Format short display string for the HUD ("87%", "100%", "82%~", "--%", or
 * "" when batt_should_hide_ui(sample) is true).
 * Returns length written (excluding NUL; 0 when hidden), or -1 on error. */
int batt_format_ui_ascii(const BattSample* sample, char* buf, size_t cap);

/* Format UTC ISO-8601 log lines (each includes trailing '\n').
 * Returns length written (excluding NUL), or -1 on error. */
int batt_format_start_line(const BattTime* t, const char* version,
                           char* buf, size_t cap);
int batt_format_screen_off_line(const BattTime* t, int last_pct,
                                char* buf, size_t cap);
int batt_format_screen_on_line(const BattTime* t, unsigned int resumed_after_s,
                               char* buf, size_t cap);
int batt_format_fields_line(const BattTime* t, const BattRawStatus* raw,
                            char* buf, size_t cap);
int batt_format_sample_line(const BattTime* t, const BattSample* sample,
                            char* buf, size_t cap);

/* Decide whether a new sample should be written to battery.log now.
 * Returns 1 if first sample, charging/AC changed, source changed, >=2% jump,
 * or period_ms elapsed since last_log_tick; otherwise 0. */
int batt_should_log(const BattLogState* st, const BattSample* s,
                    unsigned int now_tick, unsigned int period_ms,
                    const char** reason_out);

/* Off wakes never log samples. The resume sample starts a new log period
 * when the caller records it with batt_log_state_record. */
int batt_should_log_screen_sample(BattScreenAction action, const BattLogState* st,
                                  const BattSample* s, unsigned int now_tick);

/* Update BattLogState after writing a sample line. */
void batt_log_state_record(BattLogState* st, const BattSample* s,
                           unsigned int now_tick);

/* Return 1 if current log file size exceeds max_bytes and must be rotated. */
int batt_needs_rotation(unsigned long file_size_bytes, unsigned long max_bytes);

/* Platform-agnostic rotation helper: if cur_size > max_bytes, deletes bak_path
 * and renames cur_path -> bak_path via callbacks. Returns 1 if rotated, 0 if
 * not needed, -1 on rename failure. */
typedef int (*BattDeleteFn)(const void* path, void* ctx);
typedef int (*BattRenameFn)(const void* src, const void* dst, void* ctx);

int batt_rotate_log_ops(unsigned long cur_size, unsigned long max_bytes,
                        const void* cur_path, const void* bak_path,
                        BattDeleteFn del_fn, BattRenameFn ren_fn, void* ctx);

#ifdef __cplusplus
}
#endif

#endif /* BATT_CORE_H */
