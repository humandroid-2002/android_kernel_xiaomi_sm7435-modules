// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2026 The LineageOS Project
 */

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/bitops.h>
#include <linux/list.h>
#include <linux/minmax.h>
#include <linux/sizes.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include <drm/drm_connector.h>
#include <drm/mi_disp.h>

#include "dsi_display.h"
#include "dsi_display_feature.h"
#include "dsi_display_mi.h"
#include "dsi_panel.h"
#include "dsi_panel_mi.h"

#define DSI_FEATURE_ID_MAX	41
#define DSI_FEATURE_IO_MAX	SZ_64K

enum dsi_feature_ioctl_nr {
	DSI_FEATURE_IOCTL_VERSION = 0,
	DSI_FEATURE_IOCTL_SET_FEATURE,
	DSI_FEATURE_IOCTL_SET_DOZE_BRIGHTNESS,
	DSI_FEATURE_IOCTL_GET_DOZE_BRIGHTNESS,
	DSI_FEATURE_IOCTL_GET_PANEL_INFO,
	DSI_FEATURE_IOCTL_GET_WP_INFO,
	DSI_FEATURE_IOCTL_GET_FPS,
	DSI_FEATURE_IOCTL_REGISTER_EVENT,
	DSI_FEATURE_IOCTL_DEREGISTER_EVENT,
	DSI_FEATURE_IOCTL_WRITE_DSI_CMD,
	DSI_FEATURE_IOCTL_READ_DSI_CMD,
	DSI_FEATURE_IOCTL_GET_BRIGHTNESS,
	DSI_FEATURE_IOCTL_SET_BRIGHTNESS,
	DSI_FEATURE_IOCTL_GET_MANUFACTURER_INFO,
	DSI_FEATURE_IOCTL_SET_LOCAL_HBM,
	DSI_FEATURE_IOCTL_GET_FEATURE,
	DSI_FEATURE_IOCTL_MAX,
};

struct dsi_feature_display_state {
	struct mutex lock;
	s32 feature_val[DSI_FEATURE_ID_MAX];
	u32 doze_brightness;
	u32 local_hbm_value;
	u32 brightness;
	u32 brightness_clone;
	u32 fps;
};

struct dsi_feature_pending_event {
	struct list_head link;
	u32 offset;
	struct disp_event_resp event;
	u8 data[];
};

struct dsi_feature_client {
	struct list_head link;
	struct list_head event_list;
	wait_queue_head_t event_wait;
	struct mutex event_lock;
	struct mutex client_lock;
	unsigned long evbit[MI_DISP_MAX][BITS_TO_LONGS(MI_DISP_EVENT_MAX)];
	u32 event_space;
};

struct dsi_feature_ioctl_desc {
	unsigned int cmd;
	int (*func)(struct dsi_feature_client *client, void *data);
	const char *name;
};

static struct {
	bool registered;
	dev_t devt;
	struct cdev cdev;
	struct device *feature_dev;
	struct dsi_feature_display_state display[MI_DISP_MAX];
	spinlock_t clients_lock;
	struct list_head clients;
} dsi_feature;

static char *dsi_display_feature_devnode(const struct device *dev,
		umode_t *mode)
{
	if (mode)
		*mode = 0600;

	return kasprintf(GFP_KERNEL, "mi_display/%s", dev_name(dev));
}

static const struct class dsi_display_feature_class = {
	.name = "mi_display",
	.devnode = dsi_display_feature_devnode,
};

static bool dsi_feature_supported_id(u32 feature_id)
{
	return feature_id < DSI_FEATURE_ID_MAX;
}

struct dsi_display *dsi_display_feature_get_display(u32 disp_id)
{
	void *displays[MAX_DSI_ACTIVE_DISPLAY];
	struct dsi_display *display;
	int count, i;

	if (disp_id >= MI_DISP_MAX)
		return NULL;

	count = dsi_display_get_active_displays(displays, ARRAY_SIZE(displays));
	for (i = 0; i < count; i++) {
		display = displays[i];
		if (dsi_display_feature_get_disp_id(display) == disp_id)
			return display;
	}

	return NULL;
}

u32 dsi_display_feature_get_disp_id(const struct dsi_display *display)
{
	if (!display || !display->display_type)
		return MI_DISP_MAX;

	if (!strcmp(display->display_type, "primary"))
		return MI_DISP_PRIMARY;
	if (!strcmp(display->display_type, "secondary"))
		return MI_DISP_SECONDARY;

	return MI_DISP_MAX;
}

static struct dsi_display *dsi_display_feature_find_connector(
		struct drm_connector *connector)
{
	void *displays[MAX_DSI_ACTIVE_DISPLAY];
	struct dsi_display *display;
	int count, i;

	if (!connector)
		return NULL;

	count = dsi_display_get_active_displays(displays, ARRAY_SIZE(displays));
	for (i = 0; i < count; i++) {
		display = displays[i];
		if (display->drm_conn == connector)
			return display;
	}

	return NULL;
}

struct device *dsi_display_feature_get_device(void)
{
	return dsi_feature.feature_dev;
}

