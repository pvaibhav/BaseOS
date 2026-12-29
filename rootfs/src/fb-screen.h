#ifndef BASEOS_FB_SCREEN_H
#define BASEOS_FB_SCREEN_H

#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

static int rotation_swaps_axes(int rot) { return rot == 90 || rot == 270; }

static int normalise_rotation(int rot) {
	rot %= 360;
	if (rot < 0)
		rot += 360;
	return rot == 90 || rot == 180 || rot == 270 ? rot : 0;
}

static void logical_geometry(const struct fb_var_screeninfo *pv,
                             const struct fb_fix_screeninfo *pf, int rot,
                             struct fb_var_screeninfo *lv,
                             struct fb_fix_screeninfo *lf) {
	*lv = *pv;
	*lf = *pf;
	if (rotation_swaps_axes(rot)) {
		lv->xres = pv->yres;
		lv->yres = pv->xres;
	}
	lv->xres_virtual = lv->xres;
	lv->yres_virtual = lv->yres;
	lf->line_length = lv->xres * (pv->bits_per_pixel / 8);
	lf->smem_len = lf->line_length * lv->yres;
}

static void rotate_point(int rot, int lw, int lh, int lx, int ly, int *px, int *py) {
	switch (rot) {
		case 90:  *px = ly;              *py = lw - 1 - lx; break;
		case 180: *px = lw - 1 - lx;     *py = lh - 1 - ly; break;
		case 270: *px = lh - 1 - ly;     *py = lx;          break;
		default:  *px = lx;              *py = ly;          break;
	}
}

static void rotate_blit_rows(uint8_t *fb, const struct fb_var_screeninfo *pv,
                             const struct fb_fix_screeninfo *pf, uint8_t *lbuf,
                             const struct fb_var_screeninfo *lv,
                             const struct fb_fix_screeninfo *lf, int rot, int to_fb, int from,
                             int to) {
	size_t bytes = pv->bits_per_pixel / 8;
	int lw = (int)lv->xres, lh = (int)lv->yres;
	for (int ly = from; ly < to; ly++) {
		uint8_t *lrow = lbuf + (size_t)ly * lf->line_length;
		for (int lx = 0; lx < lw; lx++) {
			int px, py;
			rotate_point(rot, lw, lh, lx, ly, &px, &py);
			if (px < 0 || py < 0 || px >= (int)pv->xres || py >= (int)pv->yres)
				continue;
			uint8_t *p = fb + (size_t)py * pf->line_length + (size_t)px * bytes;
			uint8_t *l = lrow + (size_t)lx * bytes;
			if (to_fb)
				memcpy(p, l, bytes);
			else
				memcpy(l, p, bytes);
		}
	}
}

static void rotate_blit(uint8_t *fb, const struct fb_var_screeninfo *pv,
                        const struct fb_fix_screeninfo *pf, uint8_t *lbuf,
                        const struct fb_var_screeninfo *lv,
                        const struct fb_fix_screeninfo *lf, int rot, int to_fb) {
	rotate_blit_rows(fb, pv, pf, lbuf, lv, lf, rot, to_fb, 0, (int)lv->yres);
}

static int panel_rotation(void) {
	static const char key[] = "BASEOS_PANEL_ROTATION_CCW=";
	FILE *fp = fopen("/etc/baseos-release", "r");
	if (!fp)
		return 0;
	char line[160];
	int rot = 0;
	while (fgets(line, sizeof(line), fp)) {
		if (strncmp(line, key, sizeof(key) - 1) == 0) {
			rot = atoi(line + sizeof(key) - 1);
			break;
		}
	}
	fclose(fp);
	return normalise_rotation(rot);
}

static int fb_scanout(int fd, struct fb_var_screeninfo *v, void (*failed)(const char *step)) {
	struct fb_var_screeninfo shown;
	if (ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK) < 0 && failed)
		failed("unblank");
	v->xoffset = 0;
	v->yoffset = 0;
	if (ioctl(fd, FBIOPAN_DISPLAY, v) < 0) {
		if (failed)
			failed("pan");
		v->activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		if (ioctl(fd, FBIOPUT_VSCREENINFO, v) < 0 && failed)
			failed("reset");
	}
	if (ioctl(fd, FBIOGET_VSCREENINFO, &shown) < 0)
		return -1;
	return shown.xoffset || shown.yoffset ? -1 : 0;
}

#endif
