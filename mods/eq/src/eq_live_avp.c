#include "eq_live.h"

/* nvddk_audiomixer_core.axf 4.5.114. Function offsets are LOAD RVAs
   including the Thumb bit. Object offsets are relative to mixer/I2S base. */
enum {
    MIXER_BYTES = 0x3c10, MIXER_OUT = 0x40, MIXER_RATE = 0x3bc0,
    OUT_PUBLISH = 0x14, OUT_SPECIAL = 0x3c, OUT_PRIVATE = 0x40, OUT_DEVICE = 0x44,
    CORE_GET = 0x1d89, CORE_PUBLISH = 0x1f47, CORE_SPECIAL = 0x2031,
    CORE_MIXER_PTR = 0xa314, CORE_SLEEP = 0x6739, CORE_THREAD_CREATE = 0x6743,
    I2S_BYTES = 0x278, I2S_MIXER = 0x0c, I2S_SLOTS = 0x28, I2S_BLOCK = 0x2c,
    I2S_DMA_QUEUED = 0x54, I2S_WRITE = 0x60, I2S_READ = 0x64, I2S_ALT_WRITE = 0x184,
    I2S_FIRST_SLOT = 0x78, I2S_STRIDE = 0x1c,
    SLOT_VA = 4, SLOT_IN_USE = 0x0c,
    STREAM_FIRST = 0x1238, STREAM_STRIDE = 0x4d8, STREAM_COUNT = 8,
    BUFFER_FIRST = 0x38, BUFFER_STRIDE = 0x3c, BUFFER_COUNT = 16,
    BUFFER_PHYS = 0x28, BUFFER_VA = 0x2c,
    MAILBOX_POLL_US = 32, SHORT_BLEND_FRAMES = 32, SUBMIT_MARGIN_US = 1000
};

typedef unsigned (*Publish)(void *output, unsigned bytes);
typedef unsigned (*PublishSpecial)(void *output, unsigned bytes, unsigned offset);
typedef void (*SleepMs)(unsigned ms);
typedef unsigned (*ThreadCreate)(void (*entry)(void *), void *arg, void **handle);

enum AudioTail { TAIL_NONE, TAIL_WET, TAIL_FALLBACK, TAIL_DRY };

static volatile EqLivePage *page;
static unsigned mixer;
static Publish stock;
static PublishSpecial stock_special;
static enum AudioTail tail_kind;
static unsigned tail_rate, tail_slot, tail_submit_us;
static unsigned request_start;
static unsigned skipped_blocks, discontinuities;
static int tail[2];

static volatile unsigned *word(unsigned base, unsigned offset)
{
    return (volatile unsigned *)(size_t)(base + offset);
}

static int alias_span(unsigned addr, unsigned bytes)
{
    return !(addr & 3u) && eq_live_span(addr - EQ_LIVE_DRAM_ALIAS, bytes);
}

#ifdef EQ_LIVE_HOST_TEST
unsigned timer_us(void);
#else
static unsigned timer_us(void)
{
    return *word(0x60005010u, 0);
}
#endif

static unsigned i2s_context(unsigned output, unsigned owner)
{
    unsigned i2s = *word(output, OUT_PRIVATE);
    if (*word(output, OUT_DEVICE) != 1 || !alias_span(i2s, I2S_BYTES)
        || *word(i2s, I2S_MIXER) != owner
        || *word(i2s, I2S_BLOCK) != EQ_LIVE_BYTES || *word(i2s, I2S_SLOTS) != 3)
        return 0;
    return i2s;
}

static int mixer_matches(unsigned candidate, unsigned *core)
{
    unsigned output = candidate + MIXER_OUT;
    unsigned get = *word(output, 0);
    unsigned base = get - CORE_GET;
    unsigned code = base + EQ_LIVE_DRAM_ALIAS;
    if ((base & 15u) || !eq_live_span(base, 0xa42c)
        || *word(output, OUT_PUBLISH) != base + CORE_PUBLISH
        || *word(output, OUT_SPECIAL) != base + CORE_SPECIAL
        || *word(candidate, 0x3e8) != base + 0x5331
        || *word(candidate, 0x3ec) != base + 0x5db5
        || *word(candidate, 0x3f0) != base + 0x57a9
        || *word(code, 0x2c4c) != 0x2400b510u || *word(code, 0x2c50) != 0xd0072800u
        || *word(code, 0x3778) != 0x002a0033u || *word(code, 0x377c) != 0x00200039u
        || *word(base, CORE_MIXER_PTR) != candidate
        || !i2s_context(output, candidate))
        return 0;
    *core = base;
    return 1;
}

