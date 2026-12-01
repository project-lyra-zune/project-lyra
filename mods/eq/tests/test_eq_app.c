#include "eq_live.h"
#include "eq_settings.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void settings(void)
{
    static const char legacy[] = "preset=599\r\neq=1\r\ncrossfeed=0\r\nleveller=1\r\n";
    static const char update[] =
        "# headphone profile\n preset = loric10 \neq=1\ngain=+6\nleveller=high\ncrossfeed=low\n";
    static const char duplicate[] = "gain=0\ngain=auto";
    static const char bom[] = "\xef\xbb\xbf" "eq=0\ngain=+4\n";
    static const char invalid[] = "preset=sm4\ngain=+7\n";
    static const struct { const char *text; unsigned preset; enum EqCpuChoice cpu; } new_profiles[] = {
        {"preset=loric-gentle\ncpu=600\n", EQ_LORIC_GENTLE, EQ_CPU_600},
        {"preset=sm4-crin\ncpu=500\n", EQ_SM4_CRIN, EQ_CPU_500},
        {"preset=hd599-crin\ncpu=400\n", EQ_HD599_CRIN, EQ_CPU_400}
    };
    static const char invalid_cpu[] = "cpu=bogus\nsecond_core=0\n";
    static const char draft[] = "preset=sm4\npower_saver=1\n";
    static const struct {
        const char *text, *preset_line, *gain_line;
        unsigned preset;
        enum EqOutputMode gain;
    } stale_profiles[] = {
        {"preset=loric\n", "preset=sm4\r\n", "gain=0\r\n", 1, EQ_OUTPUT_0},
        {"gain=auto\n", "preset=sm4\r\n", "gain=0\r\n", 1, EQ_OUTPUT_0},
        {"gain=-6\n", "preset=sm4\r\n", "gain=0\r\n", 1, EQ_OUTPUT_0},
        {"gain=+6\n", "preset=sm4\r\n", "gain=0\r\n", 1, EQ_OUTPUT_0},
        {"preset=loric\ngain=+3\n", "preset=sm4\r\n", "gain=+3\r\n", 1, EQ_OUTPUT_PLUS_3},
        {"preset=hd599\ngain=-6\n", "preset=hd599\r\n", "gain=0\r\n", 2, EQ_OUTPUT_0}
    };
    char serialized[EQ_SETTINGS_TEXT_MAX];
    EqSettings preferences, roundtrip;
    EqConfig config;
    enum EqOutputMode mode;
    size_t length;
    unsigned i, j;

    assert(eq_settings_cpu(eq_settings_pack(&eq_settings_defaults)) == EQ_CPU_600);
    assert(eq_settings_second_core(eq_settings_pack(&eq_settings_defaults)));
    eq_settings_render(eq_settings_pack(&eq_settings_defaults), &config, &mode);
    assert(config.preset == EQ_SM4 && mode == EQ_OUTPUT_0);
    assert(config.crossfeed == EQ_STRENGTH_MEDIUM && config.leveller == EQ_STRENGTH_MEDIUM);
    assert(eq_settings_parse(legacy, sizeof(legacy) - 1, &preferences));
    assert(preferences.value[EQ_SETTING_CPU] == EQ_CPU_600);
    assert(preferences.value[EQ_SETTING_SECOND_CORE] == 1);
    eq_settings_render(eq_settings_pack(&preferences), &config, &mode);
    assert(config.preset == EQ_HD599 && config.crossfeed == EQ_STRENGTH_OFF);
    assert(config.leveller == EQ_STRENGTH_MEDIUM);
    assert(eq_settings_parse(update, sizeof(update) - 1, &preferences));
    eq_settings_render(eq_settings_pack(&preferences), &config, &mode);
    assert(config.preset == EQ_LORIC_GENTLE && config.crossfeed == EQ_STRENGTH_LOW);
    assert(config.leveller == EQ_STRENGTH_HIGH && mode == EQ_OUTPUT_0);
    assert(eq_settings_parse(bom, sizeof(bom) - 1, &roundtrip));
    assert(!roundtrip.value[EQ_SETTING_MASTER] && roundtrip.value[EQ_SETTING_GAIN] == EQ_OUTPUT_PLUS_3);
    memset(serialized, ' ', 512);
    memcpy(serialized, bom, sizeof(bom) - 1);
    serialized[sizeof(bom) - 1] = '#';
    assert(eq_settings_parse(serialized, 512, &roundtrip));
    assert(!eq_settings_parse(duplicate, sizeof(duplicate) - 1, &preferences));
    assert(!eq_settings_parse(invalid, sizeof(invalid) - 1, &preferences));
    assert(!eq_settings_parse("", 0, &preferences));
    assert(!eq_settings_parse("eq=1\0\ngain=0", 12, &preferences));

    for (i = 0; i < sizeof(new_profiles) / sizeof(new_profiles[0]); ++i) {
        const char *profile = new_profiles[i].text;
        assert(eq_settings_parse(profile, strlen(profile), &preferences));
        assert(eq_settings_cpu(eq_settings_pack(&preferences)) == new_profiles[i].cpu);
        eq_settings_render(eq_settings_pack(&preferences), &config, &mode);
        assert(config.preset == new_profiles[i].preset);
    }
    assert(eq_settings_parse(invalid_cpu, sizeof(invalid_cpu) - 1, &preferences));
    assert(preferences.value[EQ_SETTING_CPU] == EQ_CPU_600 && !preferences.value[EQ_SETTING_SECOND_CORE]);
    assert(eq_settings_parse(draft, sizeof(draft) - 1, &preferences));
    assert(preferences.value[EQ_SETTING_CPU] == EQ_CPU_600 && preferences.value[EQ_SETTING_SECOND_CORE]);

    for (i = 0; i < sizeof(stale_profiles) / sizeof(stale_profiles[0]); ++i) {
        const char *profile = stale_profiles[i].text;
        assert(eq_settings_parse(profile, strlen(profile), &preferences));
        assert(preferences.value[EQ_SETTING_PRESET] == stale_profiles[i].preset);
        assert(preferences.value[EQ_SETTING_GAIN] == (unsigned)stale_profiles[i].gain);
        eq_settings_format(&preferences, serialized);
        assert(strstr(serialized, stale_profiles[i].preset_line));
        assert(strstr(serialized, stale_profiles[i].gain_line));
    }

    for (i = 0; i < EQ_CPU_COUNT; ++i) {
        for (j = 0; j < 2; ++j) {
            preferences = eq_settings_defaults;
            preferences.value[EQ_SETTING_CPU] = i;
            preferences.value[EQ_SETTING_SECOND_CORE] = j;
            length = eq_settings_format(&preferences, serialized);
            assert(eq_settings_parse(serialized, length, &roundtrip));
            assert(eq_settings_cpu(eq_settings_pack(&roundtrip)) == (enum EqCpuChoice)i);
            assert(!strstr(serialized, "power_saver="));
            assert(eq_settings_second_core(eq_settings_pack(&roundtrip)) == (int)j);
        }
    }
    for (i = 0; i < EQ_SETTING_COUNT; ++i) {
        preferences = eq_settings_defaults;
        for (j = 0; j < eq_setting_specs[i].count; ++j) {
            EqSettings expected;
            preferences.value[i] = j;
            expected = preferences;
            if (i == EQ_SETTING_PRESET && j == 3)
                expected.value[i] = 1;
            if (i == EQ_SETTING_GAIN &&
                (j == EQ_OUTPUT_AUTO || j == EQ_OUTPUT_MINUS_6 || j == EQ_OUTPUT_PLUS_6))
                expected.value[i] = EQ_OUTPUT_0;
            length = eq_settings_format(&preferences, serialized);
            assert(length < EQ_SETTINGS_TEXT_MAX && strlen(serialized) == length);
            assert(eq_settings_parse(serialized, length, &roundtrip));
            assert(eq_settings_pack(&roundtrip) == eq_settings_pack(&expected));
        }
    }
    preferences = eq_settings_defaults;
    preferences.value[EQ_SETTING_PRESET] = 3;
    preferences.value[EQ_SETTING_GAIN] = EQ_OUTPUT_PLUS_3;
    eq_settings_render(eq_settings_pack(&preferences), &config, &mode);
    assert(config.preset == EQ_SM4 && mode == EQ_OUTPUT_PLUS_3);
    for (i = EQ_OUTPUT_AUTO; i <= EQ_OUTPUT_PLUS_6; ++i) {
        preferences.value[EQ_SETTING_GAIN] = i;
        eq_settings_render(eq_settings_pack(&preferences), &config, &mode);
        assert(config.preset == EQ_SM4);
        assert(mode == (i == EQ_OUTPUT_MINUS_3 || i == EQ_OUTPUT_PLUS_3 ? i : EQ_OUTPUT_0));
    }
    preferences.value[EQ_SETTING_MASTER] = 0;
    eq_settings_render(eq_settings_pack(&preferences), &config, &mode);
    assert(!eq_config_enabled(config) && mode == EQ_OUTPUT_DRY);
    preferences.value[EQ_SETTING_MASTER] = 1;
    preferences.value[EQ_SETTING_PRESET] = 0;
    eq_settings_render(eq_settings_pack(&preferences), &config, &mode);
    assert(!eq_config_enabled(config) && mode == EQ_OUTPUT_DRY);
}

