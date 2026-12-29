#define _DEFAULT_SOURCE

#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <glob.h>
#include <linux/fb.h>
#include <linux/fs.h>
#include <linux/input.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WIDTH 640
#define HEIGHT 480
#define FB_BYTES (WIDTH * HEIGHT * 4)
#define EVENTS_MAX 16
#define LOSE_INPUT -1
#define SWAP_CARD -2
#define CARD_8 16777216ULL
#define CID "1b534d4542315154301234567890abcd"

static struct {
	uint64_t now, stall, pause_at, pause;
	struct {
		uint64_t at;
		int type, code, value;
	} events[EVENTS_MAX];
	int count, next, input;
} sim;

static struct {
	int operations, fail_at, fail_after, directory_syncs, fail_directory;
} disk;

static struct {
	uint32_t yoffset;
	int fail_blank, fail_pan, fail_put, shown, adb_first, no_b_button;
} panel;

static int fail_next_fork;

static void swap_card(int change);

static int child_exists(void) {
	siginfo_t info;
	return waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) == 0;
}

static pid_t test_fork(void) {
	if (!fail_next_fork) return fork();
	fail_next_fork = 0;
	errno = EAGAIN;
	return -1;
}

static void sim_advance(uint64_t to) {
	while (sim.next < sim.count && sim.events[sim.next].at <= to) {
		struct input_event ev = {.type = (uint16_t)sim.events[sim.next].type,
		                         .code = (uint16_t)sim.events[sim.next].code,
		                         .value = sim.events[sim.next].value};
		if (sim.events[sim.next].type == LOSE_INPUT)
			assert(close(sim.input) == 0);
		else if (sim.events[sim.next].type == SWAP_CARD)
			swap_card(sim.events[sim.next].code);
		else
			assert(write(sim.input, &ev, sizeof ev) == (ssize_t)sizeof ev);
		sim.next++;
	}
	if (to > sim.now) sim.now = to;
	assert(sim.now < 600000);
}

static int test_clock_gettime(clockid_t clock, struct timespec *ts) {
	if (clock == CLOCK_MONOTONIC) sim_advance(sim.now + sim.stall);
	if (clock == CLOCK_MONOTONIC && sim.pause && sim.now >= sim.pause_at) {
		uint64_t pause = sim.pause;
		sim.pause = 0;
		sim_advance(sim.now + pause);
	}
	ts->tv_sec = (time_t)(sim.now / 1000);
	ts->tv_nsec = (long)(sim.now % 1000 * 1000000);
	return 0;
}

static int test_nanosleep(const struct timespec *wanted, struct timespec *left) {
	(void)left;
	sim_advance(sim.now + (uint64_t)wanted->tv_sec * 1000 + (uint64_t)wanted->tv_nsec / 1000000);
	return 0;
}

static int test_poll(struct pollfd *fds, nfds_t count, int timeout) {
	uint64_t deadline = sim.now + (uint64_t)timeout;
	for (;;) {
		int ready = poll(fds, count, 0);
		if (ready != 0 || sim.now >= deadline) return ready;
		int due = sim.next < sim.count && sim.events[sim.next].at < deadline;
		sim_advance(due ? sim.events[sim.next].at : deadline);
	}
}

static int test_ioctl(int fd, unsigned long request, ...) {
	va_list args;
	(void)fd;
	va_start(args, request);
	if (request == FBIOGET_VSCREENINFO) {
		*va_arg(args, struct fb_var_screeninfo *) =
			(struct fb_var_screeninfo){.xres = WIDTH,
		                               .yres = HEIGHT,
		                               .yoffset = panel.yoffset,
		                               .bits_per_pixel = 32,
		                               .red = {.offset = 16, .length = 8},
		                               .green = {.offset = 8, .length = 8},
		                               .blue = {.offset = 0, .length = 8}};
	} else if (request == FBIOGET_FSCREENINFO) {
		*va_arg(args, struct fb_fix_screeninfo *) =
			(struct fb_fix_screeninfo){.line_length = WIDTH * 4, .smem_len = FB_BYTES};
	}
	if (request == EVIOCGBIT(EV_KEY, KEY_MAX / 8 + 1)) {
		uint8_t *keys = va_arg(args, uint8_t *);
		keys[304 / 8] |= 1 << 304 % 8;
		if (!panel.no_b_button) keys[305 / 8] |= 1 << 305 % 8;
	}
	if (request == FBIOBLANK && !panel.shown++) panel.adb_first = child_exists();
	int failed = (request == FBIOBLANK && panel.fail_blank) ||
	             (request == FBIOPAN_DISPLAY && panel.fail_pan) ||
	             (request == FBIOPUT_VSCREENINFO && panel.fail_put);
	if (!failed && (request == FBIOPAN_DISPLAY || request == FBIOPUT_VSCREENINFO))
		panel.yoffset = va_arg(args, struct fb_var_screeninfo *)->yoffset;
	va_end(args);
	if (!failed) return 0;
	errno = EINVAL;
	return -1;
}

