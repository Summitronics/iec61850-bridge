/*
 * iec61850d - socket server: framing, handshake, dispatch, client and association lifetime.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "daemon.h"
#include "server.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define HANDSHAKE_TIMEOUT_MS 5000

struct client {
    int fd; /* -1 once closed; writes hold write_lock */
    pthread_mutex_t write_lock;
    bool authenticated;
    bool close_after_flush;
    uint64_t accepted_at;
    uint8_t* buf;
    size_t len;
    size_t cap;
    assoc* assocs;
    int next_assoc;
    client* next;
};

static volatile sig_atomic_t g_stop;
static int g_wake_pipe[2] = {-1, -1};
static pthread_mutex_t g_dead_lock = PTHREAD_MUTEX_INITIALIZER;
static assoc* g_dead;
static client* g_clients;
static int g_client_count;
static const char* g_token;

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

void server_request_stop(void)
{
    g_stop = 1;
    if (g_wake_pipe[1] >= 0) {
        char b = 's';
        ssize_t r = write(g_wake_pipe[1], &b, 1);
        (void)r;
    }
}

static bool write_all(int fd, const void* data, size_t len)
{
    const uint8_t* p = data;
    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

void client_send(client* c, cJSON* message)
{
    char* text = cJSON_PrintUnformatted(message);
    cJSON_Delete(message);
    if (!text)
        return;
    size_t len = strlen(text);
    uint8_t header[4] = {(uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
    pthread_mutex_lock(&c->write_lock);
    if (c->fd >= 0 && (!write_all(c->fd, header, 4) || !write_all(c->fd, text, len))) {
        log_msg(LOG_ERROR, "write to client failed: %s", strerror(errno));
        shutdown(c->fd, SHUT_RDWR);
    }
    pthread_mutex_unlock(&c->write_lock);
    free(text);
}

static cJSON* envelope(cJSON* id)
{
    cJSON* msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
    cJSON_AddItemToObject(msg, "id", id ? id : cJSON_CreateNull());
    return msg;
}

void client_send_result(client* c, cJSON* id, cJSON* result)
{
    cJSON* msg = envelope(id);
    cJSON_AddItemToObject(msg, "result", result ? result : cJSON_CreateObject());
    client_send(c, msg);
}

void client_send_error(client* c, cJSON* id, rpc_error* e)
{
    cJSON* msg = envelope(id);
    cJSON_AddItemToObject(msg, "error", rpc_error_to_json(e));
    client_send(c, msg);
}

void client_notify(client* c, const char* method, cJSON* params)
{
    cJSON* msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
    cJSON_AddStringToObject(msg, "method", method);
    cJSON_AddItemToObject(msg, "params", params);
    client_send(c, msg);
}

void server_post_dead(assoc* a)
{
    pthread_mutex_lock(&g_dead_lock);
    if (!a->destroying && !a->queued_dead) {
        a->queued_dead = true;
        a->dead_next = g_dead;
        g_dead = a;
        char b = 'd';
        ssize_t r = write(g_wake_pipe[1], &b, 1);
        (void)r;
    }
    pthread_mutex_unlock(&g_dead_lock);
}

/* Called by assoc_destroy before it tears the association down. */
void server_forget_dead(assoc* a)
{
    pthread_mutex_lock(&g_dead_lock);
    a->destroying = true;
    if (a->queued_dead) {
        for (assoc** p = &g_dead; *p; p = &(*p)->dead_next) {
            if (*p == a) {
                *p = a->dead_next;
                break;
            }
        }
        a->queued_dead = false;
    }
    pthread_mutex_unlock(&g_dead_lock);
}

static void unlink_assoc(client* c, assoc* a)
{
    for (assoc** p = &c->assocs; *p; p = &(*p)->next) {
        if (*p == a) {
            *p = a->next;
            return;
        }
    }
}

static void reap_dead(void)
{
    for (;;) {
        pthread_mutex_lock(&g_dead_lock);
        assoc* a = g_dead;
        if (a) {
            g_dead = a->dead_next;
            a->queued_dead = false;
        }
        pthread_mutex_unlock(&g_dead_lock);
        if (!a)
            return;
        log_msg(LOG_INFO, "association %s closed", a->id);
        unlink_assoc(a->owner, a);
        assoc_destroy(a);
    }
}

static void client_close(client* c)
{
    pthread_mutex_lock(&c->write_lock);
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    pthread_mutex_unlock(&c->write_lock);
    while (c->assocs) {
        assoc* a = c->assocs;
        c->assocs = a->next;
        assoc_destroy(a);
    }
    for (client** p = &g_clients; *p; p = &(*p)->next) {
        if (*p == c) {
            *p = c->next;
            break;
        }
    }
    g_client_count--;
    pthread_mutex_destroy(&c->write_lock);
    free(c->buf);
    free(c);
    log_msg(LOG_INFO, "client disconnected");
}

static assoc* find_assoc(client* c, const char* id)
{
    for (assoc* a = c->assocs; a; a = a->next)
        if (!strcmp(a->id, id))
            return a;
    return NULL;
}

static cJSON* hello(client* c, cJSON* params, rpc_error* e)
{
    const char* token = param_string(params, "token", true, e);
    const char* version = param_string(params, "protocolVersion", true, e);
    if (!token || !version)
        return NULL;
    if (!constant_time_equals(token, g_token)) {
        rpc_set_error(e, RPC_UNAUTHORIZED, "invalid token");
        return NULL;
    }
    int client_major = atoi(version);
    int our_major = atoi(IEC61850D_PROTOCOL_VERSION);
    if (client_major != our_major) {
        rpc_set_error(e, RPC_VERSION_MISMATCH, "protocol version %s is not supported (daemon speaks %s)", version,
                      IEC61850D_PROTOCOL_VERSION);
        return NULL;
    }
    c->authenticated = true;
    const char* name = param_string(params, "client", false, e);
    log_msg(LOG_INFO, "client authenticated: %s", name ? name : "(unnamed)");

    cJSON* r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "protocolVersion", IEC61850D_PROTOCOL_VERSION);
    cJSON_AddStringToObject(r, "daemon", "iec61850d");
    cJSON_AddStringToObject(r, "version", IEC61850D_VERSION);
    cJSON* libs = cJSON_AddObjectToObject(r, "libraries");
    cJSON_AddStringToObject(libs, "libiec61850", IEC61850D_LIBIEC61850_VERSION);
    cJSON_AddStringToObject(libs, "mbedtls", IEC61850D_MBEDTLS_VERSION);
    static const char* features[] = {"model", "data", "dataSets", "reporting", "control", "settingGroups", "files", "tls", "network"};
    int count = sizeof(features) / sizeof(features[0]);
    cJSON_AddItemToObject(r, "features", cJSON_CreateStringArray(features, network_supported() ? count : count - 1));
    return r;
}

static cJSON* list_associations(client* c)
{
    cJSON* r = cJSON_CreateObject();
    cJSON* arr = cJSON_AddArrayToObject(r, "associations");
    for (assoc* a = c->assocs; a; a = a->next) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "association", a->id);
        cJSON_AddStringToObject(item, "host", a->host);
        cJSON_AddNumberToObject(item, "port", a->port);
        cJSON_AddBoolToObject(item, "tls", a->tls);
        cJSON_AddStringToObject(item, "state", assoc_state_name(a));
        cJSON_AddItemToArray(arr, item);
    }
    return r;
}

