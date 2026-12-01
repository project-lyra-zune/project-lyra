#ifndef EQ_SETTINGS_H
#define EQ_SETTINGS_H

#include "eq_stream.h"

enum EqSettingId {
    EQ_SETTING_MASTER, EQ_SETTING_PRESET, EQ_SETTING_GAIN,
    EQ_SETTING_LEVELLER, EQ_SETTING_CROSSFEED, EQ_SETTING_CPU,
    EQ_SETTING_SECOND_CORE, EQ_SETTING_COUNT
};
enum EqCpuChoice { EQ_CPU_600, EQ_CPU_500, EQ_CPU_400, EQ_CPU_COUNT };
enum { EQ_SETTINGS_TEXT_MAX = 1024 };

typedef struct {
    const char *file_key;
    const char *const *choices;
    unsigned count;
} EqSettingSpec;

typedef struct {
    unsigned value[EQ_SETTING_COUNT];
} EqSettings;

extern const EqSettingSpec eq_setting_specs[EQ_SETTING_COUNT];
extern const EqSettings eq_settings_defaults;

int eq_settings_choice(enum EqSettingId id, const char *token);
/* Returns a bit for each withdrawn setting remapped to its fallback. */
unsigned eq_settings_sanitize(EqSettings *settings);
int eq_settings_parse(const char *data, size_t size, EqSettings *settings);
/* On success, optionally report the mask of remapped settings. */
int eq_settings_parse_migrating(const char *data, size_t size, EqSettings *settings,
                               unsigned *remapped);
size_t eq_settings_format(const EqSettings *settings, char out[EQ_SETTINGS_TEXT_MAX]);
unsigned eq_settings_pack(const EqSettings *settings);
enum EqCpuChoice eq_settings_cpu(unsigned packed);
int eq_settings_second_core(unsigned packed);
void eq_settings_render(unsigned packed, EqConfig *config, enum EqOutputMode *gain);

#endif
