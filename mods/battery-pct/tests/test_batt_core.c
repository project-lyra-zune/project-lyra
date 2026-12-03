/* Host unit tests for Battery % portable logic (compiled with gcc). */
#define _POSIX_C_SOURCE 200809L
#include "batt_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

#define CHECK_STR(got, want) do { \
    if (strcmp((got), (want)) == 0) { \
        g_pass++; \
    } else { \
        fprintf(stderr, "FAIL %s:%d:\n  got : [%s]\n  want: [%s]\n", \
                __FILE__, __LINE__, (got), (want)); \
        g_fail++; \
    } \
} while (0)

static void test_voltage_curve(void) {
    unsigned int mv;
    int prev = -1;

    /* Invalid / out-of-range voltages */
    CHECK(batt_voltage_to_percent(0) == -1);
    CHECK(batt_voltage_to_percent(1200) == -1);
    CHECK(batt_voltage_to_percent(2499) == -1);
    CHECK(batt_voltage_to_percent(4601) == -1);
    CHECK(batt_voltage_to_percent(65535) == -1);

    /* Clamped endpoints within valid sensor range */
    CHECK(batt_voltage_to_percent(2500) == 0);
    CHECK(batt_voltage_to_percent(3200) == 0);
    CHECK(batt_voltage_to_percent(3300) == 0);
    CHECK(batt_voltage_to_percent(4200) == 100);
    CHECK(batt_voltage_to_percent(4350) == 100);
    CHECK(batt_voltage_to_percent(4600) == 100);

    /* Exact breakpoints */
    CHECK(batt_voltage_to_percent(3450) == 5);
    CHECK(batt_voltage_to_percent(3580) == 10);
    CHECK(batt_voltage_to_percent(3660) == 20);
    CHECK(batt_voltage_to_percent(3720) == 30);
    CHECK(batt_voltage_to_percent(3770) == 40);
    CHECK(batt_voltage_to_percent(3810) == 50);
    CHECK(batt_voltage_to_percent(3860) == 60);
    CHECK(batt_voltage_to_percent(3920) == 70);
    CHECK(batt_voltage_to_percent(3990) == 80);
    CHECK(batt_voltage_to_percent(4080) == 90);

    /* Midpoints */
    CHECK(batt_voltage_to_percent(3620) == 15);
    CHECK(batt_voltage_to_percent(3835) == 55);
    CHECK(batt_voltage_to_percent(4140) == 95);

    /* Monotonicity across full curve */
    for (mv = 3300; mv <= 4200; mv++) {
        int p = batt_voltage_to_percent(mv);
        if (p < prev || p < 0 || p > 100) {
            fprintf(stderr, "FAIL non-monotonic at %u mV: %d < %d\n", mv, p, prev);
            g_fail++;
            return;
        }
        prev = p;
    }
    g_pass++;
}

