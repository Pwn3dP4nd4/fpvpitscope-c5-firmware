"""Partition tables with two update slots of the WTDKP4C5-S1 (both chips)."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
MB = 1 << 20


def table(name):
    rows = [[c.strip() for c in line.split(',')] for line in (ROOT / name).read_text().splitlines() if line and line[0] != '#']
    return {r[0]: (r[1], r[2], int(r[3], 0), int(r[4], 0)) for r in rows}


class OtaPartitions(unittest.TestCase):
    def check(self, name, flash, first_free):
        t = table(name)
        end = first_free                  # after the partition table itself
        for label, (_, _, offset, size) in sorted(t.items(), key=lambda p: p[1][2]):
            self.assertGreaterEqual(offset, end, label)
            end = offset + size
        self.assertLessEqual(end, flash)
        self.assertEqual(t['otadata'][:2] + t['otadata'][3:], ('data', 'ota', 0x2000))
        self.assertEqual(t['ota_0'][3], t['ota_1'][3])
        for slot in ('ota_0', 'ota_1'):
            self.assertEqual((t[slot][0], t[slot][1], t[slot][2] % 0x10000), ('app', slot, 0))
        self.assertFalse(any(kind == 'app' and sub == 'factory' for kind, sub, _, _ in t.values()))
        return t

    def test_c5(self):
        t = self.check('partitions-wtdkp4c5-s1.csv', 4 * MB, 0x9000)
        self.assertGreater(t['ota_0'][3], 1.5 * MB)      # the firmware takes 0.95 MB

    def test_p4(self):
        self.check('p4/partitions.csv', 16 * MB, 0x9000)


if __name__ == '__main__':
    unittest.main()
