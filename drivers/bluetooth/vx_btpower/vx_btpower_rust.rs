// SPDX-License-Identifier: GPL-2.0

//! sweet: `/dev/btpower` para la HAL QTI de Bluetooth (bluetooth@1.0-qti), en Rust.
//!
//! Mismo comportamiento que `vx_btpower.c`: la HAL enciende el WCN3990 con los
//! ioctls de `bluetooth-power.c` de msm-4.14 y luego habla HCI por `/dev/ttyHS0`.
//! `BT_CMD_PWR_CTRL` enciende io, xtal, core y pa en ese orden (y apaga al revés),
//! con la tensión y la carga del DT. `BT_CMD_SLIM_TEST` devuelve 0.
//!
//! Nodo DT (como `bt_wcn3990` de `sdmmagpie.dtsi`), con n = io, xtal, core y pa:
//!
//! ```text
//! compatible = "qca,wcn3990";
//! qca,bt-vdd-<n>-supply; qca,bt-vdd-<n>-voltage-level = <min max>;
//! qca,bt-vdd-<n>-current-level = <uA>;
//! ```
//!
//! El estado de cada regulador va en su tipo (`Regulator<Enabled>` o
//! `Regulator<Disabled>`): no se puede apagar dos veces ni olvidar encendido.

use kernel::{
    c_str,
    device::{Core, Device},
    fs::File,
    miscdevice::{MiscDevice, MiscDeviceOptions, MiscDeviceRegistration},
    new_mutex, of, platform,
    prelude::*,
    regulator::{Disabled, Enabled, Regulator, Voltage},
    sync::{aref::ARef, Arc, ArcBorrow, Mutex},
};

const BT_CMD_SLIM_TEST: u32 = 0xbfac;
const BT_CMD_PWR_CTRL: u32 = 0xbfad;
const BT_CMD_CHIPSET_VERS: u32 = 0xbfae;

/// Alimentación, tensión y carga de cada línea, en orden de encendido.
const LINEAS: [(&CStr, &CStr, &CStr); 4] = [
    (
        c_str!("qca,bt-vdd-io"),
        c_str!("qca,bt-vdd-io-voltage-level"),
        c_str!("qca,bt-vdd-io-current-level"),
    ),
    (
        c_str!("qca,bt-vdd-xtal"),
        c_str!("qca,bt-vdd-xtal-voltage-level"),
        c_str!("qca,bt-vdd-xtal-current-level"),
    ),
    (
        c_str!("qca,bt-vdd-core"),
        c_str!("qca,bt-vdd-core-voltage-level"),
        c_str!("qca,bt-vdd-core-current-level"),
    ),
    (
        c_str!("qca,bt-vdd-pa"),
        c_str!("qca,bt-vdd-pa-voltage-level"),
        c_str!("qca,bt-vdd-pa-current-level"),
    ),
];

enum Linea {
    Apagada(Regulator<Disabled>),
    Encendida(Regulator<Enabled>),
}

struct Alimentacion {
    nombre: &'static CStr,
    /// Solo es `None` mientras cambia de estado.
    linea: Option<Linea>,
    tension: Option<(Voltage, Voltage)>,
    carga_ua: i32,
}

impl Alimentacion {
    fn configurar(&self, reg: &Regulator<Disabled>) -> Result {
        if let Some((min, max)) = self.tension {
            if reg.count_voltages() > 0 {
                reg.set_voltage(min, max)?;
            }
        }
        if self.carga_ua != 0 {
            reg.set_load(self.carga_ua)?;
        }
        Ok(())
    }

    fn encender(&mut self) -> Result {
        let reg = match self.linea.take() {
            Some(Linea::Apagada(reg)) => reg,
            ya_encendida => {
                self.linea = ya_encendida;
                return Ok(());
            }
        };

        if let Err(error) = self.configurar(&reg) {
            self.linea = Some(Linea::Apagada(reg));
            return Err(error);
        }

        let (linea, res) = match reg.try_into_enabled() {
            Ok(reg) => (Linea::Encendida(reg), Ok(())),
            Err(fallo) => (Linea::Apagada(fallo.regulator), Err(fallo.error)),
        };
        self.linea = Some(linea);
        res
    }

    fn apagar(&mut self, dev: &Device) {
        let reg = match self.linea.take() {
            Some(Linea::Encendida(reg)) => reg,
            ya_apagada => {
                self.linea = ya_apagada;
                return;
            }
        };

        self.linea = Some(match reg.try_into_disabled() {
            Ok(reg) => {
                if self.carga_ua != 0 {
                    // Quitar la carga es solo ahorro: con la línea apagada no importa si falla.
                    let _ = reg.set_load(0);
                }
                Linea::Apagada(reg)
            }
            Err(fallo) => {
                dev_err!(
                    dev,
                    "{}: error {} al apagar\n",
                    self.nombre,
                    fallo.error.to_errno()
                );
                Linea::Encendida(fallo.regulator)
            }
        });
    }
}

struct Estado {
    lineas: KVec<Alimentacion>,
    encendido: i32,
}

impl Estado {
    fn apagar(&mut self, dev: &Device) {
        for linea in self.lineas.iter_mut().rev() {
            linea.apagar(dev);
        }
    }

    fn encender(&mut self, dev: &Device) -> Result {
        for i in 0..self.lineas.len() {
            if let Err(error) = self.lineas[i].encender() {
                dev_err!(
                    dev,
                    "{}: error {} al encender\n",
                    self.lineas[i].nombre,
                    error.to_errno()
                );
                self.apagar(dev);
                return Err(error);
            }
        }
        Ok(())
    }
}

