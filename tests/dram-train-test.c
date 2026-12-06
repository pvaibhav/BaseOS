/* Host unit tests for native SPL DRAM delay training in dram-select.c.
 *
 * Models an H700 memory controller and PHY with independent per-byte-lane
 * write and read delay eyes relative to DQS (2 * odt_en nibble), 360 MHz wide
 * windows, aliasing, glitches, Vref (tpr6) sensitivity, and timeout unwinds.
 */
#include <assert.h>
#include <stdbool.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define BIT(n) (1u << (n))
#define CFG_SYS_SDRAM_BASE 0x40000000ul
#define SUNXI_PRCM_BASE 0ul
#define CCU_PRCM_RES_CAL_CTRL 0ul
#define CCU_PRCM_OHMS240 0ul
#define SUNXI_DRAM_TYPE_DDR3 3u
#define SUNXI_DRAM_TYPE_LPDDR3 7u
#define SUNXI_DRAM_TYPE_LPDDR4 8u

struct dram_para {
    u32 clk;
    u32 type;
    u32 dx_odt;
    u32 dx_dri;
    u32 ca_dri;
    u32 odt_en;
    u32 tpr0;
    u32 tpr2;
    u32 tpr6;
    u32 tpr10;
    u32 tpr11;
    u32 tpr12;
};

struct dram_config {
    u8 cols;
    u8 rows;
    u8 ranks;
    u8 bus_full_width;
};

static void setbits_le32(unsigned long addr, u32 val) { (void)addr; (void)val; }
static void clrbits_le32(unsigned long addr, u32 val) { (void)addr; (void)val; }
static void udelay(unsigned long us) { (void)us; }

/* Simulated DRAM storage: small sparse page table (4 KiB pages) mapped mod real_size. */
#define SIM_MAX_PAGES 256
#define SIM_PAGE_SIZE 4096ul

struct sim_page {
    unsigned long base;
    uint8_t data[SIM_PAGE_SIZE];
    int used;
};

struct sim_state {
    u32 working_type;
    struct dram_config detected;
    unsigned long real_size;
    int broken;
    int timeout_on_wrong_type;
    u32 min_low_odt;
    int low_bad_geom_below_odt;       /* report oversized (11,17,1,1) when low odt_en < min_low_odt */
    u32 low_aliased_below_odt;        /* report aliased 2 GiB (10,16,1,1) when low odt_en < this */
    int low_size_core_fail_below_odt; /* fail mctl_core_init inside mctl_auto_detect_dram_size below min_low_odt */
    u32 low_timeout_odt;              /* call dram_panic when low odt_en == low_timeout_odt */
    int w2_seen;                      /* 1 after W_2st starts mutating tpr11 */
    int r2_trace[128];                /* lane 0 read delays committed during R_2st */
    unsigned int r2_trace_len;
    u32 required_tpr6;          /* 0 = any tpr6 passes */
    int tpr6_fails_in_write;    /* require required_tpr6 only on write/final (not R_1st) */
    int tpr6_panics_672;        /* panic in 672 MHz mctl_core_init when tpr6 != required_tpr6 */
    int wipe_dram_on_672_init;  /* simulate mctl_core_init losing 360 MHz reference pattern */

    /* Effective DQ - 2*DQS passing ranges per byte lane at 672 MHz. */
    int w_min[4], w_max[4];
    int r_min[4], r_max[4];
    /* Optional second-beat ranges for 16-bit bus (bytes 2 and 3). */
    int two_beat_16bit;
    /* Optional island before the real eye (effective delay). */
    int w_glitch_lane, w_glitch_lo, w_glitch_hi;
    int r_glitch_lane, r_glitch_lo, r_glitch_hi;
    /* Optional gap inside read eye during R_2st (after W_2st) to test contiguity. */
    int r2_gap_lane, r2_gap_lo, r2_gap_hi;
    int in_r2_phase;
    /* Optional corruption on final stress test only (simulates late failure). */
    int fail_final;
    /* Simulated 128-bit H700 Silicon ID (0x03006200..0x0300620c). */
    u32 sid[4];
    int panic_first_core_init;

    /* Live controller state programmed by mctl_core_init / baseos_apply_bit_delays. */
    struct dram_para active;
    int active_valid;
    unsigned int core_inits;
    unsigned int bit_delay_writes;
    unsigned int dcdc3_calls;
    unsigned int last_dcdc3_mv;
    int panicked;

    struct sim_page pages[SIM_MAX_PAGES];
};

static struct sim_state sim;
static jmp_buf checkpoint_env;
static jmp_buf panic_env;

static void sim_reset(void)
{
    memset(&sim, 0, sizeof(sim));
    sim.working_type = SUNXI_DRAM_TYPE_LPDDR4;
    sim.sid[0] = 0x00007c00u;
    sim.sid[1] = 0xac001089u;
    sim.sid[2] = 0xc8958872u;
    sim.sid[3] = 0x000000d2u;
    sim.detected = (struct dram_config){ .cols = 10, .rows = 15, .ranks = 1, .bus_full_width = 1 };
    sim.real_size = 1ul << 30;
    sim.w_glitch_lane = -1;
    sim.r_glitch_lane = -1;
    sim.r2_gap_lane = -1;
    /* Default RG35XX Plus-like unit whose true eye is centered near mainline
     * 0x1b1f1e1c / 0x06060606 (with odt_en 0x7887bbbb: W DQS=7,8,8,7; R DQS=b,b,b,b). */
    const int w_center[4] = { 0x1c, 0x1e, 0x1f, 0x1b };
    const int r_center[4] = { 0x06, 0x06, 0x06, 0x06 };
    const int w_dqs[4] = { 7, 8, 8, 7 };
    const int r_dqs[4] = { 11, 11, 11, 11 };
    for (int i = 0; i < 4; i++) {
        sim.w_min[i] = w_center[i] - 2 * w_dqs[i] - 6;
        sim.w_max[i] = w_center[i] - 2 * w_dqs[i] + 6;
        sim.r_min[i] = r_center[i] - 2 * r_dqs[i] - 6;
        sim.r_max[i] = r_center[i] - 2 * r_dqs[i] + 6;
    }
}