static void test_resolve_and_ui_format(void) {
    BattRawStatus raw;
    BattSample s;
    char ui[16];

    /* 1. Normal API percent (unplugged) */
    memset(&raw, 0, sizeof(raw));
    raw.api_kind = BATT_API_EX2;
    raw.api_ret = 56;
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 87;
    raw.battery_voltage = 3912;
    batt_resolve_sample(&raw, &s);
    CHECK(s.pct == 87);
    CHECK(s.src == BATT_SRC_API);
    CHECK(s.ac == 0);
    CHECK(s.charging == 0);
    CHECK(s.mv == 3912);
    CHECK(s.flag == 0x01);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 3);
    CHECK_STR(ui, "87%");

    /* 1b. Unplugged at 100% -> shown */
    raw.battery_life_percent = 100;
    batt_resolve_sample(&raw, &s);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 4);
    CHECK_STR(ui, "100%");

    /* 2. Charging flag set + AC online at 100% -> hidden ("") */
    raw.ac_line_status = 1;
    raw.battery_flag = 0x09; /* HIGH | CHARGING */
    raw.battery_life_percent = 100;
    batt_resolve_sample(&raw, &s);
    CHECK(s.pct == 100);
    CHECK(s.ac == 1);
    CHECK(s.charging == 1);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* 3. Unknown percent (255), unplugged -> voltage fallback with trailing '~' */
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 255;
    raw.battery_voltage = 3912; /* between 3860 (60%) and 3920 (70%) -> 69% */
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_VOLT);
    CHECK(s.raw_pct == 255);
    CHECK(s.pct == 69);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 4);
    CHECK_STR(ui, "69%~");

    /* 4. Out-of-range percent (>100), unplugged -> voltage fallback */
    raw.battery_life_percent = 120;
    raw.battery_voltage = 3810;
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_VOLT);
    CHECK(s.pct == 50);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 4);
    CHECK_STR(ui, "50%~");

    /* 5. All-unknown (ac=0xFF, flag=0xFF, pct=255, mv=0):
     *    BATTERY_FLAG_UNKNOWN (0xFF) must NOT be treated as charging, AND
     *    because both battery data and charging/AC state are unknown, UI shows ""
     *    rather than "--%". */
    raw.ac_line_status = 0xFF;
    raw.battery_flag = 0xFF;
    raw.battery_life_percent = 255;
    raw.battery_voltage = 0;
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_NONE);
    CHECK(s.pct == -1);
    CHECK(s.ac == -1);
    CHECK(s.charging == 0);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* 5b. NULL sample (no sample yet) -> hidden ("") */
    CHECK(batt_should_hide_ui(NULL) == 1);
    CHECK(batt_format_ui_ascii(NULL, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* 5c. Unplugged (ac=0) with no usable battery data -> "--%" */
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 255;
    raw.battery_voltage = 0;
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_NONE);
    CHECK(s.ac == 0);
    CHECK(s.charging == 0);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 3);
    CHECK_STR(ui, "--%");

    /* 6. EX1 API ignores battery_voltage field */
    memset(&raw, 0, sizeof(raw));
    raw.api_kind = BATT_API_EX1;
    raw.api_ret = 1;
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 255;
    raw.battery_voltage = 4000;
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_NONE);
    CHECK(s.mv == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 3);
    CHECK_STR(ui, "--%");

    /* 7. Small buffer safety (unplugged "--%" needs 4 bytes) */
    CHECK(batt_format_ui_ascii(&s, ui, 3) == -1);
    CHECK(ui[2] == '\0');
}

static void test_hide_while_charging(void) {
    BattRawStatus raw;
    BattSample s;
    BattLogState log_st;
    const char* reason = NULL;
    char ui[16];

    /* A. Hidden when ac == 1 (even if charging flag is NOT set, e.g. full on AC) */
    memset(&raw, 0, sizeof(raw));
    raw.api_kind = BATT_API_EX2;
    raw.api_ret = 56;
    raw.ac_line_status = 1;
    raw.battery_flag = 0x01; /* HIGH, not CHARGING */
    raw.battery_life_percent = 100;
    raw.battery_voltage = 4200;
    batt_resolve_sample(&raw, &s);
    CHECK(s.ac == 1);
    CHECK(s.charging == 0);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* A2. Hidden when ac == 1 even with flag == 0xFF (unknown flag) */
    raw.battery_flag = 0xFF;
    raw.battery_life_percent = 80;
    batt_resolve_sample(&raw, &s);
    CHECK(s.ac == 1);
    CHECK(s.charging == 0); /* 0xFF never counts as charging */
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* B. Hidden when charging flag (0x08) is set, even if ac == 0 */
    raw.ac_line_status = 0;
    raw.battery_flag = 0x08; /* BATTERY_FLAG_CHARGING */
    raw.battery_life_percent = 65;
    batt_resolve_sample(&raw, &s);
    CHECK(s.ac == 0);
    CHECK(s.charging == 1);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* C. NOT hidden for flag == 0xFF with ac == 0 (unknown flag guard) */
    raw.ac_line_status = 0;
    raw.battery_flag = 0xFF;
    raw.battery_life_percent = 74;
    batt_resolve_sample(&raw, &s);
    CHECK(s.ac == 0);
    CHECK(s.charging == 0);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 3);
    CHECK_STR(ui, "74%");

    /* C2. NOT hidden for flag == 0xFF with ac == 0 and no usable data -> "--%" */
    raw.battery_life_percent = 255;
    raw.battery_voltage = 0;
    batt_resolve_sample(&raw, &s);
    CHECK(s.ac == 0);
    CHECK(s.charging == 0);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 3);
    CHECK_STR(ui, "--%");

    /* D. Shown when unplugged */
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 58;
    raw.battery_voltage = 3850;
    batt_resolve_sample(&raw, &s);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 3);
    CHECK_STR(ui, "58%");

    /* E. Voltage-estimated "~" form hidden when charging or on AC */
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 255;
    raw.battery_voltage = 3912;
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_VOLT);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 4);
    CHECK_STR(ui, "69%~");

    /* E1. Same voltage sample with charging flag set -> hidden */
    raw.battery_flag = 0x09;
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_VOLT);
    CHECK(s.pct == 69);
    CHECK(s.charging == 1);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* E2. Same voltage sample on AC (ac=1, flag=0x01) -> hidden */
    raw.ac_line_status = 1;
    raw.battery_flag = 0x01;
    batt_resolve_sample(&raw, &s);
    CHECK(s.src == BATT_SRC_VOLT);
    CHECK(s.ac == 1);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");

    /* F. Transition sequence: unplug -> plug -> unplug (UI string + log trigger) */
    memset(&log_st, 0, sizeof(log_st));

    /* Step 1: Unplugged at 82% */
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 82;
    raw.battery_voltage = 4005;
    batt_resolve_sample(&raw, &s);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 3);
    CHECK_STR(ui, "82%");
    CHECK(batt_should_log(&log_st, &s, 1000U, BATT_LOG_PERIOD_MS, &reason) == 1);
    CHECK_STR(reason, "init");
    batt_log_state_record(&log_st, &s, 1000U);

    /* Step 2: Plugged in (ac=1, charging=1) -> UI becomes "", immediate log */
    raw.ac_line_status = 1;
    raw.battery_flag = 0x09;
    raw.battery_life_percent = 82;
    raw.battery_voltage = 4120;
    batt_resolve_sample(&raw, &s);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");
    CHECK(batt_should_log(&log_st, &s, 5000U, BATT_LOG_PERIOD_MS, &reason) == 1);
    CHECK_STR(reason, "charge");
    batt_log_state_record(&log_st, &s, 5000U);

    /* Step 3: Still on AC, finishes charging (ac=1, charging=0, 100%) -> still "" */
    raw.ac_line_status = 1;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 100;
    raw.battery_voltage = 4200;
    batt_resolve_sample(&raw, &s);
    CHECK(batt_should_hide_ui(&s) == 1);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 0);
    CHECK_STR(ui, "");
    CHECK(batt_should_log(&log_st, &s, 30000U, BATT_LOG_PERIOD_MS, &reason) == 1);
    CHECK_STR(reason, "charge");
    batt_log_state_record(&log_st, &s, 30000U);

    /* Step 4: Unplugged (ac=0, charging=0, 100%) -> UI reappears as "100%", immediate log */
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 100;
    raw.battery_voltage = 4180;
    batt_resolve_sample(&raw, &s);
    CHECK(batt_should_hide_ui(&s) == 0);
    CHECK(batt_format_ui_ascii(&s, ui, sizeof(ui)) == 4);
    CHECK_STR(ui, "100%");
    CHECK(batt_should_log(&log_st, &s, 35000U, BATT_LOG_PERIOD_MS, &reason) == 1);
    CHECK_STR(reason, "charge");
    batt_log_state_record(&log_st, &s, 35000U);
}

