/*
 * FastRPC virtual filesystem builder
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

#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "hexagonfs.h"

// These paths are relative, with a prepended '/' if missing from previous segments
#define ACDBDATA		"/acdb/"
#define DSP_LIBS		"/dsp/"
#define SENSORS_CONFIG		"/sensors/config/"
#define SENSORS_DIR		"/sensors/"
#define SENSORS_REGISTRY	"/sensors/registry/"
#define SNS_REG_CONFIG		"/sensors/sns_reg.conf"
#define SYSFS_SOCINFO		"/socinfo/"

static char *concat_paths(const char *a, const char *b, const char *c)
{
	char *res;
	size_t len;

	len = strlen(a) + strlen(b) + (c != NULL ? strlen(c) : 0) + 1;
	res = malloc(len);
	if (res == NULL)
		return NULL;

	strcpy(res, a);
	strcat(res, b);
	if (c != NULL)
		strcat(res, c);

	return res;
}

static char *strip_trailing_slash(const char *path)
{
	char *copy;
	size_t len;

	copy = strdup(path);
	if (copy == NULL)
		return NULL;

	len = strlen(copy);
	while (len > 1 && copy[len - 1] == '/')
		copy[--len] = '\0';

	return copy;
}

static struct hexagonfs_dirent *hfs_mkdir(const char *name, size_t n_ents, ...)
{
	struct hexagonfs_dirent *dir;
	struct hexagonfs_dirent **list;
	struct hexagonfs_dirent *ent;
	va_list va;
	size_t i;

	list = malloc(sizeof(struct hexagonfs_dirent *) * (n_ents + 1));
	if (list == NULL)
		return NULL;

	dir = malloc(sizeof(struct hexagonfs_dirent));
	if (dir == NULL)
		goto err_free_list;

	va_start(va, n_ents);
	for (i = 0; i < n_ents; i++) {
		ent = va_arg(va, struct hexagonfs_dirent *);
		if (ent == NULL) {
			va_end(va);
			goto err_free_dir;
		}

		list[i] = ent;
	}
	va_end(va);

	list[n_ents] = NULL;

	dir->name = name;
	dir->ops = &hexagonfs_virt_dir_ops;
	dir->u.dir = list;

	return dir;

err_free_dir:
	free(dir);
err_free_list:
	free(list);
	return NULL;
}

/*
 * Build a virtual directory with declared children backed by a mapped
 * overlay directory.  Declared children behave like hfs_mkdir() entries;
 * any other name the DSP creates in this directory lands in the overlay.
 */
static struct hexagonfs_dirent *hfs_mkdir_overlay(const char *name,
						  const char *lower,
						  const char *upper,
						  size_t n_ents, ...)
{
	struct hexagonfs_virt_overlay_dir *vdir;
	struct hexagonfs_dirent **list;
	struct hexagonfs_dirent *dir;
	struct hexagonfs_dirent *ent;
	va_list va;
	size_t i;

	vdir = calloc(1, sizeof(*vdir));
	if (vdir == NULL)
		return NULL;

	vdir->path = calloc(1, sizeof(*vdir->path));
	if (vdir->path == NULL)
		goto err_free_vdir;

	list = malloc(sizeof(struct hexagonfs_dirent *) * (n_ents + 1));
	if (list == NULL)
		goto err_free_path;

	dir = malloc(sizeof(struct hexagonfs_dirent));
	if (dir == NULL)
		goto err_free_list;

	va_start(va, n_ents);
	for (i = 0; i < n_ents; i++) {
		ent = va_arg(va, struct hexagonfs_dirent *);
		if (ent == NULL) {
			va_end(va);
			goto err_free_dir;
		}

		list[i] = ent;
	}
	va_end(va);

	list[n_ents] = NULL;

	vdir->entries = list;
	vdir->path->lower = lower;
	vdir->path->upper = upper;

	dir->name = name;
	dir->ops = &hexagonfs_virt_overlay_dir_ops;
	dir->u.overlay_dir = vdir;

	return dir;

err_free_dir:
	free(dir);
err_free_list:
	free(list);
err_free_path:
	free(vdir->path);
err_free_vdir:
	free(vdir);
	return NULL;
}

static struct hexagonfs_dirent *hfs_map(const char *name, const char *path)
{
	struct hexagonfs_dirent *file;

	file = malloc(sizeof(struct hexagonfs_dirent));
	if (file == NULL)
		return NULL;

	file->name = name;
	file->ops = &hexagonfs_mapped_ops;
	file->u.phys = path;

	return file;
}

static struct hexagonfs_dirent *hfs_map_or_empty(const char *name, const char *path)
{
	struct hexagonfs_dirent *file;

	file = malloc(sizeof(struct hexagonfs_dirent));
	if (file == NULL)
		return NULL;

	file->name = name;
	file->ops = &hexagonfs_mapped_or_empty_ops;
	file->u.phys = path;

	return file;
}

/*
 * A mapped node with an optional writable-overlay path.  Passing upper == NULL
 * gives a plain read-only node of the same type (used when -O is not given).
 */
