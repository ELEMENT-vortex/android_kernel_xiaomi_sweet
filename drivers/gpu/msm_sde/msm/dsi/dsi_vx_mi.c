// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: nodos que los kernels de Xiaomi añaden a /sys/class/drm/card0-DSI-1.
 *
 * thermal_hbm_disabled va siempre: lo usa el control térmico del vendor
 * también en AOSP. El resto (disp_param, doze_backlight, panel_info…) es de
 * MIUI/HyperOS y solo aparece con vortex.miui=1.
 */
#include <linux/backlight.h>
#include <linux/device.h>
#include <linux/kstrtox.h>
#include <linux/soc/qcom/vx_rom.h>
#include <linux/sysfs.h>

#include "msm_drv.h"
#include "sde_connector.h"
#include "dsi_display.h"
#include "dsi_panel.h"

static struct dsi_display *vx_mi_display(struct device *dev)
{
	struct drm_connector *conn = dev_get_drvdata(dev);
	struct dsi_display *display = conn ? to_sde_connector(conn)->display : NULL;

	return display && display->panel ? display : NULL;
}

static ssize_t thermal_hbm_disabled_show(struct device *dev,
					 struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = vx_mi_display(dev);

	return display ? sysfs_emit(buf, "%d\n", display->panel->vx_hbm_calor) : -ENODEV;
}

static ssize_t thermal_hbm_disabled_store(struct device *dev,
					  struct device_attribute *attr,
					  const char *buf, size_t count)
{
	struct dsi_display *display = vx_mi_display(dev);
	bool on;
	int rc;

	if (!display)
		return -ENODEV;
	rc = kstrtobool(buf, &on);
	if (!rc)
		rc = dsi_panel_vx_set_hbm_calor(display->panel, on);
	return rc ? rc : count;
}
static DEVICE_ATTR_RW(thermal_hbm_disabled);

static ssize_t panel_info_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = vx_mi_display(dev);

	return display ? sysfs_emit(buf, "panel_name=%s\n", display->name) : -ENODEV;
}
static DEVICE_ATTR_RO(panel_info);

static ssize_t wp_info_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", vx_rom_oled_wp);
}
static DEVICE_ATTR_RO(wp_info);

static ssize_t dynamic_fps_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = vx_mi_display(dev);
	u32 fps = 0;

	if (!display)
		return -ENODEV;
	mutex_lock(&display->display_lock);
	if (display->panel->cur_mode)
		fps = display->panel->cur_mode->timing.refresh_rate;
	mutex_unlock(&display->display_lock);
	return sysfs_emit(buf, "%u\n", fps);
}
static DEVICE_ATTR_RO(dynamic_fps);

/* Valores de MIUI: 0 nada, 1 clara, 2 tenue, 3 volver a lo normal */
static ssize_t doze_backlight_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct dsi_display *display = vx_mi_display(dev);

	if (!display)
		return -ENODEV;
	return sysfs_emit(buf, "%d\n", display->panel->vx_doze == VX_DOZE_HBM ? 1 :
				       display->panel->vx_doze == VX_DOZE_LBM ? 2 : 0);
}

static ssize_t doze_backlight_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct dsi_display *display = vx_mi_display(dev);
	int v, rc;

	if (!display)
		return -ENODEV;
	rc = kstrtoint(buf, 0, &v);
	if (!rc)
		rc = dsi_panel_vx_set_doze(display->panel, v == 1 ? VX_DOZE_HBM :
					   v == 2 ? VX_DOZE_LBM : VX_DOZE_SIN_FIJAR,
					   v == 1 || v == 2);
	return rc ? rc : count;
}
static DEVICE_ATTR_RW(doze_backlight);
static struct device_attribute dev_attr_doze_brightness =
	__ATTR(doze_brightness, 0444, doze_backlight_show, NULL);

/*
 * disp_param: cada grupo de cuatro bits es una orden distinta (dsi_panel_mi.h).
 * Aquí están las que tiene el panel del sweet; las demás no hacen nada en él,
 * tampoco con el 4.14.
 */
static ssize_t disp_param_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	/* El 4.14 devuelve lo último leído del panel, y en el sweet no lee nada */
	return 0;
}

