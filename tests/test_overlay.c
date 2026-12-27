// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Tests for the writable overlay served by the mapped overlay file type.
 */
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

#include "../hexagonrpcd/hexagonfs.h"
#include "../hexagonrpcd/rpcd_builder.h"

#define REGISTRY_PATH "/persist/sensors/registry/sns_reg_version"

static void remove_tree(const char *path);

static int write_file(const char *path, const char *content)
{
	int fd;
	ssize_t len = strlen(content);

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -errno;

	if (write(fd, content, len) != len) {
		close(fd);
		return -EIO;
	}

	close(fd);

	return 0;
}

static int read_path(const char *path, char *buf, size_t size)
{
	int fd;
	ssize_t n;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -errno;

	n = read(fd, buf, size - 1);
	close(fd);
	if (n < 0)
		return -errno;

	buf[n] = '\0';
	return 0;
}

static int read_via_fd(struct hexagonfs_fd **fds, int fd, char *buf, size_t size)
{
	ssize_t n;

	n = hexagonfs_read(fds, fd, size - 1, buf);
	if (n < 0)
		return (int) n;

	buf[n] = '\0';
	return 0;
}

static int read_path_via(struct hexagonfs_fd **fds, const char *name,
			 char *buf, size_t size)
{
	int fd, ret;

	fd = hexagonfs_openat(fds, 0, 0, name);
	if (fd < 0)
		return fd;

	ret = read_via_fd(fds, fd, buf, size);
	hexagonfs_close(fds, fd);

	return ret;
}

static int make_root(struct hexagonfs_dirent *dirent,
		     struct hexagonfs_mapped_path *path,
		     const char *lower, const char *upper)
{
	memset(path, 0, sizeof(*path));
	path->lower = lower;
	path->upper = upper;

	memset(dirent, 0, sizeof(*dirent));
	dirent->name = "root";
	dirent->ops = &hexagonfs_mapped_overlay_ops;
	dirent->u.mapped = path;

	return 0;
}

static int read_via(const char *root_lower, const char *root_upper,
		    const char *name, char *buf, size_t size)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent dir;
	struct hexagonfs_mapped_path path;
	ssize_t n;
	int fd, ret;

	make_root(&dir, &path, root_lower, root_upper);

	ret = hexagonfs_open_root(fds, &dir);
	if (ret < 0)
		return ret;

	fd = hexagonfs_openat(fds, 0, 0, name);
	if (fd < 0) {
		hexagonfs_close(fds, 0);
		return fd;
	}

	n = hexagonfs_read(fds, fd, size - 1, buf);
	if (n < 0) {
		hexagonfs_close(fds, fd);
		hexagonfs_close(fds, 0);
		return n;
	}

	buf[n] = '\0';

	hexagonfs_close(fds, fd);
	hexagonfs_close(fds, 0);

	return 0;
}

static int open_write_via(const char *root_lower, const char *root_upper,
			  const char *name, int flags, int *out_fd,
			  struct hexagonfs_fd **fds)
{
	struct hexagonfs_dirent dir;
	struct hexagonfs_mapped_path path;
	int ret;

	make_root(&dir, &path, root_lower, root_upper);

	ret = hexagonfs_open_root(fds, &dir);
	if (ret < 0)
		return ret;

	ret = hexagonfs_openat_write(fds, 0, 0, name, flags);
	if (ret < 0) {
		hexagonfs_close(fds, 0);
		return ret;
	}

	*out_fd = ret;

	return 0;
}

static int collect_dir(const char *root_lower, const char *root_upper,
		       const char *name, char names[][256], size_t max)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent dir;
	struct hexagonfs_mapped_path path;
	char ent[256];
	size_t n = 0;
	int fd, ret;

	make_root(&dir, &path, root_lower, root_upper);

	ret = hexagonfs_open_root(fds, &dir);
	if (ret < 0)
		return -1;

	fd = hexagonfs_openat(fds, 0, 0, name);
	if (fd < 0) {
		hexagonfs_close(fds, 0);
		return -1;
	}

	while (n < max) {
		ent[0] = '\0';
		ret = hexagonfs_readdir(fds, fd, sizeof(ent), ent);
		if (ret < 0)
			break;
		if (ent[0] == '\0')
			break;
		snprintf(names[n], sizeof(names[n]), "%s", ent);
		n++;
	}

	hexagonfs_close(fds, fd);
	hexagonfs_close(fds, 0);

	return (int) n;
}

