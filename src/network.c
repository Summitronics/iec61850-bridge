/*
 * Android networks for associations. A device can be on Wi-Fi with internet and on an Ethernet
 * adapter to the IEDs at once; without binding, traffic follows the default network. libIEC61850
 * creates and connects its socket inside IedConnection_connect, so on Android the link wraps
 * socket() (-Wl,--wrap=socket) and binds each TCP socket the calling thread opens to the network
 * that thread chose. Only an association's worker thread sets one, and only around its connect.
 */
#include "daemon.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/multinetwork.h>

static __thread net_handle_t thread_network;

int __real_socket(int domain, int type, int protocol);

int __wrap_socket(int domain, int type, int protocol)
{
    int fd = __real_socket(domain, type, protocol);
    if (fd < 0 || thread_network == 0 || (domain != AF_INET && domain != AF_INET6) || (type & 0xf) != SOCK_STREAM)
        return fd;
    if (android_setsocknetwork(thread_network, fd) != 0) {
        int err = errno;
        log_msg(LOG_ERROR, "cannot bind socket to network %llu: %s", (unsigned long long)thread_network, strerror(err));
        close(fd);
        errno = err;
        return -1;
    }
    return fd;
}

bool network_supported(void)
{
    return true;
}

void network_use(uint64_t handle)
{
    thread_network = (net_handle_t)handle;
}
#else
bool network_supported(void)
{
    return false;
}

void network_use(uint64_t handle)
{
    (void)handle;
}
#endif
