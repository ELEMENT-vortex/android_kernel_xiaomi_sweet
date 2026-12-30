// vx_tapa ORIGINAL DESTINO SEGUNDOS [REGISTRO]
// Mantiene ORIGINAL a la vista en DESTINO aunque después alguien monte otra cosa
// encima (el .rc del port o la capa overlay de los módulos de root). No consulta
// en bucle: el kernel avisa por /proc/self/mountinfo en cada montaje. Termina
// solo a los SEGUNDOS. ORIGINAL se abre al empezar: da igual si luego lo tapan.
//   aarch64-linux-gnu-gcc -static -O2 -s -o vx_tapa vx_tapa.c
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *reg;

static void di(const char *f, ...)
{
	char b[400], h[16];
	int n = snprintf(b, sizeof b, "vx_red618: "), fd;
	time_t t = time(NULL);
	va_list a;

	va_start(a, f);
	vsnprintf(b + n, sizeof b - n - 1, f, a);
	va_end(a);
	strcat(b, "\n");
	fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		if (write(fd, b, strlen(b)) < 0) { }
		close(fd);
	}
	if (!reg)
		return;
	fd = open(reg, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	strftime(h, sizeof h, "%H:%M:%S ", localtime(&t));
	if (write(fd, h, strlen(h)) < 0 || write(fd, b, strlen(b)) < 0) { }
	close(fd);
}

static double ahora(void)
{
	struct timespec t;

	clock_gettime(CLOCK_BOOTTIME, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int c, char **v)
{
	struct stat o, s;
	char src[32], b[4096];
	struct pollfd p;
	double fin;
	int fd, veces = 0;

	if (c < 4)
		return 2;
	reg = c > 4 ? v[4] : NULL;
	fd = open(v[1], O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &o)) {
		di("vx_tapa: %s: %s", v[1], strerror(errno));
		return 1;
	}
	snprintf(src, sizeof src, "/proc/self/fd/%d", fd);
	p.fd = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
	p.events = POLLPRI;
	if (p.fd < 0)
		return 1;
	fin = ahora() + atoi(v[3]);
	for (;;) {
		double q = fin - ahora();

		// leer antes de mirar: un montaje posterior vuelve a avisar
		lseek(p.fd, 0, SEEK_SET);
		while (read(p.fd, b, sizeof b) > 0)
			;
		if (!stat(v[2], &s) && (s.st_dev != o.st_dev || s.st_ino != o.st_ino)) {
			int r = mount(src, v[2], NULL, MS_BIND, NULL) ? errno : 0;

			if (!r && (stat(v[2], &s) || s.st_dev != o.st_dev || s.st_ino != o.st_ino))
				r = ESTALE;
			di("%s estaba tapada a los %.1f s; puesta la original (%s)", v[2],
			   ahora(), r ? strerror(r) : "bien");
			// si no se puede, o alguien insiste, no pelear sin fin
			if (r || ++veces >= 8)
				return 1;
			continue;
		}
		if (q <= 0)
			return 0;
		if (poll(&p, 1, (int)(q * 1000) + 1) < 0 && errno != EINTR)
			return 1;
	}
}
