// SPDX-License-Identifier: GPL-2.0
/* Runtime panel refresh-rate control for Allwinner H700 LCD panels.
 *
 * Exposes /sys/kernel/baseos_panel/ so frontends and emulators can read and
 * change the active panel refresh rate directly via sysfs with zero fork/exec
 * overhead, scanline-1 wrap synchronization, safe default bounds, optional
 * unlocked exploration above 60 Hz, and a kernel dead-man auto-revert timer.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/suspend.h>
#include <linux/jiffies.h>
#include <linux/string.h>

#include "h700_panel_refresh_math.h"

#define CCU_PHYS_BASE     0x03001000UL
#define TCON0_PHYS_BASE   0x06511000UL
#define REG_MAP_SIZE      0x1000UL

#define REG_PLL_V0_CTRL   0x040U
#define REG_PLL_V0_PAT0   0x140U
#define REG_PLL_V0_PAT1   0x144U

#define REG_TCON0_CTL     0x040U
#define REG_TCON0_DCLK    0x044U
#define REG_TCON0_BASIC0  0x048U
#define REG_TCON0_BASIC1  0x04cU
#define REG_TCON0_BASIC2  0x050U
#define REG_TCON0_DEBUG   0x0fcU

#define PLL_SDM_EN_BIT    BIT(24)
#define PLL_LOCK_BIT      BIT(28)
#define PLL_LOCK_EN_BIT   BIT(29)

#define PAT0_SDM_FIXED    (BIT(31) | (3U << 29)) /* SIG_DELT_PAT_EN | SPR_FREQ_MODE=3 */
#define REVERT_MAX_MS     60000U

struct panel_reg_snapshot {
	u32 pll_ctrl;
	u32 pll_pat0;
	u32 pll_pat1;
	u32 tcon_dclk;
	u32 tcon_b2;
};

static void __iomem *g_ccu;
static void __iomem *g_tcon0;
static struct kobject *g_kobj;

static DEFINE_MUTEX(g_panel_lock);
static bool g_stock_valid;
static struct panel_reg_snapshot g_stock_regs;
static struct h700_panel_timing g_stock_timing;
static bool g_allow_unsafe;
static u32 g_revert_ms;
static struct delayed_work g_revert_work;

static inline u32 ccu_read(u32 off)
{
	return readl(g_ccu + off);
}

static inline void ccu_write(u32 off, u32 val)
{
	writel(val, g_ccu + off);
}

static inline u32 tcon_read(u32 off)
{
	return readl(g_tcon0 + off);
}

static inline void tcon_write(u32 off, u32 val)
{
	writel(val, g_tcon0 + off);
}

static inline u32 read_cur_line(void)
{
	return (tcon_read(REG_TCON0_DEBUG) >> 16) & 0xfffU;
}

static void read_hw_timing(struct h700_panel_timing *t,
			   struct panel_reg_snapshot *snap)
{
	u32 p0 = ccu_read(REG_PLL_V0_CTRL);
	u32 pat0 = ccu_read(REG_PLL_V0_PAT0);
	u32 pat1 = ccu_read(REG_PLL_V0_PAT1);
	u32 dclk = tcon_read(REG_TCON0_DCLK);
	u32 b0 = tcon_read(REG_TCON0_BASIC0);
	u32 b1 = tcon_read(REG_TCON0_BASIC1);
	u32 b2 = tcon_read(REG_TCON0_BASIC2);

	if (snap) {
		snap->pll_ctrl = p0;
		snap->pll_pat0 = pat0;
		snap->pll_pat1 = pat1;
		snap->tcon_dclk = dclk;
		snap->tcon_b2 = b2;
	}

