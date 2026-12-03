#include "eq_dsp.h"

/* Published settings supply the minimum headroom. The generator can add more. */
const EqPresetSpec eq_presets[EQ_PRESET_COUNT] = {
    {0, 0, {{0, 0, 0, 0}}},
    {-13, 10, {
        {EQ_LOW_SHELF,  105, -44,  70},
        {EQ_PEAK,        62,  26,  81},
        {EQ_PEAK,       158, -14, 141},
        {EQ_PEAK,       800,  14,  81},
        {EQ_PEAK,      1277, -10, 256},
        {EQ_PEAK,      3594,   9, 463},
        {EQ_PEAK,      4973, -16, 455},
        {EQ_PEAK,      6297,  12, 408},
        {EQ_PEAK,      8632,  16, 182},
        {EQ_HIGH_SHELF,10000,-70,  70}
    }},
    {-33, 5, {
        {EQ_LOW_SHELF,  105, -20,  70},
        {EQ_PEAK,       180, -36,  80},
        {EQ_PEAK,       800,  11, 120},
        {EQ_PEAK,      3200,  26, 100},
        {EQ_PEAK,      6200,  16, 220}
    }},
    {-63, 10, {
        {EQ_LOW_SHELF,  105,  61,  70},
        {EQ_PEAK,        40,  10, 306},
        {EQ_PEAK,       152, -43,  59},
        {EQ_PEAK,      1751,  44, 145},
        {EQ_PEAK,      4485, -19, 272},
        {EQ_PEAK,      3175, -20, 470},
        {EQ_PEAK,      3690,   7, 438},
        {EQ_PEAK,      5771, -28, 556},
        {EQ_PEAK,      9629,  60, 171},
        {EQ_HIGH_SHELF,10000, -7,  70}
    }},
    {-21, 10, {                       /* Loric Gentle (10-band) */
        {EQ_PEAK,        80,  -5, 140},
        {EQ_PEAK,       125,  -7, 140},
        {EQ_PEAK,       180,  -8, 140},
        {EQ_PEAK,       250,  -7, 140},
        {EQ_PEAK,       350,  -4, 140},
        {EQ_PEAK,       750,   5, 120},
        {EQ_PEAK,      5500,  -5, 200},
        {EQ_PEAK,      9000,   8, 200},
        {EQ_PEAK,     10500,  12, 200},
        {EQ_PEAK,     12000,   6, 200}
    }},
    {-31, 10, {                       /* SM4 Crin */
        {EQ_LOW_SHELF,   105, -11,  70},
        {EQ_PEAK,         52,  24,  95},
        {EQ_PEAK,        127,  10, 448},
        {EQ_PEAK,        163, -15, 374},
        {EQ_PEAK,        393,  30, 157},
        {EQ_PEAK,       1574, -22, 195},
        {EQ_PEAK,       2346,  -4, 252},
        {EQ_PEAK,       3371,  12, 353},
        {EQ_PEAK,       5301, -38, 288},
        {EQ_HIGH_SHELF,10000, -16,  70}
    }},
    {-64, 10, {                       /* HD599 Crin */
        {EQ_LOW_SHELF,   105,  10,  70},
        {EQ_PEAK,         22,  48, 136},
        {EQ_PEAK,        141, -28,  54},
        {EQ_PEAK,       1762,  38, 257},
        {EQ_PEAK,       2456,  25, 600},
        {EQ_PEAK,       3017, -29, 477},
        {EQ_PEAK,       5509, -26, 243},
        {EQ_PEAK,       6684,  23, 443},
        {EQ_PEAK,       9108,  62, 273},
        {EQ_HIGH_SHELF,10000,   5,  70}
    }}
};
