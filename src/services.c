/*
 * iec61850d - ACSI services (IEC 61850-7-2) mapped onto the libIEC61850 client.
 * Every function here runs on the association's worker thread.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "daemon.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEFAULT_GET_FILE_MAX (8u * 1024u * 1024u)
#define HARD_GET_FILE_MAX (16u * 1024u * 1024u)

static bool require_connected(assoc* a, rpc_error* e)
{
    if (a->connection && IedConnection_getState(a->connection) == IED_STATE_CONNECTED)
        return true;
    rpc_set_error(e, SE_NOT_CONNECTED, "association %s is not connected", a->id);
    return false;
}

static cJSON* item_error(IedClientError err)
{
    rpc_error e = {0};
    rpc_set_ied_error(&e, err, "request failed");
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddItemToObject(obj, "error", rpc_error_to_json(&e));
    return obj;
}

static cJSON* access_error_item(MmsDataAccessError dae)
{
    int code;
    switch (dae) {
    case DATA_ACCESS_ERROR_OBJECT_NONE_EXISTENT:
    case DATA_ACCESS_ERROR_OBJECT_UNDEFINED:
    case DATA_ACCESS_ERROR_INVALID_ADDRESS: code = SE_INSTANCE_NOT_AVAILABLE; break;
    case DATA_ACCESS_ERROR_OBJECT_ACCESS_DENIED:
    case DATA_ACCESS_ERROR_OBJECT_ACCESS_UNSUPPORTED: code = SE_ACCESS_VIOLATION; break;
    case DATA_ACCESS_ERROR_TYPE_INCONSISTENT:
    case DATA_ACCESS_ERROR_TYPE_UNSUPPORTED: code = SE_TYPE_CONFLICT; break;
    case DATA_ACCESS_ERROR_OBJECT_VALUE_INVALID: code = SE_PARAMETER_VALUE_INAPPROPRIATE; break;
    case DATA_ACCESS_ERROR_OBJECT_ATTRIBUTE_INCONSISTENT: code = SE_PARAMETER_VALUE_INCONSISTENT; break;
    case DATA_ACCESS_ERROR_TEMPORARILY_UNAVAILABLE:
    case DATA_ACCESS_ERROR_HARDWARE_FAULT:
    case DATA_ACCESS_ERROR_OBJECT_INVALIDATED: code = SE_FAILED_DUE_TO_SERVER_CONSTRAINT; break;
    default: code = SE_UNKNOWN; break;
    }
    rpc_error e = {0};
    rpc_set_error(&e, code, "%s", service_error_name(code));
    e.data = cJSON_CreateObject();
    cJSON_AddStringToObject(e.data, "serviceError", service_error_name(code));
    cJSON_AddStringToObject(e.data, "detail", access_error_name(dae));
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddItemToObject(obj, "error", rpc_error_to_json(&e));
    return obj;
}

/* Data set references: clients use LD/LN.DS, RCB attributes and reports carry LD/LN$DS. */
static void dataset_ref_to_acsi(char* out, size_t size, const char* in)
{
    snprintf(out, size, "%s", in ? in : "");
    for (char* p = out; *p; p++)
        if (*p == '$')
            *p = '.';
}

/* LD/LN$FC$DO$DA -> {"reference": "LD/LN.DO.DA", "fc": "FC"}; anything else is passed through. */
static void add_mms_reference(cJSON* obj, const char* in)
{
    char ref[200];
    const char* slash = strchr(in, '/');
    const char* d1 = slash ? strchr(slash, '$') : NULL;
    const char* d2 = d1 ? strchr(d1 + 1, '$') : NULL;
    if (!d2 || d2 - d1 != 3) {
        cJSON_AddStringToObject(obj, "reference", in);
        return;
    }
    char fc[3] = {d1[1], d1[2], 0};
    snprintf(ref, sizeof(ref), "%.*s.%s", (int)(d1 - in), in, d2 + 1);
    for (char* p = ref; *p; p++)
        if (*p == '$')
            *p = '.';
    cJSON_AddStringToObject(obj, "reference", ref);
    cJSON_AddStringToObject(obj, "fc", fc);
}

static void dataset_ref_to_mms(char* out, size_t size, const char* in)
{
    snprintf(out, size, "%s", in);
    char* slash = strchr(out, '/');
    char* dot = slash ? strchr(slash, '.') : NULL;
    if (dot)
        *dot = '$';
}

/* ---- notifications from libIEC61850 threads ---- */

static void on_state_changed(void* param, IedConnection connection, IedConnectionState state)
{
    assoc* a = param;
    if (state != IED_STATE_CLOSED)
        return;
    pthread_mutex_lock(&a->lock);
    bool lost = a->connected && !a->closing_by_client;
    a->connected = false;
    pthread_mutex_unlock(&a->lock);
    if (!lost)
        return;
    log_msg(LOG_INFO, "association %s: connection lost", a->id);
    cJSON* p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "association", a->id);
    client_notify(a->owner, "connectionLost", p);
    server_post_dead(a);
}

static const char* add_cause_name(int cause)
{
    static const char* names[] = {
        "unknown", "not-supported", "blocked-by-switching-hierarchy", "select-failed", "invalid-position",
        "position-reached", "parameter-change-in-execution", "step-limit", "blocked-by-mode", "blocked-by-process",
        "blocked-by-interlocking", "blocked-by-synchrocheck", "command-already-in-execution", "blocked-by-health",
        "1-of-n-control", "abortion-by-cancel", "time-limit-over", "abortion-by-trip", "object-not-selected",
        "object-already-selected", "no-access-authority", "ended-with-overshoot", "abortion-due-to-deviation",
        "abortion-by-communication-loss", "blocked-by-command", "none", "inconsistent-parameters",
        "locked-by-other-client"};
    if (cause >= 0 && cause < (int)(sizeof(names) / sizeof(names[0])))
        return names[cause];
    return "unknown";
}

static cJSON* appl_error_json(LastApplError le)
{
    static const char* errors[] = {"no-error", "unknown", "timeout-test-not-ok", "operator-test-not-ok"};
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(obj, "ctlNum", le.ctlNum);
    cJSON_AddNumberToObject(obj, "error", le.error);
    cJSON_AddStringToObject(obj, "errorName", (le.error >= 0 && le.error <= 3) ? errors[le.error] : "unknown");
    cJSON_AddNumberToObject(obj, "addCause", le.addCause);
    cJSON_AddStringToObject(obj, "addCauseName", add_cause_name(le.addCause));
    return obj;
}

static void on_command_termination(void* param, ControlObjectClient control)
{
    control_entry* ce = param;
    LastApplError le = ControlObjectClient_getLastApplError(control);
    cJSON* p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "association", ce->owner->id);
    cJSON_AddStringToObject(p, "object", ce->reference);
    bool success = le.error == 0 && le.addCause == 0;
    cJSON_AddBoolToObject(p, "success", success);
    if (!success)
        cJSON_AddItemToObject(p, "lastApplError", appl_error_json(le));
    client_notify(ce->owner->owner, "commandTermination", p);
}

