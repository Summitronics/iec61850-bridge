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

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TICK_MS 200
#define BREAKER_TRAVEL_MS 600
#define DISCONNECTOR_TRAVEL_MS 2000
#define TRIP_HOLD_MS 2000
#define TRIP_TRAVEL_MS 60
#define NOMINAL_PHASE_VOLTAGE 6351.0f /* 11 kV / sqrt(3) */
#define SAMPLE_RATE 1000              /* COMTRADE samples per second, 20 per 50 Hz cycle */
#define RECORD_PRE_MS 100
#define RECORD_POST_MS 100
#define EVENT_LOG_MAX 65536

static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(FILE* out)
{
    fprintf(out,
            "Usage: iec61850-demo-ied [--port N] [--bind ADDRESS] [--files DIR] [--verbose]\n"
            "       iec61850-demo-ied --version\n"
            "\n"
            "Serves a simulated 11 kV feeder bay (IED 'Demo') over MMS, by default on 127.0.0.1\n"
            "port 10102. It runs until SIGINT or SIGTERM, or until stdin closes, so a parent\n"
            "process can keep stdin open as a lifeline. 'READY' is printed on stdout once the\n"
            "server accepts connections.\n"
            "\n"
            "--files DIR serves DIR through the MMS file services: a COMTRADE fault record in\n"
            "COMTRADE/, a new one after every protection trip, and an event log in LOG/.\n");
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
static const char* g_files; /* the file service directory, with a trailing '/', or NULL */
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;

/* The high-set stage's settings per setting group: group 1 normal, group 2 maintenance. */
typedef struct {
    float start;
    int32_t delay_ms;
} StageSettings;

typedef struct {
    DataAttribute* start;
    DataAttribute* delay;
    DataAttribute* start_edit;
    DataAttribute* delay_edit;
    StageSettings groups[2];
} GroupedStage;

static GroupedStage g_high_set = { .groups = { { 1500.0f, 100 }, { 600.0f, 0 } } };

static void log_debug(const char* fmt, const char* arg)
{
    if (g_verbose) {
        fprintf(stderr, "iec61850-demo-ied: ");
        fprintf(stderr, fmt, arg);
        fputc('\n', stderr);
    }
}

/* "2026-12-20T09:41:07.312Z" */
static void format_time(char* out, size_t size, uint64_t ms, bool compact)
{
    time_t secs = (time_t)(ms / 1000);
    struct tm tm;
    gmtime_r(&secs, &tm);
    if (compact)
        strftime(out, size, "%Y%m%d_%H%M%S", &tm);
    else {
        char date[32];
        strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &tm);
        snprintf(out, size, "%s.%03dZ", date, (int)(ms % 1000));
    }
}

/* Appends a line to LOG/events.log, starting it again past EVENT_LOG_MAX bytes. */
static void log_event(const char* fmt, ...)
{
    if (!g_files)
        return;
    char path[512], line[256], when[40];
    format_time(when, sizeof(when), Hal_getTimeInMs(), false);
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    snprintf(path, sizeof(path), "%sLOG/events.log", g_files);
    pthread_mutex_lock(&g_log_lock);
    struct stat st;
    FILE* f = fopen(path, stat(path, &st) == 0 && st.st_size > EVENT_LOG_MAX ? "w" : "a");
    if (f) {
        fprintf(f, "%s %s\n", when, line);
        fclose(f);
    }
    pthread_mutex_unlock(&g_log_lock);
}

/* RMS currents and voltages of the three phases. */
typedef struct {
    float a[3];
    float v[3];
} Phasors;

/*
 * Writes an ASCII COMTRADE (IEEE C37.111-1999) record to COMTRADE/: RECORD_PRE_MS of [pre],
 * [fault_ms] of [fault] from the trigger, then the breaker open with no current.
 */
