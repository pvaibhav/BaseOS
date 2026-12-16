/* Static C fast-path early init (`sysinit`) and frontend handoff (`frontend`).
 * Eliminates ~30 BusyBox shell forks on normal boots while preserving every
 * BaseOS safety invariant and delegating rare maintenance/installer flows to
 * the existing shell helpers.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/loop.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define USR_LIB_IMAGE "/usr/share/baseos/usr-lib.sqfs"
#define CACHE_CONF "/data/baseos-config.cache"
#define CACHE_SHADOW "/data/baseos-shadow.cache"
#define CACHE_STAMP "/data/baseos-config.stamp"
#define CACHE_FSTYPE "/data/last-card-fstype"
/* Sorted usr-lib.sqfs packs early modules + NextUI's 16 startup libraries in
 * one contiguous ~14 MiB prefix starting at byte 0. Pre-reading the raw backing
 * file into the page cache while sdc0 is idle avoids squashfs's single
 * decompressor mutex and lets loop0 serve startup libraries from RAM. */
#define USR_LIB_HOT_BYTES (14u * 1024u * 1024u)

static void write_boot_header_and_flush(const char *log_path, int flush_early);

static void kmsg_write(const char *msg)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    size_t n = strlen(msg);
    while (n > 0) {
        ssize_t w = write(fd, msg, n);
        if (w <= 0) break;
        msg += w;
        n -= (size_t)w;
    }
    close(fd);
}

static int read_small_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t n = read(fd, buf + used, cap - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    return (int)used;
}

static int write_file_mode(const char *path, const void *data, size_t len, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    const unsigned char *p = data;
    size_t left = len;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { close(fd); return -1; }
        p += w;
        left -= (size_t)w;
    }
    if (fchmod(fd, mode) < 0) { close(fd); return -1; }
    return close(fd);
}

static int append_file(const char *path, const char *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const char *p = data;
    size_t left = len;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { close(fd); return -1; }
        p += w;
        left -= (size_t)w;
    }
    return close(fd);
}

static int copy_file_mode(const char *src, const char *dst, mode_t mode)
{
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return -1;
    char tmp[256];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", dst) >= (int)sizeof(tmp)) {
        close(in);
        return -1;
    }
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (out < 0) { close(in); return -1; }
    unsigned char buf[4096];
    int ok = 1;
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { ok = 0; break; }
        if (n == 0) break;
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = write(out, buf + off, (size_t)n - off);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { ok = 0; break; }
            off += (size_t)w;
        }
        if (!ok) break;
    }
    close(in);
    if (ok && fchmod(out, mode) < 0) ok = 0;
    if (close(out) < 0) ok = 0;
    if (!ok || rename(tmp, dst) < 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int is_regular_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int is_block_device(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISBLK(st.st_mode);
}

static int is_nonempty_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static int is_executable(const char *path)
{
    return access(path, X_OK) == 0;
}

static int is_mountpoint(const char *path)
{
    struct stat st, pst;
    char parent[256];
    if (stat(path, &st) != 0) return 0;
    if (snprintf(parent, sizeof(parent), "%s/..", path) >= (int)sizeof(parent)) return 0;
    if (stat(parent, &pst) != 0) return 0;
    return st.st_dev != pst.st_dev || st.st_ino == pst.st_ino;
}

static void symlink_force(const char *target, const char *linkpath)
{
    if (symlink(target, linkpath) == 0) return;
    if (errno == EEXIST) {
        unlink(linkpath);
        (void)symlink(target, linkpath);
    }
}

static int run_cmd_wait(char *const argv[], int quiet)
{
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (quiet) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                if (dn > 2) close(dn);
            }
        }
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

static void spawn_detached(char *const argv[], int nice_inc)
{
    pid_t pid = fork();
    if (pid != 0) return;
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) {
        dup2(dn, STDIN_FILENO);
        dup2(dn, STDOUT_FILENO);
        dup2(dn, STDERR_FILENO);
        if (dn > 2) close(dn);
    }
    if (nice_inc > 0) (void)nice(nice_inc);
    execv(argv[0], argv);
    _exit(127);
}

static int load_module(const char *path, const char *params)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    long r = syscall(SYS_finit_module, fd, params ? params : "", 0);
    close(fd);
    return (int)r;
}

static void trim_ws(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
    char *start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
}

static int uptime_cs(void)
{
    char buf[64];
    if (read_small_file("/proc/uptime", buf, sizeof(buf)) <= 0) return -1;
    unsigned long sec = 0, frac = 0;
    if (sscanf(buf, "%lu.%2lu", &sec, &frac) < 1) return -1;
    return (int)(sec * 100ul + frac);
}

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
    struct loop_info64 info;
    memset(&info, 0, sizeof(info));
    info.lo_flags = LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR;
    snprintf((char *)info.lo_file_name, sizeof(info.lo_file_name), "%s", USR_LIB_IMAGE);
    (void)ioctl(lfd, LOOP_SET_STATUS64, &info);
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

static void rm_tree_contents(const char *dir_path)
{
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    char child[512];
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (snprintf(child, sizeof(child), "%s/%s", dir_path, de->d_name) >= (int)sizeof(child))
            continue;
        struct stat st;
        if (lstat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            rm_tree_contents(child);
            rmdir(child);
        } else {
            unlink(child);
        }
    }
    closedir(d);
}

