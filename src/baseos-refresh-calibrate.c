/* Interactive visual binary-search refresh-rate calibrator for BaseOS H700.
 *
 * Drives /sys/kernel/baseos_panel/ with the kernel dead-man auto-revert timer
 * armed on every trial, renders a live motion + checkerboard test pattern
 * directly to /dev/fb0 (respecting BASEOS_PANEL_ROTATION_CCW), accepts either
 * handheld buttons (A=clean, B=glitch, MENU/START=abort) or stdin (y/n/q),
 * binary-searches both upper and lower panel limits, and saves a shareable
 * JSON + text report onto /mnt/sdcard/.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* Anbernic H700 ANBERNIC-keys codes. */
#define H700_BTN_A       304 /* BTN_SOUTH */
#define H700_BTN_B       305 /* BTN_EAST */
#define H700_BTN_Y       306 /* BTN_C */
#define H700_BTN_X       307 /* BTN_NORTH */
#define H700_BTN_SELECT  310
#define H700_BTN_START   311
#define H700_BTN_MENU    312
#define H700_BTN_MENU2   316
#define H700_BTN_MENU3   354

#define MAX_TRIALS 64
#define MAX_INPUT_FDS 8

struct panel_info {
	int active;
	char state[32];
	unsigned refresh_mhz;
	unsigned stock_mhz;
	unsigned safe_min_mhz;
	unsigned safe_max_mhz;
	unsigned min_mhz;
	unsigned max_mhz;
	unsigned allow_unsafe;
	unsigned revert_ms;
	unsigned width;
	unsigned height;
	unsigned ht;
	unsigned hbp;
	unsigned vt;
	unsigned vbp;
	int vfp;
	unsigned dclk_div;
	unsigned pclk_khz;
	unsigned pll_n;
	unsigned pll_m0;
	unsigned pll_m1;
	unsigned pll_sdm_en;
	unsigned pll_wave_bot;
	char pll_ctrl[16];
	char pll_pat0[16];
	char tcon_dclk[16];
	char tcon_b2[16];
};

struct trial_record {
	char phase[16];
	unsigned target_mhz;
	unsigned actual_mhz;
	double measured_irq_hz;
	int d_err;
	int d_skip;
	unsigned pclk_khz;
	unsigned pll_n;
	unsigned dclk_div;
	unsigned vt;
	unsigned wave_bot;
	char verdict[24]; /* clean, glitch, timeout, rejected, aborted */
};

struct fb_ctx {
	int fd;
	uint8_t *map;
	size_t map_len;
	unsigned phys_w;
	unsigned phys_h;
	unsigned stride;
	unsigned bpp;
	int rot_ccw; /* 0 or 90 */
	unsigned log_w;
	unsigned log_h;
};

static const char *g_sysfs = "/sys/kernel/baseos_panel";
static volatile sig_atomic_t g_abort = 0;
static int g_armed = 0;
static struct termios g_orig_termios;
static int g_have_termios = 0;

