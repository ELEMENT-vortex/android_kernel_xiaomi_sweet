/* sweet shim: ICE key setup through qseecom is disabled in phase 1. */
#ifndef __VORTEX_ICE_SHIM_H
#define __VORTEX_ICE_SHIM_H
#include <linux/errno.h>
struct request;
struct ice_data_setting;
static inline int qcom_ice_setup_ice_hw(const char *storage_type, int enable) { return -EOPNOTSUPP; }
static inline void qcom_ice_set_fde_flag(int flag) { }
#endif