static void write_record(uint64_t trigger_ms, Phasors pre, Phasors fault, int fault_ms)
{
    if (!g_files)
        return;
    char base[512], path[600], name[32], first[40], trigger[40];
    format_time(name, sizeof(name), trigger_ms, true);
    snprintf(base, sizeof(base), "%sCOMTRADE/DemoProt_%s", g_files, name);
    static const char* ids[] = { "IA", "IB", "IC", "UA", "UB", "UC" };
    static const char* phases[] = { "A", "B", "C" };
    const float scale[] = { 0.2f, 1.0f }; /* A and V per count, for up to 6.5 kA and 32 kV peak */
    int samples = (RECORD_PRE_MS + fault_ms + RECORD_POST_MS) * SAMPLE_RATE / 1000;

    snprintf(path, sizeof(path), "%s.cfg", base);
    FILE* f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "Demo,DemoProt,1999\r\n6,6A,0D\r\n");
    for (int ch = 0; ch < 6; ch++)
        fprintf(f, "%d,%s,%s,Feeder 1,%s,%g,0,0,-32767,32767,1,1,P\r\n", ch + 1, ids[ch], phases[ch % 3],
                ch < 3 ? "A" : "V", scale[ch / 3]);
    time_t secs = (time_t)((trigger_ms - RECORD_PRE_MS) / 1000);
    struct tm tm;
    gmtime_r(&secs, &tm);
    strftime(first, sizeof(first), "%d/%m/%Y,%H:%M:%S", &tm);
    secs = (time_t)(trigger_ms / 1000);
    gmtime_r(&secs, &tm);
    strftime(trigger, sizeof(trigger), "%d/%m/%Y,%H:%M:%S", &tm);
    fprintf(f, "50\r\n1\r\n%d,%d\r\n%s.%06d\r\n%s.%06d\r\nASCII\r\n1\r\n", SAMPLE_RATE, samples, first,
            (int)((trigger_ms - RECORD_PRE_MS) % 1000) * 1000, trigger, (int)(trigger_ms % 1000) * 1000);
    fclose(f);

    snprintf(path, sizeof(path), "%s.dat", base);
    f = fopen(path, "w");
    if (!f)
        return;
    for (int n = 0; n < samples; n++) {
        int ms = n * 1000 / SAMPLE_RATE - RECORD_PRE_MS;
        const Phasors* p = ms < 0 ? &pre : &fault;
        bool open = ms >= fault_ms;
        fprintf(f, "%d,%d", n + 1, n * 1000000 / SAMPLE_RATE);
        for (int ch = 0; ch < 6; ch++) {
            int phase = ch % 3;
            double angle = 2.0 * M_PI * 50.0 * n / SAMPLE_RATE - phase * 2.0 * M_PI / 3.0;
            double rms = ch < 3 ? (open ? 0.0 : p->a[phase]) : (open ? pre.v[phase] : p->v[phase]);
            /* Currents lag the voltages by about 20 degrees at the demo's power factor. */
            double value = M_SQRT2 * rms * sin(angle - (ch < 3 ? 0.35 : 0.0));
            fprintf(f, ",%d", (int)lround(value / scale[ch / 3]));
        }
        fprintf(f, "\r\n");
    }
    fclose(f);
    log_debug("wrote the COMTRADE record %s", base);
}

static bool has_records(void)
{
    char path[512];
    snprintf(path, sizeof(path), "%sCOMTRADE", g_files);
    DIR* dir = opendir(path);
    if (!dir)
        return false;
    struct dirent* e;
    bool found = false;
    while (!found && (e = readdir(dir)))
        found = strstr(e->d_name, ".cfg") != NULL;
    closedir(dir);
    return found;
}

static void load_active_group(uint8_t group)
{
    StageSettings* s = &g_high_set.groups[group - 1];
    IedServer_updateFloatAttributeValue(g_server, g_high_set.start, s->start);
    IedServer_updateInt32AttributeValue(g_server, g_high_set.delay, s->delay_ms);
}