static uint8_t *sim_page_ptr(unsigned long off)
{
    off %= sim.real_size;
    unsigned long page_base = off & ~(SIM_PAGE_SIZE - 1ul);
    unsigned long page_off = off & (SIM_PAGE_SIZE - 1ul);
    for (int i = 0; i < SIM_MAX_PAGES; i++) {
        if (sim.pages[i].used && sim.pages[i].base == page_base)
            return &sim.pages[i].data[page_off];
        if (!sim.pages[i].used) {
            sim.pages[i].used = 1;
            sim.pages[i].base = page_base;
            memset(sim.pages[i].data, 0, SIM_PAGE_SIZE);
            return &sim.pages[i].data[page_off];
        }
    }
    fprintf(stderr, "sim_page_ptr: out of pages\n");
    abort();
}

static int lane_delay_ok(int is_write, unsigned int byte_idx)
{
    if (sim.broken || !sim.active_valid) return 0;
    if (sim.active.type != sim.working_type) return 0;
    if (sim.active.clk == 360) {
        return sim.active.odt_en >= sim.min_low_odt;
    }
    if (sim.required_tpr6 && sim.active.tpr6 != sim.required_tpr6) {
        if (!sim.tpr6_fails_in_write || is_write)
            return 0;
    }
    if (sim.fail_final && sim.core_inits >= 3)
        return 0;

    /* Non-DST DDR3 bank does not use 6-bit packed delays. */
    if (!(sim.active.tpr10 & BIT(30)))
        return 1;

    /* On a 16-bit bus, physical lane (byte_idx & 1) supplies both beats. */
    unsigned int phys_lane = sim.two_beat_16bit ? (byte_idx & 1u) : byte_idx;
    u32 reg = is_write ? sim.active.tpr11 : sim.active.tpr12;
    int dq = (int)((reg >> (phys_lane * 8u)) & 0x3fu);
    unsigned int shift = (is_write ? 16u : 0u) + phys_lane * 4u;
    int dqs = (int)((sim.active.odt_en >> shift) & 0xfu);
    int eff = dq - 2 * dqs;

    if (!is_write && sim.in_r2_phase && (int)byte_idx == sim.r2_gap_lane &&
        eff >= sim.r2_gap_lo && eff <= sim.r2_gap_hi)
        return 0;

    int lo = is_write ? sim.w_min[byte_idx] : sim.r_min[byte_idx];
    int hi = is_write ? sim.w_max[byte_idx] : sim.r_max[byte_idx];
    if (eff >= lo && eff <= hi) return 1;
    if (is_write && (int)byte_idx == sim.w_glitch_lane &&
        eff >= sim.w_glitch_lo && eff <= sim.w_glitch_hi) return 1;
    if (!is_write && (int)byte_idx == sim.r_glitch_lane &&
        eff >= sim.r_glitch_lo && eff <= sim.r_glitch_hi) return 1;
    return 0;
}

static u32 host_dram_rd32(unsigned long off)
{
    assert((off & 3ul) == 0);
    u32 val = 0;
    for (unsigned int lane = 0; lane < 4; lane++) {
        uint8_t b = *sim_page_ptr(off + lane);
        if (!lane_delay_ok(0, lane)) b ^= 0x5au;
        val |= (u32)b << (lane * 8u);
    }
    return val;
}

static void host_dram_wr32(unsigned long off, u32 val)
{
    assert((off & 3ul) == 0);
    for (unsigned int lane = 0; lane < 4; lane++) {
        uint8_t b = (uint8_t)((val >> (lane * 8u)) & 0xffu);
        if (!lane_delay_ok(1, lane)) b ^= 0xa5u;
        *sim_page_ptr(off + lane) = b;
    }
}

static u64 host_dram_rd64(unsigned long off)
{
    assert((off & 7ul) == 0); /* Enforce AArch64 Device-nGnRnE 8-byte alignment! */
    return (u64)host_dram_rd32(off) | ((u64)host_dram_rd32(off + 4ul) << 32);
}

static void host_dram_wr64(unsigned long off, u64 val)
{
    assert((off & 7ul) == 0); /* Enforce AArch64 Device-nGnRnE 8-byte alignment! */
    host_dram_wr32(off, (u32)val);
    host_dram_wr32(off + 4ul, (u32)(val >> 32));
}

static u32 host_sid_word(unsigned int idx)
{
    assert(idx < 4u);
    return sim.sid[idx];
}

/* Mocked U-Boot SPL DRAM primitives. */
static int axp_set_dcdc3(unsigned int mv)
{
    sim.dcdc3_calls++;
    sim.last_dcdc3_mv = mv;
    return 0;
}

void dram_panic(const char *msg, ...)
{
    (void)msg;
    longjmp(checkpoint_env, 1);
}

static void __attribute__((noreturn)) panic(const char *msg)
{
    (void)msg;
    sim.panicked = 1;
    longjmp(panic_env, 1);
}

#define dram_checkpoint() setjmp(checkpoint_env)

