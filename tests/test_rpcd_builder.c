// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Tests for the paths exposed by the HexagonFS builder.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hexagonrpcd/hexagonfs.h"
#include "../hexagonrpcd/rpcd_builder.h"

static struct hexagonfs_dirent *find_child(struct hexagonfs_dirent *dir,
					   const char *name)
{
	size_t i;

	if (dir == NULL || dir->ops != &hexagonfs_virt_dir_ops)
		return NULL;

	for (i = 0; dir->u.dir[i] != NULL; i++) {
		if (strcmp(dir->u.dir[i]->name, name) == 0)
			return dir->u.dir[i];
	}

	return NULL;
}

static struct hexagonfs_dirent *find_path(struct hexagonfs_dirent *root,
					  const char *path)
{
	struct hexagonfs_dirent *dir = root;
	char buf[256];
	char *save = NULL, *tok;

	strncpy(buf, path, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = '\0';

	for (tok = strtok_r(buf, "/", &save); tok != NULL;
	     tok = strtok_r(NULL, "/", &save)) {
		dir = find_child(dir, tok);
		if (dir == NULL)
			return NULL;
	}

	return dir;
}

static const char *const registry_names[] = {
	"registry",
	"sns_reg_version",
	"parsed_file_list.csv",
};

static int check_registry_dir(struct hexagonfs_dirent *dir, const char *lower,
			      const char *upper)
{
	size_t i, n_ents = 0;

	if (dir == NULL || dir->ops != &hexagonfs_virt_dir_ops)
		return 1;

	/* The array is NULL-terminated and its length matches the contents. */
	for (n_ents = 0; dir->u.dir[n_ents] != NULL; n_ents++)
		;
	if (n_ents != sizeof(registry_names) / sizeof(registry_names[0]))
		return 1;

	for (i = 0; i < n_ents; i++) {
		struct hexagonfs_dirent *ent = dir->u.dir[i];
		struct hexagonfs_mapped_path *path;
		const char *expected_lower;
		bool or_empty;

		if (strcmp(ent->name, registry_names[i]) != 0)
			return 1;

		if (ent->ops != &hexagonfs_mapped_overlay_ops)
			return 1;

		path = ent->u.mapped;
		if (path == NULL)
			return 1;

		if (i == 0) {
			expected_lower = lower;
			or_empty = false;
		} else if (i == 1) {
			expected_lower = "/test/sensors/registry/sns_reg_version";
			or_empty = true;
		} else {
			expected_lower = "/test/sensors/registry/parsed_file_list.csv";
			or_empty = true;
		}

		if (path->lower == NULL || strcmp(path->lower, expected_lower) != 0)
			return 1;

		if (path->or_empty != or_empty)
			return 1;

		if (upper == NULL) {
			if (path->upper != NULL)
				return 1;
		} else {
			char expected_upper[256];

			if (i == 0)
				snprintf(expected_upper, sizeof(expected_upper),
					 "%s/sensors/registry/", upper);
			else
				snprintf(expected_upper, sizeof(expected_upper),
					 "%s/sensors/registry/%s", upper,
					 registry_names[i]);

			if (path->upper == NULL
			 || strcmp(path->upper, expected_upper) != 0)
				return 1;
		}
	}

	return 0;
}

static int check_aliases(struct hexagonfs_dirent *root, const char *upper)
{
	static const char *const aliases[] = {
		"/persist/sensors/registry",
		"/mnt/vendor/persist/sensors/registry",
		"/sns/sensors/registry",
		"/mnt/vendor/sns/sensors/registry",
		"/vendor/etc/sensors/registry",
		"/system/vendor/etc/sensors/registry",
	};
	struct hexagonfs_dirent *shared = NULL;
	size_t i;

	for (i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
		struct hexagonfs_dirent *dir = find_path(root, aliases[i]);

		if (dir == NULL)
			return 1;

		if (shared == NULL)
			shared = dir;
		else if (dir != shared)
			return 1;

		/* /persist and /sns share the registry entries; the overlay
		 * path mirrors the primary /persist mount point. */
		if (check_registry_dir(dir, "/test/sensors/registry/",
				       upper) != 0)
			return 1;
	}

	/* The sibling config directory and sns_reg_config are still there. */
	if (find_path(root, "/vendor/etc/sensors/config") == NULL)
		return 1;
	if (find_path(root, "/vendor/etc/sensors/sns_reg_config") == NULL)
		return 1;

	return 0;
}

int main(void)
{
	struct hexagonfs_dirent *root;

	/* Without -O the registry nodes are present but have no overlay. */
	root = construct_root_dir("/test", "adsp", NULL);
	if (root == NULL)
		return 1;
	if (check_aliases(root, NULL))
		return 1;

	/* With -O every alias gets the same overlay path. */
	root = construct_root_dir("/test", "adsp", "/tmp/hrpcd-overlay/");
	if (root == NULL)
		return 1;
	if (check_aliases(root, "/tmp/hrpcd-overlay/persist"))
		return 1;

	return 0;
}
