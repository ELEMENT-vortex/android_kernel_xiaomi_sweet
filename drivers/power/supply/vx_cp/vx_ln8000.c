// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: bomba de carga LN8000 (i2c-9 0x51) + algoritmo QC3 para sweet.
 *
 * Versión compacta de ln8000_charger.c + cp_qc30.c (4.14 de Xiaomi). Va en el
 * kernel y se engancha al nodo «vortex,ln8000» del DT. El SMB5 (qcom_smbx)
 * detecta QC3 (APSD 0x48); este driver:
 *   1. limita la carga del SMB5 y sube VBUS con pulsos QC3 (CMD_HVDCP_2)
 *      hasta ~2·VBAT + 150 mV,
 *   2. pasa el LN8000 a conmutación (2:1),
 *   3. apaga la carga de batería del SMB5 (sigue alimentando el sistema),
 *   4. regula IBUS con pulsos según temperaturas y VBAT,
 *   5. vuelve al SMB5 a 5 V por calor, batería alta, fallo o desconexión.
 *
 * Protecciones. Xiaomi deja casi todas las del chip apagadas porque su
 * servicio (mi_thermald) vigila desde fuera; aquí se obedece su nivel de carga
 * (vx_carga_nivel), pero no se depende de él: se encienden y se vigila además
 * por software:
 *   - chip: VBAT OVP, regulación VFLOAT, VAC OVP 11 V, temperatura del chip,
 *     perro guardián de 10 s (si el kernel se cuelga, la bomba se para sola) y,
 *     con corriente estable, corriente inversa, OCP y regulación de IIN. Las NTC
 *     del chip no están conectadas en el sweet (dan fallo fijo): siguen apagadas.
 *   - software: temperatura de batería (sin lectura no hay bomba), del cargador y
 *     de la carcasa, topes de VBAT/IBUS/VBUS/IBAT, corriente casi nula (evita que
 *     la bomba eleve el puerto a 2·VBAT sin cargador), ADC congelado, tiempo.
 *   - sistema: no se suspende con la bomba en marcha y la para al suspender,
 *     reiniciar o apagar.
 *
 * vx_activo es 1 por defecto desde la video78 (probado con el cargador de 33 W
 * el 20/12: entrada, guardián y cable). Con 0 no hace nada hasta que se pide.
 */
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/power/vx_carga.h>
#include <linux/power_supply.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/suspend.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

/* ---- parámetros ---- */
static bool vx_activo = true;
static int vx_activo_poner(const char *val, const struct kernel_param *kp);
static const struct kernel_param_ops vx_activo_ops = {
	.flags = KERNEL_PARAM_OPS_FL_NOARG,
	.set = vx_activo_poner,
	.get = param_get_bool,
};
module_param_cb(vx_activo, &vx_activo_ops, &vx_activo, 0644);
MODULE_PARM_DESC(vx_activo, "algoritmo de bomba activo");
/*
 * De fábrica, 2100 con un cargador de 18 W y 2700 con uno de 27 W o más. Aquí no
 * se distinguen: 2100. Solo con la batería por debajo de 36 °C; por encima
 * siguen los topes de ibus_objetivo().
 */
static int vx_ibus_max_ma = 2100;
module_param(vx_ibus_max_ma, int, 0644);
static int vx_cap_max = 85;		/* % a partir del que no entra */
module_param(vx_cap_max, int, 0644);
static int vx_taper_ma = 700;		/* IBUS de fin (≈1,4 A de batería) */
module_param(vx_taper_ma, int, 0644);
static int vx_max_min = 150;		/* minutos seguidos como mucho */
module_param(vx_max_min, int, 0644);
static bool vx_ocp_hw = true;		/* OCP y regulación de IIN del chip */
module_param(vx_ocp_hw, bool, 0644);
static bool vx_wdt = true;		/* perro guardián del chip */
module_param(vx_wdt, bool, 0644);
static int vx_estado;
module_param(vx_estado, int, 0444);
MODULE_PARM_DESC(vx_estado, "0 reposo, 1 subiendo VBUS, 2 bomba, 3 SMB5 (salida), 4 fallo");
static int vx_log = 1;			/* 0 nada, 1 cada 5 s, 2 cada ciclo */
module_param(vx_log, int, 0644);
/* Pruebas: temperatura de batería forzada (décimas de °C; -1000 = no) */
static int vx_temp_forzada = -1000;
module_param(vx_temp_forzada, int, 0644);
/* Pruebas: segundos sin hablar con el chip, con la bomba en marcha (guardián) */
static int vx_prueba_mudo;
module_param(vx_prueba_mudo, int, 0644);

/* ---- límites ---- */
#define VX_VBAT_MAX_MV		4400	/* el mismo tope que el SMB5 */
#define VX_VFLOAT_MV		4430	/* regulación del chip; OVP = 1,02x (4,52 V) */
#define VX_VBAT_CORTE_MV	4460	/* salida inmediata */
#define VX_VBAT_MIN_MV		3500
#define VX_IBUS_TOPE_MA		2700	/* HVDCP3_CLASS_B_BUS_CURRENT_MA */
#define VX_IBUS_MAS		200	/* HVDCP3_IBUS_PLUS_DEV_VAL */
#define VX_IBUS_MENOS		550	/* HVDCP3_IBUS_MINUS_DEV_VAL */
#define VX_IBUS_CORTE		700	/* por encima del máximo: salida inmediata */
#define VX_IBUS_NULA_MA		100
#define VX_VBUS_SUBIR_MV	9500
#define VX_VBUS_MAX_MV		9800
#define VX_VBUS_CORTE_MV	10500
#define VX_MAX_PULSOS		23	/* MAX_PLUSE_COUNT_ALLOWED */
/* décimas de °C */
#define VX_T_MIN_ENTRADA	150
#define VX_T_MIN		130
#define VX_T_ENTRADA		390
#define VX_T_SALIDA		420
#define VX_TDIE_ENTRADA		650
#define VX_TDIE_SALIDA		850
#define VX_TCARG_ENTRADA	550
#define VX_TCARG_SALIDA		700
#define VX_TPIEL_ENTRADA	410
#define VX_TPIEL_SALIDA		460

