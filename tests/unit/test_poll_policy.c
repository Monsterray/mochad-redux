#include <errno.h>
#include <stdio.h>

#include "poll_policy.h"

static int expect(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        return 1;
    }
    return 0;
}

static int test_accept_classes(void) {
    return expect(mochad_accept_errno_class(ECONNABORTED) == MOCHAD_ACCEPT_RETRY_QUIET,
                  "ECONNABORTED should retry quietly") ||
           expect(mochad_accept_errno_class(EINTR) == MOCHAD_ACCEPT_RETRY_QUIET,
                  "EINTR should retry quietly") ||
           expect(mochad_accept_errno_class(EAGAIN) == MOCHAD_ACCEPT_RETRY_QUIET,
                  "EAGAIN should retry quietly") ||
           expect(mochad_accept_errno_class(EMFILE) == MOCHAD_ACCEPT_BACKOFF,
                  "EMFILE should back off") ||
           expect(mochad_accept_errno_class(ENFILE) == MOCHAD_ACCEPT_BACKOFF,
                  "ENFILE should back off") ||
           expect(mochad_accept_errno_class(ENOBUFS) == MOCHAD_ACCEPT_BACKOFF,
                  "ENOBUFS should back off") ||
           expect(mochad_accept_errno_class(ENOMEM) == MOCHAD_ACCEPT_BACKOFF,
                  "ENOMEM should back off") ||
           expect(mochad_accept_errno_class(EBADF) == MOCHAD_ACCEPT_OTHER,
                  "EBADF should be logged, not paused");
}

static int test_read_retry(void) {
    return expect(mochad_read_errno_is_retry(EAGAIN), "EAGAIN read should retry") ||
           expect(mochad_read_errno_is_retry(EWOULDBLOCK), "EWOULDBLOCK read should retry") ||
           expect(mochad_read_errno_is_retry(EINTR), "EINTR read should retry") ||
           expect(!mochad_read_errno_is_retry(ECONNRESET), "ECONNRESET read should disconnect") ||
           expect(!mochad_read_errno_is_retry(EIO), "EIO read should disconnect");
}

static int test_backoff_window(void) {
    mochad_listener_backoff b;

    mochad_listener_backoff_init(&b);
    if (expect(!mochad_listener_backoff_active(&b, 5000), "idle listener must not be paused") ||
        expect(mochad_listener_backoff_timeout_ms(&b, 5000) == -1, "idle listener has no timeout"))
        return 1;

    mochad_listener_backoff_start(&b, 5000);
    return expect(mochad_listener_backoff_active(&b, 5000), "listener should pause at start") ||
           expect(mochad_listener_backoff_timeout_ms(&b, 5400) == 600,
                  "timeout should count down to 1 s") ||
           expect(mochad_listener_backoff_active(&b, 5999), "listener paused until 1 s") ||
           expect(!mochad_listener_backoff_active(&b, 6000), "listener resumes after 1 s") ||
           expect(mochad_listener_backoff_timeout_ms(&b, 6000) == -1,
                  "resumed listener has no timeout");
}

/* A saturated accept loop retries every second; the log must stay bounded. */
static int test_backoff_log_rate_limit(void) {
    mochad_listener_backoff b;
    unsigned int suppressed = 99;
    unsigned int emitted = 0;
    unsigned long total_suppressed = 0;
    uint64_t now;

    mochad_listener_backoff_init(&b);
    for (now = 0; now < 60000; now += 1000) {
        mochad_listener_backoff_start(&b, now);
        if (mochad_listener_backoff_should_log(&b, now, &suppressed)) {
            emitted++;
            total_suppressed += suppressed;
            if (emitted == 1 && expect(suppressed == 0, "first log has nothing suppressed"))
                return 1;
        }
    }
    /* 60 failures in 60 s at one line per 5 s: 12 lines, 48 suppressed. */
    return expect(emitted == 12, "log lines should be limited to one per interval") ||
           expect(total_suppressed + b.suppressed == 48, "suppressed count should add up");
}

int main(void) {
    if (test_accept_classes() || test_read_retry() || test_backoff_window() ||
        test_backoff_log_rate_limit())
        return 1;
    puts("PASS: poll_policy");
    return 0;
}
