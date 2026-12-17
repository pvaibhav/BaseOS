/* Double-buffered RAM-backed framebuffer, full swapchain backup/restore,
 * 5x7 bitmap font, and screen renderers for baseos-refresh-calibrate.
 */
#ifndef BASEOS_CALIBRATE_FB_H
#define BASEOS_CALIBRATE_FB_H

struct fb_ctx {
	int fd;
	uint8_t *map;
	size_t map_len;
	uint8_t *orig_fb_backup;
	size_t backup_len;
	uint32_t *backbuf;
	struct fb_var_screeninfo vinfo;
	unsigned phys_w;
	unsigned phys_h;
	unsigned stride;
	unsigned bpp;
	unsigned orig_yoffset;
	int double_buf;
	int cur_page;
	int rot_ccw; /* 0 or 90 */
	unsigned log_w;
	unsigned log_h;
};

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

static void fb_close_ctx(struct fb_ctx *fb)
{
	if (fb->map && fb->orig_fb_backup && fb->backup_len > 0) {
		memcpy(fb->map, fb->orig_fb_backup, fb->backup_len);
		(void)msync(fb->map, fb->backup_len, MS_SYNC);
	}
	if (fb->fd >= 0) {
		fb->vinfo.yoffset = fb->orig_yoffset;
		(void)ioctl(fb->fd, FBIOPAN_DISPLAY, &fb->vinfo);
		usleep(20000);
	}
	free(fb->orig_fb_backup);
	fb->orig_fb_backup = NULL;
	fb->backup_len = 0;
	free(fb->backbuf);
	fb->backbuf = NULL;
	if (fb->map) {
		munmap(fb->map, fb->map_len);
		fb->map = NULL;
	}
	if (fb->fd >= 0) {
		close(fb->fd);
		fb->fd = -1;
	}
}

static int fb_open_ctx(struct fb_ctx *fb, int rot_ccw, int have_disp_crop, unsigned disp_cy)
{
	memset(fb, 0, sizeof(*fb));
	fb->fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fb->fd < 0)
		return -1;
	struct fb_fix_screeninfo finfo;
	if (ioctl(fb->fd, FBIOGET_VSCREENINFO, &fb->vinfo) < 0 ||
	    ioctl(fb->fd, FBIOGET_FSCREENINFO, &finfo) < 0) {
		close(fb->fd);
		fb->fd = -1;
		return -1;
	}
	fb->phys_w = fb->vinfo.xres;
	fb->phys_h = fb->vinfo.yres;
	fb->stride = finfo.line_length;
	fb->bpp = fb->vinfo.bits_per_pixel;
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

	/* Snapshot every virtual page of /dev/fb0 + real disp2 crop Y offset so
	 * Mali/SDL swapchains resume with zero stale calibrator frames. */
	size_t used_bytes = (size_t)fb->stride * fb->vinfo.yres_virtual;
	if (used_bytes > fb->map_len || used_bytes < (size_t)fb->stride * fb->phys_h)
		used_bytes = fb->map_len;
	fb->orig_fb_backup = malloc(used_bytes);
	if (fb->orig_fb_backup) {
		memcpy(fb->orig_fb_backup, fb->map, used_bytes);
		fb->backup_len = used_bytes;
	}

	fb->orig_yoffset = fb->vinfo.yoffset;
	if (have_disp_crop && disp_cy + fb->phys_h <= fb->vinfo.yres_virtual)
		fb->orig_yoffset = disp_cy;

	fb->backbuf = malloc((size_t)fb->stride * fb->phys_h);
	if (!fb->backbuf) {
		fb_close_ctx(fb);
		return -1;
	}
	fb->double_buf = (fb->vinfo.yres_virtual >= fb->phys_h * 2U &&
			  fb->map_len >= (size_t)fb->stride * fb->phys_h * 2U);
	fb->cur_page = (fb->orig_yoffset >= fb->phys_h) ? 1 : 0;
	fb->rot_ccw = (rot_ccw == 90) ? 90 : 0;
	if (fb->rot_ccw == 90) {
		fb->log_w = fb->phys_h;
		fb->log_h = fb->phys_w;
	} else {
		fb->log_w = fb->phys_w;
		fb->log_h = fb->phys_h;
	}
	return 0;
}

