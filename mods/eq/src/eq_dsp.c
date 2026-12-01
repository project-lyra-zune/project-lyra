#include "eq_dsp.h"

#include <string.h>

#define COEFF_BITS 29
#define SAMPLE_BITS 14
#define SAMPLE_ONE (1 << SAMPLE_BITS)
#define INTERNAL_LIMIT (1 << 30)
#define LEVEL_INTERVAL 64
#ifdef EQ_AVP_A32_DSP
#define FRAME_INLINE __forceinline
#else
#define FRAME_INLINE __inline
#endif

#include "eq_coefficients.inc"

const EqRateCoefficients *eq_dsp_coefficients(unsigned rate)
{
    unsigned i;
    for (i = 0; i < sizeof(rate_coefficients) / sizeof(rate_coefficients[0]); ++i)
        if (rate_coefficients[i].rate == rate)
            return &rate_coefficients[i];
    return NULL;
}

int eq_dsp_init(EqDsp *dsp, EqConfig config, unsigned rate)
{
    const EqRateCoefficients *coefficients = eq_dsp_coefficients(rate);
    if (!coefficients || config.preset >= EQ_PRESET_COUNT)
        return 0;
    memset(dsp, 0, sizeof(*dsp));
    dsp->config = config;
    dsp->coefficients = coefficients;
    dsp->crossfeed = coefficients->crossfeed;
    /* Scale the opposite-ear shelf to 50% or 150% of Medium. The mix
       gains normalize at DC against the original same-ear shelf. */
    if (config.crossfeed == EQ_STRENGTH_LOW) {
        dsp->crossfeed.low_in /= 2;
        dsp->crossfeed.gain = 535983853;
    } else if (config.crossfeed == EQ_STRENGTH_HIGH) {
        dsp->crossfeed.low_in += dsp->crossfeed.low_in / 2;
        dsp->crossfeed.gain = 367372058;
    }
    dsp->gain = dsp->gain_goal = EQ_COEFF_ONE;
    return 1;
}

/* GCC and MSVC use arithmetic right shifts on the targets here. The working
   limit is twice full-scale PCM. The preset MACs fit signed 64-bit even
   when every history term reaches that limit. */
static eq_i32 narrow(eq_i64 value)
{
    eq_i32 high;
    value += EQ_COEFF_ONE / 2;
    high = (eq_i32)(value >> 32);
    if (high >= (INTERNAL_LIMIT >> 3)) return INTERNAL_LIMIT;
    if (high < -(INTERNAL_LIMIT >> 3)) return -INTERNAL_LIMIT;
    return (eq_i32)(value >> COEFF_BITS);
}

static eq_i32 run_band(const EqCoefficients *c, EqHistory *h, eq_i32 x)
{
    eq_i64 acc = (eq_i64)c->b0 * x + (eq_i64)c->b1 * h->x1
               + (eq_i64)c->b2 * h->x2 + (eq_i64)c->f1 * h->y1
               + (eq_i64)c->f2 * h->y2;
    eq_i32 y = narrow(acc);
    h->x2 = h->x1;
    h->x1 = x;
    h->y2 = h->y1;
    h->y1 = y;
    return y;
}

#ifdef EQ_AVP_A32_DSP
typedef char EqArmHistoryLayout[
    sizeof(eq_i32) == 4 && offsetof(EqHistory, x1) == 0 && offsetof(EqHistory, x2) == 4
    && offsetof(EqHistory, y1) == 8 && offsetof(EqHistory, y2) == 12 ? 1 : -1];
typedef char EqArmCoefficientsLayout[
    offsetof(EqCoefficients, b0) == 0 && offsetof(EqCoefficients, b1) == 4
    && offsetof(EqCoefficients, b2) == 8 && offsetof(EqCoefficients, f1) == 12
    && offsetof(EqCoefficients, f2) == 16 ? 1 : -1];
