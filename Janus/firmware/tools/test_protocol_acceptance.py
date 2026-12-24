"""Checks for the live harness; never opens a port or injects input."""
import unittest
from protocol_acceptance import response_body


class ResponseTest(unittest.TestCase):
    def test_fixed_queries_validate_echo_and_strip_only_that_byte(self):
        for cmd, length in ((0x82,11),(0x83,48),(0x87,3),(0x88,5),(0x89,1),(0x8b,52),(0x8c,16)):
            body = bytes(range(length))
            self.assertEqual(response_body(127,cmd,body+b'\x7f'),body)
            for bad in (body,body+b'\x7e',body+b'\x7f\0'):
                with self.assertRaises(ValueError):
                    response_body(127,cmd,bad)

    def test_dynamic_reject_records_are_bounded_and_exact(self):
        for n in range(9):
            body=bytes([n])+bytes(range(4*n))
            self.assertEqual(response_body(3,0x8a,body+b'\x03'),body)
        for bad in (b'',b'\x09'+bytes(36)+b'\x03',b'\x01\x03'):
            with self.assertRaises(ValueError):
                response_body(3,0x8a,bad)

    def test_async_and_ack_payloads_remain_intact(self):
        for cmd in (0x80,0x81,0x84,0x85,0x86):
            self.assertEqual(response_body(2,cmd,b'\x02\x03'),b'\x02\x03')


if __name__ == '__main__':
    unittest.main()
