"""tools/bridge_test.py: what the host checks in the bytes of the USB bridge, against a fake serial port."""
from pathlib import Path
import struct
import sys
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import bridge_test as bt
from test_sdio_link_check import vfl

VFM_START = b'OK VFM 20000000 2 256 0 0 0 0 8192\n'
DSTAT = b'DSTAT vfm blocks 1 lines 80 relocks 0 drop_rate 0 drop_cpu 0\n'


def block(seq, size=4096):
    payload = bytes(k & 255 for k in range(size - 20))
    head = struct.pack('<4I', 0x31544453, seq, len(payload), zlib.crc32(payload))
    check = ~(0x31544453 ^ seq ^ len(payload) ^ zlib.crc32(payload)) & 0xffffffff
    return head + struct.pack('<I', check) + payload


def video(frames, end_frames=None):
    n = len(frames) if end_frames is None else end_frames
    return VFM_START + b''.join(frames) + f'END VFM {n} 100 0 0 {24 * n} {24 * n} 0 stop\n'.encode()


class Checks(unittest.TestCase):
    def test_blocks(self):
        r = bt.check_blocks(b'OK P4USB\n' + b''.join(map(block, range(5))) + b'END P4USB blocks 5 size 4096 us 2048 limit\n')
        self.assertEqual((r['blocks'], r['sent'], r['bad'], r['missing']), (5, 5, 0, 0))
        self.assertAlmostEqual(r['MBps'], 10.0)

    def test_a_lost_and_a_damaged_block(self):
        b = [bytearray(block(k)) for k in range(5)]
        b[3][100] ^= 1
        r = bt.check_blocks(b'OK P4USB\n' + b''.join(b[:1] + b[2:]) + b'END P4USB blocks 5 size 4096 us 2048 limit\n')
        self.assertEqual((r['blocks'], r['bad'], r['missing']), (3, 1, 2))

    def test_video(self):
        r = bt.check_video(video([vfl(k) for k in range(9)]))
        self.assertEqual((r['frames'], r['lines'], r['lines_c5'], r['bad'], r['missing'], r['stray']), (9, 216, 216, 0, 0, 0))

    def test_damaged_and_lost_frames(self):
        f = [bytearray(vfl(k)) for k in range(9)]
        f[2][500] ^= 1
        r = bt.check_video(video(f[:5] + f[6:], 9))
        self.assertEqual((r['frames'], r['bad'], r['missing']), (7, 1, 2))

    def test_lost_bytes_are_counted_and_the_next_frame_found(self):
        r = bt.check_video(video([vfl(0), vfl(1)[:3000], vfl(2), vfl(3)]))
        self.assertGreaterEqual(r['frames'], 2)
        self.assertTrue(r['bad'] + r['stray'])

    def test_no_end_is_an_error(self):
        with self.assertRaises(bt.TestError):
            bt.check_video(VFM_START + vfl(0))


class FakeBridge:
    """The answers of the P4 and the C5 to each line."""
    def __init__(self, usb=b'hs'):
        self.usb, self.out, self.asked = usb, b'', []

    def write(self, data):
        for line in data.decode().split('\n')[:-1]:
            self.asked.append(line)
            self.out += self.answer(line)

    def answer(self, line):
        if line == 'P4?':
            return b'P4 0.1.0 usb ' + self.usb + b' link_khz 40000 opened 1 ioerr 0 frames 0 bad 0 dropped 0\n'
        if line.startswith('P4USB'):
            return b'OK P4USB\n' + b''.join(map(block, range(50))) + b'END P4USB blocks 50 size 4096 us 5000 limit\n'
        if line.startswith('VFM '):
            return VFM_START + b''.join(vfl(k) for k in range(50))
        return {'STOP': b'END VFM 50 100 0 0 1200 1200 0 stop\n', 'CAPS': b'CAPS SPEC VFM256\n', 'DSTAT?': DSTAT,
                'TRANSPORT?': b'TRANSPORT SDIO 0\n', 'INFO': b'C5SDR 6 burst 16380\n'}.get(line, b'OK\n')

    @property
    def in_waiting(self):
        return len(self.out)

    def read(self, n=1):
        data, self.out = self.out[:n], self.out[n:]
        return data

    def reset_input_buffer(self):
        self.out = b''


class Run(unittest.TestCase):
    def run_it(self, port):
        return bt.run(port, 5843, 0.05, log=lambda s: None)

    def test_high_speed_asks_for_every_line(self):
        port = FakeBridge()
        r = self.run_it(port)
        self.assertEqual(bt.problems(r), [])
        self.assertIn('VFM 2 2 256 0 0 0 0', port.asked)

    def test_full_speed_asks_for_what_fits(self):
        port = FakeBridge(b'jtag')
        r = self.run_it(port)
        self.assertEqual(bt.problems(r), [])
        self.assertIn('VFM 2 2 256 0 0 0 700', port.asked)

    def test_frames_dropped_by_the_c5_are_not_blamed_on_the_bridge(self):
        port = FakeBridge(b'jtag')
        answer = port.answer
        end = b'END VFM 53 100 0 3 1272 1272 0 stop\n'
        port.answer = lambda line: end if line == 'STOP' and port.asked.count('STOP') > 1 else answer(line)
        self.assertEqual(bt.problems(self.run_it(port)), ['the C5 dropped 3 whole frames: its way out is slower than asked'])

    def test_diagnose_compares_both_ways_to_send_and_to_read(self):
        port = FakeBridge(b'jtag')
        told = []
        rates = bt.diagnose(port, 1, told.append)
        self.assertEqual([c for c in port.asked if c.startswith('P4USB')], ['P4USB 1', 'P4USB 1', 'P4USB 1 direct', 'P4USB 1 direct'])
        self.assertEqual(set(rates), {('driver', 'small'), ('driver', 'large'), ('direct', 'small'), ('direct', 'large')})
        self.assertEqual(sum('MB/s' in t for t in told), 4)

    def test_a_slow_usb_port_of_the_pc_is_told(self):
        port = FakeBridge(b'jtag')
        r = self.run_it(port)
        r['blocks']['MBps'] = 0.27                     # measured on the chipset ports of one PC; 0.96 on the others
        self.assertEqual(bt.problems(r), ['USB at 0.27 MB/s, below 0.7: try another USB port of the PC'])

    def test_a_c5_without_sdio_video_is_told(self):
        port = FakeBridge()
        answer = port.answer
        port.answer = lambda line: b'CAPS SPEC\n' if line == 'CAPS' else answer(line)
        self.assertTrue(any('VFM256' in p for p in bt.problems(self.run_it(port))))


if __name__ == '__main__':
    unittest.main()