void eq_dsp_band_a32(eq_i32 *samples, size_t frames, EqHistory *h, const EqCoefficients *c);
unsigned eq_dsp_fraction(unsigned numerator, unsigned denominator);
#else
static unsigned eq_dsp_fraction(unsigned numerator, unsigned denominator)
{
    unsigned quotient = 0, i;
    for (i = 0; i < COEFF_BITS; ++i) {
        unsigned bit;
        numerator <<= 1;
        bit = numerator >= denominator;
        if (bit) numerator -= denominator;
        quotient = (quotient << 1) | bit;
    }
    return quotient;
}
#endif

#ifdef EQ_PROBE_029
/* PCM16*Q29, rounded to Q14, without forming the sign-extended Q14 input.
   All generated preamps are <= 1, so this result cannot clip. */
#if defined(EQ_AVP_A32_DSP)
void eq_dsp_first_band_a32(const eq_i16 *input, eq_i32 *samples, size_t frames,
                           EqHistory *h, const EqCoefficients *c, eq_i32 preamp);
#else
static void eq_dsp_first_band_a32(const eq_i16 *input, eq_i32 *samples, size_t frames,
                                 EqHistory *h, const EqCoefficients *c, eq_i32 preamp)
{
    size_t i;
    for (i = 0; i < 2 * frames; i += 2) {
        eq_i32 x = (eq_i32)(((eq_i64)preamp * input[i] + (1 << 14)) >> 15);
        samples[i] = run_band(c, h, x);
    }
}
#endif
#endif

void eq_dsp_biquads(EqDsp *dsp, const eq_i16 *input, eq_i32 *samples, size_t frames)
{
    const EqCurve *curve = &dsp->coefficients->curves[dsp->config.preset];
    size_t i;
    int band = 0, ch;
    if (!frames) return;
    if (curve->count) {
#ifdef EQ_PROBE_029
        for (ch = 0; ch < 2; ++ch)
            eq_dsp_first_band_a32(input + ch, samples + ch, frames, &dsp->history[ch][0],
                                  &curve->filters[0], curve->preamp);
        band = 1;
#else
        const eq_i32 preamp = curve->preamp;
        for (i = 0; i < 2 * frames; ++i)
            samples[i] = narrow((eq_i64)preamp * (input[i] * SAMPLE_ONE));
#endif
    } else {
        for (i = 0; i < 2 * frames; ++i)
            samples[i] = input[i] * SAMPLE_ONE;
    }
    for (; band < curve->count; ++band) {
        for (ch = 0; ch < 2; ++ch) {
            EqHistory *history = &dsp->history[ch][band];
            const EqCoefficients *coefficients = &curve->filters[band];
#ifdef EQ_AVP_A32_DSP
            eq_dsp_band_a32(samples + ch, frames, history, coefficients);
#else
            for (i = 0; i < 2 * frames; i += 2)
                samples[i + ch] = run_band(coefficients, history, samples[i + ch]);
#endif
        }
    }
}

static FRAME_INLINE eq_i32 crossfeed_mix(eq_i32 gain, eq_i32 high, eq_i32 low)
{
    unsigned sum = (unsigned)high + (unsigned)low;
    /* The only sum outside signed 32 bits is +2^31, from +2^30 on both inputs. */
    if (sum == 2u * INTERNAL_LIMIT && high > 0)
        return narrow((eq_i64)gain * (2u * INTERNAL_LIMIT));
    return narrow((eq_i64)gain * (eq_i32)sum);
}

static FRAME_INLINE void crossfeed_frame(EqDsp *dsp, const EqCrossfeedCoefficients *c, eq_i32 x[2])
{
    int ch;
    for (ch = 0; ch < 2; ++ch) {
        dsp->low[ch] = narrow((eq_i64)c->low_in * x[ch]
                              + (eq_i64)c->low_pole * dsp->low[ch]);
        dsp->high[ch] = narrow((eq_i64)c->high_in * x[ch]
                               + (eq_i64)c->high_prev * dsp->previous[ch]
                               + (eq_i64)c->high_pole * dsp->high[ch]);
        dsp->previous[ch] = x[ch];
    }
    for (ch = 0; ch < 2; ++ch)
        x[ch] = crossfeed_mix(c->gain, dsp->high[ch], dsp->low[1 - ch]);
}

