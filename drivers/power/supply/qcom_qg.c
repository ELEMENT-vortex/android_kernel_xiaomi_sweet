// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2024, Danila Tikhonov <danila@jiaxyga.com>
 */

#include <linux/iio/consumer.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/power/vx_carga.h>
#include <linux/regmap.h>
#include <linux/rtc.h>
#include <linux/spmi.h>
#include <linux/timekeeping.h>
#include <linux/vx_wdog.h>
#include <linux/workqueue.h>

/* BATT offsets */
#define QG_PERPH_SUBTYPE_REG		0x05
#define QG_ADC_IBAT_5A			0x03	/* el del PM6150 es 0x04, de 10 A */
#define QG_STATUS2_REG			0x09
#define QG_GOOD_OCV_BIT			BIT(1)	/* medida en reposo nueva; se borra al leerla */
#define QG_S3_GOOD_OCV_V_DATA0_REG	0x74 /* 2-byte 0x74-0x75 */
#define QG_S2_NORMAL_AVG_V_DATA0_REG	0x80 /* 2-byte 0x80-0x81 */
#define QG_S2_NORMAL_AVG_I_DATA0_REG	0x82 /* 2-byte 0x82-0x83 */
#define QG_LAST_ADC_V_DATA0_REG		0xc0 /* 2-byte 0xc0-0xc1 */
#define QG_LAST_ADC_I_DATA0_REG		0xc2 /* 2-byte 0xc2-0xc3 */

/* SRAM offsets */
#define QG_SDAM_VALID_OFFSET		0x46 /* 1 = SOC guardado válido (como el 4.14) */
#define QG_SDAM_SOC_OFFSET		0x47 /* % al apagar (como el 4.14) */
#define QG_SDAM_RBAT_OFFSET		0x4a /* 2-byte 0x4a-0x4b, mOhm */
#define QG_SDAM_TIME_OFFSET		0x54 /* 4-byte 0x54-0x57, s del RTC (como el 4.14) */
#define QG_SDAM_CYCLE_COUNT_OFFSET	0x58 /* 8 contadores de 2 bytes */
#define QG_SDAM_LEARNED_CAPACITY_OFFSET	0x68 /* 2-byte 0x68-0x69 */

/*
 * sweet: registros del cargador SMB5 del PM6150 (mismo SID que el QG).
 * Solo se leen, para informar del estado de carga y del cable USB; el 6.18
 * no tiene driver de cargador para el PM6150 y el hardware carga solo.
 */
#define SMB5_CHGR_STATUS_1_REG		0x1006
#define SMB5_CHGR_STATE_MASK		GENMASK(2, 0)
#define SMB5_APSD_RESULT_REG		0x1308
#define SMB5_APSD_SDP_BIT		BIT(0)
#define SMB5_APSD_OCP_BIT		BIT(1)
#define SMB5_APSD_CDP_BIT		BIT(2)
#define SMB5_APSD_DCP_BIT		BIT(3)
#define SMB5_APSD_FLOAT_BIT		BIT(4)
#define SMB5_APSD_QC2_BIT		BIT(5)
#define SMB5_APSD_QC3_BIT		BIT(6)
#define SMB5_USBIN_INT_RT_STS_REG	0x1310
#define SMB5_USBIN_PLUGIN_BIT		BIT(4)
#define SMB5_USBIN_CMD_IL_REG		0x1340
#define SMB5_USBIN_SUSPEND_BIT		BIT(0)

#define QG_DEFAULT_RBAT_MOHM		115

/*
 * sweet: tensión en reposo (mV) -> %. Media de los dos perfiles reales de la
 * batería del sweet (batterydata-K6-{nvt,sunwoda}-5020mah.dtsi del 4.14,
 * pc-temp-v2-lut a 25 °C; entre ellos hay menos de 1 punto). El 100 % es la
 * tensión en reposo tras cargar a 4,40 V y el 0 %, la del apagado. La tabla
 * anterior, a ojo con un solo punto real, fallaba hasta 7 puntos.
 */
static const struct {
	int mv;
	int pct;
} qg_ocv_table[] = {
	{ 4384, 100 }, { 4332, 95 }, { 4277, 90 }, { 4219, 85 },
	{ 4161, 80 }, { 4107, 75 }, { 4056, 70 }, { 4009, 65 },
	{ 3956, 60 }, { 3921, 57 }, { 3893, 54 }, { 3872, 51 },
	{ 3854, 48 }, { 3839, 45 }, { 3825, 42 }, { 3813, 39 },
	{ 3802, 36 }, { 3792, 33 }, { 3783, 30 }, { 3771, 27 },
	{ 3759, 24 }, { 3747, 21 }, { 3734, 18 }, { 3717, 15 },
	{ 3704, 13 }, { 3693, 11 }, { 3688, 9 }, { 3685, 7 },
	{ 3672, 5 }, { 3648, 4 }, { 3606, 3 }, { 3549, 2 },
	{ 3472, 1 }, { 2700, 0 },
};

/* Ciclos de carga, como cycle_count_update() del 4.14: ocho tramos de % */
#define QG_CICLOS_N		8
#define QG_CICLOS_PASO		(256 / QG_CICLOS_N)

struct qcom_qg_chip {
	struct device *dev;
	struct regmap *regmap;
	unsigned int base;

	struct iio_channel *batt_therm_chan;

	struct nvmem_device *sdam;