static int count_name(char names[][256], size_t n, const char *name)
{
	size_t i, count = 0;

	for (i = 0; i < n; i++) {
		if (strcmp(names[i], name) == 0)
			count++;
	}

	return (int) count;
}

static bool has_name(char names[][256], size_t n, const char *name)
{
	return count_name(names, n, name) > 0;
}

static int test_copy_up_and_overlay_first(const char *root, const char *overlay)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	char buf[64];
	int fd, ret;

	/* Opening for writing copies the read-only file into the overlay. */
	ret = open_write_via(root, overlay, REGISTRY_PATH, 0, &fd, fds);
	if (ret)
		return 1;

	ret = hexagonfs_write(fds, fd, 9, "version=3");
	if (ret != 9)
		goto err;
	ret = hexagonfs_fsync(fds, fd);
	if (ret)
		goto err;
	hexagonfs_close(fds, fd);

	/* A second 'w' open must not truncate what was written before. */
	ret = hexagonfs_openat_write(fds, 0, 0, REGISTRY_PATH, 0);
	if (ret < 0)
		goto err;
	fd = ret;
	ret = hexagonfs_write(fds, fd, 3, "new");
	hexagonfs_close(fds, fd);
	if (ret != 3)
		goto err;

	/* Appending works through O_APPEND. */
	ret = hexagonfs_openat_write(fds, 0, 0, REGISTRY_PATH, O_APPEND);
	if (ret < 0)
		goto err;
	fd = ret;
	ret = hexagonfs_write(fds, fd, 4, "END!");
	hexagonfs_close(fds, fd);
	if (ret != 4)
		goto err;

	hexagonfs_close(fds, 0);

	/* Reads must see the overlay copy, not the read-only original. */
	ret = read_via(root, overlay, REGISTRY_PATH, buf, sizeof(buf));
	if (ret || strcmp(buf, "newsion=3END!"))
		return 1;

	return 0;

err:
	hexagonfs_close(fds, 0);
	return 1;
}

static int test_overlay_original_unchanged(const char *root, const char *overlay)
{
	char buf[64];
	char path[PATH_MAX];
	int fd;
	ssize_t n;

	snprintf(path, sizeof(path), "%s%s", root, REGISTRY_PATH);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return 1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n < 0)
		return 1;
	buf[n] = '\0';

	if (strcmp(buf, "version=0")) {
		fprintf(stderr, "lower file changed: %s\n", buf);
		return 1;
	}

	/* The overlay must hold a real file at the mirrored path. */
	snprintf(path, sizeof(path), "%s%s", overlay, REGISTRY_PATH);
	if (access(path, F_OK) != 0) {
		fprintf(stderr, "overlay file missing: %s\n", path);
		return 1;
	}

	return 0;
}

