#include <windows.h>
#include <string.h>
#include <pm.h>
#include <iprtrmib.h>

#include "eq_live.h"
#include "eq_stream.h"
#include "eq_controls.h"
#include "eq_settings.h"

typedef unsigned int eq_u32;
typedef unsigned char eq_u8;
#include "eq_ce_probe_log.h"
#include "eq_live_image.h"
#include "eq_sha256.h"

#define LIVE_PATH "\\Flash2\\automation\\mods\\eq\\eq-live"
#define WIDEN_LITERAL(s) L##s
#define WIDEN(s) WIDEN_LITERAL(s)
#define LIVE_PATH_W WIDEN(LIVE_PATH)
#define LOG_MAX_BYTES (2u * 1024u * 1024u)
#define DSP_PRIORITY 120
#define CONTROLLER_PRIORITY 200
#define MINUTE_MS 60000u
#define STALL_US 16000u
#define TRACE_SLOTS 64u
#define POWER_POLL_MS 150u
#define DSP_IDLE_MS 1500u
#define IDLE_PARK_MS 3000u
#define IDLE_POLL_MS 100u
#define IDLE_LONG_WAIT_MS 5000u
#define CPU_HOLD_IDLE_MS 4000u
#define D0_RETRY_MS 5000u
#define STOP_POLL_MS 1000u
#define MANIFEST_POLL_MS 2000u
#define LOG_FLUSH_MS 10000u
#define CPU_CLOCK_ID 1u
#define CPU_VOTE_MS 3000u
#define CPU_MAX_KHZ 600000u
#define UNKNOWN_VALUE (~0u)
#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
    unsigned (*open)(void **, unsigned);
    void (*close)(void *);
    unsigned (*load)(void *, const char *, void *, unsigned, void **);
    unsigned (*free_library)(void *);
    unsigned (*create)(void *, void **, unsigned);
    unsigned (*alloc)(void *, const unsigned *, unsigned, unsigned, unsigned);
    unsigned (*pin)(void *);
    unsigned (*map)(void *, unsigned, unsigned, unsigned, void **);
    void (*unmap)(void *, void *, unsigned);
    void (*unpin)(void *);
    void (*release)(void *);
    unsigned (*power_register)(void *, void *, unsigned *);
    void (*power_unregister)(void *, unsigned);
    unsigned (*busy_hint)(void *, unsigned, unsigned, unsigned, unsigned);
    unsigned (*clock_utilization)(void *, unsigned, unsigned *);
} NvRm;

static const EqConfig dry_config = {EQ_OFF, 0, 0};
static struct {
    EqStream stream;
    EqLivePcm input, output;
    unsigned stream_seq, skipped_blocks, discontinuities, activation;
} work;
static NvRm rm_api;
static void *rm_session;
static HANDLE dsp_wake;
static unsigned resume_client, resume_khz, resume_tick;
enum { RESUME_DISABLED, RESUME_READY, RESUME_BUSY };
static volatile LONG resume_hint_state;
/* The worker writes this while it owns RESUME_BUSY. */
static int resume_voted;
static eq_u8 image[EQ_IMAGE_SIZE];
static volatile EqLivePage *page;
static volatile LONG worker_ready, dsp_ready;
static volatile unsigned activation;
static unsigned qpc_hz;
static volatile unsigned worker_heartbeat;
static const unsigned hist_limit[] = {4000, 8000, 12000, 16000, 24000, 34000, 38000};
#define HIST_BUCKETS (sizeof(hist_limit) / sizeof(*hist_limit) + 1)

typedef struct {
    unsigned blocks, timed, total_us, worst_us, failures, timer_failures;
    unsigned hist[HIST_BUCKETS];
} DspStats;

typedef struct {
    unsigned seq, tick, pickup_us, setup_us, copy_in_us, dsp_us, copy_out_us;
} DspTrace;

typedef struct {
    unsigned tick, system, display, cpu, cpu_khz, wifi, wifi_bytes, wifi_age_ms;
    unsigned input, foreground;
    WCHAR state[32];
} PowerSample;

typedef DWORD (WINAPI *GetIfTableFn)(PMIB_IFTABLE, PULONG, BOOL);
static HMODULE ip_helper;
static GetIfTableFn get_if_table;
static struct {
    DWORD count;
    MIB_IFROW rows[8];
} if_table;
static unsigned wifi_prev, wifi_delta, wifi_tick;
static int wifi_valid;
static PowerSample power_samples[TRACE_SLOTS];
static unsigned power_count;
static volatile DspTrace dsp_traces[TRACE_SLOTS];
static volatile unsigned dsp_trace_read, dsp_trace_write, dsp_trace_dropped;

static volatile DspStats dsp_stats;
static volatile unsigned stats_seq;
static DspStats last_snapshot, last_minute_dsp;
static eq_u64 dsp_total_us;
static unsigned last_minute_ms, last_dry, last_dry_on, last_timeout;
static unsigned last_waits, last_wait_us, last_short_waits;
static unsigned last_extended_waits, last_short_timeouts;
static unsigned last_worker_ms;