static eq_i32 rendered[2 * 2048];
static eq_i16 input[2 * 2048], output[2 * 2048];

static void output_stage(void)
{
    unsigned i, last = 0;
    EqOutput state;

    for (i = 0; i <= 131000; ++i) {
        unsigned peak = eq_output_soft_peak(i);
        assert(peak >= last && peak <= EQ_LEVEL_PEAK && peak <= i);
        assert(i > 24000 || peak == i);
        assert(peak - last <= 1);
        last = peak;
    }
    for (i = 0; i < 2048; ++i) {
        input[2 * i] = 6000;
        input[2 * i + 1] = -6000;
        rendered[2 * i] = 6000;
        rendered[2 * i + 1] = -6000;
    }
    eq_output_reset(&state, EQ_OUTPUT_0);
    eq_output_apply(&state, EQ_OUTPUT_PLUS_6, input, rendered, output, 128, EQ_OUTPUT_ONE, EQ_OUTPUT_ONE);
    assert(output[0] == 6000);
    eq_output_apply(&state, EQ_OUTPUT_PLUS_6, input, rendered, output + 256, 1920,
                    EQ_OUTPUT_ONE, EQ_OUTPUT_ONE);
    for (i = 2; i <= 2 * EQ_PARAMETER_FADE_FRAMES; i += 2) {
        assert(output[i] >= output[i - 2] && output[i] - output[i - 2] <= 10);
        assert(output[i] == -output[i + 1]);
    }
    assert(output[2 * EQ_PARAMETER_FADE_FRAMES] == 11971);

    for (i = 0; i < 2048; ++i) {
        input[2 * i] = 32767;
        input[2 * i + 1] = -32768;
        rendered[2 * i] = 65536;
        rendered[2 * i + 1] = -65536;
    }
    eq_output_apply(&state, EQ_OUTPUT_PLUS_6, input, rendered, output, 2048,
                    EQ_OUTPUT_ONE, EQ_OUTPUT_ONE);
    for (i = 0; i < 2048; ++i) {
        assert(output[2 * i] == EQ_LEVEL_PEAK);
        assert(output[2 * i + 1] == -EQ_LEVEL_PEAK);
    }
    eq_output_apply(&state, EQ_OUTPUT_DRY, input, rendered, output, 2048, EQ_OUTPUT_ONE, EQ_OUTPUT_ONE);
    assert(output[0] == EQ_LEVEL_PEAK);
    assert(output[1] == -EQ_LEVEL_PEAK);
    for (i = 2 * EQ_PARAMETER_FADE_FRAMES; i < 4096; ++i)
        assert(output[i] == input[i]);
    assert(eq_output_is_dry(&state));

    eq_output_reset(&state, EQ_OUTPUT_PLUS_6);
    rendered[0] = 40000;
    rendered[1] = -20000;
    eq_output_apply(&state, EQ_OUTPUT_PLUS_6, input, rendered, output, 1,
                    EQ_OUTPUT_ONE, EQ_OUTPUT_ONE);
    assert(output[0] == EQ_LEVEL_PEAK);
    assert(output[1] == -EQ_LEVEL_PEAK / 2);

    /* Switching between manual boost and Auto starts at the prior value,
       then captures the stock-bound path even when calls split the ramp. */
    for (i = 0; i < 4096; ++i) {
        input[i] = 6000;
        rendered[i] = 12000;
    }
    eq_output_reset(&state, EQ_OUTPUT_PLUS_6);
    eq_output_apply(&state, EQ_OUTPUT_AUTO, input, rendered, output, 200, EQ_OUTPUT_ONE / 2,
                    EQ_OUTPUT_ONE / 2);
    assert(output[0] == 23943);
    eq_output_apply(&state, EQ_OUTPUT_AUTO, input, rendered, output + 400, 1848, EQ_OUTPUT_ONE / 2,
                    EQ_OUTPUT_ONE / 2);
    for (i = 2; i <= 2 * EQ_PARAMETER_FADE_FRAMES; i += 2)
        assert(output[i] <= output[i - 2] && output[i - 2] - output[i] <= 40);
    assert(output[2 * EQ_PARAMETER_FADE_FRAMES] == 6000);
}

