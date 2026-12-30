// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: límites térmicos del módem y del ADSP por QMI (qmi_cooling del 4.14).
 *
 * El firmware ofrece el servicio TMD (0x18) con una lista de limitadores: «pa»
 * (potencia de emisión), «modem» (velocidad), corriente, etc. Cada hijo del nodo
 * del DT sale como dispositivo de enfriamiento con el nombre del 4.14
 * (modem_pa, modem_proc...), que es el que mueve mi_thermald.
 *
 * «cpuv_restriction_cold» no enfría: pide al firmware que no baje tanto la
 * tensión con frío. Va al revés que el resto y lo maneja vx_frio.
 */
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/soc/qcom/qmi.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#include "vx_tmd.h"

#define TMD_SERVICIO		0x18
#define TMD_VERSION		1
#define TMD_LISTA		0x20
#define TMD_PONER		0x21
#define TMD_ESPERA		msecs_to_jiffies(500)
#define TMD_NOMBRE		32
#define TMD_MAX			32
#define TMD_LISTA_LEN		1099
#define TMD_PONER_LEN		40

struct tmd_id {
	char nombre[TMD_NOMBRE + 1];
};

struct tmd_elem {
	struct tmd_id id;
	u8 max;
};

struct tmd_lista_req {
	char nada;
};

struct tmd_lista_resp {
	struct qmi_response_type_v01 resp;
	u8 hay;
	u32 n;
	struct tmd_elem e[TMD_MAX];
};

struct tmd_poner_req {
	struct tmd_id id;
	u8 nivel;
};

struct tmd_poner_resp {
	struct qmi_response_type_v01 resp;
};

#define EI_FIN { .data_type = QMI_EOTI, .array_type = NO_ARRAY, .tlv_type = QMI_COMMON_TLV_TYPE }

static const struct qmi_elem_info tmd_id_ei[] = {
	{
		.data_type = QMI_STRING, .elem_len = TMD_NOMBRE + 1, .elem_size = sizeof(char),
		.array_type = NO_ARRAY, .tlv_type = 0, .offset = offsetof(struct tmd_id, nombre),
	},
	EI_FIN
};

static const struct qmi_elem_info tmd_elem_ei[] = {
	{
		.data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct tmd_id),
		.array_type = NO_ARRAY, .tlv_type = 0, .offset = offsetof(struct tmd_elem, id),
		.ei_array = tmd_id_ei,
	}, {
		.data_type = QMI_UNSIGNED_1_BYTE, .elem_len = 1, .elem_size = sizeof(u8),
		.array_type = NO_ARRAY, .tlv_type = 0, .offset = offsetof(struct tmd_elem, max),
	},
	EI_FIN
};

static const struct qmi_elem_info tmd_lista_req_ei[] = { EI_FIN };

static const struct qmi_elem_info tmd_lista_resp_ei[] = {
	{
		.data_type = QMI_STRUCT, .elem_len = 1,
		.elem_size = sizeof(struct qmi_response_type_v01),
		.array_type = NO_ARRAY, .tlv_type = 0x02,
		.offset = offsetof(struct tmd_lista_resp, resp),
		.ei_array = qmi_response_type_v01_ei,
	}, {
		.data_type = QMI_OPT_FLAG, .elem_len = 1, .elem_size = sizeof(u8),
		.array_type = NO_ARRAY, .tlv_type = 0x10,
		.offset = offsetof(struct tmd_lista_resp, hay),
	}, {
		.data_type = QMI_DATA_LEN, .elem_len = 1, .elem_size = sizeof(u8),
		.array_type = NO_ARRAY, .tlv_type = 0x10,
		.offset = offsetof(struct tmd_lista_resp, n),
	}, {
		.data_type = QMI_STRUCT, .elem_len = TMD_MAX, .elem_size = sizeof(struct tmd_elem),
		.array_type = VAR_LEN_ARRAY, .tlv_type = 0x10,
		.offset = offsetof(struct tmd_lista_resp, e), .ei_array = tmd_elem_ei,
	},
	EI_FIN
};

static const struct qmi_elem_info tmd_poner_req_ei[] = {
	{
		.data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct tmd_id),
		.array_type = NO_ARRAY, .tlv_type = 0x01,
		.offset = offsetof(struct tmd_poner_req, id), .ei_array = tmd_id_ei,
	}, {
		.data_type = QMI_UNSIGNED_1_BYTE, .elem_len = 1, .elem_size = sizeof(u8),
		.array_type = NO_ARRAY, .tlv_type = 0x02,
		.offset = offsetof(struct tmd_poner_req, nivel),
	},
	EI_FIN
};

static const struct qmi_elem_info tmd_poner_resp_ei[] = {
	{
		.data_type = QMI_STRUCT, .elem_len = 1,
		.elem_size = sizeof(struct qmi_response_type_v01),
		.array_type = NO_ARRAY, .tlv_type = 0x02,
		.offset = offsetof(struct tmd_poner_resp, resp),
		.ei_array = qmi_response_type_v01_ei,
	},
	EI_FIN
};

