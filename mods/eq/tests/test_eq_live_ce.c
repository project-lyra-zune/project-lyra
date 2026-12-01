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
    return TRUE;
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
    (void)file;
    (void)data;
    (void)size;
    (void)written;
    (void)overlap;
    assert(0);
    return FALSE;
}

int FlushFileBuffers(HANDLE file)
{
    (void)file;
    assert(0);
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

    update_handoff_mode(1);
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

    /* Bypass waits for DMA acceptance of the fully dry slot. */
    settings.value[EQ_SETTING_MASTER] = 0;
    render(7, 46);
    assert(bypass_seq == 7 && mailbox.bypass_done_seq == 7);
    update_handoff_mode(1);
    assert(mailbox.mode == EQ_LIVE_ON);
    mailbox.previous_applied = 7;
    update_handoff_mode(1);
    assert(mailbox.mode == EQ_LIVE_OFF);
    settings.value[EQ_SETTING_MASTER] = 1;
    update_handoff_mode(1);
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
    settings.value[EQ_SETTING_MASTER] = 0;
    update_handoff_mode(0);
    assert(mailbox.mode == EQ_LIVE_OFF && mailbox.bypass_done_seq == 0);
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
    puts("live CE continuity, warm starts, bypass, playback power and independent power settings checks passed");
    return 0;
}
