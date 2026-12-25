/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2026 The LineageOS Project
 */

#ifndef _DSI_DISPLAY_FEATURE_H_
#define _DSI_DISPLAY_FEATURE_H_

#include <linux/device.h>
#include <linux/types.h>

#include <drm/mi_disp.h>

struct attribute_group;
struct drm_connector;
struct dsi_display;

void dsi_display_feature_register(void);
void dsi_display_feature_unregister(void);

struct device *dsi_display_feature_get_device(void);

struct device *dsi_display_feature_create_child(const char *name,
		void *drvdata, const struct attribute_group **groups);
void dsi_display_feature_destroy_child(struct device *dev);

u32 dsi_display_feature_get_disp_id(const struct dsi_display *display);
struct dsi_display *dsi_display_feature_get_display(u32 disp_id);

int dsi_display_feature_set(u32 disp_id, u32 feature_id, s32 feature_val);
s32 dsi_display_feature_get(u32 disp_id, u32 feature_id);
int dsi_display_feature_set_doze_brightness(u32 disp_id, u32 brightness);

void dsi_display_feature_notify_state(u32 disp_id, u32 type, u32 value);

int dsi_display_feature_connector_register(struct drm_connector *connector);
void dsi_display_feature_connector_unregister(struct drm_connector *connector);

#endif /* _DSI_DISPLAY_FEATURE_H_ */
