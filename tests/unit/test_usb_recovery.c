#include "usb_recovery.h"

#include <stdio.h>

#define CM19A_PRODUCT_ID 0x0002
#define CM15A_PRODUCT_ID 0x0001

static int expect(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        return 1;
    }
    return 0;
}

static int test_disconnect_and_recovery(void) {
    mochad_usb_recovery recovery;

    mochad_usb_recovery_init(&recovery, CM19A_PRODUCT_ID, 1);
    mochad_usb_recovery_removed(&recovery, CM15A_PRODUCT_ID);
    if (expect(mochad_usb_recovery_ready(&recovery), "other controller removal changed state"))
        return 1;

    mochad_usb_recovery_removed(&recovery, CM19A_PRODUCT_ID);
    if (expect(mochad_usb_recovery_timeout_ms(&recovery, 1000) == 100,
               "detach did not bound event-loop polling"))
        return 1;
    if (expect(mochad_usb_recovery_next(&recovery, 1000) == MOCHAD_USB_ACTION_DETACH,
               "active controller removal did not request detach"))
        return 1;
    mochad_usb_recovery_arrived(&recovery, CM19A_PRODUCT_ID);
    mochad_usb_recovery_detached(&recovery);
    if (expect(mochad_usb_recovery_next(&recovery, 1000) == MOCHAD_USB_ACTION_ATTACH,
               "arrival during detach did not request attach"))
        return 1;
    mochad_usb_recovery_attach_result(&recovery, 1, 1000);
    return expect(mochad_usb_recovery_ready(&recovery), "successful attach did not become ready");
}

static int test_retry_and_duplicates(void) {
    mochad_usb_recovery recovery;

    mochad_usb_recovery_init(&recovery, CM19A_PRODUCT_ID, 1);
    mochad_usb_recovery_removed(&recovery, CM19A_PRODUCT_ID);
    mochad_usb_recovery_removed(&recovery, CM19A_PRODUCT_ID);
    mochad_usb_recovery_detached(&recovery);
    mochad_usb_recovery_arrived(&recovery, CM19A_PRODUCT_ID);
    mochad_usb_recovery_arrived(&recovery, CM19A_PRODUCT_ID);
    if (expect(mochad_usb_recovery_next(&recovery, 2000) == MOCHAD_USB_ACTION_ATTACH,
               "arrival did not start recovery"))
        return 1;

    mochad_usb_recovery_attach_result(&recovery, 0, 2000);
    if (expect(mochad_usb_recovery_timeout_ms(&recovery, 2200) == 300,
               "failed recovery did not schedule bounded retry") ||
        expect(mochad_usb_recovery_next(&recovery, 2499) == MOCHAD_USB_ACTION_NONE,
               "recovery retried too early") ||
        expect(mochad_usb_recovery_next(&recovery, 2500) == MOCHAD_USB_ACTION_ATTACH,
               "recovery did not retry at deadline"))
        return 1;

    mochad_usb_recovery_attach_result(&recovery, 1, 2500);
    mochad_usb_recovery_arrived(&recovery, CM19A_PRODUCT_ID);
    return expect(mochad_usb_recovery_ready(&recovery), "duplicate arrival changed ready state");
}

static int test_disconnect_without_arrival_waits(void) {
    mochad_usb_recovery recovery;

    mochad_usb_recovery_init(&recovery, CM19A_PRODUCT_ID, 1);
    mochad_usb_recovery_removed(&recovery, CM19A_PRODUCT_ID);
    mochad_usb_recovery_detached(&recovery);
    return expect(mochad_usb_recovery_next(&recovery, 5000) == MOCHAD_USB_ACTION_NONE,
                  "disconnected controller retried before arrival");
}

static int test_backoff_continues_past_old_limit(void) {
    mochad_usb_recovery recovery;
    uint64_t now = 0;
    unsigned int attempt;
    unsigned int expected[] = {500, 1000, 2000, 4000, 8000, 16000, 30000, 30000};

    mochad_usb_recovery_init(&recovery, CM19A_PRODUCT_ID, 0);
    mochad_usb_recovery_arrived(&recovery, CM19A_PRODUCT_ID);
    for (attempt = 0; attempt < 40; attempt++) {
        unsigned int want = attempt < 8 ? expected[attempt] : 30000;
        if (expect(mochad_usb_recovery_next(&recovery, now) == MOCHAD_USB_ACTION_ATTACH,
                   "retry did not request attach"))
            return 1;
        mochad_usb_recovery_attach_result(&recovery, 0, now);
        if (expect(mochad_usb_recovery_retrying(&recovery), "retry stopped after failures") ||
            expect(mochad_usb_recovery_timeout_ms(&recovery, now) == (int)want,
                   "backoff delay is wrong") ||
            expect(mochad_usb_recovery_next(&recovery, now + want - 1) == MOCHAD_USB_ACTION_NONE,
                   "retry fired before its deadline"))
            return 1;
        now += want;
    }
    mochad_usb_recovery_arrived(&recovery, CM19A_PRODUCT_ID);
    return expect(mochad_usb_recovery_next(&recovery, now) == MOCHAD_USB_ACTION_ATTACH,
                  "arrival did not trigger immediate attach");
}

