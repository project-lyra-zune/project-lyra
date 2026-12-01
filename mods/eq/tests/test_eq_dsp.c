#include "eq_stream.h"

#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PI 3.14159265358979323846
#define FFT_SIZE 4096
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); exit(EXIT_FAILURE); \
} } while (0)

static const char *const names[] = {
    "Off", "SM4", "Loric", "HD599", "Loric Gentle", "SM4 Crin", "HD599 Crin"
};
static const unsigned rates[] = {44100, 48000};
static eq_i16 pcm[EQ_BLOCK_SAMPLES], output[EQ_BLOCK_SAMPLES];
static EqStream stream;

static EqConfig config(unsigned preset, unsigned effects)
{
    EqConfig c = {preset, effects & 1, !!(effects & 2)};
    return c;
}

/* Evaluate the Cookbook analog prototypes through the prewarped bilinear
   transform independently of the generated digital coefficient formulas. */
static double oracle(unsigned preset, unsigned rate, double hz)
{
    const EqPresetSpec *spec = &eq_presets[preset];
    double db = 0;
    int b;
    for (b = 0; b < spec->count; ++b) {
        const EqBand *band = &spec->bands[b];
        double a = pow(10.0, band->gain_tenths / 400.0);
        double complex s = I * tan(PI * hz / rate) / tan(PI * band->hz / rate);
        double complex damping = s * 100.0 / band->q_hundredths;
        double complex h;
        if (band->shape == EQ_LOW_SHELF)
            h = a * (s*s + sqrt(a)*damping + a) / (a*s*s + sqrt(a)*damping + 1.0);
        else if (band->shape == EQ_HIGH_SHELF)
            h = a * (a*s*s + sqrt(a)*damping + 1.0) / (s*s + sqrt(a)*damping + a);
        else
            h = (s*s + a*damping + 1.0) / (s*s + damping/a + 1.0);
        db += 20.0 * log10(cabs(h));
    }
    return db;
}

static double cascade(const EqCurve *curve, double t)
{
    double ss = t * (2.0 - t);
    double power = 1.0;
    int b;
    for (b = 0; b < curve->count; ++b) {
        const EqCoefficients *c = &curve->filters[b];
        double sum = (double)c->b0 + c->b2, dsum = (double)EQ_COEFF_ONE - c->f2;
        double nr = sum * (1 - t) + c->b1, ni = (double)c->b0 - c->b2;
        double dr = dsum * (1 - t) - c->f1, di = (double)EQ_COEFF_ONE + c->f2;
        power *= (nr * nr + ni * ni * ss) / (dr * dr + di * di * ss);
    }
    return 10 * log10(power);
}

static void verify_cascade(unsigned rate)
{
    const EqRateCoefficients *coeff = eq_dsp_coefficients(rate);
    unsigned p, i;
    CHECK(coeff != NULL);
    for (p = EQ_OFF; p < EQ_PRESET_COUNT; ++p) {
        const EqCurve *curve = &coeff->curves[p];
        const double preamp = 20.0 * log10(curve->preamp / (double)EQ_COEFF_ONE);
        double largest = -1e30;
        CHECK(curve->count == eq_presets[p].count);
        for (int b = 0; b < curve->count; ++b) {
            const EqCoefficients *c = &curve->filters[b];
            CHECK(abs(c->f2) < EQ_COEFF_ONE);
            CHECK((eq_i64)EQ_COEFF_ONE - c->f1 - c->f2 > 0);
            CHECK((eq_i64)EQ_COEFF_ONE + c->f1 - c->f2 > 0);
        }
        for (i = 0; i <= 131072; ++i) {
            double x = i / 131072.0;
            double hz = rate * x * x / 2;
            double raw = cascade(curve, 1 - cos(2 * PI * hz / rate));
            CHECK(raw + preamp <= 1e-9);
            if (i % 8 == 0)
                CHECK(fabs(raw - oracle(p, rate, hz)) < 0.005);
            if (raw > largest) largest = raw;
        }
        printf("%u Hz %-9s maximum stacked boost %+.3f dB, preamp %.2f dB\n",
               rate, names[p], largest, preamp);
    }
}

static void fft(double complex *values)
{
    unsigned i, j, bit, span, start;
    for (i = 1, j = 0; i < FFT_SIZE; ++i) {
        bit = FFT_SIZE >> 1;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) {
            double complex temp = values[i];
            values[i] = values[j];
            values[j] = temp;
        }
    }
    for (span = 2; span <= FFT_SIZE; span *= 2) {
        double complex step = cexp(-2.0 * I * PI / span);
        for (start = 0; start < FFT_SIZE; start += span) {
            double complex twiddle = 1.0;
            for (j = start; j < start + span / 2; ++j) {
                double complex even = values[j], odd = values[j + span / 2] * twiddle;
                values[j] = even + odd;
                values[j + span / 2] = even - odd;
                twiddle *= step;
            }
        }
    }
}