static int disk_fails(void) {
	disk.operations++;
	return disk.operations == disk.fail_at ||
	       (disk.fail_after && disk.operations >= disk.fail_after);
}

static ssize_t test_pwrite(int fd, const void *buf, size_t n, off_t at) {
	if (!disk_fails()) return pwrite(fd, buf, n, at);
	errno = EIO;
	return -1;
}

static int test_fsync(int fd) {
	struct stat st;
	assert(fstat(fd, &st) == 0);
	if (S_ISDIR(st.st_mode)) {
		disk.directory_syncs++;
		if (!disk.fail_directory) return 0;
	} else if (!disk_fails()) {
		return 0;
	}
	errno = EIO;
	return -1;
}

#define clock_gettime(clock, ts) test_clock_gettime(clock, ts)
#define nanosleep(wanted, left) test_nanosleep(wanted, left)
#define poll(fds, count, timeout) test_poll(fds, count, timeout)
#define ioctl(...) test_ioctl(__VA_ARGS__)
#define pwrite(fd, buf, n, at) test_pwrite(fd, buf, n, at)
#define fsync(fd) test_fsync(fd)
#define fork() test_fork()
#define EWUB_TEST
#define main ewub_main
#include "ewub.c"
#undef main

static void at(uint64_t when, int type, int code, int value) {
	assert(sim.count < EVENTS_MAX);
	sim.events[sim.count].at = when;
	sim.events[sim.count].type = type;
	sim.events[sim.count].code = code;
	sim.events[sim.count++].value = value;
}

static struct ewub_table plan(const char *text) {
	struct ewub_config c;
	struct ewub_table t;
	char why[128];
	assert(ewub_parse_config(text, &c, why, sizeof why) == EWUB_OK);
	assert(ewub_plan(&c, CARD_8, &t, why, sizeof why) == 0);
	return t;
}

static void open_memory_screen(struct ewub_screen *s) {
	int ends[2];
	memset(s, 0, sizeof *s);
	memset(&sim, 0, sizeof sim);
	assert(pipe(ends) == 0);
	assert(fcntl(ends[0], F_SETFL, O_NONBLOCK) == 0);
	sim.now = 1000;
	sim.input = ends[1];
	s->fd = -1;
	s->inputs[0] = ends[0];
	s->input_count = 1;
	test_ioctl(-1, FBIOGET_VSCREENINFO, &s->v);
	test_ioctl(-1, FBIOGET_FSCREENINFO, &s->f);
	logical_geometry(&s->v, &s->f, 0, &s->lv, &s->lf);
	s->bytes = FB_BYTES;
	s->fb = calloc(1, FB_BYTES);
	s->canvas = calloc(1, FB_BYTES);
	assert(s->fb && s->canvas);
}

static void close_memory_screen(struct ewub_screen *s) {
	close(s->inputs[0]);
	if (sim.next == 0 || sim.events[sim.next - 1].type != LOSE_INPUT) close(sim.input);
	free(s->fb);
	free(s->canvas);
}

static enum ewub_setup_result confirm(struct ewub_screen *s) {
	struct ewub_table want = plan("tf2_frontends=One:1G,Two:rest");
	enum ewub_setup_result result = ewub_confirm(s, &want, CID);
	assert(s->shown && memcmp(s->fb, s->canvas, FB_BYTES) == 0);
	close_memory_screen(s);
	return result;
}

static int erases_early(uint64_t held, uint64_t stall, uint64_t pause_at) {
	struct ewub_screen s;
	open_memory_screen(&s);
	sim.stall = stall;
	sim.pause_at = pause_at;
	sim.pause = pause_at ? 100 : 0;
	at(2000, EV_KEY, 304, 1);
	at(2000 + held, EV_KEY, 304, 0);
	at(62000 + held, EV_KEY, 305, 1);
	enum ewub_setup_result result = confirm(&s);
	if (result != EWUB_SETUP_ERASE) {
		assert(result == EWUB_SETUP_SKIP && sim.now >= 62000 + held);
		return 0;
	}
	fprintf(stderr, "erased after %llu ms: clock step %llu, pause at %llu\n",
	        (unsigned long long)held, (unsigned long long)stall, (unsigned long long)pause_at);
	return 1;
}

