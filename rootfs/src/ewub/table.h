#ifndef BASEOS_EWUB_TABLE_H
#define BASEOS_EWUB_TABLE_H

#include <fcntl.h>
#include <sys/types.h>

#include "../gpt.h"
#include "config.h"

#define EWUB_MARKER "EWUBv1"
#define EWUB_MARKER_LEN (sizeof EWUB_MARKER - 1)
#define EWUB_GIB_SECTORS 2097152ULL
#define EWUB_ALIGN 2048ULL
#define EWUB_ENTRIES 128
#define EWUB_TABLE_BYTES (EWUB_ENTRIES * ENTRY_SIZE)
#define EWUB_TABLE_SECTORS (EWUB_TABLE_BYTES / SECTOR)
#define EWUB_FIRST_USABLE (2 + EWUB_TABLE_SECTORS)
#define EWUB_TAIL_SECTORS (EWUB_TABLE_SECTORS + 1)
#define EWUB_MIN_SECTORS (EWUB_FIRST_USABLE + EWUB_TAIL_SECTORS)
#define EWUB_HEADER_BYTES 92

struct ewub_table {
	int marked;
	int count;
	uint64_t sectors;
	struct {
		char name[EWUB_NAME_MAX + 1];
		uint64_t start, end;
	} p[EWUB_MAX];
};

static int ewub_plan(const struct ewub_config *c, uint64_t sectors, struct ewub_table *out,
                     char *why, size_t why_cap) {
	uint64_t start = EWUB_ALIGN;
	uint64_t limit = sectors > EWUB_ALIGN + EWUB_TAIL_SECTORS ? sectors - EWUB_TAIL_SECTORS : start;

	memset(out, 0, sizeof *out);
	out->sectors = sectors;
	for (int i = 0; i < c->count; i++) {
		uint64_t room = (limit - start) / EWUB_GIB_SECTORS;
		if (room < 1 || c->e[i].gib > room) {
			snprintf(why, why_cap, "frontends do not fit: the card holds %llu GiB",
			         (unsigned long long)(sectors / EWUB_GIB_SECTORS));
			return -1;
		}
		uint64_t length = c->e[i].gib ? c->e[i].gib * EWUB_GIB_SECTORS
		                              : (limit - start) / EWUB_ALIGN * EWUB_ALIGN;
		memcpy(out->p[i].name, c->e[i].name, sizeof out->p[i].name);
		out->p[i].start = start;
		out->p[i].end = start + length - 1;
		start += length;
		out->count++;
	}
	return 0;
}

static int ewub_pread(int fd, void *buf, size_t n, uint64_t lba) {
	return pread(fd, buf, n, (off_t)(lba * SECTOR)) == (ssize_t)n ? 0 : -1;
}

static int ewub_pwrite(int fd, const void *buf, size_t n, uint64_t lba) {
	return pwrite(fd, buf, n, (off_t)(lba * SECTOR)) == (ssize_t)n ? 0 : -1;
}

static int ewub_random(void *buf, size_t n) {
	int fd = open("/dev/urandom", O_RDONLY);
	if (fd < 0) return -1;
	ssize_t got = read(fd, buf, n);
	close(fd);
	return got == (ssize_t)n ? 0 : -1;
}

static void ewub_header(uint8_t *h, uint64_t sectors, uint64_t current, uint64_t alternate,
                        uint64_t entries_lba, const uint8_t *guid, uint32_t entries_crc) {
	memset(h, 0, SECTOR);
	memcpy(h, "EFI PART", 8);
	gpt_wr32(h + 8, 0x00010000);
	gpt_wr32(h + 12, EWUB_HEADER_BYTES);
	gpt_wr64(h + 24, current);
	gpt_wr64(h + 32, alternate);
	gpt_wr64(h + 40, EWUB_FIRST_USABLE);
	gpt_wr64(h + 48, sectors - EWUB_TAIL_SECTORS - 1);
	memcpy(h + 56, guid, 16);
	gpt_wr64(h + 72, entries_lba);
	gpt_wr32(h + 80, EWUB_ENTRIES);
	gpt_wr32(h + 84, ENTRY_SIZE);
	gpt_wr32(h + 88, entries_crc);
	gpt_wr32(h + 16, gpt_crc32(h, EWUB_HEADER_BYTES));
}

static void ewub_mbr(uint8_t *m, uint64_t sectors) {
	static const uint8_t chs_first[3] = {0x00, 0x02, 0x00};
	uint8_t *e = m + 446;
	memset(m, 0, SECTOR);
	memcpy(e + 1, chs_first, sizeof chs_first);
	e[4] = 0xEE;
	memset(e + 5, 0xFF, 3);
	gpt_wr32(e + 8, 1);
	gpt_wr32(e + 12, sectors - 1 > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)(sectors - 1));
	m[510] = 0x55;
	m[511] = 0xAA;
}

