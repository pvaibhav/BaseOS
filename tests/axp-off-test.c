/* Exercise the real program with an emulated adapter and mount table. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <mntent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int adapter_ioctl(int fd, unsigned long request, ...);
static int device_open(const char *path, int flags, ...);
static ssize_t device_write(int fd, const void *buf, size_t count);
static FILE *mount_table(const char *path, const char *mode);
static FILE *swap_table(const char *path, const char *mode);
static int remount(const char *source, const char *target, const char *type,
		   unsigned long flags, const void *data);
static int storage_access(const char *path, int mode);
static unsigned int no_sleep(unsigned int seconds);
static int no_nanosleep(const struct timespec *req, struct timespec *rem);
static void no_sync(void);

#define main axp_off_main
#define ioctl adapter_ioctl
#define open device_open
#define write device_write
#define setmntent mount_table
#define fopen swap_table
#define mount remount
#define access storage_access
#define sleep no_sleep
#define nanosleep no_nanosleep
#define sync no_sync
#include "../rootfs/src/axp-off.c"
#undef main
#undef ioctl
#undef open
#undef write
#undef setmntent
#undef fopen
#undef mount
#undef access
#undef sleep
#undef nanosleep
#undef sync

static int rw[3], writes, reads, remounts, sleeps, nanosleeps, syncs;
static int fail_mount, short_read, supported, usb_storage, swapping, empty_table;
static int ineffective_mount, write_error;
static unsigned char timing;
static int timing_reads, fail_final_read;
static enum {
	OK, READ_ERROR, WRITE_ERROR, SHORT_WRITE, VERIFY_ERROR, IGNORED_WRITE, CHANGED_UPPER_BITS
} timing_fault;
static unsigned char reg_value, pwroff_en_value, irq_en_values[5], written;
static unsigned char write_regs[32], write_vals[32];
static const char *const points[] = { "/", "/data", "/mnt/sdcard" };

static int adapter_ioctl(int fd, unsigned long request, ...)
{
	assert(fd == 1000);
	va_list args;
	va_start(args, request);
	if (request == I2C_FUNCS) {
		*va_arg(args, unsigned long *) = supported ? I2C_FUNC_I2C : 0;
	} else if (request == I2C_SLAVE_FORCE) {
		assert(va_arg(args, unsigned) == 0x34);
	} else {
		assert(request == I2C_RDWR);
		struct i2c_rdwr_ioctl_data *t = va_arg(args, void *);
		assert(t->nmsgs == 2);
		assert(t->msgs[0].addr == 0x34 && t->msgs[0].flags == 0);
		assert(t->msgs[0].len == 1);
		unsigned char reg = t->msgs[0].buf[0];
		int incomplete = short_read;
		assert(t->msgs[1].addr == 0x34 && t->msgs[1].flags == I2C_M_RD);
		assert(t->msgs[1].len == 1);
		if (reg == 0x27) {
			incomplete |= fail_final_read && syncs;
			t->msgs[1].buf[0] = reg_value;
		} else if (reg == 0x26) {
			timing_reads++;
			incomplete |= timing_fault == READ_ERROR ||
				(timing_fault == VERIFY_ERROR && timing_reads == 2);
			t->msgs[1].buf[0] = timing;
		} else if (reg == 0x22)
			t->msgs[1].buf[0] = pwroff_en_value;
		else if (reg >= 0x40 && reg <= 0x44)
			t->msgs[1].buf[0] = irq_en_values[reg - 0x40];
		else
			assert(!"unexpected I2C register read");
		reads++;
		va_end(args);
		return incomplete ? 1 : 2;
	}
	va_end(args);
	return 0;
}

static int device_open(const char *path, int flags, ...)
{
	if (!strcmp(path, "/dev/i2c-5"))
		return 1000;
	return open(path, flags);
}

static ssize_t device_write(int fd, const void *buf, size_t count)
{
	assert(fd == 1000 && count == 2); /* No separate register-select write. */
	const unsigned char *bytes = buf;
	if (bytes[0] != 0x26 || syncs)
		assert(!rw[0] && !rw[1] && !rw[2]);
	assert(writes < 32);
	write_regs[writes] = bytes[0];
	write_vals[writes] = bytes[1];
	if (bytes[0] == 0x27)
		written = bytes[1];
	writes++;
	if (write_error || (bytes[0] == 0x26 && timing_fault == WRITE_ERROR)) {
		errno = EIO;
		return -1;
	}
	if (bytes[0] == 0x26) {
		if (timing_fault == SHORT_WRITE) {
			errno = 0;
			return 1;
		}
		if (timing_fault != IGNORED_WRITE)
			timing = timing_fault == CHANGED_UPPER_BITS ? bytes[1] ^ 0x80 : bytes[1];
	}
	return 2;
}

