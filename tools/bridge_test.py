#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
"""Checks the USB bridge of the WTDKP4C5-S1 (docs/p4-bridge.md) from the PC, through its USB port only:
the speed of the USB alone, and then the 256 px video of the C5, checking the CRC-32 of every block and frame.

  python tools/bridge_test.py --port COM14 --freq 5843
  python tools/bridge_test.py --port COM14 --diagnose      what holds a slow USB back
"""
import argparse
import re
import struct
import sys
import time
import zlib

from sdio_speed import FRAME_LINES, TestError, fields

HS_NEED_MBPS = 6.0            # USB alone; the video needs 4.2
FS_KBPS = 700                 # what is asked of the C5 on a full speed port, which cannot take every line
DROPPED_MAX = 0.001           # lines the C5 may drop at high speed: 0.02 % measured without USB
READ_LARGE = 65536            # --diagnose: one read of the port, instead of what has arrived
SDT_MAGIC, SDT = 0x31544453, struct.Struct('<5I')     # sdio_test_proto.h
VFL = re.compile(rb'VFL (\d+) \d+ (\d+) (\d+) \d+ ([0-9a-f]{8}) [^\n]*\n')


def last_line(data, start):
    """The line that closes a run"""
    at = data.rfind(start)
    if at < 0 or data.find(b'\n', at) < 0:
        raise TestError(f'no {start.decode()} in {len(data)} bytes' + (f': {bytes(data[:60])!r}' if data else ''))
    return at, data[at:data.index(b'\n', at)].decode('ascii', 'replace')


def check_blocks(data):
    end_at, end = last_line(data, b'END P4USB')
    at = data.index(b'OK P4USB\n') + 9
    good = bad = 0
    while at + SDT.size <= end_at:
        magic, seq, size, crc, check = SDT.unpack_from(data, at)
        if magic != SDT_MAGIC or check != ~(magic ^ seq ^ size ^ crc) & 0xffffffff:
            bad += 1
            at = data.find(struct.pack('<I', SDT_MAGIC), at + 1)
            if at < 0:
                break
            continue
        ok = at + SDT.size + size <= end_at and zlib.crc32(data[at + SDT.size:at + SDT.size + size]) == crc
        good, bad, at = good + ok, bad + (not ok), at + SDT.size + size
    f = fields(end)
    return dict(blocks=good, bad=bad, sent=int(f['blocks']), missing=int(f['blocks']) - good,
                MBps=int(f['blocks']) * int(f['size']) / max(int(f['us']), 1), why=end.split()[-1])


def check_video(data):
    end_at, end = last_line(data, b'END VFM')
    if not data.startswith(b'OK VFM'):
        raise TestError(f'VFM -> {bytes(data[:60])!r}')
    at = data.index(b'\n') + 1
    frames = lines = bad = stray = size = 0
    while at < end_at:
        m = VFL.match(data, at)
        if not m:                         # lost bytes: on to the next header
            n = data.find(b'VFL ', at + 1, end_at)
            n = end_at if n < 0 else n
            stray, at = stray + n - at, n
            continue
        records, px, crc = int(m[2]), int(m[3]), int(m[4], 16)
        stop = m.end() + records * (8 + px)
        if stop <= end_at and zlib.crc32(data[m.end():stop]) == crc:
            frames, lines, size, at = frames + 1, lines + records, size + stop - at, stop
        else:
            bad, at = bad + 1, m.end()
    words = end.split()                   # END VFM frames blocks lost overruns lines lines_sent dropped_rate why
    return dict(frames=frames, lines=lines, bad=bad, stray=stray, bytes=size, missing=int(words[2]) - frames,
                overruns=int(words[5]), lines_c5=int(words[7]), dropped_rate=int(words[8]), why=words[-1])


class Host:
    def __init__(self, port):
        self.port = port
        self.read_size = None             # None: what has arrived

    def collect(self, end, timeout, stop_after=None):
        """Everything up to a line that starts with `end` or ERR; sends STOP after a while if asked to."""
        data, t0, tail = [], time.monotonic(), b'\n'
        ends = re.compile(re.escape(end) + rb'[^\n]*\n|\nERR[^\n]*\n')
        while time.monotonic() - t0 < timeout:
            piece = self.port.read(self.read_size or max(1, min(self.port.in_waiting, 1 << 20)))
            if piece:
                data.append(piece)
                tail = (tail + piece)[-1024:]
                if ends.search(tail):
                    break
            if stop_after is not None and time.monotonic() - t0 > stop_after:
                self.port.write(b'STOP\n')
                stop_after = None
        return b''.join(data)

    def ask(self, command, prefix='OK'):
        self.port.reset_input_buffer()
        self.port.write((command + '\n').encode())
        data = self.collect(prefix.encode(), 2.0).decode('ascii', 'replace')
        for line in data.splitlines():
            if line.startswith(prefix):
                return line
        raise TestError(f'{command} -> {data.strip()[:80] or "no answer"}')


def start(port, log):
    h = Host(port)
    port.write(b'\nSTOP\n')               # a run that another program left going
    time.sleep(0.3)
    p4 = h.ask('P4?', 'P4 ')
    log(p4)
    return h, p4.split()[p4.split().index('usb') + 1]


def usb_alone(h, seconds, how=''):
    h.port.reset_input_buffer()
    h.port.write(f'P4USB {max(1, round(seconds))}{how}\n'.encode())
    return check_blocks(h.collect(b'END P4USB', seconds + 5))


