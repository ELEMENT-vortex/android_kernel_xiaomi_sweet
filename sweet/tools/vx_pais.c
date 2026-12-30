/*
 * vx_pais: país del WiFi (nl80211) sin depender de «iw».
 *   vx_pais         enseña el país que usa el kernel
 *   vx_pais reglas  y sus reglas
 *   vx_pais PE      lo cambia (como root)
 * En el 4.14 el país se lo da Android al driver de Qualcomm con una orden
 * propia; ath10k no la entiende y se quedaba en «mundial»: 5 GHz en pasivo.
 *   aarch64-linux-gnu-gcc -static -O2 -s -o vx_pais vx_pais.c
 */
#include <ctype.h>
#include <errno.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static char buf[32768];
static int fd;

static int pon(struct nlmsghdr *h, int type, const void *d, int len)
{
	struct nlattr *a = (void *)((char *)h + NLMSG_ALIGN(h->nlmsg_len));

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	memcpy((char *)a + NLA_HDRLEN, d, len);
	h->nlmsg_len = NLMSG_ALIGN(h->nlmsg_len) + NLA_ALIGN(a->nla_len);
	return 0;
}

static struct nlmsghdr *nuevo(int fam, int cmd, int flags)
{
	struct nlmsghdr *h = (void *)buf;
	struct genlmsghdr *g;

	memset(buf, 0, 512);
	h->nlmsg_type = fam;
	h->nlmsg_flags = NLM_F_REQUEST | flags;
	h->nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
	g = NLMSG_DATA(h);
	g->cmd = cmd;
	g->version = 1;
	return h;
}

/* Devuelve la longitud de la respuesta, 0 si fue un ACK o -errno */
static int pide(struct nlmsghdr *h)
{
	struct nlmsgerr *e;
	int n;

	if (send(fd, h, h->nlmsg_len, 0) < 0)
		return -errno;
	n = recv(fd, buf, sizeof(buf), 0);
	if (n < 0)
		return -errno;
	h = (void *)buf;
	if (h->nlmsg_type == NLMSG_ERROR) {
		e = NLMSG_DATA(h);
		return e->error;
	}
	return n;
}

#define RECORRE(a, ini, len) \
	for (a = (void *)(ini); (char *)a + NLA_HDRLEN <= (char *)(ini) + (len) && \
	     a->nla_len >= NLA_HDRLEN; a = (void *)((char *)a + NLA_ALIGN(a->nla_len)))
#define DATO(a) ((void *)((char *)(a) + NLA_HDRLEN))
#define TIPO(a) ((a)->nla_type & NLA_TYPE_MASK)

static int familia(void)
{
	struct nlmsghdr *h = nuevo(GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 0);
	struct nlattr *a;
	int n;

	pon(h, CTRL_ATTR_FAMILY_NAME, "nl80211", 8);
	n = pide(h);
	if (n <= 0)
		return n ? n : -ENOENT;
	RECORRE(a, buf + NLMSG_LENGTH(GENL_HDRLEN), n - NLMSG_LENGTH(GENL_HDRLEN))
		if (TIPO(a) == CTRL_ATTR_FAMILY_ID)
			return *(unsigned short *)DATO(a);
	return -ENOENT;
}

static char actual[3];

/* reglas: 0 solo el país, 1 también sus reglas, -1 sin escribir nada */
static int ver(int fam, int reglas)
{
	struct nlattr *a, *b, *c;
	int n = pide(nuevo(fam, NL80211_CMD_GET_REG, 0));

	if (n <= 0) {
		fprintf(stderr, "vx_pais: GET_REG: %s\n", strerror(-n));
		return 1;
	}
	RECORRE(a, buf + NLMSG_LENGTH(GENL_HDRLEN), n - NLMSG_LENGTH(GENL_HDRLEN)) {
		if (TIPO(a) == NL80211_ATTR_REG_ALPHA2) {
			memcpy(actual, DATO(a), 2);
			if (reglas >= 0)
				printf("%s\n", actual);
		}
		if (TIPO(a) != NL80211_ATTR_REG_RULES || reglas <= 0)
			continue;
		RECORRE(b, DATO(a), a->nla_len - NLA_HDRLEN) {
			unsigned int v[16] = { 0 };

			RECORRE(c, DATO(b), b->nla_len - NLA_HDRLEN)
				if (TIPO(c) < 16 && c->nla_len >= NLA_HDRLEN + 4)
					v[TIPO(c)] = *(unsigned int *)DATO(c);
			printf("  %u-%u MHz, ancho %u, %u dBm%s%s\n",
			       v[NL80211_ATTR_FREQ_RANGE_START] / 1000,
			       v[NL80211_ATTR_FREQ_RANGE_END] / 1000,
			       v[NL80211_ATTR_FREQ_RANGE_MAX_BW] / 1000,
			       v[NL80211_ATTR_POWER_RULE_MAX_EIRP] / 100,
			       v[NL80211_ATTR_REG_RULE_FLAGS] & NL80211_RRF_NO_IR ?
					", pasivo" : "",
			       v[NL80211_ATTR_REG_RULE_FLAGS] & NL80211_RRF_DFS ?
					", radar" : "");
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct sockaddr_nl s = { .nl_family = AF_NETLINK };
	struct nlmsghdr *h;
	char cc[3] = "";
	int fam, r;

	fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
	if (fd < 0 || bind(fd, (void *)&s, sizeof(s))) {
		perror("vx_pais: netlink");
		return 1;
	}
	fam = familia();
	if (fam < 0) {
		fprintf(stderr, "vx_pais: sin nl80211: %s\n", strerror(-fam));
		return 1;
	}
	if (argc < 2 || !strcmp(argv[1], "reglas"))
		return ver(fam, argc > 1);

	if (strlen(argv[1]) != 2) {
		fprintf(stderr, "uso: vx_pais [reglas | XX]\n");
		return 2;
	}
	cc[0] = toupper(argv[1][0]);
	cc[1] = toupper(argv[1][1]);
	h = nuevo(fam, NL80211_CMD_REQ_SET_REG, NLM_F_ACK);
	pon(h, NL80211_ATTR_REG_ALPHA2, cc, 3);
	r = pide(h);
	if (r < 0) {
		fprintf(stderr, "vx_pais: %s: %s\n", cc, strerror(-r));
		return 1;
	}
	/* El kernel lo aplica en segundo plano: se comprueba que haya cambiado */
	for (r = 0; r < 10; r++) {
		usleep(200000);
		if (!ver(fam, -1) && !strcmp(actual, cc)) {
			printf("%s\n", actual);
			return 0;
		}
	}
	fprintf(stderr, "vx_pais: el kernel sigue en %s, no acepta %s\n", actual, cc);
	return 3;
}