static int test_create_new_file(const char *root, const char *overlay)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	char buf[64];
	char names[16][256];
	int fd, ret, n;

	/* Creating a file in a directory that exists in the lower tree. */
	ret = open_write_via(root, overlay, "/persist/sensors/config/DIR", 0,
			     &fd, fds);
	if (ret)
		return 1;

	ret = hexagonfs_write(fds, fd, 3, "DIR");
	hexagonfs_close(fds, fd);
	hexagonfs_close(fds, 0);
	if (ret != 3)
		return 1;

	ret = read_via(root, overlay, "/persist/sensors/config/DIR",
		       buf, sizeof(buf));
	if (ret || strcmp(buf, "DIR"))
		return 1;

	/* Merged readdir must show the new entry and the lower-only one once. */
	n = collect_dir(root, overlay, "/persist/sensors/config", names, 16);
	if (n < 0)
		return 1;
	if (!has_name(names, n, "DIR") || !has_name(names, n, "loweronly")) {
		fprintf(stderr, "readdir missing entries (n=%d)\n", n);
		return 1;
	}
	if (count_name(names, n, ".") != 1 || count_name(names, n, "..") != 1) {
		fprintf(stderr, "readdir duplicated dot entries\n");
		return 1;
	}
	if (count_name(names, n, "DIR") != 1) {
		fprintf(stderr, "readdir duplicated DIR\n");
		return 1;
	}

	/* A directory that exists in neither tree is created on the write path. */
	ret = open_write_via(root, overlay,
			     "/persist/sensors/config/newdir/nested.txt", 0,
			     &fd, fds);
	if (ret)
		return 1;
	ret = hexagonfs_write(fds, fd, 5, "hello");
	hexagonfs_close(fds, fd);
	hexagonfs_close(fds, 0);
	if (ret != 5)
		return 1;

	ret = read_via(root, overlay, "/persist/sensors/config/newdir/nested.txt",
		       buf, sizeof(buf));
	if (ret || strcmp(buf, "hello"))
		return 1;

	n = collect_dir(root, overlay, "/persist/sensors/config/newdir",
			names, 16);
	if (n < 0 || !has_name(names, n, "nested.txt"))
		return 1;

	return 0;
}

static int test_rename_and_remove(const char *root, const char *overlay)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent dir;
	struct hexagonfs_mapped_path path;
	char buf[64];
	int fd, ret;

	make_root(&dir, &path, root, overlay);
	ret = hexagonfs_open_root(fds, &dir);
	if (ret < 0)
		return 1;

	/* Lower-only files cannot be removed or renamed. */
	ret = hexagonfs_remove(fds, 0, 0, "/persist/sensors/sns_reg.conf");
	if (ret != -EPERM)
		goto err;
	ret = hexagonfs_rename(fds, 0, 0, "/persist/sensors/sns_reg.conf",
			       "/persist/sensors/renamed.conf");
	if (ret != -EPERM)
		goto err;

	hexagonfs_close(fds, 0);

	/* Copy up a file and rename its overlay copy. */
	ret = open_write_via(root, overlay, REGISTRY_PATH, 0, &fd, fds);
	if (ret)
		return 1;
	ret = hexagonfs_write(fds, fd, 9, "changed=1");
	hexagonfs_close(fds, fd);
	hexagonfs_close(fds, 0);
	if (ret != 9)
		return 1;

	make_root(&dir, &path, root, overlay);
	if (hexagonfs_open_root(fds, &dir) < 0)
		return 1;

	ret = hexagonfs_rename(fds, 0, 0, REGISTRY_PATH,
			       "/persist/sensors/registry/moved");
	if (ret)
		goto err;

	/* The renamed overlay file is visible; the lower original is back. */
	if (read_via(root, overlay, "/persist/sensors/registry/moved",
		     buf, sizeof(buf)) != 0 || strcmp(buf, "changed=1"))
		goto err;
	if (read_via(root, overlay, REGISTRY_PATH, buf, sizeof(buf)) != 0
	    || strcmp(buf, "version=0"))
		goto err;

	/* Only the overlay copy can be removed. */
	ret = hexagonfs_remove(fds, 0, 0, "/persist/sensors/registry/moved");
	if (ret)
		goto err;
	ret = hexagonfs_remove(fds, 0, 0, REGISTRY_PATH);
	if (ret != -EPERM)
		goto err;

	hexagonfs_close(fds, 0);

	return 0;

err:
	hexagonfs_close(fds, 0);
	return 1;
}

