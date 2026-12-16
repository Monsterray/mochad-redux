/*
 * Shared stubs for tests and fuzz targets that link the real decode.c,
 * encode.c, x10state.c and mochad_event.c without the daemon or libusb.
 *
 * Socket output and USB writes are captured in memory so tests can compare
 * them with golden text.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#include "decode.h"
#include "global.h"
#include "socket_io.h"
#include "protocol_stubs.h"
#include "transport_evidence.h"
#include "x10_write.h"
#include "x10state.h"

int Cm19a = 1;
int PollTimeOut = -1;
int raw_data = 0;
unsigned short RfToPl16 = 0xFFFF;
unsigned short RfToRf16 = 0;

char stub_out[STUB_OUT_MAX];
size_t stub_out_len = 0;
int stub_usb_write_calls = 0;
int stub_del_client_calls = 0;

void stub_reset(void) {
    stub_out[0] = '\0';
    stub_out_len = 0;
    stub_usb_write_calls = 0;
    stub_del_client_calls = 0;
}

void stub_reset_protocol(void) {
    cancel_pending_x10out();
    mochad_transport_evidence_reset();
    hua_sec_init();
    reset_decode_duplicates();
    Cm19a = 1;
    raw_data = 0;
    RfToPl16 = 0xFFFF;
    RfToRf16 = 0;
    stub_reset();
}

static void stub_append(const char *text, size_t len) {
    if (len > STUB_OUT_MAX - 1 - stub_out_len)
        len = STUB_OUT_MAX - 1 - stub_out_len;
    memcpy(stub_out + stub_out_len, text, len);
    stub_out_len += len;
    stub_out[stub_out_len] = '\0';
}

static int stub_vprint(const char *fmt, va_list ap) {
    char line[1024];
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    if (n < 0)
        return n;
    if ((size_t)n >= sizeof(line))
        n = (int)sizeof(line) - 1;
    stub_append(line, (size_t)n);
    return n;
}

int _dbprintf(const char *fmt, ...) {
    (void)fmt;
    return 0;
}

int sockprintf(int fd, const char *fmt, ...) {
    va_list ap;
    int n;
    (void)fd;
    va_start(ap, fmt);
    n = stub_vprint(fmt, ap);
    va_end(ap);
    return n;
}

int statusprintf(int fd, const char *fmt, ...) {
    va_list ap;
    int n;
    (void)fd;
    va_start(ap, fmt);
    n = stub_vprint(fmt, ap);
    va_end(ap);
    return n;
}

int send_all(int fd, const void *buffer, size_t length) {
    (void)fd;
    stub_append((const char *)buffer, length);
    return (int)length;
}

int send_all_with_sender(int fd, const void *buffer, size_t length, mochad_send_func sender,
                         void *context) {
    (void)sender;
    (void)context;
    return send_all(fd, buffer, length);
}

static void stub_hex(const char *tag, void *p, size_t len) {
    const unsigned char *b = (const unsigned char *)p;
    size_t i;
    char tmp[8];
    stub_append(tag, strlen(tag));
    for (i = 0; i < len; i++) {
        snprintf(tmp, sizeof(tmp), " %02X", b[i]);
        stub_append(tmp, strlen(tmp));
    }
    stub_append("\n", 1);
}

void sockhexdump(int fd, void *p, size_t len) {
    (void)fd;
    stub_hex("HEX", p, len);
}

void mh_sockhexdump(int fd, void *p, size_t len) {
    (void)fd;
    stub_hex("MHHEX", p, len);
}

void hexdump(void *p, size_t len) {
    (void)p;
    (void)len;
}

int write_usb(unsigned char *buf, size_t len) {
    (void)buf;
    (void)len;
    stub_usb_write_calls++;
    return 0;
}

int or20client(int fd) {
    (void)fd;
    return 0;
}

void announce_client_command(int fd) {
    (void)fd;
}

int del_client(int fd) {
    (void)fd;
    stub_del_client_calls++;
    return 0;
}

/* Diagnostic commands are not under test here. */
int mochad_diag_hello(int fd) {
    (void)fd;
    return 0;
}
int mochad_diag_capabilities(int fd) {
    (void)fd;
    return 0;
}
int mochad_diag_health(int fd) {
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
