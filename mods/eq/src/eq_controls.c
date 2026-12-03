#include "eq_controls.h"
#include "eq_settings.h"

#include "lyra.h"

#define RECHECK_MS 500u
#define IDLE_RECHECK_MS 30000u
#define IDLE_STATE_RECHECK_MS 5000u
#define SETTINGS_FILE EQ_MOD_PATH L"settings.txt"
#define SETTINGS_BACKUP EQ_MOD_PATH L"settings.bak"
#define SETTINGS_TEMP EQ_MOD_PATH L"settings.tmp"
#define STATUS_KEY "status/eq/state"
#define RADIO_KEY(id) "setting/eq/" id

/* Indexed by the saved choice, with gaps for Off and withdrawn rows. */
static const char *const radio_keys[EQ_SETTING_SECOND_CORE][EQ_PRESET_COUNT] = {
    {NULL},
    {NULL, RADIO_KEY("preset_sm4"), RADIO_KEY("preset_hd599"),
     NULL, RADIO_KEY("preset_loric10"),
     RADIO_KEY("preset_sm4_crin"), RADIO_KEY("preset_hd599_crin")},
    {NULL, NULL, RADIO_KEY("gain_m3"), RADIO_KEY("gain_0"), RADIO_KEY("gain_p3"), NULL},
    {NULL, RADIO_KEY("leveller_low"), RADIO_KEY("leveller_medium"),
     RADIO_KEY("leveller_high")},
    {NULL, RADIO_KEY("crossfeed_low"), RADIO_KEY("crossfeed_medium"),
     RADIO_KEY("crossfeed_high")},
    {RADIO_KEY("cpu_600"), RADIO_KEY("cpu_500"), RADIO_KEY("cpu_400")}
};

static HANDLE change_event;
static EqSettings current;
static volatile LONG published;
static unsigned disk_word, disk_remapped, live_rows[EQ_SETTING_COUNT];
static DWORD last_disk, last_state;
static int started, have_disk, dirty, changed, idle;
static unsigned bool_sync;
static int attached, shown_status = -1;

static void sync_settings(void)
{
    unsigned i;
    bool_sync = (1u << EQ_SETTING_MASTER) | (1u << EQ_SETTING_SECOND_CORE);
    for (i = EQ_SETTING_PRESET; i < EQ_SETTING_SECOND_CORE; ++i)
        live_rows[i] = 0;
}

static void sanitize_current(void)
{
    unsigned remapped = eq_settings_sanitize(&current);
    if (!remapped)
        return;
    if (remapped & (1u << EQ_SETTING_PRESET))
        live_rows[EQ_SETTING_PRESET] = 0;
    if (remapped & (1u << EQ_SETTING_GAIN))
        live_rows[EQ_SETTING_GAIN] = 0;
    dirty = changed = 1;
}

