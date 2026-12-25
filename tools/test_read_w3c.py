"""Host regression tests for continuous W-3c telemetry."""
import struct
import unittest
from read_w3c import decode_history, decode_session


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


if __name__ == "__main__":
    unittest.main()
