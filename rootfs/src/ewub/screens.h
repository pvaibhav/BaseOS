#ifndef BASEOS_EWUB_SCREENS_H
#define BASEOS_EWUB_SCREENS_H

#include <stdint.h>

#include "table.h"

#define EWUB_HOLD_MS 3000
#define EWUB_HOLD_STEPS 200
#define EWUB_PICKER_IDLE_MS 120000

enum ewub_key {
	EWUB_KEY_NONE,
	EWUB_KEY_UP,
	EWUB_KEY_DOWN,
	EWUB_KEY_START,
	EWUB_KEY_A_DOWN,
	EWUB_KEY_A_UP,
	EWUB_KEY_B,
	EWUB_KEY_OTHER
};

struct ewub_picker {
	const struct ewub_table *table;
	int selected;
	uint64_t idle_since;
	int dirty;
};

enum ewub_setup_result { EWUB_SETUP_WAIT, EWUB_SETUP_ERASE, EWUB_SETUP_SKIP, EWUB_SETUP_UNAVAILABLE };

struct ewub_setup {
	const struct ewub_table *want;
	int holding;
	uint64_t hold_since;
	int steps;
	int dirty;
};

static uint64_t ewub_elapsed(uint64_t since, uint64_t now_ms) {
	return now_ms > since ? now_ms - since : 0;
}

static int ewub_picker_step(struct ewub_picker *p, enum ewub_key key, uint64_t now_ms) {
	int count = p->table->count;
	if (key == EWUB_KEY_NONE)
		return ewub_elapsed(p->idle_since, now_ms) >= EWUB_PICKER_IDLE_MS ? p->selected : -1;
	p->idle_since = now_ms;
	if (key == EWUB_KEY_A_DOWN || key == EWUB_KEY_START) return p->selected;
	if (key == EWUB_KEY_UP || key == EWUB_KEY_DOWN) {
		p->selected = (p->selected + (key == EWUB_KEY_UP ? count - 1 : 1)) % count;
		p->dirty = 1;
	}
	return -1;
}

static enum ewub_setup_result ewub_setup_step(struct ewub_setup *s, enum ewub_key key,
                                              uint64_t now_ms) {
	if (key == EWUB_KEY_B) return EWUB_SETUP_SKIP;
	if (key == EWUB_KEY_A_UP) s->holding = 0;
	if (key == EWUB_KEY_A_DOWN && !s->holding) {
		s->holding = 1;
		s->hold_since = now_ms;
	}

	uint64_t held = s->holding ? ewub_elapsed(s->hold_since, now_ms) : 0;
	int steps = held >= EWUB_HOLD_MS ? EWUB_HOLD_STEPS
	                                 : (int)(held * EWUB_HOLD_STEPS / EWUB_HOLD_MS);
	if (steps != s->steps) {
		s->steps = steps;
		s->dirty = 1;
	}
	if (key == EWUB_KEY_NONE && steps == EWUB_HOLD_STEPS) return EWUB_SETUP_ERASE;
	return EWUB_SETUP_WAIT;
}

#include <linux/fb.h>
#include <stdio.h>
#include <string.h>

#include "../fb-text.h"
#include "../fbsplash-draw.h"

#define EWUB_MARGIN 24

static const int ewub_text[3] = {0xEA, 0xF0, 0xF0};
static const int ewub_secondary[3] = {0x7C, 0x8A, 0x8A};
static const int ewub_bar[3] = {0xB9, 0xC8, 0xC8};
static const int ewub_on_bar[3] = {0x0B, 0x0D, 0x10};
static const int ewub_warning[3] = {0xFF, 0xC4, 0x00};

static const GlyphMap ewub_glyphs[] = {
	{'2', {{0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f}}},
	{'3', {{0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e}}},
	{'4', {{0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02}}},
	{'5', {{0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e}}},
	{'6', {{0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e}}},
	{'7', {{0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}}},
	{'8', {{0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e}}},
	{'9', {{0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c}}},
	{'-', {{0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00}}},
	{'_', {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f}}},
};

struct ewub_canvas {
	uint8_t *fb;
	struct fb_var_screeninfo *v;
	struct fb_fix_screeninfo *f;
	int w, h;
	FT_Library lib;
	FT_Face face;
	int have_ft;
};