static int missing(void)
{
    DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

int eq_mod_removed(void)
{
    return GetFileAttributesW(EQ_MOD_PATH L"manifest.json") == INVALID_FILE_ATTRIBUTES
        && missing();
}

/* 1 valid, 0 missing, -1 unreadable or malformed. */
static int read_settings(const WCHAR *path, EqSettings *settings, unsigned *remapped)
{
    char buffer[EQ_SETTINGS_TEXT_MAX];
    DWORD size, used;
    int ok;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return missing() ? 0 : -1;
    size = GetFileSize(file, NULL);
    ok = size < sizeof(buffer) && ReadFile(file, buffer, size, &used, NULL) && size == used;
    CloseHandle(file);
    return ok && eq_settings_parse_migrating(buffer, size, settings, remapped) ? 1 : -1;
}

static int save_settings(void)
{
    char buffer[EQ_SETTINGS_TEXT_MAX];
    EqSettings previous;
    DWORD size = (DWORD)eq_settings_format(&current, buffer), written;
    int ok, primary;
    HANDLE file;
    if (eq_mod_removed())
        return 0;
    file = CreateFileW(SETTINGS_TEMP, GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    ok = WriteFile(file, buffer, size, &written, NULL)
        && size == written && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok)
        return 0;

    primary = read_settings(SETTINGS_FILE, &previous, NULL);
    /* Rotate only a valid primary so recovery keeps the last good backup. */
    if (primary > 0) {
        if (!DeleteFileW(SETTINGS_BACKUP) && !missing())
            return 0;
        if (!MoveFileW(SETTINGS_FILE, SETTINGS_BACKUP))
            return 0;
    } else if (primary < 0 && !DeleteFileW(SETTINGS_FILE) && !missing()) {
        return 0;
    }
    if (!MoveFileW(SETTINGS_TEMP, SETTINGS_FILE))
        return 0; /* A subsequent save or reboot can still use the backup. */
    disk_word = eq_settings_pack(&current);
    disk_remapped = 0;
    have_disk = 1;
    return 1;
}

static void load_settings(void)
{
    EqSettings file;
    unsigned remapped;
    int recovered = 0;
    int result = read_settings(SETTINGS_FILE, &file, &remapped);
    if (!result || (!have_disk && result < 0)) {
        result = read_settings(SETTINGS_BACKUP, &file, &remapped);
        recovered = result > 0;
    }
    if (result > 0) {
        unsigned word = eq_settings_pack(&file);
        if (!have_disk || disk_word != word || disk_remapped != remapped) {
            current = file;
            disk_word = word;
            disk_remapped = remapped;
            have_disk = 1;
            sync_settings();
            changed = 1;
            dirty = 0;
        }
        if (recovered || remapped)
            dirty = 1;
    }
}

static void publish_status(void)
{
    unsigned selected = current.value[EQ_SETTING_PRESET];
    int status = attached >= 0 && current.value[EQ_SETTING_MASTER] && selected
        ? (attached ? (int)selected : EQ_PRESET_COUNT) : 0;
    if (status == shown_status)
        return;
    lyra_state_set_status(STATUS_KEY, status);
    if (lyra_state_get(STATUS_KEY) == status)
        shown_status = status;
}

static void service_radios(enum EqSettingId id)
{
    const char *const *keys = radio_keys[id];
    unsigned count = eq_setting_specs[id].count;
    unsigned active = current.value[id], selected = active;
    unsigned live = 0, on = 0, rising, desired;
    unsigned i;

    for (i = 0; i < count; ++i) {
        int value;
        if (!keys[i])
            continue;
        value = lyra_state_get(keys[i]);
        if (value >= 0)
            live |= 1u << i;
        if (value > 0)
            on |= 1u << i;
    }

    /* New slots inherit the profile. An already-live sibling turning on
       wins over the active row, even if both are still on. */
    rising = on & live_rows[id] & ~(1u << active);
    if (rising) {
        for (i = 0; i < count; ++i) {
            if (rising & (1u << i)) {
                selected = i;
                break;
            }
        }
    } else if (id != EQ_SETTING_GAIN && (live & live_rows[id] & ~on & (1u << active))) {
        /* Effects and preset go Off. CPU returns to its 600 MHz default. */
        selected = 0;
    }
    if (selected != active) {
        current.value[id] = selected;
        dirty = 1;
    }

    desired = keys[selected] ? 1u << selected : 0;
    for (i = 0; i < count; ++i) {
        unsigned bit = 1u << i;
        if (live & (on ^ desired) & bit)
            lyra_state_set_setting(keys[i], (desired & bit) != 0);
    }
    live_rows[id] = live;
}

static void service_bool(enum EqSettingId id, const char *key)
{
    int value = lyra_state_get(key);
    unsigned bit = 1u << id;
    if (value < 0)
        return;
    if (bool_sync & bit) {
        if ((unsigned)value != current.value[id])
            lyra_state_set_setting(key, (int)current.value[id]);
        bool_sync &= ~bit;
    } else if (current.value[id] != (unsigned)value) {
        current.value[id] = value != 0;
        dirty = 1;
    }
}

static void service_state(void)
{
    unsigned i;
    service_bool(EQ_SETTING_MASTER, RADIO_KEY("eq"));
    service_bool(EQ_SETTING_SECOND_CORE, RADIO_KEY("second_core"));
    for (i = EQ_SETTING_PRESET; i < EQ_SETTING_SECOND_CORE; ++i)
        service_radios((enum EqSettingId)i);
}

void eq_controls_start(void)
{
    DWORD now = GetTickCount();
    current = eq_settings_defaults;
    started = 1;
    have_disk = dirty = 0;
    idle = 0;
    sync_settings();
    last_disk = last_state = now - RECHECK_MS;
    eq_controls_service();
}

void eq_controls_service(void)
{
    DWORD now = GetTickCount();
    int idle_event = idle && changed;
    int periodic = idle_event || now - last_state >= (idle ? IDLE_STATE_RECHECK_MS : RECHECK_MS);
    int check_disk = idle_event || now - last_disk >= (idle ? IDLE_RECHECK_MS : RECHECK_MS);
    if (check_disk) {
        last_disk = now;
        load_settings();
    }
    sanitize_current();
    if (periodic || changed) {
        if (periodic)
            last_state = now;
        changed = 0;
        if (!change_event)
            change_event = lyra_state_change_event(L"zune-mod-state-evt-eqd");
        service_state();
        publish_status();
        InterlockedExchange(&published, (LONG)eq_settings_pack(&current));
    }
    if (check_disk)
        eq_controls_flush();
}

void eq_controls_flush(void)
{
    sanitize_current();
    if (dirty && save_settings())
        dirty = 0;
}

void eq_controls_wait(DWORD milliseconds)
{
    if (!change_event) {
        Sleep(milliseconds);
    } else {
        DWORD result = WaitForSingleObject(change_event, milliseconds);
        if (result == WAIT_FAILED) {
            change_event = NULL;
            Sleep(milliseconds);
        } else if (result == WAIT_OBJECT_0) {
            changed = 1;
        }
    }
}

void eq_controls_set_idle(int is_idle)
{
    /* Save an active-pass change before stretching the next disk check. */
    if (is_idle && !idle)
        eq_controls_flush();
    idle = is_idle;
}

void eq_controls_mode(int is_attached)
{
    attached = is_attached;
    /* Republish after Phase 2 has had a chance to register the status slot. */
    shown_status = -1;
    if (started)
        publish_status();
}

unsigned eq_controls_snapshot(void)
{
    return (unsigned)published;
}

int eq_controls_enabled(void)
{
    unsigned word = eq_controls_snapshot();
    return (word & 1u) && (word & (7u << (3 * EQ_SETTING_PRESET)));
}
