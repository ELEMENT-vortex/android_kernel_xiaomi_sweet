// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: táctil FocalTech FT3658U, el segundo del sweet (focaltech,fts_K6).
 *
 * Reescrito a partir de los registros del driver 4.14 (k6_focaltech_3658u) y
 * con la misma estructura que goodix_gtx8.c. Comparte bus, alimentación y GPIO
 * con el Goodix: este driver solo sigue si el Goodix no se ha quedado con el
 * GPIO de reinicio, y entonces comprueba la identificación del chip.
 *
 * No actualiza el firmware: usa el que el chip trae grabado.
 * Sin probar en un teléfono: hace falta uno con este chip.
 */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/input/vx_xiaomi_touch.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/pinctrl/consumer.h>
#include <linux/of.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#include <linux/workqueue.h>

#define FT_MAX_TOUCH		10
#define FT_TOUCH_LEN		6
/* Desde el registro 0x01: cabecera de 2 bytes y 10 dedos de 6 */
#define FT_REG_TOUCH		0x01
#define FT_DATA_LEN		(2 + FT_MAX_TOUCH * FT_TOUCH_LEN)
#define FT_EXTRA_OFF		2	/* tipo 8: dos bytes más de cabecera */

#define FT_REG_CHARGER		0x8b
#define FT_REG_ORIENTATION	0x8c
#define FT_REG_EDGE_FILTER	0x9c
#define FT_REG_CHIP_ID_L	0x9f
#define FT_REG_CHIP_ID_H	0xa3
#define FT_REG_POWER_MODE	0xa5
#define FT_POWER_MODE_SLEEP	0x03
#define FT_REG_FW_VER		0xa6
#define FT_REG_GAME		0xc1
#define FT_REG_GESTURE_EN	0xd0
#define FT_REG_GESTURE_MASK	0xd1
#define FT_GESTURE_DOUBLE_TAP	0x10
#define FT_REG_GESTURE_OUT	0xd3
#define FT_GESTURE_ID_DOUBLE	0x24

#define FT_CHIP_ID_H		0x56
#define FT_CHIP_ID_L		0x52

enum ft_state {
	FT_ACTIVE,
	FT_OFF,
	FT_GESTURE,
};

struct ft_ts {
	struct device *dev;
	struct regmap *regmap;
	struct regulator *avdd, *vddio;
	struct gpio_desc *reset_gpio;
	struct touchscreen_properties props;
	struct input_dev *input;
	struct vx_touchfeature *tf;
	int irq;
	u8 fw_ver;

	struct mutex lock;	/* estado, alimentación y órdenes */
	enum ft_state state;
	bool powered;
	bool screen_off;
	bool pm_slept;
	bool pm_gesture;
	bool double_tap;
	bool game, game_set;
	u8 game_param[2];
	struct completion pm_ready;
	struct workqueue_struct *wq;
	struct work_struct state_work;
	struct work_struct charger_work;
	struct notifier_block panel_nb;
	struct notifier_block psy_nb;
};

static const struct regmap_config ft_regmap_conf = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static void ft_power_off(struct ft_ts *ts)
{
	if (!ts->powered)
		return;

	ts->powered = false;
	gpiod_set_value_cansleep(ts->reset_gpio, 1);
	usleep_range(1000, 1500);
	regulator_disable(ts->avdd);
	regulator_disable(ts->vddio);
	pinctrl_pm_select_sleep_state(ts->dev);
}

static void ft_power_off_act(void *data)
{
	ft_power_off(data);
}

static int ft_check_id(struct ft_ts *ts)
{
	unsigned int h = 0, l = 0;
	int i, error = 0;

	for (i = 0; i < 5; i++) {
		if (i)
			msleep(100);
		error = regmap_read(ts->regmap, FT_REG_CHIP_ID_H, &h);
		if (!error)
			error = regmap_read(ts->regmap, FT_REG_CHIP_ID_L, &l);
		if (!error && h == FT_CHIP_ID_H && l == FT_CHIP_ID_L)
			return 0;
	}

	dev_info(ts->dev, "no es un FT3658U: %02x%02x (%d)\n", h, l, error);
	return error ?: -ENODEV;
}

static int ft_reset(struct ft_ts *ts)
{
	gpiod_set_value_cansleep(ts->reset_gpio, 1);
	usleep_range(1000, 1500);
	gpiod_set_value_cansleep(ts->reset_gpio, 0);
	msleep(200);

	return ft_check_id(ts);
}