struct vx_tmd_inst;

struct vx_tmd_dev {
	struct list_head nodo;
	struct vx_tmd_inst *inst;
	struct device_node *np;
	const char *cdev_nombre;	/* modem_pa */
	const char *qmi_nombre;		/* pa */
	struct thermal_cooling_device *cdev;
	bool frio;			/* cpuv_restriction_cold */
	bool ofrecido;			/* está en la lista del firmware */
	unsigned int max, nivel;
};

struct vx_tmd_inst {
	struct list_head nodo;
	struct device *dev;
	const char *nombre;
	struct qmi_handle qmi;
	struct sockaddr_qrtr sq;
	struct mutex lock;
	struct work_struct work;
	struct list_head devs;
	bool conectado;
};

static LIST_HEAD(vx_tmd_insts);
static DEFINE_MUTEX(vx_tmd_lock);
static bool vx_tmd_hace_frio;

/* Con inst->lock cogido. */
static int vx_tmd_mandar(struct vx_tmd_dev *d)
{
	struct tmd_poner_resp resp = {};
	struct tmd_poner_req req = { .nivel = d->nivel };
	struct qmi_txn txn;
	int rc;

	strscpy(req.id.nombre, d->qmi_nombre);
	rc = qmi_txn_init(&d->inst->qmi, &txn, tmd_poner_resp_ei, &resp);
	if (rc < 0)
		return rc;
	rc = qmi_send_request(&d->inst->qmi, &d->inst->sq, &txn, TMD_PONER, TMD_PONER_LEN,
			      tmd_poner_req_ei, &req);
	if (rc < 0) {
		qmi_txn_cancel(&txn);
		return rc;
	}
	rc = qmi_txn_wait(&txn, TMD_ESPERA);
	if (rc < 0)
		return rc;
	if (resp.resp.result != QMI_RESULT_SUCCESS_V01)
		return -EREMOTEIO;
	return 0;
}

static int vx_tmd_poner(struct vx_tmd_dev *d, unsigned int nivel)
{
	struct vx_tmd_inst *i = d->inst;
	int rc = 0;

	mutex_lock(&i->lock);
	if (d->nivel != nivel) {
		/* aunque falle se recuerda: se repite al volver el servicio */
		d->nivel = nivel;
		if (i->conectado && d->ofrecido) {
			rc = vx_tmd_mandar(d);
			dev_info_ratelimited(i->dev, "sweet TMD: %s nivel %u/%u%s\n",
					     d->cdev_nombre, nivel, d->max,
					     rc ? " (falla)" : "");
		}
	}
	mutex_unlock(&i->lock);
	return rc;
}

static int vx_tmd_max(struct thermal_cooling_device *c, unsigned long *e)
{
	struct vx_tmd_dev *d = c->devdata;

	*e = d->max;
	return 0;
}

static int vx_tmd_cur(struct thermal_cooling_device *c, unsigned long *e)
{
	struct vx_tmd_dev *d = c->devdata;

	*e = d->nivel;
	return 0;
}

static int vx_tmd_set(struct thermal_cooling_device *c, unsigned long e)
{
	struct vx_tmd_dev *d = c->devdata;

	return vx_tmd_poner(d, min_t(unsigned long, e, d->max));
}

static const struct thermal_cooling_device_ops vx_tmd_ops = {
	.get_max_state = vx_tmd_max,
	.get_cur_state = vx_tmd_cur,
	.set_cur_state = vx_tmd_set,
};

/* El servicio acaba de aparecer (arranque o reinicio del módem). */
static void vx_tmd_work(struct work_struct *w)
{
	struct vx_tmd_inst *i = container_of(w, struct vx_tmd_inst, work);
	struct tmd_lista_resp *resp __free(kfree) = kzalloc(sizeof(*resp), GFP_KERNEL);
	struct tmd_lista_req req = {};
	struct vx_tmd_dev *d;
	struct qmi_txn txn;
	unsigned int k;
	int rc;

	if (!resp)
		return;
	mutex_lock(&i->lock);
	rc = qmi_txn_init(&i->qmi, &txn, tmd_lista_resp_ei, resp);
	if (rc < 0)
		goto fuera;
	rc = qmi_send_request(&i->qmi, &i->sq, &txn, TMD_LISTA, TMD_LISTA_LEN,
			      tmd_lista_req_ei, &req);
	if (rc < 0) {
		qmi_txn_cancel(&txn);
		goto fuera;
	}
	rc = qmi_txn_wait(&txn, TMD_ESPERA);
	if (!rc && resp->resp.result != QMI_RESULT_SUCCESS_V01)
		rc = -EREMOTEIO;
	if (rc < 0)
		goto fuera;

	i->conectado = true;
	resp->n = min_t(u32, resp->n, TMD_MAX);
	list_for_each_entry(d, &i->devs, nodo) {
		d->ofrecido = false;
		for (k = 0; k < resp->n; k++) {
			if (strcasecmp(d->qmi_nombre, resp->e[k].id.nombre))
				continue;
			d->ofrecido = true;
			d->max = resp->e[k].max;
			break;
		}
		if (!d->ofrecido)
			continue;
		if (d->frio)
			d->nivel = READ_ONCE(vx_tmd_hace_frio) ? d->max : 0;
		d->nivel = min(d->nivel, d->max);
		if (d->nivel)
			vx_tmd_mandar(d);
	}
fuera:
	mutex_unlock(&i->lock);
	if (rc < 0) {
		dev_warn(i->dev, "sweet TMD: %s no da la lista: %d\n", i->nombre, rc);
		return;
	}
	for (k = 0; k < resp->n; k++)
		dev_info(i->dev, "sweet TMD: %s ofrece %s (0-%u)\n", i->nombre,
			 resp->e[k].id.nombre, resp->e[k].max);

	/* fuera del cerrojo: al registrarlo se llama a get_cur_state/set_cur_state */
	list_for_each_entry(d, &i->devs, nodo) {
		if (!d->ofrecido || d->frio || d->cdev)
			continue;
		d->cdev = thermal_of_cooling_device_register(d->np, d->cdev_nombre, d,
							     &vx_tmd_ops);
		if (IS_ERR(d->cdev)) {
			dev_warn(i->dev, "sweet TMD: %s sin registrar: %ld\n",
				 d->cdev_nombre, PTR_ERR(d->cdev));
			d->cdev = NULL;
		}
	}
}

