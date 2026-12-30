"""Default PARLIO pads of each ESP32-C5 board profile."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BOARD = 'CONFIG_ESP_SDR_BOARD_WTDKP4C5_S1'
TO_THE_P4 = {0, 7, 8, 9, 10, 13, 14}  # wake + SDIO, inside the WT01P4C5-S1 module
RESERVED = {11, 12, *range(15, 23), 28}  # UART0, flash, BOOT


def default_pins(board_option):
    """Compile the header as the firmware does and print its pads."""
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        (temp / 'sdkconfig.h').write_text(f'#define {BOARD} 1\n' if board_option else '')
        (temp / 'pins.c').write_text('#include <stdio.h>\n#include "parlio_pins.h"\n'
                                     'int main(void) { int p[8] = PARLIO_PINS_DEFAULT;\n'
                                     'for (int k = 0; k < 8; k++) printf("%d ", p[k]);\nreturn 0; }\n')
        exe = temp / 'pins'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(temp),
                        '-I' + str(ROOT / 'main/families/c5_c6_c61'), str(temp / 'pins.c'), '-o', str(exe)], check=True)
        return [int(p) for p in subprocess.check_output([str(exe)], text=True).split()]


class ParlioPins(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
    def test_standard_c5_keeps_its_pads(self):
        self.assertEqual(default_pins(False), [0, 1, 3, 4, 5, 7, 10, 23])

    @unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
    def test_wtdkp4c5_s1_avoids_the_pads_wired_to_the_p4(self):
        pins = default_pins(True)
        self.assertEqual(pins, [1, 2, 3, 4, 5, 6, 23, 24])
        self.assertFalse(set(pins) & (TO_THE_P4 | RESERVED))

    def test_only_the_board_profile_selects_the_board(self):
        profiles = {p['id']: p for p in json.loads((ROOT / 'firmware-targets.json').read_text())['profiles']}
        self.assertNotIn(BOARD, (ROOT / 'sdkconfig.defaults.esp32c5').read_text())
        board = profiles['esp32c5-wtdkp4c5-s1']
        self.assertEqual(board['target'], 'esp32c5')
        self.assertEqual(board['idf_ref'], profiles['esp32c5']['idf_ref'])
        # the C5 defaults first, the board options on top: nothing is copied
        self.assertEqual(board['sdkconfig'][0], 'sdkconfig.defaults.esp32c5')
        self.assertIn(BOARD + '=y', (ROOT / board['sdkconfig'][-1]).read_text())

    def test_only_the_test_profile_has_the_sdio_test(self):
        option = 'CONFIG_ESP_SDR_SDIO_TEST=y'
        with_test = [p['id'] for p in json.loads((ROOT / 'firmware-targets.json').read_text())['profiles']
                     if isinstance(p.get('sdkconfig'), list) and any(option in (ROOT / d).read_text() for d in p['sdkconfig'])]
        self.assertEqual(with_test, ['esp32c5-wtdkp4c5-s1-sdiotest'])
        for name in ROOT.glob('sdkconfig.defaults*'):
            self.assertEqual(option in name.read_text(), name.name.endswith('-sdiotest'), name.name)


if __name__ == '__main__':
    unittest.main()