static void test_log_formatting(void) {
    BattTime t = { 2026, 12, 1, 17, 3, 5 };
    BattRawStatus raw;
    BattSample s;
    char buf[320];
    int n;

    n = batt_format_start_line(&t, BATT_MOD_VERSION, buf, sizeof(buf));
    CHECK(n > 0);
    CHECK_STR(buf, "2026-12-01T17:03:05Z START battery-pct 1.0.2\n");

    memset(&raw, 0, sizeof(raw));
    raw.api_kind = BATT_API_EX2;
    raw.api_ret = 56;
    raw.ac_line_status = 0;
    raw.battery_flag = 0x01;
    raw.battery_life_percent = 87;
    raw.battery_life_time = 0xFFFFFFFFU;
    raw.battery_full_life_time = 0xFFFFFFFFU;
    raw.battery_voltage = 3912;
    raw.battery_current = -180;
    raw.battery_average_current = -175;
    raw.battery_average_interval = 1000;
    raw.battery_mah_consumed = 120;
    raw.battery_temperature = 295;
    raw.battery_chemistry = 4;
    raw.backup_battery_flag = 0x80;
    raw.backup_battery_life_percent = 255;
    raw.backup_battery_voltage = 0;

    n = batt_format_fields_line(&t, &raw, buf, sizeof(buf));
    CHECK(n > 0);
    CHECK_STR(
        buf,
        "2026-12-01T17:03:05Z FIELDS api=ex2 ret=56 acline=0 flag=0x01 pct=87 "
        "life_time=-1 full_time=-1 mv=3912 ma=-180 avg_ma=-175 avg_ms=1000 "
        "mah=120 temp=295 chem=4 bak_flag=0x80 bak_pct=255 bak_mv=0\n");

    t.minute = 4;
    batt_resolve_sample(&raw, &s);
    n = batt_format_sample_line(&t, &s, buf, sizeof(buf));
    CHECK(n > 0);
    CHECK_STR(buf, "2026-12-01T17:04:05Z pct=87 src=api ac=0 charging=0 mv=3912 flag=0x01\n");

    /* Voltage fallback sample includes raw_pct */
    raw.battery_life_percent = 255;
    batt_resolve_sample(&raw, &s);
    n = batt_format_sample_line(&t, &s, buf, sizeof(buf));
    CHECK(n > 0);
    CHECK_STR(buf, "2026-12-01T17:04:05Z pct=69 src=volt raw_pct=255 ac=0 charging=0 mv=3912 flag=0x01\n");
}