bool baseos_checked_core_init(const struct dram_para *para, const struct dram_config *config);

static void mctl_auto_detect_rank_width(const struct dram_para *para, struct dram_config *config)
{
    if (para->type != sim.working_type && sim.timeout_on_wrong_type)
        dram_panic("timeout");
    if (para->clk == 360 && sim.low_timeout_odt && para->odt_en == sim.low_timeout_odt)
        dram_panic("low-clock timeout");
    if (para->clk == 360 && sim.low_size_core_fail_below_odt) {
        /* Upstream rank_width tries rank=2 first and expects false without unwinding. */
        struct dram_config probe = { .cols = 8, .rows = 13, .ranks = 2, .bus_full_width = 1 };
        assert(!baseos_checked_core_init(para, &probe));
    }
    *config = sim.detected;
}

static void mctl_auto_detect_dram_size(const struct dram_para *para, struct dram_config *config)
{
    if (para->clk == 360 && sim.low_size_core_fail_below_odt) {
        /* Mirror upstream mctl_auto_detect_dram_size ignoring mctl_core_init's
         * return value (remapped to baseos_checked_core_init in the SPL build). */
        struct dram_config probe = { .cols = 11, .rows = 17, .ranks = config->ranks,
                                     .bus_full_width = config->bus_full_width };
        (void)baseos_checked_core_init(para, &probe);
        assert(sim.active_valid && "must not touch DRAM with disabled masters");
    }
    if (para->clk == 360 && sim.low_bad_geom_below_odt && para->odt_en < sim.min_low_odt) {
        *config = (struct dram_config){ .cols = 11, .rows = 17, .ranks = 1, .bus_full_width = 1 };
        return;
    }
    if (para->clk == 360 && sim.low_aliased_below_odt && para->odt_en < sim.low_aliased_below_odt) {
        *config = (struct dram_config){ .cols = 10, .rows = 16, .ranks = 1, .bus_full_width = 1 };
        return;
    }
    *config = sim.detected;
}

static bool mctl_core_init(const struct dram_para *para, const struct dram_config *config)
{
    sim.core_inits++;
    if (sim.panic_first_core_init) {
        sim.panic_first_core_init = 0;
        dram_panic("cached core init panic");
    }
    if (para->type != sim.working_type) {
        sim.active_valid = 0;
        return false;
    }
    if (para->clk == 360 && sim.low_size_core_fail_below_odt) {
        if (config->ranks == 2) {
            sim.active_valid = 0;
            return false;
        }
        if (config->rows == 17 && para->odt_en < sim.min_low_odt) {
            sim.active_valid = 0;
            return false;
        }
    }
    if (para->clk != 360 && sim.tpr6_panics_672 && sim.required_tpr6 &&
        para->tpr6 != sim.required_tpr6)
        dram_panic("672 MHz vref timeout");
    if (para->clk != 360 && sim.wipe_dram_on_672_init) {
        /* Wipe simulated DRAM contents once on transition to 672 MHz. */
        sim.wipe_dram_on_672_init = 0;
        for (int i = 0; i < SIM_MAX_PAGES; i++)
            if (sim.pages[i].used) memset(sim.pages[i].data, 0, SIM_PAGE_SIZE);
    }
    if (para->clk != 360 && !sim.w2_seen) {
        sim.in_r2_phase = 0;
        sim.r2_trace_len = 0;
    } else if (para->clk == 360) {
        sim.w2_seen = 0;
        sim.in_r2_phase = 0;
        sim.r2_trace_len = 0;
    }
    sim.active = *para;
    sim.active_valid = 1;
    return true;
}

static unsigned long mctl_calc_size(const struct dram_config *config)
{
    /* Upstream mctl_calc_size probes DRAM at 3/4 size to catch 3 GiB aliasing;
     * calling it before mctl_core_init deadlocks the AXI bus until WDT reset. */
    assert(sim.active_valid && "mctl_calc_size called before mctl_core_init");
    return (1ul << (config->cols + config->rows + 3)) *
           (config->bus_full_width ? 4ul : 2ul) * config->ranks;
}

void baseos_set_master_priority(void) {}

void baseos_apply_bit_delays(const struct dram_para *para)
{
    sim.bit_delay_writes++;
    if (para->tpr11 != sim.active.tpr11) {
        sim.w2_seen = 1;
        if (sim.r2_gap_lane >= 0)
            sim.in_r2_phase = 1;
    } else if (sim.w2_seen && sim.r2_trace_len < ARRAY_SIZE(sim.r2_trace)) {
        sim.r2_trace[sim.r2_trace_len++] = (int)(para->tpr12 & 0x3fu);
    }
    sim.active.odt_en = para->odt_en;
    sim.active.tpr11 = para->tpr11;
    sim.active.tpr12 = para->tpr12;
}

void timing_ddr3(const struct dram_para *para) { (void)para; }
void timing_lpddr3(const struct dram_para *para) { (void)para; }
void timing_lpddr4(const struct dram_para *para) { (void)para; }

/* Candidate table modeled on rg35xxplus + rg28xx DDR3 fallback:
 *   [0] rg35xxplus bank 0: LPDDR4 with aggressive factory tpr11=0x25282924, tpr6=0x3c808080
 *   [1] LPDDR3 bank: tpr10=0x402f4489, tpr13=0x8c60
 *   [2] DDR3 bank (non-DST): tpr10=0x00f83438, tpr13=0x40
 */