static int test_dirfd_relative(const char *root, const char *overlay)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent dir;
	struct hexagonfs_mapped_path path;
	char buf[64];
	char path_buf[PATH_MAX];
	int dirfd, fd, ret;

	make_root(&dir, &path, root, overlay);
	ret = hexagonfs_open_root(fds, &dir);
	if (ret < 0)
		return 1;

	dirfd = hexagonfs_openat(fds, 0, 0, "/persist/sensors/registry");
	if (dirfd < 0)
		goto err;

	/* Relative write resolves below dirfd, not below root. */
	fd = hexagonfs_openat_write(fds, 0, dirfd, "rel.txt", 0);
	if (fd < 0)
		goto err;
	ret = hexagonfs_write(fds, fd, 3, "rel");
	hexagonfs_close(fds, fd);
	if (ret != 3)
		goto err;

	if (read_via(root, overlay, "/persist/sensors/registry/rel.txt",
		     buf, sizeof(buf)) != 0 || strcmp(buf, "rel"))
		goto err;

	snprintf(path_buf, sizeof(path_buf), "%s/persist/sensors/registry/rel.txt",
		 overlay);
	if (access(path_buf, F_OK) != 0)
		goto err;

	/* Relative rename resolves both names below dirfd. */
	ret = hexagonfs_rename(fds, 0, dirfd, "rel.txt", "rel2.txt");
	if (ret)
		goto err;
	if (read_via(root, overlay, "/persist/sensors/registry/rel2.txt",
		     buf, sizeof(buf)) != 0 || strcmp(buf, "rel"))
		goto err;

	/* A name that only exists next to the root must not be touched. */
	ret = hexagonfs_remove(fds, 0, dirfd, "root-only.txt");
	if (ret != -ENOENT)
		goto err;
	snprintf(path_buf, sizeof(path_buf), "%s/root-only.txt", root);
	if (access(path_buf, F_OK) != 0)
		goto err;

	/* Relative remove resolves below dirfd. */
	ret = hexagonfs_remove(fds, 0, dirfd, "rel2.txt");
	if (ret)
		goto err;

	hexagonfs_close(fds, dirfd);
	hexagonfs_close(fds, 0);

	return 0;

err:
	hexagonfs_close(fds, 0);
	return 1;
}

static int test_dotdot_rejected(const char *root, const char *overlay)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent dir;
	struct hexagonfs_mapped_path path;
	char escaped[PATH_MAX];
	char badpath[PATH_MAX];
	const char *base;
	int dirfd, fd, ret;

	make_root(&dir, &path, root, overlay);
	ret = hexagonfs_open_root(fds, &dir);
	if (ret)
		return 1;

	base = strrchr(overlay, '/');
	base = base ? base + 1 : overlay;
	snprintf(escaped, sizeof(escaped), "%s-escape", overlay);
	snprintf(badpath, sizeof(badpath),
		"/persist/sensors/config/../../../../%s-escape", base);

	/* Opening for writing must not create a file outside the overlay. */
	fd = hexagonfs_openat_write(fds, 0, 0, badpath, 0);
	if (fd >= 0)
		hexagonfs_close(fds, fd);
	if (fd != -EINVAL || access(escaped, F_OK) == 0) {
		fprintf(stderr, "write with '..' was not rejected: fd=%d\n", fd);
		unlink(escaped);
		hexagonfs_close(fds, 0);
		return 1;
	}

	/* remove must not unlink a file outside the overlay. */
	ret = write_file(escaped, "sentinel");
	if (ret) {
		hexagonfs_close(fds, 0);
		return 1;
	}
	ret = hexagonfs_remove(fds, 0, 0, badpath);
	if (ret != -EINVAL || access(escaped, F_OK) != 0) {
		fprintf(stderr, "remove with '..' was not rejected: ret=%d\n", ret);
		unlink(escaped);
		hexagonfs_close(fds, 0);
		return 1;
	}

	/* rename must not move a file outside the overlay. */
	ret = hexagonfs_rename(fds, 0, 0, badpath, "/persist/sensors/moved");
	if (ret != -EINVAL || access(escaped, F_OK) != 0) {
		fprintf(stderr, "rename with '..' was not rejected: ret=%d\n", ret);
		unlink(escaped);
		hexagonfs_close(fds, 0);
		return 1;
	}

	/* The same check applies to a dirfd-relative path. */
	dirfd = hexagonfs_openat(fds, 0, 0, "/persist/sensors/config");
	if (dirfd >= 0) {
		fd = hexagonfs_openat_write(fds, 0, dirfd, "../config/../../escape",
					    0);
		if (fd >= 0)
			hexagonfs_close(fds, fd);
		hexagonfs_close(fds, dirfd);
		if (fd != -EINVAL) {
			fprintf(stderr, "relative write with '..' not rejected: %d\n",
					fd);
			unlink(escaped);
			hexagonfs_close(fds, 0);
			return 1;
		}
	}

	unlink(escaped);
	hexagonfs_close(fds, 0);

	return 0;
}

