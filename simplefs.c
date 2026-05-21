#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/fs_context.h>
#include <linux/slab.h>
#include <linux/buffer_head.h>
#include <linux/blkdev.h>
#include <linux/crc32.h>
#include <linux/uaccess.h>
#include <linux/pagemap.h>
#include <linux/statfs.h>
#include <linux/version.h>
#include "simplefs.h"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("SimpleFS — a simple block-device filesystem");

/* Module parameters */
static char *disk_name        = "";
static uint  sb1_sector       = 0;
static uint  sb2_sector       = 1;
static uint  sectors_per_file = 1;
static uint  max_name_len     = 8;

module_param(disk_name,        charp, 0444);
module_param(sb1_sector,       uint,  0444);
module_param(sb2_sector,       uint,  0444);
module_param(sectors_per_file, uint,  0444);
module_param(max_name_len,     uint,  0444);

MODULE_PARM_DESC(disk_name,        "Block device name (e.g. vdb)");
MODULE_PARM_DESC(sb1_sector,       "Primary superblock sector");
MODULE_PARM_DESC(sb2_sector,       "Secondary superblock sector");
MODULE_PARM_DESC(sectors_per_file, "Sectors per file");
MODULE_PARM_DESC(max_name_len,     "Maximum filename length");

static struct kmem_cache *simplefs_inode_cache;

static void simplefs_inode_init_once(void *obj)
{
	struct simplefs_inode_info *si = obj;

	inode_init_once(&si->vfs_inode);
}

static struct inode *simplefs_alloc_inode(struct super_block *sb)
{
	struct simplefs_inode_info *si;

	si = kmem_cache_alloc(simplefs_inode_cache, GFP_KERNEL);
	if (!si)
		return NULL;
	return &si->vfs_inode;
}

static void simplefs_free_inode(struct inode *inode)
{
	kmem_cache_free(simplefs_inode_cache, SIMPLEFS_I(inode));
}

static void simplefs_put_super(struct super_block *sb)
{
	struct simplefs_sb_info *sbi = SIMPLEFS_SB(sb);

	kfree(sbi);
	sb->s_fs_info = NULL;
}

static int simplefs_write_sb(struct super_block *sb,
			      struct simplefs_sb_info *sbi)
{
	struct simplefs_sb_disk raw;
	struct buffer_head *bh;
	uint32_t crc;
	int i;
	uint32_t sectors[2] = { sbi->sb1_sector, sbi->sb2_sector };

	memset(&raw, 0, sizeof(raw));
	raw.magic            = cpu_to_le32(SIMPLEFS_MAGIC);
	raw.version          = cpu_to_le32(1);
	raw.sb1_sector       = cpu_to_le32(sbi->sb1_sector);
	raw.sb2_sector       = cpu_to_le32(sbi->sb2_sector);
	raw.sectors_per_file = cpu_to_le32(sbi->sectors_per_file);
	raw.max_name_len     = cpu_to_le32(sbi->max_name_len);
	raw.file_count       = cpu_to_le32(sbi->file_count);
	raw.data_start       = cpu_to_le32(sbi->data_start);

	crc = crc32_le(0, (const u8 *)&raw,
		       offsetof(struct simplefs_sb_disk, crc32));
	raw.crc32 = cpu_to_le32(crc);

	for (i = 0; i < 2; i++) {
		bh = sb_getblk(sb, sectors[i]);
		if (!bh)
			return -EIO;
		lock_buffer(bh);
		memcpy(bh->b_data, &raw, sizeof(raw));
		set_buffer_uptodate(bh);
		mark_buffer_dirty(bh);
		unlock_buffer(bh);
		sync_dirty_buffer(bh);
		brelse(bh);
	}
	return 0;
}

static int simplefs_mkfs(struct super_block *sb, struct simplefs_sb_info *sbi)
{
	uint64_t total   = bdev_nr_sectors(sb->s_bdev);
	uint32_t ds      = max(sbi->sb1_sector, sbi->sb2_sector) + 1;
	uint32_t fc;

	if (total <= ds || sbi->sectors_per_file == 0)
		return -EINVAL;

	fc = (uint32_t)((total - ds) / sbi->sectors_per_file);

	sbi->data_start  = ds;
	sbi->file_count  = fc;

	return simplefs_write_sb(sb, sbi);
}

