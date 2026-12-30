// SPDX-License-Identifier: GPL-2.0-only
/*
 * Driver for Goodix GTX8 Touchscreens
 *
 * Copyright (c) 2019 - 2020 Goodix, Inc.
 * Copyright (C) 2023 Linaro Ltd.
 * Copyright (c) 2025 Jens Reidel <adrian@mainlining.org>
 *
 * Based on gtx8_driver_linux vendor driver and goodix_berlin kernel driver.
 *
 * The driver currently relies on the pre-flashed firmware and only supports
 * Normandy / Yellowstone ICs.
 * Pen support is also missing.
 */
#include <linux/completion.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/input/vx_xiaomi_touch.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#include "goodix_gtx8.h"

/*
 * sweet: interruptores para volver a lo anterior sin recompilar
 * (/sys/module/goodix_gtx8/parameters).
 */
static bool vx_pantalla = true;
module_param(vx_pantalla, bool, 0644);
MODULE_PARM_DESC(vx_pantalla, "Dormir y despertar el táctil con la pantalla");

static bool vx_rapido = true;
module_param(vx_rapido, bool, 0644);
MODULE_PARM_DESC(vx_rapido, "Encender sin la espera de 300 ms (si falla, se repite con ella)");

static bool vx_esd = true;
module_param(vx_esd, bool, 0644);
MODULE_PARM_DESC(vx_esd, "Vigilar cada 2 s que el chip no se haya colgado");

static bool vx_cargador = true;
module_param(vx_cargador, bool, 0644);
MODULE_PARM_DESC(vx_cargador, "Avisar al chip de que hay cargador (filtra su ruido)");

static const struct regmap_config goodix_gtx8_regmap_conf = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_raw_read = I2C_MAX_TRANSFER_SIZE,
	.max_raw_write = I2C_MAX_TRANSFER_SIZE,
};

/* vendor & product left unassigned here, should probably be updated from fw info */
static const struct input_id goodix_gtx8_input_id = {
	.bustype = BUS_I2C,
};

static bool goodix_gtx8_checksum_valid_normandy(const u8 *data, int size)
{
	u8 cal_checksum = 0;
	int i;

	if (size < GOODIX_GTX8_CHECKSUM_SIZE)
		return false;

	for (i = 0; i < size; i++)
		cal_checksum += data[i];

	return cal_checksum == 0;
}

static bool goodix_gtx8_checksum_valid_yellowstone(const u8 *data, int size)
{
	u16 cal_checksum = 0;
	u16 r_checksum;
	int i;

	if (size < GOODIX_GTX8_CHECKSUM_SIZE)
		return false;

	for (i = 0; i < size - GOODIX_GTX8_CHECKSUM_SIZE; i++)
		cal_checksum += data[i];

	r_checksum = get_unaligned_be16(&data[i]);

	return cal_checksum == r_checksum;
}

static int goodix_gtx8_get_remaining_contacts(struct goodix_gtx8_core *cd,
					      int n)
{
	size_t offset = cd->ic_data->header_size + GOODIX_GTX8_TOUCH_SIZE +
			GOODIX_GTX8_CHECKSUM_SIZE;
	u32 addr = cd->ic_data->touch_data_addr + offset;
	int error;

	error = regmap_raw_read(cd->regmap, addr, &cd->event_buffer[offset],
				(n - 1) * GOODIX_GTX8_TOUCH_SIZE);
	if (error) {
		dev_err_ratelimited(cd->dev, "failed to get touch data, %d\n",
				    error);
		return error;
	}

	return 0;
}

static void goodix_gtx8_report_state(struct goodix_gtx8_core *cd, u8 touch_num,
				     union goodix_gtx8_touch *touch_data)
{
	union goodix_gtx8_touch *t;
	int i;
	u8 finger_id;

	for (i = 0; i < touch_num; i++) {
		t = &touch_data[i];

		if (cd->ic_data->ic_type == IC_TYPE_NORMANDY) {
			input_mt_slot(cd->input_dev, t->normandy.finger_id);
			input_mt_report_slot_state(cd->input_dev,
						   MT_TOOL_FINGER, true);

			touchscreen_report_pos(cd->input_dev, &cd->props,
					       __le16_to_cpu(t->normandy.x),
					       __le16_to_cpu(t->normandy.y),
					       true);
			input_report_abs(cd->input_dev, ABS_MT_TOUCH_MAJOR,
					 t->normandy.w);
		} else {
			finger_id = FIELD_GET(
				GOODIX_GTX8_FINGER_ID_MASK_YELLOWSTONE,
				t->yellowstone.finger_id);
			input_mt_slot(cd->input_dev, finger_id);
			input_mt_report_slot_state(cd->input_dev,
						   MT_TOOL_FINGER, true);

			touchscreen_report_pos(cd->input_dev, &cd->props,
					       __be16_to_cpu(t->yellowstone.x),
					       __be16_to_cpu(t->yellowstone.y),
					       true);
			input_report_abs(cd->input_dev, ABS_MT_TOUCH_MAJOR,
					 t->yellowstone.w);
		}
	}

	input_mt_sync_frame(cd->input_dev);
	input_sync(cd->input_dev);
}