	struct power_supply *batt_psy;
	struct power_supply *usb_psy;
	bool input_suspend;		/* pausa pedida por input_suspend */
	struct power_supply_battery_info *batt_info;
	int rbat_mohm;
	int na_lsb;	/* nA por unidad del ADC de corriente */
	struct delayed_work poll_work;
	int last_cap, last_status;
	int soc; /* % que se informa; -1 hasta la primera estimación */
	bool last_usb;
	/* sweet: conteo de culombios */
	s64 q_uah;	/* carga restante */
	int cap_uah;	/* capacidad aprendida, o la de diseño */
	bool cl_activo;	/* aprendiendo la capacidad con esta carga */
	s64 cl_ini_uah;	/* carga que había al empezar */
	s64 cl_uah;	/* carga metida desde entonces */
	u64 last_ns;	/* último sondeo (boottime, incluye la suspensión) */
	u64 sondeo_ns;	/* último qcom_qg_poll() */
	u64 cable_ns;	/* último sondeo con cable (boottime) */
	u64 consumo_ns;	/* último sondeo sin estar en reposo (boottime) */
	u64 dormido_ms;	/* suspensión sin corregir todavía con la tensión */
	int ocv_bueno;	/* uV medidos por el chip en reposo al dormir; 0 = no hay */
	int saved_soc;	/* último % escrito en la SDAM */
	__le16 ciclos[QG_CICLOS_N];	/* como están en la SDAM */
	u8 ciclo_soc[QG_CICLOS_N];	/* carga (0-255) al entrar en el tramo */
	bool ciclo_en[QG_CICLOS_N];
	int ciclo_ult;
};

/* Corriente por encima de esto: muestra mala del ADC (p. ej. «58 W»). */
#define QG_MAX_SANE_UA		8000000
/* En reposo la tensión ya es casi la OCV: se corrige hacia ella. */
#define QG_REST_UA		160000
/*
 * ...pero solo cuando ya se ha recuperado del consumo. Recién dejada de usar
 * marca de menos, y en esta batería 3 mV son un punto: tras 13 min de juego a
 * 1,4 A bajaba un 1 % cada 20 s, incluso enchufada (27/12: de 27 a 23 % en
 * 3 min y medio). El 4.14 solo se cree la tensión medida con el chip dormido.
 */
#define QG_RECUPERA_NS		(10ULL * 60 * NSEC_PER_SEC)

/*
 * Tras un corte total (botón pulsado 10 s) el medidor tarda en tener la primera
 * media y lee sus valores de fábrica: 6,4 V y 5000 mA. Salía un 100 % falso.
 */
#define QG_MIN_SANE_UV		2500000
#define QG_MAX_SANE_UV		4700000

#define QG_POLL_MS	20000
#define QG_DORMIDO_MAX_MS	(30ULL * 60 * 1000)
/*
 * Tras quitar el cable la tensión queda alta un rato aunque no haya consumo:
 * hasta que pase este tiempo no sirve para subir la carga restante.
 */
/* Apagado más corto: el % guardado vale siempre (DEFAULT_SHUTDOWN_SOC_SECS) */
#define QG_APAGADO_CORTO_S	360
#define QG_REPOSO_NS	(30ULL * 60 * NSEC_PER_SEC)

static int qcom_qg_get_current(struct qcom_qg_chip *chip, u8 offset, int *val)
{
	s16 temp;
	u8 readval[2];
	int ret;

	ret = regmap_bulk_read(chip->regmap, chip->base + offset, readval, 2);
	if (ret) {
		dev_err(chip->dev, "Failed to read current: %d\n", ret);
		return ret;
	}

	temp = (s16)(readval[1] << 8 | readval[0]);
	*val = div_s64((s64)temp * chip->na_lsb, 1000);

	/*
	 * PSY API expects charging batteries to report a positive current, which is inverted
	 * to what the PMIC reports.
	 */
	*val = -*val;

	return 0;
}

static int qcom_qg_get_voltage(struct qcom_qg_chip *chip, u8 offset, int *val)
{
	int ret, temp;
	u8 readval[2];

	ret = regmap_bulk_read(chip->regmap, chip->base + offset, readval, 2);
	if (ret) {
		dev_err(chip->dev, "Failed to read voltage: %d\n", ret);
		return ret;
	}

	temp = readval[1] << 8 | readval[0];
	*val = div_u64((u64)temp * 194637, 1000);

	return 0;
}

/*
 * sweet: estima la tensión en reposo compensando la caída por la
 * resistencia interna (V_ocv = V - I * Rbat, con I > 0 cargando) y la
 * pasa por la tabla OCV -> %.
 */
static int qcom_qg_estimate_ocv(struct qcom_qg_chip *chip, int *uv)
{
	int ret, voltage_uv, current_ua;

	ret = qcom_qg_get_voltage(chip,
				QG_S2_NORMAL_AVG_V_DATA0_REG, &voltage_uv);
	if (ret) {
		dev_err(chip->dev, "Failed to get current voltage: %d\n", ret);
		return ret;
	}
	if (voltage_uv < QG_MIN_SANE_UV || voltage_uv > QG_MAX_SANE_UV)
		return -ERANGE;

	if (qcom_qg_get_current(chip, QG_S2_NORMAL_AVG_I_DATA0_REG, &current_ua))
		current_ua = 0;

	*uv = voltage_uv - (int)div_s64((s64)current_ua * chip->rbat_mohm, 1000);
	return 0;
}

static int qcom_qg_ocv_a_pct(int ocv_mv)
{
	int i;

	if (ocv_mv >= qg_ocv_table[0].mv)
		return 100;
	for (i = 1; i < ARRAY_SIZE(qg_ocv_table); i++) {
		if (ocv_mv >= qg_ocv_table[i].mv) {
			int dv = qg_ocv_table[i - 1].mv - qg_ocv_table[i].mv;
			int dp = qg_ocv_table[i - 1].pct - qg_ocv_table[i].pct;

			return qg_ocv_table[i].pct +
			       (ocv_mv - qg_ocv_table[i].mv) * dp / dv;
		}
	}
	return 0;
}

static int qcom_qg_estimate_capacity(struct qcom_qg_chip *chip, int *val)
{
	int uv, ret = qcom_qg_estimate_ocv(chip, &uv);

	if (!ret)
		*val = qcom_qg_ocv_a_pct(uv / 1000);
	return ret;
}

