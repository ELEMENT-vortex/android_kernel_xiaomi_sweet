// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2019 The Linux Foundation. All rights reserved.
 * Copyright (c) 2023, Linaro Ltd.
 * Author: Casey Connolly <casey.connolly@linaro.org>
 *
 * This driver is for the switch-mode battery charger and boost
 * hardware found in pmi8998 and related PMICs.
 */

#include <linux/bits.h>
#include <linux/devm-helpers.h>
#include <linux/iio/consumer.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/timekeeping.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/types.h>
#include <linux/of_platform.h>
#include <linux/device.h>
#include <linux/workqueue.h>
#include <linux/usb/vx_dwc3.h>
#include <linux/power/vx_carga.h>
#include <linux/thermal.h>
#include <linux/soc/qcom/vx_rom.h>

enum smb_generation {
	SMB2,
	SMB5,
};

#define SMB_REG_OFFSET(smb) (smb->gen == SMB2 ? 0x600 : 0x100)

/* clang-format off */
#define BATTERY_CHARGER_STATUS_1			0x06
#define BATTERY_CHARGER_STATUS_MASK			GENMASK(2, 0)

#define BATTERY_CHARGER_STATUS_2			0x07
#define SMB2_CHARGER_ERROR_STATUS_BAT_OV_BIT		BIT(5)
#define SMB2_BAT_TEMP_STATUS_HOT_SOFT_LIMIT_BIT	BIT(3)
#define SMB2_BAT_TEMP_STATUS_COLD_SOFT_LIMIT_BIT	BIT(2)
#define SMB2_BAT_TEMP_STATUS_TOO_HOT_BIT		BIT(1)
#define SMB5_CHARGER_ERROR_STATUS_BAT_OV_BIT		BIT(1)
#define SMB2_BAT_TEMP_STATUS_TOO_COLD_BIT		BIT(0)

#define BATTERY_CHARGER_STATUS_7			0x0D
#define SMB5_BAT_TEMP_STATUS_HOT_SOFT_BIT		BIT(5)
#define SMB5_BAT_TEMP_STATUS_COLD_SOFT_BIT		BIT(4)
#define SMB5_BAT_TEMP_STATUS_TOO_HOT_BIT		BIT(3)
#define SMB5_BAT_TEMP_STATUS_TOO_COLD_BIT		BIT(2)

#define CHARGING_ENABLE_CMD				0x42
#define CHARGING_ENABLE_CMD_BIT				BIT(0)

#define CHGR_CFG2					0x51
#define CHG_EN_SRC_BIT					BIT(7)
#define CHG_EN_POLARITY_BIT				BIT(6)
#define PRETOFAST_TRANSITION_CFG_BIT			BIT(5)
#define BAT_OV_ECC_BIT					BIT(4)
#define I_TERM_BIT					BIT(3)
#define AUTO_RECHG_BIT					BIT(2)
#define EN_ANALOG_DROP_IN_VBATT_BIT			BIT(1)
#define CHARGER_INHIBIT_BIT				BIT(0)

#define PRE_CHARGE_CURRENT_CFG				0x60
#define PRE_CHARGE_CURRENT_SETTING_MASK			GENMASK(5, 0)

#define FAST_CHARGE_CURRENT_CFG				0x61
#define FAST_CHARGE_CURRENT_SETTING_MASK		GENMASK(7, 0)

#define FLOAT_VOLTAGE_CFG				0x70
#define FLOAT_VOLTAGE_SETTING_MASK			GENMASK(7, 0)

#define SMB2_FG_UPDATE_CFG_2_SEL			0x7D
#define SMB2_SOC_LT_CHG_RECHARGE_THRESH_SEL_BIT		BIT(2)
#define SMB2_VBT_LT_CHG_RECHARGE_THRESH_SEL_BIT		BIT(1)

#define SMB5_CHARGE_RCHG_SOC_THRESHOLD_CFG_REG		0x7D
#define SMB5_CHARGE_RCHG_SOC_THRESHOLD_CFG_MASK		GENMASK(7, 0)

#define OTG_CFG						0x153
#define OTG_EN_SRC_CFG_BIT				BIT(1)

#define APSD_STATUS					0x307
#define APSD_DTC_STATUS_DONE_BIT			BIT(0)

#define APSD_RESULT_STATUS				0x308
#define APSD_RESULT_STATUS_MASK				GENMASK(6, 0)
#define FLOAT_CHARGER_BIT				BIT(4)
#define DCP_CHARGER_BIT					BIT(3)
#define CDP_CHARGER_BIT					BIT(2)
#define OCP_CHARGER_BIT					BIT(1)
#define SDP_CHARGER_BIT					BIT(0)

#define USBIN_CMD_IL					0x340
#define USBIN_SUSPEND_BIT				BIT(0)

#define CMD_APSD					0x341
#define APSD_RERUN_BIT					BIT(0)

#define CMD_ICL_OVERRIDE				0x342
#define ICL_OVERRIDE_BIT				BIT(0)

#define TYPE_C_CFG					0x358
#define APSD_START_ON_CC_BIT				BIT(7)
#define FACTORY_MODE_DETECTION_EN_BIT			BIT(5)
#define VCONN_OC_CFG_BIT				BIT(1)

#define USBIN_OPTIONS_1_CFG				0x362
/* sweet: QC3 (HVDCP), registros de smb5-reg.h de 4.14 */
#define VX_HVDCP_AUTH_ALG_EN_BIT			BIT(6)
#define VX_HVDCP_EN_BIT					BIT(2)
#define VX_USBIN_ADAPTER_ALLOW_CFG			0x360
#define VX_ALLOW_5V_TO_12V				0x0c
#define VX_CMD_HVDCP_2					0x343
#define VX_QC_CHARGER_BIT				BIT(1)
#define VX_QC_AUTH_DONE_BIT				BIT(2)
#define VX_QC_3P0_BIT					BIT(6)
#define VX_QC_2P0_BIT					BIT(5)
#define AUTO_SRC_DETECT_BIT				BIT(3)
#define HVDCP_EN_BIT					BIT(2)

#define USBIN_LOAD_CFG					0x365	/* sweet: USBIN_BASE + 0x65 (smb5-reg.h); era 0x65 */
#define ICL_OVERRIDE_AFTER_APSD_BIT			BIT(4)

#define USBIN_ICL_OPTIONS				0x366
#define USB51_MODE_BIT					BIT(1)
#define USBIN_MODE_CHG_BIT				BIT(0)

/* PMI8998 only */
#define TYPE_C_INTRPT_ENB_SOFTWARE_CTRL			0x368
#define SMB2_VCONN_EN_SRC_BIT				BIT(4)
#define VCONN_EN_VALUE_BIT				BIT(3)
#define TYPEC_POWER_ROLE_CMD_MASK			GENMASK(2, 0)
#define SMB5_EN_SNK_ONLY_BIT				BIT(1)

#define USBIN_CURRENT_LIMIT_CFG				0x370

#define USBIN_AICL_OPTIONS_CFG				0x380
#define SUSPEND_ON_COLLAPSE_USBIN_BIT			BIT(7)
#define USBIN_AICL_START_AT_MAX_BIT			BIT(5)
#define USBIN_AICL_PERIODIC_RERUN_EN_BIT		BIT(4)
#define USBIN_AICL_ADC_EN_BIT				BIT(3)
#define USBIN_AICL_EN_BIT				BIT(2)
#define USBIN_HV_COLLAPSE_RESPONSE_BIT			BIT(1)
#define USBIN_LV_COLLAPSE_RESPONSE_BIT			BIT(0)

// FIXME: drop these and their programming, no need to set min to 4.3v
#define USBIN_5V_AICL_THRESHOLD_CFG			0x381
#define USBIN_5V_AICL_THRESHOLD_CFG_MASK		GENMASK(2, 0)

#define USBIN_CONT_AICL_THRESHOLD_CFG			0x384
#define USBIN_CONT_AICL_THRESHOLD_CFG_MASK		GENMASK(5, 0)

#define ICL_STATUS(smb)					(SMB_REG_OFFSET(smb) + 0x07)
#define INPUT_CURRENT_LIMIT_MASK			GENMASK(7, 0)

#define POWER_PATH_STATUS(smb)				(SMB_REG_OFFSET(smb) + 0x0B)
#define P_PATH_USE_USBIN_BIT				BIT(4)
#define P_PATH_VALID_INPUT_POWER_SOURCE_STS_BIT		BIT(0)

/* 0x5xx region is PM8150b only Type-C registers */
#define SMB5_TYPE_C_SRC_STATUS_REG			0x508
#define SMB5_DETECTED_SNK_TYPE_MASK			GENMASK(4, 0)
#define SMB5_SRC_DEBUG_ACCESS_BIT			BIT(4)
#define SMB5_SRC_RD_OPEN_BIT				BIT(3)
#define SMB5_SRC_RD_RA_VCONN_BIT			BIT(2)
#define SMB5_AUDIO_ACCESS_RA_RA_BIT			BIT(0)

/* Bits 2:0 match PMI8998 TYPE_C_INTRPT_ENB_SOFTWARE_CTRL */
#define SMB5_TYPE_C_MODE_CFG				0x544
#define SMB5_EN_TRY_SNK_BIT				BIT(4)
#define SMB5_EN_SNK_ONLY_BIT				BIT(1)

#define SMB5_TYPEC_TYPE_C_VCONN_CONTROL			0x546
#define SMB5_VCONN_EN_ORIENTATION_BIT			BIT(2)
#define SMB5_VCONN_EN_VALUE_BIT				BIT(1)
#define SMB5_VCONN_EN_SRC_BIT				BIT(0)


#define SMB5_TYPE_C_DEBUG_ACCESS_SINK			0x54a
#define SMB5_TYPEC_DEBUG_ACCESS_SINK_MASK		GENMASK(4, 0)

#define SMB5_DEBUG_ACCESS_SRC_CFG			0x54C
#define SMB5_EN_UNORIENTED_DEBUG_ACCESS_SRC_BIT	BIT(0)

#define SMB5_TYPE_C_EXIT_STATE_CFG			0x550
#define SMB5_BYPASS_VSAFE0V_DURING_ROLE_SWAP_BIT	BIT(3)
#define SMB5_SEL_SRC_UPPER_REF_BIT			BIT(2)
#define SMB5_EXIT_SNK_BASED_ON_CC_BIT			BIT(0)

/* Common */

#define BARK_BITE_WDOG_PET				0x643
#define BARK_BITE_WDOG_PET_BIT				BIT(0)

#define WD_CFG						0x651
#define WATCHDOG_TRIGGER_AFP_EN_BIT			BIT(7)
#define BARK_WDOG_INT_EN_BIT				BIT(6)
#define WDOG_TIMER_EN_ON_PLUGIN_BIT			BIT(1)

#define SNARL_BARK_BITE_WD_CFG				0x653

#define AICL_RERUN_TIME_CFG				0x661
#define AICL_RERUN_TIME_MASK				GENMASK(1, 0)
#define AIC_RERUN_TIME_3_SECS				0x0

/* FIXME: probably remove this so we get parallel charging? */
#define STAT_CFG					0x690
#define STAT_SW_OVERRIDE_CFG_BIT			BIT(6)

#define SDP_CURRENT_UA					500000
#define CDP_CURRENT_UA					1500000
#define DCP_CURRENT_UA					1500000
#define CURRENT_MAX_UA					DCP_CURRENT_UA
#define SMB2_FLOAT_VOLTAGE_MIN_UV			3487500
#define SMB2_FLOAT_VOLTAGE_MAX_UV			4920000
#define SMB2_FLOAT_VOLTAGE_STEP_UV			7500
#define SMB5_FLOAT_VOLTAGE_MIN_UV			3600000
#define SMB5_FLOAT_VOLTAGE_MAX_UV			4790000
/* clang-format on */

enum charger_status {
	TRICKLE_CHARGE = 0,
	PRE_CHARGE,
	FAST_CHARGE,
	FULLON_CHARGE,
	TAPER_CHARGE,
	TERMINATE_CHARGE,
	INHIBIT_CHARGE,
	DISABLE_CHARGE,
};

struct smb_init_register {
	u16 addr;
	u8 mask;
	u8 val;
};

/**
 * struct smb_chip - smb chip structure
 * @dev:		Device reference for power_supply
 * @name:		The platform device name
 * @base:		Base address for smb registers
 * @regmap:		Register map
 * @batt_info:		Battery data from DT
 * @gen:		Generation of SMBx hardware block
 * @current_step_size_ua: Step size of current limits in uA
 * @current_limit_max_ua: Maximum charging current in uA
 * @initial_charge_enable: Charging enable state before hardware setup
 * @status_change_work: Worker to handle plug/unplug events
 * @cable_irq:		USB plugin IRQ
 * @wakeup_enabled:	If the cable IRQ will cause a wakeup
 * @usb_in_i_chan:	USB_IN current measurement channel
 * @usb_in_v_chan:	USB_IN voltage measurement channel
 * @chg_psy:		Charger power supply instance
 */
