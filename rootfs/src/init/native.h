/* Native bootloader health acceptance and wake DRAM synchronization. */
#ifndef BASEOS_INIT_NATIVE_H
#define BASEOS_INIT_NATIVE_H

static pid_t spawn_native_health(const char *flag, int *pipe_rd_out)
{
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        char *argv[] = {"/usr/sbin/native-health", (char *)flag, NULL};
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

static int collect_native_health(pid_t pid, int pipe_rd, char *out, size_t cap,
                                 size_t *used_out, int report_wait_err)
{
    size_t used = 0;
    int ok = 0;
    if (pid > 0) {
        if (pipe_rd >= 0) {
            while (used + 1 < cap) {
                ssize_t n = read(pipe_rd, out + used, cap - 1 - used);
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
        else if (report_wait_err && w != pid && used == 0) {
            snprintf(out, cap, "waitpid failed (errno=%d)", errno);
            used = strlen(out);
        }
    } else {
        if (pipe_rd >= 0) close(pipe_rd);
        snprintf(out, cap, "failed to launch native-health");
        used = strlen(out);
    }
    for (size_t i = 0; i < used; i++)
        if (out[i] == '\n') out[i] = ' ';
    while (used > 0 && out[used - 1] == ' ') out[--used] = '\0';
    *used_out = used;
    return ok;
}

/* Returns 0 on stock boot (marker absent), >0 child pid on native boot,
 * or -1 on native launch error (caller must fail closed). */
static pid_t accept_native_boot_start(int *pipe_rd_out)
{
    *pipe_rd_out = -1;
    if (access("/sys/firmware/devicetree/base/chosen/baseos,native-boot", F_OK) != 0)
        return 0;
    return spawn_native_health("--accept", pipe_rd_out);
}

static void accept_native_boot_finish(pid_t pid, int pipe_rd)
{
    if (pid == 0) return;
    char out[512];
    size_t used = 0;
    if (collect_native_health(pid, pipe_rd, out, sizeof(out), &used, 1))
        return;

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

static pid_t sync_wake_dram_start(int *pipe_rd_out)
{
    *pipe_rd_out = -1;
    if (!is_regular_file("/usr/share/baseos/native/capsule.bin") ||
        !is_executable("/usr/sbin/native-health"))
        return 0;
    return spawn_native_health("--sync-wake-dram", pipe_rd_out);
}

static void sync_wake_dram_finish(pid_t pid, int pipe_rd)
{
    if (pid == 0) return;
    char out[512];
    size_t used = 0;
    if (collect_native_health(pid, pipe_rd, out, sizeof(out), &used, 0))
        return;

    char up[32] = "0", ubuf[64], line[640];
    if (read_small_file("/proc/uptime", ubuf, sizeof(ubuf)) > 0)
        sscanf(ubuf, "%31s", up);
    int n = used > 0
        ? snprintf(line, sizeof(line), "%s wake DRAM sync failed: %s\n", up, out)
        : snprintf(line, sizeof(line), "%s wake DRAM sync failed\n", up);
    if (n > 0) (void)append_file("/data/baseos-boot.log", line, (size_t)n);
}

#endif /* BASEOS_INIT_NATIVE_H */
