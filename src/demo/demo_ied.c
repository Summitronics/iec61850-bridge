/*
 * iec61850-demo-ied - a simulated feeder bay IED (demo/substation.scd) for demos and first runs.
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
#include "demo_model.h"

#include <iec61850_server.h>
#include <iec61850_config_file_parser.h>
#include <hal_thread.h>
#include <hal_time.h>

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TICK_MS 200
#define BREAKER_TRAVEL_MS 600
#define DISCONNECTOR_TRAVEL_MS 2000
#define TRIP_HOLD_MS 2000
#define TRIP_TRAVEL_MS 60
#define NOMINAL_PHASE_VOLTAGE 6351.0f /* 11 kV / sqrt(3) */

static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(FILE* out)
{
    fprintf(out,
            "Usage: iec61850-demo-ied [--port N] [--bind ADDRESS] [--verbose]\n"
            "       iec61850-demo-ied --version\n"
            "\n"
            "Serves a simulated 11 kV feeder bay (IED 'Demo') over MMS, by default on 127.0.0.1\n"
            "port 10102. It runs until SIGINT or SIGTERM, or until stdin closes, so a parent\n"
            "process can keep stdin open as a lifeline. 'READY' is printed on stdout once the\n"
            "server accepts connections.\n");
}

static DataAttribute* attr(IedModel* model, const char* ref)
{
    DataAttribute* da = (DataAttribute*)IedModel_getModelNodeByObjectReference(model, ref);
    if (!da) {
        fprintf(stderr, "iec61850-demo-ied: %s is missing from the model\n", ref);
        exit(1);
    }
    return da;
}

static DataObject* object(IedModel* model, const char* ref)
{
    return (DataObject*)attr(model, ref);
}

/* A switch (circuit breaker or disconnector), its controlling CSWI and its operation counter. */
typedef struct {
    const char* name;
    int travel_ms;
    DataAttribute* pos;
    DataAttribute* pos_t;
    DataAttribute* cswi_pos;
    DataAttribute* cswi_pos_t;
    DataAttribute* op_cnt;
    DataAttribute* op_cnt_t;
    /* Guarded by g_lock. */
    bool closed;
    bool moving;
    bool target;
    bool operating;
    bool published_moving;
    uint64_t arrives_at;
    int operations;
} Switch;

typedef struct {
    DataAttribute* mag;
    DataAttribute* t;
} Measurement;

static IedServer g_server;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Switch g_breaker = { .name = "breaker", .travel_ms = BREAKER_TRAVEL_MS, .closed = true };
static Switch g_disconnector = { .name = "disconnector", .travel_ms = DISCONNECTOR_TRAVEL_MS, .closed = true };
static bool g_verbose;

static void log_debug(const char* fmt, const char* arg)
{
    if (g_verbose) {
        fprintf(stderr, "iec61850-demo-ied: ");
        fprintf(stderr, fmt, arg);
        fputc('\n', stderr);
    }
}

static Dbpos dbpos(bool closed)
{
    return closed ? DBPOS_ON : DBPOS_OFF;
}

/* Updates the model with a switch's position; the caller holds the data model lock. */
static void publish_switch(Switch* sw, Dbpos pos, int operations, uint64_t now)
{
    IedServer_updateDbposValue(g_server, sw->pos, pos);
    IedServer_updateUTCTimeAttributeValue(g_server, sw->pos_t, now);
    IedServer_updateDbposValue(g_server, sw->cswi_pos, pos);
    IedServer_updateUTCTimeAttributeValue(g_server, sw->cswi_pos_t, now);
    IedServer_updateInt32AttributeValue(g_server, sw->op_cnt, operations);
    IedServer_updateUTCTimeAttributeValue(g_server, sw->op_cnt_t, now);
}

/* Starts moving [sw] towards [closed]; returns false if it is there already. Holds g_lock. */
static bool start_move(Switch* sw, bool closed, uint64_t now, int travel_ms)
{
    if (!sw->moving && sw->closed == closed)
        return false;
    sw->moving = true;
    sw->target = closed;
    sw->arrives_at = now + (uint64_t)travel_ms;
    return true;
}

