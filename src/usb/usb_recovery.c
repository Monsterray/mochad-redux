#include "usb_recovery.h"

#include <limits.h>

#define RECOVERY_RETRY_MS 500U
#define RECOVERY_RETRY_MAX_MS 30000U
#define RECOVERY_RETRY_COUNT_MAX 1000U
#define DETACH_POLL_MS 100

void mochad_usb_recovery_init(mochad_usb_recovery *recovery, uint16_t product, int ready) {
    recovery->state = ready ? MOCHAD_USB_READY : MOCHAD_USB_DISCONNECTED;
    recovery->expected_product = product;
    recovery->retry_at_ms = 0;
    recovery->retry_count = 0;
    recovery->arrival_seen = ready;
    recovery->transfer_errors = 0;
    recovery->polling = 0;
}

void mochad_usb_recovery_set_polling(mochad_usb_recovery *recovery, int polling) {
    recovery->polling = polling != 0;
}

int mochad_usb_recovery_transfer_error(mochad_usb_recovery *recovery, uint16_t product) {
    if (++recovery->transfer_errors >= USB_TRANSFER_ERROR_LIMIT)
        return 0;
    mochad_usb_recovery_removed(recovery, product);
    /* The device did not leave the bus, so no arrival event will follow. */
    if (recovery->state == MOCHAD_USB_DETACHING)
        recovery->arrival_seen = 1;
    return 1;
}

int mochad_usb_recovery_can_resubmit(const mochad_usb_recovery *recovery, int canceling) {
    return !canceling && mochad_usb_recovery_ready(recovery);
}

void mochad_usb_recovery_transfer_ok(mochad_usb_recovery *recovery) {
    recovery->transfer_errors = 0;
}

unsigned int mochad_usb_recovery_backoff_ms(unsigned int failures) {
    unsigned int delay = RECOVERY_RETRY_MS;

    while (failures > 1 && delay < RECOVERY_RETRY_MAX_MS) {
        delay *= 2U;
        failures--;
    }
    return delay > RECOVERY_RETRY_MAX_MS ? RECOVERY_RETRY_MAX_MS : delay;
}

void mochad_usb_recovery_removed(mochad_usb_recovery *recovery, uint16_t product) {
    if (product != recovery->expected_product)
        return;

    if (recovery->state == MOCHAD_USB_READY || recovery->state == MOCHAD_USB_RECOVERING) {
        recovery->state = MOCHAD_USB_DETACHING;
        recovery->arrival_seen = 0;
        recovery->retry_at_ms = 0;
    }
}

void mochad_usb_recovery_arrived(mochad_usb_recovery *recovery, uint16_t product) {
    if (!product_is_cm1x(product) ||
        (recovery->expected_product && product != recovery->expected_product))
        return;

    recovery->arrival_seen = 1;
    if (recovery->state == MOCHAD_USB_DISCONNECTED || recovery->state == MOCHAD_USB_WAITING) {
        recovery->retry_count = 0;
        recovery->state = MOCHAD_USB_ATTACH_PENDING;
    }
}

mochad_usb_recovery_action mochad_usb_recovery_next(mochad_usb_recovery *recovery,
                                                    uint64_t now_ms) {
    if (recovery->state == MOCHAD_USB_DETACHING)
        return MOCHAD_USB_ACTION_DETACH;

    if (recovery->state == MOCHAD_USB_ATTACH_PENDING ||
        (recovery->state == MOCHAD_USB_WAITING && now_ms >= recovery->retry_at_ms)) {
        recovery->state = MOCHAD_USB_RECOVERING;
        return MOCHAD_USB_ACTION_ATTACH;
    }

    return MOCHAD_USB_ACTION_NONE;
}

void mochad_usb_recovery_detached(mochad_usb_recovery *recovery) {
    if (recovery->arrival_seen) {
        recovery->state = MOCHAD_USB_ATTACH_PENDING;
    } else if (recovery->polling) {
        /* No hotplug events: poll with backoff instead of waiting forever. */
        recovery->state = MOCHAD_USB_WAITING;
        recovery->retry_count = 0;
        recovery->retry_at_ms = 0;
    } else {
        recovery->state = MOCHAD_USB_DISCONNECTED;
    }
}

void mochad_usb_recovery_attach_result(mochad_usb_recovery *recovery, uint16_t product,
                                       uint64_t now_ms) {
    if (product_is_cm1x(product)) {
        recovery->expected_product = product;
        recovery->state = MOCHAD_USB_READY;
        recovery->arrival_seen = 1;
        recovery->retry_at_ms = 0;
        recovery->retry_count = 0;
        return;
    }

    /* Retry forever with capped backoff; an arrival event resets the delay. */
    if (recovery->retry_count < RECOVERY_RETRY_COUNT_MAX)
        recovery->retry_count++;
    recovery->state = MOCHAD_USB_WAITING;
    recovery->retry_at_ms = now_ms + mochad_usb_recovery_backoff_ms(recovery->retry_count);
}

int mochad_usb_recovery_timeout_ms(const mochad_usb_recovery *recovery, uint64_t now_ms) {
    uint64_t remaining;

    if (recovery->state == MOCHAD_USB_DETACHING)
        return DETACH_POLL_MS;
    if (recovery->state != MOCHAD_USB_WAITING)
        return -1;
    if (now_ms >= recovery->retry_at_ms)
        return 0;

    remaining = recovery->retry_at_ms - now_ms;
    return remaining > INT_MAX ? INT_MAX : (int)remaining;
}

int mochad_usb_recovery_ready(const mochad_usb_recovery *recovery) {
    return recovery->state == MOCHAD_USB_READY;
}

int mochad_usb_recovery_retrying(const mochad_usb_recovery *recovery) {
    return recovery->state == MOCHAD_USB_WAITING;
}