static int ft_power_on(struct ft_ts *ts)
{
	int error;

	pinctrl_pm_select_default_state(ts->dev);
	gpiod_set_value_cansleep(ts->reset_gpio, 1);
	error = regulator_enable(ts->vddio);
	if (error)
		return error;
	usleep_range(2000, 2500);
	error = regulator_enable(ts->avdd);
	if (error) {
		regulator_disable(ts->vddio);
		return error;
	}
	ts->powered = true;
	usleep_range(1000, 1500);

	error = ft_reset(ts);
	if (error)
		ft_power_off(ts);

	return error;
}

static void ft_report(struct ft_ts *ts)
{
	u8 buf[FT_DATA_LEN + FT_EXTRA_OFF];
	int i, n, off = 2;

	if (regmap_raw_read(ts->regmap, FT_REG_TOUCH, buf, sizeof(buf)))
		return;

	/* Todo a 0xff: el firmware se ha reiniciado solo */
	if (buf[1] == 0xff && buf[2] == 0xff && buf[3] == 0xff) {
		input_mt_sync_frame(ts->input);
		input_sync(ts->input);
		return;
	}

	n = buf[1] & 0x0f;
	switch (buf[1] >> 4) {
	case 0x0:
		n = FT_MAX_TOUCH;	/* los huecos llevan 0xff */
		break;
	case 0x2:
		break;
	case 0x8:
		off += FT_EXTRA_OFF;
		break;
	default:
		return;
	}

	for (i = 0; i < min(n, FT_MAX_TOUCH); i++) {
		const u8 *p = &buf[off + i * FT_TOUCH_LEN];
		unsigned int id = p[2] >> 4;

		if (id >= FT_MAX_TOUCH)
			break;
		/* 0 toca, 1 levanta, 2 sigue; al que no sale se le suelta abajo */
		if (p[0] >> 6 != 0 && p[0] >> 6 != 2)
			continue;
		input_mt_slot(ts->input, id);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
		touchscreen_report_pos(ts->input, &ts->props,
				       (p[0] & 0x0f) << 8 | p[1],
				       (p[2] & 0x0f) << 8 | p[3], true);
		input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, p[5] ?: 9);
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static void ft_gesture_irq(struct ft_ts *ts)
{
	unsigned int en, id;

	pm_wakeup_event(ts->dev, 1000);

	/* El bus I2C no responde hasta que el sistema termina de despertar */
	if (READ_ONCE(ts->pm_gesture) &&
	    !wait_for_completion_timeout(&ts->pm_ready, msecs_to_jiffies(500)))
		return;

	if (regmap_read(ts->regmap, FT_REG_GESTURE_EN, &en) || en != 1 ||
	    regmap_read(ts->regmap, FT_REG_GESTURE_OUT, &id) ||
	    id != FT_GESTURE_ID_DOUBLE)
		return;

	input_report_key(ts->input, KEY_WAKEUP, 1);
	input_sync(ts->input);
	input_report_key(ts->input, KEY_WAKEUP, 0);
	input_sync(ts->input);
}

static irqreturn_t ft_irq(int irq, void *data)
{
	struct ft_ts *ts = data;

	if (READ_ONCE(ts->state) == FT_GESTURE)
		ft_gesture_irq(ts);
	else
		ft_report(ts);

	return IRQ_HANDLED;
}

/* Las funciones siguientes se llaman con ts->lock cogido */
static int ft_game_sync(struct ft_ts *ts)
{
	/* Niveles 0-4 de la interfaz en las unidades del chip (dtbo de fábrica) */
	static const u8 nivel[] = { 1, 5, 10, 15, 20 };
	const u8 *p = ts->game_param;
	u8 cmd[6] = {
		ts->game, 3,
		nivel[min(p[0] >> 3 & 7, 4)], nivel[min(p[0] & 7, 4)],
		nivel[min(p[1] >> 3 & 7, 4)], nivel[min(p[1] & 7, 4)],
	};
	int error = regmap_raw_write(ts->regmap, FT_REG_GAME, cmd, sizeof(cmd));

	if (!error)
		error = regmap_write(ts->regmap, FT_REG_EDGE_FILTER, p[1] >> 6);
	if (!error)
		error = regmap_write(ts->regmap, FT_REG_ORIENTATION, p[0] >> 6);
	return error;
}

static int ft_gesture_set(struct ft_ts *ts, bool on)
{
	unsigned int v;
	int i, j;

	for (i = 0; i < 5; i++) {
		if (on) {
			regmap_write(ts->regmap, FT_REG_GESTURE_MASK, FT_GESTURE_DOUBLE_TAP);
			for (j = 0xd2; j <= 0xd8; j++)
				if (j < 0xd3 || j > 0xd4)
					regmap_write(ts->regmap, j, 0xff);
		}
		regmap_write(ts->regmap, FT_REG_GESTURE_EN, on);
		usleep_range(1000, 1500);
		if (!regmap_read(ts->regmap, FT_REG_GESTURE_EN, &v) && v == on)
			return 0;
	}
	return -EIO;
}

static void ft_wake(struct ft_ts *ts)
{
	int error = 0;

	if (ts->state == FT_ACTIVE)
		return;

	if (ts->state == FT_GESTURE) {
		disable_irq(ts->irq);
		error = ft_reset(ts);
		if (!error)
			ft_gesture_set(ts, false);
		else
			ft_power_off(ts);
		WRITE_ONCE(ts->state, FT_OFF);
	}
	if (!ts->powered)
		error = ft_power_on(ts);
	if (error) {
		dev_err(ts->dev, "no despierta: %d\n", error);
		return;
	}

	WRITE_ONCE(ts->state, FT_ACTIVE);
	if (ts->game_set)
		ft_game_sync(ts);
	enable_irq(ts->irq);
	queue_work(ts->wq, &ts->charger_work);
}

static void ft_sleep(struct ft_ts *ts, bool gesture)
{
	if (ts->state != FT_ACTIVE)
		return;

	disable_irq(ts->irq);
	/* Suelta los dedos que hubiera */
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);

	if (gesture && !ft_gesture_set(ts, true)) {
		WRITE_ONCE(ts->state, FT_GESTURE);
		enable_irq(ts->irq);
		return;
	}

	regmap_write(ts->regmap, FT_REG_POWER_MODE, FT_POWER_MODE_SLEEP);
	ft_power_off(ts);
	WRITE_ONCE(ts->state, FT_OFF);
}