struct smb_chip {
	struct device *dev;
	const char *name;
	unsigned int base;
	struct regmap *regmap;
	struct power_supply_battery_info *batt_info;
	enum smb_generation gen;
	unsigned int current_step_size_ua;
	unsigned int current_limit_max_ua;
	u8 initial_charge_enable;

	struct delayed_work status_change_work;
	int cable_irq;
	bool wakeup_enabled;

	struct iio_channel *usb_in_i_chan;
	struct iio_channel *usb_in_v_chan;

	struct power_supply *chg_psy;

	/* sweet: control térmico por temperatura de batería */
	struct delayed_work vx_term_work;
	struct power_supply *vx_bat_psy;
	unsigned int vx_fcc_max_ua;
	unsigned int vx_fv_raw;
	int vx_zona;
	int vx_nivel;			/* nivel térmico ya aplicado */
	bool vx_cortada;		/* carga parada por temperatura */
	time64_t vx_term_s;		/* último control térmico, en BOOTTIME */
	struct wakeup_source *vx_ws;	/* despierto mientras se detecta el cable */
	struct wakeup_source *vx_ws_carga;	/* despierto mientras carga */

	/*
	 * sweet QC3: 0 sin intentar, 1 detección lanzada, 2 QC3, 3 QC2,
	 * 4 sin HVDCP. Se vuelve a 0 al desconectar.
	 */
	int vx_qc_estado;
	/*
	 * sweet: APSD dio SDP/CDP (puerto de datos de un PC) desde que se
	 * enchufó. Un DCP/OCP posterior con el mismo cable es una lectura
	 * falsa (p. ej. tras un reinicio del bus USB) y no debe soltar el USB.
	 */
	bool vx_datos;
	unsigned long vx_t_cable;	/* jiffies del último usb-plugin */
	unsigned long vx_t_arranque;	/* jiffies de la sonda; 0 = cable del arranque visto */
	u8 vx_apsd_ant;			/* resultado de APSD de la lectura anterior */
	unsigned long vx_t_qc;		/* jiffies del inicio de la detección HVDCP */
	struct device *vx_usb_glue;	/* dwc3 desligado mientras hay cargador */
	unsigned int vx_opt1_orig;
	unsigned int vx_allow_orig;
};

struct smb_match_data {
	const char *name;
	enum smb_generation gen;
	size_t init_seq_len;
	const struct smb_init_register *init_seq;
	unsigned int current_step_size_ua;
	unsigned int current_limit_max_ua;
};

static enum power_supply_property smb_properties[] = {
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
};

static bool smb_is_charging(struct smb_chip *chip)
{
	int rc;
	union power_supply_propval status;

	rc = power_supply_get_property(chip->chg_psy, POWER_SUPPLY_PROP_STATUS,
				       &status);
	return !(rc < 0 || status.intval != POWER_SUPPLY_STATUS_CHARGING);
}

static int smb_get_prop_usb_online(struct smb_chip *chip, int *val)
{
	unsigned int stat;
	int rc;

	rc = regmap_read(chip->regmap, chip->base + POWER_PATH_STATUS(chip), &stat);
	if (rc < 0) {
		dev_err(chip->dev, "Couldn't read power path status: %d\n", rc);
		return rc;
	}

	*val = (stat & P_PATH_USE_USBIN_BIT) &&
	       (stat & P_PATH_VALID_INPUT_POWER_SOURCE_STS_BIT);
	return 0;
}

/*
 * Qualcomm "automatic power source detection" aka APSD
 * tells us what type of charger we're connected to.
 */
static int smb_apsd_get_charger_type(struct smb_chip *chip, int *val)
{
	unsigned int apsd_stat, stat;
	int usb_online = 0;
	int rc;

	rc = smb_get_prop_usb_online(chip, &usb_online);
	if (!usb_online) {
		*val = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		return rc;
	}

	rc = regmap_read(chip->regmap, chip->base + APSD_STATUS, &apsd_stat);
	if (rc < 0) {
		dev_err(chip->dev, "Failed to read apsd status, rc = %d", rc);
		return rc;
	}
	if (!(apsd_stat & APSD_DTC_STATUS_DONE_BIT)) {
		dev_dbg(chip->dev, "Apsd not ready");
		return -EAGAIN;
	}

	rc = regmap_read(chip->regmap, chip->base + APSD_RESULT_STATUS, &stat);
	if (rc < 0) {
		dev_err(chip->dev, "Failed to read apsd result, rc = %d", rc);
		return rc;
	}

	stat &= APSD_RESULT_STATUS_MASK;

	if (stat & CDP_CHARGER_BIT)
		*val = POWER_SUPPLY_USB_TYPE_CDP;
	else if (stat & (DCP_CHARGER_BIT | OCP_CHARGER_BIT | FLOAT_CHARGER_BIT))
		*val = POWER_SUPPLY_USB_TYPE_DCP;
	else /* SDP_CHARGER_BIT (or others) */
		*val = POWER_SUPPLY_USB_TYPE_SDP;

	return 0;
}

/* Return 1 when in overvoltage state, else 0 or -errno */
static int smbx_ov_status(struct smb_chip *chip)
{
	u16 reg;
	u8 mask;
	int rc;
	u32 val;

	switch (chip->gen) {
	case SMB2:
		reg = BATTERY_CHARGER_STATUS_2;
		mask = SMB2_CHARGER_ERROR_STATUS_BAT_OV_BIT;
		break;
	case SMB5:
		reg = BATTERY_CHARGER_STATUS_7;
		mask = SMB5_CHARGER_ERROR_STATUS_BAT_OV_BIT;
		break;
	}

	rc = regmap_read(chip->regmap, chip->base + reg, &val);
	if (rc)
		return rc;

	/* sweet: era «reg & mask» (la dirección): nunca informaba de OV. */
	return !!(val & mask);
}

/*
 * sweet (revisión 20/12): el enum charger_status es el del SMB2. El PM6150
 * (SMB5) numera distinto (smb5-reg.h del 4.14): 0 INHIBIT, 1 TRICKLE, 2 PRE,
 * 3 FULLON, 4 TAPER, 5 TERMINATE, 6 PAUSE, 7 DISABLE. Sin traducir, INHIBIT
 * salía como «cargando» (y retenía despierto toda la noche con el cable) y
 * PAUSE como «lleno». PAUSE se trata como DISABLE (no carga).
 */
static unsigned int vx_estado(struct smb_chip *chip, unsigned int st)
{
	static const u8 smb5[8] = {
		INHIBIT_CHARGE, TRICKLE_CHARGE, PRE_CHARGE, FULLON_CHARGE,
		TAPER_CHARGE, TERMINATE_CHARGE, DISABLE_CHARGE, DISABLE_CHARGE,
	};

	st &= BATTERY_CHARGER_STATUS_MASK;
	return chip->gen == SMB5 ? smb5[st] : st;
}

static int smb_get_prop_status(struct smb_chip *chip, int *val)
{
	u32 stat;
	int usb_online = 0;
	int rc;

	rc = smb_get_prop_usb_online(chip, &usb_online);
	if (!usb_online) {
		*val = POWER_SUPPLY_STATUS_DISCHARGING;
		return rc;
	}

	rc = regmap_read(chip->regmap,
			      chip->base + BATTERY_CHARGER_STATUS_1, &stat);
	if (rc < 0) {
		dev_err(chip->dev, "Failed to read charging status ret=%d\n",
			rc);
		return rc;
	}

	rc = smbx_ov_status(chip);
	if (rc < 0)
		return rc;

	/* In overvoltage state */
	if (rc == 1) {
		*val = POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	}

	stat = vx_estado(chip, stat);

	switch (stat) {
	case TRICKLE_CHARGE:
	case PRE_CHARGE:
	case FAST_CHARGE:
	case FULLON_CHARGE:
	case TAPER_CHARGE:
		*val = POWER_SUPPLY_STATUS_CHARGING;
		return rc;
	case DISABLE_CHARGE:
		*val = vx_cp_bombeando() ? POWER_SUPPLY_STATUS_CHARGING :
					   POWER_SUPPLY_STATUS_NOT_CHARGING;
		return rc;
	case TERMINATE_CHARGE:
	case INHIBIT_CHARGE:
		*val = POWER_SUPPLY_STATUS_FULL;
		return rc;
	default:
		*val = POWER_SUPPLY_STATUS_UNKNOWN;
		return rc;
	}
}

static inline int smb_get_current_limit(struct smb_chip *chip,
					 unsigned int *val)
{
	int rc = regmap_read(chip->regmap, chip->base + ICL_STATUS(chip), val);

	if (rc >= 0)
		*val *= chip->current_step_size_ua;
	return rc;
}

static inline int smb_get_current_now(struct smb_chip *chip,
					unsigned int *val)
{
	unsigned int stat;
	bool sink_connected;
	int rc = iio_read_channel_processed(chip->usb_in_i_chan, val);
	if (rc < 0 || chip->gen == SMB2)
		return rc;

	rc = regmap_read(chip->regmap, chip->base + SMB5_TYPE_C_SRC_STATUS_REG, &stat);
	if (rc < 0) {
		dev_err(chip->dev, "Couldn't read type-C status rc=%d\n", rc);
		return rc;
	}

	switch (stat & SMB5_DETECTED_SNK_TYPE_MASK) {
	case SMB5_AUDIO_ACCESS_RA_RA_BIT:
	case SMB5_SRC_DEBUG_ACCESS_BIT:
	case SMB5_SRC_RD_RA_VCONN_BIT:
	case SMB5_SRC_RD_OPEN_BIT:
		sink_connected = true;
		break;
	default:
		sink_connected = false;
		break;
	}

	/*
	 * For PM8150B, scaling factor = reciprocal of
	 * 0.2V/A in Buck mode, 0.4V/A in Boost mode.
	 * For PMI632, scaling factor = reciprocal of
	 * 0.4V/A in Buck mode, 0.8V/A in Boost mode.
	 */
	// TODO: Make member in match data
	int buck_scale = 20;
	int boost_scale = 40;

	if (sink_connected) {
		*val = DIV_ROUND_CLOSEST(*val * 100, boost_scale);
		return rc;
	}

	if (!smb_is_charging(chip)) {
		*val = 0;
		return rc;
	}

	*val = DIV_ROUND_CLOSEST(*val * 100, buck_scale);

	return rc;
}

static int smb_set_current_limit(struct smb_chip *chip, unsigned int val)
{
	unsigned char val_raw;

	if (val > chip->current_limit_max_ua) {
		dev_err(chip->dev,
			"Can't set current limit higher than %u uA\n", chip->current_limit_max_ua);
		return -EINVAL;
	}
	val_raw = val / chip->current_step_size_ua;

	return regmap_write(chip->regmap, chip->base + USBIN_CURRENT_LIMIT_CFG,
			    val_raw);
}

#define VX_TYPE_C_SNK_STATUS				0x506	/* TYPEC_BASE + 0x06 */
#define VX_SNK_RP_MASK					GENMASK(3, 1)	/* RP_STD, RP_1P5, RP_3P0 */
#define VX_SNK_RP_1P5					BIT(2)
#define VX_SNK_RP_3P0					BIT(1)
#define VX_AICL_CMD					0x644	/* MISC_BASE + 0x44 */
#define VX_RESTART_AICL_BIT				BIT(1)

/*
 * sweet: lectura/escritura de registros para diagnóstico.
 *   echo 0x1306 > /sys/module/vx_smbx/parameters/vx_reg        (lee)
 *   echo "0x1366 0x03" > /sys/module/vx_smbx/parameters/vx_reg (escribe)
 * Direcciones absolutas del SPMI (base 0x1000 del cargador incluida).
 */
static struct smb_chip *vx_chip;

static int vx_reg_set(const char *val, const struct kernel_param *kp)
{
	unsigned int addr, v, rd;
	int n;

	if (!vx_chip)
		return -ENODEV;
	n = sscanf(val, "%x %x", &addr, &v);
	if (n < 1 || addr < 0x1000 || addr > 0x1fff)
		return -EINVAL;
	if (n == 2 && regmap_write(vx_chip->regmap, addr, v & 0xff))
		return -EIO;
	if (regmap_read(vx_chip->regmap, addr, &rd))
		return -EIO;
	dev_info(vx_chip->dev, "sweet reg 0x%04x = 0x%02x%s\n", addr, rd,
		 n == 2 ? " (escrito)" : "");
	return 0;
}

static const struct kernel_param_ops vx_reg_ops = { .set = vx_reg_set };
module_param_cb(vx_reg, &vx_reg_ops, NULL, 0200);

