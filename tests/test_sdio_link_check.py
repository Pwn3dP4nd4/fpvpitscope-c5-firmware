"""Check of the C5 -> P4 byte stream (p4/main/link_check.c) with the frames the C5 sends."""
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]


def block(seq, payload=bytes(range(256)) * 4):
    head = [0x31544453, seq, len(payload), zlib.crc32(payload)]
    check = ~(head[0] ^ head[1] ^ head[2] ^ head[3]) & 0xffffffff
    return struct.pack('<5I', *head, check) + payload


def word_sum(payload):
    """vfz_sum of demod_dsp.h."""
    a = b = 0
    for (w,) in struct.iter_unpack('<I', payload + bytes(-len(payload) % 4)):
        a = (a + w) & 0xffffffff
        b = (b + a) & 0xffffffff
    return a ^ ((b << 16 | b >> 16) & 0xffffffff)


def vfl(seq, nlines=24, px=256, name='VFL', check=zlib.crc32):
    payload = bytes((seq + k) & 255 for k in range(nlines * (8 + px)))
    return f'{name} {seq} 123456789 {nlines} {px} 0 {check(payload):08x} -2100 350 3\n'.encode() + payload


def vfs(seq, nlines=24, px=256):
    return vfl(seq, nlines, px, name='VFS', check=word_sum)


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class LinkCheck(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.temp.name) / 'link_check')
        subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'p4/main'),
                        '-I' + str(ROOT / 'main/common'), str(ROOT / 'tests/link_check_host.c'),
                        str(ROOT / 'p4/main/link_check.c'), '-o', cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def check(self, stream, chunk=4096, **want):
        out = subprocess.run([self.exe, str(chunk)], input=stream, stdout=subprocess.PIPE, check=True).stdout.split()
        got = {out[k].decode(): int(out[k + 1]) for k in range(0, len(out), 2)}
        want = dict(dict(bytes=len(stream), skipped=0, lines=0, lost=0, crc_err=0, resync=0), **want)
        self.assertEqual(got, want)

    def test_c5_header_is_the_documented_one(self):
        self.assertEqual(subprocess.check_output([self.exe, 'make']), block(7, bytes(range(256))))

    def test_clean_blocks_in_any_read_size(self):
        for chunk in (1, 7, 512, 1044, 65536):
            self.check(b''.join(map(block, range(20))), chunk, frames=20)

    def test_clean_video_frames(self):
        for chunk in (1, 511, 32768):
            self.check(b''.join(map(vfl, range(9))), chunk, frames=9, lines=9 * 24)

    def test_video_frames_with_the_word_sum(self):
        for chunk in (1, 511, 32768):
            self.check(b''.join(map(vfs, range(9))), chunk, frames=9, lines=9 * 24)
        self.check(vfs(0, 0) + vfs(1) + vfl(2), frames=3, lines=48)

    def test_corrupt_payload_with_the_word_sum(self):
        good = vfs(1)
        flipped = bytearray(good); flipped[500] ^= 1
        head = good.index(b'\n') + 1
        swapped = good[:head + 8] + good[head + 12:head + 16] + good[head + 8:head + 12] + good[head + 16:]
        for bad in (bytes(flipped), swapped):
            self.assertNotEqual(bad, good)
            self.check(vfs(0) + bad + vfs(2), 511, frames=3, lines=48, crc_err=1)

    def test_idle_video_frame_has_no_lines(self):
        self.check(vfl(0, 0) + vfl(1), frames=2, lines=24)

    def test_lost_blocks_are_counted(self):
        self.check(block(0) + block(1) + block(5), frames=3, lost=3)

    def test_blocks_lost_before_the_first_one(self):
        self.check(block(2) + block(3), frames=2, lost=2)

    def test_new_run_starts_at_zero(self):
        self.check(block(0) + block(1) + vfl(0) + vfl(1), frames=4, lines=48)

    def test_corrupt_payload(self):
        bad = bytearray(block(1)); bad[500] ^= 1
        self.check(block(0) + bytes(bad) + block(2), frames=3, crc_err=1)
        bad = bytearray(vfl(1)); bad[500] ^= 1
        self.check(vfl(0) + bytes(bad) + vfl(2), frames=3, lines=48, crc_err=1)

    def test_corrupt_header_resyncs_on_the_next_block(self):
        payload = bytes(1024)
        for at in (0, 5, 9, 13, 17):
            bad = bytearray(block(1, payload)); bad[at] ^= 0x40
            self.check(block(0) + bytes(bad) + block(2), frames=2, lost=1, skipped=len(bad), resync=1)

    def test_missing_bytes_do_not_hang_the_check(self):
        cut = block(1)[:600]
        # the hole is filled with the start of block 2, which is lost with it
        self.check(block(0) + cut + block(2) + block(3) + block(4), 512,
                   frames=4, crc_err=1, lost=1, skipped=600, resync=1)

    def test_absurd_length_is_not_followed(self):
        self.check(b'VFL 0 1 4000000 256 0 00000000 0 0 3\n' + block(0), frames=1, skipped=37, resync=1)


if __name__ == '__main__':
    unittest.main()
