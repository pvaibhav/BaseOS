#ifndef BASEOS_INIT_EWUB_H
#define BASEOS_INIT_EWUB_H

#define TF2_DISK "/dev/mmcblk1"
#ifndef TF2_CID
#define TF2_CID "/sys/class/block/mmcblk1/device/cid"
#endif

enum tf2_mode { TF2_ORDINARY, TF2_CHOSEN, TF2_BLOCKED, TF2_UNCHECKED };

static void ewub_log(const char *text)
{
    char line[256], up[24] = "0.00", ubuf[64];
    if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0)
        sscanf(ubuf, "%23s", up);
    int n = snprintf(line, sizeof(line), "%s ewub: %s\n", up, text);
    if (n <= 0 || n >= (int)sizeof(line)) return;
    if (append_file("/data/baseos-boot.log", line, (size_t)n) != 0)
        (void)append_file("/tmp/baseos-boot.log", line, (size_t)n);
}

static int conf_has_frontends(const char *conf_path)
{
    FILE *f = fopen(conf_path, "re");
    if (!f) return 0;
    char *line = NULL;
    size_t cap = 0;
    int found = 0, first = 1;
    while (!found && getline(&line, &cap, f) > 0) {
        char *key = first && strncmp(line, "\xEF\xBB\xBF", 3) == 0 ? line + 3 : line;
        char *eq = strchr(key, '=');
        first = 0;
        if (!eq) continue;
        *eq = '\0';
        trim_ws(key);
        found = strcmp(key, "tf2_frontends") == 0;
    }
    free(line);
    fclose(f);
    return found;
}

static int tf2_marker(void)
{
    unsigned char start[1024];
    int fd = open(TF2_DISK, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t got = pread(fd, start, sizeof(start), 0);
    close(fd);
    if (got != (ssize_t)sizeof(start)) return -1;
    int protective = 0;
    for (int at = 446; at < 510; at += 16)
        if (start[at + 4] == 0xEE) protective = 1;
    return protective && start[510] == 0x55 && start[511] == 0xAA &&
           memcmp(start + 512, "EFI PART", 8) == 0 && memcmp(start + 512 + 56, "EWUBv1", 6) == 0;
}

static void read_tf2_cid(char *cid, size_t cap)
{
    if (read_small_file(TF2_CID, cid, cap) < 0) cid[0] = '\0';
    trim_ws(cid);
}

static enum tf2_mode ewub_block(const char *why)
{
    ewub_log(why);
    (void)mkdir("/run/ewub", 0755);
    if (write_file_mode("/run/ewub/blocked", "", 0, 0644) != 0)
        ewub_log("cannot write /run/ewub/blocked");
    return TF2_BLOCKED;
}

static enum tf2_mode ewub_select(const char *conf_path, int has_frontends,
                                 char *node, size_t cap)
{
    int marker = tf2_marker();
    if (marker == 0 && !has_frontends) return TF2_ORDINARY;
    if (!is_executable("/usr/sbin/ewub")) {
        if (marker != 0) return ewub_block("/usr/sbin/ewub is missing; leaving TF2 alone");
        ewub_log("/usr/sbin/ewub is missing; using TF2 as an ordinary card");
        return TF2_ORDINARY;
    }

    char before[64], after[64];
    char *argv[] = {"/usr/sbin/ewub", "boot", (char *)conf_path, NULL};
    read_tf2_cid(before, sizeof(before));
    int status = run_cmd_wait(argv, 1);
    read_tf2_cid(after, sizeof(after));
    if (before[0] && strcmp(before, after) != 0) {
        ewub_log("TF2 was swapped or removed while ewub ran; not using it yet");
        return TF2_UNCHECKED;
    }
    if (status != 0) return ewub_block("ewub boot failed; leaving TF2 alone");

    char text[128];
    if (read_small_file("/run/ewub/partition", text, sizeof(text)) < 0) return TF2_ORDINARY;
    trim_ws(text);
    char *cid = text + strcspn(text, " ");
    if (*cid) *cid++ = '\0';
    int n = snprintf(node, cap, "%s", text);
    size_t prefix = strlen(TF2_DISK "p");
    if (strncmp(text, TF2_DISK "p", prefix) != 0 || !text[prefix] ||
        text[prefix + strspn(text + prefix, "0123456789")] || n >= (int)cap)
        return ewub_block("/run/ewub/partition is not valid; leaving TF2 alone");
    if (!after[0] || strcmp(cid, after) != 0)
        return ewub_block("TF2 is not the card that was chosen from; leaving TF2 alone");
    return TF2_CHOSEN;
}

static void ewub_startup_note(char *out, size_t cap)
{
    char text[32];
    out[0] = '\0';
    if (read_small_file("/run/ewub/seconds", text, sizeof(text)) <= 0) return;
    trim_ws(text);
    if (text[0]) snprintf(out, cap, ", %s s in ewub", text);
}

#endif