static bool on_active_group(void* parameter, SettingGroupControlBlock* sgcb, uint8_t group, ClientConnection connection)
{
    (void)parameter, (void)sgcb, (void)connection;
    load_active_group(group);
    log_event("setting group %d active", group);
    return true;
}

static bool on_edit_group(void* parameter, SettingGroupControlBlock* sgcb, uint8_t group, ClientConnection connection)
{
    (void)parameter, (void)sgcb, (void)connection;
    if (group == 0)
        return true;
    StageSettings* s = &g_high_set.groups[group - 1];
    IedServer_updateFloatAttributeValue(g_server, g_high_set.start_edit, s->start);
    IedServer_updateInt32AttributeValue(g_server, g_high_set.delay_edit, s->delay_ms);
    return true;
}

static void on_confirm_group(void* parameter, SettingGroupControlBlock* sgcb, uint8_t group)
{
    (void)parameter;
    StageSettings* s = &g_high_set.groups[group - 1];
    s->start = MmsValue_toFloat(g_high_set.start_edit->mmsValue);
    s->delay_ms = MmsValue_toInt32(g_high_set.delay_edit->mmsValue);
    if (IedServer_getActiveSettingGroup(g_server, sgcb) == group)
        load_active_group(group);
    log_event("setting group %d changed: high-set start %.0f A, delay %d ms", group, s->start, (int)s->delay_ms);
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
    /* The disconnector must never break load current, so it only moves with the breaker open;
     * the breaker waits while the disconnector moves. CILO1 and CILO2 publish the same rules. */
    else if (sw == &g_disconnector ? (g_breaker.closed || g_breaker.moving) : g_disconnector.moving)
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

static MmsDataAccessError write_high_set_start(DataAttribute* da, MmsValue* value, ClientConnection connection,
                                               void* parameter)
{
    (void)da, (void)connection, (void)parameter;
    float f = MmsValue_toFloat(value);
    return (f >= 50.0f && f <= 10000.0f) ? DATA_ACCESS_ERROR_SUCCESS : DATA_ACCESS_ERROR_OBJECT_VALUE_INVALID;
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

/* A definite-time overcurrent stage and its start and operate outputs. */
typedef struct {
    const char* name;
    DataAttribute* start;
    DataAttribute* delay;
    DataAttribute* str_general;
    DataAttribute* str_dir;
    DataAttribute* str_t;
    DataAttribute* op_general;
    DataAttribute* op_t;
    bool started;
    bool operated;
    uint64_t since;
    uint64_t dropout_since;
} Stage;

static Stage stage(IedModel* model, const char* ln, DataAttribute* start, DataAttribute* delay)
{
    char ref[64];
    Stage st = { .name = ln + strlen("DemoProt/"), .start = start, .delay = delay };
    snprintf(ref, sizeof(ref), "%s.Str.general", ln);
    st.str_general = attr(model, ref);
    snprintf(ref, sizeof(ref), "%s.Str.dirGeneral", ln);
    st.str_dir = attr(model, ref);
    snprintf(ref, sizeof(ref), "%s.Str.t", ln);
    st.str_t = attr(model, ref);
    snprintf(ref, sizeof(ref), "%s.Op.general", ln);
    st.op_general = attr(model, ref);
    snprintf(ref, sizeof(ref), "%s.Op.t", ln);
    st.op_t = attr(model, ref);
    return st;
}

/* Updates a stage's outputs; the caller holds the data model lock. */
static void publish_stage(Stage* st, bool started, bool operated, uint64_t now)
{
    IedServer_updateBooleanAttributeValue(g_server, st->str_general, started);
    IedServer_updateInt32AttributeValue(g_server, st->str_dir, started ? 1 : 0);
    IedServer_updateUTCTimeAttributeValue(g_server, st->str_t, now);
    IedServer_updateBooleanAttributeValue(g_server, st->op_general, operated);
    IedServer_updateUTCTimeAttributeValue(g_server, st->op_t, now);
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
        else if (!strcmp(argv[i], "--files") && i + 1 < argc)
            g_files = argv[++i];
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

    char files[512];
    if (g_files) {
        snprintf(files, sizeof(files), "%s%s", g_files, g_files[strlen(g_files) - 1] == '/' ? "" : "/");
        g_files = files;
        static const char* dirs[] = { "", "COMTRADE", "LOG" };
        for (int i = 0; i < 3; i++) {
            char dir[600];
            snprintf(dir, sizeof(dir), "%s%s", g_files, dirs[i]);
            if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
                fprintf(stderr, "iec61850-demo-ied: cannot create %s: %s\n", dir, strerror(errno));
                return 1;
            }
        }
    }

    IedModel* model = load_model();
    if (!model) {
        fprintf(stderr, "iec61850-demo-ied: the embedded model does not parse\n");
        return 1;
    }

    IedServerConfig config = IedServerConfig_create();
    IedServerConfig_setEdition(config, IEC_61850_EDITION_2);
    IedServerConfig_enableFileService(config, g_files != NULL);
    if (g_files)
        IedServerConfig_setFileServiceBasePath(config, g_files);
    IedServerConfig_enableEditSG(config, true);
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

    g_high_set.start = attr(model, "DemoProt/PTOC2.StrVal.setMag.f");
    g_high_set.delay = attr(model, "DemoProt/PTOC2.OpDlTmms.setVal");
    g_high_set.start_edit = (DataAttribute*)ModelNode_getChild(
        ModelNode_getChildWithFc((ModelNode*)object(model, "DemoProt/PTOC2.StrVal"), "setMag", IEC61850_FC_SE), "f");
    g_high_set.delay_edit = (DataAttribute*)ModelNode_getChildWithFc(
        (ModelNode*)object(model, "DemoProt/PTOC2.OpDlTmms"), "setVal", IEC61850_FC_SE);
    if (!g_high_set.start_edit || !g_high_set.delay_edit) {
        fprintf(stderr, "iec61850-demo-ied: the high-set stage has no SE settings\n");
        return 1;
    }
    IedServer_handleWriteAccess(g_server, g_high_set.start_edit, write_high_set_start, NULL);
    IedServer_handleWriteAccess(g_server, g_high_set.delay_edit, write_operate_delay, NULL);
    SettingGroupControlBlock* sgcb =
        LogicalDevice_getSettingGroupControlBlock((LogicalDevice*)IedModel_getModelNodeByObjectReference(model, "DemoProt"));
    IedServer_setActiveSettingGroupChangedHandler(g_server, sgcb, on_active_group, NULL);
    IedServer_setEditSettingGroupChangedHandler(g_server, sgcb, on_edit_group, NULL);
    IedServer_setEditSettingGroupConfirmationHandler(g_server, sgcb, on_confirm_group, NULL);

    /* The definite-time stages: PTOC1 with its SP settings, PTOC2 high-set in setting groups. */
    Stage stages[] = {
        stage(model, "DemoProt/PTOC1", start_value, operate_delay),
        stage(model, "DemoProt/PTOC2", g_high_set.start, g_high_set.delay),
    };
    DataAttribute* ena[2][2] = {
        { attr(model, "DemoCtrl/CILO1.EnaOpn.stVal"), attr(model, "DemoCtrl/CILO1.EnaCls.stVal") },
        { attr(model, "DemoCtrl/CILO2.EnaOpn.stVal"), attr(model, "DemoCtrl/CILO2.EnaCls.stVal") },
    };
    DataAttribute* ena_t[2][2] = {
        { attr(model, "DemoCtrl/CILO1.EnaOpn.t"), attr(model, "DemoCtrl/CILO1.EnaCls.t") },
        { attr(model, "DemoCtrl/CILO2.EnaOpn.t"), attr(model, "DemoCtrl/CILO2.EnaCls.t") },
    };
    int enabled[2] = { -1, -1 };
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
    for (int i = 0; i < 2; i++) {
        IedServer_updateUTCTimeAttributeValue(g_server, stages[i].str_t, now);
        IedServer_updateUTCTimeAttributeValue(g_server, stages[i].op_t, now);
    }
    IedServer_updateUTCTimeAttributeValue(g_server, tr_t, now);
    load_active_group(IedServer_getActiveSettingGroup(g_server, sgcb));
    IedServer_unlockDataModel(g_server);

    if (g_files && !has_records()) {
        /* A phase A to earth fault cleared by the high-set stage, so there is a record to download. */
        Phasors pre = { { 380, 384, 376 }, { NOMINAL_PHASE_VOLTAGE, NOMINAL_PHASE_VOLTAGE, NOMINAL_PHASE_VOLTAGE } };
        Phasors fault = { { 2400, 390, 372 }, { 0.3f * NOMINAL_PHASE_VOLTAGE, 1.05f * NOMINAL_PHASE_VOLTAGE, 1.04f * NOMINAL_PHASE_VOLTAGE } };
        write_record(now - 60000, pre, fault, 100 + TRIP_TRAVEL_MS);
    }
    log_event("demo IED started, setting group %d active", IedServer_getActiveSettingGroup(g_server, sgcb));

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
    bool tripped = false, ready = false;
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
        /* Interlocking: what check_switch enforces, published by CILO1 and CILO2. */
        bool allowed[2] = { !g_disconnector.moving, !g_breaker.closed && !g_breaker.moving };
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

        for (int i = 0; i < 2; i++) {
            if (enabled[i] == allowed[i])
                continue;
            enabled[i] = allowed[i];
            for (int j = 0; j < 2; j++) {
                IedServer_updateBooleanAttributeValue(g_server, ena[i][j], allowed[i]);
                IedServer_updateUTCTimeAttributeValue(g_server, ena_t[i][j], now);
            }
        }

        /* Definite-time overcurrent: start above StrVal, operate after OpDlTmms, reset after a hold time. */
        Stage* operated = NULL;
        bool any_operated = false;
        for (int i = 0; i < 2; i++) {
            Stage* st = &stages[i];
            float pickup = IedServer_getFloatAttributeValue(g_server, st->start);
            int32_t delay = IedServer_getInt32AttributeValue(g_server, st->delay);
            if (max_a > pickup) {
                st->dropout_since = 0;
                if (!st->started) {
                    st->started = true;
                    st->since = now;
                    publish_stage(st, true, false, now);
                }
                if (!st->operated && now - st->since >= (uint64_t)delay) {
                    st->operated = true;
                    publish_stage(st, true, true, now);
                    operated = st;
                }
            }
            else if (st->started || st->operated) {
                if (!st->dropout_since)
                    st->dropout_since = now;
                if (!st->operated || now - st->dropout_since >= TRIP_HOLD_MS) {
                    st->started = st->operated = false;
                    publish_stage(st, false, false, now);
                }
            }
            any_operated |= st->operated;
        }
        if (any_operated != tripped) {
            tripped = any_operated;
            IedServer_updateBooleanAttributeValue(g_server, tr_general, tripped);
            IedServer_updateUTCTimeAttributeValue(g_server, tr_t, now);
        }
        IedServer_unlockDataModel(g_server);

        static const char* positions_text[] = { "intermediate", "open", "closed", "bad" };
        for (int i = 0; i < 2; i++)
            if (changed[i] && positions[i] != DBPOS_INTERMEDIATE_STATE)
                log_event("%s %s", switches[i]->name, positions_text[positions[i]]);
        if (operated) {
            log_event("%s operated at %.0f A, breaker tripped", operated->name, max_a);
            Phasors p = { { a[0], a[1], a[2] }, { v[0], v[1], v[2] } };
            write_record(operated->since, p, p, (int)(now - operated->since) + TRIP_TRAVEL_MS);
        }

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
