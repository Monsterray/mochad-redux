/*
 * Copyright 2010-2011 Brian Uechi <buasst@gmail.com>
 *
 * This file is part of mochad.
 *
 * mochad is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * mochad is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with mochad.  If not, see <http://www.gnu.org/licenses/>.
 */

/*
 * TCP gateway to X10 CM15A X10 RF and PL controller and CM19A RF controller.
 * Decode data from CM15A/CM19A ignoring macros and timers. This driver treats
 * the CM15A as a transceiver. The CM15A macros, timers, and real-time clock
 * (RTC) are ignored. In fact, the CM15A memory should be cleared using
 * ActiveHome Pro (AHP) before using the CM15A is with this driver. Batteries
 * are not necessary because the RTC is not used. The CM15A RF to PL converter
 * should be disabled for all house codes using AHP.  The CM19A does not
 * supports macros, timers, or RTC so it can be used as-is.
 */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#include <limits.h>

/* Every OS-dependent header - syslog, poll, sockets, signals, ioctl, and the
 * macOS posix_spawn/dyld pieces mochad_detach_background_macos() needs -- plus
 * the MSG_NOSIGNAL fallback -- live in one auditable place. See
 * src/core/platform.h.
 */
#include "platform.h"

/* Multiple On-line Controllers Home Automation Daemon */
#define DAEMON_NAME "mochad"

#define LEVEL LOG_INFO // was originally LOG_EMERG

#include "config.h"
#include "diagnostics.h"
#include "global.h"
#include "encode.h"
#include "poll_policy.h"
#include "socket_io.h"
#include "transport_evidence.h"
#include "usb_endpoint_selection.h"
#include "usb_recovery.h"
#include "version.h"
#include "x10_write.h"

#define MAXCLISOCKETS (32)
#define MAXSOCKETS (1 + MAXCLISOCKETS)
/* first socket=listen socket, 32 client sockets */
#define CLIENT_OUTPUT_QUEUE_SIZE (16U * 1024U)
#define CLIENT_WRITE_BUDGET_PER_LOOP (64U * 1024U)
#define CLIENT_STALLED_TIMEOUT_SECONDS (30)
#define X10_VENDOR_ID 0x0bc7

static struct pollfd *Pollfds = NULL;
static nfds_t PollfdCapacity = 0;

/* Client sockets */
static struct pollfd Clientsocks[MAXCLISOCKETS];
static struct pollfd Clientxmlsocks[MAXCLISOCKETS];
static struct pollfd Clientor20socks[MAXCLISOCKETS];
static cm15a_encode_state_t Clientstates[MAXCLISOCKETS];
static cm15a_encode_state_t Clientxmlstates[MAXCLISOCKETS];
static cm15a_encode_state_t Clientor20states[MAXCLISOCKETS];
static unsigned int Clientids[MAXCLISOCKETS];
static unsigned int Clientxmlids[MAXCLISOCKETS];
static unsigned int Clientor20ids[MAXCLISOCKETS];
static mochad_client_activity Clientactivity[MAXCLISOCKETS];
static mochad_client_activity Clientxmlactivity[MAXCLISOCKETS];
static mochad_client_activity Clientor20activity[MAXCLISOCKETS];
struct client_output_queue {
    unsigned char data[CLIENT_OUTPUT_QUEUE_SIZE];
    size_t head;
    size_t len;
    time_t stalled_since;
    uint64_t close_at_ms;
};
static struct client_output_queue Clientoutputs[MAXCLISOCKETS];
static struct client_output_queue Clientxmloutputs[MAXCLISOCKETS];
static struct client_output_queue Clientor20outputs[MAXCLISOCKETS];

static size_t NClients;     /* # of valid entries in Clientsocks     */
static size_t NxmlClients;  /* # of valid entries in Clientxmlsocks  */
static size_t Nor20Clients; /* # of valid entries in Clientor20socks */
static unsigned int NextClientId = 1;
static time_t StartTime = 0;

#define BindAddress (MochadConfig.bind_address)
#define ServerPort (MochadConfig.server_port)
#define XmlPort (MochadConfig.xml_port)
#define OpenRemotePort (MochadConfig.openremote_port)
#define XmlEnabled (MochadConfig.xml_enabled)
#define OpenRemoteEnabled (MochadConfig.openremote_enabled)

/**** USB usblib 1.0 ****/

#include <libusb-1.0/libusb.h>
#if defined(LIBUSB_API_VERSION) && LIBUSB_API_VERSION >= 0x01000102
#define MOCHAD_HAVE_LIBUSB_HOTPLUG 1
#endif
uint8_t InEndpoint, OutEndpoint;

static libusb_context *UsbCtx = NULL;
static struct libusb_device_handle *Devh = NULL;
static struct libusb_transfer *IntrOut_transfer = NULL;
static struct libusb_transfer *IntrIn_transfer = NULL;
/* libusb transfer pointers remain allocated while callbacks are pending. */
static int IntrOut_submitted = 0;
static int IntrOut_canceling = 0;
static int IntrOut_completed = 1;
static int IntrIn_submitted = 0;
static int IntrIn_canceling = 0;
static int X10_ack_received = 0;
static int X10_ack_timed_out = 0;
static unsigned long UsbOutCompletedCount = 0;
static unsigned long UsbAckReceivedCount = 0;
static unsigned long UsbAckTimeoutCount = 0;
static unsigned long UsbUnexpectedOneByteCount = 0;
static mochad_usb_recovery UsbRecovery;
static int ClearHaltOnRelease = 0;
static uint16_t ActiveProductId = 0;
static int UsbDetachStarted = 0;
static uint64_t UsbDetachDeadlineMs = 0;
static int UsbDetachStallLogged = 0;
/* libusb owns the authoritative pollfd set and can change it at runtime. */
static struct pollfd *UsbPollfds = NULL;
static nfds_t NUsbPollfds = 0;
static nfds_t UsbPollfdCapacity = 0;
static int UsbPollfdError = 0;
#ifdef MOCHAD_HAVE_LIBUSB_HOTPLUG
static libusb_hotplug_callback_handle HotplugHandle;
static int HotplugRegistered = 0;
#endif

static unsigned char IntrOutBuf[8];
static unsigned char IntrInBuf[8];

extern int raw_data;

int del_client(int fd);
static int queue_client_bytes(int fd, const void *buffer, size_t length);
static int set_fd_nonblocking(int fd);
static uint64_t monotonic_ms(void);

static void client_output_init(struct client_output_queue *queue) {
    queue->close_at_ms = 0;
    queue->head = 0;
    queue->len = 0;
    queue->stalled_since = 0;
}

static size_t client_output_space(const struct client_output_queue *queue) {
    return sizeof(queue->data) - queue->len;
}

static int client_output_enqueue(struct client_output_queue *queue, const void *buffer,
                                 size_t length) {
    const unsigned char *src = buffer;
    size_t tail;
    size_t first;

    if (length > client_output_space(queue))
        return -ENOBUFS;

    tail = (queue->head + queue->len) % sizeof(queue->data);
    first = sizeof(queue->data) - tail;
    if (first > length)
        first = length;
    memcpy(queue->data + tail, src, first);
    if (first < length)
        memcpy(queue->data, src + first, length - first);
    queue->len += length;
    return 0;
}

static size_t client_output_peek(const struct client_output_queue *queue,
                                 const unsigned char **buffer) {
    size_t available;

    if (queue->len == 0) {
        *buffer = NULL;
        return 0;
    }

    *buffer = queue->data + queue->head;
    available = sizeof(queue->data) - queue->head;
    if (available > queue->len)
        available = queue->len;
    return available;
}

static void client_output_consume(struct client_output_queue *queue, size_t length) {
    if (length >= queue->len) {
        client_output_init(queue);
        return;
    }

    queue->head = (queue->head + length) % sizeof(queue->data);
    queue->len -= length;
    if (queue->len == 0)
        queue->stalled_since = 0;
}

static int format_bounded(char *buffer, size_t buffer_len, const char *fmt, va_list args) {
    int written;

    if (buffer_len == 0) {
        errno = EINVAL;
        return -1;
    }

    written = vsnprintf(buffer, buffer_len, fmt, args);
    if (written < 0)
        return -1;

    if ((size_t)written >= buffer_len)
        return (int)buffer_len - 1;

    return written;
}

/*
 * Like printf but print to socket without date/time stamp.
 * Used to send back result of getstatus command.
 */
int statusprintf(int fd, const char *fmt, ...) {
    va_list args;
    char buf[1024];
    int buflen;

    va_start(args, fmt);
    buflen = format_bounded(buf, sizeof(buf), fmt, args);
    va_end(args);

    if (buflen < 0)
        return -1;

    return queue_client_bytes(fd, buf, (size_t)buflen);
}

static unsigned long uptime_seconds(void) {
    time_t now;

    if (StartTime == 0)
        return 0;

    now = time(NULL);
    if (now < StartTime)
        return 0;

    return (unsigned long)(now - StartTime);
}

static const char *controller_model(void) {
    if (!Devh || !mochad_usb_recovery_ready(&UsbRecovery))
        return "none";

    return Cm19a ? "CM19A" : "CM15A";
}

static int usb_connected(void) { return Devh != NULL && mochad_usb_recovery_ready(&UsbRecovery); }

static int endpoints_ready(void) {
    return mochad_usb_recovery_ready(&UsbRecovery) && InEndpoint != 0 && OutEndpoint != 0;
}

static int transfers_ready(void) {
    return mochad_usb_recovery_ready(&UsbRecovery) && IntrIn_transfer != NULL &&
           IntrOut_transfer != NULL && IntrIn_submitted && !IntrIn_canceling && !IntrOut_canceling;
}

static void maybe_finish_x10_transmit(void) {
    if (!IntrOut_completed)
        return;

    /*
     * CM19A is RF-only and does not provide the same powerline transmit ACK
     * behavior as CM15A. Once libusb reports that the interrupt OUT transfer
     * completed, release the next queued RF write immediately so rapid
     * commands are not artificially paced by the ACK timeout.
     */
    if (Cm19a) {
        mochad_transport_evidence_attempt_terminal("succeeded", "usb_completed_ack_not_applicable");
        X10_ack_received = 0;
        X10_ack_timed_out = 0;
        send_next_x10out();
        return;
    }

    if (!X10_ack_received && !X10_ack_timed_out)
        return;

    if (X10_ack_timed_out)
        mochad_transport_evidence_attempt_terminal("unknown", "ack_timeout");
    else
        mochad_transport_evidence_attempt_terminal("succeeded", "controller_ack");
    X10_ack_received = 0;
    X10_ack_timed_out = 0;
    send_next_x10out();
}

static void fill_diag_runtime(mochad_diag_runtime *runtime) {
    runtime->uptime_seconds = uptime_seconds();
    runtime->usb_connected = usb_connected();
    runtime->usb_recovering =
        UsbRecovery.state != MOCHAD_USB_READY && UsbRecovery.state != MOCHAD_USB_DISCONNECTED;
    runtime->controller = controller_model();
    runtime->endpoints_ready = endpoints_ready();
    runtime->transfers_ready = transfers_ready();
    runtime->clients_main = (unsigned long)NClients;
    runtime->clients_xml = (unsigned long)NxmlClients;
    runtime->clients_openremote = (unsigned long)Nor20Clients;
    runtime->usb_out_completed = UsbOutCompletedCount;
    runtime->usb_ack_received = UsbAckReceivedCount;
    runtime->usb_ack_timeout = UsbAckTimeoutCount;
    runtime->usb_unexpected_one_byte = UsbUnexpectedOneByteCount;
    runtime->max_clients = MAXCLISOCKETS;
    runtime->next_client_id = NextClientId;
    runtime->config = &MochadConfig;
}

static int send_diag_json(int fd, int result, const char *json) {
    if (result < 0)
        return statusprintf(fd, "{\"ok\":false,\"error\":\"diagnostic output too large\"}\n");

    return statusprintf(fd, "%s\n", json);
}

int mochad_diag_hello(int fd) {
    char json[1024];

    return send_diag_json(fd, mochad_diag_json_hello(json, sizeof(json), MOCHAD_UPSTREAM_BASE),
                          json);
}

int mochad_diag_capabilities(int fd) {
    char json[1024];

    return send_diag_json(
        fd, mochad_diag_json_capabilities(json, sizeof(json), MochadConfig.raw_data), json);
}

int mochad_diag_health(int fd) {
    char json[1024];
    mochad_diag_runtime runtime;

    fill_diag_runtime(&runtime);
    return send_diag_json(
        fd, mochad_diag_json_health(json, sizeof(json), MOCHAD_UPSTREAM_BASE, &runtime), json);
}

int mochad_diag_clients(int fd) {
    char json[1024];
    mochad_diag_runtime runtime;

    fill_diag_runtime(&runtime);
    return send_diag_json(fd, mochad_diag_json_clients(json, sizeof(json), &runtime), json);
}