static cJSON* reasons_json(int reason)
{
    cJSON* arr = cJSON_CreateArray();
    static const struct { int bit; const char* name; } map[] = {
        {IEC61850_REASON_DATA_CHANGE, "dataChange"}, {IEC61850_REASON_QUALITY_CHANGE, "qualityChange"},
        {IEC61850_REASON_DATA_UPDATE, "dataUpdate"}, {IEC61850_REASON_INTEGRITY, "integrity"},
        {IEC61850_REASON_GI, "gi"}, {IEC61850_REASON_UNKNOWN, "applicationTrigger"}};
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (reason & map[i].bit)
            cJSON_AddItemToArray(arr, cJSON_CreateString(map[i].name));
    return arr;
}

static void on_report(void* param, ClientReport report)
{
    report_entry* re = param;
    cJSON* p = cJSON_CreateObject();
    char iso[40];
    cJSON_AddStringToObject(p, "association", re->owner->id);
    cJSON_AddStringToObject(p, "rcb", re->rcb);
    const char* rpt_id = ClientReport_getRptId(report);
    cJSON_AddStringToObject(p, "rptId", rpt_id ? rpt_id : "");
    if (ClientReport_hasDataSetName(report) && ClientReport_getDataSetName(report)) {
        char ds[160];
        dataset_ref_to_acsi(ds, sizeof(ds), ClientReport_getDataSetName(report));
        cJSON_AddStringToObject(p, "dataSet", ds);
    }
    if (ClientReport_hasSeqNum(report))
        cJSON_AddNumberToObject(p, "seqNum", ClientReport_getSeqNum(report));
    if (ClientReport_hasSubSeqNum(report)) {
        cJSON_AddNumberToObject(p, "subSeqNum", ClientReport_getSubSeqNum(report));
        cJSON_AddBoolToObject(p, "moreSegmentsFollow", ClientReport_getMoreSeqmentsFollow(report));
    }
    if (ClientReport_hasTimestamp(report)) {
        format_iso_ms(ClientReport_getTimestamp(report), iso);
        cJSON_AddStringToObject(p, "timeOfEntry", iso);
    }
    if (ClientReport_hasConfRev(report))
        cJSON_AddNumberToObject(p, "confRev", ClientReport_getConfRev(report));
    if (ClientReport_hasBufOvfl(report))
        cJSON_AddBoolToObject(p, "bufOvfl", ClientReport_getBufOvfl(report));
    MmsValue* entry = ClientReport_getEntryId(report);
    if (entry && MmsValue_getType(entry) == MMS_OCTET_STRING) {
        char* hex = hex_encode(MmsValue_getOctetStringBuffer(entry), (size_t)MmsValue_getOctetStringSize(entry));
        cJSON_AddStringToObject(p, "entryId", hex);
        free(hex);
    }
    cJSON* values = cJSON_AddArrayToObject(p, "values");
    MmsValue* ds = ClientReport_getDataSetValues(report);
    if (ds) {
        int n = MmsValue_getArraySize(ds);
        for (int i = 0; i < n; i++) {
            int reason = ClientReport_getReasonForInclusion(report, i);
            if (reason == IEC61850_REASON_NOT_INCLUDED)
                continue;
            cJSON* v = cJSON_CreateObject();
            cJSON_AddNumberToObject(v, "index", i);
            if (ClientReport_hasDataReference(report) && ClientReport_getDataReference(report, i))
                add_mms_reference(v, ClientReport_getDataReference(report, i));
            if (ClientReport_hasReasonForInclusion(report))
                cJSON_AddItemToObject(v, "reasons", reasons_json(reason));
            cJSON_AddItemToObject(v, "value", value_to_json(MmsValue_getElement(ds, i)));
            cJSON_AddItemToArray(values, v);
        }
    }
    client_notify(re->owner->owner, "report", p);
}

/* ---- association ---- */

static bool load_pem(cJSON* params, const char* name, uint8_t** out, int* len, rpc_error* e)
{
    const char* pem = param_string(params, name, false, e);
    if (e->code)
        return false;
    if (!pem) {
        *out = NULL;
        return true;
    }
    *out = (uint8_t*)pem;
    *len = (int)strlen(pem) + 1; /* Mbed TLS parses PEM including its terminating NUL */
    return true;
}

static bool setup_tls(assoc* a, cJSON* tls, rpc_error* e)
{
    a->tls_config = TLSConfiguration_create();
    bool verify = true, only_known = false;
    param_bool(tls, "verifyChain", &verify, e);
    param_bool(tls, "allowOnlyKnownCertificates", &only_known, e);
    if (e->code)
        return false;
    TLSConfiguration_setChainValidation(a->tls_config, verify);
    TLSConfiguration_setAllowOnlyKnownCertificates(a->tls_config, only_known);

    const char* min = param_string(tls, "minVersion", false, e);
    if (min)
        TLSConfiguration_setMinTlsVersion(a->tls_config, !strcmp(min, "1.3") ? TLS_VERSION_TLS_1_3 : TLS_VERSION_TLS_1_2);

    cJSON* cas = cJSON_GetObjectItemCaseSensitive(tls, "caCertificates");
    cJSON* ca;
    cJSON_ArrayForEach(ca, cas)
    {
        if (!cJSON_IsString(ca) ||
            !TLSConfiguration_addCACertificate(a->tls_config, (uint8_t*)ca->valuestring, (int)strlen(ca->valuestring) + 1)) {
            rpc_set_error(e, RPC_INVALID_PARAMS, "tls.caCertificates: invalid certificate");
            return false;
        }
    }
    cJSON* known = cJSON_GetObjectItemCaseSensitive(tls, "allowedCertificates");
    cJSON_ArrayForEach(ca, known)
    {
        if (!cJSON_IsString(ca) ||
            !TLSConfiguration_addAllowedCertificate(a->tls_config, (uint8_t*)ca->valuestring, (int)strlen(ca->valuestring) + 1)) {
            rpc_set_error(e, RPC_INVALID_PARAMS, "tls.allowedCertificates: invalid certificate");
            return false;
        }
    }
    uint8_t *cert, *key;
    int cert_len = 0, key_len = 0;
    if (!load_pem(tls, "certificate", &cert, &cert_len, e) || !load_pem(tls, "privateKey", &key, &key_len, e))
        return false;
    if (cert && !TLSConfiguration_setOwnCertificate(a->tls_config, cert, cert_len)) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "tls.certificate: invalid certificate");
        return false;
    }
    if (key && !TLSConfiguration_setOwnKey(a->tls_config, key, key_len, param_string(tls, "privateKeyPassword", false, e))) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "tls.privateKey: invalid key or password");
        return false;
    }
    return true;
}

