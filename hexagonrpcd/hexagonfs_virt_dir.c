/*
 * HexagonFS virtual directory operations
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

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hexagonfs.h"

/*
 * This function searches for the relevant path segment in the path directory.
 * It is not optimized because it is dealing with small directories.
 */
static const struct hexagonfs_dirent *walk_dir(struct hexagonfs_dirent *const *dir,
					 const char *segment)
{
	struct hexagonfs_dirent *const *curr = dir;

	while (curr != NULL && *curr != NULL) {
		if (!strcmp(segment, (*curr)->name))
			break;

		curr++;
	}

	return curr != NULL ? *curr : NULL;
}

static int open_declared_entry(struct hexagonfs_fd *dir,
			       const struct hexagonfs_dirent *ent,
			       bool expect_dir,
			       struct hexagonfs_fd **out)
{
	struct hexagonfs_fd *fd;
	int ret;

	fd = malloc(sizeof(struct hexagonfs_fd));
	if (fd == NULL)
		return -ENOMEM;

	fd->is_assigned = false;
	fd->up = dir;
	fd->ops = ent->ops;

	ret = ent->ops->from_dirent(ent->u.ptr, expect_dir, &fd->data);
	if (ret) {
		free(fd);
		return ret;
	}

	*out = fd;

	return 0;
}

static int virt_dir_from_dirent(const void *dirent_data, bool dir, void **fd_data)
{
	const struct hexagonfs_dirent *const **wrapper;

	wrapper = malloc(sizeof(*wrapper));
	if (wrapper == NULL)
		return -ENOMEM;

	*wrapper = dirent_data;
	*fd_data = wrapper;

	return 0;
}

static int virt_dir_openat(struct hexagonfs_fd *dir,
			   const char *segment,
			   bool expect_dir,
			   struct hexagonfs_fd **out)
{
	struct hexagonfs_dirent *const **dirlist = dir->data;
	const struct hexagonfs_dirent *ent;

	ent = walk_dir(*dirlist, segment);
	if (ent == NULL)
		return -ENOENT;

	return open_declared_entry(dir, ent, expect_dir, out);
}

/*
 * Forward a write open to the named entry.  The entry itself decides whether
 * it has a writable overlay; an entry without one reports -EROFS so all the
 * open-for-write methods agree on "writes are not available here".
 */
static int virt_dir_openat_write(struct hexagonfs_fd *dir,
				 const char *segment,
				 int flags,
				 struct hexagonfs_fd **out)
{
	struct hexagonfs_dirent *const **dirlist = dir->data;
	const struct hexagonfs_dirent *ent;
	struct hexagonfs_fd *fd;
	void *fd_data;
	int ret;

	ent = walk_dir(*dirlist, segment);
	if (ent == NULL)
		return -ENOENT;

	if (ent->ops->open_write == NULL)
		return -EROFS;

	fd = malloc(sizeof(struct hexagonfs_fd));
	if (fd == NULL)
		return -ENOMEM;

	ret = ent->ops->open_write(ent->u.ptr, flags, &fd_data);
	if (ret) {
		free(fd);
		return ret;
	}

	fd->is_assigned = false;
	fd->up = dir;
	fd->ops = ent->ops;
	fd->data = fd_data;

	*out = fd;

	return 0;
}

static void virt_dir_close(void *fd_data)
{
	free(fd_data);
}

