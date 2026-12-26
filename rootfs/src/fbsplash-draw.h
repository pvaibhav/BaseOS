// Low-level framebuffer pixel, shape, checkmark, and 5x7 fallback bitmap font
// drawing primitives.
#ifndef BASEOS_FBSPLASH_DRAW_H
#define BASEOS_FBSPLASH_DRAW_H

typedef struct {
	uint8_t rows[7];
} Glyph;

typedef struct {
	char c;
	Glyph g;
} GlyphMap;

// 5x7 bitmap font — fallback only (used when the TTF is unavailable).
static const GlyphMap glyphs[] = {
	{' ', {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}}},
	{'.', {{0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c}}},
	{'0', {{0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e}}},
	{'1', {{0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e}}},
	{'A', {{0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}}},
	{'B', {{0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e}}},
	{'C', {{0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e}}},
	{'D', {{0x1e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1e}}},
	{'E', {{0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}}},
	{'F', {{0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10}}},
	{'G', {{0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f}}},
	{'H', {{0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}}},
	{'I', {{0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}}},
	{'J', {{0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0c}}},
	{'K', {{0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}}},
	{'L', {{0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f}}},
	{'M', {{0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11}}},
	{'N', {{0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}}},
	{'O', {{0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}}},
	{'P', {{0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10}}},
	{'Q', {{0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d}}},
	{'R', {{0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11}}},
	{'S', {{0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e}}},
	{'T', {{0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}}},
	{'U', {{0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}}},
	{'V', {{0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04}}},
	{'W', {{0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0a}}},
	{'X', {{0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11}}},
	{'Y', {{0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04}}},
	{'Z', {{0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f}}},
};

static const Glyph *glyph_for(char c) {
	c = (char)toupper((unsigned char)c);
	for (size_t i = 0; i < sizeof(glyphs) / sizeof(glyphs[0]); i++) {
		if (glyphs[i].c == c)
			return &glyphs[i].g;
	}
	return &glyphs[0].g;
}

static uint32_t make_pixel(struct fb_var_screeninfo *v, uint8_t r, uint8_t g, uint8_t b) {
	uint32_t pixel = 0;
	pixel |= ((uint32_t)(r >> (8 - v->red.length))) << v->red.offset;
	pixel |= ((uint32_t)(g >> (8 - v->green.length))) << v->green.offset;
	pixel |= ((uint32_t)(b >> (8 - v->blue.length))) << v->blue.offset;
	return pixel;
}

static void put_pixel(uint8_t *fb, struct fb_var_screeninfo *v, struct fb_fix_screeninfo *f, int x, int y, uint32_t pixel) {
	if (x < 0 || y < 0 || x >= (int)v->xres || y >= (int)v->yres)
		return;
	uint8_t *dst = fb + y * f->line_length + x * (v->bits_per_pixel / 8);
	switch (v->bits_per_pixel) {
		case 16: *(uint16_t *)dst = (uint16_t)pixel; break;
		case 24: dst[0] = pixel & 0xff; dst[1] = (pixel >> 8) & 0xff; dst[2] = (pixel >> 16) & 0xff; break;
		case 32: *(uint32_t *)dst = pixel; break;
	}
}

// Copy one rectangle between two buffers that share the framebuffer's stride.
static void blit_rect(uint8_t *dst, const uint8_t *src, struct fb_var_screeninfo *v,
                      struct fb_fix_screeninfo *f, int x, int y, int w, int h) {
	int bytes = v->bits_per_pixel / 8;
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > (int)v->xres) w = (int)v->xres - x;
	if (y + h > (int)v->yres) h = (int)v->yres - y;
	for (int i = 0; i < h; i++) {
		size_t off = (size_t)(y + i) * f->line_length + (size_t)x * bytes;
		memcpy(dst + off, src + off, (size_t)w * bytes);
	}
}

static uint32_t get_pixel(uint8_t *fb, struct fb_var_screeninfo *v,
                          struct fb_fix_screeninfo *f, int x, int y) {
	uint8_t *src = fb + y * f->line_length + x * (v->bits_per_pixel / 8);
	switch (v->bits_per_pixel) {
		case 16: return *(uint16_t *)src;
		case 24: return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16);
		case 32: return *(uint32_t *)src;
		default: return 0;
	}
}

static uint8_t pixel_channel(uint32_t pixel, struct fb_bitfield field) {
	if (!field.length)
		return 0;
	uint32_t mask = (1u << field.length) - 1u;
	uint32_t value = (pixel >> field.offset) & mask;
	return (uint8_t)((value * 255u + mask / 2u) / mask);
}

static void blend_pixel(uint8_t *fb, struct fb_var_screeninfo *v,
                        struct fb_fix_screeninfo *f, int x, int y,
                        int r, int g, int b, int alpha) {
	if (x < 0 || y < 0 || x >= (int)v->xres || y >= (int)v->yres || alpha <= 0)
		return;
	uint32_t under = get_pixel(fb, v, f, x, y);
	int ur = pixel_channel(under, v->red);
	int ug = pixel_channel(under, v->green);
	int ub = pixel_channel(under, v->blue);
	r = (r * alpha + ur * (255 - alpha)) / 255;
	g = (g * alpha + ug * (255 - alpha)) / 255;
	b = (b * alpha + ub * (255 - alpha)) / 255;
	put_pixel(fb, v, f, x, y, make_pixel(v, r, g, b));
}