static void trim_data_cache_if_low(void)
{
    struct statvfs sv;
    if (statvfs("/data", &sv) != 0) return;
    uint64_t avail_kb = ((uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize) / 1024u;
    if (avail_kb < 24576u) rm_tree_contents("/data/cache");
}

static void accept_native_boot_finish(pid_t pid, int pipe_rd)
{
    if (pid == 0) return;
    char out[512];
    size_t used = 0;
    int ok = 0;
    if (pid > 0) {
        if (pipe_rd >= 0) {
            while (used + 1 < sizeof(out)) {
                ssize_t n = read(pipe_rd, out + used, sizeof(out) - 1 - used);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                used += (size_t)n;
            }
            close(pipe_rd);
        }
        out[used] = '\0';
        int status = 0;
        pid_t w;
        do {
            w = waitpid(pid, &status, 0);
        } while (w < 0 && errno == EINTR);
        if (w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0)
            ok = 1;
        else if (w != pid && used == 0) {
            snprintf(out, sizeof(out), "waitpid failed (errno=%d)", errno);
            used = strlen(out);
        }
    } else {
        if (pipe_rd >= 0) close(pipe_rd);
        snprintf(out, sizeof(out), "failed to launch native-health");
        used = strlen(out);
    }
    if (ok) return;

    for (size_t i = 0; i < used; i++)
        if (out[i] == '\n') out[i] = ' ';
    while (used > 0 && out[used - 1] == ' ') out[--used] = '\0';

    char up[32] = "0";
    char ubuf[64];
    if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0)
        sscanf(ubuf, "%31s", up);

    const char *extra = strstr(out, "mismatched generation")
        ? " (expected on the first start after an update: the fast loader on the card is the earlier version's; the stock start that follows installs the new one)"
        : "";
    char line[800];
    struct stat st;
    if (stat("/data/boot-native-v1", &st) == 0 && S_ISDIR(st.st_mode)) {
        int n = snprintf(line, sizeof(line),
                         "native: a fast start reached Linux but failed its health check (%s s): %s%s\n",
                         up, out, extra);
        if (n > 0) (void)append_file("/data/boot-native-v1/install.log", line, (size_t)n);
    }
    int n = snprintf(line, sizeof(line),
                     "%s An earlier start with the fast loader reached Linux but failed its health check: %s%s\n",
                     up, out, extra);
    if (n > 0) (void)append_file("/data/baseos-boot.log", line, (size_t)n);
    sync();
    for (;;) sleep(60);
}

/* Returns 0 on stock boot (marker absent), >0 child pid on native boot,
 * or -1 on native launch error (caller must fail closed). */
static pid_t accept_native_boot_start(int *pipe_rd_out)
{
    *pipe_rd_out = -1;
    if (access("/sys/firmware/devicetree/base/chosen/baseos,native-boot", F_OK) != 0)
        return 0;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        char *argv[] = {"/usr/sbin/native-health", "--accept", NULL};
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return -1;
    }
    *pipe_rd_out = pfd[0];
    return pid;
}

static int valid_hostname(const char *s)
{
    size_t len = strlen(s);
    if (len == 0 || len > 63 || s[0] == '-' || s[len - 1] == '-') return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '-')) return 0;
    }
    return 1;
}

static void read_baseos_release_field(const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    FILE *f = fopen("/etc/baseos-release", "re");
    if (!f) return;
    char line[256];
    size_t klen = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, klen) == 0 && line[klen] == '=') {
            char *v = line + klen + 1;
            trim_ws(v);
            size_t vlen = strlen(v);
            if (vlen >= 2 && v[0] == '"' && v[vlen - 1] == '"') {
                v[vlen - 1] = '\0';
                v++;
            }
            snprintf(out, cap, "%s", v);
            break;
        }
    }
    fclose(f);
}

static int apply_cached_config(void)
{
    char target[64];
    read_baseos_release_field("BASEOS_TARGET", target, sizeof(target));
    for (size_t i = 0; target[i]; i++)
        target[i] = (char)tolower((unsigned char)target[i]);
    const char *default_name = valid_hostname(target) ? target : "baseos";

    char name[64];
    snprintf(name, sizeof(name), "%s", default_name);
    int mdns = 1;
    int headphone_pop_fix = 0;

    FILE *f = fopen(CACHE_CONF, "re");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            trim_ws(line);
            if (strncmp(line, "hostname=", 9) == 0 && valid_hostname(line + 9))
                snprintf(name, sizeof(name), "%.63s", line + 9);
            else if (strcmp(line, "mdns=false") == 0)
                mdns = 0;
            else if (strcmp(line, "mdns=true") == 0)
                mdns = 1;
            else if (strcmp(line, "headphone_pop_fix=true") == 0)
                headphone_pop_fix = 1;
            else if (strcmp(line, "headphone_pop_fix=false") == 0)
                headphone_pop_fix = 0;
        }
        fclose(f);
    }

    const char *shadow_src = is_nonempty_file(CACHE_SHADOW)
        ? CACHE_SHADOW : "/usr/share/baseos/shadow";
    (void)copy_file_mode(shadow_src, "/run/shadow", 0600);

    char buf[256];
    int n = snprintf(buf, sizeof(buf), "%s\n", name);
    if (n > 0) (void)write_file_mode("/run/hostname", buf, (size_t)n, 0644);
    n = snprintf(buf, sizeof(buf), "127.0.0.1 localhost %s\n::1 localhost\n", name);
    if (n > 0) (void)write_file_mode("/run/hosts", buf, (size_t)n, 0644);
    n = snprintf(buf, sizeof(buf), "hostname=%s\nmdns=%s\nheadphone_pop_fix=%s\n",
                 name, mdns ? "true" : "false", headphone_pop_fix ? "true" : "false");
    if (n > 0) (void)write_file_mode("/run/baseos.conf", buf, (size_t)n, 0644);
    (void)sethostname(name, strlen(name));
    return headphone_pop_fix;
}

