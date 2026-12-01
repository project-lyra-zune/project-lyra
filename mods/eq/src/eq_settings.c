#include "eq_settings.h"

#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* File choice indices are independent of the DSP preset enum. */
enum { PRESET_CHOICE_LORIC = 3 };

static const char *const boolean[] = {"0", "1"};
static const char *const preset[] = {
    "off", "sm4", "hd599", "loric", "loric-gentle", "sm4-crin", "hd599-crin"
};
static const char *const gain[] = {
    "auto", "-6", "-3", "0", "+3", "+6"
};
static const char *const strength[] = {
    "off", "low", "medium", "high"
};

static const char *const cpu[] = {"600", "500", "400"};

const EqSettingSpec eq_setting_specs[EQ_SETTING_COUNT] = {
    {"eq", boolean, COUNT(boolean)},
    {"preset", preset, COUNT(preset)},
    {"gain", gain, COUNT(gain)},
    {"leveller", strength, COUNT(strength)},
    {"crossfeed", strength, COUNT(strength)},
    {"cpu", cpu, COUNT(cpu)},
    {"second_core", boolean, COUNT(boolean)}
};

const EqSettings eq_settings_defaults = {{1, 1, EQ_OUTPUT_0, 2, 2, EQ_CPU_600, 1}};

int eq_settings_choice(enum EqSettingId id, const char *token)
{
    const EqSettingSpec *spec = &eq_setting_specs[id];
    unsigned i;
    if (id == EQ_SETTING_PRESET) {
        if (!strcmp(token, "599")) token = "hd599";
        if (!strcmp(token, "loric10")) token = "loric-gentle";
    }
    for (i = 0; i < spec->count; ++i) {
        if (!strcmp(token, spec->choices[i]))
            return (int)i;
    }
    return -1;
}

static unsigned supported_choice(enum EqSettingId id, unsigned choice)
{
    if (id == EQ_SETTING_PRESET && choice == PRESET_CHOICE_LORIC)
        return eq_settings_defaults.value[id];
    if (id == EQ_SETTING_GAIN && (choice == EQ_OUTPUT_AUTO || choice == EQ_OUTPUT_MINUS_6
                                  || choice == EQ_OUTPUT_PLUS_6))
        return EQ_OUTPUT_0;
    return choice;
}

unsigned eq_settings_sanitize(EqSettings *settings)
{
    unsigned i, remapped = 0;
    for (i = EQ_SETTING_PRESET; i <= EQ_SETTING_GAIN; ++i) {
        unsigned choice = supported_choice((enum EqSettingId)i, settings->value[i]);
        if (choice != settings->value[i]) {
            settings->value[i] = choice;
            remapped |= 1u << i;
        }
    }
    return remapped;
}

static char *trim(char *text)
{
    size_t size = strlen(text);
    while (size && (text[size - 1] == ' ' || text[size - 1] == '\t'))
        text[--size] = 0;
    while (*text == ' ' || *text == '\t')
        ++text;
    return text;
}

