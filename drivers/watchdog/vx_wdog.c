// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: guardián de bloqueos del sweet, como msm_watchdog_v2 del 4.14.
 *
 * Cada núcleo cuenta sus tics («latido»). El primero que ve a otro despierto y 1,5 s
 * sin latir apunta quién es y por dónde iba, pasa sus tareas a los demás y lo guarda
 * en disco. Si son varios a la vez, reinicia ya: el colgado tiene cogido un cerrojo que
 * usan todos y los demás van cayendo detrás. Los que esperan ese cerrojo también miran,
 * por si no queda ningún otro.
 *
 * Además, cada 15 s un hilo de tiempo real pregunta a todos los núcleos despiertos y
 * alimenta el contador. Si a los 20 s de la última comida alguno sigue sin
 * contestar, reinicia el kernel. Lo hace el primero que pueda:
 *   - el hilo, que nunca corre en los núcleos 0 y 1;
 *   - el aviso («bark») del contador, que se atiende en el núcleo 1;
 *   - cualquier otro núcleo, en el temporizador de 4 s que ya tiene cada uno;
 *   - y si ninguno responde, a los 26 s muerde el contador, sin ayuda del kernel.
 *
 * Con un núcleo colgado el reinicio no pasa por la zona segura (PSCI), que puede
 * ser la que no contesta: se suelta PS_HOLD, como hace siempre el 4.14.
 *
 * También apunta los fallos del kernel (pánico), que reinician al instante. Entonces solo
 * queda un núcleo trabajando y los demás, ya parados, vigilan que llegue a reiniciar: si
 * se atasca por el camino, lo hacen ellos.
 *
 * Y deja una huella en el PMIC, que no se borra al reiniciar: el arranque siguiente dice
 * cómo acabó este, aunque no diera tiempo a escribir nada en el disco.
 *
 * qcom-wdt (el de Linux) usa el mismo contador, pero solo lo alimenta: un
 * núcleo colgado pasaría inadvertido. Los volcados de memoria del 4.14 no se
 * portan: son para las herramientas de Qualcomm.
 */
#include <linux/context_tracking.h>
#include <linux/context_tracking_state.h>
#include <linux/cpumask.h>
#include <linux/cred.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/irqnr.h>
#include <linux/kdebug.h>
#include <linux/kmsg_dump.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/panic_notifier.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/rcupdate.h>
#include <linux/reboot.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include <linux/sched/cpufreq.h>
#include <linux/sched/debug.h>
#include <linux/scs.h>
#include <linux/smp.h>
#include <linux/spmi.h>
#include <linux/syscalls.h>
#include <linux/timer.h>
#include <linux/uaccess.h>
#include <linux/vx_wdog.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <uapi/linux/sched/types.h>
#include <clocksource/arm_arch_timer.h>

#define WDT_RST			0x04
#define WDT_EN			0x08
#define WDT_STS			0x0c
#define WDT_BARK		0x10
#define WDT_BITE		0x14
#define WDT_HZ			32765UL

#define VX_MORDIDA_S		6	/* de bark a bite: da tiempo a que miren todos los núcleos */
#define VX_AVISO_MS		1500	/* sin contestar: se apunta y se guarda en disco */
#define VX_TARDE_MS		1000	/* el hilo no ha preguntado a su hora */
#define VX_RONDA_MS		250	/* entre dos miradas a los latidos */
#define VX_CADENA_MS		3000	/* dos núcleos a la vez sin latir */
#define VX_VOLCADO_S		30	/* para escribir el registro y reiniciar */
#define VX_PANICO_S		3	/* para que otro núcleo guarde el motivo */
#define VX_REMATE_S		8	/* pánico: lo que puede tardar en reiniciar, más panic= */
#define VX_MAX_S		31	/* el contador es de 20 bits: 32 s */
#define VX_PILA			48	/* llamadas que se apuntan de cada núcleo */
#define VX_LINEAS		500	/* las que escribe el propio kernel en la caja negra */
#define VX_HUELLA_MS		2000	/* cada cuánto se renueva la huella, si no duerme */

static bool activo = true;
module_param(activo, bool, 0444);
MODULE_PARM_DESC(activo, "0 = guardián apagado desde el arranque");

static int dormido;
module_param(dormido, int, 0644);
MODULE_PARM_DESC(dormido, "contador mientras duerme el teléfono: 0 = parado, 1 = en marcha, 3 = como el 4.14");

static int caja;
module_param(caja, int, 0644);

/* los núcleos parados por un pánico reinician si el que queda se atasca */
static bool remate = true;
module_param(remate, bool, 0644);
MODULE_PARM_DESC(caja, "proceso de la caja negra: su salida es lo que se guarda si falla el kernel");

struct vx_wdog {
	void __iomem *base;
	struct device *dev;
	struct task_struct *hilo;
	struct timer_list reloj;
	wait_queue_head_t espera;
	struct notifier_block nb_panico;
	struct notifier_block nb_reinicio;
	void __iomem *pshold;		/* NULL = el DT no lo da */
	struct mutex lock;
	struct work_struct guardar;
	cpumask_t vivos;
	cpumask_t preguntados;
	cpumask_t mudos;		/* los del último aviso */
	cpumask_t apartados;		/* sin tareas nuevas hasta que contesten */
	unsigned int ms_comida;
	unsigned int ms_aviso;
	u64 ult_comida;			/* sched_clock() */
	bool toca;
	bool encendido;
	bool mudo;			/* prueba: dejar de alimentarlo */
	bool colgado;			/* hay un núcleo que no contesta */
	bool preguntando;		/* el hilo está en ello */
	bool avisado;			/* aviso hecho; hasta que contesten todos */
	bool acabado;			/* reiniciando: solo una vez */
	bool en_ello;			/* pánico: ya hay un núcleo guardándolo */
	int guardado;			/* 0 = en ello, 1 = en el disco, < 0 = no se pudo */
	bool en_disco;			/* el aviso del cuelgue actual ya está guardado */
	bool parado;			/* suspendido: el hilo no pregunta ni alimenta */
	int en_dormido;			/* lo que quedó en WDT_EN al dormirse */
	bool lento;			/* prueba: no acabar de dormirse */
	bool tieso;			/* prueba: colgarse con todo ya dormido */
	bool duda;			/* alguno no late: seguir mirando */
	u64 desde;			/* cuándo dejó de contestar */
	int nucleo;			/* el que está reiniciando */
	int irq;
};

static struct vx_wdog *vx_wdog_uno;	/* para los vecinos */

/*
 * El latido de cada núcleo. Despierto, tiene un tic cada 4 ms: si no lo cuenta es que
 * lleva ese rato con las interrupciones cerradas, colgado o esperando un cerrojo que
 * tiene el colgado. Se ve desde fuera, sin preguntarle nada ni coger ningún cerrojo.
 */
struct vx_latido {
	unsigned int tics;		/* solo lo cambia su núcleo */
	/* lo demás, quien da la vuelta */
	unsigned int vistos;
	int rcu;			/* cambia cada vez que se duerme o despierta */
	s64 quieto;			/* cuánto lleva sin latir */
};
static DEFINE_PER_CPU(struct vx_latido, vx_latido);
static DEFINE_PER_CPU(struct hrtimer, vx_ronda_reloj);
static atomic64_t vx_ronda_ult;

/* prueba 21: otro cerrojo que se queda sin soltar */
static DEFINE_RAW_SPINLOCK(vx_prueba_otro);
static bool vx_prueba_dos;
/* pruebas 24 a 26: el que reinicia se queda a medias */
static int vx_prueba_atasco;

/*
 * La huella: 32 bytes de la memoria del PMIC que no usa nadie, tampoco el 4.14 (los de la
 * batería acaban en 0xb683). Un corte en seco borra la RAM y se lleva los últimos segundos
 * del registro: no se podía saber si el teléfono se colgó, falló, murió dormido o se apagó
 * de golpe. La cabecera va en una sola orden: o está entera o no está.
 */
#define VX_HUELLA_DIR		0xb684
#define VX_HUELLA_V		0x56

enum { VX_VIVO = 1, VX_DORMIDO, VX_AVISO, VX_REINICIA, VX_PANICO, VX_CERROJO, VX_ORDEN, VX_ATASCO };

static const char * const vx_huella_fin[] = {
	[VX_VIVO] = "de golpe, con todo en marcha",
	[VX_DORMIDO] = "dormido",
	[VX_AVISO] = "con un núcleo colgado, sin llegar a reiniciar",
	[VX_REINICIA] = "colgado: lo reinició el guardián",
	[VX_PANICO] = "por un fallo del kernel",
	[VX_CERROJO] = "colgado: lo reinició el guardián sin poder escribir nada",
	[VX_ORDEN] = "con un apagado o reinicio normal",
	[VX_ATASCO] = "por un fallo del kernel, y se atascó al reiniciar",
};