static void goodix_gtx8_touch_handler(struct goodix_gtx8_core *cd, u8 touch_num,
				      union goodix_gtx8_touch *touch_data)
{
	int error;

	touch_num = FIELD_GET(GOODIX_GTX8_TOUCH_COUNT_MASK, touch_num);

	if (touch_num > GOODIX_GTX8_MAX_TOUCH) {
		dev_warn(cd->dev, "invalid touch num %d\n", touch_num);
		return;
	}

	if (touch_num > 1) {
		/* read additional contact data if more than 1 touch event */
		error = goodix_gtx8_get_remaining_contacts(cd, touch_num);
		if (error)
			return;
	}

	if (touch_num) {
		/*
		 * Normandy checksum is for the entire read buffer,
		 * Yellowstone is only for the touch data (since header
		 * has a separate checksum)
		 */
		if (cd->ic_data->ic_type == IC_TYPE_NORMANDY) {
			int len = GOODIX_GTX8_HEADER_SIZE_NORMANDY +
				  touch_num * GOODIX_GTX8_TOUCH_SIZE +
				  GOODIX_GTX8_CHECKSUM_SIZE;
			if (!goodix_gtx8_checksum_valid_normandy(
				    cd->event_buffer, len)) {
				dev_err(cd->dev,
					"touch data checksum error: %*ph\n",
					len, cd->event_buffer);
				return;
			}
		} else {
			int len = touch_num * GOODIX_GTX8_TOUCH_SIZE +
				  GOODIX_GTX8_CHECKSUM_SIZE;
			if (!goodix_gtx8_checksum_valid_yellowstone(
				    (u8 *)touch_data, len)) {
				dev_err(cd->dev,
					"touch data checksum error: %*ph\n",
					len, (u8 *)touch_data);
				return;
			}
		}
	}

	goodix_gtx8_report_state(cd, touch_num, touch_data);
}

static int goodix_gtx8_send_cmd2(struct goodix_gtx8_core *cd, u8 cmd, u8 arg,
				 u8 arg2)
{
	u16 sum = cmd + arg + arg2;
	u8 buf[5] = { cmd, arg, arg2, sum >> 8, sum };

	if (!cd->ic_data->cmd_addr)
		return -EOPNOTSUPP;

	return regmap_raw_write(cd->regmap, cd->ic_data->cmd_addr, buf,
				sizeof(buf));
}

static int goodix_gtx8_send_cmd(struct goodix_gtx8_core *cd, u8 cmd, u8 arg)
{
	return goodix_gtx8_send_cmd2(cd, cmd, arg, 0);
}

/*
 * Pantalla apagada con el doble toque armado. No coge cd->lock: quien cambia
 * de estado corta antes la interrupción y espera a que esto termine.
 */
static void goodix_gtx8_gesture_irq(struct goodix_gtx8_core *cd)
{
	u8 head[GOODIX_GTX8_HEADER_SIZE_YELLOWSTONE];
	int error;

	pm_wakeup_event(cd->dev, 1000);

	/* El bus I2C no responde hasta que el sistema termina de despertar */
	if (READ_ONCE(cd->pm_gesture) &&
	    !wait_for_completion_timeout(&cd->pm_ready, msecs_to_jiffies(500)))
		return;

	error = regmap_raw_read(cd->regmap, cd->ic_data->touch_data_addr, head,
				sizeof(head));
	if (error || !(head[0] & GOODIX_GTX8_GESTURE_EVENT) ||
	    !goodix_gtx8_checksum_valid_yellowstone(head, sizeof(head))) {
		if (++cd->gesture_fails >= 20) {
			dev_err(cd->dev, "gesto: %d lecturas malas, se apaga\n",
				cd->gesture_fails);
			disable_irq_nosync(cd->irq);
			cd->gesture_fails = U8_MAX;
			queue_work(cd->wq, &cd->state_work);
			return;
		}
		goodix_gtx8_send_cmd(cd, GOODIX_GTX8_CMD_GESTURE,
				     GOODIX_GTX8_GESTURE_DOUBLE_TAP);
	} else {
		cd->gesture_fails = 0;
		if (head[GOODIX_GTX8_GESTURE_TYPE_OFFSET] ==
		    GOODIX_GTX8_GESTURE_TYPE_DOUBLE_TAP) {
			input_report_key(cd->input_dev, KEY_WAKEUP, 1);
			input_sync(cd->input_dev);
			input_report_key(cd->input_dev, KEY_WAKEUP, 0);
			input_sync(cd->input_dev);
		} else {
			/*
			 * Otro gesto: el chip sale del modo gesto. Se vuelve a
			 * armar, como «re_send_ges_cmd» del 4.14; si no, el doble
			 * toque no respondía hasta encender con el botón
			 * (revisión 20/12).
			 */
			goodix_gtx8_send_cmd(cd, GOODIX_GTX8_CMD_GESTURE,
					     GOODIX_GTX8_GESTURE_DOUBLE_TAP);
		}
	}

	regmap_write(cd->regmap, cd->ic_data->touch_data_addr, 0);
}

