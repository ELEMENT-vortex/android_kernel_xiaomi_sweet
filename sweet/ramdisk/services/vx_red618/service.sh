#!/system/bin/sh
# vx_red618: vigilante de datos móviles. Donde LTE pierde paquetes por
# interferencia (RSRQ -20, SNR < -4 dB) y 3G va bien, pasa a 3G unos minutos y
# vuelve a probar LTE. Solo mira con la pantalla encendida, sin WiFi y con datos
# móviles; cambia de red solo si los pings confirman la pérdida.
# El cambio es temporal en el módem (no toca los ajustes de Android).
#   Apagar ahora:   touch /data/adb/vortex/sin_red3g
#   No arrancarlo:  touch /data/adb/vortex/desactivar/vx_red618
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
MODDIR=${0%/*}; NAS=$MODDIR/bin/vx_nas; NO=/data/adb/vortex/sin_red3g
L=/data/local/tmp/vx-red.log; [ "$(stat -c %s $L 2>/dev/null || echo 0)" -gt 200000 ] && mv $L $L.1
log() { echo "$(date '+%m-%d %T') $*" >> $L; }
until [ "$(getprop sys.boot_completed)" = 1 ]; do sleep 3; done; sleep ${VX_ESPERA:-60}
PASO=${VX_PASO:-12}; MIN0=${VX_MIN:-10}; MIN=$MIN0; malo=0; en3g=0; hasta=0; pausa=0; MODO=
# pausa N: espera N segundos sin lanzar /system/bin/sleep (read con plazo sobre
# una tubería sin datos). En un bucle continuo, cada programa lanzado se nota en
# el calor y la batería.
pausa_abre() { mkfifo /dev/.vxp_$1 2>/dev/null; exec 9<>/dev/.vxp_$1; rm -f /dev/.vxp_$1; }
pausa() { read -t $1 -u9 vx_nada; }
ahora() { read -r u _ < /proc/uptime; echo ${u%%.*}; }
interfaz() { ip -br addr | grep -E "^rmnet_data" | grep -E " [0-9]+\.[0-9]+\." | head -1 | sed 's/[ @].*//'; }
pantalla() { for b in /sys/class/backlight/*/brightness; do v=0; read -r v < $b; [ "${v:-0}" -gt 0 ] 2>/dev/null && return 0; done; return 1; }
wifi() { v=; [ -e /sys/class/net/wlan0/operstate ] && read -r v < /sys/class/net/wlan0/operstate; [ "$v" = up ] && [ -z "$VX_CONWIFI" ]; }
llamada() { dumpsys telephony.registry 2>/dev/null | grep -q "mCallState=[12]"; }
perdidos() { i=$(interfaz); [ -n "$i" ] || { echo "$1"; return; }
  r=$(ping -I $i -i 0.3 -c $1 -W 2 8.8.8.8 2>/dev/null | sed -n 's/.* \([0-9]*\) received.*/\1/p'); echo $(($1 - ${r:-0})); }
volver() { $NAS modo $MODO > /dev/null; en3g=0; malo=0; }
# Espera a que la red nueva dé paso a internet; deja en $tarda los segundos
espera_red() { t0=$(ahora); sleep 3; while [ $(($(ahora) - t0)) -lt 50 ]; do [ "$(perdidos 2)" -lt 2 ] && break; sleep 1; done; tarda=$(($(ahora) - t0)); }
log "inicio (paso ${PASO}s, 3G ${MIN0} min)"
pausa_abre red
while :; do
  pausa $PASO
  # Con WiFi o la pantalla apagada no hay nada que mirar (lo normal): sin forks.
  [ $en3g = 0 ] && { wifi || ! pantalla; } && { malo=0; continue; }
  t=$(ahora)
  if [ $en3g = 1 ]; then
    if [ -f $NO ]; then volver; log "apagado por el usuario: vuelvo a LTE"
    elif [ $t -ge $hasta ] && ! llamada; then volver; espera_red; pausa=$(($(ahora) + 10)); log "vuelvo a probar LTE (cambio en ${tarda} s)"; fi
    continue
  fi
  [ -f $NO ] || [ $t -lt $pausa ] && continue
  pantalla && ! wifi || { malo=0; continue; }
  s=$($NAS ant 2>/dev/null); case "$s" in *" LTE rssi="*) ;; *) malo=0; continue ;; esac
  q=${s#*rsrq=}; q=${q%% *}; n=${s#*snr=}; n=${n%%.*}; [ "$n" = "-" ] && n=0; [ "$n" = "-0" ] && n=0
  if [ "$q" -gt -19 ] || [ "$n" -gt -4 ]; then
    malo=0; [ $MIN != $MIN0 ] && { MIN=$MIN0; log "LTE bien (rsrq $q snr $n)"; }; continue; fi
  p=$(perdidos 10); [ "$p" -ge 2 ] && malo=$((malo + 1)) || malo=0
  [ $malo -ge 2 ] || continue
  MODO=$($NAS ver | sed -n 's/^modo=0x//p'); [ $((0x${MODO:-0} & 0x18)) = 24 ] || { malo=0; continue; }
  llamada && continue
  log "LTE pierde $p de 10 (rsrq $q snr $n): paso a 3G ${MIN} min"
  $NAS modo $(printf %x $((0x$MODO & ~0x10))) > /dev/null; en3g=1; espera_red
  p=$(perdidos 10)
  if [ "$p" -ge 3 ]; then volver; pausa=$(($(ahora) + 1800)); log "3G tampoco va ($p de 10): LTE y pausa de 30 min"; continue; fi
  hasta=$(($(ahora) + MIN * 60)); log "3G bien ($p de 10 perdidos, cambio en ${tarda} s)"; [ $MIN -lt 40 ] && MIN=$((MIN * 2))
done
