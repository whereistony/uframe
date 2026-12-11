/*
 * loopback.c - send a few frames through a simulated noisy UART link.
 *
 * The "wire" starts with the tail of an older frame (the receiver was
 * switched on in the middle of it) and one bit of the second frame gets
 * flipped. The receiver drops both bad frames and keeps going.
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "uframe.h"

typedef struct {
    uint8_t data[300];
    size_t len;
} message;

/* A binary message with a zero byte in it: type 0x02, sensor id,
 * temperature in 0.01 C and humidity in 0.1 %, both big-endian. */
static message sensor_reading(uint8_t id, int temp_centi, unsigned hum_permille)
{
    message m = {{0x02, id,
                  (uint8_t)((temp_centi >> 8) & 0xFF), (uint8_t)(temp_centi & 0xFF),
                  (uint8_t)(hum_permille >> 8), (uint8_t)(hum_permille & 0xFF)}, 6};
    return m;
}

static message text(const char *s)
{
    message m;
    m.len = strlen(s);
    memcpy(m.data, s, m.len);
    return m;
}

static void describe(const uint8_t *p, size_t n, char *out, size_t cap)
{
    if (n == 6 && p[0] == 0x02) {
        int temp = (int)(int16_t)((p[2] << 8) | p[3]);
        unsigned hum = (unsigned)((p[4] << 8) | p[5]);
        const char *sign = temp < 0 ? "-" : "";
        if (temp < 0)
            temp = -temp;
        snprintf(out, cap, "sensor id=%u  %s%d.%02d C  %u.%u %%",
                 p[1], sign, temp / 100, temp % 100, hum / 10, hum % 10);
        return;
    }
    size_t printable = 0;
    while (printable < n && isprint(p[printable]))
        printable++;
    if (n > 0 && printable == n)
        snprintf(out, cap, "\"%.*s\"", (int)n, (const char *)p);
    else
        snprintf(out, cap, "%zu bytes of binary data", n);
}

static void print_hex(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        printf(i ? " %02X" : "%02X", p[i]);
}

int main(void)
{
    message msgs[5];
    msgs[0] = text("PING");
    msgs[1] = sensor_reading(0, 2150, 450);
    msgs[2] = text("SET LED 1");
    msgs[3].len = 300;                       /* too long for one frame */
    memset(msgs[3].data, 0xAB, sizeof msgs[3].data);
    msgs[4] = text("PING");

    uint8_t wire[4 * UFRAME_FRAME_MAX];
    size_t wire_len = 0;
    size_t frame_start[5] = {0};
    char desc[80];

    /* The receiver starts listening near the end of an older frame. */
    uint8_t old[UFRAME_FRAME_MAX];
    size_t old_len;
    uframe_encode((const uint8_t *)"STATUS OK", 9, old, sizeof old, &old_len);
    memcpy(wire, old + old_len - 5, 5);
    wire_len = 5;

    printf("--- sender\n");
    for (int i = 0; i < 5; i++) {
        size_t n = 0;
        describe(msgs[i].data, msgs[i].len, desc, sizeof desc);
        uframe_status st = uframe_encode(msgs[i].data, msgs[i].len,
                                         wire + wire_len, sizeof wire - wire_len, &n);
        if (st != UFRAME_OK) {
            printf("TX  %-30s not sent: %s\n", desc, uframe_strerror(st));
            continue;
        }
        printf("TX  %-30s %2zu bytes on the wire\n", desc, n);
        if (i == 1) {
            printf("    payload: ");
            print_hex(msgs[i].data, msgs[i].len);
            printf("\n    wire:    ");
            print_hex(wire + wire_len, n);
            printf("\n");
        }
        frame_start[i] = wire_len;
        wire_len += n;
    }

    /* Line noise: flip one bit in the sensor frame. */
    wire[frame_start[1] + 4] ^= 0x04;
    printf("\n--- channel: receiver joins mid-frame, 1 bit flipped in frame 2\n\n");

    printf("--- receiver\n");
    uframe_rx rx;
    uframe_rx_init(&rx);
    for (size_t i = 0; i < wire_len; i++) {
        const uint8_t *payload;
        size_t len;
        uframe_status st = uframe_rx_push(&rx, wire[i], &payload, &len);
        if (st == UFRAME_PENDING)
            continue;
        if (st == UFRAME_OK) {
            describe(payload, len, desc, sizeof desc);
            printf("RX  ok     %s\n", desc);
        } else {
            printf("RX  error  %s, frame dropped\n", uframe_strerror(st));
        }
    }
    return 0;
}