static void verify_fixed_point_response(unsigned rate)
{
    static double complex bins[FFT_SIZE];
    unsigned p, i;
    for (p = EQ_SM4; p < EQ_PRESET_COUNT; ++p) {
        EqDsp dsp;
        double preamp;
        unsigned violations = 0;
        CHECK(eq_dsp_init(&dsp, config(p, 0), rate));
        preamp = 20 * log10(dsp.coefficients->curves[p].preamp / (double)EQ_COEFF_ONE);
        for (i = 0; i < FFT_SIZE; ++i) {
            const eq_i16 frame[2] = {i ? 0 : 32767, 0};
            eq_i32 out[2];
            eq_dsp_frame(&dsp, frame, out);
            bins[i] = out[0] / 32767.0;
            CHECK(out[1] == 0);
        }
        fft(bins);
        for (i = 1; i < FFT_SIZE / 2; ++i) {
            double hz = (double)i * rate / FFT_SIZE;
            if (hz >= 20 && hz <= 0.425 * rate) {
                double db = 20 * log10(cabs(bins[i]));
                violations += fabs(db - oracle(p, rate, hz) - preamp) > (hz <= 16000 ? 0.35 : 1.0);
            }
        }
        CHECK(violations <= 2);
    }
}

static void check_levels(const eq_i16 *dry, const eq_i16 *wet, unsigned frames)
{
    unsigned i, peak_dry = 0, peak_wet = 0;
    eq_u64 dry_power = 0, wet_power = 0;
    for (i = 0; i < 2 * frames; ++i) {
        unsigned d = (unsigned)abs(dry[i]), w = (unsigned)abs(wet[i]);
        if (peak_dry < d) peak_dry = d;
        if (peak_wet < w) peak_wet = w;
        dry_power += (eq_u64)d * d;
        wet_power += (eq_u64)w * w;
    }
    CHECK(peak_wet <= peak_dry);
    CHECK(wet_power <= dry_power);
}

enum Signal { TONES, SWEEP, NOISE, IMPULSE, SIGNAL_COUNT };

static void levels_at_rate(unsigned rate, int live)
{
    enum { BLOCKS = 12 };
    unsigned p, effects, sig, block, i, tested = 0;
    for (p = EQ_OFF; p < EQ_PRESET_COUNT; ++p) {
        for (effects = 0; effects < 4; ++effects) {
            for (sig = 0; sig < SIGNAL_COUNT; ++sig) {
                EqConfig c = config(p, effects);
                unsigned rng = 19;
                double phase = 0;
                int changed = 0;
                memset(&stream, 0, sizeof(stream));
                for (block = 0; block < BLOCKS; ++block) {
                    /* Full stock block and other valid lengths, including one frame. */
                    unsigned n = block == 10 ? 137 : block == 11 ? 1 : EQ_BLOCK_FRAMES;
                    for (i = 0; i < n; ++i) {
                        double t = (block * EQ_BLOCK_FRAMES + i) / (double)rate;
                        switch (sig) {
                        case TONES:
                            pcm[2*i] = (eq_i16)lround(18000*sin(2*PI*40*t) + 14000*sin(2*PI*9629*t));
                            pcm[2*i + 1] = (eq_i16)lround(25000*sin(2*PI*3500*t));
                            break;
                        case SWEEP:
                            phase += 2 * PI * 20 * pow(1000, t * rate / (EQ_BLOCK_FRAMES * BLOCKS)) / rate;
                            pcm[2*i] = (eq_i16)lround(32767 * sin(phase));
                            pcm[2*i + 1] = (eq_i16)lround(31000 * cos(phase));
                            break;
                        case NOISE:
                            rng = 1664525u * rng + 1013904223u;
                            pcm[2*i] = (eq_i16)((int)(rng >> 16) - 32768);
                            rng = 1664525u * rng + 1013904223u;
                            pcm[2*i + 1] = (eq_i16)((int)(rng >> 16) - 32768);
                            break;
                        default:
                            pcm[2*i] = block % 2 == 1 && i == n - 1 ? -32768 : 0;
                            pcm[2*i + 1] = block % 2 == 1 && i == n - 1 ? 16384 : 0;
                            break;
                        }
                    }
                    memcpy(output, pcm, n * 2 * sizeof(*pcm));
                    if (live)
                        eq_stream_process_live(&stream, block % 2 ? output : pcm, output,
                                               n, rate, c, EQ_OUTPUT_AUTO);
                    else
                        eq_stream_process(&stream, block % 2 ? output : pcm, output, n, rate, c);
                    check_levels(pcm, output, n);
                    changed |= memcmp(pcm, output, n * 2 * sizeof(*pcm)) != 0;
                    ++tested;
                }
                CHECK(changed == eq_config_enabled(c));
            }
        }
    }
    printf("%u Hz (%s): peak and stereo RMS ceilings held in %u blocks across all presets/effects.\n",
           rate, live ? "live Auto" : "legacy", tested);
}

