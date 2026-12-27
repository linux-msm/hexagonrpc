// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Tests for the apps_std interface: method table layout, argument indexing
 * for the file methods, and the open-mode/overlay matrix.
 */
#include <errno.h>
#include <fcntl.h>
#include <libhexagonrpc/error.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../hexagonrpcd/apps_std.h"
#include "../hexagonrpcd/hexagonfs.h"
#include "../hexagonrpcd/interface/apps_std.h"
#include "../hexagonrpcd/listener.h"
#include "../hexagonrpcd/rpcd_builder.h"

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

static int read_file(const char *path, char *buf, size_t size)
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

static int mkdirs(const char *path)
{
	char *copy, *p;
	int ret = 0;

	copy = strdup(path);
	if (copy == NULL)
		return -ENOMEM;

	for (p = copy + 1; *p != '\0'; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (mkdir(copy, 0755) < 0 && errno != EEXIST) {
			ret = -errno;
			break;
		}
		*p = '/';
	}
	if (ret == 0 && mkdir(copy, 0755) < 0 && errno != EEXIST)
		ret = -errno;

	free(copy);
	return ret;
}

static void remove_tree(const char *path)
{
	char cmd[512];

	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
	if (system(cmd) != 0)
		fprintf(stderr, "Could not remove %s\n", path);
}

static uint32_t call_open(struct fastrpc_interface *iface, int method,
			  const char *env, const char *path, const char *mode,
			  uint32_t *out_fd)
{
	struct fastrpc_io_buffer inbufs[5];
	struct fastrpc_io_buffer outbufs[1];
	const char *unused = "";
	uint32_t prim[6] = { 0 };
	uint32_t out[2] = { 0xffffffff, 0xffffffff };
	size_t env_len = strlen(env) + 1;
	size_t unused_len = strlen(unused) + 1;
	size_t path_len = strlen(path) + 1;
	size_t mode_len = strlen(mode) + 1;

	memset(inbufs, 0, sizeof(inbufs));
	memset(outbufs, 0, sizeof(outbufs));
	outbufs[0].p = out;
	outbufs[0].s = sizeof(out);

	switch (method) {
	case 19:
		prim[0] = env_len;
		prim[1] = unused_len;
		prim[2] = path_len;
		prim[3] = mode_len;
		inbufs[0].p = prim;
		inbufs[0].s = sizeof(prim);
		inbufs[1].p = (void *) env;
		inbufs[1].s = env_len;
		inbufs[2].p = (void *) unused;
		inbufs[2].s = unused_len;
		inbufs[3].p = (void *) path;
		inbufs[3].s = path_len;
		inbufs[4].p = (void *) mode;
		inbufs[4].s = mode_len;
		break;
	case 34:
		prim[0] = 34;
		prim[1] = path_len;
		prim[2] = mode_len;
		inbufs[0].p = prim;
		inbufs[0].s = sizeof(prim);
		inbufs[1].p = (void *) path;
		inbufs[1].s = path_len;
		inbufs[2].p = (void *) mode;
		inbufs[2].s = mode_len;
		break;
	case 36:
		prim[0] = 36;
		prim[1] = env_len;
		prim[2] = unused_len;
		prim[3] = path_len;
		prim[4] = mode_len;
		inbufs[0].p = prim;
		inbufs[0].s = sizeof(prim);
		inbufs[1].p = (void *) env;
		inbufs[1].s = env_len;
		inbufs[2].p = (void *) unused;
		inbufs[2].s = unused_len;
		inbufs[3].p = (void *) path;
		inbufs[3].s = path_len;
		inbufs[4].p = (void *) mode;
		inbufs[4].s = mode_len;
		break;
	default:
		return AEE_EBADPARM;
	}

	{
		uint32_t ret = apps_std_interface.procs[method].impl(iface->data,
								     inbufs, outbufs);
		*out_fd = out[0];
		return ret;
	}
}

static uint32_t call_close(struct fastrpc_interface *iface, uint32_t fd)
{
	struct fastrpc_io_buffer inbufs[1];
	struct fastrpc_io_buffer outbufs[1];

	memset(inbufs, 0, sizeof(inbufs));
	memset(outbufs, 0, sizeof(outbufs));
	inbufs[0].p = &fd;
	inbufs[0].s = sizeof(fd);

	return apps_std_interface.procs[3].impl(iface->data, inbufs, outbufs);
}

