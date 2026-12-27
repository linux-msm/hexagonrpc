/*
 * HexagonFS mapped file/directory operations
 *
 * Copyright (C) 2023 The Sensor Shell Contributors
 *
 * This file is part of sensh.
 *
 * Sensh is free software: you can redistribute it and/or modify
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

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "hexagonfs.h"

struct mapped_ctx {
	int fd;		/* open file fd, or lower directory fd */
	int upper_fd;	/* overlay directory fd, or -1 */
	DIR *dir;	/* readdir stream over fd */
	DIR *upper_dir;	/* readdir stream over upper_fd */
	bool upper_done;
	bool overlay;
	bool writable;	/* node can be written through the overlay */
	bool empty;	/* or_empty file with no backing file yet */
};

static struct mapped_ctx *mapped_ctx_alloc(void)
{
	struct mapped_ctx *ctx;

	ctx = calloc(1, sizeof(*ctx));
	if (ctx != NULL) {
		ctx->fd = -1;
		ctx->upper_fd = -1;
	}

	return ctx;
}

static int mkdir_p(const char *path)
{
	char *copy, *p;
	int ret = 0;

	if (path == NULL || path[0] == '\0')
		return -EINVAL;

	copy = strdup(path);
	if (copy == NULL)
		return -ENOMEM;

	for (p = copy + 1; *p != '\0'; p++) {
		if (*p != '/')
			continue;

		*p = '\0';
		if (mkdir(copy, 0755) < 0 && errno != EEXIST) {
			ret = -errno;
			*p = '/';
			goto out;
		}
		*p = '/';
	}

	if (mkdir(copy, 0755) < 0 && errno != EEXIST)
		ret = -errno;

out:
	free(copy);
	return ret;
}

static char *path_dirname(const char *path)
{
	const char *slash;
	char *dir;
	size_t len;

	slash = strrchr(path, '/');
	if (slash == NULL)
		return strdup(".");

	len = slash - path;
	if (len == 0)
		return strdup("/");

	dir = malloc(len + 1);
	if (dir == NULL)
		return NULL;

	memcpy(dir, path, len);
	dir[len] = '\0';

	return dir;
}

/* Create any missing parent directories of upper so a file can live there. */
static int make_parent_dirs(const char *upper)
{
	char *dir;
	int ret;

	dir = path_dirname(upper);
	if (dir == NULL)
		return -ENOMEM;

	ret = 0;
	if (strcmp(dir, ".") != 0) {
		ret = mkdir_p(dir);
		if (ret) {
			fprintf(stderr, "Could not create overlay directory for %s: %s\n",
					upper, strerror(-ret));
		}
	}

	free(dir);
	return ret;
}

static bool prepare_upper_dir(const char *upper)
{
	int ret;

	ret = mkdir_p(upper);
	if (ret) {
		fprintf(stderr, "Could not create overlay directory %s: %s\n",
				upper, strerror(-ret));
		return false;
	}

	return access(upper, W_OK) == 0;
}

static bool prepare_upper_file(const char *upper)
{
	char *dir;
	bool ok;

	if (upper == NULL)
		return false;

	if (access(upper, F_OK) == 0)
		return access(upper, W_OK) == 0;

	if (make_parent_dirs(upper))
		return false;

	dir = path_dirname(upper);
	if (dir == NULL)
		return false;

	ok = access(dir, W_OK) == 0;
	free(dir);

	return ok;
}

static int copy_fd_data(int src, int dst)
{
	char buf[4096];
	ssize_t n, w;
	size_t off;

	while ((n = read(src, buf, sizeof(buf))) > 0) {
		off = 0;
		while (off < (size_t) n) {
			w = write(dst, &buf[off], n - off);
			if (w < 0) {
				if (errno == EINTR)
					continue;

				return -errno;
			}
			if (w == 0)
				return -EIO;

			off += w;
		}
	}

	if (n < 0)
		return -errno;

	return 0;
}

