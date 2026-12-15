#include "usb_recovery.h"

#include <stdio.h>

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
    mochad_usb_recovery_attach_result(&recovery, CM19A_PRODUCT_ID, 1000);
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

    mochad_usb_recovery_attach_result(&recovery, CM19A_PRODUCT_ID, 2500);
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

static int test_startup_without_controller(uint16_t product, int polling) {
    mochad_usb_recovery recovery;

    mochad_usb_recovery_init(&recovery, 0, 0);
    mochad_usb_recovery_set_polling(&recovery, polling);
    mochad_usb_recovery_attach_result(&recovery, 0, 1000);
    mochad_usb_recovery_arrived(&recovery, 0xffff);
    if (expect(mochad_usb_recovery_next(&recovery, 1499) == MOCHAD_USB_ACTION_NONE,
               "unsupported arrival interrupted backoff"))
        return 1;
    if (!polling)
        mochad_usb_recovery_arrived(&recovery, product);
    if (expect(mochad_usb_recovery_next(&recovery, polling ? 1500 : 1499) ==
                   MOCHAD_USB_ACTION_ATTACH,
               "startup arrival or polling deadline did not trigger attach"))
        return 1;
    mochad_usb_recovery_attach_result(&recovery, product, 1500);
    if (expect(mochad_usb_recovery_ready(&recovery) && recovery.expected_product == product &&
                   recovery.polling == polling,
               "late attach lost product or polling mode"))
        return 1;

    /* Hotplug removal and NO_DEVICE both use the attached product. */
    mochad_usb_recovery_removed(&recovery, product);
    if (expect(mochad_usb_recovery_next(&recovery, 1600) == MOCHAD_USB_ACTION_DETACH,
               "late controller removal did not request detach"))
        return 1;
    mochad_usb_recovery_detached(&recovery);
    if (!polling)
        mochad_usb_recovery_arrived(&recovery, product);
    if (expect(mochad_usb_recovery_next(&recovery, 1700) == MOCHAD_USB_ACTION_ATTACH,
               "late controller did not reattach"))
        return 1;
    mochad_usb_recovery_attach_result(&recovery, product, 1700);
    return expect(mochad_usb_recovery_transfer_error(&recovery, product) &&
                      mochad_usb_recovery_next(&recovery, 1800) == MOCHAD_USB_ACTION_DETACH,
                  "transfer failure after reattach did not request detach");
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
    if (expect(!mochad_usb_recovery_can_resubmit(&recovery, 1),
               "completion racing cancellation allowed a resubmit"))
        return 1;

    /* Each input completes, but its resubmit fails. Reattach is not a good transfer. */
    for (i = 1; i < 5; i++) {
        if (expect(mochad_usb_recovery_can_resubmit(&recovery, 0), "ready input cannot resubmit"))
            return 1;
        if (expect(mochad_usb_recovery_transfer_error(&recovery, CM19A_PRODUCT_ID),
                   "transfer error within budget was not routed to recovery") ||
            expect(!mochad_usb_recovery_can_resubmit(&recovery, 0),
                   "completion during detach allowed a resubmit") ||
            expect(mochad_usb_recovery_next(&recovery, 0) == MOCHAD_USB_ACTION_DETACH,
                   "transfer error did not request detach"))
            return 1;
        mochad_usb_recovery_detached(&recovery);
        if (expect(mochad_usb_recovery_next(&recovery, 0) == MOCHAD_USB_ACTION_ATTACH,
                   "transfer error recovery did not reattach without a hotplug event"))
            return 1;
        mochad_usb_recovery_attach_result(&recovery, CM19A_PRODUCT_ID, 0);
    }
    if (expect(!mochad_usb_recovery_transfer_error(&recovery, CM19A_PRODUCT_ID),
               "fifth consecutive resubmit failure did not exhaust budget"))
        return 1;
    mochad_usb_recovery_transfer_ok(&recovery);
    return expect(mochad_usb_recovery_transfer_error(&recovery, CM19A_PRODUCT_ID),
                  "good transfer did not reset the error budget");
}

int main(void) {
    if (test_disconnect_and_recovery() || test_retry_and_duplicates() ||
        test_disconnect_without_arrival_waits() || test_backoff_continues_past_old_limit() ||
        test_startup_without_controller(CM15A_PRODUCT_ID, 0) ||
        test_startup_without_controller(CM19A_PRODUCT_ID, 0) ||
        test_startup_without_controller(CM15A_PRODUCT_ID, 1) ||
        test_startup_without_controller(CM19A_PRODUCT_ID, 1) || test_polling_after_disconnect() ||
        test_transfer_error_budget())
        return 1;

    puts("PASS: usb_recovery");
    return 0;
}
