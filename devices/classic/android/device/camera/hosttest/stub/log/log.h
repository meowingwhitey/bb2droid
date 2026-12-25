// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * Stand-in for <log/log.h> of liblog, for the host tests of camera.q20 only. The log lines go to the file the
 * test opens for each case (q20_test_log), so that a case can look for a line. camera_metadata.c of Android 11
 * also reports broken metadata to the event log (android_errorWriteLog): here that is a log line too.
 */
#pragma once

#include <stdio.h>

extern FILE *q20_test_log;

#define Q20_TEST_LOG(level, ...)                     \
    do {                                             \
        if (q20_test_log) {                          \
            fprintf(q20_test_log, "%c ", level);     \
            fprintf(q20_test_log, __VA_ARGS__);      \
            fputc('\n', q20_test_log);               \
            fflush(q20_test_log);                    \
        }                                            \
    } while (0)

#define ALOGD(...) Q20_TEST_LOG('D', __VA_ARGS__)
#define ALOGI(...) Q20_TEST_LOG('I', __VA_ARGS__)
#define ALOGW(...) Q20_TEST_LOG('W', __VA_ARGS__)
#define ALOGE(...) Q20_TEST_LOG('E', __VA_ARGS__)

#define android_errorWriteLog(tag, sub) Q20_TEST_LOG('E', "event 0x%x: %s", (unsigned)(tag), sub)