static void setup_timezone_entropy_machine_id(void)
{
    char tz[128] = "Etc/UTC";
    char cand[128];
    if (read_small_file("/data/timezone", cand, sizeof(cand)) > 0) {
        char *nl = strchr(cand, '\n');
        if (nl) *nl = '\0';
        if (cand[0] && cand[0] != '/' && !strstr(cand, "..")) {
            char zpath[256];
            if (snprintf(zpath, sizeof(zpath), "/usr/share/zoneinfo/%s", cand) < (int)sizeof(zpath) &&
                is_regular_file(zpath))
                snprintf(tz, sizeof(tz), "%s", cand);
        }
    }
    char ztarget[256];
    snprintf(ztarget, sizeof(ztarget), "/usr/share/zoneinfo/%s", tz);
    symlink_force(ztarget, "/run/localtime");

    if (is_regular_file("/data/random-seed")) {
        char seed[512];
        int n = read_small_file("/data/random-seed", seed, sizeof(seed));
        if (n > 0) {
            int ur = open("/dev/urandom", O_WRONLY | O_CLOEXEC);
            if (ur >= 0) {
                (void)write(ur, seed, (size_t)n);
                close(ur);
            }
        }
    }

    if (is_nonempty_file("/data/machine-id")) {
        (void)copy_file_mode("/data/machine-id", "/run/machine-id", 0644);
    } else {
        char uuid[64], stripped[64];
        int n = read_small_file("/proc/sys/kernel/random/uuid", uuid, sizeof(uuid));
        if (n > 0) {
            size_t j = 0;
            for (int i = 0; i < n && j + 2 < sizeof(stripped); i++) {
                if (uuid[i] != '-' && !isspace((unsigned char)uuid[i]))
                    stripped[j++] = uuid[i];
            }
            stripped[j++] = '\n';
            (void)write_file_mode("/run/machine-id", stripped, j, 0644);
            (void)write_file_mode("/data/machine-id", stripped, j, 0644);
        }
    }
    (void)mkdir("/run/dbus", 0755);
    (void)mkdir("/var/lib/dbus", 0755);
    symlink_force("/run/machine-id", "/var/lib/dbus/machine-id");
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

static int try_mount_card(const char *dev, const char *fstype)
{
    if (strcmp(fstype, "exfat") == 0)
        return mount(dev, "/mnt/sdcard", "exfat", MS_NOATIME, NULL);
    return mount(dev, "/mnt/sdcard", "vfat", MS_NOATIME, "utf8,shortname=mixed");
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

static void spawn_background_services(int wifi_enabled, int bt_enabled)
{
    pid_t pid = fork();
    if (pid != 0) return;
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) {
        dup2(dn, STDIN_FILENO);
        dup2(dn, STDOUT_FILENO);
        dup2(dn, STDERR_FILENO);
        if (dn > 2) close(dn);
    }
    (void)load_module("/lib/modules/h700_rumble_pwm.ko", "");
    (void)load_module("/lib/modules/h700_panel_refresh.ko", "");
    if (is_executable("/usr/sbin/baseos-udevd")) {
        char *argv[] = {"/usr/sbin/baseos-udevd", "--daemon", NULL};
        spawn_detached(argv, 0);
    }
    if (is_regular_file("/lib/modules/h700_late_usb.ko")) {
        pid_t upid = fork();
        if (upid == 0) {
            /* Pace 5 USB host controller probes past frontend first visible frame. */
            struct timespec ts = {1, 500000000};
            nanosleep(&ts, NULL);
            (void)load_module("/lib/modules/h700_late_usb.ko", "");
            _exit(0);
        }
    }
    if (is_regular_file("/lib/modules/snd-usb-audio.ko")) {
        pid_t apid = fork();
        if (apid == 0) {
            struct timespec ts = {1, 600000000};
            nanosleep(&ts, NULL);
            if (load_module("/lib/modules/snd-hwdep.ko", "") == 0 &&
                load_module("/lib/modules/snd-usbmidi-lib.ko", "") == 0)
                (void)load_module("/lib/modules/snd-usb-audio.ko", "");
            _exit(0);
        }
    }
    {
        char *hw_argv[] = {"/sbin/hwclock", "-u", "-s", NULL};
        spawn_detached(hw_argv, 0);
    }
    if ((wifi_enabled || bt_enabled) && is_executable("/usr/sbin/baseos-wifi-init")) {
        char *w_argv[] = {"/usr/sbin/baseos-wifi-init", NULL};
        spawn_detached(w_argv, 0);
    }
    if (is_nonempty_file("/data/ntp-enabled") && is_executable("/usr/sbin/baseos-ntp")) {
        char nbuf[16];
        if (read_small_file("/data/ntp-enabled", nbuf, sizeof(nbuf)) > 0) {
            trim_ws(nbuf);
            if (strcmp(nbuf, "yes") == 0) {
                pid_t npid = fork();
                if (npid == 0) {
                    sleep(2);
                    int lfd = open("/var/log/baseos-ntp.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
                    if (lfd >= 0) {
                        dup2(lfd, STDOUT_FILENO);
                        dup2(lfd, STDERR_FILENO);
                        if (lfd > 2) close(lfd);
                    }
                    char *n_argv[] = {"/usr/sbin/baseos-ntp", "run", NULL};
                    execv(n_argv[0], n_argv);
                    _exit(127);
                }
            }
        }
    }
    if (is_executable("/etc/init.d/dev")) {
        pid_t dpid = fork();
        if (dpid == 0) {
            sleep(2);
            char *d_argv[] = {"/etc/init.d/dev", NULL};
            execv(d_argv[0], d_argv);
            _exit(127);
        }
    }
    _exit(0);
}

static uint32_t fnv_file(const char *path)
{
    uint32_t h = 2166136261u;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    unsigned char buf[1024];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < n; i++)
            h = (h ^ buf[i]) * 16777619u;
    }
    close(fd);
    return h;
}

static int read_headphone_pop_fix(const char *path)
{
    int pop_fix = 0;
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        trim_ws(line);
        if (strcmp(line, "headphone_pop_fix=true") == 0) pop_fix = 1;
        else if (strcmp(line, "headphone_pop_fix=false") == 0) pop_fix = 0;
    }
    fclose(f);
    return pop_fix;
}

static void compute_conf_stamp(const char *path, char *out, size_t cap)
{
    char build[64] = "";
    read_baseos_release_field("BASEOS_BUILD", build, sizeof(build));
    if (!build[0]) read_baseos_release_field("BASEOS_VERSION", build, sizeof(build));
    uint32_t sh = fnv_file("/usr/share/baseos/shadow");
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(out, cap, "%s:%08x:absent", build, sh);
        return;
    }
    uint32_t h = fnv_file(path);
    snprintf(out, cap, "%s:%08x:%lld:%lld:%08x",
             build, sh, (long long)st.st_size, (long long)st.st_mtime, h);
}

