#!/system/bin/sh
# Solo en el 6.18: en el 4.14 los datos los lleva rmnet_ipa de downstream.
# rmnet e ipa se cargan en post-fs-data.sh, antes que el módem.
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
MODDIR=${0%/*}
exec >>/data/local/tmp/vx-datos.log 2>&1
echo "== $(date '+%F %T') service (uptime $(cut -d' ' -f1 /proc/uptime))"
# Por si post-fs-data.sh no llegó a correr
[ -d /sys/module/rmnet ] || { insmod $MODDIR/ko/rmnet.ko; echo "rmnet.ko (tarde) rc=$?"; }
[ -d /sys/module/ipa ] || {
  mkdir -p /dev/vxfw; cp /vendor/firmware/ipa_fws.* /dev/vxfw/
  chmod 755 /dev/vxfw /dev/vxfw/ipa_fws.*
  chcon u:object_r:vendor_firmware_file:s0 /dev/vxfw /dev/vxfw/ipa_fws.*
  insmod $MODDIR/ko/ipa.ko vx_dma_bits=32; echo "ipa.ko (tarde) rc=$?"
}

SS=""; for d in /sys/devices/platform/soc/4080000.qcom,mss/subsys*; do [ -e $d/crash_count ] && SS=$d; done
RP=""; for d in /sys/class/remoteproc/remoteproc*; do
  read -r x < $d/name; [ "$x" = modem ] && RP=$d
done
caidas() { c=0; [ -n "$SS" ] && read -r c < $SS/crash_count; [ -n "$c" ] || c=0; }

apaga() { echo disabled > $RP/recovery; echo "sweet: $1" > /dev/kmsg; echo "$(date '+%T') $1"; }

# Si el módem cae 3 veces nada más arrancar, no se le vuelve a levantar: mejor
# Android sin red (y con registros) que un teléfono que se reinicia sin parar.
# touch /data/adb/vx_modem_libre: no limitar.
freno() {
  [ -z "$frenado" ] && [ -n "$RP" ] && [ ! -e /data/adb/vx_modem_libre ] || return
  caidas; [ $c -ge 3 ] || return
  frenado=1; apaga "el módem cayó $c veces al arrancar; no se levanta más"
}

# Lo mismo con el teléfono ya en uso: 4 caídas en 2 minutos es un bucle, que
# deja sin WiFi ni señal (el firmware del WiFi corre en el módem), calienta y
# gasta batería. Se deja descansar 5 minutos y se levanta otra vez (escribir
# «enabled» en recovery levanta un módem caído); al tercer bucle, ya no.
freno_tarde() {
  [ -z "$frenado" ] && [ -n "$RP" ] && [ ! -e /data/adb/vx_modem_libre ] || return
  caidas
  if [ $descanso -gt 0 ]; then
    descanso=$((descanso - 1)); [ $descanso -eq 0 ] || return
    base=$c; vueltas=0; echo enabled > $RP/recovery
    echo "$(date '+%T') se vuelve a levantar el módem"; return
  fi
  if [ $((c - base)) -ge 4 ]; then
    bucles=$((bucles + 1))
    if [ $bucles -ge 3 ]; then
      frenado=1; apaga "el módem cae en bucle por tercera vez; no se levanta más"
    else
      descanso=20; apaga "el módem cae en bucle ($c caídas); descansa 5 minutos"
    fi
    return
  fi
  vueltas=$((vueltas + 1)); [ $vueltas -ge 8 ] || return
  # una hora sin caídas: los bucles de antes ya no cuentan
  if [ $c -eq $base ]; then calma=$((calma + 1)); else calma=0; fi
  [ $calma -lt 30 ] || bucles=0
  vueltas=0; base=$c
}

# Un bucle largo de caídas llena el registro del kernel y borra la primera, que
# es la que explica el fallo: se guarda en cuanto se ve.
primera() {
  [ -z "$guardada" ] || return
  caidas; [ $c -ge 1 ] || return
  guardada=1; f=/data/local/tmp/vx-modem-caida.txt
  [ -e $f ] && mv $f $f.anterior
  { echo "primera caída del módem vista a las $(date '+%F %T') (uptime $(cut -d' ' -f1 /proc/uptime), caídas: $c)"; dmesg; } > $f
  echo "$(date '+%T') el módem cayó; registro en $f"
}

# netmgrd (rtm_rmnet_data_enabled) no llega a crear los enlaces con esta
# IPA: se crean aquí con el mux_id que usa el módem (n+1) y MAPv4 + csum.
enlaces() {
  for n in 0 1 2 3 4 5 6 7 8 9 10; do
    [ -e /sys/class/net/rmnet_data$n ] || $MODDIR/bin/vxrmnet rmnet_ipa0 rmnet_data$n $((n+1)) 0xf
  done
  setprop ctl.restart vendor.netmgrd
}

# Los primeros 3 minutos se mira cada segundo; después, cada 15 s: si el módem
# se reinicia, rmnet_ipa0 vuelve solo pero sin sus rmnet_dataN.
# Android reintenta SETUP_DATA_CALL solo; no hace falta reactivar los datos
# (svc data no funciona desde este contexto).
frenado=""; t=0; hecho=""; guardada=""; base=0; vueltas=0; bucles=0; descanso=0; calma=0
while true; do
  if [ -e /sys/class/net/rmnet_ipa0 ]; then
    if [ ! -e /sys/class/net/rmnet_data0 ]; then
      enlaces; caidas
      echo "$(date '+%T') enlaces creados a los ${t}s (caídas del módem: $c)"
      hecho=1
    fi
  elif [ $t -eq 120 ] && [ -z "$hecho" ]; then
    echo "sin rmnet_ipa0"
  fi
  primera
  if [ $t -lt 180 ]; then
    freno; sleep 1; t=$((t + 1)); base=$c
  else
    freno_tarde; sleep 15
  fi
done
