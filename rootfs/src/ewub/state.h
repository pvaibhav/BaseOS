#ifndef BASEOS_EWUB_STATE_H
#define BASEOS_EWUB_STATE_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"
#include "table.h"

#define EWUB_PATH_MAX 256
#define EWUB_STATE_MAX 512

struct ewub_paths {
	const char *data;
	const char *run;
};

enum ewub_action { EWUB_ORDINARY, EWUB_SETUP, EWUB_PICK, EWUB_LAUNCH };

struct ewub_inputs {
	enum ewub_parse conf;
	int planned;
	int matches;
	int skipped;
	const struct ewub_table *have;
	const char *last;
	int select_held;
	int trial;
};

static int ewub_path(char *out, const char *dir, const char *name, const char *suffix) {
	int n = snprintf(out, EWUB_PATH_MAX, "%s/%s%s", dir, name, suffix);
	return n >= 0 && n < EWUB_PATH_MAX ? 0 : -1;
}

static int ewub_read_state(const char *dir, const char *name, char *out, size_t cap) {
	char path[EWUB_PATH_MAX];
	if (ewub_path(path, dir, name, "") != 0) return -1;
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	ssize_t got = read(fd, out, cap - 1);
	close(fd);
	if (got < 0 || (size_t)got == cap - 1) return -1;
	out[got] = 0;
	return (int)got;
}

static int ewub_sync_dir(const char *dir) {
	int fd = open(dir, O_RDONLY | O_DIRECTORY);
	if (fd < 0) return -1;
	int failed = fsync(fd) != 0;
	return close(fd) != 0 || failed ? -1 : 0;
}

static int ewub_write_state(const char *dir, const char *name, const char *text) {
	char path[EWUB_PATH_MAX], temp[EWUB_PATH_MAX];
	if (ewub_path(path, dir, name, "") != 0 || ewub_path(temp, dir, name, ".tmp") != 0) return -1;
	if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
	int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return -1;
	size_t len = strlen(text);
	int failed = write(fd, text, len) != (ssize_t)len || fsync(fd) != 0;
	if (close(fd) != 0 || failed || rename(temp, path) != 0) {
		unlink(temp);
		return -1;
	}
	return ewub_sync_dir(dir);
}

static int ewub_load_last(const struct ewub_paths *p, char out[EWUB_NAME_MAX + 1]) {
	char text[EWUB_NAME_MAX + 3];
	int len = ewub_read_state(p->data, "last", text, sizeof text);
	if (len < 0) return -1;
	if (len && text[len - 1] == '\n') len--;
	if (!ewub_name_ok(text, (size_t)len)) return -1;
	memcpy(out, text, (size_t)len);
	out[len] = 0;
	return 0;
}

static int ewub_save_last(const struct ewub_paths *p, const char *name) {
	char old[EWUB_NAME_MAX + 1], text[EWUB_NAME_MAX + 2];
	if (ewub_load_last(p, old) == 0 && !strcmp(old, name)) return 0;
	int n = snprintf(text, sizeof text, "%s\n", name);
	if (n < 0 || (size_t)n >= sizeof text) return -1;
	return ewub_write_state(p->data, "last", text);
}

static int ewub_publish(const struct ewub_paths *p, const char *node, const char *cid) {
	char text[EWUB_STATE_MAX];
	int n = snprintf(text, sizeof text, "%s %s\n", node, cid);
	if (n < 0 || (size_t)n >= sizeof text) return -1;
	if (ewub_write_state(p->run, "partition", text) == 0) return 0;
	char path[EWUB_PATH_MAX];
	int error = errno;
	if (ewub_path(path, p->run, "partition", "") == 0) unlink(path);
	errno = error;
	return -1;
}

static enum ewub_action ewub_decide(const struct ewub_inputs *in, int *index) {
	if (in->conf == EWUB_OK && in->planned && !in->matches && !in->skipped && !in->trial)
		return EWUB_SETUP;
	if (!in->have->marked) return EWUB_ORDINARY;

	int last = -1;
	for (int i = 0; in->last && i < in->have->count; i++)
		if (!strcmp(in->last, in->have->p[i].name)) last = i;
	*index = last < 0 ? 0 : last;
	if (in->have->count == 1 || in->trial) return EWUB_LAUNCH;
	return in->select_held || last < 0 ? EWUB_PICK : EWUB_LAUNCH;
}

#endif
