#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <sys/mman.h>

#define EQ_LIVE_HOST_TEST
#include "../src/eq_live_avp.c"

enum {
    CORE = 0x06111a40,
    MIXER = 0x96090000u,
    OUTPUT = MIXER + MIXER_OUT,
    I2S = 0x9609fdc0u,
    PCM = 0x960a0038u,
    SPECIAL_PCM = 0x960b0038u,
    SPECIAL_OFFSET = STREAM_FIRST + BUFFER_FIRST + BUFFER_STRIDE,
    MAILBOX = 0x06020000
};

static unsigned ticks, submit_result, submit_wet, submit_advance, submitted_offset;
static unsigned complete_at, complete_only_seq, mode_off_at, expected_bridge;
static int complete_request, claim_request, constant_fixture, complete_bypass;
static int dry_tail_level = 100;

static unsigned stereo_pair(int left)
{
    return (unsigned)(unsigned short)-left << 16 | (unsigned short)left;
}

static unsigned fixture_word(unsigned i, int wet)
{
    if (constant_fixture) {
        int sample = i == EQ_LIVE_FRAMES - 1 ? dry_tail_level : 1000;
        return stereo_pair(wet ? sample / 2 : sample);
    }
    return wet ? ~i : i;
}

unsigned timer_us(void)
{
    unsigned i;
    ticks += 1000;
    if (mode_off_at && ticks >= mode_off_at)
        page->mode = EQ_LIVE_OFF;
    if (claim_request && page->complete != page->request)
        page->claimed = page->request;
    if (complete_request && ticks >= complete_at && page->complete != page->request
        && (!complete_only_seq || page->request == complete_only_seq)) {
        for (i = 0; i < EQ_LIVE_BYTES / sizeof(unsigned); ++i)
            page->wet_pcm.words[i] = fixture_word(i, !complete_bypass);
        page->rendered = page->request;
        page->bypass_done_seq = complete_bypass ? page->request : 0;
        page->complete = page->request;
    }
    return ticks;
}

void eq_live_copy(volatile unsigned *dst, const volatile unsigned *src)
{
    unsigned i;
    for (i = 0; i < EQ_LIVE_BYTES / sizeof(unsigned); ++i)
        dst[i] = src[i];
}

static unsigned submit_from(void *output, unsigned bytes, unsigned va)
{
    unsigned i;
    assert((size_t)output == OUTPUT && bytes == EQ_LIVE_BYTES);
    for (i = 0; i < EQ_LIVE_FRAMES; ++i) {
        unsigned sample = *word(va, i * sizeof(unsigned));
        if (expected_bridge && i < EQ_LIVE_BLEND_FRAMES) {
            int level = (int)expected_bridge, target = submit_wet ? 500 : 1000;
            int want = (level * (EQ_LIVE_BLEND_FRAMES - (int)i) + target * (int)i) / EQ_LIVE_BLEND_FRAMES;
            assert(sample == stereo_pair(want));
        } else {
            assert(sample == fixture_word(i, submit_wet));
        }
    }
    if (submit_advance)
        *word(I2S, I2S_WRITE) = 1;
    return submit_result;
}

static unsigned submit(void *output, unsigned bytes)
{
    return submit_from(output, bytes, PCM);
}

static unsigned submit_special(void *output, unsigned bytes, unsigned offset)
{
    submitted_offset = offset;
    return submit_from(output, bytes, SPECIAL_PCM);
}

static void fill_slot(unsigned va)
{
    unsigned i;
    for (i = 0; i < EQ_LIVE_BYTES / sizeof(unsigned); ++i)
        *word(va, i * sizeof(unsigned)) = fixture_word(i, 0);
    *word(I2S, I2S_WRITE) = 0;
}