/* ---- LN8000 ---- */
#define LN_DEVICE_ID		0x00
#define LN_SYS_STS		0x03	/* y SAFETY, FAULT1, FAULT2 */
#define LN_ADC01_STS		0x09
#define LN_IIN_CTRL		0x1b
#define LN_REGULATION_CTRL	0x1c
#define LN_SYS_CTRL		0x1e
#define LN_GLITCH_CTRL		0x20
#define LN_FAULT_CTRL		0x21
#define LN_NTC_CTRL		0x22
#define LN_ADC_CTRL		0x23
#define LN_ADC_CFG		0x24
#define LN_RECOVERY_CTRL	0x25
#define LN_TIMER_CTRL		0x26
#define LN_THRESHOLD_CTRL	0x27
#define LN_V_FLOAT_CTRL		0x28
#define LN_CHARGE_CTRL		0x29

/* SYS_STS */
#define LN_STS_IIN_LOOP		BIT(7)
#define LN_STS_VFLOAT_LOOP	BIT(6)
#define LN_STS_SWITCHING	BIT(2)
/* SAFETY_STS (los de NTC, bits 4:3, van siempre a 1 en el sweet) */
#define LN_SAF_TEMP_MAX		BIT(6)
#define LN_SAF_REV_IIN		BIT(2)
/* FAULT1_STS */
#define LN_F1_WDT		BIT(7)
#define LN_F1_VBAT_OV		BIT(6)
#define LN_F1_VAC_OV		BIT(3)
#define LN_F1_VIN_OV		BIT(1)
#define LN_F1_GRAVES		(LN_F1_WDT | LN_F1_VBAT_OV | LN_F1_VAC_OV | LN_F1_VIN_OV)
/* FAULT2_STS */
#define LN_F2_IIN_OC		BIT(7)
/* REGULATION_CTRL */
#define LN_REG_VFLOAT_INT	BIT(7)
#define LN_REG_IIN_INT		BIT(6)
#define LN_REG_VFLOAT_OFF	BIT(5)
#define LN_REG_IIN_OFF		BIT(4)
#define LN_REG_TEMP_MAX_EN	BIT(2)
#define LN_REG_TEMP_REG_EN	BIT(1)
/* SYS_CTRL */
#define LN_SYS_STANDBY_EN	BIT(3)
#define LN_SYS_REV_IIN_DET	BIT(2)
#define LN_SYS_EN_1TO1		BIT(0)
/* FAULT_CTRL: 1 = protección apagada */
#define LN_FC_IIN_OCP_OFF	BIT(6)
#define LN_FC_VBAT_OV_OFF	BIT(5)
#define LN_FC_VAC_OV_OFF	BIT(4)
#define LN_FC_VAC_UV_OFF	BIT(3)
#define LN_FC_VIN_OV_OFF	BIT(2)
/* TIMER_CTRL */
#define LN_TIM_WDT_EN		BIT(7)
#define LN_TIM_WDT_CFG		GENMASK(6, 5)
#define LN_TIM_WDT_10S		(1 << 5)
#define LN_TIM_LIMPIAR		BIT(2)
#define LN_TIM_PAUSA_ADC	BIT(1)
/* ADC_CTRL 7:5 */
#define LN_ADC_AUTO_HIB		0x0
#define LN_ADC_APAGADO		0x2
#define LN_ADC_NORMAL		0x6

/* ---- SMB5 (PM6150, base 0x1000) ---- */
#define SMB_BASE		0x1000
#define SMB_CHARGING_ENABLE_CMD	0x042
#define SMB_FCC_CFG		0x061	/* 50 mA/paso */
#define SMB_APSD_STATUS		0x307
#define SMB_APSD_RESULT		0x308
#define SMB_INT_RT_USBIN	0x310	/* USBIN_PLUGIN_RT_STS = BIT(4) */
#define SMB_CMD_IL		0x340	/* bit 0: entrada USB suspendida */
#define SMB_CMD_HVDCP_2		0x343
#define SMB_HVDCP_INC		BIT(0)
#define SMB_HVDCP_DEC		BIT(1)
#define SMB_HVDCP_FORCE_5V	BIT(3)
#define SMB_ADAPTER_ALLOW	0x360
#define SMB_ALLOW_5V_TO_12V	0x0c
#define SMB_ICL_CFG		0x370	/* 50 mA/paso */
#define SMB_AICL_CMD		0x644
#define SMB_RESTART_AICL	BIT(1)
#define SMB_QC3_BIT		BIT(6)
/*
 * Límites del SMB5 mientras sube VBUS y con la bomba. Son valores que
 * qcom_smbx no escribe nunca (500, 1000, 1500, 2000, 2500 y el máximo del DT en
 * la FCC; 500, 1500 y el máximo en el ICL): si al salir el registro tiene otro,
 * es que lo cambió él (zona térmica, otro cargador) y manda el suyo.
 */
#define SMB_LIM_FCC		(450 / 50)
#define SMB_LIM_ICL		(1050 / 50)

enum { E_REPOSO, E_SUBIENDO, E_BOMBA, E_SMB5, E_FALLO };

struct vx_cp {
	struct mutex lock;		/* ciclo() frente a los avisos del sistema */
	struct i2c_client *cl;
	struct regmap *smb;
	struct power_supply *bat;
	struct thermal_zone_device *tz_carg, *tz_piel;
	struct wakeup_source *ws;
	struct notifier_block nb_psy, nb_pm, nb_reinicio;
	struct delayed_work work;
	bool parado;			/* suspendiendo, reiniciando o descargando */

	int estado;
	unsigned long t_estado;		/* jiffies de entrada en el estado */
	unsigned long t_no_antes;	/* no volver a entrar hasta entonces */
	unsigned long t_mudo;		/* fin de la prueba del guardián */
	int pulsos;			/* pulsos QC3 netos enviados */
	int ciclo;
	int intentos;			/* salidas por fallo con este cable */
	int taper, nula, sin_temp, congelado, reforzar;
	bool fin;			/* carga rápida acabada hasta reconectar */
	bool prot;			/* RCP y OCP del chip encendidas */
	bool sin_parar;			/* el chip no confirmó la parada */

	bool smb_limitado;
	unsigned int fcc_ant, icl_ant;