#[pin_data]
struct BtPower {
    dev: ARef<Device>,
    #[pin]
    estado: Mutex<Estado>,
}

impl BtPower {
    fn new(dev: &Device) -> Result<Arc<Self>> {
        let nodo = dev.fwnode().ok_or(ENODEV)?;
        let mut lineas = KVec::with_capacity(LINEAS.len(), GFP_KERNEL)?;

        for (nombre, tension, carga) in LINEAS {
            let reg = Regulator::<Disabled>::get(dev, nombre).inspect_err(|e| {
                // EPROBE_DEFER es normal en el arranque: se reintenta solo.
                if *e != EPROBE_DEFER {
                    dev_err!(dev, "{}: error {}\n", nombre, e.to_errno());
                }
            })?;
            let tension = nodo
                .property_read::<[u32; 2]>(tension)
                .optional()
                .filter(|[_, max]| *max != 0)
                .map(|[min, max]| {
                    (
                        Voltage::from_microvolts(min as i32),
                        Voltage::from_microvolts(max as i32),
                    )
                });

            lineas.push(
                Alimentacion {
                    nombre,
                    linea: Some(Linea::Apagada(reg)),
                    tension,
                    carga_ua: nodo.property_read::<u32>(carga).or(0) as i32,
                },
                GFP_KERNEL,
            )?;
        }

        Arc::pin_init(
            pin_init!(Self {
                dev: dev.into(),
                estado <- new_mutex!(Estado { lineas, encendido: 0 }),
            }),
            GFP_KERNEL,
        )
    }

    fn control(&self, arg: usize) -> Result<isize> {
        let nuevo = arg as i32;
        let mut estado = self.estado.lock();

        dev_info!(
            self.dev,
            "BT_CMD_PWR_CTRL {} (antes {})\n",
            arg,
            estado.encendido
        );
        if estado.encendido != nuevo {
            if nuevo != 0 {
                estado.encender(&self.dev)?;
            } else {
                estado.apagar(&self.dev);
            }
            estado.encendido = nuevo;
        }
        Ok(0)
    }

    fn orden(&self, cmd: u32, arg: usize) -> Result<isize> {
        match cmd {
            BT_CMD_SLIM_TEST => Ok(0),
            BT_CMD_PWR_CTRL => self.control(arg),
            BT_CMD_CHIPSET_VERS => {
                dev_info!(self.dev, "BT_CMD_CHIPSET_VERS {:#x}\n", arg as u32);
                Ok(0)
            }
            _ => Err(ENOIOCTLCMD),
        }
    }
}

/// Datos de `/dev/btpower`: cada descriptor abierto guarda su propia referencia.
struct Nodo(Arc<BtPower>);

#[vtable]
impl MiscDevice for Nodo {
    type File = Arc<BtPower>;

    fn open(_file: &File, misc: &MiscDeviceRegistration<Self>) -> Result<Self::File> {
        Ok(misc.0.clone())
    }

    fn ioctl(bt: ArcBorrow<'_, BtPower>, _file: &File, cmd: u32, arg: usize) -> Result<isize> {
        bt.orden(cmd, arg)
    }

    // `arg` es un número, no un puntero: igual en 32 y 64 bits.
    #[cfg(CONFIG_COMPAT)]
    fn compat_ioctl(
        bt: ArcBorrow<'_, BtPower>,
        _file: &File,
        cmd: u32,
        arg: usize,
    ) -> Result<isize> {
        bt.orden(cmd, arg)
    }
}

#[pin_data(PinnedDrop)]
struct Controlador {
    #[pin]
    _misc: MiscDeviceRegistration<Nodo>,
    bt: Arc<BtPower>,
}

kernel::of_device_table!(
    OF_TABLE,
    MODULE_OF_TABLE,
    <Controlador as platform::Driver>::IdInfo,
    [(of::DeviceId::new(c_str!("qca,wcn3990")), ())]
);

impl platform::Driver for Controlador {
    type IdInfo = ();
    const OF_ID_TABLE: Option<of::IdTable<Self::IdInfo>> = Some(&OF_TABLE);

    fn probe(
        pdev: &platform::Device<Core>,
        _info: Option<&Self::IdInfo>,
    ) -> Result<Pin<KBox<Self>>> {
        let bt = BtPower::new(pdev.as_ref())?;
        let opciones = MiscDeviceOptions {
            name: c_str!("btpower"),
        };
        let este = KBox::try_pin_init(
            try_pin_init!(Self {
                _misc <- MiscDeviceRegistration::register(opciones, Ok(Nodo(bt.clone()))),
                bt,
            }),
            GFP_KERNEL,
        )?;

        dev_info!(pdev.as_ref(), "sweet btpower (Rust): /dev/btpower listo\n");
        Ok(este)
    }
}

#[pinned_drop]
impl PinnedDrop for Controlador {
    fn drop(self: Pin<&mut Self>) {
        let mut estado = self.bt.estado.lock();

        // Un descriptor aún abierto conserva `bt`: sin líneas, sus órdenes ya no
        // encienden nada y los reguladores se devuelven aquí.
        estado.apagar(&self.bt.dev);
        estado.lineas.clear();
        estado.encendido = 0;
    }
}

kernel::module_platform_driver! {
    type: Controlador,
    name: "vx_btpower_rust",
    authors: ["ELEMENT-vortex"],
    description: "sweet: /dev/btpower para la HAL QTI de Bluetooth (WCN3990), en Rust",
    license: "GPL",
}