/* sweet: volcado de los registros de entrada/carga para diagnóstico */
/*
 * sweet: el volcado de registros + espera de 1,5 s en cada cambio de
 * cargador era diagnóstico: bloqueaba el worker 1,5 s en
 * cada enchufe. Solo con vx_volcado=1.
 */
static bool vx_volcado;
module_param(vx_volcado, bool, 0644);

static void vx_smb_volcado(struct smb_chip *chip)
{
	static const u16 regs[] = { 0x006, 0x106, 0x061, 0x070, 0x107, 0x108,
				    0x10a, 0x308, 0x506, 0x365, 0x366, 0x370,
				    0x10b };
	unsigned int v[ARRAY_SIZE(regs)];
	int i;

	for (i = 0; i < ARRAY_SIZE(regs); i++)
		if (regmap_read(chip->regmap, chip->base + regs[i], &v[i]))
			v[i] = 0xfff;
	dev_info(chip->dev,
		 "sweet regs: bst1=%02x icl_max=%02x fcc=%02x fv=%02x icl_st=%02x aicl_icl=%02x aicl_st=%02x apsd=%02x snk=%02x load=%02x icl_opt=%02x icl_cfg=%02x ppath=%02x\n",
		 v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9],
		 v[10], v[11], v[12]);
}

/*
 * sweet: control térmico de la corriente de carga (FCC) por temperatura de
 * batería (qcom_qg), más conservador que el JEITA de stock (6 A a 15–48 °C,
 * 2,46 A/4,10 V a 48–60 °C) porque no hay mitigación térmica de userspace.
 * Al subir de zona (más corriente) se exigen 2 °C de histéresis.
 */
#define VX_TERM_PERIODO_MS	10000
#define VX_TERM_HIST		20	/* décimas de °C */
#define VX_FV_CALIENTE_UV	4100000

static const struct {
	int t_max;		/* límite superior de la zona, décimas de °C */
	unsigned int fcc_ua;	/* 0 = sin carga; UINT_MAX = máximo del DT */
	bool fv_baja;
} vx_zonas[] = {
	{    0, 0,        false },	/* < 0 °C: sin carga */
	{   50, 500000,   false },	/* 0–5 °C */
	{  100, 1500000,  false },	/* 5–10 °C */
	{  150, 2500000,  false },	/* 10–15 °C */
	{  400, UINT_MAX, false },	/* 15–40 °C */
	{  430, 2000000,  false },	/* 40–43 °C */
	{  450, 1000000,  false },	/* 43–45 °C */
	{  500, 500000,   true  },	/* 45–50 °C: 4,10 V */
	{ INT_MAX, 0,     true  },	/* > 50 °C: sin carga */
};

/*
 * sweet: detección QC3. Con dwc3 en modo dispositivo el PHY QUSB mantiene
 * D+/D- y el SMB5 no completa el protocolo HVDCP (el cargador de 33 W sale
 * como OCP). En 4.14 el USB solo arranca con SDP/CDP. Con un cargador de
 * pared se pone el rol USB a «ninguno», se activa HVDCP y se repite APSD
 * (medido: 0x1308 = 0x48, DCP + QC3; pulsos de 200 mV).
 */
static bool vx_qc3 = true;
module_param(vx_qc3, bool, 0644);
/* 0 = esperas fijas de antes (1,5 s al enchufar y 4 s para HVDCP) */
static bool vx_rapido = true;
module_param(vx_rapido, bool, 0644);
static int vx_qc_estado_param;
module_param_named(vx_qc_estado, vx_qc_estado_param, int, 0444);

/*
 * sweet: VBUS físico (estado RT de la IRQ usb-plugin). La ruta de potencia
 * también cae con la entrada USB suspendida (p. ej. una pausa de carga), y
 * ahí el PC sigue al otro lado: no hay que cortar los datos.
 */
static bool vx_vbus_fisico(struct smb_chip *chip)
{
	bool st = false;

	if (chip->cable_irq > 0 &&
	    !irq_get_irqchip_state(chip->cable_irq, IRQCHIP_STATE_LINE_LEVEL, &st))
		return st;
	return false;
}

/* Pruebas: vx_usb_datos=0/1 quita o pone el VBUS de dwc3 (simula el cable) */
static int vx_usb_datos_set(const char *val, const struct kernel_param *kp)
{
	bool on;
	int ret = kstrtobool(val, &on);

	if (!ret)
		vx_dwc3_qcom_vbus(on);
	return ret;
}

static const struct kernel_param_ops vx_usb_datos_ops = {
	.set = vx_usb_datos_set,
};
module_param_cb(vx_usb_datos, &vx_usb_datos_ops, NULL, 0200);

/* Pruebas: temperatura forzada en décimas de °C (-1000 = desactivado) */
static int vx_temp_forzada = -1000;
module_param(vx_temp_forzada, int, 0644);

static int vx_zona_de(int t)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(vx_zonas) - 1; i++)
		if (t < vx_zonas[i].t_max)
			return i;
	return i;
}

/*
 * Valor crudo de FLOAT_VOLTAGE_CFG. SMB2 (PMI8998): 3,4875 V + 7,5 mV/paso.
 * SMB5 (PM6150/PM8150B, smb5_pm8150b_params de 4.14): 3,6 V + 10 mV/paso,
 * máximo 4,79 V. Antes se usaba la fórmula de SMB2 también en SMB5: 4,40 V
 * escribía 122 = 4,82 V en el PM6150.
 */
static unsigned int vx_fv_raw(struct smb_chip *chip, unsigned int uv)
{
	if (chip->gen == SMB5) {
		uv = clamp_t(unsigned int, uv, SMB5_FLOAT_VOLTAGE_MIN_UV,
			     SMB5_FLOAT_VOLTAGE_MAX_UV);
		return (uv - SMB5_FLOAT_VOLTAGE_MIN_UV) / 10000;
	}
	return (uv - SMB2_FLOAT_VOLTAGE_MIN_UV) / SMB2_FLOAT_VOLTAGE_STEP_UV;
}

/*
 * sweet: nivel térmico de carga del 4.14 (smblib_set_prop_system_temp_level).
 * Se ve como dispositivo de enfriamiento «battery», que es el que mueven
 * mi_thermald (MONITOR-BAT) y la zona térmica del PM6150. Corriente de
 * qcom,thermal-fcc-qc3-normal; el último nivel corta la carga.
 */
static const unsigned int vx_nivel_fcc_ua[VX_NIVEL_SIN_CARGA + 1] = {
	6000000, 5000000, 4500000, 4000000, 3500000, 3000000, 2900000, 2800000,
	2700000, 2600000, 2400000, 2200000, 2000000, 2000000, 750000, 0,
};
static int vx_nivel_pedido;
static bool vx_carga_prohibida;	/* battery/charging_enabled = 0 (MIUI) */

int vx_carga_nivel(void)
{
	if (READ_ONCE(vx_carga_prohibida))
		return VX_NIVEL_SIN_CARGA;
	return READ_ONCE(vx_nivel_pedido);
}

static int vx_enfriar_max(struct thermal_cooling_device *c, unsigned long *e)
{
	*e = VX_NIVEL_SIN_CARGA;
	return 0;
}

static int vx_enfriar_cur(struct thermal_cooling_device *c, unsigned long *e)
{
	*e = READ_ONCE(vx_nivel_pedido);
	return 0;
}

static int vx_enfriar_set(struct thermal_cooling_device *c, unsigned long e)
{
	struct smb_chip *chip = c->devdata;

	if (e > VX_NIVEL_SIN_CARGA)
		return -EINVAL;
	WRITE_ONCE(vx_nivel_pedido, e);
	if (READ_ONCE(chip->vx_nivel) != vx_carga_nivel())
		mod_delayed_work(system_wq, &chip->vx_term_work, 0);
	return 0;
}

static const struct thermal_cooling_device_ops vx_enfriar_ops = {
	.get_max_state = vx_enfriar_max,
	.get_cur_state = vx_enfriar_cur,
	.set_cur_state = vx_enfriar_set,
};

/*
 * Despierto mientras carga, como CHG_AWAKE_VOTER del 4.14. Con cargador de
 * pared nada más retenía el teléfono: dormido no se contaba la carga que
 * entraba (el % se quedaba atrás) y la temperatura se miraba una vez por
 * minuto. Se suelta al terminar, sin cable o con la carga en pausa.
 */
static void vx_retener_carga(struct smb_chip *chip)
{
	unsigned int st, il = 0;
	bool carga = false;

	/*
	 * sweet (revisión 20/12): estado traducido al SMB2 (INHIBIT ya no
	 * cuenta como «cargando») y nada de retener con la entrada USB
	 * suspendida (límite de carga de la ROM): ahí no entra corriente y el
	 * teléfono gastaría batería despierto.
	 */
	if (vx_vbus_fisico(chip) &&
	    !regmap_read(chip->regmap, chip->base + USBIN_CMD_IL, &il) &&
	    !(il & USBIN_SUSPEND_BIT) &&
	    !regmap_read(chip->regmap, chip->base + BATTERY_CHARGER_STATUS_1, &st)) {
		st = vx_estado(chip, st);
		carga = st <= TAPER_CHARGE || chip->vx_cortada || vx_cp_bombeando();
	}
	if (carga)
		__pm_stay_awake(chip->vx_ws_carga);
	else
		__pm_relax(chip->vx_ws_carga);
}

static void vx_mi_nodos(struct smb_chip *chip);

static void vx_term_work(struct work_struct *work)
{
	struct smb_chip *chip = container_of(work, struct smb_chip,
					     vx_term_work.work);
	union power_supply_propval pv;
	unsigned int fcc;
	int zona, t, nivel, rc = -ENODEV;

	if (!chip->vx_bat_psy)
		chip->vx_bat_psy = power_supply_get_by_name("battery");
	if (chip->vx_bat_psy)
		rc = power_supply_get_property(chip->vx_bat_psy,
					       POWER_SUPPLY_PROP_TEMP, &pv);
	if (vx_temp_forzada > -1000) {
		pv.intval = vx_temp_forzada;
		rc = 0;
	}
	if (rc) {
		/* Sin temperatura: 1 A como mucho hasta que la haya */
		zona = 6;
		t = INT_MIN;
	} else {
		t = pv.intval;
		zona = vx_zona_de(t);
		/*
		 * Histéresis: solo se pasa a una zona con más corriente si la
		 * temperatura se aleja 2 °C del límite de la zona actual.
		 */
		if (chip->vx_zona >= 0 && zona != chip->vx_zona) {
			int z = chip->vx_zona;
			unsigned int f_act = vx_zonas[z].fcc_ua;
			unsigned int f_nue = vx_zonas[zona].fcc_ua;

			if (f_nue > f_act &&
			    vx_zona_de(zona > z ? t - VX_TERM_HIST
						: t + VX_TERM_HIST) == z)
				zona = z;
		}
	}

	nivel = vx_carga_nivel();
	if (zona != chip->vx_zona || nivel != chip->vx_nivel) {
		fcc = min3(vx_zonas[zona].fcc_ua, vx_nivel_fcc_ua[nivel],
			   chip->vx_fcc_max_ua);
		regmap_write(chip->regmap, chip->base + FAST_CHARGE_CURRENT_CFG,
			     fcc / chip->current_step_size_ua);
		regmap_update_bits(chip->regmap, chip->base + FLOAT_VOLTAGE_CFG,
				   FLOAT_VOLTAGE_SETTING_MASK,
				   vx_zonas[zona].fv_baja ?
				   min(chip->vx_fv_raw,
				       vx_fv_raw(chip, VX_FV_CALIENTE_UV)) :
				   chip->vx_fv_raw);
		if (t == INT_MIN)
			dev_info(chip->dev,
				 "sweet térmico: sin temperatura de batería, FCC %u mA\n",
				 fcc / 1000);
		else
			dev_info(chip->dev,
				 "sweet térmico: %s%d.%d °C, zona %d, nivel %d, FCC %u mA%s\n",
				 t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10,
				 zona, nivel, fcc / 1000,
				 vx_zonas[zona].fv_baja ? ", 4,10 V" : "");
		chip->vx_zona = zona;
		WRITE_ONCE(chip->vx_nivel, nivel);
	}

	/*
	 * Con 0 mA el cargador sigue diciendo que carga: se para del todo, como
	 * el 4.14 (chg_disable). La bomba usa el mismo bit: al salir lo pone a 1
	 * y aquí se vuelve a quitar.
	 */
	if (!min(vx_zonas[zona].fcc_ua, vx_nivel_fcc_ua[nivel])) {
		if (!vx_cp_bombeando() &&
		    !regmap_clear_bits(chip->regmap, chip->base + CHARGING_ENABLE_CMD,
				       CHARGING_ENABLE_CMD_BIT))
			chip->vx_cortada = true;
	} else if (chip->vx_cortada &&
		   !regmap_set_bits(chip->regmap, chip->base + CHARGING_ENABLE_CMD,
				    CHARGING_ENABLE_CMD_BIT)) {
		chip->vx_cortada = false;
	}

	vx_retener_carga(chip);
	vx_mi_nodos(chip);

	chip->vx_term_s = ktime_get_boottime_seconds();
	schedule_delayed_work(&chip->vx_term_work,
			      msecs_to_jiffies(VX_TERM_PERIODO_MS));
}

