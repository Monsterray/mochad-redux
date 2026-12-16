#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#include "decode.h"
#include "encode.h"
#include "global.h"
#include "socket_io.h"
#include "transport_evidence.h"
#include "x10state.h"
#include "x10_write.h"

int Cm19a = 1;
int PollTimeOut = -1;
int raw_data = 0;
unsigned short RfToPl16 = 0xFFFF;
unsigned short RfToRf16 = 0;

static unsigned char last_usb_write[8];
static size_t last_usb_write_len = 0;
static int usb_write_calls = 0;
static int usb_write_result = 0;
static int or20_fd = -2;
static char socket_out[1024];

int _dbprintf(const char *fmt, ...) {
    (void)fmt;
    return 0;
}

int send_all(int fd, const void *buffer, size_t length) {
    (void)fd;
    (void)buffer;
    return (int)length;
}

int send_all_with_sender(int fd, const void *buffer, size_t length, mochad_send_func sender,
                         void *context) {
    (void)fd;
    (void)buffer;
    (void)sender;
    (void)context;
    return (int)length;
}

int statusprintf(int fd, const char *fmt, ...) {
    size_t used = strlen(socket_out);
    va_list args;

    (void)fd;
    va_start(args, fmt);
    vsnprintf(socket_out + used, sizeof(socket_out) - used, fmt, args);
    va_end(args);
    return 0;
}

int sockprintf(int fd, const char *fmt, ...) {
    size_t used = strlen(socket_out);
    va_list args;

    (void)fd;
    va_start(args, fmt);
    vsnprintf(socket_out + used, sizeof(socket_out) - used, fmt, args);
    va_end(args);
    return 0;
}

int or20client(int fd) { return fd == or20_fd; }

static int command_announcements;
static int health_calls;

void announce_client_command(int fd) {
    if (fd >= 0)
        command_announcements++;
}

int del_client(int fd) {
    (void)fd;
    return 0;
}

void hexdump(void *p, size_t len) {
    (void)p;
    (void)len;
}

int write_usb(unsigned char *buf, size_t len) {
    if (usb_write_result < 0)
        return usb_write_result;
    usb_write_calls++;
    last_usb_write_len = len;
    memcpy(last_usb_write, buf, len);
    return 0;
}

void cm15a_decode_plc(int fd, unsigned char *buf, size_t len) {
    (void)fd;
    (void)buf;
    (void)len;
}

void cm15a_decode_rf(int fd, unsigned char *buf, unsigned int len) {
    (void)fd;
    (void)buf;
    (void)len;
}

void cm15a_decode(int fd, unsigned char *buf, unsigned int len) {
    (void)fd;
    (void)buf;
    (void)len;
}

const char *findSecEventName(unsigned char secev) {
    (void)secev;
    return "";
}

const char *findSecRemoteKeyName(unsigned char secev) {
    (void)secev;
    return "";
}

int findCamRemoteCommand(const char *keyname) {
    (void)keyname;
    return -1;
}

void hua_sec_init(void) {}
void hua_sec_event(unsigned char *secaddr, unsigned int funcint, unsigned int secaddr8) {
    (void)secaddr;
    (void)funcint;
    (void)secaddr8;
}
void hua_add(int house, int unit) {
    (void)house;
    (void)unit;
}
void hua_func_all_on(int house) { (void)house; }
void hua_func_all_off(int house) { (void)house; }
void hua_func_on(int house) { (void)house; }
void hua_func_off(int house) { (void)house; }
void hua_show(int fd) { (void)fd; }
unsigned char hua_getstatus(int house, int unit) {
    (void)house;
    (void)unit;
    return 0;
}
unsigned char hua_getstatus_xdim(int house, int unit) {
    (void)house;
    (void)unit;
    return 0;
}
void hua_setstatus_xdim(int house, int unit, int xdim) {
    (void)house;
    (void)unit;
    (void)xdim;
}
int hua_getstatus_sec(int rf8bitaddr, unsigned long rfaddr) {
    (void)rf8bitaddr;
    (void)rfaddr;
    return 0;
}

int mochad_diag_hello(int fd) {
    (void)fd;
    return 0;
}
int mochad_diag_capabilities(int fd) {
    (void)fd;
    return 0;
}
int mochad_diag_health(int fd) {
    health_calls++;
    (void)fd;
    return 0;
}
int mochad_diag_clients(int fd) {
    (void)fd;
    return 0;
}
int mochad_diag_config(int fd) {
    (void)fd;
    return 0;
}
int mochad_diag_version(int fd) {
    (void)fd;
    return 0;
}
int mochad_diag_evidence(int fd) {
    (void)fd;
    return 0;
}

static int expect(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        return 1;
    }
    return 0;
}