static int simplefs_read_sb_sector(struct super_block *sb, uint32_t sector,
				   struct simplefs_sb_info *sbi)
{
	struct buffer_head *bh;
	struct simplefs_sb_disk *raw;
	uint32_t crc_stored, crc_calc;

	bh = sb_bread(sb, sector);
	if (!bh)
		return -EIO;

	raw = (struct simplefs_sb_disk *)bh->b_data;

	if (le32_to_cpu(raw->magic) != SIMPLEFS_MAGIC) {
		brelse(bh);
		return -EINVAL;
	}

	crc_stored = le32_to_cpu(raw->crc32);
	crc_calc   = crc32_le(0, (const u8 *)raw,
			      offsetof(struct simplefs_sb_disk, crc32));
	if (crc_stored != crc_calc) {
		brelse(bh);
		return -EILSEQ;
	}

	sbi->sb1_sector       = le32_to_cpu(raw->sb1_sector);
	sbi->sb2_sector       = le32_to_cpu(raw->sb2_sector);
	sbi->sectors_per_file = le32_to_cpu(raw->sectors_per_file);
	sbi->max_name_len     = le32_to_cpu(raw->max_name_len);
	sbi->file_count       = le32_to_cpu(raw->file_count);
	sbi->data_start       = le32_to_cpu(raw->data_start);

	brelse(bh);
	return 0;
}

static const struct inode_operations simplefs_file_inode_ops = {
	// getattr omitted — VFS default is sufficient
};

static const struct inode_operations simplefs_dir_inode_ops;

static struct inode *simplefs_iget(struct super_block *sb, unsigned long ino)
{
	struct simplefs_sb_info  *sbi = SIMPLEFS_SB(sb);
	struct simplefs_inode_info *si;
	struct inode *inode;

	inode = iget_locked(sb, ino);
	if (!inode)
		return ERR_PTR(-ENOMEM);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
	if (!(inode_state_read_once(inode) & I_NEW))
#else
	if (!(inode->i_state & I_NEW))
#endif
		return inode;

	si = SIMPLEFS_I(inode);

	if (ino == SIMPLEFS_ROOT_INO) {
		si->file_index = (uint32_t)-1;
		inode->i_mode  = S_IFDIR | 0755;
		inode->i_op    = &simplefs_dir_inode_ops;
		inode->i_fop   = &simple_dir_operations;
		set_nlink(inode, 2);
		inode->i_size  = 0;
	} else {
		uint32_t fidx = (uint32_t)(ino - 2);

		if (fidx >= sbi->file_count) {
			iget_failed(inode);
			return ERR_PTR(-ENOENT);
		}
		si->file_index = fidx;
		inode->i_mode  = S_IFREG | 0644;
		inode->i_op    = &simplefs_file_inode_ops;
		inode->i_fop   = NULL;  // set below after file_ops defined
		set_nlink(inode, 1);
		inode->i_size  = (loff_t)sbi->sectors_per_file * SIMPLEFS_BLOCK_SIZE;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
	simple_inode_init_ts(inode);
#else
	inode->i_atime = inode->i_mtime = inode->i_ctime = current_time(inode);
#endif
	unlock_new_inode(inode);
	return inode;
}

static ssize_t simplefs_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
	struct inode             *inode = file_inode(iocb->ki_filp);
	struct super_block       *sb    = inode->i_sb;
	struct simplefs_sb_info  *sbi   = SIMPLEFS_SB(sb);
	struct simplefs_inode_info *si  = SIMPLEFS_I(inode);
	loff_t pos   = iocb->ki_pos;
	loff_t size  = (loff_t)sbi->sectors_per_file * SIMPLEFS_BLOCK_SIZE;
	ssize_t total = 0;

	if (pos >= size)
		return 0;
	if (pos + (loff_t)iov_iter_count(to) > size)
		iov_iter_truncate(to, size - pos);

	while (iov_iter_count(to) > 0) {
		uint32_t sec_off   = (uint32_t)(pos / SIMPLEFS_BLOCK_SIZE);
		uint32_t byte_off  = (uint32_t)(pos % SIMPLEFS_BLOCK_SIZE);
		uint32_t can_read  = SIMPLEFS_BLOCK_SIZE - byte_off;
		sector_t blk       = sbi->data_start +
				     (sector_t)si->file_index * sbi->sectors_per_file +
				     sec_off;
		struct buffer_head *bh;
		size_t copied;

		if (can_read > iov_iter_count(to))
			can_read = iov_iter_count(to);

		bh = sb_bread(sb, blk);
		if (!bh)
			return total ? total : -EIO;

		copied = copy_to_iter(bh->b_data + byte_off, can_read, to);
		brelse(bh);

		if (copied == 0)
			break;

		pos   += copied;
		total += copied;
	}

