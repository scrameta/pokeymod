/*
 * mod_loader.c - MOD loader with double-buffered pattern cache
 *
 */

#include <stdio.h>
#include <string.h>
#include "mod_format.h"
#include "mod_loader.h"
#include "mod_struct.h"
#include "pokeymax.h"
#include "pokeymax_hw.h"
#include "adpcm.h"
#include "cio_file.h"
#include "fifo_sio.h"
#ifdef __CC65__
#include "mod_pattern_bank_loader.h"
#endif

// TODO remove all printf

#define SECTOR_SIZE PATTERN_BUFFER

static uint8_t mod_file_open = 0;
static uint8_t default_legacy_bpm = DEFAULT_BPM;
static uint8_t default_timing_mode = MOD_TIMING_VBI;
static uint8_t fifo_allowed = 1;
static uint8_t copper_player = 1;

/* load_file() results besides 0 and 1 (error) */
#define LOAD_FIFO_FAILED 2u

#define sector_buf pattern_buffer      /* the patterns are loaded later */
static uint8_t adpcm_out[SECTOR_SIZE / 2];

uint8_t mod_row_buf[MOD_CHANNELS * 4];


static const ModLoadProgressPlugin *s_progress_plugin = 0;

static uint16_t read_be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

void mod_file_close(void)
{
    if (mod_file_open) { cio_close(); mod_file_open = 0; }
}

void mod_set_load_progress_plugin(const ModLoadProgressPlugin *plugin)
{
    s_progress_plugin = plugin;
}

void mod_set_legacy_tempo_pal(uint8_t pal)
{
    default_legacy_bpm = pal ? DEFAULT_BPM : 150u;
}

void mod_set_timer_timing(uint8_t enabled)
{
    default_timing_mode = enabled ? MOD_TIMING_TIMER : MOD_TIMING_VBI;
}


void mod_set_fifo_loading(uint8_t enabled)
{
    fifo_allowed = enabled;
}

void mod_set_copper_player(uint8_t enabled)
{
    copper_player = enabled;
}

static uint32_t frames(void)
{
    uint8_t hi, mid, lo;
    do {                                /* until the VBI wasn't in between */
        hi  = PEEK(RTCLOK - 2u);
        mid = PEEK(RTCLOK - 1u);
        lo  = PEEK(RTCLOK);
    } while (lo != PEEK(RTCLOK));
    return ((uint32_t)hi << 16) | ((uint16_t)mid << 8) | lo;
}

/* -------------------------------------------------------
 * mod_load()
 * ------------------------------------------------------- */
static uint8_t load_file(const char *filename, uint8_t try_fifo);

uint8_t mod_load(const char *filename)
{
    uint8_t result = load_file(filename, fifo_allowed);
    if (result == LOAD_FIFO_FAILED) {
        printf("\nSIO FIFO: read error, starting again\n");
        result = load_file(filename, 0);
    }
    return result;
}

