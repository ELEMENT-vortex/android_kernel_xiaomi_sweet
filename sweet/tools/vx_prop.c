// vx_prop NOMBRE VALOR: cambia una propiedad «ro.» que ya existe, escribiendo
// en su área compartida (/dev/__properties__), como hace resetprop.
//
// Para qué: las ROM pensadas para un kernel 4.14 fijan
// ro.bpf.kver_override=5.10.239 en build.prop. Con el 6.18, el cargador BPF y
// netd eligen los programas de un 5.10 y netd1shot aborta (reinicio en bucle).
// El adb_debug.prop del ramdisk lo corrige, pero solo si init lo carga y ningún
// otro build.prop manda después; esto no depende de ello.
//
// Salida: 0 = cambiada o ya estaba; 1 = no existe; 2 = no se pudo.
// No crea propiedades y no escribe si la estructura no cuadra.
#include <dirent.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAGIA 0x504f5250u	/* «PROP» */
#define VALOR_MAX 92
#define LARGA (1u << 16)	/* valor largo: va fuera de la estructura */
#define CABECERA 128

struct info { _Atomic uint32_t serie; char valor[VALOR_MAX]; char nombre[]; };

static int cambia(char *m, size_t n, const char *nombre, const char *nuevo)
{
	size_t ln = strlen(nombre) + 1, lv = strlen(nuevo), i;
	int r = 1;

	for (i = CABECERA + sizeof(struct info); i + ln <= n; i += 4) {
		struct info *p;
		uint32_t s, largo;

		if (memcmp(m + i, nombre, ln))
			continue;
		p = (struct info *)(m + i - sizeof(struct info));
		s = atomic_load(&p->serie);
		largo = s >> 24;
		if ((s & (LARGA | 1)) || largo >= VALOR_MAX ||
		    strnlen(p->valor, VALOR_MAX) != largo)
			continue;	/* es solo texto, no una propiedad */
		if (!strcmp(p->valor, nuevo)) {
			printf("%s ya era %s\n", nombre, nuevo);
			r = 0;
			continue;
		}
		printf("%s: %.*s -> %s\n", nombre, (int)largo, &p->valor[0], nuevo);
		atomic_store(&p->serie, s | 1);
		atomic_thread_fence(memory_order_seq_cst);
		memset(p->valor, 0, VALOR_MAX);
		memcpy(p->valor, nuevo, lv);
		atomic_thread_fence(memory_order_seq_cst);
		atomic_store(&p->serie, (uint32_t)lv << 24 | ((s + 2) & 0xfffe));
		r = 0;
	}
	return r;
}

int main(int c, char **v)
{
	const char *dir = getenv("VX_PROPS") ? getenv("VX_PROPS") : "/dev/__properties__";
	struct dirent *e;
	int r = 1;
	DIR *d;

	if (c != 3 || strncmp(v[1], "ro.", 3) || strlen(v[2]) >= VALOR_MAX) {
		fprintf(stderr, "uso: vx_prop ro.NOMBRE VALOR\n");
		return 2;
	}
	d = opendir(dir);
	if (!d) {
		perror(dir);
		return 2;
	}
	while ((e = readdir(d))) {
		struct stat st;
		char *m;
		int f, x;

		if (e->d_name[0] == '.' ||
		    (f = openat(dirfd(d), e->d_name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)) < 0)
			continue;
		if (fstat(f, &st) || !S_ISREG(st.st_mode) || st.st_size < 4096) {
			close(f);
			continue;
		}
		m = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0);
		close(f);
		if (m == MAP_FAILED)
			continue;
		x = ((uint32_t *)m)[2] == MAGIA && memmem(m, st.st_size, v[1], strlen(v[1]) + 1);
		munmap(m, st.st_size);
		if (!x)
			continue;
		f = openat(dirfd(d), e->d_name, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
		m = f < 0 ? MAP_FAILED : mmap(NULL, st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
		if (m == MAP_FAILED) {
			perror(e->d_name);
			return 2;
		}
		if (!cambia(m, st.st_size, v[1], v[2]))
			r = 0;
		munmap(m, st.st_size);
		close(f);
	}
	closedir(d);
	if (r)
		printf("%s no existe\n", v[1]);
	return r;
}