	/* medidas */
	u8 adc[8], sts[4];
	int vbus, ibus, vbat, tdie;	/* mV, mA, mV, °C·10 */
	int t_bat, cap, ibat, vbat_qg;	/* °C·10, %, mA, mV */
	int t_carg, t_piel;		/* °C·10; INT_MIN = sin sensor */
};

static struct vx_cp *g;
/* g sirve para el parámetro vx_activo: desde el final del probe hasta el remove */
static DEFINE_MUTEX(vx_listo_lock);
static bool vx_listo;

bool vx_cp_bombeando(void)
{
	return READ_ONCE(vx_estado) == E_BOMBA;
}

static bool en_marcha(void)
{
	return g->estado == E_SUBIENDO || g->estado == E_BOMBA;
}

/* ---- acceso ---- */
static int ln_rd(u8 r)
{
	int i, x = -EIO;

	for (i = 0; i < 3; i++) {
		x = i2c_smbus_read_byte_data(g->cl, r);
		if (x >= 0)
			break;
	}
	return x;
}

static int ln_wr(u8 r, u8 v)
{
	int i, x = -EIO;

	for (i = 0; i < 3; i++) {
		x = i2c_smbus_write_byte_data(g->cl, r, v);
		if (x >= 0)
			break;
	}
	return x;
}

static int ln_upd(u8 r, u8 m, u8 v)
{
	int x = ln_rd(r);

	if (x < 0)
		return x;
	return ln_wr(r, (x & ~m) | (v & m));
}

/* Si la lectura falla devuelve 0: ni cargador ni QC3, es decir, parar. */
static unsigned int smb_rd(unsigned int r)
{
	unsigned int v = 0;

	if (regmap_read(g->smb, SMB_BASE + r, &v))
		return 0;
	return v;
}

static void smb_wr(unsigned int r, unsigned int v)
{
	if (regmap_write(g->smb, SMB_BASE + r, v))
		pr_err("vx_ln8000: fallo al escribir 0x%04x\n", SMB_BASE + r);
}

static void smb_upd(unsigned int r, unsigned int m, unsigned int v)
{
	if (regmap_update_bits(g->smb, SMB_BASE + r, m, v))
		pr_err("vx_ln8000: fallo al escribir 0x%04x\n", SMB_BASE + r);
}

/* ---- LN8000 ---- */
static int ibus_max(void)
{
	return clamp(vx_ibus_max_ma, 500, VX_IBUS_TOPE_MA);
}

/* Para la bomba y lo comprueba en el chip. */
static int ln_parar(void)
{
	int i, x;

	for (i = 0; i < 5; i++) {
		ln_upd(LN_SYS_CTRL, LN_SYS_STANDBY_EN | LN_SYS_EN_1TO1,
		       LN_SYS_STANDBY_EN);
		usleep_range(5000, 6000);
		x = ln_rd(LN_SYS_STS);
		if (x >= 0 && !(x & LN_STS_SWITCHING)) {
			ln_upd(LN_TIMER_CTRL, LN_TIM_WDT_EN, 0);
			g->sin_parar = false;
			return 0;
		}
	}
	g->sin_parar = true;
	pr_err("vx_ln8000: el chip no confirma la parada (%d)\n", x);
	return -EIO;
}

static int ln_arrancar(void)
{
	int tim;

	ln_upd(LN_TIMER_CTRL, LN_TIM_WDT_EN | LN_TIM_WDT_CFG,
	       LN_TIM_WDT_10S | (vx_wdt ? LN_TIM_WDT_EN : 0));
	tim = ln_rd(LN_TIMER_CTRL);
	if (tim < 0 || !(tim & LN_TIM_WDT_EN) != !vx_wdt)
		return -EIO;
	/*
	 * La detección de corriente inversa salta en el arranque: se enciende
	 * cuando ya pasa corriente (igual que Xiaomi).
	 */
	g->prot = false;
	return ln_upd(LN_SYS_CTRL, LN_SYS_STANDBY_EN | LN_SYS_EN_1TO1 | LN_SYS_REV_IIN_DET, 0);
}

/* Bomba parada, protecciones puestas. Error si algún registro no queda. */
static int ln_init(void)
{
	const u8 vfloat = (VX_VFLOAT_MV - 3725) / 5;
	const u8 iin = (ibus_max() + 400) / 50;
	int rc, reg, fc;

	rc = ln_parar();
	if (rc)
		return rc;

	ln_wr(LN_V_FLOAT_CTRL, vfloat);
	ln_upd(LN_GLITCH_CTRL, 0x3 << 2, 0x1 << 2);		/* VAC OVP 11 V */
	ln_upd(LN_IIN_CTRL, 0x7f, iin);				/* OCP = +0,7 A */
	ln_wr(LN_NTC_CTRL, 226);
	ln_upd(LN_ADC_CTRL, 0x3, 0);
	ln_upd(LN_RECOVERY_CTRL, 0xf0 | 0x3, 0);		/* sin auto-recovery ni NTC */
	/* regulación VFLOAT y corte por temperatura del chip; IIN, más tarde */
	ln_upd(LN_REGULATION_CTRL, 0xff & ~BIT(0),
	       LN_REG_VFLOAT_INT | LN_REG_IIN_OFF | LN_REG_TEMP_MAX_EN);
	ln_upd(LN_FAULT_CTRL, LN_FC_IIN_OCP_OFF | LN_FC_VBAT_OV_OFF | LN_FC_VAC_OV_OFF |
	       LN_FC_VAC_UV_OFF | LN_FC_VIN_OV_OFF, LN_FC_IIN_OCP_OFF);
	ln_upd(LN_SYS_CTRL, LN_SYS_REV_IIN_DET, 0);
	ln_upd(LN_ADC_CTRL, 0x7 << 5, LN_ADC_APAGADO << 5);
	ln_wr(LN_ADC_CFG, 0x3e);				/* todos los canales */
	ln_upd(LN_ADC_CTRL, 0x7 << 5, LN_ADC_NORMAL << 5);
	ln_upd(LN_CHARGE_CTRL, BIT(7), BIT(7));
	ln_wr(LN_THRESHOLD_CTRL, 0x0e);
	/* borra los fallos memorizados; el guardián se arma al arrancar la bomba */
	ln_upd(LN_TIMER_CTRL, LN_TIM_LIMPIAR, LN_TIM_LIMPIAR);
	ln_upd(LN_TIMER_CTRL, LN_TIM_LIMPIAR | LN_TIM_WDT_EN | LN_TIM_PAUSA_ADC, 0);

	reg = ln_rd(LN_REGULATION_CTRL);
	fc = ln_rd(LN_FAULT_CTRL);
	if (reg < 0 || fc < 0 || ln_rd(LN_V_FLOAT_CTRL) != vfloat ||
	    (reg & (LN_REG_VFLOAT_OFF | LN_REG_TEMP_MAX_EN)) != LN_REG_TEMP_MAX_EN ||
	    (fc & (LN_FC_VBAT_OV_OFF | LN_FC_VAC_OV_OFF | LN_FC_VIN_OV_OFF))) {
		pr_err("vx_ln8000: protecciones mal puestas (1c=%02x 21=%02x)\n", reg, fc);
		return -EIO;
	}
	return 0;
}