static int test_rf_a2_on_cm19a_encoding(void) {
    char command[] = "rf A2 on";
    char evidence[4096];
    unsigned char expected[] = {0x20, 0x60, 0x9f, 0x10, 0xef};

    mochad_transport_evidence_reset();
    processcommandline(-1, command);

    if (expect(usb_write_calls == 1, "rf A2 on should submit one USB write"))
        return 1;
    if (expect(last_usb_write_len == sizeof(expected), "rf A2 on CM19A write length mismatch"))
        return 1;
    if (expect(memcmp(last_usb_write, expected, sizeof(expected)) == 0,
               "rf A2 on CM19A bytes changed"))
        return 1;
    if (expect(mochad_transport_evidence_json(evidence, sizeof(evidence)) > 0,
               "RF command evidence should fit"))
        return 1;
    if (strstr(evidence, "\"kind\":\"redux.command_accepted\"") == NULL ||
        strstr(evidence, "\"kind\":\"redux.usb_submitted\"") == NULL) {
        fprintf(stderr, "Evidence: %s\n", evidence);
        return expect(0, "valid RF command evidence missing");
    }
    return 0;
}

static int test_invalid_rf_command_is_rejected(void) {
    char command[] = "rf A17 on";
    char evidence[4096];
    int calls_before = usb_write_calls;

    mochad_transport_evidence_reset();
    processcommandline(-1, command);
    if (expect(usb_write_calls == calls_before, "invalid RF command reached USB"))
        return 1;
    if (expect(mochad_transport_evidence_json(evidence, sizeof(evidence)) > 0,
               "rejection evidence should fit"))
        return 1;
    return expect(strstr(evidence, "\"kind\":\"redux.command_rejected\"") != NULL,
                  "invalid RF command rejection evidence missing");
}

static int test_diagnostic_framing(void) {
    cm15a_encode_state_t state;
    unsigned char first[] = "he";
    unsigned char second[] = "Alth";
    unsigned char delimiters[] = "\r\n";
    unsigned char diagnostics[] = "hello\rcapabilities\nclients\0config\nversion\revidence\0";
    unsigned char mixed[] = "health extra\0getsta";
    unsigned char last[] = "tus D1\0health\n";

    cm15a_encode_state_init(&state);
    cm15a_encode_with_state(7, &state, first, sizeof(first) - 1);
    cm15a_encode_with_state(7, &state, second, sizeof(second) - 1);
    if (expect(!health_calls && !command_announcements, "partial health was classified"))
        return 1;
    cm15a_encode_with_state(7, &state, delimiters, sizeof(delimiters) - 1);
    cm15a_encode_with_state(7, &state, diagnostics, sizeof(diagnostics) - 1);
    if (expect(health_calls == 1 && !command_announcements, "diagnostic session announced"))
        return 1;

    cm15a_encode_with_state(7, &state, mixed, sizeof(mixed) - 1);
    if (expect(health_calls == 2 && !command_announcements, "NUL framing or partial command"))
        return 1;
    cm15a_encode_with_state(7, &state, last, sizeof(last) - 1);
    return expect(health_calls == 3 && command_announcements == 1,
                  "mixed commands after NUL did not announce exactly once");
}

/* Release queued frames to the stub so usb_write_calls counts every x10_write. */
static void drain_x10_queue(void) {
    int i;

    for (i = 0; i < 8; i++)
        send_next_x10out();
}

/*
 * Golden table: every transmitting command line either writes exactly the
 * expected number of USB frames and replies with the expected text, or writes
 * nothing. A rejected line must never partly transmit.
 */
struct golden_case {
    const char *line;
    int writes;
    const char *reply; /* exact socket text, "" for none */
};

static const struct golden_case golden_cases[] = {
    {"rf a1 on", 1, ""},
    {"rf a1 off", 1, ""},
    {"rf a1 on junk", 0, "Invalid command: unexpected argument\n\r"},
    {"rf a on", 0, "Invalid command: invalid address\n\r"},
    {"rf a1 bogus", 0, "Invalid command: invalid function\n\r"},
    {"rf a1", 0, "Invalid command: invalid function\n\r"},
    {"rf a1 all_units_off", 0, "Invalid command: invalid function\n\r"},
    {"pl a1 on", 2, ""},
    {"pl a1 on garbage", 0, "Invalid command: unexpected argument\n\r"},
    {"pl a1 bogus", 0, "Invalid command: invalid function\n\r"},
    {"pl a1", 1, ""},
    {"pl a", 0, "Invalid command: invalid function\n\r"},
    {"pl z1 on", 0, "Invalid command: invalid address\n\r"},
    {"pl a1 dim 5", 2, ""},
    {"pl a1 dim", 2, ""},
    {"pl a1 dim 999", 0, "Invalid command: invalid parameter\n\r"},
    {"pl a1 dim abc", 0, "Invalid command: invalid parameter\n\r"},
    {"pl a1 dim 5 6", 0, "Invalid command: unexpected argument\n\r"},
    {"pl a dim 5", 1, ""},
    {"pl a dim 999", 0, "Invalid command: invalid parameter\n\r"},
    {"pl a1 xdim 40", 1, ""},
    {"pl a1 xdim 999", 0, "Invalid command: invalid parameter\n\r"},
    {"pl a xdim 40", 0, "Invalid command: invalid function\n\r"},
    {"pl a1 extended_code_1 3 1 20", 1, ""},
    {"pl a1 extended_code_1 3 1 999", 0, "Invalid command: invalid parameter\n\r"},
    {"pt 01 02", 1, ""},
    {"pt 01 zz", 0, "Invalid command: invalid data\n\r"},
    {"pt", 0, "Invalid command: invalid data\n\r"},
    {"rfsec 0x10 arm", 1, ""},
    {"rfsec 0x10 arm junk", 0, "Invalid command: unexpected argument\n\r"},
    {"rfsec 0x10 nosuchkey", 0, "Invalid command: invalid function\n\r"},
    {"rfcam a", 0, "Invalid command: invalid function\n\r"},
    {"rfcam a nosuchkey", 0, "Invalid command: invalid function\n\r"},
};