static const WCHAR *resolve(NvRm *api, HMODULE rom)
{
#define IMPORT(field, type, name) \
    api->field = (type)GetProcAddressW(rom, L"NvRm" L##name); \
    if (!api->field) return L"NvRm" L##name
    IMPORT(open, unsigned (*)(void **, unsigned), "Open");
    IMPORT(close, void (*)(void *), "Close");
    IMPORT(load, unsigned (*)(void *, const char *, void *, unsigned, void **), "LoadLibrary");
    IMPORT(free_library, unsigned (*)(void *), "FreeLibrary");
    IMPORT(create, unsigned (*)(void *, void **, unsigned), "MemHandleCreate");
    IMPORT(alloc, unsigned (*)(void *, const unsigned *, unsigned, unsigned, unsigned), "MemAlloc");
    IMPORT(pin, unsigned (*)(void *), "MemPin");
    IMPORT(map, unsigned (*)(void *, unsigned, unsigned, unsigned, void **), "MemMap");
    IMPORT(unmap, void (*)(void *, void *, unsigned), "MemUnmap");
    IMPORT(unpin, void (*)(void *), "MemUnpin");
    IMPORT(release, void (*)(void *), "MemHandleFree");
    IMPORT(power_register, unsigned (*)(void *, void *, unsigned *), "PowerRegister");
    IMPORT(power_unregister, void (*)(void *, unsigned), "PowerUnRegister");
    IMPORT(busy_hint, unsigned (*)(void *, unsigned, unsigned, unsigned, unsigned), "PowerBusyHint");
    IMPORT(clock_utilization, unsigned (*)(void *, unsigned, unsigned *), "DfsGetClockUtilization");
#undef IMPORT
    return NULL;
}

static int verify_axf(void)
{
    HANDLE file;
    DWORD used = 0, count;
    eq_u8 digest[32];
    unsigned i;

    file = CreateFileW(LIVE_PATH_W L".axf", GENERIC_READ, FILE_SHARE_READ, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    if (GetFileSize(file, NULL) == EQ_IMAGE_SIZE) {
        while (used < EQ_IMAGE_SIZE) {
            if (!ReadFile(file, image + used, EQ_IMAGE_SIZE - used, &count, NULL) || !count)
                break;
            used += count;
        }
    }
    CloseHandle(file);
    if (used != EQ_IMAGE_SIZE)
        return 0;

    eq_sha256_compute(image, EQ_IMAGE_SIZE, digest);
    for (i = 0; i < sizeof(digest); ++i)
        if (digest[i] != image_digest[i])
            return 0;
    return 1;
}

/* Verify the deployed image and restore it from the embedded copy if needed. */
static int prepare_axf(void)
{
    DWORD written;
    int ok;
    HANDLE file;
    if (verify_axf())
        return 1;
    if (eq_mod_removed())
        return 0;
    file = CreateFileW(LIVE_PATH_W L".axf", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    ok = WriteFile(file, embedded_axf, EQ_IMAGE_SIZE, &written, NULL)
        && written == EQ_IMAGE_SIZE && FlushFileBuffers(file);
    CloseHandle(file);
    return ok && verify_axf();
}

static void metric(const char *key, unsigned value)
{
    log_str(&g_log, key);
    log_u32_dec(&g_log, value);
}

static void hex_metric(const char *key, unsigned value)
{
    log_str(&g_log, key);
    log_hex32(&g_log, value);
}

/* Lyra's reader cannot open a log that has a writer open. Write and close
   each snapshot as one batch so it can be read while the session runs. */
static void write_log(HANDLE file)
{
    DWORD written;
    if (file == INVALID_HANDLE_VALUE)
        return;
    WriteFile(file, g_log.buf, g_log.len, &written, NULL);
    CloseHandle(file);
}

static void append_log_batch(int allow_missing_manifest)
{
    static const WCHAR path[] = LIVE_PATH_W L".log";
    static const WCHAR old_path[] = LIVE_PATH_W L".log.old";
    HANDLE file;
    DWORD end;
    if (!g_log.len)
        return;
    if (!allow_missing_manifest && eq_mod_removed())
        goto done;
    file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        goto done;
    end = SetFilePointer(file, 0, NULL, FILE_END);
    if (end == INVALID_SET_FILE_POINTER) {
        CloseHandle(file);
        goto done;
    }
    if (end > LOG_MAX_BYTES - g_log.len) {
        CloseHandle(file);
        DeleteFileW(old_path);
        if (!MoveFileW(path, old_path) || (!allow_missing_manifest && eq_mod_removed()))
            goto done;
        file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    write_log(file);
done:
    g_log.len = 0;
}

static void append_log(void)
{
    append_log_batch(0);
}

typedef struct {
    HANDLE cpu_requirement;
    unsigned client, vote_rc, last_eligible, last_audio, last_poll;
    unsigned last_d0_attempt, last_d0_error;
    int registered, voting, heard_audio, d0_failed, second_core;
    enum EqCpuChoice cpu_choice;
} PlaybackPower;

static unsigned requested_cpu_khz(enum EqCpuChoice cpu)
{
    static const unsigned requests[EQ_CPU_COUNT] = {~0u, 500000u, 400000u};
    return requests[cpu];
}

static void resume_cpu_vote(void)
{
    if (InterlockedCompareExchange(&resume_hint_state, RESUME_BUSY, RESUME_READY) != RESUME_READY)
        return;
    if (!rm_api.busy_hint(rm_session, CPU_CLOCK_ID, resume_client, CPU_VOTE_MS, resume_khz)) {
        resume_tick = GetTickCount();
        resume_voted = 1;
    }
    InterlockedExchange(&resume_hint_state, RESUME_READY);
}

static void disable_resume_hint(void)
{
    /* Drain an in-flight call before replacing its vote. The worker never waits. */
    while (InterlockedCompareExchange(&resume_hint_state, RESUME_DISABLED, RESUME_READY) == RESUME_BUSY)
        Sleep(1);
}

static void enable_resume_hint(const PlaybackPower *power)
{
    if (power->registered) {
        resume_khz = requested_cpu_khz(power->cpu_choice);
        InterlockedExchange(&resume_hint_state, RESUME_READY);
    }
}

static unsigned read_cpu_khz(void)
{
    unsigned clocks[6];
    return rm_session && !rm_api.clock_utilization(rm_session, CPU_CLOCK_ID, clocks)
        ? clocks[4] : UNKNOWN_VALUE;
}

static void log_power_settings(int *previous)
{
    unsigned settings = eq_controls_snapshot();
    enum EqCpuChoice cpu = eq_settings_cpu(settings);
    int second_core = eq_settings_second_core(settings);
    int flags = cpu * 2 + second_core;
    unsigned khz;
    if (flags == *previous)
        return;
    metric("cpu requested=", cpu == EQ_CPU_600 ? CPU_MAX_KHZ : requested_cpu_khz(cpu));
    if (cpu == EQ_CPU_600)
        log_str(&g_log, "(max)");
    metric(" second_core=", second_core);
    khz = read_cpu_khz();
    if (khz == UNKNOWN_VALUE)
        log_str(&g_log, " cpu_khz=unknown");
    else
        metric(" cpu_khz=", khz);
    metric(" tick_ms=", GetTickCount());
    log_str(&g_log, "\r\n");
    *previous = flags;
}

static void acquire_power(PlaybackPower *power)
{
    unsigned rc, settings = eq_controls_snapshot();
    power->cpu_choice = eq_settings_cpu(settings);
    power->second_core = eq_settings_second_core(settings);
    power->client = EQ_LIVE_MAGIC;
    rc = rm_api.power_register(rm_session, NULL, &power->client);
    power->registered = rc == 0;
    resume_client = power->client;
    enable_resume_hint(power);
    metric("dfs_register_rc=", rc);
    log_str(&g_log, "\r\n");
}

static void update_cpu_vote(PlaybackPower *power, int playing)
{
    unsigned rc;
    if (!power->registered || (!playing && !power->voting))
        return;
    /* The firmware clips the requested kHz to the CPU domain's board limit.
       A finite vote expires even if the controller can no longer renew it. */
    rc = rm_api.busy_hint(rm_session, CPU_CLOCK_ID, power->client,
                          playing ? CPU_VOTE_MS : 0,
                          playing ? requested_cpu_khz(power->cpu_choice) : 0);
    if (playing != power->voting || rc != power->vote_rc) {
        metric("cpu_vote=", playing);
        metric(" tick_ms=", GetTickCount());
        metric(" dfs_hint_rc=", rc);
        log_str(&g_log, "\r\n");
    }
    power->voting = playing;
    power->vote_rc = rc;
}

static void update_cpu_requirement(PlaybackPower *power, unsigned now, int playing)
{
    if (playing && !power->cpu_requirement) {
        if (power->d0_failed && now - power->last_d0_attempt < D0_RETRY_MS)
            return;
        power->last_d0_attempt = now;
        power->cpu_requirement = SetPowerRequirement((PVOID)L"CPU1:", D0,
                                                    POWER_NAME | POWER_FORCE, NULL, 0);
        if (power->cpu_requirement) {
            power->d0_failed = 0;
            log_str(&g_log, "cpu_d0_hold=1\r\n");
        } else {
            DWORD error = GetLastError();
            if (!power->d0_failed || error != power->last_d0_error) {
                metric("cpu_d0_hold=0 cpu_d0_error=", error);
                log_str(&g_log, "\r\n");
            }
            power->d0_failed = 1;
            power->last_d0_error = error;
        }
    } else if (!playing && power->cpu_requirement) {
        DWORD rc = ReleasePowerRequirement(power->cpu_requirement);
        if (rc == ERROR_SUCCESS)
            power->cpu_requirement = NULL;
        metric("cpu_d0_release_rc=", rc);
        log_str(&g_log, "\r\n");
    }
}

static void release_power(PlaybackPower *power)
{
    disable_resume_hint();
    update_cpu_vote(power, 0);
    if (power->registered) {
        resume_voted = 0;
        rm_api.power_unregister(rm_session, power->client);
        power->registered = 0;
    }
    update_cpu_requirement(power, GetTickCount(), 0);
}

/* eligible is cumulative, including dry publishes while handoffs are off. */
static int service_playback_power(PlaybackPower *power, unsigned now, unsigned eligible, int handoffs)
{
    int new_audio = handoffs && eligible != power->last_eligible;
    int poll = now - power->last_poll >= POWER_POLL_MS;
    unsigned settings = eq_controls_snapshot();
    enum EqCpuChoice cpu = eq_settings_cpu(settings);
    int second_core = eq_settings_second_core(settings);
    int core_changed = second_core != power->second_core;
    unsigned idle = now - power->last_audio;
    power->last_eligible = eligible;
    if (new_audio) {
        power->last_audio = now;
        power->heard_audio = 1;
    } else if (!handoffs || (poll && idle >= DSP_IDLE_MS)) {
        power->heard_audio = 0;
    }

    if (cpu != power->cpu_choice) {
        disable_resume_hint();
        if (handoffs && !power->heard_audio && resume_voted &&
            GetTickCount() - resume_tick < DSP_IDLE_MS) {
            power->last_audio = resume_tick;
            power->heard_audio = new_audio = 1;
        }
        /* NvRm can retain different frequencies from one client. Clear the
           previous hint before publishing or submitting the replacement. */
        power->voting |= resume_voted;
        update_cpu_vote(power, 0);
        resume_voted = 0;
        power->cpu_choice = cpu;
        if (power->heard_audio)
            update_cpu_vote(power, 1);
        enable_resume_hint(power);
    } else if (!handoffs) {
        update_cpu_vote(power, 0);
    } else if (new_audio) {
        if (!power->voting || poll)
            update_cpu_vote(power, 1);
    } else if (poll) {
        update_cpu_vote(power, power->heard_audio);
    }

    power->second_core = second_core;
    if (!second_core || !handoffs) {
        update_cpu_requirement(power, now, 0);
    } else if (core_changed || new_audio) {
        if (core_changed)
            power->d0_failed = 0;
        if (power->heard_audio)
            update_cpu_requirement(power, now, 1);
    } else if (poll && idle >= CPU_HOLD_IDLE_MS) {
        update_cpu_requirement(power, now, 0);
    }
    if (poll)
        power->last_poll = now;
    return poll && power->heard_audio;
}

static unsigned device_power(const WCHAR *name)
{
    CEDEVICE_POWER_STATE state;
    return GetDevicePower((PVOID)name, POWER_NAME, &state) == ERROR_SUCCESS
        ? (unsigned)state : UNKNOWN_VALUE;
}

static void sample_wifi(unsigned now)
{
    ULONG bytes = sizeof(if_table);
    unsigned i, j;
    static const WCHAR adapter[] = L"AR6K_SD1";
    if (!get_if_table || now - wifi_tick < 1000)
        return;
    wifi_tick = now;
    wifi_delta = UNKNOWN_VALUE;
    if (get_if_table((PMIB_IFTABLE)&if_table, &bytes, FALSE) == NO_ERROR
        && if_table.count <= ARRAY_COUNT(if_table.rows)) {
        for (i = 0; i < if_table.count; ++i) {
            const MIB_IFROW *row = &if_table.rows[i];
            for (j = 0; j + ARRAY_COUNT(adapter) <= ARRAY_COUNT(row->wszName) && row->wszName[j]; ++j) {
                if (!wcsncmp(row->wszName + j, adapter, ARRAY_COUNT(adapter) - 1)) {
                    unsigned total = row->dwInOctets + row->dwOutOctets;
                    if (wifi_valid)
                        wifi_delta = total - wifi_prev;
                    wifi_prev = total;
                    wifi_valid = 1;
                    return;
                }
            }
        }
    }
    wifi_valid = 0;
}

static void log_screen(unsigned display)
{
    if (display <= D4)
        metric(" screen_on=", display < D4);
    else
        log_str(&g_log, " screen_on=unknown");
}

static void power_context(const PowerSample *sample, int idle_enter)
{
    unsigned i;
    if (idle_enter) {
        metric(" cpu_khz=", sample->cpu_khz);
        log_screen(sample->display);
        metric(" wifi_d=", sample->wifi);
    } else {
        metric(" context_tick_ms=", sample->tick);
    }
    log_str(&g_log, " system=");
    for (i = 0; i < ARRAY_COUNT(sample->state) - 1 && sample->state[i]; ++i) {
        char c = (char)sample->state[i];
        log_raw(&g_log, &c, 1);
    }
    if (idle_enter)
        metric(" context_tick_ms=", sample->tick);
    hex_metric(" flags=", sample->system);
    metric(" backlight_flag=", sample->system == UNKNOWN_VALUE ? UNKNOWN_VALUE
           : (sample->system & POWER_STATE_BACKLIGHTON) != 0);
    metric(" display_d=", sample->display);
    if (!idle_enter)
        log_screen(sample->display);
    metric(" cpu_d=", sample->cpu);
    if (!idle_enter) {
        metric(" cpu_khz=", sample->cpu_khz);
        metric(" wifi_d=", sample->wifi);
    }
    metric(" wifi_bytes=", sample->wifi_bytes);
    metric(" wifi_sample_age_ms=", sample->wifi_age_ms);
    metric(" pointer_down=", sample->input);
    hex_metric(" foreground=", sample->foreground);
}

static const PowerSample *sample_power(unsigned now, int log_changes)
{
    PowerSample *sample = &power_samples[power_count % TRACE_SLOTS];
    const PowerSample *previous = &power_samples[(power_count - 1) % TRACE_SLOTS];
    sample_wifi(now);
    sample->wifi = device_power(L"{98C5250D-C29A-4985-AE5F-AFE5367E5006}\\AR6K_SD1");
    sample->display = device_power(L"{24327589-6EEA-4fb7-B57E-3C8373CC1C46}\\DSP1:");
    sample->cpu = device_power(L"CPU1:");
    sample->cpu_khz = read_cpu_khz();
    sample->system = UNKNOWN_VALUE;
    sample->state[0] = 0;
    if (GetSystemPowerState(sample->state, ARRAY_COUNT(sample->state), &sample->system) != ERROR_SUCCESS) {
        sample->system = UNKNOWN_VALUE;
        sample->state[0] = 0;
    }
    sample->state[ARRAY_COUNT(sample->state) - 1] = 0;
    sample->input = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    sample->foreground = (unsigned)(size_t)GetForegroundWindow();
    sample->tick = GetTickCount();
    sample->wifi_bytes = wifi_delta;
    sample->wifi_age_ms = wifi_valid ? sample->tick - wifi_tick : UNKNOWN_VALUE;
    if (log_changes && (!power_count || sample->system != previous->system || sample->display != previous->display
        || sample->cpu != previous->cpu || sample->wifi != previous->wifi
        || sample->foreground != previous->foreground || sample->input != previous->input
        || wcscmp(sample->state, previous->state))) {
        log_str(&g_log, "power");
        power_context(sample, 0);
        log_str(&g_log, "\r\n");
    }
    ++power_count;
    return sample;
}

static void trace_context(unsigned tick)
{
    unsigned i;
    for (i = 0; i < power_count && i < TRACE_SLOTS; ++i) {
        const PowerSample *sample = &power_samples[(power_count - 1 - i) % TRACE_SLOTS];
        if ((LONG)(tick - sample->tick) >= 0) {
            power_context(sample, 0);
            return;
        }
    }
    log_str(&g_log, " context=unknown");
}

static const char *largest_phase(const DspTrace *trace)
{
    const char *name = "dsp";
    unsigned longest = trace->dsp_us;
    if (trace->pickup_us > longest) {
        longest = trace->pickup_us;
        name = "pickup";
    }
    if (trace->setup_us > longest) {
        longest = trace->setup_us;
        name = "setup";
    }
    if (trace->copy_in_us > longest) {
        longest = trace->copy_in_us;
        name = "copy_in";
    }
    if (trace->copy_out_us > longest)
        name = "copy_out";
    return name;
}

static void drain_traces(unsigned now)
{
    while (dsp_trace_read != dsp_trace_write) {
        DspTrace trace = dsp_traces[dsp_trace_read % TRACE_SLOTS];
        ++dsp_trace_read;
        metric("slow seq=", trace.seq);
        metric(" tick_ms=", trace.tick);
        metric(" pickup_us=", trace.pickup_us);
        metric(" setup_us=", trace.setup_us);
        metric(" copy_in_us=", trace.copy_in_us);
        metric(" dsp_us=", trace.dsp_us);
        metric(" copy_out_us=", trace.copy_out_us);
        metric(" cache_us=", 0);
        log_str(&g_log, " longest=");
        log_str(&g_log, largest_phase(&trace));
        trace_context(trace.tick);
        log_str(&g_log, "\r\n");
        if (g_log.len >= EQ_LOG_BUF_CAP / 2)
            append_log();
    }
    while (page->miss_read != page->miss_write) {
        unsigned read = page->miss_read;
        EqLiveMiss miss = page->misses[read % EQ_LIVE_MISS_SLOTS];
        LONG age = (LONG)(page->avp_clock_us - miss.at_us);
        unsigned tick = age > 0 ? now - (unsigned)age / 1000 : now;
        page->miss_read = read + 1;
        metric("miss seq=", miss.seq);
        metric(" avp_us=", miss.at_us);
        metric(" age_us=", miss.age_us);
        metric(" pickup_us=", miss.pickup_us);
        metric(" budget_us=", miss.budget_us);
        metric(" special=", miss.special);
        metric(" tick_ms_est=", tick);
        trace_context(tick);
        log_str(&g_log, "\r\n");
        if (g_log.len >= EQ_LOG_BUF_CAP / 2)
            append_log();
    }
}

static void log_worker_cpu(HANDLE worker)
{
    FILETIME created, exited, kernel, user;
    if (GetThreadTimes(worker, &created, &exited, &kernel, &user)) {
        eq_u64 kernel_time = ((eq_u64)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
        eq_u64 user_time = ((eq_u64)user.dwHighDateTime << 32) | user.dwLowDateTime;
        unsigned worker_ms = (unsigned)((kernel_time + user_time) / 10000u);
        metric(" dsp_worker_cpu_ms=", worker_ms - last_worker_ms);
        last_worker_ms = worker_ms;
    } else {
        metric(" thread_times_error=", GetLastError());
    }
}

static void stats(HANDLE worker, unsigned ms, int interval)
{
    DspStats dsp = last_snapshot;
    unsigned seq, i, dry = page->dry, dry_on = page->dry_on, timeout = page->timed_out;
    unsigned waits = page->wait_count, wait_us = page->wait_total_us, short_waits = page->short_waits;
    unsigned extended_waits = page->extended_waits, short_timeouts = page->short_timeouts;
    seq = stats_seq;
    if (!(seq & 1u)) {
        dsp = dsp_stats;
        if (seq != stats_seq)
            dsp = last_snapshot;
    }
    dsp_total_us += dsp.total_us - last_snapshot.total_us;
    last_snapshot = dsp;

    metric("elapsed_ms=", ms);
    metric(" rate_hz=", page->last_rate);
    metric(" bytes=", page->last_bytes);
    metric(" calls=", page->calls);
    metric(" special_calls=", page->special_calls);
    metric(" eligible=", page->eligible);
    metric(" processed=", dsp.blocks);
    metric(" wet_dma=", page->applied);
    metric(" dry=", dry);
    metric(" dry_on=", dry_on);
    metric(" dsp_mean_us=", dsp.timed ? (unsigned)(dsp_total_us / dsp.timed) : 0);
    metric(" dsp_worst_us=", dsp.worst_us);
    metric(" timeout=", timeout);
    metric(" mailbox_busy=", page->busy);
    metric(" format_reject=", page->bad_format);
    metric(" slot_reject=", page->bad_slot);
    metric(" dma_reject=", page->dma_failed);
    metric(" dsp_fail=", dsp.failures);
    metric(" timing_fail=", dsp.timer_failures);
    log_str(&g_log, "\r\n");
    hex_metric("avp_mixer=", page->active_mixer);
    hex_metric(" normal_slot=", page->publish_word);
    hex_metric(" special_slot=", page->special_word);
    hex_metric(" call_out=", page->call_output);
    hex_metric(" special_offset=", page->special_offset);
    metric(" ring_steps=", page->ring_steps);
    metric(" alt_ring_steps=", page->alt_ring_steps);
    metric(" mixer_changes=", page->mixer_changes);
    metric(" last_path=", page->last_path);
    metric(" request=", page->request);
    metric(" claimed=", page->claimed);
    metric(" complete=", page->complete);
    metric(" worker_heartbeat=", worker_heartbeat);
    metric(" worker_wait_rc=", WaitForSingleObject(worker, 0));
    metric(" dsp_trace_dropped=", dsp_trace_dropped);
    metric(" avp_trace_dropped=", page->miss_dropped);
    log_str(&g_log, "\r\n");

    if (interval) {
        metric("interval_ms=", ms - last_minute_ms);
        metric(" dry=", dry - last_dry);
        metric(" dry_on=", dry_on - last_dry_on);
        metric(" timeout=", timeout - last_timeout);
        metric(" dsp_mean_us=", dsp.timed != last_minute_dsp.timed
               ? (dsp.total_us - last_minute_dsp.total_us) / (dsp.timed - last_minute_dsp.timed) : 0);
        metric(" avp_wait_mean_us=", waits != last_waits
               ? (wait_us - last_wait_us) / (waits - last_waits) : 0);
        metric(" short_budget=", short_waits - last_short_waits);
        metric(" extended_budget=", extended_waits - last_extended_waits);
        metric(" short_timeout=", short_timeouts - last_short_timeouts);
        log_worker_cpu(worker);
        log_str(&g_log, " dsp_hist_counts=");
        for (i = 0; i < HIST_BUCKETS; ++i) {
            if (i)
                log_str(&g_log, ",");
            metric("", dsp.hist[i] - last_minute_dsp.hist[i]);
        }
        log_str(&g_log, "\r\n");
        last_minute_ms = ms;
        last_dry = dry;
        last_dry_on = dry_on;
        last_timeout = timeout;
        last_waits = waits;
        last_wait_us = wait_us;
        last_short_waits = short_waits;
        last_extended_waits = extended_waits;
        last_short_timeouts = short_timeouts;
        last_minute_dsp = dsp;
    }
}

static int start_stream(unsigned rate, EqConfig config, enum EqOutputMode mode)
{
    EqStream *stream = &work.stream;
    if (!eq_dsp_init(&stream->paths[0], config, rate))
        return 0;
    stream->rate = rate;
    stream->active = 0;
    stream->transition = EQ_STEADY;
    stream->output_gain = 32768;
    stream->failed = 0;
    eq_output_reset(&stream->app_output, mode);
    return 1;
}

static void reset_delays(EqDsp *dsp)
{
    memset(dsp->history, 0, sizeof(dsp->history));
    memset(dsp->low, 0, sizeof(dsp->low));
    memset(dsp->high, 0, sizeof(dsp->high));
    memset(dsp->previous, 0, sizeof(dsp->previous));
}

static unsigned phase_us(LARGE_INTEGER begin, LARGE_INTEGER end)
{
    return (unsigned)((eq_u64)(end.QuadPart - begin.QuadPart) * 1000000u / qpc_hz);
}

static void process_request(unsigned seq, unsigned now, unsigned elapsed)
{
    LARGE_INTEGER claimed, copy_in, dsp_begin, dsp_end, copy_out;
    DspTrace trace;
    unsigned rate = page->rate;
    unsigned skips = page->skipped_blocks, discontinuities = page->discontinuities;
    unsigned current_activation = activation, skipped = skips - work.skipped_blocks;
    unsigned next_seq = work.stream_seq == ~0u ? 1 : work.stream_seq + 1;
    unsigned bucket = 0;
    int measured;
    EqConfig config;
    enum EqOutputMode mode;

    measured = QueryPerformanceCounter(&claimed);
    page->claimed = seq;
    page->rendered = 0;
    page->bypass_done_seq = 0;
    if (page->mode != EQ_LIVE_ON)
        goto done;
    eq_settings_render(eq_controls_snapshot(), &config, &mode);
    /* CE can advance the stream even when AVP submits dry on a timeout. */
    if (!work.stream_seq || seq != next_seq || rate != work.stream.rate || elapsed > 200
        || discontinuities != work.discontinuities
        || current_activation != work.activation || skipped > 2) {
        if (!start_stream(rate, dry_config, EQ_OUTPUT_DRY))
            goto failed;
    } else if (skipped) {
        reset_delays(&work.stream.paths[work.stream.active]);
        if (work.stream.transition != EQ_STEADY)
            reset_delays(&work.stream.paths[1 - work.stream.active]);
    }

    measured = QueryPerformanceCounter(&copy_in) && measured;
    eq_live_copy(work.input.words, page->dry_pcm.words);
    measured = QueryPerformanceCounter(&dsp_begin) && measured;
    if (!eq_stream_process_live(&work.stream, work.input.samples, work.output.samples,
                                EQ_LIVE_FRAMES, rate, config, mode)
        && (mode != EQ_OUTPUT_DRY || work.stream.failed))
        goto failed;
    measured = QueryPerformanceCounter(&dsp_end) && measured;
    eq_live_copy(page->wet_pcm.words, work.output.words);
    measured = QueryPerformanceCounter(&copy_out) && measured;
    trace.pickup_us = page->pickup_seq == seq ? page->pickup_us : 0;
    if (mode == EQ_OUTPUT_DRY && eq_output_is_dry(&work.stream.app_output)
        && work.stream.transition == EQ_STEADY)
        page->bypass_done_seq = seq;
    work.stream_seq = seq;
    work.skipped_blocks = skips;
    work.discontinuities = discontinuities;
    work.activation = current_activation;
    page->rendered = seq;
    page->complete = seq;

    measured = measured && copy_in.QuadPart >= claimed.QuadPart
        && dsp_begin.QuadPart >= copy_in.QuadPart && dsp_end.QuadPart >= dsp_begin.QuadPart
        && copy_out.QuadPart >= dsp_end.QuadPart
        && (eq_u64)(copy_out.QuadPart - claimed.QuadPart) < (eq_u64)qpc_hz * 60;
    ++stats_seq;
    if (measured) {
        trace.dsp_us = phase_us(dsp_begin, dsp_end);
        while (bucket + 1 < HIST_BUCKETS && trace.dsp_us >= hist_limit[bucket])
            ++bucket;
        dsp_stats.total_us += trace.dsp_us;
        ++dsp_stats.timed;
        ++dsp_stats.hist[bucket];
        if (trace.dsp_us > dsp_stats.worst_us)
            dsp_stats.worst_us = trace.dsp_us;
    } else {
        ++dsp_stats.timer_failures;
    }
    ++dsp_stats.blocks;
    ++stats_seq;
    if (measured && trace.pickup_us + phase_us(claimed, copy_out) >= STALL_US) {
        unsigned write = dsp_trace_write;
        if (write - dsp_trace_read < TRACE_SLOTS) {
            trace.seq = seq;
            trace.tick = now - trace.pickup_us / 1000;
            trace.setup_us = phase_us(claimed, copy_in);
            trace.copy_in_us = phase_us(copy_in, dsp_begin);
            trace.copy_out_us = phase_us(dsp_end, copy_out);
            dsp_traces[write % TRACE_SLOTS] = trace;
            dsp_trace_write = write + 1;
        } else {
            ++dsp_trace_dropped;
        }
    }
    return;
failed:
    ++stats_seq;
    ++dsp_stats.failures;
    ++stats_seq;
done:
    page->complete = seq;
}

static DWORD WINAPI run_dsp(void *unused)
{
    unsigned last_block;
    unsigned rate;
    EqConfig warm_config = {EQ_HD599, EQ_STRENGTH_MEDIUM, EQ_STRENGTH_MEDIUM};

    (void)unused;
    while (!worker_ready)
        Sleep(1);
    /* Warm the same CPU code used for playback with private zero PCM. */
    for (rate = 44100; rate <= 48000; rate += 3900)
        if (start_stream(rate, warm_config, EQ_OUTPUT_0))
            eq_stream_process_live(&work.stream, work.input.samples, work.output.samples,
                                   EQ_LIVE_FRAMES, rate, warm_config, EQ_OUTPUT_0);
    last_block = GetTickCount();
    InterlockedExchange(&dsp_ready, 1);
    while (page->mode != EQ_LIVE_STOP) {
        unsigned seq = page->request, mode = page->mode;
        ++worker_heartbeat;
        if (seq != page->complete) {
            unsigned now = GetTickCount();
            unsigned elapsed = now - last_block;
            /* The high-priority worker can resume before the controller polls. */
            if (elapsed >= DSP_IDLE_MS / 2 && page->mode == EQ_LIVE_ON)
                resume_cpu_vote();
            process_request(seq, now, elapsed);
            last_block = now;
        } else if (mode == EQ_LIVE_OFF) {
            WaitForSingleObject(dsp_wake, INFINITE);
        } else if (mode == EQ_LIVE_ON) {
            Sleep(GetTickCount() - last_block >= DSP_IDLE_MS ? 5 : 1);
        }
    }
    return 0;
}

static void activate_handoffs(void)
{
    ++activation;
    page->mode = EQ_LIVE_ON;
    SetEvent(dsp_wake);
}

static void log_idle(unsigned now, int entering, const char *reason, unsigned idle_ms)
{
    const PowerSample *sample = sample_power(now, 0);
    log_str(&g_log, entering ? "idle enter reason=" : "idle exit");
    if (!entering) {
        metric(" idle_ms=", idle_ms);
        log_str(&g_log, " reason=");
    }
    log_str(&g_log, reason);
    if (entering)
        metric(" idle_ms=", idle_ms);
    power_context(sample, entering);
    log_str(&g_log, "\r\n");
    append_log();
}

static void run_live(HANDLE worker, int *logged_power_settings)
{
    unsigned boot, now, last_stop, last_manifest;
    unsigned last_minute, last_write, last_health;
    unsigned last_heartbeat = 0, last_calls = 0, last_special = 0;
    unsigned last_mixer = 0, last_path = 0, last_changes = 0;
    unsigned activity = 0, last_activity, parked_at = 0;
    PlaybackPower power = {0};
    int heard_start = 0, removed = 0, parked = 0, was_enabled = 0;

    if (!CeSetThreadPriority(GetCurrentThread(), CONTROLLER_PRIORITY))
        metric("controller_priority_error=", GetLastError());
    metric(" controller_priority=", CeGetThreadPriority(GetCurrentThread()));
    log_str(&g_log, "\r\n");
    while (!dsp_ready)
        Sleep(1);
    wifi_delta = UNKNOWN_VALUE;
    ip_helper = LoadLibraryW(L"iphlpapi.dll");
    if (ip_helper)
        get_if_table = (GetIfTableFn)GetProcAddressW(ip_helper, L"GetIfTable");
    acquire_power(&power);
    *logged_power_settings = -1;
    log_power_settings(logged_power_settings);
    boot = last_minute = last_stop = last_write = GetTickCount();
    last_activity = boot;
    last_manifest = boot - MANIFEST_POLL_MS;
    power.last_poll = boot - POWER_POLL_MS;
    last_health = boot - 1000;
    eq_controls_mode(1);
    log_str(&g_log, "EQ settings active\r\n");
    log_str(&g_log, "dsp_hist_upper_us=4000,8000,12000,16000,24000,34000,38000,inf (exclusive)\r\n");
    append_log();

    for (;;) {
        int snapshot = 0, minute, enabled, active = 0;
        unsigned mixer, path, changes, eligible = 0;
        int idle, power_sample_due;
        unsigned poll_stop = parked ? IDLE_LONG_WAIT_MS : STOP_POLL_MS;
        unsigned poll_manifest = parked ? IDLE_LONG_WAIT_MS : MANIFEST_POLL_MS;
        now = GetTickCount();
        if (now - last_manifest >= poll_manifest) {
            last_manifest = now;
            removed = eq_mod_removed();
            if (removed)
                break;
        }
        if (now - last_stop >= poll_stop) {
            last_stop = now;
            if (GetFileAttributesW(LIVE_PATH_W L".stop") != INVALID_FILE_ATTRIBUTES)
                break;
        }
        eq_controls_service();
        enabled = eq_controls_enabled();
        if (enabled) {
            unsigned total = page->calls + page->special_calls;
            eligible = page->eligible;
            total += eligible;
            active = total != activity;
            if (active) {
                activity = total;
                last_activity = now;
            }
        }
        if (parked && enabled && (active || !was_enabled)) {
            parked = 0;
            eq_controls_set_idle(0);
            last_activity = last_minute = last_write = now;
            activate_handoffs();
            /* Keep the pre-park eligible count for the first power service. */
            service_playback_power(&power, now, eligible, 1);
            enable_resume_hint(&power);
            log_power_settings(logged_power_settings);
            log_idle(now, 0, was_enabled ? "audio" : "eq_on", now - parked_at);
            power_sample_due = 0; /* The exit line already sampled power. */
        } else if (parked || !enabled || (!power.heard_audio && now - last_activity >= IDLE_PARK_MS)) {
            unsigned wait = enabled ? IDLE_POLL_MS : IDLE_LONG_WAIT_MS;
            unsigned until_stop, until_manifest;
            log_power_settings(logged_power_settings);
            if (!parked) {
                page->mode = EQ_LIVE_OFF;
                disable_resume_hint();
                power.voting |= resume_voted;
                resume_voted = 0;
                update_cpu_vote(&power, 0);
                update_cpu_requirement(&power, now, 0);
                power.heard_audio = 0;
                parked = 1;
                parked_at = now;
                eq_controls_set_idle(1);
                log_idle(now, 1, enabled ? "no_audio" : "eq_off", now - last_activity);
            } else if (g_log.len) {
                append_log(); /* A changed CPU or second-core setting. */
            }
            was_enabled = enabled;
            until_stop = IDLE_LONG_WAIT_MS - (now - last_stop);
            until_manifest = IDLE_LONG_WAIT_MS - (now - last_manifest);
            if (wait > until_stop)
                wait = until_stop;
            if (wait > until_manifest)
                wait = until_manifest;
            eq_controls_wait(wait);
            continue;
        } else {
            power_sample_due = service_playback_power(&power, now, eligible, page->mode == EQ_LIVE_ON);
            log_power_settings(logged_power_settings);
            if (page->mode == EQ_LIVE_OFF)
                activate_handoffs();
        }
        idle = !power.heard_audio || page->mode == EQ_LIVE_OFF;
        if (power_sample_due && !idle)
            sample_power(now, 1);
        mixer = page->active_mixer;
        path = page->last_path;
        changes = page->mixer_changes;
        if (g_log.len >= EQ_LOG_BUF_CAP / 2)
            append_log();
        if ((!idle && (now - last_health >= 1000 || path != last_path))
            || mixer != last_mixer || changes != last_changes) {
            unsigned heartbeat = worker_heartbeat, calls = page->calls, special = page->special_calls;
            if (now - last_health >= 1000) {
                metric("control_gap_ms=", now - last_health);
                log_str(&g_log, " ");
            }
            metric("health tick_ms=", now);
            hex_metric(" mixer=", mixer);
            hex_metric(" call_out=", page->call_output);
            hex_metric(" normal_slot=", page->publish_word);
            hex_metric(" special_slot=", page->special_word);
            metric(" mixer_changes=", changes);
            metric(" path=", path);
            metric(" normal_delta=", calls - last_calls);
            metric(" special_delta=", special - last_special);
            metric(" worker_polls=", heartbeat - last_heartbeat);
            metric(" worker_wait_rc=", WaitForSingleObject(worker, 0));
            metric(" request=", page->request);
            metric(" claimed=", page->claimed);
            metric(" complete=", page->complete);
            metric(" wet_dma=", page->applied);
            metric(" dry_on=", page->dry_on);
            metric(" ring_steps=", page->ring_steps);
            metric(" alt_ring_steps=", page->alt_ring_steps);
            if (power_count)
                power_context(&power_samples[(power_count - 1) % TRACE_SLOTS], 0);
            log_str(&g_log, "\r\n");
            last_health = now;
            last_mixer = mixer;
            last_path = path;
            last_changes = changes;
            last_heartbeat = heartbeat;
            last_calls = calls;
            last_special = special;
        }
        if (g_log.len >= EQ_LOG_BUF_CAP / 2)
            append_log();
        drain_traces(GetTickCount());
        if (!heard_start && page->eligible) {
            heard_start = 1;
            log_str(&g_log, "stock_graph_subtype=c65300e3-c536-4470-9f26-b75a060e8756");
            metric(" mixer_pcm_rate_hz=", page->last_rate);
            log_str(&g_log, " channels=2 bits=16 interleaved\r\n");
            snapshot = 1;
        }
        minute = now - last_minute >= MINUTE_MS;
        if (minute)
            last_minute = now;
        if (snapshot || minute) {
            if (!page->eligible)
                log_str(&g_log, "WAIT no eligible headphone publish; see call and rejection counters\r\n");
            stats(worker, now - boot, minute);
        }
        if (snapshot || minute || now - last_write >= LOG_FLUSH_MS) {
            append_log();
            last_write = now;
        }
        eq_controls_wait(idle ? 250 : 10);
    }

    page->mode = EQ_LIVE_STOP;
    SetEvent(dsp_wake);
    eq_controls_mode(-1);
    WaitForSingleObject(worker, INFINITE);
    release_power(&power);
    if (ip_helper)
        FreeLibrary(ip_helper);
    if (!removed) {
        eq_controls_flush();
        if (!parked) {
            drain_traces(GetTickCount());
            stats(worker, GetTickCount() - boot, 1);
        }
        log_str(&g_log, "STOP EQ disabled; AVP restores stock callbacks on next publish\r\n");
        append_log();
    }
    CloseHandle(worker);
    CloseHandle(dsp_wake);
}

enum AttachResult { ATTACH_OK, ATTACH_RETRY, ATTACH_FAILED, ATTACH_STOPPED };

typedef struct {
    HMODULE rom;
    void *memory, *mapping;
    unsigned phys;
    const char *last_step;
    unsigned last_install;
} AttachState;

static void release_mailbox(AttachState *state)
{
    if (state->mapping) {
        rm_api.unmap(state->memory, state->mapping, EQ_LIVE_MAP_BYTES);
        state->mapping = NULL;
        page = NULL;
    }
    if (state->phys)
        rm_api.unpin(state->memory);
    if (state->memory)
        rm_api.release(state->memory);
    state->memory = NULL;
    state->phys = 0;
}

static void release_attach(AttachState *state)
{
    release_mailbox(state);
    if (rm_session)
        rm_api.close(rm_session);
    rm_session = NULL;
    if (state->rom)
        FreeLibrary(state->rom);
    if (dsp_wake)
        CloseHandle(dsp_wake);
}

static enum AttachResult attach(AttachState *state, HANDLE *dsp_worker)
{
    LARGE_INTEGER frequency;
    const WCHAR *missing;
    const char *step;
    enum AttachResult outcome = ATTACH_RETRY;
    unsigned rc = 0, heap = 3, install = EQ_LIVE_PENDING;
    DWORD error;
    HANDLE worker;
    void *library = NULL;
    NvRm *api = &rm_api;
    EqLiveArgs args;

    if (!qpc_hz) {
        step = "QPC_frequency";
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0
            || frequency.QuadPart > 0xffffffffu)
            goto fail;
        qpc_hz = (unsigned)frequency.QuadPart;
        metric("qpc_hz=", qpc_hz);
        log_str(&g_log, "\r\n");
    }

    if (!dsp_wake) {
        step = "CreateEvent/DSP";
        dsp_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!dsp_wake)
            goto fail;
    }
    if (!state->rom) {
        step = "LoadLibrary_libnvrm";
        state->rom = LoadLibraryW(L"libnvrm.dll");
        if (!state->rom)
            goto fail;
        step = "resolve_NvRm_exports";
        missing = resolve(api, state->rom);
        if (missing) {
            log_str(&g_log, "missing_export=");
            while (*missing) {
                char c = (char)*missing++;
                log_raw(&g_log, &c, 1);
            }
            log_str(&g_log, "\r\n");
            outcome = ATTACH_FAILED;
            goto fail;
        }
    }

    if (!rm_session) {
        step = "NvRmOpen";
        rc = api->open(&rm_session, 0);
        if (rc || !rm_session) {
            if (rm_session)
                api->close(rm_session);
            rm_session = NULL;
            goto fail;
        }
    }
    if (!state->mapping) {
        step = "NvRmMemHandleCreate";
        rc = api->create(rm_session, &state->memory, EQ_LIVE_MAP_BYTES);
        if (rc || !state->memory)
            goto fail;
        step = "NvRmMemAlloc";
        rc = api->alloc(state->memory, &heap, 1, 4096, 0);
        if (rc)
            goto fail;
        step = "NvRmMemPin";
        args.phys = api->pin(state->memory);
        if (args.phys != 0 && args.phys != ~0u)
            state->phys = args.phys;
        if (!eq_live_span(args.phys, EQ_LIVE_MAP_BYTES) || (args.phys & 4095))
            goto fail;
        step = "NvRmMemMap";
        rc = api->map(state->memory, 0, EQ_LIVE_MAP_BYTES, 3, &state->mapping);
        if (rc || !state->mapping)
            goto fail;
        page = (volatile EqLivePage *)state->mapping;
    }

    memset(state->mapping, 0, EQ_LIVE_MAP_BYTES);
    args.phys = state->phys;
    args.magic = page->magic = EQ_LIVE_MAGIC;
    step = "NvRmLoadLibrary/locate_stock_mixer";
    rc = api->load(rm_session, LIVE_PATH ".axf", &args, sizeof(args), &library);
    install = page->install;
    if (rc || !library || install != EQ_LIVE_BOUND)
        goto fail;

    hex_metric("avp_mixer=", page->active_mixer);
    hex_metric(" normal_hook=", page->hook_publish);
    hex_metric(" normal_readback=", page->patched_publish);
    hex_metric(" special_hook=", page->hook_special);
    hex_metric(" special_readback=", page->patched_special);
    hex_metric(" observer_rc=", page->observer_rc);
    log_str(&g_log, "\r\n");
    step = "CreateThread/DSP";
    worker = CreateThread(NULL, 0, run_dsp, NULL, 0, NULL);
    if (!worker)
        goto fail;
    if (!CeSetThreadPriority(worker, DSP_PRIORITY)) {
        metric("CeSetThreadPriority failed gle=", GetLastError());
        if (!CeSetThreadPriority(worker, 153) && !CeSetThreadPriority(worker, 180))
            CeSetThreadPriority(worker, 220);
    }
    metric(" dsp_priority=", CeGetThreadPriority(worker));
    log_str(&g_log, "\r\nINSTALLED normal and special AVP publish\r\n");
    append_log();
    *dsp_worker = worker;
    InterlockedExchange(&worker_ready, 1);
    return ATTACH_OK;

fail:
    error = GetLastError();
    if (install == EQ_LIVE_BOUND) {
        page->mode = EQ_LIVE_STOP;
        outcome = ATTACH_STOPPED;
    } else {
        if (library)
            api->free_library(library);
        if (!page || (install != EQ_LIVE_NO_MIXER && install != EQ_LIVE_PENDING))
            release_mailbox(state);
        if (install == EQ_LIVE_AMBIGUOUS)
            outcome = ATTACH_FAILED;
    }
    if (step != state->last_step || install != state->last_install) {
        state->last_step = step;
        state->last_install = install;
        log_str(&g_log, outcome == ATTACH_RETRY ? "WAIT step=" : "FAIL step=");
        log_str(&g_log, step);
        hex_metric(" nvrc=", rc);
        metric(" gle=", error);
        metric(" avp_install=", install);
        log_str(&g_log, "\r\n");
        append_log();
    }
    return outcome;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    enum { RETRY_MS = 2000, RETRY_SLOW_MS = 7500, RETRY_FAST_WINDOW_MS = 30000,
           BOOT_WAIT_MS = 250 };
    DWORD boot, last_attempt, last_stop, last_manifest;
    HANDLE worker = NULL, singleton;
    AttachState state = {0};
    int code = 0, logged_power_settings = -1;
    (void)instance;
    (void)previous;
    (void)command;
    (void)show;

    g_log.file = INVALID_HANDLE_VALUE;
    singleton = CreateMutexW(NULL, FALSE, L"zune-eq-daemon");
    if (!singleton) {
        DWORD error = GetLastError();
        metric("FAIL could not create EQ daemon mutex gle=", error);
        log_str(&g_log, "\r\n");
        append_log_batch(1);
        code = 1;
        goto exit;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        log_str(&g_log, "EXIT EQ daemon already running\r\n");
        append_log_batch(1);
        goto exit;
    }

    if (eq_mod_removed()) {
        /* The directory may still be available even if the manifest is missing. */
        log_str(&g_log, "EXIT EQ mod directory or manifest missing\r\n");
        append_log_batch(1);
        goto exit;
    }
    log_str(&g_log, "eqd: 1.0.5 starting: stock AVP headphone publish -> CE ARM11 DSP -> stock DMA\r\n");
    append_log();
    if (GetFileAttributesW(LIVE_PATH_W L".stop") != INVALID_FILE_ATTRIBUTES)
        goto stopped;

    if (!prepare_axf()) {
        log_str(&g_log, "FAIL could not prepare and verify the AVP image\r\n");
        append_log();
        code = 1;
        goto exit;
    }
    log_str(&g_log, "OK prepared and verified the AVP image\r\n");
    append_log();
    eq_controls_start();
    log_power_settings(&logged_power_settings);
    append_log();

    boot = last_stop = last_manifest = GetTickCount();
    last_attempt = boot - RETRY_MS;
    for (;;) {
        DWORD now = GetTickCount();
        DWORD retry = now - boot >= RETRY_FAST_WINDOW_MS ? RETRY_SLOW_MS : RETRY_MS;
        if (now - last_manifest >= MANIFEST_POLL_MS) {
            last_manifest = now;
            if (eq_mod_removed())
                break;
        }
        if (now - last_stop >= STOP_POLL_MS) {
            last_stop = now;
            if (GetFileAttributesW(LIVE_PATH_W L".stop") != INVALID_FILE_ATTRIBUTES)
                goto stopped;
        }
        eq_controls_service();
        log_power_settings(&logged_power_settings);
        if (now - last_attempt >= retry) {
            enum AttachResult result;
            last_attempt = now;
            if (eq_mod_removed())
                break;
            result = attach(&state, &worker);
            if (result == ATTACH_OK) {
                run_live(worker, &logged_power_settings);
                result = ATTACH_STOPPED;
            }
            if (result == ATTACH_STOPPED) {
                /* The AVP restores both stock callbacks on the next publish.
                   Keep its image and pinned mailbox alive until reboot, for
                   cached or in-flight dispatches. */
                eq_controls_mode(-1);
                for (;;)
                    Sleep(INFINITE);
            }
            if (result == ATTACH_FAILED) {
                code = 1;
                break;
            }
        }
        eq_controls_wait(BOOT_WAIT_MS);
    }
    goto exit;

stopped:
    eq_controls_flush();
    log_str(&g_log, "STOP marker present; stopped before AVP attach\r\n");
    append_log();
exit:
    eq_controls_mode(-1);
    release_attach(&state);
    if (singleton)
        CloseHandle(singleton);
    return code;
}
