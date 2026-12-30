/* SPDX-License-Identifier: GPL-2.0-only */
/* sweet: SDE para sweet (sdmmagpie, SDE 5.2.0) sobre ACK 6.18: SDE + DSI + RSC + rotador, sin DP/WB. */
#define CONFIG_DRM_MSM 1
#define CONFIG_DRM_MSM_SDE 1
#define CONFIG_DRM_MSM_DSI 1
#define CONFIG_DSI_PARSER 1
#define CONFIG_DRM_SDE_RSC 1
#define CONFIG_QCOM_MDSS_PLL 1
#define CONFIG_MSM_SDE_ROTATOR 1
/* El .config trae el msm mainline: quitar sus símbolos que cambian el código SDE. */
#undef CONFIG_DRM_MSM_DP
#undef CONFIG_DRM_MSM_DPU
#undef CONFIG_DRM_MSM_HDMI
#undef CONFIG_DRM_MSM_HDMI_HDCP
#undef CONFIG_DRM_MSM_MDP4
#undef CONFIG_DRM_MSM_MDP5
#undef CONFIG_DRM_MSM_GPU_STATE
#undef CONFIG_DRM_MSM_KMS_FBDEV
/* El HWC/SDM del vendor (libdrmutils, libsdmcore de 4.14) abre el DRM con drmOpen("msm_drm"). */
#define VX_DRM_DRIVER_NAME "msm_drm"
