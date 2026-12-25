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
#include <linux/kernel.h>
#include <linux/kstrtox.h>
#include <linux/math.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/mi_disp.h>

#include "dsi_defs.h"
#include "dsi_display.h"
#include "dsi_display_feature.h"
#include "dsi_panel.h"
#include "sde_connector.h"

#define DSI_DISPLAY_CELL_ID_LEN 32
#define DSI_DISPLAY_WP_LEN 32
#define DSI_DISPLAY_MIPI_MAX 256
#define DSI_DISPLAY_MIPI_RX_MAX 64

static char dsi_display_cell_id[DSI_DISPLAY_CELL_ID_LEN];
module_param_string(cell_id, dsi_display_cell_id, sizeof(dsi_display_cell_id),
		0600);
MODULE_PARM_DESC(cell_id,
	"msm_drm.cell_id=<cell id> where <cell id> is the panel cell id passed by the bootloader");

static char dsi_display_oled_wp[DSI_DISPLAY_WP_LEN];
module_param_string(oled_wp, dsi_display_oled_wp, sizeof(dsi_display_oled_wp),
		0600);
MODULE_PARM_DESC(oled_wp,
	"msm_drm.oled_wp=<white point info of the primary panel>");

static char dsi_display_sec_oled_wp[DSI_DISPLAY_WP_LEN];
module_param_string(sec_oled_wp, dsi_display_sec_oled_wp,
		sizeof(dsi_display_sec_oled_wp), 0600);
MODULE_PARM_DESC(sec_oled_wp,
	"msm_drm.sec_oled_wp=<white point info of the secondary panel>");

static u8 dsi_display_mipi_rx[DSI_DISPLAY_MIPI_RX_MAX];
static u32 dsi_display_mipi_rx_len;
static bool dsi_display_mipi_rx_valid;

static int dsi_display_cell_id_get_disp_id(struct device *dev, u32 *disp_id)
{
	const char *name = dev_name(dev);
	u32 id;

	if (strncmp(name, "disp-DSI-", strlen("disp-DSI-")))
		return -ENODEV;
	if (kstrtou32(name + strlen("disp-DSI-"), 10, &id) || id >= MI_DISP_MAX)
		return -ENODEV;

	*disp_id = id;
	return 0;
}

static struct dsi_display *dsi_display_cell_id_get_display(struct device *dev)
{
	u32 disp_id;

	if (dsi_display_cell_id_get_disp_id(dev, &disp_id))
		return NULL;

	return dsi_display_feature_get_display(disp_id);
}

static const char *dsi_display_cell_id_panel_name(struct dsi_display *display,
		char *buf, size_t size)
{
	const char *pname;
	size_t len;

	if (display->boot_disp && display->boot_disp->boot_param) {
		pname = strrchr(display->boot_disp->boot_param, ',');
		if (pname) {
			pname++;
			len = strcspn(pname, ":");
			if (len) {
				snprintf(buf, size, "%.*s", (int)len, pname);
				return buf;
			}
		}
	}

	if (!display->name)
		return NULL;

	pname = strrchr(display->name, ',');
	snprintf(buf, size, "%s", pname ? pname + 1 : display->name);
	return buf;
}

static ssize_t cell_id_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	if (!dsi_display_cell_id[0])
		return -ENODATA;

	return sysfs_emit(buf, "%s\n", dsi_display_cell_id);
}
static DEVICE_ATTR_RO(cell_id);

static ssize_t panel_info_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = dsi_display_cell_id_get_display(dev);
	char panel_name[128];
	const char *pname;

	if (!display)
		return sysfs_emit(buf, "panel_name=null\n");

	pname = dsi_display_cell_id_panel_name(display, panel_name,
			sizeof(panel_name));
	if (!pname)
		return sysfs_emit(buf, "panel_name=null\n");

	return sysfs_emit(buf, "panel_name=%s\n", pname);
}
static DEVICE_ATTR_RO(panel_info);

static ssize_t wp_info_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	u32 disp_id;

	if (dsi_display_cell_id_get_disp_id(dev, &disp_id))
		return -ENODEV;

	if (disp_id == MI_DISP_SECONDARY)
		return sysfs_emit(buf, "%s\n", dsi_display_sec_oled_wp);

	return sysfs_emit(buf, "%s\n", dsi_display_oled_wp);
}
static DEVICE_ATTR_RO(wp_info);

