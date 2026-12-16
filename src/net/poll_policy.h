#ifndef MOCHAD_POLL_POLICY_H
#define MOCHAD_POLL_POLICY_H

#include <stddef.h>
#include <stdint.h>

/* How the poll loop reacts to an accept() failure. */
typedef enum {
    MOCHAD_ACCEPT_RETRY_QUIET, /* ECONNABORTED, EINTR, EAGAIN: try again, no log */
    MOCHAD_ACCEPT_BACKOFF,     /* EMFILE, ENFILE, ENOBUFS, ENOMEM: pause the listener */
    MOCHAD_ACCEPT_OTHER        /* anything else: log, keep listening */
} mochad_accept_class;

/* Classify an accept() errno. */
mochad_accept_class mochad_accept_errno_class(int err);

/* Nonzero for EAGAIN, EWOULDBLOCK and EINTR: the client is still connected. */
int mochad_read_errno_is_retry(int err);

#define MOCHAD_LISTENER_BACKOFF_MS 1000U
#define MOCHAD_ACCEPT_LOG_INTERVAL_MS 5000U

/* Pauses one listener after accept() runs out of resources. */
typedef struct {
    uint64_t resume_at_ms;   /* listener is paused while now < resume_at_ms */
    uint64_t last_log_ms;    /* time of the last emitted log line */
    unsigned int suppressed; /* log lines skipped since last_log_ms */
    int logged;              /* last_log_ms is valid */
} mochad_listener_backoff;

void mochad_listener_backoff_init(mochad_listener_backoff *backoff);
void mochad_listener_backoff_start(mochad_listener_backoff *backoff, uint64_t now_ms);
int mochad_listener_backoff_active(const mochad_listener_backoff *backoff, uint64_t now_ms);
/* Milliseconds until the listener resumes; -1 when it is not paused. */
int mochad_listener_backoff_timeout_ms(const mochad_listener_backoff *backoff, uint64_t now_ms);
/*
 * Returns nonzero when a log line may be written now. *suppressed receives
 * the number of lines skipped since the last emitted one.
 */
int mochad_listener_backoff_should_log(mochad_listener_backoff *backoff, uint64_t now_ms,
                                       unsigned int *suppressed);

#endif