static int ewub_write_table(int fd, const struct ewub_table *t, int marked) {
	static const uint8_t basic_data[16] = {0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44,
	                                       0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7};
	static uint8_t entries[EWUB_TABLE_BYTES];
	uint8_t disk_guid[16], primary[SECTOR], backup[SECTOR], mbr[SECTOR];

	if (t->sectors < EWUB_MIN_SECTORS) return -1;
	gpt_crc32_init();
	memset(entries, 0, sizeof entries);
	if (ewub_random(disk_guid, sizeof disk_guid) != 0) return -1;
	if (marked) memcpy(disk_guid, EWUB_MARKER, EWUB_MARKER_LEN);

	for (int i = 0; i < t->count; i++) {
		uint8_t *e = entries + i * ENTRY_SIZE;
		memcpy(e + GPT_E_TYPE, basic_data, sizeof basic_data);
		if (ewub_random(e + 16, 16) != 0) return -1;
		gpt_wr64(e + GPT_E_START, t->p[i].start);
		gpt_wr64(e + GPT_E_END, t->p[i].end);
		for (size_t k = 0; t->p[i].name[k]; k++)
			e[GPT_E_NAME + k * 2] = (uint8_t)t->p[i].name[k];
	}

	uint32_t crc = gpt_crc32(entries, sizeof entries);
	uint64_t last = t->sectors - 1;
	uint64_t backup_entries = t->sectors - EWUB_TAIL_SECTORS;
	ewub_header(primary, t->sectors, 1, last, 2, disk_guid, crc);
	ewub_header(backup, t->sectors, last, 1, backup_entries, disk_guid, crc);
	ewub_mbr(mbr, t->sectors);

	if (ewub_pwrite(fd, entries, sizeof entries, backup_entries) != 0 ||
	    ewub_pwrite(fd, backup, SECTOR, last) != 0 || fsync(fd) != 0)
		return -1;
	if (ewub_pwrite(fd, mbr, SECTOR, 0) != 0 ||
	    ewub_pwrite(fd, entries, sizeof entries, 2) != 0 ||
	    ewub_pwrite(fd, primary, SECTOR, 1) != 0 || fsync(fd) != 0)
		return -1;
	return 0;
}

static int ewub_read_name(const uint8_t *e, char *out) {
	const uint8_t *n = e + GPT_E_NAME;
	size_t len = 0, units = (ENTRY_SIZE - GPT_E_NAME) / 2;
	for (; len < units && (n[len * 2] || n[len * 2 + 1]); len++) {
		if (len == EWUB_NAME_MAX || n[len * 2 + 1]) return -1;
		out[len] = (char)n[len * 2];
	}
	out[len] = 0;
	return ewub_name_ok(out, len) ? 0 : -1;
}

static int ewub_read_partitions(const uint8_t *entries, uint32_t slots, struct ewub_table *out) {
	for (uint32_t i = 0; i < slots; i++) {
		const uint8_t *e = entries + i * ENTRY_SIZE;
		if (gpt_entry_empty(e)) continue;
		if (i != (uint32_t)out->count || i >= EWUB_MAX) return -1;

		uint64_t start = gpt_rd64(e + GPT_E_START);
		uint64_t end = gpt_rd64(e + GPT_E_END);
		if (start < EWUB_FIRST_USABLE || end < start || end >= out->sectors - EWUB_TAIL_SECTORS)
			return -1;
		if (ewub_read_name(e, out->p[i].name) != 0) return -1;
		for (uint32_t j = 0; j < i; j++)
			if ((start <= out->p[j].end && end >= out->p[j].start) ||
			    !strcasecmp(out->p[i].name, out->p[j].name))
				return -1;
		out->p[i].start = start;
		out->p[i].end = end;
		out->count++;
	}
	return out->count ? 0 : -1;
}

static int ewub_mbr_ok(const uint8_t *m) {
	if (m[510] != 0x55 || m[511] != 0xAA) return 0;
	for (int i = 0; i < 4; i++)
		if (m[446 + i * 16 + 4] == 0xEE) return 1;
	return 0;
}

static int ewub_read_table(int fd, uint64_t sectors, struct ewub_table *out) {
	static uint8_t entries[EWUB_TABLE_BYTES];
	uint8_t header[SECTOR];

	memset(out, 0, sizeof *out);
	out->sectors = sectors;
	if (sectors < EWUB_MIN_SECTORS) return -1;
	gpt_crc32_init();
	if (ewub_pread(fd, header, SECTOR, 0) != 0 || !ewub_mbr_ok(header)) return -1;
	if (ewub_pread(fd, header, SECTOR, 1) != 0 || memcmp(header, "EFI PART", 8) != 0) return -1;

	uint32_t header_bytes = gpt_rd32(header + 12);
	uint32_t header_crc = gpt_rd32(header + 16);
	if (header_bytes < EWUB_HEADER_BYTES || header_bytes > SECTOR) return -1;
	gpt_wr32(header + 16, 0);
	if (gpt_crc32(header, header_bytes) != header_crc) return -1;

	if (gpt_rd64(header + 24) != 1) return -1;
	uint64_t entries_lba = gpt_rd64(header + 72);
	uint32_t slots = gpt_rd32(header + 80);
	if (gpt_rd32(header + 84) != ENTRY_SIZE || slots < 1 || slots > EWUB_ENTRIES) return -1;
	if (entries_lba < 2 || entries_lba > sectors - EWUB_TABLE_SECTORS) return -1;
	size_t bytes = (size_t)slots * ENTRY_SIZE;
	if (ewub_pread(fd, entries, bytes, entries_lba) != 0) return -1;
	if (gpt_crc32(entries, bytes) != gpt_rd32(header + 88)) return -1;

	out->marked = memcmp(header + 56, EWUB_MARKER, EWUB_MARKER_LEN) == 0;
	if (!out->marked || ewub_read_partitions(entries, slots, out) == 0) return 0;
	out->marked = 0;
	out->count = 0;
	return -1;
}

static int ewub_matches(const struct ewub_table *want, const struct ewub_table *have) {
	if (!have->marked || want->count != have->count) return 0;
	for (int i = 0; i < want->count; i++)
		if (strcmp(want->p[i].name, have->p[i].name) || want->p[i].start != have->p[i].start ||
		    want->p[i].end != have->p[i].end)
			return 0;
	return 1;
}

#endif
