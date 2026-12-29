"""Host regression tests for continuous W-3c telemetry."""
import struct
import unittest
from read_w3c import (decode_apps_smmu, decode_history, decode_mdp_flip, decode_render,
                      decode_render_worker, decode_session, decode_smmu_id, decode_scanout,
                      decode_scanout_worker)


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

    def test_apps_smmu(self):
        # 2 SMRs: idx 0 invalid, idx 1 matches 0x0900 mask 0x0402 -> bypass (type 1)
        data = struct.pack("<8I2I2I", 1, 48, 0x00200402, 0x4C017E02, 0x6000003D, 0x5111, 0, 2,
                           0x00000000, 0x84020900, 0x00000000, 0x00010000)
        res = decode_apps_smmu(data)
        self.assertEqual(res["valid_smr_count"], 1)
        self.assertEqual(len(res["mdp_matches"]), 1)
        self.assertEqual(res["mdp_matches"][0]["type"], "bypass")
        self.assertEqual(res["mdp_matches"][0]["matched_mdp_sids"], ["0x0900", "0x0902", "0x0D00", "0x0D02"])
        with self.assertRaises(ValueError):
            decode_apps_smmu(bytes(31))

    def test_mdp_flip(self):
        rec = struct.pack("<14IQ", 1, 64, 2, 0, 0xE1000000, 0xA0000000, 0,
                          12, 12, 0, 1, 1, 0xE1000000, 18000, 120000)
        res = decode_mdp_flip(rec)
        self.assertEqual(res["state"], "closed")
        self.assertEqual(res["vidmem_pa"], "0xa0000000")
        self.assertEqual(res["good"], 12)
        self.assertEqual(res["restore_ok"], 1)
        self.assertEqual(res["avg_us"], 10000)
        with self.assertRaises(ValueError):
            decode_mdp_flip(bytes(63))

    def test_render(self):
        rec = struct.pack("<10IQ12I", 1, 96, 2, 3, 8, 8, 0, 1024, 950, 0, 4000,
                          0, 77, 0x10000000, 0x00000001, 128, 0, 0, 0, 0, 0, 0, 0)
        res = decode_render(rec)
        self.assertEqual(res["state"], "closed")
        self.assertEqual(res["stage"], 3)
        self.assertEqual(res["good"], 8)
        self.assertEqual(res["total_dwords"], 1024)
        self.assertEqual(res["last_ib_va"], "0x110000000")
        self.assertEqual(res["avg_us"], 500)
        wrec = struct.pack("<8I", 1, 32, 8, 8, 0, 1, 0, 0)
        wres = decode_render_worker(wrec)
        self.assertEqual(wres["good"], 8)
        self.assertEqual(wres["skipped"], 1)
        rec2 = struct.pack("<10IQ14I", 2, 104, 2, 1, 9760, 9759, 1, 1024, 950, 0, 4000,
                           0xC0000185, 0x5655, 0x05718000, 0, 0x342, 0, 0, 0, 0,
                           0x80000402, 0x05825940, 0, 0x000F0013, 4242)
        res2 = decode_render(rec2)
        self.assertEqual(res2["fsynr0"], "0x000F0013")
        self.assertEqual(res2["process_id"], 4242)
        wrec3 = struct.pack("<12I32I12I", 3, 224, 10, 9, 1, 0, 0, 0, 0, 0xC0000185, 1200, 0,
                            *([0] * 32), 1, 0, 0, 0xC0000185, 4242, 7, 0x5655,
                            0x80000402, 0x000F0013, 0, 0x05825940, 0)
        wres3 = decode_render_worker(wrec3)
        self.assertEqual(wres3["recoveries"], 1)
        self.assertEqual(wres3["last_fault_pid"], 4242)
        self.assertEqual(wres3["last_fault_fsynr0"], "0x000F0013")
        self.assertEqual(wres3["last_fault_addr"], "0x5825940")
        with self.assertRaises(ValueError):
            decode_render(bytes(95))
        with self.assertRaises(ValueError):
            decode_render_worker(bytes(31))


if __name__ == "__main__":
    unittest.main()
