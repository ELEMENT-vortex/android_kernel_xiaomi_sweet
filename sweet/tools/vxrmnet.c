/* vxrmnet <real> <nombre> <mux_id> [flags]: crea un enlace rmnet por rtnetlink. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <net/if.h>
#include <sys/socket.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/if_link.h>
static char buf[1024];
static struct nlmsghdr *nh = (struct nlmsghdr *)buf;
static struct rtattr *add(unsigned short t, const void *d, int l) {
	struct rtattr *a = (struct rtattr *)(buf + NLMSG_ALIGN(nh->nlmsg_len));
	a->rta_type = t; a->rta_len = RTA_LENGTH(l);
	if (l) memcpy(RTA_DATA(a), d, l);
	nh->nlmsg_len = NLMSG_ALIGN(nh->nlmsg_len) + RTA_ALIGN(a->rta_len);
	return a;
}
static void end(struct rtattr *a) { a->rta_len = (char *)buf + nh->nlmsg_len - (char *)a; }
int main(int c, char **v) {
	if (c < 4) { fprintf(stderr, "uso: %s real nombre mux [flags]\n", v[0]); return 2; }
	unsigned int real = if_nametoindex(v[1]);
	if (!real) { perror("real"); return 1; }
	unsigned short mux = atoi(v[3]);
	struct ifla_rmnet_flags fl = { c > 4 ? strtoul(v[4], 0, 0) : 0, 0xffffffff };
	nh->nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
	nh->nlmsg_type = RTM_NEWLINK;
	nh->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE | NLM_F_EXCL;
	add(IFLA_LINK, &real, 4);
	add(IFLA_IFNAME, v[2], strlen(v[2]) + 1);
	struct rtattr *li = add(IFLA_LINKINFO, 0, 0);
	add(IFLA_INFO_KIND, "rmnet", 6);
	struct rtattr *id = add(IFLA_INFO_DATA, 0, 0);
	add(IFLA_RMNET_MUX_ID, &mux, 2);
	add(IFLA_RMNET_FLAGS, &fl, sizeof(fl));
	end(id); end(li);
	int s = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
	struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
	if (sendto(s, buf, nh->nlmsg_len, 0, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("send"); return 1; }
	char r[512]; int n = recv(s, r, sizeof(r), 0);
	struct nlmsghdr *rh = (struct nlmsghdr *)r;
	if (n > 0 && rh->nlmsg_type == NLMSG_ERROR) {
		int e = ((struct nlmsgerr *)NLMSG_DATA(rh))->error;
		if (e) { fprintf(stderr, "%s: %s\n", v[2], strerror(-e)); return 1; }
	}
	printf("%s creado (mux %u)\n", v[2], mux);
	return 0;
}