static EqDsp dsp;
static EqStream stream, legacy;
static eq_i16 reference[2 * 2048];
static eq_i32 filtered[2 * 2048];

static void strengths(unsigned rate)
{
    static const unsigned order[] = {EQ_STRENGTH_LOW, EQ_STRENGTH_MEDIUM, EQ_STRENGTH_HIGH};
    const EqConfig old_medium = {EQ_SM4, 1, 1};
    EqConfig config = {EQ_OFF, EQ_STRENGTH_OFF, EQ_STRENGTH_OFF};
    eq_i32 previous_crossfeed = 0, previous_gain = EQ_COEFF_ONE;
    unsigned i, j;

    for (i = 0; i < 3; ++i) {
        config.crossfeed = order[i];
        assert(eq_dsp_init(&dsp, config, rate));
        for (j = 0; j < 2048; ++j) {
            filtered[2 * j] = 1000 << 14;
            filtered[2 * j + 1] = 0;
        }
        eq_dsp_crossfeed(&dsp, filtered, 2048);
        assert(filtered[4095] > previous_crossfeed);
        previous_crossfeed = filtered[4095];
    }
    config.crossfeed = EQ_STRENGTH_OFF;
    for (i = 0; i < 3; ++i) {
        config.leveller = order[i];
        assert(eq_dsp_init(&dsp, config, rate));
        for (j = 0; j < 32; ++j) {
            unsigned k;
            for (k = 0; k < 4096; ++k)
                filtered[k] = 16000 << 14;
            eq_dsp_leveller(&dsp, filtered, 2048);
        }
        assert(dsp.gain < previous_gain);
        previous_gain = dsp.gain;
    }

    config.preset = EQ_SM4;
    config.crossfeed = config.leveller = EQ_STRENGTH_MEDIUM;
    memset(&stream, 0, sizeof(stream));
    memset(&legacy, 0, sizeof(legacy));
    for (i = 0; i < 12; ++i) {
        for (j = 0; j < 4096; ++j)
            input[j] = (eq_i16)(((i * 503 + j * 67) % 49000u) - 24500);
        eq_stream_process_live(&stream, input, output, 2048, rate, config, EQ_OUTPUT_AUTO);
        eq_stream_process(&legacy, input, reference, 2048, rate, old_medium);
        if (i >= 4)
            assert(!memcmp(output, reference, sizeof(output)));
    }
}

