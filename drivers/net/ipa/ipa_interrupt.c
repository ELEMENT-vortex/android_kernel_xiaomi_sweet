// SPDX-License-Identifier: GPL-2.0

/* Copyright (c) 2014-2018, The Linux Foundation. All rights reserved.
 * Copyright (C) 2018-2024 Linaro Ltd.
 */

/* DOC: IPA Interrupts
 *
 * The IPA has an interrupt line distinct from the interrupt used by the GSI
 * code.  Whereas GSI interrupts are generally related to channel events (like
 * transfer completions), IPA interrupts are related to other events related
 * to the IPA.  Some of the IPA interrupts come from a microcontroller
 * embedded in the IPA.  Each IPA interrupt type can be both masked and
 * acknowledged independent of the others.
 *
 * Two of the IPA interrupts are initiated by the microcontroller.  A third
 * can be generated to signal the need for a wakeup/resume when an IPA
 * endpoint has been suspended.  There are other IPA events, but at this
 * time only these three are supported.
 */

#include <linux/cleanup.h>
#include <linux/interrupt.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/pm_wakeirq.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#include "ipa.h"
#include "ipa_endpoint.h"
#include "ipa_interrupt.h"
#include "ipa_power.h"
#include "ipa_reg.h"
#include "ipa_uc.h"

/**
 * struct ipa_interrupt - IPA interrupt information
 * @ipa:		IPA pointer
 * @irq:		Linux IRQ number used for IPA interrupts
 * @enabled:		Mask indicating which interrupts are enabled
 * @suspend_enabled:	Bitmap of endpoints with the SUSPEND interrupt enabled
 */
struct ipa_interrupt {
	struct ipa *ipa;
	u32 irq;
	u32 enabled;
	unsigned long *suspend_enabled;
	/* sweet: ver vx_susp_pausa() */
	spinlock_t vx_lock;		/* enabled, vx_pausada e IPA_IRQ_EN */
	struct mutex vx_atiende;	/* quien recorre los avisos */
	bool vx_pausada;
	struct delayed_work vx_enciende;
};

/*
 * sweet: TX_SUSPEND tiene un fallo de hardware: a veces sigue marcado después
 * de borrarlo. El driver del 4.14 (ipa_v3, el del sweet, IPA 4.2) lo apaga al
 * atenderlo y lo enciende 5 ms después, y avisa de que sin eso «the while is
 * endless». El 26/12 ipa_suspend() se quedó 60 s esperando a este hilo y
 * dpm_watchdog reinició el teléfono: encaja con ese bucle, pero no se vio el
 * hilo, así que no está demostrado. vx_susp_pegados cuenta si el fallo ocurre.
 */
static unsigned int vx_susp_pausa_ms = 5;
module_param(vx_susp_pausa_ms, uint, 0644);
MODULE_PARM_DESC(vx_susp_pausa_ms, "ms con TX_SUSPEND apagado tras atenderlo (0: no se apaga)");
static unsigned int vx_susp_avisos;
module_param(vx_susp_avisos, uint, 0444);
MODULE_PARM_DESC(vx_susp_avisos, "veces que se atendió TX_SUSPEND");
static unsigned int vx_susp_pegados;
module_param(vx_susp_pegados, uint, 0444);
MODULE_PARM_DESC(vx_susp_pegados, "veces que TX_SUSPEND seguía marcado tras borrarlo");

/* Clear the suspend interrupt for all endpoints that signaled it */
static void ipa_interrupt_suspend_clear_all(struct ipa_interrupt *interrupt)
{
	struct ipa *ipa = interrupt->ipa;
	u32 unit_count;
	u32 unit;

	unit_count = DIV_ROUND_UP(ipa->endpoint_count, 32);
	for (unit = 0; unit < unit_count; unit++) {
		const struct reg *reg;
		u32 val;

		reg = ipa_reg(ipa, IRQ_SUSPEND_INFO);
		val = ioread32(ipa->reg_virt + reg_n_offset(reg, unit));

		/* SUSPEND interrupt status isn't cleared on IPA version 3.0 */
		if (!val || ipa->version == IPA_VERSION_3_0)
			continue;

		reg = ipa_reg(ipa, IRQ_SUSPEND_CLR);
		iowrite32(val, ipa->reg_virt + reg_n_offset(reg, unit));
	}
}

