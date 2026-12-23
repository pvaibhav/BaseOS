/* SRAM-only candidate selection around the upstream H616 training routines. */
#ifdef DRAM_NATIVE
#ifndef BASEOS_DRAM_HOST_TEST
#include <init.h>
#include <log.h>
#include <asm/io.h>
#include <asm/arch/cpu.h>
#include <asm/arch/dram.h>
#include <asm/arch/dram_dw_helpers.h>
#include <asm/arch/prcm.h>
#include <vsprintf.h>
#include <axp_pmic.h>
#include <linux/delay.h>
#endif
void baseos_set_master_priority(void);
void baseos_apply_bit_delays(const struct dram_para *para);
int baseos_dram_power;
static u32 trained_vendor_params[32];
#else
#include "shim.h"
#endif
#ifndef BASEOS_DRAM_HOST_TEST
#include "dram-candidates.h"
#endif
#ifdef DRAM_NATIVE
const u32 *baseos_selected_vendor_params(void) { return trained_vendor_params; }

/* Vendor boot0 publishes trained geometry, rather than the prepared bank's
 * defaults. BL31 consumes this same block when resuming the memory controller. */
int baseos_normalize_vendor_params(const struct dram_config *config,
                                  unsigned long size, unsigned int candidate)
{
    if (config->cols < 8 || config->cols > 11 || config->rows < 13 || config->rows > 17 ||
        (config->ranks != 1 && config->ranks != 2) || config->bus_full_width > 1 ||
        candidate >= ARRAY_SIZE(dram_vendor_candidates)) return -1;
    u64 expected = (1ull << (config->cols + config->rows + 3)) *
                   (config->bus_full_width ? 4 : 2) * config->ranks;
    if (size != expected || (size >> 20) > 0x7fff) return -1;
    for (unsigned int i = 0; i < 32; i++)
        trained_vendor_params[i] = dram_vendor_candidates[candidate][i];
    trained_vendor_params[6] = (3u << 12) | (config->rows << 4) | config->cols;
    trained_vendor_params[7] = (size >> 20 << 16) |
                              (config->ranks == 2 ? 0x1000u : 0u) |
                              (config->bus_full_width ? 0u : 1u);
    if (!(trained_vendor_params[30] & 0x801u))
        trained_vendor_params[30] |= 0x6001u;
    return 0;
}
#endif

#ifndef dram_checkpoint
int dram_checkpoint(void) __attribute__((returns_twice));
#endif
void dram_panic(const char *, ...) __attribute__((noreturn));
void timing_ddr3(const struct dram_para *);
void timing_lpddr3(const struct dram_para *);
void timing_lpddr4(const struct dram_para *);
u32 dram_probe_attempts;
u32 dram_probe_selected_type;

/* Size detection on a bank whose training "passed" without a working data path
 * sees no aliasing and reports the largest layout (11 columns, 17 rows, at
 * least 4 GiB). mctl_calc_size then probes at 3/4 of that size, outside the
 * DRAM window, and the bus hangs until the watchdog. Refuse any layout whose
 * probe would leave the 32-bit window (so at most 2 GiB) before anything probes. */
static int baseos_layout_in_window(const struct dram_config *config)
{
    u64 size = (1ull << (config->cols + config->rows + 3)) *
               (config->bus_full_width ? 4 : 2) * config->ranks;
    return (u64)CFG_SYS_SDRAM_BASE + size / 4 * 3 <= 0xfffffffcull;
}

#ifdef BASEOS_DRAM_HOST_TEST
static inline u32 baseos_dram_rd32(unsigned long off) { return host_dram_rd32(off); }
static inline void baseos_dram_wr32(unsigned long off, u32 v) { host_dram_wr32(off, v); }
#ifdef DRAM_NATIVE
static inline u64 baseos_dram_rd64(unsigned long off) { return host_dram_rd64(off); }
static inline void baseos_dram_wr64(unsigned long off, u64 v) { host_dram_wr64(off, v); }
#endif
#else
static inline u32 baseos_dram_rd32(unsigned long off)
{
    return *(volatile u32 *)((unsigned long)CFG_SYS_SDRAM_BASE + off);
}
static inline void baseos_dram_wr32(unsigned long off, u32 v)
{
    *(volatile u32 *)((unsigned long)CFG_SYS_SDRAM_BASE + off) = v;
}
#ifdef DRAM_NATIVE
static inline u64 baseos_dram_rd64(unsigned long off)
{
    return *(volatile u64 *)((unsigned long)CFG_SYS_SDRAM_BASE + off);
}
static inline void baseos_dram_wr64(unsigned long off, u64 v)
{
    *(volatile u64 *)((unsigned long)CFG_SYS_SDRAM_BASE + off) = v;
}
#endif
#endif