static void effects_behavior(unsigned rate)
{
    EqDsp dsp;
    unsigned i;
    eq_i32 out[2], previous;
    const eq_i16 impulse[2] = {30000, 0}, silence[2] = {0, 0};
    const eq_i16 peak[2] = {-32768, 16384}, quiet[2] = {1000, -1000};

    CHECK(eq_dsp_init(&dsp, config(EQ_OFF, 1), rate));
    eq_dsp_frame(&dsp, impulse, out);
    previous = out[1];
    CHECK(previous > 0 && out[0] > 20000);
    eq_dsp_frame(&dsp, silence, out);
    CHECK(out[1] > 0 && out[1] < previous);
    CHECK(fabs(out[1] / (double)previous - exp(-2*PI*700/rate)) < 0.002);

    CHECK(eq_dsp_init(&dsp, config(EQ_OFF, 2), rate));
    eq_dsp_frame(&dsp, peak, out);
    CHECK(out[0] == -EQ_LEVEL_PEAK && abs(out[0] + 2 * out[1]) <= 1);
    for (i = 0; i < rate; ++i) {
        eq_dsp_frame(&dsp, quiet, out);
        CHECK(out[0] == quiet[0] && out[1] == quiet[1]);
    }
    for (i = 0; i < rate; ++i) {
        eq_dsp_frame(&dsp, peak, out);
        CHECK(out[0] >= -EQ_LEVEL_PEAK && abs(out[0] + 2 * out[1]) <= 1);
    }
    CHECK(out[0] > -7000);
}

static void switch_smoothly(unsigned rate)
{
    const EqConfig configs[] = {{EQ_HD599, 0, 0}, {EQ_SM4, 0, 0}, {EQ_LORIC, 1, 0},
                                {EQ_LORIC, 1, 1}, {EQ_LORIC, 0, 1}, {EQ_LORIC_GENTLE, 0, 0},
                                {EQ_SM4_CRIN, 0, 0}, {EQ_HD599_CRIN, 0, 0}, {EQ_OFF, 0, 0}};
    unsigned i, p, block, worst = 0;
    int previous = 6000, endpoint = 6000;
    memset(&stream, 0, sizeof(stream));
    for (i = 0; i < EQ_BLOCK_SAMPLES; ++i)
        pcm[i] = 6000;
    for (p = 0; p < sizeof(configs) / sizeof(configs[0]); ++p) {
        int saw_ramp = 0;
        for (block = 0; block < 48; ++block) {
            unsigned n = block % 2 ? 447 : 127;
            eq_stream_process(&stream, pcm, output, n, rate, configs[p]);
            check_levels(pcm, output, n);
            for (i = 0; i < n; ++i) {
                unsigned step = (unsigned)abs(output[2*i] - previous);
                if (step > worst) worst = step;
                previous = output[2*i];
                saw_ramp |= stream.transition == EQ_FADING;
            }
        }
        CHECK(stream.transition == EQ_STEADY);
        CHECK(stream.paths[stream.active].config.preset == configs[p].preset);
        CHECK(abs(previous - endpoint) > 45 || p == 2 || p == 3 || p == 4);
        CHECK(saw_ramp);
        endpoint = previous;
    }
    CHECK(previous == 6000);
    CHECK(worst <= 15);
    printf("%u Hz switch/effect/Off test: largest adjacent step on constant PCM %u counts.\n", rate, worst);
}

static void cpu_estimate(unsigned rate)
{
    unsigned effects, block, i;
    for (i = 0; i < EQ_BLOCK_SAMPLES; ++i)
        pcm[i] = (eq_i16)(30000 * sin(PI * i / 53.0));
    for (effects = 0; effects < 4; ++effects) {
        unsigned frames_per_second = rate;
        unsigned base_lo = 20 * 20 + 10, base_hi = 20 * 45 + 10;
        unsigned extra_lo = 25 + (effects & 1 ? 35 : 0) + (effects & 2 ? 45 : 0);
        unsigned extra_hi = 65 + (effects & 1 ? 85 : 0) + (effects & 2 ? 150 : 0);
        const EqConfig c = config(EQ_HD599, effects);
        clock_t start;
        memset(&stream, 0, sizeof(stream));
        for (block = 0; block < 4; ++block)
            eq_stream_process(&stream, pcm, output, EQ_BLOCK_FRAMES, rate, c);
        start = clock();
        for (block = 0; block < 400; ++block)
            eq_stream_process(&stream, pcm, output, EQ_BLOCK_FRAMES, rate, c);
        printf("%u Hz CF=%u LV=%u  %.2f ms host CPU per second of PCM, "
               "ARM11 plan %.1f–%.1f Mcycle/s EQ base + %.1f–%.1f Mcycle/s guard/effects\n",
               rate, effects & 1, !!(effects & 2), 1000.0 * (clock() - start) / CLOCKS_PER_SEC
               * rate / (400 * EQ_BLOCK_FRAMES),
               base_lo * frames_per_second / 1e6, base_hi * frames_per_second / 1e6,
               extra_lo * frames_per_second / 1e6, extra_hi * frames_per_second / 1e6);
    }
}

int main(void)
{
    unsigned i;
    for (i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        verify_cascade(rates[i]);
        verify_fixed_point_response(rates[i]);
        levels_at_rate(rates[i], 0);
        levels_at_rate(rates[i], 1);
        effects_behavior(rates[i]);
        switch_smoothly(rates[i]);
        cpu_estimate(rates[i]);
    }
    puts("All DSP tests passed.");
    return EXIT_SUCCESS;
}