static void test_logging_triggers(void) {
    BattLogState st;
    BattSample s;
    const char* reason = NULL;

    memset(&st, 0, sizeof(st));
    memset(&s, 0, sizeof(s));
    s.pct = 87; s.src = BATT_SRC_API; s.ac = 0; s.charging = 0;

    /* Initial sample always logs */
    CHECK(batt_should_log(&st, &s, 1000U, 60000U, &reason) == 1);
    CHECK_STR(reason, "init");
    batt_log_state_record(&st, &s, 1000U);

    /* 1% drop before 60s -> no log */
    s.pct = 86;
    CHECK(batt_should_log(&st, &s, 31000U, 60000U, &reason) == 0);
    CHECK(reason == NULL);

    /* 2% jump (87 -> 85) before 60s -> immediate log */
    s.pct = 85;
    CHECK(batt_should_log(&st, &s, 31000U, 60000U, &reason) == 1);
    CHECK_STR(reason, "jump");
    batt_log_state_record(&st, &s, 31000U);

    /* Charging state change before 60s -> immediate log */
    s.charging = 1;
    CHECK(batt_should_log(&st, &s, 40000U, 60000U, &reason) == 1);
    CHECK_STR(reason, "charge");
    batt_log_state_record(&st, &s, 40000U);

    /* AC change before 60s -> immediate log */
    s.ac = 1;
    CHECK(batt_should_log(&st, &s, 45000U, 60000U, &reason) == 1);
    CHECK_STR(reason, "charge");
    batt_log_state_record(&st, &s, 45000U);

    /* Source transition before 60s -> immediate log */
    s.src = BATT_SRC_VOLT;
    CHECK(batt_should_log(&st, &s, 50000U, 60000U, &reason) == 1);
    CHECK_STR(reason, "src");
    batt_log_state_record(&st, &s, 50000U);

    /* Periodic tick at 59999 ms -> no; at 60000 ms -> yes */
    CHECK(batt_should_log(&st, &s, 109999U, 60000U, &reason) == 0);
    CHECK(batt_should_log(&st, &s, 110000U, 60000U, &reason) == 1);
    CHECK_STR(reason, "tick");

    /* 32-bit tick wraparound */
    batt_log_state_record(&st, &s, 0xFFFFF000U);
    CHECK(batt_should_log(&st, &s, 0x00000100U, 60000U, &reason) == 0);
    CHECK(batt_should_log(&st, &s, 0x0000DB00U, 60000U, &reason) == 1);
    CHECK_STR(reason, "tick");
}

static int host_unlink(const void* path, void* ctx) {
    (void)ctx;
    return unlink((const char*)path);
}