/* Con corriente estable: inversa, OCP y regulación de IIN del chip. */
static void ln_proteger(void)
{
	ln_upd(LN_SYS_CTRL, LN_SYS_REV_IIN_DET, LN_SYS_REV_IIN_DET);
	if (vx_ocp_hw) {
		ln_upd(LN_FAULT_CTRL, LN_FC_IIN_OCP_OFF, 0);
		ln_upd(LN_REGULATION_CTRL, LN_REG_IIN_OFF | LN_REG_IIN_INT, LN_REG_IIN_INT);
	}
	g->prot = true;
}

/* ADC: pausa la actualización, lee ADC01..ADC08 de una vez y reanuda. */
static int ln_adc(void)
{
	u8 a[8], s[4];
	int i, n, rc = -EIO;

	for (i = 0; i < 3; i++) {
		ln_upd(LN_TIMER_CTRL, LN_TIM_PAUSA_ADC, LN_TIM_PAUSA_ADC);
		n = i2c_smbus_read_i2c_block_data(g->cl, LN_ADC01_STS, 8, a);
		ln_upd(LN_TIMER_CTRL, LN_TIM_PAUSA_ADC, 0);
		if (n == 8 && i2c_smbus_read_i2c_block_data(g->cl, LN_SYS_STS, 4, s) == 4) {
			rc = 0;
			break;
		}
	}
	if (rc)
		return rc;

	if (memcmp(a, g->adc, 6))
		g->congelado = 0;
	else
		g->congelado++;
	memcpy(g->adc, a, sizeof(a));
	memcpy(g->sts, s, sizeof(s));

	g->ibus = ((((a[1] & 0x03) << 8) | a[0]) * 4890) / 1000;
	g->vbus = (((a[3] & 0x3f) << 4) | ((a[2] & 0xf0) >> 4)) * 16;
	g->vbat = (((a[6] & 0x03) << 8) | a[5]) * 5;
	g->tdie = clamp((935 - (((a[7] & 0x0f) << 6) | ((a[6] & 0xfc) >> 2))) * 4350 / 1000,
			-250, 1600);
	return 0;
}

/* ---- batería y temperaturas ---- */
static int tz_leer(struct thermal_zone_device *tz)
{
	int t;

	if (IS_ERR_OR_NULL(tz) || thermal_zone_get_temp(tz, &t))
		return INT_MIN;
	t /= 100;
	return t < -300 || t > 1250 ? INT_MIN : t;
}

/* Sin temperatura de batería dos ciclos seguidos no hay bomba. */
static void bat_leer(void)
{
	union power_supply_propval v;

	if (!g->bat)
		g->bat = power_supply_get_by_name("battery");
	if (g->bat && !power_supply_get_property(g->bat, POWER_SUPPLY_PROP_TEMP, &v) &&
	    v.intval > -300 && v.intval < 1000) {
		g->t_bat = v.intval;
		g->sin_temp = 0;
	} else {
		g->sin_temp++;
	}
	if (vx_temp_forzada > -1000)
		g->t_bat = vx_temp_forzada;
	if (g->bat) {
		if (!power_supply_get_property(g->bat, POWER_SUPPLY_PROP_CAPACITY, &v))
			g->cap = v.intval;
		if (!power_supply_get_property(g->bat, POWER_SUPPLY_PROP_CURRENT_NOW, &v))
			g->ibat = v.intval / 1000;
		if (!power_supply_get_property(g->bat, POWER_SUPPLY_PROP_VOLTAGE_NOW, &v))
			g->vbat_qg = v.intval / 1000;
	}
	if (!en_marcha() || g->ciclo % 8 == 0) {
		g->t_carg = tz_leer(g->tz_carg);
		g->t_piel = tz_leer(g->tz_piel);
	}
}

/* ---- SMB5 ---- */
static bool usb_presente(void)
{
	return smb_rd(SMB_INT_RT_USBIN) & BIT(4);
}

static bool es_qc3(void)
{
	return (smb_rd(SMB_APSD_STATUS) & BIT(0)) &&
	       (smb_rd(SMB_APSD_RESULT) & SMB_QC3_BIT);
}

static void pulso(bool sube)
{
	smb_wr(SMB_CMD_HVDCP_2, sube ? SMB_HVDCP_INC : SMB_HVDCP_DEC);
	g->pulsos += sube ? 1 : -1;
}

/* Antes de subir VBUS: poca carga y poca entrada por el SMB5. */
static int smb_limitar(void)
{
	if (g->smb_limitado)
		return 0;
	if (regmap_read(g->smb, SMB_BASE + SMB_FCC_CFG, &g->fcc_ant) ||
	    regmap_read(g->smb, SMB_BASE + SMB_ICL_CFG, &g->icl_ant))
		return -EIO;
	g->smb_limitado = true;
	if (g->fcc_ant > SMB_LIM_FCC)
		smb_wr(SMB_FCC_CFG, SMB_LIM_FCC);
	if (g->icl_ant > SMB_LIM_ICL)
		smb_wr(SMB_ICL_CFG, SMB_LIM_ICL);
	return 0;
}