static bool svc_associate(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    /* On any failure the association is discarded once the error is sent. */
    a->finish_after_job = true;

    const char* host = param_string(params, "host", true, e);
    if (!host)
        return false;
    cJSON* tls = cJSON_GetObjectItemCaseSensitive(params, "tls");
    if (tls && !cJSON_IsObject(tls)) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "tls must be an object");
        return false;
    }
    long long port = tls ? 3782 : 102, connect_timeout = 10000, request_timeout = 5000;
    param_int(params, "port", &port, e);
    param_int(params, "connectTimeout", &connect_timeout, e);
    param_int(params, "requestTimeout", &request_timeout, e);
    if (e->code)
        return false;
    if (port < 1 || port > 65535 || connect_timeout < 100 || request_timeout < 100) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "port or timeout out of range");
        return false;
    }
    uint64_t network = 0;
    cJSON* net = cJSON_GetObjectItemCaseSensitive(params, "network");
    if (net) {
        if (!cJSON_IsNumber(net) || net->valuedouble < 1 || net->valuedouble > 9007199254740991.0 ||
            net->valuedouble != (double)(uint64_t)net->valuedouble) {
            rpc_set_error(e, RPC_INVALID_PARAMS, "network must be a positive integer network handle");
            return false;
        }
        if (!network_supported()) {
            rpc_set_error(e, RPC_INVALID_PARAMS, "network handles exist on Android only");
            return false;
        }
        network = (uint64_t)net->valuedouble;
    }
    snprintf(a->host, sizeof(a->host), "%s", host);
    a->port = (int)port;
    a->tls = tls != NULL;

    if (tls && !setup_tls(a, tls, e))
        return false;

    a->connection = IedConnection_createEx(a->tls_config, true);
    IedConnection_setConnectTimeout(a->connection, (uint32_t)connect_timeout);
    IedConnection_setRequestTimeout(a->connection, (uint32_t)request_timeout);
    IedConnection_installStateChangedHandler(a->connection, on_state_changed, a);

    IsoConnectionParameters iso = MmsConnection_getIsoConnectionParameters(IedConnection_getMmsConnection(a->connection));
    cJSON* isop = cJSON_GetObjectItemCaseSensitive(params, "isoParameters");
    if (cJSON_IsObject(isop)) {
        long long q = 0;
        const char* remote = param_string(isop, "remoteApTitle", false, e);
        if (remote) {
            param_int(isop, "remoteAeQualifier", &q, e);
            IsoConnectionParameters_setRemoteApTitle(iso, remote, (int)q);
        }
        const char* local = param_string(isop, "localApTitle", false, e);
        if (local) {
            q = 0;
            param_int(isop, "localAeQualifier", &q, e);
            IsoConnectionParameters_setLocalApTitle(iso, local, (int)q);
        }
        if (e->code)
            return false;
    }
    const char* password = param_string(params, "password", false, e);
    if (password) {
        a->auth = AcseAuthenticationParameter_create();
        AcseAuthenticationParameter_setAuthMechanism(a->auth, ACSE_AUTH_PASSWORD);
        AcseAuthenticationParameter_setPassword(a->auth, (char*)password);
        IsoConnectionParameters_setAcseAuthenticationParameter(iso, a->auth);
    }

    log_msg(LOG_INFO, "association %s: connecting to %s:%d%s%s", a->id, a->host, a->port, a->tls ? " (TLS)" : "",
            network ? " on the given network" : "");
    IedClientError err;
    network_use(network);
    IedConnection_connect(a->connection, &err, a->host, a->port);
    network_use(0);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "associate failed");
        return false;
    }
    pthread_mutex_lock(&a->lock);
    a->connected = true;
    a->finish_after_job = false;
    pthread_mutex_unlock(&a->lock);

    cJSON* r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "association", a->id);
    cJSON_AddStringToObject(r, "host", a->host);
    cJSON_AddNumberToObject(r, "port", a->port);
    cJSON_AddBoolToObject(r, "tls", a->tls);
    MmsError merr;
    MmsServerIdentity* ident = MmsConnection_identify(IedConnection_getMmsConnection(a->connection), &merr);
    if (ident) {
        cJSON* id = cJSON_AddObjectToObject(r, "identity");
        cJSON_AddStringToObject(id, "vendor", ident->vendorName ? ident->vendorName : "");
        cJSON_AddStringToObject(id, "model", ident->modelName ? ident->modelName : "");
        cJSON_AddStringToObject(id, "revision", ident->revision ? ident->revision : "");
        MmsServerIdentity_destroy(ident);
    }
    log_msg(LOG_INFO, "association %s: connected", a->id);
    *result = r;
    return true;
}

static bool svc_release(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    pthread_mutex_lock(&a->lock);
    a->closing_by_client = true;
    a->finish_after_job = true;
    pthread_mutex_unlock(&a->lock);
    IedClientError err = IED_ERROR_OK;
    if (a->connection && IedConnection_getState(a->connection) == IED_STATE_CONNECTED)
        IedConnection_release(a->connection, &err);
    if (err != IED_ERROR_OK) {
        /* The server refused the conclude; drop the connection anyway. */
        IedConnection_abort(a->connection, &err);
    }
    return true;
}

static bool svc_abort(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    pthread_mutex_lock(&a->lock);
    a->closing_by_client = true;
    a->finish_after_job = true;
    pthread_mutex_unlock(&a->lock);
    IedClientError err;
    if (a->connection && IedConnection_getState(a->connection) == IED_STATE_CONNECTED)
        IedConnection_abort(a->connection, &err);
    return true;
}

/* ---- model ---- */

static bool list_result(LinkedList list, IedClientError err, const char* key, cJSON** result, rpc_error* e,
                        const char* what)
{
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, what);
        if (list)
            LinkedList_destroy(list);
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON_AddItemToObject(*result, key, string_list_to_json(list));
    LinkedList_destroy(list);
    return true;
}

static bool svc_get_server_directory(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    if (!require_connected(a, e))
        return false;
    IedClientError err;
    LinkedList list = IedConnection_getLogicalDeviceList(a->connection, &err);
    return list_result(list, err, "logicalDevices", result, e, "getServerDirectory");
}

static bool svc_get_logical_device_directory(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* ld = param_string(params, "logicalDevice", true, e);
    if (!ld || !require_connected(a, e))
        return false;
    IedClientError err;
    LinkedList list = IedConnection_getLogicalDeviceDirectory(a->connection, &err, ld);
    return list_result(list, err, "logicalNodes", result, e, "getLogicalDeviceDirectory");
}

static bool svc_get_logical_node_directory(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    static const struct { const char* name; ACSIClass cls; } classes[] = {
        {"dataObject", ACSI_CLASS_DATA_OBJECT}, {"dataSet", ACSI_CLASS_DATA_SET}, {"brcb", ACSI_CLASS_BRCB},
        {"urcb", ACSI_CLASS_URCB}, {"lcb", ACSI_CLASS_LCB}, {"log", ACSI_CLASS_LOG}, {"sgcb", ACSI_CLASS_SGCB},
        {"gocb", ACSI_CLASS_GoCB}, {"gscb", ACSI_CLASS_GsCB}, {"msvcb", ACSI_CLASS_MSVCB}, {"usvcb", ACSI_CLASS_USVCB}};
    const char* ln = param_string(params, "reference", true, e);
    if (!ln)
        return false;
    if (!strchr(ln, '/')) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "reference must be a logical node reference (LD/LN)");
        return false;
    }
    const char* cname = param_string(params, "acsiClass", false, e);
    if (e->code)
        return false;
    ACSIClass cls = ACSI_CLASS_DATA_OBJECT;
    if (cname) {
        size_t i;
        for (i = 0; i < sizeof(classes) / sizeof(classes[0]); i++)
            if (!strcmp(classes[i].name, cname))
                break;
        if (i == sizeof(classes) / sizeof(classes[0])) {
            rpc_set_error(e, RPC_INVALID_PARAMS, "unknown acsiClass '%s'", cname);
            return false;
        }
        cls = classes[i].cls;
    }
    if (!require_connected(a, e))
        return false;
    IedClientError err;
    LinkedList list = IedConnection_getLogicalNodeDirectory(a->connection, &err, ln, cls);
    return list_result(list, err, "names", result, e, "getLogicalNodeDirectory");
}

