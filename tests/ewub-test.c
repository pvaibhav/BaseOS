#define _DEFAULT_SOURCE

#include <assert.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/stat.h>

#include "ewub/config.h"
#include "ewub/input.h"
#include "ewub/screens.h"
#include "ewub/state.h"
#include "ewub/table.h"

#define main ewub_main
#include "ewub.c"
#undef main

#define CARD_128 249737216ULL
#define CARD_64 124735488ULL
#define CARD_8 16777216ULL

static struct ewub_config parse_ok(const char *text) {
	struct ewub_config c;
	char why[128] = "";
	assert(ewub_parse_config(text, &c, why, sizeof why) == EWUB_OK);
	return c;
}

static struct ewub_table plan_ok(const char *text, uint64_t sectors) {
	struct ewub_config c = parse_ok(text);
	struct ewub_table t;
	char why[128] = "";
	assert(ewub_plan(&c, sectors, &t, why, sizeof why) == 0);
	return t;
}

static void test_parse_valid(void) {
	struct ewub_config c = parse_ok("hostname=x\ntf2_frontends=NextUI:64G, Slot:16G, spruceOS:rest\n");
	assert(c.count == 3);
	assert(!strcmp(c.e[0].name, "NextUI") && c.e[0].gib == 64);
	assert(!strcmp(c.e[1].name, "Slot") && c.e[1].gib == 16);
	assert(!strcmp(c.e[2].name, "spruceOS") && c.e[2].gib == 0);

	c = parse_ok("tf2_frontends=a_b-c012345:1G,B:1G,C:1G,D:1G,E:1G,F:1G,G:rest");
	assert(c.count == 7);
	assert(!strcmp(c.e[0].name, "a_b-c012345"));
}

static void test_parse_windows_file(void) {
	struct ewub_config c = parse_ok("tf2_frontends = A:1G , B:2g # note\r");
	assert(c.count == 2);
	assert(!strcmp(c.e[0].name, "A") && c.e[0].gib == 1);
	assert(!strcmp(c.e[1].name, "B") && c.e[1].gib == 2);
	c = parse_ok("\r\n  tf2_frontends=A:3G\r\nmdns=false\r\n");
	assert(c.count == 1 && c.e[0].gib == 3);
	c = parse_ok("\xEF\xBB\xBF" "tf2_frontends=A:3G\r\n");
	assert(c.count == 1 && c.e[0].gib == 3);
}

static void test_parse_last_line_wins(void) {
	struct ewub_config c = parse_ok("tf2_frontends=A:1G\ntf2_frontends=B:2G\n");
	char why[128] = "";
	assert(c.count == 1);
	assert(!strcmp(c.e[0].name, "B") && c.e[0].gib == 2);
	assert(ewub_parse_config("tf2_frontends=A:1G\ntf2_frontends=\n", &c, why, sizeof why) == EWUB_INVALID);
}

static void test_parse_absent(void) {
	const char *texts[] = {"", "# tf2_frontends=A:1G", "  # tf2_frontends=A:1G\n", "mytf2_frontends=A:1G",
	                       "tf2_frontends", "frontends=A:1G", "hostname=x\n"};
	for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) {
		struct ewub_config c;
		char why[128] = "";
		assert(ewub_parse_config(texts[i], &c, why, sizeof why) == EWUB_ABSENT);
	}
}

static void test_parse_invalid(void) {
	const char *values[] = {
		"", "A", "A:", ":1G", "A:0G", "A:1", "A:1.5G", "A:-1G", "A:G", "A:1GB",
		"A:99999999999999999999G", "A:18446744073709551617G", "twelve-chars:1G", "a b:1G",
		"a/b:1G", "A:1G,a:1G", "A:rest,B:1G", "A:rest,B:rest", "A:1G,,B:1G", "A:1G,",
		"A:1G,B:1G,C:1G,D:1G,E:1G,F:1G,G:1G,H:1G",
	};
	for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
		char text[128];
		struct ewub_config c;
		char why[128] = "";
		snprintf(text, sizeof text, "tf2_frontends=%s\n", values[i]);
		if (ewub_parse_config(text, &c, why, sizeof why) != EWUB_INVALID || !why[0]) {
			fprintf(stderr, "accepted: %s\n", values[i]);
			assert(0);
		}
	}
}