static ssize_t disp_param_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct dsi_display *display = vx_mi_display(dev);
	struct dsi_panel *panel;
	u32 v;

	if (!display)
		return -ENODEV;
	if (kstrtou32(buf, 16, &v))
		return -EINVAL;
	panel = display->panel;

	switch (v & 0xf00) {
	case 0xe00:
		dsi_panel_vx_orden(panel, DSI_CMD_SET_VX_DIMMING_OFF);
		break;
	case 0xf00:
		dsi_panel_vx_orden(panel, DSI_CMD_SET_VX_DIMMING_ON);
		break;
	}

	switch (v & 0xf0000) {
	case 0x10000:
		dsi_panel_vx_set_hbm(panel, true);
		break;
	case 0xf0000:
		dsi_panel_vx_set_hbm(panel, false);
		break;
	case 0x40000:
		dsi_panel_vx_set_dc(panel, true);
		break;
	case 0x50000:
		dsi_panel_vx_set_dc(panel, false);
		break;
	}

	switch (v & 0xf00000) {
	case 0x600000:
		dsi_panel_vx_set_doze(panel, VX_DOZE_HBM, true);
		break;
	case 0x700000:
		dsi_panel_vx_set_doze(panel, VX_DOZE_LBM, true);
		break;
	case 0x800000:
		dsi_panel_vx_set_doze(panel, VX_DOZE_SIN_FIJAR, false);
		break;
	}

	switch (v & 0xf000000) {
	case 0x5000000:
		dsi_panel_vx_orden(panel, DSI_CMD_SET_VX_FLAT_ON);
		break;
	case 0x6000000:
		dsi_panel_vx_orden(panel, DSI_CMD_SET_VX_FLAT_OFF);
		break;
	}

	return count;
}
static DEVICE_ATTR_RW(disp_param);

static struct attribute *vx_mi_attrs[] = {
	&dev_attr_panel_info.attr,
	&dev_attr_wp_info.attr,
	&dev_attr_dynamic_fps.attr,
	&dev_attr_doze_backlight.attr,
	&dev_attr_doze_brightness.attr,
	&dev_attr_disp_param.attr,
	NULL
};
static const struct attribute_group vx_mi_group = { .attrs = vx_mi_attrs };

void dsi_display_vx_conn_sysfs(struct drm_connector *conn, bool add)
{
	if (!conn->kdev || conn->connector_type != DRM_MODE_CONNECTOR_DSI)
		return;

	if (!add) {
		if (vx_rom_miui)
			sysfs_remove_group(&conn->kdev->kobj, &vx_mi_group);
		device_remove_file(conn->kdev, &dev_attr_thermal_hbm_disabled);
		return;
	}

	if (device_create_file(conn->kdev, &dev_attr_thermal_hbm_disabled))
		DSI_WARN("sin nodo thermal_hbm_disabled\n");
	if (vx_rom_miui && sysfs_create_group(&conn->kdev->kobj, &vx_mi_group))
		DSI_WARN("sin los nodos de pantalla de MIUI\n");
}

/*
 * brightness_clone: brillo que MIUI deja escrito para quien quiera saberlo
 * (avisa con poll); no cambia el del panel.
 */
static int vx_mi_clon;

static ssize_t brightness_clone_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", vx_mi_clon);
}

static ssize_t brightness_clone_store(struct device *dev, struct device_attribute *attr,
				      const char *buf, size_t count)
{
	char *envp[] = { "SOURCE=sysfs", NULL };
	int rc = kstrtoint(buf, 0, &vx_mi_clon);

	if (rc)
		return rc;
	kobject_uevent_env(&dev->kobj, KOBJ_CHANGE, envp);
	sysfs_notify(&dev->kobj, NULL, "brightness_clone");
	return count;
}
static DEVICE_ATTR_RW(brightness_clone);

void dsi_display_vx_bl_sysfs(struct backlight_device *bl)
{
	if (vx_rom_miui && device_create_file(&bl->dev, &dev_attr_brightness_clone))
		DSI_WARN("sin nodo brightness_clone\n");
}