static bool svc_get_data_directory(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* ref = param_string(params, "reference", true, e);
    if (!ref)
        return false;
    FunctionalConstraint fc;
    bool has_fc = param_fc(params, "fc", &fc, false, e);
    if (e->code || !require_connected(a, e))
        return false;
    IedClientError err;
    LinkedList list = has_fc ? IedConnection_getDataDirectoryByFC(a->connection, &err, ref, fc)
                             : IedConnection_getDataDirectoryFC(a->connection, &err, ref);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "getDataDirectory");
        if (list)
            LinkedList_destroy(list);
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON* entries = cJSON_AddArrayToObject(*result, "entries");
    for (LinkedList el = LinkedList_getNext(list); el; el = LinkedList_getNext(el)) {
        cJSON* item = reference_with_fc_to_json((const char*)LinkedList_getData(el));
        /* the entry is a child name, not a full reference */
        cJSON_AddItemToObject(item, "name", cJSON_DetachItemFromObject(item, "reference"));
        if (has_fc)
            cJSON_AddStringToObject(item, "fc", FunctionalConstraint_toString(fc));
        cJSON_AddItemToArray(entries, item);
    }
    LinkedList_destroy(list);
    return true;
}

static bool svc_get_data_definition(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* ref = param_string(params, "reference", true, e);
    FunctionalConstraint fc;
    if (!ref || !param_fc(params, "fc", &fc, true, e) || !require_connected(a, e))
        return false;
    IedClientError err;
    MmsVariableSpecification* spec = IedConnection_getVariableSpecification(a->connection, &err, ref, fc);
    if (!spec) {
        rpc_set_ied_error(e, err, "getDataDefinition");
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON_AddItemToObject(*result, "definition", typespec_to_json(spec));
    MmsVariableSpecification_destroy(spec);
    return true;
}

/* ---- data ---- */

static bool get_values(assoc* a, cJSON* params, cJSON** result, rpc_error* e, const char* default_fc)
{
    cJSON* items = cJSON_GetObjectItemCaseSensitive(params, "items");
    if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) == 0) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'items' must be a non-empty array");
        return false;
    }
    cJSON* item;
    cJSON_ArrayForEach(item, items)
    {
        FunctionalConstraint fc;
        if (!param_string(item, "reference", true, e))
            return false;
        if (!cJSON_GetObjectItemCaseSensitive(item, "fc") && default_fc)
            continue;
        if (!param_fc(item, "fc", &fc, true, e))
            return false;
    }
    if (!require_connected(a, e))
        return false;

    *result = cJSON_CreateObject();
    cJSON* results = cJSON_AddArrayToObject(*result, "results");
    cJSON_ArrayForEach(item, items)
    {
        FunctionalConstraint fc = default_fc ? FunctionalConstraint_fromString(default_fc) : IEC61850_FC_NONE;
        param_fc(item, "fc", &fc, false, e);
        IedClientError err;
        MmsValue* v = IedConnection_readObject(a->connection, &err, param_string(item, "reference", true, e), fc);
        if (!v) {
            cJSON_AddItemToArray(results, item_error(err));
            continue;
        }
        if (MmsValue_getType(v) == MMS_DATA_ACCESS_ERROR) {
            cJSON_AddItemToArray(results, access_error_item(MmsValue_getDataAccessError(v)));
            MmsValue_delete(v);
            continue;
        }
        cJSON* r = cJSON_CreateObject();
        cJSON_AddItemToObject(r, "value", value_to_json(v));
        cJSON_AddItemToArray(results, r);
        MmsValue_delete(v);
    }
    return true;
}

static bool set_values(assoc* a, cJSON* params, cJSON** result, rpc_error* e, const char* default_fc)
{
    cJSON* items = cJSON_GetObjectItemCaseSensitive(params, "items");
    if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) == 0) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'items' must be a non-empty array");
        return false;
    }
    int n = cJSON_GetArraySize(items);
    MmsValue** values = calloc((size_t)n, sizeof(MmsValue*));
    bool ok = true;
    for (int i = 0; i < n && ok; i++) {
        cJSON* item = cJSON_GetArrayItem(items, i);
        FunctionalConstraint fc;
        ok = param_string(item, "reference", true, e) &&
             ((!cJSON_GetObjectItemCaseSensitive(item, "fc") && default_fc) || param_fc(item, "fc", &fc, true, e)) &&
             (values[i] = value_from_json(cJSON_GetObjectItemCaseSensitive(item, "value"), e)) != NULL;
    }
    if (ok && (ok = require_connected(a, e))) {
        *result = cJSON_CreateObject();
        cJSON* results = cJSON_AddArrayToObject(*result, "results");
        for (int i = 0; i < n; i++) {
            cJSON* item = cJSON_GetArrayItem(items, i);
            FunctionalConstraint fc = default_fc ? FunctionalConstraint_fromString(default_fc) : IEC61850_FC_NONE;
            param_fc(item, "fc", &fc, false, e);
            IedClientError err;
            IedConnection_writeObject(a->connection, &err, param_string(item, "reference", true, e), fc, values[i]);
            cJSON_AddItemToArray(results, err == IED_ERROR_OK ? cJSON_CreateObject() : item_error(err));
        }
    }
    for (int i = 0; i < n; i++)
        if (values[i])
            MmsValue_delete(values[i]);
    free(values);
    return ok;
}

static bool svc_get_data_values(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return get_values(a, p, r, e, NULL); }
static bool svc_set_data_values(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return set_values(a, p, r, e, NULL); }
static bool svc_get_edit_sg_value(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return get_values(a, p, r, e, "SE"); }
static bool svc_set_edit_sg_value(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return set_values(a, p, r, e, "SE"); }

/* ---- data sets ---- */

static bool svc_get_data_set_directory(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* ds = param_string(params, "dataSet", true, e);
    if (!ds || !require_connected(a, e))
        return false;
    IedClientError err;
    bool deletable = false;
    LinkedList list = IedConnection_getDataSetDirectory(a->connection, &err, ds, &deletable);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "getDataSetDirectory");
        if (list)
            LinkedList_destroy(list);
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON* members = cJSON_AddArrayToObject(*result, "members");
    for (LinkedList el = LinkedList_getNext(list); el; el = LinkedList_getNext(el))
        cJSON_AddItemToArray(members, reference_with_fc_to_json((const char*)LinkedList_getData(el)));
    cJSON_AddBoolToObject(*result, "deletable", deletable);
    LinkedList_destroy(list);
    return true;
}

static bool svc_get_data_set_values(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* ds = param_string(params, "dataSet", true, e);
    if (!ds || !require_connected(a, e))
        return false;
    IedClientError err;
    ClientDataSet set = IedConnection_readDataSetValues(a->connection, &err, ds, NULL);
    if (!set) {
        rpc_set_ied_error(e, err, "getDataSetValues");
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON* values = cJSON_AddArrayToObject(*result, "values");
    MmsValue* v = ClientDataSet_getValues(set);
    int n = v ? MmsValue_getArraySize(v) : 0;
    for (int i = 0; i < n; i++)
        cJSON_AddItemToArray(values, value_to_json(MmsValue_getElement(v, i)));
    ClientDataSet_destroy(set);
    return true;
}

static bool svc_create_data_set(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* ds = param_string(params, "dataSet", true, e);
    cJSON* members = cJSON_GetObjectItemCaseSensitive(params, "members");
    if (!ds)
        return false;
    if (!cJSON_IsArray(members) || cJSON_GetArraySize(members) == 0) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'members' must be a non-empty array");
        return false;
    }
    LinkedList list = LinkedList_create();
    cJSON* m;
    cJSON_ArrayForEach(m, members)
    {
        FunctionalConstraint fc;
        const char* ref = param_string(m, "reference", true, e);
        if (!ref || !param_fc(m, "fc", &fc, true, e)) {
            LinkedList_destroy(list);
            return false;
        }
        size_t len = strlen(ref) + 5;
        char* entry = malloc(len);
        snprintf(entry, len, "%s[%s]", ref, FunctionalConstraint_toString(fc));
        LinkedList_add(list, entry);
    }
    if (!require_connected(a, e)) {
        LinkedList_destroy(list);
        return false;
    }
    IedClientError err;
    IedConnection_createDataSet(a->connection, &err, ds, list);
    LinkedList_destroy(list);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "createDataSet");
        return false;
    }
    return true;
}

