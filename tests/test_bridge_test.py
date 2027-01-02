"""tools/bridge_test.py: what the host checks in the bytes of the USB bridge, against a fake serial port."""
from pathlib import Path
import struct
import sys
import tempfile
import time
import unittest
from unittest import mock
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import bridge_test as bt
from test_sdio_link_check import vfl, word_sum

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


def vfz(seq, first, nlines=24, px=16, level=213, field=0):
    """Compressed frame of flat lines (q 1, k 0: a zero bit per pixel), vertical lock, PAL."""
    record = bytes([1, 0, level]) + bytes((px + 6) // 8)
    payload = b''.join(struct.pack('<HBBHB', first + k, 9, field, 0, len(record)) + record for k in range(nlines))
    return f'VFZ {seq} 123 {nlines} {px} 0 {word_sum(payload):08x} -2100 350 3 {len(payload)}\n'.encode() + payload


class Compressed(unittest.TestCase):
    def test_compressed_video(self):
        data = video([vfz(k, 23 + 24 * k) for k in range(9)])
        r = bt.check_video(data)
        self.assertEqual((r['frames'], r['lines'], r['bad'], r['missing'], r['stray']), (9, 216, 0, 0, 0))

    def test_a_damaged_compressed_frame(self):
        f = [bytearray(vfz(k, 23 + 24 * k)) for k in range(9)]
        f[2][-5] ^= 1
        r = bt.check_video(video(f))
        self.assertEqual((r['frames'], r['bad']), (8, 1))

    def test_picture_has_each_line_in_its_row_and_black_and_white(self):
        records = bt.check_video(video([vfz(0, 23, level=213), vfz(1, 336, level=64)]))['records']
        rows, seen = bt.picture(records)
        self.assertEqual((len(rows), seen), (576, 48))
        self.assertEqual((set(rows[0]), set(rows[1])), ({255}, {0}))

    def test_picture_fills_a_missing_row_from_the_one_above(self):
        rows, seen = bt.picture(bt.check_video(video([vfz(0, 23, nlines=1), vfz(1, 336, nlines=1, level=64)]))['records'])
        self.assertEqual((seen, set(rows[0]), set(rows[575])), (2, {255}, {0}))

    def test_no_locked_lines_no_picture(self):
        self.assertIsNone(bt.picture([]))

    def test_png(self):
        with tempfile.TemporaryDirectory() as d:
            bt.save_png(Path(d) / 'a.png', [bytes([0, 255])] * 3, 4)
            data = (Path(d) / 'a.png').read_bytes()
        self.assertEqual(struct.unpack('>II', data[16:24]), (4, 3))
        n, = struct.unpack('>I', data[33:37])
        self.assertEqual(zlib.decompress(data[41:41 + n]), b'\0\0\0\xff\xff' * 3)

    def test_modes_use_the_tuning_of_the_app_and_leave_the_c5_as_it_was(self):
        port = FakeBridge(b'jtag')
        with tempfile.TemporaryDirectory() as d:
            found = bt.compare(port, 5843, 0.05, Path(d), log=lambda s: None)
            self.assertEqual(len(list(Path(d).glob('*.png'))), 0)          # the fake lines have no vertical lock
        self.assertEqual(found, [])
        self.assertIn('FREQ 5841', port.asked)
        self.assertIn('GAIN MANUAL 60', port.asked)
        self.assertEqual([c for c in port.asked if c.startswith(('VFM ', 'VFMZ '))],
                         ['VFMZ 0', 'VFM 2 2 256 0 0 1 850', 'VFMZ 1', 'VFM 2 2 256 0 0 1 850', 'VFMZ 1', 'VFM 2 2 192 0 0 1 850',
                          'VFMZ 1', 'VFM 2 2 128 0 0 1 850', 'VFMZ 0'])
        self.assertEqual(port.asked[-1], 'GAIN HARDWARE')

    def test_a_slow_usb_port_stops_the_comparison(self):
        port = FakeBridge(b'jtag')
        answer = port.answer
        port.answer = lambda line: answer(line).replace(b'us 5000 ', b'us 758000 ')
        with tempfile.TemporaryDirectory() as d:
            found = bt.compare(port, 5843, 0.05, Path(d), log=lambda s: None)
        self.assertEqual(found, ['USB at 0.27 MB/s, below 0.7: try another USB port of the PC'])
        self.assertFalse([c for c in port.asked if c.startswith('VFM')])

    def test_a_mode_that_does_not_start_does_not_stop_the_others(self):
        port = FakeBridge(b'jtag')
        answer = port.answer
        port.answer = lambda line: b'ERR vfm_memory 9000\n' if line == 'VFM 2 2 192 0 0 1 850' else answer(line)
        with tempfile.TemporaryDirectory() as d:
            found = bt.compare(port, 5843, 0.05, Path(d), log=lambda s: None)
        self.assertEqual(len(found), 1)
        self.assertIn('compressed 192 px', found[0])
        self.assertIn('vfm_memory', found[0])
        self.assertIn('VFM 2 2 128 0 0 1 850', port.asked)


def vfj(seq, missing=0, state=0, data=b'\xff\xd8 a picture \xff\xd9'):
    return f'VFJ {seq} 5000 288 256 {missing} {zlib.crc32(data):08x} 61 {seq} {state} -2100 350 {len(data)}\n'.encode() + data


class Jpeg(unittest.TestCase):
    def test_fields(self):
        r = bt.check_fields(VFM_START + b''.join(vfj(k, missing=k, state=2 * (k % 2)) for k in range(4)) + b'END VFM 50 100 0 3 1200 1200 0 stop\n')
        self.assertEqual((len(r['fields']), r['bad'], r['stray'], r['missing'], r['overruns']), (4, 0, 0, 0, 3))
        self.assertEqual((r['rows'], r['rows_missing'], r['quality']), (1152, 6, 61))

    def test_a_damaged_and_a_lost_field(self):
        f = [bytearray(vfj(k)) for k in range(5)]
        f[1][-3] ^= 1
        r = bt.check_fields(VFM_START + b''.join(f[:3] + f[4:]) + b'END VFM 50 100 0 0 1200 1200 0 stop\n')
        self.assertEqual((len(r['fields']), r['bad'], r['missing']), (3, 1, 1))
        self.assertGreater(r['stray'], 0)

    def run_it(self, port):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        return bt.run_jpeg(port, 5843, 0.05, Path(self.temp.name), log=lambda s: None)

    def bridge(self, video):
        port = FakeBridge(b'jtag')
        answer = port.answer
        port.answer = lambda line: VFM_START + video if line.startswith('VFM ') else answer(line)
        return port

    def test_the_run_keeps_the_video_and_leaves_the_bridge_as_it_was(self):
        port = self.bridge(b''.join(map(vfj, range(9))))
        self.assertEqual(self.run_it(port), [])
        self.assertEqual((Path(self.temp.name) / 'jpeg-256.mjpeg').read_bytes(), b'\xff\xd8 a picture \xff\xd9' * 9)
        asked = [c for c in port.asked if c.startswith(('VFM', 'P4JPEG', 'FREQ', 'GAIN'))]
        self.assertEqual(asked, ['VFMSRC 2', 'FREQ 5841', 'GAIN MANUAL 60', 'VFMZ 0', 'P4JPEG 850', 'VFM 2 2 256 0 0 1 0', 'P4JPEG 0', 'GAIN HARDWARE'])

    def test_no_fields_is_a_problem(self):
        self.assertEqual(self.run_it(self.bridge(b'')), ['no picture: the C5 has no vertical lock'])

    def test_a_bridge_without_jpeg_says_to_flash(self):
        port = FakeBridge(b'jtag')
        answer = port.answer
        port.answer = lambda line: b'ERR p4_command\n' if line.startswith('P4JPEG') else answer(line)
        with self.assertRaisesRegex(bt.TestError, '-Flash'):
            self.run_it(port)


def vfj_colour(seq, data=b'\xff\xd8 in colour \xff\xd9'):
    return f'VFJ {seq} 5000 240 544 0 {zlib.crc32(data):08x} 60 {seq} {12 + 2 * (seq % 2)} -2100 350 {len(data)}\n'.encode() + data


class RawBridge:
    def bridge(self, lost=0, right='102'):
        port = FakeBridge(b'jtag')
        answer = port.answer

        def reply(line):
            if line == 'CAPS':
                return b'CAPS SPEC VFM256 VFMRAW\n'
            if line.startswith('P4BARS'):
                return vfj_colour(0, line.split()[1].encode()) + b'\nOK\n'
            if line == 'VFMRAW':
                port.raw = True
                return b'OK VFMRAW 2048 16 4\n' + b''.join(map(vfj_colour, range(8)))
            if line == 'STOP' and getattr(port, 'raw', False):
                port.raw = False
                return b'END VFMRAW 90 90 0 0 0 stop\n'
            if line == 'P4RAW?':
                return f'P4RAW packets 90 lost {lost} full 0 lines 900 packet_cycles 30000 luma_cycles 6000 colour_cycles 9000 cpu_link 20 cpu_bridge 10 cpu_decoder 50 cpu_sender 5 cpu_painter 60\n'.encode()
            if line == 'PSTAT?':
                return b'PSTAT blocks 90 cpb 4.10\n'
            if line.startswith('VFM '):
                return VFM_START + b''.join(map(vfj, range(9)))
            return answer(line)
        port.answer = reply
        self.enterContext(mock.patch.object(bt, 'bars_error', lambda jpeg: 3 if jpeg == right.encode() else 200))
        self.enterContext(mock.patch.object(bt.shutil, 'which', lambda name: 'ffmpeg'))
        self.enterContext(mock.patch.object(bt.time, 'sleep', lambda s: None))
        self.enterContext(mock.patch.object(bt.subprocess, 'run', lambda *a, **k: mock.Mock(returncode=0)))
        return port


class Raw(RawBridge, unittest.TestCase):
    def run_it(self, port):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        return bt.run_raw(port, 5843, 0.05, Path(self.temp.name), log=lambda s: None)

    def test_finds_the_order_of_the_colours_and_records_both_modes_and_the_old_one(self):
        port = self.bridge()
        self.assertEqual(self.run_it(port), [])
        self.assertEqual([c for c in port.asked if c.startswith(('P4BARS', 'P4RAW ', 'VFM', 'P4JPEG'))],
                         ['P4BARS 013', 'P4BARS 031', 'P4BARS 102', 'P4RAW 850 60 102', 'VFMRAW', 'P4RAW 850 5 102', 'VFMRAW', 'P4RAW 0 0 102',
                          'VFMSRC 2', 'VFMZ 0', 'P4JPEG 850', 'VFM 2 2 256 0 0 1 0', 'P4JPEG 0'])
        self.assertEqual({p.name for p in Path(self.temp.name).glob('*.mjpeg')}, {'color-detalle.mjpeg', 'color-fluido.mjpeg', 'jpeg-256.mjpeg'})

    def test_says_where_the_time_goes(self):
        said = bt.speed({'packet_cycles': '30000', 'luma_cycles': '6000', 'colour_cycles': '9000', 'cpu_link': '20', 'cpu_painter': '60',
                         'cpu_bridge': '10', 'cpu_decoder': '50', 'cpu_sender': '5'})
        self.assertIn('25000 cycles per line', said)
        self.assertIn('painter 60 %', said)

    def test_lost_packets_are_told(self):
        found = self.run_it(self.bridge(lost=4))
        self.assertEqual(len(found), 2)
        self.assertIn('4 packets lost', found[0])

    def test_fields_that_come_after_the_end_do_not_hide_the_answers(self):
        port = self.bridge()                           # on the board: the P4 still had some to send
        answer = port.answer
        port.answer = lambda line: vfj_colour(8, bytes(range(128, 256)) * 20) + answer(line) if line == 'P4RAW?' else answer(line)
        self.assertEqual(self.run_it(port), [])

    def test_the_end_is_seen_with_a_field_behind_it(self):
        port = self.bridge()
        port.out = b'END VFMRAW 90 90 0 0 0 stop\n' + vfj_colour(8, bytes(5000))
        t0 = time.monotonic()
        bt.Host(port).collect(b'END VFMRAW', 3)
        self.assertLess(time.monotonic() - t0, 1)

    def test_the_video_is_kept_and_the_error_can_be_printed_without_an_answer(self):
        port = self.bridge()
        answer = port.answer
        port.answer = lambda line: b'\xff\xd8\x81 \nERR p4_command\n' if line == 'P4RAW?' else answer(line)
        found = self.run_it(port)
        self.assertEqual(len(found), 2)
        self.assertTrue(all(f.isascii() and f.isprintable() for f in found), found)
        self.assertTrue((Path(self.temp.name) / 'color-detalle.mjpeg').exists())

    def test_an_old_c5_says_to_flash(self):
        with self.assertRaisesRegex(bt.TestError, '-Flash'):
            self.run_it(FakeBridge(b'jtag'))


def vfh(seq):
    """Two streams: a whole picture of each one first"""
    data = f'field {seq};'.encode()
    state = 12 + 2 * (seq % 2) + 16 * (seq < 2)
    return f'VFH {seq} 5000 240 544 0 {zlib.crc32(data):08x} 36 {seq} {state} -2100 350 {len(data)}\n'.encode() + data


class H264(RawBridge, unittest.TestCase):
    def bridge(self, usb_blocks=50, colours=3, **more):
        port = super().bridge(**more)
        answer = port.answer

        def reply(line):
            if line.startswith('P4H264'):
                port.h264 = True
            if line.startswith('P4RAW '):
                port.h264 = False
            if line == 'P4BARS 102 h264':
                return vfh(0) + b'\nOK\n'
            if line.startswith('P4USB'):
                return b'OK P4USB\n' + b''.join(map(block, range(usb_blocks))) + f'END P4USB blocks {usb_blocks} size 4096 us 200000 limit\n'.encode()
            if line == 'VFMRAW' and port.h264:
                port.raw = True
                return b'OK VFMRAW 2048 16 4\n' + b''.join(map(vfh, range(8)))
            return answer(line)
        port.answer = reply
        self.enterContext(mock.patch.object(bt, 'bars_error', lambda picture, kind: colours))
        return port

    def run_it(self, port):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        return bt.run_h264(port, 5843, 0.05, Path(self.temp.name), log=lambda s: None)

    def modes(self, port):
        return [c for c in port.asked if c.startswith(('P4H264', 'P4RAW '))]

    def test_records_h264_and_jpeg_with_the_same_bytes(self):
        port = self.bridge()
        self.assertEqual(self.run_it(port), [])
        self.assertEqual(self.modes(port), ['P4H264 850 36 102', 'P4H264 400 40 102', 'P4H264 220 44 102', 'P4RAW 850 60 102', 'P4RAW 220 5 102', 'P4RAW 0 0 102'])

    def test_each_field_of_a_frame_goes_to_its_stream(self):
        self.run_it(self.bridge())
        self.assertEqual([(Path(self.temp.name) / f'color-h264-850-{k}.h264').read_bytes() for k in (1, 2)],
                         [b'field 0;field 2;field 4;field 6;', b'field 1;field 3;field 5;field 7;'])

    def test_a_slow_port_only_gets_what_fits(self):
        port = self.bridge(usb_blocks=14)                         # 0.29 MB/s
        self.assertEqual(self.run_it(port), [])
        self.assertEqual(self.modes(port), ['P4H264 220 44 102', 'P4RAW 220 5 102', 'P4RAW 0 0 102'])

    def test_fields_that_the_encoder_could_not_do_are_told(self):
        port = self.bridge()
        answer = port.answer
        port.answer = lambda line: answer(line).replace(b' lines 900', b' lines 900 failed 3 h264_big 1 h264_error -4') if line == 'P4RAW?' else answer(line)
        self.assertIn('3 fields that the encoder could not do (error -4), 1 too big', self.run_it(port)[0])

    def test_how_long_the_picture_stops(self):
        self.assertEqual(bt.pauses([0, 16000, 50000, 200000, 216000]), (150, 1))
        self.assertEqual(bt.pauses([]), (0, 0))

    def test_wrong_colours_are_told(self):
        self.assertIn('colours', self.run_it(self.bridge(colours=200))[0])

    def test_an_old_p4_says_to_flash(self):
        port = self.bridge()
        answer = port.answer
        port.answer = lambda line: b'ERR p4_command\n' if line.startswith('P4BARS') else answer(line)
        with self.assertRaisesRegex(bt.TestError, '-Flash'):
            self.run_it(port)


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
                'TRANSPORT?': b'TRANSPORT SDIO 0\n',
                'P4VEC': f'P4VEC crc {bt.DRAW_CRC} luma_cycles 1 colour_cycles 1 end_cycles 1\n'.encode(), 'VFMZ?': b'VFMZ 1 lines 9 bytes_per_line 60.0 q_mean 7.00 retry 0 table_clears 1\n', 'INFO': b'C5SDR 6 burst 16380\n'}.get(line, b'OK\n')

    @property
    def in_waiting(self):
        return len(self.out)

    def read(self, n=1):
        data, self.out = self.out[:n], self.out[n:]
        return data

    def reset_input_buffer(self):
        self.out = b''


class Drawing(unittest.TestCase):
    def test_rows_that_are_not_those_of_the_host_are_told(self):
        port = FakeBridge()
        ask = bt.Host(port)
        self.assertEqual(bt.check_drawing(ask, lambda s: None), [])
        answer = port.answer
        port.answer = lambda line: b'P4VEC crc 00000001 luma_cycles 1\n' if line == 'P4VEC' else answer(line)
        self.assertIn('00000001', bt.check_drawing(ask, lambda s: None)[0])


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