static void test_plan(void) {
	struct ewub_table t = plan_ok("tf2_frontends=NextUI:64G,Slot:16G,spruceOS:rest", CARD_128);
	assert(t.count == 3 && t.sectors == CARD_128 && !t.marked);
	assert(!strcmp(t.p[0].name, "NextUI") && !strcmp(t.p[2].name, "spruceOS"));
	assert(t.p[0].start == 2048);
	for (int i = 0; i < t.count; i++) {
		assert(t.p[i].start % 2048 == 0);
		if (i) assert(t.p[i].start == t.p[i - 1].end + 1);
	}
	assert(t.p[0].end - t.p[0].start + 1 == 64 * EWUB_GIB_SECTORS);
	assert(t.p[1].end - t.p[1].start + 1 == 16 * EWUB_GIB_SECTORS);
	assert(t.p[2].end <= CARD_128 - 34);
	assert(CARD_128 - 34 - t.p[2].end < 2048);

	t = plan_ok("tf2_frontends=A:59G", CARD_64);
	assert(t.p[0].end - t.p[0].start + 1 == 59 * EWUB_GIB_SECTORS);
}

static void plan_fails(const char *text, uint64_t sectors, const char *size) {
	struct ewub_config c = parse_ok(text);
	struct ewub_table t;
	char why[128] = "";
	assert(ewub_plan(&c, sectors, &t, why, sizeof why) == -1);
	assert(strstr(why, size));
}

static void test_plan_too_big(void) {
	plan_fails("tf2_frontends=A:64G", CARD_64, "59 GiB");
	plan_fails("tf2_frontends=A:59G,B:rest", CARD_64, "59 GiB");
	plan_fails("tf2_frontends=A:30G,B:30G", CARD_64, "59 GiB");
	plan_fails("tf2_frontends=A:8796093022208G", CARD_64, "59 GiB");
	plan_fails("tf2_frontends=A:18446744073709551615G", CARD_64, "59 GiB");
	plan_fails("tf2_frontends=A:rest", 100, "0 GiB");
	plan_fails("tf2_frontends=A:1G", 0, "0 GiB");
}

static int temp_card(uint64_t sectors) {
	char path[] = "/tmp/ewub-card.XXXXXX";
	int fd = mkstemp(path);
	assert(fd >= 0);
	assert(unlink(path) == 0);
	assert(ftruncate(fd, (off_t)(sectors * SECTOR)) == 0);
	return fd;
}

static void test_roundtrip(void) {
	struct ewub_table want = plan_ok("tf2_frontends=NextUI:2G,Slot:1G,spruceOS:rest", CARD_8);
	struct ewub_table have;
	int fd = temp_card(CARD_8);

	assert(ewub_write_table(fd, &want, 1) == 0);
	assert(ewub_read_table(fd, CARD_8, &have) == 0);
	assert(have.marked == 1 && have.count == 3 && have.sectors == CARD_8);
	for (int i = 0; i < 3; i++) {
		assert(!strcmp(have.p[i].name, want.p[i].name));
		assert(have.p[i].start == want.p[i].start && have.p[i].end == want.p[i].end);
	}
	assert(ewub_matches(&want, &have) == 1);

	uint8_t mbr[SECTOR], primary[SECTOR], backup[SECTOR];
	static uint8_t first[EWUB_TABLE_BYTES], second[EWUB_TABLE_BYTES];
	assert(pread(fd, mbr, SECTOR, 0) == SECTOR);
	assert(mbr[450] == 0xEE && mbr[510] == 0x55 && mbr[511] == 0xAA);
	assert(gpt_rd32(mbr + 454) == 1 && gpt_rd32(mbr + 458) == CARD_8 - 1);
	assert(pread(fd, primary, SECTOR, SECTOR) == SECTOR);
	assert(pread(fd, backup, SECTOR, (CARD_8 - 1) * SECTOR) == SECTOR);
	assert(!memcmp(primary + 56, "EWUBv1", 6));
	assert(!memcmp(primary + 56, backup + 56, 16));
	assert(gpt_rd64(backup + 72) == CARD_8 - 33);
	assert(pread(fd, first, sizeof first, 2 * SECTOR) == (ssize_t)sizeof first);
	assert(pread(fd, second, sizeof second, (CARD_8 - 33) * SECTOR) == (ssize_t)sizeof second);
	assert(!memcmp(first, second, sizeof first));
	assert(memcmp(first + 16, first + ENTRY_SIZE + 16, 16));

	assert(ewub_write_table(fd, &want, 0) == 0);
	assert(ewub_read_table(fd, CARD_8, &have) == 0);
	assert(have.marked == 0);
	assert(ewub_matches(&want, &have) == 0);
	close(fd);
}

static void test_match_differs(void) {
	struct ewub_table want = plan_ok("tf2_frontends=A:2G,B:1G", CARD_8);
	struct ewub_table have = want;
	have.marked = 1;
	assert(ewub_matches(&want, &have) == 1);

	const char *others[] = {"tf2_frontends=A:2G,C:1G", "tf2_frontends=a:2G,B:1G", "tf2_frontends=B:1G,A:2G",
	                        "tf2_frontends=A:2G,B:2G", "tf2_frontends=A:2G", "tf2_frontends=A:2G,B:1G,C:1G"};
	for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
		struct ewub_table other = plan_ok(others[i], CARD_8);
		assert(ewub_matches(&other, &have) == 0);
	}
}