static bool svc_delete_data_set(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* ds = param_string(params, "dataSet", true, e);
    if (!ds || !require_connected(a, e))
        return false;
    IedClientError err;
    bool deleted = IedConnection_deleteDataSet(a->connection, &err, ds);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "deleteDataSet");
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(*result, "deleted", deleted);
    return true;
}

/* ---- reporting ---- */

static const struct { int bit; const char* name; } opt_flds[] = {
    {RPT_OPT_SEQ_NUM, "sequenceNumber"}, {RPT_OPT_TIME_STAMP, "timeStamp"},
    {RPT_OPT_REASON_FOR_INCLUSION, "reasonForInclusion"}, {RPT_OPT_DATA_SET, "dataSet"},
    {RPT_OPT_DATA_REFERENCE, "dataReference"}, {RPT_OPT_BUFFER_OVERFLOW, "bufferOverflow"},
    {RPT_OPT_ENTRY_ID, "entryId"}, {RPT_OPT_CONF_REV, "confRevision"}};
static const struct { int bit; const char* name; } trg_ops[] = {
    {TRG_OPT_DATA_CHANGED, "dataChange"}, {TRG_OPT_QUALITY_CHANGED, "qualityChange"},
    {TRG_OPT_DATA_UPDATE, "dataUpdate"}, {TRG_OPT_INTEGRITY, "integrity"}, {TRG_OPT_GI, "gi"}};

#define FLAGS_TO_JSON(table, bits)                                                \
    ({                                                                            \
        cJSON* _arr = cJSON_CreateArray();                                        \
        for (size_t _i = 0; _i < sizeof(table) / sizeof(table[0]); _i++)          \
            if ((bits) & table[_i].bit)                                           \
                cJSON_AddItemToArray(_arr, cJSON_CreateString(table[_i].name));   \
        _arr;                                                                     \
    })

static bool flags_from_json(cJSON* arr, const char* name, int* out, rpc_error* e, int is_opt)
{
    if (!cJSON_IsArray(arr)) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "values.%s must be an array of names", name);
        return false;
    }
    int bits = 0;
    cJSON* it;
    cJSON_ArrayForEach(it, arr)
    {
        bool found = false;
        size_t n = is_opt ? sizeof(opt_flds) / sizeof(opt_flds[0]) : sizeof(trg_ops) / sizeof(trg_ops[0]);
        for (size_t i = 0; i < n && cJSON_IsString(it); i++) {
            const char* nm = is_opt ? opt_flds[i].name : trg_ops[i].name;
            if (!strcmp(nm, it->valuestring)) {
                bits |= is_opt ? opt_flds[i].bit : trg_ops[i].bit;
                found = true;
            }
        }
        if (!found) {
            rpc_set_error(e, RPC_INVALID_PARAMS, "values.%s: unknown flag", name);
            return false;
        }
    }
    *out = bits;
    return true;
}

/* Accepts "LD/LN.Name" (ACSI) or "LD/LN.BR.Name" / "LD/LN.RP.Name" (MMS) references. */
static bool rcb_reference(const char* in, bool buffered, char out[160], rpc_error* e)
{
    if (strlen(in) >= 150 || !strchr(in, '/')) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "invalid rcb reference '%s'", in);
        return false;
    }
    if (strstr(in, ".BR.") || strstr(in, ".RP.")) {
        snprintf(out, 160, "%s", in);
        return true;
    }
    const char* dot = strchr(strchr(in, '/'), '.');
    if (!dot) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "invalid rcb reference '%s'", in);
        return false;
    }
    snprintf(out, 160, "%.*s.%s.%s", (int)(dot - in), in, buffered ? "BR" : "RP", dot + 1);
    return true;
}

static cJSON* rcb_to_json(ClientReportControlBlock rcb)
{
    cJSON* o = cJSON_CreateObject();
    char iso[40];
    bool buffered = ClientReportControlBlock_isBuffered(rcb);
    const char* s = ClientReportControlBlock_getRptId(rcb);
    cJSON_AddStringToObject(o, "rptId", s ? s : "");
    cJSON_AddBoolToObject(o, "rptEna", ClientReportControlBlock_getRptEna(rcb));
    char ds[160];
    dataset_ref_to_acsi(ds, sizeof(ds), ClientReportControlBlock_getDataSetReference(rcb));
    cJSON_AddStringToObject(o, "datSet", ds);
    cJSON_AddNumberToObject(o, "confRev", ClientReportControlBlock_getConfRev(rcb));
    cJSON_AddItemToObject(o, "optFlds", FLAGS_TO_JSON(opt_flds, ClientReportControlBlock_getOptFlds(rcb)));
    cJSON_AddNumberToObject(o, "bufTm", ClientReportControlBlock_getBufTm(rcb));
    cJSON_AddNumberToObject(o, "sqNum", ClientReportControlBlock_getSqNum(rcb));
    cJSON_AddItemToObject(o, "trgOps", FLAGS_TO_JSON(trg_ops, ClientReportControlBlock_getTrgOps(rcb)));
    cJSON_AddNumberToObject(o, "intgPd", ClientReportControlBlock_getIntgPd(rcb));
    cJSON_AddBoolToObject(o, "gi", ClientReportControlBlock_getGI(rcb));
    cJSON_AddBoolToObject(o, "buffered", buffered);
    if (buffered) {
        cJSON_AddBoolToObject(o, "purgeBuf", ClientReportControlBlock_getPurgeBuf(rcb));
        MmsValue* entry = ClientReportControlBlock_getEntryId(rcb);
        if (entry && MmsValue_getType(entry) == MMS_OCTET_STRING) {
            char* hex = hex_encode(MmsValue_getOctetStringBuffer(entry), (size_t)MmsValue_getOctetStringSize(entry));
            cJSON_AddStringToObject(o, "entryId", hex);
            free(hex);
        }
        format_iso_ms(ClientReportControlBlock_getEntryTime(rcb), iso);
        cJSON_AddStringToObject(o, "timeOfEntry", iso);
        if (ClientReportControlBlock_hasResvTms(rcb))
            cJSON_AddNumberToObject(o, "resvTms", ClientReportControlBlock_getResvTms(rcb));
    }
    else {
        cJSON_AddBoolToObject(o, "resv", ClientReportControlBlock_getResv(rcb));
    }
    MmsValue* owner = ClientReportControlBlock_getOwner(rcb);
    if (owner && MmsValue_getType(owner) == MMS_OCTET_STRING) {
        char* hex = hex_encode(MmsValue_getOctetStringBuffer(owner), (size_t)MmsValue_getOctetStringSize(owner));
        cJSON_AddStringToObject(o, "owner", hex);
        free(hex);
    }
    return o;
}

