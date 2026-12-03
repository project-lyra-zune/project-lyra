#ifndef EQ_OUTPUT_H
#define EQ_OUTPUT_H

#include "eq_dsp.h"

enum EqOutputMode {
    EQ_OUTPUT_AUTO, EQ_OUTPUT_MINUS_6, EQ_OUTPUT_MINUS_3,
    EQ_OUTPUT_0, EQ_OUTPUT_PLUS_3, EQ_OUTPUT_PLUS_6,
    EQ_OUTPUT_DRY, EQ_OUTPUT_LEGACY
};
enum { EQ_OUTPUT_ONE = 32768, EQ_PARAMETER_FADE_FRAMES = 1024 };

typedef struct {
    /* Q23 keeps the ramp corrections below four Q15 counts. */
    eq_i32 current, target, step;
    unsigned left;
} EqOutputRamp;

typedef struct {
    EqOutputRamp manual_gain, auto_mix, wet_mix;
} EqOutput;

void eq_output_reset(EqOutput *state, enum EqOutputMode mode);
void eq_output_prepare_wet(EqOutput *state, enum EqOutputMode mode);
int eq_output_uses_auto(const EqOutput *state, enum EqOutputMode mode);
int eq_output_is_dry(const EqOutput *state);
unsigned eq_output_apply(EqOutput *state, enum EqOutputMode mode,
                         const eq_i16 *input, const eq_i32 *rendered, eq_i16 *output,
                         size_t frames, unsigned auto_gain, unsigned auto_limit);
unsigned eq_output_soft_peak(unsigned peak);

#endif
