/*
 * Virtual filesystem for Hexagon processors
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
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "hexagonfs.h"

static char *copy_segment_and_advance(const char *path,
				      bool *trailing_slash,
				      const char **next)
{
	const char *next_tmp;
	char *segment;
	size_t segment_len;

	next_tmp = strchr(path, '/');
	if (next_tmp == NULL) {
		next_tmp = &path[strlen(path)];
		*trailing_slash = false;
	} else {
		*trailing_slash = true;
	}

	segment_len = next_tmp - path;

	while (*next_tmp == '/')
		next_tmp++;

	segment = malloc(segment_len + 1);
	if (segment == NULL)
		return NULL;

	memcpy(segment, path, segment_len);
	segment[segment_len] = 0;

	*next = next_tmp;

	return segment;
}

static struct hexagonfs_fd *pop_dir(struct hexagonfs_fd *dir,
				    struct hexagonfs_fd *root)
{
	struct hexagonfs_fd *up;

	if (dir != root && dir->up != NULL) {
		up = dir->up;

		if (!dir->is_assigned) {
			dir->ops->close(dir->data);
			free(dir);
		}
	} else {
		up = dir;
	}

	return up;
}

static int allocate_file_number(struct hexagonfs_fd **fds,
				struct hexagonfs_fd *fd)
{
	size_t i;

	for (i = 0; i < HEXAGONFS_MAX_FD; i++) {
		if (fds[i] == NULL) {
			fd->is_assigned = true;
			fds[i] = fd;
			return i;
		}
	}

	return -EMFILE;
}

static void destroy_file_descriptor(struct hexagonfs_fd *fd)
{
	struct hexagonfs_fd *curr = fd;
	struct hexagonfs_fd *next;

	while (curr != NULL && !curr->is_assigned) {
		next = curr->up;
		curr->ops->close(curr->data);
		free(curr);

		curr = next;
	}
}

int hexagonfs_open_root(struct hexagonfs_fd **fds, struct hexagonfs_dirent *root)
{
	struct hexagonfs_fd *fd;
	int ret;

	fd = malloc(sizeof(struct hexagonfs_fd));
	if (fd == NULL)
		return -ENOMEM;

	fd->is_assigned = false;
	fd->up = NULL;
	fd->ops = root->ops;

	ret = root->ops->from_dirent(root->u.ptr, true, &fd->data);
	if (ret)
		goto err;

	ret = allocate_file_number(fds, fd);
	if (ret < 0)
		goto err;

	return ret;

err:
	destroy_file_descriptor(fd);
	return ret;
}

int hexagonfs_openat(struct hexagonfs_fd **fds, int rootfd, int dirfd, const char *name)
{
	struct hexagonfs_fd *fd;
	const char *curr = name;
	char *segment;
	bool expect_dir;
	int selected = dirfd;
	int ret = 0;

	if (*curr == '/') {
		selected = rootfd;

		while (*curr == '/')
			curr++;
	}

	fd = fds[selected];

	while (*curr != '\0' && !ret) {
		segment = copy_segment_and_advance(curr, &expect_dir, &curr);
		if (segment == NULL) {
			ret = -ENOMEM;
			goto err;
		}

		if (!strcmp(segment, ".")) {
			goto next;
		} else if (!strcmp(segment, "..")) {
			fd = pop_dir(fd, fds[rootfd]);
		} else {
			ret = fd->ops->openat(fd, segment, expect_dir, &fd);
		}

	next:
		free(segment);
	}

	if (ret)
		goto err;

	ret = allocate_file_number(fds, fd);
	if (ret)
		goto err;

	return ret;

err:
	destroy_file_descriptor(fd);

	return ret;
}

/*
 * Write paths resolve the same tree as reads, but they must never leave the
 * served tree.  Tree traversal with pop_dir() already cannot escape the
 * root; rejecting ".." outright keeps the write helpers simple and makes a
 * rejected write path fail the same way it always has (-EINVAL).
 */
static bool has_dotdot_segment(const char *path)
{
	size_t len;

	while (*path != '\0') {
		len = strcspn(path, "/");
		if (len == 2 && path[0] == '.' && path[1] == '.')
			return true;

		path += len;
		while (*path == '/')
			path++;
	}

	return false;
}