static irqreturn_t goodix_gtx8_irq(int irq, void *data)
{
	struct goodix_gtx8_core *cd = data;
	struct goodix_gtx8_event_normandy *ev_normandy;
	struct goodix_gtx8_event_yellowstone *ev_yellowstone;
	union goodix_gtx8_touch *touch_data;
	int error;
	u8 status, touch_num;

	if (READ_ONCE(cd->state) == GTX8_GESTURE) {
		goodix_gtx8_gesture_irq(cd);
		return IRQ_HANDLED;
	}

	error = regmap_raw_read(
		cd->regmap, cd->ic_data->touch_data_addr, cd->event_buffer,
		cd->ic_data->header_size + GOODIX_GTX8_TOUCH_SIZE +
			GOODIX_GTX8_CHECKSUM_SIZE);
	if (error) {
		dev_warn_ratelimited(
			cd->dev, "failed to get event head data: %d\n", error);
		goto out;
	}

	/*
	 * Both IC types have the same data in the header, just at different
	 * offsets
	 */
	if (cd->ic_data->ic_type == IC_TYPE_NORMANDY) {
		ev_normandy =
			(struct goodix_gtx8_event_normandy *)cd->event_buffer;
		status = ev_normandy->hdr.status;
		touch_num = ev_normandy->hdr.touch_num;
		touch_data = (union goodix_gtx8_touch *)ev_normandy->data;
	} else {
		ev_yellowstone = (struct goodix_gtx8_event_yellowstone *)
					 cd->event_buffer;
		status = ev_yellowstone->hdr.status;
		touch_num = ev_yellowstone->hdr.touch_num;
		touch_data = (union goodix_gtx8_touch *)ev_yellowstone->data;
	}

	if (status == 0)
		goto out;

	/* Yellowstone ICs have a checksum for the header */
	if (cd->ic_data->ic_type == IC_TYPE_YELLOWSTONE &&
	    !goodix_gtx8_checksum_valid_yellowstone(
		    cd->event_buffer, GOODIX_GTX8_HEADER_SIZE_YELLOWSTONE)) {
		dev_warn_ratelimited(cd->dev,
				     "touch head checksum error: %*ph\n",
				     (int)GOODIX_GTX8_HEADER_SIZE_YELLOWSTONE,
				     cd->event_buffer);
		goto out_clear;
	}

	if (status & GOODIX_GTX8_TOUCH_EVENT)
		goodix_gtx8_touch_handler(cd, touch_num, touch_data);

	if (status & GOODIX_GTX8_REQUEST_EVENT) {
		/*
		 * All configs seen so far either set the firmware request
		 * address to 0 (Normandy) or have it equal the touch data
		 * address (Yellowstone). Neither seems correct, and this
		 * is not testable. Therefore it is currently omitted.
		 */
		dev_dbg(cd->dev, "received request event, ignoring\n");
	}

out_clear:
	/* Clear up status field */
	regmap_write(cd->regmap, cd->ic_data->touch_data_addr, 0);

out:
	return IRQ_HANDLED;
}