	t->width    = ((b0 >> 16) & 0xfffU) + 1U;
	t->height   = (b0 & 0xfffU) + 1U;
	t->ht       = ((b1 >> 16) & 0x1fffU) + 1U;
	t->hbp      = (b1 & 0xfffU) + 1U;
	t->vt       = ((b2 >> 16) & 0x1fffU) / 2U;
	t->vbp      = (b2 & 0xfffU) + 1U;
	t->div      = dclk & 0x7fU;
	t->pll_n    = ((p0 >> 8) & 0xffU) + 1U;
	t->pll_m1   = ((p0 >> 1) & 1U) + 1U;
	t->pll_m0   = (p0 & 1U) + 1U;
	t->sdm_en   = (p0 & PLL_SDM_EN_BIT) ? 1U : 0U;
	t->wave_bot = pat0 & H700_SDM_MAX_WB;
}

static bool lcd_is_active(void)
{
	u32 ctl = tcon_read(REG_TCON0_CTL);
	u32 l1, l2;
	int i;

	if (!(ctl & BIT(31)))
		return false;

	l1 = read_cur_line();
	for (i = 0; i < 6; i++) {
		usleep_range(300, 500);
		l2 = read_cur_line();
		if (l2 != l1)
			return true;
	}
	return false;
}

static int ensure_stock_captured_locked(void)
{
	struct h700_panel_timing t;
	struct panel_reg_snapshot snap;

	if (g_stock_valid)
		return 0;
	if (!lcd_is_active())
		return -EBUSY;

	read_hw_timing(&t, &snap);
	if (!t.width || !t.height || !t.ht || !t.vt || !t.div || !t.pll_n)
		return -ENODEV;

	g_stock_regs = snap;
	g_stock_timing = t;
	g_stock_valid = true;
	return 0;
}

/* Wait for TCON0 scanline counter to wrap from active lines back to top of
 * frame (line 0..2), so register updates land cleanly in vertical blanking.
 * Budget 250 ms so even 10 Hz (100 ms/frame) wraps cleanly. */
static int wait_scanline_wrap(u32 vt)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(250);
	u32 line, prev;

	/* First wait until we are well past line 0 (into active region). */
	while (time_before(jiffies, deadline)) {
		line = read_cur_line();
		if (line >= 20U)
			break;
		usleep_range(50, 100);
	}
	prev = read_cur_line();
	if (prev < 20U)
		return -ETIMEDOUT;

	/* Now wait for wrap to top of frame. Sleep coarsely while far from VT,
	 * then poll finely near the wrap to hit scanline 0..2 consistently. */
	while (time_before(jiffies, deadline)) {
		line = read_cur_line();
		if (line + 10U < prev)
			return 0;
		prev = line;
		if (vt > 40U && line + 30U < vt)
			usleep_range(80, 150);
		else
			udelay(15);
	}
	return -ETIMEDOUT;
}

static bool regs_match_stock(const struct panel_reg_snapshot *cur)
{
	if (!g_stock_valid)
		return true;
	return cur->pll_ctrl == g_stock_regs.pll_ctrl &&
	       cur->pll_pat0 == g_stock_regs.pll_pat0 &&
	       cur->tcon_dclk == g_stock_regs.tcon_dclk &&
	       cur->tcon_b2 == g_stock_regs.tcon_b2;
}

static void write_stock_pll_direct(bool preserve_enable)
{
	u32 cur_ctrl = ccu_read(REG_PLL_V0_CTRL);
	u32 target_ctrl = g_stock_regs.pll_ctrl;
	u32 cur_n = ((cur_ctrl >> 8) & 0xffU) + 1U;
	bool need_relock;

	if (preserve_enable && !(cur_ctrl & BIT(31)))
		target_ctrl &= ~BIT(31);

	if (cur_ctrl == target_ctrl &&
	    ccu_read(REG_PLL_V0_PAT0) == g_stock_regs.pll_pat0 &&
	    ccu_read(REG_PLL_V0_PAT1) == g_stock_regs.pll_pat1)
		return;

	need_relock = (target_ctrl & BIT(31)) && (cur_n != g_stock_timing.pll_n);

	ccu_write(REG_PLL_V0_PAT1, g_stock_regs.pll_pat1);
	ccu_write(REG_PLL_V0_PAT0, g_stock_regs.pll_pat0);
	if (need_relock) {
		int i;

		ccu_write(REG_PLL_V0_CTRL, target_ctrl | PLL_LOCK_EN_BIT);
		for (i = 0; i < 2500; i++) {
			if (ccu_read(REG_PLL_V0_CTRL) & PLL_LOCK_BIT)
				break;
			udelay(2);
		}
	}
	ccu_write(REG_PLL_V0_CTRL, target_ctrl);
}