static bool get_rcb(assoc* a, cJSON* params, cJSON** result, rpc_error* e, bool buffered)
{
    char ref[160];
    const char* in = param_string(params, "rcb", true, e);
    if (!in || !rcb_reference(in, buffered, ref, e) || !require_connected(a, e))
        return false;
    IedClientError err;
    ClientReportControlBlock rcb = IedConnection_getRCBValues(a->connection, &err, ref, NULL);
    if (!rcb) {
        rpc_set_ied_error(e, err, "get RCB values");
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON_AddStringToObject(*result, "rcb", ref);
    cJSON_AddItemToObject(*result, "values", rcb_to_json(rcb));
    ClientReportControlBlock_destroy(rcb);
    return true;
}

static report_entry* report_handler_for(assoc* a, const char* ref)
{
    for (report_entry* r = a->reports; r; r = r->next)
        if (!strcmp(r->rcb, ref))
            return r;
    report_entry* r = calloc(1, sizeof(report_entry));
    r->owner = a;
    snprintf(r->rcb, sizeof(r->rcb), "%s", ref);
    r->next = a->reports;
    a->reports = r;
    return r;
}

static bool set_rcb(assoc* a, cJSON* params, cJSON** result, rpc_error* e, bool buffered)
{
    char ref[160];
    const char* in = param_string(params, "rcb", true, e);
    cJSON* v = cJSON_GetObjectItemCaseSensitive(params, "values");
    if (!in || !rcb_reference(in, buffered, ref, e))
        return false;
    if (!cJSON_IsObject(v)) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'values' must be an object");
        return false;
    }
    if (!require_connected(a, e))
        return false;
    IedClientError err;
    ClientReportControlBlock rcb = IedConnection_getRCBValues(a->connection, &err, ref, NULL);
    if (!rcb) {
        rpc_set_ied_error(e, err, "get RCB values");
        return false;
    }

    uint32_t mask = 0;
    bool b, ok = true;
    long long n;
    int flags;
    const char* s;
    cJSON* it;
    if ((s = param_string(v, "rptId", false, e))) {
        ClientReportControlBlock_setRptId(rcb, s);
        mask |= RCB_ELEMENT_RPT_ID;
    }
    if ((s = param_string(v, "datSet", false, e))) {
        char ds[160];
        dataset_ref_to_mms(ds, sizeof(ds), s);
        ClientReportControlBlock_setDataSetReference(rcb, ds);
        mask |= RCB_ELEMENT_DATSET;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(v, "optFlds"))) {
        if ((ok = flags_from_json(it, "optFlds", &flags, e, 1))) {
            ClientReportControlBlock_setOptFlds(rcb, flags);
            mask |= RCB_ELEMENT_OPT_FLDS;
        }
    }
    if (ok && (it = cJSON_GetObjectItemCaseSensitive(v, "trgOps"))) {
        if ((ok = flags_from_json(it, "trgOps", &flags, e, 0))) {
            ClientReportControlBlock_setTrgOps(rcb, flags);
            mask |= RCB_ELEMENT_TRG_OPS;
        }
    }
    if (param_int(v, "bufTm", &n, e)) {
        ClientReportControlBlock_setBufTm(rcb, (uint32_t)n);
        mask |= RCB_ELEMENT_BUF_TM;
    }
    if (param_int(v, "intgPd", &n, e)) {
        ClientReportControlBlock_setIntgPd(rcb, (uint32_t)n);
        mask |= RCB_ELEMENT_INTG_PD;
    }
    if (!buffered && param_bool(v, "resv", &b, e)) {
        ClientReportControlBlock_setResv(rcb, b);
        mask |= RCB_ELEMENT_RESV;
    }
    if (buffered && param_bool(v, "purgeBuf", &b, e)) {
        ClientReportControlBlock_setPurgeBuf(rcb, b);
        mask |= RCB_ELEMENT_PURGE_BUF;
    }
    if (buffered && param_int(v, "resvTms", &n, e)) {
        ClientReportControlBlock_setResvTms(rcb, (int16_t)n);
        mask |= RCB_ELEMENT_RESV_TMS;
    }
    if (buffered && (s = param_string(v, "entryId", false, e))) {
        size_t len;
        uint8_t* raw = hex_decode(s, &len);
        if (!raw) {
            rpc_set_error(e, RPC_INVALID_PARAMS, "values.entryId must be hex");
            ok = false;
        }
        else {
            MmsValue* entry = MmsValue_newOctetString((int)len, (int)len);
            MmsValue_setOctetString(entry, raw, (int)len);
            ClientReportControlBlock_setEntryId(rcb, entry);
            MmsValue_delete(entry);
            free(raw);
            mask |= RCB_ELEMENT_ENTRY_ID;
        }
    }
    bool enable = false, has_enable = param_bool(v, "rptEna", &enable, e);
    if (has_enable) {
        ClientReportControlBlock_setRptEna(rcb, enable);
        mask |= RCB_ELEMENT_RPT_ENA;
    }
    bool gi = false;
    if (param_bool(v, "gi", &gi, e) && gi) {
        ClientReportControlBlock_setGI(rcb, true);
        mask |= RCB_ELEMENT_GI;
    }
    if (!ok || e->code) {
        ClientReportControlBlock_destroy(rcb);
        if (!e->code)
            rpc_set_error(e, RPC_INVALID_PARAMS, "invalid RCB values");
        return false;
    }

    if (has_enable && enable) {
        report_entry* re = report_handler_for(a, ref);
        IedConnection_installReportHandler(a->connection, ref, ClientReportControlBlock_getRptId(rcb), on_report, re);
    }
    if (mask) {
        IedConnection_setRCBValues(a->connection, &err, rcb, mask, false);
        if (err != IED_ERROR_OK) {
            ClientReportControlBlock_destroy(rcb);
            rpc_set_ied_error(e, err, "set RCB values");
            return false;
        }
    }
    ClientReportControlBlock_destroy(rcb);
    return get_rcb(a, params, result, e, buffered);
}

static bool svc_get_brcb(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return get_rcb(a, p, r, e, true); }
static bool svc_get_urcb(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return get_rcb(a, p, r, e, false); }
static bool svc_set_brcb(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return set_rcb(a, p, r, e, true); }
static bool svc_set_urcb(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return set_rcb(a, p, r, e, false); }

/* ---- control ---- */

static const char* control_model_name(ControlModel m)
{
    switch (m) {
    case CONTROL_MODEL_STATUS_ONLY: return "status-only";
    case CONTROL_MODEL_DIRECT_NORMAL: return "direct-with-normal-security";
    case CONTROL_MODEL_SBO_NORMAL: return "sbo-with-normal-security";
    case CONTROL_MODEL_DIRECT_ENHANCED: return "direct-with-enhanced-security";
    case CONTROL_MODEL_SBO_ENHANCED: return "sbo-with-enhanced-security";
    default: return "unknown";
    }
}

