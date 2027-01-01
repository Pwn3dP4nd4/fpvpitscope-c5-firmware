#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
"""Checks the USB bridge of the WTDKP4C5-S1 (docs/p4-bridge.md) from the PC, through its USB port only:
the speed of the USB alone, and then the 256 px video of the C5, checking the CRC-32 of every block and frame.

  python tools/bridge_test.py --port COM14 --freq 5843
  python tools/bridge_test.py --port COM14 --diagnose      what holds a slow USB back
  python tools/bridge_test.py --port COM14 --compressed    the compressed video (VFMZ) by the full speed USB, with a picture of each mode
  python tools/bridge_test.py --port COM14 --jpeg          256 px compressed by the P4 (P4JPEG), with its video
  python tools/bridge_test.py --port COM14 --raw           544 px in colour decoded by the P4 (VFMRAW), next to --jpeg
  python tools/bridge_test.py --port COM14 --h264          the same in H.264 with less and less bytes, next to JPEG
"""
import argparse
import re
import shutil
import struct
import subprocess
import sys
import time
import traceback
import zlib
from pathlib import Path

from sdio_speed import FRAME_LINES, TestError, fields
from vfz import decode_records, frame_sum

HS_NEED_MBPS = 6.0            # USB alone; the video needs 4.2
FS_KBPS = 700                 # what is asked of the C5 on a full speed port, which cannot take every line
DROPPED_MAX = 0.001           # lines the C5 may drop at high speed: 0.02 % measured without USB
READ_LARGE = 65536            # --diagnose: one read of the port, instead of what has arrived
SDT_MAGIC, SDT = 0x31544453, struct.Struct('<5I')     # sdio_test_proto.h
VFL = re.compile(rb'VF([LZ]) (\d+) \d+ (\d+) (\d+) \d+ ([0-9a-f]{8}) [^\n]*?(\d+)\n')      # the last field of VFZ: its bytes

# --compressed: (VFMZ, pixels per line), tuned as FPV-PitScope does (its src/c5_video.h and c5_backend.cpp)
MODES = ((0, 256), (1, 256), (1, 192), (1, 128))
COMPRESSED_KBPS, LO_BELOW_MHZ, GAIN = 850, 2, 60
ACTIVE_LINES = 14400          # per second, PAL (576 x 25) and NTSC (480 x 30)
VLOCK, NTSC = 8, 32           # flags of a line
BLACK, WHITE, WRAPPED = 64, 213, 40                   # levels; below WRAPPED: white that went past 255
PICTURE_LINES, PICTURE_WIDTH = 1500, 768              # the last lines received that make the picture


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
    records = []                          # (compressed, lines, pixels, payload) of each good frame
    while at < end_at:
        m = VFL.match(data, at)
        if not m:                         # lost bytes: on to the next header
            n = min((k for k in (data.find(b'VFL ', at + 1, end_at), data.find(b'VFZ ', at + 1, end_at)) if k >= 0), default=end_at)
            stray, at = stray + n - at, n
            continue
        z, n, px, check = m[1] == b'Z', int(m[3]), int(m[4]), int(m[5], 16)
        stop = m.end() + (int(m[6]) if z else n * (8 + px))
        payload = data[m.end():stop]
        if stop <= end_at and (frame_sum if z else zlib.crc32)(payload) == check:
            frames, lines, size, at = frames + 1, lines + n, size + stop - at, stop
            records.append((z, n, px, payload))
        else:
            bad, at = bad + 1, m.end()
    words = end.split()                   # END VFM frames blocks lost overruns lines lines_sent dropped_rate why
    return dict(frames=frames, lines=lines, bad=bad, stray=stray, bytes=size, missing=int(words[2]) - frames,
                overruns=int(words[5]), lines_c5=int(words[7]), dropped_rate=int(words[8]), why=words[-1], records=records)