static int stat_mode(const char *root, const char *overlay, const char *name,
		     mode_t *mode)
{
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent dir;
	struct hexagonfs_mapped_path path;
	struct stat st;
	int fd, ret;

	make_root(&dir, &path, root, overlay);
	ret = hexagonfs_open_root(fds, &dir);
	if (ret)
		return ret;

	fd = hexagonfs_openat(fds, 0, 0, name);
	if (fd < 0) {
		hexagonfs_close(fds, 0);
		return fd;
	}

	ret = hexagonfs_fstat(fds, fd, &st);
	hexagonfs_close(fds, fd);
	hexagonfs_close(fds, 0);
	if (ret)
		return ret;

	*mode = st.st_mode;

	return 0;
}

static int test_stat_write_bit(const char *root, const char *overlay)
{
	mode_t mode;
	char buf[64];
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	int fd, ret;

	/* Read-only lower node on a plain mapped root: never writable. */
	ret = stat_mode(root, NULL, "/persist/sensors/sns_reg.conf", &mode);
	if (ret || (mode & S_IWUSR))
		return 1;

	/* Overlay-backed node: writable even through a read-only open. */
	ret = stat_mode(root, overlay, "/persist/sensors/registry/sns_reg_version",
			&mode);
	if (ret || !(mode & S_IWUSR))
		return 1;

	/* Without -O (upper == NULL) the same node is read-only. */
	ret = stat_mode(root, NULL, "/persist/sensors/registry/sns_reg_version",
			&mode);
	if (ret || (mode & S_IWUSR))
		return 1;

	/* And writes return -EROFS. */
	ret = open_write_via(root, NULL, REGISTRY_PATH, 0, &fd, fds);
	if (ret != -EROFS)
		return 1;

	/* Reads still work without an overlay. */
	ret = read_via(root, NULL, REGISTRY_PATH, buf, sizeof(buf));
	if (ret || strcmp(buf, "version=0"))
		return 1;

	return 0;
}

/*
 * The production tree (construct_root_dir) must accept the two files the
 * sensors PD creates next to the declared registry entries, and keep the
 * declared entries and their aliases working.
 */