static unsigned special_buffer(unsigned offset)
{
    unsigned stream, buffer;
    for (stream = STREAM_FIRST; stream < STREAM_FIRST + STREAM_COUNT * STREAM_STRIDE;
         stream += STREAM_STRIDE) {
        for (buffer = stream + BUFFER_FIRST; buffer < stream + BUFFER_FIRST + BUFFER_COUNT * BUFFER_STRIDE;
             buffer += BUFFER_STRIDE) {
            if (offset == buffer)
                return mixer + offset;
        }
    }
    return 0;
}

static unsigned publish_pcm(void *out, unsigned bytes);
static unsigned publish_special(void *out, unsigned bytes, unsigned offset);

static unsigned submit_pcm(void *out, unsigned bytes, unsigned offset, int special)
{
    return special ? stock_special(out, bytes, offset) : stock(out, bytes);
}

static int dma_accepted(unsigned result, unsigned i2s, unsigned index, unsigned slot)
{
    return result || *word(i2s, I2S_WRITE) != index || *word(slot, SLOT_IN_USE);
}

/* Use the dry prefix as the level reference and shorten the bridge when
   holding the previous sample would overshoot. Frame zero stays continuous. */
static void blend_prefix(volatile short *pcm, const volatile short *dry)
{
    unsigned i, source_peak = 0, blend_peak = 0;
    unsigned long long source_power = 0, blend_power = 0;
    for (i = 0; i < EQ_LIVE_BLEND_FRAMES * 2; ++i) {
        int sample = pcm[i];
        int reference = dry[i];
        int mix = (int)(i / 2);
        int blend = (tail[i & 1] * (EQ_LIVE_BLEND_FRAMES - mix) + sample * mix) / EQ_LIVE_BLEND_FRAMES;
        unsigned a = reference < 0 ? -reference : reference;
        unsigned b = blend < 0 ? -blend : blend;
        if (a > source_peak)
            source_peak = a;
        if (b > blend_peak)
            blend_peak = b;
        source_power += (unsigned)(reference * reference);
        blend_power += (unsigned)(blend * blend);
        page->blend_original[i] = (short)sample;
        pcm[i] = (short)blend;
    }
    if (blend_peak > source_peak || blend_power > source_power) {
        for (i = 0; i < SHORT_BLEND_FRAMES * 2; ++i) {
            int mix = (int)(i / 2);
            pcm[i] = (short)((tail[i & 1] * (SHORT_BLEND_FRAMES - mix)
                             + page->blend_original[i] * mix) / SHORT_BLEND_FRAMES);
        }
        for (; i < EQ_LIVE_BLEND_FRAMES * 2; ++i)
            pcm[i] = page->blend_original[i];
    }
}

static void remember_tail(enum AudioTail kind, unsigned rate, int left, int right,
                          unsigned slot, unsigned submit_us)
{
    tail_kind = kind;
    tail_rate = rate;
    tail[0] = left;
    tail[1] = right;
    tail_slot = slot;
    tail_submit_us = submit_us;
}

static unsigned wait_budget(unsigned i2s, unsigned queued, unsigned rate, unsigned start)
{
    unsigned full = rate == 44100 ? EQ_LIVE_WAIT_44100_US : EQ_LIVE_WAIT_48000_US;
    unsigned index, age;
    /* One full slot behind the active DMA gives ~8 ms of margin at either rate. */
    if (queued == 2)
        return full;
    if (queued == 1 && tail_kind != TAIL_NONE && tail_rate == rate) {
        index = *word(i2s, I2S_READ);
        age = start - tail_submit_us;
        /* Subtract the slot's entire age and reserve time for copy/submit. */
        if (index < 3
            && tail_slot == i2s + I2S_FIRST_SLOT + index * I2S_STRIDE
            && *word(tail_slot, SLOT_IN_USE)) {
            full -= SUBMIT_MARGIN_US;
            full = age < full ? full - age : 0;
            if (full > EQ_LIVE_WAIT_US)
                ++page->extended_waits;
            else
                ++page->short_waits;
            return full;
        }
    }
    ++page->short_waits;
    return queued ? EQ_LIVE_WAIT_US : EQ_LIVE_WAIT_EMPTY_US;
}

