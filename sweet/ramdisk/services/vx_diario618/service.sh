#!/system/bin/sh
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
D=${0%/*}
# BWMON solo con Android arrancado y 20 s de margen.
until [ "$(getprop sys.boot_completed)" = 1 ]; do sleep 2; done
sleep 20
grep -q '^icc_bwmon ' /proc/modules || { insmod $D/icc-bwmon.ko && echo "$(date +%H:%M:%S) insmod icc-bwmon OK" >> /data/local/tmp/vx_diario.log || echo "$(date +%H:%M:%S) insmod icc-bwmon FALLO" >> /data/local/tmp/vx_diario.log; }
# LLCC (caché de sistema, segmento de CPU de 512 KB): probada en video32 desde
# RAM (Keymaster, vídeo, datos y suspensiones bien). Con la GPU ya
# cargada, KGSL no activa sus segmentos (no cambia su comportamiento).
# Desactivar: touch /data/adb/vortex/sin-llcc
[ -e /data/adb/vortex/sin-llcc ] || grep -q '^vx_llcc ' /proc/modules || { [ -f $D/vx_llcc.ko ] && { insmod $D/vx_llcc.ko && echo "$(date +%H:%M:%S) insmod vx_llcc OK" >> /data/local/tmp/vx_diario.log || echo "$(date +%H:%M:%S) insmod vx_llcc FALLO" >> /data/local/tmp/vx_diario.log; }; }
# vx_diario.sh: ajustes de uso diario para r302+ (13/12/2026).
# zram (50 % RAM, lz4), swappiness, TCP BBR + fq y planificador de E/S del UFS.
# Idempotente: se puede lanzar otra vez a mano.
L=/data/local/tmp/vx_diario.log
log() { echo "$(date +%H:%M:%S) $*" >> $L; }

# --- zram ---
if [ -e /sys/block/zram0 ] && ! grep -q zram0 /proc/swaps; then
  mem=$(awk '/MemTotal/{print $2}' /proc/meminfo)
  # en MiB: la aritmética de mksh es de 32 bits y los bytes desbordan
  size=$((mem / 2048))M
  echo 1 > /sys/block/zram0/reset 2>/dev/null
  echo lz4 > /sys/block/zram0/comp_algorithm 2>/dev/null || log "lz4 no disponible: $(cat /sys/block/zram0/comp_algorithm)"
  # El reset borra también el segundo compresor.
  [ -e /data/adb/vortex/sin-zstd ] || echo "algo=zstd priority=1" > /sys/block/zram0/recomp_algorithm
  echo $size > /sys/block/zram0/disksize
  mkswap /dev/block/zram0 >/dev/null 2>&1 && swapon /dev/block/zram0 -p 32758 && log "zram ${size}B $(cat /sys/block/zram0/comp_algorithm)" || log "zram: fallo swapon"
else
  log "zram: sin dispositivo o ya activo"
fi
echo 100 > /proc/sys/vm/swappiness
echo 0 > /proc/sys/vm/page-cluster

# --- red: BBR + fq ---
echo fq > /proc/sys/net/core/default_qdisc
echo bbr > /proc/sys/net/ipv4/tcp_congestion_control && log "tcp: $(cat /proc/sys/net/ipv4/tcp_congestion_control) qdisc $(cat /proc/sys/net/core/default_qdisc)"

# --- E/S del UFS: mq-deadline (o none) en vez de bfq ---
for q in /sys/block/sd*/queue/scheduler; do
  case "$(cat $q)" in *"[bfq]"*|*"[kyber]"*) echo mq-deadline > $q;; esac
  log "$q: $(cat $q)"
done

# --- rendimiento (F4-prueba23) ---
# UFS: sin estadísticas de E/S ni aporte de entropía (CPU por cada petición).
for b in /sys/block/sd?; do
  echo 0 > $b/queue/iostats 2>/dev/null; echo 0 > $b/queue/add_random 2>/dev/null
done
log "ufs: iostats=$(cat /sys/block/sda/queue/iostats) add_random=$(cat /sys/block/sda/queue/add_random)"
# MGLRU: protege el conjunto de trabajo de 1 s para evitar atascos con poca memoria.
[ -f /sys/kernel/mm/lru_gen/min_ttl_ms ] && echo 1000 > /sys/kernel/mm/lru_gen/min_ttl_ms && \
  log "mglru: enabled=$(cat /sys/kernel/mm/lru_gen/enabled) min_ttl_ms=$(cat /sys/kernel/mm/lru_gen/min_ttl_ms)"

