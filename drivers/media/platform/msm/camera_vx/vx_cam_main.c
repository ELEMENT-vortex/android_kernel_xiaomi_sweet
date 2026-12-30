// SPDX-License-Identifier: GPL-2.0-only
/* sweet camera_vx: generado; inicializa los subdrivers en el orden de enlace de 4.14. */
#include <linux/module.h>
#include <linux/init.h>

int __vx_mi_vx_gdsc_init(void);
int __vx_mi_wl2866d_i2c_init(void);
int __vx_mi_cam_req_mgr_init(void);
int __vx_mi_cam_sync_init(void);
int __vx_mi_cam_smmu_init_module(void);
int __vx_mi_cam_cpas_dev_init_module(void);
int __vx_mi_cam_cdm_intf_init_module(void);
int __vx_mi_cam_hw_cdm_init_module(void);
int __vx_mi_cam_ife_csid17x_init_module(void);
int __vx_mi_cam_ife_csid_lite_init_module(void);
int __vx_mi_cam_vfe_init_module(void);
int __vx_mi_cam_isp_dev_init_module(void);
int __vx_mi_cam_res_mgr_init(void);
int __vx_mi_cam_cci_init_module(void);
int __vx_mi_cam_csiphy_init_module(void);
int __vx_mi_cam_actuator_driver_init(void);
int __vx_mi_cam_sensor_driver_init(void);
int __vx_mi_cam_flash_init_module(void);
int __vx_mi_cam_eeprom_driver_init(void);
int __vx_mi_cam_ois_driver_init(void);
int __vx_mi_cam_a5_init_module(void);
int __vx_mi_cam_ipe_init_module(void);
int __vx_mi_cam_bps_init_module(void);
int __vx_mi_cam_icp_init_module(void);
int __vx_mi_cam_jpeg_enc_init_module(void);
int __vx_mi_cam_jpeg_dma_init_module(void);
int __vx_mi_cam_jpeg_dev_init_module(void);
int __vx_mi_cam_fd_hw_init_module(void);
int __vx_mi_cam_fd_dev_init_module(void);
int __vx_mi_cam_lrme_hw_init_module(void);
int __vx_mi_cam_lrme_dev_init_module(void);
int __vx_li_cam_req_mgr_late_init(void);
int __vx_li_cam_cci_late_init(void);

struct vx_cam_init { const char *name; int (*fn)(void); };

static const struct vx_cam_init vx_cam_inits[] __initconst = {
	{ "vx_gdsc_init", __vx_mi_vx_gdsc_init },
	{ "wl2866d_i2c_init", __vx_mi_wl2866d_i2c_init },
	{ "cam_req_mgr_init", __vx_mi_cam_req_mgr_init },
	{ "cam_sync_init", __vx_mi_cam_sync_init },
	{ "cam_smmu_init_module", __vx_mi_cam_smmu_init_module },
	{ "cam_cpas_dev_init_module", __vx_mi_cam_cpas_dev_init_module },
	{ "cam_cdm_intf_init_module", __vx_mi_cam_cdm_intf_init_module },
	{ "cam_hw_cdm_init_module", __vx_mi_cam_hw_cdm_init_module },
	{ "cam_ife_csid17x_init_module", __vx_mi_cam_ife_csid17x_init_module },
	{ "cam_ife_csid_lite_init_module", __vx_mi_cam_ife_csid_lite_init_module },
	{ "cam_vfe_init_module", __vx_mi_cam_vfe_init_module },
	{ "cam_isp_dev_init_module", __vx_mi_cam_isp_dev_init_module },
	{ "cam_res_mgr_init", __vx_mi_cam_res_mgr_init },
	{ "cam_cci_init_module", __vx_mi_cam_cci_init_module },
	{ "cam_csiphy_init_module", __vx_mi_cam_csiphy_init_module },
	{ "cam_actuator_driver_init", __vx_mi_cam_actuator_driver_init },
	{ "cam_sensor_driver_init", __vx_mi_cam_sensor_driver_init },
	{ "cam_flash_init_module", __vx_mi_cam_flash_init_module },
	{ "cam_eeprom_driver_init", __vx_mi_cam_eeprom_driver_init },
	{ "cam_ois_driver_init", __vx_mi_cam_ois_driver_init },
	{ "cam_a5_init_module", __vx_mi_cam_a5_init_module },
	{ "cam_ipe_init_module", __vx_mi_cam_ipe_init_module },
	{ "cam_bps_init_module", __vx_mi_cam_bps_init_module },
	{ "cam_icp_init_module", __vx_mi_cam_icp_init_module },
	{ "cam_jpeg_enc_init_module", __vx_mi_cam_jpeg_enc_init_module },
	{ "cam_jpeg_dma_init_module", __vx_mi_cam_jpeg_dma_init_module },
	{ "cam_jpeg_dev_init_module", __vx_mi_cam_jpeg_dev_init_module },
	{ "cam_fd_hw_init_module", __vx_mi_cam_fd_hw_init_module },
	{ "cam_fd_dev_init_module", __vx_mi_cam_fd_dev_init_module },
	{ "cam_lrme_hw_init_module", __vx_mi_cam_lrme_hw_init_module },
	{ "cam_lrme_dev_init_module", __vx_mi_cam_lrme_dev_init_module },
	{ "cam_req_mgr_late_init", __vx_li_cam_req_mgr_late_init },
	{ "cam_cci_late_init", __vx_li_cam_cci_late_init },
};

static int __init vx_cam_init(void)
{
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(vx_cam_inits); i++) {
		ret = vx_cam_inits[i].fn();
		if (ret)
			pr_err("camera_vx: %s -> %d\n", vx_cam_inits[i].name, ret);
	}
	return 0;
}
#undef module_init
#define module_init(fn) static initcall_t __initcall_vx = fn; int init_module(void) __copy(fn) __attribute__((alias(#fn)));
module_init(vx_cam_init);

MODULE_DESCRIPTION("sweet: driver de cámara Spectra de msm-4.14 (sweet) para 6.18");
MODULE_LICENSE("GPL v2");
MODULE_IMPORT_NS("DMA_BUF");