static void fb_present(struct fb_ctx *fb)
{
	if (!fb->map || !fb->backbuf)
		return;
	size_t page_bytes = (size_t)fb->stride * fb->phys_h;
	if (fb->double_buf) {
		int next_page = fb->cur_page ^ 1;
		memcpy(fb->map + (size_t)next_page * page_bytes, fb->backbuf, page_bytes);
		fb->vinfo.yoffset = (unsigned)next_page * fb->phys_h;
		(void)ioctl(fb->fd, FBIOPAN_DISPLAY, &fb->vinfo);
		fb->cur_page = next_page;
	} else {
		memcpy(fb->map, fb->backbuf, page_bytes);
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
	uint32_t *row = (uint32_t *)((uint8_t *)fb->backbuf + (size_t)py * fb->stride);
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
	for (size_t i = 0; s[i]; i++)
		fb_draw_char(fb, x + (unsigned)i * 6U * scale, y, s[i], scale, fg);
}

static void fb_draw_text_centered(struct fb_ctx *fb, unsigned y,
				  const char *s, unsigned scale, uint32_t fg)
{
	unsigned tw = (unsigned)strlen(s) * 6U * scale;
	unsigned x = (fb->log_w > tw) ? (fb->log_w - tw) / 2U : 8U;
	fb_draw_text(fb, x, y, s, scale, fg);
}

/* All text is scale >= 2 (minimum 10x14 px) so instructions are effortless to
 * read on 2.8"-4.0" handheld screens. */
static void fb_render_intro(struct fb_ctx *fb, unsigned stock_mhz,
			    unsigned lower_min_mhz, unsigned upper_max_mhz)
{
	if (!fb->backbuf)
		return;
	unsigned w = fb->log_w, h = fb->log_h;
	fb_fill_rect(fb, 0, 0, w, h, 0xff141820U);
	fb_fill_rect(fb, 0, 0, w, 4, 0xff38bdf8U);

	fb_draw_text(fb, 20, 20, "PANEL CALIBRATOR", 3, 0xff38bdf8U);

	char info[96];
	snprintf(info, sizeof(info), "STOCK %u.%02u HZ  TEST %u-%u HZ",
		 stock_mhz / 1000, (stock_mhz % 1000) / 10,
		 lower_min_mhz / 1000, upper_max_mhz / 1000);
	fb_draw_text(fb, 20, 58, info, 2, 0xffe2e8f0U);

	fb_draw_text(fb, 20, 102, "CLEAN [A]:", 2, 0xff4ade80U);
	fb_draw_text(fb, 20, 128, "  SMOOTH BAR, STEADY GRAY, CRISP TEXT", 2, 0xfff8fafcU);

	fb_draw_text(fb, 20, 168, "BROKEN [B] OR WAIT 7S:", 2, 0xfff87171U);
	fb_draw_text(fb, 20, 194, "  BLACK/GARBLED, FLICKER, SHIMMER", 2, 0xfff8fafcU);

	fb_draw_text(fb, 20, 240, "AUTO-REVERTS IF SCREEN GOES BLACK", 2, 0xfffbbf24U);
	fb_draw_text(fb, 20, 270, "[START] FINISH PHASE & SAVE EARLY", 2, 0xff94a3b8U);

	fb_draw_text(fb, 20, h - 88, "[A] START CALIBRATION", 3, 0xff22c55eU);
	fb_draw_text(fb, 20, h - 42, "[MENU] EXIT", 2, 0xff94a3b8U);
	fb_present(fb);
}

static void fb_render_trial(struct fb_ctx *fb, const char *phase, int step,
			    unsigned target_mhz, unsigned span_mhz,
			    unsigned pclk_khz,
			    double measured_hz, double frac_left, double elapsed_sec)
{
	if (!fb->backbuf)
		return;
	unsigned w = fb->log_w, h = fb->log_h;
	fb_fill_rect(fb, 0, 0, w, h, 0xff141820U);

	/* Header (scale 2 + huge scale 4 Hz readout). */
	char hdr[64], hz_str[48], sub[64];
	unsigned half_span = span_mhz / 2U;
	snprintf(hdr, sizeof(hdr), "%s STEP %d  (+/-%u.%02u HZ)",
		 phase, step, half_span / 1000, (half_span % 1000) / 10);
	fb_draw_text(fb, 20, 14, hdr, 2, 0xff94a3b8U);

	snprintf(hz_str, sizeof(hz_str), "%u.%02u HZ",
		 target_mhz / 1000, (target_mhz % 1000) / 10);
	fb_draw_text(fb, 20, 44, hz_str, 4, 0xff22c55eU);

	snprintf(sub, sizeof(sub), "PCLK %u.%01u MHZ  IRQ %.1f HZ",
		 pclk_khz / 1000, (pclk_khz % 1000) / 100, measured_hz);
	fb_draw_text(fb, 20, 86, sub, 2, 0xff94a3b8U);

	/* Test Zone 1: Single smooth gliding white bar across dark track. */
	unsigned track_x = 20;
	unsigned track_y = 118;
	unsigned track_w = w - 40U;
	unsigned track_h = (h > 360) ? 108U : 76U;
	fb_fill_rect(fb, track_x, track_y, track_w, track_h, 0xff0b0f16U);
	fb_fill_rect(fb, track_x, track_y, track_w, 2, 0xff334155U);
	fb_fill_rect(fb, track_x, track_y + track_h - 2, track_w, 2, 0xff334155U);

	unsigned bar_w = 32U;
	unsigned travel = (track_w > bar_w + 4U) ? (track_w - bar_w - 4U) : 1U;
	double cyc = elapsed_sec / 1.4;
	cyc -= (double)(long)cyc;
	double pos_f = (cyc < 0.5) ? (cyc * 2.0) : ((1.0 - cyc) * 2.0);
	unsigned bar_x = track_x + 2U + (unsigned)(pos_f * (double)travel);
	fb_fill_rect(fb, bar_x, track_y + 8U, bar_w, track_h - 16U, 0xfff8fafcU);

	/* Test Zone 2: Calm solid 50% gray patch with crisp scale-2 white text. */
	unsigned gray_y = track_y + track_h + 16U;
	unsigned gray_h = (h > gray_y + 132U) ? (h - gray_y - 130U) : 64U;
	if (gray_h > 100U) gray_h = 100U;
	fb_fill_rect(fb, track_x, gray_y, track_w, gray_h, 0xff808080U);
	fb_draw_text_centered(fb, gray_y + gray_h / 2U - 7U,
			      "NO FLICKER - NO SHIMMER", 2, 0xffffffffU);

	/* Auto-revert countdown bar + scale-2 controls. */
	unsigned cd_y = h - 98U;
	if (frac_left < 0.0) frac_left = 0.0;
	if (frac_left > 1.0) frac_left = 1.0;
	unsigned fill_w = (unsigned)((double)track_w * frac_left);
	fb_fill_rect(fb, track_x, cd_y, track_w, 12, 0xff1e293bU);
	fb_fill_rect(fb, track_x, cd_y, fill_w, 12, frac_left > 0.3 ? 0xfff59e0bU : 0xffef4444U);

	fb_draw_text(fb, 20, h - 72U, "[A] CLEAN   [B] BROKEN OR WAIT", 2, 0xfff8fafcU);
	fb_draw_text(fb, 20, h - 38U, "[START] DONE/SAVE   [MENU] ABORT", 2, 0xff94a3b8U);
	fb_present(fb);
}

static void fb_render_summary(struct fb_ctx *fb, const char *l1,
			      const char *l2, const char *l3, const char *l4)
{
	if (!fb->backbuf)
		return;
	unsigned w = fb->log_w, h = fb->log_h;
	fb_fill_rect(fb, 0, 0, w, h, 0xff141820U);
	fb_fill_rect(fb, 0, 0, w, 4, 0xff22c55eU);
	fb_draw_text(fb, 20, 24, "CALIBRATION SAVED", 3, 0xff22c55eU);
	if (l1 && *l1) fb_draw_text(fb, 20, 82, l1, 2, 0xfff8fafcU);
	if (l2 && *l2) fb_draw_text(fb, 20, 118, l2, 2, 0xff38bdf8U);
	if (l3 && *l3) fb_draw_text(fb, 20, 160, l3, 2, 0xffe2e8f0U);
	if (l4 && *l4) fb_draw_text(fb, 20, 192, l4, 2, 0xff94a3b8U);
	fb_draw_text(fb, 20, h - 56, "PRESS ANY BUTTON TO EXIT", 2, 0xfffbbf24U);
	fb_present(fb);
}

#endif /* BASEOS_CALIBRATE_FB_H */
