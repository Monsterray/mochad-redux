/*
 * Fuzz target for the CM15A/CM19A packet decoder and the command-line framing
 * in cm15a_encode_with_state().
 *
 * Input layout: byte 0 selects the mode, the rest is the payload.
 *   mode & 3 == 0  decode the payload as a CM15A packet
 *   mode & 3 == 1  decode the payload as a CM19A packet
 *   mode & 3 == 2  feed the payload to the command framing in one call
 *   mode & 3 == 3  feed the payload in chunks; payload byte 0 minus one is the chunk size
 *
 * Two builds use the same entry point:
 *   libFuzzer:  clang -fsanitize=fuzzer,address,undefined ...
 *   replay:     cc -DMOCHAD_FUZZ_STANDALONE ... (reads each file named on the command line)
 * scripts/validate/fuzz-smoke.sh builds both.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "decode.h"
#include "encode.h"
#include "global.h"
#include "protocol_stubs.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    unsigned char *buf;
    unsigned char mode;
    size_t len;

    if (size == 0)
        return 0;
    mode = data[0] & 3;
    len = size - 1;
    /* Exact-size heap copy so sanitizers see any read past the packet. */
    buf = malloc(len ? len : 1);
    if (buf == NULL)
        return 0;
    if (len)
        memcpy(buf, data + 1, len);

    stub_reset_protocol();
    if (mode < 2) {
        Cm19a = (int)mode;
        raw_data = (data[0] & 4) ? 1 : 0;
        cm15a_decode(3, buf, (unsigned int)len);
    } else {
        cm15a_encode_state_t state;
        cm15a_encode_state_init(&state);
        if (mode == 2 || len < 2) {
            cm15a_encode_with_state(3, &state, buf, len);
        } else {
            size_t chunk = (size_t)buf[0] + 1;
            size_t off = 1;
            while (off < len) {
                size_t n = len - off < chunk ? len - off : chunk;
                cm15a_encode_with_state(3, &state, buf + off, n);
                off += n;
            }
        }
    }
    free(buf);
    return 0;
}

#ifdef MOCHAD_FUZZ_STANDALONE
#include <stdio.h>

int main(int argc, char **argv) {
    int i;
    int status = 0;

    for (i = 1; i < argc; i++) {
        FILE *fp = fopen(argv[i], "rb");
        unsigned char *data;
        long size;

        if (fp == NULL) {
            fprintf(stderr, "cannot open %s\n", argv[i]);
            status = 1;
            continue;
        }
        fseek(fp, 0, SEEK_END);
        size = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        data = malloc(size > 0 ? (size_t)size : 1);
        if (data == NULL || (size > 0 && fread(data, 1, (size_t)size, fp) != (size_t)size)) {
            fprintf(stderr, "cannot read %s\n", argv[i]);
            status = 1;
        } else {
            (void)LLVMFuzzerTestOneInput(data, (size_t)(size > 0 ? size : 0));
        }
        free(data);
        fclose(fp);
    }
    printf("replayed %d input(s)\n", argc - 1);
    return status;
}
#endif