static int resolve_config(const char *conf_path)
{
    char want_stamp[128], have_stamp[128] = "";
    compute_conf_stamp(conf_path, want_stamp, sizeof(want_stamp));
    if (read_small_file(CACHE_STAMP, have_stamp, sizeof(have_stamp)) > 0)
        trim_ws(have_stamp);
    if (strcmp(want_stamp, have_stamp) == 0 &&
        is_nonempty_file(CACHE_CONF) && is_nonempty_file(CACHE_SHADOW))
        return apply_cached_config();
    if (is_executable("/usr/sbin/baseos-config")) {
        const char *src = (conf_path && is_regular_file(conf_path)) ? conf_path : "/dev/null";
        char *argv[] = {"/usr/sbin/baseos-config", (char *)src, NULL};
        if (run_cmd_wait(argv, 1) == 0) {
            int c1 = copy_file_mode("/run/baseos.conf", CACHE_CONF, 0644);
            int c2 = copy_file_mode("/run/shadow", CACHE_SHADOW, 0600);
            if (c1 == 0 && c2 == 0)
                (void)write_file_mode(CACHE_STAMP, want_stamp, strlen(want_stamp), 0644);
            else
                unlink(CACHE_STAMP);
            return read_headphone_pop_fix("/run/baseos.conf");
        }
    }
    return apply_cached_config();
}

static pid_t sync_wake_dram_start(int *pipe_rd_out)
{
    *pipe_rd_out = -1;
    if (!is_regular_file("/usr/share/baseos/native/capsule.bin") ||
        !is_executable("/usr/sbin/native-health"))
        return 0;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        char *argv[] = {"/usr/sbin/native-health", "--sync-wake-dram", NULL};
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return -1;
    }
    *pipe_rd_out = pfd[0];
    return pid;
}

static void sync_wake_dram_finish(pid_t pid, int pipe_rd)
{
    if (pid == 0) return;
    char out[512];
    size_t used = 0;
    int ok = 0;
    if (pid > 0) {
        if (pipe_rd >= 0) {
            while (used + 1 < sizeof(out)) {
                ssize_t n = read(pipe_rd, out + used, sizeof(out) - 1 - used);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                used += (size_t)n;
            }
            close(pipe_rd);
        }
        out[used] = '\0';
        int status = 0;
        pid_t w;
        do {
            w = waitpid(pid, &status, 0);
        } while (w < 0 && errno == EINTR);
        if (w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0)
            ok = 1;
    } else {
        if (pipe_rd >= 0) close(pipe_rd);
        snprintf(out, sizeof(out), "failed to launch native-health");
        used = strlen(out);
    }
    if (ok) return;
    for (size_t i = 0; i < used; i++)
        if (out[i] == '\n') out[i] = ' ';
    while (used > 0 && out[used - 1] == ' ') out[--used] = '\0';
    char up[32] = "0", ubuf[64], line[640];
    if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0)
        sscanf(ubuf, "%31s", up);
    int n = used > 0
        ? snprintf(line, sizeof(line), "%s wake DRAM sync failed: %s\n", up, out)
        : snprintf(line, sizeof(line), "%s wake DRAM sync failed\n", up);
    if (n > 0) (void)append_file("/data/baseos-boot.log", line, (size_t)n);
}

static void spawn_system_cleanup(int system_mounted, int has_sound)
{
    if (!system_mounted && !has_sound) return;
    pid_t pid = fork();
    if (pid != 0) return;
    pid_t grand = fork();
    if (grand != 0) _exit(0);
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) {
        dup2(dn, STDIN_FILENO);
        dup2(dn, STDOUT_FILENO);
        dup2(dn, STDERR_FILENO);
        if (dn > 2) close(dn);
    }
    if (has_sound && is_executable("/usr/sbin/baseos-startup-sound")) {
        int lfd = open("/run/startup-sound.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lfd >= 0) {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            if (lfd > 2) close(lfd);
        }
        char *s_argv[] = {"/usr/sbin/baseos-startup-sound", NULL};
        (void)run_cmd_wait(s_argv, 0);
    }
    if (system_mounted)
        (void)umount("/mnt/system");
    _exit(0);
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

static int mount_frontend_card(int *tf1_out, char *fstype_out, size_t fcap,
                               char *prev_fstype_out, size_t pcap)
{
    *tf1_out = 0;
    fstype_out[0] = '\0';
    prev_fstype_out[0] = '\0';
    /* Avoid blocking on /data's mountpoint lock if /data is still mounting. */
    if (access("/run/data-mounted", F_OK) == 0 &&
        read_small_file(CACHE_FSTYPE, prev_fstype_out, pcap) > 0)
        trim_ws(prev_fstype_out);
    const char *devs[2] = {"/dev/mmcblk1p1", "/dev/mmcblk0p7"};
    for (int i = 0; i < 2; i++) {
        if (!is_block_device(devs[i])) continue;
        /* When cached fstype exists, probe it first; otherwise probe exfat first
         * on TF2 (mmcblk1p1) and vfat first on TF1 (mmcblk0p7). */
        const char *first_fs;
        if (prev_fstype_out[0])
            first_fs = (strcmp(prev_fstype_out, "exfat") == 0) ? "exfat" : "vfat";
        else
            first_fs = (i == 0) ? "exfat" : "vfat";
        const char *second_fs = (strcmp(first_fs, "exfat") == 0) ? "vfat" : "exfat";
        if (try_mount_card(devs[i], first_fs) == 0) {
            snprintf(fstype_out, fcap, "%s", first_fs);
            *tf1_out = (i == 1);
            return 1;
        }
        if (try_mount_card(devs[i], second_fs) == 0) {
            snprintf(fstype_out, fcap, "%s", second_fs);
            *tf1_out = (i == 1);
            return 1;
        }
        if (is_executable("/usr/sbin/fsck.fat")) {
            char *f_argv[] = {"/usr/sbin/fsck.fat", "-a", (char *)devs[i], NULL};
            (void)run_cmd_wait(f_argv, 1);
        }
        if (try_mount_card(devs[i], "vfat") == 0) {
            snprintf(fstype_out, fcap, "vfat");
            *tf1_out = (i == 1);
            return 1;
        }
        if (try_mount_card(devs[i], "exfat") == 0) {
            snprintf(fstype_out, fcap, "exfat");
            *tf1_out = (i == 1);
            return 1;
        }
    }
    return 0;
}

