#!/system/bin/sh
# sweet 6.18: servicios del vendor sin soporte en este kernel que se caen o
# reintentan sin fin. Se detienen (ctl.stop) cada vez que init los arranca,
# hasta 60 s después de boot_completed (class_start los relanza una vez).
#  - vendor.camera-provider-2-4: sin driver de cámara (cam_req_mgr, /dev/video*);
#    no se toca si el DT trae la cámara (vx_camara618 carga msm_cam_vx.ko)
#    CamX aborta en HwEnvironment::GetInstance(); apexd lo cuenta como proceso
#    actualizable que se cae y, si hay una sesión de APEX, revierte y reinicia.
#  - vendor.adsprpcd_audiopd: solo si el DT no trae la memoria del proceso de
#    audio del ADSP (dts/sweet-audiopd.dtso); sin ella reintenta cada ~30 ms.
#    Con ella sirve al DSP los módulos de /vendor/lib/rfsa/adsp (Dolby, Dirac).
#  - vendor.cdsprpcd: el CDSP no arranca en 6.18 (solo adsp y modem en
#    remoteproc); falla al abrir el dominio 3 y lo reintenta cada 100 ms sin
#    salir: ~15 % de un núcleo siempre, también con la pantalla apagada.
#  - vendor.dataqti: sale con 255 cada 10 s y init lo marca como proceso
#    actualizable que se cae («exited 4 times in 4 minutes»). Los datos
#    móviles funcionan sin él.
#  - vendor.qrtr-ns: el servidor de nombres QRTR ya está dentro del kernel 6.18
#    (net/qrtr/ns.c); el de vendor no puede atar el puerto 53 y sale con 1.
#  - vendor.hvdcp_opti: ver abajo.
# msm_irqbalance necesita /sys/devices/system/cpu/cpu0/rq-stats/def_timer_ms
# (rq_stats de 4.14): lo da vx_rqstats.ko.
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
L=/data/local/tmp/vx-servicios.log
SVC="vendor.cdsprpcd vendor.dataqti vendor.qrtr-ns"
[ -e /proc/device-tree/soc/remoteproc@62400000/glink-edge/fastrpc/memory-region ] ||
  SVC="vendor.adsprpcd_audiopd $SVC"