static void vx_term_put(void *data)
{
	struct smb_chip *chip = data;

	if (chip->vx_bat_psy)
		power_supply_put(chip->vx_bat_psy);
}

/* Dispositivo «glue» de dwc3 (a6f8800.usb, padre del nodo snps,dwc3). */
static struct device *vx_usb_glue(void)
{
	struct device_node *np, *padre;
	struct platform_device *pdev = NULL;

	np = of_find_compatible_node(NULL, NULL, "snps,dwc3");
	if (!np)
		return NULL;
	padre = of_get_parent(np);
	of_node_put(np);
	if (padre) {
		pdev = of_find_device_by_node(padre);
		of_node_put(padre);
	}
	return pdev ? &pdev->dev : NULL;	/* con referencia */
}

static void vx_qc_religar(struct smb_chip *chip)
{
	if (chip->vx_usb_glue) {
		int r = device_attach(chip->vx_usb_glue);

		dev_info(chip->dev, "sweet QC3: USB religado (%d)\n", r);
		put_device(chip->vx_usb_glue);
		chip->vx_usb_glue = NULL;
	}
}

static void vx_qc_restaurar(struct smb_chip *chip)
{
	chip->vx_datos = false;
	if (!chip->vx_qc_estado)
		return;
	regmap_write(chip->regmap, chip->base + USBIN_OPTIONS_1_CFG,
		     chip->vx_opt1_orig);
	regmap_write(chip->regmap, chip->base + VX_USBIN_ADAPTER_ALLOW_CFG,
		     chip->vx_allow_orig);
	vx_qc_religar(chip);
	chip->vx_qc_estado = 0;
	vx_qc_estado_param = 0;
	dev_info(chip->dev, "sweet QC3: desconectado, HVDCP apagado\n");
}

/* Devuelve true si ha lanzado la detección (el trabajo se reprograma). */
static bool vx_qc_detectar(struct smb_chip *chip)
{
	struct device *glue;
	unsigned int st = 0, res = 0;

	if (chip->gen != SMB5 || !vx_qc3)
		return false;

	if (chip->vx_qc_estado == 0) {
		if (chip->vx_datos)
			return false;
		/*
		 * Solo DCP u OCP: FLOAT también sale un momento al enchufar a un
		 * PC, y ahí no se puede soltar el USB de datos.
		 */
		regmap_read(chip->regmap, chip->base + APSD_RESULT_STATUS, &res);
		if (!(res & (DCP_CHARGER_BIT | OCP_CHARGER_BIT)) ||
		    (res & (SDP_CHARGER_BIT | CDP_CHARGER_BIT)))
			return false;
		/*
		 * Desligar dwc3 apaga el PHY (como en 4.14 sin USB de datos). Se
		 * vuelve a ligar al desconectar el cargador (vx_qc_restaurar).
		 */
		glue = vx_usb_glue();
		if (glue && glue->driver) {
			device_release_driver(glue);
			chip->vx_usb_glue = glue;
		} else if (glue) {
			put_device(glue);
			glue = NULL;
		}
		regmap_read(chip->regmap, chip->base + USBIN_OPTIONS_1_CFG,
			    &chip->vx_opt1_orig);
		regmap_read(chip->regmap, chip->base + VX_USBIN_ADAPTER_ALLOW_CFG,
			    &chip->vx_allow_orig);
		msleep(200);
		regmap_update_bits(chip->regmap, chip->base + USBIN_OPTIONS_1_CFG,
				   VX_HVDCP_AUTH_ALG_EN_BIT | VX_HVDCP_EN_BIT,
				   VX_HVDCP_AUTH_ALG_EN_BIT | VX_HVDCP_EN_BIT);
		regmap_update_bits(chip->regmap, chip->base + CMD_APSD,
				   APSD_RERUN_BIT, APSD_RERUN_BIT);
		chip->vx_qc_estado = 1;
		vx_qc_estado_param = 1;
		dev_info(chip->dev, "sweet QC3: cargador de pared, USB desligado (%s), detectando HVDCP\n",
			 glue ? dev_name(glue) : "no encontrado");
		chip->vx_t_qc = jiffies;
		schedule_delayed_work(&chip->status_change_work,
				      msecs_to_jiffies(vx_rapido ? 700 : 4000));
		return true;
	}

	if (chip->vx_qc_estado == 1) {
		regmap_read(chip->regmap, chip->base + APSD_STATUS, &st);
		regmap_read(chip->regmap, chip->base + APSD_RESULT_STATUS, &res);
		if (res & VX_QC_3P0_BIT)
			chip->vx_qc_estado = 2;
		else if ((st & VX_QC_CHARGER_BIT) || (res & VX_QC_2P0_BIT))
			chip->vx_qc_estado = 3;
		else
			chip->vx_qc_estado = 4;
		vx_qc_estado_param = chip->vx_qc_estado;
		dev_info(chip->dev, "sweet QC3: APSD 0x%02x/0x%02x en %u ms -> %s\n", st, res,
			 jiffies_to_msecs(jiffies - chip->vx_t_qc),
			 chip->vx_qc_estado == 2 ? "QC3" :
			 chip->vx_qc_estado == 3 ? "QC2" : "sin HVDCP");
		/*
		 * Sin HVDCP no hace falta tener el PHY apagado: se vuelve a ligar
		 * el USB, por si era un PC (si no, nunca volvería sin desenchufar).
		 */
		if (chip->vx_qc_estado == 4)
			vx_qc_religar(chip);
	}
	return false;
}

/*
 * Recién enchufado: en vez de esperar 1,5 s fijos se mira APSD cada 100 ms y se
 * sigue en cuanto da un resultado claro dos veces seguidas. FLOAT no lo es (sale
 * un momento al enchufar despacio a un PC): con él se espera el plazo entero.
 * Devuelve true si el trabajo se ha reprogramado.
 */
static bool vx_cable_esperar(struct smb_chip *chip)
{
	unsigned int st = 0, res = 0;
	u8 claro = 0;

	if (!chip->vx_t_cable)
		return false;

	if (vx_rapido && time_before(jiffies, chip->vx_t_cable + msecs_to_jiffies(1500))) {
		if (!regmap_read(chip->regmap, chip->base + APSD_STATUS, &st) &&
		    (st & APSD_DTC_STATUS_DONE_BIT) &&
		    !regmap_read(chip->regmap, chip->base + APSD_RESULT_STATUS, &res) &&
		    !(res & FLOAT_CHARGER_BIT))
			claro = res & (SDP_CHARGER_BIT | CDP_CHARGER_BIT |
				       DCP_CHARGER_BIT | OCP_CHARGER_BIT);
		if (!claro || claro != chip->vx_apsd_ant) {
			chip->vx_apsd_ant = claro;
			schedule_delayed_work(&chip->status_change_work,
					      msecs_to_jiffies(100));
			return true;
		}
	}

	dev_info(chip->dev, "sweet: cable detectado en %u ms (APSD 0x%02x)\n",
		 jiffies_to_msecs(jiffies - chip->vx_t_cable), claro);
	chip->vx_t_cable = 0;
	return false;
}

/*
 * Detección HVDCP en marcha: se mira cada 200 ms y se sigue solo con la
 * autenticación acabada y QC confirmado; si no, a los 4 s como antes. Mientras
 * tanto no se lee el tipo ni se repite APSD: con HVDCP tarda más de 1 s y
 * repetirlo lo reiniciaba sin fin, con la carga en 500 mA (fallo de video36).
 * Devuelve true si el trabajo se ha reprogramado.
 */
static bool vx_qc_esperar(struct smb_chip *chip)
{
	unsigned int st = 0, res = 0;

	if (!vx_rapido || chip->vx_qc_estado != 1 ||
	    time_after_eq(jiffies, chip->vx_t_qc + msecs_to_jiffies(4000)))
		return false;

	if (!regmap_read(chip->regmap, chip->base + APSD_STATUS, &st) &&
	    !regmap_read(chip->regmap, chip->base + APSD_RESULT_STATUS, &res) &&
	    (st & APSD_DTC_STATUS_DONE_BIT) && (st & VX_QC_AUTH_DONE_BIT) &&
	    (res & (VX_QC_3P0_BIT | VX_QC_2P0_BIT)))
		return false;

	schedule_delayed_work(&chip->status_change_work, msecs_to_jiffies(200));
	return true;
}

