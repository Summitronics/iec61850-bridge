/*
 * iec61850d - associations: one worker thread per IED connection.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "daemon.h"
#include "server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void job_free(job* j)
{
    cJSON_Delete(j->id);
    cJSON_Delete(j->params);
    free(j);
}

static void* worker(void* arg)
{
    assoc* a = arg;
    for (;;) {
        pthread_mutex_lock(&a->lock);
        while (!a->head && !a->stopping)
            pthread_cond_wait(&a->cond, &a->lock);
        if (a->stopping) {
            pthread_mutex_unlock(&a->lock);
            break;
        }
        job* j = a->head;
        a->head = j->next;
        if (!a->head)
            a->tail = NULL;
        pthread_mutex_unlock(&a->lock);

        cJSON* result = NULL;
        rpc_error e = {0};
        service_fn fn = service_find(j->method);
        bool ok = fn && fn(a, j->params, &result, &e);
        if (!fn)
            rpc_set_error(&e, RPC_METHOD_NOT_FOUND, "unknown method '%s'", j->method);
        if (j->id) {
            if (ok)
                client_send_result(a->owner, j->id, result);
            else
                client_send_error(a->owner, j->id, &e);
            j->id = NULL;
        }
        else {
            cJSON_Delete(result);
            cJSON_Delete(e.data);
        }
        job_free(j);

        pthread_mutex_lock(&a->lock);
        bool finish = a->finish_after_job;
        pthread_mutex_unlock(&a->lock);
        if (finish) {
            server_post_dead(a);
            break;
        }
    }
    return NULL;
}

assoc* assoc_start(client* owner, const char* id)
{
    assoc* a = calloc(1, sizeof(assoc));
    if (!a)
        return NULL;
    snprintf(a->id, sizeof(a->id), "%s", id);
    a->owner = owner;
    pthread_mutex_init(&a->lock, NULL);
    pthread_cond_init(&a->cond, NULL);
    if (pthread_create(&a->thread, NULL, worker, a) != 0) {
        pthread_mutex_destroy(&a->lock);
        pthread_cond_destroy(&a->cond);
        free(a);
        return NULL;
    }
    return a;
}

void assoc_enqueue(assoc* a, cJSON* id, const char* method, cJSON* params)
{
    job* j = calloc(1, sizeof(job));
    j->id = id;
    snprintf(j->method, sizeof(j->method), "%s", method);
    j->params = params ? params : cJSON_CreateObject();
    pthread_mutex_lock(&a->lock);
    if (a->tail)
        a->tail->next = j;
    else
        a->head = j;
    a->tail = j;
    pthread_cond_signal(&a->cond);
    pthread_mutex_unlock(&a->lock);
}

const char* assoc_state_name(assoc* a)
{
    if (!a->connection)
        return "connecting";
    switch (IedConnection_getState(a->connection)) {
    case IED_STATE_CONNECTING: return "connecting";
    case IED_STATE_CONNECTED: return "connected";
    case IED_STATE_CLOSING: return "closing";
    default: return "closed";
    }
}

/* Main thread only. Blocks until the worker finishes its current request. */
void assoc_destroy(assoc* a)
{
    server_forget_dead(a);

    pthread_mutex_lock(&a->lock);
    a->stopping = true;
    a->closing_by_client = true;
    pthread_cond_signal(&a->cond);
    pthread_mutex_unlock(&a->lock);
    pthread_join(a->thread, NULL);

    for (control_entry* c = a->controls; c;) {
        control_entry* next = c->next;
        ControlObjectClient_destroy(c->control);
        free(c);
        c = next;
    }
    if (a->connection)
        IedConnection_destroy(a->connection);
    if (a->tls_config)
        TLSConfiguration_destroy(a->tls_config);
    if (a->auth)
        AcseAuthenticationParameter_destroy(a->auth);
    for (report_entry* r = a->reports; r;) {
        report_entry* next = r->next;
        free(r);
        r = next;
    }

    rpc_error e = {0};
    for (job* j = a->head; j;) {
        job* next = j->next;
        if (j->id) {
            rpc_set_error(&e, RPC_UNKNOWN_ASSOCIATION, "association %s was closed", a->id);
            client_send_error(a->owner, j->id, &e);
            j->id = NULL;
        }
        job_free(j);
        j = next;
    }
    pthread_mutex_destroy(&a->lock);
    pthread_cond_destroy(&a->cond);
    free(a);
}