static int test_golden_command_table(void) {
    size_t i;

    for (i = 0; i < sizeof(golden_cases) / sizeof(golden_cases[0]); i++) {
        char line[128];
        char message[192];
        int before;

        snprintf(line, sizeof(line), "%s", golden_cases[i].line);
        socket_out[0] = '\0';
        usb_write_result = 0;
        before = usb_write_calls;
        mochad_transport_evidence_reset();
        processcommandline(-1, line);
        drain_x10_queue();
        snprintf(message, sizeof(message), "golden '%s': expected %d writes, got %d",
                 golden_cases[i].line, golden_cases[i].writes, usb_write_calls - before);
        if (expect(usb_write_calls - before == golden_cases[i].writes, message))
            return 1;
        snprintf(message, sizeof(message), "golden '%.64s': reply was '%.96s'",
                 golden_cases[i].line, socket_out);
        if (expect(strcmp(socket_out, golden_cases[i].reply) == 0, message))
            return 1;
        /* Drain so the next case sees an idle write queue. */
        cancel_pending_x10out();
    }
    return 0;
}

static int test_write_failure_replies_with_error(void) {
    char line[] = "rf a1 on";
    char pl[] = "pl a1 on";
    int before;

    drain_x10_queue();
    before = usb_write_calls;
    usb_write_result = -19; /* -ENODEV: no controller */
    socket_out[0] = '\0';
    processcommandline(-1, line);
    if (expect(strcmp(socket_out, "Command failed: controller write failed\n\r") == 0,
               "rf write failure must reply with an error line"))
        return 1;

    /* Failed address frame: the function frame must not follow. */
    socket_out[0] = '\0';
    processcommandline(-1, pl);
    usb_write_result = 0;
    if (expect(strcmp(socket_out, "Command failed: controller write failed\n\r") == 0,
               "pl write failure must reply with one error line"))
        return 1;
    return expect(usb_write_calls == before, "failed writes must not count as submitted");
}

static int test_queue_full_replies_with_error(void) {
    int i;

    /* First write goes to USB and stays busy; the rest fill the 256-slot queue. */
    usb_write_result = 0;
    cancel_pending_x10out();
    for (i = 0; i < 300; i++) {
        char cmd[] = "rf a1 on";

        socket_out[0] = '\0';
        processcommandline(-1, cmd);
        if (socket_out[0] != '\0')
            break;
    }
    if (expect(i < 300, "queue should fill before 300 commands"))
        return 1;
    i = expect(strcmp(socket_out, "Command failed: controller write failed\n\r") == 0,
               "queue-full must reply with an error line");
    cancel_pending_x10out();
    return i;
}

/* An OpenRemote client is closed after one command. Lines buffered behind it
 * in the same read must not run. */
static int test_openremote_second_line_not_run(void) {
    cm15a_encode_state_t state;
    unsigned char two_lines[] = "rf a1 on\nrf a2 on\n";
    int before = usb_write_calls;

    cancel_pending_x10out();
    cm15a_encode_state_init(&state);
    or20_fd = 7;
    socket_out[0] = '\0';
    cm15a_encode_with_state(7, &state, two_lines, sizeof(two_lines) - 1);
    cm15a_encode_with_state(7, &state, two_lines, sizeof(two_lines) - 1);
    or20_fd = -2;
    drain_x10_queue();
    if (expect(usb_write_calls - before == 1, "OpenRemote buffered second line must not transmit"))
        return 1;
    if (expect(strcmp(socket_out, "ok\n\r") == 0, "OpenRemote must queue one outcome"))
        return 1;
    if (expect(state.remlen == 0, "closed client state must be cleared"))
        return 1;
    cancel_pending_x10out();
    return 0;
}

int main(void) {
    if (test_diagnostic_framing() || test_rf_a2_on_cm19a_encoding() ||
        test_invalid_rf_command_is_rejected() || test_golden_command_table() ||
        test_write_failure_replies_with_error() || test_queue_full_replies_with_error() ||
        test_openremote_second_line_not_run())
        return 1;

    puts("PASS: encode_rf");
    return 0;
}