static void write_stock_all_direct(void)
{
	tcon_write(REG_TCON0_BASIC2, g_stock_regs.tcon_b2);
	tcon_write(REG_TCON0_DCLK, g_stock_regs.tcon_dclk);
	write_stock_pll_direct(false);
}

static int apply_regs_locked(u32 pll_n, u32 div, u32 vt,
			     u32 sdm_en, u32 wave_bot, bool exact_stock)
{
	struct h700_panel_timing cur_t;
	struct panel_reg_snapshot cur_r;
	u32 cur_n, new_ctrl, new_pat0, new_dclk, new_b2;
	unsigned long flags;
	bool need_relock;
	int ret, retries = 2;

	if (!lcd_is_active())
		return -EBUSY;

	read_hw_timing(&cur_t, &cur_r);
	cur_n = cur_t.pll_n;

	if (exact_stock) {
		new_ctrl = g_stock_regs.pll_ctrl;
		new_pat0 = g_stock_regs.pll_pat0;
		new_dclk = g_stock_regs.tcon_dclk;
		new_b2   = g_stock_regs.tcon_b2;
		need_relock = (cur_n != g_stock_timing.pll_n);
	} else {
		new_ctrl = (g_stock_regs.pll_ctrl & ~(0xff00U | PLL_SDM_EN_BIT | PLL_LOCK_EN_BIT)) |
			   (((pll_n - 1U) & 0xffU) << 8);
		if (sdm_en) {
			new_pat0 = PAT0_SDM_FIXED | (wave_bot & H700_SDM_MAX_WB);
			new_ctrl |= PLL_SDM_EN_BIT;
		} else {
			new_pat0 = g_stock_regs.pll_pat0;
		}
		new_dclk = (g_stock_regs.tcon_dclk & ~0x7fU) | (div & 0x7fU);
		new_b2   = (g_stock_regs.tcon_b2 & 0x0000ffffU) | ((vt * 2U) << 16);
		need_relock = (cur_n != pll_n);
	}

	/* Synchronize to scanline-1 wrap so TCON0 latches cleanly between frames.
	 * Recheck the line once inside irqsave in case preemption pushed us past
	 * vertical blanking. */
	for (;;) {
		ret = wait_scanline_wrap(cur_t.vt);
		if (ret < 0)
			return ret;

		local_irq_save(flags);
		if (read_cur_line() > 16U && retries-- > 0) {
			local_irq_restore(flags);
			continue;
		}
		if (new_b2 != cur_r.tcon_b2)
			tcon_write(REG_TCON0_BASIC2, new_b2);
		if (new_dclk != cur_r.tcon_dclk)
			tcon_write(REG_TCON0_DCLK, new_dclk);
		if (exact_stock)
			ccu_write(REG_PLL_V0_PAT1, g_stock_regs.pll_pat1);
		ccu_write(REG_PLL_V0_PAT0, new_pat0);
		if (need_relock)
			ccu_write(REG_PLL_V0_CTRL, new_ctrl | PLL_LOCK_EN_BIT);
		else
			ccu_write(REG_PLL_V0_CTRL, new_ctrl);
		local_irq_restore(flags);
		break;
	}

	if (need_relock) {
		int i;
		bool locked = false;

		for (i = 0; i < 2500; i++) {
			if (ccu_read(REG_PLL_V0_CTRL) & PLL_LOCK_BIT) {
				locked = true;
				break;
			}
			udelay(2);
		}
		ccu_write(REG_PLL_V0_CTRL, new_ctrl);
		if (!locked && !exact_stock) {
			pr_warn("h700_panel_refresh: PLL lock timeout (N=%u), rolling back to stock\n",
				pll_n);
			write_stock_all_direct();
			return -EIO;
		}
	}

	return 0;
}

