#ifndef BASEOS_EWUB_CONFIG_H
#define BASEOS_EWUB_CONFIG_H

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define EWUB_MAX 7
#define EWUB_NAME_MAX 11

struct ewub_config {
	int count;
	struct {
		char name[EWUB_NAME_MAX + 1];
		uint64_t gib;
	} e[EWUB_MAX];
};

enum ewub_parse { EWUB_ABSENT, EWUB_OK, EWUB_INVALID, EWUB_TOO_BIG };

static int ewub_name_ok(const char *name, size_t len) {
	if (len < 1 || len > EWUB_NAME_MAX) return 0;
	for (size_t i = 0; i < len; i++)
		if (!isalnum((unsigned char)name[i]) && name[i] != '_' && name[i] != '-') return 0;
	return 1;
}

static void ewub_trim(const char **start, const char **end) {
	while (*start < *end && isspace((unsigned char)**start)) (*start)++;
	while (*end > *start && isspace((unsigned char)(*end)[-1])) (*end)--;
}

static int ewub_find_value(const char *text, const char **value, const char **value_end) {
	int found = 0;
	if (!strncmp(text, "\xEF\xBB\xBF", 3)) text += 3;
	while (*text) {
		const char *end = text + strcspn(text, "\n");
		const char *key = text, *eq = memchr(text, '=', (size_t)(end - text));
		text = *end ? end + 1 : end;
		if (!eq) continue;
		const char *key_end = eq;
		ewub_trim(&key, &key_end);
		if (key_end - key != 13 || memcmp(key, "tf2_frontends", 13) != 0) continue;
		const char *start = eq + 1;
		const char *comment = memchr(start, '#', (size_t)(end - start));
		if (comment) end = comment;
		ewub_trim(&start, &end);
		*value = start;
		*value_end = end;
		found = 1;
	}
	return found;
}

static const char *ewub_parse_entry(const char *start, const char *end, struct ewub_config *c) {
	ewub_trim(&start, &end);
	if (c->count == EWUB_MAX) return "more than 7 entries";
	if (c->count && c->e[c->count - 1].gib == 0) return "rest must be the last entry";

	const char *colon = memchr(start, ':', (size_t)(end - start));
	if (!colon) return "each entry needs name:size";

	size_t len = (size_t)(colon - start);
	if (!ewub_name_ok(start, len)) return "names are 1 to 11 letters, digits, - or _";
	char *name = c->e[c->count].name;
	memcpy(name, start, len);
	name[len] = 0;
	for (int i = 0; i < c->count; i++)
		if (!strcasecmp(c->e[i].name, name)) return "names must be unique";

	const char *p = colon + 1;
	uint64_t gib = 0;
	if (end - p != 4 || memcmp(p, "rest", 4) != 0) {
		for (; p < end && isdigit((unsigned char)*p); p++) {
			unsigned digit = (unsigned)(*p - '0');
			if (gib > (UINT64_MAX - digit) / 10) return "size is too large";
			gib = gib * 10 + digit;
		}
		if (gib == 0 || end - p != 1 || (*p != 'G' && *p != 'g'))
			return "sizes are whole GiB such as 16G, or rest";
	}
	c->e[c->count++].gib = gib;
	return NULL;
}

static enum ewub_parse ewub_parse_config(const char *text, struct ewub_config *out, char *why,
                                         size_t why_cap) {
	const char *start, *end;
	memset(out, 0, sizeof *out);
	if (!ewub_find_value(text, &start, &end)) return EWUB_ABSENT;
	for (;;) {
		const char *comma = memchr(start, ',', (size_t)(end - start));
		const char *error = ewub_parse_entry(start, comma ? comma : end, out);
		if (error) {
			snprintf(why, why_cap, "%s", error);
			return EWUB_INVALID;
		}
		if (!comma) return EWUB_OK;
		start = comma + 1;
	}
}

#endif
