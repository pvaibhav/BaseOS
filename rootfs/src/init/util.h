/* File, process, kmsg, module, and metadata primitives for baseos-init. */
#ifndef BASEOS_INIT_UTIL_H
#define BASEOS_INIT_UTIL_H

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

#endif /* BASEOS_INIT_UTIL_H */