/* Compact 5x7 uppercase + digit + symbol bitmap font (ASCII 32..95). */
static const uint8_t FONT5X7[][5] = {
	/* 32 ' ' */ { 0x00, 0x00, 0x00, 0x00, 0x00 },
	/* 33 '!' */ { 0x00, 0x00, 0x5f, 0x00, 0x00 },
	/* 34 '"' */ { 0x00, 0x07, 0x00, 0x07, 0x00 },
	/* 35 '#' */ { 0x14, 0x7f, 0x14, 0x7f, 0x14 },
	/* 36 '$' */ { 0x24, 0x2a, 0x7f, 0x2a, 0x12 },
	/* 37 '%' */ { 0x23, 0x13, 0x08, 0x64, 0x62 },
	/* 38 '&' */ { 0x36, 0x49, 0x55, 0x22, 0x50 },
	/* 39 ''' */ { 0x00, 0x05, 0x03, 0x00, 0x00 },
	/* 40 '(' */ { 0x00, 0x1c, 0x22, 0x41, 0x00 },
	/* 41 ')' */ { 0x00, 0x41, 0x22, 0x1c, 0x00 },
	/* 42 '*' */ { 0x14, 0x08, 0x3e, 0x08, 0x14 },
	/* 43 '+' */ { 0x08, 0x08, 0x3e, 0x08, 0x08 },
	/* 44 ',' */ { 0x00, 0x50, 0x30, 0x00, 0x00 },
	/* 45 '-' */ { 0x08, 0x08, 0x08, 0x08, 0x08 },
	/* 46 '.' */ { 0x00, 0x60, 0x60, 0x00, 0x00 },
	/* 47 '/' */ { 0x20, 0x10, 0x08, 0x04, 0x02 },
	/* 48 '0' */ { 0x3e, 0x51, 0x49, 0x45, 0x3e },
	/* 49 '1' */ { 0x00, 0x42, 0x7f, 0x40, 0x00 },
	/* 50 '2' */ { 0x42, 0x61, 0x51, 0x49, 0x46 },
	/* 51 '3' */ { 0x21, 0x41, 0x45, 0x4b, 0x31 },
	/* 52 '4' */ { 0x18, 0x14, 0x12, 0x7f, 0x10 },
	/* 53 '5' */ { 0x27, 0x45, 0x45, 0x45, 0x39 },
	/* 54 '6' */ { 0x3c, 0x4a, 0x49, 0x49, 0x30 },
	/* 55 '7' */ { 0x01, 0x71, 0x09, 0x05, 0x03 },
	/* 56 '8' */ { 0x36, 0x49, 0x49, 0x49, 0x36 },
	/* 57 '9' */ { 0x06, 0x49, 0x49, 0x29, 0x1e },
	/* 58 ':' */ { 0x00, 0x36, 0x36, 0x00, 0x00 },
	/* 59 ';' */ { 0x00, 0x56, 0x36, 0x00, 0x00 },
	/* 60 '<' */ { 0x08, 0x14, 0x22, 0x41, 0x00 },
	/* 61 '=' */ { 0x14, 0x14, 0x14, 0x14, 0x14 },
	/* 62 '>' */ { 0x00, 0x41, 0x22, 0x14, 0x08 },
	/* 63 '?' */ { 0x02, 0x01, 0x51, 0x09, 0x06 },
	/* 64 '@' */ { 0x32, 0x49, 0x79, 0x41, 0x3e },
	/* 65 'A' */ { 0x7e, 0x11, 0x11, 0x11, 0x7e },
	/* 66 'B' */ { 0x7f, 0x49, 0x49, 0x49, 0x36 },
	/* 67 'C' */ { 0x3e, 0x41, 0x41, 0x41, 0x22 },
	/* 68 'D' */ { 0x7f, 0x41, 0x41, 0x22, 0x1c },
	/* 69 'E' */ { 0x7f, 0x49, 0x49, 0x49, 0x41 },
	/* 70 'F' */ { 0x7f, 0x09, 0x09, 0x09, 0x01 },
	/* 71 'G' */ { 0x3e, 0x41, 0x49, 0x49, 0x7a },
	/* 72 'H' */ { 0x7f, 0x08, 0x08, 0x08, 0x7f },
	/* 73 'I' */ { 0x00, 0x41, 0x7f, 0x41, 0x00 },
	/* 74 'J' */ { 0x20, 0x40, 0x41, 0x3f, 0x01 },
	/* 75 'K' */ { 0x7f, 0x08, 0x14, 0x22, 0x41 },
	/* 76 'L' */ { 0x7f, 0x40, 0x40, 0x40, 0x40 },
	/* 77 'M' */ { 0x7f, 0x02, 0x0c, 0x02, 0x7f },
	/* 78 'N' */ { 0x7f, 0x04, 0x08, 0x10, 0x7f },
	/* 79 'O' */ { 0x3e, 0x41, 0x41, 0x41, 0x3e },
	/* 80 'P' */ { 0x7f, 0x09, 0x09, 0x09, 0x06 },
	/* 81 'Q' */ { 0x3e, 0x41, 0x51, 0x21, 0x5e },
	/* 82 'R' */ { 0x7f, 0x09, 0x19, 0x29, 0x46 },
	/* 83 'S' */ { 0x46, 0x49, 0x49, 0x49, 0x31 },
	/* 84 'T' */ { 0x01, 0x01, 0x7f, 0x01, 0x01 },
	/* 85 'U' */ { 0x3f, 0x40, 0x40, 0x40, 0x3f },
	/* 86 'V' */ { 0x1f, 0x20, 0x40, 0x20, 0x1f },
	/* 87 'W' */ { 0x3f, 0x40, 0x38, 0x40, 0x3f },
	/* 88 'X' */ { 0x63, 0x14, 0x08, 0x14, 0x63 },
	/* 89 'Y' */ { 0x07, 0x08, 0x70, 0x08, 0x07 },
	/* 90 'Z' */ { 0x61, 0x51, 0x49, 0x45, 0x43 },
	/* 91 '[' */ { 0x00, 0x7f, 0x41, 0x41, 0x00 },
	/* 92 '\' */ { 0x02, 0x04, 0x08, 0x10, 0x20 },
	/* 93 ']' */ { 0x00, 0x41, 0x41, 0x7f, 0x00 },
	/* 94 '^' */ { 0x04, 0x02, 0x01, 0x02, 0x04 },
	/* 95 '_' */ { 0x40, 0x40, 0x40, 0x40, 0x40 },
};

static double now_sec(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int write_sysfs_str(const char *attr, const char *val)
{
	char path[256];
	int n = snprintf(path, sizeof(path), "%s/%s", g_sysfs, attr);
	if (n < 0 || (size_t)n >= sizeof(path))
		return -1;
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	size_t len = strlen(val);
	ssize_t w = write(fd, val, len);
	int saved = errno;
	close(fd);
	errno = saved;
	return (w == (ssize_t)len) ? 0 : -1;
}

static int write_sysfs_uint(const char *attr, unsigned val)
{
	char buf[32];
	snprintf(buf, sizeof(buf), "%u\n", val);
	return write_sysfs_str(attr, buf);
}

static int read_file_text(const char *path, char *buf, size_t len)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, len - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = '\0';
	return 0;
}

static void restore_safety(void)
{
	if (g_armed) {
		(void)write_sysfs_uint("revert_ms", 0);
		(void)write_sysfs_uint("allow_unsafe", 0);
		(void)write_sysfs_uint("reset", 1);
		g_armed = 0;
	}
	if (g_have_termios) {
		tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
		g_have_termios = 0;
	}
}

static void on_signal(int sig)
{
	(void)sig;
	g_abort = 1;
}

static int read_panel_info(struct panel_info *pi)
{
	char path[256], buf[4096];
	memset(pi, 0, sizeof(*pi));
	snprintf(path, sizeof(path), "%s/info", g_sysfs);
	if (read_file_text(path, buf, sizeof(buf)) < 0)
		return -1;

	char *save = NULL;
	for (char *line = strtok_r(buf, "\n", &save); line;
	     line = strtok_r(NULL, "\n", &save)) {
		char *eq = strchr(line, '=');
		if (!eq)
			continue;
		*eq++ = '\0';
		if (strcmp(line, "ACTIVE") == 0) pi->active = atoi(eq);
		else if (strcmp(line, "STATE") == 0) snprintf(pi->state, sizeof(pi->state), "%s", eq);
		else if (strcmp(line, "REFRESH_MHZ") == 0) pi->refresh_mhz = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "STOCK_MHZ") == 0) pi->stock_mhz = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "SAFE_MIN_MHZ") == 0) pi->safe_min_mhz = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "SAFE_MAX_MHZ") == 0) pi->safe_max_mhz = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "MIN_MHZ") == 0) pi->min_mhz = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "MAX_MHZ") == 0) pi->max_mhz = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "ALLOW_UNSAFE") == 0) pi->allow_unsafe = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "REVERT_MS") == 0) pi->revert_ms = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "WIDTH") == 0) pi->width = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "HEIGHT") == 0) pi->height = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "HT") == 0) pi->ht = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "HBP") == 0) pi->hbp = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "VT") == 0) pi->vt = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "VBP") == 0) pi->vbp = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "VFP") == 0) pi->vfp = atoi(eq);
		else if (strcmp(line, "DCLK_DIV") == 0) pi->dclk_div = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "PCLK_KHZ") == 0) pi->pclk_khz = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "PLL_N") == 0) pi->pll_n = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "PLL_M0") == 0) pi->pll_m0 = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "PLL_M1") == 0) pi->pll_m1 = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "PLL_SDM_EN") == 0) pi->pll_sdm_en = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "PLL_WAVE_BOT") == 0) pi->pll_wave_bot = (unsigned)strtoul(eq, NULL, 10);
		else if (strcmp(line, "PLL_CTRL") == 0) snprintf(pi->pll_ctrl, sizeof(pi->pll_ctrl), "%s", eq);
		else if (strcmp(line, "PLL_PAT0") == 0) snprintf(pi->pll_pat0, sizeof(pi->pll_pat0), "%s", eq);
		else if (strcmp(line, "TCON_DCLK") == 0) snprintf(pi->tcon_dclk, sizeof(pi->tcon_dclk), "%s", eq);
		else if (strcmp(line, "TCON_B2") == 0) snprintf(pi->tcon_b2, sizeof(pi->tcon_b2), "%s", eq);
	}
	return 0;
}

