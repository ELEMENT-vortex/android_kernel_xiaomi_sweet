// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: avisos de encendido y apagado de la pantalla principal.
 *
 * sde_kms.c ya calculaba el cambio (BLANK, UNBLANK, BLANK_LP) y llamaba a
 * panel_event_notification_trigger(), pero en 6.18 esa función no existe y
 * nuestra copia la dejaba vacía. El resultado: el táctil no se enteraba de
 * la pantalla y se apagaba y encendía entero en cada suspensión.
 */
#include <linux/export.h>
#include <linux/notifier.h>
#include <linux/soc/qcom/panel_event_notifier.h>

static BLOCKING_NOTIFIER_HEAD(vx_panel_chain);

int vx_panel_event_register(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&vx_panel_chain, nb);
}
EXPORT_SYMBOL_GPL(vx_panel_event_register);

int vx_panel_event_unregister(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&vx_panel_chain, nb);
}
EXPORT_SYMBOL_GPL(vx_panel_event_unregister);

void panel_event_notification_trigger(enum panel_event_notifier_tag tag,
				      struct panel_event_notification *notification)
{
	if (tag != PANEL_EVENT_NOTIFICATION_PRIMARY || !notification)
		return;

	blocking_notifier_call_chain(&vx_panel_chain, notification->notif_type,
				     notification);
}
EXPORT_SYMBOL_GPL(panel_event_notification_trigger);