static void transitions(unsigned rate)
{
    EqConfig sm4 = {EQ_SM4, EQ_STRENGTH_MEDIUM, EQ_STRENGTH_MEDIUM};
    EqConfig hd599 = {EQ_HD599, EQ_STRENGTH_HIGH, EQ_STRENGTH_LOW};
    EqConfig off = {EQ_OFF, EQ_STRENGTH_OFF, EQ_STRENGTH_OFF};
    unsigned i;
    eq_i16 previous = 0;

    memset(&stream, 0, sizeof(stream));
    for (i = 0; i < 4096; ++i)
        input[i] = 5000;

    for (i = 0; i < 18; ++i) {
        EqConfig config = i < 6 ? sm4 : i < 14 ? hd599 : off;
        enum EqOutputMode mode = i < 6 ? EQ_OUTPUT_0 :
            i < 10 ? EQ_OUTPUT_PLUS_6 : i < 14 ? EQ_OUTPUT_MINUS_6 : EQ_OUTPUT_DRY;
        unsigned j;
        eq_stream_process_live(&stream, input, output, 2048, rate, config, mode);
        for (j = 0; j < 4096; j += 2) {
            int jump = (int)output[j] - previous;
            assert(i == 0 || (jump >= -60 && jump <= 60));
            previous = output[j];
        }
    }
    assert(!memcmp(input, output, sizeof(input)));
    assert(eq_output_is_dry(&stream.app_output));
    assert(stream.transition == EQ_STEADY);
    assert(stream.paths[stream.active].config.preset == EQ_OFF);
}