/* Before accepting a bank: the first words and the words halfway up must hold
 * their own values. Catches a broken data path and a size detected too large
 * (the upper half would land on the lower). The old contents are put back. */
static int baseos_memory_holds(unsigned long size)
{
    u32 saved_low[4], saved_high[4];
    int good = 1;
    unsigned int i;

    for (i = 0; i < 4; i++) {
        saved_low[i] = baseos_dram_rd32(i * 4ul);
        saved_high[i] = baseos_dram_rd32(size / 2 + i * 4ul);
    }
    for (i = 0; i < 4; i++) {
        baseos_dram_wr32(i * 4ul, 0x5aa5c33cu ^ (i * 0x11111111u));
        baseos_dram_wr32(size / 2 + i * 4ul, ~(0x5aa5c33cu ^ (i * 0x11111111u)));
    }
#ifndef BASEOS_DRAM_HOST_TEST
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    for (i = 0; i < 4; i++)
        if (baseos_dram_rd32(i * 4ul) != (0x5aa5c33cu ^ (i * 0x11111111u)) ||
            baseos_dram_rd32(size / 2 + i * 4ul) != ~(0x5aa5c33cu ^ (i * 0x11111111u))) good = 0;
    for (i = 0; i < 4; i++) {
        baseos_dram_wr32(size / 2 + i * 4ul, saved_high[i]);
        baseos_dram_wr32(i * 4ul, saved_low[i]);
    }
#ifndef BASEOS_DRAM_HOST_TEST
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    return good;
}

#ifdef DRAM_NATIVE
/* Per-unit DQ bit-delay training ported from vendor boot0's DST routine:
 *   1. Detect geometry and write a known reference pattern at 360 MHz.
 *   2. Switch to target clock and sweep read delays (R_1st, tpr12) against the
 *      360 MHz pattern so read timing is centered independently of writes.
 *   3. Sweep write delays (W_2st, tpr11) with a 3-region R/W burst stress test.
 *   4. Refine read delays (R_2st, tpr12) around R_1st's center with the stress test.
 *   5. Re-initialize once with the trained delays and run final verification.
 *
 * All DRAM addresses stay 8-byte aligned because D-cache/MMU is off in SPL
 * (Device-nGnRnE faults on unaligned 64-bit accesses). */

#define BASEOS_ALL_LANES         8u
#define BASEOS_REF_WORDS         256u
#define BASEOS_SWEEP_WORDS       128u   /* 512 B per pattern during fallback DST */
#define BASEOS_CACHE_CHECK_WORDS 32u    /* 128 B x 30 patterns on cached boot */
#define BASEOS_FINAL_WORDS       2048u  /* 8 KiB x 30 patterns final stress test */
#define BASEOS_SIMPLE_WORDS      4096u  /* 16 KiB lower/upper simple test */
#define BASEOS_REF_OFFSET        0x00100000ul
#define BASEOS_TEST_OFFSET       0x00200000ul
#define BASEOS_LPDDR4_TPR6_FB    0x40808080u
#define BASEOS_LPDDR4_SEED_W     0x1b1f1e1cu
#define BASEOS_LPDDR4_SEED_R     0x06060606u
#define BASEOS_CACHE_TAG_MAGIC   0x44535431u /* "DST1" */

static u32 baseos_cached_dram[32];
static int baseos_cached_dram_valid;

void baseos_set_cached_dram(const u32 words[32])
{
    for (unsigned int i = 0; i < 32u; i++)
        baseos_cached_dram[i] = words[i];
    baseos_cached_dram_valid = 1;
}

static inline u32 baseos_read_sid_word(unsigned int idx)
{
#ifdef BASEOS_DRAM_HOST_TEST
    return host_sid_word(idx);
#else
    return *(volatile u32 *)(0x03006200ul + (unsigned long)idx * 4ul);
#endif
}

static u32 baseos_fnv_word(u32 hash, u32 word)
{
    for (unsigned int shift = 0; shift < 32u; shift += 8u)
        hash = (hash ^ ((word >> shift) & 0xffu)) * 16777619u;
    return hash;
}

/* Integrity and per-unit binding tag stored in dram_para word 31 (unused by
 * stock boot0, BL31, and Linux). Binds cached trained delays to this chip's
 * 128-bit SID and all 31 parameter words so a card moved to another unit or
 * rewritten by stock automatically re-runs full DST. */