#ifdef EQ_PROBE_029
typedef struct {
    eq_i32 low, high, previous;
    unsigned frames;
} EqCrossfeedChannel;

#ifdef EQ_AVP_A32_DSP
typedef char EqArmCrossfeedLayout[
    offsetof(EqCrossfeedChannel, frames) == 12
    && offsetof(EqCrossfeedCoefficients, low_pole) == 4
    && offsetof(EqCrossfeedCoefficients, high_in) == 8
    && offsetof(EqCrossfeedCoefficients, high_pole) == 16 ? 1 : -1];
void eq_dsp_crossfeed_filter_a32(eq_i32 *samples, EqCrossfeedChannel *channel,
                                const EqCrossfeedCoefficients *c, eq_i32 *low);
void eq_dsp_crossfeed_mix_a32(eq_i32 *samples, const eq_i32 *low, size_t count, eq_i32 gain);
#else
static void eq_dsp_crossfeed_filter_a32(eq_i32 *samples, EqCrossfeedChannel *channel,
                                      const EqCrossfeedCoefficients *c, eq_i32 *low)
{
    unsigned i;
    for (i = 0; i < 2 * channel->frames; i += 2) {
        eq_i32 x = samples[i];
        channel->low = narrow((eq_i64)c->low_in * x + (eq_i64)c->low_pole * channel->low);
        channel->high = narrow((eq_i64)c->high_in * x
                               + (eq_i64)c->high_pole * ((eq_i64)channel->high - channel->previous));
        channel->previous = x;
        low[i] = channel->low;
        samples[i] = channel->high;
    }
}

static void eq_dsp_crossfeed_mix_a32(eq_i32 *samples, const eq_i32 *low, size_t count, eq_i32 gain)
{
    size_t i;
    for (i = 0; i < count; ++i)
        samples[i] = crossfeed_mix(gain, samples[i], low[i]);
}
#endif
#endif

void eq_dsp_crossfeed(EqDsp *dsp, eq_i32 *samples, size_t frames)
{
    const EqCrossfeedCoefficients *c = &dsp->crossfeed;
#ifdef EQ_PROBE_029
    /* Static arena space belongs to the stream path, outside the private stack.
       The output goes to the opposite channel in the same interleaved layout. */
    eq_i32 *low = dsp->crossfeed_tile;
    size_t count;
    for (; frames; frames -= count, samples += 2 * count) {
        unsigned ch;
        count = frames > EQ_DSP_TILE_FRAMES ? EQ_DSP_TILE_FRAMES : frames;
        for (ch = 0; ch < 2; ++ch) {
            EqCrossfeedChannel channel;
            channel.low = dsp->low[ch];
            channel.high = dsp->high[ch];
            channel.previous = dsp->previous[ch];
            channel.frames = (unsigned)count;
            eq_dsp_crossfeed_filter_a32(samples + ch, &channel, c, low + (1 - ch));
            dsp->low[ch] = channel.low;
            dsp->high[ch] = channel.high;
            dsp->previous[ch] = channel.previous;
        }
        eq_dsp_crossfeed_mix_a32(samples, low, 2 * count, c->gain);
    }
#else
    size_t i;
    for (i = 0; i < 2 * frames; i += 2)
        crossfeed_frame(dsp, c, samples + i);
#endif
}

