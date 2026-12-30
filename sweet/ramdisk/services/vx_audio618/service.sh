#!/system/bin/sh
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
[ "$(tr -d '\0' < /proc/device-tree/sound/status 2>/dev/null)" = okay ] || exit 0
exec >>/data/local/tmp/vx-audio.log 2>&1
R=/sys/class/remoteproc/remoteproc0
# post-fs-data lanza este script en segundo plano con «temprano» (hacia 40 s
# de uptime): así la tarjeta suele estar lista antes de que arranque la HAL
# (~53 s) y AudioService (~68 s). Un servicio que espera a boot_completed llega hacia
# 59 s: si el temprano ya se encarga, solo deja los vigilantes.
MODO=$1; M=/dev/vxaudio
# Red de seguridad de la calibración: en la primera prueba, en RR, la HAL pedía un
# control que el kernel no daba, se caía cada 5 s y Android no terminaba de
# arrancar. A la cuarta HAL distinta en 4 minutos se oculta la librería.
if [ "$MODO" = vigila_acdb ]; then
  i=0; n=0; v=
  while [ $i -lt 240 ]; do
    for p in $(ps -A -o PID,NAME | awk '$2 ~ /hardware\.audio.*service/ {print $1}'); do
      case " $v " in *" $p "*) ;; *) v="$v $p"; n=$((n + 1)) ;; esac
    done
    if [ $n -ge 4 ]; then
      for l in /vendor/lib/libacdbloader.so /vendor/lib64/libacdbloader.so; do
        [ -e $l ] && mount -o bind $M/empty.so $l
      done
      mkdir -p /data/adb/vortex; uname -r > /data/adb/vortex/sin_acdb
      echo "$(date '+%T') la HAL de audio se cayó $((n - 1)) veces: calibración ACDB desactivada"
      exit 0
    fi
    sleep 2; i=$((i + 2))
  done
  echo "$(date '+%T') calibración ACDB: HAL estable ($n)"
  exit 0
fi
HECHO=
if [ "$MODO" = temprano ]; then
  mkdir -p $M; touch $M/temprano
elif [ -e $M/temprano ]; then
  HECHO=1
fi
# El ADSP se cae una vez al arrancar (PD de sensores). Si la tarjeta existe en
# ese momento, la recuperación se bloquea con la HAL y la tarjeta re-sondada
# no encuentra backend: se enlaza solo cuando el ADSP ya está estable.
# Antes el ADSP caía 1-3 veces tras el arranque (PD de sensores) y se esperaba
# a la primera caída. Con el client_id por tgid de fastrpc ya no cae: basta con
# que lleve unos segundos seguidos en marcha (una caída reinicia la cuenta).
# Antes se esperaban 20 s: la tarjeta llegaba a ~77 s de uptime, justo antes
# de que AudioService se inicializara (~80 s), y este se quedaba sin volumen.
# Con 4 s la tarjeta está hacia ~47 s y el reinicio de audioserver termina
# mucho antes.
if [ -z "$HECHO" ]; then
ok=0
for i in $(seq 1 240); do
  if [ "$(cat $R/state)" = running ]; then ok=$((ok + 1)); else ok=0; fi
  [ $ok -ge 4 ] && break
  sleep 1
