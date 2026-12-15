/* Minimal static input-only udev daemon for BaseOS.
 *
 * Populates /run/udev/data/c<major>:<minor> for input event* and js* devices
 * from kernel sysfs capability bitmaps (matching systemd's 60-input-id.rules),
 * then listens on NETLINK_KOBJECT_UEVENT group 1 to tag hotplugged devices
 * (e.g. gptokeyb virtual keyboards/mice, USB/Bluetooth gamepads) and
 * rebroadcast libudev-formatted events on multicast group 2 (UDEV_MONITOR_UDEV).
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <linux/netlink.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define UDEV_MONITOR_MAGIC 0xfeedcafeu

struct udev_monitor_netlink_header {
	char prefix[8];
	uint32_t magic;
	uint32_t header_size;
	uint32_t properties_off;
	uint32_t properties_len;
	uint32_t filter_subsystem_hash;
	uint32_t filter_devtype_hash;
	uint32_t filter_tag_bloom_hi;
	uint32_t filter_tag_bloom_lo;
};

struct input_tags {
	int is_input;
	int is_key;
	int is_keyboard;
	int is_mouse;
	int is_joystick;
	int is_touchscreen;
};

static volatile sig_atomic_t g_stop = 0;
static const char *g_sys_root = "/sys";
static const char *g_udev_dir = "/run/udev";

static void on_sig(int sig) {
	(void)sig;
	g_stop = 1;
}

/* Standard MurmurHash2 (32-bit, seed 0) used by libudev monitor BPF filters. */
static uint32_t murmurhash2(const void *key, size_t len, uint32_t seed) {
	const uint32_t m = 0x5bd1e995u;
	const int r = 24;
	uint32_t h = seed ^ (uint32_t)len;
	const unsigned char *data = (const unsigned char *)key;

	while (len >= 4) {
		uint32_t k = (uint32_t)data[0]
			   | ((uint32_t)data[1] << 8)
			   | ((uint32_t)data[2] << 16)
			   | ((uint32_t)data[3] << 24);
		k *= m;
		k ^= k >> r;
		k *= m;
		h *= m;
		h ^= k;
		data += 4;
		len -= 4;
	}
	switch (len) {
	case 3: h ^= (uint32_t)data[2] << 16; /* fall through */
	case 2: h ^= (uint32_t)data[1] << 8;  /* fall through */
	case 1: h ^= (uint32_t)data[0]; h *= m; break;
	default: break;
	}
	h ^= h >> 13;
	h *= m;
	h ^= h >> 15;
	return h;
}

static uint64_t monotonic_usec(void) {
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 1;
	uint64_t us = (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
	return us ? us : 1;
}

static int read_file_str(const char *path, char *buf, size_t len) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, len - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
		buf[--n] = '\0';
	return 0;
}

/* Parse a kernel sysfs capability hex bitmap (space-separated unsigned longs,
 * most-significant word first) into a little-endian word array. */
static int parse_bitmap(const char *path, uint64_t *words, size_t max_words) {
	char buf[1024];
	memset(words, 0, max_words * sizeof(*words));
	if (read_file_str(path, buf, sizeof(buf)) < 0)
		return -1;
	const char *toks[64];
	size_t ntok = 0;
	char *p = buf;
	while (*p && ntok < 64) {
		while (*p && isspace((unsigned char)*p))
			p++;
		if (!*p)
			break;
		toks[ntok++] = p;
		while (*p && !isspace((unsigned char)*p))
			p++;
		if (*p)
			*p++ = '\0';
	}
	for (size_t i = 0; i < ntok && i < max_words; i++)
		words[i] = strtoull(toks[ntok - 1 - i], NULL, 16);
	return 0;
}

static int test_bit(const uint64_t *words, size_t max_words, unsigned bit) {
	size_t idx = bit / 64;
	if (idx >= max_words)
		return 0;
	return (int)((words[idx] >> (bit % 64)) & 1ULL);
}

static int is_handled_input_node(const char *name) {
	if (strncmp(name, "event", 5) == 0 && isdigit((unsigned char)name[5]))
		return 1;
	if (strncmp(name, "js", 2) == 0 && isdigit((unsigned char)name[2]))
		return 1;
	return 0;
}

/* Classification matching systemd's input_id builtin for keys, keyboards,
 * mice, joysticks/gamepads, and touchscreens. */