struct device *dsi_display_feature_create_child(const char *name,
		void *drvdata, const struct attribute_group **groups)
{
	if (!dsi_feature.registered || !dsi_feature.feature_dev)
		return ERR_PTR(-ENODEV);

	return device_create_with_groups(&dsi_display_feature_class,
			dsi_feature.feature_dev, MKDEV(0, 0), drvdata,
			groups, "%s", name);
}

void dsi_display_feature_destroy_child(struct device *dev)
{
	if (dev)
		device_unregister(dev);
}

static void dsi_feature_notify_event(u32 disp_id, u32 type,
		const void *payload, u32 length)
{
	struct dsi_feature_client *client;
	struct dsi_feature_pending_event *notify;
	unsigned long flags;
	u32 event_len;

	if (!dsi_feature.registered || !payload || !length ||
	    disp_id >= MI_DISP_MAX || type >= MI_DISP_EVENT_MAX)
		return;

	event_len = sizeof(*notify) + length;

	spin_lock_irqsave(&dsi_feature.clients_lock, flags);
	list_for_each_entry(client, &dsi_feature.clients, link) {
		if (!test_bit(type, client->evbit[disp_id]))
			continue;
		if (client->event_space < event_len)
			continue;

		notify = kzalloc(event_len, GFP_ATOMIC);
		if (!notify)
			continue;

		notify->offset = 0;
		notify->event.base.disp_id = disp_id;
		notify->event.base.type = type;
		notify->event.base.length =
				sizeof(struct disp_event_resp) + length;
		memcpy(notify->data, payload, length);
		client->event_space -= notify->event.base.length;
		list_add_tail(&notify->link, &client->event_list);
		wake_up_interruptible(&client->event_wait);
	}
	spin_unlock_irqrestore(&dsi_feature.clients_lock, flags);
}

void dsi_display_feature_notify_state(u32 disp_id, u32 type, u32 value)
{
	struct dsi_feature_display_state *state;

	if (!dsi_feature.registered || disp_id >= MI_DISP_MAX)
		return;

	state = &dsi_feature.display[disp_id];
	mutex_lock(&state->lock);
	if (type == MI_DISP_EVENT_BACKLIGHT)
		state->brightness = value;
	else if (type == MI_DISP_EVENT_FPS)
		state->fps = value;
	mutex_unlock(&state->lock);

	dsi_feature_notify_event(disp_id, type, &value, sizeof(value));
}

static int dsi_feature_lhbm_feature_to_nits(s32 feature_val, u32 *nits,
		u32 *local_hbm_value)
{
	switch (feature_val) {
	case LOCAL_HBM_NORMAL_WHITE_1000NIT:
	case LOCAL_HBM_HLPM_WHITE_1000NIT:
		*nits = 1000;
		*local_hbm_value = LHBM_TARGET_BRIGHTNESS_WHITE_1000NIT;
		return 0;
	case LOCAL_HBM_NORMAL_WHITE_110NIT:
	case LOCAL_HBM_HLPM_WHITE_110NIT:
		*nits = 110;
		*local_hbm_value = LHBM_TARGET_BRIGHTNESS_WHITE_110NIT;
		return 0;
	case LOCAL_HBM_NORMAL_GREEN_500NIT:
		*nits = 500;
		*local_hbm_value = LHBM_TARGET_BRIGHTNESS_GREEN_500NIT;
		return 0;
	case LOCAL_HBM_OFF_TO_NORMAL:
	case LOCAL_HBM_OFF_TO_HLPM:
	case LOCAL_HBM_OFF_TO_LLPM:
	case LOCAL_HBM_OFF_TO_NORMAL_BACKLIGHT:
	case LOCAL_HBM_OFF_TO_NORMAL_BACKLIGHT_RESTORE:
		*nits = 0;
		*local_hbm_value = LHBM_TARGET_BRIGHTNESS_OFF_FINGER_UP;
		return 0;
	default:
		return -EINVAL;
	}
}

static u32 dsi_feature_lhbm_value_to_nits(u32 value)
{
	switch (value) {
	case LHBM_TARGET_BRIGHTNESS_WHITE_1000NIT:
		return 1000;
	case LHBM_TARGET_BRIGHTNESS_WHITE_110NIT:
		return 110;
	case LHBM_TARGET_BRIGHTNESS_GREEN_500NIT:
		return 500;
	default:
		return 0;
	}
}

static s32 dsi_feature_lhbm_nits_to_feature(struct dsi_display *display,
		u32 nits)
{
	bool doze = false;

	if (nits == 0)
		return LOCAL_HBM_OFF_TO_NORMAL;

	if (display && display->panel) {
		mutex_lock(&display->panel->panel_lock);
		doze = display->panel->mi.doze_active != DSI_PANEL_MI_DOZE_OFF;
		mutex_unlock(&display->panel->panel_lock);
	}

	switch (nits) {
	case 1000:
		return doze ? LOCAL_HBM_HLPM_WHITE_1000NIT :
				LOCAL_HBM_NORMAL_WHITE_1000NIT;
	case 500:
		return LOCAL_HBM_NORMAL_GREEN_500NIT;
	case 110:
		return doze ? LOCAL_HBM_HLPM_WHITE_110NIT :
				LOCAL_HBM_NORMAL_WHITE_110NIT;
	default:
		return LOCAL_HBM_OFF_TO_NORMAL;
	}
}