static CheckHandlerResult check_switch(ControlAction action, void* parameter, MmsValue* ctlVal, bool test,
                                       bool interlockCheck)
{
    (void)test;
    (void)interlockCheck;
    Switch* sw = parameter;
    CheckHandlerResult result = CONTROL_ACCEPTED;
    pthread_mutex_lock(&g_lock);
    /* A select without a value (sbo-with-normal-security) carries no ctlVal to check. */
    bool closed = ctlVal ? MmsValue_getBoolean(ctlVal) : !sw->closed;
    if (sw->moving)
        ControlAction_setAddCause(action, ADD_CAUSE_COMMAND_ALREADY_IN_EXECUTION), result = CONTROL_TEMPORARILY_UNAVAILABLE;
    else if (sw->closed == closed)
        ControlAction_setAddCause(action, ADD_CAUSE_POSITION_REACHED), result = CONTROL_OBJECT_ACCESS_DENIED;
    /* The disconnector must never break load current, so it only moves with the breaker open. */
    else if (sw == &g_disconnector && (g_breaker.closed || g_breaker.moving))
        ControlAction_setAddCause(action, ADD_CAUSE_BLOCKED_BY_INTERLOCKING), result = CONTROL_OBJECT_ACCESS_DENIED;
    pthread_mutex_unlock(&g_lock);
    if (result != CONTROL_ACCEPTED)
        log_debug("refused to operate the %s", sw->name);
    return result;
}

/* Called again while it returns WAITING, so enhanced-security controls terminate on arrival. */
static ControlHandlerResult operate_switch(ControlAction action, void* parameter, MmsValue* ctlVal, bool test)
{
    (void)action;
    Switch* sw = parameter;
    if (test)
        return CONTROL_RESULT_OK;
    ControlHandlerResult result = CONTROL_RESULT_WAITING;
    pthread_mutex_lock(&g_lock);
    if (!sw->operating) {
        sw->operating = start_move(sw, MmsValue_getBoolean(ctlVal), Hal_getTimeInMs(), sw->travel_ms);
        if (!sw->operating)
            result = CONTROL_RESULT_OK;
    }
    else if (!sw->moving) {
        sw->operating = false;
        result = sw->closed == MmsValue_getBoolean(ctlVal) ? CONTROL_RESULT_OK : CONTROL_RESULT_FAILED;
    }
    pthread_mutex_unlock(&g_lock);
    if (result == CONTROL_RESULT_WAITING)
        log_debug("operating the %s", sw->name);
    return result;
}

typedef struct {
    DataAttribute* stVal;
    DataAttribute* ind;
    DataAttribute* t;
    DataAttribute* ind_t;
} Lamp;

static ControlHandlerResult operate_lamp(ControlAction action, void* parameter, MmsValue* ctlVal, bool test)
{
    (void)action;
    Lamp* lamp = parameter;
    if (test)
        return CONTROL_RESULT_OK;
    uint64_t now = Hal_getTimeInMs();
    bool on = MmsValue_getBoolean(ctlVal);
    IedServer_updateBooleanAttributeValue(g_server, lamp->stVal, on);
    IedServer_updateUTCTimeAttributeValue(g_server, lamp->t, now);
    IedServer_updateBooleanAttributeValue(g_server, lamp->ind, on);
    IedServer_updateUTCTimeAttributeValue(g_server, lamp->ind_t, now);
    return CONTROL_RESULT_OK;
}

static MmsDataAccessError write_start_value(DataAttribute* da, MmsValue* value, ClientConnection connection,
                                            void* parameter)
{
    (void)da, (void)connection, (void)parameter;
    float f = MmsValue_toFloat(value);
    return (f >= 10.0f && f <= 5000.0f) ? DATA_ACCESS_ERROR_SUCCESS : DATA_ACCESS_ERROR_OBJECT_VALUE_INVALID;
}

static MmsDataAccessError write_operate_delay(DataAttribute* da, MmsValue* value, ClientConnection connection,
                                              void* parameter)
{
    (void)da, (void)connection, (void)parameter;
    int32_t ms = MmsValue_toInt32(value);
    return (ms >= 0 && ms <= 10000) ? DATA_ACCESS_ERROR_SUCCESS : DATA_ACCESS_ERROR_OBJECT_VALUE_INVALID;
}

static void update_measurement(Measurement* m, float value, uint64_t now)
{
    IedServer_updateFloatAttributeValue(g_server, m->mag, value);
    IedServer_updateUTCTimeAttributeValue(g_server, m->t, now);
}

