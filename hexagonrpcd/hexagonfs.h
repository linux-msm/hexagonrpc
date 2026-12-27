/*
 * Virtual read-only filesystem for Hexagon processors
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

#ifndef HEXAGONFS_H
#define HEXAGONFS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <sys/stat.h>

#define HEXAGONFS_MAX_FD 256

struct hexagonfs_fd;

struct hexagonfs_file_ops {
	void (*close)(void *fd_data);
	int (*from_dirent)(const void *dirent_data, bool dir, void **fd_data);
	int (*openat)(struct hexagonfs_fd *dir,
		      const char *segment,
		      bool expect_dir,
		      struct hexagonfs_fd **out);
	int (*readdir)(struct hexagonfs_fd *fd, size_t size, char *out);
	ssize_t (*read)(struct hexagonfs_fd *fd, size_t size, void *ptr);
	ssize_t (*write)(struct hexagonfs_fd *fd, size_t size, const void *ptr);
	int (*stat)(struct hexagonfs_fd *fd, struct stat *stats);
	int (*seek)(struct hexagonfs_fd *fd, off_t off, int whence);
	int (*fsync)(struct hexagonfs_fd *fd);
	/*
	 * Writable backends implement directory-level operations.  Path
	 * resolution (dirfd, ".", "..") stays in hexagonfs.c; the backend
	 * only sees the parent directory and the final segment name.
	 */
	int (*openat_write)(struct hexagonfs_fd *dir, const char *name,
			    int flags, struct hexagonfs_fd **out);
	int (*mkdir)(struct hexagonfs_fd *dir, const char *name);
	int (*unlink)(struct hexagonfs_fd *dir, const char *name);
	int (*rename)(struct hexagonfs_fd *old_dir, const char *old_name,
		      struct hexagonfs_fd *new_dir, const char *new_name);
	/*
	 * File-level write open, used when a static directory (virt_dir)
	 * owns the named entry.  Implemented by the mapped overlay type.
	 */
	int (*open_write)(const void *dirent_data, int flags, void **fd_data);
};

/*
 * Backing paths of a mapped file or directory.  "upper" is the matching
 * path in the writable overlay directory, or NULL for a plain read-only
 * node.  "or_empty" makes a missing file behave like an empty one until it
 * is written (used for registry files the DSP reads before writing).
 */
struct hexagonfs_mapped_path {
	const char *lower;
	const char *upper;
	bool or_empty;
};

struct hexagonfs_dirent;

/*
 * A virtual directory with declared children plus a physical directory
 * behind it.  Lookups that hit a declared child are handled exactly like a
 * plain virt_dir; every other name (and directory writes) is resolved in
 * the backing overlay directory, so files the DSP creates next to the
 * declared entries land in the writable overlay.
 */
struct hexagonfs_virt_overlay_dir {
	struct hexagonfs_dirent *const *entries;
	struct hexagonfs_mapped_path *path;
};

struct hexagonfs_dirent {
	const char *name;

	struct hexagonfs_file_ops *ops;
	union hexagonfs_dirent_data {
		void *ptr;
		struct hexagonfs_dirent **dir;
		const char *phys;
		struct hexagonfs_mapped_path *mapped;
		struct hexagonfs_virt_overlay_dir *overlay_dir;
	} u;
};

struct hexagonfs_fd {
	bool is_assigned;
	struct hexagonfs_fd *up;
	void *data;

	struct hexagonfs_file_ops *ops;
};

extern struct hexagonfs_file_ops hexagonfs_mapped_ops;
extern struct hexagonfs_file_ops hexagonfs_mapped_overlay_ops;
extern struct hexagonfs_file_ops hexagonfs_mapped_or_empty_ops;
extern struct hexagonfs_file_ops hexagonfs_mapped_sysfs_ops;
extern struct hexagonfs_file_ops hexagonfs_plat_subtype_name_ops;
extern struct hexagonfs_file_ops hexagonfs_virt_dir_ops;
extern struct hexagonfs_file_ops hexagonfs_virt_overlay_dir_ops;

int hexagonfs_open_root(struct hexagonfs_fd **fds, struct hexagonfs_dirent *root);
int hexagonfs_openat(struct hexagonfs_fd **fds, int rootfd, int dirfd, const char *name);
int hexagonfs_openat_write(struct hexagonfs_fd **fds, int rootfd, int dirfd,
			   const char *name, int flags);
int hexagonfs_close(struct hexagonfs_fd **fds, int fileno);

int hexagonfs_fstat(struct hexagonfs_fd **fds, int fileno, struct stat *stats);
int hexagonfs_lseek(struct hexagonfs_fd **fds, int fileno, off_t pos, int whence);
int hexagonfs_readdir(struct hexagonfs_fd **fds, int fileno, size_t ent_size, char *ent);
ssize_t hexagonfs_read(struct hexagonfs_fd **fds, int fileno, size_t size, void *ptr);
ssize_t hexagonfs_write(struct hexagonfs_fd **fds, int fileno, size_t size,
			const void *ptr);

int hexagonfs_fsync(struct hexagonfs_fd **fds, int fileno);
int hexagonfs_remove(struct hexagonfs_fd **fds, int rootfd, int dirfd,
		     const char *name);
int hexagonfs_rename(struct hexagonfs_fd **fds, int rootfd, int dirfd,
		     const char *from, const char *to);

#endif
