#include <assert.h>
#include <stdio.h>

/* Exercise the daemon's private worker and controller functions on the host. */
#include "../src/eq_live_ce.c"

static EqLivePage mailbox;
static EqStream expected;
static EqSettings settings;
static unsigned tick, hint_duration, hint_khz, hint_count, requirement_count, release_count;
static int registered, held, finish_resume_on_sleep;
static unsigned power_error, d0_attempts;
static int worker, wake, log_file;
static unsigned wake_count, join_count, worker_queries, log_opens, log_writes, log_size;
static unsigned stop_checks, manifest_checks, stats_intervals;
static char live_log[32768];
static int wake_pending, controls_idle, stop_requested;
static int worker_script;
static unsigned infinite_waits, sleep_1, sleep_5;
static void (*controller_wait)(DWORD);

unsigned eq_controls_snapshot(void)
{
    return eq_settings_pack(&settings);
}

int eq_controls_enabled(void)
{
    EqConfig config;
    enum EqOutputMode mode;
    eq_settings_render(eq_controls_snapshot(), &config, &mode);
    return mode != EQ_OUTPUT_DRY;
}

BOOL SetEvent(HANDLE event)
{
    assert(event == dsp_wake);
    assert(page->mode == EQ_LIVE_ON || page->mode == EQ_LIVE_STOP);
    ++wake_count;
    wake_pending = 1;
    return TRUE;
}

DWORD WaitForSingleObject(HANDLE handle, DWORD duration)
{
    if (handle == dsp_wake) {
        assert(worker_script && duration == INFINITE && page->mode == EQ_LIVE_OFF);
        assert(!wake_pending);
        if (++infinite_waits == 1)
            activate_handoffs();
        else {
            page->mode = EQ_LIVE_STOP;
            SetEvent(dsp_wake);
        }
        assert(wake_pending);
        wake_pending = 0;
        return WAIT_OBJECT_0;
    }
    assert(handle == &worker);
    if (duration == INFINITE) {
        assert(page->mode == EQ_LIVE_STOP && wake_pending);
        ++join_count;
        return WAIT_OBJECT_0;
    }
    assert(duration == 0);
    ++worker_queries;
    return WAIT_TIMEOUT;
}

LONG InterlockedExchange(volatile LONG *target, LONG value)
{
    LONG previous = *target;
    *target = value;
    return previous;
}

LONG InterlockedCompareExchange(volatile LONG *target, LONG value, LONG expected)
{
    LONG previous = *target;
    if (previous == expected)
        *target = value;
    return previous;
}

DWORD GetTickCount(void)
{
    return tick;
}

DWORD GetLastError(void)
{
    return power_error;
}

BOOL QueryPerformanceCounter(LARGE_INTEGER *counter)
{
    counter->QuadPart = 0;
    return FALSE;
}

void eq_live_copy(volatile unsigned *dst, const volatile unsigned *src)
{
    unsigned i;
    for (i = 0; i < EQ_LIVE_BYTES / sizeof(*dst); ++i)
        dst[i] = src[i];
}

int WriteFile(HANDLE file, const void *data, DWORD size, DWORD *written, void *overlap)
{
    assert(file == &log_file && !overlap && log_size + size < sizeof(live_log));
    memcpy(live_log + log_size, data, size);
    log_size += size;
    live_log[log_size] = 0;
    *written = size;
    ++log_writes;
    return TRUE;
}

int FlushFileBuffers(HANDLE file)
{
    (void)file;
    assert(0);
    return FALSE;
}

HANDLE CreateFileW(const WCHAR *path, DWORD access, DWORD share, void *security,
                   DWORD mode, DWORD flags, HANDLE template)
{
    assert(!wcscmp(path, LIVE_PATH_W L".log") && access == GENERIC_WRITE);
    assert(share == FILE_SHARE_READ && !security && mode == OPEN_ALWAYS);
    assert(flags == FILE_ATTRIBUTE_NORMAL && !template);
    ++log_opens;
    return &log_file;
}

DWORD SetFilePointer(HANDLE file, LONG distance, LONG *high, DWORD method)
{
    assert(file == &log_file && !distance && !high && method == FILE_END);
    return log_size;
}

