#ifndef EQ_DSP_H
#define EQ_DSP_H

#define EQ_LEVEL_PEAK 29204

#ifndef __ASSEMBLER__
#include <stddef.h>
#ifdef _MSC_VER
typedef signed short eq_i16;
typedef signed int eq_i32;
typedef signed __int64 eq_i64;
typedef unsigned __int64 eq_u64;
#else
#include <stdint.h>
typedef int16_t eq_i16;
typedef int32_t eq_i32;
typedef int64_t eq_i64;
typedef uint64_t eq_u64;
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum EqPreset {
    EQ_OFF, EQ_SM4, EQ_LORIC, EQ_HD599, EQ_LORIC_GENTLE,
    EQ_SM4_CRIN, EQ_HD599_CRIN, EQ_PRESET_COUNT
};
/* Keep legacy boolean 1 bit-exact with Medium. */
enum EqStrength { EQ_STRENGTH_OFF, EQ_STRENGTH_MEDIUM, EQ_STRENGTH_LOW, EQ_STRENGTH_HIGH };
enum EqShape { EQ_PEAK, EQ_LOW_SHELF, EQ_HIGH_SHELF };
enum { EQ_MAX_BANDS = 10, EQ_COEFF_ONE = 1 << 29,
#ifdef EQ_PROBE_029
       EQ_DSP_TILE_FRAMES = 64
#else
       EQ_DSP_TILE_FRAMES = 128
#endif
};

typedef struct {
    int shape, hz, gain_tenths, q_hundredths;
} EqBand;
typedef struct {
    int preamp_tenths, count;
    EqBand bands[EQ_MAX_BANDS];
} EqPresetSpec;
extern const EqPresetSpec eq_presets[EQ_PRESET_COUNT];

typedef struct { eq_i32 b0, b1, b2, f1, f2; } EqCoefficients;
typedef struct {
    int count;
    eq_i32 preamp;
    EqCoefficients filters[EQ_MAX_BANDS];
} EqCurve;
typedef struct {
    eq_i32 low_in, low_pole, high_in, high_prev, high_pole, gain;
} EqCrossfeedCoefficients;
typedef struct {
    unsigned rate;
    EqCurve curves[EQ_PRESET_COUNT];
    EqCrossfeedCoefficients crossfeed;
    eq_i32 rms_alpha, attack, release;
} EqRateCoefficients;

typedef struct { unsigned preset, crossfeed, leveller; } EqConfig;
typedef struct { eq_i32 x1, x2, y1, y2; } EqHistory;
typedef struct {
    EqConfig config;
    const EqRateCoefficients *coefficients;
    EqCrossfeedCoefficients crossfeed;
    EqHistory history[2][EQ_MAX_BANDS];
    eq_i32 low[2], high[2], previous[2];
    eq_i32 gain, gain_goal, gain_step, mean_square;
    eq_i64 power_sum;
    unsigned frames;
#ifdef EQ_PROBE_029
    eq_i32 crossfeed_tile[2 * EQ_DSP_TILE_FRAMES];
#endif
} EqDsp;

const EqRateCoefficients *eq_dsp_coefficients(unsigned rate);
int eq_dsp_init(EqDsp *dsp, EqConfig config, unsigned rate);
/* One stereo frame. Output uses PCM16 units with headroom for the block guard. */
void eq_dsp_frame(EqDsp *dsp, const eq_i16 *input, eq_i32 *output);
/* Block stages operate on interleaved Q14 until the stream rounds to PCM units. */
void eq_dsp_biquads(EqDsp *dsp, const eq_i16 *input, eq_i32 *samples, size_t frames);
void eq_dsp_crossfeed(EqDsp *dsp, eq_i32 *samples, size_t frames);
void eq_dsp_leveller(EqDsp *dsp, eq_i32 *samples, size_t frames);
unsigned eq_integer_sqrt(unsigned value);

#ifdef __cplusplus
}
#endif
#endif
#endif