unsigned eq_integer_sqrt(unsigned value)
{
    unsigned root = 0, bit = 1u << 30;
    while (bit) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

static __inline eq_i32 apply_gain(eq_i32 sample, eq_i32 gain)
{
    /* Both gains are in [0, 1] and the input is already within INTERNAL_LIMIT. */
    return (eq_i32)(((eq_i64)sample * gain + EQ_COEFF_ONE / 2) >> COEFF_BITS);
}

static void level_update(EqDsp *dsp, const EqRateCoefficients *c, eq_i32 power)
{
    /* Low, Medium and High target -12, -18 and -24 dBFS RMS. */
    const unsigned target = dsp->config.leveller == EQ_STRENGTH_LOW ? 8231 :
                            dsp->config.leveller == EQ_STRENGTH_HIGH ? 2068 : 4125;
    unsigned rms;
    eq_i32 wanted, alpha;

    dsp->mean_square += (eq_i32)(((eq_i64)(power - dsp->mean_square)
                                * c->rms_alpha) >> COEFF_BITS);
    rms = 2 * eq_integer_sqrt((unsigned)dsp->mean_square);
    wanted = rms <= target ? EQ_COEFF_ONE : (eq_i32)eq_dsp_fraction(target, rms);
    alpha = wanted < dsp->gain_goal ? c->attack : c->release;
    dsp->gain_goal += (eq_i32)(((eq_i64)(wanted - dsp->gain_goal) * alpha) >> COEFF_BITS);
    dsp->gain_step = (dsp->gain_goal - dsp->gain) / LEVEL_INTERVAL;
    dsp->frames = 0;
    dsp->power_sum = 0;
}

#ifdef EQ_PROBE_029
/* Exact floor(ceiling * 2^29 / peak), for ceiling < peak <= 2^30.
   The table starts below the true Q60 reciprocal, with relative error
   at most 1/15 plus integer rounding. Each conservative Newton step
   squares that error apart from less than 1 + r/2^31 reciprocal units.
   After three steps the quotient estimate is low by less than one unit
   before flooring, so at most one exact multiply/compare correction is needed. */
static unsigned ceiling_fraction(unsigned peak)
{
#define SEED(n) ((unsigned)(((eq_u64)1 << 35) / (n)))
    static const unsigned reciprocal[] = {
        SEED(15), SEED(16), SEED(17), SEED(18), SEED(19), SEED(20), SEED(21),
        SEED(22), SEED(23), SEED(24), SEED(25), SEED(26), SEED(27), SEED(28),
        SEED(29), SEED(30), SEED(31), SEED(32), SEED(33)
    };
#undef SEED
    const unsigned ceiling = EQ_LEVEL_PEAK * SAMPLE_ONE;
    const eq_u64 target = (eq_u64)ceiling << 29;
    unsigned r = reciprocal[(peak >> 25) - 14];
    unsigned i, gain;
    for (i = 0; i < 3; ++i) {
        unsigned e = (1u << 31) -
            (unsigned)(((eq_u64)peak * r + ((1u << 29) - 1)) >> 29);
        r += (unsigned)(((eq_u64)r * e) >> 31);
    }
    gain = (unsigned)(((eq_u64)ceiling * r) >> 31);
    return gain + ((eq_u64)(gain + 1) * peak <= target);
}
#endif

static FRAME_INLINE void level_apply(eq_i32 x[2], eq_i32 gain)
{
    const eq_i32 ceiling = EQ_LEVEL_PEAK * SAMPLE_ONE;
    eq_i32 peak, right_peak;
    x[0] = apply_gain(x[0], gain);
    x[1] = apply_gain(x[1], gain);
    peak = x[0] < 0 ? -x[0] : x[0];
    right_peak = x[1] < 0 ? -x[1] : x[1];
    if (peak < right_peak) peak = right_peak;
    if (peak > ceiling) {
#ifdef EQ_PROBE_029
        gain = (eq_i32)ceiling_fraction((unsigned)peak);
#else
        gain = (eq_i32)eq_dsp_fraction((unsigned)ceiling, (unsigned)peak);
#endif
        x[0] = apply_gain(x[0], gain);
        x[1] = apply_gain(x[1], gain);
    }
}

static FRAME_INLINE unsigned detector_power(const eq_i32 x[2])
{
    eq_i32 l = x[0] >> (SAMPLE_BITS + 1), r = x[1] >> (SAMPLE_BITS + 1);
    return (unsigned)(l * l) + (unsigned)(r * r);
}

static FRAME_INLINE void level_frame(EqDsp *dsp, const EqRateCoefficients *c, eq_i32 x[2])
{
    dsp->power_sum += detector_power(x);
    dsp->gain += dsp->gain_step;
    if (++dsp->frames == LEVEL_INTERVAL)
        level_update(dsp, c, (eq_i32)(dsp->power_sum >> 7));
    level_apply(x, dsp->gain);
}

#if defined(EQ_PROBE_029) && defined(EQ_AVP_A32_DSP)
typedef struct {
    eq_i32 gain, step;
    eq_i64 power;
} EqLevelSpan;

typedef char EqArmLevelSpanLayout[offsetof(EqLevelSpan, power) == 8 ? 1 : -1];
void eq_dsp_level_span_a32(eq_i32 *samples, unsigned count, EqLevelSpan *span,
                           unsigned (*fraction)(unsigned peak));
#endif

void eq_dsp_leveller(EqDsp *dsp, eq_i32 *samples, size_t frames)
{
    const EqRateCoefficients *c = dsp->coefficients;
#ifdef EQ_PROBE_029
    while (frames) {
        const unsigned until_update = LEVEL_INTERVAL - dsp->frames;
        const unsigned count = frames < until_update ? (unsigned)frames : until_update;
        eq_i64 power;
#ifdef EQ_AVP_A32_DSP
        EqLevelSpan span;
        span.gain = dsp->gain;
        span.step = dsp->gain_step;
        span.power = dsp->power_sum;
        eq_dsp_level_span_a32(samples, count, &span, ceiling_fraction);
        dsp->gain = span.gain;
        power = span.power;
#else
        const eq_i32 gain_step = dsp->gain_step;
        eq_i32 gain = dsp->gain;
        unsigned i;
        power = dsp->power_sum;
        for (i = 0; i < 2 * count; i += 2) {
            power += detector_power(samples + i);
            gain += gain_step;
            level_apply(samples + i, gain);
        }
        dsp->gain = gain;
#endif
        if (count == until_update) {
            /* level_update uses the new gain to compute the next step.
               The current frame already used that same gain. */
            level_update(dsp, c, (eq_i32)(power >> 7));
        } else {
            dsp->frames += count;
            dsp->power_sum = power;
        }
        samples += 2 * count;
        frames -= count;
    }
#else
    size_t i;
    for (i = 0; i < 2 * frames; i += 2)
        level_frame(dsp, c, samples + i);
#endif
}

void eq_dsp_frame(EqDsp *dsp, const eq_i16 *input, eq_i32 *output)
{
    const EqCurve *curve = &dsp->coefficients->curves[dsp->config.preset];
    eq_i32 x[2];
    int ch, band;
    if (!curve->count && !dsp->config.crossfeed && !dsp->config.leveller) {
        output[0] = input[0];
        output[1] = input[1];
        return;
    }
    for (ch = 0; ch < 2; ++ch) {
        x[ch] = input[ch] * SAMPLE_ONE;
        if (curve->count)
            x[ch] = narrow((eq_i64)curve->preamp * x[ch]);
        for (band = 0; band < curve->count; ++band)
            x[ch] = run_band(&curve->filters[band], &dsp->history[ch][band], x[ch]);
    }
    if (dsp->config.crossfeed)
        crossfeed_frame(dsp, &dsp->crossfeed, x);
    if (dsp->config.leveller)
        level_frame(dsp, dsp->coefficients, x);
    output[0] = (x[0] + SAMPLE_ONE / 2) >> SAMPLE_BITS;
    output[1] = (x[1] + SAMPLE_ONE / 2) >> SAMPLE_BITS;
}
