// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// A small QMI client over one QMUX control channel of the modem: the kernel's /dev/smdcntlN
// (one QMUX message per write and per read, interface byte 0x01 included), or, in host tests,
// "unix:<path>", a datagram socket to a simulated device. Thread-safe: any thread may send a
// request and wait for its answer; one reader thread delivers answers and passes indications to
// a callback.
#pragma once

#include <stddef.h>
#include <stdint.h>

#define QMI_SVC_CTL 0x00
#define QMI_SVC_WDS 0x01
#define QMI_SVC_DMS 0x02
#define QMI_SVC_NAS 0x03
#define QMI_SVC_WMS 0x05
#define QMI_SVC_VOICE 0x09
#define QMI_SVC_UIM 0x0B
#define QMI_SVC_WDA 0x1A

#define QMI_MAX_MSG 2048

// One answer or indication: the TLV area of the QMI SDU.
struct qmi_msg {
    uint8_t svc, client;
    uint16_t msg;
    uint16_t tlv_len;
    uint8_t tlv[QMI_MAX_MSG];
};

// Indications (and unexpected answers) go to this callback, on the reader thread.
typedef void (*qmi_indication_fn)(const struct qmi_msg *m, void *arg);

// 0 or -errno. dev: "/dev/smdcntlN" or "unix:<path>".
int qmi_open(const char *dev, qmi_indication_fn ind, void *arg);
void qmi_close(void);
// 1 while the channel works; 0 after the kernel stopped it or the device failed.
int qmi_alive(void);

// Sends one request and waits up to timeout_ms for its answer. 0 (answer in *out, its QMI result
// in *qmi_error: 0 success, else the QMI error code), -ETIMEDOUT, -EPERM (refused by the
// kernel's allow-list), or another -errno.
int qmi_request(uint8_t svc, uint8_t client, uint16_t msg, const uint8_t *tlvs, size_t tlv_len,
                struct qmi_msg *out, int *qmi_error, int timeout_ms);

// A client ID for a service (CTL get client ID), or -errno. qmi_release_client gives it back.
int qmi_get_client(uint8_t svc);
void qmi_release_client(uint8_t svc, uint8_t client);

// TLV helpers on an answer.
const uint8_t *qmi_tlv(const struct qmi_msg *m, uint8_t type, uint16_t *len);
uint16_t qmi_le16(const uint8_t *p);
uint32_t qmi_le32(const uint8_t *p);

// Builds a TLV into buf at *n (bounded by cap). Returns 0, or -1 when it does not fit.
int qmi_put_tlv(uint8_t *buf, size_t cap, size_t *n, uint8_t type, const void *value, uint16_t len);