static void reseal(int fd) {
	static uint8_t entries[EWUB_TABLE_BYTES];
	uint8_t header[SECTOR];
	assert(pread(fd, header, SECTOR, SECTOR) == SECTOR);
	assert(pread(fd, entries, sizeof entries, 2 * SECTOR) == (ssize_t)sizeof entries);
	gpt_wr32(header + 88, gpt_crc32(entries, sizeof entries));
	gpt_wr32(header + 16, 0);
	gpt_wr32(header + 16, gpt_crc32(header, 92));
	assert(pwrite(fd, header, SECTOR, SECTOR) == SECTOR);
}

static int marked_card(void) {
	struct ewub_table t = plan_ok("tf2_frontends=A:2G,B:1G", CARD_8);
	int fd = temp_card(CARD_8);
	assert(ewub_write_table(fd, &t, 1) == 0);
	return fd;
}

static void flip(int fd, off_t at) {
	uint8_t b;
	assert(pread(fd, &b, 1, at) == 1);
	b ^= 1;
	assert(pwrite(fd, &b, 1, at) == 1);
}

static void damaged_entry(off_t at, const void *bytes, size_t n) {
	struct ewub_table have;
	int fd = marked_card();
	assert(pwrite(fd, bytes, n, 2 * SECTOR + at) == (ssize_t)n);
	reseal(fd);
	assert(ewub_read_table(fd, CARD_8, &have) == -1);
	assert(have.marked == 0 && have.count == 0);
	close(fd);
}

static void test_damaged(void) {
	struct ewub_table have;

	int fd = marked_card();
	reseal(fd);
	assert(ewub_read_table(fd, CARD_8, &have) == 0);
	flip(fd, SECTOR + 40);
	assert(ewub_read_table(fd, CARD_8, &have) == -1);
	close(fd);

	fd = marked_card();
	flip(fd, 2 * SECTOR + 16);
	assert(ewub_read_table(fd, CARD_8, &have) == -1);
	close(fd);

	fd = temp_card(CARD_8);
	assert(ewub_read_table(fd, CARD_8, &have) == -1);
	close(fd);

	fd = temp_card(1);
	assert(ewub_read_table(fd, CARD_8, &have) == -1);
	close(fd);

	uint8_t le[8];
	gpt_wr64(le, CARD_8 - 33);
	damaged_entry(ENTRY_SIZE + GPT_E_END, le, sizeof le);
	gpt_wr64(le, 2048);
	damaged_entry(ENTRY_SIZE + GPT_E_START, le, sizeof le);
	gpt_wr64(le, 33);
	damaged_entry(GPT_E_START, le, sizeof le);
	damaged_entry(GPT_E_NAME, "/", 1);
	damaged_entry(GPT_E_NAME + 1, "\1", 1);
	damaged_entry(GPT_E_NAME, "\0", 1);
	damaged_entry(GPT_E_NAME, "b", 1);
	damaged_entry(GPT_E_NAME + 2, "x\0x\0x\0x\0x\0x\0x\0x\0x\0x\0x\0", 22);
	static const uint8_t none[ENTRY_SIZE];
	damaged_entry(0, none, sizeof none);
}

static int damaged_header(int marked, off_t at, const void *bytes, size_t n, size_t entries,
                          size_t sealed) {
	static uint8_t table[2 * EWUB_TABLE_BYTES];
	uint8_t header[SECTOR];
	struct ewub_table t = plan_ok("tf2_frontends=A:2G,B:1G", CARD_8), have;
	int fd = temp_card(CARD_8 + 64);
	assert(ewub_write_table(fd, &t, marked) == 0);
	assert(pread(fd, header, SECTOR, SECTOR) == SECTOR);
	memcpy(header + at, bytes, n);
	off_t table_at = (off_t)(gpt_rd64(header + 72) * SECTOR);
	assert(entries <= sizeof table);
	assert(pread(fd, table, entries, table_at) == (ssize_t)entries);
	gpt_wr32(header + 88, gpt_crc32(table, entries));
	gpt_wr32(header + 16, 0);
	gpt_wr32(header + 16, gpt_crc32(header, sealed));
	assert(pwrite(fd, header, SECTOR, SECTOR) == SECTOR);
	int result = ewub_read_table(fd, CARD_8, &have);
	assert(result == 0 ? have.marked == marked : have.marked == 0 && have.count == 0);
	close(fd);
	return result;
}

static int header_u32(off_t at, uint32_t value, size_t entries, size_t sealed) {
	uint8_t le[4];
	gpt_wr32(le, value);
	return damaged_header(0, at, le, sizeof le, entries, sealed);
}