static void test_confirm_early_release(void) {
	static const uint64_t stalls[] = {0, 7, 40, 333};
	static const uint64_t held[] = {1, 50, 1500, 2950, 2999};
	int erased = 0;
	for (size_t i = 0; i < sizeof stalls / sizeof *stalls; i++)
		for (size_t j = 0; j < sizeof held / sizeof *held; j++)
			erased += erases_early(held[j], stalls[i], 0);
	for (uint64_t pause_at = 4900; pause_at <= 5000; pause_at += 25)
		for (uint64_t release = 2951; release < 3000; release += 24)
			erased += erases_early(release, 0, pause_at);
	assert(!erased);
}

static void test_confirm_full_hold(void) {
	struct ewub_screen s;
	open_memory_screen(&s);
	at(2000, EV_KEY, 304, 1);
	at(2500, EV_KEY, 304, 2);
	assert(confirm(&s) == EWUB_SETUP_ERASE);
	assert(sim.now >= 5000 && sim.now <= 5050);

	open_memory_screen(&s);
	sim.stall = 40;
	at(2000, EV_KEY, 304, 1);
	at(9000, EV_KEY, 304, 0);
	assert(confirm(&s) == EWUB_SETUP_ERASE);
	assert(sim.now >= 5000 && sim.now < 6000);

	open_memory_screen(&s);
	at(2000, EV_KEY, 304, 1);
	at(4000, EV_KEY, 304, 0);
	at(4100, EV_KEY, 304, 1);
	at(6900, EV_KEY, 304, 0);
	at(7000, EV_KEY, 304, 1);
	assert(confirm(&s) == EWUB_SETUP_ERASE);
	assert(sim.now >= 10000 && sim.now <= 10050);
}

static void test_confirm_not_held(void) {
	struct ewub_screen s;
	open_memory_screen(&s);
	at(500, EV_KEY, 304, 1);
	sim_advance(sim.now);
	at(1300, EV_KEY, 304, 2);
	at(1400, EV_KEY, 304, 2);
	at(60000, EV_KEY, 305, 1);
	assert(confirm(&s) == EWUB_SETUP_SKIP);

	open_memory_screen(&s);
	at(2000, EV_KEY, 304, 1);
	at(3000, EV_SYN, SYN_DROPPED, 0);
	at(60000, EV_KEY, 305, 1);
	assert(confirm(&s) == EWUB_SETUP_SKIP);

	open_memory_screen(&s);
	at(2000, EV_KEY, 304, 1);
	at(3000, LOSE_INPUT, 0, 0);
	assert(confirm(&s) == EWUB_SETUP_UNAVAILABLE);
	assert(sim.now == 3000);

	open_memory_screen(&s);
	at(2000, EV_KEY, 311, 1);
	at(500000, EV_KEY, 305, 1);
	assert(confirm(&s) == EWUB_SETUP_SKIP);
	assert(sim.now == 500000);
}

static void test_confirm_skip(void) {
	struct ewub_screen s;
	open_memory_screen(&s);
	at(2000, EV_KEY, 304, 1);
	at(4900, EV_KEY, 305, 1);
	assert(confirm(&s) == EWUB_SETUP_SKIP);
	assert(sim.now == 4900);
}

static int choose(struct ewub_screen *s, int selected) {
	struct ewub_table have = plan("tf2_frontends=One:1G,Two:2G,Three:rest");
	int chosen = ewub_choose(s, &have, selected);
	assert(s->shown && memcmp(s->fb, s->canvas, FB_BYTES) == 0);
	close_memory_screen(s);
	return chosen;
}

static void test_choose(void) {
	struct ewub_screen s;
	open_memory_screen(&s);
	at(2000, EV_ABS, ABS_HAT0Y, 1);
	at(2100, EV_ABS, ABS_HAT0Y, 0);
	at(2200, EV_KEY, 304, 1);
	assert(choose(&s, 0) == 1 && sim.now == 2200);

	open_memory_screen(&s);
	at(2000, EV_ABS, ABS_HAT0Y, -1);
	at(2200, EV_KEY, 311, 1);
	assert(choose(&s, 0) == 2 && sim.now == 2200);

	open_memory_screen(&s);
	at(500, EV_KEY, 304, 1);
	at(501, EV_ABS, ABS_HAT0Y, 1);
	sim_advance(sim.now);
	at(1500, EV_KEY, 304, 2);
	at(1600, EV_KEY, 304, 0);
	assert(choose(&s, 1) == 1 && sim.now == 121600);

	open_memory_screen(&s);
	at(2000, EV_ABS, ABS_HAT0Y, 1);
	at(3000, LOSE_INPUT, 0, 0);
	assert(choose(&s, 1) == 2 && sim.now == 3000);
}

static char root[] = "/tmp/ewub-flow.XXXXXX";

static void in_root(char out[128], const char *name) { snprintf(out, 128, "%s/%s", root, name); }

