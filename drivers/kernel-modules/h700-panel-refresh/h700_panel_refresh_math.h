/* SPDX-License-Identifier: GPL-2.0 */
/* Pure 64-bit integer timing solver for Allwinner H700 TCON_LCD0 + PLL_VIDEO0.
 *
 * Shared between the h700_panel_refresh kernel module and offline host unit
 * tests so the exact same register arithmetic and safety bounds are verified
 * across all 11 supported H700 models.
 */
#ifndef H700_PANEL_REFRESH_MATH_H
#define H700_PANEL_REFRESH_MATH_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/math64.h>
static inline u64 h700_div_u64(u64 num, u64 den)
{
	return div64_u64(num, den);
}
#else
#include <stdint.h>
#include <stdbool.h>
typedef uint32_t u32;
typedef uint64_t u64;
static inline u64 h700_div_u64(u64 num, u64 den)
{
	return num / den;
}
#endif

/* Fractional SDM denominator: WAVE_BOT is 17-bit (0..131071), denom = 2^17. */
#define H700_SDM_SHIFT       17U
#define H700_SDM_DENOM       (1ULL << H700_SDM_SHIFT)
#define H700_SDM_MAX_WB      0x1ffffU

/* Scaled PLL constant: (48,000,000 Hz * 1000 mHz/Hz) / 256 = 187,500,000.
 * Paired with (SDM_DENOM / 256) = 512 in the denominator to prevent u64
 * overflow across the entire parameter space. */
#define H700_PLL_NUM_SCALE   187500000ULL
#define H700_SDM_DEN_SCALE   512ULL

/* Safe defaults (no PLL relock, stock DCLK_DIV, PCLK <= +4.2% of stock). */
#define H700_SAFE_MIN_MHZ    48000U
#define H700_SAFE_CAP_MHZ    60500U

/* Hard hardware limits when allow_unsafe=1 (interactive exploration / BFI). */
#define H700_HARD_MIN_MHZ    10000U
#define H700_HARD_MAX_MHZ    150000U
#define H700_PLL_N_MIN       14U
#define H700_PLL_N_MAX       48U
#define H700_DCLK_DIV_MIN    3U
#define H700_DCLK_DIV_MAX    96U
#define H700_VT_MAX          2048U
#define H700_VFP_MIN         4U

struct h700_panel_timing {
	u32 width;
	u32 height;
	u32 ht;
	u32 hbp;
	u32 vt;
	u32 vbp;
	u32 div;
	u32 pll_n;
	u32 pll_m0;
	u32 pll_m1;
	u32 sdm_en;
	u32 wave_bot;
};

struct h700_panel_solution {
	u32 pll_n;
	u32 div;
	u32 vt;
	u32 sdm_en;
	u32 wave_bot;
	u32 actual_mhz;
	u32 pclk_khz;
	bool needs_relock;
};

static inline u32 h700_calc_pclk_khz(u32 pll_n, u32 pll_m0, u32 pll_m1,
				     u32 sdm_en, u32 wave_bot, u32 div)
{
	u64 n_fixed;
	u64 num, den;

	if (!pll_m0 || !pll_m1 || !div)
		return 0;
	n_fixed = ((u64)pll_n << H700_SDM_SHIFT) + (sdm_en ? (u64)(wave_bot & H700_SDM_MAX_WB) : 0ULL);
	/* 48,000 kHz * n_fixed / (m0 * m1 * div * 131072)
	 * Reduce by 128: 375 * n_fixed / (m0 * m1 * div * 1024) */
	num = 375ULL * n_fixed;
	den = (u64)pll_m0 * (u64)pll_m1 * (u64)div * 1024ULL;
	return (u32)h700_div_u64(num + den / 2ULL, den);
}

static inline u32 h700_calc_refresh_mhz(const struct h700_panel_timing *t)
{
	u64 n_fixed, num, den;

	if (!t->pll_m0 || !t->pll_m1 || !t->div || !t->ht || !t->vt)
		return 0;
	n_fixed = ((u64)t->pll_n << H700_SDM_SHIFT) +
		  (t->sdm_en ? (u64)(t->wave_bot & H700_SDM_MAX_WB) : 0ULL);
	num = H700_PLL_NUM_SCALE * n_fixed;
	den = (u64)t->pll_m0 * (u64)t->pll_m1 * (u64)t->div *
	      (u64)t->ht * (u64)t->vt * H700_SDM_DEN_SCALE;
	return (u32)h700_div_u64(num + den / 2ULL, den);
}

/* Maximum refresh rate reachable with stock N, stock DCLK_DIV, and stock VT
 * using fractional SDM alone (zero PLL relock, minimal PCLK increase). */