/*
 * sweet: % por conteo de culombios. Cada sondeo suma I_media * dt a la carga
 * restante. La estimación por tensión (OCV) solo corrige poco a poco, y sobre
 * todo en reposo, cuando la tensión ya es casi la OCV: cargando, la tensión
 * de carga la infla, y con consumo la hunde. El tiempo dormido no se integra
 * (la corriente media es la de antes de dormir): se suma hasta el momento de
 * dormir y al despertar se corrige con la tensión en reposo que midió el chip
 * o, si no la hay, con la OCV estimada. El % se guarda en la SDAM, como el
 * 4.14, para seguir tras reiniciar.
 */
static int qcom_qg_ibat_avg(struct qcom_qg_chip *chip, int *ua)
{
	if (qcom_qg_get_current(chip, QG_S2_NORMAL_AVG_I_DATA0_REG, ua))
		return -EIO;
	if (abs(*ua) > QG_MAX_SANE_UA)
		return -ERANGE;
	return 0;
}

static void qcom_qg_save_soc(struct qcom_qg_chip *chip)
{
	u8 v = 1, soc = clamp(chip->soc, 0, 100);

	if (chip->soc == chip->saved_soc)
		return;
	if (nvmem_device_write(chip->sdam, QG_SDAM_SOC_OFFSET, 1, &soc) == 1 &&
	    nvmem_device_write(chip->sdam, QG_SDAM_VALID_OFFSET, 1, &v) == 1)
		chip->saved_soc = chip->soc;
}

static bool qcom_qg_charge_done(struct qcom_qg_chip *chip);
static bool qcom_qg_usb_present(struct qcom_qg_chip *chip);

/* Segundos del RTC del PMIC, que sigue contando con el teléfono apagado */
static int qcom_qg_rtc(u32 *seg)
{
	struct rtc_device *rtc = rtc_class_open(CONFIG_RTC_HCTOSYS_DEVICE);
	struct rtc_time tm;
	int ret;

	if (!rtc)
		return -ENODEV;
	ret = rtc_read_time(rtc, &tm);
	rtc_class_close(rtc);
	if (!ret)
		*seg = (u32)rtc_tm_to_time64(&tm);
	return ret;
}

/* Hora del último % guardado: dice al arrancar cuánto estuvo apagado */
static void qcom_qg_save_hora(struct qcom_qg_chip *chip)
{
	__le32 hora;
	u32 ahora;

	if (qcom_qg_rtc(&ahora))
		return;
	hora = cpu_to_le32(ahora);
	nvmem_device_write(chip->sdam, QG_SDAM_TIME_OFFSET, sizeof(hora), &hora);
}

/*
 * ¿Vale el % guardado al apagar? Como qg_determine_pon_soc() del 4.14: si
 * estuvo apagado menos de 6 min, siempre; la tensión recién arrancado no sirve
 * para desmentirlo (el arranque la hunde y el cargador la infla: al instalar
 * el kernel con el cable puesto el % saltaba 20-30 puntos). Tras más tiempo, o
 * sin hora, solo si no se aleja de la estimada; con cable, una estimada más
 * alta tampoco lo desmiente.
 */
static bool qcom_qg_guardado_vale(struct qcom_qg_chip *chip, int guardado,
				  bool est_ok, int est, int *apagado)
{
	__le32 hora;
	u32 ahora;

	*apagado = -1;
	if (!qcom_qg_rtc(&ahora) &&
	    nvmem_device_read(chip->sdam, QG_SDAM_TIME_OFFSET, sizeof(hora),
			      &hora) == sizeof(hora) &&
	    le32_to_cpu(hora) && ahora >= le32_to_cpu(hora))
		*apagado = min_t(u32, ahora - le32_to_cpu(hora), INT_MAX);

	if (!est_ok || (*apagado >= 0 && *apagado <= QG_APAGADO_CORTO_S))
		return true;
	if (est > guardado && qcom_qg_usb_present(chip))
		return true;
	return abs(guardado - est) <= 15;
}

/* Suma a la carga restante lo que ha pasado desde la última vez, despierto. */
static void qcom_qg_integrar(struct qcom_qg_chip *chip, bool ua_ok, int ua)
{
	u64 now = ktime_get_boottime_ns();
	s64 dt_ms = div_u64(now - chip->last_ns, NSEC_PER_MSEC);

	chip->last_ns = now;
	if (dt_ms > 3 * QG_POLL_MS) {
		chip->dormido_ms += dt_ms;	/* no debería: lo cuenta resume */
		chip->cl_activo = false;
	} else if (ua_ok) {
		s64 d = div_s64((s64)ua * dt_ms, 3600000);

		chip->q_uah += d;
		chip->cl_uah += d;
	}
}

/*
 * Tope de la corrección al despertar: hasta un 5 % tras media hora dormido y en
 * proporción si fue menos. Lo que no se contó durmiendo es muy poco y, recién
 * dormida, la batería aún no ha recuperado su tensión: con el tope fijo, unos
 * cuantos despertares cortos seguidos podían bajar el % muchos puntos y, como
 * sin cable no sube, se queda clavado (23/12: mostraba 15 % con un 30 %
 * contado durante casi dos horas).
 */
static s64 qcom_qg_tope_dormido(struct qcom_qg_chip *chip)
{
	u64 ms = min_t(u64, chip->dormido_ms, QG_DORMIDO_MAX_MS);

	return div_s64(div_s64(chip->cap_uah, 20) * (s64)ms, QG_DORMIDO_MAX_MS);
}

/* Corrección hacia la tensión en reposo, sin creerla si el cable es reciente. */
static void qcom_qg_corregir(struct qcom_qg_chip *chip, bool usb, s64 err, s64 lim)
{
	if (!usb && err > 0 && chip->cable_ns &&
	    chip->last_ns - chip->cable_ns < QG_REPOSO_NS)
		return;
	chip->q_uah += clamp(err, -lim, lim);
}