int CloseHandle(HANDLE handle)
{
    assert(handle == &log_file || handle == &worker || handle == dsp_wake);
    return TRUE;
}

int DeleteFileW(const WCHAR *path) { (void)path; assert(0); return FALSE; }
int MoveFileW(const WCHAR *from, const WCHAR *to) { (void)from; (void)to; assert(0); return FALSE; }

int eq_mod_removed(void) { ++manifest_checks; return 0; }
DWORD GetFileAttributesW(const WCHAR *path)
{
    assert(!wcscmp(path, LIVE_PATH_W L".stop"));
    ++stop_checks;
    return stop_requested ? FILE_ATTRIBUTE_NORMAL : INVALID_FILE_ATTRIBUTES;
}

void eq_controls_service(void) {}
void eq_controls_flush(void) {}
void eq_controls_set_idle(int value)
{
    assert(value != controls_idle);
    controls_idle = value;
}
void eq_controls_mode(int value) { assert(value == 1 || value == -1); }
void eq_controls_wait(DWORD duration) { controller_wait(duration); }

HANDLE GetCurrentThread(void) { return NULL; }
BOOL CeSetThreadPriority(HANDLE thread, int priority)
{
    assert(!thread && priority == CONTROLLER_PRIORITY);
    return TRUE;
}
int CeGetThreadPriority(HANDLE thread) { assert(!thread); return CONTROLLER_PRIORITY; }
HMODULE LoadLibraryW(const WCHAR *name) { assert(!wcscmp(name, L"iphlpapi.dll")); return NULL; }
BOOL FreeLibrary(HMODULE module) { (void)module; assert(0); return FALSE; }
void (*GetProcAddressW(HMODULE module, const WCHAR *name))(void)
{
    (void)module; (void)name; assert(0); return NULL;
}
short GetAsyncKeyState(int key) { assert(key == VK_LBUTTON); return 0; }
HANDLE GetForegroundWindow(void) { return NULL; }
DWORD GetDevicePower(PVOID name, DWORD flags, CEDEVICE_POWER_STATE *state)
{
    assert(name && flags == POWER_NAME);
    *state = D4;
    return ERROR_SUCCESS;
}
DWORD GetSystemPowerState(WCHAR *state, DWORD count, DWORD *flags)
{
    assert(count >= 3);
    wcscpy(state, L"on");
    *flags = POWER_STATE_BACKLIGHTON;
    return ERROR_SUCCESS;
}
BOOL GetThreadTimes(HANDLE handle, FILETIME *created, FILETIME *exited,
                    FILETIME *kernel, FILETIME *user)
{
    assert(handle == &worker && created && exited && kernel && user);
    ++stats_intervals;
    return FALSE;
}

static unsigned register_client(void *session, void *args, unsigned *client)
{
    assert(!session && !args && *client == EQ_LIVE_MAGIC && !registered);
    registered = 1;
    return 0;
}

static void unregister_client(void *session, unsigned client)
{
    assert(!session && client == EQ_LIVE_MAGIC && registered && !hint_duration);
    registered = 0;
}

static unsigned busy_hint(void *session, unsigned clock, unsigned client,
                          unsigned duration, unsigned frequency)
{
    assert(!session && clock == 1 && client == EQ_LIVE_MAGIC && registered);
    assert(duration ? duration == 3000 && (frequency == ~0u || frequency == 500000u || frequency == 400000u)
                    : frequency == 0);
    /* NvRm can retain the old frequency until it receives a clear call. */
    assert(!duration || !hint_duration || frequency == hint_khz);
    hint_duration = duration;
    hint_khz = frequency;
    ++hint_count;
    return 0;
}

void Sleep(DWORD duration)
{
    if (worker_script) {
        assert(page->mode == EQ_LIVE_ON);
        assert(duration == 1 || duration == 5);
        if (duration == 1)
            ++sleep_1;
        else
            ++sleep_5;
        tick += duration;
        if (tick <= 400 && tick % 40 == 0)
            ++mailbox.request;
        if (tick == 1910)
            mailbox.mode = EQ_LIVE_OFF;
        return;
    }
    assert(duration == 1 && finish_resume_on_sleep && resume_hint_state == RESUME_BUSY);
    assert(eq_settings_cpu(eq_controls_snapshot()) == EQ_CPU_400);
    finish_resume_on_sleep = 0;
    /* Complete the worker call that was already running when the CPU choice changed. */
    assert(resume_khz == ~0u);
    busy_hint(NULL, CPU_CLOCK_ID, resume_client, CPU_VOTE_MS, resume_khz);
    resume_tick = tick;
    resume_voted = 1;
    InterlockedExchange(&resume_hint_state, RESUME_READY);
}

