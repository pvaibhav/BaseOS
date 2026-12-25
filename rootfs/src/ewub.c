#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ewub/config.h"
#include "ewub/input.h"
#include "ewub/screens.h"
#include "ewub/state.h"
#include "ewub/table.h"
#include "fb-screen.h"

#ifdef EWUB_RENDER_TEST
static void example_table(struct ewub_table *t, int count) {
	static const char *names[EWUB_MAX] = {"NextUI-Main", "WWMMWWMM_02", "spruceOS-v4", "Slot-Stable",
	                                      "Frontend-56", "my_testing7", "Games-Kid89"};
	memset(t, 0, sizeof *t);
	t->marked = 1;
	t->count = count;
	t->sectors = 249737216;
	for (int i = 0; i < count; i++) {
		snprintf(t->p[i].name, sizeof t->p[i].name, "%s", names[i]);
		t->p[i].start = i ? t->p[i - 1].end + 1 : EWUB_ALIGN;
		t->p[i].end = t->p[i].start + (i ? 8 : 64) * EWUB_GIB_SECTORS - 1;
	}
}

static int write_ppm(const char *path, const uint8_t *fb, const struct fb_var_screeninfo *v) {
	FILE *out = fopen(path, "wb");
	if (!out) return -1;
	fprintf(out, "P6\n%u %u\n255\n", v->xres, v->yres);
	for (size_t i = 0; i < (size_t)v->xres * v->yres; i++) {
		const uint8_t *pixel = fb + i * 4;
		uint8_t rgb[3] = {pixel[2], pixel[1], pixel[0]};
		fwrite(rgb, 1, sizeof rgb, out);
	}
	return fclose(out);
}

int main(int argc, char **argv) {
	if (argc != 7 && argc != 8) {
		fprintf(stderr, "usage: ewubtest <picker|setup> <out.ppm> <W> <H> <rot> <count> "
		                "[selected|percent]\n");
		return 2;
	}
	int rot = normalise_rotation(atoi(argv[5]));
	int count = clampi(atoi(argv[6]), 1, EWUB_MAX);
	struct fb_var_screeninfo v = {.bits_per_pixel = 32,
	                              .red = {.offset = 16, .length = 8},
	                              .green = {.offset = 8, .length = 8},
	                              .blue = {.offset = 0, .length = 8}};
	v.xres = (uint32_t)clampi(atoi(argv[3]), 64, 4096);
	v.yres = (uint32_t)clampi(atoi(argv[4]), 64, 4096);
	struct fb_fix_screeninfo f = {.line_length = v.xres * 4, .smem_len = v.xres * v.yres * 4};
	struct fb_var_screeninfo lv;
	struct fb_fix_screeninfo lf;
	logical_geometry(&v, &f, rot, &lv, &lf);

	uint8_t *fb = calloc(1, f.smem_len), *canvas = calloc(1, lf.smem_len);
	if (!fb || !canvas) return 1;

	struct ewub_table table;
	int same = 0;
	example_table(&table, count);
	if (!strcmp(argv[1], "picker")) {
		struct ewub_picker picker = {
			.table = &table,
			.selected = argc > 7 ? clampi(atoi(argv[7]), 0, count - 1) : count / 2};
		ewub_draw_picker(canvas, &lv, &lf, &picker);
	} else {
		struct ewub_setup setup = {
			.want = &table,
			.steps = (argc > 7 ? clampi(atoi(argv[7]), 0, 100) : 40) * EWUB_HOLD_STEPS / 100};
		same = setup.steps;
		ewub_draw_setup(canvas, &lv, &lf, &setup);
	}
	rotate_blit(fb, &v, &f, canvas, &lv, &lf, rot, 1);
	if (same) {
		struct ewub_setup setup = {.want = &table,
		                           .steps = same == EWUB_HOLD_STEPS ? 0 : EWUB_HOLD_STEPS};
		uint8_t *whole = malloc(f.smem_len);
		if (!whole) return 1;
		memcpy(whole, fb, f.smem_len);
		for (int i = 0; i < 2; i++) {
			struct ewub_rows rows = ewub_draw_hold(canvas, &lv, &lf, &setup);
			rotate_blit_rows(fb, &v, &f, canvas, &lv, &lf, rot, 1, rows.from, rows.to);
			if (i == 0 && !memcmp(whole, fb, f.smem_len)) return 1;
			setup.steps = same;
		}
		if (memcmp(whole, fb, f.smem_len) != 0) return 1;
		free(whole);
	}
	int failed = write_ppm(argv[2], fb, &v) != 0;
	free(canvas);
	free(fb);
	return failed;
}
#else
#define EWUB_MESSAGE_MS 3000
#define EWUB_TICK_MS 50
#define EWUB_HOLD_TICK_MS 5
#define EWUB_CARD_CHECK_MS 1000
#define EWUB_CONF_MAX 65536
#define EWUB_CID_MAX 64

