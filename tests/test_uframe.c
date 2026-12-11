/* Unit tests for uframe. Build and run with `make test`. */
#include <stdio.h>
#include <string.h>

#include "uframe.h"

static int checks;
static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        checks++;                                                          \
        if (!(cond)) {                                                     \
            failures++;                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,         \
                    __LINE__, #cond);                                      \
        }                                                                  \
    } while (0)

/* ------------------------------------------------------------- helpers */

/* Feed a whole buffer to a receiver. Returns the status of the last byte
 * and counts how many earlier bytes did not return UFRAME_PENDING. */
static uframe_status feed(uframe_rx *rx, const uint8_t *bytes, size_t n,
                          const uint8_t **payload, size_t *len, int *early)
{
    uframe_status st = UFRAME_PENDING;
    *early = 0;
    for (size_t i = 0; i < n; i++) {
        st = uframe_rx_push(rx, bytes[i], payload, len);
        if (i + 1 < n && st != UFRAME_PENDING)
            (*early)++;
    }
    return st;
}

static uint32_t rng_state = 2463534242u;

static uint32_t xorshift32(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return rng_state = x;
}

/* --------------------------------------------------------------- tests */

static void test_crc(void)
{
    const uint8_t check[] = "123456789";
    CHECK(uframe_crc16(check, 9) == 0x29B1);  /* CRC-16/CCITT-FALSE check value */
    CHECK(uframe_crc16(check, 0) == 0xFFFF);

    /* Appending the CRC big-endian gives a CRC of zero over the whole. */
    uint8_t msg[11];
    memcpy(msg, check, 9);
    uint16_t crc = uframe_crc16(msg, 9);
    msg[9] = (uint8_t)(crc >> 8);
    msg[10] = (uint8_t)crc;
    CHECK(uframe_crc16(msg, 11) == 0);
}

static void check_vector(const uint8_t *raw, size_t raw_len,
                         const uint8_t *enc, size_t enc_len)
{
    uint8_t buf[600];
    size_t n = 0;

    CHECK(uframe_cobs_encode(raw, raw_len, buf, sizeof buf, &n) == UFRAME_OK);
    CHECK(n == enc_len && memcmp(buf, enc, enc_len) == 0);

    /* exactly enough room is fine, one byte less is not */
    CHECK(uframe_cobs_encode(raw, raw_len, buf, enc_len, &n) == UFRAME_OK);
    CHECK(uframe_cobs_encode(raw, raw_len, buf, enc_len - 1, &n) == UFRAME_ERR_NOSPACE);

    CHECK(uframe_cobs_decode(enc, enc_len, buf, sizeof buf, &n) == UFRAME_OK);
    CHECK(n == raw_len && memcmp(buf, raw, raw_len) == 0);

    /* in-place decoding */
    memcpy(buf, enc, enc_len);
    CHECK(uframe_cobs_decode(buf, enc_len, buf, sizeof buf, &n) == UFRAME_OK);
    CHECK(n == raw_len && memcmp(buf, raw, raw_len) == 0);

    if (raw_len > 0)
        CHECK(uframe_cobs_decode(enc, enc_len, buf, raw_len - 1, &n) == UFRAME_ERR_NOSPACE);
}

/* The examples from the Wikipedia article on COBS. */
static void test_cobs_vectors(void)
{
    static const struct {
        uint8_t raw[4]; size_t raw_len;
        uint8_t enc[5]; size_t enc_len;
    } small[] = {
        {{0}, 0, {0x01}, 1},
        {{0x00}, 1, {0x01, 0x01}, 2},
        {{0x00, 0x00}, 2, {0x01, 0x01, 0x01}, 3},
        {{0x00, 0x11, 0x00}, 3, {0x01, 0x02, 0x11, 0x01}, 4},
        {{0x11, 0x22, 0x00, 0x33}, 4, {0x03, 0x11, 0x22, 0x02, 0x33}, 5},
        {{0x11, 0x22, 0x33, 0x44}, 4, {0x05, 0x11, 0x22, 0x33, 0x44}, 5},
        {{0x11, 0x00, 0x00, 0x00}, 4, {0x02, 0x11, 0x01, 0x01, 0x01}, 5},
    };
    for (size_t i = 0; i < sizeof small / sizeof small[0]; i++)
        check_vector(small[i].raw, small[i].raw_len, small[i].enc, small[i].enc_len);

    uint8_t raw[255], enc[258];

    /* 01 02 .. FE (254 bytes) -> FF 01 02 .. FE: a full block, no 0x01 after it */
    for (int i = 0; i < 254; i++) raw[i] = (uint8_t)(i + 1);
    enc[0] = 0xFF;
    memcpy(enc + 1, raw, 254);
    check_vector(raw, 254, enc, 255);

    /* 00 01 .. FE (255 bytes) -> 01 FF 01 .. FE */
    raw[0] = 0x00;
    for (int i = 1; i < 255; i++) raw[i] = (uint8_t)i;
    enc[0] = 0x01;
    enc[1] = 0xFF;
    memcpy(enc + 2, raw + 1, 254);
    check_vector(raw, 255, enc, 256);

    /* 01 02 .. FF (255 bytes) -> FF 01 .. FE 02 FF */
    for (int i = 0; i < 255; i++) raw[i] = (uint8_t)(i + 1);
    enc[0] = 0xFF;
    memcpy(enc + 1, raw, 254);
    enc[255] = 0x02;
    enc[256] = 0xFF;
    check_vector(raw, 255, enc, 257);

    /* 02 03 .. FF 00 (255 bytes) -> FF 02 .. FF 01 01 */
    for (int i = 0; i < 254; i++) raw[i] = (uint8_t)(i + 2);
    raw[254] = 0x00;
    enc[0] = 0xFF;
    memcpy(enc + 1, raw, 254);
    enc[255] = 0x01;
    enc[256] = 0x01;
    check_vector(raw, 255, enc, 257);

    /* 03 04 .. FF 00 01 (255 bytes) -> FE 03 .. FF 02 01 */
    for (int i = 0; i < 253; i++) raw[i] = (uint8_t)(i + 3);
    raw[253] = 0x00;
    raw[254] = 0x01;
    enc[0] = 0xFE;
    memcpy(enc + 1, raw, 253);
    enc[254] = 0x02;
    enc[255] = 0x01;
    check_vector(raw, 255, enc, 256);
}

