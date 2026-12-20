/*
 * iec61850d - MMS values and type specifications as protocol JSON.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "daemon.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static cJSON* typed(const char* type)
{
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "type", type);
    return obj;
}

const char* access_error_name(MmsDataAccessError err)
{
    switch (err) {
    case DATA_ACCESS_ERROR_OBJECT_INVALIDATED: return "object-invalidated";
    case DATA_ACCESS_ERROR_HARDWARE_FAULT: return "hardware-fault";
    case DATA_ACCESS_ERROR_TEMPORARILY_UNAVAILABLE: return "temporarily-unavailable";
    case DATA_ACCESS_ERROR_OBJECT_ACCESS_DENIED: return "object-access-denied";
    case DATA_ACCESS_ERROR_OBJECT_UNDEFINED: return "object-undefined";
    case DATA_ACCESS_ERROR_INVALID_ADDRESS: return "invalid-address";
    case DATA_ACCESS_ERROR_TYPE_UNSUPPORTED: return "type-unsupported";
    case DATA_ACCESS_ERROR_TYPE_INCONSISTENT: return "type-inconsistent";
    case DATA_ACCESS_ERROR_OBJECT_ATTRIBUTE_INCONSISTENT: return "object-attribute-inconsistent";
    case DATA_ACCESS_ERROR_OBJECT_ACCESS_UNSUPPORTED: return "object-access-unsupported";
    case DATA_ACCESS_ERROR_OBJECT_NONE_EXISTENT: return "object-non-existent";
    case DATA_ACCESS_ERROR_OBJECT_VALUE_INVALID: return "object-value-invalid";
    default: return "unknown";
    }
}

static void add_float(cJSON* obj, double v)
{
    if (isnan(v))
        cJSON_AddStringToObject(obj, "value", "NaN");
    else if (isinf(v))
        cJSON_AddStringToObject(obj, "value", v > 0 ? "Infinity" : "-Infinity");
    else
        cJSON_AddNumberToObject(obj, "value", v);
}

cJSON* value_to_json(MmsValue* value)
{
    if (!value)
        return cJSON_CreateNull();

    cJSON* obj;
    char iso[40];

    switch (MmsValue_getType(value)) {
    case MMS_BOOLEAN:
        obj = typed("boolean");
        cJSON_AddBoolToObject(obj, "value", MmsValue_getBoolean(value));
        return obj;
    case MMS_INTEGER:
        obj = typed("int");
        cJSON_AddNumberToObject(obj, "value", (double)MmsValue_toInt64(value));
        return obj;
    case MMS_UNSIGNED:
        obj = typed("uint");
        cJSON_AddNumberToObject(obj, "value", (double)MmsValue_toUint32(value));
        return obj;
    case MMS_FLOAT:
        obj = typed("float");
        add_float(obj, MmsValue_toDouble(value));
        return obj;
    case MMS_BIT_STRING: {
        int size = MmsValue_getBitStringSize(value);
        char* bits = malloc((size_t)size + 1);
        for (int i = 0; i < size; i++)
            bits[i] = MmsValue_getBitStringBit(value, i) ? '1' : '0';
        bits[size] = '\0';
        obj = typed("bitString");
        cJSON_AddStringToObject(obj, "value", bits);
        free(bits);
        return obj;
    }
    case MMS_OCTET_STRING: {
        char* hex = hex_encode(MmsValue_getOctetStringBuffer(value), (size_t)MmsValue_getOctetStringSize(value));
        obj = typed("octetString");
        cJSON_AddStringToObject(obj, "value", hex);
        free(hex);
        return obj;
    }
    case MMS_VISIBLE_STRING:
        obj = typed("visibleString");
        cJSON_AddStringToObject(obj, "value", MmsValue_toString(value) ? MmsValue_toString(value) : "");
        return obj;
    case MMS_STRING:
        obj = typed("unicodeString");
        cJSON_AddStringToObject(obj, "value", MmsValue_toString(value) ? MmsValue_toString(value) : "");
        return obj;
    case MMS_UTC_TIME: {
        format_iso_ms(MmsValue_getUtcTimeInMs(value), iso);
        uint8_t q = MmsValue_getUtcTimeQuality(value);
        obj = typed("utcTime");
        cJSON_AddStringToObject(obj, "value", iso);
        cJSON* quality = cJSON_AddObjectToObject(obj, "quality");
        cJSON_AddBoolToObject(quality, "leapSecondsKnown", (q & 0x80) != 0);
        cJSON_AddBoolToObject(quality, "clockFailure", (q & 0x40) != 0);
        cJSON_AddBoolToObject(quality, "clockNotSynchronized", (q & 0x20) != 0);
        cJSON_AddNumberToObject(quality, "timeAccuracy", q & 0x1f);
        return obj;
    }
    case MMS_BINARY_TIME:
        format_iso_ms(MmsValue_getBinaryTimeAsUtcMs(value), iso);
        obj = typed("binaryTime");
        cJSON_AddStringToObject(obj, "value", iso);
        return obj;
    case MMS_STRUCTURE:
    case MMS_ARRAY: {
        obj = typed(MmsValue_getType(value) == MMS_STRUCTURE ? "structure" : "array");
        cJSON* items = cJSON_AddArrayToObject(obj, "value");
        int n = MmsValue_getArraySize(value);
        for (int i = 0; i < n; i++)
            cJSON_AddItemToArray(items, value_to_json(MmsValue_getElement(value, i)));
        return obj;
    }
    case MMS_DATA_ACCESS_ERROR:
        obj = typed("error");
        cJSON_AddStringToObject(obj, "value", access_error_name(MmsValue_getDataAccessError(value)));
        return obj;
    default: {
        char text[256];
        MmsValue_printToBuffer(value, text, sizeof(text));
        obj = typed("other");
        cJSON_AddStringToObject(obj, "value", text);
        return obj;
    }
    }
}

static bool json_integer(cJSON* v, double min, double max, double* out)
{
    if (!cJSON_IsNumber(v) || v->valuedouble != floor(v->valuedouble) || v->valuedouble < min || v->valuedouble > max)
        return false;
    *out = v->valuedouble;
    return true;
}

MmsValue* value_from_json(cJSON* json, rpc_error* e)
{
    cJSON* t = cJSON_GetObjectItemCaseSensitive(json, "type");
    cJSON* v = cJSON_GetObjectItemCaseSensitive(json, "value");
    if (!cJSON_IsString(t) || !v) {
        rpc_set_error(e, RPC_INVALID_PARAMS, "a value needs 'type' and 'value'");
        return NULL;
    }
    const char* type = t->valuestring;
    double d = 0;

    if (!strcmp(type, "boolean")) {
        if (cJSON_IsBool(v))
            return MmsValue_newBoolean(cJSON_IsTrue(v));
    }
    else if (!strcmp(type, "int")) {
        if (json_integer(v, -9007199254740991.0, 9007199254740991.0, &d))
            return MmsValue_newIntegerFromInt64((int64_t)d);
    }
    else if (!strcmp(type, "uint")) {
        if (json_integer(v, 0, 4294967295.0, &d))
            return MmsValue_newUnsignedFromUint32((uint32_t)d);
    }
    else if (!strcmp(type, "float")) {
        cJSON* bits = cJSON_GetObjectItemCaseSensitive(json, "bits");
        bool dbl = cJSON_IsNumber(bits) && bits->valueint == 64;
        double f;
        if (cJSON_IsNumber(v))
            f = v->valuedouble;
        else if (cJSON_IsString(v) && !strcmp(v->valuestring, "NaN"))
            f = NAN;
        else if (cJSON_IsString(v) && !strcmp(v->valuestring, "Infinity"))
            f = INFINITY;
        else if (cJSON_IsString(v) && !strcmp(v->valuestring, "-Infinity"))
            f = -INFINITY;
        else
            goto bad;
        return dbl ? MmsValue_newDouble(f) : MmsValue_newFloat((float)f);
    }
    else if (!strcmp(type, "bitString")) {
        if (cJSON_IsString(v)) {
            size_t n = strlen(v->valuestring);
            if (strspn(v->valuestring, "01") == n) {
                MmsValue* bs = MmsValue_newBitString((int)n);
                for (size_t i = 0; i < n; i++)
                    MmsValue_setBitStringBit(bs, (int)i, v->valuestring[i] == '1');
                return bs;
            }
        }
    }
    else if (!strcmp(type, "octetString")) {
        size_t n;
        uint8_t* buf = cJSON_IsString(v) ? hex_decode(v->valuestring, &n) : NULL;
        if (buf) {
            MmsValue* os = MmsValue_newOctetString((int)n, (int)n);
            MmsValue_setOctetString(os, buf, (int)n);
            free(buf);
            return os;
        }
    }
    else if (!strcmp(type, "visibleString")) {
        if (cJSON_IsString(v))
            return MmsValue_newVisibleString(v->valuestring);
    }
    else if (!strcmp(type, "unicodeString")) {
        if (cJSON_IsString(v))
            return MmsValue_newMmsString(v->valuestring);
    }
    else if (!strcmp(type, "utcTime") || !strcmp(type, "binaryTime")) {
        uint64_t ms;
        if (cJSON_IsString(v) ? parse_iso_ms(v->valuestring, &ms) : json_integer(v, 0, 9007199254740991.0, &d)) {
            if (!cJSON_IsString(v))
                ms = (uint64_t)d;
            if (!strcmp(type, "binaryTime")) {
                MmsValue* bt = MmsValue_newBinaryTime(false);
                MmsValue_setBinaryTime(bt, ms);
                return bt;
            }
            MmsValue* ut = MmsValue_newUtcTimeByMsTime(ms);
            cJSON* q = cJSON_GetObjectItemCaseSensitive(json, "quality");
            if (cJSON_IsObject(q)) {
                uint8_t quality = 0;
                cJSON* acc = cJSON_GetObjectItemCaseSensitive(q, "timeAccuracy");
                if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(q, "leapSecondsKnown")))
                    quality |= 0x80;
                if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(q, "clockFailure")))
                    quality |= 0x40;
                if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(q, "clockNotSynchronized")))
                    quality |= 0x20;
                if (cJSON_IsNumber(acc))
                    quality |= (uint8_t)(acc->valueint & 0x1f);
                MmsValue_setUtcTimeQuality(ut, quality);
            }
            return ut;
        }
    }
    else if (!strcmp(type, "structure") || !strcmp(type, "array")) {
        if (cJSON_IsArray(v)) {
            int n = cJSON_GetArraySize(v);
            MmsValue* c = !strcmp(type, "structure") ? MmsValue_createEmptyStructure(n) : MmsValue_createEmptyArray(n);
            for (int i = 0; i < n; i++) {
                MmsValue* el = value_from_json(cJSON_GetArrayItem(v, i), e);
                if (!el) {
                    MmsValue_delete(c);
                    return NULL;
                }
                MmsValue_setElement(c, i, el);
            }
            return c;
        }
    }
    else {
        rpc_set_error(e, RPC_INVALID_PARAMS, "unknown value type '%s'", type);
        return NULL;
    }
bad:
    rpc_set_error(e, RPC_INVALID_PARAMS, "invalid value for type '%s'", type);
    return NULL;
}

static const char* spec_type_name(MmsType t)
{
    switch (t) {
    case MMS_ARRAY: return "array";
    case MMS_STRUCTURE: return "structure";
    case MMS_BOOLEAN: return "boolean";
    case MMS_BIT_STRING: return "bitString";
    case MMS_INTEGER: return "int";
    case MMS_UNSIGNED: return "uint";
    case MMS_FLOAT: return "float";
    case MMS_OCTET_STRING: return "octetString";
    case MMS_VISIBLE_STRING: return "visibleString";
    case MMS_BINARY_TIME: return "binaryTime";
    case MMS_STRING: return "unicodeString";
    case MMS_UTC_TIME: return "utcTime";
    default: return "other";
    }
}

cJSON* typespec_to_json(MmsVariableSpecification* spec)
{
    cJSON* obj = cJSON_CreateObject();
    const char* name = MmsVariableSpecification_getName(spec);
    if (name)
        cJSON_AddStringToObject(obj, "name", name);
    MmsType t = MmsVariableSpecification_getType(spec);
    cJSON_AddStringToObject(obj, "type", spec_type_name(t));
    int size = MmsVariableSpecification_getSize(spec);

    switch (t) {
    case MMS_STRUCTURE: {
        cJSON* comps = cJSON_AddArrayToObject(obj, "components");
        for (int i = 0; i < size; i++)
            cJSON_AddItemToArray(comps, typespec_to_json(MmsVariableSpecification_getChildSpecificationByIndex(spec, i)));
        break;
    }
    case MMS_ARRAY:
        cJSON_AddNumberToObject(obj, "size", size);
        cJSON_AddItemToObject(obj, "element", typespec_to_json(MmsVariableSpecification_getArrayElementSpecification(spec)));
        break;
    case MMS_INTEGER:
    case MMS_UNSIGNED:
    case MMS_FLOAT:
        cJSON_AddNumberToObject(obj, "bits", size);
        break;
    case MMS_BIT_STRING:
    case MMS_OCTET_STRING:
    case MMS_VISIBLE_STRING:
    case MMS_STRING:
        /* MMS encodes "variable length, at most N" as -N */
        cJSON_AddNumberToObject(obj, "size", size < 0 ? -size : size);
        cJSON_AddBoolToObject(obj, "variable", size < 0);
        break;
    case MMS_BINARY_TIME:
        cJSON_AddBoolToObject(obj, "withDate", size == 6);
        break;
    default:
        break;
    }
    return obj;
}

cJSON* reference_with_fc_to_json(const char* entry)
{
    cJSON* obj = cJSON_CreateObject();
    const char* bracket = strrchr(entry, '[');
    size_t len = strlen(entry);
    if (bracket && len > 0 && entry[len - 1] == ']' && entry + len - bracket == 4) {
        char fc[3] = {bracket[1], bracket[2], '\0'};
        char* ref = strndup(entry, (size_t)(bracket - entry));
        cJSON_AddStringToObject(obj, "reference", ref);
        cJSON_AddStringToObject(obj, "fc", fc);
        free(ref);
    }
    else {
        cJSON_AddStringToObject(obj, "reference", entry);
    }
    return obj;
}

cJSON* string_list_to_json(LinkedList list)
{
    cJSON* arr = cJSON_CreateArray();
    for (LinkedList el = LinkedList_getNext(list); el; el = LinkedList_getNext(el))
        cJSON_AddItemToArray(arr, cJSON_CreateString((const char*)LinkedList_getData(el)));
    return arr;
}