int mochad_diag_config(int fd) {
    char json[1024];

    return send_diag_json(fd, mochad_diag_json_config(json, sizeof(json), &MochadConfig), json);
}

int mochad_diag_version(int fd) {
    char json[1024];

    return send_diag_json(fd, mochad_diag_json_version(json, sizeof(json), MOCHAD_UPSTREAM_BASE),
                          json);
}

int mochad_diag_evidence(int fd) {
    char json[CLIENT_OUTPUT_QUEUE_SIZE];
    int result;

    result = mochad_transport_evidence_json(json, sizeof(json) - 1);
    if (result < 0)
        return statusprintf(fd, "{\"ok\":false,\"error\":\"diagnostic output too large\"}\n");

    json[result++] = '\n';
    return queue_client_bytes(fd, json, (size_t)result);
}

static int xmlclient(int fd) {
    int i;
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (fd == Clientxmlsocks[i].fd)
            return 1;
    }
    return 0;
}

int or20client(int fd) {
    for (int i = 0; i < MAXCLISOCKETS; i++) {
        if (fd >= 0 && Clientor20socks[i].fd == fd)
            return 1;
    }
    return 0;
}

/*
 * Like printf but prefix each line with date/time stamp.
 * If fd == -1, send to all socket clients else send only to fd.
 */
int sockprintf(int fd, const char *fmt, ...) {
    va_list args;
    char buf[1024];
    char *aLine;
    size_t prefix_len;
    size_t buflen;
    time_t now;
    struct tm local_tm;
    int i;
    int bytesOut;
    int body_len;

    aLine = buf;
    now = time(NULL);
    prefix_len = strftime(aLine, sizeof(buf), "%m/%d %T ", localtime_r(&now, &local_tm));
    if (prefix_len == 0) {
        errno = EOVERFLOW;
        return -1;
    }

    va_start(args, fmt);
    body_len = format_bounded(aLine + prefix_len, sizeof(buf) - prefix_len, fmt, args);
    va_end(args);

    if (body_len < 0)
        return -1;

    buflen = prefix_len + (size_t)body_len;
    if (fd != -1) {
        if (xmlclient(fd)) {
            /* Legacy replies can end in LF CR as well as a single LF. */
            if (buflen >= 2 && aLine[buflen - 2] == '\n' && aLine[buflen - 1] == '\r')
                buflen--;
            if (buflen > 0 && aLine[buflen - 1] == '\n')
                aLine[buflen - 1] = '\0';
        }
        return queue_client_bytes(fd, aLine, buflen);
    }

    /* Send to all socket clients */
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if ((fd = Clientsocks[i].fd) > 0) {
            dbprintf("%s i %d fd %d\n", __func__, i, fd);
            bytesOut = queue_client_bytes(fd, aLine, buflen);
            dbprintf("bytesOut %d\n", bytesOut);
            if (bytesOut != (int)buflen)
                dbprintf("%s: %d/%d\n", __func__, bytesOut, errno);
        }
    }
    /* Replace trailing newline with NUL if present.
     * This assumes newline only at end of buffer.
     */
    if (buflen > 0 && aLine[buflen - 1] == '\n') {
        aLine[buflen - 1] = '\0';
    }
    /* Send to all xml socket clients */
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if ((fd = Clientxmlsocks[i].fd) > 0) {
            dbprintf("%s i %d fd %d\n", __func__, i, fd);
            /* NOTE: Send xml including trailing NUL '\0' */
            bytesOut = queue_client_bytes(fd, aLine, buflen);
            dbprintf("bytesOut %d\n", bytesOut);
            if (bytesOut != (int)buflen)
                dbprintf("%s: %d/%d\n", __func__, bytesOut, errno);
        }
    }
    return (int)buflen;
}

static void _hexdump(void *p, size_t len, char *outbuf, size_t outlen) {
    unsigned char *ptr = (unsigned char *)p;
    size_t l, used = 0;

    if (outlen == 0)
        return;
    outbuf[0] = '\0';
    if (len == 0)
        return;
    if (len > ((outlen - 1) / 3))
        l = (outlen - 1) / 3;
    else
        l = len;
    while (l--) {
        snprintf(outbuf + used, outlen - used, "%02X ", *ptr++);
        used += 3;
    }
}

void hexdump(void *p, size_t len) {
    char buf[(3 * 100) + 1];

    if (len == 0)
        return;

    _hexdump(p, len, buf, sizeof(buf));
    syslog(LOG_DEBUG, "[USB] raw bytes=%s", buf);
}

void sockhexdump(int fd, void *p, size_t len) {
    char buf[(3 * 100) + 1];

    _hexdump(p, len, buf, sizeof(buf));
    sockprintf(fd, "%s\n", buf);
}

// Output Raw data with header for parsing by misterhouse
void mh_sockhexdump(int fd, void *p, size_t len) {
    char buf[(3 * 100) + 1];

    _hexdump(p, len, buf, sizeof(buf));
    sockprintf(fd, "Raw data received: %s\n", buf);
}

static volatile sig_atomic_t Do_exit = 0;
static volatile sig_atomic_t Exit_signal = 0;
static int Reattach = 0;

static unsigned int next_client_id(void) {
    if (NextClientId == 0)
        NextClientId = 1;
    return NextClientId++;
}

static void init_client(void) {
    int i;

    for (i = 0; i < MAXCLISOCKETS; i++) {
        Clientsocks[i].fd = Clientxmlsocks[i].fd = Clientor20socks[i].fd = -1;
        Clientids[i] = Clientxmlids[i] = Clientor20ids[i] = 0;
        cm15a_encode_state_init(&Clientstates[i]);
        cm15a_encode_state_init(&Clientxmlstates[i]);
        cm15a_encode_state_init(&Clientor20states[i]);
        client_output_init(&Clientoutputs[i]);
        client_output_init(&Clientxmloutputs[i]);
        client_output_init(&Clientor20outputs[i]);
    }
    NClients = NxmlClients = Nor20Clients = 0;
}

/* Add new socket client */
static int add_client(int fd) {
    int i;

    dbprintf("add_client(%d)\n", fd);
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd == -1) {
            if (set_fd_nonblocking(fd) < 0) {
                syslog(LOG_INFO,
                       "[CLIENT] failed to set nonblocking mode type=main fd=%d errno=%d error=%s",
                       fd, errno, strerror(errno));
                return -1;
            }
            Clientsocks[i].fd = fd;
            Clientsocks[i].events = POLLIN;
            Clientsocks[i].revents = 0;
            Clientids[i] = next_client_id();
            Clientactivity[i] = (mochad_client_activity){monotonic_ms(), 0, 0};
            cm15a_encode_state_init(&Clientstates[i]);
            client_output_init(&Clientoutputs[i]);
            NClients++;
            dbprintf("add_client: i %d NClients %d\n", i, NClients);
            syslog(LOG_DEBUG, "[CLIENT] client id=%u connected type=main fd=%d", Clientids[i], fd);
            return 0;
        }
    }
    dbprintf("max clients exceeded %d\n", i);
    syslog(LOG_INFO, "[CLIENT] rejected main client fd=%d: maximum clients reached", fd);
    return -1;
}

/* Add new flashxml socket client */
static int add_xmlclient(int fd) {
    int i;

    dbprintf("add_xmlclient(%d)\n", fd);
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientxmlsocks[i].fd == -1) {
            if (set_fd_nonblocking(fd) < 0) {
                syslog(LOG_INFO,
                       "[CLIENT] failed to set nonblocking mode type=xml fd=%d errno=%d error=%s",
                       fd, errno, strerror(errno));
                return -1;
            }
            Clientxmlsocks[i].fd = fd;
            Clientxmlsocks[i].events = POLLIN;
            Clientxmlsocks[i].revents = 0;
            Clientxmlids[i] = next_client_id();
            Clientxmlactivity[i] = (mochad_client_activity){monotonic_ms(), 0, 0};
            cm15a_encode_state_init(&Clientxmlstates[i]);
            client_output_init(&Clientxmloutputs[i]);
            NxmlClients++;
            dbprintf("add_xmlclient: i %d NxmlClients %d\n", i, NxmlClients);
            syslog(LOG_DEBUG, "[CLIENT] client id=%u connected type=xml fd=%d", Clientxmlids[i],
                   fd);
            return 0;
        }
    }
    dbprintf("max XML clients exceeded %d\n", i);
    syslog(LOG_INFO, "[CLIENT] rejected XML client fd=%d: maximum clients reached", fd);
    return -1;
}

/* Add new or20 socket client */
static int add_or20client(int fd) {
    int i;

    dbprintf("add_or20client(%d)\n", fd);
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientor20socks[i].fd == -1) {
            if (set_fd_nonblocking(fd) < 0) {
                syslog(LOG_INFO,
                       "[CLIENT] failed to set nonblocking mode type=openremote fd=%d errno=%d "
                       "error=%s",
                       fd, errno, strerror(errno));
                return -1;
            }
            Clientor20socks[i].fd = fd;
            Clientor20socks[i].events = POLLIN;
            Clientor20socks[i].revents = 0;
            Clientor20ids[i] = next_client_id();
            Clientor20activity[i] = (mochad_client_activity){monotonic_ms(), 0, 0};
            cm15a_encode_state_init(&Clientor20states[i]);
            client_output_init(&Clientor20outputs[i]);
            Nor20Clients++;
            dbprintf("add_or20client: i %d Nor20Clients %d\n", i, Nor20Clients);
            syslog(LOG_DEBUG, "[CLIENT] client id=%u connected type=openremote fd=%d",
                   Clientor20ids[i], fd);
            return 0;
        }
    }
    dbprintf("max OR20 clients exceeded %d\n", i);
    syslog(LOG_INFO, "[CLIENT] rejected OpenRemote client fd=%d: maximum clients reached", fd);
    return -1;
}

static cm15a_encode_state_t *client_encode_state(int fd) {
    int i;

    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd == fd)
            return &Clientstates[i];
        if (Clientxmlsocks[i].fd == fd)
            return &Clientxmlstates[i];
        if (Clientor20socks[i].fd == fd)
            return &Clientor20states[i];
    }
    return NULL;
}

static unsigned int client_id_for_fd(int fd) {
    int i;

    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd == fd)
            return Clientids[i];
        if (Clientxmlsocks[i].fd == fd)
            return Clientxmlids[i];
        if (Clientor20socks[i].fd == fd)
            return Clientor20ids[i];
    }
    return 0;
}

static void record_client_input(int fd, size_t bytes, int non_diagnostic) {
    int i;
    mochad_client_activity *activity = NULL;
    const char *type = NULL;

    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd == fd) {
            activity = &Clientactivity[i];
            type = "main";
        } else if (Clientxmlsocks[i].fd == fd) {
            activity = &Clientxmlactivity[i];
            type = "xml";
        } else if (Clientor20socks[i].fd == fd) {
            activity = &Clientor20activity[i];
            type = "openremote";
        }
        if (activity != NULL) {
            if (mochad_client_input_needs_announce(activity, non_diagnostic, monotonic_ms())) {
                syslog(LOG_NOTICE, "[CLIENT] client id=%u active type=%s fd=%d",
                       client_id_for_fd(fd), type, fd);
                activity->announced = 1;
            }
            activity->received_bytes += bytes;
            return;
        }
    }
}

void announce_client_command(int fd) {
    if (fd >= 0)
        record_client_input(fd, 0, 1);
}

static struct client_output_queue *client_output_for_fd(int fd) {
    int i;

    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd == fd)
            return &Clientoutputs[i];
        if (Clientxmlsocks[i].fd == fd)
            return &Clientxmloutputs[i];
        if (Clientor20socks[i].fd == fd)
            return &Clientor20outputs[i];
    }
    return NULL;
}

static int set_fd_nonblocking(int fd) {
    int flags;

    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return -1;
    return 0;
}

static int queue_client_bytes(int fd, const void *buffer, size_t length) {
    struct client_output_queue *queue;
    int r;

    if (length == 0)
        return 0;

    queue = client_output_for_fd(fd);
    if (queue == NULL) {
        return send_all(fd, buffer, length);
    }

    r = client_output_enqueue(queue, buffer, length);
    if (r < 0) {
        syslog(LOG_INFO,
               "[CLIENT] output queue overflow client_id=%u fd=%d bytes=%lu capacity=%lu; "
               "disconnecting slow client",
               client_id_for_fd(fd), fd, (unsigned long)length, (unsigned long)sizeof(queue->data));
        del_client(fd);
        return -1;
    }
    return (int)length;
}

