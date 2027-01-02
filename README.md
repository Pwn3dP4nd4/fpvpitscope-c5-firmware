# pitscope-c5 firmware

Firmware that turns an **ESP32-C5** board into the 5.8 GHz receiver of
[FPV-PitScope](https://github.com/Pwn3dP4nd4/FPV-PitScope): it scans the band for analog FPV video transmitters
and demodulates their video on the chip, so the app can show the picture of a drone with a board that costs a
few euros. It is a fork of [ESPsoup firmware](https://github.com/pit711/espsoup-firmware), itself a fork of
[ESPARGOS ESP-SDR](https://github.com/ESPARGOS/esp-sdr), and keeps their protocol.

## What it does

* **Band scan:** device-side panorama and spectra (`SWEEP`, `SPEC`) to find the transmitters on 5.8 GHz.
* **Analog FPV video:** the FM video is demodulated on the chip (`VFM`): PAL or NTSC, colour or black and white,
  sent as compressed lines (`VFMZ`) over native USB. Live, NTSC with colour: about 13,800 of the ~15,700 lines
  per second at 96 px, against ~7,200 with plain ESPsoup 0.7.1.
* **USB or UART:** the same text protocol on the native USB and on UART0 (GPIO11 TX / GPIO12 RX).

What we have measured, what did not work and what is left to test is in the
[wiki](https://github.com/Pwn3dP4nd4/fpvpitscope-c5-firmware/wiki) (English and Spanish).

New features are announced by new `CAPS` tokens, so FPV-PitScope also works with plain ESPsoup, and other
ESP-SDR clients keep working with this firmware.

## Boards

ESP32-C5 boards with a **native USB** port and 2 MB of flash or more. Tested on ESP32-C5-DevKitC-1 type boards
and on the Seeed Studio XIAO ESP32-C5 (chip rev 1.0).

**Wireless-Tag WTDKP4C5-S1** (ESP32-C5 plus ESP32-P4): the P4 decodes the video in full colour, 544 px per line,
and sends it in JPEG or H.264. It has its own firmware for both chips, in the same release:
[guide](docs/p4-bridge.md) (in Spanish), [measurements](https://github.com/Pwn3dP4nd4/fpvpitscope-c5-firmware/wiki/WTDKP4C5-S1-board).
Tested on version 1V3 with the N16R32X module.

## Install

* **Web installer** (Chrome or Edge on a computer, Web Serial):
  [pwn3dp4nd4.com/FPV-PitScope/c5-firmware](https://pwn3dp4nd4.com/FPV-PitScope/c5-firmware/), also in
  FPV-PitScope under **Help**. It flashes a fixed release and checks its SHA-256. For the WTDKP4C5-S1, choose it
  under *Board*: both chips through its USB-C J1. The first time, the C5 also needs a serial adapter on J7.
* **esptool**, for a board with only an ESP32-C5, from the files of the [latest release](https://github.com/Pwn3dP4nd4/fpvpitscope-c5-firmware/releases/latest)
  (`bootloader.bin`, `partition-table.bin`, `pitscope-c5-firmware-<version>-esp32c5.bin`, `flash_args`) in one
  folder:

  ```sh
  python -m esptool --chip esp32c5 -p PORT -b 921600 write-flash @flash_args
  ```

  Back up the old flash first if you want to keep it (`read-flash 0 ALL backup.bin`).

The board answers `FWOPT?` with `FWOPT <version> pitscope-c5 rx-only C5`.

## Changes from ESPsoup 0.7.1

Details and measurements in [docs/espsoup-c5.md](docs/espsoup-c5.md).

* **Compressed video lines** (`VFMZ`, `VFZ` frames): about twice the lines in the same USB bandwidth.
* **FM discriminator in the BitScrambler** (`VFMSRC 2`, `VFMBS`), the default in every build: 3.55 instead of
  5.04 CPU cycles per byte, which leaves the CPU room to slice the extra lines. Falls back to the CPU
  discriminator if the BitScrambler cannot be opened.
* **CPU governor** for `VFM`: an overloaded CPU drops whole lines, evenly spread, instead of input samples, so
  the sync holds. It sheds by 4/256 and recovers by 16/256.
* **Adaptive PARLIO window** during `VFM` (`PWIN`): far fewer relocks in fades.
* **Cheaper colour**, which only takes the CPU time the luma leaves.
* **No console:** nothing but the protocol goes over the USB. On a C5 rev 1.0 the USB console left the board
  mute after many power-ons, until it was reset.

## Releases and building

A tag `v<version>` that matches `FWOPT_VERSION` (`main/families/c5_c6_c61/c5_opt_caps.h`) makes the CI build
and publish the release files (images, `manifest.json`, `flash_args`, `SHA256SUMS`), with the notes in
`docs/release-notes/v<version>.md`. The files of the WTDKP4C5-S1 start with `wtdkp4c5-s1-` and are listed in
`manifest-wtdkp4c5-s1.json` ([tools/board_release.py](tools/board_release.py)). The CI builds only the ESP32-C5
and both chips of the WTDKP4C5-S1: the code of the other chips comes unchanged from ESPsoup / ESP-SDR and is not built or tested
here.

To build it yourself, check out the ESP-IDF commit pinned for `esp32c5` in
[firmware-targets.json](firmware-targets.json), run its `install.sh esp32c5` and source `export.sh`, then:

```sh
git submodule update --init
python tools/build_firmware.py --profile esp32c5 --version dev --output artifacts
```

The profiles of the WTDKP4C5-S1 are `esp32c5-wtdkp4c5-s1` and `esp32p4-wtdkp4c5-s1`.

`python3 -m unittest discover -s tests` runs the host checks.

## Protocol

Newline-terminated ASCII commands and text replies, some followed by binary data; one client at a time. `INFO`,
`CAPS` and `LIMITS?` say what the board supports, and errors come back as `ERR <reason>`.

* [docs/espsoup-c5.md](docs/espsoup-c5.md): commands, frames, measurements and limits of the ESP32-C5
* [docs/rx-controls.md](docs/rx-controls.md): gain, bandwidth and tuning
* [docs/p4-bridge.md](docs/p4-bridge.md): commands and frames of the ESP32-P4 bridge (in Spanish)
* [ESP-SDR](https://github.com/ESPARGOS/esp-sdr#readme): the base protocol, raw I/Q captures and the other ESP32 chips

## Credits and license

Based on the work of Peter Holzhauser ([ESPsoup](https://github.com/pit711/espsoup-firmware)) and of Florian
Euchner, Zoltan Doczi and the [ESPARGOS](https://espargos.net/) team
([ESP-SDR](https://github.com/ESPARGOS/esp-sdr)), who found how to read raw radio samples from these chips. As
ESP-SDR says of its own code, parts of the firmware are AI-generated.

GPL-3.0, like ESPsoup and ESP-SDR, and without any warranty: see [LICENSE](LICENSE), and [NOTICE](NOTICE) for the
origin of each part and the third-party components. Whoever distributes binaries must also offer their source code.
