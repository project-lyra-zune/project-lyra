#include "eq_output.h"

#define GAIN_RELEASE_STEP 16u
#define LIMITER_KNEE 24000u

static unsigned manual_gain(enum EqOutputMode mode)
{
    static const unsigned gains[] = {32768, 16423, 23198, 32768, 46286, 65381};
    return mode <= EQ_OUTPUT_PLUS_6 ? gains[mode] : EQ_OUTPUT_ONE;
}

static void init_ramp(EqOutputRamp *ramp, unsigned value)
{
    ramp->current = ramp->target = (eq_i32)(value << 8);
    ramp->step = 0;
    ramp->left = 0;
}

static void retarget(EqOutputRamp *ramp, unsigned value)
{
    eq_i32 target = (eq_i32)(value << 8);
    if (target == ramp->target)
        return;
    ramp->target = target;
    ramp->step = (target - ramp->current) / EQ_PARAMETER_FADE_FRAMES;
    ramp->left = EQ_PARAMETER_FADE_FRAMES;
}

static __inline unsigned advance(EqOutputRamp *ramp)
{
    unsigned value = (unsigned)ramp->current >> 8;
    if (ramp->left)
        ramp->current = --ramp->left ? ramp->current + ramp->step : ramp->target;
    return value;
}

void eq_output_prepare_wet(EqOutput *state, enum EqOutputMode mode)
{
    init_ramp(&state->manual_gain, manual_gain(mode));
    init_ramp(&state->auto_mix, mode == EQ_OUTPUT_AUTO ? EQ_OUTPUT_ONE : 0);
}

void eq_output_reset(EqOutput *state, enum EqOutputMode mode)
{
    eq_output_prepare_wet(state, mode);
    init_ramp(&state->wet_mix, mode == EQ_OUTPUT_DRY ? 0 : EQ_OUTPUT_ONE);
}

int eq_output_uses_auto(const EqOutput *state, enum EqOutputMode mode)
{
    return mode == EQ_OUTPUT_AUTO || state->auto_mix.current;
}

int eq_output_is_dry(const EqOutput *state)
{
    return state->wet_mix.current == 0 && state->wet_mix.target == 0;
}

/* Unity below the knee, quadratic compression to a zero-slope ceiling.
   Keep roughly 1 dB of PCM sample-peak headroom. */
unsigned eq_output_soft_peak(unsigned peak)
{
    const unsigned span = EQ_LEVEL_PEAK - LIMITER_KNEE;
    unsigned over;
    if (peak <= LIMITER_KNEE)
        return peak;
    over = peak - LIMITER_KNEE;
    if (over >= 2 * span)
        return EQ_LEVEL_PEAK;
    return LIMITER_KNEE + over - (over * over + 2 * span) / (4 * span);
}

static __inline eq_i32 mix(eq_i32 from, eq_i32 to, unsigned fraction)
{
    /* Both operands are signed PCM16; the product with Q15 fits in 32 bits. */
    return from + (((to - from) * (eq_i32)fraction + EQ_OUTPUT_ONE / 2) >> 15);
}

static __inline unsigned scaled_magnitude(eq_i32 sample, unsigned gain)
{
    unsigned magnitude = (unsigned)(sample < 0 ? -sample : sample);
    return (magnitude * gain) >> 15;
}

static __inline void manual_stereo(const eq_i32 *samples, unsigned gain, eq_i32 result[2])
{
    unsigned left = scaled_magnitude(samples[0], gain);
    unsigned right = scaled_magnitude(samples[1], gain);
    unsigned peak = left > right ? left : right;
    if (peak > LIMITER_KNEE) {
        unsigned limited = eq_output_soft_peak(peak);
        /* The larger channel defines the same attenuation for both ears. */
        if (left >= right) {
            right = (right * limited) / peak;
            left = limited;
        } else {
            left = (left * limited) / peak;
            right = limited;
        }
    }
    result[0] = samples[0] < 0 ? -(eq_i32)left : (eq_i32)left;
    result[1] = samples[1] < 0 ? -(eq_i32)right : (eq_i32)right;
}

static __inline eq_i32 auto_sample(eq_i32 sample, unsigned gain)
{
    unsigned magnitude = scaled_magnitude(sample, gain);
    if (sample < 0)
        return -(eq_i32)magnitude;
    return magnitude < 32768 ? (eq_i32)magnitude : 32767;
}

unsigned eq_output_apply(EqOutput *state, enum EqOutputMode mode,
                         const eq_i16 *input, const eq_i32 *rendered, eq_i16 *output,
                         size_t frames, unsigned auto_gain, unsigned auto_limit)
{
    size_t i;
    /* In a fade to bypass keep the current processing mode while wet_mix
       transfers the processed signal back to the exact dry input. */
    if (mode != EQ_OUTPUT_DRY) {
        retarget(&state->manual_gain, manual_gain(mode));
        retarget(&state->auto_mix, mode == EQ_OUTPUT_AUTO ? EQ_OUTPUT_ONE : 0);
    }
    retarget(&state->wet_mix, mode == EQ_OUTPUT_DRY ? 0 : EQ_OUTPUT_ONE);
    if (!state->wet_mix.left && !state->auto_mix.current && !state->auto_mix.left
        && !state->manual_gain.left && state->wet_mix.current) {
        unsigned gain = (unsigned)state->manual_gain.current >> 8;
        for (i = 0; i < 2 * frames; i += 2) {
            eq_i32 result[2];
            manual_stereo(rendered + i, gain, result);
            output[i] = (eq_i16)result[0];
            output[i + 1] = (eq_i16)result[1];
        }
        return EQ_OUTPUT_ONE;
    }

    for (i = 0; i < 2 * frames; i += 2) {
        unsigned gain = advance(&state->manual_gain);
        unsigned match = advance(&state->auto_mix);
        unsigned wet = advance(&state->wet_mix);
        unsigned channel;
        eq_i32 result[2] = {0, 0};
        if (wet && match != EQ_OUTPUT_ONE)
            manual_stereo(rendered + i, gain, result);
        for (channel = 0; channel < 2; ++channel) {
            size_t index = i + channel;
            if (wet && match)
                result[channel] = mix(result[channel], auto_sample(rendered[index], auto_gain), match);
            output[index] = (eq_i16)mix(input[index], result[channel], wet);
        }
        auto_gain += GAIN_RELEASE_STEP;
        if (auto_gain > auto_limit)
            auto_gain = auto_limit;
    }
    return auto_gain;
}
