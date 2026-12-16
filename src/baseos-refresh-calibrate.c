/* Interactive visual binary-search refresh-rate calibrator for BaseOS H700.
 *
 * Drives /sys/kernel/baseos_panel/ across 10.00..150.00 Hz down to 0.01 Hz
 * resolution with the kernel dead-man auto-revert timer armed on every step.
 *
 * Isolation guarantees:
 *  - Exclusive EVIOCGRAB on every /dev/input/event* (zero leaked presses).
 *  - Pauses running frontends (SIGSTOP -> SIGCONT on exit).
 *  - Snapshots the entire /dev/fb0 virtual framebuffer (all pages) plus the
 *    active disp2 crop offset and restores them verbatim before resuming the
 *    frontend, eliminating post-calibration SDL/Mali swapchain flicker.
 *  - Restores the exact pre-calibration refresh rate and allow_unsafe state.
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
#define H700_BTN_SELECT  310
#define H700_BTN_START   311
#define H700_BTN_MENU    312
#define H700_BTN_MENU2   316
#define H700_BTN_MENU3   354

#define MAX_TRIALS      128
#define MAX_INPUT_FDS   16
#define MAX_PAUSED_PIDS 32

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
	char verdict[24]; /* clean, glitch, timeout, rejected, aborted, skipped */
};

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

static const char *g_sysfs = "/sys/kernel/baseos_panel";
static volatile sig_atomic_t g_abort = 0;
static int g_armed = 0;
static int g_pre_is_custom = 0;
static unsigned g_pre_refresh_mhz = 0;
static unsigned g_pre_allow_unsafe = 0;
static struct termios g_orig_termios;
static int g_have_termios = 0;
static int g_in_fds[MAX_INPUT_FDS];
static int g_nfds = 0;
static pid_t g_paused_pids[MAX_PAUSED_PIDS];
static int g_npaused = 0;
static struct fb_ctx *g_active_fb = NULL;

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

/* Read the active disp2 layer crop Y offset so we restore the exact scanout
 * page even when Mali/SDL flipped the display without updating fb0's pan. */
static int read_disp_crop_y(unsigned *crop_y_out)
{
	char buf[4096];
	if (read_file_text("/sys/class/disp/disp/attr/sys", buf, sizeof(buf)) < 0)
		return -1;
	const char *p = strstr(buf, "crop[");
	if (!p)
		return -1;
	int cx = 0, cy = 0;
	if (sscanf(p, "crop[%d,%d", &cx, &cy) == 2 && cy >= 0) {
		*crop_y_out = (unsigned)cy;
		return 0;
	}
	return -1;
}

/* ---------- Frontend pause/resume + exclusive input grab ---------- */

static int is_frontend_process(const char *comm, const char *cmdline)
{
	static const char *const NAMES[] = {
		"slot", "nextui.elf", "minarch.elf", "keymon.elf",
		"MainUI", "frontend", "show2.elf", "retroarch", NULL
	};
	for (int i = 0; NAMES[i]; i++) {
		if (strcmp(comm, NAMES[i]) == 0)
			return 1;
	}
	if (cmdline && (strstr(cmdline, "/System/slot") ||
			strstr(cmdline, "/System/frontend") ||
			strstr(cmdline, "/MinUI.pak/") ||
			strstr(cmdline, "/spruce/"))) {
		return 1;
	}
	return 0;
}

static void pause_frontends(void)
{
	DIR *d = opendir("/proc");
	if (!d)
		return;
	pid_t self = getpid();
	pid_t ppid = getppid();
	struct dirent *de;
	while ((de = readdir(d)) != NULL && g_npaused < MAX_PAUSED_PIDS) {
		if (!isdigit((unsigned char)de->d_name[0]))
			continue;
		pid_t pid = (pid_t)atoi(de->d_name);
		if (pid <= 1 || pid == self || pid == ppid)
			continue;
		char path[128], comm[64], cmdline[256];
		snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
		if (read_file_text(path, comm, sizeof(comm)) < 0)
			continue;
		snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
		cmdline[0] = '\0';
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
			close(fd);
			if (n > 0) {
				for (ssize_t i = 0; i < n; i++)
					if (cmdline[i] == '\0') cmdline[i] = ' ';
				cmdline[n] = '\0';
			}
		}
		if (!is_frontend_process(comm, cmdline))
			continue;
		if (kill(pid, SIGSTOP) == 0)
			g_paused_pids[g_npaused++] = pid;
	}
	closedir(d);
	if (g_npaused > 0)
		usleep(100000); /* let any in-flight GPU/disp2 frame commit finish */
}

