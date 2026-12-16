/* MMC and all mutable SPL state end here, before the vendor monitor reset. */
#include <mmc.h>
#include <blk.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <asm/arch/clock.h>
#include <asm/arch/pmic_bus.h>
#include <linux/delay.h>
#include <linux/string.h>
#include "native-handoff.h"
#include "native-generated.h"
#include "native-logo.h"
#include "native-display.h"
#include "native-panel.h"
#include "boot-logo-file.h"
#include "panel-spi9.h"
#ifdef BASEOS_RAW_CAPSULE
#include "raw-capsule-generated.h"
#endif

DECLARE_GLOBAL_DATA_PTR;
extern int baseos_dram_power;
extern u32 dram_probe_attempts, dram_probe_selected_type;
extern const u32 *baseos_selected_vendor_params(void);
extern void baseos_set_cached_dram(const u32 words[32]);
extern void sunxi_board_init(void);
static u32 baseos_dram_cache_sector[128] __aligned(64);
extern void baseos_checkpoint(struct blk_desc *, u32);
extern int baseos_native_cache_on(void);
extern void baseos_native_cache_off(void);

int baseos_native_bootreason(unsigned int *reason, unsigned int *source)
{
    u8 value;
    *reason = BASEOS_BOOT_UNKNOWN;
    *source = BASEOS_BOOT_SOURCE_UNKNOWN;
    if (!pmic_bus_read(0x20, &value)) {
        switch (value) {
        case 1: *reason = BASEOS_BOOT_BUTTON; break;
        case 2: *reason = BASEOS_BOOT_IRQ; break;
        case 4:
            *reason = !pmic_bus_read(0, &value) && (value & 8) ?
                BASEOS_BOOT_CHARGER : BASEOS_BOOT_USB;
            break;
        case 8: *reason = BASEOS_BOOT_CHARGER; break;
        case 16: *reason = BASEOS_BOOT_BATTERY; break;
        }
    }
    if (*reason != BASEOS_BOOT_UNKNOWN) {
        *source = BASEOS_BOOT_SOURCE_POWERON;
    } else if (!pmic_bus_read(0xf0, &value) && (value & 8)) {
        /* Vendor consumes this whole scratch byte, only for unknown startup. */
        if (pmic_bus_write(0xf0, 0)) return -1;
        *reason = BASEOS_BOOT_CHARGER;
        *source = BASEOS_BOOT_SOURCE_PMU_FALLBACK;
    }
    return 0;
}

static void baseos_vendor_pll_power(void)
{
    /* The vendor kernel gates these outputs at bit 27; boot0 supplies bit 31. */
    static const u16 offsets[] = {0x28, 0x30, 0x40, 0x48, 0x50, 0x58, 0x60, 0xe0, 0x78};
    for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++) {
        void *reg = (void *)(0x03001000ul + offsets[i]);
        writel(readl(reg) | BIT(31), reg);
    }
}

static u32 crc32_hw(const u8 *bytes, u32 size)
{
    u32 crc = 0xffffffffu;
    while (size && ((uintptr_t)bytes & 7u)) {
        asm volatile("crc32b %w0, %w0, %w1" : "+r"(crc) : "r"((u32)*bytes++));
        size--;
    }
    const u64 *words = (const u64 *)bytes;
    u32 qwords = size >> 3;
    for (u32 i = 0; i < qwords; i++)
        asm volatile("crc32x %w0, %w0, %x1" : "+r"(crc) : "r"(words[i]));
    bytes += qwords << 3;
    size &= 7u;
    while (size--)
        asm volatile("crc32b %w0, %w0, %w1" : "+r"(crc) : "r"((u32)*bytes++));
    return ~crc;
}

static u32 fnv(const u8 *bytes, unsigned int size)
{
    u32 hash = 2166136261u;
    for (unsigned int i = 0; i < size; i += 4) {
        u32 word = *(const u32 *)(bytes + i);
        for (unsigned shift = 0; shift < 32; shift += 8)
            hash = (hash ^ (word >> shift & 255)) * 16777619u;
    }
    return hash;
}

/* Vendor panel power-on (PI15), reset pulse (PI14), PE6 strap and SPI9 init
 * stream. GPIO only: the SPL still owns SRAM C, so SYSCTRL and the display
 * engine stay with the A32 loader. */