static ssize_t dynamic_fps_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = dsi_display_cell_id_get_display(dev);
	u32 fps;

	if (!display || !display->panel)
		return -ENODEV;

	mutex_lock(&display->panel->panel_lock);
	if (!display->panel->cur_mode) {
		mutex_unlock(&display->panel->panel_lock);
		return sysfs_emit(buf, "null\n");
	}
	fps = display->panel->cur_mode->timing.h_skew ?
			display->panel->cur_mode->timing.h_skew :
			display->panel->cur_mode->timing.refresh_rate;
	mutex_unlock(&display->panel->panel_lock);

	return sysfs_emit(buf, "%u\n", fps);
}
static DEVICE_ATTR_RO(dynamic_fps);

static ssize_t doze_brightness_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	u32 disp_id;
	s32 value;

	if (dsi_display_cell_id_get_disp_id(dev, &disp_id))
		return -ENODEV;

	value = dsi_display_feature_get(disp_id, DISP_FEATURE_DOZE_BRIGHTNESS);
	if (value < 0)
		return value;

	return sysfs_emit(buf, "%d\n", value);
}

static ssize_t doze_brightness_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	u32 disp_id, value;
	int rc;

	if (dsi_display_cell_id_get_disp_id(dev, &disp_id))
		return -ENODEV;

	rc = kstrtou32(buf, 0, &value);
	if (rc)
		return rc;

	rc = dsi_display_feature_set_doze_brightness(disp_id, value);
	if (rc)
		return rc;

	return count;
}
static DEVICE_ATTR_RW(doze_brightness);

static ssize_t brightness_clone_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = dsi_display_cell_id_get_display(dev);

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

	display = dsi_display_cell_id_get_display(dev);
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
	struct dsi_display *display = dsi_display_cell_id_get_display(dev);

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

static ssize_t disp_param_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	u32 disp_id, i;
	s32 value;
	ssize_t len = 0;

	if (dsi_display_cell_id_get_disp_id(dev, &disp_id))
		return -ENODEV;

	len += sysfs_emit(buf, "feature name[feature id]: feature value\n");
	for (i = 0; i < DISP_FEATURE_MAX; i++) {
		value = dsi_display_feature_get(disp_id, i);
		if (value < 0)
			continue;
		len += scnprintf(buf + len, PAGE_SIZE - len,
				"%s[%02u]: %d\n",
				get_disp_feature_id_name(i), i, value);
	}

	return len;
}

static ssize_t disp_param_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	u32 disp_id, feature_id;
	s32 feature_val;
	int rc;

	if (dsi_display_cell_id_get_disp_id(dev, &disp_id))
		return -ENODEV;

	rc = sscanf(buf, "%u %d", &feature_id, &feature_val);
	if (rc != 2)
		return -EINVAL;
	if (feature_id >= DISP_FEATURE_MAX)
		return -EINVAL;

	rc = dsi_display_feature_set(disp_id, feature_id, feature_val);
	if (rc)
		return rc;

	return count;
}
static DEVICE_ATTR_RW(disp_param);

static int dsi_display_mipi_apply_speed(u8 *data, u32 len, bool lp)
{
	u32 pos = 0, tx_len;

	while (pos < len) {
		if (len - pos < 7)
			return -EINVAL;
		tx_len = (data[pos + 5] << 8) | data[pos + 6];
		if (tx_len > len - pos - 7)
			return -EINVAL;
		if (lp)
			data[pos + 3] |= MIPI_DSI_MSG_USE_LPM;
		else
			data[pos + 3] &= ~MIPI_DSI_MSG_USE_LPM;
		pos += 7 + tx_len;
	}

	return 0;
}

static ssize_t mipi_rw_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	static const char help[] =
		"\tFirst byte means write/read: 00/01 (Decimalism)\n"
		"\tSecend byte means read back bytes size (Decimalism)\n"
		"\tThird byte means LP/HS send: 00/01 (Hexadecimal)\n"
		"\tExample:\n"
		"\t\twrite:00 00 00 39 00 00 00 00 00 03 51 07 FF\n"
		"\t\tread: 01 02 00 06 01 00 00 00 00 01 52\n";
	ssize_t len = 0;
	u32 i;

	if (!dsi_display_mipi_rx_valid)
		return sysfs_emit(buf, "%s\n", help);

	for (i = 0; i < dsi_display_mipi_rx_len; i++)
		len += sysfs_emit_at(buf, len, "%s0x%02X",
				i == dsi_display_mipi_rx_len - 1 ? "" : ",",
				dsi_display_mipi_rx[i]);
	len += sysfs_emit_at(buf, len, "\n");

	return len;
}