static void ft_state_work(struct work_struct *work)
{
	struct ft_ts *ts = container_of(work, struct ft_ts, state_work);

	mutex_lock(&ts->lock);
	if (ts->pm_slept)
		;	/* aún en suspensión: lo hará ft_resume() */
	else if (!READ_ONCE(ts->screen_off))
		ft_wake(ts);
	else
		ft_sleep(ts, ts->double_tap);
	mutex_unlock(&ts->lock);
}

static void ft_charger_work(struct work_struct *work)
{
	struct ft_ts *ts = container_of(work, struct ft_ts, charger_work);
	struct power_supply *psy = power_supply_get_by_name("battery");
	union power_supply_propval val;
	bool charging = false;

	if (psy) {
		if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_STATUS, &val))
			charging = val.intval == POWER_SUPPLY_STATUS_CHARGING ||
				   val.intval == POWER_SUPPLY_STATUS_FULL;
		power_supply_put(psy);
	}

	/*
	 * Always write it, even if the battery does not answer yet: some
	 * replacement panels do not start scanning after a reset until this
	 * register is written. The value does not matter to them.
	 */
	mutex_lock(&ts->lock);
	if (ts->state == FT_ACTIVE)
		regmap_write(ts->regmap, FT_REG_CHARGER, charging);
	mutex_unlock(&ts->lock);
}

static int ft_psy_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct ft_ts *ts = container_of(nb, struct ft_ts, psy_nb);
	struct power_supply *psy = data;

	if (event == PSY_EVENT_PROP_CHANGED && !strcmp(psy->desc->name, "battery"))
		queue_work(ts->wq, &ts->charger_work);

	return NOTIFY_OK;
}

static int ft_panel_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct ft_ts *ts = container_of(nb, struct ft_ts, panel_nb);
	struct panel_event_notification *n = data;
	bool off;

	switch (event) {
	case DRM_PANEL_EVENT_UNBLANK:
		off = false;
		break;
	case DRM_PANEL_EVENT_BLANK:
	case DRM_PANEL_EVENT_BLANK_LP:
		if (n->notif_data.early_trigger)
			return NOTIFY_OK;
		off = true;
		break;
	default:
		return NOTIFY_OK;
	}

	if (READ_ONCE(ts->screen_off) != off) {
		WRITE_ONCE(ts->screen_off, off);
		queue_work(ts->wq, &ts->state_work);
	}

	return NOTIFY_OK;
}

