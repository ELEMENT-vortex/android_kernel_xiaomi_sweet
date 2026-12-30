/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_SWEET_BOOT_H
#define _LINUX_SWEET_BOOT_H

#include <linux/types.h>

struct policydb;

#ifdef CONFIG_SWEET_BOOT_SERVICES
/* security/selinux/sweet_policy.c: returns the bytes added to the policy image */
size_t sweet_policy_fixup(struct policydb *p);
/* fs/sweet_boot.c: called by init, with no locks held, after loading a policy */
void sweet_boot_policy_loaded(void);
#else
static inline size_t sweet_policy_fixup(struct policydb *p) { return 0; }
static inline void sweet_boot_policy_loaded(void) { }
#endif

#endif /* _LINUX_SWEET_BOOT_H */