static uint32_t call_close_fd(struct fastrpc_interface *iface,
			      uint32_t method_word, uint32_t fd)
{
	struct fastrpc_io_buffer inbufs[1];
	struct fastrpc_io_buffer outbufs[1];
	uint32_t prim[2];

	prim[0] = method_word;
	prim[1] = fd;

	memset(inbufs, 0, sizeof(inbufs));
	memset(outbufs, 0, sizeof(outbufs));
	inbufs[0].p = prim;
	inbufs[0].s = sizeof(prim);

	return apps_std_interface.procs[35].impl(iface->data, inbufs, outbufs);
}

static uint32_t call_write(struct fastrpc_interface *iface, uint32_t fd,
			   const char *data)
{
	struct fastrpc_io_buffer inbufs[2];
	struct fastrpc_io_buffer outbufs[1];
	struct {
		uint32_t fd;
		uint32_t buf_size;
	} prim;
	uint32_t out[2] = { 0, 0 };
	size_t len = strlen(data);

	memset(inbufs, 0, sizeof(inbufs));
	memset(outbufs, 0, sizeof(outbufs));
	prim.fd = fd;
	prim.buf_size = len;
	inbufs[0].p = &prim;
	inbufs[0].s = sizeof(prim);
	inbufs[1].p = (void *) data;
	inbufs[1].s = len;
	outbufs[0].p = out;
	outbufs[0].s = sizeof(out);

	return apps_std_interface.procs[5].impl(iface->data, inbufs, outbufs);
}

static uint32_t call_remove(struct fastrpc_interface *iface, const char *path)
{
	struct fastrpc_io_buffer inbufs[2];
	struct fastrpc_io_buffer outbufs[1] = { 0 };
	uint32_t prim = strlen(path) + 1; /* what an off-by-one impl would read */

	memset(inbufs, 0, sizeof(inbufs));
	inbufs[0].p = &prim;
	inbufs[0].s = sizeof(prim);
	inbufs[1].p = (void *) path;
	inbufs[1].s = strlen(path) + 1;

	return apps_std_interface.procs[24].impl(iface->data, inbufs, outbufs);
}

static uint32_t call_rename(struct fastrpc_interface *iface,
			    const char *from, const char *to)
{
	struct fastrpc_io_buffer inbufs[3];
	struct fastrpc_io_buffer outbufs[1] = { 0 };
	uint32_t prim[2];

	prim[0] = 33; /* extended method ID word */
	prim[1] = strlen(from) + 1;

	memset(inbufs, 0, sizeof(inbufs));
	inbufs[0].p = prim;
	inbufs[0].s = sizeof(prim);
	inbufs[1].p = (void *) from;
	inbufs[1].s = strlen(from) + 1;
	inbufs[2].p = (void *) to;
	inbufs[2].s = strlen(to) + 1;

	return apps_std_interface.procs[33].impl(iface->data, inbufs, outbufs);
}

static int test_method_table(void)
{
	size_t i;

	if (apps_std_interface.n_procs != 37)
		return 1;

	if (apps_std_interface.procs == NULL)
		return 1;

	for (i = 0; i < apps_std_interface.n_procs; i++) {
		const struct fastrpc_function_impl *p =
			&apps_std_interface.procs[i];

		if (p->def == NULL)
			continue;

		if (p->def->msg_id != i) {
			fprintf(stderr, "proc %zu has msg_id %u\n", i,
					p->def->msg_id);
			return 1;
		}
	}

	/* The fixed methods must stay in the table. */
	if (apps_std_interface.procs[19].def != &apps_std_fopen_with_env_def
	 || apps_std_interface.procs[24].def != &apps_std_fremove_def
	 || apps_std_interface.procs[33].def != &apps_std_frename_def
	 || apps_std_interface.procs[34].def != &apps_std_fopen_fd_def
	 || apps_std_interface.procs[36].def != &apps_std_fopen_with_env_fd_def)
		return 1;

	/* Their input layouts decide the inbufs[] indexes the impls use. */
	if (apps_std_fremove_def.n_args != 1
	 || apps_std_frename_def.n_args != 2
	 || apps_std_fopen_fd_def.n_args != 4
	 || apps_std_fopen_with_env_fd_def.n_args != 6)
		return 1;

	return 0;
}

struct env {
	char prefix[256];
	char overlay[256];
	struct hexagonfs_dirent *root;
	struct fastrpc_interface *iface;
};