static int goodix_gtx8_input_dev_config(struct goodix_gtx8_core *cd)
{
	struct input_dev *input_dev;
	int error;

	input_dev = devm_input_allocate_device(cd->dev);
	if (!input_dev)
		return -ENOMEM;

	cd->input_dev = input_dev;
	input_set_drvdata(input_dev, cd);

	input_dev->name = "Goodix GTX8 Capacitive TouchScreen";
	input_dev->phys = "input/ts";

	input_dev->id = goodix_gtx8_input_id;

	input_set_abs_params(cd->input_dev, ABS_MT_POSITION_X, 0, SZ_64K - 1, 0,
			     0);
	input_set_abs_params(cd->input_dev, ABS_MT_POSITION_Y, 0, SZ_64K - 1, 0,
			     0);
	input_set_abs_params(cd->input_dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	if (cd->ic_data->cmd_addr)
		input_set_capability(cd->input_dev, EV_KEY, KEY_WAKEUP);

	touchscreen_parse_properties(cd->input_dev, true, &cd->props);

	error = input_mt_init_slots(cd->input_dev, GOODIX_GTX8_MAX_TOUCH,
				    INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (error)
		return error;

	error = input_register_device(cd->input_dev);
	if (error)
		return error;

	return 0;
}

static int goodix_gtx8_read_version(struct goodix_gtx8_core *cd)
{
	int error;

	/*
	 * The vendor driver reads a whole lot more data to calculate and
	 * verify a checksum. Without documentation, we don't know what
	 * most of that data is, so we only read the parts we know about
	 * and instead ensure their values are as expected
	 */
	error = regmap_raw_read(cd->regmap, cd->ic_data->fw_version_addr,
				&cd->fw_version, sizeof(cd->fw_version));
	if (error) {
		dev_err(cd->dev, "error reading fw version, %d\n", error);
		return error;
	}

	/*
	 * Since we don't verify the checksum, do a basic check that the
	 * product ID meets expectations
	 *
	 * sweet: el 4.14 no lo exige. Una pantalla de recambio puede llevar otro
	 * número y funcionar igual: se avisa y se sigue.
	 */
	if (memcmp(cd->fw_version.product_id, cd->ic_data->product_id,
		   sizeof(cd->fw_version.product_id)))
		dev_warn(cd->dev, "unexpected product ID, got: %*ph\n",
			 (int)sizeof(cd->fw_version.product_id),
			 cd->fw_version.product_id);

	return 0;
}

/*
 * sweet: cómo están las líneas del táctil cuando el chip no contesta. Con el bus
 * libre, gpio6 y gpio7 (datos y reloj) están a 1; un 0 es que alguien las retiene.
 */
static void goodix_gtx8_log_lines(struct goodix_gtx8_core *cd, int intento,
				  int error)
{
	static const u8 pin[] = { 6, 7, 8, 9 };
	struct gpio_device *gdev;
	int i, v[ARRAY_SIZE(pin)] = { -1, -1, -1, -1 };

	if (cd->reset_gpio) {
		gdev = gpiod_to_gpio_device(cd->reset_gpio);
		for (i = 0; i < ARRAY_SIZE(pin); i++) {
			struct gpio_desc *d = gpio_device_get_desc(gdev, pin[i]);

			if (!IS_ERR(d))
				v[i] = gpiod_get_raw_value_cansleep(d);
		}
	}

	dev_warn(cd->dev,
		 "intento %d: no contesta (%d); bus %d%d, reset %d, aviso %d\n",
		 intento, error, v[0], v[1], v[2], v[3]);
}

/*
 * sweet: el 4.14 (goodix_ts_dev_confirm) reinicia el chip antes de cada intento.
 * Aquí solo se repetía la lectura: con una pantalla cambiada, un chip que se queda
 * a medias retiene el bus y los tres intentos agotan su segundo de espera. El
 * primero sigue como estaba; los demás, con reinicio y más tiempo para arrancar.
 */
static int goodix_gtx8_dev_confirm(struct goodix_gtx8_core *cd)
{
	static const u8 espera_ms[] = { 0, 5, 30, 100 };
	u8 rx_buf[1];
	int error, i;

	for (i = 0; i < ARRAY_SIZE(espera_ms); i++) {
		if (i) {
			gpiod_set_value_cansleep(cd->reset_gpio, 1);
			usleep_range(2000, 2100);
			gpiod_set_value_cansleep(cd->reset_gpio, 0);
			fsleep(espera_ms[i] * USEC_PER_MSEC);
		}

		/*
		 * test_addr appears to always be the touch_data_addr for
		 * Normandy, but it doesn't really matter since all we
		 * need is a valid address
		 */
		error = regmap_raw_read(cd->regmap,
					cd->ic_data->touch_data_addr, rx_buf,
					sizeof(rx_buf));
		if (!error) {
			if (i)
				dev_info(cd->dev, "contesta al intento %d\n",
					 i + 1);
			return 0;
		}

		goodix_gtx8_log_lines(cd, i + 1, error);
	}

	dev_err(cd->dev, "device confirm failed\n");

	return -EINVAL;
}

static int goodix_gtx8_power_on(struct goodix_gtx8_core *cd)
{
	/* La primera vez (probe) siempre con la espera larga */
	unsigned int delay = vx_rapido && cd->input_dev ?
			     GOODIX_GTX8_POWER_ON_FAST_MS :
			     GOODIX_GTX8_POWER_ON_DELAY_MS;
	int error;

	pinctrl_pm_select_default_state(cd->dev);

	error = regulator_enable(cd->vddio);
	if (error) {
		dev_err(cd->dev, "Failed to enable VDDIO: %d\n", error);
		return error;
	}

	error = regulator_enable(cd->avdd);
	if (error) {
		dev_err(cd->dev, "Failed to enable AVDD: %d\n", error);
		goto err_vddio_disable;
	}

retry:
	/* Vendors usually configure the power on delay as 300ms */
	msleep(delay);

	gpiod_set_value_cansleep(cd->reset_gpio, 0);

	/* Vendor waits 5ms for firmware to initialize */
	usleep_range(5000, 5100);

	error = goodix_gtx8_dev_confirm(cd);
	if (error) {
		gpiod_set_value_cansleep(cd->reset_gpio, 1);
		if (delay < GOODIX_GTX8_POWER_ON_DELAY_MS) {
			delay = GOODIX_GTX8_POWER_ON_DELAY_MS;
			goto retry;
		}
		goto err_dev_reset;
	}

	/* Vendor waits 100ms for firmware to fully boot */
	msleep(GOODIX_GTX8_NORMAL_RESET_DELAY_MS);

	cd->powered = true;
	return 0;

err_dev_reset:
	regulator_disable(cd->avdd);
err_vddio_disable:
	regulator_disable(cd->vddio);
	return error;
}

static void goodix_gtx8_power_off(struct goodix_gtx8_core *cd)
{
	if (!cd->powered)
		return;

	cd->powered = false;
	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	regulator_disable(cd->avdd);
	regulator_disable(cd->vddio);
	pinctrl_pm_select_sleep_state(cd->dev);
}

/* Reinicio sin cortar la alimentación: así sale el 4.14 del modo gesto */
static int goodix_gtx8_reset(struct goodix_gtx8_core *cd)
{
	int error;

	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	usleep_range(2000, 2500);
	gpiod_set_value_cansleep(cd->reset_gpio, 0);
	usleep_range(5000, 5100);

	error = goodix_gtx8_dev_confirm(cd);
	if (!error)
		msleep(GOODIX_GTX8_NORMAL_RESET_DELAY_MS);

	return error;
}

/* Las cinco funciones siguientes se llaman con cd->lock cogido */
static void goodix_gtx8_esd_arm(struct goodix_gtx8_core *cd)
{
	if (!vx_esd || !cd->ic_data->esd_addr)
		return;

	/* El firmware borra la marca; si sigue ahí a los 2 s, está colgado */
	regmap_write(cd->regmap, cd->ic_data->esd_addr, GOODIX_GTX8_ESD_TICK);
	queue_delayed_work(cd->wq, &cd->esd_work,
			   msecs_to_jiffies(GOODIX_GTX8_ESD_PERIOD_MS));
}

static void goodix_gtx8_charger_sync(struct goodix_gtx8_core *cd)
{
	bool in = cd->charging && vx_cargador;

	if (cd->state != GTX8_ACTIVE || in == cd->charger_sent)
		return;

	if (!goodix_gtx8_send_cmd(cd, in ? GOODIX_GTX8_CMD_CHARGER_IN :
					   GOODIX_GTX8_CMD_CHARGER_OUT, 0))
		cd->charger_sent = in;
}

static int goodix_gtx8_game_sync(struct goodix_gtx8_core *cd)
{
	return goodix_gtx8_send_cmd2(cd, cd->game ? GOODIX_GTX8_CMD_GAME_ENTER :
						    GOODIX_GTX8_CMD_GAME_EXIT,
				     cd->game_param[0], cd->game_param[1]);
}

static int goodix_gtx8_wake(struct goodix_gtx8_core *cd)
{
	int error;

	if (cd->state == GTX8_ACTIVE)
		return 0;

	if (cd->state == GTX8_GESTURE) {
		disable_irq(cd->irq);
		/* El hilo ya la había cortado por su cuenta: una vez basta */
		if (cd->gesture_fails == U8_MAX)
			enable_irq(cd->irq);
		error = goodix_gtx8_reset(cd);
		if (error)
			goodix_gtx8_power_off(cd);
		WRITE_ONCE(cd->state, GTX8_OFF);
	}

	if (!cd->powered) {
		error = goodix_gtx8_power_on(cd);
		if (error) {
			dev_err(cd->dev, "no despierta: %d\n", error);
			return error;
		}
	}

	cd->charger_sent = false;
	cd->gesture_fails = 0;
	WRITE_ONCE(cd->state, GTX8_ACTIVE);
	goodix_gtx8_charger_sync(cd);
	if (cd->game_set) {
		/* Un solo registro de órdenes: que lea antes la del cargador */
		if (cd->charger_sent)
			msleep(20);
		goodix_gtx8_game_sync(cd);
	}
	enable_irq(cd->irq);
	goodix_gtx8_esd_arm(cd);
	/* Por si se enchufó con la pantalla apagada */
	queue_work(cd->wq, &cd->charger_work);

	return 0;
}

static void goodix_gtx8_sleep(struct goodix_gtx8_core *cd, bool gesture)
{
	if (cd->state != GTX8_ACTIVE)
		return;

	disable_irq(cd->irq);
	cancel_delayed_work(&cd->esd_work);

	/* Suelta los dedos que hubiera: si no, quedan pulsados al volver */
	input_mt_sync_frame(cd->input_dev);
	input_sync(cd->input_dev);

	if (gesture && !goodix_gtx8_send_cmd(cd, GOODIX_GTX8_CMD_GESTURE,
					     GOODIX_GTX8_GESTURE_DOUBLE_TAP)) {
		WRITE_ONCE(cd->state, GTX8_GESTURE);
		enable_irq(cd->irq);
		return;
	}

	goodix_gtx8_send_cmd(cd, GOODIX_GTX8_CMD_SLEEP, 0);
	goodix_gtx8_power_off(cd);
	WRITE_ONCE(cd->state, GTX8_OFF);
}

static void goodix_gtx8_state_work(struct work_struct *work)
{
	struct goodix_gtx8_core *cd =
		container_of(work, struct goodix_gtx8_core, state_work);

	mutex_lock(&cd->lock);
	if (cd->pm_slept) {
		/* Aún en suspensión: lo hará goodix_gtx8_resume() */
	} else if (!READ_ONCE(cd->screen_off) || !vx_pantalla) {
		goodix_gtx8_wake(cd);
	} else if (cd->state == GTX8_GESTURE && cd->gesture_fails == U8_MAX) {
		/* El gesto fallaba sin parar; la interrupción ya está cortada */
		goodix_gtx8_power_off(cd);
		WRITE_ONCE(cd->state, GTX8_OFF);
	} else {
		goodix_gtx8_sleep(cd, cd->double_tap);
	}
	mutex_unlock(&cd->lock);
}

static void goodix_gtx8_esd_work(struct work_struct *work)
{
	struct goodix_gtx8_core *cd = container_of(
		to_delayed_work(work), struct goodix_gtx8_core, esd_work);
	u8 tick;
	int error;

	mutex_lock(&cd->lock);
	if (cd->state != GTX8_ACTIVE || !vx_esd)
		goto out;

	error = regmap_raw_read(cd->regmap, cd->ic_data->esd_addr, &tick, 1);
	if (!error && tick != GOODIX_GTX8_ESD_TICK) {
		cd->esd_fails = 0;
		goodix_gtx8_esd_arm(cd);
		goto out;
	}

	if (++cd->esd_fails > 3) {
		dev_err(cd->dev, "el vigilante falla siempre, se desactiva\n");
		vx_esd = false;
		goto out;
	}

	dev_warn(cd->dev, "el chip no responde (%d, 0x%02x), se reinicia\n",
		 error, error ? 0 : tick);
	goodix_gtx8_sleep(cd, false);
	goodix_gtx8_wake(cd);
out:
	mutex_unlock(&cd->lock);
}

static void goodix_gtx8_charger_work(struct work_struct *work)
{
	struct goodix_gtx8_core *cd =
		container_of(work, struct goodix_gtx8_core, charger_work);
	union power_supply_propval val;
	struct power_supply *psy;
	int error;

	/* Con la pantalla apagada no hace falta: se mira al encender */
	if (READ_ONCE(cd->state) != GTX8_ACTIVE)
		return;

	psy = power_supply_get_by_name("battery");
	if (!psy)
		return;

	error = power_supply_get_property(psy, POWER_SUPPLY_PROP_STATUS, &val);
	power_supply_put(psy);
	if (error)
		return;

	mutex_lock(&cd->lock);
	cd->charging = val.intval == POWER_SUPPLY_STATUS_CHARGING ||
		       val.intval == POWER_SUPPLY_STATUS_FULL;
	goodix_gtx8_charger_sync(cd);
	mutex_unlock(&cd->lock);
}

static int goodix_gtx8_psy_event(struct notifier_block *nb,
				 unsigned long event, void *data)
{
	struct goodix_gtx8_core *cd =
		container_of(nb, struct goodix_gtx8_core, psy_nb);
	struct power_supply *psy = data;

	if (event == PSY_EVENT_PROP_CHANGED &&
	    !strcmp(psy->desc->name, "battery"))
		queue_work(cd->wq, &cd->charger_work);

	return NOTIFY_OK;
}

static int goodix_gtx8_panel_event(struct notifier_block *nb,
				   unsigned long event, void *data)
{
	struct goodix_gtx8_core *cd =
		container_of(nb, struct goodix_gtx8_core, panel_nb);
	struct panel_event_notification *n = data;
	bool off;

	switch (event) {
	case DRM_PANEL_EVENT_UNBLANK:
		/* Con el primer aviso: así está listo cuando hay imagen */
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

	if (READ_ONCE(cd->screen_off) != off) {
		WRITE_ONCE(cd->screen_off, off);
		queue_work(cd->wq, &cd->state_work);
	}

	return NOTIFY_OK;
}

static int goodix_gtx8_suspend(struct device *dev)
{
	struct goodix_gtx8_core *cd = dev_get_drvdata(dev);

	cancel_delayed_work_sync(&cd->esd_work);
	flush_workqueue(cd->wq);

	mutex_lock(&cd->lock);
	if (cd->state == GTX8_ACTIVE) {
		/* Suspensión con la pantalla encendida, o sin avisos de ella */
		goodix_gtx8_sleep(cd, false);
		cd->pm_slept = true;
	} else if (cd->state == GTX8_GESTURE) {
		reinit_completion(&cd->pm_ready);
		WRITE_ONCE(cd->pm_gesture, true);
		enable_irq_wake(cd->irq);
	}
	mutex_unlock(&cd->lock);

	return 0;
}

static int goodix_gtx8_resume(struct device *dev)
{
	struct goodix_gtx8_core *cd = dev_get_drvdata(dev);

	mutex_lock(&cd->lock);
	if (cd->pm_gesture) {
		disable_irq_wake(cd->irq);
		WRITE_ONCE(cd->pm_gesture, false);
		complete_all(&cd->pm_ready);
	}
	if (cd->pm_slept) {
		/* Sin frenar la reanudación del resto del teléfono */
		cd->pm_slept = false;
		queue_work(cd->wq, &cd->state_work);
	}
	mutex_unlock(&cd->lock);

	return 0;
}

EXPORT_GPL_SIMPLE_DEV_PM_OPS(goodix_gtx8_pm_ops, goodix_gtx8_suspend,
			     goodix_gtx8_resume);

static void goodix_gtx8_power_off_act(void *data)
{
	struct goodix_gtx8_core *cd = data;

	goodix_gtx8_power_off(cd);
}

/* Interfaz táctil de Xiaomi (vx_xiaomi_touch.c) */
static int goodix_gtx8_set_game(void *priv, bool on, const u8 param[2])
{
	struct goodix_gtx8_core *cd = priv;
	int error = 0;

	mutex_lock(&cd->lock);
	cd->game = on;
	cd->game_set = true;
	memcpy(cd->game_param, param, sizeof(cd->game_param));
	/* Con la pantalla apagada se manda al despertar */
	if (cd->state == GTX8_ACTIVE)
		error = goodix_gtx8_game_sync(cd);
	mutex_unlock(&cd->lock);

	return error;
}

/* Cuenta a partir del siguiente apagado de la pantalla */
static void goodix_gtx8_set_double_tap(void *priv, bool on)
{
	struct goodix_gtx8_core *cd = priv;

	mutex_lock(&cd->lock);
	cd->double_tap = on;
	mutex_unlock(&cd->lock);
}

static bool goodix_gtx8_get_double_tap(void *priv)
{
	struct goodix_gtx8_core *cd = priv;

	return READ_ONCE(cd->double_tap);
}

static int goodix_gtx8_fw_version(void *priv, char *buf, size_t size)
{
	struct goodix_gtx8_core *cd = priv;
	const struct goodix_gtx8_fw_version *v = &cd->fw_version;

	return scnprintf(buf, size, "PID:%.4s VID:%02x %02x %02x %02x\n",
			 v->product_id, v->fw_version[0], v->fw_version[1],
			 v->fw_version[2], v->fw_version[3]);
}

static const struct vx_touchfeature_ops goodix_gtx8_tf_ops = {
	.set_game	= goodix_gtx8_set_game,
	.set_double_tap	= goodix_gtx8_set_double_tap,
	.get_double_tap	= goodix_gtx8_get_double_tap,
	.fw_version	= goodix_gtx8_fw_version,
};

static void goodix_gtx8_tf_init(struct goodix_gtx8_core *cd)
{
	/* Perfiles de goodix,touch-game-param-config1..3 del DTBO del sweet */
	struct vx_touchfeature_info info = {
		.touch_vendor = '2',
		.expert = { { 3, 3, 1, 3 }, { 2, 4, 2, 3 }, { 4, 4, 3, 1 } },
	};
	char name[] = "goodix,touch-game-param-configN";
	u32 v[4];
	int i, j;

	for (i = 0; i < 3; i++) {
		name[sizeof(name) - 2] = '1' + i;
		if (device_property_read_u32_array(cd->dev, name, v, 4))
			continue;
		for (j = 0; j < 4; j++)
			info.expert[i][j] = min(v[j], 4U);
	}

	if (regmap_raw_read(cd->regmap, GOODIX_GTX8_LOCKDOWN_ADDR_YELLOWSTONE,
			    info.lockdown, sizeof(info.lockdown)))
		dev_warn(cd->dev, "no se leen los datos del panel\n");

	cd->tf = vx_touchfeature_register(cd->dev, &goodix_gtx8_tf_ops, &info, cd);
	if (IS_ERR(cd->tf))
		dev_warn(cd->dev, "sin la interfaz de Xiaomi: %pe\n", cd->tf);
}

static void goodix_gtx8_vx_exit(void *data)
{
	struct goodix_gtx8_core *cd = data;

	vx_panel_event_unregister(&cd->panel_nb);
	power_supply_unreg_notifier(&cd->psy_nb);
	vx_touchfeature_unregister(cd->tf);
	cancel_delayed_work_sync(&cd->esd_work);
	destroy_workqueue(cd->wq);
	device_init_wakeup(cd->dev, false);
}

/* Al final del probe: a partir de aquí el estado cambia solo */
static int goodix_gtx8_vx_init(struct goodix_gtx8_core *cd)
{
	cd->wq = alloc_ordered_workqueue("goodix-gtx8", WQ_HIGHPRI);
	if (!cd->wq)
		return -ENOMEM;

	device_init_wakeup(cd->dev, true);

	if (cd->ic_data->cmd_addr)
		goodix_gtx8_tf_init(cd);

	cd->psy_nb.notifier_call = goodix_gtx8_psy_event;
	power_supply_reg_notifier(&cd->psy_nb);
	cd->panel_nb.notifier_call = goodix_gtx8_panel_event;
	vx_panel_event_register(&cd->panel_nb);

	mutex_lock(&cd->lock);
	goodix_gtx8_esd_arm(cd);
	mutex_unlock(&cd->lock);
	queue_work(cd->wq, &cd->charger_work);

	return devm_add_action_or_reset(cd->dev, goodix_gtx8_vx_exit, cd);
}

static int goodix_gtx8_vx_probe(struct i2c_client *client)
{
	struct goodix_gtx8_core *cd;
	struct regmap *regmap;
	int error;

	cd = devm_kzalloc(&client->dev, sizeof(*cd), GFP_KERNEL);
	if (!cd)
		return -ENOMEM;

	regmap = devm_regmap_init_i2c(client, &goodix_gtx8_regmap_conf);
	if (IS_ERR(regmap))
		return PTR_ERR(regmap);

	cd->dev = &client->dev;
	cd->irq = client->irq;
	cd->regmap = regmap;
	cd->ic_data = i2c_get_match_data(client);

	mutex_init(&cd->lock);
	init_completion(&cd->pm_ready);
	INIT_WORK(&cd->state_work, goodix_gtx8_state_work);
	INIT_WORK(&cd->charger_work, goodix_gtx8_charger_work);
	INIT_DELAYED_WORK(&cd->esd_work, goodix_gtx8_esd_work);

	cd->event_buffer =
		devm_kzalloc(cd->dev, cd->ic_data->event_size, GFP_KERNEL);
	if (!cd->event_buffer)
		return -ENOMEM;

	cd->reset_gpio =
		devm_gpiod_get_optional(cd->dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(cd->reset_gpio))
		return dev_err_probe(cd->dev, PTR_ERR(cd->reset_gpio),
				     "Failed to request reset GPIO\n");

	cd->avdd = devm_regulator_get(cd->dev, "avdd");
	if (IS_ERR(cd->avdd))
		return dev_err_probe(cd->dev, PTR_ERR(cd->avdd),
				     "Failed to request AVDD regulator\n");

	cd->vddio = devm_regulator_get(cd->dev, "vddio");
	if (IS_ERR(cd->vddio))
		return dev_err_probe(cd->dev, PTR_ERR(cd->vddio),
				     "Failed to request VDDIO regulator\n");

	error = goodix_gtx8_power_on(cd);
	if (error) {
		dev_err(cd->dev, "failed power on");
		return error;
	}

	error = devm_add_action_or_reset(cd->dev, goodix_gtx8_power_off_act,
					 cd);
	if (error)
		return error;

	error = goodix_gtx8_read_version(cd);
	if (error) {
		dev_err(cd->dev, "failed to get version info");
		return error;
	}

	error = goodix_gtx8_input_dev_config(cd);
	if (error) {
		dev_err(cd->dev, "failed to set input device");
		return error;
	}

	error = devm_request_threaded_irq(cd->dev, cd->irq, NULL,
					  goodix_gtx8_irq, IRQF_ONESHOT,
					  "goodix-gtx8", cd);
	if (error) {
		dev_err(cd->dev, "request threaded IRQ failed: %d\n", error);
		return error;
	}

	dev_set_drvdata(cd->dev, cd);

	error = goodix_gtx8_vx_init(cd);
	if (error)
		return error;

	dev_dbg(cd->dev,
		"Goodix GT%c%c%c%c Touchscreen Controller, Version %d.%d.%d.%d\n",
		cd->fw_version.product_id[0], cd->fw_version.product_id[1],
		cd->fw_version.product_id[2], cd->fw_version.product_id[3],
		cd->fw_version.fw_version[0], cd->fw_version.fw_version[1],
		cd->fw_version.fw_version[2], cd->fw_version.fw_version[3]);

	return 0;
}

/* sweet: el FocalTech del sweet espera a saber si este chip está */
static int goodix_gtx8_probe(struct i2c_client *client)
{
	int error = goodix_gtx8_vx_probe(client);

	if (error != -EPROBE_DEFER)
		WRITE_ONCE(vx_tactil_goodix, error ? VX_GOODIX_AUSENTE :
						     VX_GOODIX_PRESENTE);
	return error;
}

static const struct goodix_gtx8_ic_data gt9886_data = {
	.event_size = GOODIX_GTX8_EVENT_SIZE_NORMANDY,
	.fw_version_addr = GOODIX_GTX8_FW_VERSION_ADDR_NORMANDY,
	.header_size = GOODIX_GTX8_HEADER_SIZE_NORMANDY,
	.ic_type = IC_TYPE_NORMANDY,
	.product_id = { '9', '8', '8', '6' },
	.touch_data_addr = GOODIX_GTX8_TOUCH_DATA_ADDR_NORMANDY,
};

static const struct goodix_gtx8_ic_data gt9896_data = {
	.event_size = GOODIX_GTX8_EVENT_SIZE_YELLOWSTONE,
	.fw_version_addr = GOODIX_GTX8_FW_VERSION_ADDR_YELLOWSTONE,
	.header_size = GOODIX_GTX8_HEADER_SIZE_YELLOWSTONE,
	.ic_type = IC_TYPE_YELLOWSTONE,
	.product_id = { '9', '8', '9', '6' },
	.touch_data_addr = GOODIX_GTX8_TOUCH_DATA_ADDR_YELLOWSTONE,
	.cmd_addr = GOODIX_GTX8_CMD_ADDR_YELLOWSTONE,
	.esd_addr = GOODIX_GTX8_ESD_ADDR_YELLOWSTONE,
};

static const struct i2c_device_id goodix_gtx8_i2c_id[] = {
	{ .name = "gt9886", .driver_data = (long)&gt9886_data },
	{ .name = "gt9896", .driver_data = (long)&gt9896_data },
	{},
};
MODULE_DEVICE_TABLE(i2c, goodix_gtx8_i2c_id);

static const struct of_device_id goodix_gtx8_of_match[] = {
	{ .compatible = "goodix,gt9886", .data = &gt9886_data },
	{ .compatible = "goodix,gt9896", .data = &gt9896_data },
	{},
};
MODULE_DEVICE_TABLE(of, goodix_gtx8_of_match);

static struct i2c_driver goodix_gtx8_driver = {
	.probe = goodix_gtx8_probe,
	.id_table = goodix_gtx8_i2c_id,
	.driver = {
		.name = "goodix-gtx8",
		.of_match_table = of_match_ptr(goodix_gtx8_of_match),
		.pm = pm_sleep_ptr(&goodix_gtx8_pm_ops),
	},
};
module_i2c_driver(goodix_gtx8_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Goodix GTX8 Touchscreen driver");
MODULE_AUTHOR("Jens Reidel <adrian@mainlining.org>");
