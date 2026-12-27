/*
 * FastRPC reverse tunnel - tests for virtual filesystem
 *
 * Copyright (C) 2024 The HexagonRPC Contributors
 *
 * This file is part of HexagonRPC.
 *
 * HexagonRPC is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../hexagonrpcd/hexagonfs.h"

static int test_mapped_seq_read(const char *path)
{
	struct hexagonfs_fd file = {
		.is_assigned = true,
		.up = NULL,
		.ops = &hexagonfs_mapped_ops,
	};
	int ret, fd;
	char *buf1, *buf2;

	buf1 = malloc(256);
	if (buf1 == NULL)
		return 1;

	buf2 = malloc(256);
	if (buf2 == NULL)
		return 1;

	fd = open(path, O_RDONLY);
	if (fd == -1)
		return 1;

	ret = hexagonfs_mapped_ops.from_dirent(path, false, &file.data);
	if (ret)
		return 1;

	memset(buf1, 0, 6);
	memset(buf2, 0, 6);

	read(fd, buf1, 1);
	read(fd, &buf1[1], 5);
	hexagonfs_mapped_ops.read(&file, 1, buf2);
	hexagonfs_mapped_ops.read(&file, 5, &buf2[1]);
	if (memcmp(buf1, buf2, 6))
		return 1;

	memset(buf1, 0, 27);
	memset(buf2, 0, 27);

	lseek(fd, 819 - 6, SEEK_CUR);
	read(fd, buf1, 27);
	hexagonfs_mapped_ops.seek(&file, 819 - 6, SEEK_CUR);
	hexagonfs_mapped_ops.read(&file, 27, buf2);
	if (memcmp(buf1, buf2, 27))
		return 1;

	hexagonfs_mapped_ops.close(file.data);

	close(fd);

	free(buf2);
	free(buf1);

	return 0;
}

/*
 * A read-only mapped handle must never report S_IWUSR, no matter what is on
 * the heap (the PR used to leave the writable flag uninitialized here, so
 * MALLOC_PERTURB_ changed stat() results).
 */
static int test_mapped_readonly_stat(const char *path)
{
	struct hexagonfs_fd file = {
		.is_assigned = true,
		.up = NULL,
		.ops = &hexagonfs_mapped_ops,
	};
	struct stat stats;
	int ret;

	ret = hexagonfs_mapped_ops.from_dirent(path, false, &file.data);
	if (ret)
		return 1;

	ret = hexagonfs_mapped_ops.stat(&file, &stats);
	hexagonfs_mapped_ops.close(file.data);
	if (ret)
		return 1;

	if (!S_ISREG(stats.st_mode))
		return 1;

	if (stats.st_mode & S_IWUSR)
		return 1;

	return 0;
}

/*
 * The shared mapped_or_empty type must not silently accept writes to a
 * virtual (missing) file: it reports -EROFS instead of -ENOSYS.
 */
static int test_mapped_or_empty_write(void)
{
	struct hexagonfs_fd file = {
		.is_assigned = true,
		.up = NULL,
		.ops = &hexagonfs_mapped_or_empty_ops,
	};
	char c = 0;
	ssize_t ret;

	ret = hexagonfs_mapped_or_empty_ops.from_dirent("/nonexistent/hexagonfs/test",
							false, &file.data);
	if (ret)
		return 1;

	ret = hexagonfs_mapped_or_empty_ops.write(&file, 1, &c);
	hexagonfs_mapped_or_empty_ops.close(file.data);
	if (ret != -EROFS)
		return 1;

	return 0;
}

int main(int argc, const char **argv)
{
	int ret;

	if (argc < 2)
		return 1;

	ret = test_mapped_seq_read(argv[1]);
	if (ret)
		return ret;

	ret = test_mapped_readonly_stat(argv[1]);
	if (ret)
		return ret;

	ret = test_mapped_or_empty_write();
	if (ret)
		return ret;

	return 0;
}