static struct {
    unsigned int step; /* 0 idle, 1..4 waiting before step N, 5 done */
    unsigned int panel;
    u64 ticks[5];
    unsigned int streams_staged;
    unsigned int stream_state;   /* BASEOS_PANEL_STREAM_* */
    unsigned int stream_next;
    unsigned int stream_fnv;
    unsigned int stream_wait_ms;
    unsigned int stream_waiting;
    unsigned int stream_count;
    const u16 *stream_ops;
    u64 stream_ticks;
    struct baseos_panel_spi9 spi9;
} panel_sequence;

static uint32_t panel_spi9_read(void *context, uint32_t address)
{
    (void)context;
    return readl((void *)(uintptr_t)address);
}

static void panel_spi9_write(void *context, uint32_t address, uint32_t value)
{
    (void)context;
    writel(value, (void *)(uintptr_t)address);
}

static void panel_spi9_barrier(void *context)
{
    (void)context;
    asm volatile("dmb sy" ::: "memory");
}

static void panel_update(ulong address, u32 mask, u32 bits)
{
    writel((readl((void *)address) & ~mask) | bits, (void *)address);
}

/* Counter value after the preceding store has completed. */
static u64 panel_mark(void)
{
    u64 now;
    asm volatile("dsb sy; isb; mrs %0, cntpct_el0" : "=r"(now) :: "memory");
    return now;
}

static void panel_start(void)
{
    if (panel_sequence.step)
        return;
    panel_update(0x0300b124, 0xff000000, 0x11000000);
    panel_update(0x0300b130, 0x8000, 0x8000);
    panel_sequence.ticks[0] = panel_mark();
    panel_sequence.step = 1;
}

static void panel_stream_stage(void)
{
    const struct baseos_panel_streams *hdr = (const void *)(uintptr_t)BASEOS_PANEL_STREAMS_ADDRESS;
    if (hdr->magic == BASEOS_PANEL_STREAMS_MAGIC && hdr->version == 1u)
        panel_sequence.streams_staged = 1;
}

/* Advance panel power/reset/strap steps and any ready SPI9 stream chunks
 * without blocking on delays. Waits only ever grow longer than minimums. */
static void panel_advance(void)
{
    static const u32 wait_ms[4] = BASEOS_PANEL_WAITS_MS;
    while (panel_sequence.step >= 1 && panel_sequence.step <= 4) {
        unsigned int step = panel_sequence.step;
        u64 now;
        asm volatile("isb; mrs %0, cntpct_el0" : "=r"(now));
        if (now - panel_sequence.ticks[step - 1] < (u64)wait_ms[step - 1] * BASEOS_PANEL_TICKS_PER_MS)
            return;
        if (step < 4) {
            panel_update(0x0300b130, 0x4000, step == 2 ? 0 : 0x4000);
        } else {
            panel_sequence.panel = BASEOS_PANEL_RULE;
#if BASEOS_PANEL_RULE == 2
            panel_update(0x0300b090, 0x0f000000, 0x06000000);
#if BASEOS_PANEL_PULL_UP
            panel_update(0x0300b0ac, 0x3000, 0x1000);
#endif
            panel_sequence.panel = !(readl((void *)0x0300b0a0) & 0x40);
#endif
        }
        panel_sequence.ticks[step] = panel_mark();
        panel_sequence.step = step + 1;
    }
    if (panel_sequence.step != 5 || !panel_sequence.streams_staged ||
        panel_sequence.stream_state == BASEOS_PANEL_STREAM_DONE)
        return;
    if (panel_sequence.stream_state == BASEOS_PANEL_STREAM_NONE) {
        const struct baseos_panel_streams *hdr = (const void *)(uintptr_t)BASEOS_PANEL_STREAMS_ADDRESS;
        u32 off = panel_sequence.panel ? hdr->boe_offset : hdr->old_offset;
        u32 cnt = panel_sequence.panel ? hdr->boe_count : hdr->old_count;
        u32 want_fnv = panel_sequence.panel ? hdr->boe_fnv : hdr->old_fnv;
        if (hdr->magic != BASEOS_PANEL_STREAMS_MAGIC || hdr->version != 1u ||
            off < sizeof(*hdr) || (off & 1u) || !cnt || cnt > 2048u ||
            off > BASEOS_PANEL_STREAMS_CAPACITY - cnt * 2u) {
            panel_sequence.streams_staged = 0;
            return;
        }
        panel_sequence.stream_ops = (const u16 *)((const u8 *)hdr + off);
        panel_sequence.stream_count = cnt;
        panel_sequence.stream_fnv = want_fnv;
        panel_sequence.stream_next = 0;
        panel_sequence.stream_wait_ms = 0;
        panel_sequence.stream_waiting = 0;
        panel_sequence.stream_state = BASEOS_PANEL_STREAM_PARTIAL;
        panel_sequence.spi9 = (struct baseos_panel_spi9){
            {NULL, panel_spi9_read, panel_spi9_write, panel_spi9_barrier}, 0};
    }
    while (panel_sequence.stream_state == BASEOS_PANEL_STREAM_PARTIAL) {
        if (panel_sequence.stream_waiting) {
            u64 now;
            asm volatile("isb; mrs %0, cntpct_el0" : "=r"(now));
            if (now - panel_sequence.stream_ticks <
                (u64)panel_sequence.stream_wait_ms * BASEOS_PANEL_TICKS_PER_MS)
                return;
            panel_sequence.stream_waiting = 0;
            panel_sequence.stream_wait_ms = 0;
        }
        while (panel_sequence.stream_next < panel_sequence.stream_count) {
            u16 op = panel_sequence.stream_ops[panel_sequence.stream_next++];
            if (op & 0x8000u) {
                u32 ms = op & 0x7fffu;
                if (!ms || ms > 1000u) {
                    panel_sequence.stream_state = BASEOS_PANEL_STREAM_NONE;
                    panel_sequence.streams_staged = 0;
                    return;
                }
                panel_sequence.stream_wait_ms = ms;
                panel_sequence.stream_ticks = panel_mark();
                panel_sequence.stream_waiting = 1;
                return;
            }
            baseos_panel_spi9_send(&panel_sequence.spi9, (uint8_t)op, op & 0x100u);
        }
        panel_sequence.stream_state = BASEOS_PANEL_STREAM_DONE;
        panel_sequence.stream_wait_ms = 0;
        panel_sequence.stream_waiting = 0;
        panel_sequence.stream_ticks = panel_mark();
        return;
    }
}