	iocb->ki_pos = pos;
	return total;
}

static ssize_t simplefs_write_iter(struct kiocb *iocb, struct iov_iter *from)
{
	struct inode             *inode = file_inode(iocb->ki_filp);
	struct super_block       *sb    = inode->i_sb;
	struct simplefs_sb_info  *sbi   = SIMPLEFS_SB(sb);
	struct simplefs_inode_info *si  = SIMPLEFS_I(inode);
	loff_t pos   = iocb->ki_pos;
	loff_t size  = (loff_t)sbi->sectors_per_file * SIMPLEFS_BLOCK_SIZE;
	ssize_t total = 0;

	if (pos >= size)
		return -ENOSPC;
	if (pos + (loff_t)iov_iter_count(from) > size)
		iov_iter_truncate(from, size - pos);

	while (iov_iter_count(from) > 0) {
		uint32_t sec_off  = (uint32_t)(pos / SIMPLEFS_BLOCK_SIZE);
		uint32_t byte_off = (uint32_t)(pos % SIMPLEFS_BLOCK_SIZE);
		uint32_t can_write = SIMPLEFS_BLOCK_SIZE - byte_off;
		sector_t blk      = sbi->data_start +
				    (sector_t)si->file_index * sbi->sectors_per_file +
				    sec_off;
		struct buffer_head *bh;
		size_t copied;

		if (can_write > iov_iter_count(from))
			can_write = iov_iter_count(from);

		if (byte_off != 0 || can_write != SIMPLEFS_BLOCK_SIZE)
			bh = sb_bread(sb, blk);
		else
			bh = sb_getblk(sb, blk);

		if (!bh)
			return total ? total : -EIO;

		lock_buffer(bh);
		copied = copy_from_iter(bh->b_data + byte_off, can_write, from);
		if (copied == 0) {
			unlock_buffer(bh);
			brelse(bh);
			break;
		}
		set_buffer_uptodate(bh);
		mark_buffer_dirty(bh);
		unlock_buffer(bh);
		brelse(bh);

		pos   += copied;
		total += copied;
	}

	if (total > 0 && pos > inode->i_size)
		inode->i_size = pos;

	iocb->ki_pos = pos;
	return total;
}

static int sfs_zero_files(struct super_block *sb)
{
	struct simplefs_sb_info *sbi = SIMPLEFS_SB(sb);
	uint32_t f, s;

	for (f = 0; f < sbi->file_count; f++) {
		for (s = 0; s < sbi->sectors_per_file; s++) {
			sector_t blk = sbi->data_start +
				       (sector_t)f * sbi->sectors_per_file + s;
			struct buffer_head *bh = sb_getblk(sb, blk);

			if (!bh)
				return -EIO;
			lock_buffer(bh);
			memset(bh->b_data, 0, SIMPLEFS_BLOCK_SIZE);
			set_buffer_uptodate(bh);
			mark_buffer_dirty(bh);
			unlock_buffer(bh);
			brelse(bh);
		}
	}
	return 0;
}

static int sfs_erase_fs(struct super_block *sb)
{
	struct simplefs_sb_info *sbi = SIMPLEFS_SB(sb);
	uint32_t sectors[2] = { sbi->sb1_sector, sbi->sb2_sector };
	int i;

	for (i = 0; i < 2; i++) {
		struct buffer_head *bh = sb_getblk(sb, sectors[i]);

		if (!bh)
			return -EIO;
		lock_buffer(bh);
		memset(bh->b_data, 0, SIMPLEFS_BLOCK_SIZE);
		set_buffer_uptodate(bh);
		mark_buffer_dirty(bh);
		unlock_buffer(bh);
		sync_dirty_buffer(bh);
		brelse(bh);
	}
	return 0;
}

static int sfs_get_hashes(struct super_block *sb,
			  struct simplefs_hashes_arg __user *uarg)
{
	struct simplefs_sb_info *sbi = SIMPLEFS_SB(sb);
	struct simplefs_hashes_arg arg;
	struct simplefs_hash_entry *entries;
	uint32_t f, s, count;

	if (copy_from_user(&arg, uarg, sizeof(arg)))
		return -EFAULT;

