/* sweet shim: msm_bus scaling is a no-op (bandwidth votes TODO via interconnect). */
#ifndef __VORTEX_MSM_BUS_SHIM_H
#define __VORTEX_MSM_BUS_SHIM_H
#include <linux/types.h>
#include <linux/platform_device.h>
struct msm_bus_scale_pdata { int dummy; };
static inline struct msm_bus_scale_pdata *msm_bus_cl_get_pdata(struct platform_device *pdev)
{ static struct msm_bus_scale_pdata d; return &d; }
static inline u32 msm_bus_scale_register_client(struct msm_bus_scale_pdata *p) { return 1; }
static inline int msm_bus_scale_client_update_request(u32 cl, unsigned int index) { return 0; }
static inline void msm_bus_scale_unregister_client(u32 cl) { }
#endif