static const Glyph *ewub_glyph(char c) {
	for (size_t i = 0; i < sizeof ewub_glyphs / sizeof ewub_glyphs[0]; i++)
		if (ewub_glyphs[i].c == c) return &ewub_glyphs[i].g;
	return glyph_for(c);
}

static int ewub_bitmap_scale(int size) { return clampi((size + 5) / 10, 1, 8); }

static int ewub_tracking(int size) { return clampi(size / 14, 1, 3); }

static int ewub_width(struct ewub_canvas *c, const char *s, int size) {
	if (!c->have_ft) {
		int scale = ewub_bitmap_scale(size);
		return *s ? (int)strlen(s) * 6 * scale - scale : 0;
	}
	FT_Set_Pixel_Sizes(c->face, 0, (FT_UInt)size);
	return ft_measure(c->face, s, ewub_tracking(size));
}

static int ewub_fit(struct ewub_canvas *c, const char *s, int size, int max_width) {
	while (size > 12 && ewub_width(c, s, size) > max_width) size--;
	return size;
}

static void ewub_print(struct ewub_canvas *c, const char *s, int x, int middle, int size,
                       const int colour[3]) {
	if (c->have_ft) {
		FT_Set_Pixel_Sizes(c->face, 0, (FT_UInt)size);
		ft_draw_overlay(c->fb, c->v, c->f, c->face, s, x, middle + size * 3 / 8,
		                ewub_tracking(size), colour);
		return;
	}
	int scale = ewub_bitmap_scale(size);
	uint32_t pixel = make_pixel(c->v, (uint8_t)colour[0], (uint8_t)colour[1], (uint8_t)colour[2]);
	for (; *s; s++, x += 6 * scale)
		bmp_glyph(c->fb, c->v, c->f, x, middle - 7 * scale / 2, ewub_glyph(*s), scale, pixel);
}

static void ewub_centre(struct ewub_canvas *c, const char *s, int middle, int size,
                        const int colour[3]) {
	size = ewub_fit(c, s, size, c->w - 2 * EWUB_MARGIN);
	ewub_print(c, s, (c->w - ewub_width(c, s, size)) / 2, middle, size, colour);
}

static void ewub_title(struct ewub_canvas *c, const char *s, int middle, int size) {
	char spaced[32];
	size_t used = 0;
	for (; *s && used + 3 < sizeof spaced; s++) {
		if (used) spaced[used++] = ' ';
		spaced[used++] = *s;
	}
	spaced[used] = 0;
	ewub_centre(c, spaced, middle, size, ewub_text);
}

static void ewub_block(struct ewub_canvas *c, int x, int y, int w, int h, const int colour[3]) {
	uint32_t pixel = make_pixel(c->v, (uint8_t)colour[0], (uint8_t)colour[1], (uint8_t)colour[2]);
	for (int py = y; py < y + h; py++)
		for (int px = x; px < x + w; px++) put_pixel(c->fb, c->v, c->f, px, py, pixel);
}

static void ewub_frame(struct ewub_canvas *c, int x, int y, int w, int h, int line) {
	ewub_block(c, x, y, w, line, ewub_secondary);
	ewub_block(c, x, y + h - line, w, line, ewub_secondary);
	ewub_block(c, x, y, line, h, ewub_secondary);
	ewub_block(c, x + w - line, y, line, h, ewub_secondary);
}

static int ewub_bold_extra(const struct ewub_canvas *c, int size) {
	return c->have_ft ? clampi(size / 20, 1, 4) : 0;
}

static void ewub_print_bold(struct ewub_canvas *c, const char *s, int x, int middle, int size,
                            int extra, const int colour[3]) {
	for (int i = 0; i <= extra; i++) ewub_print(c, s, x + i, middle, size, colour);
}

static void ewub_bold(struct ewub_canvas *c, const char *s, int middle, int size, int max_width,
                      const int colour[3]) {
	int extra = ewub_bold_extra(c, size);
	size = ewub_fit(c, s, size, max_width - extra);
	int x = (c->w - ewub_width(c, s, size) - extra) / 2;
	ewub_print_bold(c, s, x, middle, size, extra, colour);
}

