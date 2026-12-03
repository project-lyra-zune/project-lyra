#include "eq_controls.h"
#include "eq_settings.h"
#include "lyra.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

enum { MAIN, BACKUP, TEMP };
static struct FakeFile {
    unsigned size;
    int present;
    char text[EQ_SETTINGS_TEXT_MAX];
} files[3];
enum {
    MASTER, SM4, HD599, LORIC, LORIC10, SM4_CRIN, HD599_CRIN,
    GAIN_AUTO, GAIN_M6, GAIN_M3, GAIN_0, GAIN_P3, GAIN_P6,
    LEVELLER_LOW, LEVELLER_MEDIUM, LEVELLER_HIGH,
    CROSSFEED_LOW, CROSSFEED_MEDIUM, CROSSFEED_HIGH,
    CPU_600, CPU_500, CPU_400, SECOND_CORE, SLOT_COUNT
};
static const char *const ids[SLOT_COUNT] = {
    "eq", "preset_sm4", "preset_hd599", "preset_loric", "preset_loric10",
    "preset_sm4_crin", "preset_hd599_crin",
    "gain_auto", "gain_m6", "gain_m3", "gain_0", "gain_p3", "gain_p6",
    "leveller_low", "leveller_medium", "leveller_high",
    "crossfeed_low", "crossfeed_medium", "crossfeed_high", "cpu_600", "cpu_500", "cpu_400", "second_core"
};
static int slots[SLOT_COUNT];
static DWORD now, error;
static int event, pending, complete_move_fails, status, removed;
static unsigned primary_reads, state_reads;

static int withdrawn(unsigned i)
{
    return i == LORIC || i == GAIN_AUTO || i == GAIN_M6 || i == GAIN_P6;
}

static struct FakeFile *file_at(const WCHAR *path)
{
    assert(!wcsncmp(path, EQ_MOD_PATH, wcslen(EQ_MOD_PATH)));
    path += wcslen(EQ_MOD_PATH);
    if (!wcscmp(path, L"settings.txt")) return &files[MAIN];
    if (!wcscmp(path, L"settings.bak")) return &files[BACKUP];
    assert(!wcscmp(path, L"settings.tmp"));
    return &files[TEMP];
}

static unsigned slot(const char *key)
{
    static const char prefix[] = "setting/eq/";
    unsigned i;
    assert(!strncmp(key, prefix, sizeof(prefix) - 1));
    for (i = 0; i < SLOT_COUNT; ++i)
        if (!strcmp(ids[i], key + sizeof(prefix) - 1)) {
            assert(!withdrawn(i) && "withdrawn setting key accessed");
            return i;
        }
    assert(0 && "unknown test setting key");
    return 0;
}

DWORD GetLastError(void) { return error; }
DWORD GetTickCount(void) { return now; }

HANDLE CreateFileW(const WCHAR *path, DWORD access, DWORD share, void *security,
                   DWORD mode, DWORD flags, HANDLE template)
{
    struct FakeFile *file = file_at(path);
    if (file == &files[MAIN] && access == GENERIC_READ)
        ++primary_reads;
    (void)access; (void)share; (void)security; (void)flags; (void)template;
    if (mode == CREATE_ALWAYS) {
        file->present = 1;
        file->size = 0;
    }
    if (file->present)
        return file;
    error = ERROR_FILE_NOT_FOUND;
    return INVALID_HANDLE_VALUE;
}

DWORD GetFileSize(HANDLE file, DWORD *high)
{
    assert(!high);
    return ((struct FakeFile *)file)->size;
}

int ReadFile(HANDLE handle, void *out, DWORD size, DWORD *used, void *overlapped)
{
    struct FakeFile *file = handle;
    assert(!overlapped && size == file->size);
    memcpy(out, file->text, size);
    *used = size;
    return 1;
}

int WriteFile(HANDLE handle, const void *data, DWORD size, DWORD *written, void *overlapped)
{
    struct FakeFile *file = handle;
    assert(!overlapped && size < sizeof(file->text));
    memcpy(file->text, data, size);
    file->size = *written = size;
    return 1;
}