static void read_disp_counters(long *irq_out, int *err_out, int *skip_out)
{
	char buf[4096];
	*irq_out = 0;
	*err_out = 0;
	*skip_out = 0;
	if (read_file_text("/sys/class/disp/disp/attr/sys", buf, sizeof(buf)) < 0)
		return;
	const char *p = strstr(buf, "\terr:");
	if (!p)
		p = strstr(buf, "err:");
	if (p)
		sscanf(p, "%*[^e]err:%d skip:%d irq:%ld", err_out, skip_out, irq_out);
}

static void read_baseos_release_key(const char *key, char *out, size_t out_len,
				    const char *fallback)
{
	char buf[4096];
	snprintf(out, out_len, "%s", fallback);
	if (read_file_text("/etc/baseos-release", buf, sizeof(buf)) < 0)
		return;
	size_t klen = strlen(key);
	char *save = NULL;
	for (char *line = strtok_r(buf, "\n", &save); line;
	     line = strtok_r(NULL, "\n", &save)) {
		if (strncmp(line, key, klen) == 0 && line[klen] == '=') {
			char *v = line + klen + 1;
			size_t vl = strlen(v);
			if (vl >= 2 && ((v[0] == '"' && v[vl - 1] == '"') ||
					(v[0] == '\'' && v[vl - 1] == '\''))) {
				v[vl - 1] = '\0';
				v++;
			}
			snprintf(out, out_len, "%s", v);
			return;
		}
	}
}

/* ---------- Framebuffer visual pattern renderer ---------- */

static int fb_open_ctx(struct fb_ctx *fb, int rot_ccw)
{
	memset(fb, 0, sizeof(*fb));
	fb->fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fb->fd < 0)
		return -1;
	struct fb_var_screeninfo vinfo;
	struct fb_fix_screeninfo finfo;
	if (ioctl(fb->fd, FBIOGET_VSCREENINFO, &vinfo) < 0 ||
	    ioctl(fb->fd, FBIOGET_FSCREENINFO, &finfo) < 0) {
		close(fb->fd);
		fb->fd = -1;
		return -1;
	}
	fb->phys_w = vinfo.xres;
	fb->phys_h = vinfo.yres;
	fb->stride = finfo.line_length;
	fb->bpp = vinfo.bits_per_pixel;
	fb->map_len = (size_t)finfo.smem_len;
	if (fb->bpp != 32 || fb->map_len < (size_t)fb->stride * fb->phys_h) {
		close(fb->fd);
		fb->fd = -1;
		return -1;
	}
	fb->map = mmap(NULL, fb->map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb->fd, 0);
	if (fb->map == MAP_FAILED) {
		fb->map = NULL;
		close(fb->fd);
		fb->fd = -1;
		return -1;
	}
	fb->rot_ccw = (rot_ccw == 90) ? 90 : 0;
	if (fb->rot_ccw == 90) {
		fb->log_w = fb->phys_h;
		fb->log_h = fb->phys_w;
	} else {
		fb->log_w = fb->phys_w;
		fb->log_h = fb->phys_h;
	}
	/* Ensure visible yoffset = 0. */
	if (vinfo.yoffset != 0) {
		vinfo.yoffset = 0;
		(void)ioctl(fb->fd, FBIOPAN_DISPLAY, &vinfo);
	}
	return 0;
}

static void fb_close_ctx(struct fb_ctx *fb)
{
	if (fb->map) {
		munmap(fb->map, fb->map_len);
		fb->map = NULL;
	}
	if (fb->fd >= 0) {
		close(fb->fd);
		fb->fd = -1;
	}
}

static inline void fb_put_px(struct fb_ctx *fb, unsigned lx, unsigned ly, uint32_t argb)
{
	if (lx >= fb->log_w || ly >= fb->log_h)
		return;
	unsigned px, py;
	if (fb->rot_ccw == 90) {
		px = ly;
		py = (fb->phys_h - 1U) - lx;
	} else {
		px = lx;
		py = ly;
	}
	uint32_t *row = (uint32_t *)(fb->map + (size_t)py * fb->stride);
	row[px] = argb;
}

static void fb_fill_rect(struct fb_ctx *fb, unsigned x, unsigned y,
			 unsigned w, unsigned h, uint32_t argb)
{
	for (unsigned dy = 0; dy < h; dy++) {
		for (unsigned dx = 0; dx < w; dx++)
			fb_put_px(fb, x + dx, y + dy, argb);
	}
}

static void fb_draw_char(struct fb_ctx *fb, unsigned x, unsigned y,
			 char c, unsigned scale, uint32_t fg)
{
	unsigned char uc = (unsigned char)toupper((unsigned char)c);
	if (uc < 32 || uc > 95)
		uc = '?';
	const uint8_t *glyph = FONT5X7[uc - 32];
	for (unsigned col = 0; col < 5; col++) {
		uint8_t bits = glyph[col];
		for (unsigned row = 0; row < 7; row++) {
			if (bits & (1U << row))
				fb_fill_rect(fb, x + col * scale, y + row * scale,
					     scale, scale, fg);
		}
	}
}