static int header_u64(int marked, off_t at, uint64_t value) {
	uint8_t le[8];
	gpt_wr64(le, value);
	return damaged_header(marked, at, le, sizeof le, EWUB_TABLE_BYTES, 92);
}

static void test_reader_guards(void) {
	assert(header_u32(12, 92, EWUB_TABLE_BYTES, 92) == 0);
	assert(header_u32(12, SECTOR, EWUB_TABLE_BYTES, SECTOR) == 0);
	assert(header_u32(12, 91, EWUB_TABLE_BYTES, 91) == -1);
	assert(header_u32(12, SECTOR + 1, EWUB_TABLE_BYTES, SECTOR) == -1);

	assert(header_u32(80, 127, 127 * ENTRY_SIZE, 92) == 0);
	assert(header_u32(80, 0, 0, 92) == -1);
	assert(header_u32(80, 129, 129 * ENTRY_SIZE, 92) == -1);
	assert(header_u32(84, 256, EWUB_TABLE_BYTES, 92) == -1);

	assert(header_u64(0, 72, 3) == 0);
	uint8_t first_sector[12] = {0};
	gpt_wr32(first_sector + 8, 4);
	assert(damaged_header(0, 72, first_sector, sizeof first_sector, SECTOR, 92) == -1);
	assert(header_u64(0, 72, CARD_8 - 32) == 0);
	assert(header_u64(0, 72, CARD_8 - 31) == -1);

	assert(header_u64(1, 24, 1) == 0);
	assert(header_u64(1, 24, 2) == -1);
	assert(header_u64(1, 24, CARD_8 - 1) == -1);
}

static int with_mbr(const uint8_t *mbr) {
	struct ewub_table have;
	int fd = marked_card();
	assert(pwrite(fd, mbr, SECTOR, 0) == SECTOR);
	int result = ewub_read_table(fd, CARD_8, &have);
	assert(have.marked == (result == 0) && have.count == (result == 0 ? 2 : 0));
	close(fd);
	return result;
}

static void test_reader_mbr(void) {
	uint8_t mbr[SECTOR] = {0};
	assert(with_mbr(mbr) == -1);
	mbr[510] = 0x55;
	mbr[511] = 0xAA;
	mbr[446 + 4] = 0x0C;
	assert(with_mbr(mbr) == -1);
	mbr[446 + 3 * 16 + 4] = 0xEE;
	assert(with_mbr(mbr) == 0);
	mbr[510] = 0;
	assert(with_mbr(mbr) == -1);
	mbr[510] = 0x55;
	mbr[511] = 0;
	assert(with_mbr(mbr) == -1);
}

static void test_reader_counts(void) {
	struct ewub_table t = {.sectors = CARD_8}, have;
	int fd = temp_card(CARD_8);
	assert(ewub_write_table(fd, &t, 1) == 0);
	assert(ewub_read_table(fd, CARD_8, &have) == -1 && !have.marked);

	for (int i = 0; i < EWUB_MAX; i++) {
		snprintf(t.p[i].name, sizeof t.p[i].name, "N%d", i);
		t.p[i].start = 2048 + (uint64_t)i * 2048;
		t.p[i].end = t.p[i].start + 2047;
	}
	t.count = EWUB_MAX;
	assert(ewub_write_table(fd, &t, 1) == 0);
	assert(ewub_read_table(fd, CARD_8, &have) == 0 && have.marked && have.count == 7);

	uint8_t entry[ENTRY_SIZE];
	assert(pread(fd, entry, sizeof entry, 2 * SECTOR + 6 * ENTRY_SIZE) == ENTRY_SIZE);
	gpt_wr64(entry + GPT_E_START, 2048 + 7 * 2048);
	gpt_wr64(entry + GPT_E_END, 2048 + 8 * 2048 - 1);
	entry[GPT_E_NAME + 2] = '7';
	assert(pwrite(fd, entry, sizeof entry, 2 * SECTOR + 7 * ENTRY_SIZE) == ENTRY_SIZE);
	reseal(fd);
	assert(ewub_read_table(fd, CARD_8, &have) == -1 && !have.marked && !have.count);
	close(fd);
}

static char test_root[] = "/tmp/ewub-unit.XXXXXX";

static int removed(const char *path, const struct stat *st, int type, struct FTW *ftw) {
	(void)st, (void)type, (void)ftw;
	return remove(path);
}

struct state_dirs {
	char root[48], data[64], run[64];
	struct ewub_paths paths;
};

static void state_dirs(struct state_dirs *d) {
	snprintf(d->root, sizeof d->root, "%s/state.XXXXXX", test_root);
	assert(mkdtemp(d->root));
	snprintf(d->data, sizeof d->data, "%s/data", d->root);
	snprintf(d->run, sizeof d->run, "%s/run", d->root);
	d->paths.data = d->data;
	d->paths.run = d->run;
}

