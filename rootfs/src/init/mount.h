/* Root/usr-lib/data/SD-card mounting, storage expansion, and boot-mode detection. */
#ifndef BASEOS_INIT_MOUNT_H
#define BASEOS_INIT_MOUNT_H

#define USR_LIB_IMAGE "/usr/share/baseos/usr-lib.sqfs"
/* Sorted usr-lib.sqfs packs early modules + NextUI's 16 startup libraries in
 * one contiguous ~14 MiB prefix starting at byte 0. Pre-reading the raw backing
 * file into the page cache while sdc0 is idle avoids squashfs's single
 * decompressor mutex and lets loop0 serve startup libraries from RAM. */
#define USR_LIB_HOT_BYTES (14u * 1024u * 1024u)

static void check_proc_mounts(int *dev_is_devtmpfs, int *root_is_ro)
{
    *dev_is_devtmpfs = 0;
    *root_is_ro = 0;
    FILE *f = fopen("/proc/mounts", "re");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char dev[128], dir[128], fstype[64], opts[256];
        if (sscanf(line, "%127s %127s %63s %255s", dev, dir, fstype, opts) != 4)
            continue;
        if (strcmp(dir, "/dev") == 0 && strcmp(fstype, "devtmpfs") == 0)
            *dev_is_devtmpfs = 1;
        if (strcmp(dir, "/") == 0) {
            char wrapped[260];
            snprintf(wrapped, sizeof(wrapped), ",%s,", opts);
            *root_is_ro = (strstr(wrapped, ",ro,") != NULL);
        }
    }
    fclose(f);
}

static void check_root_errors(int root_is_ro)
{
    if (!root_is_ro) return;
    char buf[32];
    if (read_small_file("/sys/fs/ext4/mmcblk0p5/errors_count", buf, sizeof(buf)) <= 0)
        return;
    trim_ws(buf);
    if (buf[0] == '\0' || strcmp(buf, "0") == 0) return;
    if (!is_executable("/usr/sbin/e2fsck")) return;
    char *argv[] = {"/usr/sbin/e2fsck", "-y", "/dev/mmcblk0p5", NULL};
    int rc = run_cmd_wait(argv, 1);
    char msg[160];
    snprintf(msg, sizeof(msg),
             "baseos: root filesystem had %s recorded errors; e2fsck exit %d\n",
             buf, rc);
    kmsg_write(msg);
}

static void mount_usr_lib(void)
{
    if (is_mountpoint("/usr/lib") || !is_regular_file(USR_LIB_IMAGE)) return;
    int img_fd = open(USR_LIB_IMAGE, O_RDONLY | O_CLOEXEC);
    if (img_fd < 0) goto fail;
    int ctl_fd = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    if (ctl_fd < 0) { close(img_fd); goto fail; }
    int num = ioctl(ctl_fd, LOOP_CTL_GET_FREE);
    close(ctl_fd);
    if (num < 0) { close(img_fd); goto fail; }

    char loop_path[32];
    snprintf(loop_path, sizeof(loop_path), "/dev/loop%d", num);
    if (access(loop_path, F_OK) != 0)
        (void)mknod(loop_path, S_IFBLK | 0660, makedev(7, (unsigned)num));
    int lfd = open(loop_path, O_RDONLY | O_CLOEXEC);
    if (lfd < 0) { close(img_fd); goto fail; }
    if (ioctl(lfd, LOOP_SET_FD, img_fd) < 0) {
        close(lfd);
        close(img_fd);
        goto fail;
    }
    int mrc = mount(loop_path, "/usr/lib", "squashfs", MS_RDONLY | MS_NODEV | MS_NOSUID, NULL);
    close(lfd);
    close(img_fd);
    if (mrc == 0) return;
fail:
    kmsg_write("baseos: the /usr/lib image did not mount; no dynamic program can start\n");
}

static int detect_charger_boot(void)
{
    char buf[4096];
    if (read_small_file("/sys/class/power_supply/axp2202-battery/boot_mode", buf, sizeof(buf)) > 0) {
        trim_ws(buf);
        if (strcmp(buf, "0") == 0) return 0;
        if (strcmp(buf, "1") == 0) return 1;
    }
    if (read_small_file("/proc/cmdline", buf, sizeof(buf)) > 0) {
        char *p = buf;
        while (*p) {
            while (*p && isspace((unsigned char)*p)) p++;
            char *end = p;
            while (*end && !isspace((unsigned char)*end)) end++;
            if ((size_t)(end - p) == 18 && memcmp(p, "bootreason=charger", 18) == 0)
                return 1;
            p = end;
        }
    }
    return 0;
}

