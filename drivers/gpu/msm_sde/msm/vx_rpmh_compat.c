// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: API RPMh downstream que usa sde_rsc y que el rpmh mainline de 6.18 no tiene.
 * - rpmh_write_sleep_and_wake: en mainline rpmh-rsc vuelca los votos sleep/wake solo
 *   (rpmh_flush desde el notificador de cluster idle). No-op.
 * - rpmh_mode_solver_set: el solver de RSC de display no existe en mainline. No-op;
 *   sweet funciona sin el RSC de display (el 4.14 puede vivir con qcom,sde-rsc desactivado).
 */
#include <linux/device.h>

int rpmh_write_sleep_and_wake(const struct device *dev) { return 0; }
int rpmh_mode_solver_set(const struct device *dev, bool enable) { return 0; }
