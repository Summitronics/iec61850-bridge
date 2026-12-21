/*
 * iec61850d - IEC 61850 ACSI services as JSON-RPC 2.0 over a local socket.
 *
 * Copyright (C) 2026 Summitronics
 *
 * This program is free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Foundation, either
 * version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
 * PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "daemon.h"
#include "server.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(FILE* out)
{
    fprintf(out,
            "Usage: iec61850d --socket PATH [--tmp-dir DIR] [--verbose|--quiet]\n"
            "       iec61850d --capture-goose IFACE\n"
            "       iec61850d --version\n"
            "\n"
            "Serves IEC 61850 ACSI services as JSON-RPC 2.0 on a Unix socket (PATH, or @name for the\n"
            "abstract namespace). The first line on stdin is the one-time token clients must present\n"
            "in protocol.hello. Keep stdin open: the daemon exits when it closes. 'READY' is printed\n"
            "on stdout once the socket accepts connections.\n"
            "\n"
            "--capture-goose writes every GOOSE frame seen on IFACE to stdout as a pcap stream with\n"
            "nanosecond timestamps until stdin closes. It needs CAP_NET_RAW (root).\n");
}

static void on_signal(int sig)
{
    (void)sig;
    server_request_stop();
}

/* Reads the token byte by byte so nothing after the first line is buffered away. */
static bool read_token(char* out, size_t size)
{
    size_t n = 0;
    for (;;) {
        char ch;
        ssize_t r = read(STDIN_FILENO, &ch, 1);
        if (r <= 0)
            return false;
        if (ch == '\n')
            break;
        if (ch == '\r')
            continue;
        if (n + 1 >= size)
            return false;
        out[n++] = ch;
    }
    out[n] = '\0';
    return n >= 16;
}

int main(int argc, char** argv)
{
    const char* socket_path = NULL;
    const char* goose_iface = NULL;
    const char* tmp = getenv("TMPDIR");
    if (tmp && *tmp)
        snprintf(g_tmp_dir, sizeof(g_tmp_dir), "%s", tmp);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--socket") && i + 1 < argc)
            socket_path = argv[++i];
        else if (!strcmp(argv[i], "--capture-goose") && i + 1 < argc)
            goose_iface = argv[++i];
        else if (!strcmp(argv[i], "--tmp-dir") && i + 1 < argc)
            snprintf(g_tmp_dir, sizeof(g_tmp_dir), "%s", argv[++i]);
        else if (!strcmp(argv[i], "--verbose"))
            g_log_level = LOG_DEBUG;
        else if (!strcmp(argv[i], "--quiet"))
            g_log_level = LOG_ERROR;
        else if (!strcmp(argv[i], "--version")) {
            printf("iec61850d %s (protocol %s, libiec61850 %s, mbedtls %s)\n", IEC61850D_VERSION,
                   IEC61850D_PROTOCOL_VERSION, IEC61850D_LIBIEC61850_VERSION, IEC61850D_MBEDTLS_VERSION);
            return 0;
        }
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(stdout);
            return 0;
        }
        else {
            usage(stderr);
            return 2;
        }
    }
    if (goose_iface && !socket_path)
        return goose_capture_run(goose_iface);
    if (!socket_path || goose_iface) {
        usage(stderr);
        return 2;
    }

    char token[257];
    if (!read_token(token, sizeof(token))) {
        log_msg(LOG_ERROR, "expected a token of 16 to 256 characters as the first line on stdin");
        return 2;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    int rc = server_run(socket_path, token, STDIN_FILENO);
    memset(token, 0, sizeof(token));
    return rc;
}
