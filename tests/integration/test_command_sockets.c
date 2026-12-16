/* Exercise the daemon's real client queues and decoders with no USB device.
 * The linker discards the unused daemon entry point and libusb paths. */
#undef NDEBUG
#include <assert.h>
#define main unused_daemon_main
int unused_daemon_main(int argc, char **argv);
void help(void);
#include "../../src/core/mochad.c"
#undef main

static int attempts, fail_at;
static unsigned char frames[8][8];

int x10_write(unsigned char *buf, size_t len) {
    assert(attempts < 8 && len <= sizeof(frames[0]));
    memcpy(frames[attempts++], buf, len);
    return attempts == fail_at ? -ENODEV : (int)len;
}

int libusb_get_next_timeout(libusb_context *ctx, struct timeval *tv) {
    (void)ctx;
    (void)tv;
    return 0;
}

static void connect_pair(int pair[2], int (*add)(int)) {
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    assert(add(pair[0]) == 0);
}

static void command(int pair[2], const char *lines, int fail) {
    unsigned char input[256];
    size_t len = strlen(lines);

    attempts = 0;
    fail_at = fail;
    assert(len <= sizeof(input));
    assert(send_all(pair[1], lines, len) == (int)len);
    assert(read(pair[0], input, sizeof(input)) == (ssize_t)len);
    cm15a_encode_with_state(pair[0], client_encode_state(pair[0]), input, len);
}

static void flush(int fd, size_t budget) {
    struct client_output_queue *queue = client_output_for_fd(fd);
    assert(queue && flush_client_output(fd, queue, &budget) == 0);
}

/* Compare every byte except the daemon's MM/DD HH:MM:SS prefix. */
static void expect_reply(int peer, const char *body, size_t len, int timestamp) {
    char bytes[256];
    size_t prefix = timestamp ? 15 : 0;
    assert(prefix + len <= sizeof(bytes));
    assert(recv(peer, bytes, prefix + len, MSG_WAITALL) == (ssize_t)(prefix + len));
    assert(memcmp(bytes + prefix, body, len) == 0);
}

