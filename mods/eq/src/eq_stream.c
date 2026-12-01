#include "eq_stream.h"

#include <string.h>

#define GAIN_ONE 32768u
#define FADE_FRAMES 1024u
#define GAIN_RELEASE_STEP 16u

static const EqConfig dry_config = {EQ_OFF, 0, 0};

int eq_config_enabled(EqConfig config)
{
    return config.preset != EQ_OFF || config.crossfeed || config.leveller;
}

static int same_config(EqConfig a, EqConfig b)
{
    return a.preset == b.preset && a.crossfeed == b.crossfeed && a.leveller == b.leveller;
}

void eq_stream_discontinuity(EqStream *stream)
{
    stream->rate = 0;
}

void eq_stream_fail(EqStream *stream)
{
    stream->failed = 1;
}

static void copy_dry(const eq_i16 *input, eq_i16 *output, size_t frames)
{
    if (input != output)
        memcpy(output, input, frames * 2 * sizeof(*input));
}

#if !defined(EQ_PROBE_029) || !defined(EQ_AVP_A32_DSP)
static unsigned magnitude(eq_i32 sample)
{
    return (unsigned)(sample < 0 ? -sample : sample);
}
#endif

static eq_i32 blend(eq_i32 dry, eq_i32 wet, unsigned mix)
{
    return dry + (eq_i32)(((eq_i64)(wet - dry) * mix + GAIN_ONE / 2) >> 15);
}

/* The peak and power arguments are already ordered at the call sites.
   Doubling a remainder fits in 64 bits even for a full 8 KiB block. */
static unsigned block_fraction(eq_u64 remainder, eq_u64 denominator, unsigned bits)
{
    unsigned quotient = 0;
    while (bits--) {
        unsigned bit;
        remainder <<= 1;
        bit = remainder >= denominator;
        if (bit) remainder -= denominator;
        quotient = (quotient << 1) | bit;
    }
    return quotient;
}

static unsigned level_bound(eq_u64 dry_power, eq_u64 wet_power,
                            unsigned dry_peak, unsigned wet_peak)
{
    unsigned gain = GAIN_ONE;
    if (wet_peak > dry_peak)
        gain = block_fraction(dry_peak, wet_peak, 15);
    if (wet_power > dry_power) {
        unsigned rms_gain = eq_integer_sqrt(block_fraction(dry_power, wet_power, 30));
        if (gain > rms_gain) gain = rms_gain;
    }
    return gain;
}

static void round_tile(eq_i32 *samples, size_t frames)
{
    size_t i;
    for (i = 0; i < 2 * frames; ++i)
        samples[i] = (samples[i] + (1 << 13)) >> 14;
}

#ifdef EQ_PROBE_029
typedef struct {
    eq_u64 dry_power, wet_power;
    unsigned dry_peak, wet_peak;
} EqBlockLevels;

#ifdef EQ_AVP_A32_DSP
typedef char EqBlockLevelsLayout[
    offsetof(EqBlockLevels, wet_power) == 8 && offsetof(EqBlockLevels, dry_peak) == 16
    && offsetof(EqBlockLevels, wet_peak) == 20 ? 1 : -1];
void eq_stream_levels_a32(const eq_i16 *dry, const eq_i32 *samples, eq_i32 *scratch,
                          unsigned count, EqBlockLevels *levels);
unsigned eq_stream_scale_a32(const eq_i32 *scratch, eq_i16 *output, size_t frames,
                             unsigned gain, unsigned limit);
#else
static void eq_stream_levels_a32(const eq_i16 *dry, const eq_i32 *samples, eq_i32 *scratch,
                                 unsigned count, EqBlockLevels *levels)
{
    unsigned i, unrounded = count >> 31;
    count &= 0x7fffffffu;
    for (i = 0; i < count; ++i) {
        eq_i32 sample = samples[i];
        unsigned dry_abs = magnitude(dry[i]), wet_abs;
        if (unrounded)
            sample = (sample + (1 << 13)) >> 14;
        wet_abs = magnitude(sample);
        if (dry_abs > levels->dry_peak) levels->dry_peak = dry_abs;
        if (wet_abs > levels->wet_peak) levels->wet_peak = wet_abs;
        levels->dry_power += (eq_i64)dry[i] * dry[i];
        levels->wet_power += (eq_i64)sample * sample;
        scratch[i] = sample;
    }
}
#endif
#endif