static struct {
	const char *disk, *nodes, *block, *mounts, *gpio, *trial, *log, *spare_log, *adb;
	struct ewub_paths paths;
} ewub_places = {
	.disk = "/dev/mmcblk1",
	.nodes = "/dev/mmcblk1p",
	.block = "/sys/class/block/mmcblk1",
	.mounts = "/proc/mounts",
	.gpio = "/sys/kernel/debug/gpio",
	.trial = "/data/update/state",
	.log = "/data/baseos-boot.log",
	.spare_log = "/tmp/baseos-boot.log",
	.adb = "/usr/sbin/usb-gadget-adb",
	.paths = {.data = "/data/ewub", .run = "/run/ewub"},
};

static uint64_t ewub_screen_ms;
static int ewub_screen_shown;

static int ewub_open_log(void) {
	int flags = O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC;
	int fd = open(ewub_places.log, flags, 0644);
	return fd >= 0 ? fd : open(ewub_places.spare_log, flags, 0644);
}

__attribute__((format(printf, 1, 2))) static void ewub_log(const char *format, ...) {
	char text[512];
	struct timespec up;
	va_list args;
	int saved = errno;
	va_start(args, format);
	vsnprintf(text, sizeof text, format, args);
	va_end(args);
	clock_gettime(CLOCK_BOOTTIME, &up);
	int fd = ewub_open_log();
	if (fd >= 0) {
		dprintf(fd, "%lld.%02ld ewub: %s\n", (long long)up.tv_sec, up.tv_nsec / 10000000, text);
		close(fd);
	}
	errno = saved;
}

static int ewub_run(const char *const argv[]) {
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (pid == 0) {
		int in = open("/dev/null", O_RDONLY), out = ewub_open_log();
		if (in >= 0) dup2(in, STDIN_FILENO);
		if (out >= 0) {
			dup2(out, STDOUT_FILENO);
			dup2(out, STDERR_FILENO);
		}
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	int status;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR) return -1;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return 0;
	if (WIFEXITED(status))
		ewub_log("%s exited with status %d", argv[0], WEXITSTATUS(status));
	else
		ewub_log("%s was killed by signal %d", argv[0], WTERMSIG(status));
	errno = EIO;
	return -1;
}

static void ewub_sleep_ms(int ms) {
	struct timespec left = {ms / 1000, ms % 1000 * 1000000L};
	while (nanosleep(&left, &left) != 0 && errno == EINTR) continue;
}

static void ewub_start_adb(void) {
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() != 0) _exit(0);
		setsid();
		int null = open("/dev/null", O_RDWR);
		if (null >= 0) {
			dup2(null, STDIN_FILENO);
			dup2(null, STDOUT_FILENO);
			dup2(null, STDERR_FILENO);
			if (null > STDERR_FILENO) close(null);
		}
		execl(ewub_places.adb, ewub_places.adb, "setup", (char *)NULL);
		_exit(127);
	}
	while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR) continue;
}

static void ewub_screen_starts(void) {
	if (!ewub_screen_shown) ewub_start_adb();
	ewub_screen_shown = 1;
}