static unsigned poll_elapsed(unsigned start, unsigned waited, unsigned limit)
{
    unsigned last_poll = waited;
    do {
        waited = timer_us() - start;
    } while (waited < limit && waited - last_poll < MAILBOX_POLL_US);
    return waited;
}

static void record_miss(unsigned seq, unsigned now, unsigned budget, int special)
{
    unsigned write = page->miss_write;
    volatile EqLiveMiss *miss;
    page->avp_clock_us = now;
    if (write - page->miss_read >= EQ_LIVE_MISS_SLOTS) {
        ++page->miss_dropped;
        return;
    }
    miss = &page->misses[write % EQ_LIVE_MISS_SLOTS];
    miss->seq = seq;
    miss->at_us = now;
    miss->age_us = now - request_start;
    miss->pickup_us = page->pickup_seq == seq ? page->pickup_us : 0;
    miss->budget_us = budget;
    miss->special = special;
    page->miss_write = write + 1;
}

static unsigned process_publish(void *out, unsigned bytes, unsigned offset, int special)
{
    unsigned output = (unsigned)(size_t)out;
    volatile unsigned *pcm;
    volatile short *samples;
    unsigned rate, mode, i2s, index, slot, buffer, phys, va, seq, start, result;
    unsigned queued, budget, waited, submit_us;
    int left, right, bridge;
    page->call_output = output;
    page->last_path = special ? 2 : 1;
    if (special) {
        ++page->special_calls;
        page->special_offset = offset;
    } else {
        ++page->calls;
    }
    if (output != mixer + MIXER_OUT)
        goto stock_submit;

    mode = page->mode;
    if (mode == EQ_LIVE_STOP) {
        if (*word(output, OUT_PUBLISH) == (unsigned)(size_t)publish_pcm)
            *word(output, OUT_PUBLISH) = (unsigned)(size_t)stock;
        if (*word(output, OUT_SPECIAL) == (unsigned)(size_t)publish_special)
            *word(output, OUT_SPECIAL) = (unsigned)(size_t)stock_special;
        page->install = EQ_LIVE_UNHOOKED;
        goto stock_submit;
    }

    rate = *word(mixer, MIXER_RATE);
    page->last_bytes = bytes;
    page->last_rate = rate;
    if (bytes != EQ_LIVE_BYTES || !eq_live_rate(rate)) {
        ++page->bad_format;
        goto dry;
    }
    i2s = i2s_context(output, mixer);
    index = i2s ? *word(i2s, I2S_WRITE) : 3;
    if (index >= 3) {
        ++page->bad_slot;
        goto dry;
    }
    slot = i2s + I2S_FIRST_SLOT + index * I2S_STRIDE;
    if (special) {
        /* 0x377c mixes into this buffer. 0x2082 submits its physical address. */
        buffer = special_buffer(offset);
        if (!buffer) {
            ++page->bad_slot;
            goto dry;
        }
        phys = *word(buffer, BUFFER_PHYS);
        va = *word(buffer, BUFFER_VA);
    } else {
        phys = *word(slot, 0);
        va = *word(slot, SLOT_VA);
    }
    if (*word(slot, SLOT_IN_USE) || !alias_span(va, EQ_LIVE_BYTES)
        || phys != va - EQ_LIVE_DRAM_ALIAS) {
        ++page->bad_slot;
        goto dry;
    }
    ++page->eligible;
    pcm = word(va, 0);
    samples = (volatile short *)pcm;
    queued = *word(i2s, I2S_DMA_QUEUED);
    if (tail_rate != rate)
        tail_kind = TAIL_NONE;
    if (mode != EQ_LIVE_ON)
        goto dry_valid;
    if (!queued)
        tail_kind = TAIL_NONE;

    seq = page->request;
    start = timer_us();
    budget = wait_budget(i2s, queued, rate, start);
    if (page->complete != seq && budget > EQ_LIVE_WAIT_EMPTY_US) {
        unsigned limit = budget - EQ_LIVE_WAIT_EMPTY_US;
        waited = 0;
        while (page->complete != seq && page->mode == EQ_LIVE_ON && waited < limit)
            waited = poll_elapsed(start, waited, limit);
    }
    if (page->mode != EQ_LIVE_ON)
        goto dry_valid;
    if (page->complete != seq) {
        ++page->busy;
        ++skipped_blocks;
        record_miss(seq, timer_us(), budget < 2000 ? budget : 0, special);
        goto dry_valid;
    }
    if (!++seq)
        ++seq;
    if (budget < 2000) {
        ++skipped_blocks;
        request_start = start;
        record_miss(seq, start, budget, special);
        goto dry_valid;
    }
    eq_live_copy(page->dry_pcm.words, pcm);
    page->rate = rate;
    page->pickup_seq = 0;
    page->skipped_blocks = skipped_blocks;
    page->discontinuities = discontinuities;
    request_start = timer_us();
    page->request = seq;
    waited = timer_us() - start;
    do {
        if (page->mode != EQ_LIVE_ON)
            goto dry_valid;
        if (page->pickup_seq != seq && page->claimed == seq) {
            page->pickup_us = start + waited - request_start;
            page->pickup_seq = seq;
        }
        if (waited >= budget || page->complete == seq)
            break;
        /* Poll the local timer between mailbox reads to limit DRAM traffic. */
        waited = poll_elapsed(start, waited, budget);
    } while (1);
    page->wait_total_us += waited;
    ++page->wait_count;
    if (page->complete != seq) {
        ++page->timed_out;
        record_miss(seq, start + waited, budget, special);
        if (budget <= EQ_LIVE_WAIT_US)
            ++page->short_timeouts;
        goto dry_valid;
    }
    if (page->rendered != seq)
        goto dry_valid;

    left = page->wet_pcm.samples[EQ_LIVE_FRAMES * 2 - 2];
    right = page->wet_pcm.samples[EQ_LIVE_FRAMES * 2 - 1];
    eq_live_copy(pcm, page->wet_pcm.words);
    if (tail_kind == TAIL_FALLBACK)
        blend_prefix(samples, page->dry_pcm.samples);
    submit_us = timer_us();
    result = submit_pcm(out, bytes, offset, special);
    if (dma_accepted(result, i2s, index, slot)) {
        enum AudioTail kind = page->bypass_done_seq == seq ? TAIL_DRY : TAIL_WET;
        remember_tail(kind, rate, left, right, slot, submit_us);
        page->previous_applied = seq;
        ++page->applied;
    } else {
        /* Stock did not take the DMA slot. Restore its exact dry contents. */
        eq_live_copy(pcm, page->dry_pcm.words);
        ++page->dma_failed;
        ++discontinuities;
        page->previous_applied = 0;
    }
    goto finished;

dry_valid:
    mode = page->mode;
    bridge = mode != EQ_LIVE_STOP && tail_kind == TAIL_WET;
    left = samples[EQ_LIVE_FRAMES * 2 - 2];
    right = samples[EQ_LIVE_FRAMES * 2 - 1];
    if (bridge)
        blend_prefix(samples, samples);
    page->previous_applied = 0;
    ++page->dry;
    if (mode == EQ_LIVE_ON)
        ++page->dry_on;
    submit_us = timer_us();
    result = submit_pcm(out, bytes, offset, special);
    if (!dma_accepted(result, i2s, index, slot)) {
        if (bridge) {
            unsigned i;
            for (i = 0; i < EQ_LIVE_BLEND_FRAMES * 2; ++i)
                samples[i] = page->blend_original[i];
        }
        if (mode == EQ_LIVE_ON || bridge) {
            ++page->dma_failed;
            ++discontinuities;
        }
    } else if (mode == EQ_LIVE_ON) {
        remember_tail(TAIL_FALLBACK, rate, left, right, slot, submit_us);
    } else {
        tail_kind = TAIL_NONE;
    }
    if (mode != EQ_LIVE_ON && !bridge)
        tail_kind = TAIL_NONE;
    goto finished;

dry:
    tail_kind = TAIL_NONE;
    page->previous_applied = 0;
    ++page->dry;
    if (page->mode == EQ_LIVE_ON) {
        ++page->dry_on;
        ++discontinuities;
    }
stock_submit:
    result = submit_pcm(out, bytes, offset, special);
finished:
    page->avp_clock_us = timer_us();
    return result;
}

