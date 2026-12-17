/* Host unit tests for drivers/kernel-modules/h700-panel-refresh/h700_panel_refresh_math.h across
 * all 11 supported Anbernic H700 models. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "../drivers/kernel-modules/h700-panel-refresh/h700_panel_refresh_math.h"

struct model_spec {
	const char *name;
	struct h700_panel_timing stock;
	u32 expected_stock_mhz;
};

static const struct model_spec MODELS[] = {
	{ "rg28xx",     { 480, 640, 606, 26, 686, 26, 12, 24, 2, 2, 0, 0 }, 57732 },
	{ "rg34xx",     { 720, 480, 820, 20, 536, 20, 11, 24, 2, 2, 0, 0 }, 59569 },
	{ "rg34xxsp",   { 720, 480, 820, 20, 536, 20, 11, 24, 2, 2, 0, 0 }, 59569 },
	{ "rg35xxh",    { 640, 480, 770, 20, 528, 14, 12, 24, 2, 2, 0, 0 }, 59032 },
	{ "rg35xxplus", { 640, 480, 770, 20, 526, 16, 12, 24, 2, 2, 0, 0 }, 59256 },
	{ "rg35xxpro",  { 640, 480, 770, 20, 528, 14, 12, 24, 2, 2, 0, 0 }, 59032 },
	{ "rg35xxsp",   { 640, 480, 720, 20, 560, 48, 12, 24, 2, 2, 0, 0 }, 59524 },
	{ "rg40xxh",    { 640, 480, 770, 20, 522, 15, 12, 24, 2, 2, 0, 0 }, 59710 },
	{ "rg40xxv",    { 640, 480, 770, 20, 522, 15, 12, 24, 2, 2, 0, 0 }, 59710 },
	{ "rgcubexx",   { 720, 720, 860, 20, 800, 20,  7, 24, 2, 2, 0, 0 }, 59801 },
	{ "rgsp",       { 720, 480, 820, 20, 536, 20, 11, 24, 2, 2, 0, 0 }, 59569 },
};

int main(void)
{
	const u32 safe_targets[] = { 48000, 50000, 54707, 57732, 59569, 59727, 59826, 60000, 60098 };
	const u32 unsafe_targets[] = { 10000, 15000, 24000, 30000, 40000, 45000, 65000, 75000, 90000, 100000, 120000, 120310, 135000, 150000 };

	for (size_t i = 0; i < sizeof(MODELS) / sizeof(MODELS[0]); i++) {
		const struct model_spec *m = &MODELS[i];
		u32 stock = h700_calc_refresh_mhz(&m->stock);
		u32 safe_max = h700_calc_safe_max_mhz(&m->stock);
		struct h700_panel_solution sol;

		if (h700_abs_diff_u32(stock, m->expected_stock_mhz) > 1) {
			fprintf(stderr, "FAIL %s stock=%u expected=%u\n", m->name, stock, m->expected_stock_mhz);
			return 1;
		}
		/* Every model must safely reach at least 60.100 Hz without relock. */
		if (safe_max < 60100 || safe_max > H700_SAFE_CAP_MHZ) {
			fprintf(stderr, "FAIL %s safe_max=%u\n", m->name, safe_max);
			return 1;
		}

		/* Exhaustively verify EVERY integer mHz in [safe_min_mhz .. safe_max_mhz]
		 * solves cleanly without relock and within 2 mHz. */
		for (u32 tgt = H700_SAFE_MIN_MHZ; tgt <= safe_max; tgt++) {
			if (h700_solve_refresh(&m->stock, tgt, false, &sol) != 0) {
				fprintf(stderr, "FAIL %s safe target %u rejected\n", m->name, tgt);
				return 1;
			}
			if (sol.needs_relock || sol.pll_n != m->stock.pll_n || sol.div != m->stock.div) {
				fprintf(stderr, "FAIL %s safe target %u triggered relock/div change\n", m->name, tgt);
				return 1;
			}
			if (sol.vt < m->stock.vt || sol.vt > H700_VT_MAX) {
				fprintf(stderr, "FAIL %s safe target %u bad vt=%u\n", m->name, tgt, sol.vt);
				return 1;
			}
			if (h700_abs_diff_u32(sol.actual_mhz, tgt) > 2) {
				fprintf(stderr, "FAIL %s safe target %u actual=%u\n", m->name, tgt, sol.actual_mhz);
				return 1;
			}
		}
		(void)safe_targets;

		/* Out-of-safe-bounds must be rejected when allow_unsafe=false. */
		assert(h700_solve_refresh(&m->stock, 47999, false, &sol) < 0);
		assert(h700_solve_refresh(&m->stock, safe_max + 1, false, &sol) < 0);
		assert(h700_solve_refresh(&m->stock, 75000, false, &sol) < 0);

		/* Unsafe exploration must cover 10..150 Hz cleanly and reject outside hard limits. */
		assert(h700_solve_refresh(&m->stock, 9999, true, &sol) < 0);
		assert(h700_solve_refresh(&m->stock, 150001, true, &sol) < 0);

		for (size_t j = 0; j < sizeof(unsafe_targets) / sizeof(unsafe_targets[0]); j++) {
			u32 tgt = unsafe_targets[j];
			if (h700_solve_refresh(&m->stock, tgt, true, &sol) != 0) {
				fprintf(stderr, "FAIL %s unsafe target %u rejected\n", m->name, tgt);
				return 1;
			}
			if (sol.pll_n < H700_PLL_N_MIN || sol.pll_n > H700_PLL_N_MAX) {
				fprintf(stderr, "FAIL %s unsafe target %u bad N=%u\n", m->name, tgt, sol.pll_n);
				return 1;
			}
			if (sol.div < H700_DCLK_DIV_MIN || sol.div > H700_DCLK_DIV_MAX) {
				fprintf(stderr, "FAIL %s unsafe target %u bad div=%u\n", m->name, tgt, sol.div);
				return 1;
			}
			if (sol.vt < m->stock.vt || sol.vt > H700_VT_MAX) {
				fprintf(stderr, "FAIL %s unsafe target %u bad vt=%u\n", m->name, tgt, sol.vt);
				return 1;
			}
			if (h700_abs_diff_u32(sol.actual_mhz, tgt) > 5) {
				fprintf(stderr, "FAIL %s unsafe target %u actual=%u\n", m->name, tgt, sol.actual_mhz);
				return 1;
			}
		}
		printf("PASS %-10s stock=%u mHz safe_max=%u mHz (150Hz -> N=%u div=%u wb=%u actual=%u)\n",
		       m->name, stock, safe_max, sol.pll_n, sol.div, sol.wave_bot, sol.actual_mhz);
	}
	return 0;
}
