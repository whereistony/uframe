/*
 * libFuzzer target. Build and run with `make fuzz` (needs clang).
 *
 * 1. Arbitrary bytes fed to the receiver must never crash, read or write
 *    out of bounds (ASan) or hit undefined behavior (UBSan).
 * 2. The same bytes used as a payload must survive encode -> receive
 *    unchanged.
 */
#include <stdlib.h>
#include <string.h>

#include "uframe.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uframe_rx rx;
    const uint8_t *payload;
    size_t len;

    uframe_rx_init(&rx);
    for (size_t i = 0; i < size; i++) {
        if (uframe_rx_push(&rx, data[i], &payload, &len) == UFRAME_OK &&
            len > UFRAME_MAX_PAYLOAD)
            abort();
    }

    size_t plen = size < UFRAME_MAX_PAYLOAD ? size : UFRAME_MAX_PAYLOAD;
    uint8_t frame[UFRAME_FRAME_MAX];
    size_t flen = 0;
    if (uframe_encode(data, plen, frame, sizeof frame, &flen) != UFRAME_OK)
        abort();

    uframe_rx_init(&rx);
    for (size_t i = 0; i < flen; i++) {
        uframe_status st = uframe_rx_push(&rx, frame[i], &payload, &len);
        if (i + 1 < flen) {
            if (st != UFRAME_PENDING)
                abort();
        } else if (st != UFRAME_OK || len != plen ||
                   (plen > 0 && memcmp(payload, data, plen) != 0)) {
            abort();
        }
    }
    return 0;
}
