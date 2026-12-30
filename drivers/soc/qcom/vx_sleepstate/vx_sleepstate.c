// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: estado de sueño del procesador para el SEE (sensores) del ADSP.
 *
 * Port de smp2p_sleepstate.c de msm-4.14. El SEE del ADSP de sm6150/sm7150
 * lee el bit 12 de la entrada SMP2P «sleepstate» del APSS: 1 = el
 * procesador está despierto (entregar al momento las muestras «non-wakeup»),
 * 0 = está suspendido (guardarlas en el FIFO). Sin esa entrada (el DTB de
 * 6.18 no la tenía) el SEE no sabe cuándo duerme el procesador: en el sweet,
 * en cuanto se usaban sensores tras desbloquear, el ADSP no volvía a dormir
 * nunca (qcom_stats/adsp congelado, aosd/cxsd = 0), ni con la pantalla
 * apagada ni con el procesador suspendido.
 *
 * El SEE avisa por la entrada de vuelta «sleepstate_see» cuando necesita al
 * procesador; se mantiene despierto 200 ms, como en 4.14.
 */
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/soc/qcom/smem_state.h>
#include <linux/suspend.h>

#define VX_AWAKE_BIT	BIT(12)

struct vx_sleepstate {
	struct qcom_smem_state *state;
	struct wakeup_source *ws;
	struct notifier_block nb;
};

static int vx_sleepstate_pm(struct notifier_block *nb, unsigned long ev,
			    void *unused)
{
	struct vx_sleepstate *s = container_of(nb, struct vx_sleepstate, nb);

	switch (ev) {
	case PM_SUSPEND_PREPARE:
		qcom_smem_state_update_bits(s->state, VX_AWAKE_BIT, 0);
		break;
	case PM_POST_SUSPEND:
		qcom_smem_state_update_bits(s->state, VX_AWAKE_BIT,
					    VX_AWAKE_BIT);
		break;
	}
	return NOTIFY_DONE;
}

static irqreturn_t vx_sleepstate_irq(int irq, void *data)
{
	struct vx_sleepstate *s = data;

	pm_wakeup_ws_event(s->ws, 200, true);
	return IRQ_HANDLED;
}

static int vx_sleepstate_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct vx_sleepstate *s;
	unsigned int bit;
	int irq, ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;

	s->state = devm_qcom_smem_state_get(dev, NULL, &bit);
	if (IS_ERR(s->state))
		return dev_err_probe(dev, PTR_ERR(s->state), "smem-state\n");

	s->ws = wakeup_source_register(dev, "vx-sleepstate");
	if (!s->ws)
		return -ENOMEM;

	qcom_smem_state_update_bits(s->state, VX_AWAKE_BIT, VX_AWAKE_BIT);

	s->nb.notifier_call = vx_sleepstate_pm;
	ret = register_pm_notifier(&s->nb);
	if (ret)
		goto err_ws;

	irq = platform_get_irq_byname_optional(pdev, "smp2p-sleepstate-in");
	if (irq > 0) {
		ret = devm_request_threaded_irq(dev, irq, NULL,
						vx_sleepstate_irq,
						IRQF_ONESHOT |
						IRQF_TRIGGER_RISING,
						"vx_sleepstate", s);
		if (ret)
			dev_warn(dev, "sin IRQ de vuelta: %d\n", ret);
		else
			enable_irq_wake(irq);
	}

	platform_set_drvdata(pdev, s);
	dev_info(dev, "sweet sleepstate: SEE informado (bit 12 = despierto)%s\n",
		 irq > 0 ? ", con aviso de vuelta" : "");
	return 0;

err_ws:
	wakeup_source_unregister(s->ws);
	return ret;
}

static void vx_sleepstate_remove(struct platform_device *pdev)
{
	struct vx_sleepstate *s = platform_get_drvdata(pdev);

	unregister_pm_notifier(&s->nb);
	wakeup_source_unregister(s->ws);
}

static const struct of_device_id vx_sleepstate_of[] = {
	{ .compatible = "vortex,smp2p-sleepstate" },
	{ .compatible = "qcom,smp2p-sleepstate" },
	{ }
};
MODULE_DEVICE_TABLE(of, vx_sleepstate_of);

static struct platform_driver vx_sleepstate_driver = {
	.probe = vx_sleepstate_probe,
	.remove = vx_sleepstate_remove,
	.driver = {
		.name = "vx-sleepstate",
		.of_match_table = vx_sleepstate_of,
	},
};
module_platform_driver(vx_sleepstate_driver);

MODULE_DESCRIPTION("sweet: estado de sueño del APSS para el SEE del ADSP");
MODULE_LICENSE("GPL");
