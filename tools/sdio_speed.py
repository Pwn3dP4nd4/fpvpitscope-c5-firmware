#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
"""SDIO speed sweep of the WTDKP4C5-S1 (docs/sdio-speed-test.md): drives both test firmwares over their debug UARTs
and prints a table.

Modes: a = test blocks only; b = a with the PARLIO receiver of the C5 at 40 MS/s; c = VFM video lines, 256 px,
uncompressed, VFMSRC 2 (needs a video transmitter on --freq); n = c with the frames discarded in the C5: what its
receiver manages without any transport; s = c with the word sum of VFMZ in each frame instead of the CRC-32.

  python tools/sdio_speed.py --c5 COM5 --p4 COM6 --freq 5800 --out sdio.md
"""
import argparse
import re
import sys
import time

VIDEO_MODES = {'c': 1, 'n': 2, 's': 3}    # argument of SDIOVFM
FRAME_LINES = 24                          # most lines in a VFL frame
NEED_MBPS = 6.0                           # modes a and b
RATE_MSPS, RATE_TOLERANCE = 40.0, 0.02    # PARLIO: below it samples are lost without a reported gap (seen: 39.87)


class TestError(Exception):
    pass


def fields(line):
    """'NAME a 1 b 2' -> {'a': '1', 'b': '2'} (the first of a repeated name wins)."""
    words, out = line.split()[1:], {}
    for key, value in zip(words, words[1:]):
        if not re.match(r'^-?[\d.]', key) and re.match(r'^-?[\d.]', value):
            out.setdefault(key, value)
    return out


def result(mode, clock, block, bufs, p4_stat, c5_end, pstat, dstat, sdio=''):
    """One table row from the answers of both chips."""
    if not c5_end.startswith('END '):
        raise TestError(f'C5: {c5_end}')
    p4, us = fields(p4_stat), int(fields(p4_stat)['us'])
    row = dict(mode=mode, clock=clock, block=block, bufs=bufs, khz=int(p4['khz']), phase=int(p4['phase']),
               MBps=int(p4['bytes']) / us if us else 0.0, received=int(p4['frames']), end=c5_end.split()[-1])
    row.update({k: int(p4[k]) for k in ('lost', 'crc', 'resync', 'ioerr', 'bufwait')})
    if mode in VIDEO_MODES:
        words = c5_end.split()            # END VFM seq blocks lost overruns lines out drop_rate why
        d = fields(dstat)
        row.update(sent=int(words[2]), dropped_frames=int(words[5]), lines=int(p4['lines']), lines_c5=int(words[7]),
                   dropped_lines=int(d['drop_cpu']) + int(d['drop_rate']), sync_lines=int(d['lines']), std=d['std'],
                   relocks=int(d['relocks']), lines_s=int(words[7]) / float(fields(pstat)['sec']))
        m = fields(sdio)                  # memory of the run: BitScrambler in use, buffers in the slow LP SRAM, free heap
        row.update(bs=int(m['vfm_bs']), lp=int(m['vfm_lp']), heap=int(m['vfm_heap']))
    else:
        row['sent'] = int(fields(c5_end)['blocks'])
    if mode != 'a':
        p = fields(pstat)
        row.update(duty=float(p['duty']), overruns=int(p['overruns']) + int(p['late']), cpb=float(p['cpb']),
                   MSps=float(p['rate']) / 1e6)
    return row


def problems(r):
    """Why a row does not meet the criterion ([]: it does)."""
    if r.get('error'):
        return [r['error']]
    out = [f'{k} {r[k]}' for k in ('lost', 'crc', 'resync', 'ioerr') if r[k]]
    if r['mode'] != 'n' and r['received'] != r['sent']:
        out.append(f"{r['sent'] - r['received']} of {r['sent']} blocks missing")
    if r['mode'] != 'a':
        if r['duty'] < 1 or r['overruns']:
            out.append(f"PARLIO duty {r['duty']:.4f}, overruns {r['overruns']}")
        if abs(r['MSps'] - RATE_MSPS) > RATE_TOLERANCE:
            out.append(f"PARLIO {r['MSps']:.2f} MS/s")
    if r['mode'] in 'ab':
        if r['MBps'] < NEED_MBPS:
            out.append(f"below {NEED_MBPS:.0f} MB/s")
    elif not r['lines_c5']:
        out.append('no video')
    else:
        if r['dropped_lines'] or r['dropped_frames']:
            out.append(f"C5 dropped {r['dropped_lines']} lines, {r['dropped_frames']} frames")
        if not r['bs']:
            out.append('no BitScrambler (memory)')
        # a run that stops drops the frame it was filling
        if r['mode'] != 'n' and (r['lines_c5'] - r['lines'] >= FRAME_LINES or r['lines'] > r['lines_c5']):
            out.append(f"{r['lines_c5'] - r['lines']} lines missing")
    return out