static int run_sysinit(void)
{
    (void)mount("proc", "/proc", "proc", MS_NODEV | MS_NOEXEC | MS_NOSUID, NULL);
    (void)mount("sys", "/sys", "sysfs", MS_NODEV | MS_NOEXEC | MS_NOSUID, NULL);

    if (access("/sys/class/power_supply/axp2202-battery/os_sleep", W_OK) == 0)
        (void)write_file_mode("/sys/class/power_supply/axp2202-battery/os_sleep", "16", 2, 0644);

    int dev_mounted = 0, root_ro = 0;
    check_proc_mounts(&dev_mounted, &root_ro);
    if (!dev_mounted)
        (void)mount("dev", "/dev", "devtmpfs", 0, NULL);

    /* Ensure /dev/input has a non-zero mtime for SDL gamepad scanning without udev. */
    const struct timespec t1[2] = {{1, 0}, {1, 0}};
    (void)utimensat(AT_FDCWD, "/dev/input", t1, AT_SYMLINK_NOFOLLOW);

    check_root_errors(root_ro);
    mount_usr_lib();

    (void)mkdir("/dev/pts", 0755);
    (void)mkdir("/dev/shm", 0755);
    if (access("/dev/fd", F_OK) != 0) (void)symlink("/proc/self/fd", "/dev/fd");
    if (access("/dev/stdin", F_OK) != 0) (void)symlink("/proc/self/fd/0", "/dev/stdin");
    if (access("/dev/stdout", F_OK) != 0) (void)symlink("/proc/self/fd/1", "/dev/stdout");
    if (access("/dev/stderr", F_OK) != 0) (void)symlink("/proc/self/fd/2", "/dev/stderr");

    (void)mount("devpts", "/dev/pts", "devpts", 0, "gid=5,mode=620");
    (void)mount("debugfs", "/sys/kernel/debug", "debugfs", MS_NODEV | MS_NOEXEC | MS_NOSUID, NULL);
    (void)mount("tmpfs", "/dev/shm", "tmpfs", 0, "mode=1777,size=256m");
    (void)mount("tmpfs", "/tmp", "tmpfs", 0, "mode=1777,size=256m");
    (void)mount("tmpfs", "/run", "tmpfs", 0, "mode=755,size=32m");
    (void)mount("tmpfs", "/var", "tmpfs", 0, "mode=755,size=64m");

    if (detect_charger_boot()) {
        if (access("/sys/firmware/devicetree/base/chosen/baseos,native-boot", F_OK) == 0) {
            char *c_argv[] = {"/usr/sbin/native-health", "--accept-charger", NULL};
            if (run_cmd_wait(c_argv, 1) != 0) {
                for (;;) sleep(60);
            }
        }
        char *ch_argv[] = {"/usr/sbin/baseos-charger", NULL};
        while (run_cmd_wait(ch_argv, 0) != 0) sleep(60);
    }

    (void)mkdir("/var/lib", 0755);
    (void)mkdir("/var/log", 0755);
    (void)mkdir("/var/tmp", 01777);
    (void)mkdir("/var/lib/alsa", 0755);
    (void)mkdir("/var/lib/bluealsa", 0755);
    (void)mkdir("/var/empty", 0755);
    symlink_force("/run", "/var/run");

    /* Start read-only early work in parallel before /data mount: GPU module,
     * native boot acceptance, and read-only TF2 slot wait. No storage writes
     * (GPT expansion, card mounts, or FAT repair) occur until acceptance passes. */
    pid_t gpu_pid = fork();
    if (gpu_pid == 0) {
        (void)load_module("/lib/modules/mali_kbase.ko", "");
        _exit(0);
    }
    int health_rd = -1;
    pid_t health_pid = accept_native_boot_start(&health_rd);
    pid_t tf2_pid = fork();
    if (tf2_pid == 0) {
        wait_for_tf2();
        _exit(0);
    }

    (void)mkdir("/data", 0755);
    if (mount("/dev/mmcblk0p6", "/data", "ext4", MS_NOATIME, NULL) != 0)
        (void)mount("tmpfs", "/data", "tmpfs", 0, NULL);
    (void)write_file_mode("/run/data-mounted", "1\n", 2, 0644);
    (void)mkdir("/data/bluetooth", 0755);
    (void)mkdir("/data/bluealsa", 0755);
    (void)mkdir("/data/dropbear", 0755);
    (void)mkdir("/data/cache", 0755);
    trim_data_cache_if_low();
    symlink_force("/data/bluetooth", "/var/lib/bluetooth");

    setup_timezone_entropy_machine_id();

    if (gpu_pid > 0) {
        int st = 0;
        while (waitpid(gpu_pid, &st, 0) < 0 && errno == EINTR) {}
    }

    /* Native acceptance must succeed before any GPT/FAT writes, updater, USB,
     * radio, or frontend handoff. Fails closed on launch or wait error. */
    accept_native_boot_finish(health_pid, health_rd);

    /* First-boot GPT expansion (after /data + native acceptance; 3 sysfs reads -> no-op). */
    maybe_expand_storage();

    if (is_regular_file("/data/update/state") && is_executable("/usr/sbin/baseos-update")) {
        char *bc_argv[] = {"/usr/sbin/baseos-update", "boot-check", NULL};
        (void)run_cmd_wait(bc_argv, 0);
    }

    int menu_held = menu_button_held();
    int wake_rd = -1;
    pid_t wake_pid = (!menu_held) ? sync_wake_dram_start(&wake_rd) : 0;

    if (tf2_pid > 0) {
        int st = 0;
        while (waitpid(tf2_pid, &st, 0) < 0 && errno == EINTR) {}
    } else {
        wait_for_tf2();
    }

    (void)mkdir("/mnt/sdcard", 0755);
    int usb_storage_mode = 0;
    if (menu_held && is_executable("/usr/sbin/usb-storage-mode")) {
        char *u_argv[] = {"/usr/sbin/usb-storage-mode", "prepare", NULL};
        if (run_cmd_wait(u_argv, 0) == 0) {
            usb_storage_mode = 1;
            if (is_executable("/usr/sbin/baseos-config")) {
                char *cfg_argv[] = {"/usr/sbin/baseos-config", "/dev/null", NULL};
                (void)run_cmd_wait(cfg_argv, 1);
            } else {
                (void)apply_cached_config();
            }
        }
    }

    if (!usb_storage_mode) {
        int tf1_on_sdcard = 0;
        char fstype[16] = "", prev_fstype[16] = "";
        int card_mounted = mount_frontend_card(&tf1_on_sdcard, fstype, sizeof(fstype),
                                               prev_fstype, sizeof(prev_fstype));
        char link_buf[64];
        ssize_t ln = readlink("/mnt/SDCARD", link_buf, sizeof(link_buf) - 1);
        if (ln < 0 || (size_t)ln != 11 || memcmp(link_buf, "/mnt/sdcard", 11) != 0)
            symlink_force("/mnt/sdcard", "/mnt/SDCARD");
        if (card_mounted && fstype[0] && strcmp(fstype, prev_fstype) != 0)
            (void)write_file_mode(CACHE_FSTYPE, fstype, strlen(fstype), 0644);

        /* Scan TF1 synchronously for baseos.conf, *.bosupd, and startup_sound.wav
         * so updated credentials/headphone_pop_fix take effect immediately and
         * TF1 updates never run concurrently with a frontend. */
        int has_upd = card_mounted && has_extension_file("/mnt/sdcard", ".bosupd");
        int has_sound = 0;
        int system_mounted = 0;
        const char *conf_path = NULL;
        if (card_mounted && tf1_on_sdcard) {
            conf_path = "/mnt/sdcard/baseos.conf";
            has_sound = is_nonempty_file("/mnt/sdcard/startup_sound.wav");
        } else {
            (void)mkdir("/mnt/system", 0755);
            if (mount("/dev/mmcblk0p7", "/mnt/system", "vfat", MS_RDONLY, NULL) == 0) {
                system_mounted = 1;
                conf_path = "/mnt/system/baseos.conf";
                if (!has_upd) has_upd = has_extension_file("/mnt/system", ".bosupd");
                has_sound = is_nonempty_file("/mnt/system/startup_sound.wav");
            }
        }

        int headphone_pop_fix = resolve_config(conf_path);

        if (has_upd && is_executable("/usr/sbin/baseos-update")) {
            if (system_mounted) {
                (void)umount("/mnt/system");
                system_mounted = 0;
            }
            write_boot_header_and_flush(
                card_mounted ? "/mnt/sdcard/baseos-boot.log" : "/tmp/baseos-boot.log",
                card_mounted);
            char *up_argv[] = {"/usr/sbin/baseos-update", "apply", NULL};
            (void)run_cmd_wait(up_argv, 0);
        }

        if (wake_pid == 0 && menu_held)
            wake_pid = sync_wake_dram_start(&wake_rd);
        sync_wake_dram_finish(wake_pid, wake_rd);

        if (is_regular_file("/lib/modules/h700_speaker_amp.ko")) {
            char logline[64];
            int llen = snprintf(logline, sizeof(logline), "h700_amp: headphone_pop_fix=%s\n",
                                headphone_pop_fix ? "true" : "false");
            if (llen > 0) (void)write_file_mode("/run/h700-speaker-amp.log", logline, (size_t)llen, 0644);
            char params[48];
            snprintf(params, sizeof(params), "apply=1 headphone_pop_fix=%d", headphone_pop_fix);
            (void)load_module("/lib/modules/h700_speaker_amp.ko", params);
        }

        /* Defer /mnt/system unmount (~60 ms RCU wait) and optional startup sound
         * to an adopted child after amp attach, matching rcS. */
        spawn_system_cleanup(system_mounted, has_sound);

        /* Pre-read sorted usr-lib.sqfs hot prefix only on two-card (TF2) boots
         * where sdc0 is idle while sdc2 serves the frontend. */
        if (card_mounted && !tf1_on_sdcard)
            spawn_usr_lib_readahead();
    }

    char wifi_s[16], bt_s[16];
    read_baseos_release_field("BASEOS_WIFI", wifi_s, sizeof(wifi_s));
    read_baseos_release_field("BASEOS_BLUETOOTH", bt_s, sizeof(bt_s));
    int wifi_on = (strcmp(wifi_s, "0") != 0);
    int bt_on = (strcmp(bt_s, "0") != 0);
    spawn_background_services(wifi_on, bt_on);
    return 0;
}

