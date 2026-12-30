/* vx_nas: pregunta al módem (QMI NAS por QRTR) la señal por antena y fija
 * bandas LTE de forma TEMPORAL (hasta reiniciar el módem). Necesita root.
 *   vx_nas [-s sub] ver              preferencias de red y bandas
 *   vx_nas [-s sub] ant [N] [ms]     señal total y por antena, N veces
 *   vx_nas [-s sub] lte b,b,...      permitir solo esas bandas LTE
 *   vx_nas [-s sub] modo HEX        tipos de red: 0004 2G, 0008 3G, 0010 LTE (suma)
 *   vx_nas [-s sub] redes [0|2] [4]  búsqueda de redes en hexadecimal
 *   vx_nas [-s sub] mascara HEX      reponer la máscara LTE que dio «ver»
 * No imprime identificadores de celda. Compilar:
 *   aarch64-linux-gnu-gcc -static -O2 -Wall -o vx_nas vx_nas.c */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <linux/qrtr.h>
#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif
#define NAS 3
static int s; static struct sockaddr_qrtr mod; static uint16_t txn;
static uint8_t rx[8192]; static int rxn;
static int32_t i32(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }
static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static const uint8_t *tlv(uint8_t t, int *l) {
	for (int o = 7; o + 3 <= rxn; ) { int n = u16(rx + o + 1);
		if (o + 3 + n > rxn) break;
		if (rx[o] == t) { *l = n; return rx + o + 3; } o += 3 + n; }
	*l = 0; return NULL;
}
static int busca(void) {
	struct sockaddr_qrtr me; socklen_t sl = sizeof(me); struct qrtr_ctrl_pkt p = {0};
	if (getsockname(s, (void *)&me, &sl)) return -1;
	struct sockaddr_qrtr c = { AF_QIPCRTR, me.sq_node, QRTR_PORT_CTRL };
	p.cmd = QRTR_TYPE_NEW_LOOKUP; p.server.service = NAS;
	if (sendto(s, &p, sizeof(p), 0, (void *)&c, sizeof(c)) < 0) return -1;
	struct pollfd f = { s, POLLIN, 0 };
	while (poll(&f, 1, 3000) > 0) { struct qrtr_ctrl_pkt r;
		if (recv(s, &r, sizeof(r), 0) < (int)sizeof(r)) continue;
		if (r.cmd != QRTR_TYPE_NEW_SERVER) continue;
		if (!r.server.service && !r.server.node && !r.server.port) break;
		if (r.server.service == NAS) { mod.sq_family = AF_QIPCRTR; mod.sq_node = r.server.node; mod.sq_port = r.server.port; return 0; } }
	return -1;
}
/* Devuelve el código de error QMI (0 = bien) o -1 sin respuesta */
static int plazo = 5000;
static int pide(uint16_t msg, const uint8_t *d, int n) {
	uint8_t b[512]; b[0] = 0; txn++; memcpy(b + 1, &txn, 2); memcpy(b + 3, &msg, 2); uint16_t L = n; memcpy(b + 5, &L, 2); if (n) memcpy(b + 7, d, n);
	if (sendto(s, b, 7 + n, 0, (void *)&mod, sizeof(mod)) < 0) { perror("envío"); return -1; }
	struct pollfd f = { s, POLLIN, 0 };
	while (poll(&f, 1, plazo) > 0) { struct sockaddr_qrtr q; socklen_t ql = sizeof(q);
		rxn = recvfrom(s, rx, sizeof(rx), 0, (void *)&q, &ql);
		if (rxn < 7 || q.sq_port != mod.sq_port || rx[0] != 2 || u16(rx + 1) != txn) continue;
		int l; const uint8_t *r = tlv(2, &l); return (r && l >= 4 && u16(r)) ? u16(r + 2) : 0; }
	return -1;
}
static void antena(const char *q, uint8_t t) {
	int l; const uint8_t *p = tlv(t, &l);
	if (!p || l < 21) { printf(" %s=-", q); return; }
	printf(" %s[%s pot=%.1f rsrq=%.1f rsrp=%.1f]", q, p[0] ? "on" : "off", i32(p + 1) / 10.0, i32(p + 5) / 10.0, i32(p + 13) / 10.0);
}
static void ant(void) {
	char h[16]; time_t t = time(NULL); strftime(h, sizeof h, "%H:%M:%S", localtime(&t)); printf("%s", h);
	int l, e = pide(0x004F, NULL, 0); const uint8_t *p;
	if (!e && (p = tlv(0x14, &l)) && l >= 6) printf(" LTE rssi=%d rsrq=%d rsrp=%d snr=%.1f", (int8_t)p[0], (int8_t)p[1], (int16_t)u16(p + 2), (int16_t)u16(p + 4) / 10.0);
	else if (!e && (p = tlv(0x13, &l)) && l >= 3) printf(" WCDMA rssi=%d ecio=%.1f", (int8_t)p[0], (int16_t)u16(p + 1) / -2.0);
	else printf(" señal:err=%d", e);
	e = pide(0x00AC, NULL, 0);
	if (!e && (p = tlv(0x13, &l)) && l >= 10) printf(" canal=%u ancho=%d banda=%u", u16(p + 2), i32(p + 4), u16(p + 8));
	uint8_t r[] = { 1, 1, 0, 8 }; e = pide(0x005A, r, 4);
	if (e) printf(" antenas:err=%d", e);
	else { antena("A0", 0x10); antena("A1", 0x11); antena("A2", 0x13); antena("A3", 0x14);
		if ((p = tlv(0x12, &l)) && l >= 5) printf(" TX[%s %.1f dBm]", p[0] ? "on" : "off", i32(p + 1) / 10.0); }
	printf("\n"); fflush(stdout);
}
static void ver(void) {
	int l, e = pide(0x0034, NULL, 0); const uint8_t *p; if (e) { printf("preferencias: err=%d\n", e); return; }
	if ((p = tlv(0x11, &l)) && l >= 2) printf("modo=0x%04x\n", u16(p));
	if ((p = tlv(0x12, &l)) && l >= 8) printf("bandas2g3g=0x%016llx\n", (unsigned long long)u64(p));
	if ((p = tlv(0x15, &l)) && l >= 8) { uint64_t m = u64(p); printf("mascara_lte=0x%016llx bandas:", (unsigned long long)m); for (int i = 0; i < 64; i++) if (m >> i & 1) printf(" %d", i + 1); printf("\n"); }
	if ((p = tlv(0x23, &l)) && l >= 32) printf("lte_ext=%016llx %016llx %016llx %016llx\n", (unsigned long long)u64(p), (unsigned long long)u64(p + 8), (unsigned long long)u64(p + 16), (unsigned long long)u64(p + 24));
}
/* Búsqueda de redes del módem (tipo: 0 operadores, 2 celdas LTE por PCI). Vuelca
 * los TLV en hexadecimal; corta los datos mientras dura. */
