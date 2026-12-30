#!/system/bin/sh
# Adds the boot services to init.rc. The kernel runs it once with the busybox
# next to it (fs/sweet_boot.c), after init loads the SELinux policy: /system and
# /vendor are mounted and init has not read its .rc files yet.
D=${0%/*}; B=$D/busybox
log() { echo "<6>sweet_early: $*" > /dev/kmsg; }
# bind_copy <file> <copy> <SELinux label>
bind_copy() {
  $B chmod 644 $2 && $B setfattr -n security.selinux -v "$3" $2 && $B mount -o bind $2 $1
}

# 1. The services, out of devtmpfs
$B mkdir -p /dev/vxrt /dev/vxrc
$B cp -a $D/services/. /dev/vxrt/ && $B rm -rf $D/services || { log "cannot copy the services"; exit 1; }

# 2. init.rc: start them when /data is ready, before the vendor HALs
RC=/system/etc/init/hw/init.rc; [ -f $RC ] || RC=/init.rc
$B cat $RC - > /dev/vxrc/init.rc <<'RC'

on post-fs-data
    exec u:r:su:s0 root -- /system/bin/sh /dev/vxrt/run.sh post-fs-data

on nonencrypted
    exec u:r:su:s0 root -- /system/bin/sh /dev/vxrt/run.sh services

on property:vold.decrypt=trigger_restart_framework
    exec u:r:su:s0 root -- /system/bin/sh /dev/vxrt/run.sh services
RC
bind_copy $RC /dev/vxrc/init.rc u:object_r:system_file:s0 && log "services added to $RC" || log "cannot change $RC"

# 3. USB drives (OTG): the vendor fstab has the 4.14 path of the USB host
for f in /vendor/etc/fstab.*; do
  $B grep -q a600000.ssusb/a600000.dwc3/xhci-hcd $f 2>/dev/null || continue
  o=/dev/vxrc/${f##*/}
  $B sed -e 's,a600000.ssusb/,a6f8800.usb/,' -e 's,xhci-hcd.0.auto,xhci-hcd.*.auto,' $f > $o
  bind_copy $f $o u:object_r:vendor_configs_file:s0 && log "USB host path fixed in $f"
done
exit 0
