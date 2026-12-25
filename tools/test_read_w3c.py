"""Host regression tests for continuous W-3c telemetry."""
import struct
import unittest
from read_w3c import decode_history, decode_session, decode_smmu_id, decode_scanout, decode_scanout_worker


class HistoryTest(unittest.TestCase):
    def test_wraps(self):
        for total in (0, 1, 17, 18, 19, 36, 37, 1152):
            data = bytearray(592)
            struct.pack_into("<4I", data, 0, 1, total, total, 0)
            for seq in range(1, total + 1):
                struct.pack_into("<8I", data, 16 + ((seq-1) % 18)*32,
                                 1, 4096, 0, seq, 2, 15, 2, 3)
            rows = decode_history(data)["recent"]
            self.assertEqual([r["gpu_us"] for r in rows], list(range(max(1, total-17), total+1)))
            self.assertTrue(all(r["gpu_us"] == r["job"] for r in rows))

    def test_invalid(self):
        for data in (bytes(591), bytes(592), struct.pack("<4I", 1, 1, 1, 0) + bytes(576)):
            with self.assertRaises(ValueError):
                decode_history(data)
        with self.assertRaises(ValueError):
            decode_session(bytes(371))

    def test_smmu_id(self):
        good = struct.pack("<8I", 1, 32, 0x4C017E06, 0x30000007, 0x5511, 0x24, 0x002C0406, 0)
        res = decode_smmu_id(good)
        self.assertEqual(res["mismatches"], [])
        self.assertEqual(res["scr0"], "0x002C0406")
        bad = struct.pack("<8I", 1, 32, 0x4C017E06, 0x30000007, 0x5511, 0x24, 0x002C0407, 0x10)
        res_bad = decode_smmu_id(bad)
        self.assertEqual(res_bad["mismatches"], ["sCR0"])
        self.assertEqual(res_bad["mismatch_mask"], "0x10")
        with self.assertRaises(ValueError):
            decode_smmu_id(bytes(31))

    def test_scanout(self):
        owner = struct.pack("<12IQII", 1, 64, 1, 0x80000000, 128 << 20,
                            0xB879F000, 1, 5, 5, 0, 795, 22100, 108500, 0, 0)
        res = decode_scanout(owner)
        self.assertEqual(res["state"], "open")
        self.assertEqual(res["vidmem_iova"], "0x80000000")
        self.assertEqual(res["vidmem_pa"], "0x1b879f000")
        self.assertEqual(res["good"], 5)
        self.assertEqual(res["blits"], 795)
        worker = struct.pack("<8I", 1, 32, 5, 5, 1, 0, 0, 0)
        wres = decode_scanout_worker(worker)
        self.assertEqual(wres["good"], 5)
        self.assertEqual(wres["cpu_fallback"], 1)
        with self.assertRaises(ValueError):
            decode_scanout(bytes(63))
        with self.assertRaises(ValueError):
            decode_scanout_worker(bytes(31))


if __name__ == "__main__":
    unittest.main()