static void render_tile(EqDsp *dsp, const eq_i16 *input, eq_i32 *samples, size_t frames
#ifdef EQ_PROBE_PROFILE
                        , EqStreamTiming *timing
#endif
                        )
{
#ifdef EQ_PROBE_PROFILE
    unsigned start = timing ? eq_probe_timer_us() : 0;
#endif
    eq_dsp_biquads(dsp, input, samples, frames);
#ifdef EQ_PROBE_PROFILE
    if (timing) timing->biquads += eq_probe_timer_us() - start;
#endif
    if (dsp->config.crossfeed) {
#ifdef EQ_PROBE_PROFILE
        if (timing) start = eq_probe_timer_us();
#endif
        eq_dsp_crossfeed(dsp, samples, frames);
#ifdef EQ_PROBE_PROFILE
        if (timing) timing->crossfeed += eq_probe_timer_us() - start;
#endif
    }
    if (dsp->config.leveller) {
#ifdef EQ_PROBE_PROFILE
        if (timing) start = eq_probe_timer_us();
#endif
        eq_dsp_leveller(dsp, samples, frames);
#ifdef EQ_PROBE_PROFILE
        if (timing) timing->leveller += eq_probe_timer_us() - start;
#endif
    }
#ifndef EQ_PROBE_029
    round_tile(samples, frames);
#endif
}