static void ewub_button(struct ewub_canvas *c, const char *s, int x, int y, int w, int h,
                        int steps) {
	int line = c->h * 2 / 480, inset = line + c->h / 480;
	int fill = (w - 2 * inset) * steps / EWUB_HOLD_STEPS;
	int size = ewub_fit(c, s, c->h * 20 / 480, w - 4 * inset);
	int text_x = x + (w - ewub_width(c, s, size)) / 2;
	ewub_frame(c, x, y, w, h, line);
	ewub_print(c, s, text_x, y + h / 2, size, ewub_text);
	if (!fill) return;

	struct fb_var_screeninfo *whole = c->v, filled = *whole;
	filled.xres = (uint32_t)(x + inset + fill);
	ewub_block(c, x + inset, y + inset, fill, h - 2 * inset, ewub_warning);
	c->v = &filled;
	ewub_print_bold(c, s, text_x, y + h / 2, size, ewub_bold_extra(c, size), ewub_on_bar);
	c->v = whole;
}

static void ewub_canvas_open(struct ewub_canvas *c, uint8_t *fb, struct fb_var_screeninfo *v,
                             struct fb_fix_screeninfo *f) {
	*c = (struct ewub_canvas){.fb = fb, .v = v, .f = f, .w = (int)v->xres, .h = (int)v->yres};
	if (!FT_Init_FreeType(&c->lib)) {
		c->have_ft = !FT_New_Face(c->lib, FONT_PATH, 0, &c->face);
		if (!c->have_ft) FT_Done_FreeType(c->lib);
	}
}

static void ewub_ground(struct ewub_canvas *c, int from, int to) {
	for (int y = from; y < to; y++) {
		uint8_t r, g, b;
		bg_rgb(y, c->h, &r, &g, &b);
		uint32_t pixel = make_pixel(c->v, r, g, b);
		for (int x = 0; x < c->w; x++) put_pixel(c->fb, c->v, c->f, x, y, pixel);
	}
}

static void ewub_canvas_close(struct ewub_canvas *c) {
	if (!c->have_ft) return;
	FT_Done_Face(c->face);
	FT_Done_FreeType(c->lib);
}

static void ewub_arrow(struct ewub_canvas *c, int x, int middle, int size, int up,
                       const int colour[3]) {
	int stem = clampi(size / 8, 1, 4), half = size * 3 / 10, high = size * 3 / 4;
	int top = middle - high / 2;
	ewub_block(c, x + half, top, stem, high, colour);
	for (int i = 0; i <= half; i++) {
		int y = up ? top + i : top + high - 1 - i;
		ewub_block(c, x + half - i, y, stem, 1, colour);
		ewub_block(c, x + half + i, y, stem, 1, colour);
	}
}

static int ewub_select_hint(struct ewub_canvas *c, int middle, int size, int max_width) {
	static const char *const text[] = {"Use the", "and",
	                                   "buttons to select which entry is highlighted."};
	int width[3], gap, arrow, total;
	for (;; size--) {
		gap = size / 2;
		arrow = size * 3 / 10 * 2 + clampi(size / 8, 1, 4);
		total = 4 * gap + 2 * arrow;
		for (int i = 0; i < 3; i++) total += width[i] = ewub_width(c, text[i], size);
		if (total <= max_width || size <= 10) break;
	}
	int x = (c->w - total) / 2;
	for (int i = 0; i < 3; i++) {
		ewub_print(c, text[i], x, middle, size, ewub_secondary);
		x += width[i] + gap;
		if (i == 2) break;
		ewub_arrow(c, x, middle, size, i == 0, ewub_secondary);
		x += arrow + gap;
	}
	return size;
}

static int ewub_frame_width(const struct ewub_canvas *c) {
	return clampi(c->h * 520 / 480, 0, c->w - 2 * EWUB_MARGIN);
}

