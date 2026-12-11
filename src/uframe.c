/* uframe.c - see uframe.h for the frame format and the API. */
#include "uframe.h"

/* ---------------------------------------------------------------- CRC */

uint16_t uframe_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;

    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x8000u)
                crc = (uint16_t)(((unsigned)crc << 1) ^ 0x1021u);
            else
                crc = (uint16_t)((unsigned)crc << 1);
        }
    }
    return crc;
}

/* -------------------------------------------------------- COBS encode */

/*
 * Byte-at-a-time COBS encoder, so that uframe_encode() can encode the
 * payload and the CRC bytes without copying them into a temporary buffer.
 *
 * The output is split into blocks. Each block starts with a code byte:
 * code = 1 + number of non-zero data bytes that follow it. A block ends
 * at a zero in the input (the zero itself is not written, it is implied)
 * or after 254 data bytes (code 0xFF, no implied zero).
 */
typedef struct {
    uint8_t *dst;
    size_t cap;
    size_t pos;       /* next free byte in dst */
    size_t code_pos;  /* where the code byte of the open block goes */
    uint8_t code;     /* 1 + data bytes in the open block */
    bool full_block;  /* last block ended after 254 bytes; next not opened */
    bool nospace;
} cobs_encoder;

static bool enc_open_block(cobs_encoder *e)
{
    if (e->pos >= e->cap) {
        e->nospace = true;
        return false;
    }
    e->code_pos = e->pos++;  /* reserve a byte for the code, fill it later */
    e->code = 1;
    return true;
}

static void enc_init(cobs_encoder *e, uint8_t *dst, size_t cap)
{
    e->dst = dst;
    e->cap = cap;
    e->pos = 0;
    e->code_pos = 0;
    e->code = 1;
    e->full_block = false;
    e->nospace = false;
    enc_open_block(e);
}

static void enc_byte(cobs_encoder *e, uint8_t b)
{
    if (e->nospace)
        return;

    /* A full block was closed: open the next one only now that we know
     * more data follows. This keeps the encoding canonical, e.g. 254
     * non-zero bytes encode to 0xFF + data, with no extra 0x01 at the end. */
    if (e->full_block) {
        e->full_block = false;
        if (!enc_open_block(e))
            return;
    }

    if (b == 0x00) {
        e->dst[e->code_pos] = e->code;  /* close the block, zero is implied */
        enc_open_block(e);
        return;
    }

    if (e->pos >= e->cap) {
        e->nospace = true;
        return;
    }
    e->dst[e->pos++] = b;
    e->code++;
    if (e->code == 0xFF) {  /* 254 data bytes: block is full */
        e->dst[e->code_pos] = e->code;
        e->full_block = true;
    }
}

/* Returns the encoded length, or 0 if the output did not fit. */
static size_t enc_finish(cobs_encoder *e)
{
    if (e->nospace)
        return 0;
    if (!e->full_block)
        e->dst[e->code_pos] = e->code;
    return e->pos;
}

uframe_status uframe_cobs_encode(const uint8_t *src, size_t len,
                                 uint8_t *dst, size_t cap, size_t *out_len)
{
    cobs_encoder e;

    enc_init(&e, dst, cap);
    for (size_t i = 0; i < len; i++)
        enc_byte(&e, src[i]);

    size_t n = enc_finish(&e);
    if (e.nospace)
        return UFRAME_ERR_NOSPACE;
    *out_len = n;
    return UFRAME_OK;
}

/* -------------------------------------------------------- COBS decode */