int eq_settings_parse_migrating(const char *data, size_t size, EqSettings *settings,
                               unsigned *remapped)
{
    char buffer[EQ_SETTINGS_TEXT_MAX], *line, *next;
    EqSettings parsed = eq_settings_defaults;
    unsigned seen = 0, migrated;
    if (!size || size >= sizeof(buffer) || memchr(data, '\0', size))
        return 0;

    if (size >= 3 && !memcmp(data, "\xef\xbb\xbf", 3)) {
        data += 3;
        size -= 3;
    }
    memcpy(buffer, data, size);
    buffer[size] = 0;
    for (line = buffer; *line; line = next) {
        char *value;
        unsigned i;
        next = line + strcspn(line, "\r\n");
        while (*next == '\r' || *next == '\n')
            *next++ = 0;
        line = trim(line);
        if (!*line || *line == '#')
            continue;
        value = strchr(line, '=');
        if (!value)
            return 0;
        *value++ = 0;
        line = trim(line);
        value = trim(value);
        for (i = 0; i < EQ_SETTING_COUNT; ++i) {
            int choice;
            if (strcmp(eq_setting_specs[i].file_key, line))
                continue;
            if (i == EQ_SETTING_CROSSFEED || i == EQ_SETTING_LEVELLER) {
                if (!strcmp(value, "0")) value = "off";
                if (!strcmp(value, "1")) value = "medium";
            }
            if (i == EQ_SETTING_GAIN) {
                if (!strcmp(value, "-4") || !strcmp(value, "-2")) value = "-3";
                if (!strcmp(value, "+2") || !strcmp(value, "+4")) value = "+3";
            }
            choice = eq_settings_choice((enum EqSettingId)i, value);
            if (i == EQ_SETTING_CPU && choice < 0)
                choice = EQ_CPU_600;
            if (choice < 0 || (seen & (1u << i)))
                return 0;
            parsed.value[i] = (unsigned)choice;
            seen |= 1u << i;
            break;
        }
    }
    if (!seen)
        return 0;
    migrated = eq_settings_sanitize(&parsed);
    if (remapped)
        *remapped = migrated;
    *settings = parsed;
    return 1;
}

int eq_settings_parse(const char *data, size_t size, EqSettings *settings)
{
    return eq_settings_parse_migrating(data, size, settings, NULL);
}

size_t eq_settings_format(const EqSettings *settings, char out[EQ_SETTINGS_TEXT_MAX])
{
    unsigned i;
    char *end = out;
    for (i = 0; i < EQ_SETTING_COUNT; ++i) {
        const EqSettingSpec *spec = &eq_setting_specs[i];
        const char *token = spec->choices[supported_choice((enum EqSettingId)i, settings->value[i])];
        size_t length = strlen(spec->file_key);
        memcpy(end, spec->file_key, length);
        end += length;
        *end++ = '=';
        length = strlen(token);
        memcpy(end, token, length);
        end += length;
        *end++ = '\r';
        *end++ = '\n';
    }
    *end = 0;
    return (size_t)(end - out);
}

unsigned eq_settings_pack(const EqSettings *settings)
{
    unsigned i, packed = 0;
    for (i = 0; i < EQ_SETTING_COUNT; ++i)
        packed |= settings->value[i] << (3 * i);
    return packed;
}

enum EqCpuChoice eq_settings_cpu(unsigned packed)
{
    unsigned choice = (packed >> (3 * EQ_SETTING_CPU)) & 7u;
    return choice < EQ_CPU_COUNT ? (enum EqCpuChoice)choice : EQ_CPU_600;
}

int eq_settings_second_core(unsigned packed)
{
    return (packed >> (3 * EQ_SETTING_SECOND_CORE)) & 1u;
}

void eq_settings_render(unsigned packed, EqConfig *config, enum EqOutputMode *gain_mode)
{
    static const unsigned presets[] = {
        EQ_OFF, EQ_SM4, EQ_HD599, EQ_LORIC, EQ_LORIC_GENTLE, EQ_SM4_CRIN, EQ_HD599_CRIN
    };
    static const unsigned strengths[] = {EQ_STRENGTH_OFF, EQ_STRENGTH_LOW,
                                          EQ_STRENGTH_MEDIUM, EQ_STRENGTH_HIGH};
    unsigned selected = supported_choice(EQ_SETTING_PRESET, (packed >> (3 * EQ_SETTING_PRESET)) & 7u);
    config->preset = EQ_OFF;
    config->crossfeed = config->leveller = EQ_STRENGTH_OFF;
    *gain_mode = EQ_OUTPUT_DRY;
    if (!(packed & 1) || !selected || selected >= COUNT(presets))
        return;
    config->preset = presets[selected];
    config->crossfeed = strengths[(packed >> (3 * EQ_SETTING_CROSSFEED)) & 3];
    config->leveller = strengths[(packed >> (3 * EQ_SETTING_LEVELLER)) & 3];
    *gain_mode = (enum EqOutputMode)supported_choice(EQ_SETTING_GAIN, (packed >> (3 * EQ_SETTING_GAIN)) & 7u);
}