static void smb_restaurar(void)
{
	if (!g->smb_limitado)
		return;
	if (smb_rd(SMB_FCC_CFG) == SMB_LIM_FCC)
		smb_wr(SMB_FCC_CFG, g->fcc_ant);
	if (smb_rd(SMB_ICL_CFG) == SMB_LIM_ICL) {
		smb_wr(SMB_ICL_CFG, g->icl_ant);
		/* AICL no sube solo después de un límite más bajo */
		smb_upd(SMB_AICL_CMD, SMB_RESTART_AICL, SMB_RESTART_AICL);
	}
	smb_upd(SMB_CHARGING_ENABLE_CMD, BIT(0), BIT(0));
	g->smb_limitado = false;
}

/* ---- máquina de estados ---- */
static void set_estado(int e, const char *motivo)
{
	if (e != g->estado)
		pr_info("vx_ln8000: estado %d -> %d (%s) vbus=%d ibus=%d vbat=%d ibat=%d t=%d cap=%d tdie=%d pulsos=%d sts=%*ph\n",
			g->estado, e, motivo, g->vbus, g->ibus, g->vbat, g->ibat,
			g->t_bat, g->cap, g->tdie, g->pulsos, 4, g->sts);
	g->estado = e;
	g->t_estado = jiffies;
	vx_estado = e;
	if (en_marcha())
		__pm_stay_awake(g->ws);
	else
		__pm_relax(g->ws);
}

/*
 * Para la bomba, pide 5 V y devuelve la carga al SMB5. espera_s: tiempo antes de
 * volver a intentarlo.
 */
static void salir(int e, const char *motivo, int espera_s)
{
	int i;

	ln_parar();
	smb_wr(SMB_CMD_HVDCP_2, SMB_HVDCP_FORCE_5V);
	set_estado(e, motivo);
	g->pulsos = 0;
	g->reforzar = 0;
	g->t_no_antes = jiffies + msecs_to_jiffies(espera_s * 1000);
	/* que VBUS baje antes de devolver la corriente entera al SMB5 */
	for (i = 0; i < 10; i++) {
		msleep(50);
		if (ln_adc() || g->vbus < 6500)
			break;
	}
	smb_restaurar();
	ln_upd(LN_ADC_CTRL, 0x7 << 5, LN_ADC_AUTO_HIB << 5);
}

/* Salida por algo que no debería pasar: tres veces y no se vuelve a probar. */
static void salir_fallo(const char *motivo)
{
	if (++g->intentos >= 3)
		salir(E_FALLO, motivo, 0);
	else
		salir(E_SMB5, motivo, 30);
}

static void desconectado(void)
{
	if (g->estado != E_REPOSO || g->smb_limitado) {
		ln_parar();
		smb_wr(SMB_CMD_HVDCP_2, SMB_HVDCP_FORCE_5V);
		smb_restaurar();
		ln_upd(LN_ADC_CTRL, 0x7 << 5, LN_ADC_AUTO_HIB << 5);
		set_estado(E_REPOSO, "desconectado");
	}
	g->pulsos = 0;
	g->intentos = 0;
	g->fin = false;
	g->t_no_antes = jiffies;
}

/* qcom,thermal-fcc-qc3-cp: corriente de batería por nivel térmico, en mA */
static const u16 vx_nivel_ibat[VX_NIVEL_SIN_CARGA + 1] = {
	6000, 5000, 4500, 4000, 3500, 3300, 3200, 3100,
	3000, 2800, 2600, 2400, 2200, 2000, 2000, 0,
};

static int ibus_objetivo(void)
{
	int m = min(ibus_max(), vx_nivel_ibat[vx_carga_nivel()] / 2);

	if (g->t_bat >= 400 || g->t_piel >= 435)
		return min(m, 1000);
	if (g->t_bat >= 360 || g->t_bat < 150 || g->t_piel >= 410)
		return min(m, 1500);
	return m;
}

/* Calor o frío: salida normal, se vuelve a entrar cuando se pase. */
static const char *fuera_de_temperatura(void)
{
	if (g->t_bat >= VX_T_SALIDA)
		return "batería caliente";
	if (g->t_bat < VX_T_MIN)
		return "batería fría";
	if (g->tdie >= VX_TDIE_SALIDA)
		return "LN8000 caliente";
	if (g->t_carg >= VX_TCARG_SALIDA)
		return "cargador caliente";
	if (g->t_piel >= VX_TPIEL_SALIDA)
		return "carcasa caliente";
	if (vx_carga_nivel() >= VX_NIVEL_SIN_CARGA)
		return "carga cortada por temperatura";
	return NULL;
}

/* Comunes a subir VBUS y a bombear: fallo si no es NULL. */
static const char *fuera_de_limites(void)
{
	if (g->sin_temp > 1)
		return "sin temperatura de batería";
	if (g->vbat >= VX_VBAT_CORTE_MV)
		return "VBAT alta";
	if (g->vbus >= VX_VBUS_CORTE_MV)
		return "VBUS alto";
	if (g->sts[2] & LN_F1_GRAVES)
		return g->sts[2] & LN_F1_WDT ? "guardián del chip" : "sobretensión (chip)";
	if (g->sts[1] & LN_SAF_TEMP_MAX)
		return "temperatura máxima (chip)";
	if (!es_qc3())
		return "sin QC3";
	if (smb_rd(SMB_CMD_IL) & BIT(0))
		return "entrada USB suspendida";
	return NULL;
}

static bool puede_entrar(void)
{
	return vx_activo && !g->fin && !g->sin_parar && !g->sin_temp &&
	       vx_carga_nivel() < VX_NIVEL_SIN_CARGA &&
	       time_after_eq(jiffies, g->t_no_antes) &&
	       g->t_bat >= VX_T_MIN_ENTRADA && g->t_bat <= VX_T_ENTRADA &&
	       g->tdie < VX_TDIE_ENTRADA && g->t_carg < VX_TCARG_ENTRADA &&
	       g->t_piel < VX_TPIEL_ENTRADA && g->cap < vx_cap_max &&
	       g->vbat >= VX_VBAT_MIN_MV && g->vbat < VX_VBAT_MAX_MV - 100 &&
	       abs(g->vbat - g->vbat_qg) < 250 &&	/* los dos medidores de acuerdo */
	       (smb_rd(SMB_CHARGING_ENABLE_CMD) & BIT(0)) &&
	       !(smb_rd(SMB_CMD_IL) & BIT(0));
}

