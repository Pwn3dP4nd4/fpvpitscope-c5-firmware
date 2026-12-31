"""The QP that the ESP32-P4 bridge gives to its H.264 encoder (p4/main/h264_rate.c)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TARGET = 10000


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class Rate(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.temp.name) / 'h264_rate')
        subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'p4/main'), str(ROOT / 'tests/h264_rate_host.c'),
                        str(ROOT / 'p4/main/h264_rate.c'), '-o', cls.exe, '-lm'], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def frames(self, *args):
        out = subprocess.run([self.exe, *map(str, args)], stdout=subprocess.PIPE, check=True).stdout.decode()
        return [tuple(map(int, line.split())) for line in out.splitlines()]

    def test_settles_near_the_bytes_and_does_not_swing(self):
        for halve in (6, 3, 2):                                    # a detailed picture, and the noise
            for at30 in (3000, 12000, 25000):
                with self.subTest(halve=halve, at30=at30):
                    late = self.frames(at30, halve, TARGET)[45:]
                    qps, mean = [q for q, _ in late], sum(b for _, b in late) / len(late)
                    self.assertLessEqual(max(qps) - min(qps), 2)
                    self.assertTrue(0.75 * TARGET < mean < 1.3 * TARGET or qps[0] in (20, 40), mean)

    def test_a_burst_of_noise_is_cut_soon_and_the_quality_comes_back(self):
        f = self.frames(12000, 6, TARGET, 50)
        before = f[49][0]
        self.assertGreater(f[52][0], before + 5)
        self.assertLessEqual(abs(f[90][0] - before), 2)

    def test_stays_within_its_limits(self):
        self.assertEqual(self.frames(500, 6, TARGET)[-1][0], 20)
        self.assertEqual(self.frames(900000, 6, TARGET)[-1][0], 40)


if __name__ == '__main__':
    unittest.main()
