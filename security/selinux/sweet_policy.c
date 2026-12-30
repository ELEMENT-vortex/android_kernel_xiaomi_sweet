// SPDX-License-Identifier: GPL-2.0-only
/*
 * Boot services for the Xiaomi Redmi Note 10 Pro (sweet): SELinux policy
 *
 * The vendor policy of the ROMs was written for msm-4.14: it has no domain for
 * the boot services (fs/sweet_boot.c) and does not label some sysfs nodes and
 * the firmware folder that this kernel uses. Add what is missing each time a
 * policy is loaded.
 *
 * The services run as "su". Every AOSP policy declares that type, but user
 * builds have no rules for it. Here it becomes permissive and only init may
 * enter it, so apps and the shell get no root from this.
 */
#define pr_fmt(fmt) "sweet_policy: " fmt

#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/sweet_boot.h>

#include "ss/avtab.h"
#include "ss/ebitmap.h"
#include "ss/policydb.h"
#include "ss/symtab.h"

#define SWEET_DOMAIN "su"

struct sweet_rule {
	const char *source, *target, *tclass;
	const char *perms;	/* separated by spaces, "*" for all */
};

static const struct sweet_rule sweet_rules[] = {
	/* init starts the services and follows them */
	{ "init", SWEET_DOMAIN, "process", "*" },
	{ "init", SWEET_DOMAIN, "dir", "*" },
	{ "init", SWEET_DOMAIN, "file", "*" },
	{ "init", SWEET_DOMAIN, "fd", "use" },

	/* replies to the services: pipes, sockets and binder calls */
	{ "domain", SWEET_DOMAIN, "process", "sigchld" },
	{ "domain", SWEET_DOMAIN, "fd", "use" },
	{ "domain", SWEET_DOMAIN, "fifo_file", "read write open getattr" },
	{ "domain", SWEET_DOMAIN, "unix_stream_socket", "read write connectto getopt getattr" },
	{ "domain", SWEET_DOMAIN, "binder", "*" },
	{ "servicemanager", SWEET_DOMAIN, "dir", "search read" },
	{ "servicemanager", SWEET_DOMAIN, "file", "open read" },
	{ "servicemanager", SWEET_DOMAIN, "process", "getattr" },
	{ "hwservicemanager", SWEET_DOMAIN, "dir", "search" },
	{ "hwservicemanager", SWEET_DOMAIN, "file", "open read" },
	{ "hwservicemanager", SWEET_DOMAIN, "process", "getattr" },
	{ "logd", SWEET_DOMAIN, "dir", "search" },
	{ "logd", SWEET_DOMAIN, "file", "read open getattr" },
	{ "logd", SWEET_DOMAIN, "process", "getattr" },
	{ "system_server", SWEET_DOMAIN, "process", "getpgid sigkill" },
	{ "netd", SWEET_DOMAIN, "tcp_socket", "read write getattr setattr getopt setopt" },
	{ "netd", SWEET_DOMAIN, "udp_socket", "read write getattr setattr getopt setopt" },
	{ "netd", SWEET_DOMAIN, "rawip_socket", "read write getattr setattr getopt setopt" },
	{ "netd", SWEET_DOMAIN, "icmp_socket", "read write getattr setattr getopt setopt" },

	/* firmware of Wi-Fi, camera, haptics and IPA, read from /dev/vxfw */
	{ "kernel", "vendor_firmware_file", "system", "firmware_load" },
	{ "kernel", "vendor_firmware_file", "file", "read open getattr map" },
	{ "kernel", "vendor_firmware_file", "dir", "search getattr" },

	/* sysfs nodes with their own label on 4.14 and a generic one here */
	{ "hal_health_default", "sysfs", "file", "read open getattr" },
	{ "hal_health_default", "sysfs", "dir", "read open search getattr" },
	/* charging while powered off: without this it powers off after 10 s */
	{ "charger_vendor", "sysfs", "file", "read open getattr" },
	{ "charger_vendor", "sysfs", "dir", "read open search getattr" },
	{ "charger", "sysfs", "file", "read open getattr" },
	{ "charger", "sysfs", "dir", "read open search getattr" },
	{ "vendor_netmgrd", "sysfs", "file", "read write open getattr" },
	{ "system_suspend", "sysfs", "file", "read open getattr" },
	{ "system_suspend", "sysfs", "dir", "read open search getattr" },
	{ "system_server", "sysfs", "file", "read open getattr" },
};

static u32 sweet_perm(struct class_datum *cls, const char *name)
{
	struct perm_datum *perm = symtab_search(&cls->permissions, name);

	if (!perm && cls->comdatum)
		perm = symtab_search(&cls->comdatum->permissions, name);
	return perm ? 1U << (perm->value - 1) : 0;
}

/* Returns the permission bits of a rule, 0 if this policy has none of them. */
static u32 sweet_perms(struct class_datum *cls, const char *list)
{
	char buf[96], *next = buf, *name;
	u32 bits = 0;

	if (!strcmp(list, "*"))
		return ~0U;
	strscpy(buf, list, sizeof(buf));
	while ((name = strsep(&next, " ")))
		bits |= sweet_perm(cls, name);
	return bits;
}

static int sweet_allow(struct policydb *p, const struct sweet_rule *r, size_t *added)
{
	struct type_datum *src = symtab_search(&p->p_types, r->source);
	struct type_datum *tgt = symtab_search(&p->p_types, r->target);
	struct class_datum *cls = symtab_search(&p->p_classes, r->tclass);
	struct avtab_datum datum = { };
	struct avtab_key key = { };
	struct avtab_node *node;
	u32 bits;

	/* not every ROM has every type or class */
	if (!src || !tgt || !cls)
		return 0;
	bits = sweet_perms(cls, r->perms);
	if (!bits)
		return 0;

	key.source_type = src->value;
	key.target_type = tgt->value;
	key.target_class = cls->value;
	key.specified = AVTAB_ALLOWED;
	node = avtab_search_node(&p->te_avtab, &key);
	if (node) {
		node->datum.u.data |= bits;
		return 1;
	}

	datum.u.data = bits;
	if (!avtab_insert_nonunique(&p->te_avtab, &key, &datum))
		return -ENOMEM;
	*added += 4 * sizeof(__le16) + sizeof(__le32);
	return 1;
}

size_t sweet_policy_fixup(struct policydb *p)
{
	struct type_datum *su = symtab_search(&p->p_types, SWEET_DOMAIN);
	size_t added = 0;
	int i, n = 0;

	if (!su || su->attribute) {
		pr_err("this policy has no type %s: boot services will not start\n", SWEET_DOMAIN);
	} else {
		/* permissive, and without a log line for each thing it does */
		if (ebitmap_set_bit(&p->permissive_map, su->value, 1) ||
		    ebitmap_set_bit(&p->neveraudit_map, su->value, 1))
			pr_err("out of memory\n");
		added += 2 * (sizeof(__le32) + sizeof(__le64));
	}

	for (i = 0; i < ARRAY_SIZE(sweet_rules); i++) {
		int ret = sweet_allow(p, &sweet_rules[i], &added);

		if (ret < 0)
			pr_err("out of memory\n");
		else
			n += ret;
	}
	pr_info("%d of %zu rules applied\n", n, ARRAY_SIZE(sweet_rules));
	return added;
}
