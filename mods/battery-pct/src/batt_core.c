#include "batt_core.h"

#include <stdio.h>
#include <string.h>

#ifdef _MSC_VER
#define BATT_SNPRINTF _snprintf
#else
#define BATT_SNPRINTF snprintf
#endif

/* Single-cell Li-ion OCV discharge curve (3.7V nominal, 4.20V full, 3.30V cutoff).
 * Breakpoints are monotonically increasing in mV and percentage. Under load a
 * cell sags slightly below resting OCV, so voltage-derived values are estimates
 * and tagged src=volt / "~" in log and UI. */
typedef struct {
    unsigned int mv;
    int          pct;
} VoltPoint;

static const VoltPoint k_liion_curve[] = {
    { 3300U,   0 },
    { 3450U,   5 },
    { 3580U,  10 },
    { 3660U,  20 },
    { 3720U,  30 },
    { 3770U,  40 },
    { 3810U,  50 },
    { 3860U,  60 },
    { 3920U,  70 },
    { 3990U,  80 },
    { 4080U,  90 },
    { 4200U, 100 }
};

#define LIION_MIN_VALID_MV 2500U
#define LIION_MAX_VALID_MV 4600U

int batt_voltage_to_percent(unsigned int mv) {
    size_t n = sizeof(k_liion_curve) / sizeof(k_liion_curve[0]);
    size_t i;

    if (mv < LIION_MIN_VALID_MV || mv > LIION_MAX_VALID_MV)
        return -1;
    if (mv <= k_liion_curve[0].mv)
        return 0;
    if (mv >= k_liion_curve[n - 1].mv)
        return 100;

    for (i = 0; i + 1 < n; i++) {
        unsigned int lo_mv = k_liion_curve[i].mv;
        unsigned int hi_mv = k_liion_curve[i + 1].mv;
        if (mv >= lo_mv && mv <= hi_mv) {
            unsigned int span_mv = hi_mv - lo_mv;
            unsigned int num = (mv - lo_mv) * (unsigned int)(k_liion_curve[i + 1].pct - k_liion_curve[i].pct);
            int delta = (int)((num + (span_mv / 2U)) / span_mv);
            int pct = k_liion_curve[i].pct + delta;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            return pct;
        }
    }
    return -1;
}

void batt_resolve_sample(const BattRawStatus* raw, BattSample* out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->pct = -1;
    out->src = BATT_SRC_NONE;
    out->raw_pct = 255;
    out->ac = -1;
    out->charging = 0;
    out->mv = 0;
    out->flag = BATT_FLAG_UNKNOWN;

    if (!raw || raw->api_kind == BATT_API_FAIL)
        return;

    out->raw_pct = (int)(raw->battery_life_percent & 0xFFU);
    out->flag = raw->battery_flag & 0xFFU;
    out->mv = (raw->api_kind == BATT_API_EX2) ? raw->battery_voltage : 0U;

    if (raw->ac_line_status == 0U || raw->ac_line_status == 1U || raw->ac_line_status == 2U)
        out->ac = (int)raw->ac_line_status;
    else
        out->ac = -1;

    /* BATTERY_FLAG_UNKNOWN (0xFF) has bit 0x08 set, so exclude 0xFF explicitly. */
    if (out->flag != BATT_FLAG_UNKNOWN && (out->flag & BATT_FLAG_CHARGING) != 0U)
        out->charging = 1;
    else
        out->charging = 0;

    if (raw->battery_life_percent <= 100U) {
        out->pct = (int)raw->battery_life_percent;
        out->src = BATT_SRC_API;
    } else if (out->mv > 0U) {
        int est = batt_voltage_to_percent(out->mv);
        if (est >= 0) {
            out->pct = est;
            out->src = BATT_SRC_VOLT;
        }
    }
}

static int finalize_fmt(int n, char* buf, size_t cap) {
    if (!buf || cap == 0) return -1;
    if (n < 0 || (size_t)n >= cap) {
        buf[cap - 1] = '\0';
        return -1;
    }
    return n;
}