int FlushFileBuffers(HANDLE handle) { return handle != INVALID_HANDLE_VALUE; }
int CloseHandle(HANDLE handle) { return handle != INVALID_HANDLE_VALUE; }

DWORD GetFileAttributesW(const WCHAR *path)
{
    int present = !wcscmp(path, EQ_MOD_PATH L"manifest.json") ? !removed : file_at(path)->present;
    if (present)
        return FILE_ATTRIBUTE_NORMAL;
    error = ERROR_FILE_NOT_FOUND;
    return INVALID_FILE_ATTRIBUTES;
}

int DeleteFileW(const WCHAR *path)
{
    struct FakeFile *file = file_at(path);
    if (!file->present) {
        error = ERROR_FILE_NOT_FOUND;
        return 0;
    }
    file->present = 0;
    return 1;
}

int MoveFileW(const WCHAR *from, const WCHAR *to)
{
    struct FakeFile *source = file_at(from), *destination = file_at(to);
    assert(source->present && !destination->present);
    if (destination == &files[MAIN] && complete_move_fails) {
        complete_move_fails = 0;
        return 0;
    }
    *destination = *source;
    source->present = 0;
    return 1;
}

LONG InterlockedExchange(volatile LONG *target, LONG value)
{
    LONG previous = *target;
    *target = value;
    return previous;
}

void Sleep(DWORD duration) { now += duration; }

DWORD WaitForSingleObject(HANDLE handle, DWORD duration)
{
    assert(handle == &event);
    if (pending) {
        pending = 0;
        return WAIT_OBJECT_0;
    }
    Sleep(duration);
    return WAIT_TIMEOUT;
}

int lyra_state_get(const char *key)
{
    ++state_reads;
    return !strcmp(key, "status/eq/state") ? status : slots[slot(key)];
}
void lyra_state_set_setting(const char *key, int value)
{
    unsigned i = slot(key);
    assert(slots[i] >= 0 && (value == 0 || value == 1));
    slots[i] = value;
    pending = 1;
}
void lyra_state_set_status(const char *key, int value)
{
    assert(!strcmp(key, "status/eq/state") && value >= 0 && value <= EQ_PRESET_COUNT);
    status = value;
    pending = 1;
}

HANDLE lyra_state_change_event(const wchar_t *name)
{
    assert(!wcscmp(name, L"zune-mod-state-evt-eqd"));
    return &event;
}

static void tap(unsigned i)
{
    assert(slots[i] >= 0);
    slots[i] = !slots[i];
    pending = 1;
}

static void service_event(void)
{
    eq_controls_wait(10);
    eq_controls_service();
}

static void tick(void)
{
    pending = 0; /* Drop notifications to exercise the timed fallback. */
    eq_controls_wait(500);
    eq_controls_service();
}

static void edit(const char *text)
{
    files[MAIN].present = 1;
    files[MAIN].size = (unsigned)strlen(text);
    memcpy(files[MAIN].text, text, files[MAIN].size);
}