static int setup_env(struct env *e, bool with_overlay)
{
	char path[512];

	snprintf(e->prefix, sizeof(e->prefix), "/tmp/test-apps-std-root-XXXXXX");
	snprintf(e->overlay, sizeof(e->overlay), "/tmp/test-apps-std-ovl-XXXXXX");

	if (mkdtemp(e->prefix) == NULL)
		return 1;
	if (mkdtemp(e->overlay) == NULL)
		return 1;

	snprintf(path, sizeof(path), "%s/dsp", e->prefix);
	if (mkdirs(path))
		return 1;
	snprintf(path, sizeof(path), "%s/dsp/test.txt", e->prefix);
	if (write_file(path, "lib"))
		return 1;

	snprintf(path, sizeof(path), "%s/sensors/registry", e->prefix);
	if (mkdirs(path))
		return 1;
	snprintf(path, sizeof(path), "%s/sensors/registry/sns_reg_version",
		 e->prefix);
	if (write_file(path, "orig"))
		return 1;
	snprintf(path, sizeof(path), "%s/sensors/registry/parsed_file_list.csv",
		 e->prefix);
	if (write_file(path, "csv"))
		return 1;

	e->root = construct_root_dir(e->prefix, "",
				     with_overlay ? e->overlay : NULL);
	if (e->root == NULL)
		return 1;

	e->iface = fastrpc_apps_std_init(e->root);
	if (e->iface == NULL)
		return 1;

	return 0;
}

static void teardown_env(struct env *e)
{
	if (e->iface != NULL)
		fastrpc_apps_std_deinit(e->iface);
	remove_tree(e->prefix);
	remove_tree(e->overlay);
}

static int open_matrix(bool with_overlay)
{
	static const int methods[] = { 19, 34, 36 };
	static const char *const modes[] = { "r", "w", "a" };
	struct env e;
	char path[512];
	char buf[64];
	size_t m, k;

	memset(&e, 0, sizeof(e));
	if (setup_env(&e, with_overlay))
		return 1;

	for (m = 0; m < sizeof(methods) / sizeof(methods[0]); m++) {
		for (k = 0; k < sizeof(modes) / sizeof(modes[0]); k++) {
			const char *mode = modes[k];
			const char *open_path;
			uint32_t fd = 0, status;

			snprintf(path, sizeof(path),
				 "%s/persist/sensors/registry/sns_reg_version",
				 e.overlay);
			unlink(path);
			snprintf(path, sizeof(path),
				 "%s/sensors/registry/sns_reg_version", e.prefix);
			if (write_file(path, "orig"))
				return 1;

			if (mode[0] == 'r')
				open_path = "/usr/lib/qcom/adsp/test.txt";
			else
				open_path = "/persist/sensors/registry/sns_reg_version";

			status = call_open(e.iface, methods[m],
					   "ADSP_LIBRARY_PATH", open_path, mode,
					   &fd);
			if (!with_overlay && mode[0] != 'r') {
				if (status != AEE_EUNSUPPORTED) {
					fprintf(stderr,
						"method %d mode %s without -O: status %u\n",
						methods[m], mode, status);
					teardown_env(&e);
					return 1;
				}
				continue;
			}

			if (status != 0) {
				fprintf(stderr,
					"method %d mode %s overlay %d: status %u\n",
					methods[m], mode, with_overlay, status);
				teardown_env(&e);
				return 1;
			}

			if (mode[0] == 'r') {
				if (call_close(e.iface, fd) != 0) {
					teardown_env(&e);
					return 1;
				}
				continue;
			}

			/* Writes with -O land in the overlay; 'w' does not truncate. */

			if (call_write(e.iface, fd, "hello") != 0) {
				teardown_env(&e);
				return 1;
			}
			if (call_close(e.iface, fd) != 0) {
				teardown_env(&e);
				return 1;
			}

			snprintf(path, sizeof(path),
				 "%s/persist/sensors/registry/sns_reg_version",
				 e.overlay);
			if (read_file(path, buf, sizeof(buf))) {
				teardown_env(&e);
				return 1;
			}

			if (mode[0] == 'w' && strcmp(buf, "hello") != 0) {
				fprintf(stderr, "method %d w: overlay has '%s'\n",
					methods[m], buf);
				teardown_env(&e);
				return 1;
			}
			if (mode[0] == 'a' && strcmp(buf, "orighello") != 0) {
				fprintf(stderr, "method %d a: overlay has '%s'\n",
					methods[m], buf);
				teardown_env(&e);
				return 1;
			}
		}
	}

	teardown_env(&e);
	return 0;
}

static int open_without_overlay(void)
{
	static const int methods[] = { 19, 34, 36 };
	struct env e;
	size_t m;

	memset(&e, 0, sizeof(e));
	if (setup_env(&e, false))
		return 1;

	for (m = 0; m < sizeof(methods) / sizeof(methods[0]); m++) {
		uint32_t fd = 0, status;

		status = call_open(e.iface, methods[m], "ADSP_LIBRARY_PATH",
				   "/persist/sensors/registry/sns_reg_version",
				   "w", &fd);
		if (status != AEE_EUNSUPPORTED) {
			fprintf(stderr,
				"method %d without -O returned %u, expected %u\n",
				methods[m], status, AEE_EUNSUPPORTED);
			teardown_env(&e);
			return 1;
		}
	}

	teardown_env(&e);
	return 0;
}

