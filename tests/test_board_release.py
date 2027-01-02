"""tools/board_release.py: the two firmwares of the WTDKP4C5-S1 next to the one of the ESP32-C5 boards."""
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import board_release
from export_web_firmware import export

IDF, COMMIT = 'a' * 40, 'b' * 40
IMAGES = {'0x2000': 'bootloader.bin', '0x8000': 'partition-table.bin', '0xf000': 'ota_data_initial.bin'}


class BoardRelease(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.release = self.root / 'release'
        self.release.mkdir()
        (self.release / 'manifest.json').write_text(json.dumps({'variants': {'esp32c5': {'source': {'commit': COMMIT, 'idf': IDF}}}}))
        (self.release / 'bootloader.bin').write_bytes(b'of the other boards')
        self.artifacts = {'c5': self.artifact('esp32c5', 'esp_sdr.bin', '4MB'), 'p4': self.artifact('esp32p4', 'p4_sdio_test.bin', '16MB')}

    def artifact(self, target, app, flash, commit=COMMIT, images=IMAGES):
        build, profile = self.root / ('build-' + target), target + '-wtdkp4c5-s1'
        (build / 'config').mkdir(parents=True, exist_ok=True)
        (build / 'CMakeCache.txt').write_text('')
        (build / 'config/sdkconfig.json').write_text(json.dumps({'IDF_TARGET': target}))
        files = images | {'0x20000': app}
        for name in files.values():
            (build / name).write_bytes(f'{target} {name}'.encode())
        (build / 'flasher_args.json').write_text(json.dumps(dict(
            extra_esptool_args={'chip': target}, flash_files=files,
            flash_settings={'flash_size': flash, 'flash_mode': 'dio', 'flash_freq': '80m'})))
        out = self.root / f'{profile}-{len(list(self.root.iterdir()))}'
        export(build, out, profile, 'label', commit, True)
        (out / 'build-info.json').write_text(json.dumps({'profile': profile, 'version': commit, 'idf_commit': IDF}))
        return out

    def add(self):
        board_release.add_board(self.artifacts, self.release, self.root / 'scratch')

    def test_everything_to_flash_both_chips(self):
        self.add()
        variants = json.loads((self.release / 'manifest-wtdkp4c5-s1.json').read_text())['variants']
        self.assertEqual({k: v['chip'] for k, v in variants.items()}, {'c5': 'ESP32-C5', 'p4': 'ESP32-P4'})
        for chip, variant in variants.items():
            self.assertEqual([p['offset'] for p in variant['parts']], [0x2000, 0x8000, 0xf000, 0x20000])
            args = (self.release / f'flash_args-wtdkp4c5-s1-{chip}').read_text()
            for part in variant['parts']:
                data = (self.release / part['name']).read_bytes()
                self.assertTrue(data.startswith(b'esp32' + chip.encode()))
                self.assertEqual(hashlib.sha256(data).hexdigest(), part['sha256'])
                self.assertIn(f"{part['offset']:#x} {part['name']}\n", args)
        self.assertEqual(variants['c5']['version'], board_release.version('c5'))
        self.assertEqual(variants['p4']['version'], board_release.version('p4'))

    def test_the_sums_are_of_every_file_and_the_others_stay(self):
        self.add()
        sums = dict(reversed(line.split('  ')) for line in (self.release / 'SHA256SUMS').read_text().splitlines())
        self.assertEqual(set(sums), {p.name for p in self.release.iterdir()} - {'SHA256SUMS'})
        for name, want in sums.items():
            self.assertEqual(hashlib.sha256((self.release / name).read_bytes()).hexdigest(), want)
        self.assertEqual((self.release / 'bootloader.bin').read_bytes(), b'of the other boards')

    def test_a_firmware_of_another_chip_source_or_layout_is_refused(self):
        good = dict(self.artifacts)
        for change, error in ((dict(p4=good['c5']), 'is not the esp32p4'),
                              (dict(c5=self.artifact('esp32c5', 'esp_sdr.bin', '4MB', commit='c' * 40)), 'different sources'),
                              (dict(c5=self.artifact('esp32c5', 'esp_sdr.bin', '4MB', images={'0x2000': 'bootloader.bin'})), 'four images')):
            self.artifacts = good | change
            with self.subTest(error), self.assertRaisesRegex(ValueError, error):
                board_release.add_board(self.artifacts, self.release, self.root / error)


if __name__ == '__main__':
    unittest.main()