/*
 * Walk from rootfd/dirfd to the parent directory of name and return the
 * final segment.  Intermediate directories are opened through the normal
 * read path; the caller owns the returned unassigned fd chain and has to
 * destroy_file_descriptor() it (or hand it to a newly allocated fd).
 */
static int resolve_parent(struct hexagonfs_fd **fds, int rootfd, int dirfd,
			  const char *name, bool create_dirs,
			  struct hexagonfs_fd **parent, char **segment)
{
	struct hexagonfs_fd *fd;
	const char *curr = name;
	char **parts;
	char *buf, *save = NULL, *tok;
	size_t n_parts = 0, i;
	int ret = 0;

	if (name == NULL || name[0] == '\0')
		return -EINVAL;

	if (has_dotdot_segment(name))
		return -EINVAL;

	buf = strdup(name);
	if (buf == NULL)
		return -ENOMEM;

	parts = calloc(strlen(name) + 1, sizeof(char *));
	if (parts == NULL) {
		free(buf);
		return -ENOMEM;
	}

	for (tok = strtok_r(buf, "/", &save); tok != NULL;
	     tok = strtok_r(NULL, "/", &save)) {
		if (!strcmp(tok, "."))
			continue;

		parts[n_parts++] = tok;
	}

	if (n_parts == 0) {
		ret = -EINVAL;
		goto out;
	}

	if (*curr == '/') {
		fd = fds[rootfd];

		while (*curr == '/')
			curr++;
	} else {
		fd = fds[dirfd];
	}

	if (fd == NULL) {
		ret = -EBADF;
		goto out;
	}

	for (i = 0; i + 1 < n_parts; i++) {
		struct hexagonfs_fd *next;

		ret = fd->ops->openat(fd, parts[i], true, &next);
		if (ret == -ENOENT && create_dirs && fd->ops->mkdir != NULL) {
			ret = fd->ops->mkdir(fd, parts[i]);
			if (ret == 0 || ret == -EEXIST)
				ret = fd->ops->openat(fd, parts[i], true, &next);
		}

		if (ret) {
			destroy_file_descriptor(fd);
			goto out;
		}

		fd = next;
	}

	*segment = strdup(parts[n_parts - 1]);
	if (*segment == NULL) {
		ret = -ENOMEM;
		destroy_file_descriptor(fd);
		goto out;
	}

	*parent = fd;

out:
	free(parts);
	free(buf);
	return ret;
}

int hexagonfs_close(struct hexagonfs_fd **fds, int fileno)
{
	struct hexagonfs_fd *fd;

	if (fileno < 0 || fileno >= HEXAGONFS_MAX_FD)
		return -EBADF;

	fd = fds[fileno];
	if (fd == NULL || fd->ops == NULL)
		return -EBADF;

	fd->is_assigned = false;
	destroy_file_descriptor(fd);

	fds[fileno] = NULL;

	return 0;
}

int hexagonfs_openat_write(struct hexagonfs_fd **fds, int rootfd, int dirfd,
			   const char *name, int flags)
{
	struct hexagonfs_fd *parent = NULL, *fd = NULL;
	char *segment = NULL;
	int ret;

	ret = resolve_parent(fds, rootfd, dirfd, name, true,
			     &parent, &segment);
	if (ret)
		return ret;

	if (parent->ops->openat_write == NULL) {
		fprintf(stderr, "Refusing to open %s for writing: read-only tree\n",
				name);
		ret = -EROFS;
		goto out;
	}

	ret = parent->ops->openat_write(parent, segment, flags, &fd);
	if (ret)
		goto out;

	ret = allocate_file_number(fds, fd);
	if (ret < 0) {
		destroy_file_descriptor(fd);
		parent = NULL;
		goto out;
	}

	/* The new fd keeps the unassigned parent chain alive through fd->up. */
	parent = NULL;

out:
	free(segment);
	destroy_file_descriptor(parent);

	return ret;
}

int hexagonfs_lseek(struct hexagonfs_fd **fds, int fileno, off_t off, int whence)
{
	struct hexagonfs_fd *fd;

	if (fileno < 0 || fileno >= HEXAGONFS_MAX_FD)
		return -EBADF;

	fd = fds[fileno];
	if (fd == NULL)
		return -EBADF;

	if (fd->ops->seek == NULL)
		return -ENOSYS;

	return fd->ops->seek(fd, off, whence);
}