/* Process a particular interrupt type that has been received */
static void ipa_interrupt_process(struct ipa_interrupt *interrupt, u32 irq_id)
{
	struct ipa *ipa = interrupt->ipa;
	const struct reg *reg;
	u32 mask = BIT(irq_id);
	u32 offset;

	reg = ipa_reg(ipa, IPA_IRQ_CLR);
	offset = reg_offset(reg);

	switch (irq_id) {
	case IPA_IRQ_UC_0:
	case IPA_IRQ_UC_1:
		/* For microcontroller interrupts, clear the interrupt right
		 * away, "to avoid clearing unhandled interrupts."
		 */
		iowrite32(mask, ipa->reg_virt + offset);
		ipa_uc_interrupt_handler(ipa, irq_id);
		break;

	case IPA_IRQ_TX_SUSPEND:
		/* Clearing the SUSPEND_TX interrupt also clears the
		 * register that tells us which suspended endpoint(s)
		 * caused the interrupt, so defer clearing until after
		 * the handler has been called.
		 */
		ipa_interrupt_suspend_clear_all(interrupt);
		fallthrough;

	default:	/* Silently ignore (and clear) any other condition */
		iowrite32(mask, ipa->reg_virt + offset);
		break;
	}
}

static u32 vx_activas(struct ipa_interrupt *interrupt)
{
	u32 val = interrupt->enabled;

	if (interrupt->vx_pausada)
		val &= ~BIT(IPA_IRQ_TX_SUSPEND);

	return val;
}

/* Con vx_lock cogido */
static void ipa_interrupt_enabled_update(struct ipa *ipa)
{
	const struct reg *reg = ipa_reg(ipa, IPA_IRQ_EN);

	iowrite32(vx_activas(ipa->interrupt), ipa->reg_virt + reg_offset(reg));
}

static void vx_susp_pausa(struct ipa_interrupt *interrupt, bool pausada)
{
	scoped_guard(spinlock_irqsave, &interrupt->vx_lock) {
		interrupt->vx_pausada = pausada;
		ipa_interrupt_enabled_update(interrupt->ipa);
	}
}

#define VX_IPA_VUELTAS	1000	/* lo normal son 1 o 2 */

/* Con el IPA encendido */
static void vx_atiende_avisos(struct ipa_interrupt *interrupt)
{
	struct ipa *ipa = interrupt->ipa;
	struct device *dev = ipa->dev;
	unsigned int vueltas = 0;
	const struct reg *reg;
	u32 pending;
	u32 offset;
	u32 mask;

	guard(mutex)(&interrupt->vx_atiende);

	/* The status register indicates which conditions are present,
	 * including conditions whose interrupt is not enabled.  Handle
	 * only the enabled ones.
	 */
	reg = ipa_reg(ipa, IPA_IRQ_STTS);
	offset = reg_offset(reg);
	pending = ioread32(ipa->reg_virt + offset);
	/* sweet: las activas se miran en cada vuelta, como en el 4.14 */
	while ((mask = pending & vx_activas(interrupt))) {
		bool susp = mask & BIT(IPA_IRQ_TX_SUSPEND);

		/* Red de seguridad, por si es otro el aviso que no se apaga */
		if (++vueltas > VX_IPA_VUELTAS) {
			reg = ipa_reg(ipa, IRQ_SUSPEND_INFO);
			dev_warn_ratelimited(dev,
				"sweet: aviso del IPA que no se apaga: pendiente 0x%08x, activos 0x%08x, suspendidos 0x%08x\n",
				pending, vx_activas(interrupt),
				ioread32(ipa->reg_virt + reg_n_offset(reg, 0)));
			break;
		}

		if (susp) {
			vx_susp_avisos++;
			if (vx_susp_pausa_ms)
				vx_susp_pausa(interrupt, true);
		}

		do {
			u32 irq_id = __ffs(mask);

			mask ^= BIT(irq_id);

			ipa_interrupt_process(interrupt, irq_id);
		} while (mask);

		pending = ioread32(ipa->reg_virt + offset);
		if (susp && (pending & BIT(IPA_IRQ_TX_SUSPEND)))
			vx_susp_pegados++;
		if (susp && interrupt->vx_pausada)
			mod_delayed_work(system_wq, &interrupt->vx_enciende,
					 msecs_to_jiffies(vx_susp_pausa_ms));
	}

	/* If any disabled interrupts are pending, clear them.
	 * sweet: menos TX_SUSPEND en pausa; lo mira vx_enciende_susp().
	 */
	pending &= ~vx_activas(interrupt);
	if (interrupt->vx_pausada)
		pending &= ~BIT(IPA_IRQ_TX_SUSPEND);
	if (pending) {
		dev_dbg(dev, "clearing disabled IPA interrupts 0x%08x\n",
			pending);
		reg = ipa_reg(ipa, IPA_IRQ_CLR);
		iowrite32(pending, ipa->reg_virt + reg_offset(reg));
	}
}