static int dsi_feature_apply_lhbm(u32 disp_id, s32 feature_val,
		u32 local_hbm_value, u32 nits)
{
	struct dsi_display *display;
	struct dsi_feature_display_state *state;
	int rc;

	if (disp_id >= MI_DISP_MAX)
		return -EINVAL;

	state = &dsi_feature.display[disp_id];
	mutex_lock(&state->lock);
	state->feature_val[DISP_FEATURE_LOCAL_HBM] = feature_val;
	state->local_hbm_value = local_hbm_value;
	mutex_unlock(&state->lock);

	display = dsi_display_feature_get_display(disp_id);
	if (!display || !display->panel)
		return -ENODEV;
	if (!display->panel->mi.lhbm)
		return 0;

	if (nits != 0 && nits != 110 && nits != 500 && nits != 1000)
		return -EINVAL;

	rc = dsi_display_mi_set_lhbm_nits(display, nits);
	return rc;
}

int dsi_display_feature_set_doze_brightness(u32 disp_id, u32 brightness)
{
	struct dsi_feature_display_state *state;
	struct dsi_display *display;
	int rc = 0;

	if (disp_id >= MI_DISP_MAX || !is_support_doze_brightness(brightness))
		return -EINVAL;

	display = dsi_display_feature_get_display(disp_id);
	if (display && display->panel) {
		rc = dsi_panel_mi_set_doze_brightness(display->panel, brightness);
		if (rc && rc != -EAGAIN)
			return rc;
	}

	state = &dsi_feature.display[disp_id];
	mutex_lock(&state->lock);
	state->doze_brightness = brightness;
	state->feature_val[DISP_FEATURE_DOZE_BRIGHTNESS] = brightness;
	mutex_unlock(&state->lock);

	dsi_display_feature_notify_state(disp_id, MI_DISP_EVENT_DOZE,
			brightness);
	return 0;
}

int dsi_display_feature_set(u32 disp_id, u32 feature_id, s32 feature_val)
{
	struct dsi_feature_display_state *state;
	struct dsi_display *display;
	u32 nits, local_hbm_value;
	int rc;

	if (disp_id >= MI_DISP_MAX || !dsi_feature_supported_id(feature_id))
		return -EINVAL;

	if (feature_id == DISP_FEATURE_LOCAL_HBM) {
		rc = dsi_feature_lhbm_feature_to_nits(feature_val, &nits,
				&local_hbm_value);
		if (rc)
			return rc;
		return dsi_feature_apply_lhbm(disp_id, feature_val,
				local_hbm_value, nits);
	}

	if (feature_id == DISP_FEATURE_DOZE_BRIGHTNESS) {
		if (feature_val < 0)
			return -EINVAL;
		return dsi_display_feature_set_doze_brightness(disp_id,
				feature_val);
	}

	display = dsi_display_feature_get_display(disp_id);
	if (!display)
		return -ENODEV;

	state = &dsi_feature.display[disp_id];
	mutex_lock(&state->lock);
	state->feature_val[feature_id] = feature_val;
	mutex_unlock(&state->lock);

	return 0;
}

s32 dsi_display_feature_get(u32 disp_id, u32 feature_id)
{
	struct dsi_feature_display_state *state;
	s32 value;

	if (disp_id >= MI_DISP_MAX || !dsi_feature_supported_id(feature_id))
		return -EINVAL;

	state = &dsi_feature.display[disp_id];
	mutex_lock(&state->lock);
	value = state->feature_val[feature_id];
	mutex_unlock(&state->lock);

	return value;
}

static int dsi_feature_get_version(struct dsi_feature_client *client,
		void *data)
{
	struct disp_version *req = data;

	req->version = MI_DISP_FEATURE_VERSION;
	return 0;
}

static int dsi_feature_set_feature(struct dsi_feature_client *client,
		void *data)
{
	struct disp_feature_req *req = data;
	struct dsi_display *display;
	void *tx = NULL, *rx = NULL;
	int rc = 0;

	if (!is_support_disp_id(req->base.disp_id) ||
	    !dsi_feature_supported_id(req->feature_id))
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display)
		return -ENODEV;

	if (req->tx_len) {
		if (req->tx_len > DSI_FEATURE_IO_MAX)
			return -EINVAL;
		tx = kzalloc(req->tx_len, GFP_KERNEL);
		if (!tx)
			return -ENOMEM;
		if (copy_from_user(tx, (void __user *)(uintptr_t)req->tx_ptr,
				req->tx_len)) {
			rc = -EFAULT;
			goto out;
		}
	}

	if (req->rx_len) {
		if (req->rx_len > DSI_FEATURE_IO_MAX) {
			rc = -EINVAL;
			goto out;
		}
		rx = kzalloc(req->rx_len, GFP_KERNEL);
		if (!rx) {
			rc = -ENOMEM;
			goto out;
		}
	}

	rc = dsi_display_feature_set(req->base.disp_id, req->feature_id,
			req->feature_val);
	if (!rc && rx && req->rx_ptr &&
	    copy_to_user((void __user *)(uintptr_t)req->rx_ptr, rx,
			req->rx_len))
		rc = -EFAULT;

