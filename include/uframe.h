/*
 * uframe - allocation-free packet framing for UART-style byte streams.
 *
 * A frame on the wire is:
 *
 *     COBS( payload || CRC16(payload) ) || 0x00
 *
 * COBS removes every 0x00 byte from the data, so 0x00 can only mean
 * "end of frame". A receiver that joins mid-stream, or loses bytes,
 * resynchronizes at the next 0x00. The CRC (CRC-16/CCITT-FALSE, sent
 * big-endian) catches corrupted bytes.
 *
 * The library uses no heap, no global state and no libc functions,
 * so it builds for bare-metal targets (only <stdint.h>, <stddef.h>
 * and <stdbool.h> are needed).
 */
#ifndef UFRAME_H
#define UFRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Largest payload in bytes. Override with -DUFRAME_MAX_PAYLOAD=... */
#ifndef UFRAME_MAX_PAYLOAD
#define UFRAME_MAX_PAYLOAD 256u
#endif

/* COBS adds at most one byte per 254 input bytes, plus one. */
#define UFRAME_COBS_MAX(n) ((n) + (n) / 254u + 1u)

/* Largest encoded frame without the 0x00 delimiter (payload + 2 CRC bytes). */
#define UFRAME_ENCODED_MAX UFRAME_COBS_MAX(UFRAME_MAX_PAYLOAD + 2u)

/* Largest frame on the wire, including the 0x00 delimiter. */
#define UFRAME_FRAME_MAX (UFRAME_ENCODED_MAX + 1u)

typedef enum {
    UFRAME_OK = 0,       /* success; for uframe_rx_push: a valid frame arrived */
    UFRAME_PENDING,      /* uframe_rx_push: frame not finished yet */
    UFRAME_ERR_NOSPACE,  /* output buffer too small */
    UFRAME_ERR_COBS,     /* malformed COBS data */
    UFRAME_ERR_SHORT,    /* decoded frame shorter than its 2-byte CRC */
    UFRAME_ERR_CRC,      /* checksum mismatch: frame was corrupted */
    UFRAME_ERR_TOO_LONG  /* frame longer than UFRAME_MAX_PAYLOAD allows */
} uframe_status;

/* CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF. "123456789" -> 0x29B1. */
uint16_t uframe_crc16(const uint8_t *data, size_t len);

/* COBS-encode len bytes of src into dst (no delimiter is added).
 * dst needs UFRAME_COBS_MAX(len) bytes. */
uframe_status uframe_cobs_encode(const uint8_t *src, size_t len,
                                 uint8_t *dst, size_t cap, size_t *out_len);

/* Decode COBS data (without the delimiter). dst may be the same buffer
 * as src: the output never runs ahead of the input. */
uframe_status uframe_cobs_decode(const uint8_t *src, size_t len,
                                 uint8_t *dst, size_t cap, size_t *out_len);

/* Build a complete frame (COBS + CRC + 0x00) that is ready to send.
 * frame needs UFRAME_FRAME_MAX bytes for the largest payload. */
uframe_status uframe_encode(const uint8_t *payload, size_t len,
                            uint8_t *frame, size_t cap, size_t *frame_len);

/* Streaming receiver: feed it one byte at a time. */
typedef struct {
    uint8_t buf[UFRAME_ENCODED_MAX];  /* bytes of the frame being received */
    size_t len;
    bool overflow;                    /* too long: dropping until next 0x00 */
} uframe_rx;

void uframe_rx_init(uframe_rx *rx);

/*
 * Feed one received byte. Returns
 *   UFRAME_PENDING  for every byte that does not end a frame,
 *   UFRAME_OK       when a valid frame ends: *payload points to the data
 *                   inside rx and *len is its size,
 *   UFRAME_ERR_*    when a frame ends but is invalid; it is dropped and
 *                   the receiver is ready for the next frame.
 * The payload pointer stays valid until the next call with this rx, so
 * copy the data out (or handle it) before feeding more bytes.
 * Not reentrant: call it from one place, e.g. the main loop, and let the
 * UART interrupt only store bytes in a ring buffer.
 */
uframe_status uframe_rx_push(uframe_rx *rx, uint8_t byte,
                             const uint8_t **payload, size_t *len);

/* Short English description of a status code, for logs. */
const char *uframe_strerror(uframe_status status);

#ifdef __cplusplus
}
#endif

#endif /* UFRAME_H */