static int test_production_tree_writes(void)
{
	char prefix[] = "/tmp/test-overlay-prod-XXXXXX";
	char overlay[] = "/tmp/test-overlay-prod-ovl-XXXXXX";
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent *root;
	char path[PATH_MAX];
	char buf[128];
	int rootfd, fd, ret = 1;

	if (mkdtemp(prefix) == NULL || mkdtemp(overlay) == NULL)
		goto out_tmp;

	snprintf(path, sizeof(path), "%s/sensors", prefix);
	if (mkdir(path, 0755))
		goto out_tmp;
	snprintf(path, sizeof(path), "%s/sensors/registry", prefix);
	if (mkdir(path, 0755))
		goto out_tmp;
	snprintf(path, sizeof(path), "%s/sensors/registry/sns_reg_version",
		 prefix);
	if (write_file(path, "version=0"))
		goto out_tmp;
	snprintf(path, sizeof(path),
		 "%s/sensors/registry/parsed_file_list.csv", prefix);
	if (write_file(path, "csv"))
		goto out_tmp;
	snprintf(path, sizeof(path), "%s/sensors/registry/lower.txt", prefix);
	if (write_file(path, "lower"))
		goto out_tmp;

	root = construct_root_dir(prefix, "adsp", overlay);
	if (root == NULL)
		goto out_tmp;

	rootfd = hexagonfs_open_root(fds, root);
	if (rootfd < 0)
		goto out_tmp;

	/* The firmware writes these two paths during attach. */
	fd = hexagonfs_openat_write(fds, rootfd, rootfd,
				    "/persist/sensors/registry/fstempfile", 0);
	if (fd < 0) {
		fprintf(stderr, "fstempfile open failed: %d\n", fd);
		goto err_root;
	}
	if (hexagonfs_write(fds, fd, 4, "temp") != 4
	 || hexagonfs_close(fds, fd)) {
		fprintf(stderr, "fstempfile write failed\n");
		goto err_root;
	}

	snprintf(path, sizeof(path),
		 "%s/persist/sensors/registry/fstempfile", overlay);
	if (read_path(path, buf, sizeof(buf)) || strcmp(buf, "temp")) {
		fprintf(stderr, "fstempfile not in overlay at %s\n", path);
		goto err_root;
	}

	fd = hexagonfs_openat_write(fds, rootfd, rootfd,
				    "/persist/sensors/cam_registry_dump.txt", 0);
	if (fd < 0) {
		fprintf(stderr, "cam_registry_dump.txt open failed: %d\n", fd);
		goto err_root;
	}
	if (hexagonfs_write(fds, fd, 7, "camdump") != 7
	 || hexagonfs_close(fds, fd)) {
		fprintf(stderr, "cam_registry_dump.txt write failed\n");
		goto err_root;
	}

	snprintf(path, sizeof(path),
		 "%s/persist/sensors/cam_registry_dump.txt", overlay);
	if (read_path(path, buf, sizeof(buf)) || strcmp(buf, "camdump")) {
		fprintf(stderr, "cam_registry_dump.txt not in overlay at %s\n",
				path);
		goto err_root;
	}

	/* All aliases read the same overlay copy. */
	if (read_path_via(fds, "/mnt/vendor/persist/sensors/registry/fstempfile",
			  buf, sizeof(buf)) || strcmp(buf, "temp")
	 || read_path_via(fds, "/sns/sensors/registry/fstempfile",
			  buf, sizeof(buf)) || strcmp(buf, "temp")
	 || read_path_via(fds, "/vendor/etc/sensors/registry/fstempfile",
			  buf, sizeof(buf)) || strcmp(buf, "temp")
	 || read_path_via(fds, "/mnt/vendor/persist/sensors/cam_registry_dump.txt",
			  buf, sizeof(buf)) || strcmp(buf, "camdump")) {
		fprintf(stderr, "aliases do not see the overlay files\n");
		goto err_root;
	}

	/* Declared entries remain available. */
	if (read_path_via(fds, "/persist/sensors/registry/sns_reg_version",
			  buf, sizeof(buf)) || strcmp(buf, "version=0")
	 || read_path_via(fds, "/persist/sensors/registry/parsed_file_list.csv",
			  buf, sizeof(buf)) || strcmp(buf, "csv")
	 || read_path_via(fds, "/persist/sensors/registry/registry/lower.txt",
			  buf, sizeof(buf)) || strcmp(buf, "lower")) {
		fprintf(stderr, "declared registry entries broken\n");
		goto err_root;
	}

	/* Lower-only files still refuse removal and rename. */
	ret = hexagonfs_remove(fds, rootfd, rootfd,
			       "/persist/sensors/registry/registry/lower.txt");
	if (ret != -EPERM) {
		fprintf(stderr, "lower-only remove returned %d\n", ret);
		ret = 1;
		goto err_root;
	}
	ret = hexagonfs_remove(fds, rootfd, rootfd,
			       "/persist/sensors/registry/lower.txt");
	if (ret != -EPERM) {
		fprintf(stderr, "lower-only registry remove returned %d\n", ret);
		ret = 1;
		goto err_root;
	}
	ret = hexagonfs_rename(fds, rootfd, rootfd,
			       "/persist/sensors/registry/lower.txt",
			       "/persist/sensors/registry/moved.txt");
	if (ret != -EPERM) {
		fprintf(stderr, "lower-only rename returned %d\n", ret);
		ret = 1;
		goto err_root;
	}

	hexagonfs_close(fds, rootfd);

	/* Without -O the same writes are refused with -EROFS. */
	root = construct_root_dir(prefix, "adsp", NULL);
	if (root == NULL)
		goto out_tmp;
	rootfd = hexagonfs_open_root(fds, root);
	if (rootfd < 0)
		goto out_tmp;
	ret = hexagonfs_openat_write(fds, rootfd, rootfd,
				     "/persist/sensors/registry/fstempfile", 0);
	if (ret >= 0) {
		hexagonfs_close(fds, ret);
		fprintf(stderr, "write without -O succeeded\n");
		ret = 1;
		goto err_root;
	}
	if (ret != -EROFS) {
		fprintf(stderr, "write without -O returned %d\n", ret);
		ret = 1;
		goto err_root;
	}
	hexagonfs_close(fds, rootfd);
	ret = 0;
	goto out_tmp;

err_root:
	hexagonfs_close(fds, rootfd);
out_tmp:
	remove_tree(prefix);
	remove_tree(overlay);
	return ret;
}