static const struct dram_para dram_candidates[] = {
    { .clk=672, .type=8, .dx_odt=0x08080808u, .dx_dri=0x0e0e0e0eu, .ca_dri=0x0e0eu,
      .odt_en=0x7887bbbbu, .tpr0=0, .tpr2=1, .tpr6=0x3c808080u, .tpr10=0x402f6633u,
      .tpr11=0x25282924u, .tpr12=0x07080908u },
    { .clk=672, .type=7, .dx_odt=0x06060606u, .dx_dri=0x0d0d0d0du, .ca_dri=0x1919u,
      .odt_en=0x9988eeeeu, .tpr0=0, .tpr2=1, .tpr6=0x2fb08080u, .tpr10=0x402f4489u,
      .tpr11=0x0e0e0f0eu, .tpr12=0x0f10110fu },
    { .clk=792, .type=3, .dx_odt=0x08080808u, .dx_dri=0x0e0e0e0eu, .ca_dri=0x0e0eu,
      .odt_en=0x00000001u, .tpr0=0, .tpr2=0, .tpr6=0x33808080u, .tpr10=0x00f83438u,
      .tpr11=0x00000000u, .tpr12=0x00000000u },
};

static const unsigned int dram_vendor_candidates[][32] = {
    { 672, 8, 0x08080808u, 0x0e0e0e0eu, 0x0e0eu, 0x7887bbbbu, 0x30fau, 0x04000000u,
      0, 0x34, 0x1b, 0x33, 0, 0, 0, 4, 0x72, 0, 9, 0, 0, 0x24,
      0, 0, 1, 0, 0x3c808080u, 0x402f6633u, 0x25282924u, 0x07080908u, 0x02008c60u, 0 },
    { 672, 7, 0x06060606u, 0x0d0d0d0du, 0x1919u, 0x9988eeeeu, 0x30fau, 0x00001000u,
      0, 0xc3, 6, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 1, 0, 0x2fb08080u, 0x402f4489u, 0x0e0e0f0eu, 0x0f10110fu, 0x00008c60u, 0 },
    { 792, 3, 0x08080808u, 0x0e0e0e0eu, 0x0e0eu, 0x00000001u, 0x30fau, 0x00001000u,
      0, 4, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0x33808080u, 0x00f83438u, 0x00000000u, 0x00000000u, 0x00000040u, 0 },
};

/* Include the real SPL source directly! */
#define DRAM_NATIVE 1
#define BASEOS_DRAM_HOST_TEST 1
#include "../experiments/h700-boot-speed/spl/dram-select.c"

static unsigned long run_init(void)
{
    if (setjmp(panic_env) != 0) return 0;
    return sunxi_dram_init();
}

static void test_rg35xxplus_recovers_from_bad_factory_delays(void)
{
    sim_reset();
    baseos_dram_power = 1;
    unsigned long sz = run_init();
    assert(sz == (1ul << 30));
    assert(!sim.panicked);
    assert(dram_probe_attempts == 1);
    assert(dram_probe_selected_type == SUNXI_DRAM_TYPE_LPDDR4);
    assert(sim.last_dcdc3_mv == 1100);
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x1b1f1e1cu);
    assert(vp[29] == 0x06060606u);
    assert(vp[26] == 0x3c808080u);
    assert(vp[6] == 0x30fau && vp[7] == 0x04000000u);
    /* Active controller must be left at 672 MHz with original odt_en and trained delays. */
    assert(sim.active.clk == 672);
    assert(sim.active.odt_en == 0x7887bbbbu);
    assert(sim.active.tpr11 == 0x1b1f1e1cu);
    assert(sim.active.tpr12 == 0x06060606u);
    printf("PASS: rg35xxplus recovers from bad factory 0x25282924 -> 0x%08x / 0x%08x\n",
           vp[28], vp[29]);
}

static void test_asymmetric_per_lane_eyes(void)
{
    sim_reset();
    const int w_c[4] = { 0x12, 0x26, 0x1d, 0x30 };
    const int r_c[4] = { 0x0a, 0x14, 0x0c, 0x18 };
    const int w_dqs[4] = { 7, 8, 8, 7 };
    const int r_dqs[4] = { 11, 11, 11, 11 };
    for (int i = 0; i < 4; i++) {
        sim.w_min[i] = w_c[i] - 2 * w_dqs[i] - 5;
        sim.w_max[i] = w_c[i] - 2 * w_dqs[i] + 5;
        sim.r_min[i] = r_c[i] - 2 * r_dqs[i] - 5;
        sim.r_max[i] = r_c[i] - 2 * r_dqs[i] + 5;
    }
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x301d2612u);
    assert(vp[29] == 0x180c140au);
    printf("PASS: asymmetric per-lane eyes -> tpr11=0x%08x tpr12=0x%08x\n", vp[28], vp[29]);
}

static void test_left_boundary_odt_shift(void)
{
    sim_reset();
    /* Lane 0 read eye relative to dqs=11 spans [-4, 14] -> center = 5, crosses 0! */
    sim.r_min[0] = -4 - 2 * 11;
    sim.r_max[0] = 14 - 2 * 11;
    /* Lane 2 write eye relative to dqs=8 spans [-2, 14] -> center = 6, crosses 0! */
    sim.w_min[2] = -2 - 2 * 8;
    sim.w_max[2] = 14 - 2 * 8;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert((vp[29] & 0xffu) == 5u);
    assert(((vp[28] >> 16) & 0xffu) == 6u);
    assert(sim.active.odt_en == 0x7887bbbbu);
    printf("PASS: left boundary odt_en shift -> R0=%u W2=%u\n",
           vp[29] & 0xffu, (vp[28] >> 16) & 0xffu);
}

