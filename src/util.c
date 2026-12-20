/*
 * iec61850d - logging, encodings, time, JSON-RPC error and parameter helpers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "daemon.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

int g_log_level = LOG_INFO;
char g_tmp_dir[512] = "/tmp";

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

void log_msg(int level, const char* fmt, ...)
{
    if (level > g_log_level)
        return;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm;
    gmtime_r(&tv.tv_sec, &tm);
    static const char* names[] = {"error", "info", "debug"};
    pthread_mutex_lock(&log_lock);
    fprintf(stderr, "%02d:%02d:%02d.%03ld iec61850d %s: ", tm.tm_hour, tm.tm_min, tm.tm_sec,
            (long)(tv.tv_usec / 1000), names[level]);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    pthread_mutex_unlock(&log_lock);
#ifdef __ANDROID__
    static const int prio[] = {ANDROID_LOG_ERROR, ANDROID_LOG_INFO, ANDROID_LOG_DEBUG};
    va_start(ap, fmt);
    __android_log_vprint(prio[level], "iec61850d", fmt, ap);
    va_end(ap);
#endif
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char* base64_encode(const uint8_t* data, size_t len)
{
    size_t out_len = 4 * ((len + 2) / 3);
    char* out = malloc(out_len + 1);
    if (!out)
        return NULL;
    size_t i = 0, o = 0;
    while (i + 2 < len) {
        uint32_t v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8 | data[i + 2];
        out[o++] = b64[v >> 18];
        out[o++] = b64[(v >> 12) & 63];
        out[o++] = b64[(v >> 6) & 63];
        out[o++] = b64[v & 63];
        i += 3;
    }
    if (i < len) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len)
            v |= (uint32_t)data[i + 1] << 8;
        out[o++] = b64[v >> 18];
        out[o++] = b64[(v >> 12) & 63];
        out[o++] = (i + 1 < len) ? b64[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    return out;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

uint8_t* base64_decode(const char* text, size_t* out_len)
{
    size_t len = strlen(text);
    uint8_t* out = malloc(len / 4 * 3 + 3);
    if (!out)
        return NULL;
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if (c == '=')
            break;
        if (isspace((unsigned char)c))
            continue;
        int v = b64_value(c);
        if (v < 0) {
            free(out);
            return NULL;
        }
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    *out_len = o;
    return out;
}

char* hex_encode(const uint8_t* data, size_t len)
{
    static const char digits[] = "0123456789abcdef";
    char* out = malloc(2 * len + 1);
    if (!out)
        return NULL;
    for (size_t i = 0; i < len; i++) {
        out[2 * i] = digits[data[i] >> 4];
        out[2 * i + 1] = digits[data[i] & 15];
    }
    out[2 * len] = '\0';
    return out;
}

uint8_t* hex_decode(const char* text, size_t* out_len)
{
    size_t len = strlen(text);
    if (len % 2)
        return NULL;
    uint8_t* out = malloc(len / 2 + 1);
    if (!out)
        return NULL;
    for (size_t i = 0; i < len; i += 2) {
        int hi = isxdigit((unsigned char)text[i]) ? (isdigit((unsigned char)text[i]) ? text[i] - '0' : (tolower((unsigned char)text[i]) - 'a' + 10)) : -1;
        int lo = isxdigit((unsigned char)text[i + 1]) ? (isdigit((unsigned char)text[i + 1]) ? text[i + 1] - '0' : (tolower((unsigned char)text[i + 1]) - 'a' + 10)) : -1;
        if (hi < 0 || lo < 0) {
            free(out);
            return NULL;
        }
        out[i / 2] = (uint8_t)(hi << 4 | lo);
    }
    *out_len = len / 2;
    return out;
}

void format_iso_ms(uint64_t ms, char out[40])
{
    time_t secs = (time_t)(ms / 1000);
    struct tm tm;
    gmtime_r(&secs, &tm);
    snprintf(out, 40, "%04d-%02d-%02dT%02d:%02d:%02d.%03uZ", (tm.tm_year + 1900) % 10000, (tm.tm_mon + 1) % 100,
             tm.tm_mday % 100, tm.tm_hour % 100, tm.tm_min % 100, tm.tm_sec % 100, (unsigned)(ms % 1000));
}

bool parse_iso_ms(const char* text, uint64_t* ms)
{
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    int consumed = 0;
    if (sscanf(text, "%4d-%2d-%2dT%2d:%2d:%2d%n", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min,
               &tm.tm_sec, &consumed) != 6)
        return false;
    const char* p = text + consumed;
    unsigned frac = 0;
    if (*p == '.') {
        int digits = 0;
        p++;
        while (isdigit((unsigned char)*p)) {
            if (digits < 3) {
                frac = frac * 10 + (unsigned)(*p - '0');
                digits++;
            }
            p++;
        }
        while (digits < 3) {
            frac *= 10;
            digits++;
        }
    }
    if (strcmp(p, "Z") != 0)
        return false;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    time_t secs = timegm(&tm);
    if (secs == (time_t)-1)
        return false;
    *ms = (uint64_t)secs * 1000 + frac;
    return true;
}

bool constant_time_equals(const char* a, const char* b)
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = (unsigned char)(la != lb);
    for (size_t i = 0; i < la; i++)
        diff |= (unsigned char)(a[i] ^ b[i % (lb ? lb : 1)]);
    return diff == 0 && lb > 0;
}

void rpc_set_error(rpc_error* e, int code, const char* fmt, ...)
{
    e->code = code;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->message, sizeof(e->message), fmt, ap);
    va_end(ap);
}

const char* service_error_name(int code)
{
    switch (code) {
    case SE_INSTANCE_NOT_AVAILABLE: return "instance-not-available";
    case SE_INSTANCE_IN_USE: return "instance-in-use";
    case SE_ACCESS_VIOLATION: return "access-violation";
    case SE_ACCESS_NOT_ALLOWED_IN_CURRENT_STATE: return "access-not-allowed-in-current-state";
    case SE_PARAMETER_VALUE_INAPPROPRIATE: return "parameter-value-inappropriate";
    case SE_PARAMETER_VALUE_INCONSISTENT: return "parameter-value-inconsistent";
    case SE_CLASS_NOT_SUPPORTED: return "class-not-supported";
    case SE_INSTANCE_LOCKED_BY_OTHER_CLIENT: return "instance-locked-by-other-client";
    case SE_CONTROL_MUST_BE_SELECTED: return "control-must-be-selected";
    case SE_TYPE_CONFLICT: return "type-conflict";
    case SE_FAILED_DUE_TO_COMMUNICATIONS_CONSTRAINT: return "failed-due-to-communications-constraint";
    case SE_FAILED_DUE_TO_SERVER_CONSTRAINT: return "failed-due-to-server-constraint";
    case SE_NOT_CONNECTED: return "not-connected";
    case SE_CONNECTION_LOST: return "connection-lost";
    case SE_CONNECTION_REJECTED: return "connection-rejected";
    case SE_TIMEOUT: return "timeout";
    case SE_SERVICE_NOT_SUPPORTED: return "service-not-supported";
    default: return "unknown";
    }
}

static int service_error_for(IedClientError err)
{
    switch (err) {
    case IED_ERROR_OBJECT_DOES_NOT_EXIST:
    case IED_ERROR_OBJECT_UNDEFINED:
    case IED_ERROR_OBJECT_REFERENCE_INVALID:
    case IED_ERROR_INVALID_ADDRESS:
        return SE_INSTANCE_NOT_AVAILABLE;
    case IED_ERROR_OBJECT_EXISTS:
        return SE_INSTANCE_IN_USE;
    case IED_ERROR_ACCESS_DENIED:
        return SE_ACCESS_VIOLATION;
    case IED_ERROR_TEMPORARILY_UNAVAILABLE:
    case IED_ERROR_ALREADY_CONNECTED:
        return SE_ACCESS_NOT_ALLOWED_IN_CURRENT_STATE;
    case IED_ERROR_OBJECT_VALUE_INVALID:
    case IED_ERROR_USER_PROVIDED_INVALID_ARGUMENT:
        return SE_PARAMETER_VALUE_INAPPROPRIATE;
    case IED_ERROR_OBJECT_ATTRIBUTE_INCONSISTENT:
    case IED_ERROR_OBJECT_CONSTRAINT_CONFLICT:
    case IED_ERROR_ENABLE_REPORT_FAILED_DATASET_MISMATCH:
        return SE_PARAMETER_VALUE_INCONSISTENT;
    case IED_ERROR_OBJECT_ACCESS_UNSUPPORTED:
        return SE_CLASS_NOT_SUPPORTED;
    case IED_ERROR_TYPE_INCONSISTENT:
    case IED_ERROR_TYPE_UNSUPPORTED:
        return SE_TYPE_CONFLICT;
    case IED_ERROR_MALFORMED_MESSAGE:
    case IED_ERROR_UNEXPECTED_VALUE_RECEIVED:
    case IED_ERROR_OUTSTANDING_CALL_LIMIT_REACHED:
        return SE_FAILED_DUE_TO_COMMUNICATIONS_CONSTRAINT;
    case IED_ERROR_HARDWARE_FAULT:
    case IED_ERROR_OBJECT_INVALIDATED:
        return SE_FAILED_DUE_TO_SERVER_CONSTRAINT;
    case IED_ERROR_NOT_CONNECTED:
        return SE_NOT_CONNECTED;
    case IED_ERROR_CONNECTION_LOST:
        return SE_CONNECTION_LOST;
    case IED_ERROR_CONNECTION_REJECTED:
        return SE_CONNECTION_REJECTED;
    case IED_ERROR_TIMEOUT:
        return SE_TIMEOUT;
    case IED_ERROR_SERVICE_NOT_SUPPORTED:
    case IED_ERROR_SERVICE_NOT_IMPLEMENTED:
        return SE_SERVICE_NOT_SUPPORTED;
    default:
        return SE_UNKNOWN;
    }
}

void rpc_set_ied_error(rpc_error* e, IedClientError err, const char* what)
{
    int code = service_error_for(err);
    rpc_set_error(e, code, "%s: %s", what, service_error_name(code));
    cJSON_Delete(e->data);
    e->data = cJSON_CreateObject();
    cJSON_AddStringToObject(e->data, "serviceError", service_error_name(code));
    cJSON_AddStringToObject(e->data, "detail", IedClientError_toString(err));
}

cJSON* rpc_error_to_json(rpc_error* e)
{
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(obj, "code", e->code);
    cJSON_AddStringToObject(obj, "message", e->message[0] ? e->message : "error");
    if (e->data) {
        cJSON_AddItemToObject(obj, "data", e->data);
        e->data = NULL;
    }
    return obj;
}

const char* param_string(cJSON* params, const char* name, bool required, rpc_error* e)
{
    cJSON* item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (cJSON_IsString(item))
        return item->valuestring;
    if (item || required)
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter '%s' must be a string", name);
    return NULL;
}

bool param_int(cJSON* params, const char* name, long long* out, rpc_error* e)
{
    cJSON* item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item)
        return false;
    if (!cJSON_IsNumber(item) || item->valuedouble != (double)(long long)item->valuedouble) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter '%s' must be an integer", name);
        return false;
    }
    *out = (long long)item->valuedouble;
    return true;
}

bool param_bool(cJSON* params, const char* name, bool* out, rpc_error* e)
{
    cJSON* item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item)
        return false;
    if (!cJSON_IsBool(item)) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter '%s' must be a boolean", name);
        return false;
    }
    *out = cJSON_IsTrue(item);
    return true;
}

bool param_fc(cJSON* params, const char* name, FunctionalConstraint* out, bool required, rpc_error* e)
{
    const char* s = param_string(params, name, required, e);
    if (!s)
        return false;
    FunctionalConstraint fc = FunctionalConstraint_fromString(s);
    if (fc == IEC61850_FC_NONE || fc == IEC61850_FC_ALL || strlen(s) != 2) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "parameter '%s': unknown functional constraint '%s'", name, s);
        return false;
    }
    *out = fc;
    return true;
}
