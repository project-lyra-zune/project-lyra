#ifndef EQ_STREAM_H
#define EQ_STREAM_H

#include "eq_output.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { EQ_BLOCK_FRAMES = 2048, EQ_BLOCK_SAMPLES = 2 * EQ_BLOCK_FRAMES,
       EQ_TILE_FRAMES = EQ_DSP_TILE_FRAMES };
enum EqTransition { EQ_STEADY, EQ_WARMING, EQ_FADING };

typedef struct {
    EqDsp paths[2];
    enum EqTransition transition;
    unsigned rate, active, warm_left, fade_pos, output_gain;
    int failed;
    EqOutput app_output;
    eq_i32 scratch[EQ_BLOCK_SAMPLES];
#ifdef EQ_PROBE_029
#ifdef EQ_AVP_A32_DSP
    __declspec(align(32))
#endif
    eq_i32 render_tile[2 * EQ_TILE_FRAMES];
#endif
    eq_i32 transition_tile[2 * EQ_TILE_FRAMES];
} EqStream;

/* A zero-initialized stream starts dry. Call only on ordered, owned PCM.
   Input and output may alias. Returns 1 for rendered audio and 0 for dry.
   Invalid pointers or lengths latch the stream and leave output untouched.
   A known discontinuity resets history and starts with a dry-to-wet fade. */
int eq_stream_process(EqStream *stream, const eq_i16 *input, eq_i16 *output,
                      size_t frames, unsigned rate, EqConfig wanted);
/* Live output modes share the same warm/crossfade render as the legacy guard. */
int eq_stream_process_live(EqStream *stream, const eq_i16 *input, eq_i16 *output,
                           size_t frames, unsigned rate, EqConfig wanted, enum EqOutputMode mode);
#ifdef EQ_PROBE_PROFILE
typedef struct {
    unsigned biquads, crossfeed, leveller;
} EqStreamTiming;
unsigned eq_probe_timer_us(void);
int eq_stream_process_timed(EqStream *stream, const eq_i16 *input, eq_i16 *output,
                            size_t frames, unsigned rate, EqConfig wanted, EqStreamTiming *timing);
#endif
void eq_stream_discontinuity(EqStream *stream);
void eq_stream_fail(EqStream *stream);
int eq_config_enabled(EqConfig config);

#ifdef __cplusplus
}
#endif
#endif