static void test_right_boundary_odt_shift(void)
{
    sim_reset();
    /* Lane 1 write eye relative to dqs=8 spans [50, 66] -> center = 58, crosses 63! */
    sim.w_min[1] = 50 - 2 * 8;
    sim.w_max[1] = 66 - 2 * 8;
    /* Lane 3 read eye relative to dqs=11 spans [52, 66] -> center = 59, crosses 63! */
    sim.r_min[3] = 52 - 2 * 11;
    sim.r_max[3] = 66 - 2 * 11;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(((vp[28] >> 8) & 0xffu) == 58u);
    assert(((vp[29] >> 24) & 0xffu) == 59u);
    assert(sim.active.odt_en == 0x7887bbbbu);
    printf("PASS: right boundary odt_en shift -> W1=%u R3=%u\n",
           (vp[28] >> 8) & 0xffu, (vp[29] >> 24) & 0xffu);
}

static void test_fake_glitch_window_ignored(void)
{
    sim_reset();
    /* 2-tap glitch at d=4..5 on write lane 0 before the real eye at 22..34 (center 28=0x1c). */
    sim.w_glitch_lane = 0;
    sim.w_glitch_lo = 4 - 2 * 7;
    sim.w_glitch_hi = 5 - 2 * 7;
    /* 2-tap glitch at d=1..2 on read lane 1 before real eye at 12..24 (center 18). */
    sim.r_min[1] = 12 - 2 * 11;
    sim.r_max[1] = 24 - 2 * 11;
    sim.r_glitch_lane = 1;
    sim.r_glitch_lo = 1 - 2 * 11;
    sim.r_glitch_hi = 2 - 2 * 11;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert((vp[28] & 0xffu) == 0x1cu);
    assert(((vp[29] >> 8) & 0xffu) == 18u);
    printf("PASS: fake glitch windows (< 3 taps) ignored\n");
}

static void test_narrow_eye_rejected(void)
{
    sim_reset();
    /* Width = 7 taps (< min_width 8) on write lane 2 -> must reject LPDDR4 and fail all. */
    sim.w_min[2] = 25 - 2 * 8;
    sim.w_max[2] = 31 - 2 * 8;
    assert(run_init() == 0);
    assert(sim.panicked);
    assert(dram_probe_attempts == 3);
    printf("PASS: narrow eye (7 < 8 taps) rejected cleanly\n");
}

static void test_lpddr4_tpr6_fallback(void)
{
    sim_reset();
    sim.required_tpr6 = 0x40808080u; /* Bank 0 has 0x3c808080 -> must fall back to 0x40808080! */
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[26] == 0x40808080u);
    assert(vp[28] == 0x1b1f1e1cu);
    assert(vp[29] == 0x06060606u);
    printf("PASS: LPDDR4 tpr6 fallback 0x3c808080 -> 0x%08x\n", vp[26]);
}

static void test_360mhz_odt_retry(void)
{
    sim_reset();
    sim.min_low_odt = 0xccccu; /* Fails 0x8888 and 0xaaaa at 360 MHz, passes 0xcccc. */
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x1b1f1e1cu);
    printf("PASS: 360 MHz odt_en retry succeeded at 0xcccc\n");
}

static void test_lpddr3_candidate_and_timeout_unwind(void)
{
    sim_reset();
    sim.working_type = SUNXI_DRAM_TYPE_LPDDR3;
    sim.timeout_on_wrong_type = 1;
    /* LPDDR3 bank 1 has odt_en = 0x9988eeee (W DQS = 8,8,9,9; R DQS = e,e,e,e). */
    const int w_dqs[4] = { 8, 8, 9, 9 };
    const int r_dqs[4] = { 14, 14, 14, 14 };
    for (int i = 0; i < 4; i++) {
        sim.w_min[i] = 15 - 2 * w_dqs[i] - 5;
        sim.w_max[i] = 15 - 2 * w_dqs[i] + 5;
        sim.r_min[i] = 16 - 2 * r_dqs[i] - 5;
        sim.r_max[i] = 16 - 2 * r_dqs[i] + 5;
    }
    assert(run_init() == (1ul << 30));
    assert(dram_probe_attempts == 2);
    assert(dram_probe_selected_type == SUNXI_DRAM_TYPE_LPDDR3);
    assert(sim.last_dcdc3_mv == 1200);
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x0f0f0f0fu);
    assert(vp[29] == 0x10101010u);
    printf("PASS: LPDDR3 selected after LPDDR4 timeout unwind -> 0x%08x / 0x%08x\n",
           vp[28], vp[29]);
}