static int flush_client_output(int fd, struct client_output_queue *queue, size_t *write_budget) {
    int close_after_flush = queue->close_at_ms != 0;

    while (queue->len > 0 && *write_budget > 0) {
        const unsigned char *chunk;
        size_t available;
        size_t wanted;
        ssize_t written;

        available = client_output_peek(queue, &chunk);
        wanted = available;
        if (wanted > *write_budget)
            wanted = *write_budget;

        /* MSG_NOSIGNAL: a client that closes its socket between queueing and
         * this flush would otherwise raise SIGPIPE, whose default disposition
         * terminates the daemon and drops every other client. The flag does
         * not exist on macOS or the BSDs; mochad_ignore_sigpipe() covers those.
         */
        written = send(fd, chunk, wanted, MSG_NOSIGNAL);
        if (written < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (queue->stalled_since == 0)
                    queue->stalled_since = time(NULL);
                return 0;
            }
            syslog(LOG_INFO,
                   "[CLIENT] write failed client_id=%u fd=%d errno=%d error=%s; disconnecting",
                   client_id_for_fd(fd), fd, errno, strerror(errno));
            del_client(fd);
            return -1;
        }
        if (written == 0) {
            if (queue->stalled_since == 0)
                queue->stalled_since = time(NULL);
            return 0;
        }

        queue->stalled_since = 0;
        client_output_consume(queue, (size_t)written);
        *write_budget -= (size_t)written;
    }

    if (close_after_flush && queue->len == 0)
        del_client(fd);
    return 0;
}

static void disconnect_stalled_clients(time_t now) {
    uint64_t now_ms = monotonic_ms();
    int i;

    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd != -1 && Clientoutputs[i].len > 0 &&
            Clientoutputs[i].stalled_since != 0 &&
            now - Clientoutputs[i].stalled_since >= CLIENT_STALLED_TIMEOUT_SECONDS) {
            syslog(LOG_INFO,
                   "[CLIENT] output stalled client_id=%u type=main fd=%d seconds=%d; disconnecting",
                   Clientids[i], Clientsocks[i].fd, CLIENT_STALLED_TIMEOUT_SECONDS);
            del_client(Clientsocks[i].fd);
        }
        if (Clientxmlsocks[i].fd != -1 && Clientxmloutputs[i].len > 0 &&
            Clientxmloutputs[i].stalled_since != 0 &&
            now - Clientxmloutputs[i].stalled_since >= CLIENT_STALLED_TIMEOUT_SECONDS) {
            syslog(LOG_INFO,
                   "[CLIENT] output stalled client_id=%u type=xml fd=%d seconds=%d; disconnecting",
                   Clientxmlids[i], Clientxmlsocks[i].fd, CLIENT_STALLED_TIMEOUT_SECONDS);
            del_client(Clientxmlsocks[i].fd);
        }
        if (Clientor20socks[i].fd != -1 && Clientor20outputs[i].close_at_ms != 0 &&
            now_ms >= Clientor20outputs[i].close_at_ms) {
            syslog(LOG_INFO,
                   "[CLIENT] output stalled client_id=%u type=openremote fd=%d seconds=%d; "
                   "disconnecting",
                   Clientor20ids[i], Clientor20socks[i].fd, CLIENT_STALLED_TIMEOUT_SECONDS);
            del_client(Clientor20socks[i].fd);
        }
    }
}

static mochad_listener_backoff MainBackoff;
static mochad_listener_backoff XmlBackoff;
static mochad_listener_backoff Or20Backoff;

/*
 * Accept one connection and hand it to add_fn. Resource exhaustion (EMFILE and
 * similar) pauses the listener so a pending connection cannot spin the poll
 * loop; the log is rate-limited while it lasts. ECONNABORTED, EINTR and
 * EAGAIN are routine and only retried on the next poll.
 */
static void accept_client(const char *name, int listen_fd, mochad_listener_backoff *backoff,
                          int (*add_fn)(int)) {
    struct sockaddr_storage cliaddr;
    socklen_t clilen = sizeof(cliaddr);
    int fd = accept(listen_fd, (struct sockaddr *)&cliaddr, &clilen);

    if (fd >= 0) {
        dbprintf("%s accept fd %d\n", name, fd);
        if (add_fn(fd) < 0)
            close(fd);
        return;
    }

    {
        /* errno is meaningful only when accept() fails. */
        int err = errno;
        uint64_t now_ms = monotonic_ms();
        unsigned int suppressed = 0;
        mochad_accept_class kind = mochad_accept_errno_class(err);

        dbprintf("%s accept failed errno %d\n", name, err);
        if (kind == MOCHAD_ACCEPT_RETRY_QUIET)
            return;
        if (kind == MOCHAD_ACCEPT_BACKOFF)
            mochad_listener_backoff_start(backoff, now_ms);
        if (mochad_listener_backoff_should_log(backoff, now_ms, &suppressed)) {
            syslog(kind == MOCHAD_ACCEPT_BACKOFF ? LOG_WARNING : LOG_INFO,
                   "[CLIENT] accept failed type=%s errno=%d error=%s%s suppressed=%u", name, err,
                   strerror(err), kind == MOCHAD_ACCEPT_BACKOFF ? "; listener paused 1s" : "",
                   suppressed);
        }
    }
}

/* Delete socket client */
int del_client(int fd) {
    int i;

    dbprintf("del_client(%d)\n", fd);
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd == fd) {
            syslog(mochad_client_disconnect_log_level(&Clientactivity[i], monotonic_ms()),
                   "[CLIENT] client id=%u disconnected type=main fd=%d", Clientids[i], fd);
            shutdown(fd, SHUT_RDWR);
            close(fd);
            Clientsocks[i].fd = -1;
            Clientids[i] = 0;
            cm15a_encode_state_init(&Clientstates[i]);
            client_output_init(&Clientoutputs[i]);
            NClients--;
            dbprintf("del_client: i %d NClients %d\n", i, NClients);
            return 0;
        }
        if (Clientxmlsocks[i].fd == fd) {
            syslog(mochad_client_disconnect_log_level(&Clientxmlactivity[i], monotonic_ms()),
                   "[CLIENT] client id=%u disconnected type=xml fd=%d", Clientxmlids[i], fd);
            shutdown(fd, SHUT_RDWR);
            close(fd);
            Clientxmlsocks[i].fd = -1;
            Clientxmlids[i] = 0;
            cm15a_encode_state_init(&Clientxmlstates[i]);
            client_output_init(&Clientxmloutputs[i]);
            NxmlClients--;
            dbprintf("del_client: i %d NxmlClients %d\n", i, NxmlClients);
            return 0;
        }
        if (Clientor20socks[i].fd == fd) {
            syslog(mochad_client_disconnect_log_level(&Clientor20activity[i], monotonic_ms()),
                   "[CLIENT] client id=%u disconnected type=openremote fd=%d", Clientor20ids[i],
                   fd);
            shutdown(fd, SHUT_RDWR);
            close(fd);
            Clientor20socks[i].fd = -1;
            Clientor20ids[i] = 0;
            cm15a_encode_state_init(&Clientor20states[i]);
            client_output_init(&Clientor20outputs[i]);
            Nor20Clients--;
            dbprintf("del_client: i %d Nor20Clients %d\n", i, Nor20Clients);
            return 0;
        }
    }
    dbprintf("del_client:fd not found %d\n", fd);
    return -1;
}

/*
 * Client ids as they were when the poll set was built, one per client entry.
 * A client closed and replaced during one loop iteration can reuse the same
 * fd number; comparing ids keeps stale revents from reaching the new client.
 */
static unsigned int PollClientIds[3 * MAXCLISOCKETS];

/* Copy socket client records to array */
static int copy_clients(struct pollfd *Clients) {
    int i;
    unsigned int *ids = PollClientIds;

    dbprintf("copy_clients\n");
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if (Clientsocks[i].fd != -1) {
            Clientsocks[i].events = POLLIN | (Clientoutputs[i].len > 0 ? POLLOUT : 0);
            *ids++ = Clientids[i];
            *Clients++ = Clientsocks[i];
        }
        if (Clientxmlsocks[i].fd != -1) {
            Clientxmlsocks[i].events = POLLIN | (Clientxmloutputs[i].len > 0 ? POLLOUT : 0);
            *ids++ = Clientxmlids[i];
            *Clients++ = Clientxmlsocks[i];
        }
        if (Clientor20socks[i].fd != -1) {
            struct pollfd *entry = Clients;
            Clientor20socks[i].events = POLLIN | (Clientor20outputs[i].len > 0 ? POLLOUT : 0);
            *ids++ = Clientor20ids[i];
            *Clients++ = Clientor20socks[i];
            if (Clientor20states[i].finished) {
                struct client_output_queue *queue = &Clientor20outputs[i];
                /* Only the first command runs. Bound the entire drain, even
                 * when the socket never becomes writable. */
                entry->events = POLLOUT;
                if (queue->close_at_ms == 0)
                    queue->close_at_ms = monotonic_ms() + CLIENT_STALLED_TIMEOUT_SECONDS * 1000U;
            }
        }
    }
    dbprintf("copy_clients %d\n", NClients + NxmlClients + Nor20Clients);
    return NClients + NxmlClients + Nor20Clients;
}
/* Client sockets */

#include "x10state.h"
#include "x10_write.h"
#include "decode.h"

/*
** This is interesting, it might be a good idea to create a text file which
** can be read in at startup (hmm, need to think that through)
*/

struct binarydata {
    size_t binlength;
    unsigned char bindata[8];
};

static const struct binarydata initcm15abinary[] = {
#if 0
    {8, {0x9b,0x00,0x5b,0x09,0x50,0x90,0x60,0x02}},
    {8, {0x9b,0x00,0x5b,0x09,0x50,0x90,0x60,0x02}},
    {8, {0xbb,0x00,0x00,0x05,0x00,0x14,0x20,0x28}},
    {1, {0x8b}},
    {3, {0xdb,0x1f,0xf0}},
    {3, {0xdb,0x20,0x00}},
    {3, {0xab,0xde,0xaf}},
    {1, {0x8b}},
    {3, {0xab,0x00,0x00}},
#endif
    {0}};

static const struct binarydata initcm19abinary[] = {
    {8, {0x80, 0x05, 0x1b, 0x14, 0x28, 0x20, 0x24, 0x29}},
    {2, {0x83, 0x03}},
    {8, {0x84, 0x37, 0x02, 0x60, 0x00, 0x00, 0x00, 0x00}},
    {8, {0x80, 0x01, 0x00, 0x14, 0x20, 0x24, 0x28, 0x29}},
    {3, {0x83, 0x02, 0x0f}},
    {8, {0x83, 0x37, 0x02, 0x60, 0x00, 0x00, 0x00, 0x00}},
    {5, {0x20, 0x34, 0xcb, 0x58, 0xa7}},
    {8, {0x80, 0x05, 0x01, 0x14, 0x20, 0x24, 0x28, 0x29}},
    {0}};

static void initcm1Xa(const struct binarydata *p) {
    dbprintf("initcm1Xa\n");
    while (p->binlength) {
        x10_write((unsigned char *)p->bindata, p->binlength);
        p++;
    }
}

static const char *usb_error_name(int rc) {
    if (rc >= 0)
        return "success";

    return libusb_error_name(rc);
}

/*
 * What to actually do about a controller the daemon could not claim.
 *
 * The remedy is entirely platform-specific and naming the wrong one wastes the
 * reader's time: `ati_remote` is a Linux kernel module and means nothing on
 * macOS, which is now a validated CM19A platform. Kept as one function so the
 * advice cannot drift between the two places that give it.
 */
static const char *usb_claim_hint(void) {
#if defined(__linux__)
    return "check udev permissions, whether a kernel module such as ati_remote claimed the "
           "device, and in Docker that /dev/bus/usb is mapped";
#elif defined(__APPLE__)
    return "check that no other application holds the controller and that this process may "
           "access USB devices; macOS has no kernel driver to detach";
#else
    return "check device permissions and whether another driver holds the controller";
#endif
}

static const char *controller_model_from_product(uint16_t product_id) {
    switch (product_id) {
    case CM15A_PRODUCT_ID:
        return "CM15A";
    case CM19A_PRODUCT_ID:
        return "CM19A";
    default:
        return "unknown";
    }
}

#ifdef MOCHAD_HAVE_LIBUSB_HOTPLUG
static const char *hotplug_event_name(libusb_hotplug_event event) {
    switch (event) {
    case LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED:
        return "connected";
    case LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT:
        return "disconnected";
    default:
        return "changed";
    }
}