out:
	kfree(tx);
	kfree(rx);
	return rc;
}

static int dsi_feature_get_feature(struct dsi_feature_client *client,
		void *data)
{
	struct disp_feature_req *req = data;
	struct dsi_display *display;
	void *tx = NULL, *rx = NULL;
	s32 value;
	int rc = 0;

	if (!is_support_disp_id(req->base.disp_id) ||
	    !dsi_feature_supported_id(req->feature_id))
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display)
		return -ENODEV;

	if (req->tx_len) {
		if (req->tx_len > DSI_FEATURE_IO_MAX)
			return -EINVAL;
		tx = kzalloc(req->tx_len, GFP_KERNEL);
		if (!tx)
			return -ENOMEM;
		if (copy_from_user(tx, (void __user *)(uintptr_t)req->tx_ptr,
				req->tx_len)) {
			rc = -EFAULT;
			goto out;
		}
	}

	if (req->rx_len) {
		if (req->rx_len > DSI_FEATURE_IO_MAX) {
			rc = -EINVAL;
			goto out;
		}
		rx = kzalloc(req->rx_len, GFP_KERNEL);
		if (!rx) {
			rc = -ENOMEM;
			goto out;
		}
	}

	value = dsi_display_feature_get(req->base.disp_id, req->feature_id);
	if (value < 0) {
		rc = value;
		goto out;
	}
	req->feature_val = value;
	if (rx && req->rx_ptr &&
	    copy_to_user((void __user *)(uintptr_t)req->rx_ptr, rx,
			req->rx_len))
		rc = -EFAULT;

out:
	kfree(tx);
	kfree(rx);
	return rc;
}

static int dsi_feature_set_doze_brightness(struct dsi_feature_client *client,
		void *data)
{
	struct disp_doze_brightness_req *req = data;

	if (!is_support_disp_id(req->base.disp_id) ||
	    !is_support_doze_brightness(req->doze_brightness))
		return -EINVAL;

	return dsi_display_feature_set_doze_brightness(req->base.disp_id,
			req->doze_brightness);
}

static int dsi_feature_get_doze_brightness(struct dsi_feature_client *client,
		void *data)
{
	struct disp_doze_brightness_req *req = data;
	struct dsi_feature_display_state *state;
	u32 value;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	state = &dsi_feature.display[req->base.disp_id];
	mutex_lock(&state->lock);
	value = state->doze_brightness;
	mutex_unlock(&state->lock);
	req->doze_brightness = value;

	return 0;
}

static int dsi_feature_get_panel_info(struct dsi_feature_client *client,
		void *data)
{
	struct disp_panel_info *req = data;
	struct dsi_display *display;
	const char *pname;
	char panel_name[128];
	size_t len;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display)
		return -ENODEV;

	panel_name[0] = '\0';
	pname = NULL;
	if (display->boot_disp && display->boot_disp->boot_param) {
		pname = strrchr(display->boot_disp->boot_param, ',');
		if (pname) {
			pname++;
			len = strcspn(pname, ":");
			if (len)
				snprintf(panel_name, sizeof(panel_name),
						"panel_name=%.*s\n",
						(int)len, pname);
		}
	}
	if (!panel_name[0]) {
		if (display->name) {
			pname = strrchr(display->name, ',');
			snprintf(panel_name, sizeof(panel_name),
					"panel_name=%s\n",
					pname ? pname + 1 : display->name);
		} else {
			snprintf(panel_name, sizeof(panel_name),
					"panel_name=null\n");
		}
	}

	len = strlen(panel_name);
	if (len > req->info_len)
		len = req->info_len;
	req->info_len = strlen(panel_name);
	if (len && req->info &&
	    copy_to_user((void __user *)req->info, panel_name, len))
		return -EFAULT;

	return 0;
}

static int dsi_feature_get_wp_info(struct dsi_feature_client *client,
		void *data)
{
	struct disp_wp_info *req = data;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	req->info_len = 0;
	return 0;
}

static int dsi_feature_get_manufacturer_info(struct dsi_feature_client *client,
		void *data)
{
	struct disp_manufacturer_info_req *req = data;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	req->wp_info_len = 0;
	req->max_brightness_len = 0;
	req->manufacturer_time_len = 0;
	return 0;
}

static int dsi_feature_get_fps(struct dsi_feature_client *client, void *data)
{
	struct disp_fps_info *req = data;
	struct dsi_display *display;
	u32 fps;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display || !display->panel)
		return -ENODEV;

	mutex_lock(&display->panel->panel_lock);
	if (!display->panel->cur_mode) {
		mutex_unlock(&display->panel->panel_lock);
		return -ENODEV;
	}
	fps = display->panel->cur_mode->timing.h_skew ?
			display->panel->cur_mode->timing.h_skew :
			display->panel->cur_mode->timing.refresh_rate;
	mutex_unlock(&display->panel->panel_lock);

	req->fps = fps;
	return 0;
}

