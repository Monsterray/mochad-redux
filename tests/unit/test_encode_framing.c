/*
 * Tests for the command-line framing in cm15a_encode_with_state().
 * The real encode.c, decode.c and x10state.c run with stubbed output.
 */
#include <stdio.h>
#include <string.h>

#include "encode.h"
#include "global.h"
#include "protocol_stubs.h"

static int failures;

static void feed(cm15a_encode_state_t *state, const char *input) {
    unsigned char buf[512];
    size_t len = strlen(input);

    memcpy(buf, input, len);
    stub_reset();
    cm15a_encode_with_state(3, state, buf, len);
}

static void expect(const char *label, const char *want) {
    if (strcmp(stub_out, want) != 0) {
        fprintf(stderr, "FAIL %s\n  expected [%s]\n  actual   [%s]\n", label, want, stub_out);
        failures++;
    }
}

int main(void) {
    static const char on[] = "Tx PL HouseUnit: A1\nTx PL House: A Func: On\n";
    cm15a_encode_state_t state;
    char longline[200];

    cm15a_encode_state_init(&state);

    feed(&state, "pl a1 on\n");
    expect("whole line", on);

    feed(&state, "pl a1 o");
    expect("partial line waits", "");
    if (state.remlen != 7) {
        fprintf(stderr, "FAIL partial remlen %zu\n", state.remlen);
        failures++;
    }
    feed(&state, "n\r");
    expect("CR completes the partial line", on);

    feed(&state, "PL A1 ON\n");
    expect("upper case", on);

    feed(&state, "pl a1 on\r\n");
    expect("CRLF gives one command", on);

    feed(&state, "\n\r\n");
    expect("empty lines are ignored", "");

    /* Lines of 80 bytes or more are discarded up to the next terminator. */
    memset(longline, 'a', 150);
    strcpy(longline + 150, "\n");
    feed(&state, longline);
    expect("overlong line dropped", "");
    feed(&state, "pl a1 on\n");
    expect("command after overlong line", on);

    memset(longline, 'a', 100);
    longline[100] = '\0';
    feed(&state, longline);
    feed(&state, "bbb\npl a1 on\n");
    expect("overlong line split over calls", on);

    /* Bytes with the high bit set must not trip the case conversion. */
    feed(&state, "\xe9\xff pl\n");
    expect("high-bit bytes", "");
    feed(&state, "pl a1 on\n");
    expect("command after high-bit bytes", on);

    if (failures) {
        fprintf(stderr, "FAIL: %d encode framing check(s)\n", failures);
        return 1;
    }
    puts("PASS: encode framing");
    return 0;
}