static int virt_dir_stat(struct hexagonfs_fd *fd, struct stat *stats)
{
	stats->st_size = 0;

	stats->st_dev = 0;
	stats->st_rdev = 0;

	stats->st_ino = 0;
	stats->st_nlink = 0;

	stats->st_mode = S_IRUSR | S_IXUSR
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

struct hexagonfs_file_ops hexagonfs_virt_dir_ops = {
	.close = virt_dir_close,
	.from_dirent = virt_dir_from_dirent,
	.openat = virt_dir_openat,
	.openat_write = virt_dir_openat_write,
	.stat = virt_dir_stat,
};

/*
 * A virtual directory whose declared entries keep their exact virt_dir
 * behaviour, while undeclared names are resolved in a mapped overlay
 * directory.  The overlay directory is kept as a normal mapped_overlay fd so
 * the read/write, copy-up and merged-readdir logic stays in one place.
 */
struct virt_overlay_dir_ctx {
	const struct hexagonfs_virt_overlay_dir *vdir;
	struct hexagonfs_fd overlay;
	bool has_overlay;
	size_t next_entry;
	bool overlay_done;
};

static struct hexagonfs_fd *overlay_dir_fd(struct hexagonfs_fd *dir)
{
	if (dir->ops == &hexagonfs_mapped_overlay_ops)
		return dir;

	if (dir->ops == &hexagonfs_virt_overlay_dir_ops) {
		struct virt_overlay_dir_ctx *ctx = dir->data;

		if (ctx->has_overlay)
			return &ctx->overlay;
	}

	return NULL;
}

static int virt_overlay_dir_from_dirent(const void *dirent_data, bool dir,
					void **fd_data)
{
	const struct hexagonfs_virt_overlay_dir *vdir = dirent_data;
	struct virt_overlay_dir_ctx *ctx;
	int ret;

	ctx = calloc(1, sizeof(*ctx));
	if (ctx == NULL)
		return -ENOMEM;

	ctx->vdir = vdir;

	if (vdir->path != NULL) {
		ctx->overlay.ops = &hexagonfs_mapped_overlay_ops;
		ret = hexagonfs_mapped_overlay_ops.from_dirent(vdir->path, true,
							      &ctx->overlay.data);
		if (ret == 0) {
			ctx->has_overlay = true;
		} else if (ret != -ENOENT) {
			free(ctx);
			return ret;
		}
	}

	*fd_data = ctx;

	return 0;
}

static void virt_overlay_dir_close(void *fd_data)
{
	struct virt_overlay_dir_ctx *ctx = fd_data;

	if (ctx == NULL)
		return;

	if (ctx->has_overlay)
		hexagonfs_mapped_overlay_ops.close(ctx->overlay.data);

	free(ctx);
}

static int virt_overlay_dir_openat(struct hexagonfs_fd *dir,
				   const char *segment,
				   bool expect_dir,
				   struct hexagonfs_fd **out)
{
	struct virt_overlay_dir_ctx *ctx = dir->data;
	const struct hexagonfs_dirent *ent;
	int ret;

	ent = walk_dir(ctx->vdir->entries, segment);
	if (ent != NULL)
		return open_declared_entry(dir, ent, expect_dir, out);

	if (!ctx->has_overlay)
		return -ENOENT;

	ret = ctx->overlay.ops->openat(&ctx->overlay, segment, expect_dir,
				       out);
	if (ret)
		return ret;

	(*out)->up = dir;

	return 0;
}

static int virt_overlay_dir_openat_write(struct hexagonfs_fd *dir,
					 const char *segment,
					 int flags,
					 struct hexagonfs_fd **out)
{
	struct virt_overlay_dir_ctx *ctx = dir->data;
	const struct hexagonfs_dirent *ent;
	struct hexagonfs_fd *fd;
	void *fd_data;
	int ret;

	ent = walk_dir(ctx->vdir->entries, segment);
	if (ent != NULL) {
		if (ent->ops->open_write == NULL)
			return -EROFS;

		fd = calloc(1, sizeof(struct hexagonfs_fd));
		if (fd == NULL)
			return -ENOMEM;

		ret = ent->ops->open_write(ent->u.ptr, flags, &fd_data);
		if (ret) {
			free(fd);
			return ret;
		}

		fd->is_assigned = false;
		fd->up = dir;
		fd->ops = ent->ops;
		fd->data = fd_data;
		*out = fd;

		return 0;
	}

	if (!ctx->has_overlay)
		return -EROFS;

	ret = ctx->overlay.ops->openat_write(&ctx->overlay, segment, flags,
					     out);
	if (ret)
		return ret;

	(*out)->up = dir;

	return 0;
}

static int virt_overlay_dir_mkdir(struct hexagonfs_fd *dir, const char *name)
{
	struct virt_overlay_dir_ctx *ctx = dir->data;

	if (walk_dir(ctx->vdir->entries, name) != NULL)
		return -EEXIST;

	if (!ctx->has_overlay)
		return -EROFS;

	return ctx->overlay.ops->mkdir(&ctx->overlay, name);
}

static int virt_overlay_dir_remove_declared(struct hexagonfs_fd *dir,
					    const struct hexagonfs_dirent *ent,
					    const char *name)
{
	struct virt_overlay_dir_ctx *ctx = dir->data;
	const struct hexagonfs_mapped_path *path;
	struct stat st;
	int ret;

	if (ent->ops != &hexagonfs_mapped_overlay_ops
	 || ent->u.mapped == NULL
	 || ent->u.mapped->upper == NULL) {
		fprintf(stderr, "Refusing to remove %s: read-only tree\n", name);
		return -EPERM;
	}

	path = ent->u.mapped;
	if (lstat(path->upper, &st) == 0) {
		if (!S_ISREG(st.st_mode)) {
			fprintf(stderr, "Refusing to remove %s: declared entry is not a regular file\n",
					name);
			return -EPERM;
		}

		if (unlink(path->upper) < 0)
			return -errno;

		return 0;
	}

	if (errno != ENOENT)
		return -errno;

	if (path->lower != NULL && lstat(path->lower, &st) == 0) {
		fprintf(stderr, "Refusing to remove %s: it only exists in the read-only tree\n",
				name);
		return -EPERM;
	}

	if (!ctx->has_overlay) {
		fprintf(stderr, "Refusing to remove %s: read-only tree\n", name);
		return -EPERM;
	}

	ret = ctx->overlay.ops->unlink(&ctx->overlay, name);
	if (ret == -EROFS) {
		fprintf(stderr, "Refusing to remove %s: read-only tree\n", name);
		return -EPERM;
	}

	return ret;
}

static int virt_overlay_dir_unlink(struct hexagonfs_fd *dir, const char *name)
{
	struct virt_overlay_dir_ctx *ctx = dir->data;
	const struct hexagonfs_dirent *ent;
	int ret;

	ent = walk_dir(ctx->vdir->entries, name);
	if (ent != NULL)
		return virt_overlay_dir_remove_declared(dir, ent, name);

	if (!ctx->has_overlay) {
		fprintf(stderr, "Refusing to remove %s: read-only tree\n", name);
		return -EPERM;
	}

	ret = ctx->overlay.ops->unlink(&ctx->overlay, name);
	if (ret == -EROFS) {
		fprintf(stderr, "Refusing to remove %s: read-only tree\n", name);
		return -EPERM;
	}

	return ret;
}

static int virt_overlay_dir_rename_declared(struct hexagonfs_fd *old_dir,
					    const struct hexagonfs_dirent *ent,
					    const char *old_name,
					    struct hexagonfs_fd *new_dir,
					    const char *new_name)
{
	const struct hexagonfs_mapped_path *path;
	struct hexagonfs_fd *old_ovl, *new_ovl;
	struct stat st;

	if (ent->ops != &hexagonfs_mapped_overlay_ops
	 || ent->u.mapped == NULL
	 || ent->u.mapped->upper == NULL) {
		fprintf(stderr, "Refusing to rename %s: read-only tree\n",
				old_name);
		return -EPERM;
	}

	path = ent->u.mapped;
	if (lstat(path->upper, &st) == 0) {
		if (!S_ISREG(st.st_mode)) {
			fprintf(stderr, "Refusing to rename %s: declared entry is not a regular file\n",
					old_name);
			return -EPERM;
		}
	} else {
		if (errno != ENOENT)
			return -errno;

		if (path->lower != NULL && lstat(path->lower, &st) == 0) {
			fprintf(stderr, "Refusing to rename %s: it only exists in the read-only tree\n",
					old_name);
		}

		return -EPERM;
	}

	old_ovl = overlay_dir_fd(old_dir);
	new_ovl = overlay_dir_fd(new_dir);
	if (old_ovl == NULL || new_ovl == NULL)
		return -EPERM;

	return old_ovl->ops->rename(old_ovl, old_name, new_ovl, new_name);
}

static int virt_overlay_dir_rename(struct hexagonfs_fd *old_dir,
				   const char *old_name,
				   struct hexagonfs_fd *new_dir,
				   const char *new_name)
{
	struct virt_overlay_dir_ctx *ctx = old_dir->data;
	const struct hexagonfs_dirent *ent;
	struct hexagonfs_fd *new_ovl;
	int ret;

	ent = walk_dir(ctx->vdir->entries, old_name);
	if (ent != NULL)
		return virt_overlay_dir_rename_declared(old_dir, ent,
							old_name, new_dir,
							new_name);

	new_ovl = overlay_dir_fd(new_dir);
	if (new_ovl == NULL) {
		fprintf(stderr, "Refusing to rename %s: read-only destination\n",
				old_name);
		return -EPERM;
	}

	if (!ctx->has_overlay) {
		fprintf(stderr, "Refusing to rename %s: read-only tree\n",
				old_name);
		return -EPERM;
	}

	ret = ctx->overlay.ops->rename(&ctx->overlay, old_name, new_ovl,
				       new_name);
	if (ret == -EROFS) {
		fprintf(stderr, "Refusing to rename %s: read-only tree\n",
				old_name);
		return -EPERM;
	}

	return ret;
}

static int virt_overlay_dir_readdir(struct hexagonfs_fd *fd, size_t size,
				    char *out)
{
	struct virt_overlay_dir_ctx *ctx = fd->data;
	struct hexagonfs_dirent *const *entries = ctx->vdir->entries;

	while (entries != NULL && entries[ctx->next_entry] != NULL) {
		const struct hexagonfs_dirent *ent = entries[ctx->next_entry++];

		strncpy(out, ent->name, size);
		out[size - 1] = '\0';
		return 0;
	}

	if (ctx->has_overlay && !ctx->overlay_done) {
		for (;;) {
			int ret = ctx->overlay.ops->readdir(&ctx->overlay, size,
							    out);

			if (ret)
				return ret;

			if (out[0] == '\0') {
				ctx->overlay_done = true;
				break;
			}

			/* Declared entries were already listed above. */
			if (walk_dir(ctx->vdir->entries, out) == NULL)
				return 0;
		}
	}

	out[0] = '\0';

	return 0;
}

static int virt_overlay_dir_stat(struct hexagonfs_fd *fd, struct stat *stats)
{
	return virt_dir_stat(fd, stats);
}

struct hexagonfs_file_ops hexagonfs_virt_overlay_dir_ops = {
	.close = virt_overlay_dir_close,
	.from_dirent = virt_overlay_dir_from_dirent,
	.openat = virt_overlay_dir_openat,
	.openat_write = virt_overlay_dir_openat_write,
	.readdir = virt_overlay_dir_readdir,
	.stat = virt_overlay_dir_stat,
	.mkdir = virt_overlay_dir_mkdir,
	.unlink = virt_overlay_dir_unlink,
	.rename = virt_overlay_dir_rename,
};