static unsigned publish_pcm(void *out, unsigned bytes)
{
    return process_publish(out, bytes, 0, 0);
}

static unsigned publish_special(void *out, unsigned bytes, unsigned offset)
{
    return process_publish(out, bytes, offset, 1);
}

static unsigned read_dispatch(unsigned base)
{
    unsigned active = *word(base, CORE_MIXER_PTR);
    unsigned output = active + MIXER_OUT;
    if (page->active_mixer != active) {
        ++page->mixer_changes;
        page->active_mixer = active;
    }
    if (!alias_span(active, MIXER_BYTES)) {
        page->publish_word = page->special_word = 0;
        return 0;
    }
    page->publish_word = *word(output, OUT_PUBLISH);
    page->special_word = *word(output, OUT_SPECIAL);
    return i2s_context(output, active);
}

#ifndef EQ_LIVE_HOST_TEST
/* Sample the live AVP singleton even if neither hook runs. Index changes
   corroborate DMA progress independently of the wrapper counters. */
static void observe_dispatch(void *arg)
{
    unsigned base = (unsigned)(size_t)arg;
    SleepMs sleep_ms = (SleepMs)(size_t)(base + CORE_SLEEP);
    unsigned i2s, previous_i2s = 0, idx, alt, previous_idx = 0, previous_alt = 0;
    while (page->mode != EQ_LIVE_STOP) {
        i2s = read_dispatch(base);
        page->avp_clock_us = timer_us();
        if (i2s) {
            idx = *word(i2s, I2S_WRITE);
            alt = *word(i2s, I2S_ALT_WRITE);
            if (i2s == previous_i2s) {
                page->ring_steps += idx != previous_idx;
                page->alt_ring_steps += alt != previous_alt;
            }
            previous_idx = idx;
            previous_alt = alt;
        }
        previous_i2s = i2s;
        sleep_ms(17);
    }
}
#endif