static void put_file(const char *dir, const char *name, const char *text) {
	char path[128];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	FILE *f = fopen(path, "w");
	assert(f);
	assert(fputs(text, f) >= 0);
	assert(fclose(f) == 0);
}

static void file_is(const char *dir, const char *name, const char *text) {
	char path[128], got[512];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	FILE *f = fopen(path, "r");
	assert(f);
	size_t n = fread(got, 1, sizeof got - 1, f);
	got[n] = 0;
	fclose(f);
	assert(!strcmp(got, text));
}

static ino_t inode_of(const char *dir, const char *name) {
	char path[128];
	struct stat st;
	snprintf(path, sizeof path, "%s/%s", dir, name);
	assert(stat(path, &st) == 0);
	return st.st_ino;
}

static void test_last(void) {
	struct state_dirs d;
	char name[EWUB_NAME_MAX + 1];
	state_dirs(&d);

	assert(ewub_load_last(&d.paths, name) == -1);
	assert(ewub_save_last(&d.paths, "spruceOS") == 0);
	assert(ewub_load_last(&d.paths, name) == 0 && !strcmp(name, "spruceOS"));
	ino_t first = inode_of(d.data, "last");
	assert(ewub_save_last(&d.paths, "spruceOS") == 0);
	assert(inode_of(d.data, "last") == first);
	assert(ewub_save_last(&d.paths, "a_b-c012345") == 0);
	assert(ewub_load_last(&d.paths, name) == 0 && !strcmp(name, "a_b-c012345"));

	put_file(d.data, "last", "Slot");
	assert(ewub_load_last(&d.paths, name) == 0 && !strcmp(name, "Slot"));
	const char *bad[] = {"", "\n", "twelve-chars\n", "twelve-chars", "a b\n", "a/b\n",
	                     "Slot\nSlot\n"};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		put_file(d.data, "last", bad[i]);
		assert(ewub_load_last(&d.paths, name) == -1);
	}
}

static void test_failed_write(void) {
	struct state_dirs d;
	char path[128];
	struct rlimit old, none;
	state_dirs(&d);
	assert(ewub_save_last(&d.paths, "Slot") == 0);

	assert(signal(SIGXFSZ, SIG_IGN) != SIG_ERR);
	assert(getrlimit(RLIMIT_FSIZE, &old) == 0);
	none = old;
	none.rlim_cur = 0;
	assert(setrlimit(RLIMIT_FSIZE, &none) == 0);
	int result = ewub_save_last(&d.paths, "NextUI");
	assert(setrlimit(RLIMIT_FSIZE, &old) == 0);

	assert(result == -1);
	file_is(d.data, "last", "Slot\n");
	snprintf(path, sizeof path, "%s/last.tmp", d.data);
	assert(access(path, F_OK) == -1);
}

static void test_publish(void) {
	struct state_dirs d;
	state_dirs(&d);

	assert(ewub_publish(&d.paths, "/dev/mmcblk1p2", "abcd") == 0);
	file_is(d.run, "partition", "/dev/mmcblk1p2 abcd\n");
}

static void decides(struct ewub_inputs in, enum ewub_action action, int index) {
	int got = -1;
	assert(ewub_decide(&in, &got) == action);
	assert(got == index);
}

static void test_decide(void) {
	struct ewub_table card = plan_ok("tf2_frontends=NextUI:2G,Slot:1G,spruceOS:rest", CARD_8);
	struct ewub_table single = plan_ok("tf2_frontends=NextUI:rest", CARD_8);
	struct ewub_table blank = {0};
	card.marked = single.marked = 1;

	struct ewub_inputs base = {
		.conf = EWUB_OK, .planned = 1, .matches = 1, .have = &card, .last = "Slot"};
	struct ewub_inputs in = base;
	decides(in, EWUB_LAUNCH, 1);

	in.select_held = 1;
	decides(in, EWUB_PICK, 1);

	in = base;
	in.last = NULL;
	decides(in, EWUB_PICK, 0);

	in.last = "Gone";
	decides(in, EWUB_PICK, 0);

	in = base;
	in.select_held = 1;
	in.trial = 1;
	decides(in, EWUB_LAUNCH, 1);

	in = base;
	in.last = NULL;
	in.trial = 1;
	decides(in, EWUB_LAUNCH, 0);

	in = base;
	in.have = &single;
	in.last = NULL;
	in.select_held = 1;
	decides(in, EWUB_LAUNCH, 0);

	struct ewub_inputs changed = base;
	changed.matches = 0;
	decides(changed, EWUB_SETUP, -1);

	in = changed;
	in.skipped = 1;
	decides(in, EWUB_LAUNCH, 1);

	in = changed;
	in.trial = 1;
	decides(in, EWUB_LAUNCH, 1);

	in = changed;
	in.conf = EWUB_INVALID;
	decides(in, EWUB_LAUNCH, 1);

	in = changed;
	in.planned = 0;
	decides(in, EWUB_LAUNCH, 1);

	struct ewub_inputs unmarked = {.conf = EWUB_ABSENT, .have = &blank};
	decides(unmarked, EWUB_ORDINARY, -1);

	unmarked.conf = EWUB_OK;
	unmarked.planned = 1;
	decides(unmarked, EWUB_SETUP, -1);

	unmarked.skipped = 1;
	decides(unmarked, EWUB_ORDINARY, -1);

	unmarked.skipped = 0;
	unmarked.trial = 1;
	decides(unmarked, EWUB_ORDINARY, -1);
}