static void busca_redes(int tipo, int redes) {
	uint8_t d[11] = { 0x10, 1, 0, redes, 0x11, 4, 0, tipo, 0, 0, 0 }; plazo = 240000;
	time_t t0 = time(NULL); int e = pide(0x0021, d, 11); printf("búsqueda tipo %d: err=%d en %ld s, %d bytes\n", tipo, e, (long)(time(NULL) - t0), rxn); plazo = 5000;
	for (int o = 7; o + 3 <= rxn; ) { int n = u16(rx + o + 1); printf("TLV %02x (%d):", rx[o], n); for (int k = 0; k < n && o + 3 + k < rxn; k++) printf(" %02x", rx[o + 3 + k]); printf("\n"); o += 3 + n; }
}
static int pon(uint64_t m) {
	uint8_t d[15] = { 0x15, 8, 0 }; memcpy(d + 3, &m, 8); d[11] = 0x17; d[12] = 1; d[13] = 0; d[14] = 0;
	int e = pide(0x0033, d, 15); printf("máscara 0x%016llx temporal: %s (%d)\n", (unsigned long long)m, e ? "ERROR" : "ok", e); return e;
}
static int modo(uint16_t m) {
	uint8_t d[9] = { 0x11, 2, 0, m & 255, m >> 8, 0x17, 1, 0, 0 };
	int e = pide(0x0033, d, 9); printf("modo 0x%04x temporal: %s (%d)\n", m, e ? "ERROR" : "ok", e); return e;
}
int main(int c, char **v) {
	int sub = 0, i = 1; if (c > 2 && !strcmp(v[1], "-s")) { sub = atoi(v[2]); i = 3; }
	const char *o = i < c ? v[i] : "ver"; s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
	if (s < 0) { perror("qrtr"); return 1; }
	if (busca()) { fprintf(stderr, "el módem no ofrece NAS (%s)\n", strerror(errno)); return 1; }
	uint8_t b[] = { 1, 1, 0, sub }; int e = pide(0x0045, b, 4); if (e) printf("elegir SIM %d: err=%d\n", sub, e);
	if (!strcmp(o, "ver")) ver();
	else if (!strcmp(o, "ant")) { int n = i + 1 < c ? atoi(v[i + 1]) : 1, ms = i + 2 < c ? atoi(v[i + 2]) : 1000; while (n-- > 0) { ant(); if (n) usleep(ms * 1000); } }
	else if (!strcmp(o, "lte") && i + 1 < c) { uint64_t m = 0; for (char *t = strtok(v[i + 1], ","); t; t = strtok(NULL, ",")) { int x = atoi(t); if (x > 0 && x < 65) m |= 1ULL << (x - 1); } if (!m) return 1; return pon(m); }
	else if (!strcmp(o, "mascara") && i + 1 < c) { uint64_t m = strtoull(v[i + 1], NULL, 16); if (!m) return 1; return pon(m); }
	else if (!strcmp(o, "modo") && i + 1 < c) { uint16_t m = strtoul(v[i + 1], NULL, 16); if (!m) return 1; return modo(m); }
	else if (!strcmp(o, "redes")) busca_redes(i + 1 < c ? atoi(v[i + 1]) : 0, i + 2 < c ? atoi(v[i + 2]) : 4);
	else { fprintf(stderr, "uso: vx_nas [-s sub] ver|ant [N] [ms]|lte b,b|mascara HEX\n"); return 1; }
	return 0;
}
