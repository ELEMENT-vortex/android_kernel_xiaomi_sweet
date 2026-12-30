/* sweet camera_vx: socinfo de msm-4.14. sweet = SM7150 (soc_id 365) v1.0. */
#ifndef _VX_SOC_QCOM_SOCINFO_H
#define _VX_SOC_QCOM_SOCINFO_H
#include <linux/types.h>
#define SOCINFO_VERSION_MAJOR(ver) (((ver) & 0xffff0000) >> 16)
#define SOCINFO_VERSION_MINOR(ver) ((ver) & 0x0000ffff)
enum { HARDWARE_PLATFORM_UNKNOWN = 0, HARDWARE_PLATFORM_SWEET = 0x53574554,
       HARDWARE_PLATFORM_TOCO = 0x544f434f };
static inline uint32_t socinfo_get_version(void) { return 0x00010000; }
static inline uint32_t get_hw_version_platform(void) { return HARDWARE_PLATFORM_SWEET; }
#endif