static int inside_round_rect(double px, double py, int x, int y, int w, int h, int radius) {
	double cx = px < x + radius ? x + radius :
	            px > x + w - radius ? x + w - radius : px;
	double cy = py < y + radius ? y + radius :
	            py > y + h - radius ? y + h - radius : py;
	double dx = px - cx, dy = py - cy;
	return dx * dx + dy * dy <= (double)radius * radius;
}

static void round_rect(uint8_t *fb, struct fb_var_screeninfo *v,
                       struct fb_fix_screeninfo *f, int x, int y, int w, int h,
                       int radius, const int colour[3], int opacity) {
	for (int py = y; py < y + h; py++) {
		for (int px = x; px < x + w; px++) {
			int covered = 0;
			for (int sy = 0; sy < 2; sy++)
				for (int sx = 0; sx < 2; sx++)
					covered += inside_round_rect(
						px + (sx + 0.5) / 2.0,
						py + (sy + 0.5) / 2.0,
						x, y, w, h, radius);
			if (covered)
				blend_pixel(fb, v, f, px, py, colour[0], colour[1], colour[2],
				            opacity * covered / 4);
		}
	}
}

// Subtle vertical ground gradient (top slightly lighter than bottom).
static void bg_rgb(int y, int yres, uint8_t *r, uint8_t *g, uint8_t *b) {
	double t = yres > 1 ? (double)y / (yres - 1) : 0.0;
	*r = (uint8_t)(0x0C + t * (0x09 - 0x0C));
	*g = (uint8_t)(0x0F + t * (0x0B - 0x0F));
	*b = (uint8_t)(0x12 + t * (0x0D - 0x12));
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static double segment_dist2(double px, double py, double ax, double ay, double bx, double by) {
	double dx = bx - ax, dy = by - ay;
	double denom = dx * dx + dy * dy;
	double t = denom > 0 ? ((px - ax) * dx + (py - ay) * dy) / denom : 0;
	if (t < 0) t = 0;
	if (t > 1) t = 1;
	double ex = px - (ax + t * dx), ey = py - (ay + t * dy);
	return ex * ex + ey * ey;
}

// The bundled Lexend font does not contain U+2713. Draw that one status glyph
// ourselves so the frontend-ready state remains crisp and font-independent.
static void draw_check(uint8_t *fb, struct fb_var_screeninfo *v, struct fb_fix_screeninfo *f,
                       const int colour[3]) {
	int H = (int)v->yres, W = (int)v->xres;
	int size = clampi((int)(H * 0.065), 24, 80);
	double cx = W * 0.5, cy = H * 0.625;
	double ax = cx - size * 0.55, ay = cy - size * 0.02;
	double bx = cx - size * 0.13, by = cy + size * 0.38;
	double dx = cx + size * 0.62, dy = cy - size * 0.40;
	double radius = clampi((int)(size * 0.105), 3, 10);
	int minx = (int)(cx - size * 0.72), maxx = (int)(cx + size * 0.78);
	int miny = (int)(cy - size * 0.58), maxy = (int)(cy + size * 0.56);
	double r2 = radius * radius;

	// 3x3 supersampling keeps the diagonals smooth without another dependency.
	for (int y = miny; y <= maxy; y++) {
		for (int x = minx; x <= maxx; x++) {
			int covered = 0;
			for (int sy = 0; sy < 3; sy++) {
				for (int sx = 0; sx < 3; sx++) {
					double px = x + (sx + 0.5) / 3.0;
					double py = y + (sy + 0.5) / 3.0;
					if (segment_dist2(px, py, ax, ay, bx, by) <= r2 ||
					    segment_dist2(px, py, bx, by, dx, dy) <= r2)
						covered++;
				}
			}
			if (!covered)
				continue;
			int alpha = covered * 255 / 9;
			uint8_t br, bg, bb;
			bg_rgb(y, H, &br, &bg, &bb);
			int r = (colour[0] * alpha + br * (255 - alpha)) / 255;
			int g = (colour[1] * alpha + bg * (255 - alpha)) / 255;
			int b = (colour[2] * alpha + bb * (255 - alpha)) / 255;
			put_pixel(fb, v, f, x, y, make_pixel(v, r, g, b));
		}
	}
}

// --- bitmap fallback -------------------------------------------------------

static void bmp_glyph(uint8_t *fb, struct fb_var_screeninfo *v, struct fb_fix_screeninfo *f,
                      int x, int y, const Glyph *g, int scale, uint32_t pixel) {
	for (int row = 0; row < 7; row++)
		for (int col = 0; col < 5; col++)
			if (g->rows[row] & (1 << (4 - col)))
				for (int sy = 0; sy < scale; sy++)
					for (int sx = 0; sx < scale; sx++)
						put_pixel(fb, v, f, x + col * scale + sx, y + row * scale + sy, pixel);
}

static void bmp_text(uint8_t *fb, struct fb_var_screeninfo *v, struct fb_fix_screeninfo *f,
                     int x, int y, const char *text, int scale, uint32_t pixel) {
	for (const char *p = text; *p; p++, x += 6 * scale)
		bmp_glyph(fb, v, f, x, y, glyph_for(*p), scale, pixel);
}

#endif /* BASEOS_FBSPLASH_DRAW_H */