static void test_withdrawn_profiles(void)
{
    static const struct {
        const char *profile, *preset_line, *gain_line;
        unsigned preset_row, gain_row, preset;
        enum EqOutputMode gain;
        int status;
    } cases[] = {
        {"preset=loric\ngain=auto\n", "preset=sm4\r\n", "gain=0\r\n",
         SM4, GAIN_0, EQ_SM4, EQ_OUTPUT_0, 1},
        {"preset=loric\ngain=-6\n", "preset=sm4\r\n", "gain=0\r\n",
         SM4, GAIN_0, EQ_SM4, EQ_OUTPUT_0, 1},
        {"gain=+6\n", "preset=sm4\r\n", "gain=0\r\n",
         SM4, GAIN_0, EQ_SM4, EQ_OUTPUT_0, 1},
        {"preset=loric\ngain=+3\n", "preset=sm4\r\n", "gain=+3\r\n",
         SM4, GAIN_P3, EQ_SM4, EQ_OUTPUT_PLUS_3, 1},
        {"preset=hd599\ngain=auto\n", "preset=hd599\r\n", "gain=0\r\n",
         HD599, GAIN_0, EQ_HD599, EQ_OUTPUT_0, 2}
    };
    char rewritten[EQ_SETTINGS_TEXT_MAX];
    EqConfig config;
    enum EqOutputMode mode;
    unsigned i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        slots[SM4] = slots[GAIN_0] = slots[GAIN_P3] = 0;
        slots[HD599] = slots[GAIN_M3] = 1;
        edit(cases[i].profile);
        if (i == 0)
            eq_controls_start();
        else
            tick();
        eq_settings_render(eq_controls_snapshot(), &config, &mode);
        assert(config.preset == cases[i].preset && mode == cases[i].gain);
        assert(slots[cases[i].preset_row] && slots[cases[i].gain_row]);
        assert(!slots[GAIN_M3] && slots[SM4] + slots[HD599] == 1);
        assert(status == cases[i].status);
        assert(files[MAIN].present && files[MAIN].size < sizeof(rewritten));
        memcpy(rewritten, files[MAIN].text, files[MAIN].size);
        rewritten[files[MAIN].size] = 0;
        assert(strstr(rewritten, cases[i].preset_line) && strstr(rewritten, cases[i].gain_line));
    }
}

static void test_idle_rechecks(void)
{
    unsigned reads, keys;
    EqSettings saved;
    eq_controls_start();
    reads = primary_reads;
    tap(GAIN_P3);
    service_event();
    assert(primary_reads == reads);
    eq_controls_set_idle(1);
    assert(primary_reads == reads + 1);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_GAIN] == EQ_OUTPUT_PLUS_3);
    pending = 0;
    reads = primary_reads;
    keys = state_reads;
    eq_controls_wait(4999);
    eq_controls_service();
    assert(primary_reads == reads && state_reads == keys);
    eq_controls_wait(1);
    eq_controls_service();
    assert(primary_reads == reads && state_reads == keys + 19);
    eq_controls_wait(24999);
    eq_controls_service();
    assert(primary_reads == reads && state_reads == keys + 38);
    eq_controls_wait(1);
    eq_controls_service();
    assert(primary_reads == ++reads && state_reads == keys + 38);

    tap(MASTER);
    assert(eq_controls_enabled() != slots[MASTER]);
    {
        DWORD before = now;
        service_event();
        assert(now == before && eq_controls_enabled() == slots[MASTER]);
    }
    assert(primary_reads == reads + 2 && state_reads > keys + 38);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_MASTER] == (unsigned)slots[MASTER]);

    /* An idle notification services external file changes in the same pass. */
    edit("eq=1\npreset=hd599\n");
    pending = 1;
    reads = primary_reads;
    service_event();
    assert(primary_reads == reads + 1 && eq_controls_enabled() && slots[HD599]);

    eq_controls_set_idle(0);
    pending = 0;
    reads = primary_reads;
    keys = state_reads;
    eq_controls_wait(499);
    eq_controls_service();
    assert(primary_reads == reads && state_reads == keys);
    eq_controls_wait(1);
    eq_controls_service();
    assert(primary_reads == reads + 1 && state_reads == keys + 19);
}