done
echo "$(date '+%T') ADSP $(cat $R/state) tras ${i} esperas"
fi
mkdir -p /dev/vxfw
cp /vendor/firmware/awinic/aw882xx_pid_2032_acf.bin /dev/vxfw/aw88261_acf.bin
chmod 644 /dev/vxfw/aw88261_acf.bin
chcon u:object_r:vendor_firmware_file:s0 /dev/vxfw/aw88261_acf.bin
# La ruta de firmware se queda en /dev/vxfw. Antes se devolvía a la anterior al
# terminar y pisaba la que vx_video618 fija para Venus: la HAL de vídeo abría el
# códec justo después, no encontraba venus.mdt y arrancaba sin capacidades.
P=/sys/module
# Micro (bolero VA/TX/RX + WCD9375): el kernel retiene VA y el pinctrl LPI
# (vx_hold) para que no cojan relojes del q6afecc anterior a la caída; los
# dos se enlazan con q6afe-clocks y se desenlazan si el ADSP vuelve a caer.
sondar() {
  echo -n /dev/vxfw > $P/firmware_class/parameters/path
  for m in pinctrl_sm7150_lpass_lpi snd_soc_lpass_va_macro; do
    [ -w $P/$m/parameters/vx_hold ] && echo 0 > $P/$m/parameters/vx_hold
  done
  for d in 62b52000.pinctrl 62f20000.codec 62ec0000.txmacro 62ee0000.rxmacro \
           62ed0000.soundwire 62ef0000.soundwire audio-codec-0; do
    [ -e /sys/bus/platform/devices/$d ] && echo $d > /sys/bus/platform/drivers_probe
    sleep 0.3
  done
  # La tarjeta se enlaza sola cuando aparece el DAI del WCD; si no, a mano.
  for i in $(seq 1 15); do grep -q '^ *0 ' /proc/asound/cards && break; sleep 1; done
  # ASoC solo reintenta montar la tarjeta al añadirse un componente; si el
  # último DAI llegó después, se queda enlazada sin tarjeta: desenlazar y enlazar.
  if ! grep -q '^ *0 ' /proc/asound/cards; then
    echo sound > /sys/bus/platform/drivers/snd-sm8250/unbind 2>/dev/null
    sleep 1
    echo sound > /sys/bus/platform/drivers/snd-sm8250/bind
  fi
}
if [ -z "$HECHO" ]; then
sondar
sleep 1
head -1 /proc/asound/cards
fi
# La HAL arrancó sin tarjeta: se reinicia para que la abra.
# Se mata solo audioserver: init lo vuelve a arrancar y su onrestart reinicia
# la HAL una vez. Matar la HAL encadena reinicios por los onrestart (HAL ->
# audioserver -> HAL) y audioserver muere dos veces seguidas.
# Si AudioService se inicializa con audioserver sin tarjeta o a mitad de su
# reinicio, se queda sin rangos de volumen (Index Min/Max -1, «Failed to init
# min/max for volume group -1 for stream 11» cada 2 s): todas las pistas
# salen con ganancia NaN y no se oye nada, y reiniciar audioserver ya no lo
# arregla (solo reiniciar system_server). Por eso esto debe ocurrir antes de
# que arranque AudioService: el aviso de abajo indica si llegó tarde.
reiniciar_hal() {
  kill $(pidof audioserver) 2>/dev/null
}
if [ -z "$HECHO" ]; then
U="uptime $(cut -d' ' -f1 /proc/uptime) s, boot_completed=$(getprop sys.boot_completed)"
if ! pidof android.hardware.audio.service >/dev/null; then
  echo "$(date '+%T') tarjeta lista antes que la HAL ($U): sin reinicio"
elif pidof audioserver >/dev/null; then
  echo "$(date '+%T') reinicio de audioserver ($U)"
  reiniciar_hal
else
  # HAL sin tarjeta y audioserver aún sin arrancar: su onrestart lo arranca.
  echo "$(date '+%T') reinicio de la HAL ($U)"
  kill -9 $(pidof android.hardware.audio.service)
