#ifndef _VX_SOC_QCOM_SECURE_BUFFER_H
#define _VX_SOC_QCOM_SECURE_BUFFER_H
#define VMID_HLOS 0x3
#define VMID_CP_CAMERA 0xD
#define PERM_READ 0x4
#define PERM_WRITE 0x2
#define PERM_EXEC 0x1
static inline int hyp_assign_phys(u64 addr, u64 size, u32 *src, int ns, int *dst, int *perm, int nd) { return -EOPNOTSUPP; }
#endif
