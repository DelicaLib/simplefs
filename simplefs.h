#ifndef SIMPLEFS_H
#define SIMPLEFS_H

#ifdef __KERNEL__
# include <linux/types.h>
# include <linux/ioctl.h>
#else
# include <stdint.h>
# include <sys/ioctl.h>
# ifndef __user
#  define __user
# endif
# ifndef __le32
#  define __le32 uint32_t
# endif
# ifndef __u8
#  define __u8 uint8_t
# endif
# ifndef __u32
#  define __u32 uint32_t
# endif
#endif

#define SIMPLEFS_MAGIC      0x53494D50
#define SIMPLEFS_BLOCK_SIZE 512
#define SIMPLEFS_ROOT_INO   1

struct simplefs_sb_disk {
	__le32 magic;
	__le32 version;
	__le32 sb1_sector;
	__le32 sb2_sector;
	__le32 sectors_per_file;
	__le32 max_name_len;
	__le32 file_count;
	__le32 data_start;
	__u8   reserved[512 - 8 * 4 - 4];  // 476 bytes
	__le32 crc32;
};

struct simplefs_hash_entry {
	__u32 file_index;
	__u32 hash;
	char  name[32];
};

struct simplefs_hashes_arg {
	struct simplefs_hash_entry __user *entries;
	__u32 count;
};

struct simplefs_sector_map_arg {
	__u32 file_index;
	__u32 start_sector;
	__u32 sector_count;
};

#define SIMPLEFS_IOC_MAGIC          'S'
#define SIMPLEFS_IOC_ZERO_FILES      _IO  (SIMPLEFS_IOC_MAGIC, 1)
#define SIMPLEFS_IOC_ERASE_FS        _IO  (SIMPLEFS_IOC_MAGIC, 2)
#define SIMPLEFS_IOC_GET_HASHES     _IOWR (SIMPLEFS_IOC_MAGIC, 3, struct simplefs_hashes_arg)
#define SIMPLEFS_IOC_GET_SECTOR_MAP _IOWR (SIMPLEFS_IOC_MAGIC, 4, struct simplefs_sector_map_arg)

#ifdef __KERNEL__
#include <linux/fs.h>
#include <linux/mutex.h>

struct simplefs_sb_info {
	uint32_t sb1_sector;
	uint32_t sb2_sector;
	uint32_t sectors_per_file;
	uint32_t max_name_len;
	uint32_t file_count;
	uint32_t data_start;
	uint32_t block_size;		/* runtime block size = device logical block size */
	struct mutex io_lock;		/* serialises ioctl data/metadata operations */
};

struct simplefs_inode_info {
	uint32_t     file_index;
	struct inode vfs_inode;
};

#define SIMPLEFS_I(i)  container_of(i, struct simplefs_inode_info, vfs_inode)
#define SIMPLEFS_SB(s) ((struct simplefs_sb_info *)(s)->s_fs_info)

#endif /* __KERNEL__ */

#endif /* SIMPLEFS_H */