static Measurement measurement(IedModel* model, const char* object_ref, const char* value_path)
{
    char ref[160];
    Measurement m;
    snprintf(ref, sizeof(ref), "%s.%s", object_ref, value_path);
    m.mag = attr(model, ref);
    snprintf(ref, sizeof(ref), "%s.t", object_ref);
    m.t = attr(model, ref);
    return m;
}

static IedModel* load_model(void)
{
    FILE* f = fmemopen((void*)demo_model_cfg, sizeof(demo_model_cfg), "r");
    if (!f) {
        fprintf(stderr, "iec61850-demo-ied: fmemopen: %s\n", strerror(errno));
        return NULL;
    }
    IedModel* model = ConfigFileParser_createModelFromConfigFile((FileHandle)f);
    fclose(f);
    return model;
}

/* Returns true once stdin has closed; anything written to it is discarded. */
static bool stdin_closed(void)
{
    struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };
    if (poll(&p, 1, 0) <= 0)
        return false;
    if (p.revents & POLLNVAL)
        return true;
    char buf[64];
    return read(STDIN_FILENO, buf, sizeof(buf)) <= 0;
}

int main(int argc, char** argv)
{
    int port = 10102;
    const char* bind = "127.0.0.1";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc)
            port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bind") && i + 1 < argc)
            bind = argv[++i];
        else if (!strcmp(argv[i], "--verbose"))
            g_verbose = true;
        else if (!strcmp(argv[i], "--version")) {
            printf("iec61850-demo-ied %s (libiec61850 %s)\n", IEC61850D_VERSION, IEC61850D_LIBIEC61850_VERSION);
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
    if (port <= 0 || port > 65535) {
        usage(stderr);
        return 2;
    }

    IedModel* model = load_model();
    if (!model) {
        fprintf(stderr, "iec61850-demo-ied: the embedded model does not parse\n");
        return 1;
    }

    IedServerConfig config = IedServerConfig_create();
    IedServerConfig_setEdition(config, IEC_61850_EDITION_2);
    g_server = IedServer_createWithConfig(model, NULL, config);
    IedServerConfig_destroy(config);
    IedServer_setServerIdentity(g_server, "Summitronics", "Demo IED", IEC61850D_VERSION);
    IedServer_setLocalIpAddress(g_server, bind);

    g_breaker.pos = attr(model, "DemoCtrl/XCBR1.Pos.stVal");
    g_breaker.pos_t = attr(model, "DemoCtrl/XCBR1.Pos.t");
    g_breaker.cswi_pos = attr(model, "DemoCtrl/CSWI1.Pos.stVal");
    g_breaker.cswi_pos_t = attr(model, "DemoCtrl/CSWI1.Pos.t");
    g_breaker.op_cnt = attr(model, "DemoCtrl/XCBR1.OpCnt.stVal");
    g_breaker.op_cnt_t = attr(model, "DemoCtrl/XCBR1.OpCnt.t");
    g_disconnector.pos = attr(model, "DemoCtrl/XSWI1.Pos.stVal");
    g_disconnector.pos_t = attr(model, "DemoCtrl/XSWI1.Pos.t");
    g_disconnector.cswi_pos = attr(model, "DemoCtrl/CSWI2.Pos.stVal");
    g_disconnector.cswi_pos_t = attr(model, "DemoCtrl/CSWI2.Pos.t");
    g_disconnector.op_cnt = attr(model, "DemoCtrl/XSWI1.OpCnt.stVal");
    g_disconnector.op_cnt_t = attr(model, "DemoCtrl/XSWI1.OpCnt.t");

    Switch* switches[] = { &g_breaker, &g_disconnector };
    DataObject* controls[] = { object(model, "DemoCtrl/CSWI1.Pos"), object(model, "DemoCtrl/CSWI2.Pos") };
    for (int i = 0; i < 2; i++) {
        IedServer_setPerformCheckHandler(g_server, controls[i], check_switch, switches[i]);
        IedServer_setControlHandler(g_server, controls[i], operate_switch, switches[i]);
    }

    Lamp lamp = {
        .stVal = attr(model, "DemoCtrl/GGIO1.SPCSO1.stVal"),
        .t = attr(model, "DemoCtrl/GGIO1.SPCSO1.t"),
        .ind = attr(model, "DemoCtrl/GGIO1.Ind1.stVal"),
        .ind_t = attr(model, "DemoCtrl/GGIO1.Ind1.t"),
    };
    IedServer_setControlHandler(g_server, object(model, "DemoCtrl/GGIO1.SPCSO1"), operate_lamp, &lamp);

    DataAttribute* start_value = attr(model, "DemoProt/PTOC1.StrVal.setMag.f");
    DataAttribute* operate_delay = attr(model, "DemoProt/PTOC1.OpDlTmms.setVal");
    IedServer_setWriteAccessPolicy(g_server, IEC61850_FC_SP, ACCESS_POLICY_ALLOW);
    IedServer_handleWriteAccess(g_server, start_value, write_start_value, NULL);
    IedServer_handleWriteAccess(g_server, operate_delay, write_operate_delay, NULL);

    DataAttribute* str_general = attr(model, "DemoProt/PTOC1.Str.general");
    DataAttribute* str_dir = attr(model, "DemoProt/PTOC1.Str.dirGeneral");
    DataAttribute* str_t = attr(model, "DemoProt/PTOC1.Str.t");
    DataAttribute* op_general = attr(model, "DemoProt/PTOC1.Op.general");
    DataAttribute* op_t = attr(model, "DemoProt/PTOC1.Op.t");
    DataAttribute* tr_general = attr(model, "DemoProt/PTRC1.Tr.general");
    DataAttribute* tr_t = attr(model, "DemoProt/PTRC1.Tr.t");

    Measurement tot_w = measurement(model, "DemoMeas/MMXU1.TotW", "mag.f");
    Measurement tot_var = measurement(model, "DemoMeas/MMXU1.TotVAr", "mag.f");
    Measurement tot_pf = measurement(model, "DemoMeas/MMXU1.TotPF", "mag.f");
    Measurement hz = measurement(model, "DemoMeas/MMXU1.Hz", "mag.f");
    static const char* phases[] = { "phsA", "phsB", "phsC" };
    Measurement amps[3], volts[3];
    for (int i = 0; i < 3; i++) {
        char ref[64];
        snprintf(ref, sizeof(ref), "DemoMeas/MMXU1.A.%s", phases[i]);
        amps[i] = measurement(model, ref, "cVal.mag.f");
        snprintf(ref, sizeof(ref), "DemoMeas/MMXU1.PhV.%s", phases[i]);
        volts[i] = measurement(model, ref, "cVal.mag.f");
    }

    uint64_t now = Hal_getTimeInMs();
    IedServer_lockDataModel(g_server);
    for (int i = 0; i < 2; i++)
        publish_switch(switches[i], DBPOS_ON, 0, now);
    IedServer_updateUTCTimeAttributeValue(g_server, lamp.t, now);
    IedServer_updateUTCTimeAttributeValue(g_server, lamp.ind_t, now);
    IedServer_updateUTCTimeAttributeValue(g_server, str_t, now);
    IedServer_updateUTCTimeAttributeValue(g_server, op_t, now);
    IedServer_updateUTCTimeAttributeValue(g_server, tr_t, now);
    IedServer_unlockDataModel(g_server);

    IedServer_start(g_server, port);
    if (!IedServer_isRunning(g_server)) {
        fprintf(stderr, "iec61850-demo-ied: cannot listen on %s port %d\n", bind, port);
        IedServer_destroy(g_server);
        IedModel_destroy(model);
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    const uint64_t started = now;
    uint64_t pickup_since = 0, dropout_since = 0;
    bool started_flag = false, tripped = false, ready = false;
    while (!g_stop && !stdin_closed()) {
        if (ready)
            Thread_sleep(TICK_MS);
        now = Hal_getTimeInMs();
        double s = (double)(now - started) / 1000.0;

        /* Advance moving switches; a protection trip opens the breaker. */
        Dbpos positions[2];
        int operations[2];
        bool changed[2] = { false, false };
        pthread_mutex_lock(&g_lock);
        if (tripped && g_breaker.closed && !g_breaker.moving)
            start_move(&g_breaker, false, now, TRIP_TRAVEL_MS);
        for (int i = 0; i < 2; i++) {
            Switch* sw = switches[i];
            if (sw->moving && now >= sw->arrives_at) {
                sw->moving = false;
                sw->closed = sw->target;
                sw->operations++;
                changed[i] = true;
            }
            else if (sw->moving && !sw->published_moving) {
                changed[i] = true;
            }
            sw->published_moving = sw->moving;
            positions[i] = sw->moving ? DBPOS_INTERMEDIATE_STATE : dbpos(sw->closed);
            operations[i] = sw->operations;
        }
        bool energized = g_breaker.closed && !g_breaker.moving && g_disconnector.closed;
        bool busbar = g_disconnector.closed && !g_disconnector.moving;
        pthread_mutex_unlock(&g_lock);

        /* A daily-looking load curve around 6.5 MW with a little noise. */
        float p = energized ? (float)(6.5e6 + 1.5e6 * sin(s / 30.0) + 4e4 * sin(s * 1.7)) : 0.0f;
        float q = energized ? 0.33f * p : 0.0f;
        float pf = energized ? p / sqrtf(p * p + q * q) : 0.0f;
        float f = (float)(50.0 + 0.02 * sin(s / 7.0));
        float v[3], a[3];
        for (int i = 0; i < 3; i++) {
            v[i] = busbar ? NOMINAL_PHASE_VOLTAGE * (float)(1.0 + 0.004 * sin(s / 5.0 + i)) : 0.0f;
            a[i] = energized ? sqrtf(p * p + q * q) / (3.0f * v[i]) * (float)(1.0 + 0.01 * (i - 1)) : 0.0f;
        }
        float max_a = fmaxf(a[0], fmaxf(a[1], a[2]));

        IedServer_lockDataModel(g_server);
        for (int i = 0; i < 2; i++)
            if (changed[i])
                publish_switch(switches[i], positions[i], operations[i], now);
        update_measurement(&tot_w, p, now);
        update_measurement(&tot_var, q, now);
        update_measurement(&tot_pf, pf, now);
        update_measurement(&hz, f, now);
        for (int i = 0; i < 3; i++) {
            update_measurement(&amps[i], a[i], now);
            update_measurement(&volts[i], v[i], now);
        }

        /* Definite-time overcurrent: start above StrVal, trip after OpDlTmms, reset after a hold time. */
        float pickup = IedServer_getFloatAttributeValue(g_server, start_value);
        int32_t delay = IedServer_getInt32AttributeValue(g_server, operate_delay);
        if (max_a > pickup) {
            dropout_since = 0;
            if (!started_flag) {
                started_flag = true;
                pickup_since = now;
                IedServer_updateBooleanAttributeValue(g_server, str_general, true);
                IedServer_updateInt32AttributeValue(g_server, str_dir, 1);
                IedServer_updateUTCTimeAttributeValue(g_server, str_t, now);
            }
            if (!tripped && now - pickup_since >= (uint64_t)delay) {
                tripped = true;
                IedServer_updateBooleanAttributeValue(g_server, op_general, true);
                IedServer_updateUTCTimeAttributeValue(g_server, op_t, now);
                IedServer_updateBooleanAttributeValue(g_server, tr_general, true);
                IedServer_updateUTCTimeAttributeValue(g_server, tr_t, now);
                log_debug("%s", "overcurrent trip");
            }
        }
        else if (started_flag || tripped) {
            if (!dropout_since)
                dropout_since = now;
            if (!tripped || now - dropout_since >= TRIP_HOLD_MS) {
                started_flag = tripped = false;
                IedServer_updateBooleanAttributeValue(g_server, str_general, false);
                IedServer_updateInt32AttributeValue(g_server, str_dir, 0);
                IedServer_updateUTCTimeAttributeValue(g_server, str_t, now);
                IedServer_updateBooleanAttributeValue(g_server, op_general, false);
                IedServer_updateUTCTimeAttributeValue(g_server, op_t, now);
                IedServer_updateBooleanAttributeValue(g_server, tr_general, false);
                IedServer_updateUTCTimeAttributeValue(g_server, tr_t, now);
            }
        }
        IedServer_unlockDataModel(g_server);

        /* Clients only see simulated values. */
        if (!ready) {
            ready = true;
            printf("READY\n");
            fflush(stdout);
        }
    }

    IedServer_stop(g_server);
    IedServer_destroy(g_server);
    IedModel_destroy(model);
    return 0;
}
