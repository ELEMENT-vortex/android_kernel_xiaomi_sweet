# El guardián carga qcom_aoss antes de llamar a esta prueba.
# Además comprueba la interfaz msm_subsys de 4.14 (VORTEX_RPROC_SUBSYS_COMPAT).
probe_modem() {
    local module status remote uio s

    for module in rmtfs_mem qcom_pil_info qcom_common qcom_q6v5 qcom_q6v5_pas; do
        if "$B" insmod "/vortex/dsp/$module.ko"; then
            log "$module cargado"
        else
            status=$?
            log "$module falló (rc=$status)"
            return "$status"
        fi
    done

    for remote in /sys/class/remoteproc/remoteproc*; do
        [ -r "$remote/firmware" ] || continue
        log "RPROC $remote $("$B" cat "$remote/name") estado=$("$B" cat "$remote/state") firmware=$("$B" cat "$remote/firmware")"
    done

    for s in /sys/bus/msm_subsys/devices/*; do
        [ -r "$s/name" ] || { log "SUBSYS sin entradas en /sys/bus/msm_subsys/devices"; break; }
        log "SUBSYS ${s##*/} -> $("$B" readlink -f "$s") name=$("$B" cat "$s/name") state=$("$B" cat "$s/state") fw=$("$B" cat "$s/firmware_name") nivel=$("$B" cat "$s/restart_level")"
    done
    log "DEV $("$B" ls -l /dev/subsys_* 2>&1 | "$B" tr '\n' ' ')"

    for uio in /sys/class/uio/uio*; do
        [ -r "$uio/name" ] || continue
        [ "$("$B" cat "$uio/name")" = rmtfs ] || continue
        log "RMTFS /dev/${uio##*/} -> $("$B" readlink -f "$uio") versión=$("$B" cat "$uio/version") bytes=$("$B" cat "$uio/maps/map0/size")"
    done
}