static void ewub_pill(const char *text) {
	const char *const argv[] = {"baseos-splash", "--important", "-1", text, NULL};
	ewub_screen_starts();
	ewub_run(argv);
}

static void ewub_screen_done(uint64_t started) {
	const char *const argv[] = {"baseos-splash", "--charger-boot", NULL};
	ewub_run(argv);
	ewub_screen_ms += ewub_elapsed(started, ewub_now_ms());
}

static int ewub_read_text(const char *path, char *out, size_t cap) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	size_t used = 0;
	ssize_t got;
	while ((got = read(fd, out + used, cap - used)) > 0) used += (size_t)got;
	close(fd);
	if (got < 0 || used == cap) return -1;
	out[used] = 0;
	return 0;
}

static int ewub_read_card(uint64_t *sectors, char cid[EWUB_CID_MAX]) {
	char path[EWUB_PATH_MAX], text[32];
	unsigned long long size;
	if (ewub_path(path, ewub_places.block, "size", "") != 0 ||
	    ewub_read_text(path, text, sizeof text) != 0 || sscanf(text, "%llu", &size) != 1 ||
	    size == 0)
		return -1;
	*sectors = size;
	if (!cid) return 0;
	if (ewub_path(path, ewub_places.block, "device/cid", "") != 0 ||
	    ewub_read_text(path, cid, EWUB_CID_MAX) != 0)
		return -1;
	cid[strcspn(cid, "\n")] = 0;
	return cid[0] && !cid[strcspn(cid, " \t")] ? 0 : -1;
}

static int ewub_same_card(uint64_t sectors, const char *cid) {
	char now_cid[EWUB_CID_MAX];
	uint64_t now_sectors;
	if (ewub_read_card(&now_sectors, now_cid) == 0 && now_sectors == sectors &&
	    !strcmp(now_cid, cid))
		return 1;
	errno = ENXIO;
	return 0;
}