/* Copy a regular file from lower_fd/name into upper_fd/name. */
static int copy_up_at(int lower_fd, int upper_fd, const char *name)
{
	int src, dst, ret;

	src = openat(lower_fd, name, O_RDONLY);
	if (src < 0)
		return -errno;

	dst = openat(upper_fd, name, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (dst < 0) {
		ret = -errno;
		close(src);
		return ret;
	}

	ret = copy_fd_data(src, dst);
	close(dst);
	close(src);
	if (ret)
		unlinkat(upper_fd, name, 0);

	return ret;
}

/* Copy a regular file from the lower path into the upper path. */
static int copy_up_path(const char *lower, const char *upper)
{
	int src, dst, ret;

	src = open(lower, O_RDONLY);
	if (src < 0)
		return -errno;

	dst = open(upper, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (dst < 0) {
		ret = -errno;
		close(src);
		return ret;
	}

	ret = copy_fd_data(src, dst);
	close(dst);
	close(src);
	if (ret)
		unlink(upper);

	return ret;
}

static void mapped_close(void *fd_data)
{
	struct mapped_ctx *ctx = fd_data;

	if (ctx == NULL)
		return;

	if (ctx->upper_dir != NULL)
		closedir(ctx->upper_dir);
	else if (ctx->upper_fd >= 0)
		close(ctx->upper_fd);

	if (ctx->dir != NULL)
		closedir(ctx->dir);
	else if (ctx->fd >= 0)
		close(ctx->fd);

	free(ctx);
}

static int mapped_from_dirent(const void *dirent_data, bool dir, void **fd_data)
{
	struct mapped_ctx *ctx;
	const char *name = dirent_data;
	int flags = O_RDONLY;
	int ret;

	ctx = mapped_ctx_alloc();
	if (ctx == NULL)
		return -ENOMEM;

	if (dir)
		flags |= O_DIRECTORY;

	ctx->fd = open(name, flags);
	if (ctx->fd == -1) {
		ret = -errno;
		goto err;
	}

	ctx->writable = false;

	*fd_data = ctx;

	return 0;

err:
	mapped_close(ctx);
	return ret;
}

static int mapped_openat(struct hexagonfs_fd *dir,
			 const char *segment,
			 bool expect_dir,
			 struct hexagonfs_fd **out)
{
	struct mapped_ctx *dir_ctx = dir->data;
	struct hexagonfs_fd *fd;
	struct mapped_ctx *ctx;
	int flags = O_RDONLY;
	int ret;

	ctx = mapped_ctx_alloc();
	if (ctx == NULL)
		return -ENOMEM;

	fd = calloc(1, sizeof(struct hexagonfs_fd));
	if (fd == NULL) {
		ret = -ENOMEM;
		goto err;
	}

	if (expect_dir)
		flags |= O_DIRECTORY;

	ctx->fd = openat(dir_ctx->fd, segment, flags);
	if (ctx->fd == -1) {
		ret = -errno;
		goto err_free_fd;
	}

	ctx->writable = false;

	fd->is_assigned = false;
	fd->up = dir;
	fd->ops = &hexagonfs_mapped_ops;
	fd->data = ctx;

	*out = fd;

	return 0;

err_free_fd:
	free(fd);
err:
	mapped_close(ctx);
	return ret;
}

static ssize_t mapped_read(struct hexagonfs_fd *fd, size_t size, void *out)
{
	struct mapped_ctx *ctx = fd->data;
	ssize_t ret;

	if (ctx->fd < 0)
		return 0;

	ret = read(ctx->fd, out, size);
	if (ret < 0)
		return -errno;

	return ret;
}

static int mapped_readdir(struct hexagonfs_fd *fd, size_t size, char *out)
{
	struct mapped_ctx *ctx = fd->data;
	struct dirent *ent;

	if (ctx->upper_fd >= 0 && ctx->upper_dir == NULL) {
		DIR *d = fdopendir(ctx->upper_fd);

		if (d == NULL)
			return -errno;

		ctx->upper_dir = d;
		ctx->upper_fd = dirfd(d);
		if (ctx->upper_fd == -1)
			return -errno;
	}

	/* Entries in the upper tree shadow and are listed before the lower ones. */
	if (ctx->upper_dir != NULL && !ctx->upper_done) {
		errno = 0;
		ent = readdir(ctx->upper_dir);
		if (ent != NULL) {
			strncpy(out, ent->d_name, size);
			out[size - 1] = '\0';
			return 0;
		}

		ctx->upper_done = true;
	}

	if (ctx->fd >= 0 && ctx->dir == NULL) {
		DIR *d = fdopendir(ctx->fd);

		if (d == NULL)
			return -errno;

		ctx->dir = d;
		ctx->fd = dirfd(d);
		if (ctx->fd == -1)
			return -errno;
	}

	if (ctx->dir != NULL) {
		errno = 0;
		while ((ent = readdir(ctx->dir)) != NULL) {
			if (ctx->upper_dir != NULL) {
				struct stat st;

				if (fstatat(dirfd(ctx->upper_dir), ent->d_name,
					    &st, AT_SYMLINK_NOFOLLOW) == 0)
					continue;
			}

			strncpy(out, ent->d_name, size);
			out[size - 1] = '\0';
			return 0;
		}

		if (errno != 0)
			return -errno;
	}

	out[0] = '\0';

	return 0;
}

static int mapped_seek(struct hexagonfs_fd *fd, off_t off, int whence)
{
	struct mapped_ctx *ctx = fd->data;
	int ret;

	if (ctx->fd < 0)
		return 0;

	ret = lseek(ctx->fd, off, whence);
	if (ret == -1)
		return -errno;

	return 0;
}

static ssize_t mapped_write(struct hexagonfs_fd *fd, size_t size,
			    const void *ptr)
{
	struct mapped_ctx *ctx = fd->data;
	const char *buf = ptr;
	size_t written = 0;
	ssize_t ret;

	if (ctx->fd < 0)
		return -EBADF;

	while (written < size) {
		ret = write(ctx->fd, &buf[written], size - written);
		if (ret < 0) {
			if (errno == EINTR)
				continue;

			return written != 0 ? (ssize_t) written : -errno;
		}

		if (ret == 0)
			break;

		written += ret;
	}

	return written;
}

static int mapped_fsync(struct hexagonfs_fd *fd)
{
	struct mapped_ctx *ctx = fd->data;

	if (ctx->fd < 0)
		return 0;

	if (fsync(ctx->fd) < 0)
		return -errno;

	return 0;
}

static int mapped_stat(struct hexagonfs_fd *fd, struct stat *stats)
{
	struct mapped_ctx *ctx = fd->data;
	struct stat phys;
	int base, ret;

	base = ctx->fd >= 0 ? ctx->fd : ctx->upper_fd;
	if (base < 0) {
		/* or_empty file that has not been written yet. */
		memset(stats, 0, sizeof(*stats));
		stats->st_mode = S_IFREG | S_IRUSR | S_IRGRP | S_IROTH;
		if (ctx->writable)
			stats->st_mode |= S_IWUSR;
		return 0;
	}

	ret = fstat(base, &phys);
	if (ret)
		return -errno;

	stats->st_size = phys.st_size;

	stats->st_dev = 0;
	stats->st_rdev = 0;

	stats->st_ino = 0;
	stats->st_nlink = 0;

	if (phys.st_mode & S_IFDIR) {
		stats->st_mode = S_IFDIR
			       | S_IRUSR | S_IXUSR
			       | S_IRGRP | S_IXGRP
			       | S_IROTH | S_IXOTH;
	} else {
		stats->st_mode = S_IFREG | S_IRUSR | S_IRGRP | S_IROTH;
		/*
		 * The write bit reflects whether writes will be accepted: only
		 * overlay-backed nodes report S_IWUSR, and only while their
		 * upper tree is actually usable.  Plain mapped nodes never do.
		 */
		if (ctx->writable)
			stats->st_mode |= S_IWUSR;
	}

	stats->st_atim.tv_sec = phys.st_atim.tv_sec;
	stats->st_atim.tv_nsec = phys.st_atim.tv_nsec;
	stats->st_ctim.tv_sec = phys.st_ctim.tv_sec;
	stats->st_ctim.tv_nsec = phys.st_ctim.tv_nsec;
	stats->st_mtim.tv_sec = phys.st_mtim.tv_sec;
	stats->st_mtim.tv_nsec = phys.st_mtim.tv_nsec;

	return 0;
}

static void mapped_or_empty_close(void *fd_data)
{
	if (fd_data)
		mapped_close(fd_data);
}

static int mapped_or_empty_from_dirent(const void *dirent_data, bool dir, void **fd_data)
{
	int ret;

	ret = mapped_from_dirent(dirent_data, dir, fd_data);
	if (ret)
		*fd_data = NULL;

	return 0;
}

static int mapped_or_empty_openat(struct hexagonfs_fd *dir,
				  const char *segment,
				  bool expect_dir,
				  struct hexagonfs_fd **out)
{
	if (dir->data)
		return mapped_openat(dir, segment, expect_dir, out);
	else
		return -ENOENT;
}

static ssize_t mapped_or_empty_read(struct hexagonfs_fd *fd,
				    size_t size, void *out)
{
	if (fd->data)
		return mapped_read(fd, size, out);

	return 0;
}

static int mapped_or_empty_readdir(struct hexagonfs_fd *fd,
				   size_t size, char *out)
{
	if (fd->data) {
		return mapped_readdir(fd, size, out);
	} else {
		out[0] = '\0';
		return 0;
	}
}

static int mapped_or_empty_seek(struct hexagonfs_fd *fd, off_t off, int whence)
{
	if (fd->data)
		return mapped_seek(fd, off, whence);
	else
		return 0;
}

static ssize_t mapped_or_empty_write(struct hexagonfs_fd *fd,
				     size_t size, const void *ptr)
{
	if (fd->data == NULL)
		return -EROFS;

	return mapped_write(fd, size, ptr);
}

static int mapped_or_empty_fsync(struct hexagonfs_fd *fd)
{
	if (fd->data == NULL)
		return 0;

	return mapped_fsync(fd);
}

static int mapped_or_empty_stat(struct hexagonfs_fd *fd, struct stat *stats)
{
	if (fd->data) {
		return mapped_stat(fd, stats);
	} else {
		stats->st_size = 0;
		stats->st_dev = 0;
		stats->st_rdev = 0;
		stats->st_ino = 0;
		stats->st_nlink = 0;

		stats->st_mode = S_IFDIR
			       | S_IRUSR | S_IXUSR
			       | S_IRGRP | S_IXGRP
			       | S_IROTH | S_IXOTH;

		stats->st_atim.tv_sec = 0;
		stats->st_atim.tv_nsec = 0;
		stats->st_ctim.tv_sec = 0;
		stats->st_ctim.tv_nsec = 0;
		stats->st_mtim.tv_sec = 0;
		stats->st_mtim.tv_nsec = 0;

		return 0;
	}
}

/*
 * This is the sysfs variant of the stat function.
 *
 * The remote processor expects a non-zero size if the file is not empty, even
 * if a size cannot be determined without reading. The size is 256 on
 * downstream kernels, so set it to that.
 *
 * Otherwise, the existing stat() function can be used.
 */
static int mapped_sysfs_stat(struct hexagonfs_fd *fd, struct stat *stats)
{
	int ret;

	ret = mapped_stat(fd, stats);
	if (ret)
		return ret;

	if (!(stats->st_mode & S_IFDIR))
		stats->st_size = 256;

	return 0;
}

/*
 * The overlay-backed mapped type.
 *
 * A node of this type is a normal mapped file or directory that also has a
 * matching path in the writable overlay directory.  The overlay lives only
 * inside this backend: reads prefer the overlay copy and fall back to the
 * read-only tree, while writes copy the file up (or create it) in the upper
 * tree.  Directory carries both dirfds so the rest of hexagonfs never sees
 * an overlay path.
 */
static int mapped_overlay_open_dir_path(struct mapped_ctx *ctx,
					const struct hexagonfs_mapped_path *path)
{
	int lower_fd = -1, upper_fd = -1;

	errno = 0;
	if (path->lower != NULL)
		lower_fd = open(path->lower, O_RDONLY | O_DIRECTORY);

	if (path->upper != NULL && prepare_upper_dir(path->upper))
		upper_fd = open(path->upper, O_RDONLY | O_DIRECTORY);

	if (lower_fd < 0 && upper_fd < 0)
		return errno != 0 ? -errno : -ENOENT;

	ctx->fd = lower_fd;
	ctx->upper_fd = upper_fd;
	ctx->writable = upper_fd >= 0;

	return 0;
}

static int mapped_overlay_from_dirent(const void *dirent_data, bool dir,
				      void **fd_data)
{
	const struct hexagonfs_mapped_path *path = dirent_data;
	struct mapped_ctx *ctx;
	struct stat st, upper_st;
	bool lower_is_dir = false, upper_is_dir = false;
	int lower_fd = -1;
	int ret;

	ctx = mapped_ctx_alloc();
	if (ctx == NULL)
		return -ENOMEM;

	ctx->overlay = true;

	if (dir) {
		ret = mapped_overlay_open_dir_path(ctx, path);
		if (ret) {
			mapped_close(ctx);
			return ret;
		}

		*fd_data = ctx;
		return 0;
	}

	/*
	 * Callers do not pass a trailing slash for paths that are used as
	 * directories (opendir, relative writes), so decide from the actual
	 * object instead of the request.  Both trees are kept when the path
	 * names a directory, otherwise the upper regular file wins.
	 */
	errno = 0;
	if (path->lower != NULL) {
		lower_fd = open(path->lower, O_RDONLY);
		if (lower_fd >= 0 && fstat(lower_fd, &st) == 0
		 && S_ISDIR(st.st_mode))
			lower_is_dir = true;
	}

	if (path->upper != NULL && stat(path->upper, &upper_st) == 0
	 && S_ISDIR(upper_st.st_mode))
		upper_is_dir = true;

	if (lower_is_dir || upper_is_dir) {
		if (path->upper != NULL && prepare_upper_dir(path->upper)) {
			ctx->upper_fd = open(path->upper,
					     O_RDONLY | O_DIRECTORY);
		}

		if (lower_is_dir) {
			ctx->fd = lower_fd;
			lower_fd = -1;
		} else if (lower_fd >= 0) {
			close(lower_fd);
			lower_fd = -1;
		}

		if (ctx->fd < 0 && ctx->upper_fd < 0) {
			ret = errno != 0 ? -errno : -ENOENT;
			mapped_close(ctx);
			return ret;
		}

		ctx->writable = ctx->upper_fd >= 0;
		*fd_data = ctx;
		return 0;
	}

	/* Regular file: prefer the copy in the upper tree. */
	if (path->upper != NULL) {
		ctx->writable = prepare_upper_file(path->upper);
		if (access(path->upper, F_OK) == 0)
			ctx->fd = open(path->upper, O_RDONLY);
	}

	if (ctx->fd < 0 && lower_fd >= 0) {
		ctx->fd = lower_fd;
		lower_fd = -1;
	} else if (lower_fd >= 0) {
		close(lower_fd);
	}

	if (ctx->fd < 0 && !path->or_empty) {
		ret = errno != 0 ? -errno : -ENOENT;
		mapped_close(ctx);
		return ret;
	}

	if (ctx->fd < 0)
		ctx->empty = true;

	*fd_data = ctx;
	return 0;
}

static int mapped_overlay_openat(struct hexagonfs_fd *dir,
				 const char *segment,
				 bool expect_dir,
				 struct hexagonfs_fd **out)
{
	struct mapped_ctx *dir_ctx = dir->data;
	struct hexagonfs_fd *fd;
	struct mapped_ctx *ctx;
	struct stat st;
	int ret;

	ctx = mapped_ctx_alloc();
	if (ctx == NULL)
		return -ENOMEM;

	ctx->overlay = true;

	if (expect_dir) {
		/*
		 * Mirror directories in the upper tree while descending so
		 * writes below them can create entries without a separate
		 * mkdir pass.  This only happens for directories that already
		 * exist in the read-only tree.
		 */
		if (dir_ctx->upper_fd >= 0
		    && fstatat(dir_ctx->upper_fd, segment, &st, 0) < 0
		    && errno == ENOENT
		    && dir_ctx->fd >= 0
		    && fstatat(dir_ctx->fd, segment, &st, 0) == 0
		    && S_ISDIR(st.st_mode))
			mkdirat(dir_ctx->upper_fd, segment, 0755);

		if (dir_ctx->fd >= 0)
			ctx->fd = openat(dir_ctx->fd, segment,
					 O_RDONLY | O_DIRECTORY);
		if (dir_ctx->upper_fd >= 0)
			ctx->upper_fd = openat(dir_ctx->upper_fd, segment,
					       O_RDONLY | O_DIRECTORY);

		if (ctx->fd < 0 && ctx->upper_fd < 0) {
			ret = -errno;
			goto err;
		}

		ctx->writable = ctx->upper_fd >= 0;
	} else {
		int upper, lower;

		upper = -1;
		lower = -1;
		if (dir_ctx->upper_fd >= 0)
			upper = openat(dir_ctx->upper_fd, segment, O_RDONLY);
		if (dir_ctx->fd >= 0)
			lower = openat(dir_ctx->fd, segment, O_RDONLY);

		if (upper < 0 && lower < 0) {
			ret = -errno;
			goto err;
		}

		/*
		 * The caller did not say whether this is a directory (paths
		 * without a trailing slash do not).  If it is one, keep both
		 * fds so directory listing merges the two trees.
		 */
		if (fstat(upper >= 0 ? upper : lower, &st) == 0
		    && S_ISDIR(st.st_mode)) {
			if (upper < 0 && dir_ctx->upper_fd >= 0) {
				mkdirat(dir_ctx->upper_fd, segment, 0755);
				upper = openat(dir_ctx->upper_fd, segment,
					       O_RDONLY | O_DIRECTORY);
			}

			ctx->fd = lower;
			ctx->upper_fd = upper;
			ctx->writable = upper >= 0;
		} else {
			if (upper >= 0) {
				ctx->fd = upper;
				if (lower >= 0)
					close(lower);
			} else {
				ctx->fd = lower;
			}
			ctx->writable = dir_ctx->upper_fd >= 0;
		}
	}

	fd = calloc(1, sizeof(struct hexagonfs_fd));
	if (fd == NULL) {
		ret = -ENOMEM;
		goto err;
	}

	fd->is_assigned = false;
	fd->up = dir;
	fd->ops = &hexagonfs_mapped_overlay_ops;
	fd->data = ctx;

	*out = fd;

	return 0;

err:
	mapped_close(ctx);
	return ret;
}

static int mapped_overlay_new_fd(struct hexagonfs_fd *dir, int fd_num,
				 struct hexagonfs_fd **out)
{
	struct mapped_ctx *ctx;
	struct hexagonfs_fd *fd;

	ctx = mapped_ctx_alloc();
	if (ctx == NULL) {
		close(fd_num);
		return -ENOMEM;
	}
	ctx->fd = fd_num;
	ctx->overlay = true;
	ctx->writable = true;

	fd = calloc(1, sizeof(struct hexagonfs_fd));
	if (fd == NULL) {
		mapped_close(ctx);
		return -ENOMEM;
	}

	fd->is_assigned = false;
	fd->up = dir;
	fd->ops = &hexagonfs_mapped_overlay_ops;
	fd->data = ctx;

	*out = fd;

	return 0;
}

static int mapped_overlay_openat_write(struct hexagonfs_fd *dir,
				       const char *name, int flags,
				       struct hexagonfs_fd **out)
{
	struct mapped_ctx *dir_ctx = dir->data;
	struct stat st;
	int ret, fd_num;

	if (dir_ctx->upper_fd < 0)
		return -EROFS;

	ret = fstatat(dir_ctx->upper_fd, name, &st, AT_SYMLINK_NOFOLLOW);
	if (ret < 0) {
		if (errno != ENOENT)
			return -errno;

		if (dir_ctx->fd >= 0
		    && fstatat(dir_ctx->fd, name, &st, 0) == 0) {
			if (S_ISDIR(st.st_mode))
				return -EISDIR;

			if (S_ISREG(st.st_mode)) {
				ret = copy_up_at(dir_ctx->fd, dir_ctx->upper_fd,
						 name);
				if (ret)
					return ret;
			}
		}
	}

	/*
	 * 'w' deliberately does not pass O_TRUNC: this firmware reopens the
	 * same file for writing several times while building its registry, so
	 * truncating here loses everything written before (measured on
	 * TB322FC: the registry shrank and the accelerometer and proximity
	 * sensors disappeared from the sensor list).
	 */
	fd_num = openat(dir_ctx->upper_fd, name,
			O_RDWR | O_CREAT | (flags & O_APPEND), 0644);
	if (fd_num < 0)
		return -errno;

	return mapped_overlay_new_fd(dir, fd_num, out);
}

static int mapped_overlay_mkdir(struct hexagonfs_fd *dir, const char *name)
{
	struct mapped_ctx *dir_ctx = dir->data;

	if (dir_ctx->upper_fd < 0)
		return -EROFS;

	if (mkdirat(dir_ctx->upper_fd, name, 0755) < 0)
		return -errno;

	return 0;
}

static int mapped_overlay_unlink(struct hexagonfs_fd *dir, const char *name)
{
	struct mapped_ctx *dir_ctx = dir->data;
	struct stat st;

	if (dir_ctx->upper_fd < 0)
		return -EROFS;

	if (fstatat(dir_ctx->upper_fd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		int flags = S_ISDIR(st.st_mode) ? AT_REMOVEDIR : 0;

		if (unlinkat(dir_ctx->upper_fd, name, flags) < 0)
			return -errno;

		return 0;
	}

	if (dir_ctx->fd >= 0
	    && fstatat(dir_ctx->fd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		fprintf(stderr, "Refusing to remove %s: it only exists in the read-only tree\n",
				name);
		return -EPERM;
	}

	return -ENOENT;
}

static int mapped_overlay_rename(struct hexagonfs_fd *old_dir,
				 const char *old_name,
				 struct hexagonfs_fd *new_dir,
				 const char *new_name)
{
	struct mapped_ctx *old_ctx = old_dir->data;
	struct mapped_ctx *new_ctx = new_dir->data;
	struct stat st;

	if (old_ctx->upper_fd < 0 || new_ctx->upper_fd < 0)
		return -EROFS;

	if (fstatat(old_ctx->upper_fd, old_name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
		if (old_ctx->fd >= 0
		    && fstatat(old_ctx->fd, old_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
			fprintf(stderr, "Refusing to rename %s: it only exists in the read-only tree\n",
					old_name);
			return -EPERM;
		}

		return -errno;
	}

	if (renameat(old_ctx->upper_fd, old_name,
		     new_ctx->upper_fd, new_name) < 0)
		return -errno;

	return 0;
}

/*
 * File-level write open for entries owned by a static directory (virt_dir).
 * Returns the new mapped context; the caller wraps it in a hexagonfs_fd.
 */
static int mapped_overlay_open_write(const void *dirent_data, int flags,
				     void **fd_data)
{
	const struct hexagonfs_mapped_path *path = dirent_data;
	struct mapped_ctx *ctx;
	int fd_num, ret;

	if (path->upper == NULL)
		return -EROFS;

	ret = make_parent_dirs(path->upper);
	if (ret)
		return ret;

	if (access(path->upper, F_OK) != 0) {
		if (path->lower != NULL && access(path->lower, F_OK) == 0) {
			ret = copy_up_path(path->lower, path->upper);
			if (ret)
				return ret;
		}
	}

	fd_num = open(path->upper, O_RDWR | O_CREAT | (flags & O_APPEND), 0644);
	if (fd_num < 0)
		return -errno;

	ctx = mapped_ctx_alloc();
	if (ctx == NULL) {
		close(fd_num);
		return -ENOMEM;
	}

	ctx->fd = fd_num;
	ctx->overlay = true;
	ctx->writable = true;
	*fd_data = ctx;

	return 0;
}

struct hexagonfs_file_ops hexagonfs_mapped_ops = {
	.close = mapped_close,
	.from_dirent = mapped_from_dirent,
	.openat = mapped_openat,
	.read = mapped_read,
	.readdir = mapped_readdir,
	.write = mapped_write,
	.seek = mapped_seek,
	.stat = mapped_stat,
	.fsync = mapped_fsync,
};

struct hexagonfs_file_ops hexagonfs_mapped_overlay_ops = {
	.close = mapped_close,
	.from_dirent = mapped_overlay_from_dirent,
	.openat = mapped_overlay_openat,
	.readdir = mapped_readdir,
	.read = mapped_read,
	.write = mapped_write,
	.seek = mapped_seek,
	.stat = mapped_stat,
	.fsync = mapped_fsync,
	.openat_write = mapped_overlay_openat_write,
	.mkdir = mapped_overlay_mkdir,
	.unlink = mapped_overlay_unlink,
	.rename = mapped_overlay_rename,
	.open_write = mapped_overlay_open_write,
};

struct hexagonfs_file_ops hexagonfs_mapped_or_empty_ops = {
	.close = mapped_or_empty_close,
	.from_dirent = mapped_or_empty_from_dirent,
	.openat = mapped_or_empty_openat,
	.read = mapped_or_empty_read,
	.readdir = mapped_or_empty_readdir,
	.write = mapped_or_empty_write,
	.seek = mapped_or_empty_seek,
	.stat = mapped_or_empty_stat,
	.fsync = mapped_or_empty_fsync,
};

struct hexagonfs_file_ops hexagonfs_mapped_sysfs_ops = {
	.close = mapped_close,
	.from_dirent = mapped_from_dirent,
	.openat = mapped_openat,
	.read = mapped_read,
	.readdir = mapped_readdir,
	.write = mapped_write,
	.seek = mapped_seek,
	.stat = mapped_sysfs_stat,
	.fsync = mapped_fsync,
};
