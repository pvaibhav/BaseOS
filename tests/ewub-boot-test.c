#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include "boot-clock.h"

#undef S_ISBLK
#define S_ISBLK(mode) S_ISREG(mode)

#define TF2_CID "/tmp/tf2-cid"

static int system_held;

static void event(const char *what, const char *a, const char *b, const char *c)
{
    FILE *f = fopen("/tmp/events", "a");
    if (!f) exit(99);
    fprintf(f, "%s%s%s%s%s%s%s\n", what, a ? " " : "", a ? a : "", b ? " " : "", b ? b : "",
            c ? " " : "", c ? c : "");
    fclose(f);
}

static int test_mount(const char *dev, const char *dir, const char *type, unsigned long flags,
                      const void *options)
{
    (void)options;
    if (strncmp(dir, "/mnt/", 5) != 0) return -1;
    event(flags & MS_RDONLY ? "mount-ro" : "mount", dev, dir, type);
    const char *works = getenv("MOUNTS");
    int is_system = strcmp(dir, "/mnt/system") == 0;
    if (!works || !strstr(works, dev) || (system_held && strcmp(dev, "/dev/mmcblk0p7") == 0)) {
        errno = EBUSY;
        return -1;
    }
    if (is_system) system_held = 1;
    return 0;
}

static int test_umount(const char *dir)
{
    event("umount", dir, NULL, NULL);
    if (getenv("UMOUNT_FAILS")) return -1;
    if (strcmp(dir, "/mnt/system") == 0) system_held = 0;
    return 0;
}

static int test_stat(const char *path, struct stat *st)
{
    static int asked;
    if (getenv("TF2_IS_LATE") && strcmp(path, "/dev/mmcblk1") == 0 && !asked++) {
        errno = ENOENT;
        return -1;
    }
    return stat(path, st);
}

static pid_t test_fork(void)
{
    if (getenv("TRACE_FORK")) event("fork", NULL, NULL, NULL);
    return fork();
}

static int test_clock(struct baseos_boot_clock *out)
{
    if (!getenv("CLOCK_WORKS")) return -1;
    strcpy(out->legacy, "2.31");
    strcpy(out->pre, "3.414");
    strcpy(out->post, "2.319");
    strcpy(out->total, "5.733");
    return 0;
}

#define mount test_mount
#define umount test_umount
#define stat(path, st) test_stat(path, st)
#define fork test_fork
#define baseos_read_boot_clock test_clock
#define main baseos_init_main
#include "baseos-init.c"
#undef main
#undef fork
#undef stat
#undef umount
#undef mount

#include "ewub/table.h"

static const char *const modes[] = {"ordinary", "chosen", "blocked", "unchecked"};

static int count_frontends(const char *path)
{
    static char text[65536];
    const char *value, *value_end;
    int in_ewub = 0;
    if (read_small_file(path, text, sizeof(text)) >= 0)
        in_ewub = ewub_find_value(text, &value, &value_end);
    printf("%d %d\n", conf_has_frontends(path), in_ewub);
    return 0;
}

static int make_card(const char *path, int marked)
{
    struct ewub_config conf = {.count = 2, .e = {{"NextUI", 1}, {"Slot", 1}}};
    struct ewub_table want;
    char why[128];
    uint64_t sectors = 4 * EWUB_GIB_SECTORS;
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)(sectors * SECTOR)) != 0 ||
        ewub_plan(&conf, sectors, &want, why, sizeof(why)) != 0 ||
        ewub_write_table(fd, &want, marked) != 0)
        return 1;
    return close(fd) != 0;
}

static int mount_card(const char *mode_name, const char *node, int system_mounted)
{
    int mode = 0, tf1 = 0;
    while (strcmp(modes[mode], mode_name) != 0) mode++;
    system_held = system_mounted;
    int mounted = mount_frontend_card(&tf1, (enum tf2_mode)mode, node, &system_mounted);
    printf("mounted=%d tf1=%d system=%d\n", mounted, tf1, system_mounted);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "conf")) return count_frontends(argv[2]);
    if (argc == 4 && !strcmp(argv[1], "card")) return make_card(argv[2], !strcmp(argv[3], "marked"));
    if (argc == 3 && !strcmp(argv[1], "select")) {
        char node[64] = "";
        enum tf2_mode mode = ewub_select(argv[2], conf_has_frontends(argv[2]),
                                         node, sizeof(node));
        printf("%s%s%s\n", modes[mode], mode == TF2_CHOSEN ? " " : "",
               mode == TF2_CHOSEN ? node : "");
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "mount"))
        return mount_card(argv[2], argv[3], atoi(argv[4]));
    if (argc == 2 && !strcmp(argv[1], "note")) {
        char note[64];
        ewub_startup_note(note, sizeof(note));
        printf("[%s]\n", note);
        return 0;
    }
    return baseos_init_main(argc, argv);
}