ssize_t hexagonfs_read(struct hexagonfs_fd **fds, int fileno, size_t size, void *ptr)
{
	struct hexagonfs_fd *fd;

	if (fileno < 0 || fileno >= HEXAGONFS_MAX_FD)
		return -EBADF;

	fd = fds[fileno];
	if (fd == NULL)
		return -EBADF;

	if (fd->ops->read == NULL)
		return -ENOSYS;

	return fd->ops->read(fd, size, ptr);
}

int hexagonfs_readdir(struct hexagonfs_fd **fds, int fileno, size_t ent_size, char *ent)
{
	struct hexagonfs_fd *fd;

	if (fileno < 0 || fileno >= HEXAGONFS_MAX_FD)
		return -EBADF;

	fd = fds[fileno];
	if (fd == NULL)
		return -EBADF;

	if (fd->ops->readdir == NULL)
		return -ENOSYS;

	return fd->ops->readdir(fd, ent_size, ent);
}

int hexagonfs_fstat(struct hexagonfs_fd **fds, int fileno, struct stat *stats)
{
	struct hexagonfs_fd *fd;

	if (fileno < 0 || fileno >= HEXAGONFS_MAX_FD)
		return -EBADF;

	fd = fds[fileno];
	if (fd == NULL)
		return -EBADF;

	if (fd->ops->stat == NULL)
		return -ENOSYS;

	return fd->ops->stat(fd, stats);
}

ssize_t hexagonfs_write(struct hexagonfs_fd **fds, int fileno, size_t size,
			const void *ptr)
{
	struct hexagonfs_fd *fd;

	if (fileno < 0 || fileno >= HEXAGONFS_MAX_FD)
		return -EBADF;

	fd = fds[fileno];
	if (fd == NULL)
		return -EBADF;

	if (fd->ops->write == NULL)
		return -ENOSYS;

	return fd->ops->write(fd, size, ptr);
}

int hexagonfs_fsync(struct hexagonfs_fd **fds, int fileno)
{
	struct hexagonfs_fd *fd;

	if (fileno < 0 || fileno >= HEXAGONFS_MAX_FD)
		return -EBADF;

	fd = fds[fileno];
	if (fd == NULL)
		return -EBADF;

	if (fd->ops->fsync == NULL)
		return -ENOSYS;

	return fd->ops->fsync(fd);
}

int hexagonfs_remove(struct hexagonfs_fd **fds, int rootfd, int dirfd,
		     const char *name)
{
	struct hexagonfs_fd *parent = NULL;
	char *segment = NULL;
	int ret;

	ret = resolve_parent(fds, rootfd, dirfd, name, false,
			     &parent, &segment);
	if (ret)
		return ret;

	if (parent->ops->unlink == NULL) {
		fprintf(stderr, "Refusing to remove %s: read-only tree\n", name);
		ret = -EPERM;
	} else {
		ret = parent->ops->unlink(parent, segment);
	}

	free(segment);
	destroy_file_descriptor(parent);

	return ret;
}

int hexagonfs_rename(struct hexagonfs_fd **fds, int rootfd, int dirfd,
		     const char *from, const char *to)
{
	struct hexagonfs_fd *old_parent = NULL, *new_parent = NULL;
	char *old_segment = NULL, *new_segment = NULL;
	int ret;

	ret = resolve_parent(fds, rootfd, dirfd, from, false,
			     &old_parent, &old_segment);
	if (ret)
		return ret;

	ret = resolve_parent(fds, rootfd, dirfd, to, false,
			     &new_parent, &new_segment);
	if (ret) {
		free(old_segment);
		destroy_file_descriptor(old_parent);
		return ret;
	}

	if (old_parent->ops->rename == NULL) {
		fprintf(stderr, "Refusing to rename %s: read-only tree\n", from);
		ret = -EPERM;
	} else {
		ret = old_parent->ops->rename(old_parent, old_segment,
					      new_parent, new_segment);
	}

	free(old_segment);
	free(new_segment);
	destroy_file_descriptor(old_parent);
	destroy_file_descriptor(new_parent);

	return ret;
}