static void vx_enciende_susp(struct work_struct *work)
{
	struct ipa_interrupt *interrupt =
		container_of(to_delayed_work(work), struct ipa_interrupt,
			     vx_enciende);
	struct device *dev = interrupt->ipa->dev;

	/* Si no se puede encender el IPA, lo repite ipa_interrupt_irq_enable() */
	if (pm_runtime_get_sync(dev) >= 0) {
		vx_susp_pausa(interrupt, false);
		vx_atiende_avisos(interrupt);
	}
	pm_runtime_mark_last_busy(dev);
	(void)pm_runtime_put_autosuspend(dev);
}

/* IPA IRQ handler is threaded */
static irqreturn_t ipa_isr_thread(int irq, void *dev_id)
{
	struct ipa_interrupt *interrupt = dev_id;
	struct device *dev = interrupt->ipa->dev;
	int ret;

	ret = pm_runtime_get_sync(dev);
	if (!WARN_ON(ret < 0))
		vx_atiende_avisos(interrupt);

	pm_runtime_mark_last_busy(dev);
	(void)pm_runtime_put_autosuspend(dev);

	return IRQ_HANDLED;
}

/* Enable an IPA interrupt type */
void ipa_interrupt_enable(struct ipa *ipa, enum ipa_irq_id ipa_irq)
{
	/* Update the IPA interrupt mask to enable it */
	guard(spinlock_irqsave)(&ipa->interrupt->vx_lock);
	ipa->interrupt->enabled |= BIT(ipa_irq);
	ipa_interrupt_enabled_update(ipa);
}

/* Disable an IPA interrupt type */
void ipa_interrupt_disable(struct ipa *ipa, enum ipa_irq_id ipa_irq)
{
	/* Update the IPA interrupt mask to disable it */
	guard(spinlock_irqsave)(&ipa->interrupt->vx_lock);
	ipa->interrupt->enabled &= ~BIT(ipa_irq);
	ipa_interrupt_enabled_update(ipa);
}

int ipa_interrupt_irq_disable(struct ipa *ipa)
{
	struct ipa_interrupt *interrupt = ipa->interrupt;
	int ret;

	ret = vx_disable_irq_timeout(interrupt->irq, 2 * HZ);
	if (ret)
		return ret;

	/*
	 * sweet: dormirse con TX_SUSPEND en pausa dejaría al módem sin forma de
	 * despertar al teléfono, y con el trabajo a medias se apagaría el reloj
	 * con registros en uso. Se termina ya; si el aviso sigue ahí, acaba de
	 * llegar un paquete y no es momento de dormir (el 4.14 también se niega).
	 */
	flush_delayed_work(&interrupt->vx_enciende);
	if (!READ_ONCE(interrupt->vx_pausada))
		return 0;

	enable_irq(interrupt->irq);
	return -EBUSY;
}

void ipa_interrupt_irq_enable(struct ipa *ipa)
{
	enable_irq(ipa->interrupt->irq);
	if (READ_ONCE(ipa->interrupt->vx_pausada))
		mod_delayed_work(system_wq, &ipa->interrupt->vx_enciende, 0);
}

/* Common function used to enable/disable TX_SUSPEND for an endpoint */
static void ipa_interrupt_suspend_control(struct ipa_interrupt *interrupt,
					  u32 endpoint_id, bool enable)
{
	struct ipa *ipa = interrupt->ipa;
	u32 mask = BIT(endpoint_id % 32);
	u32 unit = endpoint_id / 32;
	const struct reg *reg;
	unsigned long weight;
	u32 offset;
	u32 val;

	WARN_ON(!test_bit(endpoint_id, ipa->available));

	/* IPA version 3.0 does not support TX_SUSPEND interrupt control */
	if (ipa->version == IPA_VERSION_3_0)
		return;

	weight = bitmap_weight(interrupt->suspend_enabled, ipa->endpoint_count);
	if (weight == 1 && !enable)
		ipa_interrupt_disable(ipa, IPA_IRQ_TX_SUSPEND);

	reg = ipa_reg(ipa, IRQ_SUSPEND_EN);
	offset = reg_n_offset(reg, unit);
	val = ioread32(ipa->reg_virt + offset);

	if (enable)
		val |= mask;
	else
		val &= ~mask;
	__change_bit(endpoint_id, interrupt->suspend_enabled);

	iowrite32(val, ipa->reg_virt + offset);

	if (!weight && enable)
		ipa_interrupt_enable(ipa, IPA_IRQ_TX_SUSPEND);
}