/*
 * Opening .../registry/registry without a trailing slash yields a directory
 * fd that merges both trees and can be used as the base of relative writes.
 */
static int test_production_tree_dir_without_slash(void)
{
	char prefix[] = "/tmp/test-overlay-dir-XXXXXX";
	char overlay[] = "/tmp/test-overlay-dir-ovl-XXXXXX";
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD] = { 0 };
	struct hexagonfs_dirent *root;
	char names[16][256];
	char path[PATH_MAX];
	char ent[256];
	char buf[64];
	int rootfd, dirfd, fd, n = 0, ret = 1;

	if (mkdtemp(prefix) == NULL || mkdtemp(overlay) == NULL)
		goto out_tmp;

	snprintf(path, sizeof(path), "%s/sensors", prefix);
	if (mkdir(path, 0755))
		goto out_tmp;
	snprintf(path, sizeof(path), "%s/sensors/registry", prefix);
	if (mkdir(path, 0755))
		goto out_tmp;
	snprintf(path, sizeof(path), "%s/sensors/registry/lower.txt", prefix);
	if (write_file(path, "lower"))
		goto out_tmp;

	root = construct_root_dir(prefix, "adsp", overlay);
	if (root == NULL)
		goto out_tmp;
	rootfd = hexagonfs_open_root(fds, root);
	if (rootfd < 0)
		goto out_tmp;

	/* Seed the overlay side with an entry only present in the upper tree. */
	fd = hexagonfs_openat_write(fds, rootfd, rootfd,
				    "/persist/sensors/registry/registry/upper.txt",
				    0);
	if (fd < 0) {
		fprintf(stderr, "upper seed open failed: %d\n", fd);
		goto err_root;
	}
	if (hexagonfs_write(fds, fd, 5, "upper") != 5
	 || hexagonfs_close(fds, fd))
		goto err_root;

	dirfd = hexagonfs_openat(fds, rootfd, rootfd,
				 "/persist/sensors/registry/registry");
	if (dirfd < 0) {
		fprintf(stderr, "no-slash dir open failed: %d\n", dirfd);
		goto err_root;
	}

	while (n < 16) {
		ent[0] = '\0';
		if (hexagonfs_readdir(fds, dirfd, sizeof(ent), ent) < 0)
			break;
		if (ent[0] == '\0')
			break;
		snprintf(names[n], sizeof(names[n]), "%s", ent);
		n++;
	}

	if (!has_name(names, (size_t) n, "lower.txt")
	 || !has_name(names, (size_t) n, "upper.txt")
	 || count_name(names, (size_t) n, "lower.txt") != 1
	 || count_name(names, (size_t) n, "upper.txt") != 1
	 || count_name(names, (size_t) n, ".") != 1
	 || count_name(names, (size_t) n, "..") != 1) {
		fprintf(stderr, "no-slash readdir not merged (n=%d)\n", n);
		for (int i = 0; i < n; i++)
			fprintf(stderr, "  %s\n", names[i]);
		hexagonfs_close(fds, dirfd);
		goto err_root;
	}

	/* The dirfd itself must accept relative writes. */
	fd = hexagonfs_openat_write(fds, rootfd, dirfd, "rel.txt", 0);
	if (fd < 0) {
		fprintf(stderr, "relative write via no-slash dirfd: %d\n", fd);
		hexagonfs_close(fds, dirfd);
		goto err_root;
	}
	if (hexagonfs_write(fds, fd, 3, "rel") != 3
	 || hexagonfs_close(fds, fd)) {
		hexagonfs_close(fds, dirfd);
		goto err_root;
	}

	snprintf(path, sizeof(path), "%s/persist/sensors/registry/rel.txt",
		 overlay);
	if (read_path(path, buf, sizeof(buf)) || strcmp(buf, "rel")) {
		fprintf(stderr, "relative write landed in the wrong place\n");
		hexagonfs_close(fds, dirfd);
		goto err_root;
	}

	hexagonfs_close(fds, dirfd);
	hexagonfs_close(fds, rootfd);
	ret = 0;
	goto out_tmp;

