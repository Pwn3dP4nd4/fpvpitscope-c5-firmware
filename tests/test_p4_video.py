"""The colour video that the ESP32-P4 decodes from the phase codes of the C5 (p4/main/video.c, main/common/phase_proto.h),
from a synthetic transmitter (tests/video_host.c)."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from bridge_test import DRAW_CRC
PX = 544                                 # one per 0.1 us
LEFT, ACTIVE = {'pal': 12, 'ntsc': 9}, {'pal': 520, 'ntsc': 526}         # pixels before the active line, and of it
# (Y, U, V) of the bars at 75 %, JPEG levels
BARS = ((191, 128, 128), (169, 32, 143), (134, 160, 32), (112, 64, 48), (79, 192, 208), (57, 96, 223), (22, 223, 112), (0, 128, 128))
ROWS = {'pal': 288, 'ntsc': 240}
STANDARD = {288: 'pal', 240: 'ntsc'}


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class Video(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.temp.name) / 'video')
        subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'p4/main'), '-I' + str(ROOT / 'main/common'),
                        '-I' + str(ROOT / 'main/families/c5_c6_c61'), str(ROOT / 'tests/video_host.c'), str(ROOT / 'p4/main/video.c'), str(ROOT / 'p4/main/video_draw.c'),
                        str(ROOT / 'p4/main/draw_pool.c'), '-o', cls.exe, '-lm', '-pthread'], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def receive(self, standard, **options):
        """(fields, statistics, the last picture of each parity)"""
        out = Path(self.temp.name) / 'fields.yuv'
        text = subprocess.run([self.exe, 'field', standard, f'out={out}', *(f'{k}={v}' for k, v in options.items())],
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True, text=True).stdout
        read = lambda line: {k: int(v) for k, v in re.findall(r'(\w+) (-?\d+)', line)}
        lines = text.splitlines()
        size = 2 * PX * ROWS[standard]
        data = out.read_bytes()
        return [read(s[6:]) for s in lines if s.startswith('FIELD')], read(lines[-1][6:]), (data[:size], data[size:])

    @staticmethod
    def colour(picture, rows, first, last):
        """Mean (Y, U, V) of the middle of each bar, over some rows"""
        found = []
        for bar in range(8):
            at, n, total = (LEFT[STANDARD[rows]] + bar * ACTIVE[STANDARD[rows]] // 8 + 28) & ~1, 7, [0, 0, 0]
            for r in range(first, last):
                row = picture[2 * PX * r:2 * PX * (r + 1)]
                total[0] += sum(row[2 * at:2 * (at + 2 * n):2]); total[1] += 2 * sum(row[2 * at + 1:2 * (at + 2 * n):4]); total[2] += 2 * sum(row[2 * at + 3:2 * (at + 2 * n):4])
            found.append(tuple(t / (2 * n * (last - first)) for t in total))
        return found

    def assertBars(self, picture, rows, tolerance):
        for got, want in zip(self.colour(picture, rows, rows // 10, rows * 4 // 10), BARS):
            for g, w in zip(got, want):
                self.assertAlmostEqual(g, w, delta=tolerance, msg=f'{got} instead of {want}')

    def test_bars_come_out_with_their_colours(self):
        cases = (dict(), dict(ppm=40, off=-1.5e6), dict(ppm=-40, off=2.2e6), dict(pol=-1, off=1e6), dict(snr=16))
        for standard, rows in ROWS.items():
            for options in cases:
                with self.subTest(standard=standard, **options):
                    fields, stats, pictures = self.receive(standard, **options)
                    self.assertGreaterEqual(len(fields), 5)
                    self.assertEqual({(f['rows'], f['missing'], f['ntsc'], f['colour']) for f in fields[2:]}, {(rows, 0, int(standard == 'ntsc'), 1)})
                    self.assertEqual([f['second'] for f in fields], [(fields[0]['second'] + k) % 2 for k in range(len(fields))])
                    self.assertEqual(stats['relocks'], 0)
                    for p in pictures:
                        self.assertBars(p, rows, 14 if 'snr' in options else 8)

    def test_every_line_has_the_detail_of_the_signal(self):
        """Stripes of 1.25 MHz from black to white: with the 256 pixels of the C5 they are three pixels wide"""
        for standard, rows in ROWS.items():
            with self.subTest(standard=standard):
                for p in self.receive(standard, ms=100)[2]:
                    for r in range(rows * 47 // 100, rows * 68 // 100):
                        y = p[2 * PX * r:2 * PX * (r + 1):2]
                        self.assertGreater(max(y[250:490]) - min(y[250:490]), 220)
                        at = max(range(80, 130), key=y.__getitem__)          # the bar at 10..10.4 us
                        self.assertAlmostEqual(at, LEFT[standard] + 101.5, delta=1.5)

    def test_the_lines_come_out_the_same_whoever_draws_them(self):
        for standard in ROWS:
            alone = self.receive(standard, ms=100, lose=40)
            for threads in (1, 2, 4):
                with self.subTest(standard=standard, threads=threads):
                    self.assertEqual(self.receive(standard, ms=100, lose=40, threads=threads), alone)

    def test_grey_has_no_colour(self):
        for standard, rows in ROWS.items():
            with self.subTest(standard=standard):
                p = self.receive(standard, ms=100)[2][0]
                for k in range(6):
                    x = LEFT[standard] + (2 * k + 1) * ACTIVE[standard] // 12 & ~1
                    rows_ = range(rows * 75 // 100, rows * 95 // 100)
                    mean = [sum(p[2 * PX * r + 2 * x + c] for r in rows_) / len(rows_) for c in (0, 1, 3)]
                    self.assertAlmostEqual(mean[0], 51 * k, delta=5)
                    self.assertAlmostEqual(mean[1], 128, delta=4)
                    self.assertAlmostEqual(mean[2], 128, delta=4)

    def test_lost_packets_cost_only_their_lines(self):
        for standard, rows in ROWS.items():
            with self.subTest(standard=standard):
                fields, stats, pictures = self.receive(standard, lose=40)
                self.assertEqual(stats['relocks'], 0)
                self.assertTrue(all(0 < f['missing'] <= 12 for f in fields[1:-1]), fields)
                for p in pictures:
                    self.assertBars(p, rows, 8)

    def test_fields_that_nobody_wants_are_not_drawn(self):
        """And the next ones come out as well as if they had been"""
        _, stats, pictures = self.receive('ntsc', **{'pass': 2, 'ms': 150})
        self.assertEqual(stats['drawn'], 240 * stats['fields'])
        self.assertGreater(stats['passed'], stats['fields'])
        for p in pictures:
            self.assertBars(p, 240, 8)

    def test_frequencies_are_those_of_the_transmitter(self):
        fields, _, _ = self.receive('ntsc', off=1.5e6, ms=80)
        self.assertAlmostEqual(fields[-1]['blank'], 1500, delta=30)
        self.assertAlmostEqual(fields[-1]['tip'], 1500 - 1430, delta=60)

    def test_noise_alone_gives_no_picture(self):
        fields, _, _ = self.receive('ntsc', snr=-20, ms=80)
        self.assertEqual(fields, [])

    def test_bars_in_the_order_asked_for(self):
        for y, u, v in ((0, 1, 3), (0, 3, 1), (1, 0, 2), (1, 2, 0)):
            data = subprocess.run([self.exe, 'bars', str(y), str(u), str(v)], stdout=subprocess.PIPE, check=True).stdout
            self.assertEqual(len(data), 2 * PX * 16)
            for k, want in enumerate(BARS):
                at = 4 * (k * 34 + 16)
                self.assertEqual((data[at + y], data[at + u], data[at + v]), want)

    def test_what_the_board_has_to_draw(self):
        """bridge_test.py asks the P4 for the same rows (P4VEC): its vector instructions against those of pie.h in C"""
        rows = subprocess.run([self.exe, 'draw'], stdout=subprocess.PIPE, check=True).stdout
        self.assertEqual(len(rows), 8 * 2 * PX)
        self.assertEqual(f'{zlib.crc32(rows):08x}', DRAW_CRC)


if __name__ == '__main__':
    unittest.main()
