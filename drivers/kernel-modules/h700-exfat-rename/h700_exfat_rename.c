// SPDX-License-Identifier: GPL-2.0
/*
 * Give back the space of files replaced by rename() on exFAT cards.
 *
 * The vendor kernel has exfat-nofuse 1.2.9 built in. Its rename deletes the
 * directory entry of the file it replaces but never frees the clusters, so
 * every "write x.tmp, rename it to x" loses the old size of x for good.
 *
 * This gives each exFAT mount a copy of the driver's super_operations with one
 * change: when the last user of a replaced file is gone, its clusters are freed
 * with the driver's own function, under the driver's own lock. Load it before
 * the card is mounted. If the kernel is not the audited one it does not load,
 * and exFAT works as before, leak included.
 */
#include <linux/module.h>
#include <linux/blkdev.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/kallsyms.h>
#include <linux/mutex.h>
#include <linux/utsname.h>
#ifdef EXFAT_TEST_LAYOUT
#include EXFAT_TEST_LAYOUT
#else
#include "h700_kernel_profile.h"

/* Private layout, read from the vendor driver's machine code (same in all 11 kernels). */
#define FID_BEFORE_INODE	144	/* exfat_inode_info: vfs_inode - fid */
#define FID_START_CLU		24
#define FID_FLAGS		40
#define SBI_NUM_CLUSTERS	24	/* includes the two reserved numbers */
#define SBI_CLUSTER_BITS	32
#define SBI_DEV_EJECTED		148
#define SBI_LOCK		0x8178
#endif

#define FIELD(type, base, offset) (*(type *)((char *)(base) + (offset)))

#define VOL_CLEAN 0
#define VOL_DIRTY 2

struct cluster_chain {			/* the driver's CHAIN_T */
	u32 first;
	s32 count;
	u8 flags;
};

static void (*free_cluster)(struct super_block *sb, struct cluster_chain *chain, s32 release);
static void (*set_vol_flags)(struct super_block *sb, u32 flag);
static const struct super_operations *vendor_ops;
static struct super_operations fixed_ops;
static struct dentry *(*vendor_mount)(struct file_system_type *type, int flags,
				      const char *dev, void *data);

static void fixed_evict_inode(struct inode *inode)
{
	struct super_block *sb = inode->i_sb;
	void *sbi = sb->s_fs_info;
	void *fid = (char *)inode - FID_BEFORE_INODE;
	loff_t size = i_size_read(inode);
	/*
	 * A replaced file has no links but is still hashed. unlink and rmdir
	 * unhash the inode. Those must be left alone: their clusters are free
	 * already, and i_size no longer says how many the inode owns.
	 */
	bool replaced = !inode->i_nlink && !inode_unhashed(inode);
	struct cluster_chain chain;

	vendor_ops->evict_inode(inode);	/* drops the cached pages first */
	if (!replaced || size <= 0 || (sb->s_flags & MS_RDONLY))
		return;

	/*
	 * The deleted directory entry must be on the card before its clusters
	 * are marked free. Otherwise a power cut in between leaves an entry
	 * whose clusters the next write takes.
	 */
	if (sync_blockdev(sb->s_bdev))
		return;
	blkdev_issue_flush(sb->s_bdev, GFP_NOFS, NULL);

	mutex_lock(&FIELD(struct mutex, sbi, SBI_LOCK));
	chain.first = FIELD(u32, fid, FID_START_CLU);
	chain.count = (s32)((size - 1) >> FIELD(u32, sbi, SBI_CLUSTER_BITS)) + 1;
	chain.flags = FIELD(u8, fid, FID_FLAGS);
	if (chain.first >= 2 && chain.first < FIELD(u32, sbi, SBI_NUM_CLUSTERS) &&
	    !FIELD(u32, sbi, SBI_DEV_EJECTED)) {
		set_vol_flags(sb, VOL_DIRTY);
		free_cluster(sb, &chain, S_ISDIR(inode->i_mode));
		set_vol_flags(sb, VOL_CLEAN);	/* as the driver's unlink does */
	}
	mutex_unlock(&FIELD(struct mutex, sbi, SBI_LOCK));
}

static struct dentry *fixed_mount(struct file_system_type *type, int flags,
				  const char *dev, void *data)
{
	struct dentry *root = vendor_mount(type, flags, dev, data);

	if (!IS_ERR(root) && root->d_sb->s_op == vendor_ops)
		root->d_sb->s_op = &fixed_ops;
	return root;
}

static int __init h700_exfat_rename_init(void)
{
	struct file_system_type *type = (void *)kallsyms_lookup_name("exfat_fs_type");

	if (strcmp(init_utsname()->version, H700_KERNEL_VERSION)) {
		pr_err("h700_exfat_rename: not the audited kernel\n");
		return -ENODEV;
	}
	free_cluster = (void *)kallsyms_lookup_name("exfat_free_cluster");
	set_vol_flags = (void *)kallsyms_lookup_name("fs_set_vol_flags");
	vendor_ops = (void *)kallsyms_lookup_name("exfat_sops");
	if (!type || !free_cluster || !set_vol_flags || !vendor_ops ||
	    (unsigned long)vendor_ops->evict_inode != kallsyms_lookup_name("exfat_evict_inode") ||
	    (unsigned long)type->mount != kallsyms_lookup_name("exfat_fs_mount")) {
		pr_err("h700_exfat_rename: exFAT driver not as audited\n");
		return -ENODEV;
	}
	fixed_ops = *vendor_ops;
	fixed_ops.evict_inode = fixed_evict_inode;
	vendor_mount = type->mount;
	WRITE_ONCE(type->mount, fixed_mount);
	pr_info("h700_exfat_rename: active for new exFAT mounts\n");
	return 0;
}
module_init(h700_exfat_rename_init);
/* No module_exit: mounted cards point here, so it stays until reboot. */

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Free the clusters of files replaced by rename on the vendor exFAT driver");
