/*
 * GOOSE capture: `iec61850d --capture-goose IFACE` writes every GOOSE frame (Ethertype 0x88B8,
 * with or without an 802.1Q tag) seen on IFACE to stdout as a pcap stream with nanosecond
 * timestamps, until stdin closes or a signal arrives. Decoding is the client's job. A raw
 * AF_PACKET socket needs CAP_NET_RAW, so on Android this mode only works when started through su.
 */
#include "daemon.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <sys/socket.h>

#define ETHERTYPE_GOOSE 0x88B8
#define SNAPLEN 65535

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static bool write_all(FILE* out, const void* data, size_t len)
{
    return fwrite(data, 1, len, out) == len;
}

static bool write_header(FILE* out)
{
    struct {
        uint32_t magic;
        uint16_t major, minor;
        int32_t zone;
        uint32_t sigfigs, snaplen, linktype;
    } h = {0xa1b23c4d, 2, 4, 0, 0, SNAPLEN, 1}; /* nanosecond pcap, LINKTYPE_ETHERNET */
    return write_all(out, &h, sizeof(h)) && fflush(out) == 0;
}

static bool is_goose(const uint8_t* frame, size_t len)
{
    if (len < 14)
        return false;
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    if (type == 0x8100 || type == 0x88A8)
        return len >= 18 && (uint16_t)(frame[16] << 8 | frame[17]) == ETHERTYPE_GOOSE;
    return type == ETHERTYPE_GOOSE;
}

static bool write_record(FILE* out, const struct timespec* ts, const uint8_t* frame, size_t len)
{
    uint32_t rec[4] = {(uint32_t)ts->tv_sec, (uint32_t)ts->tv_nsec, (uint32_t)len, (uint32_t)len};
    return write_all(out, rec, sizeof(rec)) && write_all(out, frame, len) && fflush(out) == 0;
}

int goose_capture_run(const char* iface)
{
    unsigned index = if_nametoindex(iface);
    if (index == 0) {
        log_msg(LOG_ERROR, "no network interface named %s", iface);
        return 2;
    }
    int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ALL));
    if (fd < 0) {
        log_msg(LOG_ERROR, "cannot open a raw socket: %s; GOOSE capture needs root (CAP_NET_RAW)", strerror(errno));
        return 3;
    }
    struct sockaddr_ll addr;
    memset(&addr, 0, sizeof(addr));
    addr.sll_family = AF_PACKET;
    addr.sll_protocol = htons(ETH_P_ALL);
    addr.sll_ifindex = (int)index;
    int on = 1;
    /* GOOSE goes to multicast addresses the interface may not have joined. */
    struct packet_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = (int)index;
    mreq.mr_type = PACKET_MR_ALLMULTI;
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
        setsockopt(fd, SOL_PACKET, PACKET_AUXDATA, &on, sizeof(on)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &on, sizeof(on)) != 0) {
        log_msg(LOG_ERROR, "cannot capture on %s: %s", iface, strerror(errno));
        close(fd);
        return 3;
    }
    if (setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0)
        log_msg(LOG_INFO, "cannot receive all multicast on %s: %s", iface, strerror(errno));

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (!write_header(stdout)) {
        close(fd);
        return 1;
    }
    log_msg(LOG_INFO, "capturing GOOSE on %s", iface);

    static uint8_t buf[SNAPLEN + 4];
    int rc = 0;
    while (!stop_requested) {
        struct pollfd fds[2] = {{fd, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
        int n = poll(fds, 2, 500);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            rc = 1;
            break;
        }
        if (fds[1].revents) {
            char ch;
            if (read(STDIN_FILENO, &ch, 1) <= 0)
                break;
        }
        if (!(fds[0].revents & POLLIN))
            continue;

        /* Room for an 802.1Q tag the kernel took off the frame, put back after the MACs. */
        struct iovec iov = {buf + 4, SNAPLEN};
        union {
            struct cmsghdr align;
            char data[CMSG_SPACE(sizeof(struct tpacket_auxdata)) + CMSG_SPACE(sizeof(struct timespec))];
        } control;
        struct sockaddr_ll from;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_name = &from;
        msg.msg_namelen = sizeof(from);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control.data;
        msg.msg_controllen = sizeof(control.data);
        ssize_t len = recvmsg(fd, &msg, MSG_DONTWAIT);
        if (len < 0) {
            if (errno == EAGAIN || errno == EINTR)
                continue;
            log_msg(LOG_ERROR, "capture on %s failed: %s", iface, strerror(errno));
            rc = 1;
            break;
        }
        /* Loopback delivers each sent frame twice; keep the incoming copy. */
        if (from.sll_pkttype == PACKET_OUTGOING)
            continue;

        struct timespec ts = {0, 0};
        uint8_t* frame = buf + 4;
        size_t size = (size_t)len;
        for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SO_TIMESTAMPNS) {
                memcpy(&ts, CMSG_DATA(c), sizeof(ts));
            }
            else if (c->cmsg_level == SOL_PACKET && c->cmsg_type == PACKET_AUXDATA && size >= 12) {
                struct tpacket_auxdata aux;
                memcpy(&aux, CMSG_DATA(c), sizeof(aux));
                if (aux.tp_status & TP_STATUS_VLAN_VALID) {
                    uint16_t tpid = (aux.tp_status & TP_STATUS_VLAN_TPID_VALID) ? aux.tp_vlan_tpid : 0x8100;
                    memmove(buf, buf + 4, 12);
                    frame = buf;
                    frame[12] = (uint8_t)(tpid >> 8);
                    frame[13] = (uint8_t)tpid;
                    frame[14] = (uint8_t)(aux.tp_vlan_tci >> 8);
                    frame[15] = (uint8_t)aux.tp_vlan_tci;
                    size += 4;
                }
            }
        }
        if (ts.tv_sec == 0)
            clock_gettime(CLOCK_REALTIME, &ts);
        if (!is_goose(frame, size))
            continue;
        if (!write_record(stdout, &ts, frame, size)) {
            rc = 0; /* the reader went away */
            break;
        }
    }
    close(fd);
    return rc;
}
#else
int goose_capture_run(const char* iface)
{
    (void)iface;
    log_msg(LOG_ERROR, "GOOSE capture needs Linux or Android");
    return 3;
}
#endif