static u32 baseos_dram_cache_tag(const u32 words[31])
{
    u32 hash = 2166136261u;
    hash = baseos_fnv_word(hash, BASEOS_CACHE_TAG_MAGIC);
    for (unsigned int i = 0; i < 4u; i++)
        hash = baseos_fnv_word(hash, baseos_read_sid_word(i));
    for (unsigned int i = 0; i < 31u; i++)
        hash = baseos_fnv_word(hash, words[i]);
    return hash ? hash : 1u;
}

static inline void baseos_dsb(void)
{
#ifndef BASEOS_DRAM_HOST_TEST
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

static inline void baseos_isb(void)
{
#ifndef BASEOS_DRAM_HOST_TEST
    __asm__ volatile("isb" ::: "memory");
#endif
}

static inline u32 baseos_lane_mask(unsigned int lane, int full_width)
{
    if (lane == BASEOS_ALL_LANES) return 0xffffffffu;
    /* On a 16-bit bus each 32-bit word takes two 16-bit beats: physical lane 0
     * carries bytes 0 and 2, physical lane 1 carries bytes 1 and 3. */
    if (!full_width) return (lane == 0u) ? 0x00ff00ffu : 0xff00ff00u;
    return 0xffu << (lane * 8u);
}

static inline unsigned int baseos_get_lane_delay(u32 word, unsigned int lane)
{
    return (word >> (lane * 8u)) & 0x3fu;
}

static inline void baseos_set_lane_delay(u32 *word, unsigned int lane, unsigned int val)
{
    unsigned int shift = lane * 8u;
    *word = (*word & ~(0x3fu << shift)) | ((val & 0x3fu) << shift);
}

static inline unsigned int baseos_get_dqs_nibble(u32 odt_en, int is_write, unsigned int lane)
{
    unsigned int shift = (is_write ? 16u : 0u) + lane * 4u;
    return (odt_en >> shift) & 0xfu;
}

static inline void baseos_set_dqs_nibble(u32 *odt_en, int is_write, unsigned int lane, unsigned int val)
{
    unsigned int shift = (is_write ? 16u : 0u) + lane * 4u;
    *odt_en = (*odt_en & ~(0xfu << shift)) | ((val & 0xfu) << shift);
}

static inline void baseos_commit_bit_delays(const struct dram_para *para)
{
    baseos_apply_bit_delays(para);
    baseos_dsb();
    baseos_isb();
}

static void baseos_write_ref(unsigned long size)
{
    unsigned long lo = BASEOS_REF_OFFSET;
    unsigned long hi = size / 2 + BASEOS_REF_OFFSET + 0x10ul;
    u32 a = 0x01234567u;
    u32 b = 0xfedcba98u;
    for (unsigned int i = 0; i < BASEOS_REF_WORDS; i++) {
        baseos_dram_wr32(lo + i * 4ul, a);
        baseos_dram_wr32(hi + i * 4ul, b);
        a += 0x01010101u;
        b += 0x01010101u;
    }
    baseos_dsb();
}

static int baseos_check_ref_lane(unsigned long size, unsigned int lane, int full_width)
{
    unsigned long lo = BASEOS_REF_OFFSET;
    unsigned long hi = size / 2 + BASEOS_REF_OFFSET + 0x10ul;
    u32 a = 0x01234567u;
    u32 b = 0xfedcba98u;
    u32 diff = 0;
    for (unsigned int i = 0; i < BASEOS_REF_WORDS; i++) {
        diff |= (baseos_dram_rd32(lo + i * 4ul) ^ a) |
                (baseos_dram_rd32(hi + i * 4ul) ^ b);
        a += 0x01010101u;
        b += 0x01010101u;
    }
    return (diff & baseos_lane_mask(lane, full_width)) != 0;
}

static int baseos_memtest_pair(unsigned long src, unsigned long dst,
                               unsigned int pairs, u32 pat0, u32 pat1,
                               unsigned int lane, int full_width)
{
    u64 word = ((u64)pat1 << 32) | (u64)pat0;
    for (unsigned int i = 0; i < pairs; i++) baseos_dram_wr64(src + i * 8ul, word);
    baseos_dsb();
    u64 diff64 = 0;
    for (unsigned int i = 0; i < pairs; i++) {
        u64 v = baseos_dram_rd64(src + i * 8ul);
        diff64 |= v ^ word;
        baseos_dram_wr64(dst + i * 8ul, v);
    }
    baseos_dsb();
    for (unsigned int i = 0; i < pairs; i++)
        diff64 |= baseos_dram_rd64(dst + i * 8ul) ^ word;
    u32 diff = (u32)(diff64 | (diff64 >> 32));
    return (diff & baseos_lane_mask(lane, full_width)) != 0;
}

/* Vendor boot0 0x236d8 stress test: 6 SSO patterns + walking-1 + walking-0/1
 * per target byte lane across 3 separated DRAM regions. Returns 0 on pass. */
static int baseos_memtest_lane(unsigned long size, unsigned int words,
                               unsigned int lane, int full_width)
{
    static const u32 sso[6] = {
        0xffffffffu, 0x0000ffffu, 0x00ff00ffu, 0x0f0f0f0fu, 0x5a5a5a5au, 0x55555555u
    };
    if (size < (16ul << 20) || (words & 1u)) return 1;
    unsigned int pairs = words / 2u;
    unsigned long buf_a = BASEOS_TEST_OFFSET;
    unsigned long buf_b = size / 4 + BASEOS_TEST_OFFSET + 0x10ul;
    unsigned long buf_c = size / 2 + BASEOS_TEST_OFFSET + 0x08ul;

    for (unsigned int i = 0; i < ARRAY_SIZE(sso); i++) {
        unsigned long dst = (i & 1u) ? buf_b : buf_c;
        if (baseos_memtest_pair(buf_a, dst, pairs, ~sso[i], sso[i], lane, full_width))
            return 1;
    }

    for (unsigned int bit = 0; bit < 8u; bit++) {
        u32 mask;
        if (lane == BASEOS_ALL_LANES)
            mask = (1u << bit) * 0x01010101u;
        else if (!full_width)
            mask = (1u << (lane * 8u + bit)) * 0x00010001u;
        else
            mask = 1u << (lane * 8u + bit);
        unsigned long dst = (bit & 1u) ? buf_b : buf_c;
        if (baseos_memtest_pair(buf_a, dst, pairs, ~mask, mask, lane, full_width)) return 1;
        if (baseos_memtest_pair(buf_a, dst, pairs, ~mask, 0u, lane, full_width)) return 1;
        if (baseos_memtest_pair(buf_a, dst, pairs, 0xffffffffu, mask, lane, full_width)) return 1;
    }
    return 0;
}

/* Vendor boot0 0x24884 simple test: distinct words at base and halfway up. */
static int baseos_dram_simple_test(unsigned long size, unsigned int words)
{
    unsigned long hi = size / 2;
    for (unsigned int i = 0; i < words; i++) {
        baseos_dram_wr32(i * 4ul, 0x01234567u + i);
        baseos_dram_wr32(hi + i * 4ul, 0xfedcba98u + i);
    }
    baseos_dsb();
    for (unsigned int i = 0; i < words; i++) {
        if (baseos_dram_rd32(hi + i * 4ul) != 0xfedcba98u + i ||
            baseos_dram_rd32(i * 4ul) != 0x01234567u + i)
            return 0;
    }
    return 1;
}

static int baseos_panic_on_core_fail;

/* Wrapper linked into dram_dw_helpers.o (-Dmctl_core_init=baseos_checked_core_init).
 * mctl_auto_detect_rank_width probes failing (rank, width) combinations normally,
 * while mctl_auto_detect_dram_size ignores mctl_core_init's return value; unwinding
 * on failure prevents accessing DRAM while masters are disabled. */
bool baseos_checked_core_init(const struct dram_para *para, const struct dram_config *config)
{
    bool ok = mctl_core_init(para, config);
    if (!ok && baseos_panic_on_core_fail)
        dram_panic("dram size core init failed");
    return ok;
}

static int baseos_probe_lane(const struct dram_para *para, unsigned long size,
                             unsigned int lane, int full_width, int use_ref)
{
    baseos_commit_bit_delays(para);
    return use_ref ? baseos_check_ref_lane(size, lane, full_width)
                   : baseos_memtest_lane(size, BASEOS_SWEEP_WORDS, lane, full_width);
}

static int baseos_accept_window(int win_min, int win_max, unsigned int cur_dqs,
                                unsigned int orig_dqs, unsigned int min_width,
                                unsigned int *out_center)
{
    if (win_max - win_min + 1 < (int)min_width)
        return 0;
    int delta = 2 * ((int)cur_dqs - (int)orig_dqs);
    int orig_lo = win_min - delta;
    int orig_hi = win_max - delta;
    int center = (orig_lo + orig_hi) / 2;
    if (center < 0) center = 0;
    if (center > 63) center = 63;

    /* After restoring orig_dqs, reject eyes whose clamped center lacks real
     * margin on either side (e.g. an eye at -8..1 clamped to tap 0). */
    int half_margin = (int)(min_width - 1u) / 2;
    if (center - orig_lo < half_margin || orig_hi - center < half_margin)
        return 0;

    *out_center = (unsigned int)center;
    return 1;
}

/* Sweep 0..63 on one byte lane with vendor boot0's DQS-nibble boundary shifts,
 * sub-minimum / marginal island skipping, and symmetric margin verification
 * under the restored original odt_en. */
static int baseos_sweep_lane(struct dram_para *para, unsigned long size,
                             unsigned int lane, int full_width, int is_write,
                             int use_ref, unsigned int min_width,
                             unsigned int *out_center)
{
    u32 *delay_reg = is_write ? &para->tpr11 : &para->tpr12;
    u32 saved_odt = para->odt_en;
    unsigned int orig_dqs = baseos_get_dqs_nibble(saved_odt, is_write, lane);
    unsigned int cur_dqs = orig_dqs;
    int in_pass = 0;
    int win_min = 0, win_max = -1;
    int found = 0;

    for (int d = 0; d < 64; d++) {
        baseos_set_lane_delay(delay_reg, lane, (unsigned int)d);
        int fail = baseos_probe_lane(para, size, lane, full_width, use_ref);
        if (!fail) {
            if (!in_pass) {
                win_min = d;
                if (d == 0 && cur_dqs <= 13u) {
                    /* Eye extends left past 0: shift DQS +1 (+2 DQ taps) and restart. */
                    cur_dqs++;
                    baseos_set_dqs_nibble(&para->odt_en, is_write, lane, cur_dqs);
                    d = -1;
                    continue;
                }
                in_pass = 1;
            }
            win_max = d;
            if (d == 63) {
                if (cur_dqs > 1u && win_min > 2) {
                    /* Eye extends right past 63: shift DQS -1 (-2 DQ taps) and keep scanning. */
                    cur_dqs--;
                    baseos_set_dqs_nibble(&para->odt_en, is_write, lane, cur_dqs);
                    win_min -= 2;
                    win_max = 61;
                    d = 60;
                    continue;
                }
                found = baseos_accept_window(win_min, win_max, cur_dqs, orig_dqs,
                                             min_width, out_center);
                break;
            }
        } else if (in_pass) {
            win_max = d - 1;
            if (baseos_accept_window(win_min, win_max, cur_dqs, orig_dqs,
                                     min_width, out_center)) {
                found = 1;
                break;
            }
            /* Glitch, sub-minimum, or marginal boundary island: keep scanning. */
            in_pass = 0;
            win_max = -1;
        }
    }

    para->odt_en = saved_odt;
    return found;
}

/* Contiguous R_2st refinement: walk 1 tap at a time outward from R_1st's
 * center so failing gaps can never be jumped. Falls back to the full
 * boundary-shifting sweep if the start fails, touches 0/63, or yields a
 * sub-minimum island (in case a valid eye exists elsewhere in 0..63). */
static int baseos_refine_read_lane(struct dram_para *para, unsigned long size,
                                   unsigned int lane, int full_width,
                                   unsigned int min_width,
                                   unsigned int *out_center)
{
    int start = (int)baseos_get_lane_delay(para->tpr12, lane);
    if (baseos_probe_lane(para, size, lane, full_width, 0) != 0)
        return baseos_sweep_lane(para, size, lane, full_width, 0, 0, min_width, out_center);

    int lo = start;
    while (lo > 0) {
        baseos_set_lane_delay(&para->tpr12, lane, (unsigned int)(lo - 1));
        if (baseos_probe_lane(para, size, lane, full_width, 0) != 0)
            break;
        lo--;
    }

    int hi = start;
    while (hi < 63) {
        baseos_set_lane_delay(&para->tpr12, lane, (unsigned int)(hi + 1));
        if (baseos_probe_lane(para, size, lane, full_width, 0) != 0)
            break;
        hi++;
    }

    if (lo == 0 || hi == 63 || hi - lo + 1 < (int)min_width)
        return baseos_sweep_lane(para, size, lane, full_width, 0, 0, min_width, out_center);

    *out_center = (unsigned int)((lo + hi) / 2);
    return 1;
}

static int baseos_train_read_ref(struct dram_para *trained, unsigned long size,
                                 unsigned int lanes, int full_width,
                                 unsigned int min_width)
{
    u32 new_tpr12 = trained->tpr12;
    for (unsigned int db = 0; db < lanes; db++) {
        unsigned int center = 0;
        if (!baseos_sweep_lane(trained, size, db, full_width, 0, 1, min_width, &center))
            return 0;
        baseos_set_lane_delay(&new_tpr12, db, center);
        trained->tpr12 = new_tpr12;
    }
    baseos_commit_bit_delays(trained);
    return 1;
}

static int baseos_dram_train(struct dram_para *trained, const struct dram_config *config,
                             unsigned long size, unsigned int min_width)
{
    int full_width = config->bus_full_width ? 1 : 0;
    unsigned int lanes = full_width ? 4u : 2u;

    /* Avoid starting 672 MHz PHY init on an extreme per-board factory preset
     * (e.g. rg35xxplus 0x25282924): seed LPDDR4 with mainline's safe center
     * before sweeping all active byte lanes from scratch. */
    if (trained->type == SUNXI_DRAM_TYPE_LPDDR4) {
        trained->tpr11 = BASEOS_LPDDR4_SEED_W;
        trained->tpr12 = BASEOS_LPDDR4_SEED_R;
    }

    if (!mctl_core_init(trained, config))
        return 0;

    /* R_1st: read-only sweep against the 360 MHz reference pattern.
     * If mctl_core_init disturbed DRAM retention, fall back once to writing
     * the reference pattern at target clock using the seeded write delays. */
    u32 seed_tpr12 = trained->tpr12;
    if (!baseos_train_read_ref(trained, size, lanes, full_width, min_width)) {
        trained->tpr12 = seed_tpr12;
        baseos_commit_bit_delays(trained);
        baseos_write_ref(size);
        if (!baseos_train_read_ref(trained, size, lanes, full_width, min_width))
            return 0;
    }

    /* W_2st: per-lane write delay sweep (tpr11) with full R/W stress test. */
    u32 new_tpr11 = trained->tpr11;
    for (unsigned int db = 0; db < lanes; db++) {
        unsigned int center = 0;
        if (!baseos_sweep_lane(trained, size, db, full_width, 1, 0, min_width, &center))
            return 0;
        baseos_set_lane_delay(&new_tpr11, db, center);
        trained->tpr11 = new_tpr11;
    }
    baseos_commit_bit_delays(trained);

    /* R_2st: contiguous per-lane read refinement (tpr12) under full R/W stress. */
    u32 new_tpr12 = trained->tpr12;
    for (unsigned int db = 0; db < lanes; db++) {
        unsigned int center = 0;
        if (!baseos_refine_read_lane(trained, size, db, full_width, min_width, &center))
            return 0;
        baseos_set_lane_delay(&new_tpr12, db, center);
        trained->tpr12 = new_tpr12;
    }
    baseos_commit_bit_delays(trained);
    return 1;
}

static int baseos_cached_matches_candidate(const u32 w[32], unsigned int c)
{
    const u32 *v = dram_vendor_candidates[c];
    for (unsigned int i = 0; i < 6u; i++)
        if (w[i] != v[i]) return 0;
    for (unsigned int i = 8; i < 26u; i++)
        if (w[i] != v[i]) return 0;
    if (w[27] != v[27] || w[30] != v[30]) return 0;
    if (w[26] != v[26] && !(w[1] == SUNXI_DRAM_TYPE_LPDDR4 && w[26] == BASEOS_LPDDR4_TPR6_FB))
        return 0;
    return 1;
}

/* Fast boot path: reuse sector 16's trained DRAM block when its SID-bound tag,
 * candidate match, geometry, controller init, 30-pattern stress check, and
 * 16 KiB simple test all pass. Any mismatch or failure returns 0 so the caller
 * runs full un-cut DST from scratch. */
static unsigned long baseos_try_cached_dram(void)
{
    if (!baseos_cached_dram_valid) return 0;
    baseos_cached_dram_valid = 0;

    const u32 *w = baseos_cached_dram;
    if (!w[31] || w[31] != baseos_dram_cache_tag(w)) return 0;
    if (!(w[30] & 0x800u) || !(w[27] & BIT(30))) return 0;
    if ((w[28] & ~0x3f3f3f3fu) || (w[29] & ~0x3f3f3f3fu)) return 0;

    unsigned int match = ARRAY_SIZE(dram_vendor_candidates);
    for (unsigned int c = 0; c < ARRAY_SIZE(dram_vendor_candidates); c++) {
        if (baseos_cached_matches_candidate(w, c)) {
            match = c;
            break;
        }
    }
    if (match >= ARRAY_SIZE(dram_vendor_candidates)) return 0;

    struct dram_config config = {
        .cols = (u8)(w[6] & 0xfu),
        .rows = (u8)((w[6] >> 4) & 0xffu),
        .ranks = (w[7] & 0x1000u) ? 2u : 1u,
        .bus_full_width = (w[7] & 1u) ? 0u : 1u,
    };
    if (config.cols < 8 || config.cols > 11 || config.rows < 13 || config.rows > 17 ||
        !baseos_layout_in_window(&config))
        return 0;

    u64 geom = (1ull << (config.cols + config.rows + 3)) *
               (config.bus_full_width ? 4u : 2u) * config.ranks;
    if (!geom || (geom >> 20) > 0x7fffu)
        return 0;

    u32 expect_p1 = 0x3000u | ((u32)config.rows << 4) | (u32)config.cols;
    u32 expect_p2 = ((u32)(geom >> 20) << 16) | (config.ranks == 2 ? 0x1000u : 0u) |
                    (config.bus_full_width ? 0u : 1u);
    if (w[6] != expect_p1 || w[7] != expect_p2) return 0;

    struct dram_para cached = dram_candidates[match];
    cached.tpr6 = w[26];
    cached.tpr11 = w[28];
    cached.tpr12 = w[29];

    if (dram_checkpoint()) {
        baseos_panic_on_core_fail = 0;
        return 0;
    }
    baseos_panic_on_core_fail = 0;
    if (baseos_dram_power) {
        unsigned int millivolts = cached.type == SUNXI_DRAM_TYPE_LPDDR4 ? 1100 :
                                  cached.type == SUNXI_DRAM_TYPE_LPDDR3 ? 1200 : 1500;
        if (axp_set_dcdc3(millivolts)) return 0;
        udelay(1000);
    }
    if (!mctl_core_init(&cached, &config)) return 0;
    unsigned long size = mctl_calc_size(&config);
    if (size != (unsigned long)geom) return 0;
    baseos_set_master_priority();
    if (!baseos_memory_holds(size) ||
        baseos_memtest_lane(size, BASEOS_CACHE_CHECK_WORDS, BASEOS_ALL_LANES,
                            config.bus_full_width ? 1 : 0) != 0 ||
        !baseos_dram_simple_test(size, BASEOS_SIMPLE_WORDS))
        return 0;

    for (unsigned int i = 0; i < 32u; i++)
        trained_vendor_params[i] = w[i];
    dram_probe_attempts = match + 1u;
    dram_probe_selected_type = cached.type;
    return size;
}
#endif

void mctl_set_timing_params(const struct dram_para *para)
{
    switch (para->type) {
    case SUNXI_DRAM_TYPE_DDR3: timing_ddr3(para); return;
    case SUNXI_DRAM_TYPE_LPDDR3: timing_lpddr3(para); return;
    case SUNXI_DRAM_TYPE_LPDDR4: timing_lpddr4(para); return;
    default: dram_panic("unsupported candidate type");
    }
}

unsigned long sunxi_dram_init(void)
{
    struct dram_config config;
    volatile unsigned int candidate;
    dram_probe_attempts = 0;
    dram_probe_selected_type = 0;
    setbits_le32(SUNXI_PRCM_BASE + CCU_PRCM_RES_CAL_CTRL, BIT(8));
    clrbits_le32(SUNXI_PRCM_BASE + CCU_PRCM_OHMS240, 0x3f);
#ifdef DRAM_NATIVE
    unsigned long cached_size = baseos_try_cached_dram();
    if (cached_size)
        return cached_size;
    dram_probe_attempts = 0;
    dram_probe_selected_type = 0;
#endif

    for (candidate = 0; candidate < ARRAY_SIZE(dram_candidates); candidate++) {
        const struct dram_para *para = &dram_candidates[candidate];
        dram_probe_attempts++;
#ifdef DRAM_NATIVE
        if (dram_checkpoint()) {
            baseos_panic_on_core_fail = 0;
            continue;
        }
        baseos_panic_on_core_fail = 0;
        if (baseos_dram_power) {
            unsigned int millivolts = para->type == SUNXI_DRAM_TYPE_LPDDR4 ? 1100 :
                                     para->type == SUNXI_DRAM_TYPE_LPDDR3 ? 1200 : 1500;
            if (axp_set_dcdc3(millivolts)) continue;
            udelay(1000);
        }
        u32 vendor_tpr13 = dram_vendor_candidates[candidate][30];
        int do_dst = (vendor_tpr13 & 0x800u) && (para->tpr10 & BIT(30));

        if (do_dst) {
            u32 vrefs[2] = { para->tpr6, BASEOS_LPDDR4_TPR6_FB };
            unsigned int vref_count = (para->type == SUNXI_DRAM_TYPE_LPDDR4 &&
                                       para->tpr6 != BASEOS_LPDDR4_TPR6_FB) ? 2u : 1u;
            unsigned int min_width = ((vendor_tpr13 >> 8) & 7u) * 2u;
            if (min_width < 4u) min_width = 4u;
            volatile unsigned int vref_try;

            for (vref_try = 0; vref_try < vref_count; vref_try++) {
                struct dram_para trained = *para;
                trained.tpr6 = vrefs[vref_try];

                /* Detect geometry and verify DRAM at 360 MHz across DQS
                 * settings (0x8888..0xeeee), matching vendor boot0. */
                int low_ok = 0;
                unsigned long size = 0;
                volatile u32 low_odt;
                for (low_odt = 0x8888u; low_odt <= 0xeeeeu; low_odt += 0x2222u) {
                    if (dram_checkpoint()) {
                        baseos_panic_on_core_fail = 0;
                        continue;
                    }
                    struct dram_para low = trained;
                    low.clk = 360;
                    low.odt_en = low_odt;
                    low.tpr10 &= 0xffff0000u;
                    low.tpr11 = (para->type == SUNXI_DRAM_TYPE_LPDDR4) ? 0x10101010u : 0u;
                    low.tpr12 = 0u;

                    baseos_panic_on_core_fail = 0;
                    mctl_auto_detect_rank_width(&low, &config);
                    baseos_panic_on_core_fail = 1;
                    mctl_auto_detect_dram_size(&low, &config);
                    baseos_panic_on_core_fail = 0;
                    if (!baseos_layout_in_window(&config)) continue;
                    if (!mctl_core_init(&low, &config)) continue;
                    size = mctl_calc_size(&config);
                    if (!size || !baseos_memory_holds(size)) continue;
                    if (baseos_memtest_lane(size, BASEOS_SWEEP_WORDS, BASEOS_ALL_LANES,
                                            config.bus_full_width ? 1 : 0) == 0) {
                        low_ok = 1;
                        break;
                    }
                }
                if (!low_ok) continue;
                /* Re-arm checkpoint at the Vref boundary for 672 MHz training. */
                if (dram_checkpoint()) {
                    baseos_panic_on_core_fail = 0;
                    continue;
                }

                baseos_write_ref(size);
                if (!baseos_dram_train(&trained, &config, size, min_width)) continue;

                if (!mctl_core_init(&trained, &config)) continue;
                baseos_set_master_priority();
                if (baseos_memtest_lane(size, BASEOS_FINAL_WORDS, BASEOS_ALL_LANES,
                                        config.bus_full_width ? 1 : 0) != 0 ||
                    !baseos_dram_simple_test(size, BASEOS_SIMPLE_WORDS)) continue;

                dram_probe_selected_type = para->type;
                if (baseos_normalize_vendor_params(&config, size, candidate)) continue;
                trained_vendor_params[26] = trained.tpr6;
                trained_vendor_params[28] = trained.tpr11;
                trained_vendor_params[29] = trained.tpr12;
                trained_vendor_params[31] = baseos_dram_cache_tag(trained_vendor_params);
                return size;
            }
        } else {
            baseos_panic_on_core_fail = 0;
            mctl_auto_detect_rank_width(para, &config);
            baseos_panic_on_core_fail = 1;
            mctl_auto_detect_dram_size(para, &config);
            baseos_panic_on_core_fail = 0;
            if (!baseos_layout_in_window(&config)) continue;
            if (!mctl_core_init(para, &config)) continue;
            unsigned long size = mctl_calc_size(&config);
            if (!size || !baseos_memory_holds(size) ||
                !baseos_dram_simple_test(size, BASEOS_SIMPLE_WORDS)) continue;
            baseos_set_master_priority();
            dram_probe_selected_type = para->type;
            if (baseos_normalize_vendor_params(&config, size, candidate)) continue;
            return size;
        }
#else
        /* Upstream timeout or exhausted rank/width attempts unwind to SRAM.
         * The next mctl_core_init resets the controller and PHY again. */
        if (dram_checkpoint()) continue;
        mctl_auto_detect_rank_width(para, &config);
        mctl_auto_detect_dram_size(para, &config);
        if (!baseos_layout_in_window(&config)) continue;
        if (!mctl_core_init(para, &config)) continue;
        unsigned long size = mctl_calc_size(&config);
        if (!size || !baseos_memory_holds(size)) continue;
        /* Kept in the same translation unit as upstream's static helper. */
        baseos_set_master_priority();
        dram_probe_selected_type = para->type;
        return size;
#endif
    }
    panic("all DRAM candidates failed");
}