int batt_should_hide_ui(const BattSample* sample) {
    if (!sample)
        return 1;
    /* Hide whenever on AC (ac==1) or actively charging (charging!=0;
     * batt_resolve_sample already guards against BATTERY_FLAG_UNKNOWN 0xFF). */
    if (sample->ac == 1 || sample->charging != 0)
        return 1;
    /* If battery data is unknown and AC/charging state is also unknown (e.g.
     * API failure / no sample yet), show nothing rather than "--%". Keep "--%"
     * only when explicitly unplugged (ac >= 0, != 1) with no usable data. */
    if (sample->src == BATT_SRC_NONE && sample->ac < 0)
        return 1;
    return 0;
}

int batt_format_ui_ascii(const BattSample* sample, char* buf, size_t cap) {
    int n;
    if (!buf || cap == 0) return -1;
    if (batt_should_hide_ui(sample)) {
        buf[0] = '\0';
        return 0;
    }
    if (sample->src == BATT_SRC_NONE || sample->pct < 0 || sample->pct > 100) {
        n = BATT_SNPRINTF(buf, cap, "--%%");
        return finalize_fmt(n, buf, cap);
    }
    if (sample->src == BATT_SRC_VOLT)
        n = BATT_SNPRINTF(buf, cap, "%d%%~", sample->pct);
    else
        n = BATT_SNPRINTF(buf, cap, "%d%%", sample->pct);
    return finalize_fmt(n, buf, cap);
}

static const char* src_name(BattSrc src) {
    switch (src) {
    case BATT_SRC_API:  return "api";
    case BATT_SRC_VOLT: return "volt";
    default:            return "none";
    }
}

static const char* api_name(BattApiKind k) {
    switch (k) {
    case BATT_API_EX2: return "ex2";
    case BATT_API_EX1: return "ex1";
    default:           return "fail";
    }
}

int batt_format_start_line(const BattTime* t, const char* version,
                           char* buf, size_t cap) {
    int n;
    if (!t || !version || !buf || cap == 0) return -1;
    n = BATT_SNPRINTF(buf, cap,
                      "%04d-%02d-%02dT%02d:%02d:%02dZ START battery-pct %s\n",
                      t->year, t->month, t->day,
                      t->hour, t->minute, t->second,
                      version);
    return finalize_fmt(n, buf, cap);
}

int batt_format_screen_off_line(const BattTime* t, int last_pct,
                                char* buf, size_t cap) {
    int n;
    if (!t || !buf || cap == 0) return -1;
    n = BATT_SNPRINTF(buf, cap,
                      "%04d-%02d-%02dT%02d:%02d:%02dZ SCREEN off pct=%d\n",
                      t->year, t->month, t->day, t->hour, t->minute, t->second,
                      last_pct);
    return finalize_fmt(n, buf, cap);
}

int batt_format_screen_on_line(const BattTime* t, unsigned int resumed_after_s,
                               char* buf, size_t cap) {
    int n;
    if (!t || !buf || cap == 0) return -1;
    n = BATT_SNPRINTF(buf, cap,
                      "%04d-%02d-%02dT%02d:%02d:%02dZ SCREEN on resumed_after_s=%u\n",
                      t->year, t->month, t->day, t->hour, t->minute, t->second,
                      resumed_after_s);
    return finalize_fmt(n, buf, cap);
}

int batt_format_fields_line(const BattTime* t, const BattRawStatus* r,
                            char* buf, size_t cap) {
    int n;
    if (!t || !r || !buf || cap == 0) return -1;
    n = BATT_SNPRINTF(
        buf, cap,
        "%04d-%02d-%02dT%02d:%02d:%02dZ FIELDS api=%s ret=%u acline=%u "
        "flag=0x%02x pct=%u life_time=%d full_time=%d mv=%u ma=%d avg_ma=%d "
        "avg_ms=%u mah=%u temp=%d chem=%u bak_flag=0x%02x bak_pct=%u bak_mv=%u\n",
        t->year, t->month, t->day,
        t->hour, t->minute, t->second,
        api_name(r->api_kind),
        r->api_ret,
        r->ac_line_status & 0xFFU,
        r->battery_flag & 0xFFU,
        r->battery_life_percent & 0xFFU,
        (int)r->battery_life_time,
        (int)r->battery_full_life_time,
        r->battery_voltage,
        r->battery_current,
        r->battery_average_current,
        r->battery_average_interval,
        r->battery_mah_consumed,
        r->battery_temperature,
        r->battery_chemistry & 0xFFU,
        r->backup_battery_flag & 0xFFU,
        r->backup_battery_life_percent & 0xFFU,
        r->backup_battery_voltage);
    return finalize_fmt(n, buf, cap);
}

