#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <limits.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include "../simplefs.h"

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage:\n"
		"  %s <mountpoint> demo\n"
		"  %s <mountpoint> zero\n"
		"  %s <mountpoint> erase\n"
		"  %s <mountpoint> hashes\n"
		"  %s <mountpoint> sectors <N>\n",
		prog, prog, prog, prog, prog);
	exit(1);
}

static int open_file(const char *mountpoint)
{
	char path[PATH_MAX];
	DIR *d;
	struct dirent *e;
	int fd = -1;

	d = opendir(mountpoint);
	if (!d) {
		perror("opendir");
		return -1;
	}
	while ((e = readdir(d))) {
		if (e->d_type == DT_REG) {
			snprintf(path, sizeof(path), "%s/%s",
				 mountpoint, e->d_name);
			fd = open(path, O_RDONLY);
			if (fd >= 0)
				break;
		}
	}
	closedir(d);
	if (fd < 0)
		fprintf(stderr, "No regular files found in %s\n", mountpoint);
	return fd;
}

static void cmd_demo(const char *mountpoint)
{
	char path[PATH_MAX];
	DIR *d;
	struct dirent *e;

	srand((unsigned)time(NULL));

	d = opendir(mountpoint);
	if (!d) { perror("opendir"); return; }

	while ((e = readdir(d))) {
		int fd;
		uint32_t rnd, got;

		if (e->d_type != DT_REG)
			continue;

		snprintf(path, sizeof(path), "%s/%s", mountpoint, e->d_name);
		fd = open(path, O_RDWR);
		if (fd < 0) { perror(path); continue; }

		rnd = (uint32_t)rand();
		if (write(fd, &rnd, sizeof(rnd)) != sizeof(rnd)) {
			perror("write");
			close(fd);
			continue;
		}

		if (lseek(fd, 0, SEEK_SET) < 0) { perror("lseek"); close(fd); continue; }

		got = 0;
		if (read(fd, &got, sizeof(got)) != sizeof(got)) {
			perror("read");
			close(fd);
			continue;
		}

		printf("%-12s  wrote=%-10u  read=%-10u  %s\n",
		       e->d_name, rnd, got, rnd == got ? "OK" : "FAIL");
		close(fd);
	}
	closedir(d);
}

static void cmd_zero(const char *mountpoint)
{
	int fd = open_file(mountpoint);
	if (fd < 0) return;

	if (ioctl(fd, SIMPLEFS_IOC_ZERO_FILES) < 0)
		perror("ioctl ZERO_FILES");
	else
		printf("All files zeroed.\n");
	close(fd);
}

static void cmd_erase(const char *mountpoint)
{
	int fd = open_file(mountpoint);
	if (fd < 0) return;

	if (ioctl(fd, SIMPLEFS_IOC_ERASE_FS) < 0)
		perror("ioctl ERASE_FS");
	else
		printf("Filesystem erased (superblock wiped).\n");
	close(fd);
}

static long count_files(const char *mountpoint)
{
	DIR *d = opendir(mountpoint);
	struct dirent *e;
	long n = 0;

	if (!d) {
		perror("opendir");
		return -1;
	}
	while ((e = readdir(d)))
		if (e->d_type == DT_REG)
			n++;
	closedir(d);
	return n;
}

static void cmd_hashes(const char *mountpoint)
{
	int fd;
	long n;
	struct simplefs_hash_entry *entries;
	struct simplefs_hashes_arg arg;
	uint32_t i;

	/* Size the buffer to the actual number of files (no fixed limit). */
	n = count_files(mountpoint);
	if (n < 0)
		return;
	if (n == 0) {
		printf("No files.\n");
		return;
	}

	fd = open_file(mountpoint);
	if (fd < 0)
		return;

	entries = calloc((size_t)n, sizeof(*entries));
	if (!entries) {
		perror("calloc");
		close(fd);
		return;
	}

	arg.entries = entries;
	arg.count   = (uint32_t)n;

	if (ioctl(fd, SIMPLEFS_IOC_GET_HASHES, &arg) < 0) {
		perror("ioctl GET_HASHES");
		free(entries);
		close(fd);
		return;
	}

	for (i = 0; i < arg.count; i++)
		printf("%-12s  file_index=%-4u  crc32=0x%08x\n",
		       entries[i].name, entries[i].file_index, entries[i].hash);

	free(entries);
	close(fd);
}

static void cmd_sectors(const char *mountpoint, uint32_t fidx)
{
	int fd = open_file(mountpoint);
	struct simplefs_sector_map_arg smap;

	if (fd < 0) return;

	smap.file_index   = fidx;
	smap.start_sector = 0;
	smap.sector_count = 0;

	if (ioctl(fd, SIMPLEFS_IOC_GET_SECTOR_MAP, &smap) < 0) {
		perror("ioctl GET_SECTOR_MAP");
		close(fd);
		return;
	}

	printf("file%u: start_sector=%u  sector_count=%u\n",
	       fidx, smap.start_sector, smap.sector_count);
	close(fd);
}

int main(int argc, char *argv[])
{
	if (argc < 3)
		usage(argv[0]);

	const char *mountpoint = argv[1];
	const char *cmd        = argv[2];

	if (strcmp(cmd, "demo") == 0) {
		cmd_demo(mountpoint);
	} else if (strcmp(cmd, "zero") == 0) {
		cmd_zero(mountpoint);
	} else if (strcmp(cmd, "erase") == 0) {
		cmd_erase(mountpoint);
	} else if (strcmp(cmd, "hashes") == 0) {
		cmd_hashes(mountpoint);
	} else if (strcmp(cmd, "sectors") == 0) {
		char *end;
		unsigned long n;

		if (argc < 4) usage(argv[0]);
		errno = 0;
		n = strtoul(argv[3], &end, 10);
		if (errno != 0 || end == argv[3] || *end != '\0') {
			fprintf(stderr, "invalid file index: %s\n", argv[3]);
			return 1;
		}
		cmd_sectors(mountpoint, (uint32_t)n);
	} else {
		usage(argv[0]);
	}

	return 0;
}