static const char * const vx_pasos[] = {
	[VX_P_NADA] = "?",
	[VX_P_GUARDA] = "guardar el motivo",
	[VX_P_AVISOS] = "avisar a los drivers",
	[VX_P_VOLCADO] = "volcar el registro",
	[VX_P_ESPERA] = "la espera",
	[VX_P_REINICIO] = "el reinicio",
};

struct vx_huella {
	u8 v;
	u8 fase;
	u8 mudos;		/* un bit por núcleo */
	u8 paso;		/* VX_ATASCO: por dónde iba */
	__le32 s;		/* el mismo reloj que el registro del kernel */
	char texto[24];		/* tarea colgada, función que falló u orden de apagado */
} __packed;

static struct spmi_device *vx_pmic;
static u8 vx_huella_fase;
static char vx_huella_donde[24];	/* dónde falló el kernel */

/* Un pánico en marcha: hasta cuándo se le espera (vx_ms) y por dónde va. */
u64 vx_wdog_limite;
static int vx_paso;
static void *vx_encargo;		/* el driver al que se está avisando */
static bool vx_rematando;

/* El contador del procesador: sched_clock() se para mientras el teléfono duerme. */
static u64 vx_ms(void)
{
	return div_u64(arch_timer_read_counter(), arch_timer_get_rate() / MSEC_PER_SEC);
}

/* Vale desde cualquier sitio: el bus del PMIC se espera sin dormir, 1 ms como mucho. */
static void vx_huella(u8 fase, const struct cpumask *mudos, const char *texto)
{
	struct spmi_device *pmic = smp_load_acquire(&vx_pmic);
	struct vx_huella h = {
		.v = VX_HUELLA_V,
		.fase = fase,
		.mudos = mudos ? cpumask_bits(mudos)[0] : 0,
		.paso = fase == VX_ATASCO ? READ_ONCE(vx_paso) : 0,
		.s = cpu_to_le32(div_u64(sched_clock(), NSEC_PER_SEC)),
	};
	int i;

	WRITE_ONCE(vx_huella_fase, fase);
	if (!pmic)
		return;
	spmi_ext_register_writel(pmic, VX_HUELLA_DIR, (u8 *)&h, 8);
	if (!texto)
		return;
	strscpy_pad(h.texto, texto);
	for (i = 8; i < sizeof(h); i += 8)
		spmi_ext_register_writel(pmic, VX_HUELLA_DIR + i, (u8 *)&h + i, 8);
}

static void vx_huella_late(struct work_struct *t);
static DECLARE_DEFERRABLE_WORK(vx_huella_tarea, vx_huella_late);

/* No despierta al teléfono: con todos los núcleos en reposo, espera. */
static void vx_huella_late(struct work_struct *t)
{
	if (READ_ONCE(vx_huella_fase) == VX_VIVO)
		vx_huella(VX_VIVO, NULL, NULL);
	queue_delayed_work(system_unbound_wq, &vx_huella_tarea, msecs_to_jiffies(VX_HUELLA_MS));
}

static int vx_huella_orden(struct notifier_block *nb, unsigned long modo, void *cmd)
{
	vx_huella(VX_ORDEN, NULL, modo != SYS_RESTART ? "apagado" : cmd ?: "reinicio");
	return NOTIFY_DONE;
}

static int vx_huella_die(struct notifier_block *nb, unsigned long ev, void *p)
{
	struct die_args *a = p;

	if (ev == DIE_OOPS && a->regs)
		scnprintf(vx_huella_donde, sizeof(vx_huella_donde), "%ps",
			  (void *)instruction_pointer(a->regs));
	return NOTIFY_DONE;
}

static struct notifier_block vx_huella_nb_orden = { .notifier_call = vx_huella_orden };
static struct notifier_block vx_huella_nb_die = { .notifier_call = vx_huella_die };

/* Lo llama el medidor de la batería, dueño de esa memoria: antes no hay bus del PMIC. */
void vx_wdog_memoria(struct spmi_device *pmic)
{
	struct vx_huella h;
	int i, rc = 0;

	/* el medidor puede tener que esperar a otro driver y volver a empezar */
	if (vx_pmic)
		return;
	for (i = 0; i < sizeof(h) && !rc; i += 8)
		rc = spmi_ext_register_readl(pmic, VX_HUELLA_DIR + i, (u8 *)&h + i, 8);
	if (rc) {
		pr_err("sweet guardián: no se puede leer la huella (%d)\n", rc);
		return;
	}
	h.texto[sizeof(h.texto) - 1] = '\0';
	/* VORTEX_GUARD: así se marca en los informes lo que es del arranque anterior */
	if (h.v == VX_HUELLA_V && h.fase >= VX_VIVO && h.fase <= VX_ATASCO)
		pr_info("VORTEX_GUARD: huella: acabó %s, a los %u s; núcleos sin contestar: %02x; %s%s%s\n",
			vx_huella_fin[h.fase], le32_to_cpu(h.s), h.mudos,
			h.texto[0] ? h.texto : "-", h.fase == VX_ATASCO ? "; en " : "",
			h.fase != VX_ATASCO ? "" :
			vx_pasos[h.paso < ARRAY_SIZE(vx_pasos) ? h.paso : VX_P_NADA]);
	else
		pr_info("VORTEX_GUARD: huella: ninguna (%8ph)\n", &h);
	smp_store_release(&vx_pmic, pmic);
	vx_huella(VX_VIVO, NULL, "");
	register_reboot_notifier(&vx_huella_nb_orden);
	register_die_notifier(&vx_huella_nb_die);
	vx_huella_late(NULL);
}

static void vx_wdog_comer(struct vx_wdog *w)
{
	writel(1, w->base + WDT_RST);
	w->ult_comida = sched_clock();
}

static void vx_wdog_encender(struct vx_wdog *w, bool on)
{
	writel(0, w->base + WDT_EN);
	if (on) {
		writel(w->ms_aviso * WDT_HZ / 1000, w->base + WDT_BARK);
		writel((w->ms_aviso / 1000 + VX_MORDIDA_S) * WDT_HZ, w->base + WDT_BITE);
		writel(1, w->base + WDT_EN);
		vx_wdog_comer(w);
	}
	/* que llegue al contador antes de seguir (suspensión) */
	readl(w->base + WDT_EN);
}

/* Empieza de cero con un solo plazo. Escribirlo sin reiniciar la cuenta, ya por
 * los 20 s, o pasarse de los 20 bits haría morder en el acto.
 */
static void vx_wdog_plazo(struct vx_wdog *w, unsigned int s)
{
	u32 t = min(s, VX_MAX_S) * WDT_HZ;

	writel(1, w->base + WDT_RST);
	writel(t, w->base + WDT_BARK);
	writel(t, w->base + WDT_BITE);
	/* al dormirse queda parado */
	writel(1, w->base + WDT_EN);
	writel(1, w->base + WDT_RST);
	readl(w->base + WDT_EN);
}

static void vx_wdog_presente(void *dato)
{
	struct vx_wdog *w = dato;

	cpumask_set_cpu(smp_processor_id(), &w->vivos);
}

/*
 * Dormido de verdad (cpuidle), según RCU: equivale al cpu_idle_pc_state del 4.14.
 * idle_cpu() no sirve: un núcleo colgado en una interrupción que llegó mientras
 * dormía sigue sin tarea asignada y pasaba por desocupado.
 */
static bool vx_wdog_dormido(int cpu)
{
	return !(ct_rcu_watching_cpu_acquire(cpu) & CT_RCU_WATCHING);
}

static DEFINE_PER_CPU(call_single_data_t, vx_wdog_csd);

static void vx_wdog_llamar(struct vx_wdog *w)
{
	int cpu;

	cpumask_clear(&w->vivos);
	cpumask_clear(&w->preguntados);
	for_each_online_cpu(cpu) {
		/* a los dormidos no se les despierta, salvo para saber si pueden volver */
		if (vx_wdog_dormido(cpu) && !cpumask_test_cpu(cpu, &w->apartados))
			continue;
		/* con las interrupciones cerradas, este no se podría contestar */
		if (irqs_disabled() && cpu == smp_processor_id())
			continue;
		cpumask_set_cpu(cpu, &w->preguntados);
		/* -EBUSY: debe aún la respuesta anterior. -ENXIO: se acaba de apagar */
		if (smp_call_function_single_async(cpu, per_cpu_ptr(&vx_wdog_csd, cpu)) == -ENXIO)
			cpumask_clear_cpu(cpu, &w->preguntados);
	}
}