static void classify_input(const char *sys_dev_dir, const char *node_name,
			   struct input_tags *t) {
	memset(t, 0, sizeof(*t));
	t->is_input = 1;

	char path[512];
	uint64_t ev[2], key[16], rel[2], abs[2];
	int n = snprintf(path, sizeof(path), "%s/device/capabilities/ev", sys_dev_dir);
	if (n < 0 || (size_t)n >= sizeof(path) || parse_bitmap(path, ev, 2) < 0) {
		if (strncmp(node_name, "js", 2) == 0)
			t->is_joystick = 1;
		return;
	}
	snprintf(path, sizeof(path), "%s/device/capabilities/key", sys_dev_dir);
	parse_bitmap(path, key, 16);
	snprintf(path, sizeof(path), "%s/device/capabilities/rel", sys_dev_dir);
	parse_bitmap(path, rel, 2);
	snprintf(path, sizeof(path), "%s/device/capabilities/abs", sys_dev_dir);
	parse_bitmap(path, abs, 2);

	int has_keys = test_bit(ev, 2, EV_KEY);
	int has_rel = test_bit(ev, 2, EV_REL);
	int has_abs = test_bit(ev, 2, EV_ABS);

	if (has_keys) {
		for (size_t i = 0; i < 16; i++) {
			if (key[i]) {
				t->is_key = 1;
				break;
			}
		}
		int kbd_bits = 0;
		for (unsigned b = KEY_Q; b <= KEY_P; b++) {
			if (test_bit(key, 16, b))
				kbd_bits++;
		}
		if (kbd_bits >= 8 || (test_bit(key, 16, KEY_A) && test_bit(key, 16, KEY_Z)))
			t->is_keyboard = 1;
	}

	if (has_rel && test_bit(rel, 2, REL_X) && test_bit(rel, 2, REL_Y) &&
	    has_keys && test_bit(key, 16, BTN_MOUSE)) {
		t->is_mouse = 1;
	}

	if (has_keys && (test_bit(key, 16, BTN_SOUTH) || test_bit(key, 16, BTN_TRIGGER) ||
			 test_bit(key, 16, BTN_THUMB) || test_bit(key, 16, BTN_DPAD_UP))) {
		t->is_joystick = 1;
	}

	if (has_abs && test_bit(abs, 2, ABS_X) && test_bit(abs, 2, ABS_Y)) {
		if (has_keys && test_bit(key, 16, BTN_TOUCH) && !test_bit(key, 16, BTN_TOOL_PEN))
			t->is_touchscreen = 1;
		else if (!t->is_mouse && !t->is_touchscreen && has_keys &&
			 (test_bit(key, 16, BTN_A) || test_bit(key, 16, BTN_TRIGGER) ||
			  test_bit(key, 16, BTN_MODE)))
			t->is_joystick = 1;
	}

	if (strncmp(node_name, "js", 2) == 0)
		t->is_joystick = 1;
}

static int mkdir_p_udev(void) {
	char data_dir[256];
	if (mkdir(g_udev_dir, 0755) < 0 && errno != EEXIST)
		return -1;
	int n = snprintf(data_dir, sizeof(data_dir), "%s/data", g_udev_dir);
	if (n < 0 || (size_t)n >= sizeof(data_dir))
		return -1;
	if (mkdir(data_dir, 0755) < 0 && errno != EEXIST)
		return -1;
	return 0;
}

static int write_udev_db(int major, int minor, uint64_t usec, const struct input_tags *t) {
	char tmp[320], dst[320];
	int n1 = snprintf(dst, sizeof(dst), "%s/data/c%d:%d", g_udev_dir, major, minor);
	int n2 = snprintf(tmp, sizeof(tmp), "%s/data/.c%d:%d.tmp", g_udev_dir, major, minor);
	if (n1 < 0 || (size_t)n1 >= sizeof(dst) || n2 < 0 || (size_t)n2 >= sizeof(tmp))
		return -1;

	FILE *f = fopen(tmp, "w");
	if (!f)
		return -1;
	fprintf(f, "I:%llu\n", (unsigned long long)usec);
	if (t->is_input)       fprintf(f, "E:ID_INPUT=1\n");
	if (t->is_key)         fprintf(f, "E:ID_INPUT_KEY=1\n");
	if (t->is_keyboard)    fprintf(f, "E:ID_INPUT_KEYBOARD=1\n");
	if (t->is_mouse)       fprintf(f, "E:ID_INPUT_MOUSE=1\n");
	if (t->is_joystick)    fprintf(f, "E:ID_INPUT_JOYSTICK=1\n");
	if (t->is_touchscreen) fprintf(f, "E:ID_INPUT_TOUCHSCREEN=1\n");
	if (fclose(f) != 0) {
		unlink(tmp);
		return -1;
	}
	if (rename(tmp, dst) != 0) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

static void remove_udev_db(int major, int minor) {
	char dst[320];
	int n = snprintf(dst, sizeof(dst), "%s/data/c%d:%d", g_udev_dir, major, minor);
	if (n > 0 && (size_t)n < sizeof(dst))
		unlink(dst);
}

static void scan_existing_inputs(void) {
	char input_dir[256];
	int n = snprintf(input_dir, sizeof(input_dir), "%s/class/input", g_sys_root);
	if (n < 0 || (size_t)n >= sizeof(input_dir))
		return;
	DIR *d = opendir(input_dir);
	if (!d)
		return;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (!is_handled_input_node(de->d_name))
			continue;
		char evdir[384], devpath[420], devstr[64];
		int n1 = snprintf(evdir, sizeof(evdir), "%s/%s", input_dir, de->d_name);
		if (n1 < 0 || (size_t)n1 >= sizeof(evdir))
			continue;
		int n2 = snprintf(devpath, sizeof(devpath), "%s/dev", evdir);
		if (n2 < 0 || (size_t)n2 >= sizeof(devpath))
			continue;
		if (read_file_str(devpath, devstr, sizeof(devstr)) < 0)
			continue;
		int maj = 0, min = 0;
		if (sscanf(devstr, "%d:%d", &maj, &min) != 2)
			continue;
		struct input_tags tags;
		classify_input(evdir, de->d_name, &tags);
		write_udev_db(maj, min, monotonic_usec(), &tags);
	}
	closedir(d);
}