/* NvRm attach RPC. The stock carveout normally page-aligns the mixer as
   seen in the saved traces. Candidate checks run before any slot write. */
unsigned EqProbeAttach(unsigned reason, const EqLiveArgs *args, unsigned bytes)
{
    unsigned va, found = 0, base = 0, target, output;
    if (reason)
        return 0;
    if (!args || bytes != sizeof(*args) || args->magic != EQ_LIVE_MAGIC
        || (args->phys & 4095) || !eq_live_span(args->phys, EQ_LIVE_MAP_BYTES))
        return 4;
    page = (volatile EqLivePage *)(size_t)(args->phys + EQ_LIVE_DRAM_ALIAS);
    if (page->magic != EQ_LIVE_MAGIC)
        return 4;

    for (va = EQ_LIVE_DRAM_ALIAS + EQ_LIVE_PHYS_FIRST;
         va <= EQ_LIVE_DRAM_ALIAS + EQ_LIVE_PHYS_END - MIXER_BYTES; va += 4096) {
        if (!mixer_matches(va, &target))
            continue;
        if (found) {
            page->install = EQ_LIVE_AMBIGUOUS;
            return 4;
        }
        found = va;
        base = target;
    }
    output = found + MIXER_OUT;
    if (!found || *word(base, CORE_MIXER_PTR) != found
        || *word(output, OUT_PUBLISH) != base + CORE_PUBLISH
        || *word(output, OUT_SPECIAL) != base + CORE_SPECIAL) {
        page->install = EQ_LIVE_NO_MIXER;
        return 4;
    }

    mixer = found;
    tail_kind = TAIL_NONE;
    stock = (Publish)(size_t)(base + CORE_PUBLISH);
    stock_special = (PublishSpecial)(size_t)(base + CORE_SPECIAL);
    page->mixer_phys = found - EQ_LIVE_DRAM_ALIAS;
    page->stock_publish = base + CORE_PUBLISH;
    page->hook_publish = (unsigned)(size_t)publish_pcm;
    page->hook_special = (unsigned)(size_t)publish_special;
    *word(output, OUT_PUBLISH) = page->hook_publish;
    *word(output, OUT_SPECIAL) = page->hook_special;
    page->patched_publish = *word(output, OUT_PUBLISH);
    page->patched_special = *word(output, OUT_SPECIAL);
    read_dispatch(base);
    page->install = EQ_LIVE_BOUND;
#ifndef EQ_LIVE_HOST_TEST
    {
        unsigned code = base + EQ_LIVE_DRAM_ALIAS;
        void *thread = 0;
        ThreadCreate create = (ThreadCreate)(size_t)(base + CORE_THREAD_CREATE);
        page->observer_rc = ~0u;
        if (*word(code, CORE_SLEEP - 1) == 0xdf68b510u
            && (*word(code, CORE_THREAD_CREATE - 3) >> 16) == 0xb510u
            && (*word(code, CORE_THREAD_CREATE + 1) & 0xffffu) == 0xdfcfu)
            page->observer_rc = create(observe_dispatch, (void *)(size_t)base, &thread);
    }
#endif
    return 0;
}
