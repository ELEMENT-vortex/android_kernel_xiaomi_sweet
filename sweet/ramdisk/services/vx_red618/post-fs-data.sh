#!/system/bin/sh
# vx_red618 (antes de cargar los programas BPF): deja la red de Android lista
# para el 6.18 en ROM y ports hechos para kernels viejos.
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
REG=/data/local/tmp/vx-rt.log; AQUI=$(cd ${0%/*} && pwd)
di() { echo "vx_red618: $1" > /dev/kmsg; echo "$(date '+%T') vx_red618: $1" >> $REG; }

# 1) Los ports para 4.14 tapan libnetd_updatable.so del módulo Tethering con una
# copia vieja parcheada. Esa librería tiene que ser de la misma versión que los
# programas que se cargan (en 6.x, netd@funcs.o); si no, falta algún mapa,
# netd1shot aborta y el teléfono se reinicia en bucle. Si los programas van a ser
# los del módulo, la librería también: se pone la original en el sitio de cada
# copia, esté donde esté, antes de que init o un script la monten.
A=/apex/com.android.tethering
DIRS="/system /system_ext /product /vendor /odm"
O=; for x in $A@*; do [ -d "$x" ] && O=$x; done; [ -n "$O" ] || O=$A
L=lib64/libnetd_updatable.so
B=etc/bpf/mainline
clase() { head -c5 "$1" 2>/dev/null | tail -c1 | od -An -tu1 | tr -d ' '; }
# copias que tapan $1 (ruta dentro del módulo): las que montan los .rc y las que
# llevan el mismo nombre fuera del módulo
copias() {
  for d in $DIRS; do grep -rhsE "^[[:space:]]*mount[[:space:]]+[^[:space:]]+[[:space:]]+[^[:space:]]+[[:space:]]+$A/$1([[:space:]]|\$)" $d/etc/init; done |
    while read -r _ _ s _; do echo "$s"; done
  for d in $DIRS; do find $d/etc $d/lib64 -name "${1##*/}" -type f 2>/dev/null; done
}
if [ -f "$O/$L" ]; then
  P="$B/netd@funcs.o"; [ -f "$O/$P" ] || P=$B/netd.o
  # si el port también cambia los programas, su pareja ya encaja: no se toca
  if [ -f "$O/$P" ] && [ -z "$(copias "$P")" ]; then
    { copias $L; echo "$A/$L"; } | sort -u | while read -r c; do
      [ -f "$c" ] && ! cmp -s "$c" "$O/$L" && [ "$(clase "$c")" = "$(clase "$O/$L")" ] || continue
      m=$(mount -o bind "$O/$L" "$c" 2>&1); r=$?
      cmp -s "$c" "$O/$L" || r="$r, sin efecto"
      di "libnetd_updatable original (${O##*@}) en lugar de $c (rc=$r) $m"
    done
    # Lo de arriba no basta si hay módulos de root que cambian /system: su capa
    # overlay se monta después (también en post-fs-data), tapa lo que se acaba de poner
    # y el .rc del port vuelve a coger la copia vieja. vx_tapa espera los avisos
    # de montaje y pone la original en el módulo en cuanto alguien la tapa.
    if [ -n "$(copias $L)" ] && [ -x $AQUI/bin/vx_tapa ]; then
      setsid $AQUI/bin/vx_tapa "$O/$L" "$A/$L" 120 $REG </dev/null >/dev/null 2>&1 &
    fi
  fi
fi

# 2) Algunas ROM dicen «ro.bpf.kver_override=5.10.239» en build.prop: se pone la
# versión buena aunque init no haya cargado el adb_debug.prop del boot.
P=$AQUI/bin/vx_prop; [ -x $P ] || exit 0
[ -n "$(getprop ro.bpf.kver_override)" ] || exit 0
m=$($P ro.bpf.kver_override 6.18.39 2>&1); r=$?
di "$m (rc=$r)"
exit $r
