/* Fast normal-boot frontend handoff, boot-clock recording, and log header flush. */
#ifndef BASEOS_INIT_FRONTEND_H
#define BASEOS_INIT_FRONTEND_H

#include "../boot-clock.h"

static int record_boot_clock(struct baseos_boot_clock *clk)
{
    if (baseos_read_boot_clock(clk) != 0)
        return -1;
    char line[128];
    int n = snprintf(line, sizeof(line), "%s %s %s %s\n",
                     clk->legacy, clk->pre, clk->post, clk->total);
    if (n > 0) (void)write_file_mode("/run/boot-clock-handoff", line, (size_t)n, 0644);
    n = snprintf(line, sizeof(line), "%s\n", clk->legacy);
    if (n > 0) (void)write_file_mode("/run/boot-frontend-exec", line, (size_t)n, 0644);
    return 0;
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
        /* A stock start: the session checks whether to try the fast loader again. */
        if (access(done_path, F_OK) != 0 ||
            access("/sys/firmware/devicetree/base/chosen/baseos,native-boot", F_OK) != 0)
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

    struct baseos_boot_clock clk;
    memset(&clk, 0, sizeof(clk));
    int have_clock = (record_boot_clock(&clk) == 0);
    if (!have_clock) {
        char ubuf[64];
        if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0) {
            sscanf(ubuf, "%23s", clk.legacy);
            char line[32];
            int n = snprintf(line, sizeof(line), "%s\n", clk.legacy);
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
        char ewub_note[64];
        ewub_startup_note(ewub_note, sizeof(ewub_note));
        char entry[512];
        if (have_clock) {
            char p2[32], r2[32], t2[32];
            format_cs2(clk.pre, p2, sizeof(p2));
            format_cs2(clk.post, r2, sizeof(r2));
            format_cs2(clk.total, t2, sizeof(t2));
            int n = snprintf(entry, sizeof(entry),
                             "%s Startup: %s s before Linux, %s s Linux to menu, %s s total (%s%s%s)\n",
                             up, p2, r2, t2, frontend_name, gwait, ewub_note);
            if (n > 0) (void)append_file("/mnt/sdcard/baseos-boot.log", entry, (size_t)n);
        } else if (clk.legacy[0]) {
            char l2[32];
            format_cs2(clk.legacy, l2, sizeof(l2));
            int n = snprintf(entry, sizeof(entry),
                             "%s Startup: %s s Linux to menu (%s%s%s)\n",
                             up, l2, frontend_name, gwait, ewub_note);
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

#endif /* BASEOS_INIT_FRONTEND_H */