static int ft_set_game(void *priv, bool on, const u8 param[2])
{
	struct ft_ts *ts = priv;
	int error = 0;

	mutex_lock(&ts->lock);
	ts->game = on;
	ts->game_set = true;
	memcpy(ts->game_param, param, sizeof(ts->game_param));
	if (ts->state == FT_ACTIVE)
		error = ft_game_sync(ts);
	mutex_unlock(&ts->lock);

	return error;
}

static void ft_set_double_tap(void *priv, bool on)
{
	struct ft_ts *ts = priv;

	mutex_lock(&ts->lock);
	ts->double_tap = on;
	mutex_unlock(&ts->lock);
}

static bool ft_get_double_tap(void *priv)
{
	return READ_ONCE(((struct ft_ts *)priv)->double_tap);
}

static int ft_fw_version(void *priv, char *buf, size_t size)
{
	return scnprintf(buf, size, "%02x\n", ((struct ft_ts *)priv)->fw_ver);
}

static const struct vx_touchfeature_ops ft_tf_ops = {
	.set_game	= ft_set_game,
	.set_double_tap	= ft_set_double_tap,
	.get_double_tap	= ft_get_double_tap,
	.fw_version	= ft_fw_version,
};

/* focaltech,touch-expert-array de la dtbo, en niveles 0-4 */
static const struct vx_touchfeature_info ft_tf_info = {
	.touch_vendor = '3',
	.expert = { { 2, 2, 2, 2 }, { 4, 4, 3, 2 }, { 4, 4, 4, 2 } },
};