static int ciclo_subiendo(void)
{
	const char *m = fuera_de_limites();
	int i;

	if (m) {
		salir_fallo(m);
		return 1000;
	}
	m = fuera_de_temperatura();
	if (m || !vx_activo) {
		salir(E_SMB5, m ?: "desactivado", 120);
		return 1000;
	}
	if (g->vbus < 4000 && g->pulsos > 2) {
		salir_fallo("VBUS caído");
		return 1000;
	}
	if (time_after(jiffies, g->t_estado + msecs_to_jiffies(10000))) {
		salir_fallo("VBUS no se estabiliza");
		return 1000;
	}
	if (g->vbus < 2 * g->vbat + 150) {
		/* FAKE_HVDCP3: dice QC3 y no sube */
		if (g->pulsos >= 8 && g->vbus < 5500) {
			salir(E_FALLO, "QC3 falso", 0);
			return 1000;
		}
		if (g->pulsos >= VX_MAX_PULSOS) {
			salir_fallo("VBUS no sube");
			return 1000;
		}
		pulso(true);
		return 150;
	}
	if (g->vbus > 2 * g->vbat + 500) {
		pulso(false);
		return 150;
	}

	for (i = ln_arrancar() ? 4 : 0; i < 4; i++) {
		msleep(30);
		if (!ln_adc() && (g->sts[0] & LN_STS_SWITCHING))
			break;
	}
	if (i == 4) {
		salir_fallo("LN8000 no conmuta");
		return 1000;
	}
	smb_upd(SMB_CHARGING_ENABLE_CMD, BIT(0), 0);
	g->taper = 0;
	g->nula = 0;
	g->congelado = 0;
	set_estado(E_BOMBA, "conmutando");
	return 300;
}

static int ciclo_bomba(void)
{
	const char *m;
	int obj;

	if (!(g->sts[0] & LN_STS_SWITCHING)) {
		salir_fallo(g->sts[2] & LN_F1_WDT ? "parada por el guardián del chip" :
			    g->sts[3] & LN_F2_IIN_OC ? "parada por OCP del chip" :
			    g->sts[1] & LN_SAF_REV_IIN ? "parada por corriente inversa" :
			    "LN8000 dejó de conmutar");
		return 1000;
	}
	m = fuera_de_limites();
	if (!m && g->ibus > ibus_max() + VX_IBUS_CORTE)
		m = "IBUS alta";
	if (!m && g->ibat > 2 * ibus_max() + 1500)
		m = "IBAT alta";
	if (!m && g->congelado > 20)
		m = "ADC congelado";
	if (m) {
		salir_fallo(m);
		return 1000;
	}
	m = fuera_de_temperatura();
	if (m) {
		salir(E_SMB5, m, 120);
		return 1000;
	}
	if (!vx_activo) {
		salir(E_SMB5, "desactivado", 0);
		return 1000;
	}
	if (time_after(jiffies, g->t_estado + msecs_to_jiffies(vx_max_min * 60000))) {
		g->fin = true;
		salir(E_SMB5, "tiempo máximo", 0);
		return 1000;
	}
	/*
	 * Casi sin corriente: si se ha quitado el cargador, la bomba trabaja al
	 * revés y mantiene 2·VBAT en el puerto, y así «cable puesto» no cambia.
	 */
	if (g->ibus < VX_IBUS_NULA_MA) {
		if (++g->nula > 3) {
			salir_fallo("sin corriente de entrada");
			return 1000;
		}
	} else {
		g->nula = 0;
	}
	if (!g->prot && g->ibus > 400)
		ln_proteger();

	/*
	 * Un pulso son 200 mV y puede mover IBUS varios cientos de mA: con una
	 * banda más estrecha que eso subiría y bajaría sin parar. Valores de
	 * cp_qc30.
	 */
	obj = ibus_objetivo();
	if (g->vbat > VX_VBAT_MAX_MV || g->ibus > obj + VX_IBUS_MAS ||
	    g->vbus > VX_VBUS_MAX_MV ||
	    (g->sts[0] & (LN_STS_VFLOAT_LOOP | LN_STS_IIN_LOOP)))
		pulso(false);
	else if (g->ibus < obj - VX_IBUS_MENOS && g->vbat < VX_VBAT_MAX_MV - 50 &&
		 g->vbus < VX_VBUS_SUBIR_MV && g->pulsos < VX_MAX_PULSOS)
		pulso(true);

	/* fin: VBAT arriba y corriente baja durante 3 s */
	if (g->vbat > VX_VBAT_MAX_MV - 100 && g->ibus < vx_taper_ma) {
		if (++g->taper > 10) {
			g->fin = true;	/* no volver hasta reconectar */
			salir(E_SMB5, "fin (batería alta)", 0);
			return 1000;
		}
	} else {
		g->taper = 0;
	}
	return g->nula ? 100 : 300;
}

/*
 * Desactivado y con la bomba parada del todo: no se mira nada ni se retiene el
 * teléfono despierto. Lo arranca el parámetro vx_activo.
 */
static bool vx_ocioso(void)
{
	return !READ_ONCE(vx_activo) && g->estado == E_REPOSO && !g->sin_parar &&
	       !g->smb_limitado;
}