HANDLE SetPowerRequirement(PVOID name, CEDEVICE_POWER_STATE state, ULONG flags,
                           PVOID system, ULONG system_flags)
{
    assert(!wcscmp(name, L"CPU1:") && state == D0 && flags == (POWER_NAME | POWER_FORCE));
    assert(!system && !system_flags && !held);
    ++d0_attempts;
    if (power_error)
        return NULL;
    held = 1;
    ++requirement_count;
    return &held;
}

DWORD ReleasePowerRequirement(HANDLE requirement)
{
    assert(held && requirement == &held);
    held = 0;
    ++release_count;
    return ERROR_SUCCESS;
}

static void render(unsigned seq, unsigned elapsed)
{
    mailbox.request = seq;
    tick += elapsed;
    process_request(seq, tick, elapsed);
    assert(mailbox.complete == seq && mailbox.rendered == seq);
}

static void expect_continuation(unsigned seq)
{
    EqConfig config;
    enum EqOutputMode mode;
    EqLivePcm output;
    eq_settings_render(eq_controls_snapshot(), &config, &mode);
    assert(eq_stream_process_live(&expected, mailbox.dry_pcm.samples, output.samples,
                                  EQ_LIVE_FRAMES, mailbox.rate, config, mode));
    render(seq, 46);
    assert(!memcmp(&work.stream, &expected, sizeof(expected)));
    assert(!memcmp(&mailbox.wet_pcm, &output, sizeof(output)));
}

static void test_stream_restarts(void)
{
    unsigned i;
    settings = eq_settings_defaults;
    mailbox.rate = 44100;
    for (i = 0; i < EQ_LIVE_FRAMES * 2; ++i)
        mailbox.dry_pcm.samples[i] = (short)(11000 - (int)(i % 300) * 60);

    activate_handoffs();
    assert(mailbox.mode == EQ_LIVE_ON && activation == 1);
    render(1, 0);
    assert(work.stream.transition == EQ_WARMING);
    assert(!memcmp(&mailbox.wet_pcm, &mailbox.dry_pcm, sizeof(EqLivePcm)));
    render(2, 46);
    render(3, 46);
    assert(work.stream.transition == EQ_STEADY);

    settings.value[EQ_SETTING_PRESET] = (unsigned)eq_settings_choice(EQ_SETTING_PRESET, "loric-gentle");
    render(4, 46);
    assert(work.stream.transition == EQ_WARMING);
    assert(work.stream.paths[1 - work.stream.active].config.preset == EQ_LORIC_GENTLE);

    /* AVP timed out on request 4, but CE rendered it. Both filter paths
       and the in-progress crossfade must continue on request 5. */
    mailbox.previous_applied = 0;
    memcpy(&expected, &work.stream, sizeof(expected));
    expect_continuation(5);

    /* One busy skip drops delay history in both paths, preserving the
       levellers, crossfade progress and output state. */
    ++mailbox.skipped_blocks;
    for (i = 0; i < 2; ++i) {
        EqDsp *dsp = &expected.paths[i];
        memset(dsp->history, 0, sizeof(dsp->history));
        memset(dsp->low, 0, sizeof(dsp->low));
        memset(dsp->high, 0, sizeof(dsp->high));
        memset(dsp->previous, 0, sizeof(dsp->previous));
    }
    expect_continuation(6);
    assert(work.stream.transition == EQ_STEADY);
    assert(work.stream.paths[work.stream.active].config.preset == EQ_LORIC_GENTLE);

    /* The worker still marks a fully dry render if a toggle races a request. */
    settings.value[EQ_SETTING_MASTER] = 0;
    render(7, 46);
    assert(mailbox.bypass_done_seq == 7);
    mailbox.mode = EQ_LIVE_OFF;
    settings.value[EQ_SETTING_MASTER] = 1;
    activate_handoffs();
    assert(mailbox.mode == EQ_LIVE_ON && activation == 2);
    render(8, 46);
    assert(work.stream.transition == EQ_WARMING && work.stream.warm_left == EQ_BLOCK_FRAMES);

    render(9, 201);
    assert(work.stream.transition == EQ_WARMING && work.stream.warm_left == EQ_BLOCK_FRAMES);
    render(11, 46);
    assert(work.stream.warm_left == EQ_BLOCK_FRAMES);
    ++mailbox.discontinuities;
    render(12, 46);
    assert(work.stream.warm_left == EQ_BLOCK_FRAMES);
    mailbox.skipped_blocks += 3;
    render(13, 46);
    assert(work.stream.warm_left == EQ_BLOCK_FRAMES);
    mailbox.rate = 48000;
    render(14, 46);
    assert(work.stream.rate == 48000 && work.stream.warm_left == EQ_BLOCK_FRAMES);
    assert(mailbox.bypass_done_seq == 0);
}