fi
until [ "$(getprop sys.boot_completed)" = 1 ]; do sleep 1; done
sleep 10
vol_ok() {
  # Las líneas entre el nombre y el volumen dependen de la ROM (en HyperOS son
  # más): se busca la primera tabla que venga detrás.
  dumpsys media.audio_policy 2>/dev/null | awk '
    /AUDIO_STREAM_MUSIC \(id/ { m = 1 }
    v { print; v = 0; m = 0 }
    m && /Index Min/ { v = 1 }' | grep -v -- ' -1 ' | grep -q '[0-9]'
}
for i in $(seq 1 15); do vol_ok && break; sleep 2; done
if vol_ok; then
  echo "$(date '+%T') volumen de música inicializado"
else
  echo "$(date '+%T') AVISO: volumen sin inicializar en AudioService (música en silencio)"
fi
touch $M/tarjeta
fi
[ "$MODO" = temprano ] && exit 0
# El temprano aún no terminó: esperar a que la tarjeta quede lista antes de
# poner los vigilantes (que re-sondan si cuentan caídas del ADSP).
for i in $(seq 1 120); do [ -e $M/tarjeta ] && break; sleep 2; done

# Vigilante: si el ADSP vuelve a caer, la HAL retiene la tarjeta y la
# recuperación se queda en snd_card_disconnect_sync; se libera matándola.
# La recuperación puede durar <1 s: además del estado se vigila el contador
# de caídas del dmesg (si cambia, aunque sea por rotación, se re-sonda).
# Enlace de subida de las llamadas: con q6voice, en SM7150 el micro solo
# llega al DSP de voz si además hay una captura mono en marcha en su puerto
# AFE (surya-call-uplink). Mientras la HAL tenga abierto VoiceMMode1 (pcm 4) o,
# para la SIM 2, VoiceMMode2 (pcm 13)
# se mantiene una captura a /dev/null por MultiMedia2 (pcm 2).
# pausa N: espera N segundos sin lanzar /system/bin/sleep (read con plazo sobre
# una tubería sin datos). En un bucle continuo, cada programa lanzado se nota en
# el calor y la batería.
pausa_abre() { mkfifo /dev/.vxp_$1 2>/dev/null; exec 9<>/dev/.vxp_$1; rm -f /dev/.vxp_$1; }
pausa() { read -t $1 -u9 vx_nada; }
B=${0%/*}/bin
subida() {
  pid=; H=
  pausa_abre audio
  while true; do
    # sin SND_VERBOSE_PROCFS no hay /proc/asound/card0/pcm*: se miran los fd de la HAL
    # pidof recorre todo /proc cada segundo; el pid
    # de la HAL se guarda y solo se vuelve a buscar si ha muerto.
    on=0
    { [ -n "$H" ] && kill -0 $H 2>/dev/null; } || H=$(pidof android.hardware.audio.service)
    # Antes «ls -l | grep» cada segundo: un 7 % de un núcleo a todas horas.
    [ -n "$H" ] && for f in /proc/$H/fd/*; do
      [ $f -ef /dev/snd/pcmC0D4c ] && { on=1; break; }
      [ $f -ef /dev/snd/pcmC0D13c ] && { on=2; break; }
    done
    if [ $on != 0 ] && ! { [ -n "$pid" ] && kill -0 $pid 2>/dev/null; }; then
      $B/tinymix -D 0 set "MultiMedia2 Mixer TX_CODEC_DMA_TX_3" 1
      $B/tinycap /dev/null -D 0 -d 2 -c 1 -r 48000 -b 16 -t 7200 >/dev/null 2>&1 &
      pid=$!
      echo "$(date '+%T') llamada: captura de subida ($pid), SIM $on"
    elif [ $on = 0 ] && [ -n "$pid" ]; then
      kill $pid 2>/dev/null; pid=
      $B/tinymix -D 0 set "MultiMedia2 Mixer TX_CODEC_DMA_TX_3" 0
      echo "$(date '+%T') llamada: fin de la captura de subida"
    fi
    [ $on != 0 ] && volumen
    if [ $on = 0 ] && [ -n "$sv" ]; then
      $B/tinymix -D 0 set "Speaker PCM Playback Volume" $sv
      [ "$(vol Bottom)" != 720 ] && $B/tinymix -D 0 set "Bottom PCM Playback Volume" $sv
      sv=; gl=
    fi
    pausa 1
  done
}

# Volumen de llamada: la HAL escribe "Voice Rx Gain" (0 = máximo ... 100 =
# silencio, 100 - índice/máx en %), pero sin la tabla de volumen del ACDB el
# DSP rechaza VSS_IVOLUME_CMD_SET_STEP. Se aplica como atenuación de los AW
# (0,4 dB por unidad; 720 = -90 dB): el de arriba siempre (auricular) y el de
# abajo solo si suena (manos libres; en el auricular la ruta lo deja a 720).
vol() { $B/tinymix -D 0 get "$1 PCM Playback Volume" | cut -d' ' -f1; }
volumen() {
  g=$($B/tinymix -D 0 get "Voice Rx Gain" | cut -d, -f1)
  [ -z "$sv" ] && sv=$(vol Speaker)
  [ "$g" = "$gl" ] && [ "$(vol Speaker)" = "$at" ] && return
  at=$((g * 16 / 5)); [ $at -gt 720 ] && at=720
  $B/tinymix -D 0 set "Speaker PCM Playback Volume" $at
  [ "$(vol Bottom)" != 720 ] && $B/tinymix -D 0 set "Bottom PCM Playback Volume" $at
  [ "$g" != "$gl" ] && echo "$(date '+%T') llamada: Voice Rx Gain $g -> AW $at"
  gl=$g
}
subida &
# Caídas del ADSP. Antes «dmesg | grep -c» cada
# 3 s leía los 8 MB del registro. Ahora se espera bloqueado en /dev/kmsg (sin
# gastar CPU) a la línea «handling crash #»; las anteriores al arranque de
# este vigilante se descartan por su marca de tiempo (µs).
caida() {
  # Si la recuperación no avanza, la HAL retiene la tarjeta: se libera.
  sleep 3
  [ "$(cat $R/state)" = crashed ] && { echo "$(date '+%T') ADSP caído: libero la HAL"; kill -9 $(pidof android.hardware.audio.service) 2>/dev/null; }
  # Tras la recuperación, la cadena del micro quedó desenlazada: se re-sonda.
  for i in $(seq 1 60); do [ "$(cat $R/state)" = running ] && break; sleep 2; done
  sleep 8
  sondar
  echo "$(date '+%T') re-sondado tras caída: $(head -1 /proc/asound/cards)"
  reiniciar_hal
}
T0=$(awk '{printf "%d", $1 * 1000000}' /proc/uptime)
while true; do
  # solo las del ADSP: con las del módem se reiniciaba el audio en cada caída
  grep --line-buffered "handling crash #[0-9]* in $(cat $R/name)" /dev/kmsg | while IFS=';' read cab msg; do
    ts=$(echo "$cab" | cut -d, -f3)
    [ "${ts:-0}" -lt "$T0" ] && continue
    echo "$(date '+%T') caída del ADSP: $msg"
    caida
    T0=$(awk '{printf "%d", $1 * 1000000}' /proc/uptime)
  done
  # /dev/kmsg devuelve EPIPE si el registro rota por encima del lector: reabrir.
  sleep 1
done