static uint8_t load_file(const char *filename, uint8_t try_fifo)
{
    uint8_t  fifo = 0;          /* the copper loads the samples (fifo_sio.h) */
    uint32_t ram_size;          /* PokeyMAX RAM for samples */
    uint32_t start_frame;
    uint8_t  i;
    uint8_t  hdr_buf[30];
    uint8_t  title[20];
    uint8_t  two[2];
    uint8_t  magic[4];
    uint32_t total_sample_bytes;
    uint8_t  total_samples_to_load;
    uint8_t  loaded_samples;
    uint32_t loaded_source_bytes;
    uint32_t loaded_stored_bytes;
    uint8_t  progress_started;
    uint8_t  had_status_output;

    uint32_t sample_data_offset;
    uint32_t total_stored_bytes;

    memset(&mod, 0, sizeof(mod));
    patterns_staged = 0;

    strncpy(mod.filename, filename, 64);

    mod_file_close();
    mod_file_open = cio_open(filename)==0;
    if (!mod_file_open) return 1;

    if (cio_read(title, 20) != 20) return 1;
    (void)title;

    total_sample_bytes = 0;
    total_samples_to_load = 0;
    for (i = 1; i <= MOD_MAX_SAMPLES; i++) {
        SampleInfo *si = &mod.samples[i];
        if (cio_read(hdr_buf, 30) != 30) return 1;
        si->length     = read_be16(hdr_buf + 22) * 2u;
        {
            uint8_t ft_raw = hdr_buf[24] & 0x0Fu;  /* 0..15, where 8..15 = -8..-1 */
            si->flags = (uint8_t)(ft_raw << 4);
        }
        si->volume     = (hdr_buf[25] > 64u) ? 64u : hdr_buf[25];
        si->loop_start = read_be16(hdr_buf + 26) * 2u;
        si->loop_len   = read_be16(hdr_buf + 28) * 2u;
        {
            uint8_t has_loop = (si->loop_len > 2u) ? 1u : 0u;
            if (has_loop && (si->loop_start + si->loop_len) > si->length)
                si->loop_len = si->length - si->loop_start;
            si->flags = (si->flags & 0xFCu) | (has_loop ? SI_STYPE_PCM_LOOP : SI_STYPE_PCM);
        }	
        if (si->length > 0u) {
            total_sample_bytes += si->length;
            total_samples_to_load++;
        }
    }

    if (cio_read(two, 2) != 2) return 1;
    mod.song_length = two[0];

    if (cio_read(mod.order_table, MOD_MAX_PATTERNS) != MOD_MAX_PATTERNS) return 1;
    if (cio_read(magic, 4) != 4) return 1;
    (void)magic;

    mod.num_patterns = 0;
    for (i = 0; i < mod.song_length; i++)
        if (mod.order_table[i] > mod.num_patterns)
            mod.num_patterns = mod.order_table[i];
    mod.num_patterns++;

    mod.pattern_data_offset = cio_tell();
    cio_note(&mod.pattern_bookmark);  // save position for pattern loader
    mod.pattern_data_size = (uint32_t)mod.num_patterns * (uint32_t)PAT_BYTES;

#ifdef __CC65__
    /* the DOS has read some of the file now, so its buffers can be told from free RAM */
    if (find_pattern_ram()) return 1;
#endif

    start_frame = frames();
    ram_size = POKEYMAX_RAM_SIZE;
    pokeymax_init();                    /* also stops the channels that the last MOD has left */
    if (try_fifo) {
        const char *why;
        if (cio_read(sector_buf, 256) != 256) return 1;
        why = fifo_open(mod.filename, &mod.pattern_bookmark, sector_buf, 256);
        if (why) {
            printf("No SIO FIFO: %s\n", why);
            if (fifo_in_folder) goto fifo_failed;
        } else {
            fifo = 1;
            printf("SIO FIFO, POKEY divisor %u\n", (unsigned)fifo_divisor());
        }
    }

    if (default_timing_mode != MOD_TIMING_VBI || !fifo_allowed || !copper_can_play()) copper_player = 0;
    /* the copper's program and buffers have the first 2K, to load or to play */
    if (fifo || copper_player) {
        pokeymax_ram_ptr = fifo_ram_base();
        ram_size -= pokeymax_ram_ptr;
    }

    /* ------------------------------------------------------------------
     * PASS 1: Plan compression and downsampling from header data only.
     *
     * Compute how much PokeyMAX RAM each sample will need, then decide
     * downsample factors up-front so the load loop never needs to retry.
     *
     * Priority order for downsampling (impact lowest first):
     *   1. Looped PCM samples (largest, can't use ADPCM, often pads/bass
     *      where quality loss is masked by the loop repetition).
     *   2. Large non-looped PCM samples (already ADPCM if eligible, so
     *      these are short ones or ones below the ADPCM threshold).
     * Within each tier, prefer larger samples first (more bytes saved).
     *
     * We never downsample ADPCM samples -- byte-skipping on ADPCM data
     * would produce gibberish.
     *
     * No disk I/O here: all decisions are from mod.samples[] headers.
     * ------------------------------------------------------------------ */
    {
        /* Step A: initialise per-sample plan fields assuming no compression,
         * then apply ADPCM to non-looped samples if RAM is exceeded.
         * ADPCM halves stored size and is preferred over downsampling as it
         * has lower quality impact.  Downsampling is applied in Step B only
         * if ADPCM alone is insufficient.
         * Downsampling is applied before encoding, so cost is:
         *   ADPCM: (length / downsample_factor + 1) / 2
         *   PCM:    length / downsample_factor
         * downsample_factor starts at 1 for all samples. */
        uint32_t needed = 0u;
        uint8_t  j;

        for (j = 1u; j <= MOD_MAX_SAMPLES; j++) {
            SampleInfo *si = &mod.samples[j];
	    /* Preserve header-derived finetune (bits 7:4) and sample type/loop (bits 1:0).
             * Pass 1 should only reset downsample planning (bits 3:2).
             */
            si->flags &= (uint8_t)~0x0Cu;
            if (si->length == 0u) continue;
            needed += (uint32_t)si->length;
        }

        /* Apply ADPCM to eligible samples if we exceed RAM.
         *
         * Looped samples are eligible too: we'll encode them as TWO ADPCM
         * blocks (attack [0..loop_start), loop body [loop_start..+loop_len)),
         * each from a fresh predictor state of (0, 0).  The hardware's
         * IRQ-on-end-of-sample drives syncreset for that channel, which
         * resets the ADPCM accumulator to (0, 0) on every wrap -- so each
         * iteration of the loop body decodes bit-identically to the
         * encoded reference.
         *
         * Stored cost:
         *   non-looped: (length + 1) / 2
         *   looped:     (loop_start + 1)/2 + (loop_len + 1)/2
         *
         * Any source bytes after loop_start+loop_len are discarded -- they
         * are dead data in a Protracker file (loop wraps before reaching
         * them).  That actually makes us smaller than the PCM-loop case,
         * which currently stores the full sample length.
         */
        if (needed > ram_size) {
            for (j = 1u; j <= MOD_MAX_SAMPLES; j++) {
                SampleInfo *si = &mod.samples[j];
                if (si->length == 0u) continue;
                if (si->length <= 512u) continue;
                {
                    uint32_t old_cost = (uint32_t)si->length;
                    uint32_t new_cost;
                    if (SI_HAS_LOOP(si)) {
                        new_cost = ((uint32_t)si->loop_start + 1u) / 2u
                                 + ((uint32_t)si->loop_len   + 1u) / 2u;
                    } else {
                        new_cost = ((uint32_t)si->length + 1u) / 2u;
                    }
                    /* Only convert if it actually saves bytes (it always
                     * does for the non-looped path; the looped path could
                     * in theory be neutral on tiny attacks).             */
                    if (new_cost < old_cost) {
                        needed = needed - old_cost + new_cost;
                        si->flags = (si->flags & ~0x03u) |
                                    (SI_HAS_LOOP(si) ? SI_STYPE_ADPCM_LOOP
                                                     : SI_STYPE_ADPCM);
		    }
                }
            }
        }

        /* Step B: if we still exceed RAM, downsample samples further.
         *
         * Both ADPCM and PCM samples are candidates -- downsampling happens
         * before encoding so it is always valid.
         *
         * Sort key: non-ADPCM samples first (those that didn't qualify for
         * ADPCM in step A, typically because they were too short).  Within
         * each tier by length descending (most bytes saved first).  Looped
         * samples may now be either PCM or ADPCM (two-blob); the sort no
         * longer needs a separate "looped PCM" tier.
         *
         * Three passes: DS×2, DS×4, DS×8.  Cost formula per sample:
         *   ADPCM non-looped: (length / ds_factor + 1) / 2
         *   ADPCM looped    : (loop_start/ds + 1)/2 + (loop_len/ds + 1)/2
         *   PCM             :  length / ds_factor */
        if (needed > ram_size) {
            uint8_t  cand[MOD_MAX_SAMPLES];
            uint8_t  ncand = 0u;
            uint8_t  c, k, pass;

            /* Build sorted candidate list (all samples with length>0) */
            for (j = 1u; j <= MOD_MAX_SAMPLES; j++) {
                SampleInfo *sj = &mod.samples[j];
                if (sj->length == 0u) continue;

                /* Sort key: looped-PCM > non-looped-ADPCM, then length desc.
                 * Looped PCM: has_loop && !is_adpcm
                 * Non-looped ADPCM: !has_loop && is_adpcm  (is_adpcm => !has_loop) */
                k = ncand;
                while (k > 0u) {
                    SampleInfo *sk = &mod.samples[cand[k - 1u]];
                    uint8_t sk_looped_pcm = (SI_HAS_LOOP(sk) && !SI_IS_ADPCM(sk)) ? 1u : 0u;
                    uint8_t sj_looped_pcm = (SI_HAS_LOOP(sj) && !SI_IS_ADPCM(sj)) ? 1u : 0u;
                    uint8_t sk_wins = 0u;
                    if (sk_looped_pcm && !sj_looped_pcm) sk_wins = 1u;
                    else if (sk_looped_pcm == sj_looped_pcm && sk->length >= sj->length) sk_wins = 1u;
                    if (sk_wins) break;
                    cand[k] = cand[k - 1u];
                    k--;
                }
                cand[k] = (uint8_t)j;
                ncand++;
            }

            /* Three sweep passes: DS×2, DS×4, DS×8 */
            for (pass = 1u; pass <= 3u && needed > ram_size; pass++) {
                for (c = 0u; c < ncand && needed > ram_size; c++) {
                    SampleInfo *sc = &mod.samples[cand[c]];
                    uint8_t target_factor = (uint8_t)(pass == 1u ? 2u : pass == 2u ? 4u : 8u);
                    uint8_t ds_shift = SI_DS_SHIFT(sc);
                    uint8_t ds_factor = (uint8_t)(1u << ds_shift);  /* 1, 2, 4, or 8 */

                    if (ds_factor >= target_factor) continue;

                    {
                        uint32_t ds_old = (uint32_t)ds_factor;
                        uint32_t ds_new = (uint32_t)target_factor;
                        uint32_t old_cost, new_cost;
                        uint8_t ds_shift;
                        if (SI_IS_ADPCM(sc)) {
                            if (SI_HAS_LOOP(sc)) {
                                /* Two-blob: stored = ceil(loop_start/ds/2) + ceil(loop_len/ds/2) */
                                old_cost = ((uint32_t)sc->loop_start / ds_old + 1u) / 2u
                                         + ((uint32_t)sc->loop_len   / ds_old + 1u) / 2u;
                                new_cost = ((uint32_t)sc->loop_start / ds_new + 1u) / 2u
                                         + ((uint32_t)sc->loop_len   / ds_new + 1u) / 2u;
                            } else {
                                old_cost = ((uint32_t)sc->length / ds_old + 1u) / 2u;
                                new_cost = ((uint32_t)sc->length / ds_new + 1u) / 2u;
                            }
                        } else {
                            old_cost = (uint32_t)sc->length / ds_old;
                            new_cost = (uint32_t)sc->length / ds_new;
                        }
                        needed = needed - old_cost + new_cost;
                        // target_factor is 2, 4, or 8 — convert to shift
                        ds_shift = (target_factor == 2u) ? 1u : (target_factor == 4u) ? 2u : 3u;
                        sc->flags = (sc->flags & ~0x0Cu) | (uint8_t)(ds_shift << 2);			
                    }
                }
            }

            if (needed > ram_size) {
                printf("Warn: samples need %lu, RAM %lu\n",
                       (unsigned long)needed, (unsigned long)ram_size);
            }
        }
    }
    /* Pass 1 complete: mod.samples[i].downsample_factor and is_adpcm/is_8bit
     * are now set for every sample. The load loop below just executes the plan. */
    {
        /* Print up to 4 lines (<=40 chars) summarising Pass 1 decisions.
         * ADPCM+DS: effective ratio = ds_factor*2 (/2 /4 /8 /16)
         * PCM+DS:   effective ratio = ds_factor   (/1 /2 /4 /8)
         * Format:
         *   ADPCM/2:N /4:N /8:N /16:N =Xb
         *   PCM/1:N /2:N /4:N /8:N =Xb
         *   [OVER by Xb!]
         *   Total:Xb / Yb
         */
        uint8_t  j;
        /* ADPCM counts: index 0=/2 1=/4 2=/8 3=/16 (ds 1/2/4/8) */
        uint8_t  na[4] = {0u,0u,0u,0u};
        /* PCM counts:   index 0=/1 1=/2 2=/4 3=/8  (ds 1/2/4/8) */
        uint8_t  np[4] = {0u,0u,0u,0u};
        uint32_t abytes = 0u, pbytes = 0u;
        for (j = 1u; j <= MOD_MAX_SAMPLES; j++) {
            uint8_t fi;
            SampleInfo *si = &mod.samples[j];
            if (si->length == 0u) continue;
            fi = SI_DS_SHIFT(si);
            if (SI_IS_ADPCM(si)) {
                na[fi]++;
                if (SI_HAS_LOOP(si)) {
                    /* Two-blob: attack + loop body, each ceil-div by 2. */
                    abytes += ((uint32_t)(si->loop_start >> fi) + 1u) / 2u
                            + ((uint32_t)(si->loop_len   >> fi) + 1u) / 2u;
                } else {
                    abytes += ((uint32_t)(si->length >> fi) + 1u) / 2u;
                }
            } else {
                np[fi]++;
                pbytes += (uint32_t)si->length >> fi;
            }
        }
        printf("ADPCM/ 2:%u 4:%u 8:%u 16:%u =%lub\n",
               (unsigned)na[0],(unsigned)na[1],
               (unsigned)na[2],(unsigned)na[3],
               (unsigned long)abytes);
        printf("PCM  / 1:%u 2:%u 4:%u  8:%u =%lub\n",
               (unsigned)np[0],(unsigned)np[1],
               (unsigned)np[2],(unsigned)np[3],
               (unsigned long)pbytes);
        {
            uint32_t total = abytes + pbytes;
            total_stored_bytes = total;
            if (total > ram_size)
                printf("OVER by %lub!\n",
                       (unsigned long)(total-ram_size));
            printf("Total:%lub / %lub\n",
                   (unsigned long)total,(unsigned long)ram_size);
        }
    }

    sample_data_offset = mod.pattern_data_offset
                       + mod.pattern_data_size;
    if (fifo) {
        /* 64: an odd length can take a byte more */
        if (ram_size >= total_stored_bytes + 64u && patterns_by_fifo(ram_size - total_stored_bytes - 64u)) {
            printf("Loading %u patterns\n", (unsigned)mod.num_patterns);
            if (fifo_patterns(sector_buf, pattern_stage)) goto fifo_failed;
            patterns_staged = 1;
        /* The DOS will load them. In a PC folder it may have lost its place by then, so there it loads all. */
        } else if (fifo_in_folder || fifo_skip(mod.pattern_data_size - 256u)) goto fifo_failed;
    } else {
        cio_seek(mod.filename, sample_data_offset, SEEK_SET, &mod.pattern_bookmark);
    }
    loaded_samples      = 0;
    loaded_source_bytes = 0;
    loaded_stored_bytes = 0;
    progress_started    = 0;
    had_status_output   = 0;

    for (i = 1; i <= MOD_MAX_SAMPLES; i++)
    {
        SampleInfo *si = &mod.samples[i];
        uint16_t    ram_addr, ram_needed;
        uint16_t    chunk, written, out_len;
        uint8_t ds_shift;
        uint8_t ds_factor;
        ADPCMState  adpcm_state;

        if (si->length == 0u) continue;

        if (!progress_started) {
            if (s_progress_plugin && s_progress_plugin->begin) {
                s_progress_plugin->begin(s_progress_plugin->ctx,
                                         total_sample_bytes);
            }
            progress_started = 1;
        }

        /* Compression plan already set by Pass 1 (is_adpcm, is_8bit,
         * downsample_factor).  Just compute ram_needed from it.
         *
         * Two-blob looped ADPCM: stored size is the sum of attack-block
         * and loop-body-block stored sizes, since trailing data past
         * loop_start+loop_len is discarded.                              */
        ds_shift = SI_DS_SHIFT(si);
        ds_factor = (uint8_t)(1u << ds_shift);  /* 1, 2, 4, or 8 */
        if (SI_IS_ADPCM(si)) {
            if (SI_HAS_LOOP(si)) {
                uint16_t ls_ds = (uint16_t)(si->loop_start >> ds_shift);
                uint16_t ll_ds = (uint16_t)(si->loop_len   >> ds_shift);
                ram_needed = (uint16_t)(((uint32_t)ls_ds + 1u) / 2u
                                       + ((uint32_t)ll_ds + 1u) / 2u);
            } else {
                ram_needed = ((si->length >> ds_shift) + 1u) / 2u;
            }
        } else {
            ram_needed = (si->length + (uint16_t)((1u << ds_shift) - 1u)) >> ds_shift;
        }

        ram_addr = pokeymax_alloc(ram_needed);

        if (ram_addr == POKEYMAX_ALLOC_FAIL) {
            if (s_progress_plugin && s_progress_plugin->update) {
                s_progress_plugin->update(s_progress_plugin->ctx,
                                          si,
                                          (uint16_t)(loaded_samples + 1u),
                                          total_samples_to_load,
                                          loaded_source_bytes,
                                          total_sample_bytes,
                                          loaded_stored_bytes,
                                          1u);
            }
            had_status_output = 1;
            if (fifo) {
                if (fifo_skip(si->length)) goto fifo_failed;
            } else {
                cio_seek(mod.filename, (uint32_t)si->length, SEEK_CUR, NULL);
            }
            si->length = 0;
            continue;
        }

        si->pokeymax_addr = ram_addr;
        si->pokeymax_len  = ram_needed;

        /* Adjust loop points for downsampled samples.
         * Done BEFORE encoding so we can use the post-downsample loop
         * boundaries to drive the two-blob ADPCM split below. */
        if (ds_shift > 0u) {
            si->loop_start >>= ds_shift;
            si->loop_len   >>= ds_shift;
            if (si->loop_len < 2u && SI_HAS_LOOP(si)) si->loop_len = 2u;
        }

        adpcm_state.predictor  = 0;
        adpcm_state.step_index = 0;
        written   = 0;

        /* -----------------------------------------------------------------
         * Two-blob ADPCM looped samples:
         *   Block A = source bytes [0, loop_start_src_bytes)
         *   Block B = source bytes [loop_start_src_bytes, ...+loop_len_src)
         * Each block is encoded with a fresh ADPCM state of (0, 0).
         * Trailing source bytes past Block B are skipped on disk.
         *
         * All other cases (non-looped, PCM-looped) stream a single range
         * [0, length_src_bytes) -- identical behaviour to before this
         * refactor.
         *
         * "src_bytes" everywhere below = pre-downsample bytes read from
         * disk.  After the ds_shift>>= adjustment above, si->loop_start
         * and si->loop_len are in POST-downsample samples, so we shift
         * them back left here to get the disk-byte boundaries.
         * ----------------------------------------------------------------- */
        {
            uint8_t   two_blob = (uint8_t)(SI_IS_ADPCM(si) && SI_HAS_LOOP(si));
            uint32_t  blockA_src = two_blob
                                 ? ((uint32_t)si->loop_start << ds_shift)
                                 : (uint32_t)si->length;
            uint32_t  blockB_src = two_blob
                                 ? ((uint32_t)si->loop_len   << ds_shift)
                                 : 0u;
            uint32_t  total_played_src = blockA_src + blockB_src;
            uint32_t  trailing_src     = (uint32_t)si->length - total_played_src;
            uint32_t  sample_src_loaded = 0u;     /* for progress reporting */
            uint8_t   blob;
            uint32_t  blob_src_bytes_arr[2];

            blob_src_bytes_arr[0] = blockA_src;
            blob_src_bytes_arr[1] = blockB_src;

            for (blob = 0u; blob < (two_blob ? 2u : 1u); blob++) {
                uint32_t blob_src_remaining = blob_src_bytes_arr[blob];

                /* Reset ADPCM state at the start of every blob: blob 0 starts
                 * from (0,0) by initialisation above; blob 1 needs a fresh
                 * (0,0) so that the loop body decodes correctly each iteration
                 * (the hardware wraps with syncreset asserted, which forces
                 * the decoder accumulator to zero -- we must match here).   */
                if (blob == 1u) {
                    adpcm_state.predictor  = 0;
                    adpcm_state.step_index = 0;
                }
                if (fifo && fifo_begin(ram_addr + written, ds_shift, SI_IS_ADPCM(si))) goto fifo_failed;

                while (blob_src_remaining > 0u) {
                    chunk = (blob_src_remaining > (uint32_t)SECTOR_SIZE)
                          ? (uint16_t)SECTOR_SIZE
                          : (uint16_t)blob_src_remaining;
                    if (fifo) {
                        /* the copper does all of the below, while the next sector arrives */
                        if (fifo_convert(chunk)) goto fifo_failed;
                    } else if (cio_read(sector_buf, chunk) != chunk) {
                        return 1;
                    } else if (SI_IS_ADPCM(si)) {
                        /* Downsample then ADPCM-encode this chunk.
                         * adpcm_out (128B) holds the decimated PCM
                         * intermediate; enc_buf (128B) holds the encoded
                         * output.  Decimated size <= SECTOR_SIZE/2 = 128B. */
                        static uint8_t enc_buf[SECTOR_SIZE / 2];
                        const int8_t *src_ptr;
                        uint16_t      src_len;
                        if (ds_factor > 1u) {
                            uint16_t k, di = 0u;
                            uint8_t  factor = ds_factor;
                            for (k = 0u; k + factor <= chunk; k += factor) {
                                int16_t acc = 0;
                                uint8_t m;
                                for (m = 0u; m < factor; m++)
                                    acc += (int8_t)sector_buf[k + m];
                                adpcm_out[di++] = (uint8_t)(int8_t)(acc >> ds_shift);
                            }
                            src_ptr = (const int8_t*)adpcm_out;
                            src_len = di;
                        } else {
                            src_ptr = (const int8_t*)sector_buf;
                            src_len = chunk;
                        }
                        out_len = adpcm_encode_block(src_ptr, src_len,
                                                     enc_buf, &adpcm_state);
                        pokeymax_write_ram(ram_addr + written, enc_buf, out_len);
                        written += out_len;
                    } else if (ds_factor > 1u) {
                        /* Anti-alias filtered downsample for PCM */
                        uint16_t k, out_idx = 0;
                        uint8_t  factor = ds_factor;
                        for (k = 0u; k + factor <= chunk; k += factor) {
                            int16_t acc = 0;
                            uint8_t m;
                            for (m = 0u; m < factor; m++)
                                acc += (int8_t)sector_buf[k + m];
                            adpcm_out[out_idx++] = (uint8_t)(int8_t)(acc >> ds_shift);
                        }
                        pokeymax_write_ram(ram_addr + written, adpcm_out, out_idx);
                        written += out_idx;
                    } else {
                        pokeymax_write_ram(ram_addr + written, sector_buf, chunk);
                        written += chunk;
                    }
                    blob_src_remaining -= chunk;
                    sample_src_loaded  += chunk;

                    /* An update takes the 6502 longer than a sector takes to arrive, so the
                     * FIFO loader only shows every 8K and the end of each sample. */
                    if (s_progress_plugin && s_progress_plugin->update
                        && (!fifo || blob_src_remaining == 0u || ((uint16_t)sample_src_loaded & 0x1FFFu) == 0u)) {
                        s_progress_plugin->update(s_progress_plugin->ctx,
                                                  si,
                                                  (uint16_t)(loaded_samples + 1u),
                                                  total_samples_to_load,
                                                  (uint32_t)(loaded_source_bytes + sample_src_loaded),
                                                  total_sample_bytes,
                                                  (uint32_t)(loaded_stored_bytes + written
                                                             + (fifo ? fifo_written() : 0u)),
                                                  0u);
                    }
                    had_status_output = 1;
                }
                if (fifo) {
                    if (fifo_end()) goto fifo_failed;
                    written += fifo_written();
                }
            }

            /* Skip any trailing source bytes past loop_start+loop_len for
             * the two-blob case (Protracker stores them but they are never
             * played -- the loop wraps before reaching them).            */
            if (trailing_src > 0u) {
                if (fifo) {
                    if (fifo_skip(trailing_src)) goto fifo_failed;
                } else {
                    cio_seek(mod.filename, trailing_src, SEEK_CUR, NULL);
                }
            }
        }

        loaded_samples++;
        loaded_source_bytes += si->length;  /* source length, before any override */
        /* Update si->length to reflect the actual stored size:
         * - downsampled PCM: stored = length / downsample_factor
         * - ADPCM (any ds): stored = pokeymax_len (already computed correctly)
         * Always use pokeymax_len as the authoritative stored size. */
        si->length = si->pokeymax_len;
        loaded_stored_bytes += si->pokeymax_len;
    }

    if (had_status_output) {
        if (s_progress_plugin && s_progress_plugin->end) {
            s_progress_plugin->end(s_progress_plugin->ctx);
        }
    }

    if (fifo) fifo_close();
    mod_file_close();

    {
        uint8_t  hz = (PEEK(REG_PAL) & 0x0Eu) ? 60u : 50u;
        uint16_t t = (uint16_t)((frames() - start_frame) * 10u / hz);
        printf("%s loaded in %u.%u s\n", patterns_staged ? "Samples, patterns" : "Samples", (unsigned)(t / 10u), (unsigned)(t % 10u));
    }

    mod.order_pos     = 0;
    mod.row           = 0;
    mod.tick          = 0;
    mod.speed         = DEFAULT_SPEED;
    mod.bpm           = default_legacy_bpm;
    mod.vbi_hz        = PAL_VBI_HZ;
    mod.timing_mode   = copper_player ? MOD_TIMING_COPPER : default_timing_mode;
    mod.loop_song     = 1;
    mod.playing       = 0;
    mod.pattern_break = 0;
    mod.do_jump       = 0;
    mod.pattern_delay = 0;

    return 0;

fifo_failed:
    fifo_close();
    mod_file_close();
    return LOAD_FIFO_FAILED;
}
