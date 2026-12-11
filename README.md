# uframe

Allocation-free packet framing for UART and other byte streams, in C99:
COBS + CRC-16 frames, a byte-at-a-time receiver for firmware main loops,
and a matching Python codec for the PC side.

![loopback demo](cover.png)

```
$ make && ./loopback
--- sender
TX  "PING"                          8 bytes on the wire
TX  sensor id=0  21.50 C  45.0 %   10 bytes on the wire
    payload: 02 00 08 66 01 C2
    wire:    02 02 07 08 66 01 C2 E3 67 00
TX  "SET LED 1"                    13 bytes on the wire
TX  300 bytes of binary data       not sent: frame too long
TX  "PING"                          8 bytes on the wire

--- channel: receiver joins mid-frame, 1 bit flipped in frame 2

--- receiver
RX  error  malformed COBS data, frame dropped
RX  ok     "PING"
RX  error  CRC mismatch, frame dropped
RX  ok     "SET LED 1"
RX  ok     "PING"
```

## Why

A UART delivers a stream of bytes, not messages. To send messages you have
to mark where each one ends and notice when bytes get lost or corrupted.
uframe does that with two standard techniques:

- **COBS** (Consistent Overhead Byte Stuffing) removes every `0x00` from the
  data, so `0x00` can only mean "end of frame". The overhead is at most one
  byte per 254. A receiver that starts listening mid-stream, or loses bytes,
  recovers at the next `0x00`.
- **CRC-16/CCITT-FALSE** over the payload catches corrupted bytes.

Wire format: `COBS(payload + CRC16 big-endian) + 0x00`

## Features

- no `malloc`, no global state, no libc calls: builds freestanding for bare-metal targets
- about 1.1 KB of code on a Cortex-M33 (`make size-m33`, clang `-Os`); the
  receiver is one struct of 268 bytes there (with the default 256-byte payload limit)
- streaming receiver: feed it one byte at a time; the payload is decoded in
  place and handed back as a pointer, no copy
- canonical COBS output, checked against the examples in the COBS article on Wikipedia
- every failure is a status code: malformed COBS, CRC mismatch, too short, too long, no space
- `tools/uframe.py`: the same codec in Python for test scripts and PC tools,
  checked against frames produced by the C code

## Usage

Sending:

```c
uint8_t frame[UFRAME_FRAME_MAX];
size_t n;

if (uframe_encode(msg, msg_len, frame, sizeof frame, &n) == UFRAME_OK)
    uart_write(frame, n);
```

Receiving:

```c
static uframe_rx rx;                 /* uframe_rx_init(&rx) once at startup */

void on_byte(uint8_t b)
{
    const uint8_t *msg;
    size_t len;
    uframe_status st = uframe_rx_push(&rx, b, &msg, &len);

    if (st == UFRAME_OK)
        handle_message(msg, len);    /* msg is valid until the next push */
    else if (st != UFRAME_PENDING)
        bad_frames++;                /* corrupted frame, already dropped */
}
```

### In firmware

Keep the UART interrupt short: let it only put received bytes into a ring
buffer, and call `on_byte()` from the main loop. The receiver is not
reentrant, and the payload pointer is valid until the next call.

```c
void UART_RX_IRQHandler(void)        /* your UART receive interrupt */
{
    ring_put(&rx_ring, UART_DATA_REGISTER);
}

int main(void)
{
    /* clocks, pins, UART ... */
    uframe_rx_init(&rx);
    for (;;) {
        uint8_t b;
        while (ring_get(&rx_ring, &b))
            on_byte(b);
        /* other work */
    }
}
```

The library is tested on a PC; the sketch above only shows where the calls
go in firmware and is not tied to a vendor SDK.

### On the PC

```python
import serial, uframe               # tools/uframe.py, pyserial

port = serial.Serial("/dev/ttyACM0", 115200, timeout=0.1)
rx = uframe.Decoder()
port.write(uframe.encode_frame(b"PING"))
for payload in rx.feed(port.read(64)):
    print(payload)
```

## Build and test

Requires a C99 compiler, `make` and Python 3 (Linux, macOS or WSL).

```sh
make            # unit tests and the loopback demo
make test       # 315 C checks + the Python codec self-test
make asan       # C tests under AddressSanitizer + UBSan
make valgrind   # leak and memory error check
make fuzz       # libFuzzer, 30 s by default: make fuzz FUZZ_TIME=600
make size-m33   # code size for an ARM Cortex-M33 (needs clang and llvm-size)
```

Compiles without warnings with `-std=c99 -Wall -Wextra -pedantic -Wshadow
-Wconversion` (gcc 13 and clang 18; also clean with clang `-Wsign-conversion`).
A 60-second fuzzing run went through about 1.5 million inputs without a crash.

The tests cover: the CRC check value, the COBS examples from Wikipedia (including
the 254-byte block edge cases), decoding errors, exact buffer limits, payload
sizes 0 to 256, resynchronization after noise, a corrupted byte, a receiver that
joins mid-frame, and 20,000 random frames sent as one continuous stream.

## How it works

- **Encoder**: works byte by byte, writing a code byte at the start of each
  block once the block is closed. The two CRC bytes go through the same encoder,
  so no temporary buffer is needed. A block that ends after 254 data bytes gets
  code `0xFF`; the next block is opened only if more data follows, which keeps
  the output canonical.
- **Decoder**: checks every code byte (no `0x00` inside the data, no block past
  the end) and can decode in place, because the output never runs ahead of the input.
- **Receiver**: collects bytes until `0x00`, then decodes and checks the CRC.
  An empty frame (two delimiters in a row) is ignored, so a sender can start
  with `0x00` to flush a receiver that joined mid-frame. A frame longer than
  the buffer is dropped as one error instead of overwriting memory.

## Limitations

- The CRC protects against noise, not against tampering: there is no authentication.
- The payload limit is fixed at compile time: `-DUFRAME_MAX_PAYLOAD=...` (default 256).
- The CRC is computed bit by bit to keep the code small. For links of several
  Mbit/s a 512-byte lookup table would be faster.