/*
 * Method 35 (fclose_fd) takes the extended method word followed by the fd
 * in the scalar buffer.  Closing an fd that fopen_fd opened must report 0,
 * and the method word must be skipped rather than used as the fd.
 */
static int test_fclose_fd(void)
{
	struct env e;
	uint32_t fd = 0;

	memset(&e, 0, sizeof(e));
	if (setup_env(&e, true))
		return 1;

	if (call_open(e.iface, 34, "ADSP_LIBRARY_PATH",
		      "/persist/sensors/registry/sns_reg_version", "r",
		      &fd) != 0) {
		teardown_env(&e);
		return 1;
	}

	/* Scalar buffer is [35][fd]. */
	if (call_close_fd(e.iface, 35, fd) != 0) {
		fprintf(stderr, "fclose_fd(35, %u) failed\n", fd);
		teardown_env(&e);
		return 1;
	}

	/* The fd is really closed: closing it again must fail. */
	if (call_close(e.iface, fd) == 0) {
		fprintf(stderr, "fclose_fd did not close fd %u\n", fd);
		teardown_env(&e);
		return 1;
	}

	/* A different method word in slot 0 is ignored. */
	if (call_open(e.iface, 34, "ADSP_LIBRARY_PATH",
		      "/persist/sensors/registry/sns_reg_version", "r",
		      &fd) != 0) {
		teardown_env(&e);
		return 1;
	}
	if (call_close_fd(e.iface, 0, fd) != 0) {
		fprintf(stderr, "fclose_fd with unexpected method word failed\n");
		teardown_env(&e);
		return 1;
	}
	if (call_close(e.iface, fd) == 0) {
		teardown_env(&e);
		return 1;
	}

	/* The fixed method stays in the table at index 35. */
	if (apps_std_interface.procs[35].def != &apps_std_fclose_fd_def) {
		teardown_env(&e);
		return 1;
	}

	teardown_env(&e);
	return 0;
}

static int test_remove_rename_args(void)
{
	struct env e;
	char path[512];
	uint32_t fd = 0;

	memset(&e, 0, sizeof(e));
	if (setup_env(&e, true))
		return 1;

	/* Create an overlay file inside the mapped-overlay registry dir. */
	if (call_open(e.iface, 19, "ADSP_LIBRARY_PATH",
		      "/persist/sensors/registry/registry/a.txt", "w",
		      &fd) != 0) {
		teardown_env(&e);
		return 1;
	}
	if (call_write(e.iface, fd, "data") != 0
	 || call_close(e.iface, fd) != 0) {
		teardown_env(&e);
		return 1;
	}

	snprintf(path, sizeof(path),
		 "%s/persist/sensors/registry/a.txt", e.overlay);
	if (access(path, F_OK) != 0) {
		fprintf(stderr, "overlay file not created at %s\n", path);
		teardown_env(&e);
		return 1;
	}

	/* frename(from, to) uses inbufs[1] and inbufs[2]. */
	if (call_rename(e.iface,
			"/persist/sensors/registry/registry/a.txt",
			"/persist/sensors/registry/registry/b.txt") != 0) {
		teardown_env(&e);
		return 1;
	}
	if (access(path, F_OK) == 0) {
		teardown_env(&e);
		return 1;
	}
	snprintf(path, sizeof(path),
		 "%s/persist/sensors/registry/b.txt", e.overlay);
	if (access(path, F_OK) != 0) {
		teardown_env(&e);
		return 1;
	}

	/* fremove(path) uses inbufs[1]. */
	if (call_remove(e.iface,
			"/persist/sensors/registry/registry/b.txt") != 0) {
		teardown_env(&e);
		return 1;
	}
	if (access(path, F_OK) == 0) {
		teardown_env(&e);
		return 1;
	}

	/* Lower-only files are refused (and logged). */
	if (call_remove(e.iface, "/persist/sensors/registry/registry/sns_reg_version")
	    != AEE_EFAILED) {
		/* parent is a mapped overlay dir; lower-only source -> -EPERM */
		fprintf(stderr, "removing lower-only file was accepted\n");
		teardown_env(&e);
		return 1;
	}

	teardown_env(&e);
	return 0;
}

int main(void)
{
	if (test_method_table())
		return 1;

	if (open_matrix(true))
		return 1;

	if (open_without_overlay())
		return 1;

	if (test_fclose_fd())
		return 1;

	if (test_remove_rename_args())
		return 1;

	return 0;
}