static void test_cobs_decode_errors(void)
{
    uint8_t out[16];
    size_t n;
    const uint8_t zero[] = {0x00};
    const uint8_t past_end[] = {0x05, 0x11, 0x22};     /* says 4 bytes, has 2 */
    const uint8_t inner_zero[] = {0x03, 0x11, 0x00};
    const uint8_t ok[] = {0x05, 0x11, 0x22, 0x33, 0x44};

    CHECK(uframe_cobs_decode(ok, 0, out, sizeof out, &n) == UFRAME_ERR_COBS);
    CHECK(uframe_cobs_decode(zero, 1, out, sizeof out, &n) == UFRAME_ERR_COBS);
    CHECK(uframe_cobs_decode(past_end, 3, out, sizeof out, &n) == UFRAME_ERR_COBS);
    CHECK(uframe_cobs_decode(inner_zero, 3, out, sizeof out, &n) == UFRAME_ERR_COBS);
    CHECK(uframe_cobs_decode(ok, 5, out, 3, &n) == UFRAME_ERR_NOSPACE);
    CHECK(uframe_cobs_encode(ok, 5, out, 0, &n) == UFRAME_ERR_NOSPACE);
}

static void test_frame_roundtrip(void)
{
    static const size_t sizes[] = {0, 1, 2, 3, 100, 252, 253, 254, 255, UFRAME_MAX_PAYLOAD};
    uint8_t payload[UFRAME_MAX_PAYLOAD];
    uint8_t frame[UFRAME_FRAME_MAX];

    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        size_t len = sizes[s];
        for (size_t i = 0; i < len; i++)
            payload[i] = (i % 5 == 0) ? 0x00 : (uint8_t)(i * 7u + 1u);

        size_t flen = 0;
        CHECK(uframe_encode(payload, len, frame, sizeof frame, &flen) == UFRAME_OK);
        CHECK(flen <= UFRAME_FRAME_MAX);
        CHECK(memchr(frame, 0x00, flen - 1) == NULL);  /* only the delimiter is 0x00 */
        CHECK(frame[flen - 1] == 0x00);

        uframe_rx rx;
        uframe_rx_init(&rx);
        const uint8_t *got = NULL;
        size_t got_len = 0;
        int early = 0;
        CHECK(feed(&rx, frame, flen, &got, &got_len, &early) == UFRAME_OK);
        CHECK(early == 0);
        CHECK(got_len == len && (len == 0 || memcmp(got, payload, len) == 0));
    }
}

static void test_encode_limits(void)
{
    uint8_t payload[UFRAME_MAX_PAYLOAD + 1] = {0};
    uint8_t frame[UFRAME_FRAME_MAX];
    size_t n;

    CHECK(uframe_encode(payload, UFRAME_MAX_PAYLOAD + 1, frame, sizeof frame, &n) == UFRAME_ERR_TOO_LONG);
    CHECK(uframe_encode(payload, 10, frame, 5, &n) == UFRAME_ERR_NOSPACE);

    /* "hello" needs 1 + 5 + 2 CRC bytes + delimiter = 9 bytes */
    const uint8_t hello[] = "hello";
    CHECK(uframe_encode(hello, 5, frame, 9, &n) == UFRAME_OK && n == 9);
    CHECK(uframe_encode(hello, 5, frame, 8, &n) == UFRAME_ERR_NOSPACE);
}

