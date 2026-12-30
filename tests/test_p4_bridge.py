"""The bytes that cross the ESP32-P4 bridge (p4/main/bridge.c), in both directions."""
from pathlib import Path
import random
import shutil
import subprocess
import tempfile
import unittest
import zlib

from test_sdio_link_check import vfl, vfs

ROOT = Path(__file__).resolve().parents[1]
CHUNKS = (1, 7, 512, 32768)


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class Bridge(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.temp.name) / 'bridge')
        subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'p4/main'),
                        str(ROOT / 'tests/bridge_host.c'), str(ROOT / 'p4/main/bridge.c'), '-o', cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_bridge(self, mode, stream, chunk):
        r = subprocess.run([self.exe, mode, str(chunk)], input=stream, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
        return r.stdout, r.stderr.decode()

    def to_host(self, stream, want, frames=0, bad=0, between=1, mode='c5', chunks=CHUNKS):
        for chunk in chunks:
            with self.subTest(chunk=chunk):
                out, told = self.run_bridge(mode, stream, chunk)
                self.assertEqual(out, want)
                self.assertEqual(told, f'{frames} {bad} {between}')

    def to_c5(self, stream, want, commands=''):
        for chunk in CHUNKS:
            with self.subTest(chunk=chunk):
                self.assertEqual(self.run_bridge('host', stream, chunk), (want, commands))

    # ---- C5 -> host
    def test_replies_pass(self):
        text = b'C5SDR 6 burst 16380\nCAPS SPEC VFMZ VFM256\nOK\n'
        self.to_host(text, text)

    def test_video_leaves_with_the_crc_that_hosts_check(self):
        start, end = b'OK VFM 20000000 2 256 0 0 0 0 8192\n', b'END VFM 9 36 0 0 216 216 0 stop\n'
        self.to_host(start + b''.join(map(vfs, range(9))) + end, start + b''.join(map(vfl, range(9))) + end, frames=9)

    def test_any_line_length(self):
        self.to_host(vfs(0, 5, 47) + vfs(1, 3, 50), vfl(0, 5, 47) + vfl(1, 3, 50), frames=2)

    def test_frame_without_lines(self):
        self.to_host(vfs(0, 0) + vfs(1), vfl(0, 0) + vfl(1), frames=2)

    def test_a_damaged_frame_stays_damaged(self):
        """Never a good CRC over bad data: the host has to drop it."""
        bad = bytearray(vfs(1)); bad[600] ^= 4
        out, told = self.run_bridge('c5', vfs(0) + bytes(bad) + vfs(2), 512)
        self.assertEqual(told, '3 1 1')
        self.assertEqual(out[:len(vfl(0))] + out[-len(vfl(2)):], vfl(0) + vfl(2))
        head, payload = out[len(vfl(0)):-len(vfl(2))].split(b'\n', 1)
        self.assertTrue(head.startswith(b'VFL 1 '))
        self.assertNotEqual(int(head.split()[6], 16), zlib.crc32(payload))

    def test_the_other_frames_pass_whatever_they_contain(self):
        """A payload with something like a header in it: only its length says where the next frame starts."""
        trap = b'\nVFS 7 1 1 256 0 00000000 0 0 3\n'
        compressed = b'VFZ 3 5 1 256 0 deadbeef -2100 350 3 100\n' + trap.ljust(100, b'\x00')
        colour = b'VFC 4 5 2 48 13 deadbeef 2\n' + trap.ljust(2 * 56, b'\x00')
        luma = b'VFL 5 5 1 100 0 deadbeef -2100 350 3\n' + trap.ljust(108, b'\x00')
        self.to_host(compressed + colour + luma + vfs(6), compressed + colour + luma + vfl(6), frames=1)

    def test_captures_pass(self):
        data = b'IQ 4096\n' + random.Random(1).randbytes(65536) + b'\nOK\n'
        self.to_host(data, data)

    def test_the_end_of_a_capture_is_not_held_back_for_ever(self):
        self.to_host(b'IQ 4\nabc\nVF', b'IQ 4\nabc\nVF', mode='c5idle')
        head = vfs(0)[:300]
        self.to_host(head, head, mode='c5idle')

    def test_an_absurd_length_is_text(self):
        line = b'VFS 0 1 4000000 256 0 00000000 0 0 3\n'
        self.to_host(line + vfs(1), line + vfl(1), frames=1)

    def test_no_reply_of_the_bridge_inside_a_frame(self):
        self.to_host(vfl(0)[:200], vfl(0)[:200], between=0)
        self.to_host(b'OK V', b'OK V', between=0)

    # ---- host -> C5
    def test_commands_pass(self):
        text = b'CAPS\nVFM 2 2 256 0 0 0 0\r\nSTOP\nPSTAT?\n'
        self.to_c5(text, text)

    def test_bridge_commands_stay_in_the_p4(self):
        self.to_c5(b'CAPS\nP4?\r\nSTOP\nP4USB 5\n', b'CAPS\nSTOP\n', '[P4?][P4USB 5]')

    def test_a_long_line_passes_for_the_c5_to_refuse(self):
        text = b'X' * 1000 + b'\nP' + b'4' * 500 + b'\nINFO\n'
        self.to_c5(text, text)


if __name__ == '__main__':
    unittest.main()