static void test_screen_state(void) {
    BattTime t = { 2026, 12, 1, 17, 3, 5 };
    BattSample sample = { 87, BATT_SRC_API, 87, 0, 0, 3912U, 1U };
    BattLogState log = {0};
    BattScreenAction action;
    char buf[80];
    unsigned int off_tick = 0xFFFFFC00U;
    unsigned int resume_tick = 0x00000800U;

    CHECK(batt_format_screen_off_line(&t, 87, buf, sizeof(buf)) > 0);
    CHECK_STR(buf, "2026-12-01T17:03:05Z SCREEN off pct=87\n");
    CHECK(batt_format_screen_off_line(&t, -1, buf, sizeof(buf)) > 0);
    CHECK_STR(buf, "2026-12-01T17:03:05Z SCREEN off pct=-1\n");
    CHECK(batt_format_screen_on_line(&t, 300, buf, sizeof(buf)) > 0);
    CHECK_STR(buf, "2026-12-01T17:03:05Z SCREEN on resumed_after_s=300\n");
    CHECK(batt_format_screen_off_line(&t, 87, buf, 8) == -1);
    CHECK(batt_format_screen_on_line(&t, 300, buf, 8) == -1);
    CHECK(batt_screen_off_seconds(1000U, 301000U) == 300U);
    CHECK(batt_screen_off_seconds(off_tick, resume_tick) == 3U);

    CHECK(batt_screen_action(SCREEN_ON, 1) == BATT_SCREEN_SAMPLE);
    CHECK(batt_screen_action(SCREEN_ON, -1) == BATT_SCREEN_SAMPLE);
    CHECK(batt_screen_action(SCREEN_OFF, -1) == BATT_SCREEN_STAY_OFF);
    action = batt_screen_action(SCREEN_ON, 0);
    CHECK(action == BATT_SCREEN_ENTER_OFF);
    CHECK(!batt_should_log_screen_sample(action, &log, &sample, off_tick));
    batt_log_state_record(&log, &sample, off_tick - 1000U);

    action = batt_screen_action(SCREEN_OFF, 0);
    CHECK(action == BATT_SCREEN_STAY_OFF);
    sample.ac = 1;
    sample.charging = 1;
    CHECK(!batt_should_log_screen_sample(action, &log, &sample,
                                         off_tick + BATT_LOG_PERIOD_MS));
    sample.ac = 0;
    sample.charging = 0;

    action = batt_screen_action(SCREEN_OFF, 1);
    CHECK(action == BATT_SCREEN_RESUME);
    CHECK(!batt_should_log(&log, &sample, resume_tick, BATT_LOG_PERIOD_MS, NULL));
    CHECK(batt_should_log_screen_sample(action, &log, &sample, resume_tick));
    batt_log_state_record(&log, &sample, resume_tick);
    action = batt_screen_action(SCREEN_ON, 1);
    CHECK(!batt_should_log_screen_sample(action, &log, &sample,
                                         resume_tick + BATT_LOG_PERIOD_MS - 1U));
    CHECK(batt_should_log_screen_sample(action, &log, &sample,
                                        resume_tick + BATT_LOG_PERIOD_MS));
}

static int host_rename(const void* src, const void* dst, void* ctx) {
    (void)ctx;
    return rename((const char*)src, (const char*)dst);
}

static void test_log_rotation(void) {
    char tmpl[] = "battpct_test_XXXXXX";
    char* dir;
    char cur[256], bak[256];
    FILE* f;
    struct stat st;
    char checkbuf[32];

    CHECK(batt_needs_rotation(0, BATT_LOG_MAX_BYTES) == 0);
    CHECK(batt_needs_rotation(BATT_LOG_MAX_BYTES, BATT_LOG_MAX_BYTES) == 0);
    CHECK(batt_needs_rotation(BATT_LOG_MAX_BYTES + 1, BATT_LOG_MAX_BYTES) == 1);

    dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;

    snprintf(cur, sizeof(cur), "%s/battery.log", dir);
    snprintf(bak, sizeof(bak), "%s/battery.log.1", dir);

    /* Create pre-existing .1 and oversized current log */
    f = fopen(bak, "wb");
    CHECK(f != NULL);
    if (f) { fputs("OLD_BACKUP\n", f); fclose(f); }

    f = fopen(cur, "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("NEW_ROTATED_DATA\n", f);
        /* Pad to > 256 KB */
        fseek(f, (long)BATT_LOG_MAX_BYTES, SEEK_SET);
        fputc('X', f);
        fclose(f);
    }

    CHECK(stat(cur, &st) == 0);
    CHECK((unsigned long)st.st_size == BATT_LOG_MAX_BYTES + 1UL);

    /* Below threshold: no-op */
    CHECK(batt_rotate_log_ops(BATT_LOG_MAX_BYTES, BATT_LOG_MAX_BYTES,
                              cur, bak, host_unlink, host_rename, NULL) == 0);

    /* Above threshold: rotates cur -> bak, replacing old bak */
    CHECK(batt_rotate_log_ops((unsigned long)st.st_size, BATT_LOG_MAX_BYTES,
                              cur, bak, host_unlink, host_rename, NULL) == 1);
    CHECK(stat(cur, &st) != 0);
    CHECK(stat(bak, &st) == 0);
    CHECK((unsigned long)st.st_size == BATT_LOG_MAX_BYTES + 1UL);

    f = fopen(bak, "rb");
    CHECK(f != NULL);
    if (f) {
        memset(checkbuf, 0, sizeof(checkbuf));
        CHECK(fgets(checkbuf, sizeof(checkbuf), f) != NULL);
        CHECK_STR(checkbuf, "NEW_ROTATED_DATA\n");
        fclose(f);
    }

    unlink(bak);
    rmdir(dir);
}

int main(void) {
    test_voltage_curve();
    test_resolve_and_ui_format();
    test_hide_while_charging();
    test_log_formatting();
    test_logging_triggers();
    test_screen_state();
    test_log_rotation();

    printf("batt_core tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
