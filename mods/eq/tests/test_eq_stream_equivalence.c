#include "eq_stream.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static EqStream stream;
static eq_i16 pcm[EQ_BLOCK_SAMPLES], output[EQ_BLOCK_SAMPLES];
static uint64_t digest;
static uint32_t rng;

static void hash(unsigned word)
{
    digest = (digest ^ word) * UINT64_C(1099511628211);
}

static void block(unsigned rate, EqConfig config, unsigned frames, unsigned fixture, int in_place)
{
    unsigned i;
    eq_i16 *destination = in_place ? pcm : output;
    for (i = 0; i < 2 * frames; ++i) {
        rng = 1664525u * rng + 1013904223u;
        switch (fixture) {
        case 0: pcm[i] = (eq_i16)((int)(rng >> 16) - 32768); break;
        case 1: pcm[i] = i & 32 ? 32767 : -32768; break;
        case 2: pcm[i] = i == 0 ? 32767 : i == 1 ? -32768 : 0; break;
        default: pcm[i] = 0; break;
        }
    }
    hash((unsigned)eq_stream_process(&stream, pcm, destination, frames, rate, config));
    for (i = 0; i < 2 * frames; ++i)
        hash((unsigned)(uint16_t)destination[i]);
    hash(stream.transition);
    hash(stream.active);
    hash(stream.warm_left);
    hash(stream.fade_pos);
    hash(stream.output_gain);
    hash((unsigned)stream.failed);
}

static uint64_t run(unsigned rate)
{
    static const unsigned sizes[] = {1, 127, 128, 129, 2039, 2048};
    const EqConfig sm4 = {EQ_SM4, 1, 1}, hd599 = {EQ_HD599, 1, 1};
    const EqConfig loric = {EQ_LORIC, 0, 1}, off = {EQ_OFF, 0, 0};
    unsigned preset, effects, i;
    digest = UINT64_C(14695981039346656037);
    rng = 0x12345678;
    for (preset = 0; preset <= EQ_HD599; ++preset) {
        for (effects = 0; effects < 4; ++effects) {
            EqConfig config = {preset, effects & 1, effects >> 1};
            memset(&stream, 0, sizeof(stream));
            assert(eq_dsp_init(&stream.paths[0], config, rate));
            stream.rate = rate;
            stream.output_gain = 32768;
            for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
                block(rate, config, sizes[i], i % 4, i % 2);
        }
    }

    memset(&stream, 0, sizeof(stream));
    block(rate, sm4, 2048, 0, 0);
    block(rate, hd599, 129, 1, 1); /* Replaces a warming path. */
    for (i = 0; i < 6; ++i)
        block(rate, hd599, sizes[5 - i], i % 4, i % 2);
    block(rate, sm4, 2048, 1, 0);
    block(rate, sm4, 2048, 0, 0);
    block(rate, sm4, 2048, 1, 1); /* Spans warm-up, fade and steady. */
    block(rate, off, 17, 0, 0);
    block(rate, loric, 2039, 0, 1); /* Request changes during the fade to Off. */
    block(rate, loric, 2048, 1, 1);
    eq_stream_discontinuity(&stream);
    block(rate, hd599, 127, 0, 0);
    eq_stream_fail(&stream);
    block(rate, hd599, 128, 2, 1);
    return digest;
}

int main(void)
{
    /* Captured from the 0.2.7 frame-at-a-time implementation. */
    assert(run(44100) == UINT64_C(0x20240a3afc56da1c));
    assert(run(48000) == UINT64_C(0x3a193c642d37a2be));
    puts("Tiled DSP matches 0.2.7 PCM and stream state at 44.1 and 48 kHz.");
    return 0;
}
