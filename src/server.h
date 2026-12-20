/*
 * iec61850d - socket server entry points.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef IEC61850D_SERVER_H
#define IEC61850D_SERVER_H

#include "daemon.h"

int server_run(const char* socket_path, const char* token, int lifeline_fd);
void server_request_stop(void);
void server_forget_dead(assoc* a);

#endif