/*
 * El bark puede llegar sin que el hilo haya preguntado: si su reloj iba en el
 * núcleo colgado, no despierta, y el registro salía sin decir quién faltaba.
 * Con interrupciones cerradas.
 */
static void vx_wdog_preguntar_ya(struct vx_wdog *w)
{
	u64 fin = sched_clock() + 100 * NSEC_PER_MSEC;

	vx_wdog_llamar(w);
	while (!cpumask_subset(&w->preguntados, &w->vivos) && sched_clock() < fin)
		cpu_relax();
}

#ifdef CONFIG_SHADOW_CALL_STACK
DECLARE_PER_CPU(unsigned long *, irq_shadow_call_stack_ptr);

/*
 * Por dónde iba un núcleo que ya no contesta: la pila sombra solo guarda
 * direcciones de vuelta, de fuera adentro, y se lee sin pedirle nada. No se sabe
 * dónde acaba, así que las últimas pueden ser restos de llamadas anteriores.
 */
static void vx_wdog_pila(const char *cual, const unsigned long *p)
{
	unsigned long v;
	int i;

	for (i = 0; p && i < VX_PILA; i++) {
		if (copy_from_kernel_nofault(&v, p + i, sizeof(v)) || !v)
			break;
		pr_emerg("VX %s %d %pS\n", cual, i, (void *)v);
	}
}
#endif

/* la que puso __switch_to(): lo que de verdad ejecuta cada núcleo */
DECLARE_PER_CPU(struct task_struct *, __entry_task);

/*
 * Sin coger ningún cerrojo que pueda tener el núcleo colgado. cpu_curr_snapshot()
 * coge el de su cola de tareas: si se colgó con él cogido, el guardián se quedaba
 * esperando detrás y nada reiniciaba el teléfono.
 */
static void vx_wdog_quien(struct vx_wdog *w, int cpu)
{
	struct task_struct *t;
	bool irq;

	rcu_read_lock();
	t = READ_ONCE(per_cpu(__entry_task, cpu));
	if (!t)
		goto fin;
	irq = (u32)READ_ONCE(task_thread_info(t)->preempt_count) &
	      (HARDIRQ_MASK | SOFTIRQ_OFFSET);

	dev_emerg(w->dev, "sweet guardián: la CPU %d ejecutaba %s (%d)%s\n",
		  cpu, t->comm, task_pid_nr(t), irq ? ", en una interrupción" : "");
	print_worker_info(KERN_EMERG, t);
#ifdef CONFIG_SHADOW_CALL_STACK
	vx_wdog_pila("tarea", task_scs(t));
	if (irq)
		vx_wdog_pila("irq", per_cpu(irq_shadow_call_stack_ptr, cpu));
#endif
fin:
	rcu_read_unlock();
}

/*
 * El disco avisa por interrupción a un solo núcleo. Si es el colgado, nada de lo que
 * se escriba termina: las suyas pasan a los demás.
 */
static void vx_wdog_mudar_irqs(const struct cpumask *mudos)
{
	struct irq_desc *desc;
	unsigned int irq;
	cpumask_t sanos;

	if (cpumask_empty(mudos) || !cpumask_andnot(&sanos, cpu_online_mask, mudos))
		return;
	rcu_read_lock();
	for_each_irq_desc(irq, desc) {
		struct irq_data *d = irq_desc_get_irq_data(desc);

		if (irq_desc_has_action(desc) && !irqd_is_per_cpu(d) &&
		    !irqd_affinity_is_managed(d) &&
		    cpumask_intersects(irq_data_get_effective_affinity_mask(d), mudos))
			irq_set_affinity(irq, &sanos);
	}
	rcu_read_unlock();
}

/* La tarea de un núcleo colgado, para la huella. */
static void vx_wdog_huella(u8 fase, const struct cpumask *mudos)
{
	int cpu = cpumask_first(mudos);
	char quien[TASK_COMM_LEN] = "";

	rcu_read_lock();
	if (cpu < nr_cpu_ids && READ_ONCE(per_cpu(__entry_task, cpu)))
		strscpy(quien, READ_ONCE(per_cpu(__entry_task, cpu))->comm);
	rcu_read_unlock();
	vx_huella(fase, mudos, quien);
}

/*
 * Los archivos de la caja negra, abiertos por el proceso que copia /dev/kmsg: 1, donde
 * copia; 3, solo para lo que escribe el kernel. Si ese proceso murió, su número puede
 * ser ya de otro: solo vale si el archivo es el suyo.
 *
 * El 3 es porque el colgado puede ser justo él, con su archivo cogido: el kernel se
 * quedaba esperando detrás y el aviso se perdía entero (prueba 23).
 */
#define VX_COPIA		1, "kmsg-actual"
#define VX_PROPIO		3, "kmsg-final"

static struct file *vx_wdog_archivo(unsigned int fd, const char *nombre)
{
	struct task_struct *t = find_get_task_by_vpid(READ_ONCE(caja));
	struct file *f = NULL;

	if (t) {
		f = fget_task(t, fd);
		put_task_struct(t);
	}
	if (f && (!S_ISREG(file_inode(f)->i_mode) ||
		  !str_has_prefix(f->f_path.dentry->d_name.name, nombre))) {
		fput(f);
		f = NULL;
	}
	return f;
}

/*
 * Con Android congelado (al dormir y al despertar) o en un pánico, la caja negra no
 * copia nada: las últimas líneas las escribe el kernel, con el formato de /dev/kmsg.
 */
static void vx_wdog_escribir(struct file *f, bool panico)
{
	static struct {
		char linea[1024], sale[1024 + 48];
	} sitio[2];
	char *linea = sitio[panico].linea, *sale = sitio[panico].sale;
	const struct cred *antes = override_creds(f->f_cred);
	loff_t pos = i_size_read(file_inode(f));
	struct kmsg_dump_iter it;
	unsigned long s, us;
	unsigned int nivel;
	const char *texto;
	size_t n;

	kernel_write(f, "--- kernel\n", 11, &pos);
	kmsg_dump_rewind(&it);
	if (it.next_seq - it.cur_seq > VX_LINEAS)
		it.cur_seq = it.next_seq - VX_LINEAS;
	while (kmsg_dump_get_line(&it, true, linea, sizeof(sitio->linea) - 1, &n)) {
		linea[n] = '\0';
		/* «<3>[   12.345678][  T10] texto» */
		texto = strstr(linea, "] ");
		if (!texto || sscanf(linea, "<%u>[%lu.%lu]", &nivel, &s, &us) != 3)
			continue;
		n = scnprintf(sale, sizeof(sitio->sale), "%u,%llu,%lu%06lu,-;%s", nivel,
			      it.cur_seq - 1, s, us, texto + 2);
		if (kernel_write(f, sale, n, &pos) < 0)
			break;
	}
	revert_creds(antes);
}

/* Lo que estaba en los núcleos colgados pasa a los demás. */
static void vx_wdog_rescatar(struct vx_wdog *w)
{
	int cpu, n;

	vx_wdog_mudar_irqs(&w->mudos);
	for_each_cpu(cpu, &w->mudos) {
		n = vx_sched_rescata(cpu);
		if (n < 0)
			dev_emerg(w->dev, "sweet guardián: la CPU %d se colgó tocando su cola de tareas\n",
				  cpu);
		else
			dev_emerg(w->dev, "sweet guardián: %d tareas de la CPU %d pasan a las demás\n",
				  n, cpu);
		vx_blk_rescata(cpu);
	}
}

/* Un cuelgue no estropea la memoria: se guarda todo, también lo del usuario. */
static void vx_wdog_guardar(struct work_struct *t)
{
	struct vx_wdog *w = container_of(t, struct vx_wdog, guardar);
	struct file *f = vx_wdog_archivo(VX_COPIA), *propio = vx_wdog_archivo(VX_PROPIO);
	loff_t antes = f ? i_size_read(file_inode(f)) : 0, ult = antes;
	int i, quieto;

	vx_wdog_rescatar(w);
	/* primero este, que no depende de nadie: lo demás puede no acabar */
	if (propio) {
		vx_wdog_escribir(propio, false);
		if (!vfs_fsync(propio, 0)) {
			WRITE_ONCE(w->en_disco, true);
			dev_emerg(w->dev, "sweet guardián: aviso guardado en disco\n");
		}
		fput(propio);
	}
	/* 300 ms sin crecer: la caja negra ya lo ha copiado todo */
	for (i = 0, quieto = 0; i < 30 && quieto < 6; i++) {
		usleep_range(50 * USEC_PER_MSEC, 52 * USEC_PER_MSEC);
		quieto++;
		if (f && i_size_read(file_inode(f)) != ult) {
			ult = i_size_read(file_inode(f));
			quieto = 0;
		}
	}
	if (f && ult == antes && !READ_ONCE(w->en_disco))
		vx_wdog_escribir(f, false);
	ksys_sync();
	if (!xchg(&w->en_disco, true))
		dev_emerg(w->dev, "sweet guardián: aviso guardado en disco\n");
	if (f)
		fput(f);
}