void baseos_panel_early_start(void) { panel_start(); }
void baseos_panel_early_advance(void) { panel_advance(); }

static void panel_publish(void)
{
    for (unsigned int remaining = 100000000u; remaining && panel_sequence.step &&
         panel_sequence.step < 5; remaining--)
        panel_advance();
    if (panel_sequence.step != 5)
        return;
    panel_advance();
    struct baseos_native_panel *record = (void *)BASEOS_NATIVE_PANEL_ADDRESS, next;
    memset(&next, 0, sizeof(next));
    next.magic = BASEOS_NATIVE_PANEL_MAGIC;
    next.version = BASEOS_NATIVE_PANEL_VERSION;
    next.bytes = sizeof(next);
    next.panel = panel_sequence.panel;
    next.rule = BASEOS_PANEL_RULE;
    memcpy(next.ticks, panel_sequence.ticks, sizeof(next.ticks));
    memcpy(next.generation, baseos_generation, sizeof(next.generation));
    if (panel_sequence.stream_state == BASEOS_PANEL_STREAM_DONE ||
        (panel_sequence.stream_state == BASEOS_PANEL_STREAM_PARTIAL && panel_sequence.stream_waiting)) {
        next.stream_state = panel_sequence.stream_state;
        next.stream_next = panel_sequence.stream_next;
        next.stream_fnv = panel_sequence.stream_fnv;
        next.stream_wait_ms = panel_sequence.stream_wait_ms;
        next.stream_ticks = panel_sequence.stream_ticks;
    }
    next.fnv = baseos_panel_hash(&next);
    memcpy((u8 *)record + 4, (const u8 *)&next + 4, sizeof(next) - 4);
    asm volatile("dmb sy" ::: "memory");
    record->magic = next.magic;
}

/* 256 KiB per command (about 11 ms at 23.5 MB/s) bounds how far a panel wait stretches. */
#define BASEOS_READ_CHUNK_BLOCKS 512u

static int read_polled(struct blk_desc *card, lbaint_t start, lbaint_t blocks, void *output)
{
    u8 *at = output;
    while (blocks) {
        lbaint_t now = blocks < BASEOS_READ_CHUNK_BLOCKS ? blocks : BASEOS_READ_CHUNK_BLOCKS;
        if (blk_dread(card, start, now, at) != now)
            return 0;
        start += now;
        blocks -= now;
        at += now * 512;
        panel_advance();
    }
    return 1;
}

static int logo_read(void *context, uint32_t lba, uint32_t blocks, void *output)
{
    return read_polled(context, lba, blocks, output);
}

