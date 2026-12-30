/*
 * sweet vidc_vx: API msm_bus de msm-4.14 (clientes por maestro/esclavo)
 * sobre interconnect. Cada subnodo "qcom,msm-vidc,bus" del DT lleva su
 * propia propiedad interconnects; el cliente es esa ruta.
 */
#ifndef _VX_LINUX_MSM_BUS_H
#define _VX_LINUX_MSM_BUS_H
#include <linux/types.h>
#include <linux/device.h>
struct msm_bus_client_handle;
struct msm_bus_client_handle *vx_msm_bus_register(struct device *dev,
						  const char *name);
int msm_bus_scale_update_bw(struct msm_bus_client_handle *cl, u64 ab, u64 ib);
void msm_bus_scale_unregister(struct msm_bus_client_handle *cl);
#endif