uframe_status uframe_cobs_decode(const uint8_t *src, size_t len,
                                 uint8_t *dst, size_t cap, size_t *out_len)
{
    size_t in = 0;
    size_t out = 0;

    if (len == 0)
        return UFRAME_ERR_COBS;  /* even an empty message encodes to 0x01 */

    while (in < len) {
        uint8_t code = src[in++];
        if (code == 0x00)
            return UFRAME_ERR_COBS;

        size_t n = (size_t)code - 1u;  /* data bytes in this block */
        if (n > len - in)
            return UFRAME_ERR_COBS;     /* block runs past the end */
        if (n > cap - out)
            return UFRAME_ERR_NOSPACE;

        for (size_t i = 0; i < n; i++) {
            uint8_t b = src[in++];
            if (b == 0x00)
                return UFRAME_ERR_COBS; /* zero inside COBS data */
            dst[out++] = b;
        }

        /* Every block except a full one (0xFF) and the last one
         * stands for a zero that followed it in the original data. */
        if (code != 0xFF && in < len) {
            if (out >= cap)
                return UFRAME_ERR_NOSPACE;
            dst[out++] = 0x00;
        }
    }

    *out_len = out;
    return UFRAME_OK;
}

/* -------------------------------------------------------------- frames */

uframe_status uframe_encode(const uint8_t *payload, size_t len,
                            uint8_t *frame, size_t cap, size_t *frame_len)
{
    if (len > UFRAME_MAX_PAYLOAD)
        return UFRAME_ERR_TOO_LONG;

    uint16_t crc = uframe_crc16(payload, len);
    cobs_encoder e;

    enc_init(&e, frame, cap);
    for (size_t i = 0; i < len; i++)
        enc_byte(&e, payload[i]);
    enc_byte(&e, (uint8_t)(crc >> 8));      /* CRC is sent big-endian */
    enc_byte(&e, (uint8_t)(crc & 0xFFu));

    size_t n = enc_finish(&e);
    if (e.nospace || n >= cap)               /* no room for the 0x00 */
        return UFRAME_ERR_NOSPACE;

    frame[n] = 0x00;
    *frame_len = n + 1u;
    return UFRAME_OK;
}

void uframe_rx_init(uframe_rx *rx)
{
    rx->len = 0;
    rx->overflow = false;
}

uframe_status uframe_rx_push(uframe_rx *rx, uint8_t byte,
                             const uint8_t **payload, size_t *len)
{
    if (byte != 0x00) {
        if (rx->overflow)
            return UFRAME_PENDING;
        if (rx->len == sizeof rx->buf) {
            rx->overflow = true;  /* drop the rest of this frame */
            return UFRAME_PENDING;
        }
        rx->buf[rx->len++] = byte;
        return UFRAME_PENDING;
    }

    /* 0x00 ends the frame. Reset first, so every path below leaves the
     * receiver ready for the next frame. */
    size_t n = rx->len;
    bool overflow = rx->overflow;
    rx->len = 0;
    rx->overflow = false;

    if (overflow)
        return UFRAME_ERR_TOO_LONG;
    if (n == 0)
        return UFRAME_PENDING;  /* empty frame, e.g. a leading 0x00: ignore */

    /* Decode in place: COBS output never runs ahead of its input. */
    size_t decoded = 0;
    uframe_status st = uframe_cobs_decode(rx->buf, n, rx->buf, sizeof rx->buf,
                                          &decoded);
    if (st != UFRAME_OK)
        return st;
    if (decoded < 2u)
        return UFRAME_ERR_SHORT;
    if (decoded - 2u > UFRAME_MAX_PAYLOAD)
        return UFRAME_ERR_TOO_LONG;

    size_t data_len = decoded - 2u;
    uint16_t sent = (uint16_t)((rx->buf[data_len] << 8) | rx->buf[data_len + 1u]);
    if (uframe_crc16(rx->buf, data_len) != sent)
        return UFRAME_ERR_CRC;

    *payload = rx->buf;
    *len = data_len;
    return UFRAME_OK;
}

const char *uframe_strerror(uframe_status status)
{
    switch (status) {
    case UFRAME_OK:           return "ok";
    case UFRAME_PENDING:      return "frame not complete";
    case UFRAME_ERR_NOSPACE:  return "output buffer too small";
    case UFRAME_ERR_COBS:     return "malformed COBS data";
    case UFRAME_ERR_SHORT:    return "frame shorter than its CRC";
    case UFRAME_ERR_CRC:      return "CRC mismatch";
    case UFRAME_ERR_TOO_LONG: return "frame too long";
    }
    return "unknown status";
}