static control_entry* control_for(assoc* a, cJSON* params, rpc_error* e)
{
    const char* ref = param_string(params, "object", true, e);
    if (!ref || !require_connected(a, e))
        return NULL;
    if (strlen(ref) >= sizeof(((control_entry*)0)->reference)) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "object reference too long");
        return NULL;
    }
    control_entry* ce;
    for (ce = a->controls; ce; ce = ce->next)
        if (!strcmp(ce->reference, ref))
            break;
    if (!ce) {
        ControlObjectClient coc = ControlObjectClient_create(ref, a->connection);
        if (!coc) {
            rpc_set_error(e, SE_INSTANCE_NOT_AVAILABLE, "'%s' is not a controllable object", ref);
            return NULL;
        }
        ce = calloc(1, sizeof(control_entry));
        ce->owner = a;
        snprintf(ce->reference, sizeof(ce->reference), "%s", ref);
        ce->control = coc;
        ControlObjectClient_setCommandTerminationHandler(coc, on_command_termination, ce);
        ce->next = a->controls;
        a->controls = ce;
    }

    bool b;
    ControlObjectClient_setInterlockCheck(ce->control, param_bool(params, "interlockCheck", &b, e) && b);
    ControlObjectClient_setSynchroCheck(ce->control, param_bool(params, "synchroCheck", &b, e) && b);
    ControlObjectClient_setTestMode(ce->control, param_bool(params, "test", &b, e) && b);
    cJSON* orig = cJSON_GetObjectItemCaseSensitive(params, "originator");
    long long cat = 3; /* remote-control */
    const char* ident = "iec61850d";
    if (cJSON_IsObject(orig)) {
        param_int(orig, "orCat", &cat, e);
        const char* s = param_string(orig, "orIdent", false, e);
        if (s)
            ident = s;
    }
    if (e->code)
        return NULL;
    ControlObjectClient_setOrigin(ce->control, ident, (int)cat);
    return ce;
}

static bool control_result(control_entry* ce, bool ok, const char* what, cJSON** result, rpc_error* e)
{
    if (ok) {
        *result = cJSON_CreateObject();
        cJSON_AddStringToObject(*result, "controlModel", control_model_name(ControlObjectClient_getControlModel(ce->control)));
        return true;
    }
    IedClientError err = ControlObjectClient_getLastError(ce->control);
    if (err != IED_ERROR_OK)
        rpc_set_ied_error(e, err, what);
    else {
        rpc_set_error(e, SE_FAILED_DUE_TO_SERVER_CONSTRAINT, "%s rejected by the IED", what);
        e->data = cJSON_CreateObject();
        cJSON_AddStringToObject(e->data, "serviceError", service_error_name(e->code));
    }
    cJSON_AddItemToObject(e->data, "lastApplError", appl_error_json(ControlObjectClient_getLastApplError(ce->control)));
    cJSON_AddStringToObject(e->data, "controlModel", control_model_name(ControlObjectClient_getControlModel(ce->control)));
    return false;
}

static bool svc_select(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    control_entry* ce = control_for(a, params, e);
    return ce && control_result(ce, ControlObjectClient_select(ce->control), "select", result, e);
}

static bool ctl_val_op(assoc* a, cJSON* params, cJSON** result, rpc_error* e, int op)
{
    cJSON* cv = cJSON_GetObjectItemCaseSensitive(params, "ctlVal");
    if (!cv) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'ctlVal' is required");
        return false;
    }
    uint64_t oper_time = 0;
    cJSON* ot = cJSON_GetObjectItemCaseSensitive(params, "operTime");
    if (op == 2 && !ot) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'operTime' is required");
        return false;
    }
    if (ot && !(cJSON_IsString(ot) && parse_iso_ms(ot->valuestring, &oper_time))) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'operTime' must be an ISO 8601 UTC time");
        return false;
    }
    MmsValue* v = value_from_json(cv, e);
    if (!v)
        return false;
    control_entry* ce = control_for(a, params, e);
    bool ok = false;
    if (ce) {
        bool done = op == 0 ? ControlObjectClient_selectWithValue(ce->control, v)
                            : ControlObjectClient_operate(ce->control, v, oper_time);
        ok = control_result(ce, done, op == 0 ? "selectWithValue" : "operate", result, e);
    }
    MmsValue_delete(v);
    return ok;
}

static bool svc_select_with_value(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return ctl_val_op(a, p, r, e, 0); }
static bool svc_operate(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return ctl_val_op(a, p, r, e, 1); }
static bool svc_time_activated_operate(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return ctl_val_op(a, p, r, e, 2); }

static bool svc_cancel(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    control_entry* ce = control_for(a, params, e);
    return ce && control_result(ce, ControlObjectClient_cancel(ce->control), "cancel", result, e);
}

/* ---- setting groups ---- */

static bool sgcb_ref(cJSON* params, const char* element, char out[200], rpc_error* e)
{
    const char* sgcb = param_string(params, "sgcb", true, e);
    if (!sgcb)
        return false;
    if (strlen(sgcb) > 160) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "sgcb reference too long");
        return false;
    }
    snprintf(out, 200, "%s.%s", sgcb, element);
    return true;
}

static bool svc_get_sgcb_values(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    static const char* elements[] = {"NumOfSG", "ActSG", "EditSG", "CnfEdit", "LActTm"};
    static const char* keys[] = {"numOfSG", "actSG", "editSG", "cnfEdit", "lActTm"};
    char ref[200];
    if (!sgcb_ref(params, "NumOfSG", ref, e) || !require_connected(a, e))
        return false;
    *result = cJSON_CreateObject();
    for (int i = 0; i < 5; i++) {
        sgcb_ref(params, elements[i], ref, e);
        IedClientError err;
        MmsValue* v = IedConnection_readObject(a->connection, &err, ref, IEC61850_FC_SP);
        if (!v) {
            cJSON_Delete(*result);
            *result = NULL;
            rpc_set_ied_error(e, err, "getSGCBValues");
            return false;
        }
        if (MmsValue_getType(v) == MMS_UTC_TIME) {
            char iso[40];
            format_iso_ms(MmsValue_getUtcTimeInMs(v), iso);
            cJSON_AddStringToObject(*result, keys[i], iso);
        }
        else if (MmsValue_getType(v) == MMS_BOOLEAN)
            cJSON_AddBoolToObject(*result, keys[i], MmsValue_getBoolean(v));
        else
            cJSON_AddNumberToObject(*result, keys[i], (double)MmsValue_toUint32(v));
        MmsValue_delete(v);
    }
    return true;
}

static bool write_sgcb(assoc* a, cJSON* params, const char* element, MmsValue* v, rpc_error* e)
{
    char ref[200];
    bool ok = sgcb_ref(params, element, ref, e) && require_connected(a, e);
    if (ok) {
        IedClientError err;
        IedConnection_writeObject(a->connection, &err, ref, IEC61850_FC_SP, v);
        if (err != IED_ERROR_OK) {
            rpc_set_ied_error(e, err, element);
            ok = false;
        }
    }
    MmsValue_delete(v);
    return ok;
}

static bool select_sg(assoc* a, cJSON* params, rpc_error* e, const char* element)
{
    long long sg;
    if (!param_int(params, "settingGroup", &sg, e)) {
        if (!e->code)
            rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'settingGroup' is required");
        return false;
    }
    if (sg < 0 || sg > 255) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "settingGroup out of range");
        return false;
    }
    return write_sgcb(a, params, element, MmsValue_newUnsignedFromUint32((uint32_t)sg), e);
}