/* Enable TX_SUSPEND for an endpoint */
void
ipa_interrupt_suspend_enable(struct ipa_interrupt *interrupt, u32 endpoint_id)
{
	ipa_interrupt_suspend_control(interrupt, endpoint_id, true);
}

/* Disable TX_SUSPEND for an endpoint */
void
ipa_interrupt_suspend_disable(struct ipa_interrupt *interrupt, u32 endpoint_id)
{
	ipa_interrupt_suspend_control(interrupt, endpoint_id, false);
}

/* Simulate arrival of an IPA TX_SUSPEND interrupt */
void ipa_interrupt_simulate_suspend(struct ipa_interrupt *interrupt)
{
	ipa_interrupt_process(interrupt, IPA_IRQ_TX_SUSPEND);
}

/* Configure the IPA interrupt framework */
int ipa_interrupt_config(struct ipa *ipa)
{
	struct ipa_interrupt *interrupt = ipa->interrupt;
	unsigned int irq = interrupt->irq;
	struct device *dev = ipa->dev;
	const struct reg *reg;
	int ret;

	interrupt->ipa = ipa;

	/* Initially all IPA interrupt types are disabled */
	interrupt->enabled = 0;
	interrupt->vx_pausada = false;
	interrupt->suspend_enabled = bitmap_zalloc(ipa->endpoint_count,
						   GFP_KERNEL);
	if (!interrupt->suspend_enabled)
		return -ENOMEM;

	/* Disable IPA interrupt types */
	reg = ipa_reg(ipa, IPA_IRQ_EN);
	iowrite32(0, ipa->reg_virt + reg_offset(reg));

	ret = request_threaded_irq(irq, NULL, ipa_isr_thread, IRQF_ONESHOT,
				   "ipa", interrupt);
	if (ret) {
		dev_err(dev, "error %d requesting \"ipa\" IRQ\n", ret);
		goto err_free_bitmap;
	}

	ret = device_init_wakeup(dev, true);
	if (ret) {
		dev_err(dev, "error %d enabling wakeup\n", ret);
		goto err_free_irq;
	}

	ret = dev_pm_set_wake_irq(dev, irq);
	if (ret) {
		dev_err(dev, "error %d registering \"ipa\" IRQ as wakeirq\n",
			ret);
		goto err_disable_wakeup;
	}

	return 0;

err_disable_wakeup:
	(void)device_init_wakeup(dev, false);
err_free_irq:
	free_irq(interrupt->irq, interrupt);
	cancel_delayed_work_sync(&interrupt->vx_enciende);
err_free_bitmap:
	bitmap_free(interrupt->suspend_enabled);

	return ret;
}

/* Inverse of ipa_interrupt_config() */
void ipa_interrupt_deconfig(struct ipa *ipa)
{
	struct ipa_interrupt *interrupt = ipa->interrupt;
	struct device *dev = ipa->dev;

	dev_pm_clear_wake_irq(dev);
	(void)device_init_wakeup(dev, false);
	free_irq(interrupt->irq, interrupt);
	cancel_delayed_work_sync(&interrupt->vx_enciende);
	bitmap_free(interrupt->suspend_enabled);
}

/* Initialize the IPA interrupt structure */
struct ipa_interrupt *ipa_interrupt_init(struct platform_device *pdev)
{
	struct ipa_interrupt *interrupt;
	int irq;

	irq = platform_get_irq_byname(pdev, "ipa");
	if (irq <= 0)
		return ERR_PTR(irq ? : -EINVAL);

	interrupt = kzalloc(sizeof(*interrupt), GFP_KERNEL);
	if (!interrupt)
		return ERR_PTR(-ENOMEM);
	interrupt->irq = irq;
	spin_lock_init(&interrupt->vx_lock);
	mutex_init(&interrupt->vx_atiende);
	INIT_DELAYED_WORK(&interrupt->vx_enciende, vx_enciende_susp);

	return interrupt;
}

/* Inverse of ipa_interrupt_init() */
void ipa_interrupt_exit(struct ipa_interrupt *interrupt)
{
	kfree(interrupt);
}