static void qcom_qg_update_soc(struct qcom_qg_chip *chip)
{
	int est = -1, ua = 0, soc;
	bool est_ok, ua_ok, usb, dormido;
	s64 err, lim;

	est_ok = !qcom_qg_estimate_capacity(chip, &est);
	ua_ok = est_ok && !qcom_qg_ibat_avg(chip, &ua);

	if (chip->soc < 0) {
		u8 valid = 0, stored = 0;
		int apagado = -1;

		soc = est;
		if (nvmem_device_read(chip->sdam, QG_SDAM_VALID_OFFSET, 1, &valid) == 1 &&
		    nvmem_device_read(chip->sdam, QG_SDAM_SOC_OFFSET, 1, &stored) == 1 &&
		    valid == 1 && stored <= 100 &&
		    qcom_qg_guardado_vale(chip, stored, est_ok, est, &apagado))
			soc = stored;
		else if (!est_ok)
			return;
		dev_info(chip->dev, "sweet: %% inicial %d (OCV %d, SDAM %u/%u, I %d mA, apagado %d s, cable %d)\n",
			 soc, est, valid, stored, ua / 1000, apagado,
			 qcom_qg_usb_present(chip));
		chip->soc = soc;
		chip->saved_soc = stored;
		chip->q_uah = div_s64((s64)soc * chip->cap_uah, 100);
		chip->last_ns = ktime_get_boottime_ns();
		chip->consumo_ns = chip->last_ns;
		return;
	}

	qcom_qg_integrar(chip, ua_ok, ua);
	usb = qcom_qg_usb_present(chip);
	if (usb) {
		chip->dormido_ms = 0;
		chip->cable_ns = chip->last_ns;
	}
	dormido = chip->dormido_ms > 3 * QG_POLL_MS;
	if (!ua_ok || abs(ua) >= QG_REST_UA)
		chip->consumo_ns = chip->last_ns;

	if (dormido && chip->ocv_bueno) {
		/*
		 * Tensión en reposo medida por el propio chip mientras dormía: la
		 * mejor que hay, sin consumo que compensar (QG_GOOD_OCV_UV del
		 * 4.14).
		 */
		est = qcom_qg_ocv_a_pct(chip->ocv_bueno / 1000);
		err = div_s64((s64)est * chip->cap_uah, 100) - chip->q_uah;
		lim = qcom_qg_tope_dormido(chip);
		if (abs(err) > chip->cap_uah / 50)
			dev_info(chip->dev, "sweet: %% en reposo %d (%d mV, %llu s dormido), contado %d\n",
				 est, chip->ocv_bueno / 1000,
				 div_u64(chip->dormido_ms, 1000),
				 (int)div_s64(chip->q_uah * 100, chip->cap_uah));
		qcom_qg_corregir(chip, usb, err, lim);
		chip->dormido_ms = 0;
	} else if (est_ok && ua_ok) {
		err = div_s64((s64)est * chip->cap_uah, 100) - chip->q_uah;
		lim = chip->cap_uah / 100;	/* como mucho 1 % por sondeo */
		if (dormido && abs(ua) < 3 * QG_REST_UA) {
			/*
			 * sweet: primer sondeo tras una
			 * suspensión larga sin cable. Lo gastado durmiendo no se
			 * integró; la tensión viene de estar en reposo y es casi
			 * la OCV. Se corrige de una vez, en vez de a 1 % por
			 * sondeo solo si sigue en reposo: con la pantalla
			 * encendida no se corregía nunca y el % quedaba alto
			 * hasta el apagado por baja tensión.
			 */
			lim = qcom_qg_tope_dormido(chip);
			chip->dormido_ms = 0;
		} else if (abs(ua) < QG_REST_UA) {
			if (chip->last_ns - chip->consumo_ns >= QG_RECUPERA_NS)
				err = div_s64(err, 8);
			else
				err = 0;
		} else if (abs(est - chip->soc) > 15 && (ua < 0 || err < 0)) {
			/*
			 * Desfase grande: corrección lenta. Cargando no se usa
			 * para subir: la tensión de carga infla la estimación
			 * (el 20/12 pasó de 51 % a 59 % en 7 min).
			 */
			err = div_s64(err, 16);
		} else {
			err = 0;
		}
		qcom_qg_corregir(chip, usb, err, lim);
	}
	chip->ocv_bueno = 0;

	/* Carga terminada con el cable puesto: 100 % */
	if (qcom_qg_charge_done(chip) && chip->soc >= 90)
		chip->q_uah = chip->cap_uah;

	chip->q_uah = clamp_t(s64, chip->q_uah, 0, chip->cap_uah);
	soc = div_s64(chip->q_uah * 100 + chip->cap_uah / 2, chip->cap_uah);
	/* No dar 0 % mientras la tensión diga que queda algo */
	if (soc < 1 && est_ok && est >= 2)
		soc = 1;
	/*
	 * Sin cable el % no sube, como en el 4.14: si la corrección da más, se
	 * queda donde está hasta que el consumo lo alcance. Con cable sube de 1
	 * en 1 (update_msoc() del 4.14): si no, al enchufar saltaba lo retenido.
	 */
	if (soc > chip->soc)
		soc = usb ? chip->soc + 1 : chip->soc;
	chip->soc = soc;
	qcom_qg_save_soc(chip);
	qcom_qg_save_hora(chip);
}

static int qcom_qg_get_capacity(struct qcom_qg_chip *chip, int *val)
{
	if (chip->soc < 0)
		qcom_qg_update_soc(chip);
	if (chip->soc < 0)
		return -EAGAIN;
	*val = chip->soc;
	return 0;
}

static bool qcom_qg_usb_present(struct qcom_qg_chip *chip)
{
	unsigned int sts;

	if (regmap_read(chip->regmap, SMB5_USBIN_INT_RT_STS_REG, &sts))
		return false;
	return sts & SMB5_USBIN_PLUGIN_BIT;
}

/*
 * Cable puesto y el cargador en terminado (5) o inhibido (0). Numeración del
 * SMB5 (smb5-reg.h del 4.14): 6 es PAUSE, no «lleno»; antes se tomaba por
 * terminado y forzaba un 100 % falso por encima del 90 % (revisión 20/12).
 */