	count = min_t(uint32_t, arg.count, sbi->file_count);
	entries = kcalloc(count, sizeof(*entries), GFP_KERNEL);
	if (!entries)
		return -ENOMEM;

	for (f = 0; f < count; f++) {
		uint32_t crc = 0;

		for (s = 0; s < sbi->sectors_per_file; s++) {
			sector_t blk = sbi->data_start +
				       (sector_t)f * sbi->sectors_per_file + s;
			struct buffer_head *bh = sb_bread(sb, blk);

			if (!bh) {
				kfree(entries);
				return -EIO;
			}
			crc = crc32_le(crc, bh->b_data, SIMPLEFS_BLOCK_SIZE);
			brelse(bh);
		}
		entries[f].file_index = f;
		entries[f].hash       = crc;
		snprintf(entries[f].name, sizeof(entries[f].name), "file%u", f);
	}

	if (copy_to_user(arg.entries, entries,
			 count * sizeof(*entries))) {
		kfree(entries);
		return -EFAULT;
	}

	if (put_user(count, &uarg->count)) {
		kfree(entries);
		return -EFAULT;
	}

	kfree(entries);
	return 0;
}

static int sfs_get_sector_map(struct super_block *sb,
			      struct simplefs_sector_map_arg __user *uarg)
{
	struct simplefs_sb_info *sbi = SIMPLEFS_SB(sb);
	struct simplefs_sector_map_arg arg;

	if (copy_from_user(&arg, uarg, sizeof(arg)))
		return -EFAULT;

	if (arg.file_index >= sbi->file_count)
		return -EINVAL;

	arg.start_sector = sbi->data_start +
			   arg.file_index * sbi->sectors_per_file;
	arg.sector_count = sbi->sectors_per_file;

	if (copy_to_user(uarg, &arg, sizeof(arg)))
		return -EFAULT;

	return 0;
}

