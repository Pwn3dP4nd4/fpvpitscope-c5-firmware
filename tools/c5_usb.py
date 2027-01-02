#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
"""Updates the firmware of the ESP32-C5 of the WTDKP4C5-S1 through the USB of the P4, without the serial adapter (docs/p4-bridge.md).
The C5 receives it itself (ota_command.h): its firmware has to work and know OTA.  Without --write it only says which one it has.

  python tools/c5_usb.py --port COM14 build-esp32c5-wtdkp4c5-s1/esp_sdr.bin
  python tools/c5_usb.py --port COM14 --write build-esp32c5-wtdkp4c5-s1/esp_sdr.bin
"""
import argparse
import re
import struct
import sys
import time
from pathlib import Path

from bridge_test import start
from sdio_speed import TestError, open_port

PIECE = 1024                  # OTA_PIECE: the C5 answers each one
CHIP_ESP32C5 = 0x17
BRIDGE = (0, 8, 1)            # the bridges before it lose part of a piece (USB_PORT_RX)
PIECE_S, END_S = 5, 20        # the end: the C5 checks the SHA-256 of the whole file
START_S = 12                  # the start of the C5 and of the link


def elf_of(data):
    """First bytes of the SHA-256 of the ELF, as OTA? tells them; only of an ESP32-C5 firmware"""
    if len(data) < 0x120 or data[0] != 0xe9 or struct.unpack_from('<H', data, 12)[0] != CHIP_ESP32C5 or \
            struct.unpack_from('<I', data, 0x20)[0] != 0xabcd5432:
        raise TestError('the file is not a firmware of the ESP32-C5 (esp_sdr.bin)')
    return data[0xb0:0xb8].hex()


def escaped(piece):
    """Without line feeds (ota_receive.h)"""
    return piece.replace(b'\x1b', b'\x1b\x02').replace(b'\n', b'\x1b\x01')


def wait_line(h, start_, timeout):
    data = h.collect(start_.encode(), timeout)
    found = re.findall(rb'(?:^|\n)((?:ERR|' + re.escape(start_.encode()) + rb')[ -~]*)\r?\n', data)
    if not found or found[-1].startswith(b'ERR'):
        raise TestError(found[-1].decode() if found else f'the C5 does not answer: {ascii(data[-60:])}')


def firmware(h):
    """(slot, 'new' or 'kept', elf)"""
    words = h.ask('OTA?', 'OTA ota').split()
    return words[1], words[2], words[4]


def restart(h, log):
    """The firmware that answers after a reset, or None"""
    h.ask('P4RESET')
    end = time.monotonic() + START_S
    while time.monotonic() < end:
        time.sleep(0.5)
        try:
            return firmware(h)
        except TestError:
            pass
    log('no answer after the reset')
    return None


def send(h, data, log):
    t0 = time.monotonic()
    h.port.reset_input_buffer()
    h.port.write(f'OTA {len(data)}\n'.encode())
    wait_line(h, 'OTA ready', PIECE_S)
    try:
        for at in range(0, len(data), PIECE):
            h.port.write(escaped(data[at:at + PIECE]))
            wait_line(h, '+', PIECE_S)
            if at // PIECE % 200 == 199:
                log(f'{100 * at // len(data)} %')
    except BaseException:
        h.port.write(b'\n')                  # the C5 gives up at once
        log(f'stopped at byte {at} of {len(data)}')
        time.sleep(0.2)
        h.port.write(b'P4?\n')               # ioerr: lost between the P4 and the C5
        log(ascii(h.collect(b'P4 ', 1)))
        raise
    h.port.write(b'\n')
    wait_line(h, 'OTA done', END_S)
    log(f'{len(data)} bytes received and checked by the C5 in {time.monotonic() - t0:.1f} s')


def update(h, data, before, keep, log):
    """Sends it, starts it and keeps it if it answers.  What is wrong"""
    send(h, data, log)
    now = restart(h, log)
    if now and now[2] == elf_of(data) and keep:
        h.ask('OTA KEEP')
        now = firmware(h)
        log('now: ' + ' '.join(now))
        return [] if now[1] == 'kept' else ['the C5 has not kept the new firmware']
    if now and now[2] == elf_of(data):
        log('the new firmware answers; not kept, to see it go back')
    back = restart(h, log)
    log('now: ' + (' '.join(back) if back else 'nothing'))
    if not back or back[2] != before[2]:
        return ['the C5 has not gone back to its previous firmware' + ('' if back else ': it does not answer')]
    return [] if not keep else ['the new firmware does not work; the C5 is back with the previous one']


def run(port, data, writing=False, go_back=False, log=print):
    elf = elf_of(data)
    h, _ = start(port, log)
    h.ask('P4RAW 0 0')                      # its video off
    if 'OTA' not in h.ask('CAPS', 'CAPS ').split():
        raise TestError('the firmware of the C5 does not know OTA yet: write it once with the serial adapter')
    before = firmware(h)
    log('the C5 has: ' + ' '.join(before))
    if before[1] == 'new':                  # a program that ended before keeping it
        h.ask('OTA KEEP')
    if before[2] == elf:
        log('it is the firmware of the file')
        return []
    log(f'the file is another one: {elf}')
    if not writing and not go_back:
        return []
    if tuple(map(int, h.ask('P4?', 'P4 ').split()[1].split('.'))) < BRIDGE:
        raise TestError('the bridge of the P4 is too old: write it first (c5_usb.ps1 -FlashP4)')
    return update(h, data, before, not go_back, log)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--port', required=True, help='USB serial port of the P4')
    p.add_argument('--write', action='store_true', help='update, if the C5 has another one')
    p.add_argument('--go-back', action='store_true', help='test: start the new one without keeping it, and see the previous one return')
    p.add_argument('file', help='esp_sdr.bin of the build')
    a = p.parse_args()
    try:
        data = Path(a.file).read_bytes()
        with open_port(a.port) as port:
            found = run(port, data, a.write, a.go_back)
    except (TestError, OSError) as e:
        found = [str(e)]
    print('RESULT ' + ('; '.join(found) or 'OK'))
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