static bool qcom_qg_charge_done(struct qcom_qg_chip *chip)
{
	unsigned int state;

	if (!qcom_qg_usb_present(chip) ||
	    regmap_read(chip->regmap, SMB5_CHGR_STATUS_1_REG, &state))
		return false;
	state &= SMB5_CHGR_STATE_MASK;
	return state == 5 || state == 0;
}

static int qcom_qg_get_status(struct qcom_qg_chip *chip)
{
	unsigned int state;
	int cap = 0;

	if (!qcom_qg_usb_present(chip))
		return POWER_SUPPLY_STATUS_DISCHARGING;

	qcom_qg_get_capacity(chip, &cap);
	if (regmap_read(chip->regmap, SMB5_CHGR_STATUS_1_REG, &state))
		return POWER_SUPPLY_STATUS_UNKNOWN;
	state &= SMB5_CHGR_STATE_MASK;

	/* SMB5: 1-4 trickle, pre, full-on, taper = cargando; 0 es INHIBIT */
	if (((state >= 1 && state <= 4) || vx_cp_bombeando()) && cap < 100)
		return POWER_SUPPLY_STATUS_CHARGING;
	/* terminado / inhibido cerca del tope, o tope alcanzado */
	if (cap >= 95)
		return POWER_SUPPLY_STATUS_FULL;
	return POWER_SUPPLY_STATUS_NOT_CHARGING;
}

static int qcom_qg_get_health(struct qcom_qg_chip *chip)
{
	int temp;

	if (iio_read_channel_processed(chip->batt_therm_chan, &temp) < 0)
		return POWER_SUPPLY_HEALTH_UNKNOWN;
	if (temp >= 60000)
		return POWER_SUPPLY_HEALTH_OVERHEAT;
	if (temp <= 0)
		return POWER_SUPPLY_HEALTH_COLD;
	return POWER_SUPPLY_HEALTH_GOOD;
}

/*
 * Ciclos de carga en la SDAM, con el formato y las reglas del 4.14: cada tramo
 * de un octavo cuenta cuando se ha cargado más de la mitad de él.
 */
static void qcom_qg_contar_ciclos(struct qcom_qg_chip *chip, int status, bool usb)
{
	int i, id, soc;

	if (chip->soc < 0)
		return;
	soc = DIV_ROUND_CLOSEST(chip->soc * 255, 100);
	id = soc / QG_CICLOS_PASO;

	if (status == POWER_SUPPLY_STATUS_CHARGING) {
		if (!chip->ciclo_en[id] && id != chip->ciclo_ult) {
			chip->ciclo_en[id] = true;
			chip->ciclo_soc[id] = soc;
		}
		return;
	}
	if (usb && status != POWER_SUPPLY_STATUS_FULL)
		return;

	for (i = 0; i < QG_CICLOS_N; i++) {
		__le16 n;

		if (!chip->ciclo_en[i] ||
		    soc <= chip->ciclo_soc[i] + QG_CICLOS_PASO / 2)
			continue;
		n = cpu_to_le16(le16_to_cpu(chip->ciclos[i]) + 1);
		if (nvmem_device_write(chip->sdam, QG_SDAM_CYCLE_COUNT_OFFSET + 2 * i,
				       2, &n) == 2)
			chip->ciclos[i] = n;
		chip->ciclo_en[i] = false;
		chip->ciclo_soc[i] = 0;
		chip->ciclo_ult = i;
	}
}

static int qcom_qg_ciclos(struct qcom_qg_chip *chip)
{
	int i, n = 0;

	for (i = 0; i < QG_CICLOS_N; i++)
		n += le16_to_cpu(chip->ciclos[i]);
	return n / QG_CICLOS_N;
}

/*
 * Capacidad real de la batería, con las reglas de cap_learning del 4.14: una
 * carga que empieza entre el 10 y el 15 %, sin interrupciones y con la batería
 * entre 15 y 50 °C, mide cuánto cabe hasta que el cargador termina. Cada carga
 * la corrige como mucho +1 % o -2 %, siempre entre el 50 y el 110 % de la de
 * diseño, y se guarda en la SDAM, donde también la lee el 4.14.
 */
#define QG_CL_INI_MIN		10
#define QG_CL_INI_MAX		15
#define QG_CL_TEMP_MIN		15000	/* milésimas de °C */
#define QG_CL_TEMP_MAX		50000
#define QG_CL_IBAT_UA		100000

static int qcom_qg_cl_limitar(s64 medida, int actual, int diseno)
{
	s64 cap = clamp_t(s64, medida, div_s64((s64)actual * 980, 1000),
			  div_s64((s64)actual * 1010, 1000));

	return clamp_t(s64, cap, diseno / 2, div_s64((s64)diseno * 1100, 1000));
}

static void qcom_qg_aprender(struct qcom_qg_chip *chip, int status)
{
	int temp, ua, cap, diseno = chip->batt_info->charge_full_design_uah;
	__le16 mah;

	if (chip->soc < 0 || diseno <= 0)
		return;
	if (iio_read_channel_processed(chip->batt_therm_chan, &temp) < 0 ||
	    temp < QG_CL_TEMP_MIN || temp > QG_CL_TEMP_MAX ||
	    status == POWER_SUPPLY_STATUS_DISCHARGING ||
	    status == POWER_SUPPLY_STATUS_NOT_CHARGING) {
		chip->cl_activo = false;
		return;
	}

	if (!chip->cl_activo) {
		if (status != POWER_SUPPLY_STATUS_CHARGING ||
		    chip->soc < QG_CL_INI_MIN || chip->soc > QG_CL_INI_MAX ||
		    qcom_qg_ibat_avg(chip, &ua) || ua < QG_CL_IBAT_UA)
			return;
		chip->cl_activo = true;
		chip->cl_ini_uah = chip->q_uah;
		chip->cl_uah = 0;
		dev_info(chip->dev, "sweet: capacidad: empieza a medir en el %d %%\n",
			 chip->soc);
		return;
	}

	if (!qcom_qg_charge_done(chip))
		return;
	chip->cl_activo = false;
	if (chip->cl_uah < chip->cap_uah / 2)
		return;

	cap = qcom_qg_cl_limitar(chip->cl_ini_uah + chip->cl_uah, chip->cap_uah,
				 diseno);
	dev_info(chip->dev, "sweet: capacidad: medida %lld mAh, %d -> %d mAh\n",
		 div_s64(chip->cl_ini_uah + chip->cl_uah, 1000),
		 chip->cap_uah / 1000, cap / 1000);
	mah = cpu_to_le16(cap / 1000);
	if (nvmem_device_write(chip->sdam, QG_SDAM_LEARNED_CAPACITY_OFFSET, 2,
			       &mah) != 2) {
		dev_err(chip->dev, "sweet: no se pudo guardar la capacidad\n");
		return;
	}
	chip->cap_uah = cap / 1000 * 1000;
	chip->q_uah = chip->cap_uah;	/* acaba de terminar: está llena */
}