/* Devuelve los ms hasta el siguiente; 0 = esperar al aviso del cargador. */
static int ciclo(void)
{
	int ms;

	if (vx_ocioso())
		return 0;
	g->ciclo++;
	if (!usb_presente()) {
		desconectado();
		return g->sin_parar ? 1000 : 0;
	}

	bat_leer();

	/* prueba del guardián: nada de I2C con el chip, solo mirar la batería */
	if (g->estado == E_BOMBA && vx_prueba_mudo > 0) {
		pr_info("vx_ln8000: prueba del guardián, %d s sin hablar con el chip\n",
			vx_prueba_mudo);
		g->t_mudo = jiffies + msecs_to_jiffies(min(vx_prueba_mudo, 30) * 1000);
		vx_prueba_mudo = 0;
	}
	if (g->t_mudo) {
		if (g->estado == E_BOMBA && time_before(jiffies, g->t_mudo) &&
		    !g->sin_temp && g->t_bat < VX_T_SALIDA && g->vbat_qg < VX_VBAT_MAX_MV) {
			pr_info("vx_ln8000: mudo, ibat=%d vbat=%d t=%d\n", g->ibat,
				g->vbat_qg, g->t_bat);
			return 1000;
		}
		g->t_mudo = 0;
	}

	if (ln_adc()) {
		if (en_marcha())
			salir_fallo("error I2C");
		return g->estado == E_FALLO && !g->sin_parar ? 10000 : 1000;
	}

	switch (g->estado) {
	case E_REPOSO:
	case E_SMB5:
		if (g->sin_parar)
			ln_parar();
		/* 5 V pedidos al salir: insistir si VBUS sigue alto */
		if (g->estado == E_SMB5 && g->vbus > 6500 && g->reforzar++ < 5)
			smb_wr(SMB_CMD_HVDCP_2, SMB_HVDCP_FORCE_5V);
		if (!vx_activo && !g->sin_parar &&
		    (g->estado == E_REPOSO || g->vbus <= 6500 || g->reforzar >= 5))
			return 0;
		if (!es_qc3())
			return 30000;
		if (!puede_entrar())
			return g->vbus > 6500 && g->reforzar < 5 ? 2000 : 10000;
		if (ln_init() || smb_limitar()) {
			salir_fallo("no se pudo preparar");
			return 5000;
		}
		smb_wr(SMB_ADAPTER_ALLOW, SMB_ALLOW_5V_TO_12V);
		g->pulsos = 0;
		set_estado(E_SUBIENDO, "QC3 y batería en rango");
		ms = 300;
		break;
	case E_SUBIENDO:
		ms = ciclo_subiendo();
		break;
	case E_BOMBA:
		ms = ciclo_bomba();
		break;
	default:
		if (g->sin_parar)
			ln_parar();
		ms = g->sin_parar ? 1000 : vx_activo ? 30000 : 0;
		break;
	}

	if (vx_log && en_marcha() &&
	    (vx_log > 1 || g->ciclo % (g->estado == E_BOMBA ? 17 : 4) == 0))
		pr_info("vx_ln8000: e=%d vbus=%d ibus=%d vbat=%d/%d ibat=%d t=%d tdie=%d carg=%d piel=%d cap=%d p=%d obj=%d sts=%*ph\n",
			g->estado, g->vbus, g->ibus, g->vbat, g->vbat_qg, g->ibat,
			g->t_bat, g->tdie, g->t_carg, g->t_piel, g->cap, g->pulsos,
			ibus_objetivo(), 4, g->sts);
	return ms;
}

static void vx_work(struct work_struct *w)
{
	int ms;

	mutex_lock(&g->lock);
	if (!g->parado) {
		ms = ciclo();
		if (ms)
			schedule_delayed_work(&g->work, msecs_to_jiffies(ms));
	}
	mutex_unlock(&g->lock);
}

/* ---- avisos ---- */
static int vx_psy_aviso(struct notifier_block *nb, unsigned long ev, void *data)
{
	struct power_supply *psy = data;

	if (ev != PSY_EVENT_PROP_CHANGED || psy->desc->type != POWER_SUPPLY_TYPE_USB)
		return NOTIFY_OK;
	/* con la bomba en marcha el ciclo ya va solo */
	if (!READ_ONCE(g->parado) && !en_marcha() && !vx_ocioso()) {
		pm_wakeup_ws_event(g->ws, 3000, false);
		mod_delayed_work(system_wq, &g->work, msecs_to_jiffies(200));
	}
	return NOTIFY_OK;
}

static int vx_activo_poner(const char *val, const struct kernel_param *kp)
{
	int rc;

	mutex_lock(&vx_listo_lock);
	rc = param_set_bool(val, kp);
	if (!rc && vx_listo)
		mod_delayed_work(system_wq, &g->work, msecs_to_jiffies(200));
	mutex_unlock(&vx_listo_lock);
	return rc;
}

static void vx_parar_todo(const char *motivo)
{
	mutex_lock(&g->lock);
	g->parado = true;
	if (en_marcha())
		salir(E_SMB5, motivo, 5);
	mutex_unlock(&g->lock);
	cancel_delayed_work_sync(&g->work);
}

static int vx_pm_aviso(struct notifier_block *nb, unsigned long ev, void *data)
{
	switch (ev) {
	case PM_SUSPEND_PREPARE:
	case PM_HIBERNATION_PREPARE:
		vx_parar_todo("suspensión");
		break;
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
		mutex_lock(&g->lock);
		g->parado = false;
		if (!vx_ocioso())
			schedule_delayed_work(&g->work, msecs_to_jiffies(500));
		mutex_unlock(&g->lock);
		break;
	}
	return NOTIFY_OK;
}

static int vx_reinicio_aviso(struct notifier_block *nb, unsigned long ev, void *data)
{
	vx_parar_todo("reinicio o apagado");
	return NOTIFY_OK;
}

/* ---- carga del módulo ---- */
static struct regmap *smb_regmap(void)
{
	struct device *d;
	struct regmap *rm;

	d = bus_find_device_by_name(&platform_bus_type, NULL,
				    "c440000.spmi:pmic@0:charger@1000");
	if (!d)
		return NULL;
	rm = d->parent ? dev_get_regmap(d->parent, NULL) : NULL;
	put_device(d);
	return rm;
}

static struct i2c_client *ln_cliente(void)
{
	struct i2c_adapter *ad;
	struct i2c_client *cl = NULL;
	int i;

	for (i = 0; i < 16; i++) {
		ad = i2c_get_adapter(i);
		if (!ad)
			continue;
		if (ad->dev.parent && strstr(dev_name(ad->dev.parent), "a8c000")) {
			cl = i2c_new_dummy_device(ad, 0x51);
			i2c_put_adapter(ad);
			return IS_ERR(cl) ? NULL : cl;
		}
		i2c_put_adapter(ad);
	}
	return NULL;
}

/*
 * Algunos sweet llevan otra bomba, sin portar: cargan sin ella. Se deja escrito
 * cuál es (registro 0x13 de bq25970_reg.h, 4.14).
 */