static void load_boot_logo(struct blk_desc *card)
{
    struct baseos_native_logo *logo = (void *)BASEOS_NATIVE_LOGO_RECORD_ADDRESS;
    memset(logo, 0, sizeof(*logo));
    const struct baseos_logo_io io = {card, logo_read};
    static const uint32_t sample_secs[4] = BASEOS_DEFAULT_LOGO_SAMPLE_SECS;
    static const uint32_t sample_crcs[4] = BASEOS_DEFAULT_LOGO_SAMPLE_CRCS;
    if (baseos_logo_match_default(&io, BASEOS_LOGO_PARTITION_SECTOR, BASEOS_LOGO_PARTITION_SECTORS,
                                  BASEOS_DEFAULT_LOGO_BYTES, sample_secs, sample_crcs, crc32_hw)) {
        logo->bytes = BASEOS_DEFAULT_LOGO_BYTES;
        logo->fnv = BASEOS_DEFAULT_LOGO_FNV;
        asm volatile("dmb sy" ::: "memory");
        logo->magic = BASEOS_NATIVE_LOGO_MAGIC_EMBEDDED;
        return;
    }
    uint32_t bytes = 0;
    unsigned char *bmp = (void *)BASEOS_NATIVE_LOGO_BMP_ADDRESS;
    if (!baseos_logo_file(&io, BASEOS_LOGO_PARTITION_SECTOR, BASEOS_LOGO_PARTITION_SECTORS,
                         bmp, BASEOS_NATIVE_LOGO_CAPACITY, &bytes)) return;
    logo->bytes = bytes;
    logo->fnv = baseos_logo_hash(bmp, bytes);
    asm volatile("dmb sy" ::: "memory");
    logo->magic = BASEOS_NATIVE_LOGO_MAGIC;
}

int baseos_boost_cpu_clock(void)
{
    u8 val = 0;
    if (pmic_bus_init()) return -1;
    if (pmic_bus_read(0x83, &val)) return -1;
    /* AXP2202 DCDC1 = VDD-CPU: 500 mV + 66 * 10 mV = 1160 mV, matching the
     * stock 1512 MHz OPP max across all H700 silicon bins (a1/b1/b0).
     * Preserve bit 7 (DVM ramp control). */
    u8 target = (u8)((val & 0x80u) | 0x42u);
    if (val != target) {
        if (pmic_bus_write(0x83, target)) return -1;
        if (pmic_bus_setbits(0x80, BIT(0))) return -1;
        udelay(500);
    }
    clock_set_pll1(1512000000u);
    return 0;
}