void vx_tmd_frio(bool frio)
{
	struct vx_tmd_inst *i;
	struct vx_tmd_dev *d;

	WRITE_ONCE(vx_tmd_hace_frio, frio);
	mutex_lock(&vx_tmd_lock);
	list_for_each_entry(i, &vx_tmd_insts, nodo)
		list_for_each_entry(d, &i->devs, nodo)
			if (d->frio)
				vx_tmd_poner(d, frio ? d->max : 0);
	mutex_unlock(&vx_tmd_lock);
}

static int vx_tmd_llega(struct qmi_handle *qmi, struct qmi_service *svc)
{
	struct vx_tmd_inst *i = container_of(qmi, struct vx_tmd_inst, qmi);

	i->sq.sq_family = AF_QIPCRTR;
	i->sq.sq_node = svc->node;
	i->sq.sq_port = svc->port;
	queue_work(system_freezable_wq, &i->work);
	return 0;
}

static void vx_tmd_se_va(struct qmi_handle *qmi, struct qmi_service *svc)
{
	struct vx_tmd_inst *i = container_of(qmi, struct vx_tmd_inst, qmi);

	WRITE_ONCE(i->conectado, false);
}

static const struct qmi_ops vx_tmd_qmi_ops = {
	.new_server = vx_tmd_llega,
	.del_server = vx_tmd_se_va,
};

static int vx_tmd_una(struct device *dev, struct device_node *np)
{
	struct vx_tmd_inst *i;
	struct vx_tmd_dev *d;
	u32 id;
	int rc;

	rc = of_property_read_u32(np, "qcom,instance-id", &id);
	if (rc)
		return rc;
	i = devm_kzalloc(dev, sizeof(*i), GFP_KERNEL);
	if (!i)
		return -ENOMEM;
	i->dev = dev;
	i->nombre = np->name;
	mutex_init(&i->lock);
	INIT_LIST_HEAD(&i->devs);
	INIT_WORK(&i->work, vx_tmd_work);
	for_each_available_child_of_node_scoped(np, h) {
		d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
		if (!d)
			return -ENOMEM;
		rc = of_property_read_string(h, "qcom,qmi-dev-name", &d->qmi_nombre);
		if (rc)
			return rc;
		d->inst = i;
		d->np = of_node_get(h);
		d->cdev_nombre = h->name;
		d->frio = !strcmp(d->qmi_nombre, "cpuv_restriction_cold");
		list_add_tail(&d->nodo, &i->devs);
	}
	rc = qmi_handle_init(&i->qmi, TMD_LISTA_LEN, &vx_tmd_qmi_ops, NULL);
	if (rc < 0)
		return rc;
	mutex_lock(&vx_tmd_lock);
	list_add_tail(&i->nodo, &vx_tmd_insts);
	mutex_unlock(&vx_tmd_lock);
	return qmi_add_lookup(&i->qmi, TMD_SERVICIO, TMD_VERSION, id);
}

static int vx_tmd_probe(struct platform_device *pdev)
{
	int rc;

	for_each_available_child_of_node_scoped(pdev->dev.of_node, np) {
		rc = vx_tmd_una(&pdev->dev, np);
		/* integrado y sin desmontaje: una instancia rota no estorba al resto */
		if (rc < 0)
			dev_err(&pdev->dev, "sweet TMD: %pOFn: %d\n", np, rc);
	}
	return 0;
}

static const struct of_device_id vx_tmd_dt[] = {
	{ .compatible = "vortex,qmi-tmd" },
	{}
};

static struct platform_driver vx_tmd_driver = {
	.probe = vx_tmd_probe,
	.driver = {
		.name = "vx_tmd",
		.of_match_table = vx_tmd_dt,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(vx_tmd_driver);
