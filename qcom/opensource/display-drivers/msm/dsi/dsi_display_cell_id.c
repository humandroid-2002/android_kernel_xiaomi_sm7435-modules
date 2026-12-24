// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2020 XiaoMi, Inc. All rights reserved.
 * Copyright (C) 2026 The LineageOS Project
 */

#include <linux/atomic.h>
#include <linux/backlight.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/kdev_t.h>
#include <linux/kstrtox.h>
#include <linux/math.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include "dsi_defs.h"
#include "dsi_display.h"
#include "dsi_panel.h"
#include "sde_connector.h"

#define DSI_DISPLAY_CELL_ID_LEN 32

static char dsi_display_cell_id[DSI_DISPLAY_CELL_ID_LEN];
module_param_string(cell_id, dsi_display_cell_id, sizeof(dsi_display_cell_id),
		0600);
MODULE_PARM_DESC(cell_id,
	"msm_drm.cell_id=<cell id> where <cell id> is the panel cell id passed by the bootloader");

static ssize_t cell_id_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	if (!dsi_display_cell_id[0])
		return -ENODATA;

	return sysfs_emit(buf, "%s\n", dsi_display_cell_id);
}
static DEVICE_ATTR_RO(cell_id);

static struct dsi_display *dsi_display_cell_id_primary(void)
{
	void *displays[MAX_DSI_ACTIVE_DISPLAY];
	struct dsi_display *display;
	int i, count;

	count = dsi_display_get_active_displays(displays, ARRAY_SIZE(displays));
	for (i = 0; i < count; i++) {
		display = displays[i];
		if (display->display_type &&
				!strcmp(display->display_type, "primary"))
			return display;
	}

	return NULL;
}

static ssize_t panel_info_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = dsi_display_cell_id_primary();
	const char *pname;
	size_t len;

	if (!display)
		return sysfs_emit(buf, "panel_name=null\n");

	/* Panel node name from the boot selection, without the config */
	if (display->boot_disp && display->boot_disp->boot_param) {
		pname = strrchr(display->boot_disp->boot_param, ',');
		if (pname) {
			pname++;
			len = strcspn(pname, ":");
			if (len)
				return sysfs_emit(buf, "panel_name=%.*s\n",
						(int)len, pname);
		}
	}

	if (!display->name)
		return sysfs_emit(buf, "panel_name=null\n");

	pname = strrchr(display->name, ',');
	return sysfs_emit(buf, "panel_name=%s\n",
			pname ? pname + 1 : display->name);
}
static DEVICE_ATTR_RO(panel_info);

static ssize_t brightness_clone_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = dsi_display_cell_id_primary();

	if (!display || !display->panel)
		return -ENODEV;

	return sysfs_emit(buf, "%u\n",
			dsi_panel_mi_get_brightness_clone(display->panel));
}

static ssize_t brightness_clone_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	struct dsi_display *display;
	struct dsi_panel *panel;
	struct sde_connector *c_conn;
	struct backlight_device *bl_device = NULL;
	u32 raw, real, max_clone, max_ui, ui;
	int rc;

	rc = kstrtou32(buf, 0, &raw);
	if (rc)
		return rc;

	display = dsi_display_cell_id_primary();
	if (!display || !display->panel)
		return -ENODEV;

	panel = display->panel;
	real = dsi_panel_mi_set_brightness_clone(panel, raw);

	max_clone = dsi_panel_mi_get_max_brightness_clone(panel);
	max_ui = panel->bl_config.brightness_max_level;

	if (!real) {
		ui = 0;
	} else if (max_clone <= 1 || max_ui <= 1) {
		ui = max_ui ? max_ui : 1;
	} else {
		if (real > max_clone)
			real = max_clone;
		ui = DIV_ROUND_CLOSEST((u64)(real - 1) * (max_ui - 1),
				max_clone - 1) + 1;
	}

	if (display->drm_conn) {
		c_conn = to_sde_connector(display->drm_conn);
		bl_device = c_conn->bl_device;
	}

	if (bl_device) {
		rc = backlight_device_set_brightness(bl_device, ui);
		if (rc)
			DSI_ERR("[%s] failed to set brightness clone %u (ui %u), rc=%d\n",
					panel->name, real, ui, rc);
	}

	sysfs_notify(&dev->kobj, NULL, "brightness_clone");

	return count;
}
static DEVICE_ATTR_RW(brightness_clone);

static ssize_t max_brightness_clone_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = dsi_display_cell_id_primary();

	if (!display || !display->panel)
		return -ENODEV;

	return sysfs_emit(buf, "%u\n",
			dsi_panel_mi_get_max_brightness_clone(display->panel));
}
static DEVICE_ATTR_RO(max_brightness_clone);

static ssize_t flatmode_check_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0\n");
}
static DEVICE_ATTR_RO(flatmode_check);

static struct attribute *dsi_display_cell_id_attrs[] = {
	&dev_attr_cell_id.attr,
	&dev_attr_panel_info.attr,
	&dev_attr_brightness_clone.attr,
	&dev_attr_max_brightness_clone.attr,
	&dev_attr_flatmode_check.attr,
	NULL,
};
ATTRIBUTE_GROUPS(dsi_display_cell_id);

static const struct class dsi_display_mi_class = {
	.name = "mi_display",
};

static struct device *dsi_display_feature_dev;
static struct device *dsi_display_cell_id_dev;
static bool dsi_display_mi_class_registered;

void dsi_display_cell_id_register(void)
{
	struct device *feature_dev, *dev;
	int rc;

	rc = class_register(&dsi_display_mi_class);
	if (rc) {
		DSI_ERR("failed to register mi_display class, rc=%d\n", rc);
		return;
	}
	dsi_display_mi_class_registered = true;

	feature_dev = device_create(&dsi_display_mi_class, NULL,
			MKDEV(0, 0), NULL, "disp_feature");
	if (IS_ERR(feature_dev)) {
		DSI_ERR("failed to create disp_feature, rc=%ld\n",
				PTR_ERR(feature_dev));
		class_unregister(&dsi_display_mi_class);
		dsi_display_mi_class_registered = false;
		return;
	}

	dev = device_create_with_groups(&dsi_display_mi_class, feature_dev,
			MKDEV(0, 0), NULL, dsi_display_cell_id_groups,
			"disp-DSI-0");
	if (IS_ERR(dev)) {
		DSI_ERR("failed to create disp-DSI-0, rc=%ld\n", PTR_ERR(dev));
		device_unregister(feature_dev);
		class_unregister(&dsi_display_mi_class);
		dsi_display_mi_class_registered = false;
		return;
	}

	dsi_display_feature_dev = feature_dev;
	dsi_display_cell_id_dev = dev;
}

void dsi_display_cell_id_unregister(void)
{
	if (dsi_display_cell_id_dev) {
		device_unregister(dsi_display_cell_id_dev);
		dsi_display_cell_id_dev = NULL;
	}

	if (dsi_display_feature_dev) {
		device_unregister(dsi_display_feature_dev);
		dsi_display_feature_dev = NULL;
	}

	if (dsi_display_mi_class_registered) {
		class_unregister(&dsi_display_mi_class);
		dsi_display_mi_class_registered = false;
	}
}
