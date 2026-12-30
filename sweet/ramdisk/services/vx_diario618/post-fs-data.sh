#!/system/bin/sh
# Módulos que se pueden cargar pronto. icc-bwmon NO: al enlazar libera el voto
# máximo de arranque de los buses (sync_state) y, si pantalla/GPU/qseecom aún
# no votan, el teléfono se cuelga antes de la animación (boot16, 13/12/2026).
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
D=${0%/*}; L=/data/local/tmp/vx_diario.log
for m in qcom_stats zsmalloc zram; do
  grep -q "^$m " /proc/modules && continue
  insmod $D/$m.ko && echo "$(date +%T) insmod $m OK" >> $L || echo "$(date +%T) insmod $m FALLO" >> $L
done
# zram: lz4 al guardar y zstd de segunda para lo que lleve rato quieto (lo lanza
# service.sh). Hay que elegirlos antes de que alguien fije el tamaño, sea la ROM
# o nosotros: después el kernel ya no deja cambiarlos.
Z=/sys/block/zram0
if [ -e $Z/disksize ] && [ "$(cat $Z/disksize)" = 0 ]; then
  echo lz4 > $Z/comp_algorithm
  [ -e /data/adb/vortex/sin-zstd ] || echo "algo=zstd priority=1" > $Z/recomp_algorithm
  echo "$(date +%T) zram: $(cat $Z/comp_algorithm) | $(cat $Z/recomp_algorithm)" >> $L
fi