COLUMNS = [('mode', '{}'), ('khz', '{}'), ('phase', '{}'), ('block', '{}'), ('bufs', '{}'), ('MBps', '{:.2f}'), ('lost', '{}'),
           ('crc', '{}'), ('resync', '{}'), ('ioerr', '{}'), ('duty', '{:.4f}'), ('overruns', '{}'), ('MSps', '{:.2f}'),
           ('cpb', '{:.2f}'), ('lines_s', '{:.0f}'), ('dropped_lines', '{}'), ('dropped_frames', '{}'),
           ('bs', '{}'), ('lp', '{}'), ('heap', '{}')]


def table(rows):
    lines = ['| ' + ' | '.join(k for k, _ in COLUMNS) + ' | result |', '|---' * (len(COLUMNS) + 1) + '|']
    for r in rows:
        cells = [f.format(r[k]) if k in r else '' for k, f in COLUMNS]
        lines.append('| ' + ' | '.join(cells) + ' | ' + ('; '.join(problems(r)) or 'OK') + ' |')
    return '\n'.join(lines)


class Chip:
    """Line protocol on one serial port."""
    def __init__(self, name, port, timeout=2.0, raw=None):
        self.name, self.port, self.timeout, self.raw = name, port, timeout, raw or (lambda text: None)

    def wait(self, prefixes, timeout=None, sent=''):
        end, last = time.monotonic() + (self.timeout if timeout is None else timeout), ''
        while time.monotonic() < end:
            line = self.port.readline().decode('ascii', 'replace').strip()
            if line:
                self.raw(f'{self.name} < {line}')
            if line.startswith(prefixes):
                return line
            if line.startswith('ERR'):
                raise TestError(f'{self.name}: {sent} -> {line}')
            last = line or last
        raise TestError(f'{self.name}: no answer to {sent}' + (f' (last line: {last[:60]})' if last else ''))

    def ask(self, command, *prefixes, timeout=None):
        self.port.reset_input_buffer()
        self.raw(f'{self.name} > {command}')
        self.port.write((command + '\n').encode())
        return self.wait(prefixes or ('OK',), timeout, command)


    def listen(self, seconds):
        """Reads (and logs) for a while: what nobody reads fills the buffer of the port, and the chip cannot answer."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            line = self.port.readline().decode('ascii', 'replace').strip()
            if line:
                self.raw(f'{self.name} < {line}')


class Bench:
    def __init__(self, c5, p4, seconds, freq, phase, setup=()):
        self.c5, self.p4, self.seconds, self.freq, self.phase, self.setup = c5, p4, seconds, freq, phase, setup

    def wake_p4(self):
        """Opening its port can restart the P4 (USB Serial/JTAG); it answers again within a few seconds."""
        for _ in range(5):
            try:
                return self.p4.ask('STAT?', 'STAT')
            except TestError:
                continue

    def open_link(self, clock):
        """Resets the C5 as well, so that every configuration starts from the same state."""
        self.p4.ask(f'CLK {clock}' + ('' if self.phase is None else f' {self.phase}'))
        link = self.p4.wait(('LINK',), self.p4.timeout + 10, 'CLK')
        if not link.startswith('LINK up') or abs(int(fields(link)['khz']) - clock) > clock / 10:   # restarted: 20 MHz
            raise TestError(f'P4: {link}')
        self.c5.ask('SYNC 1', 'SYNC 1')
        for command in ('VFMSRC 2', 'VFMZ 0', f'FREQ {self.freq}', *self.setup):
            self.c5.ask(command)

    def measure(self, mode, clock, block, bufs):
        self.p4.ask('ZERO', 'OK ZERO')
        if mode in VIDEO_MODES:
            self.c5.ask(f'SDIOVFM {VIDEO_MODES[mode]}')
            self.c5.ask('VFM 2 2 256 0 0 0 0', 'OK VFM', timeout=self.c5.timeout + 3)    # all lines, no rate limit, no colour
            self.p4.listen(self.seconds)
            end = self.c5.ask('STOP', 'END VFM', timeout=self.c5.timeout + 5)
            self.c5.ask('SDIOVFM 0')
        else:
            run = f'SDIORUN {self.seconds} {int(mode == "b")}'
            self.c5.ask(run, 'OK SDIORUN')
            self.p4.listen(self.seconds)
            end = self.c5.wait(('END SDIORUN',), self.c5.timeout + 5, run)
        time.sleep(0.2)                    # the P4 checks what it still has
        stat = self.p4.ask('STAT?', 'STAT')
        pstat = self.c5.ask('PSTAT?', 'PSTAT') if mode != 'a' else ''
        dstat = self.c5.ask('DSTAT?', 'DSTAT') if mode in VIDEO_MODES else ''
        sdio = self.c5.ask('SDIO?', 'SDIO') if mode in VIDEO_MODES else ''
        return result(mode, clock, block, bufs, stat, end, pstat, dstat, sdio)


def sweep(bench, clocks, blocks, buffers, modes, log=print):
    rows = []
    bench.wake_p4()
    for clock in clocks:
        for block in blocks:
            for bufs in buffers:
                where = dict(clock=clock, block=block, bufs=bufs)
                try:
                    bench.open_link(clock)
                    bench.c5.ask(f'SDIOCFG {block} {bufs}')
                except TestError as e:
                    rows.append(dict(where, mode='-', khz=clock, error=str(e)))
                    log(f'{clock} kHz, {bufs} x {block}: {e}')
                    continue
                for mode in modes:
                    try:
                        row = bench.measure(mode, clock, block, bufs)
                    except TestError as e:
                        row = dict(where, mode=mode, khz=clock, error=str(e))
                    rows.append(row)
                    log(f"{clock} kHz, {bufs} x {block}, mode {mode}: {row.get('MBps', 0):.2f} MB/s, {'; '.join(problems(row)) or 'OK'}")
    return rows


def open_port(name):
    import serial                          # pyserial, part of the ESP-IDF environment
    port = serial.Serial(baudrate=115200, timeout=0.2)
    port.dtr = port.rts = False            # with them the USB Serial/JTAG (and many adapters) reset the chip
    port.port = name
    port.open()
    return port


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--c5', required=True, help='serial port of the C5 (connector J7)')
    p.add_argument('--p4', required=True, help='serial port of the P4 (connector J8, or its USB Serial/JTAG on USB-C J1)')
    p.add_argument('--clocks', type=int, nargs='+', default=[20000, 40000, 50000], metavar='KHZ')
    p.add_argument('--blocks', type=int, nargs='+', default=[1024, 2048, 3584], metavar='BYTES', help='512..4092, multiple of 4')
    p.add_argument('--buffers', type=int, nargs='+', default=[4, 8, 16], metavar='N', help='1..32')
    p.add_argument('--modes', default='abc')
    p.add_argument('--seconds', type=int, default=5)
    p.add_argument('--freq', type=int, default=5800, help='MHz of the C5 receiver (mode c: of the transmitter)')
    p.add_argument('--phase', type=int, choices=range(4), help='P4 input delay (default: 0 up to 20 MHz, 2 above)')
    p.add_argument('--setup', action='append', default=[], metavar='COMMAND', help='more C5 commands, e.g. "GAIN 40"')
    p.add_argument('--out', help='also write the table to this file')
    p.add_argument('--raw', default='sdio-raw.log', help='everything both chips said (default: %(default)s)')
    a = p.parse_args()
    with open_port(a.c5) as c5, open_port(a.p4) as p4, open(a.raw, 'w', encoding='utf-8') as f:
        def raw(text):
            f.write(text + '\n')
        rows = sweep(Bench(Chip('C5', c5, raw=raw), Chip('P4', p4, raw=raw), a.seconds, a.freq, a.phase, a.setup), a.clocks, a.blocks, a.buffers, a.modes)
    text = table(rows)
    print('\n' + text)
    if a.out:
        with open(a.out, 'w', encoding='utf-8') as f:
            f.write(text + '\n')
    return 0 if any(not problems(r) for r in rows if r['mode'] in 'cs') else 1


if __name__ == '__main__':
    sys.exit(main())