static void trim_data_cache_if_low(void)
{
    struct statvfs sv;
    if (statvfs("/data", &sv) != 0) return;
    uint64_t avail_kb = ((uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize) / 1024u;
    if (avail_kb < 24576u) rm_tree_contents("/data/cache");
}

static void maybe_expand_storage(void)
{
    char b_sz[32], b_st[32], b_p7[32];
    int need_expand = 1;
    if (read_small_file("/sys/class/block/mmcblk0/size", b_sz, sizeof(b_sz)) > 0 &&
        read_small_file("/sys/class/block/mmcblk0p7/start", b_st, sizeof(b_st)) > 0 &&
        read_small_file("/sys/class/block/mmcblk0p7/size", b_p7, sizeof(b_p7)) > 0) {
        char *e1, *e2, *e3;
        unsigned long long d_sz = strtoull(b_sz, &e1, 10);
        unsigned long long p7_st = strtoull(b_st, &e2, 10);
        unsigned long long p7_sz = strtoull(b_p7, &e3, 10);
        if (e1 != b_sz && e2 != b_st && e3 != b_p7 && d_sz > 34 &&
            p7_st + p7_sz >= d_sz - 34)
            need_expand = 0;
    }
    if (need_expand && is_executable("/usr/sbin/expand-storage")) {
        char *argv[] = {"/usr/sbin/expand-storage", NULL};
        (void)run_cmd_wait(argv, 0);
    }
}

static int menu_button_held(void)
{
    if (access("/run/boot-menu-held", F_OK) == 0) return 1;
    FILE *f = fopen("/sys/kernel/debug/gpio", "re");
    if (!f) return 0;
    char line[256];
    int held = 0;
    while (fgets(line, sizeof(line), f)) {
        char *p = strstr(line, "|GPIO Key Menu");
        if (!p) p = strstr(line, "|GPIO Key menu");
        if (!p) continue;
        p = strchr(p, ')');
        if (!p) continue;
        p++;
        while (*p && isspace((unsigned char)*p)) p++;
        if (strncmp(p, "in", 2) != 0 || !isspace((unsigned char)p[2])) continue;
        p += 2;
        while (*p && isspace((unsigned char)*p)) p++;
        if (strncmp(p, "lo", 2) == 0 && (p[2] == '\0' || isspace((unsigned char)p[2]))) {
            held = 1;
            break;
        }
    }
    fclose(f);
    return held;
}

static int find_tf2_ios_path(char *out, size_t cap)
{
    DIR *d = opendir("/sys/devices/platform/soc/sdc2/mmc_host");
    if (!d) return 0;
    struct dirent *de;
    int found = 0;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "mmc", 3) == 0) {
            snprintf(out, cap, "/sys/kernel/debug/%s/ios", de->d_name);
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

static int tf2_powered(const char *ios_path)
{
    if (!ios_path[0]) return 0;
    FILE *f = fopen(ios_path, "re");
    if (!f) return 0;
    char line[256];
    int powered = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "power mode:", 11) == 0) {
            powered = (strstr(line, "(off)") == NULL);
            break;
        }
    }
    fclose(f);
    return powered;
}

static void wait_for_tf2(void)
{
    if (is_block_device("/dev/mmcblk1p1")) return;
    char ios_path[300] = "";
    (void)find_tf2_ios_path(ios_path, sizeof(ios_path));
    int grace = 0;
    while (!is_block_device("/dev/mmcblk1p1")) {
        if (is_block_device("/dev/mmcblk1")) {
            if (grace >= 50) break; /* 50 * 1 ms = 50 ms */
            grace++;
        } else {
            if (!tf2_powered(ios_path)) break;
        }
        int cs = uptime_cs();
        if (cs < 0 || cs >= 250) break;
        struct timespec ts = {0, 1000000}; /* 1 ms poll */
        nanosleep(&ts, NULL);
    }
}

/* The exFAT driver reads the allocation bitmap one sector at a time. Read it in
 * large pieces first; the open device keeps it cached until the mount is done.
 * Stop at 4 MiB, more than cards need: a damaged header can claim anything. */