/* --- Fast normal-boot frontend handoff (falls back to frontend-session) --- */

static sigjmp_buf g_counter_jmp;
static void sigill_handler(int sig)
{
    (void)sig;
    siglongjmp(g_counter_jmp, 1);
}

static int record_boot_clock(char *legacy_out, size_t lcap,
                             char *pre_out, size_t pcap,
                             char *post_out, size_t rcap,
                             char *tot_out, size_t tcap)
{
#if defined(__aarch64__)
    struct sigaction sa, old;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigill_handler;
    if (sigaction(SIGILL, &sa, &old) != 0) return -1;
    if (sigsetjmp(g_counter_jmp, 1) != 0) {
        sigaction(SIGILL, &old, NULL);
        return -1;
    }
    uint64_t freq = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    if (freq != 24000000u) {
        sigaction(SIGILL, &old, NULL);
        return -1;
    }
    struct timespec raw, boot;
    uint64_t before = 0, after = 0;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(before) :: "memory");
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &raw) != 0) {
        sigaction(SIGILL, &old, NULL);
        return -1;
    }
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(after) :: "memory");
    sigaction(SIGILL, &old, NULL);
    if (clock_gettime(CLOCK_BOOTTIME, &boot) != 0 || after < before ||
        after - before > freq / 10000u)
        return -1;

    uint64_t ticks = before + (after - before) / 2u;
    uint64_t total_ns = (ticks / freq) * UINT64_C(1000000000) +
                        (ticks % freq) * UINT64_C(1000000000) / freq;
    uint64_t post_ns = (uint64_t)raw.tv_sec * UINT64_C(1000000000) + (uint64_t)raw.tv_nsec;
    if (post_ns > total_ns) return -1;
    uint64_t pre_ns = total_ns - post_ns;
    uint64_t boot_ns = (uint64_t)boot.tv_sec * UINT64_C(1000000000) + (uint64_t)boot.tv_nsec;

    uint64_t legacy_cs = boot_ns / UINT64_C(10000000);
    uint64_t pre_ms = (pre_ns + 500000u) / 1000000u;
    uint64_t post_ms = (post_ns + 500000u) / 1000000u;
    uint64_t tot_ms = (total_ns + 500000u) / 1000000u;

    snprintf(legacy_out, lcap, "%" PRIu64 ".%02" PRIu64, legacy_cs / 100u, legacy_cs % 100u);
    snprintf(pre_out, pcap, "%" PRIu64 ".%03" PRIu64, pre_ms / 1000u, pre_ms % 1000u);
    snprintf(post_out, rcap, "%" PRIu64 ".%03" PRIu64, post_ms / 1000u, post_ms % 1000u);
    snprintf(tot_out, tcap, "%" PRIu64 ".%03" PRIu64, tot_ms / 1000u, tot_ms % 1000u);

    char line[128];
    int n = snprintf(line, sizeof(line), "%s %s %s %s\n", legacy_out, pre_out, post_out, tot_out);
    if (n > 0) (void)write_file_mode("/run/boot-clock-handoff", line, (size_t)n, 0644);
    n = snprintf(line, sizeof(line), "%s\n", legacy_out);
    if (n > 0) (void)write_file_mode("/run/boot-frontend-exec", line, (size_t)n, 0644);
    return 0;