static void resume_frontends(void)
{
	for (int i = 0; i < g_npaused; i++)
		(void)kill(g_paused_pids[i], SIGCONT);
	g_npaused = 0;
}

static void close_input_fds(void)
{
	for (int i = 0; i < g_nfds; i++) {
		(void)ioctl(g_in_fds[i], EVIOCGRAB, (void *)0);
		close(g_in_fds[i]);
	}
	g_nfds = 0;
}

static void fb_close_ctx(struct fb_ctx *fb);

static void restore_safety(void)
{
	/* 1. Restore framebuffer contents & scanout offset BEFORE resuming frontend. */
	if (g_active_fb) {
		fb_close_ctx(g_active_fb);
		g_active_fb = NULL;
	}

	/* 2. Restore exact pre-calibration refresh rate and allow_unsafe state. */
	if (g_armed) {
		(void)write_sysfs_uint("revert_ms", 0);
		if (g_pre_is_custom && g_pre_refresh_mhz >= 10000 && g_pre_refresh_mhz <= 150000) {
			(void)write_sysfs_uint("allow_unsafe", 1);
			if (write_sysfs_uint("refresh_mhz", g_pre_refresh_mhz) < 0)
				(void)write_sysfs_uint("reset", 1);
			(void)write_sysfs_uint("allow_unsafe", g_pre_allow_unsafe);
		} else {
			(void)write_sysfs_uint("allow_unsafe", g_pre_allow_unsafe);
			(void)write_sysfs_uint("reset", 1);
		}
		g_armed = 0;
	}

	/* 3. Release exclusive input grab, then resume paused frontends. */
	close_input_fds();
	resume_frontends();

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

/* ---------- Double-buffered RAM-backed framebuffer with full backup ---------- */

static int fb_open_ctx(struct fb_ctx *fb, int rot_ccw)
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
	unsigned disp_cy = 0;
	if (read_disp_crop_y(&disp_cy) == 0 && disp_cy + fb->phys_h <= fb->vinfo.yres_virtual)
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
static void fb_render_intro(struct fb_ctx *fb, const struct panel_info *stock,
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
		 stock->stock_mhz / 1000, (stock->stock_mhz % 1000) / 10,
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
			    const struct panel_info *pi,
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
		 pi->pclk_khz / 1000, (pi->pclk_khz % 1000) / 100, measured_hz);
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

/* ---------- Input handling (exclusive EVIOCGRAB + stdin) ---------- */

static void open_and_grab_inputs(void)
{
	DIR *d = opendir("/dev/input");
	if (!d)
		return;
	struct dirent *de;
	while ((de = readdir(d)) != NULL && g_nfds < MAX_INPUT_FDS) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;
		char path[280];
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) {
			(void)ioctl(fd, EVIOCGRAB, (void *)1);
			g_in_fds[g_nfds++] = fd;
		}
	}
	closedir(d);
}

