#!/system/bin/sh
# Carga rmnet e ipa ANTES de que arranque el módem (lo enciende pm-service, ya
# pasado post-fs-data). Antes se cargaban en service.sh: en una ROM que tarda en
# arrancar (HyperOS 4, informe del 23/12) llegaban ~10 s después que el módem,
# que caía con «didnt rx any ind frm HWP» y se reiniciaba en bucle.
case "$(uname -r)" in 6.18*) ;; *) exit 0 ;; esac
MODDIR=${0%/*}
exec >>/data/local/tmp/vx-datos.log 2>&1
echo "== $(date '+%F %T') post-fs-data $(uname -r)"
mkdir -p /dev/vxfw
cp /vendor/firmware/ipa_fws.* /dev/vxfw/
chmod 755 /dev/vxfw /dev/vxfw/ipa_fws.*
chcon u:object_r:vendor_firmware_file:s0 /dev/vxfw /dev/vxfw/ipa_fws.*
insmod $MODDIR/ko/rmnet.ko; echo "rmnet.ko rc=$?"
# En segundo plano y con espera limitada: si la carga se atascara, Android sigue.
# vx_dma_bits=32: el GSI de sm7150 con el SMMU en bypass no direcciona >4 GB
( insmod $MODDIR/ko/ipa.ko vx_dma_bits=32; echo "ipa.ko rc=$?"; : > /dev/.vx_ipa ) &
i=0; while [ ! -e /dev/.vx_ipa ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
echo "ipa.ko listo tras $i décimas (uptime $(cut -d' ' -f1 /proc/uptime))"
rm -f /dev/.vx_ipa
exit 0
