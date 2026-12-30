/* SPDX-License-Identifier: GPL-2.0 */
/*
 * sweet: VBUS del puerto USB para dwc3 en el sweet. El DT no tiene extcon y
 * el TCPM solo hace de fuente (OTG), así que nadie avisaba a dwc3 de que se
 * había quitado el cable del PC: el override de VBUS seguía puesto, el gadget
 * no veía la desconexión y la retención «vx_usb_pc» no se soltaba (el teléfono
 * no se suspendía). En 4.14 lo hacía el cargador (smb5 → extcon EXTCON_USB);
 * aquí lo hace vx_smbx con esta llamada.
 */
#ifndef __LINUX_USB_VX_DWC3_H
#define __LINUX_USB_VX_DWC3_H

#include <linux/types.h>

#if IS_REACHABLE(CONFIG_USB_DWC3_QCOM)
void vx_dwc3_qcom_vbus(bool presente);
#else
static inline void vx_dwc3_qcom_vbus(bool presente) { }
#endif

#endif /* __LINUX_USB_VX_DWC3_H */
