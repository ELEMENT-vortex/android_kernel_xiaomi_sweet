// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: stubs de HFI de display para sweet (sdmmagpie, SDE 5.2.0 sin HFI).
 * display-driver main llama a estas funciones aunque CONFIG_MDSS_HFI esté desactivado;
 * solo se usan con IS_DISP_OP_HFI(), que en sdmmagpie nunca es cierto.
 */
#include "sde_kms.h"
#include "hfi_kms.h"

int hfi_kms_reg_client(struct drm_device *dev) { return -ENODEV; }
int hfi_kms_init(struct sde_kms *sde_kms) { return -ENODEV; }
int hfi_kms_get_catalog_data(struct hfi_kms *hfi_kms) { return -ENODEV; }
int hfi_kms_send_trace_cfg(struct hfi_kms *hfi_kms, u32 enable) { return -ENODEV; }
int hfi_kms_set_reg_dma_buffer(struct hfi_kms *hfi_kms, struct sde_reg_dma_buffer *buffer) { return -ENODEV; }
int hfi_kms_send_idle_timer_ctrl(struct hfi_kms *hfi_kms, bool timer_state) { return -ENODEV; }