static int restore_stock_locked(void)
{
	u32 ctl;

	if (!g_stock_valid)
		return 0;

	ctl = tcon_read(REG_TCON0_CTL);
	if (!(ctl & BIT(31))) {
		/* LCD controller is disabled (blanked or HDMI active): restore
		 * stock PLL_VIDEO0 N/SDM without re-enabling a gated PLL. */
		write_stock_pll_direct(true);
		return 0;
	}

	if (lcd_is_active()) {
		if (apply_regs_locked(g_stock_timing.pll_n, g_stock_timing.div,
				      g_stock_timing.vt, g_stock_timing.sdm_en,
				      g_stock_timing.wave_bot, true) == 0)
			return 0;
	}

	/* TCON0 is enabled but scanline stalled (e.g. failed unsafe clock):
	 * force stock registers directly without waiting for scanline wrap. */
	pr_warn("h700_panel_refresh: scanline stalled during restore, forcing stock registers\n");
	write_stock_all_direct();
	return 0;
}

static void panel_revert_work_fn(struct work_struct *work)
{
	mutex_lock(&g_panel_lock);
	if (g_revert_ms) {
		pr_info("h700_panel_refresh: dead-man timer expired, restoring stock rate\n");
		g_revert_ms = 0;
		restore_stock_locked();
	}
	mutex_unlock(&g_panel_lock);
}

static int panel_pm_notify(struct notifier_block *nb, unsigned long action,
			   void *data)
{
	if (action == PM_SUSPEND_PREPARE || action == PM_POST_SUSPEND) {
		cancel_delayed_work_sync(&g_revert_work);
		mutex_lock(&g_panel_lock);
		g_revert_ms = 0;
		restore_stock_locked();
		mutex_unlock(&g_panel_lock);
	}
	return NOTIFY_DONE;
}

static struct notifier_block g_pm_nb = {
	.notifier_call = panel_pm_notify,
};

/* ---------- Sysfs attributes under /sys/kernel/baseos_panel/ ---------- */

static ssize_t refresh_mhz_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	struct h700_panel_timing t;

	mutex_lock(&g_panel_lock);
	ensure_stock_captured_locked();
	read_hw_timing(&t, NULL);
	mutex_unlock(&g_panel_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", h700_calc_refresh_mhz(&t));
}

static ssize_t refresh_mhz_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	struct h700_panel_solution sol;
	unsigned int target = 0;
	int ret;

	if (sysfs_streq(buf, "stock") || sysfs_streq(buf, "reset") ||
	    sysfs_streq(buf, "0")) {
		cancel_delayed_work_sync(&g_revert_work);
		mutex_lock(&g_panel_lock);
		g_revert_ms = 0;
		ret = ensure_stock_captured_locked();
		if (ret == 0)
			ret = restore_stock_locked();
		mutex_unlock(&g_panel_lock);
		return ret ? ret : (ssize_t)count;
	}

	ret = kstrtouint(buf, 10, &target);
	if (ret < 0)
		return ret;

	mutex_lock(&g_panel_lock);
	ret = ensure_stock_captured_locked();
	if (ret < 0) {
		mutex_unlock(&g_panel_lock);
		return ret;
	}

	if (h700_solve_refresh(&g_stock_timing, target, g_allow_unsafe, &sol) < 0) {
		mutex_unlock(&g_panel_lock);
		return -EINVAL;
	}

	if (h700_abs_diff_u32(target, h700_calc_refresh_mhz(&g_stock_timing)) <= 1U) {
		ret = restore_stock_locked();
	} else {
		ret = apply_regs_locked(sol.pll_n, sol.div, sol.vt,
					sol.sdm_en, sol.wave_bot, false);
	}

	if (ret == 0 && g_revert_ms) {
		mod_delayed_work(system_wq, &g_revert_work,
				 msecs_to_jiffies(g_revert_ms));
	}
	mutex_unlock(&g_panel_lock);
	return ret ? ret : (ssize_t)count;
}