static void dry_warmup(unsigned rate, enum EqOutputMode mode)
{
    const EqConfig hd599 = {EQ_HD599, EQ_STRENGTH_MEDIUM, EQ_STRENGTH_MEDIUM};
    const unsigned amplitude = 30000;
    unsigned i;

    memset(&stream, 0, sizeof(stream));
    for (i = 0; i < EQ_BLOCK_SAMPLES; i += 2) {
        input[i] = (eq_i16)amplitude;
        input[i + 1] = -(eq_i16)amplitude;
    }

    /* Split the first block so another call crosses the exact warm boundary. */
    assert(eq_stream_process_live(&stream, input, output, 123, rate, hd599, mode));
    assert(!memcmp(input, output, 123 * 2 * sizeof(*input)));
    assert(stream.transition == EQ_WARMING && eq_output_is_dry(&stream.app_output));
    assert(eq_stream_process_live(&stream, input, output, EQ_BLOCK_FRAMES, rate, hd599, mode));
    assert(!memcmp(input, output, sizeof(input)));
    assert(stream.transition == EQ_WARMING && eq_output_is_dry(&stream.app_output));

    memcpy(output, input, sizeof(input)); /* Exercise in-place warm-end slicing. */
    assert(eq_stream_process_live(&stream, output, output, EQ_BLOCK_FRAMES, rate, hd599, mode));
    assert(!memcmp(input, output, (EQ_BLOCK_FRAMES - 123 + 1) * 2 * sizeof(*input)));
    assert(stream.transition == EQ_STEADY && stream.paths[stream.active].config.preset == EQ_HD599);
    assert(!eq_output_is_dry(&stream.app_output) && stream.app_output.wet_mix.left > 0);
    assert(output[EQ_BLOCK_SAMPLES - 2] < input[EQ_BLOCK_SAMPLES - 2]);
}

