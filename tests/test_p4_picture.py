"""The fields that the ESP32-P4 bridge compresses (p4/main/picture.c), with an encoder that only copies."""
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib

from test_sdio_link_check import vfl, word_sum

ROOT = Path(__file__).resolve().parents[1]
VLOCK, FIELD2, NTSC = 8, 2, 32


def lines(seq, first, count=24, px=16, level=100, field=0, flags=VLOCK, step=1):
    """VFS frame: `count` flat lines from the line `first`"""
    payload = b''.join(struct.pack('<HBBI', first + k * step, flags, field, 0) + bytes([level]) * px for k in range(count))
    return f'VFS {seq} 5000 {count} {px} 0 {word_sum(payload):08x} -2100 350 3\n'.encode() + payload


def whole_field(seq, first=23, field=0, flags=VLOCK, rows=288, **more):
    return b''.join(lines(seq + k, first + 24 * k, field=field, flags=flags, **more) for k in range(rows // 24))


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class Picture(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.temp.name) / 'picture')
        subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'p4/main'), '-I' + str(ROOT / 'main/common'),
                        str(ROOT / 'tests/picture_host.c'), str(ROOT / 'p4/main/bridge.c'), str(ROOT / 'p4/main/picture.c'),
                        '-o', cls.exe, '-lm'], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_host(self, *args, stream=b''):
        return subprocess.run([self.exe, *map(str, args)], input=stream, stdout=subprocess.PIPE, check=True).stdout

    def fields(self, stream):
        """[(header words, picture)] and the rest of what leaves"""
        out, rest, found = self.run_host('fields', stream=stream), b'', []
        while out:
            line, out = out.split(b'\n', 1)
            if line.startswith(b'VFJ '):
                w = line.decode().split()
                n = int(w[-1])
                self.assertEqual(int(w[6], 16), zlib.crc32(out[:n]))
                found.append((w, out[:n]))
                out = out[n:]
            else:
                rest += line + b'\n'
        return found, rest

    def test_a_field_leaves_when_the_next_one_starts(self):
        found, rest = self.fields(b'OK VFM\n' + whole_field(0) + lines(12, 336, field=1, flags=VLOCK | FIELD2) + b'END VFM\n')
        self.assertEqual(rest, b'OK VFM\nEND VFM\n')
        (w, picture), = found
        # VFJ seq t_us rows px missing crc quality field state tip blank bytes
        self.assertEqual(w[:6] + w[7:], ['VFJ', '0', '5000', '288', '16', '0', '50', '0', '0', '-2100', '350', str(288 * 16)])
        self.assertEqual(picture, bytes([100]) * 288 * 16)

    def test_second_field_and_ntsc(self):
        stream = whole_field(0, 285, 7, VLOCK | FIELD2 | NTSC, rows=240) + lines(10, 22, field=8, flags=VLOCK | NTSC)
        (w, _), = self.fields(stream)[0]
        self.assertEqual((w[3], w[5], w[8], w[9]), ('240', '0', '7', '6'))

    def test_missing_lines_repeat_the_one_above_and_are_counted(self):
        stream = lines(0, 23, 24, step=2, level=90) + lines(1, 71, 24, level=200) + lines(2, 336, field=1, flags=VLOCK | FIELD2)
        (w, picture), = self.fields(stream)[0]
        self.assertEqual(w[5], str(288 - 48))
        self.assertEqual([picture[16 * r] for r in (0, 1, 47, 48, 287)], [90, 90, 90, 200, 200])

    def test_the_first_rows_missing_take_the_first_that_came(self):
        (_, picture), = self.fields(lines(0, 33, level=77) + lines(1, 336, field=1, flags=VLOCK | FIELD2))[0]
        self.assertEqual(picture[0], 77)

    def test_white_that_went_past_255(self):
        (_, picture), = self.fields(whole_field(0, level=5) + lines(12, 336, field=1, flags=VLOCK | FIELD2))[0]
        self.assertEqual(set(picture), {255})

    def test_blanking_and_unlocked_lines_are_not_picture(self):
        self.assertEqual(self.fields(lines(0, 1, 20) + lines(1, 23, flags=0) + lines(2, 336, field=1, flags=VLOCK | FIELD2)), ([], b''))

    def test_a_new_run_does_not_mix_with_the_last(self):
        found, _ = self.fields(lines(9, 23, field=4) + whole_field(0, field=5) + lines(12, 336, field=6, flags=VLOCK | FIELD2))
        self.assertEqual([(w[1], w[8]) for w, _ in found], [('0', '5')])

    def test_a_damaged_frame_is_not_drawn(self):
        bad = bytearray(lines(0, 23)); bad[-1] ^= 1
        out = self.run_host('fields', stream=bytes(bad) + lines(1, 47) + lines(2, 336, field=1, flags=VLOCK | FIELD2))
        self.assertTrue(out.startswith(b'VFL 0 '))                       # and the host sees that it came damaged
        self.assertEqual(out[out.index(b'VFJ '):].split()[5], str(288 - 24).encode())

    def test_a_width_that_jpeg_does_not_take_passes_as_lines(self):
        frame = vfl(0, 5, 47)
        stream = frame.replace(b'VFL', b'VFS').replace(b'%08x' % zlib.crc32(frame.split(b'\n', 1)[1]), b'%08x' % word_sum(frame.split(b'\n', 1)[1]))
        self.assertEqual(self.run_host('fields', stream=stream), frame)

    def test_quality_settles_under_the_budget(self):
        """A picture of `size` bytes at quality 50 that grows with it, as JPEG does: fits in 15 fields and stays."""
        for size in (4000, 14000, 40000):
            with self.subTest(size=size):
                told = [tuple(map(int, s.split())) for s in self.run_host('quality', size, 14000).decode().splitlines()]
                for quality, n in told[15:]:
                    self.assertTrue(n <= 14000 * 1.05 or quality == 5, (quality, n))
                    self.assertTrue(n >= 14000 * 0.8 or quality == 90, (quality, n))


if __name__ == '__main__':
    unittest.main()