def diagnose(port, seconds, log=print):
    """The USB alone, sent by the driver of ESP-IDF or straight into the FIFO, and read in small or large pieces."""
    h, _ = start(port, log)
    rates = {}
    for send, how in (('driver', ''), ('direct', ' direct')):
        for read, size in (('small', None), ('large', READ_LARGE)):
            h.read_size = size
            b = usb_alone(h, seconds, how)
            rates[send, read] = b['MBps']
            log(f"send {send}, read {read}: {b['MBps']:.3f} MB/s, {b['blocks']} of {b['sent']} blocks, {b['bad']} bad")
    return rates


def run(port, freq, seconds, log=print):
    h, usb = start(port, log)
    blocks = usb_alone(h, seconds)
    log(f"USB {usb}: {blocks['MBps']:.2f} MB/s, {blocks['blocks']} of {blocks['sent']} blocks, {blocks['bad']} bad")
    log(h.ask('INFO', 'C5SDR'))
    caps, transport = h.ask('CAPS', 'CAPS'), h.ask('TRANSPORT?', 'TRANSPORT')
    log(transport)
    for command in ('VFMSRC 2', 'VFMZ 0', f'FREQ {freq}'):
        h.ask(command)
    port.reset_input_buffer()
    port.write(f'VFM 2 2 256 0 0 0 {0 if usb == "hs" else FS_KBPS}\n'.encode())
    video = check_video(h.collect(b'END VFM', seconds + 8, stop_after=seconds))
    dstat = fields(h.ask('DSTAT?', 'DSTAT'))
    video.update(dropped_cpu=int(dstat['drop_cpu']), relocks=int(dstat['relocks']), MBps=video['bytes'] / seconds / 1e6)
    log(f"video: {video['MBps']:.2f} MB/s, {video['lines']} lines of {video['lines_c5']} sent ({video['lines'] / seconds:.0f}/s), "
        f"{video['bad']} bad frames, {video['stray']} stray bytes; dropped by the C5: {video['dropped_cpu']} (CPU), "
        f"{video['dropped_rate']} (rate); relocks {video['relocks']}")
    after = h.ask('P4?', 'P4 ')
    log(after)
    return dict(usb=usb, blocks=blocks, video=video, caps=caps, transport=transport, p4=fields(after))


def problems(r):
    b, v, out = r['blocks'], r['video'], []
    if b['bad'] or b['missing'] or b['why'] != 'limit':
        out.append(f"USB: {b['bad']} bad and {b['missing']} missing blocks, end {b['why']}")
    if r['usb'] == 'hs' and b['MBps'] < HS_NEED_MBPS:
        out.append(f"USB below {HS_NEED_MBPS:.0f} MB/s")
    if r['usb'] != 'hs' and b['MBps'] < FS_KBPS / 1000:
        out.append(f"USB at {b['MBps']:.2f} MB/s, below {FS_KBPS / 1000}: try another USB port of the PC")
    if not r['transport'].startswith('TRANSPORT SDIO') or 'VFM256' not in r['caps'].split():
        out.append('the C5 does not announce VFM256 over SDIO: is its firmware the one of esp32c5-wtdkp4c5-s1?')
    if not v['lines_c5']:
        out.append('no video')
    lost, lines = v['missing'] - v['overruns'], v['lines_c5'] - v['lines']     # the C5 counts what it dropped as sent
    if v['bad'] or v['stray'] or lost or lines < 0 or (lines >= FRAME_LINES and not v['overruns']):
        out.append(f"video: {v['bad']} bad and {lost} missing frames, {v['stray']} stray bytes, {lines} lines missing")
    if v['overruns']:
        out.append(f"the C5 dropped {v['overruns']} whole frames: its way out is slower than asked")
    if r['usb'] == 'hs' and v['dropped_cpu'] + v['dropped_rate'] > DROPPED_MAX * v['lines_c5']:
        out.append(f"the C5 dropped {v['dropped_cpu'] + v['dropped_rate']} lines")
    out += [f'P4: {k} {r["p4"][k]}' for k in ('ioerr', 'bad') if int(r['p4'][k])]
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--port', required=True, help='USB serial port of the P4')
    p.add_argument('--freq', type=int, default=5843, help='MHz of the video transmitter')
    p.add_argument('--seconds', type=int, default=10, help='of each of the two measurements')
    p.add_argument('--diagnose', action='store_true', help='only the USB, sent and read in two ways each')
    p.add_argument('--out', help='also write the results to this file')
    a = p.parse_args()
    import serial                          # pyserial, part of the ESP-IDF environment
    told = []

    def log(text):
        told.append(text)
        print(text)
    port = serial.Serial(baudrate=115200, timeout=0.05)
    port.dtr = port.rts = False            # with them the USB Serial/JTAG resets the chip
    port.port = a.port
    with port:                             # opens it
        if hasattr(port, 'set_buffer_size'):
            port.set_buffer_size(rx_size=1 << 20)
        try:
            found = diagnose(port, a.seconds, log) and [] if a.diagnose else problems(run(port, a.freq, a.seconds, log))
        except TestError as e:
            found = [str(e)]
    log('RESULT ' + ('; '.join(found) or 'OK'))
    if a.out:
        with open(a.out, 'w', encoding='utf-8') as f:
            f.write('\n'.join(told) + '\n')
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