int batt_format_sample_line(const BattTime* t, const BattSample* s,
                            char* buf, size_t cap) {
    int n;
    if (!t || !s || !buf || cap == 0) return -1;
    if (s->src == BATT_SRC_API) {
        n = BATT_SNPRINTF(
            buf, cap,
            "%04d-%02d-%02dT%02d:%02d:%02dZ pct=%d src=%s ac=%d charging=%d mv=%u flag=0x%02x\n",
            t->year, t->month, t->day,
            t->hour, t->minute, t->second,
            s->pct, src_name(s->src), s->ac, s->charging, s->mv, s->flag & 0xFFU);
    } else {
        n = BATT_SNPRINTF(
            buf, cap,
            "%04d-%02d-%02dT%02d:%02d:%02dZ pct=%d src=%s raw_pct=%d ac=%d charging=%d mv=%u flag=0x%02x\n",
            t->year, t->month, t->day,
            t->hour, t->minute, t->second,
            s->pct, src_name(s->src), s->raw_pct, s->ac, s->charging, s->mv, s->flag & 0xFFU);
    }
    return finalize_fmt(n, buf, cap);
}

int batt_should_log(const BattLogState* st, const BattSample* s,
                    unsigned int now_tick, unsigned int period_ms,
                    const char** reason_out) {
    const char* reason = NULL;
    if (!st || !s) return 0;

    if (!st->has_prev) {
        reason = "init";
    } else if (s->charging != st->prev_charging || s->ac != st->prev_ac) {
        reason = "charge";
    } else if (s->src != st->prev_src) {
        reason = "src";
    } else if (s->pct >= 0 && st->prev_pct >= 0) {
        int diff = s->pct - st->prev_pct;
        if (diff < 0) diff = -diff;
        if (diff >= BATT_JUMP_THRESHOLD)
            reason = "jump";
    }

    if (!reason && (unsigned int)(now_tick - st->last_log_tick) >= period_ms) {
        reason = "tick";
    }

    if (reason_out) *reason_out = reason;
    return reason != NULL ? 1 : 0;
}

BattScreenAction batt_screen_action(BattScreenState previous, int display_on) {
    if (previous == SCREEN_OFF)
        return display_on > 0 ? BATT_SCREEN_RESUME : BATT_SCREEN_STAY_OFF;
    return display_on == 0 ? BATT_SCREEN_ENTER_OFF : BATT_SCREEN_SAMPLE;
}

unsigned int batt_screen_off_seconds(unsigned int off_tick, unsigned int now_tick) {
    return (now_tick - off_tick) / 1000U;
}

int batt_should_log_screen_sample(BattScreenAction action, const BattLogState* st,
                                  const BattSample* s, unsigned int now_tick) {
    return action == BATT_SCREEN_RESUME ||
           (action == BATT_SCREEN_SAMPLE &&
            batt_should_log(st, s, now_tick, BATT_LOG_PERIOD_MS, NULL));
}

void batt_log_state_record(BattLogState* st, const BattSample* s,
                           unsigned int now_tick) {
    if (!st || !s) return;
    st->has_prev = 1;
    st->prev_pct = s->pct;
    st->prev_src = s->src;
    st->prev_ac = s->ac;
    st->prev_charging = s->charging;
    st->last_log_tick = now_tick;
}

int batt_needs_rotation(unsigned long file_size_bytes, unsigned long max_bytes) {
    return (max_bytes > 0UL && file_size_bytes > max_bytes) ? 1 : 0;
}

int batt_rotate_log_ops(unsigned long cur_size, unsigned long max_bytes,
                        const void* cur_path, const void* bak_path,
                        BattDeleteFn del_fn, BattRenameFn ren_fn, void* ctx) {
    if (!batt_needs_rotation(cur_size, max_bytes))
        return 0;
    if (!cur_path || !bak_path || !ren_fn)
        return -1;
    if (del_fn)
        (void)del_fn(bak_path, ctx);
    return ren_fn(cur_path, bak_path, ctx) == 0 ? 1 : -1;
}