static void test_16bit_bus_only_trains_two_lanes(void)
{
    sim_reset();
    sim.detected = (struct dram_config){ .cols = 10, .rows = 15, .ranks = 1, .bus_full_width = 0 };
    sim.real_size = 512ul << 20;
    sim.two_beat_16bit = 1;
    /* Two-beat 16-bit model: beat 1 (bytes 0/1) passes [24, 42] (center 33),
     * beat 2 (bytes 2/3) passes [34, 42] (intersection [34, 42], center 38).
     * If beat 2 were ignored, the sweep would pick 33 which fails beat 2! */
    const int w_dqs[2] = { 7, 8 };
    const int r_dqs[2] = { 11, 11 };
    for (int lane = 0; lane < 2; lane++) {
        sim.w_min[lane]     = 24 - 2 * w_dqs[lane];
        sim.w_max[lane]     = 42 - 2 * w_dqs[lane];
        sim.w_min[lane + 2] = 34 - 2 * w_dqs[lane];
        sim.w_max[lane + 2] = 42 - 2 * w_dqs[lane];
        sim.r_min[lane]     = 4  - 2 * r_dqs[lane];
        sim.r_max[lane]     = 22 - 2 * r_dqs[lane];
        sim.r_min[lane + 2] = 14 - 2 * r_dqs[lane];
        sim.r_max[lane + 2] = 22 - 2 * r_dqs[lane];
    }
    assert(run_init() == (512ul << 20));
    const u32 *vp = baseos_selected_vendor_params();
    assert((vp[28] & 0xffffu) == 0x2626u); /* 38 (0x26) passes both beats */
    assert((vp[28] >> 16) == 0x1b1fu);     /* upper 2 lanes keep LPDDR4 seed */
    assert((vp[29] & 0xffffu) == 0x1212u); /* 18 (0x12) passes both beats */
    assert((vp[29] >> 16) == 0x0606u);     /* upper 2 lanes keep LPDDR4 seed */
    assert((vp[7] & 1u) == 1u);            /* half-width bit set */
    printf("PASS: 16-bit bus trains both beats of lanes 0..1 -> W=0x%04x R=0x%04x\n",
           vp[28] & 0xffffu, vp[29] & 0xffffu);
}

static void test_marginal_clamped_boundary_rejected(void)
{
    /* Eye spans [-8, 1] at orig_dqs (width 10 after DQS shift, but clamped tap 0
     * only has 1 tap of right margin -> must be rejected!). */
    sim_reset();
    sim.r_min[0] = -8 - 2 * 11;
    sim.r_max[0] = 1 - 2 * 11;
    assert(run_init() == 0);
    assert(sim.panicked);

    /* Right-side symmetric case: [62, 72] at orig_dqs -> clamped tap 63 has
     * only 1 tap of left margin -> must be rejected! */
    sim_reset();
    sim.w_min[1] = 62 - 2 * 8;
    sim.w_max[1] = 72 - 2 * 8;
    assert(run_init() == 0);
    assert(sim.panicked);
    printf("PASS: marginal boundary-clamped eyes [-8,1] and [62,72] rejected\n");
}

static void test_sub_minimum_island_skipped_for_real_eye(void)
{
    sim_reset();
    /* 6-tap sub-minimum island [8, 13] ahead of valid [22, 34] (center 28=0x1c). */
    sim.w_glitch_lane = 0;
    sim.w_glitch_lo = 8 - 2 * 7;
    sim.w_glitch_hi = 13 - 2 * 7;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert((vp[28] & 0xffu) == 0x1cu);
    printf("PASS: sub-minimum 6-tap island [8,13] skipped for real eye [22,34]\n");
}

static void test_r2_split_island_gap_rejected(void)
{
    sim_reset();
    /* Lane 0 read eye is [19, 28] during R_1st (center 23), then splits into
     * [19, 23] (5 taps) and [26, 28] (3 taps) with failing gap 24..25 during R_2st.
     * R_2st starts at passing tap 23, runs the outward step-1 walk, must NOT jump
     * across 24..25, falls back to full sweep, and rejects both narrow islands. */
    sim.r_min[0] = 19 - 2 * 11;
    sim.r_max[0] = 28 - 2 * 11;
    sim.r2_gap_lane = 0;
    sim.r2_gap_lo = 24 - 2 * 11;
    sim.r2_gap_hi = 25 - 2 * 11;
    assert(run_init() == 0);
    assert(sim.panicked);
    /* Verify the outward step-1 walk actually ran from start=23 (not a blind sweep from 0). */
    const int expected_walk[] = { 23, 22, 21, 20, 19, 18, 24 };
    assert(sim.r2_trace_len >= ARRAY_SIZE(expected_walk));
    for (unsigned int i = 0; i < ARRAY_SIZE(expected_walk); i++)
        assert(sim.r2_trace[i] == expected_walk[i]);
    printf("PASS: R_2st split-island gap [19,23]+[26,28] walked 23->18,24 and rejected\n");
}

static void test_marginal_boundary_eye_skips_to_valid_later_eye(void)
{
    sim_reset();
    /* Marginal boundary window [-8, 1] (fails restored-DQS margin) followed by
     * valid later eye [22, 34] (center 28 = 0x1c). Sweep must skip [-8, 1] and
     * select [22, 34] instead of aborting the lane. */
    sim.r_glitch_lane = 0;
    sim.r_glitch_lo = -8 - 2 * 11;
    sim.r_glitch_hi = 1 - 2 * 11;
    sim.r_min[0] = 22 - 2 * 11;
    sim.r_max[0] = 34 - 2 * 11;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert((vp[29] & 0xffu) == 0x1cu);
    printf("PASS: marginal boundary eye [-8,1] skipped for valid later eye [22,34]\n");
}

static void test_r2_narrow_island_recovers_later_valid_eye(void)
{
    sim_reset();
    /* R_1st selects center 12 inside [8, 16]; during R_2st [13, 16] fails leaving
     * narrow island [8, 12] around start=12 while valid eye [24, 36] (center 30)
     * exists later. R_2st must fall back to full sweep and recover tap 30 (0x1e). */
    sim.r_min[0] = 8 - 2 * 11;
    sim.r_max[0] = 16 - 2 * 11;
    sim.r2_gap_lane = 0;
    sim.r2_gap_lo = 13 - 2 * 11;
    sim.r2_gap_hi = 16 - 2 * 11;
    sim.r_glitch_lane = 0;
    sim.r_glitch_lo = 24 - 2 * 11;
    sim.r_glitch_hi = 36 - 2 * 11;
    assert(run_init() == (1ul << 30));
    const int expected_walk[] = { 12, 11, 10, 9, 8, 7, 13 };
    assert(sim.r2_trace_len >= ARRAY_SIZE(expected_walk));
    for (unsigned int i = 0; i < ARRAY_SIZE(expected_walk); i++)
        assert(sim.r2_trace[i] == expected_walk[i]);
    const u32 *vp = baseos_selected_vendor_params();
    assert((vp[29] & 0xffu) == 0x1eu);
    printf("PASS: R_2st narrow island [8,12] walked 12->7,13 and recovered [24,36]\n");
}