static ssize_t mipi_rw_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	struct dsi_display *display;
	u32 vals[DSI_DISPLAY_MIPI_MAX], rw, rx_len, value, speed = 0;
	u32 len, pos, consumed = 0;
	bool is_read, lp;
	u8 data[DSI_DISPLAY_MIPI_MAX];
	int n, rc, tokens = 0;

	display = dsi_display_cell_id_get_display(dev);
	if (!display)
		return -ENODEV;

	rc = sscanf(buf, "%u%u%n", &rw, &rx_len, &consumed);
	if (rc != 2 || rw > 1 || rx_len > DSI_DISPLAY_MIPI_RX_MAX)
		return -EINVAL;
	is_read = rw;

	while (tokens < ARRAY_SIZE(vals)) {
		rc = sscanf(buf + consumed, "%x%n", &value, &n);
		if (rc != 1)
			break;
		/* %x accepts up to 0xffffffff, only whole bytes are allowed */
		if (value > 0xff)
			return -EINVAL;
		vals[tokens++] = value;
		consumed += n;
		if (!buf[consumed] || tokens == ARRAY_SIZE(vals))
			break;
	}

	pos = 0;
	if (tokens && vals[0] <= 1) {
		speed = vals[0];
		pos = 1;
	}
	if (tokens - pos < 7)
		return -EINVAL;

	len = tokens - pos;
	memcpy(data, &vals[pos], len);
	lp = !pos || speed == 0;
	rc = dsi_display_mipi_apply_speed(data, len, lp);
	if (rc)
		return rc;

	dsi_display_mipi_rx_valid = false;
	dsi_display_mipi_rx_len = 0;

	if (is_read) {
		if (!rx_len)
			return -EINVAL;
		rc = dsi_display_cmd_receive(display, (const char *)data, len,
				dsi_display_mipi_rx, rx_len, NULL);
		if (rc <= 0 || rc != rx_len)
			return -EAGAIN;
		dsi_display_mipi_rx_len = rc;
		dsi_display_mipi_rx_valid = true;
	} else {
		rc = dsi_display_cmd_transfer(display->drm_conn, display,
				(const char *)data, len);
		if (rc)
			return rc;
	}

	return count;
}
static DEVICE_ATTR_RW(mipi_rw);

static struct attribute *dsi_display_cell_id_attrs[] = {
	&dev_attr_cell_id.attr,
	&dev_attr_panel_info.attr,
	&dev_attr_wp_info.attr,
	&dev_attr_dynamic_fps.attr,
	&dev_attr_doze_brightness.attr,
	&dev_attr_brightness_clone.attr,
	&dev_attr_max_brightness_clone.attr,
	&dev_attr_flatmode_check.attr,
	&dev_attr_disp_param.attr,
	&dev_attr_mipi_rw.attr,
	NULL,
};

static struct attribute *dsi_display_cell_id_clone_attrs[] = {
	&dev_attr_brightness_clone.attr,
	&dev_attr_max_brightness_clone.attr,
	NULL,
};

static const struct attribute_group dsi_display_cell_id_primary_group = {
	.attrs = dsi_display_cell_id_attrs,
};

static const struct attribute_group dsi_display_cell_id_clone_group = {
	.attrs = dsi_display_cell_id_clone_attrs,
};

static const struct attribute_group *dsi_display_cell_id_primary_groups[] = {
	&dsi_display_cell_id_primary_group,
	NULL,
};

static const struct attribute_group *dsi_display_cell_id_clone_groups[] = {
	&dsi_display_cell_id_clone_group,
	NULL,
};

static struct device *dsi_display_cell_id_dev;
static struct device *dsi_display_cell_id_secondary_dev;

void dsi_display_cell_id_register(void)
{
	struct device *dev;

	if (dsi_display_cell_id_dev)
		return;

	dev = dsi_display_feature_create_child("disp-DSI-0", NULL,
			dsi_display_cell_id_primary_groups);
	if (IS_ERR(dev)) {
		DSI_ERR("failed to create disp-DSI-0, rc=%ld\n", PTR_ERR(dev));
		return;
	}
	dsi_display_cell_id_dev = dev;

	dev = dsi_display_feature_create_child("disp-DSI-1", NULL,
			dsi_display_cell_id_clone_groups);
	if (IS_ERR(dev)) {
		DSI_ERR("failed to create disp-DSI-1, rc=%ld\n", PTR_ERR(dev));
		return;
	}
	dsi_display_cell_id_secondary_dev = dev;
}

void dsi_display_cell_id_unregister(void)
{
	dsi_display_feature_destroy_child(dsi_display_cell_id_secondary_dev);
	dsi_display_cell_id_secondary_dev = NULL;
	dsi_display_feature_destroy_child(dsi_display_cell_id_dev);
	dsi_display_cell_id_dev = NULL;
}