static ssize_t stock_mhz_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	u32 val = 0;

	mutex_lock(&g_panel_lock);
	if (ensure_stock_captured_locked() == 0)
		val = h700_calc_refresh_mhz(&g_stock_timing);
	mutex_unlock(&g_panel_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", val);
}

static ssize_t safe_min_mhz_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n", H700_SAFE_MIN_MHZ);
}

static ssize_t safe_max_mhz_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	u32 val = H700_SAFE_CAP_MHZ;

	mutex_lock(&g_panel_lock);
	if (ensure_stock_captured_locked() == 0)
		val = h700_calc_safe_max_mhz(&g_stock_timing);
	mutex_unlock(&g_panel_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", val);
}

static ssize_t min_mhz_show(struct kobject *kobj,
			    struct kobj_attribute *attr, char *buf)
{
	u32 val;

	mutex_lock(&g_panel_lock);
	val = g_allow_unsafe ? H700_HARD_MIN_MHZ : H700_SAFE_MIN_MHZ;
	mutex_unlock(&g_panel_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", val);
}

static ssize_t max_mhz_show(struct kobject *kobj,
			    struct kobj_attribute *attr, char *buf)
{
	u32 val;

	mutex_lock(&g_panel_lock);
	if (g_allow_unsafe) {
		val = H700_HARD_MAX_MHZ;
	} else if (ensure_stock_captured_locked() == 0) {
		val = h700_calc_safe_max_mhz(&g_stock_timing);
	} else {
		val = H700_SAFE_CAP_MHZ;
	}
	mutex_unlock(&g_panel_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", val);
}

static ssize_t allow_unsafe_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	bool v;

	mutex_lock(&g_panel_lock);
	v = g_allow_unsafe;
	mutex_unlock(&g_panel_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", v ? 1U : 0U);
}

static ssize_t allow_unsafe_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	bool v;
	int ret = kstrtobool(buf, &v);

	if (ret < 0)
		return ret;

	mutex_lock(&g_panel_lock);
	g_allow_unsafe = v;
	mutex_unlock(&g_panel_lock);
	return (ssize_t)count;
}

static ssize_t revert_ms_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	u32 v;

	mutex_lock(&g_panel_lock);
	v = g_revert_ms;
	mutex_unlock(&g_panel_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", v);
}

static ssize_t revert_ms_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	unsigned int ms = 0;
	int ret = kstrtouint(buf, 10, &ms);

	if (ret < 0)
		return ret;
	if (ms > REVERT_MAX_MS)
		return -EINVAL;

	if (ms == 0) {
		cancel_delayed_work_sync(&g_revert_work);
		mutex_lock(&g_panel_lock);
		g_revert_ms = 0;
		mutex_unlock(&g_panel_lock);
	} else {
		mutex_lock(&g_panel_lock);
		g_revert_ms = ms;
		mod_delayed_work(system_wq, &g_revert_work,
				 msecs_to_jiffies(ms));
		mutex_unlock(&g_panel_lock);
	}
	return (ssize_t)count;
}

static ssize_t reset_store(struct kobject *kobj,
			   struct kobj_attribute *attr,
			   const char *buf, size_t count)
{
	int ret;

	cancel_delayed_work_sync(&g_revert_work);
	mutex_lock(&g_panel_lock);
	g_revert_ms = 0;
	ret = ensure_stock_captured_locked();
	if (ret == 0)
		ret = restore_stock_locked();
	mutex_unlock(&g_panel_lock);
	return ret ? ret : (ssize_t)count;
}