static int ewub_load_table(uint64_t sectors, struct ewub_table *have) {
	uint8_t start[EWUB_FIRST_USABLE * SECTOR];
	int fd = open(ewub_places.disk, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	int readable = ewub_pread(fd, start, sizeof start, 0) == 0;
	if (readable) (void)ewub_read_table(fd, sectors, have);
	close(fd);
	return readable ? 0 : -1;
}

#include "ewub/setup.h"

static int ewub_run_setup(const struct ewub_table *want, const char *cid) {
	uint64_t started = ewub_now_ms();
	int result = ewub_setup_card(want, cid);
	if (result != 0) {
		ewub_pill("TF2 SETUP FAILED: SEE BASEOS-BOOT.LOG");
		ewub_sleep_ms(EWUB_MESSAGE_MS);
	} else {
		ewub_log("TF2 set up with %d partitions", want->count);
	}
	ewub_screen_done(started);
	return result;
}

struct ewub_screen {
	int fd, rot, shown;
	uint8_t *fb, *canvas;
	size_t bytes;
	struct fb_var_screeninfo v, lv;
	struct fb_fix_screeninfo f, lf;
	int inputs[EWUB_INPUTS_MAX], input_count;
};

static void ewub_close_screen(struct ewub_screen *s) {
	ewub_close_inputs(s->inputs, s->input_count);
	free(s->canvas);
	if (s->fb) munmap(s->fb, s->bytes);
	if (s->fd >= 0) close(s->fd);
}

static int ewub_open_framebuffer(struct ewub_screen *s) {
	s->fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (s->fd < 0 || ioctl(s->fd, FBIOGET_VSCREENINFO, &s->v) < 0 ||
	    ioctl(s->fd, FBIOGET_FSCREENINFO, &s->f) < 0)
		return -1;
	uint32_t depth = s->v.bits_per_pixel;
	if ((depth != 16 && depth != 24 && depth != 32) || !s->v.xres || !s->v.yres) return -1;
	size_t visible = (size_t)s->f.line_length * s->v.yres;
	s->bytes = s->f.smem_len ? s->f.smem_len : visible;
	if (s->bytes < visible) return -1;
	void *map = mmap(NULL, s->bytes, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0);
	if (map == MAP_FAILED) return -1;
	s->fb = map;
	s->rot = panel_rotation();
	logical_geometry(&s->v, &s->f, s->rot, &s->lv, &s->lf);
	s->canvas = calloc(1, s->lf.smem_len);
	return s->canvas ? 0 : -1;
}

static int ewub_open_screen(struct ewub_screen *s) {
	memset(s, 0, sizeof *s);
	s->fd = -1;
	s->input_count = ewub_open_inputs(s->inputs);
	if (s->input_count > 0 && ewub_open_framebuffer(s) == 0) return 0;
	ewub_log("no screen shown: no %s", s->input_count > 0 ? "usable framebuffer" : "input device");
	ewub_close_screen(s);
	return -1;
}

static void ewub_scanout_failed(const char *step) {
	ewub_log("cannot %s the screen: %s", step, strerror(errno));
}

static int ewub_present(struct ewub_screen *s) {
	int result = 0;
	rotate_blit(s->fb, &s->v, &s->f, s->canvas, &s->lv, &s->lf, s->rot, 1);
	msync(s->fb, s->bytes, MS_SYNC);
	if (!s->shown) result = fb_scanout(s->fd, &s->v, ewub_scanout_failed);
	if (result != 0) ewub_log("the screen shows another part of the framebuffer");
	s->shown = 1;
	return result;
}

static enum ewub_setup_result ewub_confirm(struct ewub_screen *s, const struct ewub_table *want,
                                           const char *cid) {
	struct ewub_setup setup = {.want = want};
	enum ewub_setup_result result = EWUB_SETUP_WAIT;
	ewub_draw_setup(s->canvas, &s->lv, &s->lf, &setup);
	if (ewub_present(s) != 0) return EWUB_SETUP_UNAVAILABLE;
	ewub_discard_inputs(s->inputs, s->input_count);
	uint64_t checked = ewub_now_ms();
	while (result == EWUB_SETUP_WAIT) {
		if (ewub_inputs_lost(s->inputs, s->input_count)) return EWUB_SETUP_UNAVAILABLE;
		if (ewub_elapsed(checked, ewub_now_ms()) >= EWUB_CARD_CHECK_MS) {
			if (!ewub_same_card(want->sectors, cid)) return EWUB_SETUP_UNAVAILABLE;
			checked = ewub_now_ms();
		}
		enum ewub_key key = ewub_read_key(s->inputs, s->input_count,
		                                  setup.holding ? EWUB_HOLD_TICK_MS : EWUB_TICK_MS);
		result = ewub_setup_step(&setup, key, ewub_now_ms());
		if (result == EWUB_SETUP_ERASE) {
			key = ewub_read_key(s->inputs, s->input_count, 0);
			result = ewub_setup_step(&setup, key, ewub_now_ms());
		}
		if (!setup.dirty) continue;
		setup.dirty = 0;
		struct ewub_rows rows = ewub_draw_hold(s->canvas, &s->lv, &s->lf, &setup);
		rotate_blit_rows(s->fb, &s->v, &s->f, s->canvas, &s->lv, &s->lf, s->rot, 1, rows.from,
		                 rows.to);
		msync(s->fb, s->bytes, MS_SYNC);
	}
	return result;
}

static int ewub_choose(struct ewub_screen *s, const struct ewub_table *have, int selected) {
	struct ewub_picker picker = {.table = have, .selected = selected};
	int chosen = -1;
	ewub_draw_picker(s->canvas, &s->lv, &s->lf, &picker);
	ewub_present(s);
	ewub_discard_inputs(s->inputs, s->input_count);
	picker.idle_since = ewub_now_ms();
	while (chosen < 0) {
		if (ewub_inputs_lost(s->inputs, s->input_count)) return picker.selected;
		enum ewub_key key = ewub_read_key(s->inputs, s->input_count, EWUB_TICK_MS);
		chosen = ewub_picker_step(&picker, key, ewub_now_ms());
		if (!picker.dirty) continue;
		picker.dirty = 0;
		ewub_draw_picker(s->canvas, &s->lv, &s->lf, &picker);
		ewub_present(s);
	}
	return chosen;
}

static enum ewub_setup_result ewub_ask_setup(const struct ewub_table *want, const char *cid) {
	struct ewub_screen screen;
	uint64_t started = ewub_now_ms();
	if (ewub_open_screen(&screen) != 0) return EWUB_SETUP_UNAVAILABLE;
	if (!ewub_can_answer(screen.inputs, screen.input_count)) {
		ewub_log("setup not offered: no A and B buttons");
		ewub_close_screen(&screen);
		return EWUB_SETUP_UNAVAILABLE;
	}
	ewub_screen_starts();
	enum ewub_setup_result result = ewub_confirm(&screen, want, cid);
	ewub_close_screen(&screen);
	ewub_screen_done(started);
	return result;
}

static int ewub_pick(const struct ewub_table *have, int selected) {
	struct ewub_screen screen;
	uint64_t started = ewub_now_ms();
	if (ewub_open_screen(&screen) != 0) return selected;
	ewub_screen_starts();
	selected = ewub_choose(&screen, have, selected);
	ewub_close_screen(&screen);
	ewub_screen_done(started);
	return selected;
}

static enum ewub_parse ewub_load_plan(const char *conf_path, uint64_t sectors,
                                      struct ewub_config *conf, struct ewub_table *want,
                                      char *why, size_t why_cap) {
	static char text[EWUB_CONF_MAX];
	if (ewub_read_text(conf_path, text, sizeof text) != 0) {
		ewub_log("cannot read %s", conf_path);
		return EWUB_ABSENT;
	}
	enum ewub_parse parsed = ewub_parse_config(text, conf, why, why_cap);
	if (parsed == EWUB_OK && ewub_plan(conf, sectors, want, why, why_cap) != 0)
		return EWUB_TOO_BIG;
	return parsed;
}

static int ewub_launch(const struct ewub_table *have, int index, const char *cid) {
	const char *name = have->p[index].name;
	char node[EWUB_PATH_MAX];
	ewub_node(node, index);
	if (ewub_save_last(&ewub_places.paths, name) != 0)
		ewub_log("cannot remember %s: %s", name, strerror(errno));
	if (ewub_publish(&ewub_places.paths, node, cid) != 0) {
		ewub_log("cannot publish %s: %s", node, strerror(errno));
		return 1;
	}
	ewub_log("starting %s from %s", name, node);
	return 0;
}

static int ewub_select(const char *conf_path) {
	struct ewub_config conf;
	struct ewub_table want, have;
	uint64_t sectors;
	char cid[EWUB_CID_MAX], last[EWUB_NAME_MAX + 1], why[128] = "";
	int index = 0;

	if (ewub_read_card(&sectors, cid) != 0) {
		ewub_log("cannot read the size and CID of TF2");
		return 1;
	}
	if (ewub_load_table(sectors, &have) != 0) {
		ewub_log("cannot read TF2: %s", strerror(errno));
		return 1;
	}

	struct ewub_inputs in = {
		.have = &have,
		.last = ewub_load_last(&ewub_places.paths, last) == 0 ? last : NULL,
		.select_held = ewub_gpio_held(ewub_places.gpio, EWUB_SELECT_LABEL),
		.trial = access(ewub_places.trial, F_OK) == 0,
	};
	in.conf = ewub_load_plan(conf_path, sectors, &conf, &want, why, sizeof why);
	if (in.conf == EWUB_INVALID || in.conf == EWUB_TOO_BIG) {
		ewub_log("tf2_frontends: %s", why);
		if (!in.trial) {
			uint64_t started = ewub_now_ms();
			ewub_pill(in.conf == EWUB_TOO_BIG ? "FRONTENDS DO NOT FIT ON TF2"
			                                  : "TF2_FRONTENDS IN BASEOS.CONF IS MALFORMED");
			ewub_sleep_ms(EWUB_MESSAGE_MS);
			ewub_screen_done(started);
		}
	} else if (in.conf == EWUB_OK) {
		in.planned = 1;
		in.matches = ewub_matches(&want, &have);
	}

	enum ewub_action action = ewub_decide(&in, &index);
	if (action == EWUB_SETUP) {
		enum ewub_setup_result answer = ewub_ask_setup(&want, cid);
		if (answer == EWUB_SETUP_ERASE) {
			if (ewub_run_setup(&want, cid) != 0) return 1;
			have = want;
			have.marked = 1;
			in.matches = 1;
			in.select_held = 1;
		} else {
			in.skipped = 1;
		}
		action = ewub_decide(&in, &index);
	}
	if (action == EWUB_PICK && ewub_same_card(sectors, cid)) index = ewub_pick(&have, index);
	if (!ewub_same_card(sectors, cid)) {
		ewub_log("TF2 was changed or removed");
		return 1;
	}
	if (action == EWUB_ORDINARY) return 0;
	return ewub_launch(&have, index, cid);
}

static void ewub_write_seconds(void) {
	char text[32];
	if (!ewub_screen_shown) return;
	snprintf(text, sizeof text, "%.2f\n", (double)ewub_screen_ms / 1000);
	if (ewub_write_state(ewub_places.paths.run, "seconds", text) != 0)
		ewub_log("cannot write the time spent: %s", strerror(errno));
}

static int ewub_boot(const char *conf_path) {
	static const char *const old[] = {"partition", "seconds"};
	for (size_t i = 0; i < sizeof old / sizeof *old; i++) {
		char path[EWUB_PATH_MAX];
		if (ewub_path(path, ewub_places.paths.run, old[i], "") != 0) return 1;
		if (unlink(path) != 0 && errno != ENOENT) return 1;
	}
	int result = ewub_select(conf_path);
	ewub_write_seconds();
	return result;
}

static int ewub_marked(void) {
	uint64_t sectors;
	struct ewub_table have;
	if (ewub_read_card(&sectors, NULL) != 0 || ewub_load_table(sectors, &have) != 0) return 2;
	return have.marked ? 0 : 1;
}

#ifdef EWUB_TEST
static void ewub_test_places(void) {
	const struct {
		const char *name, **place;
	} places[] = {
		{"EWUB_TEST_DISK", &ewub_places.disk},     {"EWUB_TEST_NODES", &ewub_places.nodes},
		{"EWUB_TEST_BLOCK", &ewub_places.block},   {"EWUB_TEST_MOUNTS", &ewub_places.mounts},
		{"EWUB_TEST_GPIO", &ewub_places.gpio},     {"EWUB_TEST_TRIAL", &ewub_places.trial},
		{"EWUB_TEST_LOG", &ewub_places.log},       {"EWUB_TEST_DATA", &ewub_places.paths.data},
		{"EWUB_TEST_RUN", &ewub_places.paths.run},
	};
	for (size_t i = 0; i < sizeof places / sizeof *places; i++) {
		const char *value = getenv(places[i].name);
		if (value) *places[i].place = value;
	}
}

static int ewub_test_setup(const char *conf_path) {
	struct ewub_config conf;
	struct ewub_table want;
	uint64_t sectors;
	char cid[EWUB_CID_MAX], why[128];
	if (ewub_read_card(&sectors, cid) != 0 ||
	    ewub_load_plan(conf_path, sectors, &conf, &want, why, sizeof why) != EWUB_OK)
		return 2;
	return ewub_run_setup(&want, cid) == 0 ? 0 : 1;
}
#endif

int main(int argc, char **argv) {
	setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 0);
#ifdef EWUB_TEST
	ewub_test_places();
	if (argc == 3 && !strcmp(argv[1], "setup")) return ewub_test_setup(argv[2]);
#endif
	if (argc == 2 && !strcmp(argv[1], "marked")) return ewub_marked();
	if (argc == 3 && !strcmp(argv[1], "boot")) return ewub_boot(argv[2]);
	fprintf(stderr, "usage: ewub marked | ewub boot <conf-path>\n");
	return 2;
}
#endif