/*
 * Un fallo del kernel ha podido escribir donde no debía. Llevar eso al disco sería
 * peor que perder los últimos segundos (de ahí el «not syncing» de Linux): solo el
 * archivo de la caja negra. Va aparte del otro, que puede haberse quedado atascado.
 */
static void vx_wdog_guardar_panico(struct work_struct *t)
{
	struct vx_wdog *w = vx_wdog_uno;
	int e = -ENOENT;	/* al arrancar aún no hay caja negra */
	struct file *f;

	if (xchg(&w->en_ello, true))
		return;
	f = vx_wdog_archivo(VX_PROPIO) ?: vx_wdog_archivo(VX_COPIA);
	if (f) {
		vx_wdog_rescatar(w);
		vx_wdog_escribir(f, true);
		e = vfs_fsync(f, 0);
		fput(f);
	}
	WRITE_ONCE(w->guardado, e ?: 1);
}

/*
 * Para el planificador, un núcleo colgado es uno más: le sigue mandando tareas, y si
 * se colgó en reposo hasta lo prefiere, porque parece libre. Ahí se quedaban el hilo
 * que atiende el disco y la caja negra, y el aviso se perdía (3 de cada 4 veces en
 * QEMU). Se aparta igual que uno que se está apagando.
 */
static void vx_wdog_apartar(struct vx_wdog *w, const struct cpumask *mudos)
{
	int cpu;

	for_each_cpu_and(cpu, mudos, cpu_active_mask) {
		cpumask_set_cpu(cpu, &w->apartados);
		set_cpu_active(cpu, false);
		set_cpu_dying(cpu, true);
	}
}

static void vx_wdog_devolver(struct vx_wdog *w)
{
	int cpu;

	for_each_cpu(cpu, &w->apartados) {
		cpumask_clear_cpu(cpu, &w->apartados);
		if (!cpu_online(cpu))
			continue;
		set_cpu_dying(cpu, false);
		set_cpu_active(cpu, true);
	}
}

/*
 * Primer aviso, con el resto del teléfono aún en marcha. La consola en RAM casi nunca
 * sobrevive a un reinicio completo del PMIC: sin esto, el informe de un cuelgue no
 * decía nada. Quien llama ya ha puesto w->avisado.
 */
static void vx_wdog_apuntar(struct vx_wdog *w, const char *quien, const struct cpumask *mudos)
{
	int cpu;

	/* es el que está reiniciando tras un fallo: ya se vigila aparte */
	if (READ_ONCE(vx_wdog_limite))
		return;
	WRITE_ONCE(w->en_disco, false);
	w->desde = sched_clock() - VX_AVISO_MS * NSEC_PER_MSEC;
	vx_wdog_apartar(w, mudos);
	cpumask_copy(&w->mudos, mudos);
	vx_wdog_huella(VX_AVISO, mudos);
	dev_emerg(w->dev, "sweet guardián (%s): aviso, no contestan: %*pbl\n",
		  quien, cpumask_pr_args(mudos));
	for_each_cpu(cpu, mudos)
		vx_wdog_quien(w, cpu);
	/* en un núcleo sano, que casi siempre es este: en la cola del otro no saldría */
	cpu = raw_smp_processor_id();
	if (cpumask_test_cpu(cpu, mudos))
		cpu = cpumask_first_andnot(cpu_online_mask, mudos);
	if (cpu < nr_cpu_ids)
		queue_work_on(cpu, system_highpri_wq, &w->guardar);
}

/*
 * Contestan todos, pero el hilo no ha corrido: hay un núcleo atascado que aún atiende
 * interrupciones y lo retiene, a él o a su temporizador. Dice cuál.
 */
static void vx_wdog_retenido(struct vx_wdog *w, struct cpumask *faltan)
{
	unsigned int e = READ_ONCE(w->hilo->__state);
	int cpu = e == TASK_RUNNING || e == TASK_WAKING ? task_cpu(w->hilo) :
		  READ_ONCE(w->reloj.flags) & TIMER_CPUMASK;

	if (!cpumask_empty(faltan) || cpu >= nr_cpu_ids)
		return;
	dev_emerg(w->dev, "sweet guardián: contestan todos, pero el hilo espera en la CPU %d\n",
		  cpu);
	cpumask_set_cpu(cpu, faltan);
}

/*
 * Tras un fallo, vpanic() para a los demás núcleos y sigue uno solo: avisa a los drivers,
 * vuelca el registro, espera panic= y pide el reinicio. Si se queda en alguno de esos
 * pasos ya no hay nadie que lo note, y la mordida del contador falla justo cuando un
 * núcleo no contesta. El 27/12 el motivo quedó en el disco y el teléfono, en negro hasta
 * mantener Encendido.
 *
 * Lo llaman los núcleos parados y, si aún no lo están, los que siguen en marcha. El
 * primero lo apunta en el PMIC, que también tiene cerrojo y puede ser el que se quedó
 * cogido; los demás no lo esperan más de un segundo.
 */
static void vx_wdog_remate(struct vx_wdog *w)
{
	/* con él llega quién está reiniciando */
	u64 limite = smp_load_acquire(&vx_wdog_limite), ahora = vx_ms();
	char donde[24] = "";
	bool guardado;
	void *f;

	if (!limite || ahora < limite || !READ_ONCE(remate) ||
	    READ_ONCE(w->nucleo) == raw_smp_processor_id())
		return;
	if (!xchg(&vx_rematando, true)) {
		f = READ_ONCE(vx_encargo);
		guardado = READ_ONCE(w->guardado) > 0 || READ_ONCE(w->en_disco);
		if (f)
			scnprintf(donde, sizeof(donde), "%ps", f);
		/* si el motivo ya está en el disco, vale más saber dónde se ha quedado */
		vx_huella(VX_ATASCO, cpumask_of(READ_ONCE(w->nucleo)),
			  f && guardado ? donde : NULL);
	} else if (ahora < limite + MSEC_PER_SEC) {
		return;
	}
	if (w->pshold) {
		writel(0, w->pshold);
		mdelay(1000);
	}
	do_kernel_restart(NULL);
}

/* Un núcleo que vpanic() acaba de parar, sin interrupciones. Vuelve si no hay pánico. */
void vx_wdog_aparcado(void)
{
	struct vx_wdog *w = smp_load_acquire(&vx_wdog_uno);

	while (w && READ_ONCE(vx_wdog_limite)) {
		vx_wdog_remate(w);
		mdelay(10);
	}
}

/* Empieza a contar. Con panic=0 se ha pedido que no reinicie. */
static void vx_wdog_cuenta(void)
{
	/* después de decir quién es (nucleo) */
	if (panic_timeout && !vx_wdog_limite)
		smp_store_release(&vx_wdog_limite, vx_ms() +
				  (max(panic_timeout, 0) + VX_REMATE_S) * MSEC_PER_SEC);
}

void vx_wdog_paso(int paso)
{
	WRITE_ONCE(vx_encargo, NULL);
	WRITE_ONCE(vx_paso, paso);
}

/* kernel/notifier.c: a quién va a llamar, por si no vuelve */
void vx_wdog_encargo(void *f)
{
	struct vx_wdog *w = vx_wdog_uno;

	if (w && READ_ONCE(w->nucleo) == raw_smp_processor_id() && !READ_ONCE(vx_rematando))
		WRITE_ONCE(vx_encargo, f);
}

/*
 * Plazo cumplido: lo llaman el hilo, el bark o un vecino, el primero que llegue. O
 * han caído varios núcleos (ya): no hay plazo que esperar.
 */