static size_t append_prop(char *buf, size_t cap, size_t pos, const char *kv) {
	size_t n = strlen(kv) + 1;
	if (pos + n > cap)
		return pos;
	memcpy(buf + pos, kv, n);
	return pos + n;
}

static void broadcast_udev_event(int tx_sock, const char *kbuf, ssize_t klen,
				 uint64_t usec, const struct input_tags *t) {
	char pkt[8192];
	struct udev_monitor_netlink_header hdr;
	memset(&hdr, 0, sizeof(hdr));
	memcpy(hdr.prefix, "libudev", 8);
	hdr.magic = htonl(UDEV_MONITOR_MAGIC);
	hdr.header_size = (uint32_t)sizeof(hdr);
	hdr.properties_off = (uint32_t)sizeof(hdr);
	hdr.filter_subsystem_hash = htonl(murmurhash2("input", 5, 0));

	size_t pos = sizeof(hdr);
	const char *p = kbuf;
	const char *end = kbuf + klen;
	const char *first_nul = memchr(p, '\0', (size_t)(end - p));
	if (first_nul)
		p = first_nul + 1;

	while (p < end) {
		size_t slen = strnlen(p, (size_t)(end - p));
		if (slen > 0 && strchr(p, '=')) {
			if (strncmp(p, "DEVNAME=", 8) == 0 && p[8] != '/') {
				char full[256];
				snprintf(full, sizeof(full), "DEVNAME=/dev/%s", p + 8);
				pos = append_prop(pkt, sizeof(pkt), pos, full);
			} else {
				pos = append_prop(pkt, sizeof(pkt), pos, p);
			}
		}
		p += slen + 1;
	}

	if (usec) {
		char uline[64];
		snprintf(uline, sizeof(uline), "USEC_INITIALIZED=%llu",
			 (unsigned long long)usec);
		pos = append_prop(pkt, sizeof(pkt), pos, uline);
	}
	if (t) {
		if (t->is_input)       pos = append_prop(pkt, sizeof(pkt), pos, "ID_INPUT=1");
		if (t->is_key)         pos = append_prop(pkt, sizeof(pkt), pos, "ID_INPUT_KEY=1");
		if (t->is_keyboard)    pos = append_prop(pkt, sizeof(pkt), pos, "ID_INPUT_KEYBOARD=1");
		if (t->is_mouse)       pos = append_prop(pkt, sizeof(pkt), pos, "ID_INPUT_MOUSE=1");
		if (t->is_joystick)    pos = append_prop(pkt, sizeof(pkt), pos, "ID_INPUT_JOYSTICK=1");
		if (t->is_touchscreen) pos = append_prop(pkt, sizeof(pkt), pos, "ID_INPUT_TOUCHSCREEN=1");
	}

	hdr.properties_len = (uint32_t)(pos - sizeof(hdr));
	memcpy(pkt, &hdr, sizeof(hdr));

	struct sockaddr_nl dst;
	memset(&dst, 0, sizeof(dst));
	dst.nl_family = AF_NETLINK;
	dst.nl_groups = 2; /* UDEV_MONITOR_UDEV */
	(void)sendto(tx_sock, pkt, pos, 0, (struct sockaddr *)&dst, sizeof(dst));
}

static int acquire_singleton_lock(void) {
	char lockpath[280];
	int n = snprintf(lockpath, sizeof(lockpath), "%s/baseos-udevd.lock", g_udev_dir);
	if (n < 0 || (size_t)n >= sizeof(lockpath))
		return -1;
	int fd = open(lockpath, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
	if (fd < 0)
		return -1;
	if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
		close(fd);
		return (errno == EWOULDBLOCK) ? 0 : -1;
	}
	return fd;
}