VFJ = re.compile(rb'VF[JH] (\d+) \d+ (\d+) \d+ (\d+) ([0-9a-f]{8}) (\d+) \d+ (\d+) -?\d+ -?\d+ (\d+)\n')            # p4/main/picture.h


def check_fields(data, run=b'VFM'):
    end_at, end = last_line(data, b'END ' + run)
    if not data.startswith(b'OK ' + run):
        raise TestError(f'VFM -> {bytes(data[:60])!r}')
    at = data.index(b'\n') + 1
    fields_, bad, stray, rows, rows_missing, quality, last, times, qualities = [], 0, 0, 0, 0, 0, -1, [], []     # fields_: (state, JPEG)
    while at < end_at:
        m = VFJ.match(data, at)
        if not m:
            n = min((k for k in (data.find(b'VFJ ', at + 1, end_at), data.find(b'VFH ', at + 1, end_at)) if k >= 0), default=end_at)
            stray, at = stray + n - at, n
            continue
        seq, n_rows, n_missing, crc, q, state, size = int(m[1]), int(m[2]), int(m[3]), int(m[4], 16), *map(int, m.groups()[4:])
        stop = m.end() + size
        picture_ = bytes(data[m.end():stop])
        last = max(last, seq)
        if stop > end_at or zlib.crc32(picture_) != crc:
            bad, at = bad + 1, m.end()
            continue
        fields_.append((state, picture_))
        times.append(int(data[at:m.end()].split()[2]))
        qualities.append(q)
        rows, rows_missing, quality, at = rows + n_rows, rows_missing + n_missing, quality + q, stop
    return dict(fields=fields_, bad=bad, stray=stray, missing=last + 1 - len(fields_) - bad, rows=rows, rows_missing=rows_missing,
                quality=quality / max(1, len(fields_)), overruns=int(end.split()[5]),
                stops=pauses(times), qualities=(min(qualities, default=0), max(qualities, default=0)))


def pauses(times):
    """How long the picture stays the same, in ms: (the longest, how many of more than 100)"""
    gaps = [(b - a) / 1000 for a, b in zip(times, times[1:])]
    return round(max(gaps, default=0)), sum(g > 100 for g in gaps)


def last_lines(records, count):
    """(line, flags, pixels) of the last `count` lines"""
    chosen = []
    for r in reversed(records):
        if count <= 0:
            break
        chosen.append(r)
        count -= r[1]
    for z, n, px, payload in reversed(chosen):
        if z:
            for line, flags, _, _, pixels in decode_records(payload, n, px, pure=True):
                yield line, flags, pixels
        else:
            for at in range(0, len(payload), 8 + px):
                yield payload[at] | payload[at + 1] << 8, payload[at + 2], payload[at + 8:at + 8 + px]


def row_of(line, ntsc):
    first1, first2, half = (22, 285, 240) if ntsc else (23, 336, 288)       # as in vfm_color_view.py
    if first1 <= line < first1 + half:
        return 2 * (line - first1)
    return 2 * (line - first2) + 1 if first2 <= line < first2 + half else None