int baseos_vendor_handoff(struct blk_desc *card, u32 *result, const u8 *stock)
{
#ifdef BASEOS_RAW_CAPSULE
    (void)stock;
    const u8 *board = baseos_raw_board;
#else
    const u8 *board = stock + 0xf0;
#endif
    u64 level, started, reading, loaded;
    asm volatile("mrs %0, CurrentEL; mrs %1, cntpct_el0" : "=r"(level), "=r"(started));
#ifdef BASEOS_RAW_CAPSULE
    u64 spl_started = ((u64)result[49] << 32) | result[48];
    if (spl_started && spl_started < started) started = spl_started;
#endif
    if (level != 12 || result[46] != 16) return -1;
    baseos_checkpoint(card, 30);
    baseos_dram_power = 1;
    if (blk_dread(card, 16, 1, baseos_dram_cache_sector) == 1 &&
        baseos_dram_cache_sector[1] == 0x4e4f4765u &&
        baseos_dram_cache_sector[2] == 0x3054422eu &&
        baseos_dram_cache_sector[4] == 131072u)
        baseos_set_cached_dram(&baseos_dram_cache_sector[14]);
    sunxi_board_init();
    (void)baseos_boost_cpu_clock();
    panel_advance();
    unsigned int boot_reason, boot_reason_source;
    if (baseos_native_bootreason(&boot_reason, &boot_reason_source)) return -1;
    baseos_vendor_pll_power();
    result[9] = gd->ram_size;
    result[40] = dram_probe_attempts;
    result[41] = dram_probe_selected_type;
    baseos_checkpoint(card, 31);
    if ((gd->ram_size != 0x40000000ul && gd->ram_size != 0x80000000ul) ||
        baseos_native_cache_on()) return -1;
    asm volatile("mrs %0, cntpct_el0" : "=r"(reading));
    struct baseos_native_display *display = (void *)BASEOS_NATIVE_DISPLAY_ADDRESS;
    memset(display, 0, sizeof(*display));
    memset((void *)BASEOS_NATIVE_PANEL_ADDRESS, 0, sizeof(struct baseos_native_panel));
    /* Start panel power/reset ahead of all reads if not already started in early-mmc. */
    panel_start();
    panel_advance();
    load_boot_logo(card);
    u8 *package = (void *)0x42e00000;
    if (!read_polled(card, BASEOS_FIRMWARE_SECTOR, BASEOS_FIRMWARE_BYTES / 512, package) ||
        crc32_hw(package, BASEOS_FIRMWARE_BYTES) != BASEOS_FIRMWARE_CRC32) return -1;
    for (unsigned i = 0; i < ARRAY_SIZE(baseos_firmware_extents); i++) {
        const struct baseos_firmware_extent *item = &baseos_firmware_extents[i];
        if (item->offset > BASEOS_FIRMWARE_BYTES || item->bytes > BASEOS_FIRMWARE_BYTES - item->offset) return -1;
        memcpy((void *)(ulong)item->destination, package + item->offset, item->bytes);
    }
    panel_stream_stage();
    panel_advance();
    if (!read_polled(card, BASEOS_IMAGE_SECTOR, BASEOS_IMAGE_BYTES / 512, (void *)BASEOS_NATIVE_IMAGE_ADDRESS) ||
        crc32_hw((void *)BASEOS_NATIVE_IMAGE_ADDRESS, BASEOS_IMAGE_BYTES) != BASEOS_IMAGE_CRC32) return -1;
    asm volatile("mrs %0, cntpct_el0" : "=r"(loaded));
    panel_publish();
    baseos_checkpoint(card, 32);
    u8 *uboot = (void *)0x4a000000, *monitor = (void *)0x48000000;
    const u32 *parameters = baseos_selected_vendor_params();
    memcpy(uboot + 0x30, parameters, 128);
    *(u32 *)(uboot + 0x4f8) = gd->ram_size >> 20;
    *(u32 *)(uboot + 0x4f4) = 0x140000;
    *(u32 *)(uboot + 0xe4) = 1;
    uboot[0x4e8] = 0;
    uboot[0x4e9] = 1;
    uboot[0x4ea] = 0;
    memcpy(monitor + 0x30, parameters, 128);
    memcpy(monitor + 0x24, board, 8);
    *(u32 *)(monitor + 0xb0) = 0x4a200000;
    struct baseos_native_record *record = (void *)BASEOS_NATIVE_RECORD_ADDRESS;
    memset(record, 0, sizeof(*record));
    record->magic = BASEOS_NATIVE_MAGIC;
    record->version = BASEOS_NATIVE_RECORD_VERSION;
    record->bytes = sizeof(*record);
    record->model = BASEOS_MODEL_ID;
    record->ram_bytes = gd->ram_size;
    record->started_ticks = started;
    record->read_started_ticks = reading;
    record->loaded_ticks = loaded;
    record->dram_type = dram_probe_selected_type;
    memcpy(record->dram_words, parameters, 128);
    memcpy(record->board, board, 8);
    record->image_bytes = BASEOS_IMAGE_BYTES;
    record->image_fnv = BASEOS_IMAGE_FNV;
    memcpy(record->generation, baseos_generation, 32);
    record->boot_reason = boot_reason;
    record->boot_reason_source = boot_reason_source;
    record->record_fnv = fnv((void *)record, sizeof(*record));
    baseos_checkpoint(card, 34);
#if !defined(BASEOS_PERSISTENT) && !defined(BASEOS_RAW_CAPSULE)
    writel(0x42530022, (void *)0x0700013c);
#endif
#ifdef BASEOS_RAW_CAPSULE
    extern void baseos_raw_adopt(void);
    baseos_raw_adopt();
#endif
    writel(0x14af, (void *)0x030090b0);
    baseos_native_cache_off();
#if !defined(BASEOS_PERSISTENT) && !defined(BASEOS_RAW_CAPSULE)
    writel(0x42530023, (void *)0x0700013c);
#endif
    ulong rvbar = (readl((void *)0x03000024) & 7) == 2 ? 0x08100040 : 0x09010040;
    writel(0x48000000, (void *)rvbar);
    writel(0, (void *)(rvbar + 4));
#if !defined(BASEOS_PERSISTENT) && !defined(BASEOS_RAW_CAPSULE)
    writel(0x42530024, (void *)0x0700013c);
#endif
    asm volatile("dsb sy; isb; mov x0, %0; movz x1, #0x44; movk x1, #0x810, lsl #16; "
                 "mov x2, #3; mov x3, %1; msr rmr_el3, x2; isb; 1: wfi; b 1b"
                 :: "r"(0x48000000ul), "r"(rvbar + 4) : "x0", "x1", "x2", "x3", "memory");
    return -1;
}