static void test_playback_power(void)
{
    PlaybackPower power = {0};
    rm_api.power_register = register_client;
    rm_api.power_unregister = unregister_client;
    rm_api.busy_hint = busy_hint;

    settings = eq_settings_defaults;
    acquire_power(&power);
    assert(registered && !hint_count && !held);

    service_playback_power(&power, 10, 1, 0);
    service_playback_power(&power, 20, 1, 1);
    assert(!hint_count && !held);
    service_playback_power(&power, 30, 2, 1);
    assert(hint_duration == 3000 && hint_khz == ~0u && hint_count == 1 && held && requirement_count == 1);
    service_playback_power(&power, 150, 3, 1);
    assert(hint_count == 2 && hint_khz == ~0u && requirement_count == 1);
    service_playback_power(&power, 150 + DSP_IDLE_MS, 3, 1);
    assert(!hint_duration && held && !power.heard_audio);
    service_playback_power(&power, 150 + CPU_HOLD_IDLE_MS, 3, 1);
    assert(!held && release_count == 1);

    /* Resume between polls. Bypass releases both holds even when dry
       eligible blocks continue, then STOP releases any reacquired holds. */
    service_playback_power(&power, 4151, 4, 1);
    assert(hint_duration == 3000 && held);
    service_playback_power(&power, 4152, 4, 0);
    assert(!hint_duration && !held && release_count == 2);
    service_playback_power(&power, 4302, 5, 0);
    service_playback_power(&power, 4303, 5, 1);
    assert(!hint_duration && !held);
    service_playback_power(&power, 4304, 6, 1);
    assert(hint_duration == 3000 && held);

    release_power(&power);
    assert(!hint_duration && !held && !registered && !power.registered && release_count == 3);
    release_power(&power);

    d0_attempts = 0;
    power_error = 5;
    update_cpu_requirement(&power, 0, 1);
    {
        unsigned initial_log = g_log.len;
        update_cpu_requirement(&power, D0_RETRY_MS - 1, 1);
        assert(d0_attempts == 1 && g_log.len == initial_log);
        update_cpu_requirement(&power, D0_RETRY_MS, 1);
        assert(d0_attempts == 2 && g_log.len == initial_log);
        power_error = 50;
        update_cpu_requirement(&power, 2 * D0_RETRY_MS, 1);
        assert(d0_attempts == 3 && g_log.len > initial_log && power.last_d0_error == 50);
    }
}

static unsigned clock_utilization(void *session, unsigned clock, unsigned *clocks)
{
    assert(session == &mailbox && clock == CPU_CLOCK_ID);
    clocks[4] = 396000; /* An independent DFS grant, not the requested frequency. */
    return 0;
}