static int qcom_qg_charge_type(struct qcom_qg_chip *chip)
{
	unsigned int state;

	if (!qcom_qg_usb_present(chip))
		return POWER_SUPPLY_CHARGE_TYPE_NONE;
	if (vx_cp_bombeando())
		return POWER_SUPPLY_CHARGE_TYPE_FAST;
	if (regmap_read(chip->regmap, SMB5_CHGR_STATUS_1_REG, &state))
		return POWER_SUPPLY_CHARGE_TYPE_UNKNOWN;
	switch (state & SMB5_CHGR_STATE_MASK) {	/* numeración del SMB5 */
	case 1:
	case 2:
		return POWER_SUPPLY_CHARGE_TYPE_TRICKLE;
	case 3:
		return POWER_SUPPLY_CHARGE_TYPE_FAST;
	case 4:
		return POWER_SUPPLY_CHARGE_TYPE_STANDARD;	/* tensión constante */
	default:
		return POWER_SUPPLY_CHARGE_TYPE_NONE;
	}
}

static enum power_supply_property qcom_qg_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_AVG,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_AVG,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_TEMP,
};

static int qcom_qg_get_property(struct power_supply *psy,
				enum power_supply_property psp,
				union power_supply_propval *val)
{
	struct qcom_qg_chip *chip = power_supply_get_drvdata(psy);
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = qcom_qg_get_status(chip);
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		val->intval = qcom_qg_get_health(chip);
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		val->intval = chip->batt_info->voltage_max_design_uv;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:
		val->intval = chip->batt_info->voltage_min_design_uv;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = qcom_qg_get_voltage(chip,
				QG_LAST_ADC_V_DATA0_REG, &val->intval);
		if (ret)
			return ret;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_AVG:
		ret = qcom_qg_get_voltage(chip,
				QG_S2_NORMAL_AVG_V_DATA0_REG, &val->intval);
		if (ret)
			return ret;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		/* la de la SDAM solo la escribía el 4.14: se quedó vieja */
		ret = qcom_qg_estimate_ocv(chip, &val->intval);
		if (ret)
			return ret;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = qcom_qg_get_current(chip,
				QG_LAST_ADC_I_DATA0_REG, &val->intval);
		if (ret)
			return ret;
		/* muestra mala del ADC: se da la media */
		if (abs(val->intval) > QG_MAX_SANE_UA &&
		    qcom_qg_get_current(chip, QG_S2_NORMAL_AVG_I_DATA0_REG,
					&val->intval))
			return -EIO;
		break;
	case POWER_SUPPLY_PROP_CURRENT_AVG:
		ret = qcom_qg_get_current(chip,
				QG_S2_NORMAL_AVG_I_DATA0_REG, &val->intval);
		if (ret)
			return ret;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		val->intval = chip->batt_info->charge_full_design_uah;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:
		val->intval = chip->cap_uah;
		break;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		if (chip->soc < 0)
			return -EAGAIN;
		val->intval = READ_ONCE(chip->q_uah);
		break;
	case POWER_SUPPLY_PROP_CHARGE_TYPE:
		val->intval = qcom_qg_charge_type(chip);
		break;
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		val->intval = qcom_qg_ciclos(chip);
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		ret = qcom_qg_get_capacity(chip, &val->intval);
		if (ret)
			return ret;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		ret = iio_read_channel_processed
					(chip->batt_therm_chan, &val->intval);
		if (ret < 0)
			return ret;
		val->intval /= 100; /* 1/1000 °C (millidegC) to 1/10 °C */
		break;
	default:
		dev_err(chip->dev, "invalid property: %d\n", psp);
		return -EINVAL;
	}
	return 0;
}

/*
 * sweet: /sys/class/power_supply/battery/input_suspend, como en el 4.14. Lo
 * escribe el HAL de salud de LineageOS para el límite de carga: 1 deja el
 * cable puesto sin cargar (el teléfono tira de la batería) y 0 vuelve a cargar.
 */
static ssize_t input_suspend_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct qcom_qg_chip *chip =
		power_supply_get_drvdata(to_power_supply(dev));
	unsigned int val;
	int ret;

	ret = regmap_read(chip->regmap, SMB5_USBIN_CMD_IL_REG, &val);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%d\n", !!(val & SMB5_USBIN_SUSPEND_BIT));
}

static ssize_t input_suspend_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct qcom_qg_chip *chip =
		power_supply_get_drvdata(to_power_supply(dev));
	bool on;
	int ret;

	ret = kstrtobool(buf, &on);
	if (ret)
		return ret;

	ret = regmap_update_bits(chip->regmap, SMB5_USBIN_CMD_IL_REG,
				 SMB5_USBIN_SUSPEND_BIT,
				 on ? SMB5_USBIN_SUSPEND_BIT : 0);
	if (ret)
		return ret;

	if (on != chip->input_suspend)
		dev_info(chip->dev, "sweet: carga %s\n",
			 on ? "en pausa (input_suspend)" : "permitida");
	chip->input_suspend = on;
	/* El estado nuevo se ve en cuanto el cargador reacciona */
	mod_delayed_work(system_wq, &chip->poll_work, HZ);

	return count;
}
static DEVICE_ATTR_RW(input_suspend);