static int dsi_feature_get_brightness(struct dsi_feature_client *client,
		void *data)
{
	struct disp_brightness_req *req = data;
	struct dsi_display *display;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display || !display->panel)
		return -ENODEV;

	mutex_lock(&display->panel->panel_lock);
	req->brightness = display->panel->mi.last_bl_lvl;
	req->brightness_clone = dsi_panel_mi_get_brightness_clone(
			display->panel);
	mutex_unlock(&display->panel->panel_lock);

	return 0;
}

static int dsi_feature_set_brightness(struct dsi_feature_client *client,
		void *data)
{
	struct disp_brightness_req *req = data;
	struct dsi_display *display;
	int rc;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display || !display->panel)
		return -ENODEV;

	rc = dsi_display_set_backlight(display->drm_conn, display,
			req->brightness);
	if (rc)
		return rc;

	if (req->brightness_clone)
		dsi_panel_mi_set_brightness_clone(display->panel,
				req->brightness_clone);

	return 0;
}

static int dsi_feature_set_local_hbm(struct dsi_feature_client *client,
		void *data)
{
	struct disp_local_hbm_req *req = data;
	struct dsi_display *display;
	u32 nits, value;
	s32 feature_val;

	if (!is_support_disp_id(req->base.disp_id))
		return -EINVAL;

	value = req->local_hbm_value;
	if (value >= LHBM_TARGET_BRIGHTNESS_MAX)
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display || !display->panel)
		return -ENODEV;

	nits = dsi_feature_lhbm_value_to_nits(value);
	feature_val = dsi_feature_lhbm_nits_to_feature(display, nits);
	return dsi_feature_apply_lhbm(req->base.disp_id, feature_val,
			value, nits);
}

static int dsi_feature_register_event(struct dsi_feature_client *client,
		void *data)
{
	struct disp_event_req *req = data;
	int rc;

	rc = mutex_lock_interruptible(&client->event_lock);
	if (rc)
		return rc;

	if (!is_support_disp_id(req->base.disp_id) ||
	    !is_support_disp_event_type(req->type)) {
		mutex_unlock(&client->event_lock);
		return -EINVAL;
	}

	set_bit(req->type, client->evbit[req->base.disp_id]);
	mutex_unlock(&client->event_lock);
	return 0;
}

static int dsi_feature_deregister_event(struct dsi_feature_client *client,
		void *data)
{
	struct disp_event_req *req = data;
	int rc;

	rc = mutex_lock_interruptible(&client->event_lock);
	if (rc)
		return rc;

	if (!is_support_disp_id(req->base.disp_id) ||
	    !is_support_disp_event_type(req->type)) {
		mutex_unlock(&client->event_lock);
		return -EINVAL;
	}

	clear_bit(req->type, client->evbit[req->base.disp_id]);
	mutex_unlock(&client->event_lock);
	return 0;
}

static int dsi_feature_write_dsi_cmd(struct dsi_feature_client *client,
		void *data)
{
	struct disp_dsi_cmd_req *req = data;
	struct dsi_display *display;
	void *tx;
	int rc;

	if (!is_support_disp_id(req->base.disp_id) || !req->tx_len ||
	    req->tx_len > DSI_FEATURE_IO_MAX)
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display)
		return -ENODEV;

	tx = kzalloc(req->tx_len, GFP_KERNEL);
	if (!tx)
		return -ENOMEM;
	if (copy_from_user(tx, (void __user *)(uintptr_t)req->tx_ptr,
			req->tx_len)) {
		rc = -EFAULT;
		goto out;
	}

	rc = dsi_display_cmd_transfer(display->drm_conn, display, tx,
			req->tx_len);
out:
	kfree(tx);
	return rc;
}

static int dsi_feature_read_dsi_cmd(struct dsi_feature_client *client,
		void *data)
{
	struct disp_dsi_cmd_req *req = data;
	struct dsi_display *display;
	void *tx;
	u8 *rx;
	u32 rx_alloc;
	int rc;

	if (!is_support_disp_id(req->base.disp_id) || !req->tx_len ||
	    !req->rx_len || req->tx_len > DSI_FEATURE_IO_MAX ||
	    req->rx_len > DSI_FEATURE_IO_MAX)
		return -EINVAL;

	display = dsi_display_feature_get_display(req->base.disp_id);
	if (!display)
		return -ENODEV;

	tx = kzalloc(req->tx_len, GFP_KERNEL);
	if (!tx)
		return -ENOMEM;
	if (copy_from_user(tx, (void __user *)(uintptr_t)req->tx_ptr,
			req->tx_len)) {
		rc = -EFAULT;
		goto out_tx;
	}

	rx_alloc = ((req->rx_len + 3) >> 2) << 2;
	rx = kzalloc(rx_alloc, GFP_KERNEL);
	if (!rx) {
		rc = -ENOMEM;
		goto out_tx;
	}

	rc = dsi_display_cmd_receive(display, tx, req->tx_len, rx,
			req->rx_len, NULL);
	if (rc <= 0 || rc != req->rx_len) {
		rc = -EAGAIN;
		goto out_rx;
	}

	if (copy_to_user((void __user *)(uintptr_t)req->rx_ptr, rx,
			req->rx_len))
		rc = -EFAULT;
	else
		rc = 0;

out_rx:
	kfree(rx);
out_tx:
	kfree(tx);
	return rc;
}