static ssize_t info_show(struct kobject *kobj,
			 struct kobj_attribute *attr, char *buf)
{
	struct h700_panel_timing cur_t;
	struct panel_reg_snapshot cur_r;
	bool active, is_stock;
	u32 cur_mhz, stock_mhz = 0, safe_max = H700_SAFE_CAP_MHZ;
	u32 min_mhz, max_mhz, pclk_khz;
	int vfp;
	ssize_t n = 0;

	mutex_lock(&g_panel_lock);
	ensure_stock_captured_locked();
	active = lcd_is_active();
	read_hw_timing(&cur_t, &cur_r);
	cur_mhz = h700_calc_refresh_mhz(&cur_t);
	pclk_khz = h700_calc_pclk_khz(cur_t.pll_n, cur_t.pll_m0, cur_t.pll_m1,
				      cur_t.sdm_en, cur_t.wave_bot, cur_t.div);
	if (g_stock_valid) {
		stock_mhz = h700_calc_refresh_mhz(&g_stock_timing);
		safe_max = h700_calc_safe_max_mhz(&g_stock_timing);
	}
	min_mhz = g_allow_unsafe ? H700_HARD_MIN_MHZ : H700_SAFE_MIN_MHZ;
	max_mhz = g_allow_unsafe ? H700_HARD_MAX_MHZ : safe_max;
	is_stock = regs_match_stock(&cur_r);
	vfp = (int)cur_t.vt - (int)cur_t.height - (int)cur_t.vbp;

	n += scnprintf(buf + n, PAGE_SIZE - n,
		       "ACTIVE=%u\n"
		       "STATE=%s\n"
		       "REFRESH_MHZ=%u\n"
		       "STOCK_MHZ=%u\n"
		       "SAFE_MIN_MHZ=%u\n"
		       "SAFE_MAX_MHZ=%u\n"
		       "MIN_MHZ=%u\n"
		       "MAX_MHZ=%u\n"
		       "ALLOW_UNSAFE=%u\n"
		       "REVERT_MS=%u\n"
		       "WIDTH=%u\n"
		       "HEIGHT=%u\n"
		       "HT=%u\n"
		       "HBP=%u\n"
		       "VT=%u\n"
		       "VBP=%u\n"
		       "VFP=%d\n"
		       "DCLK_DIV=%u\n"
		       "PCLK_KHZ=%u\n"
		       "PLL_N=%u\n"
		       "PLL_M0=%u\n"
		       "PLL_M1=%u\n"
		       "PLL_SDM_EN=%u\n"
		       "PLL_WAVE_BOT=%u\n"
		       "PLL_CTRL=0x%08x\n"
		       "PLL_PAT0=0x%08x\n"
		       "TCON_DCLK=0x%08x\n"
		       "TCON_B2=0x%08x\n",
		       active ? 1U : 0U,
		       is_stock ? "stock" : "custom",
		       cur_mhz,
		       stock_mhz,
		       H700_SAFE_MIN_MHZ,
		       safe_max,
		       min_mhz,
		       max_mhz,
		       g_allow_unsafe ? 1U : 0U,
		       g_revert_ms,
		       cur_t.width,
		       cur_t.height,
		       cur_t.ht,
		       cur_t.hbp,
		       cur_t.vt,
		       cur_t.vbp,
		       vfp,
		       cur_t.div,
		       pclk_khz,
		       cur_t.pll_n,
		       cur_t.pll_m0,
		       cur_t.pll_m1,
		       cur_t.sdm_en,
		       cur_t.wave_bot,
		       cur_r.pll_ctrl,
		       cur_r.pll_pat0,
		       cur_r.tcon_dclk,
		       cur_r.tcon_b2);
	mutex_unlock(&g_panel_lock);
	return n;
}

