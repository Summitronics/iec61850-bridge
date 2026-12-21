/*
 * iec61850-goose-pub - publishes a fixed GOOSE sequence with libIEC61850, for capture tests.
 *
 * Eight messages of E01_P1PROT/LLN0$GO$gcbTrip (APPID 0x3001, VLAN 10, priority 4, confRev 2):
 * three with stNum 1, a trip (stNum 2) three times, then the breaker open (stNum 3) twice, 20 ms
 * apart. Raw sockets need root: `sudo iec61850-goose-pub lo`.
 *
 * Copyright (C) 2026 Summitronics
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "mms_value.h"
#include "goose_publisher.h"
#include "hal_thread.h"

int main(int argc, char** argv)
{
    if (argc != 2) {
        fprintf(stderr, "Usage: iec61850-goose-pub IFACE\n");
        return 2;
    }
    LinkedList values = LinkedList_create();
    MmsValue* pos = MmsValue_newBitString(2);           /* Dbpos intermediate (00) */
    MmsValue* q = MmsValue_newBitString(13);
    MmsValue* t = MmsValue_newUtcTimeByMsTime(1798704000123ULL);
    MmsValue* mag = MmsValue_newFloat(231.5f);
    MmsValue* tr = MmsValue_newBoolean(false);
    MmsValue* st = MmsValue_createEmptyStructure(2);
    MmsValue_setElement(st, 0, MmsValue_newIntegerFromInt32(-42));
    MmsValue_setElement(st, 1, MmsValue_newVisibleString("ok"));
    LinkedList_add(values, pos);
    LinkedList_add(values, q);
    LinkedList_add(values, t);
    LinkedList_add(values, mag);
    LinkedList_add(values, tr);
    LinkedList_add(values, st);
    LinkedList_add(values, MmsValue_newUnsignedFromUint32(7));

    CommParameters p = {0};
    p.appId = 0x3001;
    uint8_t dst[6] = {0x01, 0x0c, 0xcd, 0x01, 0x00, 0x10};
    for (int i = 0; i < 6; i++) p.dstAddress[i] = dst[i];
    p.vlanId = 10;
    p.vlanPriority = 4;
    GoosePublisher pub = GoosePublisher_create(&p, argv[1]);
    if (!pub) return 1;
    GoosePublisher_setGoCbRef(pub, "E01_P1PROT/LLN0$GO$gcbTrip");
    GoosePublisher_setDataSetRef(pub, "E01_P1PROT/LLN0$dsTrip");
    GoosePublisher_setGoID(pub, "E01_P1_Trip");
    GoosePublisher_setConfRev(pub, 2);
    GoosePublisher_setTimeAllowedToLive(pub, 2000);
    /* stNum 1: 3 repeats; then a trip (stNum 2) with 3 repeats; then the breaker opens (stNum 3). */
    for (int i = 0; i < 3; i++) { GoosePublisher_publish(pub, values); Thread_sleep(20); }
    MmsValue_setBoolean(tr, true);
    MmsValue_setUtcTimeMs(t, 1798704001456ULL);
    GoosePublisher_increaseStNum(pub);
    for (int i = 0; i < 3; i++) { GoosePublisher_publish(pub, values); Thread_sleep(20); }
    MmsValue_setBitStringBit(pos, 1, true);             /* off (01) */
    MmsValue_setFloat(mag, 0.0f);
    GoosePublisher_increaseStNum(pub);
    for (int i = 0; i < 2; i++) { GoosePublisher_publish(pub, values); Thread_sleep(20); }
    GoosePublisher_destroy(pub);
    return 0;
}
