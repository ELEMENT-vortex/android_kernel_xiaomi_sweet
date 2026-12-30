#!/system/bin/sh
# sweet: carga msm_vidc_vx (Venus) antes de que arranque la clase hal,
# para que vendor.qti.media.c2 encuentre /dev/video32..34 al iniciar.
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
M=${0%/*}; L=/data/local/tmp/vx-video.log
ls -d /proc/device-tree/soc/qcom,vidc* > /dev/null 2>&1 || { echo "$(date '+%T') sin nodo qcom,vidc en el DT" >> $L; exit 0; }
# Firmware de Venus (PAS 9) en /dev/vxfw: la HAL lo pide al abrir el códec,
# antes de los service.sh que fijan esa ruta, así que se fija aquí también.
mkdir -p /dev/vxfw
cp /vendor/firmware_mnt/image/venus.* /dev/vxfw/ 2>> $L
chmod -R 755 /dev/vxfw
chcon -R u:object_r:vendor_firmware_file:s0 /dev/vxfw
echo -n /dev/vxfw > /sys/module/firmware_class/parameters/path
# La HAL c2 de QTI (32 bits) muere por SIGSYS con 6.18: su política seccomp de
# 2020 no permite getppid (nr 64 en ARM) ni las variantes time64 de bionic.
# Se monta encima una copia ampliada antes de que arranque la clase hal.
POL=/vendor/etc/seccomp_policy/codec2.vendor.base.policy
if [ -f $M/codec2.vendor.base.policy ] && [ -f $POL ] && ! grep -q 'sweet 6.18' $POL; then
  mkdir -p /dev/vxc2; cp $M/codec2.vendor.base.policy /dev/vxc2/
  chmod 644 /dev/vxc2/codec2.vendor.base.policy
  chcon u:object_r:vendor_configs_file:s0 /dev/vxc2/codec2.vendor.base.policy
  mount -o bind /dev/vxc2/codec2.vendor.base.policy $POL 2>> $L
fi
# Codec2 con el ION de sweet (no dma-heaps): la HAL QC2 de 32 bits solo
# reserva sus búferes con ION, y el AAC ya funciona con él.
# vx_camara618 lo pone a 1 antes (orden alfabético): aquí se deja en 0.
RP=$(command -v resetprop || echo setprop)
$RP debug.c2.use_dmabufheaps 0
# Sin registros ni volcados de depuración de QC2 (vendor.qc2.log.msg 0xff
# volcaba cada búfer a /data/vendor/media/qc2 y llenaba logcat).
if grep -q '^msm_vidc_vx ' /proc/modules; then r=ya; else insmod $M/msm_vidc_vx.ko 2>> $L; r=$?; fi
echo "$(date '+%T') seccomp=$(grep -c 'sweet 6.18' $POL) insmod=$r $(ls /dev/video3* 2>/dev/null | tr '\n' ' ')" >> $L