static struct attribute *qcom_qg_batt_attrs[] = {
	&dev_attr_input_suspend.attr,
	NULL
};
ATTRIBUTE_GROUPS(qcom_qg_batt);

static struct power_supply_desc batt_psy_desc = {
	/* sweet: "battery" como en stock (mi_thermald, batterysecret, zona térmica battery) */
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = qcom_qg_props,
	.num_properties = ARRAY_SIZE(qcom_qg_props),
	.get_property = qcom_qg_get_property,
};

/*
 * sweet: ningún driver avisa de los cambios (no hay cargador); se sondea y
 * se emite power_supply_changed() para que el HAL de salud se actualice.
 */
static void qcom_qg_poll(struct work_struct *work)
{
	struct qcom_qg_chip *chip = container_of(to_delayed_work(work),
						 struct qcom_qg_chip, poll_work);
	int cap = chip->last_cap, status;
	bool usb = qcom_qg_usb_present(chip);

	/* Sin cable se olvida la pausa: la próxima vez que se enchufe, carga */
	if (chip->input_suspend && !usb &&
	    !regmap_clear_bits(chip->regmap, SMB5_USBIN_CMD_IL_REG,
			       SMB5_USBIN_SUSPEND_BIT))
		chip->input_suspend = false;

	chip->sondeo_ns = ktime_get_boottime_ns();
	qcom_qg_update_soc(chip);
	qcom_qg_get_capacity(chip, &cap);
	status = qcom_qg_get_status(chip);
	qcom_qg_contar_ciclos(chip, status, usb);
	qcom_qg_aprender(chip, status);
	if (cap != chip->last_cap || status != chip->last_status ||
	    usb != chip->last_usb) {
		chip->last_cap = cap;
		chip->last_status = status;
		power_supply_changed(chip->batt_psy);
		if (chip->usb_psy && usb != chip->last_usb)
			power_supply_changed(chip->usb_psy);
		chip->last_usb = usb;
	}
	schedule_delayed_work(&chip->poll_work, msecs_to_jiffies(QG_POLL_MS));
}

/*
 * El temporizador del sondeo no corre dormido. Antes de dormir se suma lo
 * gastado despierto y al despertar se sondea si toca, para que Android no lea
 * el % de hace horas.
 */
static int qcom_qg_suspend(struct device *dev)
{
	struct qcom_qg_chip *chip = dev_get_drvdata(dev);
	unsigned int sts;
	int ua = 0;

	cancel_delayed_work_sync(&chip->poll_work);
	if (chip->soc >= 0) {
		bool ua_ok = !qcom_qg_ibat_avg(chip, &ua);

		qcom_qg_integrar(chip, ua_ok, ua);
	}
	/* leerlo borra una medida en reposo anterior */
	regmap_read(chip->regmap, chip->base + QG_STATUS2_REG, &sts);
	return 0;
}

static int qcom_qg_resume(struct device *dev)
{
	struct qcom_qg_chip *chip = dev_get_drvdata(dev);
	u64 now = ktime_get_boottime_ns();
	unsigned int sts;
	u64 ms;
	int uv;

	if (chip->soc >= 0) {
		chip->dormido_ms += div_u64(now - chip->last_ns, NSEC_PER_MSEC);
		chip->last_ns = now;
		if (!regmap_read(chip->regmap, chip->base + QG_STATUS2_REG, &sts) &&
		    (sts & QG_GOOD_OCV_BIT) &&
		    !qcom_qg_get_voltage(chip, QG_S3_GOOD_OCV_V_DATA0_REG, &uv) &&
		    uv > QG_MIN_SANE_UV && uv < QG_MAX_SANE_UV)
			chip->ocv_bueno = uv;
	}
	ms = div_u64(now - chip->sondeo_ns, NSEC_PER_MSEC);
	schedule_delayed_work(&chip->poll_work,
			      msecs_to_jiffies(ms >= QG_POLL_MS ? 0 : QG_POLL_MS - ms));
	return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(qcom_qg_pm_ops, qcom_qg_suspend, qcom_qg_resume);

static void qcom_qg_stop_poll(void *data)
{
	struct qcom_qg_chip *chip = data;

	cancel_delayed_work_sync(&chip->poll_work);
}

static enum power_supply_property qcom_qg_usb_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_USB_TYPE,
};

static int qcom_qg_usb_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct qcom_qg_chip *chip = power_supply_get_drvdata(psy);
	unsigned int apsd;
	bool present = qcom_qg_usb_present(chip);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = present;
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		val->intval = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		if (!present ||
		    regmap_read(chip->regmap, SMB5_APSD_RESULT_REG, &apsd))
			break;
		if (apsd & SMB5_APSD_SDP_BIT)
			val->intval = POWER_SUPPLY_USB_TYPE_SDP;
		else if (apsd & SMB5_APSD_CDP_BIT)
			val->intval = POWER_SUPPLY_USB_TYPE_CDP;
		else if (apsd & (SMB5_APSD_DCP_BIT | SMB5_APSD_OCP_BIT |
				 SMB5_APSD_FLOAT_BIT | SMB5_APSD_QC2_BIT |
				 SMB5_APSD_QC3_BIT))
			val->intval = POWER_SUPPLY_USB_TYPE_DCP;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static const struct power_supply_desc usb_psy_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
		     BIT(POWER_SUPPLY_USB_TYPE_SDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_DCP),
	.properties = qcom_qg_usb_props,
	.num_properties = ARRAY_SIZE(qcom_qg_usb_props),
	.get_property = qcom_qg_usb_get_property,
};

