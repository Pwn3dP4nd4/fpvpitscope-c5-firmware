"""tools/c5_usb.py against the real line filter of the bridge and the real receiver of the C5 (tests/c5_ota_host.c)."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import bridge_test
import c5_usb
from sdio_speed import TestError

OLD = '00000000000000aa'


def image(size=50001):
    """With everything that the bridge or the C5 could take for something else"""
    data = bytearray(k * k >> 3 & 255 for k in range(size))
    struct.pack_into('<B11xH', data, 0, 0xe9, 0x17)
    struct.pack_into('<I', data, 0x20, 0xabcd5432)
    data[0xb0:0xb8] = bytes(range(1, 9))
    for at, what in ((1022, b'\nP4RESET\n'), (3000, b'\nSTOP\n'), (4095, b'\n'), (4096, b'P4?\n'), (5000, b'\x1b\x01\x1b\n\x1b\x1b'),
                     (6000, b'\n' * 1200), (size - 2, b'\nP')):
        data[at:at + len(what)] = what
    return bytes(data)


class Port:
    def __init__(self, *command):
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
        self.out, self.lock = bytearray(), threading.Lock()
        self.reader = threading.Thread(target=self.listen)
        self.reader.start()

    def listen(self):
        while piece := self.process.stdout.read(4096):
            with self.lock:
                self.out += piece

    def write(self, data):
        self.process.stdin.write(data)

    @property
    def in_waiting(self):
        return len(self.out)

    def read(self, n=1):
        if not self.out:
            time.sleep(0.0005)
        with self.lock:
            data, self.out = bytes(self.out[:n]), self.out[n:]
        return data

    def reset_input_buffer(self):
        with self.lock:
            self.out = bytearray()

    def close(self):
        self.process.stdin.close()
        self.reader.join()
        self.process.stdout.close()
        self.process.wait()


class C5Usb(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.temp.name) / 'board')
        subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'p4/main'), '-I' + str(ROOT / 'main/common'),
                        str(ROOT / 'tests/c5_ota_host.c'), str(ROOT / 'p4/main/bridge.c'), str(ROOT / 'main/common/ota_receive.c'),
                        '-o', cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.slot = Path(tempfile.mkdtemp(dir=self.temp.name)) / 'slot.bin'
        self.data, self.log = image(), []
        self.enterContext(mock.patch.object(c5_usb, 'START_S', 1))

    def board(self, mode=''):
        port = Port(self.exe, str(self.slot), mode)
        self.addCleanup(port.close)
        return port

    def run_it(self, port, **how):
        return c5_usb.run(port, self.data, log=self.log.append, **how)

    def has(self, port):
        return c5_usb.firmware(c5_usb.start(port, self.log.append)[0])

    def test_without_write_nothing_is_sent(self):
        self.assertEqual(self.run_it(self.board()), [])
        self.assertFalse(self.slot.exists())

    def test_the_new_firmware_arrives_whole_starts_and_stays(self):
        port = self.board()
        self.assertEqual(self.run_it(port, writing=True), [])
        self.assertEqual(self.slot.read_bytes(), self.data)
        self.assertEqual(self.has(port), ('ota_1', 'kept', '0102030405060708'))

    def test_what_it_already_has_is_not_sent_again(self):
        port = self.board()
        self.run_it(port, writing=True)
        self.slot.unlink()
        self.assertEqual(self.run_it(port, writing=True), [])
        self.assertFalse(self.slot.exists())

    def test_a_firmware_that_does_not_answer_gives_way_to_the_previous_one(self):
        port = self.board('mute')
        with mock.patch.object(bridge_test.Host, 'ask', quick_ask):
            found = self.run_it(port, writing=True)
        self.assertIn('back with the previous one', found[0])
        self.assertEqual(self.has(port), ('ota_0', 'kept', OLD))

    def test_going_back_on_purpose(self):
        port = self.board()
        self.assertEqual(self.run_it(port, go_back=True), [])
        self.assertEqual(self.has(port), ('ota_0', 'kept', OLD))

    def test_a_failure_leaves_the_firmware_it_had(self):
        for mode, error in (('badwrite', 'ota_data 0x4'), ('damaged', 'ota_image')):
            port = self.board(mode)
            with self.assertRaisesRegex(TestError, error):
                self.run_it(port, writing=True)
            self.assertEqual(self.has(port), ('ota_0', 'kept', OLD))

    def test_a_c5_without_ota_is_told(self):
        with self.assertRaisesRegex(TestError, 'serial adapter'):
            self.run_it(self.board('old'), writing=True)

    def test_an_old_bridge_is_told_and_nothing_is_sent(self):
        with self.assertRaisesRegex(TestError, 'bridge of the P4 is too old'):
            self.run_it(self.board('oldp4'), writing=True)
        self.assertFalse(self.slot.exists())

    def test_only_files_of_the_esp32c5(self):
        for bad in (b'', b'\xe9' * 5000, self.data[:12] + b'\x12' + self.data[13:]):
            with self.assertRaisesRegex(TestError, 'not a firmware'):
                c5_usb.elf_of(bad)

    def talk(self, text):
        return subprocess.run([self.exe, str(self.slot)], input=text, stdout=subprocess.PIPE, check=True).stdout.decode().split('\n')

    def test_a_host_that_gives_up_or_goes(self):
        port = self.board()
        port.write(b'OTA 5000\n' + b'x' * 1500 + b'\n')
        with self.assertRaisesRegex(TestError, 'ota_data 0x2'):
            c5_usb.wait_line(bridge_test.Host(port), 'OTA done', 2)
        self.assertEqual(self.has(port), ('ota_0', 'kept', OLD))
        self.assertEqual(self.talk(b'OTA 5000\n' + b'x' * 1500), ['OTA ready', '+', 'ERR ota_data 0x1', ''])
        self.assertEqual(self.talk(b'OTA 5\nxx\x1bx')[1], 'ERR ota_data 0x3')


_ask = bridge_test.Host.ask


def quick_ask(h, command, prefix='OK'):
    """Host.ask waits 2 s for a board that does not answer"""
    collect = h.collect
    h.collect = lambda end, timeout, stop_after=None: collect(end, min(timeout, 0.3), stop_after)
    try:
        return _ask(h, command, prefix)
    finally:
        del h.collect


if __name__ == '__main__':
    unittest.main()
