/* Shared H700 hardware-counter boot-stage timing reader.
 * CNTVCT includes time before Linux timekeeping; MONOTONIC_RAW shares Linux's
 * initial uptime origin without NTP frequency correction. Shared by boot-clock
 * and baseos-init so both compute identical splits.
 */
#ifndef BASEOS_BOOT_CLOCK_H
#define BASEOS_BOOT_CLOCK_H

#include <inttypes.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

struct baseos_boot_clock {
	char legacy[24]; /* BOOTTIME centiseconds (e.g. "2.58") */
	char pre[24];    /* pre-Linux seconds (e.g. "0.912") */
	char post[24];   /* Linux MONOTONIC_RAW seconds */
	char total[24];  /* combined CNTVCT seconds */
};

#if defined(__aarch64__) && defined(__linux__)
static sigjmp_buf baseos_boot_clock_jmp;

static void baseos_boot_clock_sigill(int sig)
{
	(void)sig;
	siglongjmp(baseos_boot_clock_jmp, 1);
}

static inline uint64_t baseos_boot_clock_ticks_to_ns(uint64_t ticks, uint64_t freq)
{
	return (ticks / freq) * UINT64_C(1000000000) +
	       (ticks % freq) * UINT64_C(1000000000) / freq;
}

static inline uint64_t baseos_boot_clock_ts_to_ns(struct timespec t)
{
	return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}
#endif

static inline int baseos_read_boot_clock(struct baseos_boot_clock *out)
{
#if defined(__aarch64__) && defined(__linux__)
	struct sigaction sa, old;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = baseos_boot_clock_sigill;
	if (sigaction(SIGILL, &sa, &old) != 0)
		return -1;
	if (sigsetjmp(baseos_boot_clock_jmp, 1) != 0) {
		sigaction(SIGILL, &old, NULL);
		return -1;
	}

	uint64_t freq = 0;
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
	if (freq != UINT64_C(24000000)) {
		sigaction(SIGILL, &old, NULL);
		return -1;
	}

	struct timespec raw, boot;
	uint64_t before = 0, after = 0;
	__asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(before) : : "memory");
	if (clock_gettime(CLOCK_MONOTONIC_RAW, &raw) != 0) {
		sigaction(SIGILL, &old, NULL);
		return -1;
	}
	__asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(after) : : "memory");
	sigaction(SIGILL, &old, NULL);

	if (clock_gettime(CLOCK_BOOTTIME, &boot) != 0 || after < before)
		return -1;
	/* Reject a descheduled sample (>100 us) rather than publish an imprecise split. */
	if (after - before > freq / UINT64_C(10000))
		return -1;

	uint64_t total_ns = baseos_boot_clock_ticks_to_ns(before + (after - before) / 2u, freq);
	uint64_t post_ns = baseos_boot_clock_ts_to_ns(raw);
	if (post_ns > total_ns)
		return -1;

	uint64_t pre_ns = total_ns - post_ns;
	uint64_t legacy_cs = baseos_boot_clock_ts_to_ns(boot) / UINT64_C(10000000);
	uint64_t pre_ms = (pre_ns + UINT64_C(500000)) / UINT64_C(1000000);
	uint64_t post_ms = (post_ns + UINT64_C(500000)) / UINT64_C(1000000);
	uint64_t tot_ms = (total_ns + UINT64_C(500000)) / UINT64_C(1000000);

	snprintf(out->legacy, sizeof(out->legacy), "%" PRIu64 ".%02" PRIu64,
		 legacy_cs / 100u, legacy_cs % 100u);
	snprintf(out->pre, sizeof(out->pre), "%" PRIu64 ".%03" PRIu64,
		 pre_ms / 1000u, pre_ms % 1000u);
	snprintf(out->post, sizeof(out->post), "%" PRIu64 ".%03" PRIu64,
		 post_ms / 1000u, post_ms % 1000u);
	snprintf(out->total, sizeof(out->total), "%" PRIu64 ".%03" PRIu64,
		 tot_ms / 1000u, tot_ms % 1000u);
	return 0;
#else
	(void)out;
	return -1;
#endif
}

#endif /* BASEOS_BOOT_CLOCK_H */
