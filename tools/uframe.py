#!/usr/bin/env python3
"""Host-side uframe codec in pure Python: the same wire format as the C library.

    frame = COBS(payload + CRC16_BE(payload)) + b"\\x00"

Use it in test scripts on the PC side of a serial link, e.g. with pyserial:

    import serial, uframe
    port = serial.Serial("/dev/ttyACM0", 115200, timeout=0.1)
    rx = uframe.Decoder()
    port.write(uframe.encode_frame(b"PING"))
    while True:
        for payload in rx.feed(port.read(64)):
            print(payload)

Run `python3 tools/uframe.py --selftest` to check it against the C library's
test vectors.
"""
import random
import sys

MAX_PAYLOAD = 256


def crc16(data: bytes) -> int:
    """CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF)."""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def cobs_encode(data: bytes) -> bytes:
    out = bytearray([0])  # placeholder for the first code byte
    code_pos, code = 0, 1
    for i, byte in enumerate(data):
        if byte == 0:
            out[code_pos] = code
            code_pos, code = len(out), 1
            out.append(0)
            continue
        out.append(byte)
        code += 1
        if code == 0xFF:  # full block: 254 data bytes
            out[code_pos] = code
            if i + 1 == len(data):
                return bytes(out)
            code_pos, code = len(out), 1
            out.append(0)
    out[code_pos] = code
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    if not data:
        raise ValueError("malformed COBS data: empty")
    out = bytearray()
    i = 0
    while i < len(data):
        code = data[i]
        i += 1
        if code == 0:
            raise ValueError("malformed COBS data: zero byte")
        block = data[i:i + code - 1]
        if len(block) != code - 1:
            raise ValueError("malformed COBS data: block runs past the end")
        if 0 in block:
            raise ValueError("malformed COBS data: zero byte")
        out += block
        i += code - 1
        if code != 0xFF and i < len(data):
            out.append(0)
    return bytes(out)


def encode_frame(payload: bytes) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("frame too long")
    return cobs_encode(payload + crc16(payload).to_bytes(2, "big")) + b"\x00"


def decode_frame(encoded: bytes) -> bytes:
    """Decode one frame given without its 0x00 delimiter."""
    raw = cobs_decode(encoded)
    if len(raw) < 2:
        raise ValueError("frame shorter than its CRC")
    payload, sent = raw[:-2], int.from_bytes(raw[-2:], "big")
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("frame too long")
    if crc16(payload) != sent:
        raise ValueError("CRC mismatch")
    return payload


class Decoder:
    """Streaming receiver: feed it bytes as they arrive, get whole payloads back.

    Bad frames are skipped and counted in `errors`.
    """

    def __init__(self):
        self.buf = bytearray()
        self.overflow = False
        self.errors = 0
        n = MAX_PAYLOAD + 2
        self.max_encoded = n + n // 254 + 1

    def feed(self, chunk: bytes) -> list:
        payloads = []
        for byte in chunk:
            if byte != 0:
                if len(self.buf) == self.max_encoded:
                    self.overflow = True
                elif not self.overflow:
                    self.buf.append(byte)
                continue
            frame, overflow = bytes(self.buf), self.overflow
            self.buf, self.overflow = bytearray(), False
            if overflow:
                self.errors += 1
            elif frame:
                try:
                    payloads.append(decode_frame(frame))
                except ValueError:
                    self.errors += 1
        return payloads


# Frames produced by the C library (examples/loopback.c), so a change on
# either side that breaks compatibility fails the self-test.
GOLDEN = [
    (b"PING", "07 50 49 4E 47 64 27 00"),
    (bytes([0x02, 0x00, 0x08, 0x66, 0x01, 0xC2]), "02 02 07 08 66 01 C2 E3 67 00"),
]


def _selftest() -> int:
    checks = 0

    def check(cond, what):
        nonlocal checks
        checks += 1
        if not cond:
            raise AssertionError(what)

    check(crc16(b"123456789") == 0x29B1, "CRC check value")

    vectors = [
        (b"", b"\x01"),
        (b"\x00", b"\x01\x01"),
        (b"\x00\x00", b"\x01\x01\x01"),
        (b"\x00\x11\x00", b"\x01\x02\x11\x01"),
        (b"\x11\x22\x00\x33", b"\x03\x11\x22\x02\x33"),
        (b"\x11\x22\x33\x44", b"\x05\x11\x22\x33\x44"),
        (b"\x11\x00\x00\x00", b"\x02\x11\x01\x01\x01"),
        (bytes(range(1, 255)), b"\xff" + bytes(range(1, 255))),
        (b"\x00" + bytes(range(1, 255)), b"\x01\xff" + bytes(range(1, 255))),
        (bytes(range(1, 256)), b"\xff" + bytes(range(1, 255)) + b"\x02\xff"),
        (bytes(range(2, 256)) + b"\x00", b"\xff" + bytes(range(2, 256)) + b"\x01\x01"),
        (bytes(range(3, 256)) + b"\x00\x01", b"\xfe" + bytes(range(3, 256)) + b"\x02\x01"),
    ]
    for raw, enc in vectors:
        check(cobs_encode(raw) == enc, f"encode {raw[:8].hex()}")
        check(cobs_decode(enc) == raw, f"decode {enc[:8].hex()}")

    for payload, hex_frame in GOLDEN:
        check(encode_frame(payload).hex(" ").upper() == hex_frame, f"golden {payload!r}")

    rng = random.Random(1)
    stream, sent = bytearray(), []
    for _ in range(2000):
        payload = bytes(rng.choice([0, rng.randrange(256)]) for _ in range(rng.randrange(MAX_PAYLOAD + 1)))
        sent.append(payload)
        stream += encode_frame(payload)
    rx = Decoder()
    got = []
    for i in range(0, len(stream), 61):  # arbitrary chunk size, like serial reads
        got += rx.feed(stream[i:i + 61])
    check(got == sent and rx.errors == 0, "random stream")

    bad = bytearray(encode_frame(b"SET LED 1"))
    bad[3] ^= 0x10
    rx = Decoder()
    check(rx.feed(bytes(bad) + encode_frame(b"PING")) == [b"PING"] and rx.errors == 1, "resync")

    print(f"python: all {checks} checks passed")
    return 0


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "--selftest":
        sys.exit(_selftest())
    print(__doc__)
