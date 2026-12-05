"""Reversible per-character BM32 text encoding."""

KEY = 7391
OFFSET = 2048
BASE32_ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567"
CODE_WIDTH = 5
MODULUS = 1 << (5 * CODE_WIDTH)
MASK = MODULUS - 1
INVERSE_KEY = pow(KEY, -1, MODULUS)


def encode(text: str) -> str:
    """Encode each Unicode scalar as five unpadded RFC 4648 Base32 symbols."""
    if not isinstance(text, str):
        raise TypeError("text must be str")

    encoded = []
    for char in text:
        codepoint = ord(char)
        if codepoint == 0 or 0xD800 <= codepoint <= 0xDFFF:
            raise ValueError("NUL and surrogate code points are not valid text")

        value = (codepoint * KEY + OFFSET) & MASK
        block = []
        for shift in (20, 15, 10, 5, 0):
            block.append(BASE32_ALPHABET[(value >> shift) & 31])
        encoded.append("".join(block))
    return "".join(encoded)


def decode(code_str: str) -> str:
    """Decode five-symbol BM32 blocks into Unicode scalars."""
    if not isinstance(code_str, str):
        raise TypeError("code_str must be str")
    if len(code_str) % CODE_WIDTH != 0:
        raise ValueError("encoded length must be a multiple of five")

    decoded = []
    for offset in range(0, len(code_str), CODE_WIDTH):
        value = 0
        for position, char in enumerate(code_str[offset:offset + CODE_WIDTH]):
            digit = BASE32_ALPHABET.find(char)
            if digit < 0:
                raise ValueError(
                    "invalid Base32 symbol at position %d" % (offset + position)
                )
            value = (value << 5) | digit

        codepoint = ((value - OFFSET) * INVERSE_KEY) & MASK
        if (
            codepoint == 0
            or codepoint > 0x10FFFF
            or 0xD800 <= codepoint <= 0xDFFF
        ):
            raise ValueError("decoded value is not a Unicode scalar")
        decoded.append(chr(codepoint))
    return "".join(decoded)


def main() -> None:
    while True:
        print("\n===== BM32 text encoding =====")
        print("1 Encode text")
        print("2 Decode BM32")
        print("0 Exit")
        operation = input("Select: ")

        if operation == "1":
            print("Encoded:", encode(input("Text: ")))
        elif operation == "2":
            try:
                print("Decoded:", decode(input("BM32: ")))
            except ValueError as error:
                print("Error:", error)
        elif operation == "0":
            break


if __name__ == "__main__":
    main()