#else
    (void)legacy_out; (void)lcap; (void)pre_out; (void)pcap;
    (void)post_out; (void)rcap; (void)tot_out; (void)tcap;
    return -1;
#endif
}

static void export_baseos_release(void)
{
    FILE *f = fopen("/etc/baseos-release", "re");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        trim_ws(line);
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *v = eq + 1;
        size_t vlen = strlen(v);
        if (vlen >= 2 && v[0] == '"' && v[vlen - 1] == '"') {
            v[vlen - 1] = '\0';
            v++;
        }
        (void)setenv(line, v, 1);
    }
    fclose(f);
}

static void format_cs2(const char *sec3, char *out, size_t cap)
{
    unsigned long whole = 0, ms = 0;
    if (sscanf(sec3, "%lu.%3lu", &whole, &ms) < 1) {
        snprintf(out, cap, "%s", sec3);
        return;
    }
    unsigned long cs = (whole * 1000ul + ms + 5ul) / 10ul;
    snprintf(out, cap, "%lu.%02lu", cs / 100ul, cs % 100ul);
}

static void write_boot_header_and_flush(const char *log_path, int flush_early)
{
    int marker = open("/run/boot-header-logged", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (marker < 0) return;
    close(marker);

    char boot_id[64] = "?";
    if (read_small_file("/proc/sys/kernel/random/boot_id", boot_id, sizeof(boot_id)) > 0) {
        char *dash = strchr(boot_id, '-');
        if (dash) *dash = '\0';
        trim_ws(boot_id);
    }
    char up[24] = "0.00";
    char ubuf[64];
    if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0)
        sscanf(ubuf, "%23s", up);
    time_t now = time(NULL);
    struct tm tm_now;
    char tstr[32] = "1970-01-01 00:00:00";
    if (localtime_r(&now, &tm_now))
        strftime(tstr, sizeof(tstr), "%Y-%m-%d %H:%M:%S", &tm_now);
    char ver[64] = "", tgt[64] = "";
    const char *env_ver = getenv("BASEOS_VERSION");
    const char *env_tgt = getenv("BASEOS_TARGET");
    if (!env_ver) read_baseos_release_field("BASEOS_VERSION", ver, sizeof(ver));
    if (!env_tgt) read_baseos_release_field("BASEOS_TARGET", tgt, sizeof(tgt));
    const char *v = env_ver ? env_ver : (ver[0] ? ver : "?");
    const char *t = env_tgt ? env_tgt : (tgt[0] ? tgt : "?");
    char entry[512];
    int n = snprintf(entry, sizeof(entry),
                     "%s === BaseOS boot %s, BaseOS %s for %s, boot %s ===\n",
                     up, tstr, v, t, boot_id);
    if (n > 0) (void)append_file(log_path, entry, (size_t)n);

    if (flush_early && is_regular_file("/data/baseos-boot.log")) {
        int in = open("/data/baseos-boot.log", O_RDONLY | O_CLOEXEC);
        if (in >= 0) {
            int out = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
            if (out >= 0) {
                char buf[4096];
                ssize_t r;
                int ok = 1;
                while ((r = read(in, buf, sizeof(buf))) > 0) {
                    if (write(out, buf, (size_t)r) != r) { ok = 0; break; }
                }
                close(out);
                if (ok) unlink("/data/baseos-boot.log");
            }
            close(in);
        }
    }
}

static int fallback_frontend_session(void)
{
    if (access("/run/boot-header-logged", F_OK) != 0) {
        int card_ok = !is_nonempty_file("/run/usb-storage-device") && is_mountpoint("/mnt/sdcard");
        write_boot_header_and_flush(card_ok ? "/mnt/sdcard/baseos-boot.log" : "/tmp/baseos-boot.log",
                                    card_ok);
    }
    char *argv[] = {"/usr/sbin/frontend-session", NULL};
    execv(argv[0], argv);
    return 127;
}