static struct ewub_picker picker_at(const struct ewub_table *t, int selected) {
	return (struct ewub_picker){.table = t, .selected = selected, .idle_since = 0};
}

static void test_picker_moves(void) {
	struct ewub_table t = plan_ok("tf2_frontends=A:1G,B:1G,C:rest", CARD_64);
	struct ewub_picker p = picker_at(&t, 2);
	assert(ewub_picker_step(&p, EWUB_KEY_DOWN, 1) == -1);
	assert(p.selected == 0 && p.dirty);
	p.dirty = 0;
	assert(ewub_picker_step(&p, EWUB_KEY_UP, 2) == -1);
	assert(p.selected == 2 && p.dirty);
	p.dirty = 0;
	assert(ewub_picker_step(&p, EWUB_KEY_UP, 3) == -1);
	assert(p.selected == 1 && p.dirty);
	p.dirty = 0;
	assert(ewub_picker_step(&p, EWUB_KEY_NONE, 4) == -1);
	assert(p.selected == 1 && !p.dirty);
}

static void test_picker_start(void) {
	struct ewub_table t = plan_ok("tf2_frontends=A:1G,B:1G,C:rest", CARD_64);
	struct ewub_picker p = picker_at(&t, 1);
	assert(ewub_picker_step(&p, EWUB_KEY_A_DOWN, 1) == 1);
	assert(ewub_picker_step(&p, EWUB_KEY_START, 2) == 1);
	assert(ewub_picker_step(&p, EWUB_KEY_A_UP, 3) == -1);
	assert(ewub_picker_step(&p, EWUB_KEY_B, 4) == -1);
	assert(ewub_picker_step(&p, EWUB_KEY_OTHER, 5) == -1);
}

static void test_picker_held_a(void) {
	struct ewub_table t = plan_ok("tf2_frontends=A:1G,B:rest", CARD_64);
	struct ewub_picker p = picker_at(&t, 0);
	assert(ewub_picker_step(&p, EWUB_KEY_A_UP, 1) == -1);
}

static void test_picker_idle(void) {
	static const enum ewub_key keys[] = {EWUB_KEY_UP, EWUB_KEY_DOWN, EWUB_KEY_A_UP, EWUB_KEY_B,
	                                     EWUB_KEY_OTHER};
	struct ewub_table t = plan_ok("tf2_frontends=A:1G,B:1G,C:rest", CARD_64);
	struct ewub_picker p = picker_at(&t, 1);
	assert(ewub_picker_step(&p, EWUB_KEY_NONE, 119999) == -1);
	assert(ewub_picker_step(&p, EWUB_KEY_NONE, 120000) == 1);

	for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
		p = picker_at(&t, 1);
		assert(ewub_picker_step(&p, keys[i], 100000) == -1);
		assert(ewub_picker_step(&p, EWUB_KEY_NONE, 219999) == -1);
		assert(ewub_picker_step(&p, EWUB_KEY_NONE, 220000) == p.selected);
	}
}

static void test_picker_clock_back(void) {
	struct ewub_table t = plan_ok("tf2_frontends=A:1G,B:rest", CARD_64);
	struct ewub_picker p = picker_at(&t, 1);
	p.idle_since = 5000;
	assert(ewub_picker_step(&p, EWUB_KEY_NONE, 4999) == -1);
	assert(ewub_picker_step(&p, EWUB_KEY_NONE, 0) == -1);
}

static void test_setup_hold(void) {
	struct ewub_setup s = {0};
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 1000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 3999) == EWUB_SETUP_WAIT);
	assert(s.steps == EWUB_HOLD_STEPS - 1);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 4000) == EWUB_SETUP_ERASE);
	assert(s.steps == EWUB_HOLD_STEPS);

	s = (struct ewub_setup){0};
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 1000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 2900) == EWUB_SETUP_WAIT);
	s.dirty = 0;
	assert(ewub_setup_step(&s, EWUB_KEY_A_UP, 3000) == EWUB_SETUP_WAIT);
	assert(s.steps == 0 && s.dirty);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 4500) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 5000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 7999) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 8000) == EWUB_SETUP_ERASE);

	s = (struct ewub_setup){0};
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 1000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_A_UP, 4500) == EWUB_SETUP_WAIT);

	s = (struct ewub_setup){0};
	assert(ewub_setup_step(&s, EWUB_KEY_A_UP, 1000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 9000) == EWUB_SETUP_WAIT);
}