static long simplefs_ioctl(struct file *filp, unsigned int cmd,
			   unsigned long arg)
{
	struct super_block *sb = file_inode(filp)->i_sb;

	switch (cmd) {
	case SIMPLEFS_IOC_ZERO_FILES:
		return sfs_zero_files(sb);
	case SIMPLEFS_IOC_ERASE_FS:
		return sfs_erase_fs(sb);
	case SIMPLEFS_IOC_GET_HASHES:
		return sfs_get_hashes(sb,
			(struct simplefs_hashes_arg __user *)arg);
	case SIMPLEFS_IOC_GET_SECTOR_MAP:
		return sfs_get_sector_map(sb,
			(struct simplefs_sector_map_arg __user *)arg);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations simplefs_file_ops = {
	.read_iter      = simplefs_read_iter,
	.write_iter     = simplefs_write_iter,
	.llseek         = generic_file_llseek,
	.unlocked_ioctl = simplefs_ioctl,
};

static int simplefs_readdir(struct file *filp, struct dir_context *ctx)
{
	struct inode            *dir = file_inode(filp);
	struct simplefs_sb_info *sbi = SIMPLEFS_SB(dir->i_sb);
	uint32_t f;

	if (!dir_emit_dots(filp, ctx))
		return 0;

	for (f = 0; f < sbi->file_count; f++) {
		loff_t entry_pos = (loff_t)(f + 2);
		char name[32];
		int  nlen;
		unsigned long ino;

		if (ctx->pos > entry_pos)
			continue;

		nlen = snprintf(name, sizeof(name), "file%u", f);
		ino  = (unsigned long)(f + 2);
		ctx->pos = entry_pos;
		if (!dir_emit(ctx, name, nlen, ino, DT_REG))
			return 0;
		ctx->pos = entry_pos + 1;
	}
	return 0;
}

static struct dentry *simplefs_lookup(struct inode *dir,
				      struct dentry *dentry,
				      unsigned int flags)
{
	struct simplefs_sb_info *sbi = SIMPLEFS_SB(dir->i_sb);
	uint32_t fidx;
	struct inode *inode = NULL;

	if (sscanf(dentry->d_name.name, "file%u", &fidx) == 1 &&
	    fidx < sbi->file_count) {
		inode = simplefs_iget(dir->i_sb, (unsigned long)(fidx + 2));
		if (IS_ERR(inode))
			return ERR_CAST(inode);
		inode->i_fop = &simplefs_file_ops;
	}

	return d_splice_alias(inode, dentry);
}

static const struct file_operations simplefs_dir_ops = {
	.read    = generic_read_dir,
	.iterate_shared = simplefs_readdir,
	.llseek  = generic_file_llseek,
};

static const struct inode_operations simplefs_dir_inode_ops = {
	.lookup = simplefs_lookup,
};

static const struct super_operations simplefs_sb_ops = {
	.alloc_inode   = simplefs_alloc_inode,
	.free_inode    = simplefs_free_inode,
	.put_super     = simplefs_put_super,
	.statfs        = simple_statfs,
};

static int simplefs_fill_super(struct super_block *sb, struct fs_context *fc)
{
	struct simplefs_sb_info *sbi;
	struct inode *root;
	int ret;

	sb->s_magic     = SIMPLEFS_MAGIC;
	sb->s_blocksize = SIMPLEFS_BLOCK_SIZE;
	sb->s_blocksize_bits = 9;
	sb->s_maxbytes  = MAX_LFS_FILESIZE;
	sb->s_op        = &simplefs_sb_ops;
	sb->s_flags    |= SB_RDONLY;
	sb->s_flags    &= ~SB_RDONLY;

	if (!sb_set_blocksize(sb, SIMPLEFS_BLOCK_SIZE)) {
		pr_err("simplefs: cannot set block size\n");
		return -EINVAL;
	}

	sbi = kzalloc(sizeof(*sbi), GFP_KERNEL);
	if (!sbi)
		return -ENOMEM;

	sbi->sb1_sector       = sb1_sector;
	sbi->sb2_sector       = sb2_sector;
	sbi->sectors_per_file = sectors_per_file ? sectors_per_file : 1;
	sbi->max_name_len     = max_name_len     ? max_name_len     : 8;

	sb->s_fs_info = sbi;

	ret = simplefs_read_sb_sector(sb, sb1_sector, sbi);
	if (ret) {
		ret = simplefs_read_sb_sector(sb, sb2_sector, sbi);
		if (ret) {
			pr_info("simplefs: no valid superblock, running mkfs\n");
			ret = simplefs_mkfs(sb, sbi);
			if (ret) {
				pr_err("simplefs: mkfs failed (%d)\n", ret);
				goto err_free_sbi;
			}
		}
	}

	root = simplefs_iget(sb, SIMPLEFS_ROOT_INO);
	if (IS_ERR(root)) {
		ret = PTR_ERR(root);
		goto err_free_sbi;
	}
	root->i_fop = &simplefs_dir_ops;

	sb->s_root = d_make_root(root);
	if (!sb->s_root) {
		ret = -ENOMEM;
		goto err_free_sbi;
	}

	return 0;

err_free_sbi:
	kfree(sbi);
	sb->s_fs_info = NULL;
	return ret;
}

static int simplefs_get_tree(struct fs_context *fc)
{
	return get_tree_bdev(fc, simplefs_fill_super);
}

static const struct fs_context_operations simplefs_fc_ops = {
	.get_tree = simplefs_get_tree,
};

static int simplefs_init_fs_context(struct fs_context *fc)
{
	fc->ops = &simplefs_fc_ops;
	return 0;
}

static struct file_system_type simplefs_type = {
	.name             = "simplefs",
	.init_fs_context  = simplefs_init_fs_context,
	.kill_sb          = kill_block_super,
	.owner            = THIS_MODULE,
	.fs_flags         = FS_REQUIRES_DEV,
};

static int __init simplefs_init(void)
{
	int ret;

	simplefs_inode_cache = kmem_cache_create(
		"simplefs_inode_cache",
		sizeof(struct simplefs_inode_info),
		0,
		SLAB_RECLAIM_ACCOUNT | SLAB_ACCOUNT,
		simplefs_inode_init_once);

	if (!simplefs_inode_cache)
		return -ENOMEM;

	ret = register_filesystem(&simplefs_type);
	if (ret) {
		kmem_cache_destroy(simplefs_inode_cache);
		return ret;
	}

	pr_info("simplefs: registered (disk=%s sb1=%u sb2=%u spf=%u mnl=%u)\n",
		disk_name, sb1_sector, sb2_sector, sectors_per_file, max_name_len);
	return 0;
}

static void __exit simplefs_exit(void)
{
	unregister_filesystem(&simplefs_type);
	rcu_barrier();
	kmem_cache_destroy(simplefs_inode_cache);
	pr_info("simplefs: unregistered\n");
}

module_init(simplefs_init);
module_exit(simplefs_exit);