# --- USB atascado (F4-prueba24) ---
# Si hay cable de PC (SDP/CDP) y el controlador lleva 20 s en "default" o
# "addressed" sin llegar a "configured", el host no completó la enumeración
# (Windows: "error de solicitud de descriptor"). Se reconecta el pull-up.
# Solo lecturas con builtins cada 5 s; con cargador de pared no hace nada.
# pausa N: espera N segundos sin lanzar /system/bin/sleep (read con plazo sobre
# una tubería sin datos). En un bucle continuo, cada programa lanzado se nota en
# el calor y la batería.
pausa_abre() { mkfifo /dev/.vxp_$1 2>/dev/null; exec 9<>/dev/.vxp_$1; rm -f /dev/.vxp_$1; }
pausa() { read -t $1 -u9 vx_nada; }
(
  U=/sys/class/udc/a600000.dwc3; n=0
  [ -e $U/state ] || exit 0
  pausa_abre usb
  while :; do
    pausa 5
    read -r on < /sys/class/power_supply/usb/online 2>/dev/null || on=0
    read -r st < $U/state 2>/dev/null || st=
    case "$on:$st" in
      1:default|1:addressed) n=$((n + 1));;
      *) n=0;;
    esac
    if [ $n -ge 4 ]; then
      log "usb atascado en $st: reconexión del pull-up"
      echo disconnect > $U/soft_connect; sleep 2; echo connect > $U/soft_connect; n=-12
    fi
  done
) &

# --- más apps abiertas en la misma memoria ---
# Lo mismo que hace el gestor de memoria de Google en Android 17 (mmd): lz4 al
# guardar, que es rápido, y zstd para lo que lleva una hora sin tocarse, que
# ocupa ~31 % menos (medido con páginas reales).
# Con sus mismas precauciones: solo con la pantalla apagada, con
# batería y como mucho cada media hora. Cada página se recomprime una vez; las
# que no mejoran quedan marcadas. Si la ROM ya lo hace con mmd, se le deja a él.
# Desactivar: touch /data/adb/vortex/sin-zstd y reiniciar.
(
  Z=/sys/block/zram0; B=${VX_BATERIA:-/sys/class/power_supply/battery}
  # Las cuentas de sh en Android son de 32 bits y aquí hay más de 2 GB: en MB
  mb() { awk '{printf "%d %d %d", $1/1048576, $2/1048576, $3/1048576}' $Z/mm_stat 2>/dev/null; }
  pantalla() { for b in ${VX_BRILLO:-/sys/class/backlight/*/brightness}; do v=0; read -r v < $b; [ "${v:-0}" -gt 0 ] 2>/dev/null && return 0; done; return 1; }
  pausa_abre zram
  # La ROM puede montar la zram más tarde que nosotros (al acabar de arrancar)
  for i in 1 2 3 4 5 6; do
    grep -q zram0 /proc/swaps && break
    pausa ${VX_PASO:-20}
  done
  [ "$(getprop mmd.zram.recompression.enabled)" = true ] && { log "zram: la ROM ya recomprime"; exit 0; }
  case "$(cat $Z/recomp_algorithm 2>/dev/null)" in
    *"[zstd]"*) log "zram: lz4 al guardar y zstd en lo que lleve una hora quieto";;
    *) log "zram: sin segundo compresor"; exit 0;;
  esac
  echo 0 > /dev/cpuset/background/cgroup.procs 2>/dev/null
  echo 0 > /dev/cpuctl/background/cgroup.procs 2>/dev/null
  read -r vx_p vx_nada < /proc/self/stat; renice -n 19 $vx_p > /dev/null 2>&1
  ultima=0
  while :; do
    pausa ${VX_PASO:-10}
    pantalla && continue
    read -r u vx_nada < /proc/uptime; u=${u%%.*}
    [ $((u - ultima)) -ge ${VX_CADA:-1800} ] || continue
    c=0; e=; read -r c < $B/capacity; read -r e < $B/status
    [ "${c:-0}" -ge 20 ] || [ "$e" = Charging ] || [ "$e" = Full ] || continue
    ultima=$u; set -- $(mb); [ $# = 3 ] || continue
    a=$2; q=$2
    echo vx_memoria 60000000000 > /sys/power/wake_lock 2>/dev/null
    echo ${VX_QUIETO:-3600} > $Z/idle 2>/dev/null
    # De 64 en 64 MB; si se enciende la pantalla, se deja para la próxima
    for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16; do
      pantalla && break
      echo "type=idle max_pages=16384" > $Z/recompress 2>/dev/null || break
      set -- $(mb); [ "$2" -lt $q ] || break
      q=$2
    done
    if [ $((a - q)) -ge 8 ]; then
      echo 1 > $Z/compact; set -- $(mb)
      log "zram: $((a - q)) MB menos; $1 MB de apps en $3 MB"
    fi
    echo vx_memoria > /sys/power/wake_unlock 2>/dev/null
  done
) &