static void test_360mhz_size_core_init_failure_retries_odt(void)
{
    sim_reset();
    /* mctl_core_init fails inside mctl_auto_detect_dram_size below 0xcccc.
     * baseos_checked_core_init must allow rank_width's rank=2 probe to return false
     * and unwind dram_size's ignored failure so low_odt retries up to 0xcccc. */
    sim.min_low_odt = 0xccccu;
    sim.low_size_core_fail_below_odt = 1;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x1b1f1e1cu && vp[29] == 0x06060606u);
    printf("PASS: 360 MHz mctl_auto_detect_dram_size core failure unwinds and retries odt_en\n");
}

static void test_360mhz_aliased_size_retries_odt(void)
{
    sim_reset();
    /* 1 GiB physical RAM with working 360 MHz data path reports aliased 2 GiB
     * at 0x8888 (where repeated-pattern stress test would pass!) and true 1 GiB
     * at 0xaaaa. baseos_memory_holds(size) in the DQS loop must reject 0x8888. */
    sim.low_aliased_below_odt = 0xaaaau;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x1b1f1e1cu && vp[29] == 0x06060606u);
    printf("PASS: 360 MHz aliased 2 GiB rejected inside DQS loop and recovered at 0xaaaa\n");
}

static void test_360mhz_geometry_and_timeout_retry(void)
{
    sim_reset();
    /* 0x8888 yields bad oversized geometry; 0xaaaa times out; 0xcccc succeeds! */
    sim.min_low_odt = 0xccccu;
    sim.low_bad_geom_below_odt = 1;
    sim.low_timeout_odt = 0xaaaau;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x1b1f1e1cu && vp[29] == 0x06060606u);
    printf("PASS: 360 MHz bad-geometry + timeout recovered at odt_en=0xcccc\n");
}

static void test_lpddr4_tpr6_fallback_on_write_and_panic(void)
{
    /* Case A: R_1st passes on 0x3c808080, but W_2st fails until 0x40808080. */
    sim_reset();
    sim.required_tpr6 = 0x40808080u;
    sim.tpr6_fails_in_write = 1;
    assert(run_init() == (1ul << 30));
    assert(baseos_selected_vendor_params()[26] == 0x40808080u);

    /* Case B: 672 MHz mctl_core_init panics on 0x3c808080, recovers on 0x40808080. */
    sim_reset();
    sim.required_tpr6 = 0x40808080u;
    sim.tpr6_panics_672 = 1;
    assert(run_init() == (1ul << 30));
    assert(baseos_selected_vendor_params()[26] == 0x40808080u);
    printf("PASS: LPDDR4 tpr6 fallback covers W_2st failure and 672 MHz panic\n");
}

static void test_ref_pattern_wipe_fallback(void)
{
    sim_reset();
    sim.wipe_dram_on_672_init = 1;
    assert(run_init() == (1ul << 30));
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x1b1f1e1cu && vp[29] == 0x06060606u);
    printf("PASS: 672 MHz reference-wipe fallback recovers exact eye\n");
}

static void test_ddr3_non_dst_path(void)
{
    sim_reset();
    sim.working_type = SUNXI_DRAM_TYPE_DDR3;
    assert(run_init() == (1ul << 30));
    assert(dram_probe_attempts == 3);
    assert(dram_probe_selected_type == SUNXI_DRAM_TYPE_DDR3);
    assert(sim.bit_delay_writes == 0); /* DST skipped on DDR3 */
    assert(sim.last_dcdc3_mv == 1500);
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[30] == (0x40u | 0x6001u)); /* DDR3 resume guard still applied */
    printf("PASS: DDR3 skips DST and passes direct init + simple test\n");
}

static void test_aliasing_and_final_failure_rejected(void)
{
    /* Case A: detected 1 GiB on 512 MiB physical RAM -> rejected by 360 MHz / final test. */
    sim_reset();
    sim.real_size = 512ul << 20;
    assert(run_init() == 0);
    assert(sim.panicked);

    /* Case B: passes sweeps, fails final verification -> rejected. */
    sim_reset();
    sim.fail_final = 1;
    assert(run_init() == 0);
    assert(sim.panicked);
    printf("PASS: aliasing and final verification failure rejected cleanly\n");
}

static void test_cached_dram_fast_path_skips_dst(void)
{
    /* Boot 1: no cache -> runs full DST and produces SID-tagged block. */
    sim_reset();
    assert(run_init() == (1ul << 30));
    u32 saved[32];
    memcpy(saved, baseos_selected_vendor_params(), sizeof(saved));
    assert(saved[31] != 0u);
    assert(sim.bit_delay_writes > 0);

    /* Boot 2: feed cached block on same SID -> skips DST completely! */
    sim_reset();
    baseos_set_cached_dram(saved);
    assert(run_init() == (1ul << 30));
    assert(sim.core_inits == 1);
    assert(sim.bit_delay_writes == 0);
    assert(memcmp(baseos_selected_vendor_params(), saved, sizeof(saved)) == 0);
    printf("PASS: SID-matched cached DRAM skips DST (1 core init, 0 delay sweeps)\n");
}