static void dry_bypass(unsigned rate, eq_i16 amplitude)
{
    const EqConfig hd599 = {EQ_HD599, EQ_STRENGTH_OFF, EQ_STRENGTH_OFF};
    const EqConfig off = {EQ_OFF, EQ_STRENGTH_OFF, EQ_STRENGTH_OFF};
    unsigned block, i;
    int previous;

    memset(&stream, 0, sizeof(stream));
    for (i = 0; i < EQ_BLOCK_SAMPLES; i += 2) {
        input[i] = amplitude;
        input[i + 1] = -amplitude;
    }
    for (block = 0; block < 24; ++block)
        assert(eq_stream_process_live(&stream, input, output, EQ_BLOCK_FRAMES, rate,
                                      hd599, EQ_OUTPUT_PLUS_6));
    previous = output[EQ_BLOCK_SAMPLES - 2];
    assert(abs(previous - amplitude) > 32);
    assert(eq_stream_process_live(&stream, input, output, EQ_PARAMETER_FADE_FRAMES / 2,
                                  rate, off, EQ_OUTPUT_DRY));
    assert(stream.transition == EQ_STEADY && stream.paths[stream.active].config.preset == EQ_HD599);
    assert(eq_stream_process_live(&stream, input, output + EQ_PARAMETER_FADE_FRAMES,
                                  EQ_BLOCK_FRAMES - EQ_PARAMETER_FADE_FRAMES / 2,
                                  rate, off, EQ_OUTPUT_DRY));
    assert(abs(output[0] - previous) <= 2);
    for (i = 2; i <= 2 * EQ_PARAMETER_FADE_FRAMES; i += 2) {
        int want = previous + (amplitude - previous) * (int)(i / 2) / EQ_PARAMETER_FADE_FRAMES;
        assert(abs(output[i] - want) <= 2);
        assert(previous < amplitude ? output[i] >= output[i - 2] : output[i] <= output[i - 2]);
    }
    assert(!memcmp(input + 2 * EQ_PARAMETER_FADE_FRAMES, output + 2 * EQ_PARAMETER_FADE_FRAMES,
                   (EQ_BLOCK_FRAMES - EQ_PARAMETER_FADE_FRAMES) * 2 * sizeof(*input)));
    assert(eq_output_is_dry(&stream.app_output) && stream.paths[stream.active].config.preset == EQ_OFF);
}

static void fault_latches_dry(unsigned rate)
{
    const EqConfig invalid = {EQ_PRESET_COUNT, 0, 0};
    unsigned preset, i;
    for (i = 0; i < EQ_BLOCK_SAMPLES; ++i)
        input[i] = (eq_i16)(30000 - (int)i * 11);
    for (preset = EQ_OFF; preset < EQ_PRESET_COUNT; ++preset) {
        EqConfig config = {preset, EQ_STRENGTH_MEDIUM, EQ_STRENGTH_MEDIUM};
        memset(&stream, 0, sizeof(stream));
        for (i = 0; i < 4; ++i)
            assert(eq_stream_process_live(&stream, input, output, EQ_BLOCK_FRAMES,
                                          rate, config, EQ_OUTPUT_0));
        assert(stream.transition == EQ_STEADY && stream.paths[stream.active].config.preset == preset);
        assert(!eq_stream_process_live(&stream, input, output, EQ_BLOCK_FRAMES,
                                       rate, invalid, EQ_OUTPUT_0));
        assert(stream.failed && !memcmp(input, output, sizeof(input)));
        eq_stream_discontinuity(&stream);
        assert(!eq_stream_process_live(&stream, input, output, EQ_BLOCK_FRAMES,
                                       rate, config, EQ_OUTPUT_0));
        assert(stream.failed && !memcmp(input, output, sizeof(input)));
    }
}

int main(void)
{
    /* EqLiveLayout asserts the same constraints when compiling the CE and AVP. */
    assert(offsetof(EqLivePage, dry_pcm) == 128);
    assert(sizeof(EqLivePage) <= EQ_LIVE_MAP_BYTES);
    settings();
    output_stage();
    strengths(44100);
    strengths(48000);
    transitions(44100);
    transitions(48000);
    dry_warmup(44100, EQ_OUTPUT_PLUS_6);
    dry_warmup(48000, EQ_OUTPUT_PLUS_6);
    dry_warmup(44100, EQ_OUTPUT_0);
    dry_warmup(48000, EQ_OUTPUT_0);
    dry_bypass(44100, 12000);
    dry_bypass(48000, 12000);
    dry_bypass(44100, 30000);
    dry_bypass(48000, 30000);
    fault_latches_dry(44100);
    fault_latches_dry(48000);
    puts("App settings, gain ramps, soft limiter, strengths, fault latch and mailbox layout passed");
    return 0;
}