static int process(EqStream *s, const eq_i16 *input, eq_i16 *output, size_t frames,
                   unsigned rate, EqConfig wanted, enum EqOutputMode mode
#ifdef EQ_PROBE_PROFILE
                   , EqStreamTiming *timing
#endif
                   )
{
#ifdef EQ_PROBE_029
    EqBlockLevels levels = {0, 0, 0, 0};
#else
    eq_u64 dry_power = 0, wet_power = 0;
    unsigned dry_peak = 0, wet_peak = 0;
#endif
    unsigned limit = GAIN_ONE, gain;
    int measure_levels;
    size_t i, offset, count;
    if (!frames) return 0;
    if (!input || !output || frames > EQ_BLOCK_FRAMES) {
        eq_stream_fail(s);
        return 0;
    }
    if (!s->failed && s->rate != rate) {
        if (eq_dsp_init(&s->paths[0], dry_config, rate)) {
            s->active = 0;
            s->transition = EQ_STEADY;
            s->output_gain = GAIN_ONE;
            eq_output_reset(&s->app_output, EQ_OUTPUT_DRY);
            s->rate = rate;
        } else {
            eq_stream_fail(s);
        }
    }
    if (!rate || wanted.preset >= EQ_PRESET_COUNT)
        eq_stream_fail(s);
    if (s->failed) {
        copy_dry(input, output, frames);
        return 0;
    }

    if (mode != EQ_OUTPUT_LEGACY) {
        if (!eq_config_enabled(wanted))
            mode = EQ_OUTPUT_DRY;
        if (mode == EQ_OUTPUT_DRY) {
            wanted = s->paths[s->active].config;
            if (s->transition == EQ_WARMING)
                s->transition = EQ_STEADY;
        }
    }

    if (s->transition == EQ_WARMING && !same_config(s->paths[1 - s->active].config, wanted))
        s->transition = EQ_STEADY;
    if (s->transition == EQ_STEADY && !same_config(s->paths[s->active].config, wanted)) {
        eq_dsp_init(&s->paths[1 - s->active], wanted, rate);
        s->warm_left = rate / 10; /* warm 40 Hz / Q 3.06 before its first audible sample */
        if (mode != EQ_OUTPUT_LEGACY && !eq_config_enabled(s->paths[s->active].config))
            s->warm_left = 2 * EQ_BLOCK_FRAMES;
        s->fade_pos = 0;
        s->transition = eq_config_enabled(wanted) ? EQ_WARMING : EQ_FADING;
    }
    if (s->transition == EQ_STEADY && !eq_config_enabled(s->paths[s->active].config)
        && (mode == EQ_OUTPUT_LEGACY ? s->output_gain == GAIN_ONE :
            mode == EQ_OUTPUT_DRY && eq_output_is_dry(&s->app_output))) {
        copy_dry(input, output, frames);
        return 0;
    }

    if (mode != EQ_OUTPUT_LEGACY && s->transition == EQ_WARMING
        && !eq_config_enabled(s->paths[s->active].config)) {
        size_t warm = frames < s->warm_left ? frames : s->warm_left;
        eq_output_prepare_wet(&s->app_output, mode);
        for (offset = 0; offset < warm; offset += count) {
            count = warm - offset;
            if (count > EQ_TILE_FRAMES) count = EQ_TILE_FRAMES;
            render_tile(&s->paths[1 - s->active], input + 2 * offset, s->transition_tile, count
#ifdef EQ_PROBE_PROFILE
                        , timing
#endif
                        );
        }
        copy_dry(input, output, warm);
        s->warm_left -= (unsigned)warm;
        if (!s->warm_left) {
            s->active = 1 - s->active;
            s->transition = EQ_STEADY;
        }
        if (warm == frames)
            return 1;
        input += 2 * warm;
        output += 2 * warm;
        frames -= warm;
    }

    measure_levels = mode == EQ_OUTPUT_LEGACY || eq_output_uses_auto(&s->app_output, mode);
    for (offset = 0; offset < frames; offset += count) {
        const eq_i16 *source = input + 2 * offset;
#ifdef EQ_PROBE_029
        eq_i32 *samples = measure_levels ? s->render_tile : s->scratch + 2 * offset;
        unsigned level_flags = 1u << 31; /* Default: Q14, round in level scan. */
#else
        eq_i32 *samples = s->scratch + 2 * offset;
#endif
        count = frames - offset;
        if (count > EQ_TILE_FRAMES) count = EQ_TILE_FRAMES;
        if (s->transition == EQ_WARMING && count > s->warm_left)
            count = s->warm_left;
        if (s->transition == EQ_FADING && count > FADE_FRAMES - s->fade_pos)
            count = FADE_FRAMES - s->fade_pos;
        render_tile(&s->paths[s->active], source, samples, count
#ifdef EQ_PROBE_PROFILE
                    , timing
#endif
                    );
        if (s->transition != EQ_STEADY) {
            eq_i32 *next = s->transition_tile;
            render_tile(&s->paths[1 - s->active], source, next, count
#ifdef EQ_PROBE_PROFILE
                        , timing
#endif
                        );
            if (s->transition == EQ_WARMING) {
                s->warm_left -= (unsigned)count;
                if (!s->warm_left) s->transition = EQ_FADING;
            } else {
#ifdef EQ_PROBE_029
                round_tile(samples, count);
                round_tile(next, count);
                level_flags = 0;
#endif
                for (i = 0; i < 2 * count; i += 2) {
                    unsigned mix = s->fade_pos++ * (GAIN_ONE / FADE_FRAMES);
                    samples[i] = blend(samples[i], next[i], mix);
                    samples[i + 1] = blend(samples[i + 1], next[i + 1], mix);
                }
                if (s->fade_pos == FADE_FRAMES) {
                    s->active = 1 - s->active;
                    s->transition = EQ_STEADY;
                }
            }
        }
#ifdef EQ_PROBE_029
        if (measure_levels) {
            eq_stream_levels_a32(source, samples, s->scratch + 2 * offset,
                                 (unsigned)(2 * count) | level_flags, &levels);
        } else {
            if (level_flags)
                round_tile(samples, count);
        }
#else
        for (i = 0; measure_levels && i < 2 * count; ++i) {
            unsigned dry = magnitude(source[i]), wet = magnitude(samples[i]);
            if (dry > dry_peak) dry_peak = dry;
            if (wet > wet_peak) wet_peak = wet;
            dry_power += (eq_i64)(eq_i32)dry * (eq_i32)dry;
            wet_power += (eq_i64)(eq_i32)wet * (eq_i32)wet;
        }
#endif
    }
    /* Cap the entire rendered block, including overlapping paths and tails.
       A downward cap can be immediate when required by the matching input.
       Recovery is a bounded sample ramp. Truncation preserves the bound. */
#ifdef EQ_PROBE_029
    if (measure_levels)
        limit = level_bound(levels.dry_power, levels.wet_power, levels.dry_peak, levels.wet_peak);
#else
    if (measure_levels)
        limit = level_bound(dry_power, wet_power, dry_peak, wet_peak);
#endif
    gain = s->output_gain < limit ? s->output_gain : limit;
    if (mode != EQ_OUTPUT_LEGACY) {
#if defined(EQ_PROBE_029) && defined(EQ_AVP_A32_DSP)
        if (mode == EQ_OUTPUT_AUTO && s->app_output.auto_mix.current == (GAIN_ONE << 8)
            && !s->app_output.auto_mix.left && s->app_output.wet_mix.current == (GAIN_ONE << 8)
            && !s->app_output.wet_mix.left) {
            s->output_gain = eq_stream_scale_a32(s->scratch, output, frames, gain, limit);
            return 1;
        }
#endif
        s->output_gain = eq_output_apply(&s->app_output, mode, input, s->scratch, output,
                                         frames, gain, limit);
        if (mode == EQ_OUTPUT_DRY && eq_output_is_dry(&s->app_output)) {
            eq_dsp_init(&s->paths[s->active], dry_config, rate);
            s->transition = EQ_STEADY;
            s->output_gain = GAIN_ONE;
        }
        return 1;
    }
#if defined(EQ_PROBE_029) && defined(EQ_AVP_A32_DSP)
    gain = eq_stream_scale_a32(s->scratch, output, frames, gain, limit);
#else
    for (i = 0; i < frames * 2; i += 2) {
        unsigned ch;
        for (ch = 0; ch < 2; ++ch) {
            eq_i32 sample = s->scratch[i + ch];
            unsigned scaled = (magnitude(sample) * gain) >> 15;
            eq_i32 signed_sample = sample < 0 ? -(eq_i32)scaled : (eq_i32)scaled;
            /* Positive full scale is one count smaller than negative full scale. */
            output[i + ch] = (eq_i16)(signed_sample > 32767 ? 32767 : signed_sample);
        }
        gain += GAIN_RELEASE_STEP;
        if (gain > limit) gain = limit;
    }
#endif
    s->output_gain = gain;
    /* A fade or gain recovery can end inside this block. The adapter still
       needs to publish the rendered prefix even when the endpoint is dry. */
    return 1;
}

int eq_stream_process(EqStream *s, const eq_i16 *input, eq_i16 *output,
                      size_t frames, unsigned rate, EqConfig wanted)
{
    return process(s, input, output, frames, rate, wanted, EQ_OUTPUT_LEGACY
#ifdef EQ_PROBE_PROFILE
                   , NULL
#endif
                   );
}

int eq_stream_process_live(EqStream *s, const eq_i16 *input, eq_i16 *output,
                           size_t frames, unsigned rate, EqConfig wanted, enum EqOutputMode mode)
{
    return process(s, input, output, frames, rate, wanted, mode
#ifdef EQ_PROBE_PROFILE
                   , NULL
#endif
                   );
}

#ifdef EQ_PROBE_PROFILE
int eq_stream_process_timed(EqStream *s, const eq_i16 *input, eq_i16 *output,
                            size_t frames, unsigned rate, EqConfig wanted, EqStreamTiming *timing)
{
    return process(s, input, output, frames, rate, wanted, EQ_OUTPUT_LEGACY, timing);
}
#endif