static const struct dsi_feature_ioctl_desc dsi_feature_ioctls[
		DSI_FEATURE_IOCTL_MAX] = {
	[DSI_FEATURE_IOCTL_VERSION] = {
		MI_DISP_IOCTL_VERSION, dsi_feature_get_version, "VERSION" },
	[DSI_FEATURE_IOCTL_SET_FEATURE] = {
		MI_DISP_IOCTL_SET_FEATURE, dsi_feature_set_feature,
		"SET_FEATURE" },
	[DSI_FEATURE_IOCTL_SET_DOZE_BRIGHTNESS] = {
		MI_DISP_IOCTL_SET_DOZE_BRIGHTNESS,
		dsi_feature_set_doze_brightness, "SET_DOZE_BRIGHTNESS" },
	[DSI_FEATURE_IOCTL_GET_DOZE_BRIGHTNESS] = {
		MI_DISP_IOCTL_GET_DOZE_BRIGHTNESS,
		dsi_feature_get_doze_brightness, "GET_DOZE_BRIGHTNESS" },
	[DSI_FEATURE_IOCTL_GET_PANEL_INFO] = {
		MI_DISP_IOCTL_GET_PANEL_INFO, dsi_feature_get_panel_info,
		"GET_PANEL_INFO" },
	[DSI_FEATURE_IOCTL_GET_WP_INFO] = {
		MI_DISP_IOCTL_GET_WP_INFO, dsi_feature_get_wp_info,
		"GET_WP_INFO" },
	[DSI_FEATURE_IOCTL_GET_FPS] = {
		MI_DISP_IOCTL_GET_FPS, dsi_feature_get_fps, "GET_FPS" },
	[DSI_FEATURE_IOCTL_REGISTER_EVENT] = {
		MI_DISP_IOCTL_REGISTER_EVENT, dsi_feature_register_event,
		"REGISTER_EVENT" },
	[DSI_FEATURE_IOCTL_DEREGISTER_EVENT] = {
		MI_DISP_IOCTL_DEREGISTER_EVENT, dsi_feature_deregister_event,
		"DEREGISTER_EVENT" },
	[DSI_FEATURE_IOCTL_WRITE_DSI_CMD] = {
		MI_DISP_IOCTL_WRITE_DSI_CMD, dsi_feature_write_dsi_cmd,
		"WRITE_DSI_CMD" },
	[DSI_FEATURE_IOCTL_READ_DSI_CMD] = {
		MI_DISP_IOCTL_READ_DSI_CMD, dsi_feature_read_dsi_cmd,
		"READ_DSI_CMD" },
	[DSI_FEATURE_IOCTL_GET_BRIGHTNESS] = {
		MI_DISP_IOCTL_GET_BRIGHTNESS, dsi_feature_get_brightness,
		"GET_BRIGHTNESS" },
	[DSI_FEATURE_IOCTL_SET_BRIGHTNESS] = {
		MI_DISP_IOCTL_SET_BRIGHTNESS, dsi_feature_set_brightness,
		"SET_BRIGHTNESS" },
	[DSI_FEATURE_IOCTL_GET_MANUFACTURER_INFO] = {
		MI_DISP_IOCTL_GET_MANUFACTURER_INFO,
		dsi_feature_get_manufacturer_info, "GET_MANUFACTURER_INFO" },
	[DSI_FEATURE_IOCTL_SET_LOCAL_HBM] = {
		MI_DISP_IOCTL_SET_LOCAL_HBM, dsi_feature_set_local_hbm,
		"SET_LOCAL_HBM" },
	[DSI_FEATURE_IOCTL_GET_FEATURE] = {
		MI_DISP_IOCTL_GET_FEATURE, dsi_feature_get_feature,
		"GET_FEATURE" },
};