static struct hexagonfs_dirent *hfs_map_overlay(const char *name,
						const char *lower,
						const char *upper,
						bool or_empty)
{
	struct hexagonfs_dirent *file;
	struct hexagonfs_mapped_path *path;

	file = malloc(sizeof(struct hexagonfs_dirent));
	if (file == NULL)
		return NULL;

	path = calloc(1, sizeof(struct hexagonfs_mapped_path));
	if (path == NULL) {
		free(file);
		return NULL;
	}

	path->lower = lower;
	path->upper = upper;
	path->or_empty = or_empty;

	file->name = name;
	file->ops = &hexagonfs_mapped_overlay_ops;
	file->u.mapped = path;

	return file;
}

/*
 * Construct the root directory
 *
 * TODO: Make this free()-able with reference counts
 */
struct hexagonfs_dirent *construct_root_dir(const char *prefix, const char *dsp,
					    const char *overlay)
{
	char *acdbdata, *dsp_libs, *sns_cfg, *sns_reg, *sns_reg_config, *socinfo;
	char *sns_reg_version, *sns_reg_file_list, *sns_dir_path;
	char *ovl_root = NULL, *ovl_reg = NULL, *ovl_sensors = NULL;
	char *ovl_reg_version = NULL, *ovl_reg_file_list = NULL;
	struct hexagonfs_dirent *registry_dir, *sensors_dir;
	struct hexagonfs_dirent *persist_dir, *vendor_dir, *sns_dir;

	acdbdata = concat_paths(prefix, ACDBDATA, NULL);
	sns_cfg = concat_paths(prefix, SENSORS_CONFIG, NULL);
	sns_reg = concat_paths(prefix, SENSORS_REGISTRY, NULL);
	sns_dir_path = concat_paths(prefix, SENSORS_DIR, NULL);
	sns_reg_config = concat_paths(prefix, SNS_REG_CONFIG, NULL);
	sns_reg_version = concat_paths(prefix, SENSORS_REGISTRY, "sns_reg_version");
	sns_reg_file_list = concat_paths(prefix, SENSORS_REGISTRY, "parsed_file_list.csv");
	socinfo = concat_paths(prefix, SYSFS_SOCINFO, NULL);
	dsp_libs = concat_paths(prefix, DSP_LIBS, dsp);

	/*
	 * The overlay path mirrors the primary mount point of the tree, so
	 * /persist and /mnt/vendor/persist (the same dirents) share one
	 * overlay file instead of creating one per alias.
	 */
	if (overlay != NULL) {
		ovl_root = strip_trailing_slash(overlay);
		if (ovl_root != NULL) {
			ovl_sensors = concat_paths(ovl_root, "/persist",
						   SENSORS_DIR);
			ovl_reg = concat_paths(ovl_root, "/persist",
					       SENSORS_REGISTRY);
			ovl_reg_version = concat_paths(ovl_reg, "sns_reg_version",
						       NULL);
			ovl_reg_file_list = concat_paths(ovl_reg,
							 "parsed_file_list.csv",
							 NULL);
		}
	}

	/*
	 * Every alias of the registry directory (/persist/..., /sns/...,
	 * /vendor/etc/sensors/registry and the /mnt/vendor and /system/vendor
	 * copies) points at this one directory so all of them list the same
	 * entries and share the same overlay files.  Undeclared entries (the
	 * files the sensors PD creates, like fstempfile and
	 * cam_registry_dump.txt) fall through to the same overlay directory.
	 */
	registry_dir = hfs_mkdir_overlay("registry", sns_reg, ovl_reg, 3,
			hfs_map_overlay("registry", sns_reg, ovl_reg, false),
			hfs_map_overlay("sns_reg_version", sns_reg_version,
					ovl_reg_version, true),
			hfs_map_overlay("parsed_file_list.csv", sns_reg_file_list,
					ovl_reg_file_list, true)
		);

	/*
	 * /persist/sensors and /sns/sensors share this directory (the same
	 * overlay path) and also accept undeclared files below them.
	 */
	sensors_dir = hfs_mkdir_overlay("sensors", sns_dir_path, ovl_sensors, 1,
					registry_dir);

	/*
	 * Some platforms need this in / and some need it in /mnt/vendor. Form
	 * a hard link between both locations.
	 */
	persist_dir = hfs_mkdir("persist", 1, sensors_dir);

	/*
	 * sdm845-lg-judyln (LG G7 ThinQ) has this path hardcoded in slpi.mbn
	 */
	sns_dir = hfs_mkdir("sns", 1, sensors_dir);

	/*
	 * Some platforms need vendor in / and some need it in /system. Form
	 * a hard link between both locations.
	 */
	vendor_dir = hfs_mkdir("vendor", 1,
				hfs_mkdir("etc", 2,
					hfs_mkdir("sensors", 3,
						hfs_map_or_empty("config", sns_cfg),
						registry_dir,
						hfs_map("sns_reg_config", sns_reg_config)
					),
					hfs_map("acdbdata", acdbdata)
				)
			);

	return hfs_mkdir("/", 7,
			hfs_mkdir("mnt", 1,
				hfs_mkdir("vendor", 2,
					persist_dir,
					sns_dir
				)
			),
			persist_dir,
			sns_dir,
			hfs_mkdir("sys", 1,
				hfs_mkdir("devices", 1,
					hfs_map_or_empty("soc0", socinfo)
				)
			),
			hfs_mkdir("system", 1,
				vendor_dir
			),
			hfs_mkdir("usr", 1,
				hfs_mkdir("lib", 1,
					hfs_mkdir("qcom", 1,
						hfs_map_or_empty("adsp", dsp_libs)
					)
				)
			),
			vendor_dir
		);
}