static int preread_exfat_bitmap(const char *dev)
{
    static unsigned char buf[128 * 1024];
    uint32_t heap, clusters;
    int size = 512, fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, BLKBSZSET, &size) < 0 || pread(fd, buf, 512, 0) != 512)
        return fd;
    memcpy(&heap, buf + 88, 4);
    memcpy(&clusters, buf + 92, 4);
    for (uint32_t at = 0; at < clusters / 8 && at < 4 << 20; at += sizeof(buf))
        if (pread(fd, buf, sizeof(buf), (off_t)heap * 512 + at) <= 0) break;
    return fd;
}

/* The vendor kernel's exFAT driver takes FAT32 cards too, but there it finds
 * "System" when asked for "System.new", so a frontend that removes its leftovers
 * deletes the original. A damaged FAT32 card must not reach it either: it treats
 * a card as FAT when any of bytes 11 to 63 is set. exFAT keeps them zero. */
static int try_mount_card(const char *dev)
{
    static const char zeros[53];
    char start[65];
    if (mount(dev, "/mnt/sdcard", "vfat", MS_NOATIME, "utf8,shortname=mixed") == 0) return 0;
    if (read_small_file(dev, start, sizeof(start)) != 64 || memcmp(start + 11, zeros, 53) != 0)
        return -1;
    int fd = preread_exfat_bitmap(dev);
    int rc = mount(dev, "/mnt/sdcard", "exfat", MS_NOATIME, NULL);
    if (fd >= 0) close(fd);
    return rc;
}

static int has_extension_file(const char *dir_path, const char *ext)
{
    DIR *d = opendir(dir_path);
    if (!d) return 0;
    size_t elen = strlen(ext);
    struct dirent *de;
    int found = 0;
    char full[512];
    while ((de = readdir(d)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen <= elen || strcmp(de->d_name + nlen - elen, ext) != 0) continue;
        if (snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name) < (int)sizeof(full) &&
            is_regular_file(full)) {
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

static void spawn_usr_lib_readahead(void)
{
    if (!is_regular_file(USR_LIB_IMAGE)) return;
    pid_t pid = fork();
    if (pid != 0) return;
    pid_t grand = fork();
    if (grand != 0) _exit(0);
    (void)nice(19);
    (void)syscall(SYS_ioprio_set, 1, 0, 3 << 13);
    int fd = open(USR_LIB_IMAGE, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        /* Linux 4.9 clamps single readahead() calls to bdi->ra_pages (128 KiB),
         * so stream the sorted hot prefix sequentially with buffered reads. */
        const size_t chunk_cap = 256u * 1024u;
        unsigned char *buf = malloc(chunk_cap);
        if (buf) {
            size_t done = 0;
            while (done < USR_LIB_HOT_BYTES) {
                size_t want = USR_LIB_HOT_BYTES - done;
                if (want > chunk_cap) want = chunk_cap;
                ssize_t n = read(fd, buf, want);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                done += (size_t)n;
            }
            free(buf);
        }
        close(fd);
    }
    _exit(0);
}

static int mount_system_card(void)
{
    (void)mkdir("/mnt/system", 0755);
    return mount("/dev/mmcblk0p7", "/mnt/system", "vfat", MS_RDONLY, NULL) == 0;
}

static int mount_frontend_card(int *tf1_out, enum tf2_mode mode, const char *node,
                               int *system_mounted)
{
    const char *devs[2] = {"/dev/mmcblk1p1", "/dev/mmcblk0p7"};
    if (mode == TF2_CHOSEN) devs[0] = node;
    if (mode == TF2_UNCHECKED && is_block_device(TF2_DISK)) return 0;
    int first = mode == TF2_BLOCKED || mode == TF2_UNCHECKED ? 1 : 0;
    int last = mode == TF2_CHOSEN ? 0 : 1;
    for (int i = first; i <= last; i++) {
        if (!is_block_device(devs[i])) continue;
        *tf1_out = i;
        if (i == 1 && *system_mounted) {
            if (umount("/mnt/system") != 0) continue;
            *system_mounted = 0;
        }
        if (try_mount_card(devs[i]) == 0) return 1;
        if (is_executable("/usr/sbin/fsck.fat")) {
            char *f_argv[] = {"/usr/sbin/fsck.fat", "-a", (char *)devs[i], NULL};
            (void)run_cmd_wait(f_argv, 1);
        }
        if (try_mount_card(devs[i]) == 0) return 1;
    }
    return 0;
}

#endif /* BASEOS_INIT_MOUNT_H */