static int usb_hotplug_cb(libusb_context *ctx, libusb_device *device, libusb_hotplug_event event,
                          void *user_data) {
    struct libusb_device_descriptor desc;
    int active_device = Devh != NULL && libusb_get_device(Devh) == device;
    int r;

    (void)ctx;
    (void)user_data;

    r = libusb_get_device_descriptor(device, &desc);
    if (r < 0) {
        if (event == LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT && active_device) {
            mochad_usb_recovery_removed(&UsbRecovery, ActiveProductId);
            syslog(LOG_NOTICE,
                   "[USB] active controller disconnected; descriptor is no longer available");
        }
        syslog(LEVEL, "[USB] hotplug event received but descriptor lookup failed rc=%d error=%s", r,
               usb_error_name(r));
        return 0;
    }

    if (desc.idVendor != X10_VENDOR_ID || !product_is_cm1x(desc.idProduct))
        return 0;

    syslog(LOG_NOTICE, "[USB] controller %s model=%s vendor=0x%04X product=0x%04X",
           hotplug_event_name(event), controller_model_from_product(desc.idProduct), desc.idVendor,
           desc.idProduct);
    if (event == LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT && active_device)
        mochad_usb_recovery_removed(&UsbRecovery, desc.idProduct);
    else if (event == LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED)
        mochad_usb_recovery_arrived(&UsbRecovery, desc.idProduct);
    return 0;
}

static void register_usb_hotplug_monitor(void) {
    int r;

    if (!libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG)) {
        syslog(LOG_NOTICE,
               "[USB] hotplug monitoring unavailable: libusb does not report hotplug capability");
        return;
    }

    r = libusb_hotplug_register_callback(
        UsbCtx, LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED | LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT, 0,
        X10_VENDOR_ID, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, usb_hotplug_cb, NULL,
        &HotplugHandle);
    if (r < 0) {
        syslog(LEVEL, "[USB] hotplug monitor registration failed rc=%d error=%s", r,
               usb_error_name(r));
        return;
    }

    HotplugRegistered = 1;
    syslog(LOG_NOTICE, "[USB] hotplug monitoring enabled for CM15A/CM19A controllers");
}

static void cleanup_usb_hotplug_monitor(void) {
    if (HotplugRegistered) {
        libusb_hotplug_deregister_callback(UsbCtx, HotplugHandle);
        HotplugRegistered = 0;
        syslog(LOG_NOTICE, "[USB] hotplug monitoring stopped");
    }
}
#else
static void register_usb_hotplug_monitor(void) {
    syslog(LOG_NOTICE,
           "[USB] hotplug monitoring unavailable: libusb headers do not expose hotplug support");
}

static void cleanup_usb_hotplug_monitor(void) {}
#endif

/* Preserve the first failure and keep repeated attach attempts at DEBUG. */
static int attach_log_level(int level) { return UsbRecovery.retry_count ? LOG_DEBUG : level; }

/*
** Find CM15A or CM19A. The EU versions (CM15Pro and CM19Pro) have the same
** vendor and product IDs, respectively.
*/

static int find_cm15a(struct libusb_device_handle **devhptr, uint16_t expected_product) {
    int r;

    Cm19a = 0;
    Reattach = 0;
    *devhptr = NULL;
    if (expected_product == 0 || expected_product == CM15A_PRODUCT_ID)
        *devhptr = libusb_open_device_with_vid_pid(UsbCtx, X10_VENDOR_ID, CM15A_PRODUCT_ID);
    if (!*devhptr && (expected_product == 0 || expected_product == CM19A_PRODUCT_ID)) {
        *devhptr = libusb_open_device_with_vid_pid(UsbCtx, X10_VENDOR_ID, CM19A_PRODUCT_ID);
        if (*devhptr)
            Cm19a = 1;
    }
    if (!*devhptr) {
        syslog(attach_log_level(LEVEL),
               "[USB] CM15A/CM19A not found; in Docker, verify /dev/bus/usb is mapped "
               "and the container has USB permissions");
        return -EIO;
    }
    syslog(attach_log_level(LOG_NOTICE), "[USB] controller candidate found model=%s",
           (Cm19a) ? "CM19A" : "CM15A");

    r = libusb_set_auto_detach_kernel_driver(*devhptr, 1);
    if (r == 0) {
        syslog(attach_log_level(LOG_NOTICE), "[USB] automatic kernel driver detach enabled");
    } else {
        syslog(LOG_DEBUG, "[USB] automatic kernel driver detach unavailable rc=%d error=%s", r,
               usb_error_name(r));
    }

    r = libusb_claim_interface(*devhptr, 0);
    if (r == 0) {
        syslog(attach_log_level(LOG_NOTICE), "[USB] controller found model=%s",
               (Cm19a) ? "CM19A" : "CM15A");
        return 0;
    }
    syslog(attach_log_level(LEVEL), "[USB] claim interface failed rc=%d error=%s; %s", r,
           usb_error_name(r), usb_claim_hint());

    /* Only Linux has a kernel driver to take the device away from, so
     * LIBUSB_ERROR_NOT_SUPPORTED here is the platform answering "there is
     * nothing to detach", not something going wrong. Reporting it as a failure
     * sent macOS readers looking for a driver problem they do not have. The
     * claim has still failed either way, so both paths give up -- but only one
     * of them describes a fault.
     */
    r = libusb_kernel_driver_active(*devhptr, 0);
    if (r == LIBUSB_ERROR_NOT_SUPPORTED) {
        syslog(attach_log_level(LEVEL),
               "[USB] this platform has no kernel driver to detach; the claim failure above is "
               "the whole story");
        goto fail;
    }
    if (r < 0) {
        syslog(attach_log_level(LEVEL), "[USB] kernel driver check failed rc=%d error=%s", r,
               usb_error_name(r));
        goto fail;
    }
    syslog(attach_log_level(LOG_NOTICE), "[USB] kernel driver active=%d; trying detach", r);
    r = libusb_detach_kernel_driver(*devhptr, 0);
    if (r < 0) {
        syslog(attach_log_level(LEVEL),
               "[USB] kernel driver detach failed rc=%d error=%s; check drivers such as ati_remote",
               r, usb_error_name(r));
        goto fail;
    }
    Reattach = 1;
    r = libusb_claim_interface(*devhptr, 0);
    if (r < 0) {
        syslog(attach_log_level(LEVEL), "[USB] claim interface failed after detach rc=%d error=%s",
               r, usb_error_name(r));
        goto fail;
    }
    syslog(attach_log_level(LOG_NOTICE), "[USB] controller found model=%s",
           (Cm19a) ? "CM19A" : "CM15A");
    return 0;

fail:
    if (Reattach)
        libusb_attach_kernel_driver(*devhptr, 0);
    libusb_close(*devhptr);
    *devhptr = NULL;
    Reattach = 0;
    return -EIO;
}

/* Find the in and out endpoint address in the device descriptors.
 * This is required by newer CM19A that have changed endpoint addresses.
 */
static int get_endpoint_address(libusb_device_handle *devh, uint8_t *inendpt, uint8_t *outendpt) {
    int r;
    struct libusb_config_descriptor *config = NULL;
    struct libusb_device *uDevice;
    struct libusb_device_descriptor desc;
    unsigned int in_packet_size = 0;
    unsigned int out_packet_size = 0;

    *inendpt = 0;
    *outendpt = 0;

    uDevice = libusb_get_device(devh);
    if (!uDevice) {
        syslog(attach_log_level(LEVEL), "[USB] controller device lookup failed");
        return -ENODEV;
    }
    r = libusb_get_device_descriptor(uDevice, &desc);
    if (r < 0) {
        syslog(attach_log_level(LEVEL), "[USB] device descriptor lookup failed rc=%d error=%s", r,
               usb_error_name(r));
        return r;
    }

    r = libusb_get_active_config_descriptor(uDevice, &config);
    if (r < 0) {
        syslog(attach_log_level(LEVEL),
               "[USB] active configuration descriptor lookup failed rc=%d error=%s", r,
               usb_error_name(r));
        return r;
    }
    if (!config) {
        syslog(attach_log_level(LEVEL), "[USB] active configuration descriptor missing");
        return -ENODEV;
    }
    r = mochad_select_interrupt_endpoints(config, 0, 0, sizeof(IntrInBuf), sizeof(IntrOutBuf),
                                          inendpt, outendpt, &in_packet_size, &out_packet_size);
    libusb_free_config_descriptor(config);

    if (r < 0) {
        syslog(attach_log_level(LEVEL),
               "[USB] interrupt endpoint discovery failed interface=0 altsetting=0 rc=%d error=%s "
               "in=0x%02X out=0x%02X",
               r, usb_error_name(r), *inendpt, *outendpt);
        return r;
    }
    syslog(attach_log_level(LOG_NOTICE),
           "[USB] interrupt endpoints selected in=0x%02X in_packet=%u out=0x%02X out_packet=%u",
           *inendpt, in_packet_size, *outendpt, out_packet_size);
    return 0;
}

static const char *transfer_status_name(int status) {
    switch (status) {
    case LIBUSB_TRANSFER_COMPLETED:
        return "completed";
    case LIBUSB_TRANSFER_ERROR:
        return "error";
    case LIBUSB_TRANSFER_TIMED_OUT:
        return "timed_out";
    case LIBUSB_TRANSFER_CANCELLED:
        return "cancelled";
    case LIBUSB_TRANSFER_STALL:
        return "stall";
    case LIBUSB_TRANSFER_NO_DEVICE:
        return "no_device";
    case LIBUSB_TRANSFER_OVERFLOW:
        return "overflow";
    default:
        return "unknown";
    }
}

static int transfer_is_active(int submitted, int canceling) { return submitted || canceling; }

static int cancel_transfer_if_active(const char *name, struct libusb_transfer *transfer,
                                     int *submitted, int *canceling) {
    int r;

    if (transfer == NULL || !transfer_is_active(*submitted, *canceling))
        return 0;

    r = libusb_cancel_transfer(transfer);
    if (r == LIBUSB_ERROR_NOT_FOUND) {
        *submitted = 0;
        *canceling = 0;
        syslog(LOG_NOTICE, "[USB] transfer already inactive name=%s action=cancel", name);
        return 0;
    }
    if (r < 0) {
        syslog(LEVEL, "[USB] transfer cancel failed name=%s rc=%d error=%s", name, r,
               usb_error_name(r));
        return r;
    }

    *canceling = 1;
    syslog(LOG_NOTICE, "[USB] transfer cancel requested name=%s", name);
    return 0;
}

static int drain_cancelled_transfers(int max_events) {
    int r;

    while (max_events-- > 0 && (transfer_is_active(IntrIn_submitted, IntrIn_canceling) ||
                                transfer_is_active(IntrOut_submitted, IntrOut_canceling))) {
        r = libusb_handle_events(UsbCtx);
        if (r == LIBUSB_ERROR_INTERRUPTED)
            continue;
        if (r < 0) {
            syslog(LEVEL, "[USB] cancellation drain failed rc=%d error=%s", r, usb_error_name(r));
            return r;
        }
    }

    if (transfer_is_active(IntrIn_submitted, IntrIn_canceling) ||
        transfer_is_active(IntrOut_submitted, IntrOut_canceling)) {
        syslog(LEVEL, "[USB] cancellation drain timed out in_active=%d out_active=%d",
               transfer_is_active(IntrIn_submitted, IntrIn_canceling),
               transfer_is_active(IntrOut_submitted, IntrOut_canceling));
        return -ETIMEDOUT;
    }

    return 0;
}

static void free_transfer_if_inactive(const char *name, struct libusb_transfer **transfer,
                                      int submitted, int canceling) {
    if (*transfer == NULL)
        return;

    if (transfer_is_active(submitted, canceling)) {
        syslog(LEVEL, "[USB] refusing to free active transfer name=%s submitted=%d canceling=%d",
               name, submitted, canceling);
        return;
    }

    libusb_free_transfer(*transfer);
    *transfer = NULL;
}

static int ensure_pollfd_capacity(struct pollfd **fds, nfds_t *capacity, nfds_t needed) {
    struct pollfd *new_fds;
    nfds_t new_capacity;

    if (needed <= *capacity)
        return 0;

    new_capacity = *capacity ? *capacity : 8;
    while (new_capacity < needed)
        new_capacity *= 2;

    new_fds = realloc(*fds, new_capacity * sizeof(*new_fds));
    if (new_fds == NULL) {
        syslog(LEVEL, "[USB] poll descriptor allocation failed requested=%lu",
               (unsigned long)needed);
        return -ENOMEM;
    }

    *fds = new_fds;
    *capacity = new_capacity;
    return 0;
}

static int add_usb_pollfd_record(int fd, short events) {
    int r;

    r = ensure_pollfd_capacity(&UsbPollfds, &UsbPollfdCapacity, NUsbPollfds + 1);
    if (r < 0)
        return r;

    UsbPollfds[NUsbPollfds].fd = fd;
    UsbPollfds[NUsbPollfds].events = events;
    UsbPollfds[NUsbPollfds].revents = 0;
    NUsbPollfds++;
    syslog(LOG_DEBUG, "[USB] poll descriptor added fd=%d events=0x%X", fd, events);
    return 0;
}

