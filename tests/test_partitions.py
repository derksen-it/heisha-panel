#!/usr/bin/env python3
"""Validate the OTA layouts with ESP-IDF's partition tool, without a firmware build."""

import importlib.util
import os
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
IDF = Path(os.environ.get("IDF_PATH", str(ROOT.parent / "esp-idf")))
TOOL = IDF / "components/partition_table/gen_esp32part.py"
if not TOOL.exists():
    raise SystemExit("ESP-IDF not found; set IDF_PATH to run partition checks.")
spec = importlib.util.spec_from_file_location("idf_partitions", TOOL)
partitions = importlib.util.module_from_spec(spec)
spec.loader.exec_module(partitions)


class PartitionTest(unittest.TestCase):
    def load(self, profile, offset, flash_size):
        partitions.offset_part_table = offset
        table = partitions.PartitionTable.from_csv((ROOT / f"targets/{profile}/partitions.csv").read_text())
        table.verify()
        self.assertLessEqual(table.flash_size(), flash_size)
        decoded = partitions.PartitionTable.from_binary(table.to_binary())
        self.assertEqual([(p.name, p.offset, p.size) for p in table],
                         [(p.name, p.offset, p.size) for p in decoded])
        return {p.name: p for p in table}

    def test_s3_five_mib_slots_and_remaining_space_for_storage(self):
        table = self.load("s3", 0x8000, 16 * 1024 * 1024)
        self.assertEqual(set(table), {"nvs", "phy_init", "otadata", "ota_0", "ota_1", "storage"})
        self.assertEqual((table['nvs'].offset, table['nvs'].size), (0x9000, 0x6000))
        self.assertEqual((table['phy_init'].offset, table['phy_init'].size), (0xf000, 0x1000))
        self.assertEqual((table['otadata'].offset, table['otadata'].size), (0x10000, 0x2000))
        self.assertEqual(table['storage'].size, 6016 * 1024)
        self.assertEqual(table['storage'].offset + table['storage'].size, 16 * 1024 * 1024)
        self.assertEqual(table['ota_0'].size, table['ota_1'].size)
        self.assertEqual(table['ota_0'].offset, 0x20000)
        self.assertEqual(table['ota_0'].size, 5 * 1024 * 1024)
        self.assertEqual(table['ota_0'].offset + table['ota_0'].size, table['ota_1'].offset)
        self.assertEqual(table['ota_1'].offset + table['ota_1'].size, table['storage'].offset)
        for name in ('ota_0', 'ota_1'):
            self.assertEqual(table[name].offset % 0x10000, 0)
        available = 16 * 1024 * 1024 - table['storage'].size - table['ota_0'].offset
        self.assertEqual(table['ota_0'].size, available // 2)

    def test_p4_eight_mib_slots_and_remaining_space_for_storage(self):
        table = self.load("p4", 0x10000, 32 * 1024 * 1024)
        self.assertEqual(table['ota_0'].size, 8 * 1024 * 1024)
        self.assertEqual(table['ota_1'].size, 8 * 1024 * 1024)
        self.assertEqual((table['nvs'].offset, table['nvs'].size), (0x11000, 0x6000))
        self.assertEqual((table['otadata'].offset, table['otadata'].size), (0x17000, 0x2000))
        self.assertEqual((table['phy_init'].offset, table['phy_init'].size), (0x19000, 0x1000))
        self.assertEqual(table['ota_0'].offset, 0x20000)
        self.assertEqual(table['ota_0'].offset + table['ota_0'].size, table['ota_1'].offset)
        self.assertEqual(table['ota_1'].offset + table['ota_1'].size, table['storage'].offset)
        self.assertEqual(table['storage'].size, 16256 * 1024)
        self.assertEqual(table['storage'].offset + table['storage'].size, 32 * 1024 * 1024)


if __name__ == '__main__':
    unittest.main()
