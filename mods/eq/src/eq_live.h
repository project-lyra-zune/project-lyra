#ifndef EQ_LIVE_H
#define EQ_LIVE_H

#ifndef __ASSEMBLER__
#include <stddef.h>

enum {
    EQ_LIVE_MAGIC = 0x45514c31,
    EQ_LIVE_BYTES = 8192,
    EQ_LIVE_FRAMES = 2048,
    EQ_LIVE_MAP_BYTES = 20480,
    EQ_LIVE_PHYS_FIRST = 0x06000000,
    EQ_LIVE_PHYS_END = 0x08000000,
    EQ_LIVE_WAIT_US = 24000,
    EQ_LIVE_WAIT_44100_US = 38000,
    EQ_LIVE_WAIT_48000_US = 34000,
    EQ_LIVE_WAIT_EMPTY_US = 8000,
    EQ_LIVE_BLEND_FRAMES = 128,
    EQ_LIVE_MISS_SLOTS = 64
};

#define EQ_LIVE_DRAM_ALIAS 0x90000000u

enum EqLiveMode { EQ_LIVE_OFF, EQ_LIVE_ON, EQ_LIVE_STOP };
enum EqLiveInstall {
    EQ_LIVE_PENDING, EQ_LIVE_BOUND, EQ_LIVE_NO_MIXER, EQ_LIVE_AMBIGUOUS, EQ_LIVE_UNHOOKED
};

typedef union {
    unsigned words[EQ_LIVE_BYTES / sizeof(unsigned)];
    short samples[EQ_LIVE_FRAMES * 2];
} EqLivePcm;

typedef struct {
    unsigned magic, phys;
} EqLiveArgs;

typedef struct {
    unsigned seq, at_us, age_us, pickup_us, budget_us, special;
} EqLiveMiss;

/* One mailbox. AVP owns request/dry until publication, then CE owns wet
   until completion. On a timeout AVP leaves the mailbox alone until CE
   acknowledges, even though the original DMA submission goes ahead dry. */
typedef struct {
    unsigned magic, mode;                          /* CE */
    unsigned install, mixer_phys, stock_publish;  /* AVP */
    unsigned request, previous_applied, rate;      /* AVP, published by request */
    unsigned complete, rendered;                   /* CE, published by complete */
    unsigned calls, eligible, last_bytes, last_rate;
    unsigned applied, dry, timed_out, busy, bad_format, bad_slot, dma_failed;
    unsigned special_calls, special_offset, call_output;
    unsigned hook_publish, hook_special, active_mixer, publish_word, special_word;
    unsigned observer_rc, ring_steps, alt_ring_steps;
    EqLivePcm dry_pcm, wet_pcm;
    unsigned patched_publish, patched_special;      /* AVP, attach readback */
    unsigned wait_count, wait_total_us, short_waits, dry_on;
    short blend_original[EQ_LIVE_BLEND_FRAMES * 2]; /* AVP only */
    unsigned extended_waits, short_timeouts;
    unsigned claimed;                              /* CE, set before copy-in */
    unsigned pickup_seq, pickup_us;                 /* AVP, first observed claim */
    unsigned avp_clock_us, mixer_changes, last_path;
    unsigned miss_write, miss_read, miss_dropped;
    EqLiveMiss misses[EQ_LIVE_MISS_SLOTS];
    unsigned skipped_blocks, discontinuities;      /* AVP, snapshots published by request */
    unsigned bypass_done_seq;                      /* CE, published by complete */
} EqLivePage;

typedef char EqLiveLayout[
    sizeof(unsigned) == 4 && sizeof(EqLiveArgs) == 8
    && offsetof(EqLivePage, dry_pcm) == 128
    && sizeof(EqLivePcm) == EQ_LIVE_BYTES
    && sizeof(EqLivePage) <= EQ_LIVE_MAP_BYTES ? 1 : -1];

static __inline int eq_live_span(unsigned phys, unsigned bytes)
{
    return phys >= EQ_LIVE_PHYS_FIRST && phys <= EQ_LIVE_PHYS_END - bytes;
}

static __inline int eq_live_rate(unsigned rate)
{
    return rate == 44100 || rate == 48000;
}

void eq_live_copy(volatile unsigned *dst, const volatile unsigned *src);

#endif
#endif