static void remove_usb_pollfd_record(int fd) {
    nfds_t i;

    for (i = 0; i < NUsbPollfds; i++) {
        if (UsbPollfds[i].fd == fd) {
            if (i + 1 < NUsbPollfds) {
                memmove(&UsbPollfds[i], &UsbPollfds[i + 1],
                        (NUsbPollfds - i - 1) * sizeof(UsbPollfds[0]));
            }
            NUsbPollfds--;
            syslog(LOG_DEBUG, "[USB] poll descriptor removed fd=%d", fd);
            return;
        }
    }

    syslog(LOG_DEBUG, "[USB] poll descriptor remove ignored fd=%d", fd);
}

static void usb_pollfd_added(int fd, short events, void *user_data) {
    int r;

    (void)user_data;
    r = add_usb_pollfd_record(fd, events);
    if (r < 0)
        UsbPollfdError = r;
}

static void usb_pollfd_removed(int fd, void *user_data) {
    (void)user_data;
    remove_usb_pollfd_record(fd);
}

static int initialize_usb_pollfds(void) {
    const struct libusb_pollfd **pollfds;
    int i;
    int r;

    pollfds = libusb_get_pollfds(UsbCtx);
    if (pollfds == NULL) {
        syslog(LEVEL, "[USB] libusb poll descriptor lookup failed");
        return -ENOMEM;
    }

    for (i = 0; pollfds[i] != NULL; i++) {
        r = add_usb_pollfd_record(pollfds[i]->fd, pollfds[i]->events);
        if (r < 0) {
            free(pollfds);
            return r;
        }
    }
    free(pollfds);

    libusb_set_pollfd_notifiers(UsbCtx, usb_pollfd_added, usb_pollfd_removed, NULL);
    syslog(LOG_NOTICE, "[USB] poll descriptors ready count=%lu", (unsigned long)NUsbPollfds);
    return 0;
}

static void cleanup_usb_pollfds(void) {
    if (UsbCtx)
        libusb_set_pollfd_notifiers(UsbCtx, NULL, NULL, NULL);

    free(UsbPollfds);
    UsbPollfds = NULL;
    NUsbPollfds = 0;
    UsbPollfdCapacity = 0;
    UsbPollfdError = 0;
}

static int timeval_to_timeout_ms(const struct timeval *timeout) {
    long seconds_ms;
    long useconds_ms;

    if (timeout->tv_sec < 0 || timeout->tv_usec < 0)
        return 0;
    if (timeout->tv_sec > INT_MAX / 1000)
        return INT_MAX;

    seconds_ms = timeout->tv_sec * 1000;
    useconds_ms = (timeout->tv_usec + 999) / 1000;
    if (seconds_ms > INT_MAX - useconds_ms)
        return INT_MAX;

    return (int)(seconds_ms + useconds_ms);
}

static int combined_poll_timeout_ms(int x10_timeout_ms) {
    struct timeval usb_timeout;
    int usb_timeout_ms;

    /* An idle daemon can otherwise block forever on a non-reading peer.
     * An active X10 timer already wakes poll within two seconds. */
    if (x10_timeout_ms < 0 && Nor20Clients > 0) {
        uint64_t now = monotonic_ms();
        for (int i = 0; i < MAXCLISOCKETS; i++) {
            uint64_t deadline = Clientor20outputs[i].close_at_ms;
            if (deadline == 0)
                continue;
            int remaining = deadline > now ? (int)(deadline - now) : 0;
            if (x10_timeout_ms < 0 || remaining < x10_timeout_ms)
                x10_timeout_ms = remaining;
        }
    }

    if (libusb_get_next_timeout(UsbCtx, &usb_timeout) != 1)
        return x10_timeout_ms;

    usb_timeout_ms = timeval_to_timeout_ms(&usb_timeout);
    if (x10_timeout_ms < 0)
        return usb_timeout_ms;
    if (usb_timeout_ms < x10_timeout_ms)
        return usb_timeout_ms;
    return x10_timeout_ms;
}

static int ensure_main_poll_capacity(nfds_t needed) {
    return ensure_pollfd_capacity(&Pollfds, &PollfdCapacity, needed);
}

/*
 * A transfer failed for a reason other than disconnect. Detach, clear the
 * endpoint halt, and reattach. After a bounded run of failures with no good
 * transfer in between, exit so the service manager restarts the daemon.
 */
static void usb_transfer_failed(const char *what, int status) {
    if (mochad_usb_recovery_transfer_error(&UsbRecovery, ActiveProductId)) {
        ClearHaltOnRelease = 1;
        syslog(LOG_WARNING, "[USB] %s transfer failed status=%d; recovering controller (%u/%u)",
               what, status, UsbRecovery.transfer_errors, USB_TRANSFER_ERROR_LIMIT);
        return;
    }
    syslog(LEVEL, "[USB] %s transfer failed status=%d; recovery budget spent, shutting down", what,
           status);
    Do_exit = 2;
}

static void IntrOut_cb(struct libusb_transfer *transfer) {
    IntrOut_submitted = 0;
    IntrOut_canceling = 0;

    if (transfer->status == LIBUSB_TRANSFER_COMPLETED) {
        dbprintf("IntrOut callback len %d\n", transfer->actual_length);
        if (mochad_usb_recovery_ready(&UsbRecovery))
            mochad_usb_recovery_transfer_ok(&UsbRecovery);
        IntrOut_completed = 1;
        UsbOutCompletedCount++;
        mochad_transport_evidence_usb_completed();
        maybe_finish_x10_transmit();
        return;
    }

    if (transfer->status == LIBUSB_TRANSFER_CANCELLED) {
        syslog(LOG_NOTICE, "[USB] interrupt output transfer cancelled");
        IntrOut_completed = 1;
        mochad_transport_evidence_usb_cancelled();
        if (mochad_usb_recovery_ready(&UsbRecovery))
            mochad_transport_evidence_attempt_terminal("cancelled", "transfer_cancelled");
        else
            mochad_transport_evidence_attempt_terminal("unknown", "controller_disconnected");
        return;
    }

    if (transfer->status == LIBUSB_TRANSFER_NO_DEVICE) {
        syslog(LOG_NOTICE, "[USB] interrupt output transfer lost controller");
        IntrOut_completed = 1;
        mochad_transport_evidence_usb_failed(transfer->status);
        mochad_transport_evidence_attempt_terminal("unknown", "controller_disconnected");
        mochad_usb_recovery_removed(&UsbRecovery, ActiveProductId);
        return;
    }

    syslog(LEVEL, "[USB] interrupt output transfer failed status=%s(%d)",
           transfer_status_name(transfer->status), transfer->status);
    IntrOut_completed = 1;
    mochad_transport_evidence_usb_failed(transfer->status);
    mochad_transport_evidence_attempt_terminal("failed", transfer_status_name(transfer->status));
    usb_transfer_failed("output", transfer->status);
}

static void IntrIn_cb(struct libusb_transfer *transfer) {
    int canceling = IntrIn_canceling;
    int r;

#if 0
    int fd, i;
#endif

    IntrIn_submitted = 0;
    IntrIn_canceling = 0;

    if (transfer->status == LIBUSB_TRANSFER_CANCELLED) {
        syslog(LOG_NOTICE, "[USB] interrupt input transfer cancelled");
        return;
    }

    if (transfer->status == LIBUSB_TRANSFER_NO_DEVICE) {
        syslog(LOG_NOTICE, "[USB] interrupt input transfer lost controller");
        mochad_usb_recovery_removed(&UsbRecovery, ActiveProductId);
        return;
    }

    if (transfer->status != LIBUSB_TRANSFER_COMPLETED) {
        syslog(LEVEL, "[USB] interrupt input transfer failed status=%s(%d)",
               transfer_status_name(transfer->status), transfer->status);
        usb_transfer_failed("input", transfer->status);
        return;
    }
    /* dbprintf("IntrIn callback len %d ", transfer->actual_length); */
    /* hexdump(transfer->buffer, transfer->actual_length); */

    if (transfer->actual_length == 1) {
        if (*transfer->buffer == 0x55) {
            X10_ack_received = 1;
            UsbAckReceivedCount++;
            mochad_transport_evidence_controller_acked();
            maybe_finish_x10_transmit();
        } else {
            UsbUnexpectedOneByteCount++;
            syslog(LOG_DEBUG, "[USB] ignoring non-ACK one-byte input value=0x%02X",
                   *transfer->buffer);
        }
    }

#if 0
    /* Incoming USB data is sent to all sockets */
    for (i = 0; i < MAXCLISOCKETS; i++) {
        if ((fd = Clientsocks[i].fd) > 0) {
            cm15a_decode(fd, transfer->buffer, transfer->actual_length);
        }
    }
#else
    cm15a_decode(-1, transfer->buffer, transfer->actual_length);
#endif
    if (Do_exit || !mochad_usb_recovery_can_resubmit(&UsbRecovery, canceling))
        return;

    r = libusb_submit_transfer(IntrIn_transfer);
    if (r < 0) {
        if (r == LIBUSB_ERROR_NO_DEVICE) {
            syslog(LOG_NOTICE, "[USB] input resubmit found controller disconnected");
            mochad_usb_recovery_removed(&UsbRecovery, ActiveProductId);
            return;
        }
        syslog(LEVEL, "[USB] interrupt input transfer resubmit failed rc=%d error=%s", r,
               usb_error_name(r));
        usb_transfer_failed("input resubmit", r);
        return;
    }
    IntrIn_submitted = 1;
    mochad_usb_recovery_transfer_ok(&UsbRecovery);
}

static int start_transfers(void) {
    int r;

    if (IntrIn_submitted) {
        syslog(attach_log_level(LEVEL), "[USB] interrupt input transfer already active");
        return -EBUSY;
    }

    r = libusb_submit_transfer(IntrIn_transfer);
    if (r < 0) {
        syslog(
            attach_log_level(LEVEL),
            "[USB] interrupt input transfer submit failed rc=%d error=%s; controller is not ready",
            r, usb_error_name(r));
        return r;
    }
    IntrIn_submitted = 1;
    IntrIn_canceling = 0;
    return 0;
}

static int do_init(void) {
    // set clock?

    return 0;
}

static int alloc_transfers(void) {
    IntrIn_transfer = libusb_alloc_transfer(0);
    if (!IntrIn_transfer) {
        syslog(attach_log_level(LEVEL), "[USB] interrupt input transfer allocation failed");
        return -ENOMEM;
    }
    libusb_fill_interrupt_transfer(IntrIn_transfer, Devh, InEndpoint, IntrInBuf, sizeof(IntrInBuf),
                                   IntrIn_cb, NULL, 0);

    IntrOut_transfer = libusb_alloc_transfer(0);
    if (!IntrOut_transfer) {
        syslog(attach_log_level(LEVEL), "[USB] interrupt output transfer allocation failed");
        free_transfer_if_inactive("input", &IntrIn_transfer, IntrIn_submitted, IntrIn_canceling);
        return -ENOMEM;
    }
    return 0;
}

int write_usb(unsigned char *buf, size_t len) {
    int r;

    dbprintf("usb len %lu\n", (unsigned long)len);
    hexdump(buf, len);
    if (!mochad_usb_recovery_ready(&UsbRecovery) || IntrOut_transfer == NULL || Devh == NULL) {
        syslog(LEVEL, "[USB] interrupt output transfer is not available");
        return -ENODEV;
    }
    if (IntrOut_submitted || IntrOut_canceling) {
        syslog(LEVEL,
               "[USB] refusing output submit while previous transfer is active submitted=%d "
               "canceling=%d",
               IntrOut_submitted, IntrOut_canceling);
        return -EBUSY;
    }
    if (len > sizeof(IntrOutBuf)) {
        dbprintf("usb write too long %lu/%lu\n", (unsigned long)len,
                 (unsigned long)sizeof(IntrOutBuf));
        syslog(LEVEL, "[USB] refusing output packet: length=%lu exceeds controller packet size=%lu",
               (unsigned long)len, (unsigned long)sizeof(IntrOutBuf));
        return -EINVAL;
    }
    memcpy(IntrOutBuf, buf, len);
    libusb_fill_interrupt_transfer(IntrOut_transfer, Devh, OutEndpoint, IntrOutBuf, len, IntrOut_cb,
                                   NULL, 0);
    IntrOut_completed = 0;
    X10_ack_received = 0;
    X10_ack_timed_out = 0;
    r = libusb_submit_transfer(IntrOut_transfer);
    if (r < 0) {
        IntrOut_completed = 1;
        syslog(LEVEL, "[USB] interrupt output transfer submit failed rc=%d error=%s", r,
               usb_error_name(r));
        return r;
    }
    IntrOut_submitted = 1;
    IntrOut_canceling = 0;
    return 0;
}