static inline u32 h700_calc_norelock_max_mhz(const struct h700_panel_timing *stock)
{
	struct h700_panel_timing t = *stock;

	t.sdm_en = 1;
	t.wave_bot = H700_SDM_MAX_WB;
	return h700_calc_refresh_mhz(&t);
}

static inline u32 h700_calc_safe_max_mhz(const struct h700_panel_timing *stock)
{
	u32 stock_mhz = h700_calc_refresh_mhz(stock);
	u32 norelock = h700_calc_norelock_max_mhz(stock);
	u32 cap = norelock < H700_SAFE_CAP_MHZ ? norelock : H700_SAFE_CAP_MHZ;

	return cap > stock_mhz ? cap : stock_mhz;
}

static inline u32 h700_abs_diff_u32(u32 a, u32 b)
{
	return a > b ? (a - b) : (b - a);
}

/* Solve hardware registers for target_mhz given stock baseline timing.
 * Returns 0 on success, -1 if target_mhz is outside allowed bounds or
 * unachievable within hardware constraints. */
static inline int h700_solve_refresh(const struct h700_panel_timing *stock,
				     u32 target_mhz, bool allow_unsafe,
				     struct h700_panel_solution *out)
{
	u32 stock_mhz, min_mhz, max_mhz, norelock_max;
	u32 min_vt;
	u64 base_den;

	if (!stock || !out || !stock->pll_m0 || !stock->pll_m1 ||
	    !stock->div || !stock->ht || !stock->vt || !stock->pll_n)
		return -1;

	stock_mhz = h700_calc_refresh_mhz(stock);
	norelock_max = h700_calc_norelock_max_mhz(stock);
	min_mhz = allow_unsafe ? H700_HARD_MIN_MHZ : H700_SAFE_MIN_MHZ;
	max_mhz = allow_unsafe ? H700_HARD_MAX_MHZ : h700_calc_safe_max_mhz(stock);

	if (target_mhz < min_mhz || target_mhz > max_mhz)
		return -1;

	min_vt = stock->height + stock->vbp + H700_VFP_MIN;
	if (min_vt < stock->vt)
		min_vt = stock->vt;

	/* Exact stock match (within 1 mHz): restore stock cleanly. */
	if (h700_abs_diff_u32(target_mhz, stock_mhz) <= 1U) {
		out->pll_n = stock->pll_n;
		out->div = stock->div;
		out->vt = stock->vt;
		out->sdm_en = stock->sdm_en;
		out->wave_bot = stock->wave_bot;
		out->actual_mhz = stock_mhz;
		out->pclk_khz = h700_calc_pclk_khz(stock->pll_n, stock->pll_m0,
						   stock->pll_m1, stock->sdm_en,
						   stock->wave_bot, stock->div);
		out->needs_relock = false;
		return 0;
	}

