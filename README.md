# Trialito - ASIO 3 Audio Devices

> **Based on [Dualito](https://github.com/80Legacy/dualito-asio-dual-audio-devices), created by [80Legacy](https://github.com/80Legacy).**
> The core of this driver is their work. Trialito extends it from two devices to three. See [CREDITS](CREDITS.md).
>
> **Basado en [Dualito](https://github.com/80Legacy/dualito-asio-dual-audio-devices), creado por [80Legacy](https://github.com/80Legacy).**
> La base de este driver es su trabajo. Trialito lo amplía de dos equipos a tres.

**Use up to three audio interfaces at the same time in one Windows DAW.** Trialito is a free, open-source
64-bit ASIO driver that joins up to three ASIO interfaces, even from different brands, into one device.

[Español más abajo](#español)

> **Beta.** It works on the author's studio, but few combinations have been tested. Make a long test recording
> before you trust it with an important session, and keep the monitors down the first time.

Trialito is a modified version (December 2026) of [Dualito 1.3.1 by 80Legacy](https://github.com/80Legacy/dualito-asio-dual-audio-devices),
which joins two devices. All the original engineering is theirs. Trialito is a separate project, not affiliated
with or supported by its author: **please report problems here, not there**. Both can be installed together.
If you only need two interfaces, try Dualito first.

## Install

1. Install the ASIO driver of **each** interface. Trialito joins them, it does not replace them.
2. Download `Trialito-0.1.1.zip` from [Releases](https://github.com/hmiranda14/trialito/releases) and choose **Extract all**.
3. Close the DAW, run `INSTALL.bat` and accept the administrator prompt. The files are not code-signed, so Windows may warn you.
4. Open **Trialito** from the Start menu, choose the devices, tick what records and what plays, and save.
5. In the DAW choose **Trialito - 3 Audio Devices**.

Use the interface with your speakers as the main clock. To remove it, run `UNINSTALL.bat`.

## What changed from Dualito

- Up to three devices. Each one that is not the main clock has its own drift correction.
- Uneven drivers get larger blocks, a wider margin and "Pro Audio" thread priority. The Line 6 Helix needed it.
- After a dropout it resynchronizes gently, so one dropout does not cause the next.
- The log says which device had the dropouts.

## What has been tested

| Status | What |
|---|---|
| Tested | Windows 11: SSL BiG SiX + Audient EVO 16 + Line 6 Helix LT, 48 in / 48 out, 48 kHz, block 256, 10 minutes, 0 dropouts (test program, simulated DAW load) |
| Tested | Simulated devices: channels, latency, unplugging, re-amping routes |
| **Known problem** | Version 0.1 had Helix dropouts in Studio One (329 and 403 in two sessions). 0.1.1 and another USB port followed; **not confirmed in the DAW yet** |
| **Not tested** | Other interfaces, other DAWs, Windows 10, sessions longer than 10 minutes |

- Latency is higher than with one interface. The test above reported 22.5 ms in and 43.8 ms out. Monitor through your hardware.
- Connect the interfaces straight to the PC. Avoid the USB ports of keyboards and monitors.
- With the DAW open, the Trialito window shows sync and dropouts. The log is `%APPDATA%\Trialito\driver.log`.

**Tried it?** Open an [issue](https://github.com/hmiranda14/trialito/issues) with your interfaces, DAW, sample rate, block size and that log.

## Build

Visual Studio Build Tools with C++: `powershell -ExecutionPolicy Bypass -File build.ps1`, then `install.ps1` as administrator.
Tests: `bridge_test`, `system_test TrialitoDriver.dll [test] [seconds]`. Real devices with silent outputs: `live_test`.

## License

[GPL-3.0](LICENSE), like the original. ASIO SDK headers are used under their GPLv3 option ([license](third_party/asio/LICENSE.txt)).
ASIO is a registered trademark of Steinberg Media Technologies GmbH. Not affiliated with any brand mentioned here. No warranty.

---

## Español

**Usa hasta tres interfaces de audio a la vez en un solo DAW de Windows**, aunque sean de marcas distintas. Gratis y de código abierto.

> **Beta.** Funciona en el estudio del autor, pero se han probado pocas combinaciones. Haz una grabación larga de prueba
> antes de usarlo en una sesión importante, y baja los monitores la primera vez.

Es una versión modificada de [Dualito, de 80Legacy](https://github.com/80Legacy/dualito-asio-dual-audio-devices), que une dos equipos
y es la base de todo esto. Es un proyecto aparte: **reporta los problemas aquí, no allá**. Si solo necesitas dos interfaces, prueba Dualito primero.

1. Instala el driver ASIO de **cada** interfaz.
2. Descarga `Trialito-0.1.1.zip` de [Releases](https://github.com/hmiranda14/trialito/releases) y elige **Extraer todo**.
3. Cierra el DAW, abre `INSTALL.bat` y acepta el permiso de administrador. No está firmado, así que Windows puede avisarte.
4. Abre **Trialito**, elige los equipos, marca cuáles graban y cuáles suenan, y guarda.
5. En el DAW elige **Trialito - 3 Audio Devices**.

**Probado:** SSL BiG SiX + Audient EVO 16 + Line 6 Helix LT a 48 kHz, 10 minutos sin cortes con el programa de prueba.
**Problema conocido:** la versión 0.1 tuvo cortes con el Helix en Studio One; la 0.1.1 todavía no se ha confirmado en el DAW.
La latencia es mayor que con una sola interfaz: óyete por tu consola o tu equipo, no por el DAW.
Conecta las interfaces directo al PC, no al teclado ni al monitor.

¿Lo probaste? Abre un [issue](https://github.com/hmiranda14/trialito/issues) con tus equipos, el DAW y el archivo `%APPDATA%\Trialito\driver.log`.
