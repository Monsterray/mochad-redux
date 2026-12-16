#define _DEFAULT_SOURCE /* usleep() under -std=c11 on glibc */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "global.h"
#include "transport_evidence.h"
#include "x10_write.h"

int PollTimeOut = -1;

static int write_usb_result = 0;
static int write_usb_calls = 0;
static unsigned char last_write[8];
static size_t last_write_len = 0;

int _dbprintf(const char *fmt, ...) {
    (void)fmt;
    return 0;
}

int write_usb(unsigned char *buf, size_t len) {
    write_usb_calls++;
    last_write_len = len;
    memcpy(last_write, buf, len);
    return write_usb_result;
}

static int expect(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        return 1;
    }
    return 0;
}

static int test_initial_submit_failure_does_not_leave_queue_busy(void) {
    unsigned char first[] = {0x01, 0x02};
    unsigned char second[] = {0x03, 0x04};

    write_usb_result = -EIO;
    if (expect(x10_write(first, sizeof(first)) == -EIO, "initial write failure should propagate"))
        return 1;
    if (expect(PollTimeOut == -1, "initial write failure should leave polling idle"))
        return 1;

    write_usb_result = 0;
    if (expect(x10_write(second, sizeof(second)) == (int)sizeof(second),
               "second write should submit after first failure"))
        return 1;
    if (expect(last_write_len == sizeof(second) && memcmp(last_write, second, sizeof(second)) == 0,
               "second write did not reach USB after first failure"))
        return 1;

    return expect(PollTimeOut == 2000, "successful write should arm queue timeout");
}

static int test_queued_submit_failure_does_not_advance_head(void) {
    unsigned char queued[] = {0x05, 0x06, 0x07};
    int calls_before;

    if (expect(x10_write(queued, sizeof(queued)) == (int)sizeof(queued), "busy write should queue"))
        return 1;

    calls_before = write_usb_calls;
    write_usb_result = -EBUSY;
    if (expect(send_next_x10out() == -EBUSY, "queued submit failure should propagate"))
        return 1;
    if (expect(write_usb_calls == calls_before + 1,
               "queued submit failure should attempt exactly one USB write"))
        return 1;

    write_usb_result = 0;
    if (expect(send_next_x10out() == 0, "queued item should retry after submit failure"))
        return 1;
    return expect(last_write_len == sizeof(queued) &&
                      memcmp(last_write, queued, sizeof(queued)) == 0,
                  "queued item changed after failed submit retry");
}

static int test_shutdown_cancels_pending_attempts(void) {
    char evidence[16384];
    unsigned char queued[] = {0x08, 0x09};

    if (expect(x10_write(queued, sizeof(queued)) == (int)sizeof(queued),
               "busy write should queue before shutdown"))
        return 1;

    cancel_pending_x10out();
    if (expect(mochad_transport_evidence_json(evidence, sizeof(evidence)) > 0,
               "shutdown evidence should fit"))
        return 1;
    return expect(strstr(evidence, "\"reason\":\"shutdown_before_submission\"") != NULL,
                  "shutdown should terminate queued evidence");
}

static int test_disconnect_cancels_pending_attempts(void) {
    char evidence[16384];
    unsigned char active[] = {0x0a};
    unsigned char after_recovery[] = {0x0c};
    unsigned char queued[] = {0x0b};
    int calls_before;

    write_usb_result = 0;
    if (expect(x10_write(active, sizeof(active)) == (int)sizeof(active),
               "active write should submit before disconnect") ||
        expect(x10_write(queued, sizeof(queued)) == (int)sizeof(queued),
               "second write should queue before disconnect"))
        return 1;

    cancel_pending_x10out_with_reason("controller_disconnected_before_submission");
    calls_before = write_usb_calls;
    if (expect(send_next_x10out() == 0, "cancelled queue should remain empty") ||
        expect(write_usb_calls == calls_before, "cancelled packet was replayed"))
        return 1;

    if (expect(x10_write(after_recovery, sizeof(after_recovery)) == (int)sizeof(after_recovery),
               "new command should submit after recovery") ||
        expect(last_write_len == sizeof(after_recovery) &&
                   memcmp(last_write, after_recovery, sizeof(after_recovery)) == 0,
               "new command did not use a fresh submission"))
        return 1;

    if (expect(mochad_transport_evidence_json(evidence, sizeof(evidence)) > 0,
               "disconnect evidence should fit"))
        return 1;
    return expect(strstr(evidence, "\"reason\":\"controller_disconnected_before_submission\"") !=
                      NULL,
                  "disconnect should terminate queued evidence explicitly");
}

/*
 * The ACK deadline is fixed at submit and does not move with later traffic.
 * The poll loop compares it with the clock on every iteration (R9).
 */
static int test_ack_deadline_is_fixed_at_submit(void) {
    unsigned char first[] = {0x0d, 0x0e};
    unsigned char second[] = {0x0f};
    uint64_t submitted;
    int first_remaining;

    cancel_pending_x10out();
    write_usb_result = 0;
    if (expect(x10_write_ack_remaining_ms(mochad_x10_monotonic_ms()) == -1,
               "idle queue should have no ACK deadline"))
        return 1;

    submitted = mochad_x10_monotonic_ms();
    if (expect(x10_write(first, sizeof(first)) == (int)sizeof(first), "write should submit"))
        return 1;
    first_remaining = x10_write_ack_remaining_ms(submitted);
    if (expect(first_remaining > 1900 && first_remaining <= 2000,
               "deadline should be about 2 s from submit"))
        return 1;

    /* Later traffic (queueing another write) must not push the deadline out. */
    usleep(50000);
    if (expect(x10_write(second, sizeof(second)) == (int)sizeof(second), "second should queue"))
        return 1;
    if (expect(x10_write_ack_remaining_ms(submitted + 1999) > 0, "deadline pending before 2 s") ||
        expect(x10_write_ack_remaining_ms(submitted + 2100) == 0,
               "deadline should expire at ~2 s despite later traffic"))
        return 1;

    /* An expired deadline stays expired until the loop re-arms or advances. */
    if (expect(x10_write_ack_remaining_ms(submitted + 10000) == 0, "expiry should persist"))
        return 1;
    x10_write_rearm_ack_timeout();
    if (expect(x10_write_ack_remaining_ms(mochad_x10_monotonic_ms()) > 1900,
               "re-arm should open a fresh window"))
        return 1;

    /* Advancing the queue submits the second packet with its own deadline. */
    if (expect(send_next_x10out() == 0, "queued packet should submit") ||
        expect(last_write_len == sizeof(second), "queued packet should reach USB") ||
        expect(x10_write_ack_remaining_ms(mochad_x10_monotonic_ms()) > 1900,
               "advanced packet should get a new deadline"))
        return 1;

    /* Empty queue: the deadline is cleared. */
    if (expect(send_next_x10out() == 0, "empty queue advance should succeed"))
        return 1;
    return expect(x10_write_ack_remaining_ms(mochad_x10_monotonic_ms()) == -1 && PollTimeOut == -1,
                  "idle queue should clear the deadline");
}

int main(void) {
    mochad_transport_evidence_reset();
    if (test_initial_submit_failure_does_not_leave_queue_busy())
        return 1;
    if (test_queued_submit_failure_does_not_advance_head())
        return 1;
    if (test_shutdown_cancels_pending_attempts())
        return 1;
    if (test_disconnect_cancels_pending_attempts())
        return 1;
    if (test_ack_deadline_is_fixed_at_submit())
        return 1;

    puts("PASS: x10_write");
    return 0;
}