static uint64_t monotonic_ms(void) {
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return 0;
    return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

static void clear_controller_resources(void) {
    Devh = NULL;
    InEndpoint = 0;
    OutEndpoint = 0;
    IntrIn_submitted = 0;
    IntrIn_canceling = 0;
    IntrOut_submitted = 0;
    IntrOut_canceling = 0;
    IntrOut_completed = 1;
    X10_ack_received = 0;
    X10_ack_timed_out = 0;
    Reattach = 0;
}

static void release_controller_handle(const char *context) {
    int release_result;
    int reattach_result;

    if (Devh == NULL)
        return;

    if (ClearHaltOnRelease) {
        /* Best effort: a stalled endpoint stays halted until cleared. */
        ClearHaltOnRelease = 0;
        if (InEndpoint)
            libusb_clear_halt(Devh, InEndpoint);
        if (OutEndpoint)
            libusb_clear_halt(Devh, OutEndpoint);
    }
    release_result = libusb_release_interface(Devh, 0);
    if (release_result < 0 && release_result != LIBUSB_ERROR_NO_DEVICE) {
        syslog(LEVEL, "[USB] interface release failed context=%s rc=%d error=%s", context,
               release_result, usb_error_name(release_result));
    }
    if (Reattach && release_result != LIBUSB_ERROR_NO_DEVICE) {
        reattach_result = libusb_attach_kernel_driver(Devh, 0);
        if (reattach_result < 0 && reattach_result != LIBUSB_ERROR_NO_DEVICE) {
            syslog(LEVEL, "[USB] kernel driver reattach failed context=%s rc=%d error=%s", context,
                   reattach_result, usb_error_name(reattach_result));
        }
    }
    libusb_close(Devh);
    Devh = NULL;
    Reattach = 0;
}

static void cleanup_unsubmitted_controller(void) {
    free_transfer_if_inactive("input", &IntrIn_transfer, IntrIn_submitted, IntrIn_canceling);
    free_transfer_if_inactive("output", &IntrOut_transfer, IntrOut_submitted, IntrOut_canceling);
    release_controller_handle("attach_failure");
    clear_controller_resources();
}

static int attach_controller(uint16_t expected_product) {
    int r;

    syslog(attach_log_level(LOG_NOTICE), "[USB] opening controller expected_model=%s",
           expected_product ? controller_model_from_product(expected_product) : "CM15A/CM19A");
    r = find_cm15a(&Devh, expected_product);
    if (r < 0)
        return r;

    r = get_endpoint_address(Devh, &InEndpoint, &OutEndpoint);
    if (r < 0)
        goto fail;

    r = do_init();
    if (r < 0)
        goto fail;

    r = alloc_transfers();
    if (r < 0)
        goto fail;

    r = start_transfers();
    if (r < 0)
        goto fail;

    ActiveProductId = Cm19a ? CM19A_PRODUCT_ID : CM15A_PRODUCT_ID;
    syslog(LOG_NOTICE, "[USB] controller attached model=%s in=0x%02X out=0x%02X",
           controller_model_from_product(ActiveProductId), InEndpoint, OutEndpoint);
    return 0;

fail:
    cleanup_unsubmitted_controller();
    return r;
}

static void initialize_attached_controller(void) {
    if (Cm19a)
        initcm1Xa(initcm19abinary);
    else
        initcm1Xa(initcm15abinary);
}

static int detach_disconnected_controller(void) {
    uint64_t now_ms = monotonic_ms();

    if (!UsbDetachStarted) {
        UsbDetachStarted = 1;
        UsbDetachDeadlineMs = now_ms + 2000U;
        UsbDetachStallLogged = 0;
        cancel_pending_x10out_with_reason("controller_disconnected_before_submission");
        cancel_transfer_if_active("output", IntrOut_transfer, &IntrOut_submitted,
                                  &IntrOut_canceling);
        cancel_transfer_if_active("input", IntrIn_transfer, &IntrIn_submitted, &IntrIn_canceling);
    }

    if (transfer_is_active(IntrIn_submitted, IntrIn_canceling) ||
        transfer_is_active(IntrOut_submitted, IntrOut_canceling)) {
        if (!UsbDetachStallLogged && now_ms >= UsbDetachDeadlineMs) {
            UsbDetachStallLogged = 1;
            syslog(LEVEL,
                   "[USB] transfer cancellation still pending after disconnect; resources remain "
                   "owned by libusb until callbacks complete");
        }
        return -EAGAIN;
    }

    mochad_transport_evidence_attempt_terminal("unknown", "controller_disconnected");
    free_transfer_if_inactive("input", &IntrIn_transfer, IntrIn_submitted, IntrIn_canceling);
    free_transfer_if_inactive("output", &IntrOut_transfer, IntrOut_submitted, IntrOut_canceling);
    release_controller_handle("disconnect");
    clear_controller_resources();
    UsbDetachStarted = 0;
    UsbDetachDeadlineMs = 0;
    UsbDetachStallLogged = 0;
    syslog(LOG_NOTICE, "[USB] disconnected controller resources released; waiting for reconnect");
    return 0;
}

static int usb_hotplug_active(void) {
#ifdef MOCHAD_HAVE_LIBUSB_HOTPLUG
    return HotplugRegistered;
#else
    return 0;
#endif
}

static void process_usb_recovery(void) {
    mochad_usb_recovery_action action;
    uint64_t now_ms = monotonic_ms();
    int r;

    action = mochad_usb_recovery_next(&UsbRecovery, now_ms);
    if (action == MOCHAD_USB_ACTION_DETACH) {
        r = detach_disconnected_controller();
        if (r == 0)
            mochad_usb_recovery_detached(&UsbRecovery);
        return;
    }
    if (action != MOCHAD_USB_ACTION_ATTACH)
        return;

    r = attach_controller(UsbRecovery.expected_product);
    mochad_usb_recovery_attach_result(&UsbRecovery, r == 0 ? ActiveProductId : 0, now_ms);
    if (r < 0) {
        /* Log the state change once; later retries stay at debug level. */
        syslog(UsbRecovery.retry_count == 1 ? LOG_NOTICE : LOG_DEBUG,
               "[USB] controller recovery deferred rc=%d error=%s attempt=%u next_retry_ms=%u", r,
               usb_error_name(r), UsbRecovery.retry_count,
               mochad_usb_recovery_backoff_ms(UsbRecovery.retry_count));
        return;
    }

    initialize_attached_controller();
    syslog(LOG_NOTICE, "[USB] controller recovery complete model=%s",
           controller_model_from_product(ActiveProductId));
}

static int recovery_poll_timeout_ms(int current_timeout) {
    int recovery_timeout = mochad_usb_recovery_timeout_ms(&UsbRecovery, monotonic_ms());

    if (recovery_timeout < 0)
        return current_timeout;
    if (current_timeout < 0 || recovery_timeout < current_timeout)
        return recovery_timeout;
    return current_timeout;
}

static void sighandler(int signum) {
    Exit_signal = signum;
    Do_exit = 1;
}

static const char *signal_name(int signum) {
    switch (signum) {
    case SIGINT:
        return "SIGINT";
    case SIGTERM:
        return "SIGTERM";
    case SIGQUIT:
        return "SIGQUIT";
    default:
        return "unknown signal";
    }
}

static const char *socket_family_name(int family) {
    if (family == AF_INET)
        return "ipv4";
    if (family == AF_INET6)
        return "ipv6";
    return "unknown";
}

static int create_listener(const char *name, int port) {
    struct addrinfo hints;
    struct addrinfo *results = NULL;
    struct addrinfo *candidate;
    char portbuf[16];
    int fd = -1;
    int rc;
    int on = 1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICHOST | AI_NUMERICSERV;
    snprintf(portbuf, sizeof(portbuf), "%d", port);

    rc = getaddrinfo(BindAddress, portbuf, &hints, &results);
    if (rc != 0) {
        syslog(LEVEL, "[TCP] invalid bind address=%s port=%d error=%s", BindAddress, port,
               gai_strerror(rc));
        return -1;
    }

    for (candidate = results; candidate != NULL; candidate = candidate->ai_next) {
        int dual_stack_enabled = 0;
        int dual_stack_failed = 0;
        const char *dual_stack = "not_applicable";

        fd = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
        if (fd < 0) {
            syslog(LEVEL,
                   "[TCP] socket failed listener=%s address=%s port=%d family=%s errno=%d error=%s",
                   name, BindAddress, port, socket_family_name(candidate->ai_family), errno,
                   strerror(errno));
            continue;
        }

        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (char *)&on, sizeof(on)) < 0) {
            syslog(LEVEL,
                   "[TCP] setsockopt failed listener=%s address=%s port=%d family=%s "
                   "option=SO_REUSEADDR errno=%d error=%s",
                   name, BindAddress, port, socket_family_name(candidate->ai_family), errno,
                   strerror(errno));
            close(fd);
            fd = -1;
            continue;
        }

        if (candidate->ai_family == AF_INET6 &&
            MochadConfig.dual_stack == MOCHAD_DUAL_STACK_DISABLE) {
            int v6only = 1;

            dual_stack = "disabled";
            if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) < 0) {
                syslog(LOG_INFO,
                       "[TCP] IPv6-only request failed listener=%s address=%s port=%d errno=%d "
                       "error=%s",
                       name, BindAddress, port, errno, strerror(errno));
            }
        } else if (candidate->ai_family == AF_INET6) {
            int v6only = 0;

            if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) < 0) {
                dual_stack_failed = 1;
                syslog(LOG_INFO,
                       "[TCP] IPv6 dual-stack request failed listener=%s address=%s port=%d "
                       "errno=%d error=%s",
                       name, BindAddress, port, errno, strerror(errno));
                if (MochadConfig.dual_stack == MOCHAD_DUAL_STACK_ENABLE) {
                    close(fd);
                    fd = -1;
                    continue;
                }
            } else {
                dual_stack_enabled = 1;
            }
        }

        if (candidate->ai_family == AF_INET6 &&
            MochadConfig.dual_stack != MOCHAD_DUAL_STACK_DISABLE) {
            dual_stack =
                dual_stack_failed ? "failed" : (dual_stack_enabled ? "enabled" : "unknown");
        }

        rc = bind(fd, candidate->ai_addr, candidate->ai_addrlen);
        dbprintf("bind(%s) %d/%d\n", name, rc, errno);
        if (rc < 0) {
            syslog(LEVEL,
                   "[TCP] bind failed listener=%s address=%s port=%d family=%s dual_stack=%s "
                   "errno=%d error=%s",
                   name, BindAddress, port, socket_family_name(candidate->ai_family), dual_stack,
                   errno, strerror(errno));
            close(fd);
            fd = -1;
            continue;
        }

        rc = listen(fd, 128);
        dbprintf("listen(%s) %d/%d\n", name, rc, errno);
        if (rc < 0) {
            syslog(LEVEL,
                   "[TCP] listen failed listener=%s address=%s port=%d family=%s errno=%d error=%s",
                   name, BindAddress, port, socket_family_name(candidate->ai_family), errno,
                   strerror(errno));
            close(fd);
            fd = -1;
            continue;
        }

        ioctl(fd, FIONBIO, &on);
        syslog(LOG_NOTICE,
               "[TCP] listener ready name=%s address=%s port=%d family=%s dual_stack=%s", name,
               BindAddress, port, socket_family_name(candidate->ai_family), dual_stack);
        break;
    }

    freeaddrinfo(results);
    if (fd < 0) {
        syslog(LEVEL, "[TCP] could not start listener=%s address=%s port=%d", name, BindAddress,
               port);
    }
    return fd;
}

static void close_listener(const char *name, int *fd) {
    if (*fd < 0)
        return;

    syslog(LOG_NOTICE, "[TCP] closing listener name=%s fd=%d", name, *fd);
    close(*fd);
    *fd = -1;
}

