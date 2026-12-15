/*
 * Characterization tests for cm15a_decode().
 *
 * tests/unit/decode_cases.inc holds golden output captured from the current
 * decoder: one row per input packet, with the CM19A flag, the packet bytes as
 * hex, the number of USB writes and the exact socket output. The rows cover
 * every packet length 0-9 for each opcode and sub-command. A row changes only
 * when decoder behavior changes on purpose.
 *
 * To regenerate rows after an intended change, feed "<cm19a> <hex>" lines on
 * standard input: test_decode --generate < inputs.txt
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decode.h"
#include "global.h"
#include "protocol_stubs.h"

struct decode_case {
    int cm19a;
    const char *hex;
    int usb_writes;
    const char *expect;
};

static const struct decode_case cases[] = {
#include "decode_cases.inc"
};

static size_t parse_hex(const char *hex, unsigned char *out, size_t max) {
    size_t n = 0;
    while (hex[0] && hex[1] && n < max) {
        char pair[3] = {hex[0], hex[1], 0};
        out[n++] = (unsigned char)strtoul(pair, NULL, 16);
        hex += 2;
    }
    return n;
}

static void run_one(int cm19a, const char *hex) {
    unsigned char buf[32];
    size_t len = parse_hex(hex, buf, sizeof(buf));

    stub_reset_protocol();
    Cm19a = cm19a;
    cm15a_decode(3, buf, (unsigned int)len);
}

static void print_escaped(const char *s) {
    putchar('"');
    for (; *s; s++) {
        if (*s == '\n')
            fputs("\\n", stdout);
        else if (*s == '"' || *s == '\\')
            printf("\\%c", *s);
        else if (isprint((unsigned char)*s))
            putchar(*s);
        else
            printf("\\x%02x\" \"", (unsigned char)*s);
    }
    putchar('"');
}

static int generate(void) {
    char line[128];
    int cm19a;
    char hex[64];

    while (fgets(line, sizeof(line), stdin)) {
        int n;
        hex[0] = '\0';
        n = sscanf(line, "%d %63s", &cm19a, hex);
        if (n < 1)
            continue;
        run_one(cm19a, hex);
        printf("    {%d, \"%s\", %d, ", cm19a, hex, stub_usb_write_calls);
        print_escaped(stub_out);
        puts("},");
    }
    return 0;
}

int main(int argc, char **argv) {
    const size_t count = sizeof(cases) / sizeof(cases[0]);
    size_t step;
    int failures = 0;

    if (argc > 1 && strcmp(argv[1], "--generate") == 0)
        return generate();

    /* Check the same expectations in both orders, including repeated packets. */
    for (step = 0; step < 2 * count; step++) {
        size_t i = step < count ? step : 2 * count - step - 1;
        const struct decode_case *c = &cases[i];
        run_one(c->cm19a, c->hex);
        if (strcmp(stub_out, c->expect) != 0 || stub_usb_write_calls != c->usb_writes) {
            fprintf(stderr,
                    "FAIL case %zu cm19a=%d hex=%s\n  expected usb=%d out=[%s]\n"
                    "  actual   usb=%d out=[%s]\n",
                    i, c->cm19a, c->hex, c->usb_writes, c->expect, stub_usb_write_calls, stub_out);
            failures++;
        }
    }
    if (failures) {
        fprintf(stderr, "FAIL: %d of %zu decode runs\n", failures, 2 * count);
        return 1;
    }
    printf("PASS: decode (%zu cases, forward and reverse)\n", count);
    return 0;
}
