import unittest

from lunar.BM import (
    BASE32_ALPHABET,
    KEY,
    MASK,
    OFFSET,
    decode,
    encode,
)


class BM32Tests(unittest.TestCase):
    def test_round_trip_unicode(self):
        text = "Admin1234 Chinese \u4e2d\u6587 \\ \U0001f600"
        encoded = encode(text)

        self.assertEqual(len(encoded), len(text) * 5)
        self.assertEqual(decode(encoded), text)

    def test_default_login_records_match_kernel_constants(self):
        self.assertEqual(encode("1234"), "ALDVPALK4OALSDNALZKM")
        self.assertEqual(encode("Admin"), "AOXE7AWTY4AYUXTAXX3XAY36S")

    def test_rejects_malformed_input(self):
        with self.assertRaises(ValueError):
            decode("AB")
        with self.assertRaises(ValueError):
            decode("AAAA?")
        with self.assertRaises(ValueError):
            encode("\0")

    def test_rejects_invalid_unicode_scalar(self):
        codepoint = 0x110000
        value = (codepoint * KEY + OFFSET) & MASK
        encoded = "".join(
            BASE32_ALPHABET[(value >> shift) & 31]
            for shift in (20, 15, 10, 5, 0)
        )

        with self.assertRaises(ValueError):
            decode(encoded)


if __name__ == "__main__":
    unittest.main()