static void test_rx_resync(void)
{
    uframe_rx rx;
    uint8_t a[UFRAME_FRAME_MAX], b[UFRAME_FRAME_MAX];
    size_t alen, blen;
    const uint8_t *got;
    size_t got_len;
    int early;
    const uint8_t msg_a[] = "PING", msg_b[] = "SET LED 1";

    CHECK(uframe_encode(msg_a, 4, a, sizeof a, &alen) == UFRAME_OK);
    CHECK(uframe_encode(msg_b, 9, b, sizeof b, &blen) == UFRAME_OK);

    /* leading delimiters are empty frames and are ignored */
    uframe_rx_init(&rx);
    CHECK(uframe_rx_push(&rx, 0x00, &got, &got_len) == UFRAME_PENDING);
    CHECK(uframe_rx_push(&rx, 0x00, &got, &got_len) == UFRAME_PENDING);
    CHECK(feed(&rx, a, alen, &got, &got_len, &early) == UFRAME_OK);
    CHECK(got_len == 4 && memcmp(got, "PING", 4) == 0);

    /* a corrupted byte is caught, and the next frame still arrives */
    a[2] ^= 0x10;
    CHECK(feed(&rx, a, alen, &got, &got_len, &early) == UFRAME_ERR_CRC);
    CHECK(feed(&rx, b, blen, &got, &got_len, &early) == UFRAME_OK);
    CHECK(got_len == 9 && memcmp(got, "SET LED 1", 9) == 0);

    /* joining mid-frame: the tail of a frame fails, the next one is fine */
    CHECK(feed(&rx, b + 3, blen - 3, &got, &got_len, &early) != UFRAME_OK);
    CHECK(feed(&rx, b, blen, &got, &got_len, &early) == UFRAME_OK);

    /* noise longer than any frame is dropped as one error */
    int not_pending = 0;
    for (int i = 0; i < 1000; i++)
        if (uframe_rx_push(&rx, (uint8_t)(i % 255 + 1), &got, &got_len) != UFRAME_PENDING)
            not_pending++;
    CHECK(not_pending == 0);
    CHECK(uframe_rx_push(&rx, 0x00, &got, &got_len) == UFRAME_ERR_TOO_LONG);
    CHECK(feed(&rx, b, blen, &got, &got_len, &early) == UFRAME_OK);

    /* a frame with less than the 2 CRC bytes */
    const uint8_t tiny[] = {0x02, 0x42, 0x00};
    CHECK(feed(&rx, tiny, 3, &got, &got_len, &early) == UFRAME_ERR_SHORT);

    /* fits the buffer, but decodes to more than UFRAME_MAX_PAYLOAD + 2 */
    uframe_rx_init(&rx);
    for (size_t i = 0; i < sizeof rx.buf / 2; i++) {
        uframe_rx_push(&rx, 0x02, &got, &got_len);
        uframe_rx_push(&rx, 0x41, &got, &got_len);
    }
    CHECK(uframe_rx_push(&rx, 0x00, &got, &got_len) == UFRAME_ERR_TOO_LONG);
}

/* Many random frames in one continuous stream, as a UART would see them. */
static void test_random_stream(void)
{
    static uint8_t payloads[200][UFRAME_MAX_PAYLOAD];
    static size_t lens[200];
    uframe_rx rx;
    int received = 0;
    int wrong = 0;

    uframe_rx_init(&rx);
    for (int round = 0; round < 100; round++) {
        for (int f = 0; f < 200; f++) {
            lens[f] = xorshift32() % (UFRAME_MAX_PAYLOAD + 1u);
            for (size_t i = 0; i < lens[f]; i++) {
                uint32_t r = xorshift32();
                payloads[f][i] = (r % 4 == 0) ? 0x00 : (uint8_t)(r >> 8);
            }
        }
        int next = 0;
        for (int f = 0; f < 200; f++) {
            uint8_t frame[UFRAME_FRAME_MAX];
            size_t flen = 0;
            if (uframe_encode(payloads[f], lens[f], frame, sizeof frame, &flen) != UFRAME_OK)
                wrong++;
            for (size_t i = 0; i < flen; i++) {
                const uint8_t *got;
                size_t got_len;
                uframe_status st = uframe_rx_push(&rx, frame[i], &got, &got_len);
                if (st == UFRAME_OK) {
                    if (next >= 200 || got_len != lens[next] ||
                        (got_len > 0 && memcmp(got, payloads[next], got_len) != 0))
                        wrong++;
                    next++;
                    received++;
                } else if (st != UFRAME_PENDING) {
                    wrong++;
                }
            }
        }
        CHECK(next == 200);
    }
    CHECK(wrong == 0);
    CHECK(received == 20000);
}

static void test_strerror(void)
{
    for (int s = UFRAME_OK; s <= UFRAME_ERR_TOO_LONG; s++)
        CHECK(strcmp(uframe_strerror((uframe_status)s), "unknown status") != 0);
}

int main(void)
{
    test_crc();
    test_cobs_vectors();
    test_cobs_decode_errors();
    test_frame_roundtrip();
    test_encode_limits();
    test_rx_resync();
    test_random_stream();
    test_strerror();

    if (failures) {
        printf("FAILED: %d of %d checks\n", failures, checks);
        return 1;
    }
    printf("all %d checks passed\n", checks);
    return 0;
}
