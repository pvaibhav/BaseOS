#ifndef BASEOS_FB_TEXT_H
#define BASEOS_FB_TEXT_H

#include <ctype.h>
#include <linux/fb.h>
#include <stdint.h>
#include <string.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include "fbsplash-draw.h"

#define FONT_PATH "/usr/share/baseos/boot.ttf"

static int ft_measure(FT_Face face, const char *s, int tracking) {
	int w = 0;
	for (; *s; s++) {
		if (FT_Load_Char(face, (unsigned char)*s, FT_LOAD_DEFAULT))
			continue;
		w += face->glyph->advance.x >> 6;
		if (s[1])
			w += tracking;
	}
	return w;
}

static void ft_draw_overlay(uint8_t *fb, struct fb_var_screeninfo *v,
                            struct fb_fix_screeninfo *f, FT_Face face,
                            const char *s, int x, int baseline, int tracking,
                            const int colour[3]) {
	int pen = x;
	for (; *s; s++) {
		if (FT_Load_Char(face, (unsigned char)*s, FT_LOAD_RENDER))
			continue;
		FT_Bitmap *bm = &face->glyph->bitmap;
		int gx = pen + face->glyph->bitmap_left;
		int gy = baseline - face->glyph->bitmap_top;
		for (unsigned row = 0; row < bm->rows; row++) {
			for (unsigned col = 0; col < bm->width; col++) {
				unsigned alpha = bm->buffer[row * bm->pitch + col];
				if (alpha)
					blend_pixel(fb, v, f, gx + (int)col, gy + (int)row,
					            colour[0], colour[1], colour[2], alpha);
			}
		}
		pen += face->glyph->advance.x >> 6;
		if (s[1])
			pen += tracking;
	}
}

#endif