static void smb_status_change_work(struct work_struct *work)
{
	unsigned int charger_type, current_ua, snk = 0;
	int usb_online = 0;
	int count, rc;
	struct smb_chip *chip;

	chip = container_of(work, struct smb_chip, status_change_work.work);

	smb_get_prop_usb_online(chip, &usb_online);
	if (!usb_online) {
		/* Recién enchufado, la entrada puede tardar en activarse */
		if (chip->vx_t_cable && vx_vbus_fisico(chip) &&
		    time_before(jiffies, chip->vx_t_cable + msecs_to_jiffies(1500))) {
			schedule_delayed_work(&chip->status_change_work,
					      msecs_to_jiffies(100));
			return;
		}
		/*
		 * Encendido con el cable puesto: la inicialización acaba de
		 * activar la entrada y aún no figura como válida. No habrá IRQ
		 * usb-plugin que lo arregle, así que se espera aquí.
		 */
		if (chip->vx_t_arranque && vx_vbus_fisico(chip) &&
		    time_before(jiffies, chip->vx_t_arranque + msecs_to_jiffies(10000))) {
			schedule_delayed_work(&chip->status_change_work,
					      msecs_to_jiffies(100));
			return;
		}
		chip->vx_t_arranque = 0;
		chip->vx_t_cable = 0;
		/*
		 * sweet: sin cable, quitar el VBUS de dwc3 (antes de religar el
		 * USB, que lo lee en la sonda). Ver <linux/usb/vx_dwc3.h>. Con
		 * la entrada solo suspendida (cable puesto) se deja.
		 */
		if (!vx_vbus_fisico(chip))
			vx_dwc3_qcom_vbus(false);
		vx_qc_restaurar(chip);
		vx_retener_carga(chip);
		/* Sin cable basta un momento: se cambian los 10 s por 1 s */
		__pm_relax(chip->vx_ws);
		__pm_wakeup_event(chip->vx_ws, 1000);
		return;
	}

	if (chip->vx_t_arranque) {
		unsigned int apsd = 0;

		chip->vx_t_arranque = 0;
		/*
		 * La inicialización borra el resultado de APSD del cargador de
		 * arranque: sin repetirlo, el tipo quedaba en «Unknown» y un
		 * cargador de pared puesto al encender no pasaba a QC3.
		 */
		regmap_read(chip->regmap, chip->base + APSD_STATUS, &apsd);
		if (chip->gen == SMB5 && !(apsd & APSD_DTC_STATUS_DONE_BIT)) {
			regmap_update_bits(chip->regmap, chip->base + CMD_APSD,
					   APSD_RERUN_BIT, APSD_RERUN_BIT);
			dev_info(chip->dev, "sweet: cable puesto al encender, detectando\n");
			chip->vx_apsd_ant = 0;
			chip->vx_t_cable = jiffies ?: 1;
			schedule_delayed_work(&chip->status_change_work,
					      msecs_to_jiffies(300));
			return;
		}
	}

	if (vx_cable_esperar(chip) || vx_qc_esperar(chip))
		return;

	for (count = 0; count < 3; count++) {
		dev_dbg(chip->dev, "get charger type retry %d\n", count);
		rc = smb_apsd_get_charger_type(chip, &charger_type);
		if (rc != -EAGAIN)
			break;
		msleep(100);
	}

	if (rc < 0 && rc != -EAGAIN) {
		dev_err(chip->dev, "get charger type failed: %d\n", rc);
		return;
	}

	if (rc < 0) {
		rc = regmap_update_bits(chip->regmap, chip->base + CMD_APSD,
					APSD_RERUN_BIT, APSD_RERUN_BIT);
		schedule_delayed_work(&chip->status_change_work,
				      msecs_to_jiffies(1000));
		dev_dbg(chip->dev, "get charger type failed, rerun apsd\n");
		return;
	}

	if (charger_type == POWER_SUPPLY_USB_TYPE_SDP ||
	    charger_type == POWER_SUPPLY_USB_TYPE_CDP) {
		/*
		 * Un DCP falso (medido: APSD repetido con el PHY activo tras un
		 * reinicio del bus) soltó el USB y la segunda lectura ya da el
		 * PC: cancelar la detección y volver a ligar el USB.
		 */
		if (chip->vx_qc_estado) {
			dev_info(chip->dev, "sweet QC3: APSD da puerto de datos (tipo %u): detección cancelada\n",
				 charger_type);
			vx_qc_restaurar(chip);
		}
		chip->vx_datos = true;
		vx_dwc3_qcom_vbus(true);
	} else if (charger_type == POWER_SUPPLY_USB_TYPE_DCP && chip->vx_datos) {
		dev_info(chip->dev, "sweet QC3: DCP tras un puerto de datos con el mismo cable: se trata como SDP\n");
		charger_type = POWER_SUPPLY_USB_TYPE_SDP;
	}

	if (charger_type == POWER_SUPPLY_USB_TYPE_DCP && vx_qc_detectar(chip))
		return;

	switch (charger_type) {
	case POWER_SUPPLY_USB_TYPE_CDP:
		current_ua = CDP_CURRENT_UA;
		break;
	case POWER_SUPPLY_USB_TYPE_DCP:
		current_ua = chip->batt_info->constant_charge_current_max_ua;
		break;
	case POWER_SUPPLY_USB_TYPE_SDP:
	default:
		current_ua = SDP_CURRENT_UA;
		break;
	}

	/*
	 * sweet: fuente tipo C (cable de C a C): manda la corriente que anuncia
	 * por CC, sea cargador o portátil. Con Rp normal (cable de A a C) o sin
	 * Rp (puerto solo fuente) se sigue como hasta ahora, por APSD.
	 */
	if (chip->gen == SMB5) {
		regmap_read(chip->regmap, chip->base + VX_TYPE_C_SNK_STATUS, &snk);
		if (snk & VX_SNK_RP_3P0)
			current_ua = 3000000;
		else if (snk & VX_SNK_RP_1P5)
			current_ua = 1500000;
	}

	smb_set_current_limit(chip, current_ua);

	/*
	 * sweet: en SMB5 la inicialización deja USBIN en modo USB 2.0
	 * (USB51_MODE=1, USBIN_MODE_CHG=0), donde el hardware limita a 500 mA
	 * e ignora USBIN_CURRENT_LIMIT_CFG. Por encima de 500 mA se pasa a modo
	 * de alta corriente con el ICL programado tras APSD (SW_OVERRIDE_HC_MODE
	 * de smblib_icl_override en smb5-lib de 4.14); si no, al modo USB 2.0.
	 */
	if (chip->gen == SMB5) {
		bool hc = current_ua > SDP_CURRENT_UA;
		bool sin_cc;

		/*
		 * Sin Rp, o con el Rp normal de un cable de A a C, el hardware
		 * deja ICL_MAX en 500 mA. Igual que SW_OVERRIDE_NO_CC_MODE y
		 * SW_OVERRIDE_HC_MODE de 4.14, con ICL_OVERRIDE el ICL programado
		 * manda (medido: 1,495 A con cargador DCP).
		 */
		sin_cc = !(snk & (VX_SNK_RP_1P5 | VX_SNK_RP_3P0));

		regmap_update_bits(chip->regmap, chip->base + USBIN_ICL_OPTIONS,
				   USBIN_MODE_CHG_BIT, hc ? USBIN_MODE_CHG_BIT : 0);
		regmap_update_bits(chip->regmap, chip->base + CMD_ICL_OVERRIDE,
				   ICL_OVERRIDE_BIT,
				   hc && sin_cc ? ICL_OVERRIDE_BIT : 0);
		regmap_update_bits(chip->regmap, chip->base + USBIN_LOAD_CFG,
				   ICL_OVERRIDE_AFTER_APSD_BIT,
				   hc ? ICL_OVERRIDE_AFTER_APSD_BIT : 0);
		/*
		 * AICL ya terminó en el límite anterior (500 mA) y no sube solo:
		 * reiniciarlo para que suba hasta el nuevo ICL (RESTART_AICL de
		 * smblib_run_aicl, AICL_CMD = MISC_BASE + 0x44).
		 */
		if (hc)
			regmap_update_bits(chip->regmap, chip->base + VX_AICL_CMD,
					   VX_RESTART_AICL_BIT, VX_RESTART_AICL_BIT);
		dev_info(chip->dev, "sweet: tipo %u, Rp 0x%02x, ICL %u uA, modo %s%s\n",
			 charger_type, snk & (unsigned int)VX_SNK_RP_MASK, current_ua, hc ? "alta corriente" : "USB 2.0",
			 hc && sin_cc ? " (sin CC, ICL_OVERRIDE)" : "");
		if (vx_volcado) {
			vx_smb_volcado(chip);
			msleep(1500);
			vx_smb_volcado(chip);
		}
	}

	vx_retener_carga(chip);
	power_supply_changed(chip->chg_psy);
}

static int smb_get_iio_chan(struct smb_chip *chip, struct iio_channel *chan,
			     int *val)
{
	if (!smb_is_charging(chip)) {
		*val = 0;
		return 0;
	}

	if (IS_ERR(chan)) {
		dev_err(chip->dev, "Failed to chan, err = %li", PTR_ERR(chan));
		return PTR_ERR(chan);
	}

	return iio_read_channel_processed(chan, val);
}

static int smb5_get_prop_health(struct smb_chip *chip, int *val)
{
	int rc;
	unsigned int stat;

	rc = smbx_ov_status(chip);

	/* Treat any error as if we are in the overvoltage state */
	if (rc < 0)
		dev_err(chip->dev, "Couldn't determine overvoltage status!");
	if (rc) {
		dev_err(chip->dev, "battery over-voltage");
		*val = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
		return 0;
	}

	rc = regmap_read(chip->regmap, chip->base + BATTERY_CHARGER_STATUS_7,
			 &stat);
	if (rc < 0) {
		dev_err(chip->dev, "Couldn't read charger status 7 rc=%d\n", rc);
		return rc;
	}

	if (stat & SMB5_BAT_TEMP_STATUS_TOO_COLD_BIT)
		*val = POWER_SUPPLY_HEALTH_COLD;
	else if (stat & SMB5_BAT_TEMP_STATUS_TOO_HOT_BIT)
		*val = POWER_SUPPLY_HEALTH_OVERHEAT;
	else if (stat & SMB5_BAT_TEMP_STATUS_COLD_SOFT_BIT)
		*val = POWER_SUPPLY_HEALTH_COOL;
	else if (stat & SMB5_BAT_TEMP_STATUS_HOT_SOFT_BIT)
		*val = POWER_SUPPLY_HEALTH_WARM;
	else
		*val = POWER_SUPPLY_HEALTH_GOOD;

	return 0;
}

static int smb2_get_prop_health(struct smb_chip *chip, int *val)
{
	int rc;
	unsigned int stat;

	rc = regmap_read(chip->regmap, chip->base + BATTERY_CHARGER_STATUS_2,
			 &stat);
	if (rc < 0) {
		dev_err(chip->dev, "Couldn't read charger status rc=%d\n", rc);
		return rc;
	}

	if (stat & SMB2_CHARGER_ERROR_STATUS_BAT_OV_BIT)
		*val = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	else if (stat & SMB2_BAT_TEMP_STATUS_TOO_COLD_BIT)
		*val = POWER_SUPPLY_HEALTH_COLD;
	else if (stat & SMB2_BAT_TEMP_STATUS_TOO_HOT_BIT)
		*val = POWER_SUPPLY_HEALTH_OVERHEAT;
	else if (stat & SMB2_BAT_TEMP_STATUS_COLD_SOFT_LIMIT_BIT)
		*val = POWER_SUPPLY_HEALTH_COOL;
	else if (stat & SMB2_BAT_TEMP_STATUS_HOT_SOFT_LIMIT_BIT)
		*val = POWER_SUPPLY_HEALTH_WARM;
	else
		*val = POWER_SUPPLY_HEALTH_GOOD;

	return 0;
}

static int smb_get_prop_health(struct smb_chip *chip, int *val)
{
	switch (chip->gen) {
	case SMB2:
		return smb2_get_prop_health(chip, val);
	case SMB5:
		return smb5_get_prop_health(chip, val);
	}

	return -EINVAL;
}

static int smb_get_property(struct power_supply *psy,
			     enum power_supply_property psp,
			     union power_supply_propval *val)
{
	struct smb_chip *chip = power_supply_get_drvdata(psy);
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_MANUFACTURER:
		val->strval = "Qualcomm";
		return 0;
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = chip->name;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		return smb_get_current_limit(chip, &val->intval);
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		return smb_get_current_now(chip, &val->intval);
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = smb_get_iio_chan(chip, chip->usb_in_v_chan,
					 &val->intval);
		if (!ret) {
			if (chip->gen == SMB5)
				val->intval *= 16;
		}
		return ret;
	case POWER_SUPPLY_PROP_ONLINE:
		return smb_get_prop_usb_online(chip, &val->intval);
	case POWER_SUPPLY_PROP_STATUS:
		return smb_get_prop_status(chip, &val->intval);
	case POWER_SUPPLY_PROP_HEALTH:
		return smb_get_prop_health(chip, &val->intval);
	case POWER_SUPPLY_PROP_USB_TYPE:
		return smb_apsd_get_charger_type(chip, &val->intval);
	default:
		dev_err(chip->dev, "invalid property: %d\n", psp);
		return -EINVAL;
	}
}

static int smb_set_property(struct power_supply *psy,
			     enum power_supply_property psp,
			     const union power_supply_propval *val)
{
	struct smb_chip *chip = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		return regmap_update_bits(chip->regmap, chip->base + USBIN_CMD_IL,
					  USBIN_SUSPEND_BIT, !val->intval);
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		return smb_set_current_limit(chip, val->intval);
	default:
		dev_err(chip->dev, "No setter for property: %d\n", psp);
		return -EINVAL;
	}
}

static int smb_property_is_writable(struct power_supply *psy,
				     enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		return 1;
	default:
		return 0;
	}
}

static irqreturn_t smb_handle_batt_overvoltage(int irq, void *data)
{
	struct smb_chip *chip = data;
	int rc;

	rc = smbx_ov_status(chip);
	if (rc < 0) {
		dev_err(chip->dev, "Couldn't read charger status: %d\n", rc);
		return IRQ_HANDLED;
	}

	if (rc) {
		/* The hardware stops charging automatically */
		dev_err(chip->dev, "battery overvoltage detected\n");
	}

	power_supply_changed(chip->chg_psy);

	return IRQ_HANDLED;
}

static irqreturn_t smb_handle_usb_plugin(int irq, void *data)
{
	struct smb_chip *chip = data;

	/*
	 * sweet: la IRQ despierta al sistema, pero la detección sigue en un
	 * trabajo con temporizador, que no corre dormido. Sin retenerlo, a los
	 * 100 ms volvía a s2idle con la detección a medias: ni USB de datos ni
	 * carga rápida hasta encender la pantalla. 10 s cubren la detección
	 * HVDCP (4 s) y la enumeración del PC, que ya retiene por su lado
	 * (vx_usb_pc).
	 */
	__pm_wakeup_event(chip->vx_ws, 10000);

	power_supply_changed(chip->chg_psy);

	chip->vx_apsd_ant = 0;
	chip->vx_t_cable = jiffies ?: 1;
	mod_delayed_work(system_wq, &chip->status_change_work,
			 msecs_to_jiffies(vx_rapido ? 300 : 1500));

	return IRQ_HANDLED;
}

static irqreturn_t smb_handle_usb_icl_change(int irq, void *data)
{
	struct smb_chip *chip = data;

	power_supply_changed(chip->chg_psy);

	return IRQ_HANDLED;
}

static irqreturn_t smb_handle_wdog_bark(int irq, void *data)
{
	struct smb_chip *chip = data;
	int rc;

	power_supply_changed(chip->chg_psy);

	rc = regmap_write(chip->regmap, chip->base + BARK_BITE_WDOG_PET,
			  BARK_BITE_WDOG_PET_BIT);
	if (rc < 0)
		dev_err(chip->dev, "Couldn't pet the dog rc=%d\n", rc);

	return IRQ_HANDLED;
}

static const struct power_supply_desc smb_psy_desc = {
	.name = "SMB2_charger",
	.type = POWER_SUPPLY_TYPE_USB,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_SDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_DCP) |
		     BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN),
	.properties = smb_properties,
	.num_properties = ARRAY_SIZE(smb_properties),
	.get_property = smb_get_property,
	.set_property = smb_set_property,
	.property_is_writeable = smb_property_is_writable,
};