static void vx_wdog_bloqueo(struct vx_wdog *w, const char *quien, const struct cpumask *ya)
{
	u64 comida = w->ult_comida;
	cpumask_t faltan;
	int cpu, vez;

	/* un reinicio encima de otro solo lo estropea */
	if (READ_ONCE(vx_wdog_limite) || xchg(&w->acabado, true))
		return;
	WRITE_ONCE(w->nucleo, raw_smp_processor_id());
	vx_wdog_cuenta();
	/* sitio para el volcado; después manda el aviso de pánico */
	vx_wdog_plazo(w, VX_VOLCADO_S);

	/* lo que preguntó el hilo puede ser viejo: a él también le ha podido tocar */
	if (irqs_disabled())
		vx_wdog_preguntar_ya(w);
	cpumask_andnot(&faltan, &w->preguntados, &w->vivos);
	if (ya)
		cpumask_or(&faltan, &faltan, ya);
	/* este núcleo está aquí, aunque no haya podido contestar */
	cpumask_clear_cpu(raw_smp_processor_id(), &faltan);
	w->colgado = !cpumask_empty(&faltan);
	vx_wdog_huella(VX_REINICIA, &faltan);
	dev_emerg(w->dev, "sweet guardián (%s): %llu s sin comer, no contestan: %*pbl\n",
		  quien, div_u64(sched_clock() - comida, NSEC_PER_SEC),
		  cpumask_pr_args(&faltan));
	vx_wdog_retenido(w, &faltan);
	/*
	 * Sin pedirle nada al núcleo: si no atiende interrupciones no da su pila y
	 * se esperan 10 s; entretanto el aviso de RCU bloqueó este mismo núcleo y
	 * el reinicio no llegó (prueba 3, video61). Dos veces, porque tras el
	 * reinicio la consola en RAM sale con letras cambiadas.
	 */
	for (vez = 0; vez < 2; vez++)
		for_each_cpu(cpu, &faltan)
			vx_wdog_quien(w, cpu);
	/* si no hubo aviso, o no dio tiempo a guardarlo, lo guarda el pánico */
	if (!xchg(&w->avisado, true))
		WRITE_ONCE(w->en_disco, false);
	vx_wdog_apartar(w, &faltan);
	cpumask_or(&w->mudos, &w->mudos, &faltan);
	panic("sweet guardián: kernel bloqueado (CPU %*pbl)", cpumask_pr_args(&faltan));
}

/* Pregunta a todos a la vez y espera; sin respuesta en el plazo, no vuelve. */
static void vx_wdog_preguntar(struct vx_wdog *w)
{
	s64 plazo = (s64)w->ms_aviso * NSEC_PER_MSEC;
	cpumask_t faltan;
	u64 desde;

	WRITE_ONCE(w->preguntando, true);
	vx_wdog_llamar(w);
	desde = sched_clock();
	while (cpumask_andnot(&faltan, &w->preguntados, &w->vivos)) {
		/* con signo: al despertar, ult_comida puede ser posterior */
		if (w->encendido && !w->mudo &&
		    (s64)(sched_clock() - READ_ONCE(w->ult_comida)) > plazo)
			vx_wdog_bloqueo(w, "hilo", NULL);
		if (sched_clock() - desde > VX_AVISO_MS * NSEC_PER_MSEC &&
		    !xchg(&w->avisado, true))
			vx_wdog_apuntar(w, "hilo", &faltan);
		usleep_range(500, 2000);
	}
	/* si otro ya está reiniciando, ha vuelto a preguntar: no es que contesten */
	if (!READ_ONCE(w->acabado)) {
		vx_wdog_devolver(w);
		if (xchg(&w->avisado, false)) {
			dev_emerg(w->dev, "sweet guardián: ya contestan todos, el último a los %llu ms\n",
				  div_u64(sched_clock() - w->desde, NSEC_PER_MSEC));
			cpumask_clear(&w->mudos);
			vx_huella(system_state > SYSTEM_RUNNING ? VX_ORDEN : VX_VIVO, NULL, NULL);
		}
	}
	WRITE_ONCE(w->preguntando, false);
}

/*
 * Mira los latidos de todos. Con un núcleo colgado, basta un aviso y se le da tiempo.
 * Pero si tiene cogido un cerrojo que usan todos (la cola de tareas, el de los relojes),
 * los demás se quedan esperando detrás según lo van necesitando, también con las
 * interrupciones cerradas, y a los 20 s no quedaba ninguno que reiniciara: el teléfono
 * congelado hasta mantener Encendido (prueba 10). Dos núcleos 3 s, o la mitad 1,5 s, no
 * pasa en un teléfono sano.
 *
 * También mientras se duerme y se despierta. Ahí no hay contador ni bark, y el plazo que
 * da Linux a cada driver corre en el mismo núcleo que lo duerme: solo quedaba el hilo, y
 * si le tocaba ese núcleo, el teléfono en negro. Uno solo reinicia a los 20 s.
 *
 * espera: mira uno que está esperando un cerrojo, y él también cuenta como parado. Solo
 * reinicia: para dar el aviso hay que coger otros, y los puede tener él.
 * Con las interrupciones cerradas.
 */
static void vx_wdog_ronda(struct vx_wdog *w, bool espera)
{
	s64 antes = atomic64_read(&vx_ronda_ult), ahora = sched_clock();
	struct hrtimer *reloj = this_cpu_ptr(&vx_ronda_reloj);
	cpumask_t mudos, largos;
	bool duda = false;
	s64 mas = 0;
	int cpu;

	/* de uno en uno, y no más a menudo de lo que hace falta */
	if (ahora - antes < VX_RONDA_MS * NSEC_PER_MSEC / 2 ||
	    atomic64_cmpxchg(&vx_ronda_ult, antes, ahora) != antes)
		return;
	WRITE_ONCE(w->duda, false);
	/* el que reinicia aún no ha parado a los demás */
	vx_wdog_remate(w);
	if (!w->encendido || w->mudo || READ_ONCE(w->acabado) || READ_ONCE(vx_wdog_limite))
		return;

	cpumask_clear(&mudos);
	cpumask_clear(&largos);
	for_each_online_cpu(cpu) {
		struct vx_latido *l = per_cpu_ptr(&vx_latido, cpu);
		unsigned int tics = READ_ONCE(l->tics);
		int rcu = ct_rcu_watching_cpu_acquire(cpu);

		/* late, duerme o ha dormido entretanto; y este está aquí */
		if (tics != l->vistos || rcu != l->rcu || !(rcu & CT_RCU_WATCHING) ||
		    (!espera && cpu == smp_processor_id())) {
			l->vistos = tics;
			l->rcu = rcu;
			l->quieto = 0;
			continue;
		}
		duda = true;
		/* con tope: si hace mucho que no mira nadie, no se sabe qué ha pasado */
		l->quieto += min(ahora - antes, 2 * VX_RONDA_MS * NSEC_PER_MSEC);
		mas = max(mas, l->quieto);
		if (l->quieto > VX_AVISO_MS * NSEC_PER_MSEC)
			cpumask_set_cpu(cpu, &mudos);
		if (l->quieto > VX_CADENA_MS * NSEC_PER_MSEC)
			cpumask_set_cpu(cpu, &largos);
	}

	if (cpumask_weight(&largos) > 1 ||
	    (cpumask_weight(&mudos) > 1 && 2 * cpumask_weight(&mudos) >= num_online_cpus())) {
		vx_wdog_bloqueo(w, "cadena", &mudos);
	} else if (mas > w->ms_aviso * NSEC_PER_MSEC) {
		vx_wdog_bloqueo(w, "latido", &mudos);
	} else if (espera) {
		duda = true;
	} else if (!cpumask_empty(&mudos)) {
		if (!xchg(&w->avisado, true))
			vx_wdog_apuntar(w, "latido", &mudos);
	} else if (!duda && READ_ONCE(w->avisado) && !READ_ONCE(w->preguntando)) {
		/* ya late: que el hilo le pregunte y lo devuelva al reparto */
		w->toca = true;
		wake_up(&w->espera);
	}

	/* los demás pueden estar dormidos, sin tic: que este siga mirando */
	WRITE_ONCE(w->duda, duda);
	if (duda && !espera && !hrtimer_active(reloj))
		hrtimer_start(reloj, ms_to_ktime(VX_RONDA_MS), HRTIMER_MODE_REL_PINNED_HARD);
}

static enum hrtimer_restart vx_wdog_sigue(struct hrtimer *reloj)
{
	struct vx_wdog *w = vx_wdog_uno;

	vx_wdog_ronda(w, false);
	if (!READ_ONCE(w->duda))
		return HRTIMER_NORESTART;
	hrtimer_forward_now(reloj, ms_to_ktime(VX_RONDA_MS));
	return HRTIMER_RESTART;
}

/* Cada tic de cada núcleo despierto (kernel/time/timer.c), sin interrupciones. */
void vx_wdog_tic(void)
{
	struct vx_wdog *w = smp_load_acquire(&vx_wdog_uno);

	__this_cpu_inc(vx_latido.tics);
	if (w && (s64)sched_clock() - atomic64_read(&vx_ronda_ult) > VX_RONDA_MS * NSEC_PER_MSEC)
		vx_wdog_ronda(w, false);
}