static void test_setup_queued_release(void) {
	struct ewub_setup s = {0};
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 1000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_OTHER, 4500) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_A_UP, 4500) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 4500) == EWUB_SETUP_WAIT);
}

static void test_setup_skip(void) {
	struct ewub_setup s = {0};
	assert(ewub_setup_step(&s, EWUB_KEY_B, 1) == EWUB_SETUP_SKIP);

	s = (struct ewub_setup){0};
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 1000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_B, 4000) == EWUB_SETUP_SKIP);
}

static void test_setup_waits(void) {
	struct ewub_setup s = {0};
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 30000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 86400000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_OTHER, 86400001) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 86400002) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 86403001) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 86403002) == EWUB_SETUP_ERASE);
}

static void test_setup_dirty(void) {
	struct ewub_setup s = {0};
	enum ewub_setup_result result = ewub_setup_step(&s, EWUB_KEY_A_DOWN, 1000);
	int redraws = s.dirty;
	for (uint64_t now = 1001; result == EWUB_SETUP_WAIT; now++) {
		s.dirty = 0;
		result = ewub_setup_step(&s, EWUB_KEY_NONE, now);
		redraws += s.dirty;
	}
	assert(result == EWUB_SETUP_ERASE);
	assert(redraws == EWUB_HOLD_STEPS);
}

static void test_setup_clock_back(void) {
	struct ewub_setup s = {0};
	assert(ewub_setup_step(&s, EWUB_KEY_A_DOWN, 5000) == EWUB_SETUP_WAIT);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 4999) == EWUB_SETUP_WAIT);
	assert(s.steps == 0);
	assert(ewub_setup_step(&s, EWUB_KEY_NONE, 0) == EWUB_SETUP_WAIT);
}

static int gpio_line(const char *line) {
	struct state_dirs d;
	char path[128];
	state_dirs(&d);
	put_file(d.root, "gpio", line);
	snprintf(path, sizeof path, "%s/gpio", d.root);
	return ewub_gpio_held(path, EWUB_SELECT_LABEL);
}

static void test_gpio(void) {
	assert(gpio_line(" gpio-5   (                    |GPIO Key Select     ) in  lo\n") == 1);
	assert(gpio_line(" gpio-5   (                    |GPIO Key select     ) in  lo    \n") == 1);
	assert(gpio_line(" gpio-4   (                    |GPIO Key Menu       ) in  hi\n"
	                 " gpio-5   (                    |GPIO Key Select     ) in  lo\n") == 1);
	assert(gpio_line(" gpio-5   (                    |GPIO Key Select     ) in  hi\n") == 0);
	assert(gpio_line(" gpio-5   (                    |GPIO Key select     ) in  hi    \n") == 0);
	assert(gpio_line(" gpio-5   (                    |GPIO Key Select     ) out lo\n") == 0);
	assert(gpio_line(" gpio-5   (                    |GPIO Key Select LED ) in  lo\n") == 0);
	assert(gpio_line(" gpio-4   (                    |GPIO Key Menu       ) in  lo\n") == 0);
	assert(gpio_line("") == 0);
	assert(ewub_gpio_held("/nonexistent/gpio", EWUB_SELECT_LABEL) == 0);
}

static enum ewub_key mapped(int type, int code, int value) {
	struct input_event ev = {.type = (uint16_t)type, .code = (uint16_t)code, .value = value};
	return ewub_map_event(&ev);
}

static void test_map_event(void) {
	assert(mapped(EV_KEY, 304, 1) == EWUB_KEY_A_DOWN);
	assert(mapped(EV_KEY, 304, 0) == EWUB_KEY_A_UP);
	assert(mapped(EV_KEY, 304, 2) == EWUB_KEY_NONE);
	assert(mapped(EV_KEY, 305, 1) == EWUB_KEY_B);
	assert(mapped(EV_KEY, 305, 0) == EWUB_KEY_NONE);
	assert(mapped(EV_KEY, 311, 1) == EWUB_KEY_START);
	assert(mapped(EV_KEY, 311, 2) == EWUB_KEY_NONE);
	assert(mapped(EV_KEY, 310, 1) == EWUB_KEY_OTHER);
	assert(mapped(EV_KEY, 310, 0) == EWUB_KEY_NONE);
	assert(mapped(EV_ABS, ABS_HAT0Y, -1) == EWUB_KEY_UP);
	assert(mapped(EV_ABS, ABS_HAT0Y, 1) == EWUB_KEY_DOWN);
	assert(mapped(EV_ABS, ABS_HAT0Y, 0) == EWUB_KEY_NONE);
	assert(mapped(EV_ABS, ABS_X, 1) == EWUB_KEY_NONE);
	assert(mapped(EV_SYN, SYN_REPORT, 0) == EWUB_KEY_NONE);
	assert(mapped(EV_SYN, SYN_DROPPED, 0) == EWUB_KEY_A_UP);
}