static int mydaemon(void) {
    int nready, i;

    /**** sockets ****/
    int clifd;
    int listenfd = -1;
    int flashxmlfd = -1;
    int or20fd = -1;
    unsigned char buf[1024];
    int bytesIn;

    //   struct sockaddr_in cliaddr, servaddr;

    /**** USB ****/
    struct sigaction sigact;
    int sigpipe_ignored;
    int r = 1;
    struct timeval timeout;

    hua_sec_init();

    syslog(LOG_NOTICE, "[USB] initializing libusb");
    r = libusb_init(&UsbCtx);
    if (r < 0) {
        syslog(LEVEL,
               "[USB] libusb initialization failed rc=%d error=%s; check USB permissions and "
               "container passthrough",
               r, usb_error_name(r));
        dbprintf("failed to initialise libusb %d\n", r);
        return 1;
    }
    syslog(LOG_NOTICE, "[USB] libusb initialized");
#if defined(LIBUSB_API_VERSION) && (LIBUSB_API_VERSION >= 0x01000106)
    libusb_set_option(UsbCtx, LIBUSB_OPTION_LOG_LEVEL, 3);
#else
    libusb_set_debug(UsbCtx, 3);
#endif
    mochad_usb_recovery_init(&UsbRecovery, 0, 0);
    register_usb_hotplug_monitor();

    syslog(LOG_NOTICE, "[USB] looking for CM15A/CM19A controller");
    mochad_usb_recovery_set_polling(&UsbRecovery, !usb_hotplug_active());
    r = attach_controller(0);
    if (r < 0) {
        /* Stay up: serve TCP, report usb_connected=false, retry with backoff. */
        syslog(LOG_WARNING,
               "[USB] no CM15A/CM19A controller at startup rc=%d error=%s; %s; will keep retrying",
               r, usb_error_name(r), usb_claim_hint());
        mochad_usb_recovery_attach_result(&UsbRecovery, 0, monotonic_ms());
    } else {
        mochad_usb_recovery_attach_result(&UsbRecovery, ActiveProductId, monotonic_ms());
        syslog(LOG_NOTICE, "[USB] controller initialized");
        syslog(LOG_NOTICE, "[USB] transfers started");
    }

    /* Ignore SIGPIPE before the first listener exists.  On Linux every send()
     * carries MSG_NOSIGNAL, but that flag is absent on macOS and the BSDs,
     * where it degrades to 0 and the default disposition kills the daemon --
     * and every other connected client -- the moment one client disconnects
     * between a response being queued and the next flush.  Ignoring it makes
     * send() and write() report -1/EPIPE instead, which flush_client_output()
     * and send_all() already handle.
     *
     * Process-wide rather than SO_NOSIGPIPE per accepted socket: the daemon
     * never exec()s, so nothing inherits the disposition, and one
     * unconditional call cannot be forgotten at a future socket call site.
     */
    sigpipe_ignored = (mochad_ignore_sigpipe() == 0);
    if (!sigpipe_ignored)
        syslog(LOG_WARNING,
               "[STARTUP] could not ignore SIGPIPE errno=%d error=%s; a client that "
               "disconnects mid-write may terminate the daemon",
               errno, strerror(errno));

    sigact.sa_handler = sighandler;
    sigemptyset(&sigact.sa_mask);
    sigact.sa_flags = 0;

    sigaction(SIGINT, &sigact, NULL);
    sigaction(SIGTERM, &sigact, NULL);
    sigaction(SIGQUIT, &sigact, NULL);
    syslog(LOG_NOTICE,
           "[STARTUP] signal handlers installed signals=SIGINT,SIGTERM,SIGQUIT sigpipe=%s",
           sigpipe_ignored ? "ignored" : "DEFAULT");

    r = initialize_usb_pollfds();
    if (r < 0)
        goto out_deinit;
    memset(&timeout, 0, sizeof(timeout));

    if (mochad_usb_recovery_ready(&UsbRecovery))
        initialize_attached_controller();

    /**** sockets ****/
    listenfd = create_listener("main", ServerPort);
    if (XmlEnabled) {
        flashxmlfd = create_listener("xml", XmlPort);
    } else {
        syslog(LOG_NOTICE, "[TCP] optional service disabled name=xml port=%d", XmlPort);
    }
    if (OpenRemoteEnabled) {
        or20fd = create_listener("openremote", OpenRemotePort);
    } else {
        syslog(LOG_NOTICE, "[TCP] optional service disabled name=openremote port=%d",
               OpenRemotePort);
    }
    if (listenfd < 0 || (XmlEnabled && flashxmlfd < 0) || (OpenRemoteEnabled && or20fd < 0)) {
        syslog(LEVEL,
               "[TCP] listener startup failed; closing any listeners that were already opened");
        goto out_deinit;
    }

    init_client();
    mochad_listener_backoff_init(&MainBackoff);
    mochad_listener_backoff_init(&XmlBackoff);
    mochad_listener_backoff_init(&Or20Backoff);

    /*
     * initcm1Xa() may have queued startup writes. Keep the x10_write timeout
     * armed so CM19A startup and later RF writes can advance even when the
     * controller does not produce the same 0x55 ACK behavior as a CM15A.
     */
    syslog(LOG_NOTICE,
           "[TCP] services configured address=%s main=enabled:%d xml=%s:%d openremote=%s:%d "
           "dual_stack=%s",
           BindAddress, ServerPort, XmlEnabled ? "enabled" : "disabled", XmlPort,
           OpenRemoteEnabled ? "enabled" : "disabled", OpenRemotePort,
           mochad_config_dual_stack_name(MochadConfig.dual_stack));
    syslog(LOG_NOTICE, "[STARTUP] mochad is running");

    while (!Do_exit) {
        int nsockclients;
        int npollfds;
        int poll_timeout;
        uint64_t loop_ms;
        int backoff_ms;
        nfds_t polled_usb_count;
        nfds_t usb_index;

        process_usb_recovery();
        polled_usb_count = NUsbPollfds;

        if (UsbPollfdError < 0) {
            syslog(LEVEL, "[USB] poll descriptor update failed rc=%d; shutting down",
                   UsbPollfdError);
            Do_exit = 2;
            break;
        }

        npollfds = 3 + (int)polled_usb_count + (int)(NClients + NxmlClients + Nor20Clients);
        r = ensure_main_poll_capacity((nfds_t)npollfds);
        if (r < 0) {
            Do_exit = 2;
            break;
        }

        loop_ms = monotonic_ms();

        /* A paused listener (accept ran out of resources) leaves the poll set. */
        Pollfds[0].fd = mochad_listener_backoff_active(&MainBackoff, loop_ms) ? -1 : listenfd;
        Pollfds[0].events = POLLIN;
        Pollfds[0].revents = 0;

        Pollfds[1].fd = mochad_listener_backoff_active(&XmlBackoff, loop_ms) ? -1 : flashxmlfd;
        Pollfds[1].events = flashxmlfd >= 0 ? POLLIN : 0;
        Pollfds[1].revents = 0;

        Pollfds[2].fd = mochad_listener_backoff_active(&Or20Backoff, loop_ms) ? -1 : or20fd;
        Pollfds[2].events = or20fd >= 0 ? POLLIN : 0;
        Pollfds[2].revents = 0;

        for (usb_index = 0; usb_index < polled_usb_count; usb_index++) {
            Pollfds[3 + usb_index] = UsbPollfds[usb_index];
            Pollfds[3 + usb_index].revents = 0;
        }

        /* Start appending socket clients after listener and USB records. */
        nsockclients = copy_clients(&Pollfds[3 + polled_usb_count]);
        npollfds = 3 + (int)polled_usb_count + nsockclients;
        /* The ACK deadline was fixed at submit time; wake when it falls due. */
        poll_timeout = combined_poll_timeout_ms(x10_write_ack_remaining_ms(loop_ms));
        poll_timeout = recovery_poll_timeout_ms(poll_timeout);
        backoff_ms = mochad_listener_backoff_timeout_ms(&MainBackoff, loop_ms);
        if (backoff_ms >= 0 && (poll_timeout < 0 || backoff_ms < poll_timeout))
            poll_timeout = backoff_ms;
        backoff_ms = mochad_listener_backoff_timeout_ms(&XmlBackoff, loop_ms);
        if (backoff_ms >= 0 && (poll_timeout < 0 || backoff_ms < poll_timeout))
            poll_timeout = backoff_ms;
        backoff_ms = mochad_listener_backoff_timeout_ms(&Or20Backoff, loop_ms);
        if (backoff_ms >= 0 && (poll_timeout < 0 || backoff_ms < poll_timeout))
            poll_timeout = backoff_ms;
        nready = poll(Pollfds, (nfds_t)npollfds, poll_timeout);
        if (nready < 0) {
            if (errno == EINTR) {
                syslog(LOG_DEBUG, "[SHUTDOWN] poll interrupted by signal");
                continue;
            }
            syslog(LEVEL, "[TCP] poll failed errno=%d error=%s; shutting down", errno,
                   strerror(errno));
            Do_exit = 2;
            break;
        }
        disconnect_stalled_clients(time(NULL));
#if 0
        dbprintf("poll() %d\n", nready);
        for (i = 0; i < npollfds; i++) {
            dbprintf("Clients[%d] fd %d events %X revents %X\n",
                    i, Pollfds[i].fd, Pollfds[i].events, Pollfds[i].revents);
        }
#endif
        /**** USB ****/
        libusb_handle_events_timeout(UsbCtx, &timeout);
        process_usb_recovery();

        /*
         * ACK timeout: checked on every iteration, not only when poll() times
         * out, so steady traffic cannot hold the write queue behind a lost ACK.
         */
        if (x10_write_ack_remaining_ms(monotonic_ms()) == 0) {
            if (mochad_usb_recovery_ready(&UsbRecovery)) {
                X10_ack_timed_out = 1;
                UsbAckTimeoutCount++;
                mochad_transport_evidence_usb_timed_out(Cm19a ? "transfer_timeout" : "ack_timeout");
                syslog(LOG_INFO, "[USB] X10 ACK timeout; command outcome unknown, advancing queue "
                                 "without retransmit");
                maybe_finish_x10_transmit();
            }
            /* Still expired: the queue did not advance, so open a new window. */
            if (x10_write_ack_remaining_ms(monotonic_ms()) == 0)
                x10_write_rearm_ack_timeout();
        }

        if (nready == 0)
            continue;

        /**** listen sockets ****/
        if (Pollfds[0].revents & POLLIN) {
            accept_client("client", listenfd, &MainBackoff, add_client);
            if (--nready <= 0)
                continue;
        }
        if (flashxmlfd >= 0 && (Pollfds[1].revents & POLLIN)) {
            accept_client("flashxml", flashxmlfd, &XmlBackoff, add_xmlclient);
            if (--nready <= 0)
                continue;
        }
        if (or20fd >= 0 && (Pollfds[2].revents & POLLIN)) {
            accept_client("or20", or20fd, &Or20Backoff, add_or20client);
            if (--nready <= 0)
                continue;
        }

        for (i = 3 + (int)polled_usb_count; i < npollfds; i++) {
            unsigned int snapshot_id = PollClientIds[i - 3 - (int)polled_usb_count];

            if ((clifd = Pollfds[i].fd) < 0 || Pollfds[i].revents == 0)
                continue;
            /*
             * The fd may have been closed earlier in this iteration (stalled
             * client, earlier error) and handed to a new client. Act only if
             * the client now on this fd is the one that was polled.
             */
            if (snapshot_id == 0 || client_id_for_fd(clifd) != snapshot_id) {
                syslog(LOG_DEBUG, "[CLIENT] ignoring stale poll result fd=%d client_id=%u", clifd,
                       snapshot_id);
                continue;
            }
            if (Pollfds[i].revents & POLLOUT) {
                struct client_output_queue *queue;
                size_t write_budget = CLIENT_WRITE_BUDGET_PER_LOOP;

                queue = client_output_for_fd(clifd);
                if (queue != NULL)
                    flush_client_output(clifd, queue, &write_budget);
                if (client_output_for_fd(clifd) == NULL)
                    continue;
            }
            if (Pollfds[i].revents & (POLLIN | POLLERR)) {
                int read_errno;

                bytesIn = (int)read(clifd, buf, sizeof(buf));
                read_errno = errno;
                if (bytesIn < 0) {
                    if (mochad_read_errno_is_retry(read_errno)) {
                        /* No data after all (or interrupted): still connected. */
                        dbprintf("read retry %d\n", read_errno);
                    } else {
                        dbprintf("read err %d\n", read_errno);
                        syslog(LOG_INFO,
                               "[CLIENT] read failed client_id=%u fd=%d errno=%d error=%s",
                               client_id_for_fd(clifd), clifd, read_errno, strerror(read_errno));
                        del_client(clifd);
                    }
                } else if (bytesIn == 0) {
                    dbprintf("read EOF %d\n", bytesIn);
                    del_client(clifd);
                } else {
                    cm15a_encode_state_t *state;
                    record_client_input(clifd, (size_t)bytesIn, 0);
                    dbprintf("Input bytes %d\n", bytesIn);
                    syslog(LOG_DEBUG, "[COMMAND] received client_id=%u fd=%d bytes=%d",
                           client_id_for_fd(clifd), clifd, bytesIn);
                    state = client_encode_state(clifd);
                    if (state)
                        cm15a_encode_with_state(clifd, state, buf, (size_t)bytesIn);
                }
                if (--nready <= 0)
                    break;
            }
        }
    }
    syslog(LOG_NOTICE, "[SHUTDOWN] detaching controller model=%s", controller_model());

    cancel_transfer_if_active("output", IntrOut_transfer, &IntrOut_submitted, &IntrOut_canceling);
    cancel_transfer_if_active("input", IntrIn_transfer, &IntrIn_submitted, &IntrIn_canceling);
    drain_cancelled_transfers(100);
    mochad_transport_evidence_attempt_terminal("unknown", "shutdown_before_callback");
    cancel_pending_x10out();

    if (Do_exit == 1) {
        syslog(LOG_NOTICE, "[SHUTDOWN] requested by %s (%d)", signal_name(Exit_signal),
               Exit_signal);
        r = 0;
    } else {
        syslog(LOG_NOTICE, "[SHUTDOWN] stopping after USB or poll error");
        r = 1;
    }

out_deinit:
    close_listener("main", &listenfd);
    close_listener("xml", &flashxmlfd);
    close_listener("openremote", &or20fd);
    free(Pollfds);
    Pollfds = NULL;
    PollfdCapacity = 0;
    cleanup_usb_pollfds();
    syslog(LOG_NOTICE, "[SHUTDOWN] releasing USB resources");
    free_transfer_if_inactive("input", &IntrIn_transfer, IntrIn_submitted, IntrIn_canceling);
    free_transfer_if_inactive("output", &IntrOut_transfer, IntrOut_submitted, IntrOut_canceling);
    release_controller_handle("shutdown");
    clear_controller_resources();
    cleanup_usb_hotplug_monitor();
    if (UsbCtx) {
        libusb_exit(UsbCtx);
        UsbCtx = NULL;
    }
    syslog(LOG_NOTICE, "[SHUTDOWN] complete");
    return r >= 0 ? r : -r;
}