int main(void)
{
    EqLiveArgs args = {EQ_LIVE_MAGIC, MAILBOX};
    size_t origin = EQ_LIVE_DRAM_ALIAS + EQ_LIVE_PHYS_FIRST;
    size_t span = EQ_LIVE_PHYS_END - EQ_LIVE_PHYS_FIRST;
    unsigned code = CORE + EQ_LIVE_DRAM_ALIAS, seq;
    size_t core_data = (CORE + CORE_MIXER_PTR) & ~4095u;
    void *output = (void *)(size_t)OUTPUT;
    void *backing = mmap((void *)origin, span, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    assert(backing == (void *)origin);
    assert(mmap((void *)core_data, 4096, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == (void *)core_data);

    *word(MAILBOX + EQ_LIVE_DRAM_ALIAS, 0) = EQ_LIVE_MAGIC;
    assert(EqProbeAttach(0, &args, sizeof(args)) == 4);
    assert(page->install == EQ_LIVE_NO_MIXER);
    *word(OUTPUT, 0) = CORE + CORE_GET;
    *word(OUTPUT, OUT_PUBLISH) = CORE + CORE_PUBLISH;
    *word(OUTPUT, OUT_SPECIAL) = CORE + CORE_SPECIAL;
    *word(OUTPUT, OUT_PRIVATE) = I2S;
    *word(OUTPUT, OUT_DEVICE) = 1;
    *word(MIXER, 0x3e8) = CORE + 0x5331;
    *word(MIXER, 0x3ec) = CORE + 0x5db5;
    *word(MIXER, 0x3f0) = CORE + 0x57a9;
    *word(MIXER, MIXER_RATE) = 44100;
    *word(code, 0x2c4c) = 0x2400b510;
    *word(code, 0x2c50) = 0xd0072800;
    *word(code, 0x3778) = 0x002a0033;
    *word(code, 0x377c) = 0x00200039;
    *word(I2S, I2S_MIXER) = MIXER;
    *word(I2S, I2S_SLOTS) = 3;
    *word(I2S, I2S_BLOCK) = EQ_LIVE_BYTES;
    *word(I2S, I2S_FIRST_SLOT) = PCM - EQ_LIVE_DRAM_ALIAS;
    *word(I2S, I2S_FIRST_SLOT + SLOT_VA) = PCM;
    assert(EqProbeAttach(0, &args, sizeof(args)) == 4);
    assert(page->install == EQ_LIVE_NO_MIXER);
    *word(CORE, CORE_MIXER_PTR) = MIXER;
    assert(EqProbeAttach(0, &args, sizeof(args)) == 0);
    assert(page->install == EQ_LIVE_BOUND && page->stock_publish == CORE + CORE_PUBLISH);
    assert(*word(OUTPUT, OUT_PUBLISH) == (unsigned)(size_t)publish_pcm);
    assert(*word(OUTPUT, OUT_SPECIAL) == (unsigned)(size_t)publish_special);
    assert(page->active_mixer == MIXER && page->publish_word == page->hook_publish
           && page->special_word == page->hook_special);
    assert(page->patched_publish == page->hook_publish && page->patched_special == page->hook_special);
    stock = submit;
    stock_special = submit_special;

    /* OFF leaves the original block and mailbox untouched. */
    fill_slot(PCM);
    submit_result = EQ_LIVE_BYTES;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == EQ_LIVE_BYTES);
    assert(page->dry == 1 && page->eligible == 1 && page->request == 0);

    /* ON commits a matching result once. */
    page->mode = EQ_LIVE_ON;
    complete_request = claim_request = submit_wet = 1;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == EQ_LIVE_BYTES);
    assert(page->applied == 1 && page->previous_applied == page->request);
    assert(page->last_path == 1 && page->pickup_seq == page->request && page->pickup_us > 0);

    /* Failed enqueue restores dry, including zero result with no slot advance. */
    fill_slot(PCM);
    submit_result = 0;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == 0);
    assert(page->dma_failed == 1 && !page->previous_applied && *word(PCM, 0) == 0);

    /* Zero result with slot ownership transferred must never restore dry. */
    submit_advance = 1;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == 0);
    assert(page->applied == 2 && *word(PCM, 0) == ~0u);
    assert(page->discontinuities == 1 && page->skipped_blocks == 0);

    /* A late result does not overwrite its original block or the next one. */
    fill_slot(PCM);
    submit_advance = complete_request = submit_wet = 0;
    submit_result = EQ_LIVE_BYTES;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == EQ_LIVE_BYTES);
    seq = page->request;
    assert(page->timed_out == 1 && page->applied == 2);
    assert(page->miss_write == 1 && page->misses[0].seq == seq
           && page->misses[0].age_us > 0 && page->misses[0].pickup_us > 0
           && page->misses[0].budget_us == EQ_LIVE_WAIT_EMPTY_US && !page->misses[0].special);
    assert(page->avp_clock_us == ticks && page->avp_clock_us >= page->misses[0].at_us);
    claim_request = 0;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == EQ_LIVE_BYTES);
    assert(page->request == seq && page->busy == 1);
    assert(page->skipped_blocks == 0);
    assert(page->miss_write == 2 && page->misses[1].seq == seq
           && page->misses[1].budget_us == 0 && page->misses[1].age_us >= page->misses[0].age_us);
    page->complete = page->rendered = seq;
    complete_request = submit_wet = 1;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == EQ_LIVE_BYTES);
    assert(page->request == seq + 1 && page->applied == 3);
    assert(page->skipped_blocks == 1 && page->discontinuities == 1);

    fill_slot(PCM);
    fill_slot(SPECIAL_PCM);
    *word(MIXER + SPECIAL_OFFSET, BUFFER_PHYS) = SPECIAL_PCM - EQ_LIVE_DRAM_ALIAS;
    *word(MIXER + SPECIAL_OFFSET, BUFFER_VA) = SPECIAL_PCM;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->applied == 4 && page->special_calls == 1 && page->special_offset == SPECIAL_OFFSET);
    assert(page->last_path == 2);
    assert(submitted_offset == SPECIAL_OFFSET && *word(PCM, 0) == 0);

    fill_slot(SPECIAL_PCM);
    submit_result = 0;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == 0);
    assert(page->dma_failed == 2 && *word(SPECIAL_PCM, 0) == 0 && *word(SPECIAL_PCM, 4) == 1);

    submit_wet = 0;
    submit_result = EQ_LIVE_BYTES;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET + 4) == EQ_LIVE_BYTES);
    assert(page->bad_slot == 1 && page->applied == 4 && submitted_offset == SPECIAL_OFFSET + 4);

    /* A 35 ms render fits the 44.1 kHz queue budget. At 48 kHz it is late. */
    constant_fixture = 1;
    *word(I2S, I2S_DMA_QUEUED) = 2;
    fill_slot(SPECIAL_PCM);
    complete_at = ticks + 36000;
    submit_wet = 1;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->applied == 5 && page->timed_out == 1);
    *word(MIXER, MIXER_RATE) = 48000;
    dry_tail_level = 1000;
    fill_slot(SPECIAL_PCM);
    complete_at = ticks + 36000;
    submit_wet = 0;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->timed_out == 2 && page->applied == 5);
    assert(page->previous_applied == 0 && page->complete == page->request);
    assert(page->misses[2].special && page->misses[2].pickup_us == 0);

    /* Recover wet from the last fallback sample, with a bounded stereo ramp. */
    fill_slot(SPECIAL_PCM);
    complete_at = 0;
    expected_bridge = 1000;
    submit_wet = 1;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->applied == 6);
    assert(page->skipped_blocks == 1 && page->discontinuities == 3);

    /* An unverified shallow queue retains the 24 ms cap. If stock rejects the smoothed
       dry buffer, restore it even while CE still owns the mailbox. */
    *word(I2S, I2S_DMA_QUEUED) = 1;
    dry_tail_level = 100;
    fill_slot(SPECIAL_PCM);
    complete_at = ticks + 50000;
    submit_wet = submit_result = 0;
    expected_bridge = 500;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == 0);
    assert(page->timed_out == 3 && page->dma_failed == 3 && page->complete != page->request);
    assert(page->short_timeouts == 2 && page->extended_waits == 0);
    assert(*word(SPECIAL_PCM, 0) == stereo_pair(1000));
    assert(*word(SPECIAL_PCM, (EQ_LIVE_BLEND_FRAMES - 1) * 4) == stereo_pair(1000));
    assert(page->dry_pcm.words[0] == stereo_pair(1000));

    submit_result = EQ_LIVE_BYTES;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->busy == 2 && page->dry_on == 6);
    assert(*word(SPECIAL_PCM, 0) == stereo_pair(500));
    expected_bridge = 0;

    /* A recent accepted block is still the sole queued slot. Finish its
       successor wet at 35 ms, which used to exceed the shallow cap. */
    page->complete = page->request;
    *word(MIXER, MIXER_RATE) = 44100;
    *word(I2S, I2S_DMA_QUEUED) = 0;
    fill_slot(PCM);
    complete_at = 0;
    submit_wet = submit_advance = 1;
    assert(publish_pcm(output, EQ_LIVE_BYTES) == EQ_LIVE_BYTES);
    *word(I2S, I2S_FIRST_SLOT + SLOT_IN_USE) = 1;
    *word(I2S, I2S_DMA_QUEUED) = 1;
    fill_slot(SPECIAL_PCM);
    *word(I2S, I2S_WRITE) = 1;
    complete_at = ticks + 36000;
    submit_advance = 0;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->applied == 8 && page->dry_on == 6 && page->extended_waits == 1);
    assert(page->timed_out == 3 && page->short_timeouts == 2);

    /* A fresh slot grants only its age-adjusted budget, with timer wrap. */
    remember_tail(TAIL_WET, 48000, 50, -50, I2S + I2S_FIRST_SLOT, ~0u - 1999);
    assert(wait_budget(I2S, 1, 48000, 1000) == 30000);
    assert(wait_budget(I2S, 1, 48000, 8000) == 23000);
    assert(wait_budget(I2S, 1, 48000, 23000) == 8000); /* age = 25000 */
    assert(wait_budget(I2S, 1, 48000, 33000) == 0);    /* age = 35000 */
    assert(wait_budget(I2S, 1, 44100, 1000) == EQ_LIVE_WAIT_US);
    remember_tail(TAIL_WET, 44100, 50, -50, I2S + I2S_FIRST_SLOT, 1000);
    assert(wait_budget(I2S, 1, 44100, 26000) == 12000);
    assert(wait_budget(I2S, 1, 44100, 36000) == 2000);
    assert(wait_budget(I2S, 0, 44100, 1000) == EQ_LIVE_WAIT_EMPTY_US);
    *word(I2S, I2S_READ) = 1;
    assert(wait_budget(I2S, 1, 44100, 1000) == EQ_LIVE_WAIT_US);
    *word(I2S, I2S_FIRST_SLOT + SLOT_IN_USE) = 0;

    /* Accept a result completed by the poll at the exact deadline. */
    *word(I2S, I2S_DMA_QUEUED) = 2;
    tail_kind = TAIL_NONE;
    fill_slot(SPECIAL_PCM);
    complete_at = ticks + 1000 + EQ_LIVE_WAIT_44100_US;
    submit_wet = 1;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->applied == 9 && page->timed_out == 3);

    /* The previous render clears during the bounded idle wait. Its successor
       can render wet, and the recovered wait does not count as a skip. */
    fill_slot(SPECIAL_PCM);
    seq = ++page->request;
    complete_at = ticks + 18000;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->request == seq + 1 && page->applied == 10 && page->busy == 2);
    assert(page->skipped_blocks == 2);

    /* Waiting for idle and rendering share the original deadline. */
    fill_slot(SPECIAL_PCM);
    seq = ++page->request;
    complete_only_seq = seq;
    complete_at = ticks + 28000;
    submit_wet = 0;
    expected_bridge = 50;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->request == seq + 1 && page->timed_out == 4 && page->busy == 2);
    assert(page->misses[5].budget_us == EQ_LIVE_WAIT_44100_US && page->misses[5].age_us <= 10000);
    page->complete = page->request;
    complete_only_seq = 0;

    /* OFF blends an existing wet tail and does not publish new work. */
    remember_tail(TAIL_WET, 44100, 50, -50, 0, 0);
    page->mode = EQ_LIVE_OFF;
    seq = page->request;
    fill_slot(SPECIAL_PCM);
    submit_result = 0;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == 0);
    assert(*word(SPECIAL_PCM, 0) == stereo_pair(1000) && tail_kind == TAIL_WET);
    submit_result = EQ_LIVE_BYTES;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->request == seq && tail_kind == TAIL_NONE);

    /* An OFF transition during the render wait also bridges to dry. */
    remember_tail(TAIL_WET, 44100, 50, -50, 0, 0);
    page->mode = EQ_LIVE_ON;
    fill_slot(SPECIAL_PCM);
    mode_off_at = ticks + 5000;
    complete_at = ticks + 10000;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->request == seq + 1 && page->mode == EQ_LIVE_OFF && tail_kind == TAIL_NONE);
    assert(page->timed_out == 4 && page->dry_on == 7);
    mode_off_at = expected_bridge = 0;

    fill_slot(SPECIAL_PCM);
    submit_wet = 0;
    /* Under 2 ms remains on the only queued slot. Publish stock without
       copying or opening another mailbox request. */
    page->mode = EQ_LIVE_ON;
    page->complete = seq = page->request;
    *word(I2S, I2S_DMA_QUEUED) = 1;
    *word(I2S, I2S_READ) = 0;
    *word(I2S, I2S_WRITE) = 1;
    *word(I2S, I2S_FIRST_SLOT + SLOT_IN_USE) = 1;
    remember_tail(TAIL_WET, 44100, 500, -500, I2S + I2S_FIRST_SLOT, ticks - 35000);
    page->dry_pcm.words[0] = 0x1234;
    expected_bridge = 500;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->request == seq && page->dry_pcm.words[0] == 0x1234 && page->timed_out == 4);
    assert(skipped_blocks == 3 && page->misses[6].budget_us == 1000);

    /* A completed bypass block ends in exact dry audio. The next OFF
       publish must preserve its own PCM, including its first sample. */
    expected_bridge = 0;
    fill_slot(SPECIAL_PCM);
    *word(I2S, I2S_FIRST_SLOT + SLOT_IN_USE) = 0;
    *word(I2S, I2S_DMA_QUEUED) = 0;
    complete_bypass = 1;
    complete_at = 0;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->previous_applied == page->bypass_done_seq && tail_kind == TAIL_DRY);
    page->mode = EQ_LIVE_OFF;
    fill_slot(SPECIAL_PCM);
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(tail_kind == TAIL_NONE);
    fill_slot(SPECIAL_PCM);

    /* An over-ceiling tail is continuous and uses the short bridge. */
    remember_tail(TAIL_WET, 48000, -32768, 32767, 0, 0);
    blend_prefix((volatile short *)(size_t)SPECIAL_PCM, (volatile short *)(size_t)SPECIAL_PCM);
    assert(*word(SPECIAL_PCM, 0) == 0x7fff8000u);
    assert(*word(SPECIAL_PCM, 16 * 4) == 0x3e0bc1f4u);
    assert(*word(SPECIAL_PCM, SHORT_BLEND_FRAMES * 4) == stereo_pair(1000));
    fill_slot(SPECIAL_PCM);
    page->mode = EQ_LIVE_STOP;
    assert(publish_special(output, EQ_LIVE_BYTES, SPECIAL_OFFSET) == EQ_LIVE_BYTES);
    assert(page->install == EQ_LIVE_UNHOOKED);
    assert(*word(OUTPUT, OUT_PUBLISH) == (unsigned)(size_t)submit);
    assert(*word(OUTPUT, OUT_SPECIAL) == (unsigned)(size_t)submit_special);

    /* A stalled CE consumer cannot make the producer overwrite unread records. */
    page->miss_read = page->miss_write = ~0u;
    for (seq = 1; seq <= EQ_LIVE_MISS_SLOTS; ++seq)
        record_miss(seq, ticks, EQ_LIVE_WAIT_US, 1);
    assert(page->miss_write == EQ_LIVE_MISS_SLOTS - 1
           && page->misses[EQ_LIVE_MISS_SLOTS - 1].seq == 1);
    record_miss(seq, ticks + 1, EQ_LIVE_WAIT_US, 1);
    assert(page->miss_dropped == 1 && page->misses[EQ_LIVE_MISS_SLOTS - 1].seq == 1);
    assert(page->avp_clock_us == ticks + 1);
    ++page->miss_read;
    record_miss(seq, ticks, EQ_LIVE_WAIT_US, 1);
    assert(page->miss_write == EQ_LIVE_MISS_SLOTS
           && page->misses[EQ_LIVE_MISS_SLOTS - 1].seq == seq);
    assert(munmap((void *)core_data, 4096) == 0);
    assert(munmap(backing, span) == 0);
    puts("EQ live AVP tests passed");
    return 0;
}