static void fb_draw_text(struct fb_ctx *fb, unsigned x, unsigned y,
			 const char *s, unsigned scale, uint32_t fg)
{
	for (size_t i = 0; s[i]; i++) {
		fb_draw_char(fb, x + (unsigned)i * 6U * scale, y, s[i], scale, fg);
	}
}

static void fb_render_trial(struct fb_ctx *fb, const char *phase, int step,
			    unsigned target_mhz, const struct panel_info *pi,
			    double measured_hz, int d_err, int d_skip,
			    double frac_left, unsigned frame_idx)
{
	if (!fb->map)
		return;
	unsigned w = fb->log_w, h = fb->log_h;
	/* Background */
	fb_fill_rect(fb, 0, 0, w, h, 0xff10141cU);
	/* Crisp 2px outer frame border (catches porch shift / clipping). */
	fb_fill_rect(fb, 0, 0, w, 2, 0xff38bdf8U);
	fb_fill_rect(fb, 0, h - 2, w, 2, 0xff38bdf8U);
	fb_fill_rect(fb, 0, 0, 2, h, 0xff38bdf8U);
	fb_fill_rect(fb, w - 2, 0, 2, h, 0xff38bdf8U);

	/* Header */
	char line1[96], line2[96], line3[96];
	snprintf(line1, sizeof(line1), "PANEL CALIBRATE - %s STEP %d", phase, step);
	fb_draw_text(fb, 16, 16, line1, 2, 0xffe2e8f0U);

	snprintf(line2, sizeof(line2), "TARGET %u.%03u HZ", target_mhz / 1000, target_mhz % 1000);
	fb_draw_text(fb, 16, 44, line2, 3, 0xff22c55eU);

	snprintf(line3, sizeof(line3), "PCLK %u.%02uMHZ  N=%u DIV=%u VT=%u  IRQ %.1fHZ E=%d S=%d",
		 pi->pclk_khz / 1000, (pi->pclk_khz % 1000) / 10,
		 pi->pll_n, pi->dclk_div, pi->vt, measured_hz, d_err, d_skip);
	fb_draw_text(fb, 16, 80, line3, 1, 0xff94a3b8U);

	/* Visual stress zone: moving bars + fine checkerboard + RGBW ramp. */
	unsigned z_top = 104;
	unsigned z_h = (h > 220) ? (h - 210) : 100;
	unsigned bar_h = (z_h * 55) / 100;
	unsigned chk_y = z_top + bar_h + 6;
	unsigned chk_h = (z_h * 25) / 100;
	unsigned rgb_y = chk_y + chk_h + 6;
	unsigned rgb_h = (z_h > bar_h + chk_h + 12) ? (z_h - bar_h - chk_h - 12) : 16;

	/* Smooth moving vertical bars (4 px per frame). */
	unsigned shift = (frame_idx * 4U) % 64U;
	for (unsigned y = z_top; y < z_top + bar_h; y++) {
		for (unsigned x = 16; x + 16 < w; x++) {
			unsigned p = (x + shift) % 64U;
			uint32_t col = (p < 16U) ? 0xfff8fafcU :
				       (p < 32U) ? 0xff1e293bU :
				       (p < 48U) ? 0xff38bdf8U : 0xff0f172aU;
			fb_put_px(fb, x, y, col);
		}
	}

	/* 2x2 pixel checkerboard (catches shimmer / pixel clock lock issues). */
	for (unsigned y = chk_y; y < chk_y + chk_h; y++) {
		for (unsigned x = 16; x + 16 < w; x++) {
			uint32_t col = (((x >> 1) ^ (y >> 1)) & 1U) ? 0xffffffffU : 0xff000000U;
			fb_put_px(fb, x, y, col);
		}
	}

	/* RGBW gradient strip (catches banding / color distortion). */
	unsigned strip_w = w - 32U;
	for (unsigned y = rgb_y; y < rgb_y + rgb_h; y++) {
		unsigned band = ((y - rgb_y) * 4U) / (rgb_h ? rgb_h : 1U);
		for (unsigned x = 16; x + 16 < w; x++) {
			uint32_t v = ((x - 16U) * 255U) / (strip_w ? strip_w : 1U);
			uint32_t col = 0xff000000U;
			if (band == 0) col |= (v << 16);
			else if (band == 1) col |= (v << 8);
			else if (band == 2) col |= v;
			else col |= (v << 16) | (v << 8) | v;
			fb_put_px(fb, x, y, col);
		}
	}

	/* Countdown bar for dead-man auto-revert. */
	unsigned bar_y = h - 84;
	unsigned bar_w = w - 32U;
	if (frac_left < 0.0) frac_left = 0.0;
	if (frac_left > 1.0) frac_left = 1.0;
	unsigned fill_w = (unsigned)((double)bar_w * frac_left);
	fb_fill_rect(fb, 16, bar_y, bar_w, 14, 0xff1e293bU);
	fb_fill_rect(fb, 16, bar_y, fill_w, 14, frac_left > 0.3 ? 0xfff59e0bU : 0xffef4444U);

	fb_draw_text(fb, 16, h - 60, "[A] LOOKS CLEAN   [B] GLITCH OR WAIT", 2, 0xfff8fafcU);
	fb_draw_text(fb, 16, h - 32, "[MENU / START] ABORT AND RESTORE STOCK", 1, 0xff94a3b8U);
}

static void fb_render_message(struct fb_ctx *fb, const char *title,
			      const char *l1, const char *l2, const char *l3,
			      const char *l4)
{
	if (!fb->map)
		return;
	unsigned w = fb->log_w, h = fb->log_h;
	fb_fill_rect(fb, 0, 0, w, h, 0xff10141cU);
	fb_fill_rect(fb, 0, 0, w, 2, 0xff22c55eU);
	fb_fill_rect(fb, 0, h - 2, w, 2, 0xff22c55eU);
	fb_draw_text(fb, 16, 24, title, 2, 0xff22c55eU);
	if (l1 && *l1) fb_draw_text(fb, 16, 72, l1, 2, 0xfff8fafcU);
	if (l2 && *l2) fb_draw_text(fb, 16, 108, l2, 2, 0xff38bdf8U);
	if (l3 && *l3) fb_draw_text(fb, 16, 148, l3, 1, 0xffe2e8f0U);
	if (l4 && *l4) fb_draw_text(fb, 16, h - 44, l4, 2, 0xfff59e0bU);
}