static void put(const char *name, const char *text) {
	char path[128];
	in_root(path, name);
	FILE *f = fopen(path, "w");
	assert(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static int holds(const char *name, const char *text) {
	char path[128], got[1024];
	in_root(path, name);
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	got[fread(got, 1, sizeof got - 1, f)] = 0;
	fclose(f);
	return !strcmp(got, text);
}

static int logged(const char *text) {
	char path[128], line[600];
	int found = 0;
	in_root(path, "log");
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	while (fgets(line, sizeof line, f)) found |= strstr(line, text) != NULL;
	fclose(f);
	return found;
}

static int exists(const char *name) {
	char path[128];
	in_root(path, name);
	return access(path, F_OK) == 0;
}

static int removed(const char *path, const struct stat *st, int type, struct FTW *ftw) {
	(void)st, (void)type, (void)ftw;
	return remove(path);
}

static void clear(const char *name) {
	char path[128];
	in_root(path, name);
	if (access(path, F_OK) == 0) assert(nftw(path, removed, 16, FTW_DEPTH | FTW_PHYS) == 0);
}

static const char *kept(const char *name) {
	char path[128];
	in_root(path, name);
	char *copy = strdup(path);
	assert(copy);
	return copy;
}

static void start_files(void) {
	static const char *const commands[] = {"mkfs.vfat", "mount", "umount", "baseos-splash"};
	static const char *const dirs[] = {"bin", "sys", "sys/mmcblk1", "sys/mmcblk1/device"};
	char path[128], stub[128], search[512];
	assert(mkdtemp(root));
	for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
		in_root(path, dirs[i]);
		assert(mkdir(path, 0755) == 0);
	}
	put("bin/stub", "#!/bin/sh\ncall=\"${0##*/} $*\"\necho \"$call\" >> \"$EWUB_CALLS\"\n"
	                "n=0\n"
	                "while [ -n \"${EWUB_ORDER:-}\" ] && [ ! -s \"$EWUB_ADB\" ]; do\n"
	                "	n=$((n + 1))\n"
	                "	[ $n -lt 100 ] || { echo late >> \"$EWUB_CALLS\"; break; }\n"
	                "	sleep 0.02\n"
	                "done\n"
	                "[ \"$call\" != \"${EWUB_FAIL:-}\" ]\n");
	in_root(stub, "bin/stub");
	assert(chmod(stub, 0755) == 0);
	for (size_t i = 0; i < sizeof commands / sizeof *commands; i++) {
		snprintf(path, sizeof path, "%s/bin/%s", root, commands[i]);
		assert(symlink("stub", path) == 0);
	}
	put("bin/usb-gadget-adb",
	    "#!/bin/sh\n"
	    "out=\"$*\"\n"
	    "for fd in 0 1 2 3 4 5 6 7 8 9; do\n"
	    "	[ ! -L /proc/$$/fd/$fd ] || out=\"$out $fd=$(readlink /proc/$$/fd/$fd)\"\n"
	    "done\n"
	    "[ \"$(cut -d ' ' -f 6 /proc/$$/stat)\" = $$ ] || out=\"$out same-session\"\n"
	    "echo \"$out\" >> \"$EWUB_ADB\"\n"
	    "[ ! -p \"$EWUB_GATE\" ] || cat \"$EWUB_GATE\"\n"
	    "exit 3\n");
	in_root(path, "bin/usb-gadget-adb");
	assert(chmod(path, 0755) == 0);
	assert(setenv("EWUB_ADB", kept("adb"), 1) == 0);
	assert(setenv("EWUB_GATE", kept("gate"), 1) == 0);
	ewub_places.adb = kept("bin/usb-gadget-adb");
	snprintf(search, sizeof search, "%s/bin:%s", root, getenv("PATH"));
	assert(setenv("PATH", search, 1) == 0);
	assert(setenv("EWUB_CALLS", kept("calls"), 1) == 0);
	put("sys/mmcblk1/size", "16777216\n");
	put("sys/mmcblk1/dev", "179:32\n");
	put("sys/mmcblk1/device/cid", CID "\n");
	put("mounts", "proc /proc proc rw 0 0\n");
	put("p1", "");
	put("p2", "");
	put("p3", "");
	ewub_places.disk = kept("card");
	ewub_places.nodes = kept("p");
	ewub_places.block = kept("sys/mmcblk1");
	ewub_places.mounts = kept("mounts");
	ewub_places.gpio = kept("gpio");
	ewub_places.trial = kept("trial");
	ewub_places.log = kept("log");
	ewub_places.paths.data = kept("data");
	ewub_places.paths.run = kept("run");
}

static void start_devices(void) {
	assert(access("/dev/input", F_OK) != 0 && access("/dev/fb0", F_OK) != 0);
	assert(mkdir("/dev/input", 0755) == 0);
	assert(mkfifo("/dev/input/event0", 0600) == 0);
	int fd = open("/dev/fb0", O_RDWR | O_CREAT | O_EXCL, 0600);
	assert(fd >= 0 && ftruncate(fd, FB_BYTES) == 0 && close(fd) == 0);
}

static void stop_devices(void) {
	assert(unlink("/dev/fb0") == 0 || errno == ENOENT);
	assert(unlink("/dev/input/event0") == 0);
	assert(rmdir("/dev/input") == 0);
}

static int finished_children(void) {
	int count = 0;
	while (waitpid(-1, NULL, 0) > 0) count++;
	assert(errno == ECHILD);
	return count;
}

static void new_boot(void) {
	finished_children();
	clear("adb");
	if (sim.input > 0) close(sim.input);
	memset(&sim, 0, sizeof sim);
	memset(&disk, 0, sizeof disk);
	memset(&panel, 0, sizeof panel);
	clear("log");
	ewub_screen_ms = 0;
	ewub_screen_shown = 0;
	sim.now = 1000;
	sim.input = open("/dev/input/event0", O_RDWR | O_CLOEXEC);
	assert(sim.input >= 0);
	put("calls", "");
}

static void blank_card(void) {
	clear("card");
	clear("data");
	clear("run");
	int fd = open(ewub_places.disk, O_RDWR | O_CREAT | O_EXCL, 0600);
	assert(fd >= 0 && ftruncate(fd, (off_t)(CARD_8 * SECTOR)) == 0 && close(fd) == 0);
}

static void write_card(const char *text) {
	struct ewub_table t = plan(text);
	int fd = open(ewub_places.disk, O_RDWR);
	memset(&disk, 0, sizeof disk);
	assert(fd >= 0 && ewub_write_table(fd, &t, 1) == 0 && close(fd) == 0);
}

static int card_matches(const char *text) {
	struct ewub_table want = plan(text), have;
	assert(ewub_load_table(CARD_8, &have) == 0);
	return ewub_matches(&want, &have);
}

static int boot(const char *conf) {
	char path[128];
	put("conf", conf);
	in_root(path, "conf");
	return ewub_boot(path);
}

static int published(int partition) {
	char text[256];
	snprintf(text, sizeof text, "%s%d " CID "\n", ewub_places.nodes, partition);
	return holds("run/partition", text);
}

enum { CARD_BACK, NEW_CID, NEW_SIZE, NO_CID, NO_SIZE };

static void swap_card(int change) {
	put("sys/mmcblk1/size", change == NEW_SIZE ? "16777217\n" : "16777216\n");
	put("sys/mmcblk1/device/cid", change == NEW_CID ? "ffff" CID "\n" : CID "\n");
	if (change == NO_CID) clear("sys/mmcblk1/device/cid");
	if (change == NO_SIZE) clear("sys/mmcblk1/size");
}

#define THREE "tf2_frontends=One:1G,Two:2G,Three:rest\n"

static void test_boot_erase_then_pick(void) {
	blank_card();
	new_boot();
	at(1100, EV_KEY, 304, 1);
	at(4500, EV_KEY, 304, 0);
	at(5000, EV_ABS, ABS_HAT0Y, 1);
	at(5100, EV_KEY, 304, 1);
	assert(boot(THREE) == 0);
	assert(card_matches(THREE));
	assert(published(2));
	assert(holds("data/last", "Two\n"));
	assert(!exists("data/skip"));
	assert(holds("run/seconds", "4.10\n"));

	new_boot();
	assert(boot(THREE) == 0);
	assert(published(2) && !exists("run/seconds") && holds("calls", ""));
}

static void test_boot_early_release(void) {
	blank_card();
	new_boot();
	at(1100, EV_KEY, 304, 1);
	at(4099, EV_KEY, 304, 0);
	at(60000, LOSE_INPUT, 0, 0);
	assert(boot(THREE) == 0);
	assert(!card_matches(THREE) && !exists("run/partition") && !exists("data/skip"));
	assert(holds("calls", "baseos-splash --charger-boot\n"));
	struct stat st;
	assert(stat(ewub_places.disk, &st) == 0 && st.st_blocks == 0);
}

static void test_boot_format_fails(void) {
	char fail[256];
	blank_card();
	write_card("tf2_frontends=Old:rest");
	new_boot();
	at(1100, EV_KEY, 304, 1);
	snprintf(fail, sizeof fail, "mkfs.vfat -F 32 -n Two %s2", ewub_places.nodes);
	assert(setenv("EWUB_FAIL", fail, 1) == 0);
	assert(boot(THREE) == 1);
	assert(unsetenv("EWUB_FAIL") == 0);
	assert(ewub_marked() == 1 && !exists("run/partition") && !exists("data/last"));
	assert(holds("run/seconds", "6.10\n"));
}

static void test_boot_skip(void) {
	blank_card();
	write_card("tf2_frontends=Old:1G,Older:1G");
	new_boot();
	put("trial", "");
	assert(boot(THREE) == 0);
	assert(published(1) && !exists("run/seconds") && !exists("data/skip"));
	clear("trial");

	new_boot();
	at(1100, EV_KEY, 305, 1);
	assert(boot(THREE) == 0);
	assert(!exists("data/skip"));
	assert(published(1) && holds("run/seconds", "0.10\n"));

	new_boot();
	at(2000, EV_KEY, 305, 1);
	assert(boot(THREE) == 0);
	assert(published(1) && holds("run/seconds", "1.00\n"));

	new_boot();
	at(61000, EV_KEY, 305, 1);
	assert(boot("tf2_frontends=One:rest\n") == 0);
	assert(holds("run/seconds", "60.00\n"));
	assert(!exists("data/skip"));
	assert(card_matches("tf2_frontends=Old:1G,Older:1G"));
}

static void test_boot_input_lost(void) {
	blank_card();
	for (int i = 0; i < 2; i++) {
		new_boot();
		at(61000, LOSE_INPUT, 0, 0);
		assert(boot(THREE) == 0);
		assert(holds("run/seconds", "60.00\n"));
		assert(!exists("data/skip") && !exists("run/partition"));
	}
}

static void test_boot_swapped_before_erase(void) {
	for (int change = NEW_CID; change <= NO_SIZE; change++) {
		struct stat st;
		blank_card();
		new_boot();
		at(1100, EV_KEY, 304, 1);
		at(4070, SWAP_CARD, change, 0);
		int result = boot(THREE);
		swap_card(CARD_BACK);
		assert(stat(ewub_places.disk, &st) == 0 && st.st_blocks == 0);
		assert(result == 1 && !exists("run/partition") && !exists("data/last"));
		assert(holds("calls", "baseos-splash --charger-boot\n"
		                      "baseos-splash --important -1 TF2 SETUP FAILED: SEE BASEOS-BOOT.LOG\n"
		                      "baseos-splash --charger-boot\n"));
	}
}

static void test_boot_card_removed_while_waiting(void) {
	for (int change = NEW_CID; change <= NO_SIZE; change++) {
		struct stat st;
		blank_card();
		new_boot();
		at(5000, SWAP_CARD, change, 0);
		int result = boot(THREE);
		swap_card(CARD_BACK);
		assert(sim.now >= 5000 && sim.now <= 6100);
		assert(stat(ewub_places.disk, &st) == 0 && st.st_blocks == 0);
		assert(result == 1 && !exists("run/partition") && !exists("data/skip"));
		assert(holds("calls", "baseos-splash --charger-boot\n"));
	}
}

static void test_boot_marked_card_removed_in_setup(void) {
	for (int change = NEW_CID; change <= NO_SIZE; change++) {
		blank_card();
		write_card("tf2_frontends=Old:1G,Older:1G");
		new_boot();
		at(5000, SWAP_CARD, change, 0);
		int result = boot(THREE);
		swap_card(CARD_BACK);
		assert(sim.now >= 5000 && sim.now <= 6100);
		assert(card_matches("tf2_frontends=Old:1G,Older:1G"));
		assert(result == 1 && !exists("run/partition") && !exists("data/skip"));
	}
}

static void test_boot_no_b_button(void) {
	blank_card();
	new_boot();
	panel.no_b_button = 1;
	at(1100, EV_KEY, 304, 1);
	assert(boot(THREE) == 0);
	panel.no_b_button = 0;
	assert(!card_matches(THREE) && !exists("run/partition") && !exists("run/seconds"));
	assert(!exists("data/skip") && holds("calls", ""));
	assert(logged("setup not offered: no A and B buttons"));
}

static void test_swapped_card_never_opened(void) {
	struct ewub_table want = plan(THREE);
	clear("card");
	new_boot();
	assert(ewub_setup_card(&want, "ffff") == -1 && errno == ENXIO);
	assert(ewub_setup_card(&want, CID) == -1 && errno == ENOENT);
}

static void test_boot_swapped_in_picker(void) {
	for (int change = NEW_CID; change <= NO_SIZE; change++) {
		blank_card();
		write_card(THREE);
		new_boot();
		at(1500, SWAP_CARD, change, 0);
		at(2000, EV_KEY, 304, 1);
		int result = boot(THREE);
		swap_card(CARD_BACK);
		assert(result == 1 && !exists("run/partition") && !exists("data/last"));
	}
}

static void test_boot_swapped_before_skip(void) {
	blank_card();
	new_boot();
	at(1500, SWAP_CARD, NEW_CID, 0);
	at(2000, EV_KEY, 305, 1);
	int result = boot(THREE);
	swap_card(CARD_BACK);
	assert(result == 1 && !exists("run/partition"));
}

static void test_boot_single(void) {
	blank_card();
	new_boot();
	at(1100, EV_KEY, 304, 1);
	assert(boot("tf2_frontends=Only:rest\n") == 0);
	assert(published(1) && holds("run/seconds", "3.10\n"));
}

#define ADB_STARTED "setup 0=/dev/null 1=/dev/null 2=/dev/null\n"

static int adb_started_once(void) { return finished_children() == 1 && holds("adb", ADB_STARTED); }

static void test_adb_before_setup(void) {
	blank_card();
	new_boot();
	at(1100, EV_KEY, 304, 1);
	at(4500, EV_KEY, 304, 0);
	at(5000, EV_KEY, 304, 1);
	assert(boot(THREE) == 0 && published(1));
	assert(panel.adb_first && adb_started_once());
}

static void test_adb_before_picker(void) {
	blank_card();
	write_card(THREE);
	new_boot();
	at(1100, EV_KEY, 304, 1);
	assert(boot(THREE) == 0 && published(1));
	assert(panel.adb_first && adb_started_once());
}

static void test_adb_before_pill(void) {
	blank_card();
	write_card(THREE);
	new_boot();
	assert(ewub_write_state(ewub_places.paths.data, "last", "Two\n") == 0);
	assert(setenv("EWUB_ORDER", "1", 1) == 0);
	assert(boot("tf2_frontends=bad\n") == 0 && published(2));
	assert(unsetenv("EWUB_ORDER") == 0);
	assert(holds("calls", "baseos-splash --important -1 TF2_FRONTENDS IN BASEOS.CONF IS MALFORMED\n"
	                      "baseos-splash --charger-boot\n"));
	assert(adb_started_once());
}

static void test_adb_not_started_without_screen(void) {
	blank_card();
	write_card(THREE);
	new_boot();
	assert(ewub_write_state(ewub_places.paths.data, "last", "Two\n") == 0);
	assert(boot(THREE) == 0 && published(2));
	assert(finished_children() == 0 && !exists("adb"));

	blank_card();
	new_boot();
	assert(boot("hostname=x\n") == 0);
	assert(finished_children() == 0 && !exists("adb"));
}

static void pick_first(void) {
	blank_card();
	write_card(THREE);
	new_boot();
	at(1100, EV_KEY, 304, 1);
	assert(boot(THREE) == 0 && published(1) && holds("run/seconds", "0.10\n"));
	assert(holds("calls", "baseos-splash --charger-boot\n"));
}

static void test_adb_missing(void) {
	const char *stub = ewub_places.adb;
	ewub_places.adb = kept("bin/missing");
	pick_first();
	assert(finished_children() == 1 && !exists("adb"));
	ewub_places.adb = stub;
}

static void test_adb_fork_fails(void) {
	new_boot();
	fail_next_fork = 1;
	pick_first();
	assert(!fail_next_fork && finished_children() == 0 && !exists("adb"));
}

static void test_adb_hangs(void) {
	char gate[128];
	in_root(gate, "gate");
	assert(mkfifo(gate, 0600) == 0);
	pick_first();
	assert(waitpid(-1, NULL, WNOHANG) == 0);
	int fd = open(gate, O_WRONLY);
	assert(fd >= 0 && close(fd) == 0);
	assert(adb_started_once());
	clear("gate");
}

static void test_boot_no_framebuffer(void) {
	blank_card();
	new_boot();
	assert(unlink("/dev/fb0") == 0);
	at(1100, EV_KEY, 304, 1);
	sim_advance(5000);
	assert(boot(THREE) == 0);
	assert(!card_matches(THREE) && !exists("run/partition") && !exists("run/seconds"));
	assert(!exists("data/skip") && holds("calls", ""));
	assert(finished_children() == 0 && !exists("adb"));
}

enum { TABLE_STEPS = 7, FORMAT_STEPS = 1 };

static int setup_with(int fail_at, int fail_after) {
	struct ewub_table want = plan(THREE);
	new_boot();
	disk.fail_at = fail_at;
	disk.fail_after = fail_after;
	return ewub_setup_card(&want, CID);
}

static void test_setup_write_failures(void) {
	blank_card();
	assert(setup_with(0, 0) == 0 && ewub_marked() == 0);
	int all = disk.operations;
	assert(all == TABLE_STEPS + 3 * FORMAT_STEPS + TABLE_STEPS);
	for (int i = 1; i <= all; i++) {
		blank_card();
		assert(setup_with(i, 0) == -1);
		assert(ewub_marked() == 1);
		assert(holds("calls", "") == (i <= TABLE_STEPS));
	}
	for (int i = 1; i < all; i++) {
		blank_card();
		write_card("tf2_frontends=Old:rest");
		assert(setup_with(0, i) == -1);
		assert(ewub_marked() == 1 || (i <= TABLE_STEPS && card_matches("tf2_frontends=Old:rest")));
	}
}

static int call_count(void) {
	char path[128], line[600];
	int count = 0;
	in_root(path, "calls");
	FILE *f = fopen(path, "r");
	assert(f);
	while (fgets(line, sizeof line, f)) count++;
	fclose(f);
	return count;
}

static void test_format_sync_failures(void) {
	static const char *const steps[] = {"sync after formatting One", "sync after formatting Two",
	                                    "sync after formatting Three"};
	for (int i = 0; i < 3; i++) {
		blank_card();
		assert(setup_with(TABLE_STEPS + 1 + i * FORMAT_STEPS, 0) == -1);
		assert(ewub_marked() == 1);
		assert(logged(steps[i]) && call_count() == 2 * (i + 1));
	}
}

static void test_boot_publish_not_synced(void) {
	blank_card();
	write_card(THREE);
	new_boot();
	disk.fail_directory = 1;
	at(1100, EV_KEY, 304, 1);
	assert(boot(THREE) == 1);
	assert(!exists("run/partition") && logged("cannot publish"));
}

static int hold_on_panel(uint32_t yoffset, int fail_blank, int fail_pan, int fail_put) {
	blank_card();
	new_boot();
	panel.yoffset = yoffset;
	panel.fail_blank = fail_blank;
	panel.fail_pan = fail_pan;
	panel.fail_put = fail_put;
	at(1100, EV_KEY, 304, 1);
	assert(boot("tf2_frontends=Only:rest\n") == 0);
	int erased = card_matches("tf2_frontends=Only:rest");
	assert(erased == exists("run/partition") && !exists("data/skip"));
	return erased;
}

static void test_boot_panel_visible(void) {
	assert(hold_on_panel(HEIGHT, 0, 0, 0) && !logged("the screen"));
	assert(hold_on_panel(0, 1, 0, 0) && logged("cannot unblank the screen"));
	assert(hold_on_panel(HEIGHT, 0, 1, 0) && logged("cannot pan the screen"));
	assert(!logged("cannot reset the screen") && !logged("the screen shows another"));
	assert(hold_on_panel(0, 1, 1, 1) && logged("cannot pan the screen"));
	assert(logged("cannot reset the screen"));
}

static void test_boot_panel_elsewhere(void) {
	assert(!hold_on_panel(HEIGHT, 0, 1, 1) && logged("the screen shows another"));
}

static void test_state_reaches_the_card(void) {
	new_boot();
	clear("data");
	assert(ewub_write_state(ewub_places.paths.data, "last", "One\n") == 0);
	assert(disk.operations == 1 && disk.directory_syncs == 1);
	disk.fail_directory = 1;
	assert(ewub_write_state(ewub_places.paths.data, "last", "Two\n") == -1);
	assert(holds("data/last", "Two\n") && !exists("data/last.tmp"));
}

int main(void) {
	int status;
	pid_t tests = fork();
	assert(tests >= 0);
	if (tests) return waitpid(tests, &status, 0) == tests && status == 0 ? 0 : 1;
	alarm(120);
	assert(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
	start_files();
	swap_card(CARD_BACK);
	test_confirm_early_release();
	test_confirm_full_hold();
	test_confirm_not_held();
	test_confirm_skip();
	test_choose();
	start_devices();
	test_boot_erase_then_pick();
	test_boot_early_release();
	test_boot_format_fails();
	test_boot_skip();
	test_boot_input_lost();
	test_boot_single();
	test_adb_before_setup();
	test_adb_before_picker();
	test_adb_before_pill();
	test_adb_not_started_without_screen();
	test_adb_missing();
	test_adb_fork_fails();
	test_adb_hangs();
	test_boot_swapped_before_erase();
	test_boot_card_removed_while_waiting();
	test_boot_marked_card_removed_in_setup();
	test_boot_no_b_button();
	test_swapped_card_never_opened();
	test_boot_swapped_in_picker();
	test_boot_swapped_before_skip();
	test_setup_write_failures();
	test_format_sync_failures();
	test_boot_publish_not_synced();
	test_boot_panel_visible();
	test_boot_panel_elsewhere();
	test_state_reaches_the_card();
	test_boot_no_framebuffer();
	stop_devices();
	finished_children();
	assert(nftw(root, removed, 16, FTW_DEPTH | FTW_PHYS) == 0);
	puts("ewub flow tests passed");
	return 0;
}
