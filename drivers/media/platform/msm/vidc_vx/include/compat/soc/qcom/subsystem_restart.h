/*
 * sweet vidc_vx: PIL de msm-4.14 para Venus. subsystem_get_with_fwname carga
 * <fw>.mdt en la región memory-region del nodo de vídeo con qcom_mdt_load y
 * lo arranca por TZ (PAS 9); subsystem_put lo apaga (qcom_scm_pas_shutdown).
 */
#ifndef _VX_SOC_QCOM_SUBSYSTEM_RESTART_H
#define _VX_SOC_QCOM_SUBSYSTEM_RESTART_H
#include <linux/types.h>
enum { RESET_SOC = 0, RESET_SUBSYS_COUPLED = 1 };
void *subsystem_get_with_fwname(const char *name, const char *fw_name);
void subsystem_put(void *cookie);
static inline void subsystem_crashed(const char *name) { }
static inline int subsystem_restart(const char *name) { return -EOPNOTSUPP; }
static inline void *subsystem_get(const char *name)
{ return subsystem_get_with_fwname(name, name); }
#endif