int main(int argc, char **argv) {
	int daemonize = 0;
	int once = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--daemon") == 0) {
			daemonize = 1;
		} else if (strcmp(argv[i], "--once") == 0) {
			once = 1;
		} else {
			fprintf(stderr, "usage: baseos-udevd [--daemon|--once]\n");
			return 2;
		}
	}

	const char *env_sys = getenv("BASEOS_SYS_ROOT");
	if (env_sys && *env_sys)
		g_sys_root = env_sys;
	const char *env_udev = getenv("BASEOS_UDEV_DIR");
	if (env_udev && *env_udev)
		g_udev_dir = env_udev;

	if (mkdir_p_udev() < 0) {
		perror("mkdir udev dir");
		return 1;
	}

	if (once) {
		scan_existing_inputs();
		return 0;
	}

	int lock_fd = acquire_singleton_lock();
	if (lock_fd < 0) {
		perror("lock baseos-udevd");
		return 1;
	}
	if (lock_fd == 0)
		return 0; /* already running */

	int rx = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
	if (rx < 0) {
		perror("socket rx");
		close(lock_fd);
		return 1;
	}
	int bufsize = 256 * 1024;
	(void)setsockopt(rx, SOL_SOCKET, SO_RCVBUFFORCE, &bufsize, sizeof(bufsize));
	struct sockaddr_nl sa;
	memset(&sa, 0, sizeof(sa));
	sa.nl_family = AF_NETLINK;
	sa.nl_groups = 1; /* UDEV_MONITOR_KERNEL */
	if (bind(rx, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("bind netlink");
		close(rx);
		close(lock_fd);
		return 1;
	}

	int tx = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
	if (tx < 0) {
		perror("socket tx");
		close(rx);
		close(lock_fd);
		return 1;
	}

	/* Populate coldplug database before daemonizing so immediate callers see it. */
	scan_existing_inputs();

	if (daemonize) {
		pid_t pid = fork();
		if (pid < 0)
			return 1;
		if (pid > 0)
			_exit(0);
		setsid();
		int devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0) {
			dup2(devnull, 0);
			dup2(devnull, 1);
			dup2(devnull, 2);
			if (devnull > 2)
				close(devnull);
		}
	}

	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);

	char buf[8192];
	while (!g_stop) {
		ssize_t n = recv(rx, buf, sizeof(buf) - 1, 0);
		if (n <= 0) {
			if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
				continue;
			if (n < 0 && errno == ENOBUFS) {
				/* Kernel uevent queue overflowed; reconcile DB from sysfs and keep running. */
				scan_existing_inputs();
				continue;
			}
			break;
		}
		buf[n] = '\0';

		const char *action = NULL, *subsystem = NULL, *devname = NULL;
		int maj = -1, min = -1;
		const char *p = buf;
		const char *end = buf + n;
		const char *first_nul = memchr(p, '\0', (size_t)(end - p));
		if (first_nul)
			p = first_nul + 1;
		while (p < end) {
			size_t slen = strnlen(p, (size_t)(end - p));
			if (strncmp(p, "ACTION=", 7) == 0) action = p + 7;
			else if (strncmp(p, "SUBSYSTEM=", 10) == 0) subsystem = p + 10;
			else if (strncmp(p, "DEVNAME=", 8) == 0) devname = p + 8;
			else if (strncmp(p, "MAJOR=", 6) == 0) maj = atoi(p + 6);
			else if (strncmp(p, "MINOR=", 6) == 0) min = atoi(p + 6);
			p += slen + 1;
		}
		if (!subsystem || strcmp(subsystem, "input") != 0 || !action)
			continue;
		if (maj < 0 || min < 0 || !devname)
			continue;
		const char *base = strrchr(devname, '/');
		base = base ? base + 1 : devname;
		if (!is_handled_input_node(base))
			continue;

		if (strcmp(action, "add") == 0 || strcmp(action, "change") == 0) {
			char evdir[384];
			int en = snprintf(evdir, sizeof(evdir), "%s/class/input/%s",
					  g_sys_root, base);
			if (en < 0 || (size_t)en >= sizeof(evdir))
				continue;
			struct input_tags tags;
			classify_input(evdir, base, &tags);
			uint64_t usec = monotonic_usec();
			write_udev_db(maj, min, usec, &tags);
			broadcast_udev_event(tx, buf, n, usec, &tags);
		} else if (strcmp(action, "remove") == 0) {
			remove_udev_db(maj, min);
			broadcast_udev_event(tx, buf, n, 0, NULL);
		}
	}

	close(rx);
	close(tx);
	close(lock_fd);
	return 0;
}
