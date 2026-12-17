/* Configuration caching, hostname, timezone, entropy, and machine-id setup. */
#ifndef BASEOS_INIT_CONFIG_H
#define BASEOS_INIT_CONFIG_H

#define CACHE_CONF "/data/baseos-config.cache"
#define CACHE_SHADOW "/data/baseos-shadow.cache"
#define CACHE_STAMP "/data/baseos-config.stamp"
#define CACHE_FSTYPE "/data/last-card-fstype"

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

#endif /* BASEOS_INIT_CONFIG_H */