static void printcopy(void) {
    printf("Copyright (C) 2010-2012 Brian Uechi.\n");
    printf("\n");
    printf("This program comes with NO WARRANTY.\n");
    printf("You may redistribute copies of this program\n");
    printf("under the terms of the GNU General Public License.\n");
    printf("For more information about these matters, see the file named LICENSE.md.\n");
    fflush(NULL);
}

void help() {
    printf("Copyright (C) 2010-2014 Brian Uechi.\n");
    printf("Copyright (C) 2014 Neil Cherry.\n");
    printf("    --config FILE - read optional key=value configuration file\n");
    printf("    -d - run in foreground\n");
    printf("    --foreground - run in foreground\n");
    printf("    --background - run in background\n");
    printf("    --bind ADDRESS - bind TCP listeners to IPv4 or IPv6 address (default %s)\n",
           MOCHAD_DEFAULT_BIND_ADDRESS);
    printf("    --port PORT - main TCP port (default %d)\n", MOCHAD_DEFAULT_SERVER_PORT);
    printf("    --enable-xml - enable Flash XMLSocket listener (default)\n");
    printf("    --disable-xml - disable Flash XMLSocket listener\n");
    printf("    --xml-port PORT - Flash XMLSocket port (default %d)\n", MOCHAD_DEFAULT_XML_PORT);
    printf("    --enable-openremote - enable OpenRemote 2.0 listener (default)\n");
    printf("    --disable-openremote - disable OpenRemote 2.0 listener\n");
    printf("    --openremote-port PORT - OpenRemote 2.0 port (default %d)\n",
           MOCHAD_DEFAULT_OPENREMOTE_PORT);
    printf("    --dual-stack auto|enable|disable - IPv6 dual-stack policy (default auto)\n");
    printf("    --log-level LEVEL - syslog level: debug, info, notice, warning, error\n");
    printf("    --raw-data\n");
    printf("    --no-raw-data\n");
    printf("    --check-config - validate configuration and exit before USB initialization\n");
    printf("    --print-config - print validated configuration as JSON and exit\n");
    printf("    --version\n");
    printf("    --help\n");
    printf("\n");
}

// This affects whether decode.c will show raw frame data for debugging RF connectivity
// as well as providing raw data for parsing by users like misterhouse's X10_CMxx module.
int raw_data = 0;

#if defined(__APPLE__)
/* Marker set in the detached child so it does not respawn itself. */
#define MOCHAD_BACKGROUND_REEXEC_ENV "MOCHAD_BACKGROUND_REEXEC"

/* Emulate daemon(0, 0) without calling the API Apple deprecated in macOS 10.5
 * ("Use posix_spawn APIs instead"). The parent spawns a detached foreground
 * copy of itself and exits, so Apple builds contain no daemon() reference.
 *
 * Returns 0 in the parent (caller must exit), 1 in the respawned child
 * (caller continues in the foreground), and -1 when the spawn failed.
 */
static int mochad_detach_background_macos(int argc, char *argv[]) {
    char exec_path[PATH_MAX];
    uint32_t exec_len = sizeof(exec_path);
    char **child_argv;
    size_t child_count = 0;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    short flags = POSIX_SPAWN_SETSID;
    pid_t child = 0;
    int i;
    int rc;

    if (getenv(MOCHAD_BACKGROUND_REEXEC_ENV) != NULL) {
        unsetenv(MOCHAD_BACKGROUND_REEXEC_ENV);
        if (chdir("/") < 0) {
            syslog(LOG_WARNING, "[STARTUP] background re-exec chdir(/) failed errno=%d error=%s",
                   errno, strerror(errno));
        }
        return 1;
    }

    if (_NSGetExecutablePath(exec_path, &exec_len) != 0) {
        syslog(LOG_NOTICE, "[STARTUP] background re-exec failed: executable path too long");
        fprintf(stderr, "background re-exec failed: executable path too long\n");
        return -1;
    }

    /* Rebuild argv verbatim except foreground selectors; appending
     * --foreground last wins under CLI precedence (see apply_cli()).
     */
    child_argv = malloc((size_t)(argc + 2) * sizeof(*child_argv));
    if (child_argv == NULL) {
        syslog(LOG_NOTICE, "[STARTUP] background re-exec failed: out of memory");
        fprintf(stderr, "background re-exec failed: out of memory\n");
        return -1;
    }
    for (i = 0; i < argc; i++) {
        if (i > 0 && (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--foreground") == 0 ||
                      strcmp(argv[i], "--background") == 0)) {
            continue;
        }
        child_argv[child_count++] = argv[i];
    }
    child_argv[child_count++] = (char *)"--foreground";
    child_argv[child_count] = NULL;

    rc = posix_spawn_file_actions_init(&actions);
    if (rc != 0) {
        syslog(LOG_NOTICE, "[STARTUP] background re-exec failed rc=%d error=%s", rc, strerror(rc));
        fprintf(stderr, "background re-exec failed: %s\n", strerror(rc));
        free(child_argv);
        return -1;
    }
    /* Mirror daemon(0, 0) stdio handling: redirect standard descriptors. */
    if (posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0) != 0 ||
        posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY | O_CREAT, 0644) != 0 ||
        posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY | O_CREAT, 0644) != 0) {
        rc = errno;
        syslog(LOG_NOTICE, "[STARTUP] background re-exec stdio setup failed errno=%d error=%s", rc,
               strerror(rc));
        fprintf(stderr, "background re-exec stdio setup failed: %s\n", strerror(rc));
        posix_spawn_file_actions_destroy(&actions);
        free(child_argv);
        return -1;
    }

    rc = posix_spawnattr_init(&attr);
    if (rc != 0) {
        syslog(LOG_NOTICE, "[STARTUP] background re-exec failed rc=%d error=%s", rc, strerror(rc));
        fprintf(stderr, "background re-exec failed: %s\n", strerror(rc));
        posix_spawn_file_actions_destroy(&actions);
        free(child_argv);
        return -1;
    }
    /* New session without a controlling terminal, like daemon()'s setsid(). */
    if (posix_spawnattr_setflags(&attr, flags) != 0) {
        rc = errno;
        syslog(LOG_NOTICE, "[STARTUP] background re-exec attr setup failed errno=%d error=%s", rc,
               strerror(rc));
        fprintf(stderr, "background re-exec attr setup failed: %s\n", strerror(rc));
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&actions);
        free(child_argv);
        return -1;
    }

    if (setenv(MOCHAD_BACKGROUND_REEXEC_ENV, "1", 1) != 0) {
        rc = errno;
        syslog(LOG_NOTICE, "[STARTUP] background re-exec failed errno=%d error=%s", rc,
               strerror(rc));
        fprintf(stderr, "background re-exec failed: %s\n", strerror(rc));
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&actions);
        free(child_argv);
        return -1;
    }
    rc = posix_spawn(&child, exec_path, &actions, &attr, child_argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    free(child_argv);
    if (rc != 0) {
        unsetenv(MOCHAD_BACKGROUND_REEXEC_ENV);
        syslog(LOG_NOTICE, "[STARTUP] background re-exec spawn failed rc=%d error=%s", rc,
               strerror(rc));
        fprintf(stderr, "background re-exec spawn failed: %s\n", strerror(rc));
        return -1;
    }

    syslog(LOG_NOTICE, "[STARTUP] detached background child pid=%d", (int)child);
    return 0;
}
#endif

int main(int argc, char *argv[]) {
    int rc, i;
    char config_error[256];

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0) {
            printf("%s\n", MOCHAD_REDUX_VERSION);
            printf("upstream base: %s\n", MOCHAD_UPSTREAM_BASE);
            printcopy();
            return 0;
        }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("%s\n", MOCHAD_REDUX_VERSION);
            printf("upstream base: %s\n", MOCHAD_UPSTREAM_BASE);
            help();
            return 0;
        }
    }

    if (mochad_config_load(&MochadConfig, argc, argv, config_error, sizeof(config_error)) < 0) {
        fprintf(stderr, "configuration error: %s\n", config_error);
        return 1;
    }

    if (MochadConfig.show_version) {
        printf("%s\n", MOCHAD_REDUX_VERSION);
        printf("upstream base: %s\n", MOCHAD_UPSTREAM_BASE);
        printcopy();
        return 0;
    }

    if (MochadConfig.show_help) {
        printf("%s\n", MOCHAD_REDUX_VERSION);
        printf("upstream base: %s\n", MOCHAD_UPSTREAM_BASE);
        help();
        return 0;
    }

    if (MochadConfig.print_config) {
        mochad_config_print(stdout, &MochadConfig);
        return 0;
    }

    if (MochadConfig.check_config) {
        printf("configuration ok\n");
        return 0;
    }

    raw_data = MochadConfig.raw_data;

    /* Initialize logging after argument parsing so foreground mode can mirror
     * friendly lifecycle messages to stderr for containers and manual tests.
     */
    StartTime = time(NULL);
    /* Legacy stderr debug messages must honor the configured log threshold too. */
    dbprintf_set_enabled(MochadConfig.log_level >= LOG_DEBUG);
    openlog(DAEMON_NAME, LOG_PID | (MochadConfig.foreground ? LOG_PERROR : 0), LOG_LOCAL5);
    setlogmask(LOG_UPTO(MochadConfig.log_level));
    syslog(LOG_NOTICE,
           "[STARTUP] %s starting (upstream_base=\"%s\", foreground=%s, raw_data=%s, log_level=%s)",
           MOCHAD_REDUX_DISPLAY_VERSION, MOCHAD_UPSTREAM_BASE,
           MochadConfig.foreground ? "yes" : "no", raw_data ? "yes" : "no",
           mochad_config_log_level_name(MochadConfig.log_level));
    syslog(LOG_NOTICE,
           "[STARTUP] TCP configuration bind=%s main=enabled:%d xml=%s:%d openremote=%s:%d "
           "dual_stack=%s",
           BindAddress, ServerPort, XmlEnabled ? "enabled" : "disabled", XmlPort,
           OpenRemoteEnabled ? "enabled" : "disabled", OpenRemotePort,
           mochad_config_dual_stack_name(MochadConfig.dual_stack));

    /* Daemonize */
    if (!MochadConfig.foreground) {
#if defined(__APPLE__)
        /* Apple deprecated daemon(); re-exec detached via posix_spawn instead. */
        rc = mochad_detach_background_macos(argc, argv);
        if (rc == 0) {
            /* Parent: the detached child continues. Exit like daemon()'s parent. */
            syslog(LOG_NOTICE, "[STARTUP] running in background");
            closelog();
            return 0;
        }
        if (rc < 0) {
            syslog(LOG_NOTICE, "[STARTUP] background detach failed");
            closelog();
            return 1;
        }
        MochadConfig.foreground = 1;
        syslog(LOG_NOTICE, "[STARTUP] running in background");
#else
        rc = daemon(0, 0);
        dbprintf("daemon() => %d\n", rc);
        syslog(LOG_NOTICE, "[STARTUP] running in background");
#endif
    } else {
        syslog(LOG_NOTICE, "[STARTUP] running in foreground");
    }

    /* Do real work */
    rc = mydaemon();

    /* Finish up */
    syslog(LOG_NOTICE, "[SHUTDOWN] terminated");
    closelog();
    return rc;
}