/* ---------- Input handling (evdev buttons + terminal stdin) ---------- */

static int open_input_fds(int *fds, int max_fds)
{
	int count = 0;
	DIR *d = opendir("/dev/input");
	if (!d)
		return 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL && count < max_fds) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;
		char path[128];
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0)
			fds[count++] = fd;
	}
	closedir(d);
	return count;
}

static void drain_inputs(int *fds, int nfds, int use_stdin)
{
	struct input_event ev;
	for (int i = 0; i < nfds; i++) {
		while (read(fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
			;
	}
	if (use_stdin) {
		char c;
		struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
		while (poll(&pfd, 1, 0) > 0 && read(STDIN_FILENO, &c, 1) == 1)
			;
	}
}

/* Returns: 'A' (clean), 'B' (glitch), 'Q' (abort), 0 (none yet). */
static int poll_decision(int *fds, int nfds, int use_stdin, int timeout_ms)
{
	struct pollfd pfds[MAX_INPUT_FDS + 1];
	int n = 0;
	for (int i = 0; i < nfds; i++) {
		pfds[n].fd = fds[i];
		pfds[n].events = POLLIN;
		pfds[n].revents = 0;
		n++;
	}
	int stdin_idx = -1;
	if (use_stdin) {
		stdin_idx = n;
		pfds[n].fd = STDIN_FILENO;
		pfds[n].events = POLLIN;
		pfds[n].revents = 0;
		n++;
	}
	if (n == 0) {
		usleep((useconds_t)timeout_ms * 1000U);
		return 0;
	}
	int rc = poll(pfds, (nfds_t)n, timeout_ms);
	if (rc <= 0)
		return 0;

	for (int i = 0; i < nfds; i++) {
		if (!(pfds[i].revents & POLLIN))
			continue;
		struct input_event ev;
		while (read(fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
			if (ev.type != EV_KEY || ev.value != 1)
				continue;
			if (ev.code == H700_BTN_A)
				return 'A';
			if (ev.code == H700_BTN_B)
				return 'B';
			if (ev.code == H700_BTN_MENU || ev.code == H700_BTN_MENU2 ||
			    ev.code == H700_BTN_MENU3 || ev.code == H700_BTN_START ||
			    ev.code == H700_BTN_SELECT || ev.code == KEY_ESC)
				return 'Q';
		}
	}
	if (stdin_idx >= 0 && (pfds[stdin_idx].revents & POLLIN)) {
		char c = 0;
		if (read(STDIN_FILENO, &c, 1) == 1) {
			c = (char)tolower((unsigned char)c);
			if (c == 'y' || c == 'a' || c == '\n' || c == '\r')
				return 'A';
			if (c == 'n' || c == 'b')
				return 'B';
			if (c == 'q' || c == 3 || c == 27)
				return 'Q';
		}
	}
	return 0;
}

static unsigned round_to_step(unsigned mhz, unsigned step_mhz)
{
	if (step_mhz <= 1U)
		return mhz;
	return ((mhz + step_mhz / 2U) / step_mhz) * step_mhz;
}

static void json_escape(FILE *f, const char *s)
{
	fputc('"', f);
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		if (*p == '"' || *p == '\\') {
			fputc('\\', f);
			fputc(*p, f);
		} else if (*p == '\n') {
			fputs("\\n", f);
		} else if (*p >= 32) {
			fputc(*p, f);
		}
	}
	fputc('"', f);
}

static int run_trial(struct fb_ctx *fb, int *in_fds, int nfds, int use_stdin,
		     const char *phase, int step, unsigned target_mhz,
		     unsigned timeout_ms, struct trial_record *rec)
{
	memset(rec, 0, sizeof(*rec));
	snprintf(rec->phase, sizeof(rec->phase), "%s", phase);
	rec->target_mhz = target_mhz;

	/* Always arm kernel dead-man auto-revert BEFORE touching refresh_mhz. */
	if (write_sysfs_uint("revert_ms", timeout_ms) < 0) {
		snprintf(rec->verdict, sizeof(rec->verdict), "rejected");
		return -1;
	}
	if (write_sysfs_uint("refresh_mhz", target_mhz) < 0) {
		(void)write_sysfs_uint("revert_ms", 0);
		snprintf(rec->verdict, sizeof(rec->verdict), "rejected");
		return 0;
	}

	struct panel_info pi;
	read_panel_info(&pi);
	rec->actual_mhz = pi.refresh_mhz;
	rec->pclk_khz = pi.pclk_khz;
	rec->pll_n = pi.pll_n;
	rec->dclk_div = pi.dclk_div;
	rec->vt = pi.vt;
	rec->wave_bot = pi.pll_wave_bot;

	printf("[%s step %d] Testing %u.%03u Hz (PCLK %u.%02u MHz, N=%u div=%u VT=%u) -> [A/y]=clean [B/n]=glitch [MENU/q]=abort (%us auto-revert)\n",
	       phase, step, target_mhz / 1000, target_mhz % 1000,
	       pi.pclk_khz / 1000, (pi.pclk_khz % 1000) / 10,
	       pi.pll_n, pi.dclk_div, pi.vt, timeout_ms / 1000);
	fflush(stdout);

	drain_inputs(in_fds, nfds, use_stdin);

	long irq0 = 0, irq1 = 0;
	int err0 = 0, skip0 = 0, err1 = 0, skip1 = 0;
	read_disp_counters(&irq0, &err0, &skip0);
	double t0 = now_sec();
	double deadline = t0 + (double)timeout_ms / 1000.0;
	unsigned frame = 0;
	int decision = 0;

	while (!g_abort && now_sec() < deadline) {
		double t_now = now_sec();
		read_disp_counters(&irq1, &err1, &skip1);
		double dt = t_now - t0;
		double hz = (dt > 0.25 && irq1 >= irq0) ? (double)(irq1 - irq0) / dt : 0.0;
		double frac = (deadline - t_now) / ((double)timeout_ms / 1000.0);

		fb_render_trial(fb, phase, step, target_mhz, &pi, hz,
				err1 - err0, skip1 - skip0, frac, frame++);

		decision = poll_decision(in_fds, nfds, use_stdin, 16);
		if (decision != 0)
			break;
	}

	double t_end = now_sec();
	read_disp_counters(&irq1, &err1, &skip1);
	if (t_end > t0 + 0.1 && irq1 >= irq0)
		rec->measured_irq_hz = (double)(irq1 - irq0) / (t_end - t0);
	rec->d_err = err1 - err0;
	rec->d_skip = skip1 - skip0;

	/* Restore stock between every trial so the panel starts the next step clean. */
	(void)write_sysfs_uint("revert_ms", 0);
	(void)write_sysfs_uint("reset", 1);

	if (g_abort || decision == 'Q') {
		snprintf(rec->verdict, sizeof(rec->verdict), "aborted");
		return -2;
	}
	if (decision == 'A') {
		snprintf(rec->verdict, sizeof(rec->verdict), "clean");
		printf("  -> CLEAN (measured %.2f Hz, d_err=%d d_skip=%d)\n",
		       rec->measured_irq_hz, rec->d_err, rec->d_skip);
		return 1;
	}
	if (decision == 'B') {
		snprintf(rec->verdict, sizeof(rec->verdict), "glitch");
		printf("  -> GLITCH (measured %.2f Hz, d_err=%d d_skip=%d)\n",
		       rec->measured_irq_hz, rec->d_err, rec->d_skip);
		return 0;
	}
	snprintf(rec->verdict, sizeof(rec->verdict), "timeout");
	printf("  -> TIMEOUT / AUTO-REVERTED (measured %.2f Hz, d_err=%d d_skip=%d)\n",
	       rec->measured_irq_hz, rec->d_err, rec->d_skip);
	return 0;
}

static void save_reports(const char *out_dir, const struct panel_info *stock,
			 unsigned lower_clean, unsigned lower_fail,
			 unsigned upper_clean, unsigned upper_fail,
			 const struct trial_record *trials, int ntrials,
			 char *saved_json, size_t saved_json_len)
{
	char version[64], build[64], target[64], device[64], model[64], rot[16];
	char dt_model[128], disp_sys[1024];

	read_baseos_release_key("BASEOS_VERSION", version, sizeof(version), "unknown");
	read_baseos_release_key("BASEOS_BUILD", build, sizeof(build), "unknown");
	read_baseos_release_key("BASEOS_TARGET", target, sizeof(target), "unknown");
	read_baseos_release_key("BASEOS_DEVICE", device, sizeof(device), "unknown");
	read_baseos_release_key("BASEOS_MODEL", model, sizeof(model), "unknown");
	read_baseos_release_key("BASEOS_PANEL_ROTATION_CCW", rot, sizeof(rot), "0");
	if (read_file_text("/proc/device-tree/model", dt_model, sizeof(dt_model)) < 0)
		snprintf(dt_model, sizeof(dt_model), "unknown");
	if (read_file_text("/sys/class/disp/disp/attr/sys", disp_sys, sizeof(disp_sys)) < 0)
		snprintf(disp_sys, sizeof(disp_sys), "unavailable");

	time_t now = time(NULL);
	struct tm tm_now;
	localtime_r(&now, &tm_now);
	char ts[32];
	strftime(ts, sizeof(ts), "%Y%m%d-%H%M%S", &tm_now);

	char json_path[256], txt_path[256];
	snprintf(json_path, sizeof(json_path), "%s/baseos-panel-limits-%s-%s.json",
		 out_dir, target, ts);
	snprintf(txt_path, sizeof(txt_path), "%s/baseos-panel-limits-%s-%s.txt",
		 out_dir, target, ts);

	FILE *jf = fopen(json_path, "w");
	if (jf) {
		fprintf(jf, "{\n");
		fprintf(jf, "  \"schema\": \"baseos-panel-limits/v1\",\n");
		fprintf(jf, "  \"timestamp\": "); json_escape(jf, ts); fprintf(jf, ",\n");
		fprintf(jf, "  \"device\": {\n");
		fprintf(jf, "    \"baseos_version\": "); json_escape(jf, version); fprintf(jf, ",\n");
		fprintf(jf, "    \"baseos_build\": "); json_escape(jf, build); fprintf(jf, ",\n");
		fprintf(jf, "    \"target\": "); json_escape(jf, target); fprintf(jf, ",\n");
		fprintf(jf, "    \"device\": "); json_escape(jf, device); fprintf(jf, ",\n");
		fprintf(jf, "    \"model\": "); json_escape(jf, model); fprintf(jf, ",\n");
		fprintf(jf, "    \"dt_model\": "); json_escape(jf, dt_model); fprintf(jf, ",\n");
		fprintf(jf, "    \"rotation_ccw\": %d\n", atoi(rot));
		fprintf(jf, "  },\n");
		fprintf(jf, "  \"stock\": {\n");
		fprintf(jf, "    \"refresh_mhz\": %u,\n", stock->stock_mhz);
		fprintf(jf, "    \"width\": %u, \"height\": %u,\n", stock->width, stock->height);
		fprintf(jf, "    \"ht\": %u, \"hbp\": %u, \"vt\": %u, \"vbp\": %u, \"vfp\": %d,\n",
			stock->ht, stock->hbp, stock->vt, stock->vbp, stock->vfp);
		fprintf(jf, "    \"dclk_div\": %u, \"pclk_khz\": %u,\n", stock->dclk_div, stock->pclk_khz);
		fprintf(jf, "    \"pll_n\": %u, \"pll_m0\": %u, \"pll_m1\": %u,\n",
			stock->pll_n, stock->pll_m0, stock->pll_m1);
		fprintf(jf, "    \"pll_ctrl\": "); json_escape(jf, stock->pll_ctrl); fprintf(jf, ",\n");
		fprintf(jf, "    \"pll_pat0\": "); json_escape(jf, stock->pll_pat0); fprintf(jf, ",\n");
		fprintf(jf, "    \"tcon_dclk\": "); json_escape(jf, stock->tcon_dclk); fprintf(jf, ",\n");
		fprintf(jf, "    \"tcon_b2\": "); json_escape(jf, stock->tcon_b2); fprintf(jf, "\n");
		fprintf(jf, "  },\n");
		fprintf(jf, "  \"limits\": {\n");
		fprintf(jf, "    \"lower_clean_mhz\": %u,\n", lower_clean);
		fprintf(jf, "    \"lower_fail_mhz\": %u,\n", lower_fail);
		fprintf(jf, "    \"upper_clean_mhz\": %u,\n", upper_clean);
		fprintf(jf, "    \"upper_fail_mhz\": %u\n", upper_fail);
		fprintf(jf, "  },\n");
		fprintf(jf, "  \"trials\": [\n");
		for (int i = 0; i < ntrials; i++) {
			const struct trial_record *r = &trials[i];
			fprintf(jf, "    {\"phase\": "); json_escape(jf, r->phase);
			fprintf(jf, ", \"target_mhz\": %u, \"actual_mhz\": %u, \"measured_irq_hz\": %.2f, "
				    "\"d_err\": %d, \"d_skip\": %d, \"pclk_khz\": %u, \"pll_n\": %u, "
				    "\"dclk_div\": %u, \"vt\": %u, \"wave_bot\": %u, \"verdict\": ",
				r->target_mhz, r->actual_mhz, r->measured_irq_hz,
				r->d_err, r->d_skip, r->pclk_khz, r->pll_n,
				r->dclk_div, r->vt, r->wave_bot);
			json_escape(jf, r->verdict);
			fprintf(jf, "}%s\n", (i + 1 < ntrials) ? "," : "");
		}
		fprintf(jf, "  ]\n}\n");
		fclose(jf);
		snprintf(saved_json, saved_json_len, "%s", json_path);
	}

	FILE *tf = fopen(txt_path, "w");
	if (tf) {
		fprintf(tf, "BaseOS Panel Refresh Rate Calibration Report\n");
		fprintf(tf, "============================================\n");
		fprintf(tf, "Device:      %s (%s / %s)\n", model, target, dt_model);
		fprintf(tf, "BaseOS:      %s (%s)\n", version, build);
		fprintf(tf, "Panel:       %ux%u (rot=%s) HT=%u VT=%u VBP=%u VFP=%d DIV=%u PCLK=%u.%03u MHz\n",
			stock->width, stock->height, rot, stock->ht, stock->vt, stock->vbp, stock->vfp,
			stock->dclk_div, stock->pclk_khz / 1000, stock->pclk_khz % 1000);
		fprintf(tf, "Stock rate:  %u.%03u Hz\n", stock->stock_mhz / 1000, stock->stock_mhz % 1000);
		fprintf(tf, "Lower clean: %u.%03u Hz (highest fail below: %u.%03u Hz)\n",
			lower_clean / 1000, lower_clean % 1000, lower_fail / 1000, lower_fail % 1000);
		fprintf(tf, "Upper clean: %u.%03u Hz (lowest fail above:  %u.%03u Hz)\n",
			upper_clean / 1000, upper_clean % 1000, upper_fail / 1000, upper_fail % 1000);
		fprintf(tf, "\nTrials:\n");
		for (int i = 0; i < ntrials; i++) {
			const struct trial_record *r = &trials[i];
			fprintf(tf, "  %-6s %3u.%03u Hz -> %-8s (irq=%6.2f Hz, pclk=%u.%02u MHz, N=%u div=%u vt=%u err=%d skip=%d)\n",
				r->phase, r->target_mhz / 1000, r->target_mhz % 1000, r->verdict,
				r->measured_irq_hz, r->pclk_khz / 1000, (r->pclk_khz % 1000) / 10,
				r->pll_n, r->dclk_div, r->vt, r->d_err, r->d_skip);
		}
		fclose(tf);
	}
	sync();
}

static void usage(void)
{
	fprintf(stderr,
		"usage: baseos-refresh-calibrate [options]\n"
		"  --lower-min <hz>   Lower search floor in Hz (default 30)\n"
		"  --upper-max <hz>   Upper search ceiling in Hz (default 120)\n"
		"  --step <hz>        Binary-search stopping precision in Hz (default 0.5)\n"
		"  --timeout <sec>    Dead-man auto-revert timeout per step in seconds (default 7)\n"
		"  --upper-only       Search upper limit only\n"
		"  --lower-only       Search lower limit only\n"
		"  --out-dir <dir>    Directory to save JSON/TXT report (default /mnt/sdcard)\n"
		"  --no-fb            Do not draw to /dev/fb0 (terminal-only mode)\n");
	exit(2);
}

int main(int argc, char **argv)
{
	unsigned lower_min_mhz = 30000;
	unsigned upper_max_mhz = 120000;
	unsigned step_mhz = 500;
	unsigned timeout_ms = 7000;
	int do_upper = 1, do_lower = 1, use_fb = 1;
	const char *out_dir = NULL;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--lower-min") == 0 && i + 1 < argc) {
			lower_min_mhz = (unsigned)(atof(argv[++i]) * 1000.0 + 0.5);
		} else if (strcmp(argv[i], "--upper-max") == 0 && i + 1 < argc) {
			upper_max_mhz = (unsigned)(atof(argv[++i]) * 1000.0 + 0.5);
		} else if (strcmp(argv[i], "--step") == 0 && i + 1 < argc) {
			step_mhz = (unsigned)(atof(argv[++i]) * 1000.0 + 0.5);
		} else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
			timeout_ms = (unsigned)(atof(argv[++i]) * 1000.0 + 0.5);
		} else if (strcmp(argv[i], "--upper-only") == 0) {
			do_lower = 0;
		} else if (strcmp(argv[i], "--lower-only") == 0) {
			do_upper = 0;
		} else if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) {
			out_dir = argv[++i];
		} else if (strcmp(argv[i], "--no-fb") == 0) {
			use_fb = 0;
		} else {
			usage();
		}
	}

	const char *env_sysfs = getenv("BASEOS_PANEL_SYSFS");
	if (env_sysfs && *env_sysfs)
		g_sysfs = env_sysfs;

	if (lower_min_mhz < 30000) lower_min_mhz = 30000;
	if (upper_max_mhz > 120000) upper_max_mhz = 120000;
	if (step_mhz < 100) step_mhz = 100;
	if (timeout_ms < 2000) timeout_ms = 2000;
	if (timeout_ms > 30000) timeout_ms = 30000;

	struct panel_info stock;
	if (read_panel_info(&stock) < 0 || !stock.stock_mhz) {
		fprintf(stderr, "baseos-refresh-calibrate: %s unavailable\n", g_sysfs);
		return 1;
	}
	if (!stock.active) {
		fprintf(stderr, "baseos-refresh-calibrate: internal LCD is not active (HDMI or blanked)\n");
		return 1;
	}

	if (!out_dir) {
		if (access("/mnt/sdcard", W_OK) == 0)
			out_dir = "/mnt/sdcard";
		else if (access("/data", W_OK) == 0)
			out_dir = "/data";
		else
			out_dir = "/tmp";
	}

	atexit(restore_safety);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	int use_stdin = isatty(STDIN_FILENO);
	if (use_stdin && tcgetattr(STDIN_FILENO, &g_orig_termios) == 0) {
		struct termios raw = g_orig_termios;
		raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
		raw.c_cc[VMIN] = 0;
		raw.c_cc[VTIME] = 0;
		if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
			g_have_termios = 1;
	}

	char rot_str[16];
	read_baseos_release_key("BASEOS_PANEL_ROTATION_CCW", rot_str, sizeof(rot_str), "0");
	struct fb_ctx fb;
	memset(&fb, 0, sizeof(fb));
	fb.fd = -1;
	if (use_fb)
		(void)fb_open_ctx(&fb, atoi(rot_str));

	int in_fds[MAX_INPUT_FDS];
	int nfds = open_input_fds(in_fds, MAX_INPUT_FDS);

	/* Unlock exploration envelope for the session. */
	g_armed = 1;
	if (write_sysfs_uint("allow_unsafe", 1) < 0) {
		fprintf(stderr, "baseos-refresh-calibrate: cannot unlock allow_unsafe\n");
		fb_close_ctx(&fb);
		return 1;
	}

	struct trial_record trials[MAX_TRIALS];
	int ntrials = 0;
	unsigned upper_clean = stock.stock_mhz, upper_fail = 0;
	unsigned lower_clean = stock.stock_mhz, lower_fail = 0;

	/* Phase 1: Binary search upper limit [stock .. upper_max]. */
	if (do_upper && upper_max_mhz > stock.stock_mhz + step_mhz) {
		unsigned lo = stock.stock_mhz;
		unsigned hi = upper_max_mhz;
		int step = 1;

		while (!g_abort && (hi - lo) > step_mhz && ntrials < MAX_TRIALS) {
			unsigned mid = round_to_step((lo + hi) / 2U, step_mhz);
			if (mid <= lo || mid >= hi)
				break;
			int res = run_trial(&fb, in_fds, nfds, use_stdin, "UPPER",
					    step++, mid, timeout_ms, &trials[ntrials]);
			ntrials++;
			if (res == -2)
				break;
			if (res == 1) {
				lo = mid;
				upper_clean = mid;
			} else {
				hi = mid;
				upper_fail = mid;
			}
			usleep(450000);
		}
	}

	/* Phase 2: Binary search lower limit [lower_min .. stock]. */
	if (!g_abort && do_lower && stock.stock_mhz > lower_min_mhz + step_mhz) {
		unsigned lo = lower_min_mhz;
		unsigned hi = stock.stock_mhz;
		int step = 1;

		while (!g_abort && (hi - lo) > step_mhz && ntrials < MAX_TRIALS) {
			unsigned mid = round_to_step((lo + hi) / 2U, step_mhz);
			if (mid <= lo || mid >= hi)
				break;
			int res = run_trial(&fb, in_fds, nfds, use_stdin, "LOWER",
					    step++, mid, timeout_ms, &trials[ntrials]);
			ntrials++;
			if (res == -2)
				break;
			if (res == 1) {
				hi = mid;
				lower_clean = mid;
			} else {
				lo = mid;
				lower_fail = mid;
			}
			usleep(450000);
		}
	}

	restore_safety();

	char saved_json[256] = "";
	if (ntrials > 0) {
		save_reports(out_dir, &stock, lower_clean, lower_fail,
			     upper_clean, upper_fail, trials, ntrials,
			     saved_json, sizeof(saved_json));
		printf("\n=== Calibration Complete ===\n");
		printf("Stock:       %u.%03u Hz\n", stock.stock_mhz / 1000, stock.stock_mhz % 1000);
		printf("Lower clean: %u.%03u Hz (fail: %u.%03u Hz)\n",
		       lower_clean / 1000, lower_clean % 1000, lower_fail / 1000, lower_fail % 1000);
		printf("Upper clean: %u.%03u Hz (fail: %u.%03u Hz)\n",
		       upper_clean / 1000, upper_clean % 1000, upper_fail / 1000, upper_fail % 1000);
		if (saved_json[0])
			printf("Saved:       %s\n", saved_json);

		if (fb.map) {
			char s1[96], s2[96], s3[160];
			snprintf(s1, sizeof(s1), "CLEAN RANGE: %u.%02u - %u.%02u HZ",
				 lower_clean / 1000, (lower_clean % 1000) / 10,
				 upper_clean / 1000, (upper_clean % 1000) / 10);
			snprintf(s2, sizeof(s2), "STOCK: %u.%02u HZ (%d TRIALS)",
				 stock.stock_mhz / 1000, (stock.stock_mhz % 1000) / 10, ntrials);
			snprintf(s3, sizeof(s3), "SAVED: %s", saved_json[0] ? saved_json : "NONE");
			fb_render_message(&fb, "CALIBRATION SAVED", s1, s2, s3, "PRESS ANY BUTTON TO EXIT");
			drain_inputs(in_fds, nfds, use_stdin);
			double wait_end = now_sec() + 8.0;
			while (now_sec() < wait_end) {
				if (poll_decision(in_fds, nfds, use_stdin, 100) != 0)
					break;
			}
		}
	}

	for (int i = 0; i < nfds; i++)
		close(in_fds[i]);
	fb_close_ctx(&fb);
	return g_abort ? 130 : 0;
}