def picture(records):
    """(rows of 0-255, how many of them arrived); a row that did not arrive repeats the one above. None without lock."""
    rows, ntsc = {}, False
    for line, flags, pixels in last_lines(records, PICTURE_LINES):
        if flags & VLOCK:
            ntsc = bool(flags & NTSC)
            rows[row_of(line, ntsc)] = pixels
    rows.pop(None, None)
    if not rows:
        return None
    grey = bytes(max(0, min(255, ((v + 256 if v < WRAPPED else v) - BLACK) * 255 // (WHITE - BLACK))) for v in range(256))
    out, last = [], rows[min(rows)]
    for k in range(480 if ntsc else 576):
        last = rows.get(k, last)
        out.append(last.translate(grey))
    return out, len(rows)


def save_png(path, rows, width):
    px = len(rows[0])
    columns = [x * px // width for x in range(width)]
    raw = b''.join(b'\0' + bytes(row[c] for c in columns) for row in rows)

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body))
    Path(path).write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, len(rows), 8, 0, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))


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
                tail += piece
                if ends.search(tail):         # there may be fields behind it
                    break
                tail = tail[-1024:]
            if stop_after is not None and time.monotonic() - t0 > stop_after:
                self.port.write(b'STOP\n')
                stop_after = None
        return b''.join(data)

    def ask(self, command, prefix='OK'):
        self.port.reset_input_buffer()
        self.port.write((command + '\n').encode())
        data = self.collect(prefix.encode(), 2.0)
        # the last one: it may come right behind the end of a picture, which has no line feed
        found = re.findall(re.escape(prefix.encode()) + rb'[ -~]*(?=\r?\n)', data)
        if found:
            return found[-1].decode()
        raise TestError(f'{command} -> {ascii(data.strip()[-80:]) if data.strip() else "no answer"}')

    def drain(self, timeout=5.0, quiet=0.3):
        """Until nothing more comes: the P4 still sends the fields it had when the run ended"""
        t0 = last = time.monotonic()
        while time.monotonic() - last < quiet:
            if self.port.read(max(1, self.port.in_waiting)):
                last = time.monotonic()
            if last - t0 > timeout:
                raise TestError('it does not stop sending')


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


def record_mode(h, z, px, seconds):
    h.ask(f'VFMZ {z}')
    h.port.reset_input_buffer()
    h.port.write(f'VFM 2 2 {px} 0 0 1 {COMPRESSED_KBPS}\n'.encode())
    v = check_video(h.collect(b'END VFM', seconds + 8, stop_after=seconds))
    dstat = fields(h.ask('DSTAT?', 'DSTAT'))
    return dict(v, dropped_cpu=int(dstat['drop_cpu']), relocks=int(dstat['relocks']), quality=h.ask('VFMZ?', 'VFMZ') if z else '')


def compare(port, freq, seconds, out, log=print):
    """The video of each of MODES by the USB in use; its picture goes to the folder `out`.  Returns what is wrong."""
    h, usb = start(port, log)
    found = slow_usb(usb, usb_alone(h, 1)['MBps'])
    if found:
        return found                      # it would compare the port of the PC, not the video
    for command in ('VFMSRC 2', f'FREQ {freq - LO_BELOW_MHZ}', f'GAIN MANUAL {GAIN}'):
        h.ask(command)
    for z, px in MODES:
        name = f"{'compressed' if z else 'plain'} {px} px"
        try:
            v = record_mode(h, z, px, seconds)
        except TestError as e:
            found.append(f'{name}: {e}')
            log(found[-1])
            continue
        rate = v['lines'] / seconds
        log(f"{name}: {rate:.0f} lines/s ({100 * rate / ACTIVE_LINES:.0f} % of the picture), {v['bytes'] / seconds / 1e6:.2f} MB/s, "
            f"{v['bad']} bad frames, {v['stray']} stray bytes; dropped by the C5: {v['dropped_cpu']} (CPU), {v['dropped_rate']} (rate), "
            f"{v['overruns']} frames; relocks {v['relocks']}")
        if v['quality']:
            log('  ' + v['quality'])
        found += [f'{name}: {p}' for p in frame_problems(v)]
        pic = picture(v['records'])
        if pic:
            path = Path(out) / f"{'comprimido' if z else 'normal'}-{px}.png"
            save_png(path, pic[0], PICTURE_WIDTH)
            log(f'  picture: {path} ({pic[1]} of {len(pic[0])} rows)')
        else:
            log('  no picture: the C5 has no vertical lock')
    for command in ('VFMZ 0', 'GAIN HARDWARE'):
        h.ask(command)
    return found


