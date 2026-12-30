/*
 * sweet camera_vx: API msm_bus de msm-4.14 sobre interconnect.
 * Cada nodo de cliente del DT (qcom,msm-bus,name + vectors-KBps) se
 * resuelve como una ruta interconnect del mismo nombre en el dispositivo
 * (interconnect-names). ab/ib en bytes/s, como en msm_bus.
 */
#ifndef _VX_LINUX_MSM_BUS_H
#define _VX_LINUX_MSM_BUS_H
#include <linux/types.h>
#include <linux/platform_device.h>
#include <linux/of.h>
struct msm_bus_vectors {
	int src;
	int dst;
	u64 ab;
	u64 ib;
};
struct msm_bus_paths {
	int num_paths;
	struct msm_bus_vectors *vectors;
};
struct msm_bus_scale_pdata {
	struct msm_bus_paths *usecase;
	int num_usecases;
	const char *name;
	unsigned int active_only;
	/* sweet */
	struct device *dev;
};
struct msm_bus_scale_pdata *msm_bus_pdata_from_node(struct platform_device *pdev,
						    struct device_node *of_node);
void msm_bus_cl_clear_pdata(struct msm_bus_scale_pdata *pdata);
uint32_t msm_bus_scale_register_client(struct msm_bus_scale_pdata *pdata);
int msm_bus_scale_client_update_request(uint32_t cl, unsigned int index);
void msm_bus_scale_unregister_client(uint32_t cl);
#endif