# hvdcp_opti da por hecho que existe power_supply/main (el smb5 del 4.14). Sin él
# crea un hilo con la dirección 0 y se cae; en HyperOS init lo relanza sin fin
# La carga rápida ya la lleva el kernel.
[ -d /sys/class/power_supply/main ] || SVC="$SVC vendor.hvdcp_opti"
M=${0%/*}
# vx_rqstats y vx_smbx: integrados en el kernel desde r296; solo si viene el .ko.
grep -q '^vx_rqstats ' /proc/modules || { [ -f $M/vx_rqstats.ko ] && insmod $M/vx_rqstats.ko 2>> $L; }
# Cargador SMB5 de la PM6150 (qcom_smbx con la serie smb5, vx_smbx.ko): solo
# si el DT trae el nodo (dts/sweet-carga.dtso). Límites en el DT: 1,5 A y 4,40 V.
if [ -d /proc/device-tree/soc/spmi@c440000/pmic@0/charger@1000 ]; then
  grep -q '^vx_smbx ' /proc/modules || { [ -f $M/vx_smbx.ko ] && insmod $M/vx_smbx.ko 2>> $L; }
fi
# NFC NXP: nq-nci de 4.14 portado (vx_nqnci.ko) crea /dev/nq-nci para el HAL del
# vendor. El nodo nfc@28 del DT está desactivado: el módulo crea el cliente I2C.
# Sin chip, la comprobación falla y no se crea nada. touch /data/adb/vx_sin_nfc: no cargarlo.
if [ -d /proc/device-tree/soc/geniqup@8c0000/i2c@888000/nfc@28 ] && [ ! -e /data/adb/vx_sin_nfc ]; then
  grep -q '^vx_nqnci ' /proc/modules || { [ -f $M/vx_nqnci.ko ] && insmod $M/vx_nqnci.ko 2>> $L; }
fi
# Emisor de infrarrojos: ir-spi de Linux (ir-spi.ko) sobre spi@a88000 (QUP SE8, el
# irled@0 del dtbo de RR añadido al DT). Crea /dev/lirc0 para el HAL del vendor.
if [ -d /proc/device-tree/soc/geniqup@ac0000/spi@a88000/irled@0 ]; then
  grep -q '^ir_spi ' /proc/modules || { [ -f $M/ir-spi.ko ] && insmod $M/ir-spi.ko 2>> $L; }
fi
# Etiquetas SELinux de sysfs: la política del vendor las da por genfscon con los
# nombres de nodo del 4.14 (5000000.qcom,kgsl-3d0, …:vadc@3100); en 6.18 son
# 5000000.gpu y adc@3100 y quedan «sysfs». Aquí, antes de class_start hal, para
# que thermal-engine lea las frecuencias de la GPU (lo hace una vez, al iniciar),
# el power HAL escriba min/max_freq y la HAL de sensores lea los ADC del PMIC.
# service.sh lo repite más tarde por si la KGSL aún no estaba.
K=/sys/class/kgsl/kgsl-3d0
if [ -d $K ]; then
  R=$(readlink -f $K)
  chcon -R u:object_r:vendor_sysfs_kgsl:s0 "$R" "$(readlink -f $K/devfreq)" 2>> $L
  chcon u:object_r:vendor_sysfs_kgsl_shell:s0 "$R/perfcounter" 2>> $L
  # Las tres que pueden leer las aplicaciones (juegos y motores miran el modelo
  # de GPU); con la etiqueta general salía «Failed to open gpu_model»
  for i in gpu_model gpuclk max_gpuclk; do chcon u:object_r:vendor_sysfs_kgsl_$i:s0 "$R/$i" 2>> $L; done
fi
for d in /sys/bus/iio/devices/iio:device*; do
  [ -e "$d" ] && chcon -R u:object_r:vendor_sysfs_iio:s0 "$(readlink -f $d)" 2>> $L
done
# Límite de carga: el HAL de salud de Lineage (vendor.lineage.health) espera sin
# fin hasta poder escribir (como system) en battery_charging_enabled,
# charging_enabled o input_suspend, y system_server lo espera a él: el vigilante
# de Android reinicia el sistema en bucle en la animación. RR da input_suspend a
# system en su ueventd.rc; PixelOS solo da charging_enabled (que en AOSP no
# existe aquí). Se da aquí para cualquier ROM, con la etiqueta que su política
# deja escribir al HAL (la de la batería del 4.14).
f="$(readlink -f /sys/class/power_supply/battery)/input_suspend"
if [ -e "$f" ]; then
  chown system:system "$f" 2>> $L; chmod 0660 "$f" 2>> $L
  chcon u:object_r:vendor_sysfs_battery_supply:s0 "$f" 2>> $L ||
    chcon u:object_r:sysfs_battery_supply:s0 "$f" 2>> $L
fi
# Pantalla: brillo máximo y antiparpadeo (LiveDisplay) y brillo de la pantalla
# siempre encendida. La ROM les da la etiqueta por el nombre del 4.14, que aquí es
# un enlace: restorecon no lo sigue y quedan «sysfs». Se usa la que declare la ROM.
H=/sys/devices/platform/soc/soc:qcom,dsi-display
for n in hbm:sysfs_hbm anti_flicker:sysfs_anti_flicker doze_mode:sysfs_doze; do
  f=$H/${n%:*}; [ -e $f ] || continue
  e=$(cat /vendor/etc/selinux/vendor_file_contexts /system_ext/etc/selinux/system_ext_file_contexts \
      /odm/etc/selinux/odm_file_contexts 2>/dev/null | awk -v f=$f '$1 == f { print $NF; exit }')
  chown system:system $f; chmod 0660 $f; chcon "${e:-u:object_r:${n#*:}:s0}" $f 2>> $L
done
# Batería, medidor y USB con las etiquetas que la política de la ROM les da por la
# ruta del 4.14 (aquí la ruta es otra y quedan «sysfs»). En los ports de ColorOS el
# sistema no podía leer la salud, la capacidad máxima ni si hay cargador; en MIUI,
# mi_thermald y la HAL de carga. Si la ROM no tiene ese tipo, se quedan igual.
P="-maxdepth 1"; grep -q 'vortex.miui=1' /proc/cmdline && P= # MIUI: también sus subcarpetas
for n in battery:vendor_sysfs_battery_supply bms:vendor_sysfs_battery_supply usb:vendor_sysfs_usb_supply; do
  d=/sys/class/power_supply/${n%:*}; [ -e $d ] || continue
  find "$(readlink -f $d)" $P -type f -exec chcon u:object_r:${n#*:}:s0 {} + 2>> $L
done
[ -e /dev/video0 ] || [ -e /proc/device-tree/soc/qcom,cam-req-mgr ] || SVC="$SVC vendor.camera-provider-2-4"
# Frecuencia mínima de CPU: el HAL de energía (libperfmgr) deja como mínimo
# 576 MHz (pequeños) / 652,8 MHz (grandes) según /vendor/etc/powerhint.json.
# Copia con mínimo 300 MHz montada encima (solo en memoria) y se reinicia el HAL,
# que arranca antes que este script. Para dejar el de la ROM:
#   touch /data/adb/vortex/min-rom
PH=/vendor/etc/powerhint.json
# Refuerzo de CPU al tocar la pantalla: crDroid 13.2 deja las apps solo en schedtune
# y lo pide ahí (40 % al tocar, 10 % el resto). El kernel guarda ese valor y solo lo
# aplica si se le dice, para no gastar más en las ROM que no lo piden.
# Para dejarlo apagado: touch /data/adb/vortex/sin-refuerzo
RF=/sys/module/vortex_schedtune/parameters/aplicar
if [ -e $RF ] && [ ! -e /data/adb/vortex/sin-refuerzo ] && grep -q '/schedtune\.boost"' $PH 2>/dev/null; then
  echo 1 > $RF && echo "$(date '+%T') refuerzo de CPU de schedtune encendido" >> $L
fi
# powerhint-618.json: para el powerhint de la ROM conocida (sha 1e536f7a…)
# quita los nodos que en 6.18 no existen o fallan (devfreq L3/LLCC/DDR, force_*_on,
# double_tap), añade UCLAMP de top-app en INTERACTION/LAUNCH y ADPF (impulso por
# fotograma de HWUI/SurfaceFlinger). Con otro powerhint se usa el ajuste de abajo.
PH_SHA=1e536f7ac176617e72692bbde9fd267cf39865d414252060e947fd348602a448
if [ -f $PH ] && [ ! -e /data/adb/vortex/min-rom ] && grep -q 'ClusterMinFreq"' $PH; then
  if [ -f $M/powerhint-618.json ] && [ "$(sha256sum $PH | cut -d' ' -f1)" = $PH_SHA ]; then
    cp $M/powerhint-618.json $M/powerhint.json
  else
    # Se añade 300 MHz como último valor (el de reposo) si el último es < 1 GHz.
    # No se sustituye: el port ColorOS usa 652800 en una regla de INTERACTION y,
    # si desaparece de la lista, libperfmgr rechaza el archivo y Android no
    # arranca. Tampoco se añade si ya está: no admite valores repetidos.
    awk '/"Name"/ { min = ($0 ~ /CPU(Little|Big)ClusterMinFreq"/); tiene = 0 }
         min && /"300000"/ { tiene = 1 }
         min && /^[ \t]*"[0-9]+"[ \t]*$/ { v = $0; gsub(/[^0-9]/, "", v)
           if (v + 0 < 1000000 && !tiene) { ind = $0; sub(/".*/, "", ind)
             sub(/[ \t]*$/, ","); print; print ind "\"300000\""; next } }
         { print }' $PH > $M/powerhint.json
  fi
  # Ajustes que en 6.18 no existen (L3, LLCC y DDR por devfreq, up/down_rate_limit
  # y hispeed_* de schedutil, que piden los ports CPH2745 y otros)
  # o no se dejan escribir (force_*_on): el HAL fallaba en cada toque, 13 avisos
  # por vez. Van a /dev/null, cada uno con una ruta distinta porque
  # libperfmgr no admite rutas repetidas. Nodos y reglas de la ROM no cambian.
  nulo=/dev/
  for p in $(grep -oE '"/sys/[^"]+"' $M/powerhint.json | tr -d '"' | sort -u); do
    case $p in
      */force_clk_on|*/force_rail_on|*/force_bus_on) ;;
      */devfreq/soc:qcom,*|*/schedutil/*) [ -e "$p" ] && continue ;;
      *) continue ;;
    esac
    nulo=$nulo./; sed -i "s|\"$p\"|\"${nulo}null\"|" $M/powerhint.json
  done
  if ! cmp -s $PH $M/powerhint.json; then
    chcon u:object_r:vendor_configs_file:s0 $M/powerhint.json
    chmod 644 $M/powerhint.json
    mount -o bind $M/powerhint.json $PH && {
      for s in $(getprop | sed -n 's/^\[init\.svc\.\(.*power-hal.*\)\]: \[running\]$/\1/p'); do
        setprop ctl.restart $s; echo "$(date '+%T') $s reiniciado (powerhint sweet)" >> $L
      done
    }
  fi
fi
(
  fin=0
  while [ $fin -lt 300 ]; do
    for s in $SVC; do
      case "$(getprop init.svc.$s)" in
        running|restarting) setprop ctl.stop $s; echo "$(date '+%T') $s detenido" >> $L ;;
      esac
    done
    [ "$(getprop sys.boot_completed)" = 1 ] && fin=$((fin + 1))
    sleep 0.2
  done
) &