	/* Path 1: target <= norelock_max. Keep stock N and stock DCLK_DIV
	 * (zero PLL relock) by extending VT (for rates < stock) and fine-tuning
	 * with fractional SDM wave_bot in [0, 131071]. */
	if (target_mhz <= norelock_max) {
		u32 vt = stock->vt;

		if (target_mhz < stock_mhz) {
			/* Choose smallest vt >= stock->vt where integer N gives <= target_mhz. */
			u64 num = H700_PLL_NUM_SCALE * ((u64)stock->pll_n << H700_SDM_SHIFT);
			u64 den_per_vt = (u64)stock->pll_m0 * (u64)stock->pll_m1 *
					 (u64)stock->div * (u64)stock->ht *
					 H700_SDM_DEN_SCALE * (u64)target_mhz;
			u64 vt_floor = h700_div_u64(num, den_per_vt);
			u64 vt_cand = vt_floor + 1ULL;
			/* Check if vt_floor itself already satisfies f(N, vt_floor) <= target_mhz. */
			if (vt_floor >= stock->vt && vt_floor <= H700_VT_MAX) {
				struct h700_panel_timing probe = *stock;

				probe.vt = (u32)vt_floor;
				probe.sdm_en = 0;
				probe.wave_bot = 0;
				if (h700_calc_refresh_mhz(&probe) <= target_mhz)
					vt_cand = vt_floor;
			}
			if (vt_cand < stock->vt)
				vt_cand = stock->vt;
			if (vt_cand > H700_VT_MAX)
				vt_cand = 0; /* fall through to Path 2 if unsafe */
			vt = (u32)vt_cand;
		}

		if (vt >= stock->vt && vt <= H700_VT_MAX) {
			u64 den = (u64)stock->pll_m0 * (u64)stock->pll_m1 *
				  (u64)stock->div * (u64)stock->ht * (u64)vt *
				  H700_SDM_DEN_SCALE;
			u64 n_fixed = h700_div_u64((u64)target_mhz * den +
						   (H700_PLL_NUM_SCALE / 2ULL),
						   H700_PLL_NUM_SCALE);
			u64 n_base = (u64)stock->pll_n << H700_SDM_SHIFT;

			/* Rounding on probe may have picked a VT whose true rate is up to
			 * 0.5 mHz above target_mhz (giving n_fixed < n_base); step VT up by
			 * 1 line so SDM wave_bot lands cleanly in [0, H700_SDM_MAX_WB]. */
			if (n_fixed < n_base && vt < H700_VT_MAX) {
				vt++;
				den = (u64)stock->pll_m0 * (u64)stock->pll_m1 *
				      (u64)stock->div * (u64)stock->ht * (u64)vt *
				      H700_SDM_DEN_SCALE;
				n_fixed = h700_div_u64((u64)target_mhz * den +
						       (H700_PLL_NUM_SCALE / 2ULL),
						       H700_PLL_NUM_SCALE);
			}

			if (n_fixed >= n_base && n_fixed <= n_base + H700_SDM_MAX_WB) {
				struct h700_panel_timing res = *stock;
				u32 wb = (u32)(n_fixed - n_base);

				res.vt = vt;
				res.sdm_en = wb ? 1U : 0U;
				res.wave_bot = wb;

				out->pll_n = res.pll_n;
				out->div = res.div;
				out->vt = res.vt;
				out->sdm_en = res.sdm_en;
				out->wave_bot = res.wave_bot;
				out->actual_mhz = h700_calc_refresh_mhz(&res);
				out->pclk_khz = h700_calc_pclk_khz(res.pll_n, res.pll_m0,
								   res.pll_m1, res.sdm_en,
								   res.wave_bot, res.div);
				out->needs_relock = false;
				return 0;
			}
		}
	}

	if (!allow_unsafe)
		return -1;

	/* Path 2 (allow_unsafe=1): keep VT = stock->vt and search (div, N, wb)
	 * with PLL N kept inside [H700_PLL_N_MIN, H700_PLL_N_MAX] (216..432 MHz
	 * on stock M0=M1=2), preferring N closest to stock->pll_n (24) so PLL
	 * VCO stays closest to its factory operating point. */
	{
		bool found = false;
		u32 best_score = 0xffffffffU;
		u32 best_err = 0xffffffffU;
		struct h700_panel_solution best;
		u32 div;

		base_den = (u64)stock->pll_m0 * (u64)stock->pll_m1 *
			   (u64)stock->ht * (u64)stock->vt * H700_SDM_DEN_SCALE;

		for (div = H700_DCLK_DIV_MIN; div <= H700_DCLK_DIV_MAX; div++) {
			u64 den = base_den * (u64)div;
			u64 n_fixed = h700_div_u64((u64)target_mhz * den +
						   (H700_PLL_NUM_SCALE / 2ULL),
						   H700_PLL_NUM_SCALE);
			u32 n_int = (u32)(n_fixed >> H700_SDM_SHIFT);
			u32 wb = (u32)(n_fixed & H700_SDM_MAX_WB);
			struct h700_panel_timing cand;
			u32 actual, err, n_dist, score;

			if (n_int < H700_PLL_N_MIN || n_int > H700_PLL_N_MAX)
				continue;

			cand = *stock;
			cand.pll_n = n_int;
			cand.div = div;
			cand.vt = stock->vt;
			cand.sdm_en = wb ? 1U : 0U;
			cand.wave_bot = wb;

			actual = h700_calc_refresh_mhz(&cand);
			err = h700_abs_diff_u32(actual, target_mhz);
			n_dist = h700_abs_diff_u32(n_int, stock->pll_n);
			/* Strongly prefer N closest to stock N (24) and keeping N unchanged
			 * when possible, breaking ties by frequency error. */
			score = n_dist * 1000U + err;

			if (!found || score < best_score ||
			    (score == best_score && err < best_err)) {
				found = true;
				best_score = score;
				best_err = err;
				best.pll_n = n_int;
				best.div = div;
				best.vt = stock->vt;
				best.sdm_en = cand.sdm_en;
				best.wave_bot = wb;
				best.actual_mhz = actual;
				best.pclk_khz = h700_calc_pclk_khz(n_int, stock->pll_m0,
								   stock->pll_m1, cand.sdm_en,
								   wb, div);
				best.needs_relock = (n_int != stock->pll_n);
			}
		}

		if (!found)
			return -1;
		*out = best;
		return 0;
	}
}

#endif /* H700_PANEL_REFRESH_MATH_H */
