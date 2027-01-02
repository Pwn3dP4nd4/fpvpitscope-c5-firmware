#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
"""Adds the two firmwares of the Wireless-Tag WTDKP4C5-S1 (ESP32-C5 behind an ESP32-P4) to a release folder of tools/espsoup_release.py:
  wtdkp4c5-s1-<c5|p4>-<bootloader|partition-table|ota-data|firmware>.bin, flash_args-wtdkp4c5-s1-<c5|p4>,
  manifest-wtdkp4c5-s1.json (schema 1, the variants c5 and p4) and SHA256SUMS of the whole folder.
manifest.json and the files of the ESP32-C5 boards stay as they are.

  python tools/board_release.py --c5 artifacts/esp32c5-wtdkp4c5-s1 --p4 artifacts/esp32p4-wtdkp4c5-s1 --release release
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

from collect_firmware import collect

ROOT = Path(__file__).resolve().parents[1]
BOARD = 'wtdkp4c5-s1'
IMAGES = {'bootloader.bin': 'bootloader', 'partition-table.bin': 'partition-table', 'ota_data_initial.bin': 'ota-data',
          'esp_sdr.bin': 'firmware', 'p4_sdio_test.bin': 'firmware'}
VERSIONS = {'c5': ('main/families/c5_c6_c61/c5_opt_caps.h', 'FWOPT_VERSION'), 'p4': ('p4/main/bridge_main.c', 'BRIDGE_VERSION')}


def version(chip):
    """The one that the firmware answers"""
    path, name = VERSIONS[chip]
    return re.search(rf'^#define {name} "(.+)"$', (ROOT / path).read_text(encoding='utf-8'), re.MULTILINE)[1]


def add_board(artifacts, release, scratch):
    """artifacts: {'c5': folder of tools/build_firmware.py, 'p4': the other one}"""
    source = json.loads((release / 'manifest.json').read_text())['variants']['esp32c5']['source']
    variants = {}
    for chip, folder in artifacts.items():
        target = 'esp32' + chip
        found = collect(folder, scratch / chip)['variants']          # every image checked against its manifest
        (profile, variant), = found.items()
        if profile != f'{target}-{BOARD}' or variant['target'] != target:
            raise ValueError(f'{folder} is not the {target} firmware of the {BOARD}')
        info = json.loads((folder / 'build-info.json').read_text())
        if info['idf_commit'] != source['idf'] or not source['commit'].startswith(info['version']):
            raise ValueError(f'{folder} and the release are of different sources')
        parts, settings = [], variant['flash_settings']
        for part in variant['parts']:
            name = f"{BOARD}-{chip}-{IMAGES[part['name'].split('-', 1)[1]]}.bin"
            (release / name).write_bytes((scratch / chip / profile / part['name']).read_bytes())
            parts.append(dict(part, name=name))
        if [p['name'].removeprefix(f'{BOARD}-{chip}-') for p in parts] != \
                ['bootloader.bin', 'partition-table.bin', 'ota-data.bin', 'firmware.bin']:
            raise ValueError(f'{folder} has not the four images of the board')
        lines = [f'--{k.replace("_", "-")} {settings[k]}' for k in ('flash_mode', 'flash_freq', 'flash_size')]
        lines += [f"{p['offset']:#x} {p['name']}" for p in parts]
        (release / f'flash_args-{BOARD}-{chip}').write_text('\n'.join(lines) + '\n', newline='\n')
        variants[chip] = {k: variant[k] for k in ('label', 'chip', 'target', 'flash_size', 'flash_settings')} | dict(
            version=version(chip), source=source, parts=parts)
    (release / f'manifest-{BOARD}.json').write_text(json.dumps(dict(schema_version=1, name=f'pitscope-c5 firmware for the {BOARD.upper()}',
                                                                    variants=variants), indent=2) + '\n', newline='\n')
    files = sorted(p.name for p in release.iterdir() if p.name != 'SHA256SUMS')
    (release / 'SHA256SUMS').write_text(''.join(f'{hashlib.sha256((release / f).read_bytes()).hexdigest()}  {f}\n' for f in files), newline='\n')


if __name__ == '__main__':
    import tempfile
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('c5', 'p4', 'release'):
        parser.add_argument('--' + name, type=Path, required=True)
    a = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        add_board(dict(c5=a.c5, p4=a.p4), a.release, Path(tmp))
    print(a.release)