static void expect_empty(int peer) {
    char byte;
    assert(recv(peer, &byte, 1, MSG_DONTWAIT) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
}

#define FAILURE "Command failed: controller write failed"
#define REJECT "Invalid command: invalid function"

static void test_native(void) {
    int sender[2], listener[2];
    const char *address = "Tx PL HouseUnit: A1\n";

    connect_pair(sender, add_client);
    connect_pair(listener, add_client);
    command(sender, "rf a1 on\n", 1);
    assert(attempts == 1 && hua_getstatus(0, 0) == 0);
    flush(sender[0], 1024);
    flush(listener[0], 1024);
    expect_reply(sender[1], FAILURE "\n\r", strlen(FAILURE "\n\r"), 1);
    expect_empty(sender[1]);
    expect_empty(listener[1]);

    command(sender, "pl a1 on\n", 2);
    assert(attempts == 2 && hua_getstatus(0, 0) == 0);
    flush(sender[0], 1024);
    flush(listener[0], 1024);
    expect_reply(sender[1], address, strlen(address), 1);
    expect_reply(listener[1], address, strlen(address), 1);
    expect_reply(sender[1], FAILURE "\n\r", strlen(FAILURE "\n\r"), 1);
    expect_empty(sender[1]);
    expect_empty(listener[1]);

    command(sender, "rf a1 on\n", 0);
    flush(sender[0], 1024);
    flush(listener[0], 1024);
    const char *rf = "Tx RF HouseUnit: A1 Func: On\n";
    expect_reply(sender[1], rf, strlen(rf), 1);
    expect_reply(listener[1], rf, strlen(rf), 1);

    command(sender, "pl a dim 5\n", 0);
    assert(attempts == 1 && memcmp(frames[0], "\x06\x64\x2e", 3) == 0);
    flush(sender[0], 1024);
    const char *dim = "Tx PL House: A Func: Dim(5)\n";
    expect_reply(sender[1], dim, strlen(dim), 1);

    command(sender, "pl b3\npl b4\npl b on\n", 0);
    assert(attempts == 3);
    assert(memcmp(frames[0], "\x04\xe2", 2) == 0);
    assert(memcmp(frames[1], "\x04\xea", 2) == 0);
    assert(memcmp(frames[2], "\x06\xe2", 2) == 0);
    assert(hua_getstatus(1, 2) == '1' && hua_getstatus(1, 3) == '1');
    assert(hua_getstatus(1, 4) == 0);
    flush(sender[0], 1024);
    expect_reply(sender[1], "Tx PL HouseUnit: B3\n", strlen(address), 1);
    expect_reply(sender[1], "Tx PL HouseUnit: B4\n", strlen(address), 1);
    expect_reply(sender[1], "Tx PL House: B Func: On\n", strlen("Tx PL House: B Func: On\n"), 1);
    expect_empty(sender[1]);
    command(sender, "pl b5 bogus\npl b off\n", 0);
    assert(attempts == 1 && hua_getstatus(1, 4) == 0);
    assert(hua_getstatus(1, 2) == '0' && hua_getstatus(1, 3) == '0');
    del_client(sender[0]);
    del_client(listener[0]);
    close(sender[1]);
    close(listener[1]);
}

static void test_openremote(const char *lines, int fail, int count, const char *reply) {
    int pair[2];
    struct pollfd client;
    char byte;

    connect_pair(pair, add_or20client);
    command(pair, lines, fail);
    assert(attempts == count);
    assert(copy_clients(&client) == 1 && client.events == POLLOUT);
    assert(poll(&client, 1, 100) == 1 && client.revents == POLLOUT);
    flush(pair[0], 1);
    assert(copy_clients(&client) == 1 && client.events == POLLOUT);
    flush(pair[0], 1024);
    expect_reply(pair[1], reply, strlen(reply), strchr(reply, ':') != NULL);
    assert(read(pair[1], &byte, 1) == 0);
    close(pair[1]);
}

static void test_drain_deadline(void) {
    int pair[2];
    struct pollfd client;

    connect_pair(pair, add_or20client);
    command(pair, "rf a1 on\n", 0);
    assert(copy_clients(&client) == 1);
    int timeout = combined_poll_timeout_ms(-1);
    assert(timeout >= 0 && timeout <= CLIENT_STALLED_TIMEOUT_SECONDS * 1000);
    client_output_for_fd(pair[0])->close_at_ms = monotonic_ms();
    disconnect_stalled_clients(time(NULL));
    assert(Nor20Clients == 0);
    close(pair[1]);
}

static void test_xml(void) {
    int pair[2];

    connect_pair(pair, add_xmlclient);
    command(pair, "rf a1 bogus\nrf a1 on\n", 1);
    flush(pair[0], 1024);
    expect_reply(pair[1], REJECT, sizeof(REJECT), 1);
    expect_reply(pair[1], FAILURE, sizeof(FAILURE), 1);
    expect_empty(pair[1]);
    del_client(pair[0]);
    close(pair[1]);
}

int main(void) {
    alarm(5);
    dbprintf_set_enabled(0);
    RfToPl16 = 0;
    init_client();
    hua_sec_init();
    test_native();
    test_openremote("rf a1 on\n", 0, 1, "ok\n\r");
    test_openremote("bogus\n", 0, 0, "Invalid command: unknown command\n\r");
    test_openremote("rf a1 bogus\n", 0, 0, REJECT "\n\r");
    test_openremote("getstatus a1\n", 0, 0, "on\n\r");
    test_openremote("rftorf 0\n", 0, 0, "ok\n\r");
    test_openremote("rftopl a extra\n", 0, 0, "Invalid command: unexpected argument\n\r");
    test_openremote("pl a1\n", 0, 1, "ok\n\r");
    test_openremote("rfsec 0x10 arm\n", 1, 1, FAILURE "\n\r");
    test_openremote("rfcam a camup\n", 1, 1, FAILURE "\n\r");
    test_openremote("pt 01 02\n", 1, 1, FAILURE "\n\r");
    test_openremote("rf a1 on\n", 1, 1, FAILURE "\n\r");
    test_openremote("pl a1 on\n", 2, 2, FAILURE "\n\r");
    test_openremote("rf a1 on\nrf a2 on\n", 0, 1, "ok\n\r");
    test_drain_deadline();
    test_xml();
    puts("PASS: command sockets");
    return 0;
}
