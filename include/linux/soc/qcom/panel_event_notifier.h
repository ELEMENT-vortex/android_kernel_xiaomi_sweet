/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Avisos de encendido y apagado de la pantalla (msm_drm → táctil y demás).
 * Misma interfaz que usa sde_kms.c en los kernels de Qualcomm; la lista vive
 * en el kernel porque msm_drm es un módulo y el driver táctil no.
 */
#ifndef _VX_PANEL_EVENT_NOTIFIER_H_
#define _VX_PANEL_EVENT_NOTIFIER_H_

#include <linux/types.h>

struct notifier_block;

enum panel_event_notifier_tag {
	PANEL_EVENT_NOTIFICATION_NONE,
	PANEL_EVENT_NOTIFICATION_PRIMARY,
	PANEL_EVENT_NOTIFICATION_SECONDARY,
	PANEL_EVENT_NOTIFICATION_MAX
};

enum panel_event_notifier_client {
	PANEL_EVENT_NOTIFIER_CLIENT_PRIMARY_TOUCH,
	PANEL_EVENT_NOTIFIER_CLIENT_SECONDARY_TOUCH,
	PANEL_EVENT_NOTIFIER_CLIENT_ECM,
	PANEL_EVENT_NOTIFIER_CLIENT_MAX
};

enum panel_event_notification_type {
	DRM_PANEL_EVENT_NONE,
	DRM_PANEL_EVENT_BLANK,
	DRM_PANEL_EVENT_UNBLANK,
	DRM_PANEL_EVENT_BLANK_LP,
	DRM_PANEL_EVENT_FPS_CHANGE,
	DRM_PANEL_EVENT_MAX
};

struct panel_event_notification_data {
	int old_fps;
	int new_fps;
	bool early_trigger;
};

struct panel_event_notification {
	enum panel_event_notification_type notif_type;
	void *panel;
	struct panel_event_notification_data notif_data;
};

/*
 * Solo llegan los avisos de la pantalla principal: action es el
 * panel_event_notification_type y data, la notificación completa. Se llama
 * desde el hilo del commit de DRM: puede dormir, pero no debe entretenerse.
 */
int vx_panel_event_register(struct notifier_block *nb);
int vx_panel_event_unregister(struct notifier_block *nb);

void panel_event_notification_trigger(enum panel_event_notifier_tag tag,
				      struct panel_event_notification *notification);

#endif
