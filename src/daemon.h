/*
 * iec61850d - IEC 61850 ACSI services as JSON-RPC over a local socket.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef IEC61850D_DAEMON_H
#define IEC61850D_DAEMON_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "iec61850_client.h"

#define MAX_FRAME_SIZE (32u * 1024u * 1024u)
#define MAX_CLIENTS 4
#define MAX_ASSOCIATIONS_PER_CLIENT 16

/* JSON-RPC 2.0 codes, plus daemon codes in the implementation-defined range. */
#define RPC_PARSE_ERROR (-32700)
#define RPC_INVALID_REQUEST (-32600)
#define RPC_METHOD_NOT_FOUND (-32601)
#define RPC_INVALID_PARAMS (-32602)
#define RPC_INTERNAL_ERROR (-32603)
#define RPC_UNAUTHORIZED (-32001)
#define RPC_UNKNOWN_ASSOCIATION (-32002)
#define RPC_VERSION_MISMATCH (-32003)
#define RPC_LIMIT_EXCEEDED (-32004)

/* Service errors: 1-12 are the ServiceError values of IEC 61850-7-2. */
#define SE_INSTANCE_NOT_AVAILABLE 1
#define SE_INSTANCE_IN_USE 2
#define SE_ACCESS_VIOLATION 3
#define SE_ACCESS_NOT_ALLOWED_IN_CURRENT_STATE 4
#define SE_PARAMETER_VALUE_INAPPROPRIATE 5
#define SE_PARAMETER_VALUE_INCONSISTENT 6
#define SE_CLASS_NOT_SUPPORTED 7
#define SE_INSTANCE_LOCKED_BY_OTHER_CLIENT 8
#define SE_CONTROL_MUST_BE_SELECTED 9
#define SE_TYPE_CONFLICT 10
#define SE_FAILED_DUE_TO_COMMUNICATIONS_CONSTRAINT 11
#define SE_FAILED_DUE_TO_SERVER_CONSTRAINT 12
/* Communication errors, outside 7-2. */
#define SE_NOT_CONNECTED 100
#define SE_CONNECTION_LOST 101
#define SE_CONNECTION_REJECTED 102
#define SE_TIMEOUT 103
#define SE_SERVICE_NOT_SUPPORTED 104
#define SE_UNKNOWN 199

typedef struct {
    int code;
    char message[200];
    cJSON* data; /* optional, owned */
} rpc_error;

typedef struct client client;
typedef struct assoc assoc;

/* util.c */
enum { LOG_ERROR = 0, LOG_INFO = 1, LOG_DEBUG = 2 };
extern int g_log_level;
extern char g_tmp_dir[512];
void log_msg(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
char* base64_encode(const uint8_t* data, size_t len);
uint8_t* base64_decode(const char* text, size_t* out_len);
char* hex_encode(const uint8_t* data, size_t len);
uint8_t* hex_decode(const char* text, size_t* out_len);
void format_iso_ms(uint64_t ms, char out[40]);
bool parse_iso_ms(const char* text, uint64_t* ms);
bool constant_time_equals(const char* a, const char* b);

/* network.c: Android network handles (Network.getNetworkHandle()) for an association's TCP socket */
bool network_supported(void);
void network_use(uint64_t handle);

/* `--capture-goose IFACE`: GOOSE frames on IFACE to stdout as pcap until stdin closes; the exit status. */
int goose_capture_run(const char* iface);

void rpc_set_error(rpc_error* e, int code, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
void rpc_set_ied_error(rpc_error* e, IedClientError err, const char* what);
cJSON* rpc_error_to_json(rpc_error* e);
const char* service_error_name(int code);

const char* param_string(cJSON* params, const char* name, bool required, rpc_error* e);
bool param_int(cJSON* params, const char* name, long long* out, rpc_error* e);
bool param_bool(cJSON* params, const char* name, bool* out, rpc_error* e);
bool param_fc(cJSON* params, const char* name, FunctionalConstraint* out, bool required, rpc_error* e);

/* values.c */
cJSON* value_to_json(MmsValue* value);
const char* access_error_name(MmsDataAccessError err);
MmsValue* value_from_json(cJSON* json, rpc_error* e);
cJSON* typespec_to_json(MmsVariableSpecification* spec);
cJSON* reference_with_fc_to_json(const char* entry);
cJSON* string_list_to_json(LinkedList list);

/* server.c */
void client_send(client* c, cJSON* message);
void client_send_result(client* c, cJSON* id, cJSON* result);
void client_send_error(client* c, cJSON* id, rpc_error* e);
void client_notify(client* c, const char* method, cJSON* params);
void server_post_dead(assoc* a);

/* assoc.c */
typedef struct job {
    cJSON* id;
    char method[64];
    cJSON* params;
    struct job* next;
} job;

typedef struct control_entry {
    assoc* owner;
    char reference[160];
    ControlObjectClient control;
    struct control_entry* next;
} control_entry;

typedef struct report_entry {
    assoc* owner;
    char rcb[160];
    struct report_entry* next;
} report_entry;

struct assoc {
    char id[16];
    client* owner;

    IedConnection connection;
    TLSConfiguration tls_config;
    AcseAuthenticationParameter auth;
    char host[256];
    int port;
    bool tls;

    pthread_t thread;
    pthread_mutex_t lock; /* queue and flags below */
    pthread_cond_t cond;
    job* head;
    job* tail;
    bool stopping;
    bool connected;
    bool closing_by_client; /* release or abort requested: no connectionLost */
    bool finish_after_job;  /* worker posts the association as dead after this job */

    /* guarded by the server's dead-queue lock */
    bool destroying;
    bool queued_dead;
    assoc* dead_next;

    control_entry* controls; /* worker thread only */
    report_entry* reports;   /* worker thread only */

    assoc* next; /* owner's list, main thread only */
};

assoc* assoc_start(client* owner, const char* id);
void assoc_enqueue(assoc* a, cJSON* id, const char* method, cJSON* params);
void assoc_destroy(assoc* a);
const char* assoc_state_name(assoc* a);

/* services.c */
typedef bool (*service_fn)(assoc* a, cJSON* params, cJSON** result, rpc_error* e);
service_fn service_find(const char* method);

#endif