static int ft_input_init(struct ft_ts *ts)
{
	struct input_dev *input = devm_input_allocate_device(ts->dev);
	int error;

	if (!input)
		return -ENOMEM;

	ts->input = input;
	input->name = "FocalTech FT3658U Capacitive TouchScreen";
	input->phys = "input/ts";
	input->id.bustype = BUS_I2C;
	input_set_abs_params(input, ABS_MT_POSITION_X, 0, 1079, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, 2399, 0, 0);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_capability(input, EV_KEY, KEY_WAKEUP);
	touchscreen_parse_properties(input, true, &ts->props);

	error = input_mt_init_slots(input, FT_MAX_TOUCH,
				    INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	return error ?: input_register_device(input);
}

static void ft_vx_exit(void *data)
{
	struct ft_ts *ts = data;

	vx_panel_event_unregister(&ts->panel_nb);
	power_supply_unreg_notifier(&ts->psy_nb);
	vx_touchfeature_unregister(ts->tf);
	destroy_workqueue(ts->wq);
	device_init_wakeup(ts->dev, false);
}

static bool ft_hay_nodo_goodix(void)
{
	struct device_node *np;
	bool hay;

	if (!IS_ENABLED(CONFIG_TOUCHSCREEN_GOODIX_GTX8))
		return false;
	np = of_find_compatible_node(NULL, NULL, "goodix,gt9896");
	hay = np && of_device_is_available(np);
	of_node_put(np);

	return hay;
}

static int ft_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gpio_desc *irq_gpio;
	struct ft_ts *ts;
	unsigned int v = 0;
	int error;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->dev = dev;
	mutex_init(&ts->lock);
	init_completion(&ts->pm_ready);
	INIT_WORK(&ts->state_work, ft_state_work);
	INIT_WORK(&ts->charger_work, ft_charger_work);

	/*
	 * Lo primero: los dos chips comparten los GPIO. Sin saber si está el
	 * Goodix no se toca nada, y si está, no hay más que ver.
	 */
	if (ft_hay_nodo_goodix()) {
		switch (READ_ONCE(vx_tactil_goodix)) {
		case VX_GOODIX_SIN_PROBAR:
			return -EPROBE_DEFER;
		case VX_GOODIX_PRESENTE:
			return -ENODEV;
		case VX_GOODIX_AUSENTE:
			break;
		}
	}

	ts->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (PTR_ERR(ts->reset_gpio) == -EBUSY)
		return -ENODEV;
	if (IS_ERR(ts->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ts->reset_gpio), "sin GPIO de reinicio\n");

	ts->avdd = devm_regulator_get(dev, "avdd");
	if (IS_ERR(ts->avdd))
		return dev_err_probe(dev, PTR_ERR(ts->avdd), "sin AVDD\n");
	ts->vddio = devm_regulator_get(dev, "vddio");
	if (IS_ERR(ts->vddio))
		return dev_err_probe(dev, PTR_ERR(ts->vddio), "sin VDDIO\n");

	ts->regmap = devm_regmap_init_i2c(client, &ft_regmap_conf);
	if (IS_ERR(ts->regmap))
		return PTR_ERR(ts->regmap);

	error = ft_power_on(ts);
	if (error)
		return error;
	error = devm_add_action_or_reset(dev, ft_power_off_act, ts);
	if (error)
		return error;
	regmap_read(ts->regmap, FT_REG_FW_VER, &v);
	ts->fw_ver = v;

	/* La interrupción va como GPIO para no pelearse con la del Goodix */
	irq_gpio = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(irq_gpio))
		return dev_err_probe(dev, PTR_ERR(irq_gpio), "sin GPIO de interrupción\n");
	ts->irq = gpiod_to_irq(irq_gpio);
	if (ts->irq < 0)
		return ts->irq;

	error = ft_input_init(ts);
	if (error)
		return error;

	ts->wq = alloc_ordered_workqueue("vx-ft3658u", WQ_HIGHPRI);
	if (!ts->wq)
		return -ENOMEM;
	device_init_wakeup(dev, true);
	i2c_set_clientdata(client, ts);

	ts->tf = vx_touchfeature_register(dev, &ft_tf_ops, &ft_tf_info, ts);
	if (IS_ERR(ts->tf))
		dev_warn(dev, "sin la interfaz de Xiaomi: %pe\n", ts->tf);
	ts->psy_nb.notifier_call = ft_psy_event;
	power_supply_reg_notifier(&ts->psy_nb);
	ts->panel_nb.notifier_call = ft_panel_event;
	vx_panel_event_register(&ts->panel_nb);
	error = devm_add_action_or_reset(dev, ft_vx_exit, ts);
	if (error)
		return error;

	/* Con el cerrojo: un apagado de pantalla ahora mismo cortaría la interrupción */
	mutex_lock(&ts->lock);
	error = devm_request_threaded_irq(dev, ts->irq, NULL, ft_irq,
					  IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					  "vx-ft3658u", ts);
	mutex_unlock(&ts->lock);
	if (error)
		return dev_err_probe(dev, error, "sin interrupción\n");

	queue_work(ts->wq, &ts->charger_work);
	dev_info(dev, "FT3658U listo, firmware %02x\n", ts->fw_ver);

	return 0;
}

static int ft_suspend(struct device *dev)
{
	struct ft_ts *ts = dev_get_drvdata(dev);

	flush_workqueue(ts->wq);

	mutex_lock(&ts->lock);
	if (ts->state == FT_ACTIVE) {
		ft_sleep(ts, false);
		ts->pm_slept = true;
	} else if (ts->state == FT_GESTURE) {
		reinit_completion(&ts->pm_ready);
		WRITE_ONCE(ts->pm_gesture, true);
		enable_irq_wake(ts->irq);
	}
	mutex_unlock(&ts->lock);

	return 0;
}

static int ft_resume(struct device *dev)
{
	struct ft_ts *ts = dev_get_drvdata(dev);

	mutex_lock(&ts->lock);
	if (ts->pm_gesture) {
		disable_irq_wake(ts->irq);
		WRITE_ONCE(ts->pm_gesture, false);
		complete_all(&ts->pm_ready);
	}
	if (ts->pm_slept) {
		ts->pm_slept = false;
		queue_work(ts->wq, &ts->state_work);
	}
	mutex_unlock(&ts->lock);

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(ft_pm_ops, ft_suspend, ft_resume);

static const struct of_device_id ft_of_match[] = {
	{ .compatible = "focaltech,fts_K6" },
	{ }
};
MODULE_DEVICE_TABLE(of, ft_of_match);

static struct i2c_driver ft_driver = {
	.probe = ft_probe,
	.driver = {
		.name = "vx-ft3658u",
		.of_match_table = ft_of_match,
		.pm = pm_sleep_ptr(&ft_pm_ops),
	},
};
module_i2c_driver(ft_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("sweet: táctil FocalTech FT3658U del sweet");