/* Init sequence derived from vendor downstream driver */
static const struct smb_init_register smb5_init_seq[] = {
	{ .addr = USBIN_CMD_IL, .mask = USBIN_SUSPEND_BIT, .val = 0 },
	/*
	 * By default configure us as an upstream facing port
	 * FIXME: This will be handled by the type-c driver
	 */
	{ .addr = SMB5_TYPE_C_MODE_CFG,
	  .mask = SMB5_EN_TRY_SNK_BIT | SMB5_EN_SNK_ONLY_BIT,
	  .val = SMB5_EN_TRY_SNK_BIT },
	{ .addr = SMB5_TYPEC_TYPE_C_VCONN_CONTROL,
	  .mask = SMB5_VCONN_EN_ORIENTATION_BIT | SMB5_VCONN_EN_SRC_BIT |
		  SMB5_VCONN_EN_VALUE_BIT,
	  .val = SMB2_VCONN_EN_SRC_BIT },
	{ .addr = SMB5_DEBUG_ACCESS_SRC_CFG,
	  .mask = SMB5_EN_UNORIENTED_DEBUG_ACCESS_SRC_BIT,
	  .val = SMB5_EN_UNORIENTED_DEBUG_ACCESS_SRC_BIT },
	{ .addr = SMB5_TYPE_C_EXIT_STATE_CFG,
	  .mask = SMB5_SEL_SRC_UPPER_REF_BIT,
	  .val = SMB5_SEL_SRC_UPPER_REF_BIT },
	/*
	 * Disable Type-C factory mode and stay in Attached.SRC state when VCONN
	 * over-current happens
	 */
	{ .addr = TYPE_C_CFG,
	  .mask = APSD_START_ON_CC_BIT,
	  .val = 0 },
	{ .addr = SMB5_TYPE_C_DEBUG_ACCESS_SINK,
	  .mask = SMB5_TYPEC_DEBUG_ACCESS_SINK_MASK,
	  /* sweet: 0x07 como el 4.14 del sweet (sin el bit 4, modo fábrica) */
	  .val = 0x07 },
	/* Configure VBUS for software control */
	{ .addr = OTG_CFG, .mask = OTG_EN_SRC_CFG_BIT, .val = 0 },
	/*
	 * Recharge when State Of Charge drops below 98%.
	 */
	{ .addr = SMB5_CHARGE_RCHG_SOC_THRESHOLD_CFG_REG,
	  .mask = SMB5_CHARGE_RCHG_SOC_THRESHOLD_CFG_MASK,
	  .val = 250 },
	/* Enable charging */
	{ .addr = CHARGING_ENABLE_CMD,
	  .mask = CHARGING_ENABLE_CMD_BIT,
	  .val = CHARGING_ENABLE_CMD_BIT },
	/* Enable BC1P2 auto Src detect */
	{ .addr = USBIN_OPTIONS_1_CFG,
	  .mask = AUTO_SRC_DETECT_BIT,
	  .val = AUTO_SRC_DETECT_BIT },
	/* Set the default SDP charger type to a 500ma USB 2.0 port */
	{ .addr = USBIN_ICL_OPTIONS,
	  .mask = USBIN_MODE_CHG_BIT,
	  .val = USBIN_MODE_CHG_BIT },
	{ .addr = CMD_ICL_OVERRIDE,
	  .mask = ICL_OVERRIDE_BIT,
	  .val = 0 },
	{ .addr = USBIN_LOAD_CFG,
	  .mask = ICL_OVERRIDE_AFTER_APSD_BIT,
	  .val = 0 },
	/* Disable watchdog */
	{ .addr = SNARL_BARK_BITE_WD_CFG, .mask = 0xff, .val = 0 },
	{ .addr = WD_CFG,
	  .mask = WATCHDOG_TRIGGER_AFP_EN_BIT | WDOG_TIMER_EN_ON_PLUGIN_BIT |
		  BARK_WDOG_INT_EN_BIT,
	  .val = 0 },
	/*
	 * Enable Automatic Input Current Limit, this will slowly ramp up the current
	 * When connected to a wall charger, and automatically stop when it detects
	 * the charger current limit (voltage drop?) or it reaches the programmed limit.
	 */
	{ .addr = USBIN_AICL_OPTIONS_CFG,
	  .mask = USBIN_AICL_PERIODIC_RERUN_EN_BIT | USBIN_AICL_ADC_EN_BIT
			| USBIN_AICL_EN_BIT | SUSPEND_ON_COLLAPSE_USBIN_BIT,
	  .val = USBIN_AICL_PERIODIC_RERUN_EN_BIT | USBIN_AICL_ADC_EN_BIT
			| USBIN_AICL_EN_BIT | SUSPEND_ON_COLLAPSE_USBIN_BIT },
};

/* Init sequence derived from vendor downstream driver */
static const struct smb_init_register smb2_init_seq[] = {
	/*
	 * By default configure us as an upstream facing port
	 * FIXME: This will be handled by the type-c driver
	 */
	{ .addr = TYPE_C_INTRPT_ENB_SOFTWARE_CTRL,
	  .mask = TYPEC_POWER_ROLE_CMD_MASK | SMB2_VCONN_EN_SRC_BIT |
		  VCONN_EN_VALUE_BIT,
	  .val = SMB2_VCONN_EN_SRC_BIT },
	/*
	 * Disable Type-C factory mode and stay in Attached.SRC state when VCONN
	 * over-current happens
	 */
	{ .addr = TYPE_C_CFG,
	  .mask = FACTORY_MODE_DETECTION_EN_BIT | VCONN_OC_CFG_BIT,
	  .val = 0 },
	/* Configure VBUS for software control */
	{ .addr = OTG_CFG, .mask = OTG_EN_SRC_CFG_BIT, .val = 0 },
	/*
	 * Use VBAT to determine the recharge threshold when battery is full
	 * rather than the state of charge.
	 */
	{ .addr = SMB2_FG_UPDATE_CFG_2_SEL,
	  .mask = SMB2_SOC_LT_CHG_RECHARGE_THRESH_SEL_BIT |
		  SMB2_VBT_LT_CHG_RECHARGE_THRESH_SEL_BIT,
	  .val = SMB2_VBT_LT_CHG_RECHARGE_THRESH_SEL_BIT },
	{ .addr = USBIN_OPTIONS_1_CFG, .mask = HVDCP_EN_BIT, .val = 0 },
	/*
	 * Match downstream defaults
	 * CHG_EN_SRC_BIT - charger enable is controlled by software
	 * CHG_EN_POLARITY_BIT - polarity of charge enable pin when in HW control
	 *                       pulled low on OnePlus 6 and SHIFT6mq
	 * PRETOFAST_TRANSITION_CFG_BIT -
	 * BAT_OV_ECC_BIT -
	 * I_TERM_BIT - Current termination ?? 0 = enabled
	 * AUTO_RECHG_BIT - Enable automatic recharge when battery is full
	 *                  0 = enabled
	 * EN_ANALOG_DROP_IN_VBATT_BIT
	 * CHARGER_INHIBIT_BIT - Inhibit charging based on battery voltage
	 *                       instead of ??
	 */
	{ .addr = CHGR_CFG2,
	  .mask = CHG_EN_SRC_BIT | CHG_EN_POLARITY_BIT |
		  PRETOFAST_TRANSITION_CFG_BIT | BAT_OV_ECC_BIT | I_TERM_BIT |
		  AUTO_RECHG_BIT | EN_ANALOG_DROP_IN_VBATT_BIT |
		  CHARGER_INHIBIT_BIT,
	  .val = CHARGER_INHIBIT_BIT },
	/*
	 * Set the enable command only once CHGR_CFG2 has selected software
	 * control, or a charger its watchdog has disabled stays disabled.
	 */
	{ .addr = CHARGING_ENABLE_CMD,
	  .mask = CHARGING_ENABLE_CMD_BIT,
	  .val = CHARGING_ENABLE_CMD_BIT },
	/* STAT pin software override, match downstream. Parallel charging? */
	{ .addr = STAT_CFG,
	  .mask = STAT_SW_OVERRIDE_CFG_BIT,
	  .val = STAT_SW_OVERRIDE_CFG_BIT },
	/* Set the default SDP charger type to a 500ma USB 2.0 port */
	{ .addr = USBIN_ICL_OPTIONS,
	  .mask = USB51_MODE_BIT | USBIN_MODE_CHG_BIT,
	  .val = USB51_MODE_BIT },
	/* Disable watchdog */
	{ .addr = SNARL_BARK_BITE_WD_CFG, .mask = 0xff, .val = 0 },
	{ .addr = WD_CFG,
	  .mask = WATCHDOG_TRIGGER_AFP_EN_BIT | WDOG_TIMER_EN_ON_PLUGIN_BIT |
		  BARK_WDOG_INT_EN_BIT,
	  .val = 0 },
	/* These bits aren't documented anywhere */
	{ .addr = USBIN_5V_AICL_THRESHOLD_CFG,
	  .mask = USBIN_5V_AICL_THRESHOLD_CFG_MASK,
	  .val = 0x3 },
	{ .addr = USBIN_CONT_AICL_THRESHOLD_CFG,
	  .mask = USBIN_CONT_AICL_THRESHOLD_CFG_MASK,
	  .val = 0x3 },
	/*
	 * Enable Automatic Input Current Limit, this will slowly ramp up the current
	 * When connected to a wall charger, and automatically stop when it detects
	 * the charger current limit (voltage drop?) or it reaches the programmed limit.
	 */
	{ .addr = USBIN_AICL_OPTIONS_CFG,
	  .mask = USBIN_AICL_START_AT_MAX_BIT | USBIN_AICL_ADC_EN_BIT |
		  USBIN_AICL_EN_BIT | SUSPEND_ON_COLLAPSE_USBIN_BIT |
		  USBIN_HV_COLLAPSE_RESPONSE_BIT |
		  USBIN_LV_COLLAPSE_RESPONSE_BIT,
	  .val = USBIN_HV_COLLAPSE_RESPONSE_BIT |
		 USBIN_LV_COLLAPSE_RESPONSE_BIT | USBIN_AICL_EN_BIT },
	/*
	 * Set pre charge current to default, the OnePlus 6 bootloader
	 * sets this very conservatively.
	 */
	{ .addr = PRE_CHARGE_CURRENT_CFG,
	  .mask = PRE_CHARGE_CURRENT_SETTING_MASK,
	  /* 20 * step size 25000 uA = 500000 uA */
	  .val = 20 },
};

struct smb_match_data pmi8998_match_data = {
	.init_seq = smb2_init_seq,
	.init_seq_len = ARRAY_SIZE(smb2_init_seq),
	.name = "pmi8998",
	.gen = SMB2,
	.current_step_size_ua = 25000,
	.current_limit_max_ua = 4800000,
};

struct smb_match_data pm660_match_data = {
	.init_seq = smb2_init_seq,
	.init_seq_len = ARRAY_SIZE(smb2_init_seq),
	.name = "pm660",
	.gen = SMB2,
	.current_step_size_ua = 25000,
	.current_limit_max_ua = 4800000,
};

struct smb_match_data pm8150b_match_data = {
	.init_seq = smb5_init_seq,
	.init_seq_len = ARRAY_SIZE(smb5_init_seq),
	.name = "pm8150b",
	.gen = SMB5,
	.current_step_size_ua = 50000,
	.current_limit_max_ua = 5000000,
};

struct smb_match_data pm7250b_match_data = {
	.init_seq = smb5_init_seq,
	.init_seq_len = ARRAY_SIZE(smb5_init_seq),
	.name = "pm7250b",
	.gen = SMB5,
	.current_step_size_ua = 50000,
	.current_limit_max_ua = 5000000,
};


static int smb_init_hw(struct smb_chip *chip, const struct smb_init_register *init_seq, size_t len)
{
	int rc, i;

	for (i = 0; i < len; i++) {
		dev_dbg(chip->dev, "%d: Writing 0x%02x to 0x%02x\n", i,
			init_seq[i].val, init_seq[i].addr);
		rc = regmap_update_bits(chip->regmap,
					chip->base + init_seq[i].addr,
					init_seq[i].mask,
					init_seq[i].val);
		if (rc < 0)
			return dev_err_probe(chip->dev, rc,
					     "%s: init command %d failed\n",
					     __func__, i);
	}

	return 0;
}

static void smb_restore_charge_enable(void *data)
{
	struct smb_chip *chip = data;
	int rc;

	rc = regmap_update_bits(chip->regmap,
				chip->base + CHARGING_ENABLE_CMD,
				CHARGING_ENABLE_CMD_BIT,
				chip->initial_charge_enable);
	if (rc < 0)
		dev_err(chip->dev, "Couldn't restore charging state: %d\n", rc);
}

static int smb_init_irq(struct smb_chip *chip, int *irq, const char *name,
			 irqreturn_t (*handler)(int irq, void *data))
{
	int irqnum;
	int rc;

	irqnum = platform_get_irq_byname(to_platform_device(chip->dev), name);
	if (irqnum < 0)
		return irqnum;

	rc = devm_request_threaded_irq(chip->dev, irqnum, NULL, handler,
				       IRQF_ONESHOT, name, chip);
	if (rc < 0)
		return dev_err_probe(chip->dev, rc, "Couldn't request irq %s\n",
				     name);

	if (irq)
		*irq = irqnum;

	return 0;
}