def run_jpeg(port, freq, seconds, out, log=print):
    """256 px without compression to the P4, which sends JPEG.  Keeps the video in the folder `out`; returns what is wrong."""
    h, usb = start(port, log)
    found = slow_usb(usb, usb_alone(h, 1)['MBps'])
    if found:
        return found
    for command in ('VFMSRC 2', f'FREQ {freq - LO_BELOW_MHZ}', f'GAIN MANUAL {GAIN}', 'VFMZ 0'):
        h.ask(command)
    try:
        h.ask(f'P4JPEG {COMPRESSED_KBPS}')
    except TestError as e:
        raise TestError(f'{e}; if the P4 is not up to date, run it with -Flash') from None
    port.reset_input_buffer()
    port.write(b'VFM 2 2 256 0 0 1 0\n')
    v = check_fields(h.collect(b'END VFM', seconds + 8, stop_after=seconds))
    dstat = fields(h.ask('DSTAT?', 'DSTAT'))
    log(h.ask('P4?', 'P4 '))
    for command in ('P4JPEG 0', 'GAIN HARDWARE'):
        h.ask(command)
    n = len(v['fields'])
    log(f"jpeg 256 px: {n / seconds:.1f} fields/s, {100 * (1 - v['rows_missing'] / max(1, v['rows'])):.1f} % of their lines, "
        f"{sum(len(p) for _, p in v['fields']) / seconds / 1e6:.2f} MB/s, quality {v['quality']:.0f}, {v['bad']} bad and {v['missing']} missing fields, "
        f"{v['stray']} stray bytes; dropped by the C5: {dstat['drop_cpu']} lines (CPU), {v['overruns']} frames; relocks {dstat['relocks']}")
    if not n:
        return ['no picture: the C5 has no vertical lock']
    save_fields(Path(out), v['fields'], log)
    if v['bad'] or v['missing'] or v['stray']:
        found.append(f"jpeg: {v['bad']} bad and {v['missing']} missing fields, {v['stray']} stray bytes")
    return found


# --raw: places of Y, U and V in the picture that the JPEG encoder of the P4 takes; the first is what ESP-IDF says
ORDERS = ('013', '031', '102', '120')
BAR_COLOURS = ((191, 191, 191), (191, 191, 0), (0, 191, 191), (0, 191, 0), (191, 0, 191), (191, 0, 0), (0, 0, 191), (0, 0, 0))     # video_bars
RAW_PX = 544                          # one per 0.1 us (p4/main/video.h)
RAW_MODES = (('detalle', 60), ('fluido', 5))          # lowest JPEG quality: above it fields are skipped to fit
FFMPEG_TIMEOUT = 60
# --h264: (name, kB/s, largest QP): what fits in a good port and in a slow one; JPEG with the same bytes, to compare
H264_MODES = (('h264-850', 850, 36), ('h264-400', 400, 40), ('h264-220', 220, 44))
JPEG_MODES = (('jpeg-850', 850, 60), ('jpeg-220', 220, 5))      # the first, what FPV-PitScope asked for before H.264
DRAW_CRC = '4c1a1586'                 # of the rows of P4VEC, as the host draws them (tests/test_p4_video.py)
USB_SHARE = 0.95                      # of what the USB gives alone
KEY = 16                              # state of a field in H.264: a whole picture
FULL_RANGE = 'scale=in_range=pc:out_range=pc:in_color_matrix=bt601'          # the stream does not say it


