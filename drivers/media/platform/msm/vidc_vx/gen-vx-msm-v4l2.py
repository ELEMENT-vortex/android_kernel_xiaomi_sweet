#!/usr/bin/env python3
"""Genera vx_msm_v4l2.h: añadidos de Qualcomm a v4l2-controls.h y videodev2.h
de msm-4.14 que no existen en 6.18 (mismos valores: los usa la HAL del vendor)."""
import re, sys
c414, v414, c618, v618, out = sys.argv[1:6]
new = open(c618).read() + open(v618).read()
def defined(n): return re.search(r'(#define\s+%s\b|\b%s\s*[=,}])' % (n, n), new) is not None
def enum_tag_exists(t): return re.search(r'enum\s+%s\s*\{' % t, new) is not None
def items(text):
    lines = text.split('\n'); i = 0
    while i < len(lines):
        l = lines[i]
        if l.startswith('#define'):
            blk = [l]
            while blk[-1].rstrip().endswith('\\'): i += 1; blk.append(lines[i])
            yield ('def', '\n'.join(blk))
        elif re.match(r'enum\s+\w+\s*\{', l):
            blk = [l]
            while '};' not in blk[-1]: i += 1; blk.append(lines[i])
            yield ('enum', '\n'.join(blk))
        i += 1
KCOMPAT = None
o = ['/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */',
     '/* sweet vidc_vx: generado por gen-vx-msm-v4l2.py desde msm-4.14 (sweet). */',
     '#ifndef _VX_MSM_V4L2_H', '#define _VX_MSM_V4L2_H', '#include <linux/videodev2.h>', '']
ctrl = open(c414).read()
a = ctrl.index('/*  MPEG-class control IDs specific to the msm_vidc driver */')
b = ctrl.index('/*  MPEG-class control IDs specific to the CX2341x driver')  if '/*  MPEG-class control IDs specific to the CX2341x driver' in ctrl[a:] else None
seg = ctrl[a:]
# fin del bloque: última línea con VIDC/MSM antes de otra clase estándar
m = re.search(r'\n/\*\s+Camera class control IDs', seg)
seg = seg[:m.start()] if m else seg
nd = ne = 0
for kind, blk in items(seg):
    if kind == 'def':
        mm0 = re.match(r'#define\s+(\w+)', blk)
        if not mm0: continue
        n = mm0.group(1)
        if not defined(n): o.append(blk); nd += 1
    else:
        tag = re.match(r'enum\s+(\w+)', blk).group(1)
        if not enum_tag_exists(tag):
            o.append(blk); ne += 1; continue
        val = -1
        for mm in re.finditer(r'(\w+)\s*(?:=\s*([^,}\n]+))?\s*[,}\n]', blk[blk.index('{')+1:]):
            n, v = mm.group(1), mm.group(2)
            if not n.startswith('V4L2'): continue
            val = eval(v.strip(), {}) if v else val + 1
            if not defined(n): o.append('#define %s %d' % (n, val)); nd += 1
vd = open(v414).read()
for kind, blk in items(vd):
    if kind != 'def':
        continue
    mm0 = re.match(r'#define\s+(\w+)', blk)
    if not mm0:
        continue
    n = mm0.group(1)
    if re.match(r'V4L2_|BASE_VIDIOC', n) and re.search(r'QCOM|MSM|VIDC|UBWC|TP10|P010|NV12_512|HEVC_HYBRID|TME|SDE_|_VENUS|EXTRADATA|DATA_CORRUPT|PRIVATE_VIDEO', n) and not defined(n):
        o.append(blk); nd += 1
# Valores de enums estándar que Qualcomm amplió/renumeró en 4.14 (la HAL usa estos).
# Alias antiguos que 6.18 solo exporta a espacio de usuario (#ifndef __KERNEL__)
c6 = open(c618).read()
k = c6.rfind('#ifndef __KERNEL__')
o += ['', '/* alias de compatibilidad de 6.18 (solo usuario) */']
for mm in re.finditer(r'^#define\s+(\w+)\s+(.+)$', c6[k:], re.M):
    o.append('#ifndef %s\n#define %s %s\n#endif' % (mm.group(1), mm.group(1), mm.group(2).strip()))
o += ['', '/* enums estándar ampliados por msm-4.14 */',
      '#define V4L2_MPEG_VIDEO_BITRATE_MODE_MBR 2',
      '#define V4L2_MPEG_VIDEO_BITRATE_MODE_RC_OFF 3',
      '#define V4L2_MPEG_VIDEO_BITRATE_MODE_CBR_VFR 4',
      '#define V4L2_MPEG_VIDEO_BITRATE_MODE_MBR_VFR 5',
      '#define VX_V4L2_MPEG_VIDEO_BITRATE_MODE_CQ 6',
      '#define V4L2_MPEG_VIDEO_H264_LEVEL_UNKNOWN 18',
      '#define VX_V4L2_MPEG_VIDEO_H264_LEVEL_6_1 19',
      '#define VX_V4L2_MPEG_VIDEO_H264_LEVEL_6_2 20',
      '#define V4L2_MPEG_VIDEO_MULTI_SICE_MODE_MAX_MB 1',
      '#define V4L2_MPEG_VIDEO_MULTI_SICE_MODE_MAX_BYTES 2',
      "#define V4L2_PIX_FMT_CVP v4l2_fourcc('C', 'V', 'P', '0')"]
o += ['', '#endif', '']
open(out, 'w').write('\n'.join(o))
print('defines', nd, 'enums', ne)
