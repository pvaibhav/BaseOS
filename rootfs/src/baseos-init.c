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

#include "init/util.h"
#include "init/config.h"
#include "init/ewub.h"
#include "init/mount.h"
#include "init/frontend.h"
#include "init/native.h"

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
        int tf2_present = is_block_device(TF2_DISK);
        int system_mounted = tf2_present && mount_system_card();
        const char *system_conf = "/mnt/system/baseos.conf";
        int has_frontends = system_mounted && conf_has_frontends(system_conf);
        int tf1_updated = 0;
        if (has_frontends &&
            has_extension_file("/mnt/system", ".bosupd") &&
            is_executable("/usr/sbin/baseos-update")) {
            char *up_argv[] = {"/usr/sbin/baseos-update", "apply", NULL};
            if (run_cmd_wait(up_argv, 0) != 0) sleep(3);
            tf1_updated = 1;
        }
        char node[64] = "";
        enum tf2_mode mode = tf2_present
            ? ewub_select(system_conf, has_frontends, node, sizeof(node))
            : TF2_UNCHECKED;
        int card_mounted = mount_frontend_card(&tf1_on_sdcard, mode, node, &system_mounted);
        char link_buf[64];
        ssize_t ln = readlink("/mnt/SDCARD", link_buf, sizeof(link_buf) - 1);
        if (ln < 0 || (size_t)ln != 11 || memcmp(link_buf, "/mnt/sdcard", 11) != 0)
            symlink_force("/mnt/sdcard", "/mnt/SDCARD");

        /* Scan TF1 synchronously for baseos.conf, *.bosupd, and startup_sound.wav
         * so updated credentials/headphone_pop_fix take effect immediately and
         * TF1 updates never run concurrently with a frontend. */
        int has_upd = !(tf1_updated && tf1_on_sdcard) &&
            has_extension_file("/mnt/sdcard", ".bosupd");
        int has_sound = 0;
        const char *conf_path = NULL;
        if (card_mounted && tf1_on_sdcard) {
            conf_path = "/mnt/sdcard/baseos.conf";
            has_sound = is_nonempty_file("/mnt/sdcard/startup_sound.wav");
        } else {
            if (!system_mounted) system_mounted = mount_system_card();
            if (system_mounted) {
                conf_path = system_conf;
                if (!has_upd && !tf1_updated)
                    has_upd = has_extension_file("/mnt/system", ".bosupd");
                has_sound = is_nonempty_file("/mnt/system/startup_sound.wav");
            }
        }

        if (!tf2_present && conf_path && conf_has_frontends(conf_path) && !is_block_device(TF2_DISK))
            ewub_log("tf2_frontends is set but there is no TF2 card");

        int headphone_pop_fix = resolve_config(conf_path);

        if (has_upd && is_executable("/usr/sbin/baseos-update")) {
            if (system_mounted) {
                (void)umount("/mnt/system");
                system_mounted = 0;
            }
            write_boot_header_and_flush(
                card_mounted ? "/mnt/sdcard/baseos-boot.log" : "/tmp/baseos-boot.log",
                card_mounted);
            char *up_argv[] = {"/usr/sbin/baseos-update", "apply",
                               tf1_updated ? "card" : NULL, NULL};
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
         * to an adopted child after amp attach, matching the legacy init flow. */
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

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "sysinit") == 0)
        return run_sysinit();
    if (argc >= 2 && strcmp(argv[1], "frontend") == 0)
        return run_frontend();
    fprintf(stderr, "usage: baseos-init <sysinit|frontend>\n");
    return 2;
}