static long dsi_feature_ioctl(struct file *filp, unsigned int cmd,
		unsigned long arg)
{
	struct dsi_feature_client *client = filp->private_data;
	const struct dsi_feature_ioctl_desc *ioctl;
	char stack_kdata[128];
	void *kdata = NULL;
	unsigned int nr = _IOC_NR(cmd);
	unsigned int in_size, out_size, drv_size, ksize;
	int rc = -EINVAL;

	if (!dsi_feature.registered)
		return -ENODEV;

	if (nr >= ARRAY_SIZE(dsi_feature_ioctls))
		return -ENOTTY;

	ioctl = &dsi_feature_ioctls[nr];
	if (!ioctl->func || _IOC_TYPE(cmd) != _IOC_TYPE(ioctl->cmd) ||
	    _IOC_NR(cmd) != _IOC_NR(ioctl->cmd))
		return -ENOTTY;

	drv_size = _IOC_SIZE(ioctl->cmd);
	in_size = out_size = _IOC_SIZE(cmd);
	if ((cmd & ioctl->cmd & IOC_IN) == 0)
		in_size = 0;
	if ((cmd & ioctl->cmd & IOC_OUT) == 0)
		out_size = 0;
	ksize = max(max(in_size, out_size), drv_size);
	if (!ksize)
		return -EINVAL;

	if (ksize <= sizeof(stack_kdata))
		kdata = stack_kdata;
	else
		kdata = kzalloc(ksize, GFP_KERNEL);
	if (!kdata)
		return -ENOMEM;

	if (in_size &&
	    copy_from_user(kdata, (void __user *)arg, in_size)) {
		rc = -EFAULT;
		goto out;
	}
	if (ksize > in_size)
		memset((u8 *)kdata + in_size, 0, ksize - in_size);

	rc = ioctl->func(client, kdata);
	if (out_size &&
	    copy_to_user((void __user *)arg, kdata, out_size))
		rc = -EFAULT;
out:
	if (kdata != stack_kdata)
		kfree(kdata);
	return rc;
}

static int dsi_feature_open(struct inode *inode, struct file *filp)
{
	struct dsi_feature_client *client;

	if (!dsi_feature.registered)
		return -ENODEV;

	client = kzalloc(sizeof(*client), GFP_KERNEL);
	if (!client)
		return -ENOMEM;

	INIT_LIST_HEAD(&client->link);
	INIT_LIST_HEAD(&client->event_list);
	init_waitqueue_head(&client->event_wait);
	mutex_init(&client->event_lock);
	mutex_init(&client->client_lock);
	client->event_space = 4096;

	spin_lock(&dsi_feature.clients_lock);
	list_add_tail(&client->link, &dsi_feature.clients);
	spin_unlock(&dsi_feature.clients_lock);

	filp->private_data = client;
	return 0;
}

static int dsi_feature_release(struct inode *inode, struct file *filp)
{
	struct dsi_feature_client *client = filp->private_data;
	struct dsi_feature_pending_event *event, *tmp;
	unsigned long flags;

	if (!client)
		return 0;

	spin_lock_irqsave(&dsi_feature.clients_lock, flags);
	list_del(&client->link);
	list_for_each_entry_safe(event, tmp, &client->event_list, link) {
		list_del(&event->link);
		kfree(event);
	}
	spin_unlock_irqrestore(&dsi_feature.clients_lock, flags);

	kfree(client);
	return 0;
}

static __poll_t dsi_feature_poll(struct file *filp,
		struct poll_table_struct *wait)
{
	struct dsi_feature_client *client = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &client->event_wait, wait);
	if (!list_empty(&client->event_list))
		mask |= EPOLLIN | EPOLLRDNORM;

	return mask;
}

static ssize_t dsi_feature_read(struct file *filp, char __user *buffer,
		size_t count, loff_t *offset)
{
	struct dsi_feature_client *client = filp->private_data;
	struct dsi_feature_pending_event *event;
	unsigned long flags;
	int ret = 0;
	u32 length, copy_length;
	bool put_back;

	ret = mutex_lock_interruptible(&client->event_lock);
	if (ret)
		return ret;

	for (;;) {
		if ((size_t)ret >= count)
			break;

		event = NULL;
		spin_lock_irqsave(&dsi_feature.clients_lock, flags);
		if (!list_empty(&client->event_list)) {
			event = list_first_entry(&client->event_list,
					struct dsi_feature_pending_event, link);
			client->event_space += event->event.base.length;
			list_del(&event->link);
		}
		spin_unlock_irqrestore(&dsi_feature.clients_lock, flags);

		if (!event) {
			if (ret)
				break;
			if (filp->f_flags & O_NONBLOCK) {
				ret = -EAGAIN;
				break;
			}
			mutex_unlock(&client->event_lock);
			ret = wait_event_interruptible(client->event_wait,
					!list_empty(&client->event_list));
			if (ret)
				return ret;
			ret = mutex_lock_interruptible(&client->event_lock);
			if (ret)
				return ret;
			continue;
		}

		length = event->event.base.length;
		if (!length || event->offset >= length) {
			kfree(event);
			continue;
		}

		copy_length = length - event->offset;
		put_back = copy_length > count - ret;
		if (put_back)
			copy_length = count - ret;

		if (copy_to_user(buffer + ret,
				((u8 *)&event->event) + event->offset,
				copy_length)) {
			put_back = true;
		} else {
			ret += copy_length;
			event->offset += copy_length;
		}

		if (put_back) {
			spin_lock_irqsave(&dsi_feature.clients_lock, flags);
			client->event_space -= length;
			list_add(&event->link, &client->event_list);
			spin_unlock_irqrestore(&dsi_feature.clients_lock, flags);
			wake_up_interruptible(&client->event_wait);
			if (ret == 0)
				ret = -EFAULT;
			break;
		}

		kfree(event);
	}

	mutex_unlock(&client->event_lock);
	return ret;
}

