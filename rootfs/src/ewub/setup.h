#ifndef BASEOS_EWUB_SETUP_H
#define BASEOS_EWUB_SETUP_H

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "state.h"
#include "table.h"

#define EWUB_NODE_WAIT_MS 2000

int ewub_disk_in_use(const char *mounts_path, const char *disk) {
	FILE *f = fopen(mounts_path, "re");
	char *line = NULL;
	size_t cap = 0, len = strlen(disk);
	int used = 0;
	if (!f) return 1;
	while (!used && getline(&line, &cap, f) > 0) {
		if (strncmp(line, disk, len) != 0) continue;
		const char *rest = line + len;
		if (rest[0] == 'p' && isdigit((unsigned char)rest[1]))
			rest += 1 + strspn(rest + 1, "0123456789");
		used = *rest == ' ';
	}
	if (ferror(f)) used = 1;
	free(line);
	fclose(f);
	return used;
}

static int ewub_holds_device(const char *block, dev_t device) {
	char pattern[EWUB_PATH_MAX];
	glob_t found;
	int holds = 0;
	int n = snprintf(pattern, sizeof pattern, "%s*/dev", block);
	if (n < 0 || n >= EWUB_PATH_MAX || glob(pattern, 0, NULL, &found) != 0) return 1;
	for (size_t i = 0; i < found.gl_pathc && !holds; i++) {
		char text[32];
		unsigned major_number, minor_number;
		holds = ewub_read_text(found.gl_pathv[i], text, sizeof text) != 0 ||
		        sscanf(text, "%u:%u", &major_number, &minor_number) != 2 ||
		        makedev(major_number, minor_number) == device;
	}
	globfree(&found);
	return holds;
}

static int ewub_holds_root(void) {
	struct stat root;
	return stat("/", &root) != 0 || ewub_holds_device(ewub_places.block, root.st_dev);
}

static void ewub_node(char out[EWUB_PATH_MAX], int index) {
	snprintf(out, EWUB_PATH_MAX, "%s%d", ewub_places.nodes, index + 1);
}

static int ewub_node_ready(const char *node) {
	struct stat st;
	if (stat(node, &st) != 0) return 0;
#ifdef EWUB_TEST
	if (S_ISREG(st.st_mode)) return 1;
#endif
	return S_ISBLK(st.st_mode);
}

static int ewub_wait_nodes(int count) {
	uint64_t start = ewub_now_ms();
	for (int i = 0; i < count; i++) {
		char node[EWUB_PATH_MAX];
		ewub_node(node, i);
		while (!ewub_node_ready(node)) {
			if (ewub_elapsed(start, ewub_now_ms()) >= EWUB_NODE_WAIT_MS) {
				errno = ETIMEDOUT;
				return -1;
			}
			ewub_sleep_ms(10);
		}
	}
	return 0;
}

static int ewub_reread_partitions(int fd) {
#ifdef EWUB_TEST
	(void)fd;
	return 0;
#else
	return ioctl(fd, BLKRRPART);
#endif
}

static int ewub_setup_failed(const char *step, const char *name) {
	int error = errno;
	ewub_log("setup failed: %s%s%s: %s (errno %d)", step, name ? " " : "", name ? name : "",
	         strerror(error), error);
	errno = error;
	return -1;
}

static int ewub_write_card(const struct ewub_table *want, const char *cid, int marked) {
	const char *step = NULL;
	errno = 0;
	int fd = open(ewub_places.disk, O_RDWR | O_EXCL | O_CLOEXEC);
	if (fd < 0) return ewub_setup_failed("open the card", NULL);
	if (!ewub_same_card(want->sectors, cid))
		step = "the card was changed";
	else if (ewub_write_table(fd, want, marked) != 0)
		step = "write the partition table";
	else if (ewub_reread_partitions(fd) != 0)
		step = "reread the partition table";
	int error = errno;
	if (close(fd) != 0 && !step) {
		step = "close the card";
		error = errno;
	}
	errno = error;
	if (step) return ewub_setup_failed(step, NULL);
	if (ewub_wait_nodes(want->count) != 0)
		return ewub_setup_failed("wait for the partitions", NULL);
	return 0;
}

static int ewub_format(const struct ewub_table *want, const char *cid, int index) {
	const char *name = want->p[index].name;
	char node[EWUB_PATH_MAX], text[32];
	int n = snprintf(text, sizeof text, "FORMATTING %s", name);
	for (int i = 0; i < n; i++) text[i] = (char)toupper((unsigned char)text[i]);
	ewub_pill(text);

	ewub_node(node, index);
	int fd = open(node, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return ewub_setup_failed("open the partition for", name);
	const char *const format[] = {"mkfs.vfat", "-F", "32", "-n", name, node, NULL};
	int result = 0;
	if (!ewub_same_card(want->sectors, cid))
		result = ewub_setup_failed("the card was changed before formatting", name);
	else if (ewub_run(format) != 0)
		result = ewub_setup_failed("format", name);
	else if (fsync(fd) != 0)
		result = ewub_setup_failed("sync after formatting", name);
	close(fd);
	return result;
}

static int ewub_setup_card(const struct ewub_table *want, const char *cid) {
	if (!ewub_same_card(want->sectors, cid))
		return ewub_setup_failed("the card was changed", NULL);
	errno = EBUSY;
	if (ewub_disk_in_use(ewub_places.mounts, ewub_places.disk))
		return ewub_setup_failed("the card is mounted", NULL);
	errno = EBUSY;
	if (ewub_holds_root())
		return ewub_setup_failed("the card may hold the running system", NULL);
	if (ewub_write_card(want, cid, 0) != 0) return -1;
	for (int i = 0; i < want->count; i++)
		if (ewub_format(want, cid, i) != 0) return -1;
	if (ewub_write_card(want, cid, 1) == 0) return 0;
	(void)ewub_write_card(want, cid, 0);
	return -1;
}

#endif