static FILE *mount_table(const char *path, const char *mode)
{
	assert(!strcmp(path, "/proc/mounts") && !strcmp(mode, "r"));
	FILE *f = tmpfile();
	assert(f);
	if (!empty_table) {
		for (int i = 0; i < 3; i++)
			fprintf(f, "/dev/mmcblk0p%d %s %s %s,noatime,nosuid,nodev%s 0 0\n",
				i + 5, points[i], i == 2 ? "vfat" : "ext4", rw[i] ? "rw" : "ro",
				i == 2 ? ",errors=remount-ro" : "");
		fputs("tmpfs /run tmpfs rw 0 0\nproc /proc proc rw 0 0\n"
		      "adb /dev/usb-ffs/adb functionfs rw 0 0\n", f);
	}
	rewind(f);
	return f;
}

static FILE *swap_table(const char *path, const char *mode)
{
	if (strcmp(path, "/proc/swaps"))
		return fopen(path, mode);
	FILE *f = tmpfile();
	assert(f);
	fputs("Filename Type Size Used Priority\n", f);
	if (swapping)
		fputs("/data/swap file 1024 512 -2\n", f);
	rewind(f);
	return f;
}

static int remount(const char *source, const char *target, const char *type,
		   unsigned long flags, const void *data)
{
	assert(!source && !type && !data);
	assert(flags == (MS_REMOUNT | MS_RDONLY | MS_NOATIME | MS_NOSUID | MS_NODEV));
	for (int i = 0; i < 3; i++) {
		if (strcmp(target, points[i]))
			continue;
		remounts++;
		if (i == fail_mount) {
			errno = EBUSY;
			return -1;
		}
		if (!ineffective_mount)
			rw[i] = 0;
		return 0;
	}
	assert(!"attempted to remount a virtual filesystem");
	return -1;
}

static int storage_access(const char *path, int mode)
{
	assert(!strcmp(path, "/run/usb-storage-device") && mode == F_OK);
	return usb_storage ? 0 : -1;
}
static unsigned int no_sleep(unsigned int seconds)
{
	assert(seconds == 5);
	sleeps++;
	return 0;
}
static int no_nanosleep(const struct timespec *req, struct timespec *rem)
{
	(void)rem;
	assert(req->tv_sec == 0 && req->tv_nsec == 50000000);
	nanosleeps++;
	return 0;
}
static void no_sync(void) { syncs++; }

static void reset(void)
{
	for (int i = 0; i < 3; i++) rw[i] = 1;
	writes = reads = remounts = sleeps = nanosleeps = syncs = 0;
	short_read = usb_storage = swapping = empty_table = 0;
	timing_reads = fail_final_read = 0;
	timing_fault = OK;
	ineffective_mount = write_error = 0;
	fail_mount = -1;
	supported = 1;
	reg_value = 0x08;
	timing = 0xB7;
	pwroff_en_value = 0x15; /* Bit 0 set + unrelated bit 2 + bit 4 preserved by RMW */
	for (int i = 0; i < 5; i++)
		irq_en_values[i] = (unsigned char)(0xA0 + i);
	written = 0;
	memset(write_regs, 0, sizeof write_regs);
	memset(write_vals, 0, sizeof write_vals);
}

static void assert_poweroff_sequence(int timing_writes)
{
	const unsigned char *regs = write_regs + timing_writes;
	const unsigned char *vals = write_vals + timing_writes;

	assert(writes == timing_writes + 18);
	if (timing_writes)
		assert(write_regs[0] == 0x26 && write_vals[0] == 0xB4);
	for (int i = 0; i < 5; i++) {
		assert(regs[i] == (unsigned char)(0x40 + i) && vals[i] == 0x00);
		assert(regs[5 + i] == (unsigned char)(0x48 + i) && vals[5 + i] == 0xFF);
	}
	assert(regs[10] == 0x22 && vals[10] == (unsigned char)((pwroff_en_value & ~0x01u) | 0x0Au));
	assert(regs[11] == 0x27 && vals[11] == 0x01);
	assert(regs[12] == 0x22 && vals[12] == pwroff_en_value);
	for (int i = 0; i < 5; i++)
		assert(regs[13 + i] == (unsigned char)(0x40 + i) && vals[13 + i] == irq_en_values[i]);
	assert(written == 0x01 && nanosleeps == 1 && sleeps == 1);
}

static int run(char *option)
{
	char *args[] = { "axp-off", option, NULL };
	return axp_off_main(option ? 2 : 1, args);
}

