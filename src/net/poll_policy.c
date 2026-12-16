#include "poll_policy.h"

#include <errno.h>
#include <stddef.h>

mochad_accept_class mochad_accept_errno_class(int err) {
    if (err == ECONNABORTED || err == EINTR || err == EAGAIN || err == EWOULDBLOCK)
        return MOCHAD_ACCEPT_RETRY_QUIET;
    if (err == EMFILE || err == ENFILE || err == ENOBUFS || err == ENOMEM)
        return MOCHAD_ACCEPT_BACKOFF;
    return MOCHAD_ACCEPT_OTHER;
}

int mochad_read_errno_is_retry(int err) {
    return err == EAGAIN || err == EWOULDBLOCK || err == EINTR;
}

void mochad_listener_backoff_init(mochad_listener_backoff *backoff) {
    backoff->resume_at_ms = 0;
    backoff->last_log_ms = 0;
    backoff->suppressed = 0;
    backoff->logged = 0;
}

void mochad_listener_backoff_start(mochad_listener_backoff *backoff, uint64_t now_ms) {
    backoff->resume_at_ms = now_ms + MOCHAD_LISTENER_BACKOFF_MS;
}

int mochad_listener_backoff_active(const mochad_listener_backoff *backoff, uint64_t now_ms) {
    return now_ms < backoff->resume_at_ms;
}

int mochad_listener_backoff_timeout_ms(const mochad_listener_backoff *backoff, uint64_t now_ms) {
    if (!mochad_listener_backoff_active(backoff, now_ms))
        return -1;
    return (int)(backoff->resume_at_ms - now_ms);
}

int mochad_listener_backoff_should_log(mochad_listener_backoff *backoff, uint64_t now_ms,
                                       unsigned int *suppressed) {
    if (backoff->logged && now_ms - backoff->last_log_ms < MOCHAD_ACCEPT_LOG_INTERVAL_MS) {
        backoff->suppressed++;
        return 0;
    }
    if (suppressed != NULL)
        *suppressed = backoff->suppressed;
    backoff->suppressed = 0;
    backoff->last_log_ms = now_ms;
    backoff->logged = 1;
    return 1;
}