/*
 * Cada 100 ms como mucho, desde un núcleo que espera un cerrojo (kernel/locking/
 * qspinlock.c). Si el que lo tiene se ha colgado y los demás han ido a parar aquí, es lo
 * único que se mueve en todo el teléfono: así se quedaba congelado del todo (prueba 19).
 */
void vx_wdog_espera(u64 *desde)
{
	struct vx_wdog *w = smp_load_acquire(&vx_wdog_uno);
	u64 ahora = sched_clock();

	if (!w || !w->encendido || w->mudo)
		return;
	*desde = *desde ?: ahora;
	if (READ_ONCE(w->acabado)) {
		/*
		 * El que reinicia ha topado con otro cerrojo que nadie va a soltar: por lo
		 * sano, y sin imprimir nada antes, que también los coge.
		 */
		if (READ_ONCE(w->nucleo) == raw_smp_processor_id() &&
		    ahora - *desde > VX_CADENA_MS * NSEC_PER_MSEC) {
			static bool una;

			/* el bus del PMIC también tiene cerrojo, y puede ser ese */
			if (!xchg(&una, true))
				vx_huella(VX_CERROJO, &w->mudos, NULL);
			if (w->pshold) {
				writel(0, w->pshold);
				mdelay(1000);
			}
			do_kernel_restart(NULL);
		}
		/* espera algo que tiene el que reinicia, y ahí no le llega la orden de parar */
		vx_wdog_remate(w);
		return;
	}
	/* con interrupciones sigue teniendo tic. Si hay otro mirando, que lo haga él */
	if (irqs_disabled() &&
	    (s64)ahora - atomic64_read(&vx_ronda_ult) > 2 * VX_RONDA_MS * NSEC_PER_MSEC)
		vx_wdog_ronda(w, true);
}

/*
 * Lo llama cada núcleo cada 4 s (kernel/watchdog.c). El hilo y el bark son dos
 * núcleos fijos: con los dos colgados, o el hilo en la cola del que se colgó, nada
 * reiniciaba el teléfono, porque la mordida del contador falla justo entonces.
 */
void vx_wdog_vecino(void)
{
	struct vx_wdog *w = smp_load_acquire(&vx_wdog_uno);
	cpumask_t faltan;
	s64 ms, tarde;

	if (!w || !w->encendido || w->mudo)
		return;
	/* dormido no tiene tic, y puede ser el único que quede */
	vx_wdog_ronda(w, false);
	if (smp_load_acquire(&w->parado))
		return;
	ms = div_s64((s64)(sched_clock() - READ_ONCE(w->ult_comida)), NSEC_PER_MSEC);
	/* si está preguntando, avisa él; pero también se ha podido quedar a medias */
	tarde = w->ms_comida + VX_TARDE_MS + (READ_ONCE(w->preguntando) ? 2 * VX_AVISO_MS : 0);
	if (ms > w->ms_aviso + 500) {
		vx_wdog_bloqueo(w, "vecino", NULL);
	} else if (ms > tarde && !xchg(&w->avisado, true)) {
		vx_wdog_preguntar_ya(w);
		cpumask_andnot(&faltan, &w->preguntados, &w->vivos);
		vx_wdog_retenido(w, &faltan);
		vx_wdog_apuntar(w, "vecino", &faltan);
	}
}

/*
 * El detector de Linux ha visto parado a su vecino. Le pediría la pila y esperaría
 * 10 s con las interrupciones cerradas; sin NMI no contesta, y eran dos los núcleos
 * parados. false = no hay guardián, que siga como siempre.
 */
bool vx_wdog_colgado(int cpu)
{
	struct vx_wdog *w = smp_load_acquire(&vx_wdog_uno);

	if (!w || !w->encendido)
		return false;
	if (!xchg(&w->avisado, true))
		vx_wdog_apuntar(w, "detector", cpumask_of(cpu));
	return true;
}

static DEFINE_PER_CPU(call_single_data_t, vx_wdog_csd_panico);
static DEFINE_PER_CPU(struct work_struct, vx_wdog_panico_tarea);

/*
 * Se encarga a todos los núcleos y lo guarda el primero que se ponga a ello. Contestar
 * no basta: uno atascado que aún atiende interrupciones se lo quedaba y no lo hacía.
 */
static void vx_wdog_panico_ajeno(void *dato)
{
	queue_work_on(smp_processor_id(), system_highpri_wq,
		      this_cpu_ptr(&vx_wdog_panico_tarea));
}

/*
 * El kernel ha fallado: va a parar a los demás núcleos y a reiniciar (vpanic). El
 * motivo solo está en la memoria, y la consola en RAM casi nunca sobrevive. Antes,
 * que lo guarde un núcleo sano. Este ya no atiende interrupciones: es como si se
 * hubiera colgado, y sus tareas pasan a los demás. Si no acaban a tiempo, porque el
 * fallo fue en el disco o este tiene cogido algo que necesitan, se sigue sin más.
 */
void vx_wdog_panico_guarda(void)
{
	struct vx_wdog *w = smp_load_acquire(&vx_wdog_uno);
	int cpu, e, este = raw_smp_processor_id();
	u64 fin;

	if (!w)
		return;
	WRITE_ONCE(w->nucleo, este);
	vx_wdog_cuenta();
	vx_wdog_paso(VX_P_GUARDA);
	while (vx_prueba_atasco == 26)
		cpu_relax();
	if (system_state != SYSTEM_RUNNING || smp_load_acquire(&w->parado) ||
	    num_online_cpus() == 1)
		return;
	if (READ_ONCE(vx_huella_fase) != VX_REINICIA)
		vx_huella(VX_PANICO, cpumask_of(este), vx_huella_donde);
	/* si lo provoca el guardián, casi siempre lo guardó ya al dar el aviso */
	if (xchg(&w->acabado, true) && READ_ONCE(w->en_disco))
		return;
	if (w->encendido)
		vx_wdog_plazo(w, VX_VOLCADO_S);
	vx_wdog_apartar(w, cpumask_of(este));
	cpumask_set_cpu(este, &w->mudos);
	for_each_online_cpu(cpu) {
		if (cpu != este)
			smp_call_function_single_async(cpu, per_cpu_ptr(&vx_wdog_csd_panico, cpu));
	}
	fin = sched_clock() + VX_PANICO_S * NSEC_PER_SEC;
	while (!(e = READ_ONCE(w->guardado)) && sched_clock() < fin)
		cpu_relax();
	dev_emerg(w->dev, "sweet guardián: el motivo del fallo %s (%d)\n",
		  e > 0 ? "está en el disco" : "no se ha podido guardar", e);
}

static void vx_wdog_reloj(struct timer_list *t)
{
	struct vx_wdog *w = timer_container_of(w, t, reloj);

	w->toca = true;
	wake_up(&w->espera);
}

static int vx_wdog_hilo(void *dato)
{
	struct sched_param par = { .sched_priority = MAX_RT_PRIO - 1 };
	struct vx_wdog *w = dato;

	sched_setscheduler_nocheck(current, SCHED_FIFO, &par);
	while (!kthread_should_stop()) {
		wait_event_interruptible(w->espera, w->toca || kthread_should_stop());
		if (kthread_should_stop())
			break;
		w->toca = false;
		vx_wdog_preguntar(w);
		if (w->encendido && !w->mudo)
			vx_wdog_comer(w);
		mod_timer(&w->reloj, jiffies + msecs_to_jiffies(w->ms_comida));
	}
	return 0;
}

static irqreturn_t vx_wdog_bark(int irq, void *dato)
{
	vx_wdog_bloqueo(dato, "bark", NULL);
	return IRQ_HANDLED;
}

/* Con un pánico, plazo para guardar el registro y reiniciar; si no, muerde. */
static int vx_wdog_panico(struct notifier_block *nb, unsigned long ev, void *p)
{
	struct vx_wdog *w = container_of(nb, struct vx_wdog, nb_panico);

	/* si no fue un fallo de memoria, vale el motivo */
	if (READ_ONCE(vx_huella_fase) != VX_REINICIA)
		vx_huella(VX_PANICO, cpumask_of(raw_smp_processor_id()),
			  vx_huella_donde[0] ? vx_huella_donde : p);
	if (!w->encendido)
		return NOTIFY_DONE;
	if (READ_ONCE(vx_prueba_dos))
		raw_spin_lock(&vx_prueba_otro);
	while (vx_prueba_atasco == 24)
		cpu_relax();
	if (!panic_timeout) {
		writel(0, w->base + WDT_EN);
		return NOTIFY_DONE;
	}
	vx_wdog_plazo(w, max(panic_timeout, 0) + 10);
	return NOTIFY_DONE;
}