static void test_cached_dram_different_sid_retrains(void)
{
    /* Unit A trains shifted eye and saves SID-tagged block. */
    sim_reset();
    const int w_dqs[4] = { 7, 8, 8, 7 };
    const int unit_a_w[4] = { 0x24, 0x29, 0x28, 0x25 };
    for (int i = 0; i < 4; i++) {
        sim.w_min[i] = unit_a_w[i] - 2 * w_dqs[i] - 6;
        sim.w_max[i] = unit_a_w[i] - 2 * w_dqs[i] + 6;
    }
    assert(run_init() == (1ul << 30));
    u32 unit_a_saved[32];
    memcpy(unit_a_saved, baseos_selected_vendor_params(), sizeof(unit_a_saved));
    assert(unit_a_saved[28] == 0x25282924u);

    /* Move card to Unit B (normal eye, different SID): must reject cache and retrain! */
    sim_reset();
    sim.sid[2] ^= 0x00010000u;
    baseos_set_cached_dram(unit_a_saved);
    assert(run_init() == (1ul << 30));
    assert(sim.bit_delay_writes > 0);
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x1b1f1e1cu && vp[29] == 0x06060606u);
    assert(vp[31] != 0u && vp[31] != unit_a_saved[31]);
    printf("PASS: card moved to different SID rejects cache and retrains full DST\n");
}

static void test_cached_dram_tampered_word_retrains(void)
{
    sim_reset();
    assert(run_init() == (1ul << 30));
    u32 saved[32];
    memcpy(saved, baseos_selected_vendor_params(), sizeof(saved));
    saved[28] ^= 0x01u; /* tamper 1 bit in tpr11 */

    sim_reset();
    baseos_set_cached_dram(saved);
    assert(run_init() == (1ul << 30));
    assert(sim.bit_delay_writes > 0);
    assert(baseos_selected_vendor_params()[28] == 0x1b1f1e1cu);
    printf("PASS: tampered cached DRAM block fails tag check and retrains\n");
}

static void test_cached_dram_failing_memtest_falls_back_to_dst(void)
{
    /* Unit trains and caches eye centered at 0x1b1f1e1c. */
    sim_reset();
    assert(run_init() == (1ul << 30));
    u32 saved[32];
    memcpy(saved, baseos_selected_vendor_params(), sizeof(saved));

    /* Hardware eye drifts so cached 0x1b1f1e1c fails stress check: must fall back to full DST! */
    sim_reset();
    const int w_dqs[4] = { 7, 8, 8, 7 };
    const int drifted[4] = { 0x30, 0x30, 0x30, 0x30 };
    for (int i = 0; i < 4; i++) {
        sim.w_min[i] = drifted[i] - 2 * w_dqs[i] - 6;
        sim.w_max[i] = drifted[i] - 2 * w_dqs[i] + 6;
    }
    baseos_set_cached_dram(saved);
    assert(run_init() == (1ul << 30));
    assert(sim.bit_delay_writes > 0);
    const u32 *vp = baseos_selected_vendor_params();
    assert(vp[28] == 0x30303030u);
    assert(vp[31] != 0u && vp[31] != saved[31]);
    printf("PASS: drifted eye failing cached check falls back to full DST\n");
}

static void test_cached_dram_core_init_panic_falls_back_to_dst(void)
{
    sim_reset();
    assert(run_init() == (1ul << 30));
    u32 saved[32];
    memcpy(saved, baseos_selected_vendor_params(), sizeof(saved));

    sim_reset();
    sim.panic_first_core_init = 1;
    baseos_set_cached_dram(saved);
    assert(run_init() == (1ul << 30));
    assert(sim.bit_delay_writes > 0);
    assert(baseos_selected_vendor_params()[28] == 0x1b1f1e1cu);
    printf("PASS: cached mctl_core_init panic unwinds cleanly into full DST\n");
}

int main(void)
{
    test_rg35xxplus_recovers_from_bad_factory_delays();
    test_asymmetric_per_lane_eyes();
    test_left_boundary_odt_shift();
    test_right_boundary_odt_shift();
    test_fake_glitch_window_ignored();
    test_narrow_eye_rejected();
    test_lpddr4_tpr6_fallback();
    test_360mhz_odt_retry();
    test_lpddr3_candidate_and_timeout_unwind();
    test_16bit_bus_only_trains_two_lanes();
    test_marginal_clamped_boundary_rejected();
    test_sub_minimum_island_skipped_for_real_eye();
    test_r2_split_island_gap_rejected();
    test_marginal_boundary_eye_skips_to_valid_later_eye();
    test_r2_narrow_island_recovers_later_valid_eye();
    test_360mhz_size_core_init_failure_retries_odt();
    test_360mhz_aliased_size_retries_odt();
    test_360mhz_geometry_and_timeout_retry();
    test_lpddr4_tpr6_fallback_on_write_and_panic();
    test_ref_pattern_wipe_fallback();
    test_ddr3_non_dst_path();
    test_aliasing_and_final_failure_rejected();
    test_cached_dram_fast_path_skips_dst();
    test_cached_dram_different_sid_retrains();
    test_cached_dram_tampered_word_retrains();
    test_cached_dram_failing_memtest_falls_back_to_dst();
    test_cached_dram_core_init_panic_falls_back_to_dst();
    printf("All 27 DRAM training tests passed.\n");
    return 0;
}
