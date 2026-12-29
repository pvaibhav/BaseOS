#ifndef BASEOS_EWUB_INPUT_H
#define BASEOS_EWUB_INPUT_H

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "screens.h"

#define EWUB_SELECT_LABEL "GPIO Key Select"
#define EWUB_INPUTS_MAX 16
#define EWUB_BUTTON_A 304
#define EWUB_BUTTON_B 305
#define EWUB_BUTTON_START 311

static uint64_t ewub_now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static int ewub_gpio_held(const char *gpio_path, const char *label) {
	FILE *f = fopen(gpio_path, "re");
	char line[256];
	int held = 0;
	if (!f) return 0;
	while (!held && fgets(line, sizeof line, f)) {
		char direction[4], level[3];
		const char *p = strchr(line, '|');
		if (!p || strncasecmp(++p, label, strlen(label)) != 0) continue;
		p += strlen(label);
		while (isspace((unsigned char)*p)) p++;
		if (*p != ')') continue;
		held = sscanf(p + 1, "%3s %2s", direction, level) == 2 && !strcmp(direction, "in") &&
		       !strcmp(level, "lo");
	}
	fclose(f);
	return held;
}

static int ewub_open_inputs(int fds[EWUB_INPUTS_MAX]) {
	DIR *dir = opendir("/dev/input");
	struct dirent *entry;
	int count = 0;
	if (!dir) return 0;
	while (count < EWUB_INPUTS_MAX && (entry = readdir(dir)) != NULL) {
		if (strncmp(entry->d_name, "event", 5) != 0) continue;
		int fd = openat(dirfd(dir), entry->d_name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) fds[count++] = fd;
	}
	closedir(dir);
	return count;
}

static int ewub_can_answer(const int *fds, int count) {
	for (int i = 0; i < count; i++) {
		uint8_t keys[KEY_MAX / 8 + 1] = {0};
		if (ioctl(fds[i], EVIOCGBIT(EV_KEY, sizeof keys), keys) >= 0 &&
		    keys[EWUB_BUTTON_A / 8] >> EWUB_BUTTON_A % 8 & 1 &&
		    keys[EWUB_BUTTON_B / 8] >> EWUB_BUTTON_B % 8 & 1)
			return 1;
	}
	return 0;
}

static void ewub_close_inputs(const int *fds, int count) {
	for (int i = 0; i < count; i++) close(fds[i]);
}

static enum ewub_key ewub_map_event(const struct input_event *ev) {
	if (ev->type == EV_SYN) return ev->code == SYN_DROPPED ? EWUB_KEY_A_UP : EWUB_KEY_NONE;
	if (ev->type == EV_ABS && ev->code == ABS_HAT0Y) {
		if (ev->value == 0) return EWUB_KEY_NONE;
		return ev->value < 0 ? EWUB_KEY_UP : EWUB_KEY_DOWN;
	}
	if (ev->type != EV_KEY) return EWUB_KEY_NONE;
	if (ev->value == 0) return ev->code == EWUB_BUTTON_A ? EWUB_KEY_A_UP : EWUB_KEY_NONE;
	if (ev->value != 1) return EWUB_KEY_NONE;
	switch (ev->code) {
	case EWUB_BUTTON_A: return EWUB_KEY_A_DOWN;
	case EWUB_BUTTON_B: return EWUB_KEY_B;
	case EWUB_BUTTON_START: return EWUB_KEY_START;
	default: return EWUB_KEY_OTHER;
	}
}

static int ewub_poll_inputs(const int *fds, int count, int timeout_ms, short wanted) {
	struct pollfd polled[EWUB_INPUTS_MAX];
	for (int i = 0; i < count; i++) polled[i] = (struct pollfd){.fd = fds[i], .events = wanted};
	if (poll(polled, (nfds_t)count, timeout_ms) <= 0) return 0;
	for (int i = 0; i < count; i++)
		if (polled[i].revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
	return 1;
}

static int ewub_inputs_lost(const int *fds, int count) {
	return ewub_poll_inputs(fds, count, 0, 0) < 0;
}

static enum ewub_key ewub_read_key(const int *fds, int count, int timeout_ms) {
	uint64_t start = ewub_now_ms();
	for (;;) {
		for (int i = 0; i < count; i++) {
			struct input_event ev;
			ssize_t got;
			while ((got = read(fds[i], &ev, sizeof ev)) == (ssize_t)sizeof ev) {
				enum ewub_key key = ewub_map_event(&ev);
				if (key != EWUB_KEY_NONE) return key;
			}
			if (got >= 0 || (errno != EAGAIN && errno != EINTR)) return EWUB_KEY_A_UP;
		}
		uint64_t waited = ewub_elapsed(start, ewub_now_ms());
		if (waited >= (uint64_t)timeout_ms) return EWUB_KEY_NONE;
		ewub_poll_inputs(fds, count, timeout_ms - (int)waited, POLLIN);
	}
}

static void ewub_discard_inputs(const int *fds, int count) {
	struct input_event ev;
	for (int i = 0; i < count; i++)
		while (read(fds[i], &ev, sizeof ev) == (ssize_t)sizeof ev) continue;
}

#endif