static void test_power_logging(void)
{
    int previous = -1;
    unsigned length;
    settings = eq_settings_defaults;
    rm_api.clock_utilization = clock_utilization;
    log_power_settings(&previous);
    assert(strstr(g_log.buf, "cpu requested=600000(max) second_core=1 cpu_khz=unknown"));
    rm_session = &mailbox;
    previous = -1; /* Attachment makes the first firmware sample available. */
    log_power_settings(&previous);
    assert(strstr(g_log.buf, "cpu requested=600000(max) second_core=1 cpu_khz=396000"));
    length = g_log.len;
    log_power_settings(&previous);
    assert(g_log.len == length);
    settings.value[EQ_SETTING_CPU] = EQ_CPU_500;
    log_power_settings(&previous);
    assert(strstr(g_log.buf + length, "cpu requested=500000 second_core=1 cpu_khz=396000"));
    length = g_log.len;
    settings.value[EQ_SETTING_SECOND_CORE] = 0;
    log_power_settings(&previous);
    assert(strstr(g_log.buf + length, "cpu requested=500000 second_core=0 cpu_khz=396000"));
    rm_session = NULL;
}

static void test_power_modes(void)
{
    static const unsigned requests[] = {~0u, 500000u, 400000u};
    unsigned cpu, core;
    for (cpu = 0; cpu < EQ_CPU_COUNT; ++cpu) {
        for (core = 0; core < 2; ++core) {
            PlaybackPower power = {0};
            unsigned khz = requests[cpu];
            unsigned hints = hint_count, attempts = d0_attempts;
            tick = 10000;
            settings = eq_settings_defaults;
            settings.value[EQ_SETTING_CPU] = cpu;
            settings.value[EQ_SETTING_SECOND_CORE] = core;
            acquire_power(&power);

            resume_cpu_vote();
            assert(hint_count == ++hints && hint_khz == khz && hint_duration == CPU_VOTE_MS);
            service_playback_power(&power, tick, 1, 1);
            assert(hint_count == ++hints && hint_khz == khz && hint_duration == CPU_VOTE_MS);
            assert(held == (int)core && d0_attempts == attempts + core);
            tick += POWER_POLL_MS;
            service_playback_power(&power, tick, 2, 1);
            assert(hint_count == ++hints && hint_khz == khz && hint_duration == CPU_VOTE_MS);
            assert(held == (int)core && d0_attempts == attempts + core);
            release_power(&power);
            assert(!hint_duration && !held && !registered);
        }
    }
}

static void test_power_toggles(void)
{
    PlaybackPower power = {0};
    unsigned hints = hint_count, attempts = d0_attempts, releases = release_count;
    settings = eq_settings_defaults;
    tick = 20000;
    acquire_power(&power);
    service_playback_power(&power, tick, 1, 1);
    assert(hint_count == ++hints && hint_khz == ~0u && held);
    assert(d0_attempts == ++attempts);

    settings.value[EQ_SETTING_CPU] = EQ_CPU_500;
    service_playback_power(&power, ++tick, 1, 1);
    hints += 2; /* Clear then replace in one pass, between renewal polls. */
    assert(hint_count == hints && hint_khz == 500000u && held);
    assert(d0_attempts == attempts && release_count == releases);
    settings.value[EQ_SETTING_SECOND_CORE] = 0;
    service_playback_power(&power, ++tick, 1, 1);
    assert(!held && release_count == ++releases && hint_count == hints);
    resume_cpu_vote();
    assert(hint_count == ++hints && hint_khz == 500000u);

    settings.value[EQ_SETTING_CPU] = EQ_CPU_400;
    service_playback_power(&power, ++tick, 1, 1);
    hints += 2;
    assert(hint_count == hints && hint_khz == 400000u && !held);
    settings.value[EQ_SETTING_CPU] = EQ_CPU_600;
    service_playback_power(&power, ++tick, 1, 1);
    hints += 2;
    assert(hint_count == hints && hint_khz == ~0u && !held);
    assert(d0_attempts == attempts && release_count == releases);
    settings.value[EQ_SETTING_SECOND_CORE] = 1;
    service_playback_power(&power, ++tick, 1, 1);
    assert(held && d0_attempts == ++attempts && hint_count == hints);
    release_power(&power);
    assert(!hint_duration && !held && !registered);
}