/*
 * sweet: /sys/class/power_supply/bms/fastcharge_mode, como en el 4.14. Android
 * lo lee para avisar de «carga rápida»: 1 con QC2/QC3 o una fuente USB-C de 3 A.
 */
static ssize_t fastcharge_mode_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct smb_chip *chip = power_supply_get_drvdata(to_power_supply(dev));
	unsigned int snk = 0;
	int online = 0;

	smb_get_prop_usb_online(chip, &online);
	if (online && chip->gen == SMB5)
		regmap_read(chip->regmap, chip->base + VX_TYPE_C_SNK_STATUS, &snk);

	return sysfs_emit(buf, "%d\n", online &&
			  (chip->vx_qc_estado == 2 || chip->vx_qc_estado == 3 ||
			   (snk & VX_SNK_RP_3P0)));
}
static DEVICE_ATTR_RO(fastcharge_mode);

static struct attribute *vx_bms_attrs[] = {
	&dev_attr_fastcharge_mode.attr,
	NULL
};
ATTRIBUTE_GROUPS(vx_bms);

/* El núcleo exige al menos una propiedad para registrar la fuente */
static const enum power_supply_property vx_bms_props[] = {
	POWER_SUPPLY_PROP_TECHNOLOGY,
};

static int vx_bms_get(struct power_supply *psy, enum power_supply_property psp,
		      union power_supply_propval *val)
{
	if (psp != POWER_SUPPLY_PROP_TECHNOLOGY)
		return -EINVAL;
	val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
	return 0;
}

static const struct power_supply_desc vx_bms_desc = {
	.name = "bms",
	.type = POWER_SUPPLY_TYPE_UNKNOWN,
	.properties = vx_bms_props,
	.num_properties = ARRAY_SIZE(vx_bms_props),
	.get_property = vx_bms_get,
};

static void vx_bms_registrar(struct smb_chip *chip)
{
	struct power_supply_config cfg = {
		.drv_data = chip,
		.attr_grp = vx_bms_groups,
	};
	struct power_supply *psy;

	psy = devm_power_supply_register(chip->dev, &vx_bms_desc, &cfg);
	if (IS_ERR(psy))
		dev_warn(chip->dev, "sweet: sin fuente bms: %pe\n", psy);
}

/*
 * sweet: nodos de usb, battery y bms que solo busca MIUI (micharge, mi_thermald,
 * carga rápida de SystemUI). Con vortex.miui=1. Lo que aquí no se puede saber de
 * verdad no se pone: «authentic» necesita el chip DS28E16 de la batería.
 */
static struct smb_chip *vx_mi_chip;

static int vx_mi_leer(const char *psy, enum power_supply_property p)
{
	union power_supply_propval v = {};
	struct power_supply *s = power_supply_get_by_name(psy);
	int rc;

	if (!s)
		return -ENODEV;
	rc = power_supply_get_property(s, p, &v);
	power_supply_put(s);
	return rc ? rc : v.intval;
}

static const char *vx_mi_tipo(void)
{
	unsigned int res = 0;
	int online = 0;

	smb_get_prop_usb_online(vx_mi_chip, &online);
	if (!online)
		return "Unknown";
	if (vx_mi_chip->vx_qc_estado == 2)
		return "USB_HVDCP_3";
	if (vx_mi_chip->vx_qc_estado == 3)
		return "USB_HVDCP";
	regmap_read(vx_mi_chip->regmap, vx_mi_chip->base + APSD_RESULT_STATUS, &res);
	if (res & CDP_CHARGER_BIT)
		return "USB_CDP";
	if (res & (DCP_CHARGER_BIT | OCP_CHARGER_BIT))
		return "USB_DCP";
	if (res & FLOAT_CHARGER_BIT)
		return "USB_FLOAT";
	return "USB";
}

static ssize_t real_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", vx_mi_tipo());
}
static DEVICE_ATTR_RO(real_type);

/* 0 normal, 1 rápida (adapter_cap[] del 4.14); con frío o calor, 0 */
static ssize_t quick_charge_type_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	int salud = vx_mi_leer("battery", POWER_SUPPLY_PROP_HEALTH);

	return sysfs_emit(buf, "%d\n", salud != POWER_SUPPLY_HEALTH_COLD &&
			  salud != POWER_SUPPLY_HEALTH_OVERHEAT &&
			  !strncmp(vx_mi_tipo(), "USB_HVDCP", 9));
}
static DEVICE_ATTR_RO(quick_charge_type);

static ssize_t typec_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	unsigned int snk = 0;
	int online = 0;

	smb_get_prop_usb_online(vx_mi_chip, &online);
	if (!online)
		return sysfs_emit(buf, "Nothing attached\n");
	regmap_read(vx_mi_chip->regmap, vx_mi_chip->base + VX_TYPE_C_SNK_STATUS, &snk);
	return sysfs_emit(buf, "Source attached (%s current)\n",
			  snk & VX_SNK_RP_3P0 ? "high" :
			  snk & VX_SNK_RP_1P5 ? "medium" : "default");
}
static DEVICE_ATTR_RO(typec_mode);

#define VX_TYPE_C_MISC_STATUS		0x50b	/* TYPEC_BASE + 0x0b */
static ssize_t typec_cc_orientation_show(struct device *dev,
					 struct device_attribute *attr, char *buf)
{
	unsigned int v = 0;

	regmap_read(vx_mi_chip->regmap, vx_mi_chip->base + VX_TYPE_C_MISC_STATUS, &v);
	return sysfs_emit(buf, "%d\n", v & BIT(0) ? (v & BIT(1) ? 2 : 1) : 0);
}
static DEVICE_ATTR_RO(typec_cc_orientation);

/* Este kernel no negocia USB-PD: siempre 0, y es verdad */
static ssize_t vx_mi_sin_pd(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0\n");
}
static struct device_attribute dev_attr_pd_active = __ATTR(pd_active, 0444, vx_mi_sin_pd, NULL);
static struct device_attribute dev_attr_pd_authentication =
	__ATTR(pd_authentication, 0444, vx_mi_sin_pd, NULL);
static struct device_attribute dev_attr_apdo_max = __ATTR(apdo_max, 0444, vx_mi_sin_pd, NULL);

static ssize_t vx_mi_usb_prop(struct device_attribute *attr, char *buf);
static ssize_t vx_mi_usb_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return vx_mi_usb_prop(attr, buf);
}
static struct device_attribute dev_attr_vx_usb_v = __ATTR(voltage_now, 0444, vx_mi_usb_show, NULL);
static struct device_attribute dev_attr_vx_usb_i =
	__ATTR(input_current_now, 0444, vx_mi_usb_show, NULL);

static ssize_t vx_mi_usb_prop(struct device_attribute *attr, char *buf)
{
	union power_supply_propval v = {};
	int rc = power_supply_get_property(vx_mi_chip->chg_psy,
					   attr == &dev_attr_vx_usb_v ?
					   POWER_SUPPLY_PROP_VOLTAGE_NOW :
					   POWER_SUPPLY_PROP_CURRENT_NOW, &v);

	return rc ? rc : sysfs_emit(buf, "%d\n", v.intval);
}

static struct attribute *vx_mi_usb_attrs[] = {
	&dev_attr_real_type.attr,
	&dev_attr_quick_charge_type.attr,
	&dev_attr_typec_mode.attr,
	&dev_attr_typec_cc_orientation.attr,
	&dev_attr_pd_active.attr,
	&dev_attr_pd_authentication.attr,
	&dev_attr_apdo_max.attr,
	&dev_attr_vx_usb_v.attr,
	&dev_attr_vx_usb_i.attr,
	NULL
};
static const struct attribute_group vx_mi_usb_group = { .attrs = vx_mi_usb_attrs };

static void vx_mi_reaplicar(void)
{
	mod_delayed_work(system_wq, &vx_mi_chip->vx_term_work, 0);
}

static ssize_t charging_enabled_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", !READ_ONCE(vx_carga_prohibida));
}

static ssize_t charging_enabled_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	bool on;
	int rc = kstrtobool(buf, &on);

	if (rc)
		return rc;
	WRITE_ONCE(vx_carga_prohibida, !on);
	vx_mi_reaplicar();
	return count;
}
static DEVICE_ATTR_RW(charging_enabled);

static ssize_t charge_control_limit_show(struct device *dev,
					 struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(vx_nivel_pedido));
}

static ssize_t charge_control_limit_store(struct device *dev,
					  struct device_attribute *attr,
					  const char *buf, size_t count)
{
	unsigned int n;
	int rc = kstrtouint(buf, 0, &n);

	if (rc)
		return rc;
	if (n > VX_NIVEL_SIN_CARGA)
		return -EINVAL;
	WRITE_ONCE(vx_nivel_pedido, n);
	vx_mi_reaplicar();
	return count;
}
static DEVICE_ATTR_RW(charge_control_limit);

static ssize_t charge_control_limit_max_show(struct device *dev,
					     struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", VX_NIVEL_SIN_CARGA);
}
static DEVICE_ATTR_RO(charge_control_limit_max);

static struct attribute *vx_mi_bat_attrs[] = {
	&dev_attr_charging_enabled.attr,
	&dev_attr_charge_control_limit.attr,
	&dev_attr_charge_control_limit_max.attr,
	NULL
};
static const struct attribute_group vx_mi_bat_group = { .attrs = vx_mi_bat_attrs };

/* bms: en el 4.14 es el medidor; aquí se reenvía lo que sabe «battery» */
struct vx_mi_bms_attr {
	struct device_attribute a;
	enum power_supply_property p;
};

static ssize_t vx_mi_bms_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int v = vx_mi_leer("battery", container_of(attr, struct vx_mi_bms_attr, a)->p);

	if (v == -ENODEV || v == -EAGAIN)
		return v;
	return sysfs_emit(buf, "%d\n", v);
}

#define VX_BMS(_n, _p) \
	static struct vx_mi_bms_attr vx_bms_##_n = { \
		__ATTR(_n, 0444, vx_mi_bms_show, NULL), POWER_SUPPLY_PROP_##_p }
VX_BMS(capacity, CAPACITY);
VX_BMS(charge_counter, CHARGE_COUNTER);
VX_BMS(charge_full, CHARGE_FULL);
VX_BMS(charge_full_design, CHARGE_FULL_DESIGN);
VX_BMS(cycle_count, CYCLE_COUNT);
VX_BMS(current_now, CURRENT_NOW);
VX_BMS(voltage_now, VOLTAGE_NOW);
VX_BMS(voltage_ocv, VOLTAGE_OCV);
VX_BMS(temp, TEMP);

/* Salud: capacidad aprendida entre la de diseño */
static ssize_t soh_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int c = vx_mi_leer("battery", POWER_SUPPLY_PROP_CHARGE_FULL);
	int d = vx_mi_leer("battery", POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN);

	if (c <= 0 || d < 1000)
		return -EAGAIN;
	return sysfs_emit(buf, "%d\n", min(c / (d / 100), 100));
}
static DEVICE_ATTR_RO(soh);

/* Centésimas del porcentaje, para la animación de carga de MIUI */
static ssize_t soc_decimal_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int q = vx_mi_leer("battery", POWER_SUPPLY_PROP_CHARGE_COUNTER);
	int c = vx_mi_leer("battery", POWER_SUPPLY_PROP_CHARGE_FULL);

	if (q < 0 || c < 10000)
		return -EAGAIN;
	return sysfs_emit(buf, "%d\n", (q / (c / 10000)) % 100);
}
static DEVICE_ATTR_RO(soc_decimal);

static ssize_t soc_decimal_rate_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "10\n");	/* el del 4.14 sin tabla en el DT */
}
static DEVICE_ATTR_RO(soc_decimal_rate);

static struct attribute *vx_mi_bms_attrs[] = {
	&vx_bms_capacity.a.attr,
	&vx_bms_charge_counter.a.attr,
	&vx_bms_charge_full.a.attr,
	&vx_bms_charge_full_design.a.attr,
	&vx_bms_cycle_count.a.attr,
	&vx_bms_current_now.a.attr,
	&vx_bms_voltage_now.a.attr,
	&vx_bms_voltage_ocv.a.attr,
	&vx_bms_temp.a.attr,
	&dev_attr_soh.attr,
	&dev_attr_soc_decimal.attr,
	&dev_attr_soc_decimal_rate.attr,
	NULL
};
static const struct attribute_group vx_mi_bms_group = { .attrs = vx_mi_bms_attrs };

/*
 * Desde vx_term_work(): el medidor (usb y battery) puede arrancar después que
 * este driver. No se puede descargar (es parte del kernel), así que se quedan.
 */