static void queue(int fd, int type, int code, int value) {
	struct input_event ev = {.type = (uint16_t)type, .code = (uint16_t)code, .value = value};
	assert(write(fd, &ev, sizeof ev) == (ssize_t)sizeof ev);
}

static void test_read_key(void) {
	int first[2], second[2];
	assert(pipe(first) == 0 && pipe(second) == 0);
	int fds[2] = {first[0], second[0]};
	for (int i = 0; i < 2; i++) assert(fcntl(fds[i], F_SETFL, O_NONBLOCK) == 0);

	assert(ewub_read_key(fds, 2, 0) == EWUB_KEY_NONE);
	queue(first[1], EV_SYN, SYN_REPORT, 0);
	queue(first[1], EV_KEY, 304, 2);
	queue(first[1], EV_KEY, 304, 0);
	queue(second[1], EV_SYN, SYN_REPORT, 0);
	queue(second[1], EV_KEY, 305, 1);
	assert(ewub_read_key(fds, 2, 0) == EWUB_KEY_A_UP);
	assert(ewub_read_key(fds, 2, 0) == EWUB_KEY_B);
	uint64_t before = ewub_now_ms();
	queue(first[1], EV_SYN, SYN_REPORT, 0);
	assert(ewub_read_key(fds, 2, 50) == EWUB_KEY_NONE);
	assert(ewub_now_ms() - before >= 50);

	assert(ewub_inputs_lost(fds, 2) == 0);
	assert(close(second[1]) == 0);
	assert(ewub_inputs_lost(fds, 2) == 1);
	assert(ewub_read_key(fds, 2, 1000) == EWUB_KEY_A_UP);
}

static int in_use(const char *mounts) {
	struct state_dirs d;
	char path[128];
	state_dirs(&d);
	put_file(d.root, "mounts", mounts);
	snprintf(path, sizeof path, "%s/mounts", d.root);
	return ewub_disk_in_use(path, "/dev/mmcblk1");
}

static void test_disk_in_use(void) {
	static const char others[] = "proc /proc proc rw 0 0\n/dev/mmcblk0p7 /mnt/system vfat ro 0 0\n";
	char text[256];
	assert(in_use(others) == 0);
	assert(in_use("/dev/mmcblk10p1 /mnt/x vfat rw 0 0\n") == 0);
	assert(in_use("tmpfs /dev/mmcblk1 tmpfs rw 0 0\n") == 0);
	assert(in_use("/dev/mmcblk1 /mnt/x vfat rw 0 0\n") == 1);
	snprintf(text, sizeof text, "%s/dev/mmcblk1p3 /mnt/x vfat rw 0 0\n", others);
	assert(in_use(text) == 1);
	assert(ewub_disk_in_use("/nonexistent/mounts", "/dev/mmcblk1") == 1);
}

static void test_write_image(const char *path) {
	struct ewub_table t = plan_ok("tf2_frontends=NextUI:2G,Slot:1G,spruceOS:rest", CARD_8);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	assert(fd >= 0);
	assert(ftruncate(fd, (off_t)(CARD_8 * SECTOR)) == 0);
	assert(ewub_write_table(fd, &t, 1) == 0);
	assert(close(fd) == 0);
}

int main(int argc, char **argv) {
	assert(mkdtemp(test_root));
	test_parse_valid();
	test_parse_windows_file();
	test_parse_last_line_wins();
	test_parse_absent();
	test_parse_invalid();
	test_plan();
	test_plan_too_big();
	test_roundtrip();
	test_match_differs();
	test_damaged();
	test_reader_guards();
	test_reader_mbr();
	test_reader_counts();
	test_last();
	test_failed_write();
	test_publish();
	test_decide();
	test_picker_moves();
	test_picker_start();
	test_picker_held_a();
	test_picker_idle();
	test_picker_clock_back();
	test_setup_hold();
	test_setup_queued_release();
	test_setup_skip();
	test_setup_waits();
	test_setup_dirty();
	test_setup_clock_back();
	test_gpio();
	test_map_event();
	test_read_key();
	test_disk_in_use();
	if (argc > 1) test_write_image(argv[1]);
	assert(nftw(test_root, removed, 16, FTW_DEPTH | FTW_PHYS) == 0);
	puts("ewub tests passed");
	return 0;
}