static int run_frontend(void)
{
    /* Delegate any non-normal, maintenance, migration, trial, installer, or respawn
     * boot to the full shell frontend-session without duplicating its logic. */
    if (access("/run/baseos-shutting-down", F_OK) == 0 ||
        is_nonempty_file("/run/usb-storage-device") ||
        is_nonempty_file("/run/boot-frontend-exec") ||
        access("/data/boot-pair-v2/complete", F_OK) != 0 ||
        is_regular_file("/data/update/state") ||
        !is_mountpoint("/mnt/sdcard") ||
        is_regular_file("/mnt/sdcard/MinUI.zip") ||
        has_extension_file("/mnt/sdcard", ".pakz"))
        return fallback_frontend_session();

    if (is_regular_file("/usr/share/baseos/native/generation")) {
        char gen[80], done_path[160];
        if (read_small_file("/usr/share/baseos/native/generation", gen, sizeof(gen)) <= 0)
            return fallback_frontend_session();
        trim_ws(gen);
        snprintf(done_path, sizeof(done_path), "/data/boot-native-v1/done-%s", gen);
        if (access(done_path, F_OK) != 0)
            return fallback_frontend_session();
    }

    const char *launch = NULL;
    const char *frontend = NULL;
    const char *frontend_name = "custom frontend";
    int is_binary = 0;

    if (is_regular_file("/mnt/sdcard/System/frontend")) {
        launch = "/mnt/sdcard/System/frontend";
        frontend = "generic";
        is_binary = 1;
    } else if (is_regular_file("/mnt/sdcard/System/launch_frontend.sh")) {
        launch = "/mnt/sdcard/System/launch_frontend.sh";
        frontend = "generic";
    } else if (is_regular_file("/mnt/sdcard/System/slot")) {
        launch = "/mnt/sdcard/System/slot";
        frontend = "slot";
        frontend_name = "Slot";
        is_binary = 1;
    } else if (is_regular_file("/mnt/sdcard/.system/h700/paks/MinUI.pak/launch.sh")) {
        launch = "/mnt/sdcard/.system/h700/paks/MinUI.pak/launch.sh";
        frontend = "nextui";
        frontend_name = "MinUI";
    } else if (is_regular_file("/mnt/SDCARD/spruce/scripts/runtime.sh")) {
        launch = "/mnt/SDCARD/spruce/scripts/runtime.sh";
        frontend = "spruce";
        frontend_name = "spruceOS";
    } else {
        return fallback_frontend_session();
    }

    export_baseos_release();
    (void)setenv("XDG_CACHE_HOME", "/data/cache", 0);
    (void)setenv("MESA_SHADER_CACHE_MAX_SIZE", "32M", 0);
    if (strcmp(frontend, "slot") == 0)
        (void)setenv("SLOT_ROOT", "/mnt/sdcard", 1);
    if (strcmp(frontend, "slot") == 0 || strcmp(frontend, "generic") == 0) {
        if (chdir("/mnt/sdcard") != 0) return fallback_frontend_session();
    }

    /* Wait for /dev/mali0 (normally already present from early sysinit). */
    int gpu_waits = 0;
    while (access("/dev/mali0", F_OK) != 0 && gpu_waits < 300) {
        struct timespec ts = {0, 10000000};
        nanosleep(&ts, NULL);
        gpu_waits++;
    }

    char legacy[24] = "", pre[24] = "", post[24] = "", tot[24] = "";
    int have_clock = (record_boot_clock(legacy, sizeof(legacy), pre, sizeof(pre),
                                        post, sizeof(post), tot, sizeof(tot)) == 0);
    if (!have_clock) {
        char ubuf[64];
        if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0) {
            sscanf(ubuf, "%23s", legacy);
            char line[32];
            int n = snprintf(line, sizeof(line), "%s\n", legacy);
            if (n > 0) (void)write_file_mode("/run/boot-frontend-exec", line, (size_t)n, 0644);
        }
    }

    /* Log header + Startup line + start baseos-diag asynchronously off the exec path.
     * Double-fork so PID 1 adopts the logger and the frontend inherits no zombies. */
    pid_t log_pid = fork();
    if (log_pid == 0) {
        pid_t grand = fork();
        if (grand != 0) _exit(0);
        write_boot_header_and_flush("/mnt/sdcard/baseos-boot.log", 1);
        char up[24] = "0.00";
        char ubuf[64];
        if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0)
            sscanf(ubuf, "%23s", up);
        char gwait[64] = "";
        if (gpu_waits > 0) {
            snprintf(gwait, sizeof(gwait), ", after %d.%02d s waiting for the GPU",
                     gpu_waits / 100, gpu_waits % 100);
        }
        char entry[512];
        if (have_clock) {
            char p2[32], r2[32], t2[32];
            format_cs2(pre, p2, sizeof(p2));
            format_cs2(post, r2, sizeof(r2));
            format_cs2(tot, t2, sizeof(t2));
            int n = snprintf(entry, sizeof(entry),
                             "%s Startup: %s s before Linux, %s s Linux to menu, %s s total (%s%s)\n",
                             up, p2, r2, t2, frontend_name, gwait);
            if (n > 0) (void)append_file("/mnt/sdcard/baseos-boot.log", entry, (size_t)n);
        } else if (legacy[0]) {
            char l2[32];
            format_cs2(legacy, l2, sizeof(l2));
            int n = snprintf(entry, sizeof(entry),
                             "%s Startup: %s s Linux to menu (%s%s)\n",
                             up, l2, frontend_name, gwait);
            if (n > 0) (void)append_file("/mnt/sdcard/baseos-boot.log", entry, (size_t)n);
        }
        if (is_executable("/usr/sbin/baseos-diag") &&
            access("/run/baseos-diag-boot", F_OK) != 0) {
            (void)setenv("BASEOS_BOOT_LOG", "/mnt/sdcard/baseos-boot.log", 1);
            (void)syscall(SYS_ioprio_set, 1, 0, 3 << 13);
            char *d_argv[] = {"/usr/sbin/baseos-diag", "--boot", NULL};
            spawn_detached(d_argv, 19);
        }
        _exit(0);
    } else if (log_pid > 0) {
        int st = 0;
        while (waitpid(log_pid, &st, 0) < 0 && errno == EINTR) {}
    }

    if (is_binary) {
        char log_path[64];
        snprintf(log_path, sizeof(log_path), "/tmp/%s.log", frontend);
        int lfd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lfd >= 0) {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            if (lfd > 2) close(lfd);
        }
        char *argv[] = {"/lib/ld-linux-aarch64.so.1", (char *)launch, NULL};
        execv(argv[0], argv);
        return 127;
    }
    if (strcmp(frontend, "generic") == 0) {
        int lfd = open("/tmp/generic.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lfd >= 0) {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            if (lfd > 2) close(lfd);
        }
    }
    char *argv[] = {"/bin/sh", (char *)launch, NULL};
    execv(argv[0], argv);
    return 127;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "sysinit") == 0)
        return run_sysinit();
    if (argc >= 2 && strcmp(argv[1], "frontend") == 0)
        return run_frontend();
    fprintf(stderr, "usage: baseos-init <sysinit|frontend>\n");
    return 2;
}