static bool svc_select_active_sg(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return select_sg(a, p, e, "ActSG"); }
static bool svc_select_edit_sg(assoc* a, cJSON* p, cJSON** r, rpc_error* e) { return select_sg(a, p, e, "EditSG"); }
static bool svc_confirm_edit_sg_values(assoc* a, cJSON* p, cJSON** r, rpc_error* e)
{
    return write_sgcb(a, p, "CnfEdit", MmsValue_newBoolean(true), e);
}

/* ---- files ---- */

static bool svc_get_file_directory(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* dir = param_string(params, "directory", false, e);
    const char* after = param_string(params, "continueAfter", false, e);
    if (e->code || !require_connected(a, e))
        return false;
    IedClientError err;
    bool more = false;
    LinkedList list = IedConnection_getFileDirectoryEx(a->connection, &err, dir, after, &more);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "getFileDirectory");
        if (list)
            LinkedList_destroyDeep(list, (LinkedListValueDeleteFunction)FileDirectoryEntry_destroy);
        return false;
    }
    *result = cJSON_CreateObject();
    cJSON* entries = cJSON_AddArrayToObject(*result, "entries");
    for (LinkedList el = LinkedList_getNext(list); el; el = LinkedList_getNext(el)) {
        FileDirectoryEntry fe = LinkedList_getData(el);
        char iso[40];
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", FileDirectoryEntry_getFileName(fe));
        cJSON_AddNumberToObject(item, "size", FileDirectoryEntry_getFileSize(fe));
        format_iso_ms(FileDirectoryEntry_getLastModified(fe), iso);
        cJSON_AddStringToObject(item, "lastModified", iso);
        cJSON_AddItemToArray(entries, item);
    }
    cJSON_AddBoolToObject(*result, "moreFollows", more);
    LinkedList_destroyDeep(list, (LinkedListValueDeleteFunction)FileDirectoryEntry_destroy);
    return true;
}

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
    size_t max;
    bool too_large;
} file_buffer;

static bool on_file_data(void* param, uint8_t* buffer, uint32_t bytes)
{
    file_buffer* fb = param;
    if (fb->len + bytes > fb->max) {
        fb->too_large = true;
        return false;
    }
    if (fb->len + bytes > fb->cap) {
        size_t cap = fb->cap ? fb->cap * 2 : 65536;
        while (cap < fb->len + bytes)
            cap *= 2;
        uint8_t* nd = realloc(fb->data, cap);
        if (!nd)
            return false;
        fb->data = nd;
        fb->cap = cap;
    }
    memcpy(fb->data + fb->len, buffer, bytes);
    fb->len += bytes;
    return true;
}

static bool svc_get_file(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* name = param_string(params, "file", true, e);
    long long max = DEFAULT_GET_FILE_MAX;
    param_int(params, "maxSize", &max, e);
    if (!name || e->code || !require_connected(a, e))
        return false;
    if (max < 1 || max > HARD_GET_FILE_MAX)
        max = HARD_GET_FILE_MAX;
    file_buffer fb = {.max = (size_t)max};
    IedClientError err;
    IedConnection_getFile(a->connection, &err, name, on_file_data, &fb);
    if (fb.too_large) {
        free(fb.data);
        rpc_set_error(e, RPC_LIMIT_EXCEEDED, "file is larger than maxSize (%lld bytes)", max);
        return false;
    }
    if (err != IED_ERROR_OK) {
        free(fb.data);
        rpc_set_ied_error(e, err, "getFile");
        return false;
    }
    char* b64 = base64_encode(fb.data ? fb.data : (const uint8_t*)"", fb.len);
    *result = cJSON_CreateObject();
    cJSON_AddNumberToObject(*result, "size", (double)fb.len);
    cJSON_AddStringToObject(*result, "data", b64);
    free(b64);
    free(fb.data);
    return true;
}

static bool svc_set_file(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* name = param_string(params, "file", true, e);
    const char* data = param_string(params, "data", true, e);
    if (!name || !data || !require_connected(a, e))
        return false;
    size_t len;
    uint8_t* raw = base64_decode(data, &len);
    if (!raw) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter 'data' must be base64");
        return false;
    }
    /* The IED pulls the file from us (MMS obtainFile), so stage it in a local file store. */
    char dir[600], local[700];
    snprintf(dir, sizeof(dir), "%s/", g_tmp_dir);
    char tmpl[] = "iec61850d-XXXXXX";
    snprintf(local, sizeof(local), "%s%s", dir, tmpl);
    int fd = mkstemp(local);
    bool ok = fd >= 0 && write(fd, raw, len) == (ssize_t)len;
    if (fd >= 0)
        close(fd);
    free(raw);
    if (!ok) {
        unlink(local);
        rpc_set_error(e, RPC_INTERNAL_ERROR, "cannot stage file in %s: %s", g_tmp_dir, strerror(errno));
        return false;
    }
    IedConnection_setFilestoreBasepath(a->connection, dir);
    IedClientError err;
    IedConnection_setFile(a->connection, &err, local + strlen(dir), name);
    unlink(local);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "setFile");
        return false;
    }
    return true;
}

static bool svc_delete_file(assoc* a, cJSON* params, cJSON** result, rpc_error* e)
{
    const char* name = param_string(params, "file", true, e);
    if (!name || !require_connected(a, e))
        return false;
    IedClientError err;
    IedConnection_deleteFile(a->connection, &err, name);
    if (err != IED_ERROR_OK) {
        rpc_set_ied_error(e, err, "deleteFile");
        return false;
    }
    return true;
}

static const struct { const char* name; service_fn fn; } services[] = {
    {"associate", svc_associate},
    {"release", svc_release},
    {"abort", svc_abort},
    {"getServerDirectory", svc_get_server_directory},
    {"getLogicalDeviceDirectory", svc_get_logical_device_directory},
    {"getLogicalNodeDirectory", svc_get_logical_node_directory},
    {"getDataDirectory", svc_get_data_directory},
    {"getDataDefinition", svc_get_data_definition},
    {"getDataValues", svc_get_data_values},
    {"setDataValues", svc_set_data_values},
    {"getDataSetDirectory", svc_get_data_set_directory},
    {"getDataSetValues", svc_get_data_set_values},
    {"createDataSet", svc_create_data_set},
    {"deleteDataSet", svc_delete_data_set},
    {"getBRCBValues", svc_get_brcb},
    {"setBRCBValues", svc_set_brcb},
    {"getURCBValues", svc_get_urcb},
    {"setURCBValues", svc_set_urcb},
    {"select", svc_select},
    {"selectWithValue", svc_select_with_value},
    {"operate", svc_operate},
    {"timeActivatedOperate", svc_time_activated_operate},
    {"cancel", svc_cancel},
    {"getSGCBValues", svc_get_sgcb_values},
    {"selectActiveSG", svc_select_active_sg},
    {"selectEditSG", svc_select_edit_sg},
    {"getEditSGValue", svc_get_edit_sg_value},
    {"setEditSGValue", svc_set_edit_sg_value},
    {"confirmEditSGValues", svc_confirm_edit_sg_values},
    {"getFileDirectory", svc_get_file_directory},
    {"getFile", svc_get_file},
    {"setFile", svc_set_file},
    {"deleteFile", svc_delete_file},
};

service_fn service_find(const char* method)
{
    for (size_t i = 0; i < sizeof(services) / sizeof(services[0]); i++)
        if (!strcmp(services[i].name, method))
            return services[i].fn;
    return NULL;
}