static void ewub_draw_picker(uint8_t *fb, struct fb_var_screeninfo *v, struct fb_fix_screeninfo *f,
                             const struct ewub_picker *p) {
	struct ewub_canvas c;
	ewub_canvas_open(&c, fb, v, f);
	ewub_ground(&c, 0, c.h);

	int count = p->table->count;
	int size = c.h * 26 / 480, line = c.h * 2 / 480, pad = c.h * 8 / 480;
	int row = c.h * 47 / 480;
	int width = ewub_frame_width(&c);
	int height = EWUB_MAX * row + 2 * pad;
	int left = (c.w - width) / 2, top = c.h * 78 / 480;
	int name_x = left + c.h * 28 / 480;

	ewub_title(&c, "EWUB", c.h * 42 / 480, c.h * 24 / 480);
	ewub_frame(&c, left, top, width, height, line);
	for (int i = 0; i < count; i++) {
		int y = top + pad + i * row, selected = i == p->selected;
		if (selected) ewub_block(&c, left + pad, y, width - 2 * pad, row, ewub_bar);
		int name_size = ewub_fit(&c, p->table->p[i].name, size, width - 2 * (name_x - left));
		ewub_print(&c, p->table->p[i].name, name_x, y + row / 2, name_size,
		           selected ? ewub_on_bar : ewub_text);
	}
	int hint = ewub_select_hint(&c, c.h * 440 / 480, c.h * 15 / 480, c.w - 2 * EWUB_MARGIN);
	ewub_centre(&c, "Press A to boot the selected frontend.", c.h * 460 / 480, hint, ewub_secondary);
	ewub_canvas_close(&c);
}

struct ewub_rows {
	int from, to;
};

static struct ewub_rows ewub_draw_buttons(struct ewub_canvas *c, const struct ewub_setup *s) {
	int width = ewub_frame_width(c), left = (c->w - width) / 2;
	int half = (width - c->h * 12 / 480) / 2, high = c->h * 44 / 480, y = c->h * 412 / 480;
	ewub_ground(c, y, y + high);
	ewub_button(c, "B to Cancel", left, y, half, high, 0);
	ewub_button(c, "Hold A to Erase", left + width - half, y, half, high, s->steps);
	return (struct ewub_rows){y, y + high};
}

static struct ewub_rows ewub_draw_hold(uint8_t *fb, struct fb_var_screeninfo *v,
                                       struct fb_fix_screeninfo *f, const struct ewub_setup *s) {
	struct ewub_canvas c;
	ewub_canvas_open(&c, fb, v, f);
	struct ewub_rows rows = ewub_draw_buttons(&c, s);
	ewub_canvas_close(&c);
	return rows;
}

static void ewub_draw_setup(uint8_t *fb, struct fb_var_screeninfo *v, struct fb_fix_screeninfo *f,
                            const struct ewub_setup *s) {
	struct ewub_canvas c;
	char text[32];
	ewub_canvas_open(&c, fb, v, f);
	ewub_ground(&c, 0, c.h);

	int count = s->want->count;
	int size = c.h * 22 / 480, line = c.h * 2 / 480, pad = c.h * 8 / 480;
	int row = c.h * (count > 5 ? 30 : 40) / 480;
	int width = ewub_frame_width(&c);
	int left = (c.w - width) / 2, top = c.h * 78 / 480;
	int name_x = left + c.h * 24 / 480;

	ewub_centre(&c, "Partition TF2 for Frontends", c.h * 42 / 480, c.h * 24 / 480, ewub_text);
	ewub_frame(&c, left, top, width, count * row + 2 * pad, line);
	for (int i = 0; i < count; i++) {
		int middle = top + pad + i * row + row / 2;
		snprintf(text, sizeof text, "%llu GB",
		         (unsigned long long)((s->want->p[i].end - s->want->p[i].start + 1) /
		                              EWUB_GIB_SECTORS));
		int size_x = left + width - (name_x - left) - ewub_width(&c, text, size);
		ewub_print(&c, text, size_x, middle, size, ewub_secondary);
		int name_size = ewub_fit(&c, s->want->p[i].name, size, size_x - size - name_x);
		ewub_print(&c, s->want->p[i].name, name_x, middle, name_size, ewub_text);
	}

	int gap = c.h * 12 / 480, high = c.h * 44 / 480;
	int band_y = ewub_draw_buttons(&c, s).from - gap - high;
	ewub_block(&c, left, band_y, width, high, ewub_warning);
	ewub_bold(&c, "Partitioning will erase everything on this card", band_y + high / 2,
	          c.h * 23 / 480, width - 2 * gap, ewub_on_bar);
	ewub_canvas_close(&c);
}

#endif