static void drain_inputs(int use_stdin)
{
	struct input_event ev;
	for (int i = 0; i < g_nfds; i++) {
		while (read(g_in_fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
			;
	}
	if (use_stdin) {
		char c;
		struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
		while (poll(&pfd, 1, 0) > 0 && read(STDIN_FILENO, &c, 1) == 1)
			;
	}
}

/* Returns: 'A' (clean/start), 'B' (broken), 'S' (finish phase/save), 'Q' (abort), 0 (none). */
static int poll_decision(int use_stdin, int timeout_ms)
{
	struct pollfd pfds[MAX_INPUT_FDS + 1];
	int n = 0;
	for (int i = 0; i < g_nfds; i++) {
		pfds[n].fd = g_in_fds[i];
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

	for (int i = 0; i < g_nfds; i++) {
		if (!(pfds[i].revents & POLLIN))
			continue;
		struct input_event ev;
		while (read(g_in_fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
			if (ev.type != EV_KEY || ev.value != 1)
				continue;
			if (ev.code == H700_BTN_A)
				return 'A';
			if (ev.code == H700_BTN_B)
				return 'B';
			if (ev.code == H700_BTN_START)
				return 'S';
			if (ev.code == H700_BTN_MENU || ev.code == H700_BTN_MENU2 ||
			    ev.code == H700_BTN_MENU3 || ev.code == H700_BTN_SELECT ||
			    ev.code == KEY_ESC)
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
			if (c == 's')
				return 'S';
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

/* Returns: 1=clean, 0=broken/timeout, -1=finish phase ('S'), -2=abort ('Q'). */
static int run_trial(struct fb_ctx *fb, int use_stdin,
		     const char *phase, int step, unsigned target_mhz,
		     unsigned span_mhz, unsigned timeout_ms, struct trial_record *rec)
{
	memset(rec, 0, sizeof(*rec));
	snprintf(rec->phase, sizeof(rec->phase), "%s", phase);
	rec->target_mhz = target_mhz;

	if (write_sysfs_uint("revert_ms", timeout_ms) < 0) {
		snprintf(rec->verdict, sizeof(rec->verdict), "rejected");
		return 0;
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

	printf("[%s step %d] Testing %u.%02u Hz (PCLK %u.%02u MHz, N=%u div=%u VT=%u) -> [A/y]=clean [B/n]=broken [START/s]=done [MENU/q]=abort (%us auto-revert)\n",
	       phase, step, target_mhz / 1000, (target_mhz % 1000) / 10,
	       pi.pclk_khz / 1000, (pi.pclk_khz % 1000) / 10,
	       pi.pll_n, pi.dclk_div, pi.vt, timeout_ms / 1000);
	fflush(stdout);

	drain_inputs(use_stdin);

	long irq0 = 0, irq1 = 0;
	int err0 = 0, skip0 = 0, err1 = 0, skip1 = 0;
	read_disp_counters(&irq0, &err0, &skip0);
	double t0 = now_sec();
	double deadline = t0 + (double)timeout_ms / 1000.0;
	int decision = 0;

	while (!g_abort && now_sec() < deadline) {
		double t_now = now_sec();
		read_disp_counters(&irq1, &err1, &skip1);
		double dt = t_now - t0;
		double hz = (dt > 0.25 && irq1 >= irq0) ? (double)(irq1 - irq0) / dt : 0.0;
		double frac = (deadline - t_now) / ((double)timeout_ms / 1000.0);

		fb_render_trial(fb, phase, step, target_mhz, span_mhz, &pi, hz, frac, dt);

		decision = poll_decision(use_stdin, 16);
		if (decision != 0)
			break;
	}

	double t_end = now_sec();
	read_disp_counters(&irq1, &err1, &skip1);
	if (t_end > t0 + 0.1 && irq1 >= irq0)
		rec->measured_irq_hz = (double)(irq1 - irq0) / (t_end - t0);
	rec->d_err = err1 - err0;
	rec->d_skip = skip1 - skip0;

	/* Restore stock between trials so every trial starts from clean lock. */
	(void)write_sysfs_uint("revert_ms", 0);
	(void)write_sysfs_uint("reset", 1);

	if (g_abort || decision == 'Q') {
		g_abort = 1;
		snprintf(rec->verdict, sizeof(rec->verdict), "aborted");
		return -2;
	}
	if (decision == 'S') {
		snprintf(rec->verdict, sizeof(rec->verdict), "skipped");
		printf("  -> PHASE FINISHED BY USER\n");
		return -1;
	}
	if (decision == 'A') {
		snprintf(rec->verdict, sizeof(rec->verdict), "clean");
		printf("  -> CLEAN (measured %.2f Hz, d_err=%d d_skip=%d)\n",
		       rec->measured_irq_hz, rec->d_err, rec->d_skip);
		return 1;
	}
	if (decision == 'B') {
		snprintf(rec->verdict, sizeof(rec->verdict), "glitch");
		printf("  -> BROKEN (measured %.2f Hz, d_err=%d d_skip=%d)\n",
		       rec->measured_irq_hz, rec->d_err, rec->d_skip);
		return 0;
	}
	snprintf(rec->verdict, sizeof(rec->verdict), "timeout");
	printf("  -> TIMEOUT / AUTO-REVERTED (measured %.2f Hz, d_err=%d d_skip=%d)\n",
	       rec->measured_irq_hz, rec->d_err, rec->d_skip);
	return 0;
}

static int save_reports(const char *out_dir, const struct panel_info *stock,
			unsigned lower_clean, unsigned lower_fail,
			unsigned upper_clean, unsigned upper_fail,
			const struct trial_record *trials, int ntrials,
			char *saved_json, size_t saved_json_len)
{
	int json_ok = 0, txt_ok = 0;
	char version[64], build[64], target[64], device[64], model[64], rot[16];
	char dt_model[128];

	read_baseos_release_key("BASEOS_VERSION", version, sizeof(version), "unknown");
	read_baseos_release_key("BASEOS_BUILD", build, sizeof(build), "unknown");
	read_baseos_release_key("BASEOS_TARGET", target, sizeof(target), "unknown");
	read_baseos_release_key("BASEOS_DEVICE", device, sizeof(device), "unknown");
	read_baseos_release_key("BASEOS_MODEL", model, sizeof(model), "unknown");
	read_baseos_release_key("BASEOS_PANEL_ROTATION_CCW", rot, sizeof(rot), "0");
	if (read_file_text("/proc/device-tree/model", dt_model, sizeof(dt_model)) < 0)
		snprintf(dt_model, sizeof(dt_model), "unknown");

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
		int jerr = ferror(jf);
		if (fclose(jf) == 0 && !jerr) {
			json_ok = 1;
			snprintf(saved_json, saved_json_len, "%s", json_path);
		}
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
		fprintf(tf, "Lower clean: %u.%02u Hz (highest fail below: %u.%02u Hz)\n",
			lower_clean / 1000, (lower_clean % 1000) / 10,
			lower_fail / 1000, (lower_fail % 1000) / 10);
		fprintf(tf, "Upper clean: %u.%02u Hz (lowest fail above:  %u.%02u Hz)\n",
			upper_clean / 1000, (upper_clean % 1000) / 10,
			upper_fail / 1000, (upper_fail % 1000) / 10);
		fprintf(tf, "\nTrials:\n");
		for (int i = 0; i < ntrials; i++) {
			const struct trial_record *r = &trials[i];
			fprintf(tf, "  %-6s %3u.%02u Hz -> %-8s (irq=%6.2f Hz, pclk=%u.%02u MHz, N=%u div=%u vt=%u err=%d skip=%d)\n",
				r->phase, r->target_mhz / 1000, (r->target_mhz % 1000) / 10, r->verdict,
				r->measured_irq_hz, r->pclk_khz / 1000, (r->pclk_khz % 1000) / 10,
				r->pll_n, r->dclk_div, r->vt, r->d_err, r->d_skip);
		}
		int terr = ferror(tf);
		if (fclose(tf) == 0 && !terr)
			txt_ok = 1;
	}
	sync();
	return (json_ok && txt_ok) ? 0 : -1;
}

static void usage(void)
{
	fprintf(stderr,
		"usage: baseos-refresh-calibrate [options]\n"
		"  --lower-min <hz>   Lower search floor in Hz (default 10)\n"
		"  --upper-max <hz>   Upper search ceiling in Hz (default 150)\n"
		"  --step <hz>        Binary-search stopping precision in Hz (default 0.01)\n"
		"  --timeout <sec>    Dead-man auto-revert timeout per step in seconds (default 7)\n"
		"  --upper-only       Search upper limit only\n"
		"  --lower-only       Search lower limit only\n"
		"  --out-dir <dir>    Directory to save JSON/TXT report (default /mnt/sdcard)\n"
		"  --no-fb            Do not draw to /dev/fb0 (terminal-only mode)\n");
	exit(2);
}

int main(int argc, char **argv)
{
	unsigned lower_min_mhz = 10000;
	unsigned upper_max_mhz = 150000;
	unsigned step_mhz = 10; /* 0.01 Hz */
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

	if (lower_min_mhz < 10000) lower_min_mhz = 10000;
	if (upper_max_mhz > 150000) upper_max_mhz = 150000;
	if (step_mhz < 10) step_mhz = 10;
	if (timeout_ms < 2000) timeout_ms = 2000;
	if (timeout_ms > 30000) timeout_ms = 30000;

	/* Snapshot pre-calibration state so we restore exact rate on exit. */
	struct panel_info pre;
	if (read_panel_info(&pre) < 0 || !pre.stock_mhz) {
		fprintf(stderr, "baseos-refresh-calibrate: %s unavailable\n", g_sysfs);
		return 1;
	}
	if (!pre.active) {
		fprintf(stderr, "baseos-refresh-calibrate: internal LCD is not active (HDMI or blanked)\n");
		return 1;
	}
	/* Do not lock in an unconfirmed unsafe rate that had an active revert timer. */
	if (pre.revert_ms != 0) {
		g_pre_is_custom = 0;
		g_pre_refresh_mhz = pre.stock_mhz;
		g_pre_allow_unsafe = 0;
	} else {
		g_pre_is_custom = (strcmp(pre.state, "custom") == 0);
		g_pre_refresh_mhz = pre.refresh_mhz;
		g_pre_allow_unsafe = pre.allow_unsafe;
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
	signal(SIGHUP, on_signal);
	/* Ignore SIGPIPE so a dropped SSH/ADB stdout pipe never kills us mid-SIGSTOP. */
	signal(SIGPIPE, SIG_IGN);

	int use_stdin = isatty(STDIN_FILENO);
	if (!use_fb && !use_stdin) {
		fprintf(stderr, "baseos-refresh-calibrate: --no-fb requires an interactive terminal\n");
		return 1;
	}
	if (use_stdin && tcgetattr(STDIN_FILENO, &g_orig_termios) == 0) {
		struct termios raw = g_orig_termios;
		raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
		raw.c_cc[VMIN] = 0;
		raw.c_cc[VTIME] = 0;
		if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
			g_have_termios = 1;
	}

	/* Grab all input devices exclusively and pause frontends BEFORE touching fb0. */
	open_and_grab_inputs();
	if (use_fb)
		pause_frontends();

	char rot_str[16];
	read_baseos_release_key("BASEOS_PANEL_ROTATION_CCW", rot_str, sizeof(rot_str), "0");
	struct fb_ctx fb;
	memset(&fb, 0, sizeof(fb));
	fb.fd = -1;
	if (use_fb && fb_open_ctx(&fb, atoi(rot_str)) == 0)
		g_active_fb = &fb;

	if (!fb.backbuf && !use_stdin) {
		fprintf(stderr, "baseos-refresh-calibrate: cannot open /dev/fb0 and stdin is not a tty\n");
		restore_safety();
		return 1;
	}

	/* Arm restoration and switch to stock for the intro screen. */
	g_armed = 1;
	(void)write_sysfs_uint("reset", 1);
	struct panel_info stock;
	read_panel_info(&stock);

	if (fb.backbuf) {
		fb_render_intro(&fb, &stock, lower_min_mhz, upper_max_mhz);
		printf("Panel calibrator ready (stock %u.%02u Hz, range %u-%u Hz, step 0.%02u Hz).\n"
		       "Press [A] on device or [y/Enter] here to start, [MENU/q] to exit.\n",
		       stock.stock_mhz / 1000, (stock.stock_mhz % 1000) / 10,
		       lower_min_mhz / 1000, upper_max_mhz / 1000, step_mhz / 10);
		fflush(stdout);
		drain_inputs(use_stdin);
		while (!g_abort) {
			int d = poll_decision(use_stdin, 50);
			if (d == 'A')
				break;
			if (d == 'Q') {
				g_abort = 1;
				break;
			}
		}
	}

	if (!g_abort && write_sysfs_uint("allow_unsafe", 1) < 0) {
		fprintf(stderr, "baseos-refresh-calibrate: cannot unlock allow_unsafe\n");
		restore_safety();
		return 1;
	}

	struct trial_record trials[MAX_TRIALS];
	int ntrials = 0;
	unsigned upper_clean = stock.stock_mhz, upper_fail = 0;
	unsigned lower_clean = stock.stock_mhz, lower_fail = 0;

	/* Phase 1: Binary search upper limit [stock .. upper_max]. */
	if (!g_abort && do_upper && upper_max_mhz > stock.stock_mhz + step_mhz) {
		unsigned lo = stock.stock_mhz;
		unsigned hi = upper_max_mhz;
		int step = 1;

		while (!g_abort && (hi - lo) > step_mhz && ntrials < MAX_TRIALS) {
			unsigned mid = round_to_step((lo + hi) / 2U, step_mhz);
			if (mid <= lo || mid >= hi)
				break;
			int res = run_trial(&fb, use_stdin, "UPPER", step++,
					    mid, hi - lo, timeout_ms, &trials[ntrials]);
			ntrials++;
			if (res == -2 || res == -1)
				break;
			if (res == 1) {
				lo = mid;
				upper_clean = mid;
			} else {
				hi = mid;
				upper_fail = mid;
			}
			usleep(350000);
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
			int res = run_trial(&fb, use_stdin, "LOWER", step++,
					    mid, hi - lo, timeout_ms, &trials[ntrials]);
			ntrials++;
			if (res == -2 || res == -1)
				break;
			if (res == 1) {
				hi = mid;
				lower_clean = mid;
			} else {
				lo = mid;
				lower_fail = mid;
			}
			usleep(350000);
		}
	}

	char saved_json[256] = "";
	if (ntrials > 0 && !g_abort) {
		int save_rc = save_reports(out_dir, &stock, lower_clean, lower_fail,
					   upper_clean, upper_fail, trials, ntrials,
					   saved_json, sizeof(saved_json));
		printf("\n=== Calibration Complete ===\n");
		printf("Stock:       %u.%02u Hz\n", stock.stock_mhz / 1000, (stock.stock_mhz % 1000) / 10);
		printf("Lower clean: %u.%02u Hz (fail: %u.%02u Hz)\n",
		       lower_clean / 1000, (lower_clean % 1000) / 10,
		       lower_fail / 1000, (lower_fail % 1000) / 10);
		printf("Upper clean: %u.%02u Hz (fail: %u.%02u Hz)\n",
		       upper_clean / 1000, (upper_clean % 1000) / 10,
		       upper_fail / 1000, (upper_fail % 1000) / 10);
		if (save_rc == 0 && saved_json[0])
			printf("Saved:       %s\n", saved_json);
		else
			fprintf(stderr, "baseos-refresh-calibrate: failed to save report under %s\n", out_dir);

		if (fb.backbuf) {
			char s1[64], s2[64], s3[64], s4[64];
			snprintf(s1, sizeof(s1), "CLEAN: %u.%02u - %u.%02u HZ",
				 lower_clean / 1000, (lower_clean % 1000) / 10,
				 upper_clean / 1000, (upper_clean % 1000) / 10);
			snprintf(s2, sizeof(s2), "STOCK: %u.%02u HZ (%d STEPS)",
				 stock.stock_mhz / 1000, (stock.stock_mhz % 1000) / 10, ntrials);
			if (save_rc == 0 && saved_json[0]) {
				const char *base = strrchr(saved_json, '/');
				base = base ? base + 1 : saved_json;
				snprintf(s3, sizeof(s3), "SAVED IN %.34s:", out_dir);
				snprintf(s4, sizeof(s4), "%.44s", base);
			} else {
				snprintf(s3, sizeof(s3), "SAVE FAILED IN %.28s", out_dir);
				snprintf(s4, sizeof(s4), "CHECK CARD SPACE / PERMS");
			}
			fb_render_summary(&fb, s1, s2, s3, s4);
			drain_inputs(use_stdin);
			double wait_end = now_sec() + 8.0;
			while (now_sec() < wait_end) {
				if (poll_decision(use_stdin, 100) != 0)
					break;
			}
		}
	}

	restore_safety();
	return g_abort ? 130 : 0;
}