static void vx_mi_nodos(struct smb_chip *chip)
{
	static unsigned int hechos;
	static const struct {
		const char *psy;
		const struct attribute_group *g;
	} n[] = {
		{ "usb", &vx_mi_usb_group },
		{ "battery", &vx_mi_bat_group },
		{ "bms", &vx_mi_bms_group },
	};
	int i;

	if (!vx_rom_miui || chip->gen != SMB5 || hechos == BIT(ARRAY_SIZE(n)) - 1)
		return;
	vx_mi_chip = chip;
	for (i = 0; i < ARRAY_SIZE(n); i++) {
		struct power_supply *psy;
		int rc;

		if (hechos & BIT(i))
			continue;
		psy = power_supply_get_by_name(n[i].psy);
		if (!psy)
			continue;
		rc = device_add_group(&psy->dev, n[i].g);
		if (rc)
			dev_warn(chip->dev, "sweet MIUI: sin nodos de %s: %d\n", n[i].psy, rc);
		hechos |= BIT(i);
		power_supply_put(psy);
	}
}

static void vx_ws_fuera(void *ws)
{
	wakeup_source_unregister(ws);
}

/*
 * sweet: con un cargador de pared el teléfono duerme y el control térmico,
 * que va con un temporizador parado en s2idle, dejaba de mirar la temperatura.
 * Se pone al día en cada despertar (healthd despierta cada minuto al cargar).
 */
static int smb_resume(struct device *dev)
{
	struct smb_chip *chip = dev_get_drvdata(dev);

	if (ktime_get_boottime_seconds() - chip->vx_term_s >=
	    VX_TERM_PERIODO_MS / 1000)
		mod_delayed_work(system_wq, &chip->vx_term_work, 0);

	return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(smb_pm_ops, NULL, smb_resume);

/*
 * sweet: como smb5_shutdown() del 4.14, devolver la entrada a como la espera el
 * cargador de arranque: sin HVDCP, con cualquier adaptador de 5 a 12 V.
 */
static void smb_shutdown(struct platform_device *pdev)
{
	struct smb_chip *chip = platform_get_drvdata(pdev);

	if (!chip || chip->gen != SMB5)
		return;

	disable_irq(chip->cable_irq);
	cancel_delayed_work_sync(&chip->status_change_work);
	cancel_delayed_work_sync(&chip->vx_term_work);

	regmap_update_bits(chip->regmap, chip->base + USBIN_OPTIONS_1_CFG,
			   VX_HVDCP_AUTH_ALG_EN_BIT | VX_HVDCP_EN_BIT, 0);
	/* 12 = USBIN_ADAPTER_ALLOW_5V_TO_12V, el valor que escribe smb5_shutdown()
	 * del 4.14 (0x07 era «5 V o 9-12 V»; revisión 20/12) */
	regmap_write(chip->regmap, chip->base + VX_USBIN_ADAPTER_ALLOW_CFG, 0x0c);
}

static int smb_probe(struct platform_device *pdev)
{
	struct power_supply_config supply_config = {};
	struct power_supply_desc *desc;
	struct smb_chip *chip;
	const struct smb_match_data *match_data;
	unsigned int charge_enable;
	int float_voltage_uv;
	int rc, irq;

	chip = devm_kzalloc(&pdev->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->dev = &pdev->dev;
	chip->name = pdev->name;

	chip->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!chip->regmap)
		return dev_err_probe(chip->dev, -ENODEV,
				     "failed to locate the regmap\n");

	rc = device_property_read_u32(chip->dev, "reg", &chip->base);
	if (rc < 0)
		return dev_err_probe(chip->dev, rc,
				     "Couldn't read base address\n");

	chip->usb_in_v_chan = devm_iio_channel_get(chip->dev, "usbin_v");
	if (IS_ERR(chip->usb_in_v_chan))
		return dev_err_probe(chip->dev, PTR_ERR(chip->usb_in_v_chan),
				     "Couldn't get usbin_v IIO channel\n");

	chip->usb_in_i_chan = devm_iio_channel_get(chip->dev, "usbin_i");
	if (IS_ERR(chip->usb_in_i_chan)) {
		return dev_err_probe(chip->dev, PTR_ERR(chip->usb_in_i_chan),
				     "Couldn't get usbin_i IIO channel\n");
	}

	match_data = (const struct smb_match_data *)device_get_match_data(chip->dev);

	chip->gen = match_data->gen;
	chip->current_step_size_ua = match_data->current_step_size_ua;
	chip->current_limit_max_ua = match_data->current_limit_max_ua;

	dev_info(chip->dev, "Generation %s\n", chip->gen == SMB2 ? "SMB2" : "SMB5");

	rc = regmap_read(chip->regmap, chip->base + CHARGING_ENABLE_CMD,
			 &charge_enable);
	if (rc < 0)
		return dev_err_probe(chip->dev, rc,
				     "Couldn't read charging state\n");

	chip->initial_charge_enable = charge_enable & CHARGING_ENABLE_CMD_BIT;
	rc = devm_add_action_or_reset(chip->dev, smb_restore_charge_enable, chip);
	if (rc)
		return dev_err_probe(chip->dev, rc,
				     "Couldn't register charging state rollback\n");

	rc = smb_init_hw(chip, match_data->init_seq, match_data->init_seq_len);
	if (rc < 0)
		return rc;

	supply_config.drv_data = chip;
	supply_config.fwnode = dev_fwnode(&pdev->dev);

	desc = devm_kzalloc(chip->dev, sizeof(smb_psy_desc), GFP_KERNEL);
	if (!desc)
		return -ENOMEM;
	memcpy(desc, &smb_psy_desc, sizeof(smb_psy_desc));
	desc->name =
		devm_kasprintf(chip->dev, GFP_KERNEL, "%s-charger",
			       match_data->name);
	if (!desc->name)
		return -ENOMEM;

	chip->chg_psy =
		devm_power_supply_register(chip->dev, desc, &supply_config);
	if (IS_ERR(chip->chg_psy))
		return dev_err_probe(chip->dev, PTR_ERR(chip->chg_psy),
				     "failed to register power supply\n");

	vx_chip = chip;
	rc = power_supply_get_battery_info(chip->chg_psy, &chip->batt_info);
	if (rc)
		return dev_err_probe(chip->dev, rc,
				     "Failed to get battery info\n");
	if (chip->batt_info->constant_charge_current_max_ua == -EINVAL)
		chip->batt_info->constant_charge_current_max_ua = DCP_CURRENT_UA;

	rc = devm_delayed_work_autocancel(chip->dev, &chip->status_change_work,
					  smb_status_change_work);
	if (rc)
		return dev_err_probe(chip->dev, rc,
				     "Failed to init status change work\n");

	if (power_supply_battery_info_has_prop(chip->batt_info,
					       POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX)) {
		float_voltage_uv =
			chip->batt_info->constant_charge_voltage_max_uv;
	} else if (power_supply_battery_info_has_prop(chip->batt_info,
					      POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN)) {
		float_voltage_uv = chip->batt_info->voltage_max_design_uv;
	} else {
		dev_warn(chip->dev, "No battery float voltage; preserving hardware setting\n");
		/* el control térmico la sigue usando como tope */
		rc = regmap_read(chip->regmap, chip->base + FLOAT_VOLTAGE_CFG,
				 &chip->vx_fv_raw);
		if (rc < 0)
			return dev_err_probe(chip->dev, rc, "Couldn't read vbat max\n");
		chip->vx_fv_raw &= FLOAT_VOLTAGE_SETTING_MASK;
		goto skip_float_voltage;
	}

	if (float_voltage_uv < (chip->gen == SMB5 ? SMB5_FLOAT_VOLTAGE_MIN_UV :
						    SMB2_FLOAT_VOLTAGE_MIN_UV) ||
	    float_voltage_uv > (chip->gen == SMB5 ? SMB5_FLOAT_VOLTAGE_MAX_UV :
						    SMB2_FLOAT_VOLTAGE_MAX_UV))
		return dev_err_probe(chip->dev, -EINVAL,
				     "float voltage %d uV out of range\n",
				     float_voltage_uv);

	chip->vx_fv_raw = vx_fv_raw(chip, float_voltage_uv);
	rc = regmap_update_bits(chip->regmap, chip->base + FLOAT_VOLTAGE_CFG,
				FLOAT_VOLTAGE_SETTING_MASK, chip->vx_fv_raw);
	if (rc < 0)
		return dev_err_probe(chip->dev, rc, "Couldn't set vbat max\n");

skip_float_voltage:
	/* Puntero nulo si falta memoria: __pm_wakeup_event() lo admite */
	chip->vx_ws = wakeup_source_register(NULL, "vx_cable");
	rc = devm_add_action_or_reset(chip->dev, vx_ws_fuera, chip->vx_ws);
	if (rc)
		return rc;
	chip->vx_ws_carga = wakeup_source_register(NULL, "vx_carga");
	rc = devm_add_action_or_reset(chip->dev, vx_ws_fuera, chip->vx_ws_carga);
	if (rc)
		return rc;

	rc = smb_init_irq(chip, &irq, "bat-ov", smb_handle_batt_overvoltage);
	if (rc < 0)
		return rc;

	rc = smb_init_irq(chip, &chip->cable_irq, "usb-plugin",
			   smb_handle_usb_plugin);
	if (rc < 0)
		return rc;

	rc = smb_init_irq(chip, &irq, "usbin-icl-change",
			   smb_handle_usb_icl_change);
	if (rc < 0)
		return rc;
	rc = smb_init_irq(chip, &irq, "wdog-bark", smb_handle_wdog_bark);
	if (rc < 0)
		return rc;

	devm_device_init_wakeup(chip->dev);

	rc = devm_pm_set_wake_irq(chip->dev, chip->cable_irq);
	if (rc < 0)
		return dev_err_probe(chip->dev, rc, "Couldn't set wake irq\n");

	platform_set_drvdata(pdev, chip);

	/*
	 * This overrides all of the other current limits and is expected
	 * to be used for setting limits based on temperature. We set some
	 * relatively safe default value while still allowing a comfortably
	 * fast charging rate. Once temperature monitoring is hooked up we
	 * would expect this to be changed dynamically based on temperature
	 * reporting.
	 */
	rc = regmap_write(chip->regmap, chip->base + FAST_CHARGE_CURRENT_CFG,
			  1000000 / chip->current_step_size_ua);
	if (rc < 0)
		return dev_err_probe(chip->dev, rc,
				     "Couldn't write fast charge current cfg");

	/* sweet: el control térmico decide la FCC desde aquí (1 A de partida) */
	chip->vx_fcc_max_ua = chip->batt_info->constant_charge_current_max_ua;
	chip->vx_zona = -1;
	rc = devm_add_action_or_reset(chip->dev, vx_term_put, chip);
	if (rc)
		return rc;
	rc = devm_delayed_work_autocancel(chip->dev, &chip->vx_term_work,
					  vx_term_work);
	if (rc)
		return rc;

	rc = regmap_write_bits(chip->regmap, chip->base + AICL_RERUN_TIME_CFG,
			       AICL_RERUN_TIME_MASK, AIC_RERUN_TIME_3_SECS);
	if (rc < 0)
		return dev_err_probe(chip->dev, rc,
				     "Couldn't write fast AICL rerun time");

	/* A partir de aquí el probe ya no puede fallar */
	devm_remove_action(chip->dev, smb_restore_charge_enable, chip);

	vx_bms_registrar(chip);

	/* Initialise charger state */
	chip->vx_t_arranque = jiffies ?: 1;
	schedule_delayed_work(&chip->status_change_work, 0);
	schedule_delayed_work(&chip->vx_term_work, 0);

	if (chip->gen == SMB5) {
		struct thermal_cooling_device *cdev;

		cdev = devm_thermal_of_cooling_device_register(chip->dev,
				chip->dev->of_node, "battery", chip, &vx_enfriar_ops);
		if (IS_ERR(cdev))
			dev_warn(chip->dev, "sweet: sin nivel térmico de carga: %ld\n",
				 PTR_ERR(cdev));
	}

	return 0;
}

static const struct of_device_id smb_match_id_table[] = {
	{ .compatible = "qcom,pmi8998-charger", .data = &pmi8998_match_data },
	{ .compatible = "qcom,pm660-charger", .data = &pm660_match_data },
	{ .compatible = "qcom,pm7250b-charger", .data = &pm7250b_match_data },
	{ .compatible = "qcom,pm8150b-charger", .data = &pm8150b_match_data },
	{ /* sentinal */ }
};
MODULE_DEVICE_TABLE(of, smb_match_id_table);

static struct platform_driver qcom_spmi_smb = {
	.probe = smb_probe,
	.driver = {
		.name = "qcom-smbx-charger",
		.of_match_table = smb_match_id_table,
		.pm = pm_sleep_ptr(&smb_pm_ops),
		},
	.shutdown = smb_shutdown,
};

module_platform_driver(qcom_spmi_smb);

MODULE_AUTHOR("Casey Connolly <casey.connolly@linaro.org>");
MODULE_DESCRIPTION("Qualcomm SMB2 Charger Driver");
MODULE_LICENSE("GPL");