def bars_error(picture_, kind='mjpeg'):
    """How far the bars of a picture are from what they should be: the worst difference of a component"""
    r = subprocess.run([shutil.which('ffmpeg'), '-loglevel', 'error', '-f', kind, '-i', '-', '-frames:v', '1', *(['-vf', FULL_RANGE] if kind == 'h264' else []), '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'],
                       input=picture_, capture_output=True, timeout=FFMPEG_TIMEOUT)
    if len(r.stdout) != RAW_PX * 240 * 3:
        return 255
    row = r.stdout[RAW_PX * 3 * 120:RAW_PX * 3 * 121]
    return max(abs(row[3 * (RAW_PX // 8 * bar + RAW_PX // 16) + c] - want[c]) for bar, want in enumerate(BAR_COLOURS) for c in range(3))


def find_order(h, out, log):
    """Which order gives the right colours: the P4 compresses bars that are known"""
    if not shutil.which('ffmpeg'):
        log('no ffmpeg: the order of the colours is not checked')
        return ORDERS[0]
    for order in ORDERS:
        h.port.reset_input_buffer()
        h.port.write(f'P4BARS {order}\n'.encode())
        data = h.collect(b'\nOK', 3)
        m = VFJ.search(data)
        if not m:
            raise TestError(f'P4BARS -> {data[:60]!r}; if the P4 is not up to date, run it with -Flash')
        bars = data[m.end():m.end() + int(m[7])]
        error = bars_error(bars)
        (Path(out) / f'barras-{order}.jpg').write_bytes(bars)
        log(f'bars {order}: off by {error}')
        if error < 40:
            return order
    log('no order gives the right colours')
    return ORDERS[0]


def speed(f):
    """Where the time of the P4 goes, from P4RAW?: a line lasts 63.6 us, 25400 cycles of each core"""
    if 'cpu_link' not in f:
        return 'the P4 is not up to date: run it with -Flash'
    line = int(f['packet_cycles']) // 3 + int(f['luma_cycles']) + int(f['colour_cycles'])      # a packet: 3 lines or more
    return (f"P4: at least {line} cycles per line (find {int(f['packet_cycles']) // 3}, luma {f['luma_cycles']}, colour {f['colour_cycles']}); "
            f"core 0: link {f['cpu_link']} %, painter {f['cpu_painter']} %; core 1: bridge {f['cpu_bridge']} %, decoder {f['cpu_decoder']} %, sender {f['cpu_sender']} %")


def check_drawing(h, log):
    """Before any video: does the P4 draw as the tests on the host?  Returns what is wrong"""
    answer = h.ask('P4VEC', 'P4VEC')
    log(answer)
    crc = fields(answer)['crc']
    return [] if crc == DRAW_CRC else [f'the vector instructions do not draw as on the host: crc {crc} instead of {DRAW_CRC}']


def record_raw(h, name, mode, seconds, out, log):
    """mode: the order for the P4, P4RAW or P4H264"""
    h.ask(mode)
    h.port.reset_input_buffer()
    h.port.write(b'VFMRAW\n')
    data = h.collect(b'END VFMRAW', seconds + 8, stop_after=seconds)
    v = check_fields(data, b'VFMRAW')
    log(f"{name}: {data[:data.index(10)].decode('ascii', 'replace')} (codes of a packet, buffers of the C5, level); {last_line(data, b'END VFMRAW')[1]}")
    n = len(v['fields'])
    log(f"{name}: {n / seconds:.1f} fields/s, {100 * (1 - v['rows_missing'] / max(1, v['rows'])):.1f} % of their lines, "
        f"{sum(len(p) for _, p in v['fields']) / seconds / 1e6:.2f} MB/s, quality {v['quality']:.0f}, {v['bad']} bad and {v['missing']} missing fields, {v['stray']} stray bytes; "
        f"quality from {v['qualities'][0]} to {v['qualities'][1]}; "
        f"longest stop {v['stops'][0]} ms, {v['stops'][1]} of more than 100")
    if n and mode.startswith('P4H264'):
        sizes = [[len(p) for s, p in v['fields'] if bool(s & KEY) == key] for key in (True, False)]
        log('  ' + ', '.join(f'{len(k)} {what} of {sum(k) / max(1, len(k)) / 1000:.1f} kB' for k, what in zip(sizes, ('whole pictures', 'predicted'))))
        save_h264(Path(out), v['fields'], log, f'color-{name}', seconds)
    elif n:
        save_fields(Path(out), v['fields'], log, f'color-{name}', seconds)
    h.drain()
    p4, c5 = h.ask('P4RAW?', 'P4RAW'), h.ask('PSTAT?', 'PSTAT')
    log('  ' + p4)
    log('  ' + c5)
    f, found = fields(p4), []
    if not n:
        return [f'{name}: no picture']
    lost = int(f['lost'])
    log(f'  {speed(f)}')
    if int(f.get('failed', 0)) or int(f.get('h264_big', 0)):
        found.append(f"{name}: {f['failed']} fields that the encoder could not do (error {f.get('h264_error', '?')}), {f.get('h264_big', 0)} too big")
    if lost or int(f['full']) or v['overruns']:
        found.append(f"{name}: {lost} packets lost between the chips, {f['full']} that the decoder had no time for, {v['overruns']} overruns in the C5")
    if v['bad'] or v['missing'] or v['stray']:
        found.append(f"{name}: {v['bad']} bad and {v['missing']} missing fields, {v['stray']} stray bytes")
    return found


def run_raw(port, freq, seconds, out, log=print):
    """The video decoded by the P4 at 544 px in colour, and the 256 px of --jpeg to compare.  Returns what is wrong."""
    h, usb = start(port, log)
    found = slow_usb(usb, usb_alone(h, 1)['MBps'])
    if found:
        return found
    if 'VFMRAW' not in h.ask('CAPS', 'CAPS').split():
        raise TestError('the C5 does not know VFMRAW: run it with -Flash')
    found += check_drawing(h, log)
    order = find_order(h, out, log)
    for command in (f'FREQ {freq - LO_BELOW_MHZ}', f'GAIN MANUAL {GAIN}'):
        h.ask(command)
    for name, quality in RAW_MODES:
        try:
            found += record_raw(h, name, f'P4RAW {COMPRESSED_KBPS} {quality} {order}', seconds, out, log)
        except TestError as e:
            found.append(f'{name}: {e}')
            log(found[-1])
    h.ask(f'P4RAW 0 0 {order}')
    return found + run_jpeg(port, freq, seconds, out, log)


def run_h264(port, freq, seconds, out, log=print):
    """The video of --raw in H.264 and in JPEG, with the bytes that fit in this USB port.  Returns what is wrong."""
    h, usb = start(port, log)
    rate = usb_alone(h, 1)['MBps'] * 1000
    log(f'USB {usb}: {rate:.0f} kB/s')
    if 'VFMRAW' not in h.ask('CAPS', 'CAPS').split():
        raise TestError('the C5 does not know VFMRAW: run it with -Flash')
    order, found = 'P4BARS 102 h264', check_drawing(h, log)
    h.port.reset_input_buffer()
    h.port.write(f'{order}\n'.encode())
    data = h.collect(b'\nOK', 3)
    m = VFJ.search(data)
    if not m:
        raise TestError(f'{order} -> {data[:60]!r}; if the P4 is not up to date, run it with -Flash')
    bars = data[m.end():m.end() + int(m[7])]
    (Path(out) / 'barras.h264').write_bytes(bars)
    if shutil.which('ffmpeg'):
        error = bars_error(bars, 'h264')
        log(f'bars in H.264: off by {error}')
        if error >= 40:
            found.append(f'the colours of H.264 are not right: off by {error}')
    for command in (f'FREQ {freq - LO_BELOW_MHZ}', f'GAIN MANUAL {GAIN}'):
        h.ask(command)
    modes = [(n, k, f'P4H264 {k} {q} 102') for n, k, q in H264_MODES] + [(n, k, f'P4RAW {k} {q} 102') for n, k, q in JPEG_MODES]
    for name, kBps, mode in modes:
        if kBps > USB_SHARE * rate:
            log(f'{name}: it does not fit in this USB port')
            continue
        try:
            found += record_raw(h, name, mode, seconds, out, log)
        except TestError as e:
            found.append(f'{name}: {e}')
            log(found[-1])
    for command in ('P4RAW 0 0 102', 'GAIN HARDWARE'):
        h.ask(command)
    side_by_side(Path(out), 'jpeg-850', 'h264-400', log)
    return found


def side_by_side(out, left, right, log):
    """Both videos at once: they were recorded one after the other, so the camera has to be still"""
    ffmpeg, files = shutil.which('ffmpeg'), [out / f'color-{n}.mp4' for n in (left, right)]
    if not ffmpeg or not all(f.exists() for f in files):
        return
    to = out / f'{left}-izquierda_{right}-derecha.mp4'
    r = subprocess.run([ffmpeg, '-y', '-loglevel', 'error', '-i', str(files[0]), '-i', str(files[1]), '-filter_complex', 'hstack=shortest=1,fps=60',
                        '-crf', '16', str(to)], capture_output=True)
    log(f'  {to}' if not r.returncode else f"  {to.name}: {r.stderr.decode(errors='replace').strip()[:200]}")


def save_h264(out, fields_, log, name, seconds):
    """The two streams as they came and, with ffmpeg, a video of the fields in turns and a picture of the last two woven"""
    first = next((k for k, (s, _) in enumerate(fields_) if s & KEY and not s & 2), None)
    if first is None:
        log('  no whole picture to start from')
        return
    streams = [out / f'{name}-{k + 1}.h264' for k in range(2)]
    for k, path in enumerate(streams):
        path.write_bytes(b''.join(p for s, p in fields_[first:] if bool(s & 2) == bool(k)))
    log(f'  streams: {streams[0]}, {streams[1]}')
    ffmpeg = shutil.which('ffmpeg')
    if not ffmpeg:
        return
    size = '640:480' if fields_[first][0] & 4 else '768:576'
    rate = len(fields_) / seconds / 2
    # each stream has half of the fields: they take turns, the second ones half a frame later
    turns = '[0:v]setpts=2*N/FR/2/TB[a];[1:v]setpts=(2*N+1)/FR/2/TB[b];[a][b]interleave'.replace('FR', f'{rate:.3f}')
    files = ((f'{name}.mp4', f'{turns},scale={size}:flags=bilinear:in_range=pc:out_range=tv:in_color_matrix=bt601,format=yuv420p', ['-r', f'{2 * rate:.3f}', '-crf', '16']),
             (f'{name}.png', f'{turns},weave,scale={size}:in_range=pc:out_range=pc:in_color_matrix=bt601,format=rgb24', ['-update', '1']))
    for file, how, more in files:
        r = subprocess.run([ffmpeg, '-y', '-loglevel', 'error', '-f', 'h264', '-i', str(streams[0]), '-f', 'h264', '-i', str(streams[1]),
                            '-filter_complex', how, *more, str(out / file)], capture_output=True)
        log(f'  {out / file}' if not r.returncode else f"  {file}: {r.stderr.decode(errors='replace').strip()[:200]}")


def save_fields(out, fields_, log, name='jpeg-256', seconds=None):
    """The fields as they came and, with ffmpeg, a video of them and a picture of the last two woven"""
    raw = out / f'{name}.mjpeg'
    raw.write_bytes(b''.join(p for _, p in fields_))
    log(f'  fields: {raw}')
    ffmpeg = shutil.which('ffmpeg')
    pair = next((k for k in range(len(fields_) - 2, -1, -1) if not fields_[k][0] & 2 and fields_[k + 1][0] & 2), None)
    if not ffmpeg or pair is None:
        return
    ntsc, colour = fields_[pair][0] & 4, fields_[pair][0] & 8
    rate = '60000/1001' if ntsc else '50'
    if colour:                            # 544 px, already with their levels; some fields may have been skipped
        rate = f'{len(fields_) / seconds:.3f}'
    size, levels = f'scale={PICTURE_WIDTH}:576:flags=bilinear', f"lutyuv=y='clip((val-{BLACK})*255/{WHITE - BLACK},0,255)'"
    two = b''.join(p for _, p in fields_[pair:pair + 2])
    video, still = f'format=gray,{levels},{size},format=yuv420p', f'format=gray,{levels},weave,scale={PICTURE_WIDTH}:ih:flags=neighbor'
    if colour:
        video, still = f"scale={'640:480' if ntsc else '768:576'}:flags=bilinear:out_range=tv,format=yuv420p", f"weave,scale={'640:480' if ntsc else '768:576'},format=rgb24"
    for file, data, how in ((f'{name}.mp4', raw.read_bytes(), ['-vf', video, '-crf', '16']), (f'{name}.png', two, ['-vf', still, '-frames:v', '1'])):
        r = subprocess.run([ffmpeg, '-y', '-loglevel', 'error', '-f', 'mjpeg', '-framerate', rate, '-i', '-', *how, str(out / file)],
                           input=data, capture_output=True)
        log(f'  {out / file}' if not r.returncode else f"  {file}: {r.stderr.decode(errors='replace').strip()[:200]}")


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


def slow_usb(usb, rate):
    if usb == 'hs' or rate >= FS_KBPS / 1000:
        return []
    return [f'USB at {rate:.2f} MB/s, below {FS_KBPS / 1000}: try another USB port of the PC']


def frame_problems(v):
    out = []
    if not v['lines_c5']:
        out.append('no video')
    lost, lines = v['missing'] - v['overruns'], v['lines_c5'] - v['lines']     # the C5 counts what it dropped as sent
    if v['bad'] or v['stray'] or lost or lines < 0 or (lines >= FRAME_LINES and not v['overruns']):
        out.append(f"video: {v['bad']} bad and {lost} missing frames, {v['stray']} stray bytes, {lines} lines missing")
    return out


def problems(r):
    b, v, out = r['blocks'], r['video'], []
    if b['bad'] or b['missing'] or b['why'] != 'limit':
        out.append(f"USB: {b['bad']} bad and {b['missing']} missing blocks, end {b['why']}")
    if r['usb'] == 'hs' and b['MBps'] < HS_NEED_MBPS:
        out.append(f"USB below {HS_NEED_MBPS:.0f} MB/s")
    out += slow_usb(r['usb'], b['MBps'])
    if not r['transport'].startswith('TRANSPORT SDIO') or 'VFM256' not in r['caps'].split():
        out.append('the C5 does not announce VFM256 over SDIO: is its firmware the one of esp32c5-wtdkp4c5-s1?')
    out += frame_problems(v)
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
    p.add_argument('--compressed', action='store_true', help='compare the plain and the compressed video')
    p.add_argument('--jpeg', action='store_true', help='256 px compressed by the P4')
    p.add_argument('--raw', action='store_true', help='544 px in colour decoded by the P4, and --jpeg to compare')
    p.add_argument('--h264', action='store_true', help='the video of --raw in H.264, and in JPEG to compare')
    p.add_argument('--out', help='also write the results to this file')
    a = p.parse_args()
    import serial                          # pyserial, part of the ESP-IDF environment
    told = []
    sys.stdout.reconfigure(errors='replace')      # the console may not have a character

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
            folder = Path(a.out).parent if a.out else Path('.')
            if a.h264:
                found = run_h264(port, a.freq, a.seconds, folder, log)
            elif a.raw:
                found = run_raw(port, a.freq, a.seconds, folder, log)
            elif a.jpeg:
                found = run_jpeg(port, a.freq, a.seconds, folder, log)
            elif a.compressed:
                found = compare(port, a.freq, a.seconds, folder, log)
            elif a.diagnose:
                diagnose(port, a.seconds, log)
                found = []
            else:
                found = problems(run(port, a.freq, a.seconds, log))
        except TestError as e:
            found = [str(e)]
        except Exception as e:             # the results so far are written all the same
            traceback.print_exc()
            found = [repr(e)]
    log('RESULT ' + ('; '.join(found) or 'OK'))
    if a.out:
        with open(a.out, 'w', encoding='utf-8') as f:
            f.write('\n'.join(told) + '\n')
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
