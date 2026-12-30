/* sweet shim: downstream msm_ion.h (qseecom only needs ION_FLAG_CACHED). */
#ifndef __VORTEX_MSM_ION_SHIM_H
#define __VORTEX_MSM_ION_SHIM_H
#ifndef ION_FLAG_CACHED
#define ION_FLAG_CACHED 1
#endif
#endif