err_root:
	hexagonfs_close(fds, rootfd);
out_tmp:
	remove_tree(prefix);
	remove_tree(overlay);
	return ret;
}

static void remove_tree(const char *path)
{
	char cmd[PATH_MAX + 16];

	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
	if (system(cmd) != 0)
		fprintf(stderr, "Could not remove %s\n", path);
}

static int reset_dir(const char *path)
{
	remove_tree(path);
	return mkdir(path, 0755);
}

int main(void)
{
	char root[] = "/tmp/test-overlay-root-XXXXXX";
	char overlay[] = "/tmp/test-overlay-dir-XXXXXX";
	char path[PATH_MAX];
	int ret = 1;

	if (mkdtemp(root) == NULL)
		return 1;

	if (mkdtemp(overlay) == NULL)
		return 1;

	snprintf(path, sizeof(path), "%s/persist", root);
	if (mkdir(path, 0755))
		return 1;

	snprintf(path, sizeof(path), "%s/persist/sensors", root);
	if (mkdir(path, 0755))
		return 1;

	snprintf(path, sizeof(path), "%s/persist/sensors/registry", root);
	if (mkdir(path, 0755))
		return 1;

	snprintf(path, sizeof(path), "%s%s", root, REGISTRY_PATH);
	if (write_file(path, "version=0"))
		return 1;

	snprintf(path, sizeof(path), "%s/persist/sensors/sns_reg.conf", root);
	if (write_file(path, "version=0"))
		return 1;

	snprintf(path, sizeof(path), "%s/persist/sensors/config", root);
	if (mkdir(path, 0755))
		return 1;

	snprintf(path, sizeof(path), "%s/persist/sensors/config/loweronly", root);
	if (write_file(path, "lower"))
		return 1;

	snprintf(path, sizeof(path), "%s/root-only.txt", root);
	if (write_file(path, "root"))
		return 1;

	if (reset_dir(overlay) || test_create_new_file(root, overlay))
		goto out;

	if (reset_dir(overlay) || test_copy_up_and_overlay_first(root, overlay))
		goto out;

	if (test_overlay_original_unchanged(root, overlay))
		goto out;

	if (reset_dir(overlay) || test_rename_and_remove(root, overlay))
		goto out;

	if (reset_dir(overlay) || test_dirfd_relative(root, overlay))
		goto out;

	if (reset_dir(overlay) || test_dotdot_rejected(root, overlay))
		goto out;

	if (reset_dir(overlay) || test_stat_write_bit(root, overlay))
		goto out;

	if (test_production_tree_writes())
		goto out;

	if (test_production_tree_dir_without_slash())
		goto out;

	ret = 0;

out:
	remove_tree(root);
	remove_tree(overlay);

	return ret;
}
