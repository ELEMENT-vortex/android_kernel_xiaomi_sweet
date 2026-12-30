#!/system/bin/sh
# sweet 6.18: cámara Spectra (driver de msm-4.14 portado como msm_cam_vx.ko).
# Se carga en post-fs-data, antes de class_start hal, para que el proveedor
# CamX encuentre /dev/video0 al arrancar. Solo si el DT trae los nodos de
# cámara (dts/sweet-camera.dtso): sin ellos el módulo no tiene nada que enlazar.
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
M=${0%/*}; L=/data/local/tmp/vx-camara.log
if [ ! -e /proc/device-tree/soc/qcom,cam-req-mgr ]; then
  echo "$(date '+%T') sin nodos de cámara en el DT; no se carga" >> $L
  exit 0
fi
# Grabación: Codec2 usa /dev/ion si existe, y el ION de compatibilidad de 6.18
# no le asigna búferes (EOPNOTSUPP, falla el codificador AAC): dma-heaps.
# setprop basta: debug.* no es de solo lectura.
RP=$(command -v resetprop || echo setprop)
$RP debug.c2.use_dmabufheaps 1
# El ICP pide CAMERA_ICP.elf cada vez que arranca el proveedor de cámara. El
# kernel empieza con firmware_class.path=/vendor/firmware, pero vx_wifi618 lo
# cambia a /dev/vxfw: si el fichero no está ahí, tras cualquier reinicio del
# proveedor (p. ej. SIGPIPE al cortar «dumpsys media.camera») el ICP no carga
# y todas las cámaras quedan en -38 hasta reiniciar el teléfono. A estas alturas
# /dev/vxfw aún no existe: se crea aquí.
mkdir -p /dev/vxfw
cp /vendor/firmware/CAMERA_ICP.elf /dev/vxfw/ 2>> $L
chmod 755 /dev/vxfw /dev/vxfw/CAMERA_ICP.elf
chcon u:object_r:vendor_firmware_file:s0 /dev/vxfw/CAMERA_ICP.elf
# Flash LED de la PM6150L (leds-qcom-flash de mainline, dts/sweet-flash.dtso):
# antes que la cámara, que lo busca en el probe de cam_flash (propiedad leds).
f=-
if [ -e /proc/device-tree/soc/qcom,camera-flash-0/leds ]; then
  if grep -q '^vx_qcom_flash ' /proc/modules; then f=ya; elif [ ! -f $M/vx_qcom_flash.ko ]; then f=integrado; else insmod $M/vx_qcom_flash.ko 2>> $L; f=$?; fi
fi
if grep -q '^msm_cam_vx ' /proc/modules; then r=ya; else insmod $M/msm_cam_vx.ko 2>> $L; r=$?; fi
echo "$(date '+%T') insmod=$r flash=$f video0=$([ -e /dev/video0 ] && echo sí || echo no)" >> $L
