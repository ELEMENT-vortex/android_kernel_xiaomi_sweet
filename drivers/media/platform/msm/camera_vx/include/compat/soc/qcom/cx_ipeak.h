/* sweet camera_vx: cx_ipeak no existe en 6.18 (sin limitación de picos de CX). */
#ifndef _VX_SOC_QCOM_CX_IPEAK_H
#define _VX_SOC_QCOM_CX_IPEAK_H
#include <linux/err.h>
struct cx_ipeak_client;
struct device_node;
static inline struct cx_ipeak_client *cx_ipeak_register(struct device_node *np,
		const char *name) { return NULL; }
static inline void cx_ipeak_unregister(struct cx_ipeak_client *c) { }
static inline int cx_ipeak_update(struct cx_ipeak_client *c, bool vote) { return 0; }
#endif