/*
 * Antes que PSCI (129) y solo con un núcleo colgado. El 25/12 el teléfono se quedó
 * congelado al caerse el ADSP, sin que nada lo reiniciara: si el núcleo está parado
 * dentro de la zona segura, pedirle el reinicio a ella tampoco vuelve. El 4.14
 * (deassert_ps_hold) corta la señal con la que el PMIC mantiene encendido el
 * teléfono; si aquí no hace efecto, sigue PSCI. En un pánico, siempre, como el 4.14.
 */
static int vx_wdog_reinicio(struct notifier_block *nb, unsigned long modo, void *cmd)
{
	struct vx_wdog *w = container_of(nb, struct vx_wdog, nb_reinicio);

	/* ya lo han hecho los demás, y aquí no ha servido */
	if (READ_ONCE(vx_rematando))
		return NOTIFY_DONE;
	while (vx_prueba_atasco == 25)
		cpu_relax();
	/* machine_restart() ya ha mandado parar a los demás: el que sigue, no contesta */
	if (!w->pshold || (!w->colgado && num_online_cpus() == 1 && !READ_ONCE(vx_wdog_limite)))
		return NOTIFY_DONE;
	dev_emerg(w->dev, "sweet guardián: suelto PS_HOLD\n");
	writel(0, w->pshold);
	mdelay(1000);
	dev_emerg(w->dev, "sweet guardián: PS_HOLD sin efecto, sigue PSCI\n");
	return NOTIFY_DONE;
}

/* Pruebas: un núcleo colgado, sin interrupciones, 90 s o los que se pidan. */
static void vx_wdog_colgar(void *dato)
{
	u64 fin = sched_clock() + ((unsigned long)dato ?: 90) * NSEC_PER_SEC;
	unsigned long f;

	local_irq_save(f);
	while (sched_clock() < fin)
		cpu_relax();
	local_irq_restore(f);
}

static int vx_wdog_suspend(struct device *dev)
{
	struct vx_wdog *w = dev_get_drvdata(dev);

	vx_huella(VX_DORMIDO, NULL, NULL);
	if (w->encendido) {
		WRITE_ONCE(w->parado, true);
		/*
		 * El 4.14 no lo para (qcom,wakeup-enable): si el teléfono se cuelga dormido,
		 * muerde. En el sueño profundo no debería contar; hasta comprobarlo, parado:
		 * si contara, reiniciaría el teléfono cada vez que durmiera medio minuto.
		 */
		w->en_dormido = READ_ONCE(dormido) & 3;
		vx_wdog_encender(w, w->en_dormido);
		if (w->en_dormido) {
			writel(w->en_dormido, w->base + WDT_EN);
			readl(w->base + WDT_EN);
		}
	}
	if (w->tieso)
		vx_wdog_colgar(NULL);
	return 0;
}

static int vx_wdog_resume(struct device *dev)
{
	struct vx_wdog *w = dev_get_drvdata(dev);

	if (w->encendido) {
		if (w->en_dormido)
			dev_info(dev, "sweet guardián: dormido, el contador ha avanzado %lu ms\n",
				 (readl(w->base + WDT_STS) >> 1 & 0xfffff) * 1000 / WDT_HZ);
		vx_wdog_encender(w, true);
		/* después de comer: los vecinos miran la hora de la última comida */
		smp_store_release(&w->parado, false);
	}
	vx_huella(VX_VIVO, NULL, NULL);
	return 0;
}

/* Prueba 14: hace de driver que se atasca al dormir. */
static int vx_wdog_atasco(struct device *dev)
{
	struct vx_wdog *w = dev_get_drvdata(dev);

	if (w->lento)
		msleep(90 * MSEC_PER_SEC);
	return 0;
}

static const struct dev_pm_ops vx_wdog_pm = {
	SYSTEM_SLEEP_PM_OPS(vx_wdog_atasco, NULL)
	NOIRQ_SYSTEM_SLEEP_PM_OPS(vx_wdog_suspend, vx_wdog_resume)
};

/* Como en el 4.14: escribir 1 lo apaga hasta el siguiente arranque. */
static ssize_t disable_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct vx_wdog *w = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", !w->encendido);
}

static ssize_t disable_store(struct device *dev, struct device_attribute *a,
			     const char *buf, size_t n)
{
	struct vx_wdog *w = dev_get_drvdata(dev);
	u8 v;

	if (kstrtou8(buf, 10, &v) || v != 1)
		return -EINVAL;
	mutex_lock(&w->lock);
	if (w->encendido) {
		w->encendido = false;
		vx_wdog_encender(w, false);
		dev_info(dev, "sweet guardián: apagado a mano\n");
	}
	mutex_unlock(&w->lock);
	return n;
}
static DEVICE_ATTR(disable, 0600, disable_show, disable_store);

static struct attribute *vx_wdog_attrs[] = { &dev_attr_disable.attr, NULL };
ATTRIBUTE_GROUPS(vx_wdog);

/*
 * Pruebas, en /sys/kernel/debug/vx_wdog/prueba (solo root):
 *   1 = deja de comer (salta el bark), 2 = cuelga el núcleo 3 sin
 *   interrupciones, 3 = cuelga el núcleo 0, 4 = deja de comer y sin bark: solo
 *   queda la mordida del contador, 5 = cuelga el núcleo 0 y, además, 4,
 *   6 = cuelga el núcleo 0 con el contador parado: solo queda el hilo,
 *   7 = cuelga el núcleo 3 y salta el bark sin que el hilo haya preguntado,
 *   8 = suelta PS_HOLD con todo sano: ¿reinicia o la zona segura lo impide?
 *   9 = cuelga a la vez el núcleo 1 y el del hilo: solo quedan los vecinos,
 *   10 = cuelga el núcleo 3 con el cerrojo de su cola cogido (sin cpufreq: QEMU),
 *   11 = cuelga el núcleo 3 solo 3 s: tiene que volver al reparto de tareas,
 *   12 = fallo del kernel en un proceso, 13 = en una interrupción del núcleo 0,
 *   14 = al dormir, este driver no acaba: a los 60 s, dpm_watchdog reinicia,
 *   15 = se atasca sin soltar el núcleo, pero atendiendo interrupciones: al guardián le
 *   contesta; a los 20 s, reinicia el detector de Linux (softlockup_panic),
 *   17 = la 15 en el núcleo del hilo (taskset) y sin haber guardado ningún aviso: lo
 *   tiene que guardar el pánico del guardián,
 *   18 = el núcleo 3 se duerme y no vuelve a despertar: lo ve el detector de Linux,
 *   19 = el núcleo 3 se cuelga con un cerrojo y todos los demás lo piden a la vez,
 *   21 = la 19, y el que reinicia topa con otro cerrojo que tampoco suelta nadie,
 *   22 = al dormir, el núcleo que duerme a los drivers se cuelga al final del todo,
 *   23 = el núcleo 3 se cuelga con el archivo de la caja negra cogido,
 *   24 = fallo del kernel, y el que reinicia se atasca al avisar a los drivers; 25 = al
 *   pedir el reinicio; 26 = antes de parar a los demás. Lo tienen que rematar ellos.
 * El núcleo se suelta a los 90 s: si el guardián falla, el teléfono vuelve.
 */
static void vx_wdog_colgar_cola(struct update_util_data *d, u64 t, unsigned int f)
{
	vx_wdog_colgar(NULL);
}

/* Para RCU está dormido, y así ni el hilo ni los latidos esperan nada de él. */
static noinstr void vx_wdog_no_despierta(void)
{
	u64 fin = sched_clock_noinstr() + 90 * NSEC_PER_SEC;

	raw_local_irq_disable();
	ct_idle_enter();
	while (sched_clock_noinstr() < fin)
		cpu_relax();
	ct_idle_exit();
	raw_local_irq_enable();
}

static noinline void vx_wdog_fallo(void *dato)
{
	WRITE_ONCE(*(int *)8UL, 1);
}

static DEFINE_RAW_SPINLOCK(vx_prueba_cerrojo);

static void vx_wdog_todos(void *dato)
{
	unsigned long f;

	raw_spin_lock_irqsave(&vx_prueba_cerrojo, f);
	if (smp_processor_id() == 3) {
		if (READ_ONCE(vx_prueba_dos))
			raw_spin_lock(&vx_prueba_otro);
		vx_wdog_colgar(NULL);
	}
	raw_spin_unlock_irqrestore(&vx_prueba_cerrojo, f);
}

