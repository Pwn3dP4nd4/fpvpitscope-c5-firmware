"""tools/sdio_speed.py: reading the answers of both chips, the verdict, and a sweep against two fake serial ports."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import sdio_speed as sp

P4 = ('STAT bytes 20480000 us 2000000 frames 10000 lines 0 lost 0 crc 0 resync 0 skipped 0 ioerr 0 bufwait 0 '
      'khz 40000 phase 2')
PSTAT = ('PSTAT blocks 24414 bytes 199999488 lost 0 overruns 0 late 0 duty 1.0000 maxlag 16384 lsb 4 peak 90 '
         'sec 5.00 rate 40000000 cpb 3.10 win 1 lsb0 4 changes 0 blocks_per_lsb 0 0 0 0 5 0 0')
DSTAT = ('DSTAT vfm blocks 24414 lines 78000 sync 77990 fly 10 out 77900 drop_rate 0 drop_cut 100 vbi 0 vsyncs 250 '
         'relocks 0 acq 1 pol 1 std 1 qs 3 tip_khz -2100 blank_khz 300 T_ns 64000 bins_lp 0 cps_disc 1.00 '
         'cps_sync 0.50 cps_slice 1.20 drop_cpu 0')
SDIO_VFM = 'SDIO ready 1 bytes 2048 buffers 8 pending 0 heap 60000 largest 30000 vfm_bs 1 vfm_lp 0 vfm_heap 9000 vfm_largest 5000'
VFM_END = 'END VFM 6100 24414 0 0 78000 77900 0 stop'
RUN_END = 'END SDIORUN blocks 10000 bytes 20480000 us 2000100 pending 0 xor 00000000 limit'


def row(mode, **change):
    p4 = P4 if mode in 'ab' else P4.replace('lines 0', 'lines 77900').replace('frames 10000', 'frames 6100')
    r = sp.result(mode, 40000, 2048, 16, p4, RUN_END if mode in 'ab' else VFM_END, PSTAT if mode != 'a' else '',
                  DSTAT if mode in 'csn' else '', SDIO_VFM if mode in 'csn' else '')
    r.update(change)
    return r


class Reading(unittest.TestCase):
    def test_rate_and_counters(self):
        r = row('a')
        self.assertAlmostEqual(r['MBps'], 10.24)
        self.assertEqual((r['khz'], r['sent'], r['received'], r['lost'], r['crc']), (40000, 10000, 10000, 0, 0))

    def test_parlio_figures(self):
        r = row('b')
        self.assertEqual((r['duty'], r['overruns'], r['cpb']), (1.0, 0, 3.1))
        self.assertAlmostEqual(r['MSps'], 40.0)

    def test_video_lines(self):
        r = row('c')
        self.assertEqual((r['lines'], r['lines_c5'], r['dropped_lines'], r['dropped_frames']), (77900, 77900, 0, 0))

    def test_an_error_answer_is_reported_not_guessed(self):
        with self.assertRaises(sp.TestError):
            sp.result('a', 40000, 2048, 16, P4, 'ERR sdio_busy', '', '')


class Verdict(unittest.TestCase):
    def test_good_rows(self):
        for mode in 'abc':
            self.assertEqual(sp.problems(row(mode)), [], mode)

    def test_a_and_b_need_6_MB_per_second(self):
        self.assertEqual(len(sp.problems(row('b', MBps=5.9))), 1)

    def test_c_needs_every_line_not_6_MB_per_second(self):
        self.assertEqual(sp.problems(row('c', MBps=4.1)), [])
        self.assertTrue(sp.problems(row('c', lines=77876)))
        self.assertTrue(sp.problems(row('c', dropped_lines=1)))
        self.assertTrue(sp.problems(row('c', dropped_frames=1)))

    def test_the_frame_cut_by_the_stop_is_not_a_loss(self):
        self.assertEqual(sp.problems(row('c', lines=77877)), [])               # up to 23 lines, all frames arrived
        self.assertTrue(sp.problems(row('c', lines=77877, received=6099)))

    def test_c_reports_a_run_without_the_bitscrambler(self):
        self.assertIn('no BitScrambler', ' '.join(sp.problems(row('c', bs=0))))

    def test_n_measures_the_c5_alone(self):
        r = row('n', received=0, lines=0, MBps=0.0)
        self.assertEqual(sp.problems(r), [])
        self.assertAlmostEqual(r['lines_s'], 77900 / 5.0)
        self.assertTrue(sp.problems(dict(r, dropped_lines=5)))

    def test_c_without_video_is_not_a_pass(self):
        self.assertIn('no video', ' '.join(sp.problems(row('c', lines=0, lines_c5=0))))

    def test_any_loss_or_error_fails(self):
        for key in ('lost', 'crc', 'resync', 'ioerr'):
            self.assertTrue(sp.problems(row('a', **{key: 1})), key)
        self.assertTrue(sp.problems(row('a', received=9999)))        # the last blocks never arrived

    def test_parlio_must_not_lose_samples(self):
        self.assertTrue(sp.problems(row('b', duty=0.9999)))
        self.assertTrue(sp.problems(row('b', overruns=1)))
        self.assertTrue(sp.problems(row('b', MSps=39.87)))           # samples lost without a reported gap


class FakePort:
    """Answers command lines as one of the chips does."""
    def __init__(self, answers):
        self.answers, self.sent, self.pending = answers, [], b''

    def write(self, data):
        line = data.decode().strip()
        self.sent.append(line)
        self.pending += ''.join(a + '\n' for a in self.answers(line)).encode()

    def readline(self):
        line, sep, rest = self.pending.partition(b'\n')
        self.pending = rest
        return line + sep

    def reset_input_buffer(self):
        self.pending = b''


def c5_answers(line):
    if line == 'SYNC 1':
        return ['SYNC 1']
    if line.startswith('SDIORUN'):
        return ['OK SDIORUN 1 0 2048 16', RUN_END]
    if line.startswith('VFM '):
        return ['OK VFM 20000000 2 256 0 0 0 0 8192']
    return {'STOP': [VFM_END], 'SDIO?': [SDIO_VFM], 'PSTAT?': [PSTAT], 'DSTAT?': [DSTAT]}.get(line, ['OK'])


def p4_answers(line):
    if line.startswith('CLK'):
        return ['OK CLK', 'LINK up khz 40000 phase 2']
    return {'ZERO': ['SDIO t_ms 1 MBps 1', 'OK ZERO'], 'STAT?': [P4]}.get(line, ['ERR command'])


class Sweep(unittest.TestCase):
    def sweep(self, c5=c5_answers, p4=p4_answers, modes='ab'):
        self.c5, self.p4 = FakePort(c5), FakePort(p4)
        bench = sp.Bench(sp.Chip('C5', self.c5, 0.05), sp.Chip('P4', self.p4, 0.05), seconds=0, freq=5800, phase=None)
        return sp.sweep(bench, [40000], [2048], [8, 16], modes, log=lambda *_: None)

    def test_one_row_per_combination(self):
        rows = self.sweep(modes='abc')
        self.assertEqual([(r['bufs'], r['mode']) for r in rows], [(n, m) for n in (8, 16) for m in 'abc'])
        self.assertIn('SDIOCFG 2048 16', self.c5.sent)
        self.assertIn('SDIORUN 0 1', self.c5.sent)
        self.assertTrue(any(c.startswith('VFM 2 2 256 0 0 0 0') for c in self.c5.sent))
        self.assertIn('FREQ 5800', self.c5.sent)

    def test_the_c5_is_set_up_again_after_each_clock_change(self):
        self.sweep()
        self.assertEqual(self.p4.sent.count('CLK 40000'), 2)
        self.assertEqual(self.c5.sent.count('SYNC 1'), 2)

    def test_too_many_buffers_is_a_row_and_the_sweep_goes_on(self):
        rows = self.sweep(c5=lambda l: ['ERR sdio_config'] if l == 'SDIOCFG 2048 8' else c5_answers(l))
        self.assertEqual([r.get('error', '') for r in rows], ['C5: SDIOCFG 2048 8 -> ERR sdio_config', '', ''])

    def test_n_discards_the_frames_in_the_c5(self):
        self.sweep(modes='n')
        self.assertIn('SDIOVFM 2', self.c5.sent)

    def test_s_is_c_with_the_word_sum(self):
        self.sweep(modes='s')
        self.assertIn('SDIOVFM 3', self.c5.sent)
        self.assertEqual(sp.problems(row('s')), [])
        self.assertTrue(sp.problems(row('s', lines=77000)))

    def test_reads_the_p4_during_the_run(self):
        """It prints a line per second: unread, they fill the buffer of the port and the P4 cannot answer."""
        said = []
        p4 = lambda line: ['OK ZERO', 'SDIO t_ms 5000 MBps 4.210'] if line == 'ZERO' else p4_answers(line)
        for mode in 'bs':
            said.clear()
            bench = sp.Bench(sp.Chip('C5', FakePort(c5_answers), 0.05), sp.Chip('P4', FakePort(p4), 0.05, raw=said.append),
                             seconds=0.01, freq=5800, phase=None)
            bench.measure(mode, 40000, 2048, 8)
            self.assertIn('P4 < SDIO t_ms 5000 MBps 4.210', said)

    def test_waits_for_a_p4_that_restarts_when_its_port_opens(self):
        asked = []
        def p4(line):
            asked.append(line)
            return [] if len(asked) == 1 else p4_answers(line)
        self.assertEqual([r.get('error', '') for r in self.sweep(p4=p4)], [''] * 4)

    def test_silent_chip_is_an_error_row(self):
        rows = self.sweep(p4=lambda l: [])
        self.assertTrue(all('no answer' in r['error'] for r in rows))

    def test_a_p4_that_restarted_at_another_clock_is_an_error(self):
        rows = self.sweep(p4=lambda l: ['OK CLK', 'LINK up khz 20000 phase 0'] if l.startswith('CLK') else p4_answers(l))
        self.assertTrue(all('LINK up khz 20000' in r['error'] for r in rows))

    def test_table_has_every_row(self):
        text = sp.table(self.sweep(c5=lambda l: ['ERR sdio_config'] if l == 'SDIOCFG 2048 8' else c5_answers(l)))
        self.assertEqual(len(text.splitlines()), 2 + 3)
        self.assertIn('ERR sdio_config', text)
        self.assertIn('10.24', text)


if __name__ == '__main__':
    unittest.main()