static void test_startup_timing(void)
{
	char *mixed[] = { "axp-off", "--now", "--short-press", NULL };
	reset();
	assert(axp_off_main(3, mixed) == 2 && reads == 0 && writes == 0);
	assert(run("--unknown") == 2 && reads == 0 && writes == 0);

	for (int value = 0; value <= 0xFF; value++) {
		int expected_writes = (value & 3) != 0;
		reset();
		timing = value;
		assert(run("--short-press") == 0 && timing == (value & 0xFC));
		assert(writes == expected_writes);
		assert(reads == timing_reads && timing_reads == 1 + writes);
		assert(run("--short-press") == 0 && writes == expected_writes);
		assert(!remounts && !syncs && !sleeps && !nanosleeps);
	}

	for (int fault = READ_ERROR; fault <= CHANGED_UPPER_BITS; fault++) {
		reset();
		timing_fault = fault;
		assert(run("--short-press") == 1 && writes == (fault != READ_ERROR));
		if (fault == SHORT_WRITE)
			assert(errno == EIO);
		assert(!remounts && !syncs && !sleeps && !nanosleeps);

		reset();
		timing_fault = fault;
		assert(run("--now") == 1);
		assert_poweroff_sequence(fault != READ_ERROR);
	}

	reset();
	timing = 0xB4;
	assert(run("--now") == 1 && timing_reads == 1);
	assert_poweroff_sequence(0);
	reset();
	fail_final_read = 1;
	assert(run("--now") == 1 && timing_reads == 0 && writes == 0);
}

int main(void)
{
	struct mntent options = { .mnt_opts = "rw,dirsync,errors=remount-ro" };
	assert(!mount_option(&options, "ro"));
	assert(mount_option(&options, "rw"));
	assert(!mount_option(&options, "sync"));
	assert(readonly_flags(&options) == (MS_REMOUNT | MS_RDONLY | MS_DIRSYNC));
	options.mnt_opts = "ro,noatime,nosuid,nodev,sync";
	assert(mount_option(&options, "ro"));
	assert(readonly_flags(&options) == (MS_REMOUNT | MS_RDONLY | MS_NOATIME |
		MS_NOSUID | MS_NODEV | MS_SYNCHRONOUS));
	options.mnt_opts = "xro,rofoo,errors=remount-ro,async,nosuidfoo,xnodev";
	assert(!mount_option(&options, "ro"));
	assert(!mount_option(&options, "sync"));
	assert(readonly_flags(&options) == (MS_REMOUNT | MS_RDONLY));
	options.mnt_opts = "";
	assert(!mount_option(&options, "ro"));
	options.mnt_opts = ",,rw,,ro,";
	assert(mount_option(&options, "ro"));

	assert(setenv("BASEOS_SYS_ROOT", "/tmp/axp-fixture", 1) == 0);
	reset();
	assert(run(NULL) == 0 && reads == 1 && writes == 0 && remounts == 0 && syncs == 0);
	test_startup_timing();
	/* An exact ro option needs no remount. An rw FAT mount whose error policy
	 * contains "ro" must still be remounted, and must fail the verification
	 * pass if a reported successful remount did not actually change it. */
	reset();
	for (int i = 0; i < 3; i++) rw[i] = 0;
	assert(run("--now") == 1 && remounts == 0);
	assert(timing == 0xB4 && timing_reads == 2);
	assert_poweroff_sequence(1);
	reset();
	rw[0] = rw[1] = 0;
	assert(readonly_mounts("/proc/mounts", 0) == -1 && remounts == 0);
	assert(readonly_mounts("/proc/mounts", 1) == 0 && remounts == 1 && !rw[2]);
	assert(readonly_mounts("/proc/mounts", 0) == 0);
	for (unsigned value = 0; value < 16; value++) {
		reset(); reg_value = value;
		assert(run("--now") == 1); /* The emulated PMIC leaves the process alive. */
		assert_poweroff_sequence(1);
		assert(remounts == 3);
	}
	for (int i = 0; i < 3; i++) {
		reset(); fail_mount = i;
		assert(run("--now") == 1 && writes == 0 && rw[i]);
	}
	reset(); short_read = 1;
	assert(run("--now") == 1 && writes == 0 && remounts == 0 && errno == EIO);
	reset(); supported = 0;
	assert(run("--now") == 1 && writes == 0 && reads == 0 && remounts == 0);
	reset(); usb_storage = 1;
	assert(run("--now") == 1 && writes == 0 && remounts == 0);
	reset(); swapping = 1;
	assert(run("--now") == 1 && writes == 0 && remounts == 0);
	reset(); empty_table = 1;
	assert(run("--now") == 1 && writes == 0);
	reset(); ineffective_mount = 1;
	assert(run("--now") == 1 && writes == 0 && remounts == 3);
	reset(); write_error = 1;
	assert(run("--now") == 1);
	assert_poweroff_sequence(1);
	return 0;
}
