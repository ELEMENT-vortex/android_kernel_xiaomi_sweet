/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet: reconocer por sus medidas una capa a la que el HWC le quitó el giro
 * de 90 grados.
 *
 * sdmmagpie no gira en la tubería. Si el HWC no puede usar el rotador, asigna
 * igual la capa a una tubería y el giro se pierde sin aviso: la imagen sale
 * tumbada y deformada. El kernel solo ve el recorte de origen y el destino.
 */
#ifndef _VX_GIRO_H
#define _VX_GIRO_H

enum vx_giro {
	VX_GIRO_NO,	/* el destino conserva la forma del origen, o ninguna */
	VX_GIRO_SI,	/* el destino tiene la forma del origen girado */
	VX_GIRO_DUDA,	/* casi cuadrada: encaja igual girada que sin girar */
};

static inline enum vx_giro vx_giro_capa(u32 sw, u32 sh, u32 dw, u32 dh)
{
	u64 gir_a = (u64)sw * dw, gir_b = (u64)sh * dh;
	u64 rec_a = (u64)sw * dh, rec_b = (u64)sh * dw;
	u64 gir_max = gir_a > gir_b ? gir_a : gir_b;
	u64 rec_max = rec_a > rec_b ? rec_a : rec_b;
	u64 d_gir = gir_a > gir_b ? gir_a - gir_b : gir_b - gir_a;
	u64 d_rec = rec_a > rec_b ? rec_a - rec_b : rec_b - rec_a;

	if (!sw || !sh || !dw || !dh || d_gir * 50 > gir_max)
		return VX_GIRO_NO;
	return d_rec * 20 > rec_max ? VX_GIRO_SI : VX_GIRO_DUDA;
}

#endif