static int vx_wdog_prueba(void *dato, u64 v)
{
	static call_single_data_t csd5 = CSD_INIT(vx_wdog_todos, NULL);
	static call_single_data_t csd4 = CSD_INIT(vx_wdog_fallo, NULL);
	static call_single_data_t csd = CSD_INIT(vx_wdog_colgar, NULL);
	static call_single_data_t csd2 = CSD_INIT(vx_wdog_colgar, NULL);
	static call_single_data_t csd3 = CSD_INIT(vx_wdog_colgar, (void *)3UL);
	struct file *f;
	int rc;
	static struct update_util_data cola;
	struct vx_wdog *w = dato;

	dev_emerg(w->dev, "sweet guardián: prueba %llu pedida por %s\n", v, current->comm);
	switch (v) {
	case 1:
		w->mudo = true;
		return 0;
	case 4:
		disable_irq(w->irq);
		w->mudo = true;
		return 0;
	case 2:
		return smp_call_function_single_async(3, &csd);
	case 6:
		writel(0, w->base + WDT_EN);
		return smp_call_function_single_async(0, &csd);
	case 7:
		smp_call_function_single_async(3, &csd);
		mdelay(200);
		local_irq_disable();
		vx_wdog_bloqueo(w, "bark", NULL);
		local_irq_enable();
		return 0;
	case 8:
		if (!w->pshold)
			return -ENODEV;
		w->colgado = true;
		vx_wdog_reinicio(&w->nb_reinicio, 0, NULL);
		w->colgado = false;
		return 0;
	case 9:
		set_cpus_allowed_ptr(current, cpumask_of(0));
		smp_call_function_single_async(1, &csd2);
		return smp_call_function_single_async(task_cpu(w->hilo), &csd);
	case 10:
		cpufreq_add_update_util_hook(3, &cola, vx_wdog_colgar_cola);
		return 0;
	case 11:
		/* desde el propio 3 se colgaría él y pediría la ronda al acabar */
		set_cpus_allowed_ptr(current, cpumask_of(0));
		rc = smp_call_function_single_async(3, &csd3);
		mdelay(20);
		w->toca = true;
		wake_up(&w->espera);
		return rc;
	case 24:
	case 25:
	case 26:
		vx_prueba_atasco = v;
		fallthrough;
	case 12:
		vx_wdog_fallo(NULL);
		return 0;
	case 13:
		return smp_call_function_single_async(0, &csd4);
	case 14:
		w->lento = true;
		return 0;
	case 22:
		w->tieso = true;
		return 0;
	case 21:
		vx_prueba_dos = true;
		fallthrough;
	case 19:
		set_cpus_allowed_ptr(current, cpumask_of(0));
		smp_call_function_single_async(3, &csd5);
		mdelay(50);
		on_each_cpu(vx_wdog_todos, NULL, 0);
		return 0;
	case 23:
		f = vx_wdog_archivo(VX_COPIA);
		if (!f)
			return -ENOENT;
		set_cpus_allowed_ptr(current, cpumask_of(3));
		inode_lock(file_inode(f));
		vx_wdog_colgar(NULL);
		inode_unlock(file_inode(f));
		fput(f);
		return 0;
	case 18:
		set_cpus_allowed_ptr(current, cpumask_of(3));
		vx_wdog_no_despierta();
		return 0;
	case 17:
		w->avisado = true;
		fallthrough;
	case 15:
		preempt_disable();
		mdelay(90 * MSEC_PER_SEC);
		preempt_enable();
		return 0;
	case 5:
		disable_irq(w->irq);
		w->mudo = true;
		fallthrough;
	case 3:
		return smp_call_function_single_async(0, &csd);
	}
	return -EINVAL;
}
DEFINE_DEBUGFS_ATTRIBUTE(vx_wdog_prueba_fops, NULL, vx_wdog_prueba, "%llu\n");

static int vx_wdog_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res;
	struct vx_wdog *w;
	cpumask_t otros;
	int cpu, irq, rc;

	w = devm_kzalloc(dev, sizeof(*w), GFP_KERNEL);
	if (!w)
		return -ENOMEM;
	w->dev = dev;
	platform_set_drvdata(pdev, w);
	mutex_init(&w->lock);
	init_waitqueue_head(&w->espera);
	INIT_WORK(&w->guardar, vx_wdog_guardar);
	w->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(w->base))
		return PTR_ERR(w->base);
	res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (res)
		w->pshold = devm_ioremap(dev, res->start, resource_size(res));
	if (of_property_read_u32(dev->of_node, "qcom,pet-time", &w->ms_comida))
		w->ms_comida = 15000;
	if (of_property_read_u32(dev->of_node, "qcom,bark-time", &w->ms_aviso))
		w->ms_aviso = 20000;
	if (w->ms_comida + 2000 > w->ms_aviso ||
	    w->ms_aviso > (VX_MAX_S - VX_MORDIDA_S) * 1000)
		return dev_err_probe(dev, -EINVAL, "tiempos no válidos\n");
	dev_info(dev, "sweet guardián: en=%x sts=%x bark=%x bite=%x al llegar\n",
		 readl(w->base + WDT_EN), readl(w->base + WDT_STS),
		 readl(w->base + WDT_BARK), readl(w->base + WDT_BITE));
	if (!activo) {
		vx_wdog_encender(w, false);
		dev_info(dev, "sweet guardián: apagado por parámetro\n");
		return 0;
	}

	for_each_possible_cpu(cpu) {
		INIT_CSD(per_cpu_ptr(&vx_wdog_csd, cpu), vx_wdog_presente, w);
		hrtimer_setup(per_cpu_ptr(&vx_ronda_reloj, cpu), vx_wdog_sigue,
			      CLOCK_MONOTONIC, HRTIMER_MODE_REL_PINNED_HARD);
		INIT_CSD(per_cpu_ptr(&vx_wdog_csd_panico, cpu), vx_wdog_panico_ajeno, NULL);
		INIT_WORK(per_cpu_ptr(&vx_wdog_panico_tarea, cpu), vx_wdog_guardar_panico);
	}
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	w->irq = irq;
	rc = devm_request_irq(dev, irq, vx_wdog_bark, IRQF_NOBALANCING, "vx_wdog_bark", w);
	if (rc)
		return dev_err_probe(dev, rc, "sin IRQ\n");
	/* el 0 es el que más interrupciones atiende y el que más puede colgarse */
	irq_set_affinity(irq, cpumask_of(1));

	w->hilo = kthread_create(vx_wdog_hilo, w, "vx_wdog");
	if (IS_ERR(w->hilo))
		return PTR_ERR(w->hilo);
	/*
	 * Fuera del 0, que es el que más puede colgarse, y del 1, que atiende el bark:
	 * en el mismo núcleo caían los dos. El reloj se queda en el núcleo que lo arma.
	 * Eso pide TIMER_PINNED: los demás, al dormirse, los lleva un núcleo por todos
	 * y, si es el colgado, no saltan (visto en QEMU).
	 */
	cpumask_andnot(&otros, cpu_possible_mask, cpumask_of(0));
	cpumask_clear_cpu(1, &otros);
	if (cpumask_empty(&otros))
		cpumask_copy(&otros, cpu_possible_mask);
	set_cpus_allowed_ptr(w->hilo, &otros);
	wake_up_process(w->hilo);
	w->nb_panico.notifier_call = vx_wdog_panico;
	w->nb_panico.priority = INT_MAX;
	atomic_notifier_chain_register(&panic_notifier_list, &w->nb_panico);
	w->nb_reinicio.notifier_call = vx_wdog_reinicio;
	w->nb_reinicio.priority = 192;
	register_restart_handler(&w->nb_reinicio);
	timer_setup(&w->reloj, vx_wdog_reloj, TIMER_PINNED);
	w->encendido = true;
	vx_wdog_encender(w, true);
	w->toca = true;
	wake_up(&w->espera);
	smp_store_release(&vx_wdog_uno, w);
	debugfs_create_file_unsafe("prueba", 0200, debugfs_create_dir("vx_wdog", NULL), w,
				   &vx_wdog_prueba_fops);
	dev_info(dev, "sweet guardián: encendido, come cada %u s, avisa a los %u s, PS_HOLD %s\n",
		 w->ms_comida / 1000, w->ms_aviso / 1000, w->pshold ? "sí" : "no");
	return 0;
}

static const struct of_device_id vx_wdog_dt[] = {
	{ .compatible = "vortex,sweet-wdog" },
	{}
};

static struct platform_driver vx_wdog_driver = {
	.probe = vx_wdog_probe,
	.driver = {
		.name = "vx_wdog",
		.of_match_table = vx_wdog_dt,
		.pm = pm_sleep_ptr(&vx_wdog_pm),
		.dev_groups = vx_wdog_groups,
		.suppress_bind_attrs = true,
	},
};
/* con los drivers normales: antes no hay a quién vigilar */
builtin_platform_driver(vx_wdog_driver);