static struct kobj_attribute attr_refresh_mhz  = __ATTR_RW(refresh_mhz);
static struct kobj_attribute attr_stock_mhz    = __ATTR_RO(stock_mhz);
static struct kobj_attribute attr_safe_min_mhz = __ATTR_RO(safe_min_mhz);
static struct kobj_attribute attr_safe_max_mhz = __ATTR_RO(safe_max_mhz);
static struct kobj_attribute attr_min_mhz      = __ATTR_RO(min_mhz);
static struct kobj_attribute attr_max_mhz      = __ATTR_RO(max_mhz);
static struct kobj_attribute attr_allow_unsafe = __ATTR_RW(allow_unsafe);
static struct kobj_attribute attr_revert_ms    = __ATTR_RW(revert_ms);
static struct kobj_attribute attr_reset        = __ATTR_WO(reset);
static struct kobj_attribute attr_info         = __ATTR_RO(info);

static struct attribute *panel_attrs[] = {
	&attr_refresh_mhz.attr,
	&attr_stock_mhz.attr,
	&attr_safe_min_mhz.attr,
	&attr_safe_max_mhz.attr,
	&attr_min_mhz.attr,
	&attr_max_mhz.attr,
	&attr_allow_unsafe.attr,
	&attr_revert_ms.attr,
	&attr_reset.attr,
	&attr_info.attr,
	NULL,
};

static const struct attribute_group panel_attr_group = {
	.attrs = panel_attrs,
};

static int __init h700_panel_refresh_init(void)
{
	int ret;

	g_ccu = ioremap(CCU_PHYS_BASE, REG_MAP_SIZE);
	if (!g_ccu)
		return -ENOMEM;

	g_tcon0 = ioremap(TCON0_PHYS_BASE, REG_MAP_SIZE);
	if (!g_tcon0) {
		iounmap(g_ccu);
		g_ccu = NULL;
		return -ENOMEM;
	}

	INIT_DELAYED_WORK(&g_revert_work, panel_revert_work_fn);

	mutex_lock(&g_panel_lock);
	ensure_stock_captured_locked();
	mutex_unlock(&g_panel_lock);

	g_kobj = kobject_create_and_add("baseos_panel", kernel_kobj);
	if (!g_kobj) {
		ret = -ENOMEM;
		goto err_unmap;
	}

	ret = sysfs_create_group(g_kobj, &panel_attr_group);
	if (ret)
		goto err_kobj;

	register_pm_notifier(&g_pm_nb);
	if (g_stock_valid) {
		pr_info("h700_panel_refresh: ready (%ux%u stock=%u mHz safe=%u..%u mHz)\n",
			g_stock_timing.width, g_stock_timing.height,
			h700_calc_refresh_mhz(&g_stock_timing),
			H700_SAFE_MIN_MHZ,
			h700_calc_safe_max_mhz(&g_stock_timing));
	} else {
		pr_info("h700_panel_refresh: ready (LCD inactive at init, will capture on wake)\n");
	}
	return 0;

err_kobj:
	kobject_put(g_kobj);
	g_kobj = NULL;
err_unmap:
	iounmap(g_tcon0);
	iounmap(g_ccu);
	g_tcon0 = NULL;
	g_ccu = NULL;
	return ret;
}

static void __exit h700_panel_refresh_exit(void)
{
	unregister_pm_notifier(&g_pm_nb);
	if (g_kobj) {
		sysfs_remove_group(g_kobj, &panel_attr_group);
		kobject_put(g_kobj);
		g_kobj = NULL;
	}
	/* Cancel work AFTER sysfs removal so no concurrent store can re-arm it. */
	cancel_delayed_work_sync(&g_revert_work);
	mutex_lock(&g_panel_lock);
	g_revert_ms = 0;
	restore_stock_locked();
	mutex_unlock(&g_panel_lock);
	if (g_tcon0) {
		iounmap(g_tcon0);
		g_tcon0 = NULL;
	}
	if (g_ccu) {
		iounmap(g_ccu);
		g_ccu = NULL;
	}
}

module_init(h700_panel_refresh_init);
module_exit(h700_panel_refresh_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("BaseOS");
MODULE_DESCRIPTION("Allwinner H700 runtime LCD panel refresh-rate sysfs driver");