static void handle_message(client* c, const uint8_t* data, size_t len)
{
    rpc_error e = {0};
    cJSON* req = cJSON_ParseWithLength((const char*)data, len);
    if (!req) {
        rpc_set_error(&e, RPC_PARSE_ERROR, "invalid JSON");
        client_send_error(c, NULL, &e);
        return;
    }
    cJSON* id = cJSON_GetObjectItemCaseSensitive(req, "id");
    cJSON* method = cJSON_GetObjectItemCaseSensitive(req, "method");
    cJSON* params = cJSON_GetObjectItemCaseSensitive(req, "params");
    cJSON* version = cJSON_GetObjectItemCaseSensitive(req, "jsonrpc");
    if (id && !cJSON_IsNumber(id) && !cJSON_IsString(id))
        id = NULL;
    cJSON* reply_id = id ? cJSON_Duplicate(id, true) : NULL;

    if (!cJSON_IsObject(req) || !cJSON_IsString(version) || strcmp(version->valuestring, "2.0") ||
        !cJSON_IsString(method)) {
        rpc_set_error(&e, RPC_INVALID_REQUEST, "not a JSON-RPC 2.0 request");
        goto fail;
    }
    if (params && !cJSON_IsObject(params)) {
        rpc_set_error(&e, RPC_INVALID_PARAMS, "params must be an object");
        goto fail;
    }
    if (!params) {
        params = cJSON_CreateObject();
        cJSON_AddItemToObject(req, "params", params);
    }
    const char* m = method->valuestring;
    log_msg(LOG_DEBUG, "request %s", m);

    if (!c->authenticated) {
        if (strcmp(m, "protocol.hello")) {
            rpc_set_error(&e, RPC_UNAUTHORIZED, "the first request must be protocol.hello");
            c->close_after_flush = true;
            goto fail;
        }
        cJSON* r = hello(c, params, &e);
        if (!r) {
            c->close_after_flush = true;
            goto fail;
        }
        client_send_result(c, reply_id, r);
        cJSON_Delete(req);
        return;
    }

    if (!strcmp(m, "protocol.hello")) {
        rpc_set_error(&e, RPC_INVALID_REQUEST, "already authenticated");
        goto fail;
    }
    if (!strcmp(m, "daemon.shutdown")) {
        client_send_result(c, reply_id, NULL);
        server_request_stop();
        cJSON_Delete(req);
        return;
    }
    if (!strcmp(m, "listAssociations")) {
        client_send_result(c, reply_id, list_associations(c));
        cJSON_Delete(req);
        return;
    }
    if (!strcmp(m, "associate")) {
        int count = 0;
        for (assoc* a = c->assocs; a; a = a->next)
            count++;
        if (count >= MAX_ASSOCIATIONS_PER_CLIENT) {
            rpc_set_error(&e, RPC_LIMIT_EXCEEDED, "too many associations (limit %d)", MAX_ASSOCIATIONS_PER_CLIENT);
            goto fail;
        }
        char aid[16];
        snprintf(aid, sizeof(aid), "a%d", ++c->next_assoc);
        assoc* a = assoc_start(c, aid);
        if (!a) {
            rpc_set_error(&e, RPC_INTERNAL_ERROR, "cannot start association worker");
            goto fail;
        }
        a->next = c->assocs;
        c->assocs = a;
        assoc_enqueue(a, reply_id, m, cJSON_DetachItemFromObject(req, "params"));
        cJSON_Delete(req);
        return;
    }
    if (!service_find(m)) {
        rpc_set_error(&e, RPC_METHOD_NOT_FOUND, "unknown method '%s'", m);
        goto fail;
    }
    const char* aid = param_string(params, "association", true, &e);
    if (!aid)
        goto fail;
    assoc* a = find_assoc(c, aid);
    if (!a) {
        rpc_set_error(&e, RPC_UNKNOWN_ASSOCIATION, "unknown association '%s'", aid);
        goto fail;
    }
    assoc_enqueue(a, reply_id, m, cJSON_DetachItemFromObject(req, "params"));
    cJSON_Delete(req);
    return;

fail:
    if (reply_id || e.code == RPC_INVALID_REQUEST || e.code == RPC_PARSE_ERROR || c->close_after_flush)
        client_send_error(c, reply_id, &e);
    else
        cJSON_Delete(e.data);
    cJSON_Delete(req);
}