static void otra_bomba(void)
{
	struct i2c_client *cl = i2c_new_dummy_device(g->cl->adapter, 0x66);
	int id;

	if (IS_ERR(cl))
		return;
	id = i2c_smbus_read_byte_data(cl, 0x13);
	i2c_unregister_device(cl);
	if (id < 0)
		pr_err("vx_ln8000: tampoco contesta la bomba en 0x66 (%d)\n", id);
	else
		pr_err("vx_ln8000: este teléfono lleva otra bomba de carga (0x66, id 0x%02x, %s): sin carga rápida\n",
		       id, id == 0x00 ? "SC8551" : id == 0x16 ? "BQ25968" : "BQ25970");
}

static int vx_ln8000_probe(struct platform_device *pdev)
{
	int id, rc = -EPROBE_DEFER;

	g = kzalloc(sizeof(*g), GFP_KERNEL);
	if (!g)
		return -ENOMEM;
	mutex_init(&g->lock);
	INIT_DELAYED_WORK(&g->work, vx_work);
	g->t_no_antes = jiffies;
	g->t_carg = INT_MIN;
	g->t_piel = INT_MIN;
	g->smb = smb_regmap();
	g->cl = ln_cliente();
	g->tz_carg = thermal_zone_get_zone_by_name("charger_therm0");
	g->tz_piel = thermal_zone_get_zone_by_name("quiet_therm");
	/* el cargador, el bus I2C o las zonas aún no están */
	if (!g->smb || !g->cl || IS_ERR(g->tz_carg) || IS_ERR(g->tz_piel))
		goto err;
	rc = -ENODEV;
	id = ln_rd(LN_DEVICE_ID);
	if (id != 0x42) {
		pr_err("vx_ln8000: DEVICE_ID 0x%02x (esperado 0x42)\n", id);
		otra_bomba();
		goto err;
	}
	g->ws = wakeup_source_register(NULL, "vx_ln8000");
	if (!g->ws) {
		rc = -ENOMEM;
		goto err;
	}

	rc = ln_init();
	if (rc)
		goto err;
	msleep(50);
	bat_leer();
	if (!ln_adc())
		pr_info("vx_ln8000: medida inicial vbus=%d ibus=%d vbat=%d/%d tdie=%d sts=%*ph | bat t=%d cap=%d ibat=%d carg=%d piel=%d | usb=%d qc3=%d\n",
			g->vbus, g->ibus, g->vbat, g->vbat_qg, g->tdie, 4, g->sts,
			g->t_bat, g->cap, g->ibat, g->t_carg, g->t_piel,
			usb_presente(), es_qc3());
	pr_info("vx_ln8000: 1b=%02x 1c=%02x 1e=%02x 20=%02x 21=%02x 23=%02x 25=%02x 26=%02x 28=%02x\n",
		ln_rd(LN_IIN_CTRL), ln_rd(LN_REGULATION_CTRL), ln_rd(LN_SYS_CTRL),
		ln_rd(LN_GLITCH_CTRL), ln_rd(LN_FAULT_CTRL), ln_rd(LN_ADC_CTRL),
		ln_rd(LN_RECOVERY_CTRL), ln_rd(LN_TIMER_CTRL), ln_rd(LN_V_FLOAT_CTRL));

	ln_upd(LN_ADC_CTRL, 0x7 << 5, LN_ADC_AUTO_HIB << 5);

	g->nb_psy.notifier_call = vx_psy_aviso;
	g->nb_pm.notifier_call = vx_pm_aviso;
	g->nb_reinicio.notifier_call = vx_reinicio_aviso;
	g->nb_reinicio.priority = 200;
	rc = register_pm_notifier(&g->nb_pm);
	if (rc)
		goto err;
	rc = register_reboot_notifier(&g->nb_reinicio);
	if (rc)
		goto err_pm;
	rc = power_supply_reg_notifier(&g->nb_psy);
	if (rc)
		goto err_reinicio;

	mutex_lock(&vx_listo_lock);
	vx_listo = true;
	if (vx_activo)
		schedule_delayed_work(&g->work, msecs_to_jiffies(500));
	mutex_unlock(&vx_listo_lock);
	pr_info("vx_ln8000: LN8000 en %s, %s, IBUS máx %d mA\n", dev_name(&g->cl->dev),
		vx_activo ? "activo" : "inactivo (vx_activo=0)", ibus_max());
	return 0;

err_reinicio:
	unregister_reboot_notifier(&g->nb_reinicio);
err_pm:
	unregister_pm_notifier(&g->nb_pm);
err:
	if (g->bat)
		power_supply_put(g->bat);
	wakeup_source_unregister(g->ws);
	if (g->cl)
		i2c_unregister_device(g->cl);
	kfree(g);
	return rc;
}

static void vx_ln8000_remove(struct platform_device *pdev)
{
	mutex_lock(&vx_listo_lock);
	vx_listo = false;
	mutex_unlock(&vx_listo_lock);
	power_supply_unreg_notifier(&g->nb_psy);
	unregister_reboot_notifier(&g->nb_reinicio);
	unregister_pm_notifier(&g->nb_pm);
	vx_parar_todo("descarga del módulo");
	ln_parar();
	smb_restaurar();
	ln_upd(LN_ADC_CTRL, 0x7 << 5, LN_ADC_AUTO_HIB << 5);
	if (g->bat)
		power_supply_put(g->bat);
	wakeup_source_unregister(g->ws);
	i2c_unregister_device(g->cl);
	kfree(g);
}

static const struct of_device_id vx_ln8000_dt[] = {
	{ .compatible = "vortex,ln8000" },
	{}
};
MODULE_DEVICE_TABLE(of, vx_ln8000_dt);

static struct platform_driver vx_ln8000_driver = {
	.probe = vx_ln8000_probe,
	.remove = vx_ln8000_remove,
	.driver = {
		.name = "vx_ln8000",
		.of_match_table = vx_ln8000_dt,
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
};
module_platform_driver(vx_ln8000_driver);
MODULE_DESCRIPTION("sweet: LN8000 + algoritmo QC3 (sweet)");
MODULE_LICENSE("GPL");