int main(void)
{
    static const char edited[] =
        "eq=0\npreset=loric10\ngain=-4\nleveller=low\ncrossfeed=high\n";
    static const char legacy[] = "preset=hd599\neq=1\ncrossfeed=1\nleveller=1";
    EqSettings saved;
    EqConfig config;
    enum EqOutputMode mode;
    unsigned i;

    for (i = 0; i < SLOT_COUNT; ++i)
        if (withdrawn(i))
            slots[i] = -1;
    slots[HD599] = 1; /* An initially-on sibling yields to the boot profile. */
    eq_controls_start();
    assert(eq_controls_snapshot() == eq_settings_pack(&eq_settings_defaults));
    for (i = 0; i < SLOT_COUNT; ++i)
        assert(slots[i] == (withdrawn(i) ? -1 : (i == MASTER || i == SM4 || i == GAIN_0
                             || i == LEVELLER_MEDIUM || i == CROSSFEED_MEDIUM || i == CPU_600 || i == SECOND_CORE)));
    assert(!files[MAIN].present && status == EQ_PRESET_COUNT);

    /* A newly-on sibling wins even while the previous choice is still on. */
    tap(HD599);
    service_event();
    assert(slots[HD599] && !slots[SM4] && now == 0);
    eq_controls_mode(1);
    assert(status == 2);
    tick();
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_PRESET] == 2);

    tap(GAIN_0);
    service_event();
    assert(slots[GAIN_0]);
    tap(GAIN_P3);
    tick();
    assert(slots[GAIN_P3] && !slots[GAIN_0]);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_GAIN] == EQ_OUTPUT_PLUS_3);

    tap(LEVELLER_MEDIUM);
    tick();
    assert(!slots[LEVELLER_LOW] && !slots[LEVELLER_MEDIUM] && !slots[LEVELLER_HIGH]);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_LEVELLER] == EQ_STRENGTH_OFF);

    tap(HD599);
    tap(CROSSFEED_MEDIUM);
    tap(GAIN_0);
    tick();
    assert(!eq_controls_enabled() && slots[MASTER] && status == 0);
    assert(!slots[CROSSFEED_LOW] && !slots[CROSSFEED_MEDIUM] && !slots[CROSSFEED_HIGH]);
    assert(slots[GAIN_0] && !slots[GAIN_P3]);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_PRESET] == 0 && saved.value[EQ_SETTING_CROSSFEED] == EQ_STRENGTH_OFF);
    assert(saved.value[EQ_SETTING_GAIN] == EQ_OUTPUT_0);

    slots[LORIC10] = -1;
    edit(edited);
    tick();
    assert(!eq_controls_enabled() && !slots[MASTER]);
    assert(!slots[GAIN_0] && slots[GAIN_M3] && slots[LEVELLER_LOW] && slots[CROSSFEED_HIGH]);
    slots[LORIC10] = 0; /* Phase 2 can register a setting after the daemon starts. */
    tick();
    assert(slots[LORIC10] && !slots[HD599]);

    edit("eq=1\npreset=invalid\n");
    tick();
    assert(!eq_controls_enabled() && !slots[MASTER] && slots[LORIC10]);

    edit(edited);
    tap(MASTER);
    tap(LEVELLER_HIGH);
    complete_move_fails = 1;
    tick();
    assert(eq_controls_enabled() && files[BACKUP].present && !files[MAIN].present);
    tick();
    assert(files[MAIN].present && files[BACKUP].present && !files[TEMP].present);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    eq_settings_render(eq_settings_pack(&saved), &config, &mode);
    assert(config.preset == EQ_LORIC_GENTLE && mode == EQ_OUTPUT_MINUS_3);
    assert(config.leveller == EQ_STRENGTH_HIGH && config.crossfeed == EQ_STRENGTH_HIGH);

    /* An empty primary at boot recovers the backup and leaves it intact. */
    edit("");
    eq_controls_start();
    assert(!eq_controls_enabled() && files[BACKUP].present);
    assert(!slots[MASTER] && slots[LORIC10] && slots[GAIN_M3] && slots[LEVELLER_LOW]);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(!saved.value[EQ_SETTING_MASTER] && saved.value[EQ_SETTING_GAIN] == EQ_OUTPUT_MINUS_3);
    assert(eq_settings_parse(files[BACKUP].text, files[BACKUP].size, &saved));

    /* A STOP flush writes a change before the next disk recheck. */
    tap(GAIN_P3);
    service_event();
    eq_controls_flush();
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_GAIN] == EQ_OUTPUT_PLUS_3);
    tap(GAIN_0);
    service_event();
    removed = 1;
    eq_controls_flush();
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_GAIN] == EQ_OUTPUT_PLUS_3 && !files[TEMP].present);

    /* Boot with the exact legacy profile and keep it as the valid backup on edit. */
    removed = 0;
    memset(files, 0, sizeof(files));
    edit(legacy);
    eq_controls_start();
    assert(eq_controls_enabled());
    eq_settings_render(eq_controls_snapshot(), &config, &mode);
    assert(config.preset == EQ_HD599 && mode == EQ_OUTPUT_0);
    assert(config.leveller == EQ_STRENGTH_MEDIUM && config.crossfeed == EQ_STRENGTH_MEDIUM);
    for (i = 0; i < SLOT_COUNT; ++i)
        assert(slots[i] == (withdrawn(i) ? -1 : (i == MASTER || i == HD599 || i == GAIN_0
                             || i == LEVELLER_MEDIUM || i == CROSSFEED_MEDIUM || i == CPU_600 || i == SECOND_CORE)));
    assert(!files[BACKUP].present && files[MAIN].size == sizeof(legacy) - 1);
    assert(!memcmp(files[MAIN].text, legacy, sizeof(legacy) - 1));

    tap(GAIN_P3);
    tick();
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_MASTER] == 1);
    eq_settings_render(eq_settings_pack(&saved), &config, &mode);
    assert(config.preset == EQ_HD599 && mode == EQ_OUTPUT_PLUS_3);
    assert(config.leveller == EQ_STRENGTH_MEDIUM && config.crossfeed == EQ_STRENGTH_MEDIUM);
    assert(files[BACKUP].present && files[BACKUP].size == sizeof(legacy) - 1);
    assert(!memcmp(files[BACKUP].text, legacy, sizeof(legacy) - 1));

    tap(SM4_CRIN);
    tap(CPU_500);
    tap(SECOND_CORE);
    service_event();
    assert(status == 5 && slots[SM4_CRIN] && !slots[HD599]);
    assert(eq_settings_cpu(eq_controls_snapshot()) == EQ_CPU_500);
    assert(!slots[CPU_600] && slots[CPU_500] && !slots[CPU_400]);
    assert(!eq_settings_second_core(eq_controls_snapshot()));
    tap(HD599_CRIN);
    tick();
    assert(status == 6 && slots[HD599_CRIN] && !slots[SM4_CRIN]);
    assert(eq_settings_parse(files[MAIN].text, files[MAIN].size, &saved));
    assert(saved.value[EQ_SETTING_CPU] == EQ_CPU_500 && !saved.value[EQ_SETTING_SECOND_CORE]);
    eq_controls_start();
    assert(slots[CPU_500] && !slots[SECOND_CORE] && status == 6);
    eq_settings_render(eq_controls_snapshot(), &config, &mode);
    assert(config.preset == EQ_HD599_CRIN);
    tap(CPU_400);
    service_event();
    assert(eq_settings_cpu(eq_controls_snapshot()) == EQ_CPU_400 && !slots[CPU_500]);
    tap(CPU_400);
    service_event();
    assert(eq_settings_cpu(eq_controls_snapshot()) == EQ_CPU_600);
    assert(slots[CPU_600] && !slots[CPU_500] && !slots[CPU_400]);
    tap(CPU_600);
    service_event();
    assert(slots[CPU_600] && eq_settings_cpu(eq_controls_snapshot()) == EQ_CPU_600);
    edit(legacy);
    tick();
    assert(slots[CPU_600] && eq_settings_cpu(eq_controls_snapshot()) == EQ_CPU_600);
    assert(slots[SECOND_CORE] && eq_settings_second_core(eq_controls_snapshot()));

    test_withdrawn_profiles();
    test_idle_rechecks();
    puts("WinCE controls passed row, profile, save, recovery, STOP and idle event/recheck tests");
    return 0;
}