static void test_inflight_resume(void)
{
    PlaybackPower power = {0};
    unsigned hints = hint_count, attempts = d0_attempts;
    tick = 30000;
    settings = eq_settings_defaults;
    settings.value[EQ_SETTING_SECOND_CORE] = 0;
    acquire_power(&power);
    resume_hint_state = RESUME_BUSY;
    finish_resume_on_sleep = 1;
    settings.value[EQ_SETTING_CPU] = EQ_CPU_400;
    service_playback_power(&power, tick, 0, 1);
    assert(!finish_resume_on_sleep && hint_count == hints + 3);
    assert(resume_hint_state == RESUME_READY && hint_khz == 400000u);
    assert(d0_attempts == attempts && !held);
    release_power(&power);
}

static void publish_audio(void)
{
    ++mailbox.special_calls;
    ++mailbox.eligible;
}

static void reset_live_test(void)
{
    assert(!held && !registered && !hint_duration);
    memset(&mailbox, 0, sizeof(mailbox));
    dsp_wake = &wake;
    worker_ready = dsp_ready = 1;
    tick = hint_count = requirement_count = release_count = d0_attempts = 0;
    activation = wake_count = join_count = worker_queries = 0;
    stop_checks = manifest_checks = stats_intervals = 0;
    g_log.len = log_size = log_opens = log_writes = 0;
    wake_pending = controls_idle = stop_requested = 0;
    settings = eq_settings_defaults;
}

static void test_worker_waits(void)
{
    reset_live_test();
    mailbox.rate = 44100;
    worker_script = 1;
    assert(run_dsp(NULL) == 0);
    worker_script = 0;
    assert(infinite_waits == 2 && wake_count == 2 && !wake_pending);
    assert(mailbox.mode == EQ_LIVE_STOP && mailbox.request == 10 && mailbox.complete == 10);
    /* EQ 1.0.4 sleeps once per simulated millisecond up to 1.5 s after the
       last block, then twice for 5 ms over the rest of this ON window. */
    assert(sleep_1 == 1900 && sleep_5 == 2 && hint_count == 0 && d0_attempts == 0);
}

static void playing_wait(DWORD duration)
{
    assert(!controls_idle && mailbox.mode == EQ_LIVE_ON);
    if (!tick) {
        assert(duration == 250);
    } else {
        assert(duration == 10 && held && hint_duration == CPU_VOTE_MS);
        if (tick == 1240) {
            /* EQ 1.0.4's first 100 playing passes, from tick 250 to 1240. */
            assert(hint_count == 7 && d0_attempts == 1 && requirement_count == 1);
            assert(worker_queries == 2 && stats_intervals == 0 && wake_count == 1);
            stop_requested = 1;
        }
    }
    publish_audio();
    tick += duration;
}

static void run_controller(void (*wait)(DWORD))
{
    int logged_power_settings = -1;
    controller_wait = wait;
    run_live(&worker, &logged_power_settings);
    assert(mailbox.mode == EQ_LIVE_STOP && join_count == 1);
    assert(!held && !registered && !hint_duration && log_opens == log_writes);
}

static unsigned occurrences(const char *needle)
{
    unsigned count = 0;
    const char *line = live_log;
    while ((line = strstr(line, needle)) != NULL) {
        ++count;
        line += strlen(needle);
    }
    return count;
}

static unsigned entry_tick, idle_opens, idle_hints, idle_attempts, idle_wakes;
static unsigned entry_stop_checks, entry_manifest_checks;
static int resumed;

static void verify_quiet_wait(void)
{
    assert(controls_idle && mailbox.mode == EQ_LIVE_OFF);
    assert(!held && !hint_duration && resume_hint_state == RESUME_DISABLED);
    if (!entry_tick) {
        entry_tick = tick + 1;
        idle_opens = log_opens;
        idle_hints = hint_count;
        idle_attempts = d0_attempts;
        idle_wakes = wake_count;
        entry_stop_checks = stop_checks;
        entry_manifest_checks = manifest_checks;
    }
    assert(hint_count == idle_hints && d0_attempts == idle_attempts && wake_count == idle_wakes);
    assert(log_opens == idle_opens && log_writes == idle_opens && stats_intervals == 0);
}

