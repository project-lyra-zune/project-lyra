#ifndef EQ_CE_PROBE_LOG_H
#define EQ_CE_PROBE_LOG_H

/* Zero-CRT logger for one-shot CE probes. */

#define EQ_LOG_BUF_CAP 16384u

typedef struct {
    HANDLE file;
    char   buf[EQ_LOG_BUF_CAP];
    eq_u32 len;
} EqLog;

static EqLog g_log;
static void log_raw(EqLog *l, const char *s, eq_u32 n)
{
    DWORD written = 0;
    eq_u32 i;

    if (l->file != INVALID_HANDLE_VALUE && n > 0u) {
        WriteFile(l->file, s, n, &written, NULL);
        FlushFileBuffers(l->file);
    }
    for (i = 0u; i < n && l->len + 1u < EQ_LOG_BUF_CAP; ++i)
        l->buf[l->len++] = s[i];
    l->buf[l->len] = '\0';
}

static void log_str(EqLog *l, const char *s)
{
    eq_u32 n = 0u;
    while (s[n] != '\0')
        ++n;
    log_raw(l, s, n);
}

static void log_u32_dec(EqLog *l, eq_u32 v)
{
    char tmp[16];
    eq_u32 n = 0u;
    char rev[16];
    eq_u32 i;

    if (v == 0u) {
        log_raw(l, "0", 1u);
        return;
    }
    while (v > 0u && n < 15u) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (i = 0u; i < n; ++i)
        rev[i] = tmp[n - 1u - i];
    log_raw(l, rev, n);
}

static void log_hex32(EqLog *l, eq_u32 v)
{
    static const char hex[] = "0123456789abcdef";
    char out[10];
    unsigned i;

    out[0] = '0';
    out[1] = 'x';
    for (i = 0u; i < 8u; ++i)
        out[2u + i] = hex[(v >> (28u - i * 4u)) & 0xFu];
    log_raw(l, out, 10u);
}

static void log_sha256(EqLog *l, const eq_u8 d[32])
{
    static const char hex[] = "0123456789abcdef";
    char out[64];
    unsigned i;

    for (i = 0u; i < 32u; ++i) {
        out[i * 2u]      = hex[(d[i] >> 4) & 0xFu];
        out[i * 2u + 1u] = hex[d[i] & 0xFu];
    }
    log_raw(l, out, 64u);
}

static void log_ts(EqLog *l, eq_u32 t_start)
{
    log_str(l, "[+");
    log_u32_dec(l, GetTickCount() - t_start);
    log_str(l, "ms] ");
}

static void copy_log_to_out(const EqLog *l, void *out, int out_max, int *out_used)
{
    eq_u32 n, i;
    char *dst;

    if (!out || out_max <= 0 || !out_used)
        return;
    n = l->len;
    if (n > (eq_u32)out_max)
        n = (eq_u32)out_max;
    dst = (char *)out;
    for (i = 0u; i < n; ++i)
        dst[i] = l->buf[i];
    *out_used = (int)n;
}

#endif
