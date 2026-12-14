"""Protocol fixtures independent of the captured monitor traffic."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from ddc_decode_capture import decode


class Bus:
    def __init__(self):
        self.samples = bytearray()
        self.level(1, 1)

    def level(self, sda, scl):
        self.samples.extend([sda | (scl << 1)] * 5)

    def start(self):
        self.level(1, 0)
        self.level(1, 1)
        self.level(0, 1)
        self.level(0, 0)

    def byte(self, value, ack=True):
        for bit in [bool(value & (1 << i)) for i in range(7, -1, -1)] + [not ack]:
            self.level(bit, 0)
            self.level(bit, 1)
            self.level(bit, 0)

    def stop(self):
        self.level(0, 0)
        self.level(0, 1)
        self.level(1, 1)


class DecodeTests(unittest.TestCase):
    def test_combined_edid_address_ack_and_last_byte_nack(self):
        bus = Bus()
        bus.start()
        bus.byte(0xa0)
        bus.byte(0)
        bus.start()
        bus.byte(0xa1)
        bus.byte(0x5a, ack=False)
        bus.stop()
        result = decode(bus.samples, 1000000)
        self.assertEqual((result['starts'], result['stops']), (2, 1))
        write, read = result['frames']
        self.assertEqual(write['endReason'], 'repeated_start')
        self.assertEqual((write['address'], write['read']), (0x50, False))
        self.assertEqual((read['address'], read['read']), (0x50, True))
        self.assertTrue(read['repeated'])
        self.assertEqual([(b['value'], b['ack']) for b in read['bytes']],
                         [(0xa1, True), (0x5a, False)])
        self.assertEqual(result['simultaneousEdges'], [])

    def test_incomplete_capture_does_not_invent_stop(self):
        bus = Bus()
        bus.start()
        bus.byte(0x6f)
        result = decode(bus.samples, 1000000)
        self.assertEqual(result['stops'], 0)
        self.assertEqual(result['frames'][0]['endReason'], 'capture_end')

    def test_idle_has_no_frames(self):
        self.assertEqual(decode(bytes([3] * 100), 1000000)['frames'], [])


if __name__ == '__main__':
    unittest.main()