static const struct file_operations dsi_feature_fops = {
	.owner = THIS_MODULE,
	.open = dsi_feature_open,
	.release = dsi_feature_release,
	.unlocked_ioctl = dsi_feature_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = dsi_feature_ioctl,
#endif
	.poll = dsi_feature_poll,
	.read = dsi_feature_read,
	.llseek = no_llseek,
};

static ssize_t disp_param_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct drm_connector *connector = dev_get_drvdata(dev);
	struct dsi_display *display;
	u32 disp_id;
	int i, len = 0;

	display = dsi_display_feature_find_connector(connector);
	disp_id = dsi_display_feature_get_disp_id(display);
	if (disp_id >= MI_DISP_MAX)
		return -ENODEV;

	for (i = 0; i < DSI_FEATURE_ID_MAX; i++) {
		s32 value = dsi_display_feature_get(disp_id, i);

		len += sysfs_emit_at(buf, len, "%d %d\n", i, value);
	}

	return len;
}

static ssize_t disp_param_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	struct drm_connector *connector = dev_get_drvdata(dev);
	struct dsi_display *display;
	u32 disp_id;
	int feature_id, feature_val;
	int rc;

	rc = sscanf(buf, "%d %d", &feature_id, &feature_val);
	if (rc != 2 || feature_id < 0 || feature_val < 0)
		return -EINVAL;

	display = dsi_display_feature_find_connector(connector);
	disp_id = dsi_display_feature_get_disp_id(display);
	if (disp_id >= MI_DISP_MAX)
		return -ENODEV;

	rc = dsi_display_feature_set(disp_id, feature_id, feature_val);
	return rc ? rc : count;
}
static DEVICE_ATTR_RW(disp_param);

static struct attribute *dsi_feature_connector_attrs[] = {
	&dev_attr_disp_param.attr,
	NULL,
};

static const struct attribute_group dsi_feature_connector_group = {
	.attrs = dsi_feature_connector_attrs,
};

int dsi_display_feature_connector_register(struct drm_connector *connector)
{
	struct dsi_display *display;
	int rc;

	if (!connector || !connector->kdev)
		return 0;

	display = dsi_display_feature_find_connector(connector);
	if (!display)
		return 0;

	rc = sysfs_create_group(&connector->kdev->kobj,
			&dsi_feature_connector_group);
	return rc;
}

void dsi_display_feature_connector_unregister(struct drm_connector *connector)
{
	if (!connector || !connector->kdev)
		return;

	sysfs_remove_group(&connector->kdev->kobj,
			&dsi_feature_connector_group);
}

void dsi_display_feature_register(void)
{
	int i, rc;

	if (dsi_feature.registered)
		return;

	memset(&dsi_feature, 0, sizeof(dsi_feature));
	for (i = 0; i < MI_DISP_MAX; i++) {
		mutex_init(&dsi_feature.display[i].lock);
		dsi_feature.display[i].doze_brightness = DOZE_TO_NORMAL;
	}
	spin_lock_init(&dsi_feature.clients_lock);
	INIT_LIST_HEAD(&dsi_feature.clients);

	rc = class_register(&dsi_display_feature_class);
	if (rc) {
		pr_err("mi_display: failed to register class, rc=%d\n", rc);
		return;
	}

	rc = alloc_chrdev_region(&dsi_feature.devt, 0, 1,
			"disp_feature");
	if (rc) {
		pr_err("mi_display: failed to allocate chrdev, rc=%d\n", rc);
		goto err_class;
	}

	cdev_init(&dsi_feature.cdev, &dsi_feature_fops);
	dsi_feature.cdev.owner = THIS_MODULE;
	rc = cdev_add(&dsi_feature.cdev, dsi_feature.devt, 1);
	if (rc) {
		pr_err("mi_display: failed to add cdev, rc=%d\n", rc);
		goto err_chrdev;
	}

	dsi_feature.feature_dev = device_create(&dsi_display_feature_class,
			NULL, dsi_feature.devt, NULL, "disp_feature");
	if (IS_ERR(dsi_feature.feature_dev)) {
		rc = PTR_ERR(dsi_feature.feature_dev);
		pr_err("mi_display: failed to create disp_feature, rc=%d\n", rc);
		dsi_feature.feature_dev = NULL;
		goto err_cdev;
	}

	dsi_feature.registered = true;
	return;

err_cdev:
	cdev_del(&dsi_feature.cdev);
err_chrdev:
	unregister_chrdev_region(dsi_feature.devt, 1);
err_class:
	class_unregister(&dsi_display_feature_class);
}

void dsi_display_feature_unregister(void)
{
	if (!dsi_feature.registered)
		return;

	dsi_feature.registered = false;
	if (dsi_feature.feature_dev) {
		device_unregister(dsi_feature.feature_dev);
		dsi_feature.feature_dev = NULL;
	}
	cdev_del(&dsi_feature.cdev);
	unregister_chrdev_region(dsi_feature.devt, 1);
	class_unregister(&dsi_display_feature_class);
}