/* Returns false when the client must be closed. */
static bool client_read(client* c)
{
    if (c->cap - c->len < 65536) {
        size_t cap = c->cap ? c->cap * 2 : 131072;
        if (cap > MAX_FRAME_SIZE + 4 + 65536)
            cap = MAX_FRAME_SIZE + 4 + 65536;
        if (cap <= c->len)
            return false;
        uint8_t* nb = realloc(c->buf, cap);
        if (!nb)
            return false;
        c->buf = nb;
        c->cap = cap;
    }
    ssize_t n = recv(c->fd, c->buf + c->len, c->cap - c->len, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
        return true;
    if (n <= 0)
        return false;
    c->len += (size_t)n;

    size_t off = 0;
    while (c->len - off >= 4) {
        const uint8_t* p = c->buf + off;
        uint32_t flen = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        if (flen > MAX_FRAME_SIZE) {
            rpc_error e = {0};
            rpc_set_error(&e, RPC_LIMIT_EXCEEDED, "frame of %u bytes exceeds the %u byte limit", flen, MAX_FRAME_SIZE);
            client_send_error(c, NULL, &e);
            return false;
        }
        if (c->len - off - 4 < flen)
            break;
        handle_message(c, p + 4, flen);
        off += 4 + flen;
        if (c->close_after_flush || g_stop)
            break;
    }
    memmove(c->buf, c->buf + off, c->len - off);
    c->len -= off;
    return !c->close_after_flush;
}

static int listen_on(const char* path)
{
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(path);
    if (plen == 0 || plen >= sizeof(addr.sun_path)) {
        log_msg(LOG_ERROR, "socket path must be 1 to %zu bytes", sizeof(addr.sun_path) - 1);
        return -1;
    }
    socklen_t alen;
    if (path[0] == '@') {
        /* Linux abstract namespace */
        memcpy(addr.sun_path + 1, path + 1, plen - 1);
        alen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + plen);
    }
    else {
        memcpy(addr.sun_path, path, plen);
        alen = (socklen_t)sizeof(addr);
        unlink(path);
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        log_msg(LOG_ERROR, "socket: %s", strerror(errno));
        return -1;
    }
    mode_t old = umask(0177);
    int rc = bind(fd, (struct sockaddr*)&addr, alen);
    umask(old);
    if (rc < 0 || listen(fd, 4) < 0) {
        log_msg(LOG_ERROR, "cannot listen on %s: %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

int server_run(const char* socket_path, const char* token, int lifeline_fd)
{
    g_token = token;
    if (pipe(g_wake_pipe) < 0) {
        log_msg(LOG_ERROR, "pipe: %s", strerror(errno));
        return 1;
    }
    fcntl(g_wake_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(g_wake_pipe[1], F_SETFL, O_NONBLOCK);

    int lfd = listen_on(socket_path);
    if (lfd < 0)
        return 1;
    log_msg(LOG_INFO, "listening on %s (protocol %s, libiec61850 %s)", socket_path, IEC61850D_PROTOCOL_VERSION,
            IEC61850D_LIBIEC61850_VERSION);
    /* Tell the parent the socket is ready. */
    printf("READY\n");
    fflush(stdout);

    struct pollfd fds[3 + MAX_CLIENTS];
    client* polled[MAX_CLIENTS];

    while (!g_stop) {
        int n = 0;
        fds[n++] = (struct pollfd){.fd = lfd, .events = POLLIN};
        fds[n++] = (struct pollfd){.fd = g_wake_pipe[0], .events = POLLIN};
        fds[n++] = (struct pollfd){.fd = lifeline_fd, .events = POLLIN};
        int nc = 0;
        for (client* c = g_clients; c && nc < MAX_CLIENTS; c = c->next) {
            polled[nc++] = c;
            fds[n++] = (struct pollfd){.fd = c->fd, .events = POLLIN};
        }

        int rc = poll(fds, (nfds_t)n, 1000);
        if (rc < 0 && errno != EINTR) {
            log_msg(LOG_ERROR, "poll: %s", strerror(errno));
            break;
        }

        if (fds[2].revents) {
            char b[256];
            ssize_t r = read(lifeline_fd, b, sizeof(b));
            if (r <= 0) {
                log_msg(LOG_INFO, "stdin closed: parent is gone, exiting");
                break;
            }
        }
        if (fds[1].revents & POLLIN) {
            char b[64];
            while (read(g_wake_pipe[0], b, sizeof(b)) > 0) {
            }
        }
        reap_dead();

        for (int i = 0; i < nc; i++) {
            client* c = polled[i];
            short re = fds[3 + i].revents;
            if (re & (POLLIN | POLLHUP | POLLERR)) {
                if (!client_read(c)) {
                    client_close(c);
                    continue;
                }
            }
            if (!c->authenticated && monotonic_ms() - c->accepted_at > HANDSHAKE_TIMEOUT_MS) {
                log_msg(LOG_INFO, "client did not authenticate in time");
                client_close(c);
            }
        }

        if (fds[0].revents & POLLIN) {
            int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
            if (cfd >= 0) {
                if (g_client_count >= MAX_CLIENTS) {
                    log_msg(LOG_ERROR, "client limit reached, refusing connection");
                    client refused = {.fd = cfd, .write_lock = PTHREAD_MUTEX_INITIALIZER};
                    rpc_error e = {0};
                    rpc_set_error(&e, RPC_LIMIT_EXCEEDED, "too many clients (limit %d)", MAX_CLIENTS);
                    client_send_error(&refused, NULL, &e);
                    close(cfd);
                }
                else {
                    client* c = calloc(1, sizeof(client));
                    c->fd = cfd;
                    c->accepted_at = monotonic_ms();
                    pthread_mutex_init(&c->write_lock, NULL);
                    c->next = g_clients;
                    g_clients = c;
                    g_client_count++;
                    log_msg(LOG_INFO, "client connected");
                }
            }
        }
    }

    while (g_clients)
        client_close(g_clients);
    reap_dead();
    close(lfd);
    if (socket_path[0] != '@')
        unlink(socket_path);
    log_msg(LOG_INFO, "stopped");
    return 0;
}
