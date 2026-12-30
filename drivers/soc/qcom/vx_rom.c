// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: mismo kernel para AOSP y para MIUI/HyperOS. Lo que solo entiende
 * MIUI (nodos de pantalla y de batería de Xiaomi, medidas del panel en
 * décimas) se activa con «vortex.miui=1» en la cmdline.
 */
#include <linux/array_size.h>
#include <linux/cache.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/printk.h>
#include <linux/soc/qcom/vx_rom.h>
#include <linux/string.h>
#include <linux/sysfs.h>

bool vx_rom_miui __ro_after_init;
EXPORT_SYMBOL_GPL(vx_rom_miui);

char vx_rom_oled_wp[20] __ro_after_init;
EXPORT_SYMBOL_GPL(vx_rom_oled_wp);

static int __init vx_rom_miui_setup(char *s)
{
	if (!s || kstrtobool(s, &vx_rom_miui))
		return -EINVAL;
	if (vx_rom_miui)
		pr_info("sweet: modo MIUI\n");
	return 0;
}
early_param("vortex.miui", vx_rom_miui_setup);

static int __init vx_rom_oled_wp_setup(char *s)
{
	if (s)
		strscpy(vx_rom_oled_wp, s, sizeof(vx_rom_oled_wp));
	return 0;
}
early_param("androidboot.oled_wp", vx_rom_oled_wp_setup);

/*
 * msm_drm es un módulo que se carga con insmod, y así no recibe los
 * «msm_drm.*» de la cmdline. El bootloader pone aquí el panel que hay:
 * «dsi_k6_38_0c_0a_fhd_dsc_video_display:».
 */
char vx_rom_panel[64] __ro_after_init;
EXPORT_SYMBOL_GPL(vx_rom_panel);

static int __init vx_rom_panel_setup(char *s)
{
	if (s) {
		strscpy(vx_rom_panel, s, sizeof(vx_rom_panel));
		vx_rom_panel[strcspn(vx_rom_panel, ":")] = '\0';
	}
	return 0;
}
early_param("msm_drm.dsi_display0", vx_rom_panel_setup);

/*
 * La HAL térmica de MIUI busca los sensores del procesador con los nombres del
 * 4.14. Solo se cambia lo que se lee en «type»: dentro del kernel siguen con el
 * suyo (vx_frio y vx_thermal_msg los buscan así).
 */
const char *vx_rom_zona(const char *type)
{
	static const char * const n[][2] = {
		{ "cpu0-thermal", "cpu-0-0-usr" }, { "cpu1-thermal", "cpu-0-1-usr" },
		{ "cpu2-thermal", "cpu-0-2-usr" }, { "cpu3-thermal", "cpu-0-3-usr" },
		{ "cpu4-thermal", "cpu-0-4-usr" }, { "cpu5-thermal", "cpu-0-5-usr" },
		{ "cpu6-thermal", "cpu-1-0-usr" }, { "cpu7-thermal", "cpu-1-1-usr" },
		{ "cpu8-thermal", "cpu-1-2-usr" }, { "cpu9-thermal", "cpu-1-3-usr" },
		{ "cpuss0-thermal", "cpuss-0-usr" }, { "cpuss1-thermal", "cpuss-1-usr" },
		{ "gpuss0-thermal", "gpuss-0-usr" }, { "gpuss1-thermal", "gpuss-1-usr" },
		{ "aoss0-thermal", "aoss-0-usr" }, { "aoss1-thermal", "aoss-1-usr" },
		{ "cwlan-thermal", "cwlan-usr" }, { "audio-thermal", "audio-usr" },
		{ "ddr-thermal", "ddr-usr" }, { "q6-hvx-thermal", "q6-hvx-usr" },
		{ "camera-thermal", "camera-usr" }, { "mdm-core-thermal", "mdm-core-usr" },
		{ "mdm-dsp-thermal", "mdm-dsp-usr" }, { "npu-thermal", "npu-usr" },
		{ "video-thermal", "video-usr" },
	};
	int i;

	if (!vx_rom_miui)
		return type;
	for (i = 0; i < ARRAY_SIZE(n); i++)
		if (!strcmp(type, n[i][0]))
			return n[i][1];
	return type;
}

/*
 * El servicio térmico de los vendor AOSP espera a /sys/kernel/boot_adsp/boot
 * (en el 4.14 lo crea adsp-loader.c) y sin él cada arranque pierde 5 s. Aquí al
 * ADSP lo arranca remoteproc: escribir no hace nada. «ssr» no se crea, porque
 * en el 4.14 lo reinicia.
 */
static ssize_t boot_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t n)
{
	return n;
}
static struct kobj_attribute vx_boot_adsp = __ATTR_WO(boot);

static int __init vx_rom_boot_adsp(void)
{
	struct kobject *k = kobject_create_and_add("boot_adsp", kernel_kobj);

	if (!k)
		return -ENOMEM;
	if (sysfs_create_file(k, &vx_boot_adsp.attr)) {
		kobject_put(k);
		return -ENOMEM;
	}
	return 0;
}
late_initcall(vx_rom_boot_adsp);