static int qcom_qg_probe(struct platform_device *pdev)
{
	struct qcom_qg_chip *chip;
	struct power_supply_config psy_cfg = {};
	unsigned int subtipo;
	int ret;

	chip = devm_kzalloc(&pdev->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->dev = &pdev->dev;

	/* Regmap */
	chip->regmap = dev_get_regmap(chip->dev->parent, NULL);
	if (!chip->regmap)
		return dev_err_probe(chip->dev, -ENODEV,
				     "Failed to locate the regmap\n");
	/* el guardián apunta en la SDAM del medidor cómo acaba cada arranque */
	vx_wdog_memoria(to_spmi_device(chip->dev->parent));

	/* Get base address */
	ret = device_property_read_u32(chip->dev, "reg", &chip->base);
	if (ret < 0)
		return dev_err_probe(chip->dev, ret,
				     "Couldn't read base address\n");

	/*
	 * Como qg_iraw_to_ua() del 4.14: el ADC de 10 A vale el doble por unidad.
	 * Con la escala del de 5 A toda corriente salía a la mitad.
	 */
	ret = regmap_read(chip->regmap, chip->base + QG_PERPH_SUBTYPE_REG, &subtipo);
	if (ret)
		return dev_err_probe(chip->dev, ret, "Couldn't read subtype\n");
	chip->na_lsb = subtipo == QG_ADC_IBAT_5A ? 152588 : 305176;

	/* ADC for thermal channel */
	chip->batt_therm_chan = devm_iio_channel_get(chip->dev, "batt-therm");
	if (IS_ERR(chip->batt_therm_chan))
		return dev_err_probe(chip->dev, PTR_ERR(chip->batt_therm_chan),
				     "Couldn't get batt-therm IIO channel\n");

	/* NVMEM for SDAM access */
	chip->sdam = devm_nvmem_device_get(chip->dev, NULL);
	if (IS_ERR(chip->sdam))
		return dev_err_probe(chip->dev, PTR_ERR(chip->sdam),
				     "Couldn't get SDAM nvmem device\n");

	chip->soc = -1;
	chip->rbat_mohm = 0;
	if (nvmem_device_read(chip->sdam, QG_SDAM_RBAT_OFFSET, 2,
			      &chip->rbat_mohm) < 0 ||
	    chip->rbat_mohm < 20 || chip->rbat_mohm > 1000)
		chip->rbat_mohm = QG_DEFAULT_RBAT_MOHM;

	{
		u16 mah = 0;

		if (nvmem_device_read(chip->sdam, QG_SDAM_LEARNED_CAPACITY_OFFSET,
				      2, &mah) == 2 && mah >= 1000 && mah <= 10000)
			chip->cap_uah = mah * 1000;
	}
	if (!chip->cap_uah)
		chip->cap_uah = 5000000;

	chip->ciclo_ult = -1;
	if (nvmem_device_read(chip->sdam, QG_SDAM_CYCLE_COUNT_OFFSET,
			      sizeof(chip->ciclos), chip->ciclos) != sizeof(chip->ciclos))
		memset(chip->ciclos, 0, sizeof(chip->ciclos));
	for (ret = 0; ret < QG_CICLOS_N; ret++)
		if (le16_to_cpu(chip->ciclos[ret]) > 10000)	/* SDAM sin iniciar */
			chip->ciclos[ret] = 0;

	psy_cfg.drv_data = chip;
	psy_cfg.fwnode = dev_fwnode(chip->dev);
	psy_cfg.attr_grp = qcom_qg_batt_groups;

	/* Usable desde que existe la fuente, por input_suspend */
	chip->last_cap = -1;
	INIT_DELAYED_WORK(&chip->poll_work, qcom_qg_poll);

	/* Power supply */
	chip->batt_psy =
		devm_power_supply_register(chip->dev, &batt_psy_desc, &psy_cfg);
	if (IS_ERR(chip->batt_psy))
		return dev_err_probe(chip->dev, PTR_ERR(chip->batt_psy),
				     "Failed to register power supply\n");

	/* Battery info */
	ret = power_supply_get_battery_info(chip->batt_psy, &chip->batt_info);
	if (ret)
		return dev_err_probe(chip->dev, ret,
				     "Failed to get battery info\n");

	/* Guardada muy lejos de la de diseño: no vale (regla del 4.14) */
	ret = chip->batt_info->charge_full_design_uah;
	if (ret > 0 && abs(chip->cap_uah - ret) > ret / 2)
		chip->cap_uah = ret;

	{
		struct power_supply_config usb_cfg = { .drv_data = chip };

		chip->usb_psy = devm_power_supply_register(chip->dev,
						&usb_psy_desc, &usb_cfg);
		if (IS_ERR(chip->usb_psy)) {
			dev_warn(chip->dev, "sweet: sin fuente usb: %ld\n",
				 PTR_ERR(chip->usb_psy));
			chip->usb_psy = NULL;
		}
	}

	dev_info(chip->dev, "sweet: ADC de %d A, Rbat %d mOhm, capacidad %d mAh, %d ciclos, %% por culombios\n",
		 subtipo == QG_ADC_IBAT_5A ? 5 : 10, chip->rbat_mohm, chip->cap_uah / 1000, qcom_qg_ciclos(chip));
	platform_set_drvdata(pdev, chip);

	ret = devm_add_action_or_reset(chip->dev, qcom_qg_stop_poll, chip);
	if (ret)
		return ret;
	schedule_delayed_work(&chip->poll_work, msecs_to_jiffies(QG_POLL_MS));

	return 0;
}

static const struct of_device_id qcom_qg_of_match[] = {
	{ .compatible = "qcom,pm6150-qg", },
	{ /* sentinel */ },
};
MODULE_DEVICE_TABLE(of, qcom_qg_of_match);

static struct platform_driver qcom_qg_driver = {
	.driver = {
		.name = "qcom,qcom_qg",
		.of_match_table = qcom_qg_of_match,
		.pm = pm_sleep_ptr(&qcom_qg_pm_ops),
	},
	.probe = qcom_qg_probe,
};

module_platform_driver(qcom_qg_driver);

MODULE_AUTHOR("Danila Tikhonov <danila@jiaxyga.com>");
MODULE_DESCRIPTION("Qualcomm PMIC QGauge (QG) driver");
MODULE_LICENSE("GPL");