static int test_startup_without_controller(void) {
    mochad_usb_recovery recovery;

    mochad_usb_recovery_init(&recovery, 0, 0);
    if (expect(!mochad_usb_recovery_ready(&recovery), "no controller reported ready") ||
        expect(mochad_usb_recovery_next(&recovery, 0) == MOCHAD_USB_ACTION_NONE,
               "disconnected start retried without arrival or polling"))
        return 1;
    mochad_usb_recovery_arrived(&recovery, 0);
    if (expect(mochad_usb_recovery_next(&recovery, 0) == MOCHAD_USB_ACTION_ATTACH,
               "arrival at startup did not request attach"))
        return 1;

    /* No hotplug: startup failure schedules polling retries without any arrival. */
    mochad_usb_recovery_init(&recovery, 0, 0);
    mochad_usb_recovery_set_polling(&recovery, 1);
    mochad_usb_recovery_attach_result(&recovery, 0, 1000);
    if (expect(mochad_usb_recovery_next(&recovery, 1499) == MOCHAD_USB_ACTION_NONE,
               "startup retry fired early") ||
        expect(mochad_usb_recovery_next(&recovery, 1500) == MOCHAD_USB_ACTION_ATTACH,
               "startup retry did not fire without arrival"))
        return 1;
    mochad_usb_recovery_attach_result(&recovery, 1, 1500);
    return expect(mochad_usb_recovery_ready(&recovery), "startup retry did not attach");
}

static int test_polling_after_disconnect(void) {
    mochad_usb_recovery recovery;

    mochad_usb_recovery_init(&recovery, CM19A_PRODUCT_ID, 1);
    mochad_usb_recovery_set_polling(&recovery, 1);
    mochad_usb_recovery_removed(&recovery, CM19A_PRODUCT_ID);
    (void)mochad_usb_recovery_next(&recovery, 0);
    mochad_usb_recovery_detached(&recovery);
    return expect(mochad_usb_recovery_next(&recovery, 0) == MOCHAD_USB_ACTION_ATTACH,
                  "polling mode did not retry after disconnect");
}

static int test_transfer_error_budget(void) {
    mochad_usb_recovery recovery;
    unsigned int i;

    mochad_usb_recovery_init(&recovery, CM19A_PRODUCT_ID, 1);
    for (i = 0; i < 5; i++) {
        if (expect(mochad_usb_recovery_transfer_error(&recovery, CM19A_PRODUCT_ID),
                   "transfer error within budget was not routed to recovery") ||
            expect(mochad_usb_recovery_next(&recovery, 0) == MOCHAD_USB_ACTION_DETACH,
                   "transfer error did not request detach"))
            return 1;
        mochad_usb_recovery_detached(&recovery);
        if (expect(mochad_usb_recovery_next(&recovery, 0) == MOCHAD_USB_ACTION_ATTACH,
                   "transfer error recovery did not reattach without a hotplug event"))
            return 1;
        mochad_usb_recovery_attach_result(&recovery, 1, 0);
    }
    if (expect(!mochad_usb_recovery_transfer_error(&recovery, CM19A_PRODUCT_ID),
               "transfer error budget is not bounded"))
        return 1;
    mochad_usb_recovery_transfer_ok(&recovery);
    return expect(mochad_usb_recovery_transfer_error(&recovery, CM19A_PRODUCT_ID),
                  "good transfer did not reset the error budget");
}

int main(void) {
    if (test_disconnect_and_recovery() || test_retry_and_duplicates() ||
        test_disconnect_without_arrival_waits() || test_backoff_continues_past_old_limit() ||
        test_startup_without_controller() || test_polling_after_disconnect() ||
        test_transfer_error_budget())
        return 1;

    puts("PASS: usb_recovery");
    return 0;
}
