#ifndef MOCHAD_USB_RECOVERY_H
#define MOCHAD_USB_RECOVERY_H

#include <stdint.h>

#define CM15A_PRODUCT_ID 0x0001
#define CM19A_PRODUCT_ID 0x0002
#define USB_TRANSFER_ERROR_LIMIT 5U

static inline int product_is_cm1x(uint16_t product_id) {
    return product_id == CM15A_PRODUCT_ID || product_id == CM19A_PRODUCT_ID;
}

typedef enum {
    MOCHAD_USB_DISCONNECTED,
    MOCHAD_USB_DETACHING,
    MOCHAD_USB_WAITING,
    MOCHAD_USB_ATTACH_PENDING,
    MOCHAD_USB_RECOVERING,
    MOCHAD_USB_READY
} mochad_usb_recovery_state;

typedef enum {
    MOCHAD_USB_ACTION_NONE,
    MOCHAD_USB_ACTION_DETACH,
    MOCHAD_USB_ACTION_ATTACH
} mochad_usb_recovery_action;

typedef struct {
    mochad_usb_recovery_state state;
    uint16_t expected_product;
    uint64_t retry_at_ms;
    unsigned int retry_count;
    int arrival_seen;
    unsigned int transfer_errors;
    int polling;
} mochad_usb_recovery;

void mochad_usb_recovery_init(mochad_usb_recovery *recovery, uint16_t product, int ready);
void mochad_usb_recovery_removed(mochad_usb_recovery *recovery, uint16_t product);
void mochad_usb_recovery_arrived(mochad_usb_recovery *recovery, uint16_t product);
mochad_usb_recovery_action mochad_usb_recovery_next(mochad_usb_recovery *recovery, uint64_t now_ms);
void mochad_usb_recovery_detached(mochad_usb_recovery *recovery);
/* Pass the opened product ID on success, zero on failure. */
void mochad_usb_recovery_attach_result(mochad_usb_recovery *recovery, uint16_t product,
                                       uint64_t now_ms);
int mochad_usb_recovery_timeout_ms(const mochad_usb_recovery *recovery, uint64_t now_ms);
void mochad_usb_recovery_set_polling(mochad_usb_recovery *recovery, int polling);
/* Returns 1 when the error was routed to recovery, 0 when the bounded budget is spent. */
int mochad_usb_recovery_transfer_error(mochad_usb_recovery *recovery, uint16_t product);
int mochad_usb_recovery_can_resubmit(const mochad_usb_recovery *recovery, int canceling);
void mochad_usb_recovery_transfer_ok(mochad_usb_recovery *recovery);
unsigned int mochad_usb_recovery_backoff_ms(unsigned int failures);
int mochad_usb_recovery_ready(const mochad_usb_recovery *recovery);
int mochad_usb_recovery_retrying(const mochad_usb_recovery *recovery);

#endif