static void idle_audio_wait(DWORD duration)
{
    if (controls_idle) {
        verify_quiet_wait();
        assert(entry_tick == 250 + IDLE_PARK_MS + 1 && release_count == 1);
        assert(duration > 0 && duration <= IDLE_POLL_MS);
        /* No maintenance I/O during the initial parked polls. */
        if (tick < 7000)
            assert(stop_checks == entry_stop_checks && manifest_checks == entry_manifest_checks);
        if (tick - (entry_tick - 1) >= 65000) {
            assert(stop_checks - entry_stop_checks == 13);
            assert(manifest_checks - entry_manifest_checks == 13);
            ++mailbox.mixer_changes;
            publish_audio();
            resumed = 1;
        }
    } else if (resumed) {
        assert(mailbox.mode == EQ_LIVE_ON && activation == 2 && wake_count == idle_wakes + 1);
        assert(duration == 10 && held && hint_duration == CPU_VOTE_MS);
        if (!stop_requested) {
            assert(hint_count == idle_hints + 1 && d0_attempts == idle_attempts + 1);
            assert(strstr(live_log, " reason=audio context_tick_ms=") && log_opens == idle_opens + 1);
            stop_requested = 1;
        }
        publish_audio();
    } else {
        assert(tick < 250 + IDLE_PARK_MS);
        if (!tick)
            publish_audio();
    }
    tick += duration;
}

static int enable_while_parked;

static void disabled_wait(DWORD duration)
{
    if (controls_idle) {
        verify_quiet_wait();
        assert(duration == IDLE_LONG_WAIT_MS && !idle_hints && !idle_attempts && !idle_wakes);
        assert(stop_checks == tick / IDLE_LONG_WAIT_MS);
        /* Initial manifest check and two log guards, then five-second checks. */
        assert(manifest_checks == 3 + tick / IDLE_LONG_WAIT_MS);
        publish_audio(); /* OFF and no-preset cases ignore live counter changes. */
        if (tick == 65000) {
            if (enable_while_parked) {
                settings.value[EQ_SETTING_MASTER] = 1;
                return; /* The settings event interrupts the long wait. */
            }
            stop_requested = 1;
        }
    } else {
        assert(enable_while_parked && tick >= 65000 && duration == 10);
        assert(activation == 1 && wake_count == 1 && held && hint_duration == CPU_VOTE_MS);
        if (!stop_requested) {
            assert(tick == 65000 && hint_count == 1 && d0_attempts == 1);
            stop_requested = 1;
        }
    }
    tick += duration;
}

static void test_controller_waits(void)
{
    reset_live_test();
    run_controller(playing_wait);
    assert(!strstr(live_log, "idle ") && release_count == 1 && stats_intervals == 1);

    reset_live_test();
    run_controller(idle_audio_wait);
    assert(occurrences("idle enter reason=no_audio idle_ms=3000") == 1);
    assert(occurrences("idle exit ") == 1 && occurrences(" reason=audio ") == 1);
    assert(strstr(live_log, "idle_ms=3000 cpu_khz=4294967295 screen_on=0 wifi_d=4 system=on"));
    assert(occurrences("interval_ms=") == 1); /* Active STOP only. */

    reset_live_test();
    entry_tick = 0;
    enable_while_parked = 1;
    settings.value[EQ_SETTING_MASTER] = 0;
    run_controller(disabled_wait);
    assert(occurrences("idle enter reason=eq_off idle_ms=0") == 1);
    assert(occurrences("idle exit idle_ms=65000 reason=eq_on") == 1);

    reset_live_test();
    entry_tick = 0;
    enable_while_parked = 0;
    settings.value[EQ_SETTING_PRESET] = 0;
    run_controller(disabled_wait);
    assert(occurrences("idle enter reason=eq_off idle_ms=0") == 1);
    assert(occurrences("idle exit ") == 0 && occurrences("elapsed_ms=") == 0);
    assert(occurrences("STOP EQ disabled") == 1 && log_opens == idle_opens + 1);
    assert(wake_count == 1 && !hint_count && !d0_attempts);
}

int main(void)
{
    page = &mailbox;
    g_log.file = INVALID_HANDLE_VALUE;
    test_stream_restarts();
    test_playback_power();
    power_error = 0;
    test_power_logging();
    test_power_modes();
    test_power_toggles();
    test_inflight_resume();
    test_worker_waits();
    test_controller_waits();
    puts("live CE continuity, playback power, golden polling, park/resume, log and STOP checks passed");
    return 0;
}
