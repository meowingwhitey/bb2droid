// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// libq20-ril: the vendor RIL library of the BlackBerry Classic, loaded by rild (hardware/ril,
// RIL_VERSION 12, served to telephony as IRadio 1.1 by libril). It speaks QMI to the modem BB10
// left running, on the kernel's /dev/smdcntl0 (QMUX channel DATA5_CNTL), through qmi.c.
//
// What it does, and what it never does:
//   - Answers from DMS (baseband version, IMEI), UIM (card status; SIM files read through
//     get-file-attributes, read-transparent and read-record), NAS (registration, operator,
//     signal) and WDS (data calls). A poller refreshes NAS, UIM and the call every 10 s and sends
//     the unsolicited notices when something changed.
//   - Data: SETUP_DATA_CALL binds to the call already up on the port (BB10's) or starts one on
//     the profile whose APN matches, reads the runtime settings, sets up the interface (raw IP and
//     the QoS header as WDA reports the port's format, address, MTU, up; ConnectivityService does
//     not set addresses on cellular links) and answers with the call's real IP family. Data
//     requests run one at a time. No profile is written; SET_INITIAL_ATTACH_APN and
//     SET_DATA_PROFILE are answered with success and change nothing.
//   - The modem's state stays as BB10 left it: the operating mode is never set (RADIO_POWER on is
//     answered with success, off is refused with OPERATION_NOT_ALLOWED and the radio stays
//     reported on), the network selection and the preferred network type are never changed,
//     nothing is written to the SIM.
//   - QMI client IDs are given back when a start fails and on RIL_REQUEST_SHUTDOWN.
//   - Data can be held (ro.vendor.q20.ril.data_default, vendor.q20.ril.data; see data_held()): then
//     SETUP_DATA_CALL fails with a temporary cause and a 60 s retry, and nothing reaches the modem or
//     rmnet0.
//   - SMS (WMS: send, receive and acknowledge, read the SMSC address) and call control (VOICE: dial, answer,
//     hang up, call list, DTMF; the call's audio is the audio HAL's) are compiled in but stay off, answering
//     REQUEST_NOT_SUPPORTED and asking for no WMS or VOICE client, unless ro.vendor.q20.ril.sms or
//     ro.vendor.q20.ril.voice is "on"; the kernel refuses both services unless booted with
//     q20_modem_allow=wms, voice or wms,voice. BB10's MT message settings (delivery, storage) are
//     never changed and no message is deleted; emergency numbers are refused (see dial()).
//   - Its log never carries an identifier: no IMEI, IMSI, ICCID, phone number, SMSC, cell or area
//     code, no address or part of one (IPv4 only as "set" and the prefix length), no SMS text or
//     PDU, no number dialled or calling, no DTMF digit.
//
// rild arguments (vendor.rild.libargs): -d <device> (default /dev/smdcntl0), -i <interface>
// (default rmnet0), -l auto|ip|keep (auto, the default: rmnet0's link protocol and QoS header as WDA
// get data format reports the port's; ip: raw IP and the QoS header; keep: rmnet0 left as it is).
#define RIL_SHLIB
#include <telephony/ril.h>

#include "qmi.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <poll.h>
#include <sys/inotify.h>
#endif

#ifdef Q20_RIL_HOST
#define RETRY_S 1                  // host tests: the simulated device appears within seconds
#else
#define RETRY_S 60
#endif

#ifdef Q20_RIL_HOST
#define QLOG(...) do { fprintf(stderr, "Q20RIL "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#else
#define LOG_TAG "Q20RIL"
#include <arpa/inet.h>
#include <sys/system_properties.h>
#include <linux/sockios.h>
#include <log/log.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#define QLOG(...) __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#endif

static const struct RIL_Env *s_env;
#define RIL_onRequestComplete(t, e, r, l) s_env->OnRequestComplete(t, e, r, l)
#define RIL_onUnsolicitedResponse(a, b, c) s_env->OnUnsolicitedResponse(a, b, c)

// ------------------------------------------------------------------------------------------
// Options and state

static const char *o_dev = "/dev/smdcntl0";
static const char *o_iface = "rmnet0";
enum { LLP_AUTO, LLP_IP, LLP_KEEP };
static int o_llp = LLP_AUTO;  // -l auto|ip|keep
static int o_sms, o_voice;    // ro.vendor.q20.ril.sms, ro.vendor.q20.ril.voice = on (read at RIL_Init)

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_ready;
static int g_shutdown;        // RIL_REQUEST_SHUTDOWN received: nothing more is sent
static int c_dms, c_nas, c_uim, c_wds, c_wda, c_wms, c_voice;

struct net {
    int valid;
    int reg;           // RIL registration state: 0 not, 1 home, 2 searching, 3 denied, 4 unknown, 5 roaming
    int ps_reg;
    int rat;           // RIL_RadioTechnology
    int mcc, mnc, mnc3;
    char name[64];     // operator name, only a plain word
};

struct sig {
    int valid, radio, dbm, rsrq, rsrp, snr;
};

struct app {
    int type, state, perso, pin1, pin2, univ;
    char aid[2 * 32 + 1];
};

struct card {
    int valid, state, upin, napps;
    struct app apps[RIL_CARD_MAX_APPS];
};

struct call {
    int active, started;
    uint32_t handle;
    int family, mtu, prefix4;
    uint32_t ipv4, gw4, dns4[2];
    char apn[100];
};

static struct net g_net;
static struct sig g_sig;
static struct card g_card;
static struct call g_call;

// ------------------------------------------------------------------------------------------
// Helpers

static int ask(uint8_t svc, uint8_t client, uint16_t msg, const uint8_t *t, size_t n, struct qmi_msg *m,
               int *err)
{
    int rc = qmi_request(svc, client, msg, t, n, m, err, 5000);
    if (rc)
        QLOG("request svc=%u msg=0x%04x failed rc=%d", svc, msg, rc);
    else if (*err)
        QLOG("request svc=%u msg=0x%04x qmi error %d", svc, msg, *err);
    return rc;
}

static void hex_of(const uint8_t *b, size_t n, char *out, size_t cap)
{
    static const char h[] = "0123456789abcdef";
    size_t k = 0;
    for (size_t i = 0; i < n && k + 2 < cap; i++) {
        out[k++] = h[b[i] >> 4];
        out[k++] = h[b[i] & 15];
    }
    out[k] = 0;
}

static int unhex(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    if (!s)
        return 0;
    while (s[0] && s[1] && n < cap) {
        int v = 0;
        for (int i = 0; i < 2; i++) {
            char c = s[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return -1;
        }
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return (int)n;
}

static void ip4_str(uint32_t v, char *out, size_t cap)
{
    snprintf(out, cap, "%u.%u.%u.%u", v >> 24, (v >> 16) & 255, (v >> 8) & 255, v & 255);
}

static int prefix_of(uint32_t mask)
{
    int n = 0;
    while (n < 32 && (mask & (0x80000000u >> n)))
        n++;
    return n;
}

static int plain_word(const uint8_t *v, size_t n)
{
    int run = 0;
    if (!n || n > 40)
        return 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = v[i];
        int d = c >= '0' && c <= '9';
        run = d ? run + 1 : 0;
        if (run >= 7 || !(d || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == ' ' || c == '.' || c == '-' || c == '_'))
            return 0;
    }
    return 1;
}

// ------------------------------------------------------------------------------------------
// NAS: registration, operator, signal

static int rat_of(int radio_if)
{
    switch (radio_if) {
    case 8: return RADIO_TECH_LTE;
    case 5: return RADIO_TECH_UMTS;
    case 4: return RADIO_TECH_GSM;
    case 9: return RADIO_TECH_TD_SCDMA;
    default: return RADIO_TECH_UNKNOWN;
    }
}

static void read_net(struct net *n)
{
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    memset(n, 0, sizeof(*n));
    n->reg = n->ps_reg = 4;
    if (ask(QMI_SVC_NAS, (uint8_t)c_nas, 0x0024, NULL, 0, &m, &err) || err)
        return;
    if (!(v = qmi_tlv(&m, 0x01, &l)) || l < 5 || l < 5u + v[4])
        return;
    int roaming = 0;
    const uint8_t *r = qmi_tlv(&m, 0x10, &l);
    if (r && l >= 1 && r[0] == 0)
        roaming = 1;
    int reg = v[0] == 1 ? (roaming ? 5 : 1) : v[0] == 2 ? 2 : v[0] == 3 ? 3 : v[0] == 0 ? 0 : 4;
    n->reg = reg;
    n->ps_reg = (v[0] == 1 && v[2] == 1) ? reg : (v[0] == 1 ? 2 : reg);
    n->rat = v[4] ? rat_of(v[5]) : RADIO_TECH_UNKNOWN;
    if ((v = qmi_tlv(&m, 0x12, &l)) && l >= 5) {
        n->mcc = qmi_le16(v);
        n->mnc = qmi_le16(v + 2);
        n->mnc3 = n->mnc >= 100;
        if (l >= 5u + v[4] && plain_word(v + 5, v[4]))
            memcpy(n->name, v + 5, v[4]);
    }
    if ((v = qmi_tlv(&m, 0x1B, &l)) && l >= 5)   // MNC PCS digit include status
        n->mnc3 = v[4] ? 1 : n->mnc3;
    n->valid = 1;
}

static void read_sig(struct sig *s)
{
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    memset(s, 0, sizeof(*s));
    if (ask(QMI_SVC_NAS, (uint8_t)c_nas, 0x0020, NULL, 0, &m, &err) || err)
        return;
    if (!(v = qmi_tlv(&m, 0x01, &l)) || l < 2)
        return;
    s->dbm = (int8_t)v[0];
    s->radio = v[1];
    s->rsrq = s->rsrp = s->snr = INT_MAX;
    if ((v = qmi_tlv(&m, 0x16, &l)) && l >= 2)
        s->rsrq = (int8_t)v[0];
    if ((v = qmi_tlv(&m, 0x17, &l)) && l >= 2)
        s->snr = (int16_t)qmi_le16(v);
    if ((v = qmi_tlv(&m, 0x18, &l)) && l >= 2)
        s->rsrp = (int16_t)qmi_le16(v);
    s->valid = 1;
}

static int asu_of(int dbm)
{
    if (dbm >= 0 || dbm < -113)
        return 99;
    int a = (dbm + 113) / 2;
    return a > 31 ? 31 : a;
}

static void fill_signal(const struct sig *s, RIL_SignalStrength_v10 *r)
{
    memset(r, 0, sizeof(*r));
    r->GW_SignalStrength.signalStrength = 99;
    r->GW_SignalStrength.bitErrorRate = 99;
    r->CDMA_SignalStrength.dbm = -1;
    r->CDMA_SignalStrength.ecio = -1;
    r->EVDO_SignalStrength.dbm = -1;
    r->EVDO_SignalStrength.ecio = -1;
    r->EVDO_SignalStrength.signalNoiseRatio = -1;
    r->LTE_SignalStrength.signalStrength = 99;
    r->LTE_SignalStrength.rsrp = INT_MAX;
    r->LTE_SignalStrength.rsrq = INT_MAX;
    r->LTE_SignalStrength.rssnr = INT_MAX;
    r->LTE_SignalStrength.cqi = INT_MAX;
    r->LTE_SignalStrength.timingAdvance = INT_MAX;
    r->TD_SCDMA_SignalStrength.rscp = INT_MAX;
    if (!s->valid)
        return;
    if (s->radio == 8) {
        r->LTE_SignalStrength.signalStrength = asu_of(s->dbm);
        if (s->rsrp != INT_MAX && s->rsrp <= -44 && s->rsrp >= -140)
            r->LTE_SignalStrength.rsrp = -s->rsrp;
        if (s->rsrq != INT_MAX && s->rsrq <= -3 && s->rsrq >= -20)
            r->LTE_SignalStrength.rsrq = -s->rsrq;
        if (s->snr != INT_MAX && s->snr >= -200 && s->snr <= 300)
            r->LTE_SignalStrength.rssnr = s->snr;
    } else if (s->radio == 4 || s->radio == 5) {
        r->GW_SignalStrength.signalStrength = asu_of(s->dbm);
    }
}

// ------------------------------------------------------------------------------------------
// UIM: card status and files

static int app_state_of(int q)
{
    switch (q) {
    case 1: return RIL_APPSTATE_DETECTED;
    case 2: return RIL_APPSTATE_PIN;
    case 3: case 5: return RIL_APPSTATE_PUK;
    case 4: return RIL_APPSTATE_SUBSCRIPTION_PERSO;
    case 7: return RIL_APPSTATE_READY;
    default: return RIL_APPSTATE_UNKNOWN;
    }
}

static void read_card(struct card *c)
{
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    memset(c, 0, sizeof(*c));
    if (ask(QMI_SVC_UIM, (uint8_t)c_uim, 0x002F, NULL, 0, &m, &err) || err)
        return;
    if (!(v = qmi_tlv(&m, 0x10, &l)) || l < 9 || v[8] < 1)
        return;
    size_t i = 9;
    if (i + 6 > l)
        return;
    c->state = v[i] <= 2 ? v[i] : RIL_CARDSTATE_ERROR;
    c->upin = v[i + 1] <= 5 ? v[i + 1] : 0;
    int napps = v[i + 5];
    i += 6;
    for (int a = 0; a < napps && a < RIL_CARD_MAX_APPS; a++) {
        if (i + 7 > l)
            return;
        size_t aid_len = v[i + 6];
        if (i + 7 + aid_len + 7 > l)
            return;
        struct app *p = &c->apps[c->napps++];
        const uint8_t *q = v + i + 7 + aid_len;
        p->type = v[i] <= 5 ? v[i] : 0;
        p->state = app_state_of(v[i + 1]);
        p->perso = p->state == RIL_APPSTATE_READY ? RIL_PERSOSUBSTATE_READY : RIL_PERSOSUBSTATE_UNKNOWN;
        hex_of(v + i + 7, aid_len, p->aid, sizeof(p->aid));
        p->univ = q[0];
        p->pin1 = q[1] <= 5 ? q[1] : 0;
        p->pin2 = q[4] <= 5 ? q[4] : 0;
        i += 7 + aid_len + 7;
    }
    c->valid = 1;
}

// The path of RIL_SIM_IO ("3F007FFF") as QMI wants it: 16-bit words, low byte first. The target:
// the USIM application (primary GW provisioning, 0) for files under the ADF, else the card (6).
static int uim_file_tlvs(int fileid, const char *path, uint8_t *t, size_t cap, size_t *n)
{
    uint8_t p[16], q[16];
    int pl = unhex(path, p, sizeof(p));
    if (pl < 0 || pl % 2)
        return -1;
    int adf = 0;
    for (int i = 0; i + 1 < pl; i += 2) {
        q[i] = p[i + 1];
        q[i + 1] = p[i];
        if (p[i] == 0x7F && p[i + 1] == 0xFF)
            adf = 1;
    }
    uint8_t target[2] = { (uint8_t)(adf ? 0 : 6), 0 }; // QMI UIM target type, no AID
    uint8_t file[3 + 16];
    file[0] = (uint8_t)fileid;
    file[1] = (uint8_t)(fileid >> 8);
    file[2] = (uint8_t)pl;
    memcpy(file + 3, q, (size_t)pl);
    if (qmi_put_tlv(t, cap, n, 0x01, target, 2) || qmi_put_tlv(t, cap, n, 0x02, file, (uint16_t)(3 + pl)))
        return -1;
    return 0;
}

// RIL_SIM_IO: GET RESPONSE (192), READ BINARY (176), READ RECORD (178). Everything else (updates,
// status) is refused: nothing is written to the SIM.
static void sim_io(const RIL_SIM_IO_v6 *io, RIL_Token t)
{
    uint8_t req[64];
    size_t n = 0;
    struct qmi_msg m;
    int err = 0;
    uint16_t l;
    const uint8_t *v;
    char hex[2 * 512 + 1];
    RIL_SIM_IO_Response r = { 0x6F, 0x00, NULL };
    uint16_t msg;
    if (io->command == 192) {
        msg = 0x0024;
    } else if (io->command == 176 || io->command == 178) {
        uint8_t info[4];
        int a = io->command == 176 ? ((io->p1 << 8) | io->p2) : io->p1;
        info[0] = (uint8_t)a;
        info[1] = (uint8_t)(a >> 8);
        info[2] = (uint8_t)io->p3;
        info[3] = (uint8_t)(io->p3 >> 8);
        msg = io->command == 176 ? 0x0020 : 0x0021;
        if (uim_file_tlvs(io->fileid, io->path, req, sizeof(req), &n) || qmi_put_tlv(req, sizeof(req), &n, 0x03, info, 4)) {
            RIL_onRequestComplete(t, RIL_E_INVALID_ARGUMENTS, NULL, 0);
            return;
        }
        goto send;
    } else {
        RIL_onRequestComplete(t, RIL_E_REQUEST_NOT_SUPPORTED, NULL, 0);
        return;
    }
    if (uim_file_tlvs(io->fileid, io->path, req, sizeof(req), &n)) {
        RIL_onRequestComplete(t, RIL_E_INVALID_ARGUMENTS, NULL, 0);
        return;
    }
send:
    if (ask(QMI_SVC_UIM, (uint8_t)c_uim, msg, req, n, &m, &err)) {
        RIL_onRequestComplete(t, RIL_E_MODEM_ERR, NULL, 0);
        return;
    }
    if ((v = qmi_tlv(&m, 0x10, &l)) && l >= 2) {
        r.sw1 = v[0];
        r.sw2 = v[1];
    } else if (err) {
        r.sw1 = 0x6A;      // file not found
        r.sw2 = 0x82;
    } else {
        r.sw1 = 0x90;
        r.sw2 = 0x00;
    }
    hex[0] = 0;
    if (!err && (v = qmi_tlv(&m, 0x11, &l))) {
        if (msg == 0x0024 && l >= 9) {
            // 2G GET RESPONSE: size, file ID, type EF, structure, record length (TS 51.011 9.2.1).
            uint8_t g[15] = { 0 };
            uint16_t size = qmi_le16(v), id = qmi_le16(v + 2), rec = qmi_le16(v + 5);
            g[2] = (uint8_t)(size >> 8);
            g[3] = (uint8_t)size;
            g[4] = (uint8_t)(id >> 8);
            g[5] = (uint8_t)id;
            g[6] = v[4] >= 3 ? 0x01 : 0x04;           // DF or MF : EF
            g[11] = 0x01;
            g[12] = 0x02;
            g[13] = v[4] == 2 ? 0x01 : v[4] == 1 ? 0x03 : 0x00;
            g[14] = (uint8_t)rec;
            hex_of(g, sizeof(g), hex, sizeof(hex));
        } else if (msg != 0x0024 && l >= 2) {
            uint16_t dl = qmi_le16(v);
            if (2u + dl <= l)
                hex_of(v + 2, dl, hex, sizeof(hex));
        }
    }
    r.simResponse = hex;
    QLOG("sim_io command=%d file=%04x sw=%02x%02x len=%zu", io->command, io->fileid, r.sw1, r.sw2, strlen(hex) / 2);
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
}

static void get_imsi(RIL_Token t)
{
    uint8_t req[64], info[4] = { 0, 0, 0, 0 };
    size_t n = 0;
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    char imsi[20];
    if (uim_file_tlvs(0x6F07, "3F007FFF", req, sizeof(req), &n) || qmi_put_tlv(req, sizeof(req), &n, 0x03, info, 4) ||
        ask(QMI_SVC_UIM, (uint8_t)c_uim, 0x0020, req, n, &m, &err) || err ||
        !(v = qmi_tlv(&m, 0x11, &l)) || l < 3 || qmi_le16(v) < 2) {
        RIL_onRequestComplete(t, RIL_E_MODEM_ERR, NULL, 0);
        return;
    }
    const uint8_t *e = v + 2;
    size_t len = qmi_le16(v), k = 0;
    if (len + 2u > l || e[0] + 1u > len || e[0] > 8) {
        RIL_onRequestComplete(t, RIL_E_MODEM_ERR, NULL, 0);
        return;
    }
    for (size_t i = 1; i <= e[0] && k + 2 < sizeof(imsi); i++) {
        uint8_t lo = e[i] & 15, hi = e[i] >> 4;
        if (i > 1 && lo <= 9)
            imsi[k++] = (char)('0' + lo);
        if (hi <= 9)
            imsi[k++] = (char)('0' + hi);
    }
    imsi[k] = 0;
    QLOG("get_imsi ok (%zu digits)", k);
    RIL_onRequestComplete(t, RIL_E_SUCCESS, imsi, sizeof(char *));
}

// ------------------------------------------------------------------------------------------
// WDS: data calls

// The data port's link format, as WDA get data format reports it: raw IP (link protocol 2) or 802.3
// (1), with or without the QoS header. rmnet0 must match it: the kernel's rmnet0 starts in 802.3
// and drops every packet until it is told raw IP.
struct fmt {
    int known, llp, qos;
};

static pthread_mutex_t g_data_mu = PTHREAD_MUTEX_INITIALIZER; // one data request at a time
static int iface_setup(int up, const struct call *c, const struct fmt *f);

static int pkt_connected(void)
{
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    if (ask(QMI_SVC_WDS, (uint8_t)c_wds, 0x0022, NULL, 0, &m, &err) || err || !(v = qmi_tlv(&m, 0x01, &l)) || l < 1)
        return -1;
    return v[0] == 2;
}

// -l auto: what WDA reports; without an answer, BB10's format on DATA5 as the phone reported it (raw
// IP with the QoS header). -l ip: raw IP with the QoS header. -l keep: rmnet0 is left as it is.
static struct fmt data_format(void)
{
    struct fmt f = { 0, 2, 1 };
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    if (o_llp != LLP_AUTO || c_wda <= 0 || ask(QMI_SVC_WDA, (uint8_t)c_wda, 0x0021, NULL, 0, &m, &err) || err)
        return f;
    f.known = 1;
    f.qos = (v = qmi_tlv(&m, 0x10, &l)) && l >= 1 && v[0];
    f.llp = (v = qmi_tlv(&m, 0x11, &l)) && l >= 4 ? (int)qmi_le32(v) : 2; // missing: as BB10 set it
    return f;
}

static int read_runtime(struct call *c)
{
    static const uint8_t mask[] = { 0x10, 0x04, 0x00, 0x9F, 0xA3, 0x00, 0x00 };
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    if (ask(QMI_SVC_WDS, (uint8_t)c_wds, 0x002D, mask, sizeof(mask), &m, &err) || err)
        return -1;
    c->ipv4 = (v = qmi_tlv(&m, 0x1E, &l)) && l >= 4 ? qmi_le32(v) : 0;
    c->prefix4 = (v = qmi_tlv(&m, 0x21, &l)) && l >= 4 ? prefix_of(qmi_le32(v)) : 32;
    c->gw4 = (v = qmi_tlv(&m, 0x20, &l)) && l >= 4 ? qmi_le32(v) : 0;
    c->dns4[0] = (v = qmi_tlv(&m, 0x15, &l)) && l >= 4 ? qmi_le32(v) : 0;
    c->dns4[1] = (v = qmi_tlv(&m, 0x16, &l)) && l >= 4 ? qmi_le32(v) : 0;
    c->mtu = (v = qmi_tlv(&m, 0x29, &l)) && l >= 4 ? (int)qmi_le32(v) : 0;
    c->family = (v = qmi_tlv(&m, 0x2B, &l)) && l >= 1 ? v[0] : 4;
    return c->ipv4 ? 0 : -1;
}

// The 3GPP profile whose APN is apn, or -1. Reads only.
static int find_profile(const char *apn)
{
    static const uint8_t list_req[] = { 0x10, 0x01, 0x00, 0x00 };
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    uint8_t idx[24];
    int n = 0;
    if (ask(QMI_SVC_WDS, (uint8_t)c_wds, 0x002A, list_req, sizeof(list_req), &m, &err) || err ||
        !(v = qmi_tlv(&m, 0x01, &l)) || l < 1)
        return -1;
    size_t off = 1;
    for (int i = 0; i < v[0] && off + 3 <= l && n < (int)sizeof(idx); i++) {
        if (v[off] == 0)
            idx[n++] = v[off + 1];
        off += 3u + v[off + 2];
    }
    for (int i = 0; i < n; i++) {
        uint8_t r[5] = { 0x01, 0x02, 0x00, 0x00, idx[i] };
        if (ask(QMI_SVC_WDS, (uint8_t)c_wds, 0x002B, r, sizeof(r), &m, &err) || err)
            continue;
        const uint8_t *a = qmi_tlv(&m, 0x14, &l);
        if (a && l == strlen(apn) && strncasecmp((const char *)a, apn, l) == 0)
            return idx[i];
    }
    return -1;
}

static void fill_call(const struct call *c, RIL_Data_Call_Response_v11 *r, char *addr, char *dns, char *gw, size_t cap)
{
    char a[20], b[20];
    memset(r, 0, sizeof(*r));
    r->status = PDP_FAIL_NONE;
    r->suggestedRetryTime = -1;
    r->cid = 1;
    r->active = c->active ? 2 : 0;
    r->type = (char *)"IP";
    r->ifname = (char *)o_iface;
    ip4_str(c->ipv4, a, sizeof(a));
    snprintf(addr, cap, "%s/%d", a, c->prefix4);
    dns[0] = 0;
    if (c->dns4[0]) {
        ip4_str(c->dns4[0], a, sizeof(a));
        snprintf(dns, cap, "%s", a);
    }
    if (c->dns4[1]) {
        ip4_str(c->dns4[1], b, sizeof(b));
        size_t k = strlen(dns);
        snprintf(dns + k, cap - k, "%s%s", k ? " " : "", b);
    }
    gw[0] = 0;
    if (c->gw4)
        ip4_str(c->gw4, gw, cap);
    r->addresses = addr;
    r->dnses = dns;
    r->gateways = gw;
    r->pcscf = (char *)"";
    r->mtu = c->mtu;
}

static void reply_call_list(RIL_Token t, int unsol)
{
    RIL_Data_Call_Response_v11 r;
    char addr[48], dns[48], gw[24];
    struct call c;
    pthread_mutex_lock(&g_mu);
    c = g_call;
    pthread_mutex_unlock(&g_mu);
    if (c.active)
        fill_call(&c, &r, addr, dns, gw, sizeof(addr));
    if (unsol)
        RIL_onUnsolicitedResponse(RIL_UNSOL_DATA_CALL_LIST_CHANGED, c.active ? &r : NULL, c.active ? sizeof(r) : 0);
    else
        RIL_onRequestComplete(t, RIL_E_SUCCESS, c.active ? &r : NULL, c.active ? sizeof(r) : 0);
}

// A failed setup, answered as a data call response so that telephony applies the retry time.
// retry_ms INT_MAX: do not retry.
static void fail_response(RIL_Token t, RIL_DataCallFailCause cause, int retry_ms)
{
    RIL_Data_Call_Response_v11 r;
    memset(&r, 0, sizeof(r));
    r.status = cause;
    r.suggestedRetryTime = retry_ms;
    r.type = r.ifname = r.addresses = r.dnses = r.gateways = r.pcscf = (char *)"";
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
}

static void setup_failed(RIL_Token t, RIL_DataCallFailCause cause, int retry_ms, const char *why)
{
    QLOG("setup_data_call: %s (cause %d)", why, cause);
    fail_response(t, cause, retry_ms);
}

#ifdef Q20_RIL_HOST
// Host test only: the properties come from the file named by Q20_RIL_PROPS ("name=value" lines, the
// last one wins), read again at each call so that a test can change them while the library runs.
static void prop_get(const char *name, char *out, size_t cap)
{
    const char *path = getenv("Q20_RIL_PROPS");
    FILE *f = path ? fopen(path, "r") : NULL;
    char line[256];
    size_t n = strlen(name);
    out[0] = 0;
    while (f && fgets(line, sizeof(line), f)) {
        if (strncmp(line, name, n) == 0 && line[n] == '=') {
            snprintf(out, cap, "%s", line + n + 1);
            out[strcspn(out, "\r\n")] = 0;
        }
    }
    if (f)
        fclose(f);
}
#else
static void prop_get(const char *name, char *out, size_t cap)
{
    char v[PROP_VALUE_MAX];
    if (__system_property_get(name, v) <= 0)
        v[0] = 0;
    snprintf(out, cap, "%s", v);
}
#endif

// The switches of the SMS and call subsets (ro.vendor.q20.ril.sms, ro.vendor.q20.ril.voice): "on", or
// off (unset, or anything else). Read once, at RIL_Init.
static int prop_on(const char *name)
{
    char v[96];
    prop_get(name, v, sizeof(v));
    return strcmp(v, "on") == 0;
}

// The data hold. Telephony asks for a data call by itself as soon as the SIM is loaded; bringing rmnet0
// up then makes the kernel take over the A2 BAM, the riskiest step of the data path. While data is held,
// SETUP_DATA_CALL is answered with a temporary failure and touches neither the modem nor rmnet0.
//   vendor.q20.ril.data = on | hold          set at run time (root shell: setprop), wins when set
//   ro.vendor.q20.ril.data_default = on | hold   from ril.prop; unset: on
// Read at every request: after "setprop vendor.q20.ril.data on", the next request goes ahead
// ("svc data disable; svc data enable" makes telephony ask at once).
static int data_held(void)
{
    char v[96];
    prop_get("vendor.q20.ril.data", v, sizeof(v));
    if (strcmp(v, "on") == 0)
        return 0;
    if (strcmp(v, "hold") == 0)
        return 1;
    prop_get("ro.vendor.q20.ril.data_default", v, sizeof(v));
    return strcmp(v, "hold") == 0;
}

// SERVICE_OPTION_OUT_OF_ORDER is a temporary cause (not one of telephony's permanent failures, which
// would stop retrying until data is turned off and on); the suggested retry is 60 s: telephony asks
// again once a minute, no faster. Called with g_data_mu held; logs once a minute at most.
static void answer_held(RIL_Token t)
{
    static struct timespec last;
    static int logged;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!logged || now.tv_sec - last.tv_sec >= 60) {
        QLOG("setup_data_call: data held (vendor.q20.ril.data / ro.vendor.q20.ril.data_default); "
             "answered with a temporary failure, retry in 60 s; nothing sent to the modem");
        last = now;
        logged = 1;
    }
    fail_response(t, PDP_FAIL_SERVICE_OPTION_OUT_OF_ORDER, 60000);
}

static void stop_own_call(const struct call *c)
{
    struct qmi_msg m;
    int err;
    uint8_t h[4] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8), (uint8_t)(c->handle >> 16), (uint8_t)(c->handle >> 24) };
    uint8_t req[8];
    size_t k = 0;
    if (!c->started || !c->handle || qmi_put_tlv(req, sizeof(req), &k, 0x01, h, 4))
        return;
    ask(QMI_SVC_WDS, (uint8_t)c_wds, 0x0021, req, k, &m, &err);
}

// Called with g_data_mu held.
static void setup_data_call_locked(char **args, size_t n, RIL_Token t)
{
    RIL_Data_Call_Response_v11 r;
    char addr[48], dns[48], gw[24];
    const char *apn = n >= 3 && args[2] ? args[2] : "";
    struct call c;
    memset(&c, 0, sizeof(c));
    if (strlen(apn) >= sizeof(c.apn)) {
        setup_failed(t, PDP_FAIL_MISSING_UKNOWN_APN, INT_MAX, "APN too long");
        return;
    }
    pthread_mutex_lock(&g_mu);
    struct call cur = g_call;
    pthread_mutex_unlock(&g_mu);
    if (cur.active) {
        // One call only, on rmnet0. The same APN again: the same call. Another APN: refused with a
        // cause telephony does not retry quickly.
        if (strcasecmp(cur.apn, apn) == 0) {
            fill_call(&cur, &r, addr, dns, gw, sizeof(addr));
            RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
            return;
        }
        setup_failed(t, PDP_FAIL_ONLY_SINGLE_BEARER_ALLOWED, INT_MAX, "second APN refused");
        return;
    }
    // The hold before anything that reaches the modem or rmnet0.
    if (data_held()) {
        answer_held(t);
        return;
    }
    // The link format first: if rmnet0 cannot carry the port's format, nothing is started.
    struct fmt f = data_format();
    if (o_llp == LLP_AUTO && f.known && f.llp != 2) {
        setup_failed(t, PDP_FAIL_ERROR_UNSPECIFIED, INT_MAX, "the port is not raw IP; rmnet0 cannot carry it");
        return;
    }
    int connected = pkt_connected();
    if (connected == 1) {
        QLOG("setup_data_call: binding to the call already up on the port");
    } else if (connected == 0) {
        int profile = find_profile(apn);
        uint8_t req[128];
        size_t k = 0;
        struct qmi_msg m;
        int err;
        uint16_t l;
        const uint8_t *v;
        uint8_t fam = 4, p = (uint8_t)profile;
        int bad = profile > 0 ? qmi_put_tlv(req, sizeof(req), &k, 0x31, &p, 1)
                              : qmi_put_tlv(req, sizeof(req), &k, 0x14, apn, (uint16_t)strlen(apn));
        if (bad || qmi_put_tlv(req, sizeof(req), &k, 0x19, &fam, 1)) {
            setup_failed(t, PDP_FAIL_MISSING_UKNOWN_APN, INT_MAX, "request does not fit");
            return;
        }
        if (ask(QMI_SVC_WDS, (uint8_t)c_wds, 0x0020, req, k, &m, &err) || (err && err != 0x1A)) {
            if ((v = qmi_tlv(&m, 0x10, &l)) && l >= 2)
                QLOG("setup_data_call: call end reason %u", qmi_le16(v));
            setup_failed(t, PDP_FAIL_ERROR_UNSPECIFIED, 30000, "start failed");
            return;
        }
        if (!err && (v = qmi_tlv(&m, 0x01, &l)) && l >= 4) {
            c.handle = qmi_le32(v);
            c.started = 1;
        }
        QLOG("setup_data_call: %s", c.started ? "started a call" : "call already up (no effect)");
    } else {
        RIL_onRequestComplete(t, RIL_E_MODEM_ERR, NULL, 0);
        return;
    }
    if (read_runtime(&c) || iface_setup(1, &c, &f)) {
        stop_own_call(&c);
        iface_setup(0, &c, &f);
        setup_failed(t, PDP_FAIL_ERROR_UNSPECIFIED, 30000, "settings or interface failed");
        return;
    }
    c.active = 1;
    snprintf(c.apn, sizeof(c.apn), "%s", apn);
    pthread_mutex_lock(&g_mu);
    g_call = c;
    pthread_mutex_unlock(&g_mu);
    QLOG("setup_data_call: up on %s, ipv4 set /%d, mtu %d, family %d", o_iface, c.prefix4, c.mtu, c.family);
    fill_call(&c, &r, addr, dns, gw, sizeof(addr));
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
}

static void setup_data_call(char **args, size_t n, RIL_Token t)
{
    pthread_mutex_lock(&g_data_mu);
    setup_data_call_locked(args, n, t);
    pthread_mutex_unlock(&g_data_mu);
}

// Ends what this library holds of the data call: stops the call only if it started it (a call BB10
// left stays up in the modem), takes rmnet0 down. Called with g_data_mu held. 1 if there was a call.
static int drop_call_locked(void)
{
    pthread_mutex_lock(&g_mu);
    struct call c = g_call;
    memset(&g_call, 0, sizeof(g_call));
    pthread_mutex_unlock(&g_mu);
    if (!c.active)
        return 0;
    stop_own_call(&c);
    iface_setup(0, &c, NULL);
    QLOG("data call: %s", c.started ? "stopped our call" : "released (the modem's call stays up)");
    return 1;
}

static void deactivate_data_call(RIL_Token t)
{
    pthread_mutex_lock(&g_data_mu);
    drop_call_locked();
    pthread_mutex_unlock(&g_data_mu);
    RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
}

#ifdef Q20_RIL_HOST
static int iface_setup(int up, const struct call *c, const struct fmt *f)
{
    if (!up)
        QLOG("iface %s down", o_iface);
    else
        QLOG("iface %s up llp=%s qos=%s ipv4 set /%d mtu %d", o_iface, o_llp == LLP_KEEP ? "keep" : "ip",
             o_llp == LLP_KEEP ? "keep" : f->qos ? "on" : "off", c->prefix4, c->mtu);
    return 0;
}
#else
// rmnet0: down first (the link protocol is changed only while the interface is down), then raw IP and
// the QoS header as the port has them (msm_rmnet ioctls), the IPv4 address and netmask, the MTU, up.
// The default gateway and DNS: ConnectivityService, from the data call response.
static int iface_setup(int up, const struct call *c, const struct fmt *f)
{
    struct ifreq r;
    int rc = 0, s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) {
        QLOG("iface: socket errno %d", errno);
        return -1;
    }
    memset(&r, 0, sizeof(r));
    snprintf(r.ifr_name, sizeof(r.ifr_name), "%s", o_iface);
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && (r.ifr_flags & IFF_UP)) {
        r.ifr_flags &= ~IFF_UP;
        if (ioctl(s, SIOCSIFFLAGS, &r) < 0)
            QLOG("iface: down errno %d", errno);
    }
    if (!up) {
        close(s);
        QLOG("iface %s down", o_iface);
        return 0;
    }
    if (o_llp != LLP_KEEP) {
        if (ioctl(s, 0x89F2, &r) < 0) {                      // RMNET_IOCTL_SET_LLP_IP
            QLOG("iface: raw IP errno %d", errno);
            rc = -1;
        }
        if (ioctl(s, f->qos ? 0x89F4 : 0x89F5, &r) < 0) {    // RMNET_IOCTL_SET_QOS_ENABLE / _DISABLE
            QLOG("iface: QoS header errno %d", errno);
            rc = -1;
        }
    }
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    memset(&r.ifr_addr, 0, sizeof(r.ifr_addr));
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(c->ipv4);
    if (ioctl(s, SIOCSIFADDR, &r) < 0) {
        QLOG("iface: address errno %d", errno);
        rc = -1;
    }
    memset(&r.ifr_addr, 0, sizeof(r.ifr_addr));
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(c->prefix4 > 0 && c->prefix4 <= 32 ? 0xFFFFFFFFu << (32 - c->prefix4) : 0xFFFFFFFFu);
    if (ioctl(s, SIOCSIFNETMASK, &r) < 0) {
        QLOG("iface: netmask errno %d", errno);
        rc = -1;
    }
    if (c->mtu >= 576 && c->mtu <= 2000) {
        r.ifr_mtu = c->mtu;
        if (ioctl(s, SIOCSIFMTU, &r) < 0)
            QLOG("iface: mtu errno %d", errno);
    }
    if (rc == 0 && ioctl(s, SIOCGIFFLAGS, &r) == 0) {
        r.ifr_flags |= IFF_UP;
        if (ioctl(s, SIOCSIFFLAGS, &r) < 0) {
            QLOG("iface: up errno %d", errno);
            rc = -1;
        }
    }
    close(s);
    QLOG("iface %s %s, llp %s, qos %s, ipv4 set /%d", o_iface, rc ? "not up" : "up", o_llp == LLP_KEEP ? "keep" : "ip",
         o_llp == LLP_KEEP ? "keep" : f->qos ? "on" : "off", c->prefix4);
    return rc;
}
#endif

// ------------------------------------------------------------------------------------------
// SMS (WMS) and calls (VOICE; call control only, the voice audio path is not set up here)
//
// Off unless ro.vendor.q20.ril.sms / ro.vendor.q20.ril.voice is "on" (read once, at RIL_Init): then
// no WMS or VOICE client is asked for, no indication of either service is taken, and every request of
// the subset answers REQUEST_NOT_SUPPORTED. The kernel refuses both services unless booted with
// q20_modem_allow=wms, voice or wms,voice (patch 0124), and then allows exactly the messages below.
// Indications are taken only when addressed to this library's own client or to every client (0xFF):
// BB10's clients stay registered in the modem after the handoff and get copies of their own.
// Requests are never sent from the QMI reader thread (on_indication): an answer could not arrive.

#ifdef Q20_RIL_HOST
#define SMS_ACK_WAIT_S 3           // host tests: a message Android does not acknowledge is given up soon
#else
#define SMS_ACK_WAIT_S 120
#endif

static int ours(const struct qmi_msg *m, int client)
{
    return client > 0 && (m->client == (uint8_t)client || m->client == 0xFF);
}

// Condition variables on CLOCK_MONOTONIC where there is one (as in qmi.c).
static void cv_init_mono(pthread_cond_t *cv)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
#if defined(__linux__)
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(cv, &a);
    pthread_condattr_destroy(&a);
}

static void deadline_in(struct timespec *ts, int s)
{
#if defined(__linux__)
    clock_gettime(CLOCK_MONOTONIC, ts);
#else
    clock_gettime(CLOCK_REALTIME, ts);
#endif
    ts->tv_sec += s;
}

// --- SMS: send ----------------------------------------------------------------------------
//
// SEND_SMS and SEND_SMS_EXPECT_MORE: WMS raw send (0x20), TLV 0x01 only: format 6 (GSM/WCDMA
// point-to-point), the SMSC address as telephony gives it (TS 24.011 form: a length octet first;
// none: one zero octet, the default SMSC) and the TPDU. EXPECT_MORE is sent the same way (no link
// control). A failure the modem marks temporary (TLV 0x13 = 0) answers SMS_SEND_FAIL_RETRY, so
// telephony retries; any other failure GENERIC_FAILURE with the RP cause when the modem gives one.

static void sms_send(char **args, RIL_Token t)
{
    uint8_t v[3 + 12 + 200], req[3 + sizeof(v)];
    size_t k = 0, n = 3;
    struct qmi_msg m;
    int err = 0;
    uint16_t l;
    const uint8_t *r;
    if (args[0] && args[0][0]) {
        int sl = unhex(args[0], v + n, 12);
        if (sl < 1 || strlen(args[0]) != 2u * (size_t)sl || v[n] + 1 != sl) {
            RIL_onRequestComplete(t, RIL_E_INVALID_SMSC_ADDRESS, NULL, 0);
            return;
        }
        n += (size_t)sl;
    } else {
        v[n++] = 0;                                    // the default SMSC
    }
    int pl = args[1] ? unhex(args[1], v + n, 180) : 0;
    if (pl < 2 || strlen(args[1]) != 2u * (size_t)pl) {
        RIL_onRequestComplete(t, RIL_E_INVALID_SMS_FORMAT, NULL, 0);
        return;
    }
    n += (size_t)pl;
    v[0] = 6;
    v[1] = (uint8_t)(n - 3);
    v[2] = (uint8_t)((n - 3) >> 8);
    if (qmi_put_tlv(req, sizeof(req), &k, 0x01, v, (uint16_t)n)) {
        RIL_onRequestComplete(t, RIL_E_INVALID_SMS_FORMAT, NULL, 0);
        return;
    }
    // A send waits for the network: longer than the other requests.
    int rc = qmi_request(QMI_SVC_WMS, (uint8_t)c_wms, 0x0020, req, k, &m, &err, 60000);
    if (rc) {
        QLOG("send_sms: no answer from the modem (rc %d)", rc);
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    RIL_SMS_Response resp = { 0, NULL, -1 };
    if (err) {
        int temporary = (r = qmi_tlv(&m, 0x13, &l)) && l >= 1 && r[0] == 0;
        if ((r = qmi_tlv(&m, 0x12, &l)) && l >= 2)
            resp.errorCode = qmi_le16(r);              // RP cause
        QLOG("send_sms: refused (qmi error %d, cause %d, %s)", err, resp.errorCode, temporary ? "temporary" : "permanent");
        RIL_onRequestComplete(t, temporary ? RIL_E_SMS_SEND_FAIL_RETRY : RIL_E_GENERIC_FAILURE, &resp, sizeof(resp));
        return;
    }
    if ((r = qmi_tlv(&m, 0x01, &l)) && l >= 2)
        resp.messageRef = qmi_le16(r) & 0xFF;          // TP-MR is one octet
    QLOG("send_sms: sent (%d bytes)", pl);
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &resp, sizeof(resp));
}

// --- SMS: receive and acknowledge ------------------------------------------------------------
//
// SET_EVENT_REPORT (0x01, TLV 0x10 = 1, at start) asks the modem to report MT messages to this
// client. How the modem delivers MT messages is BB10's setting and is never changed here (no WMS
// delivery setting 0x0032, no storage setting). On the phone BB10 leaves it at "transfer only, no
// storage", and it stays so through the handoff. So a message comes as:
//   transferred (event report TLV 0x11): the PDU itself. If the modem asks for an ack, WMS send
//     ack (0x37) goes to the network when Android acknowledges: success, or a temporary failure
//     (RP cause 41, TP 0xFF) so that the network delivers the message again later.
//   stored (TLV 0x10, storage and index; only if the setting is not BB10's): the modem stored it and
//     answered the network itself. It is read with raw read (0x22) and given to Android; it stays
//     stored, as BB10 leaves such a message (it never deletes one or changes its tag).
// One message is with Android at a time (ril.h: no new one before the acknowledgement); the others
// wait in a queue of MT_QUEUE. A message Android does not acknowledge within SMS_ACK_WAIT_S is given
// up without an ack, and the network delivers it again. A transferred message that does not fit the
// queue gets no ack either. Never sent: SET_MEMORY_STATUS (BB10 never clears "memory full").
// A status report (TP-MTI 2) goes to Android as NEW_SMS_STATUS_REPORT, everything else as NEW_SMS.
//
// The layout of the data the modem gives (transferred or read) is checked, not assumed. Android takes
// the SMSC address (its length octet first, counting octets) and then the TPDU. On the phone, Android
// read a transferred message (23 bytes) that way and found the TP-DCS two octets after where it was:
// 0x21, the month octet of TP-SCTS in December, which it took for a compressed coding. It had no text,
// acknowledged the message as failed, and the network sent it again, ten times. So the data goes to
// Android only after a layout search (sms_layout): a whole TPDU (tpdu_valid: an SMS-DELIVER that ends
// exactly at the end of the data, or an SMS-STATUS-REPORT, both with valid time stamps) is looked for
// first where the SMSC length octet puts it, then at every other offset from 0 to 13, and the first
// found wins. Found where the length octet puts it: the data goes unchanged. Found elsewhere: "00" (no
// SMSC address) and the TPDU from there. Found nowhere: the data goes unchanged and the log says the
// layout was not recognised (and if the length octet leaves no room for a TPDU, it is not taken, as
// before). One log line per message given to Android says where the TPDU was found and the header
// fields that identify nobody (TP-MTI, first octet, address length and type, TP-PID, TP-DCS, TP-UDL):
// never an address digit, a time stamp, user data or the PDU.

struct mt_sms {
    int stored;
    int need_ack;                 // transferred: the modem waits for an ack
    uint32_t tid;                 // transferred: transaction ID
    uint8_t storage;              // stored: storage type (0 SIM, 1 NV), for the raw read
    uint32_t index;               // stored: index in that storage
    uint16_t len;
    uint8_t pdu[256];             // the data as the modem gave it (the layout search reads it)
};

#define MT_QUEUE 8
static struct mt_sms s_mtq[MT_QUEUE];
static int s_mt_head, s_mt_n;
static int s_mt_busy;             // the head is being read or is with Android
static int s_mt_sent;             // the head was given to Android, not acknowledged yet
static int s_mt_stop;
static int s_mt_started;          // the worker runs (s_mt_cv initialised)
static struct timespec s_mt_until;
static pthread_mutex_t s_mt_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_mt_cv;
static unsigned long s_mt_dropped;

static void mt_pop_locked(void)
{
    s_mt_head = (s_mt_head + 1) % MT_QUEUE;
    s_mt_n--;
    s_mt_busy = s_mt_sent = 0;
    pthread_cond_broadcast(&s_mt_cv);
}

// What the log may show of a TPDU: no address digit, no time stamp, no user data.
struct tpdu_head {
    uint8_t mti, first;
    uint8_t addr_len, addr_type;  // TP-OA (SMS-DELIVER) or TP-RA (SMS-STATUS-REPORT): semi-octets, type
    int pid, dcs, udl;            // SMS-DELIVER only (-1 in a status report)
};

// One octet of swapped BCD (TS 23.040 9.1.2.3: the first digit in the low nibble) as a number, or -1.
static int bcd_swapped(uint8_t x)
{
    return (x & 15) > 9 || (x >> 4) > 9 ? -1 : (x & 15) * 10 + (x >> 4);
}

// TP-SCTS or TP-DT (TS 23.040 9.2.3.11): seven octets of swapped BCD: year, month 1-12, day 1-31, hour 0-23,
// minute and second 0-59, then the time zone, whose sign is bit 3 of the low nibble.
static int tp_time_valid(const uint8_t *t)
{
    static const int lo[6] = { 0, 1, 1, 0, 0, 0 }, hi[6] = { 99, 12, 31, 23, 59, 59 };
    for (int i = 0; i < 6; i++) {
        int v = bcd_swapped(t[i]);
        if (v < lo[i] || v > hi[i])
            return 0;
    }
    return bcd_swapped(t[6] & 0xF7) >= 0;
}

// TP-OA or TP-RA (TS 23.040 9.1.2.5) at d[p]: length in semi-octets (at most 20), type octet with bit 7 set,
// (length + 1) / 2 octets. Its size in octets, or 0 if there is none that fits.
static size_t tp_addr_size(const uint8_t *d, size_t n, size_t p)
{
    if (p + 2 > n || d[p] > 20 || !(d[p + 1] & 0x80))
        return 0;
    size_t a = 2u + (d[p] + 1u) / 2;
    return p + a <= n ? a : 0;
}

// The octets of TP-UD for a TP-UDL under a TP-DCS (TS 23.038 section 4), or -1 if the TP-UDL is over the
// limit (160 septets, 140 octets). The GSM 7-bit alphabet counts septets; everything else counts octets:
// 8-bit, UCS2, compressed, the reserved alphabet and the reserved groups (0x84 among them: KSC5601, used
// by carriers in Korea).
static int tp_ud_size(uint8_t dcs, uint8_t udl)
{
    int g = dcs >> 4, septets;
    if (g <= 7)                       // 00xx general, 01xx marked for deletion
        septets = !(dcs & 0x20) && (dcs & 0x0C) == 0;   // not compressed, alphabet GSM 7-bit
    else if (g == 0xC || g == 0xD)    // message waiting, GSM 7-bit
        septets = 1;
    else if (g == 0xF)                // data coding and message class: bit 2 picks 8-bit
        septets = !(dcs & 0x04);
    else                              // 1000-1011 reserved, 1110 message waiting in UCS2
        septets = 0;
    if (septets)
        return udl > 160 ? -1 : (udl * 7 + 7) / 8;
    return udl > 140 ? -1 : udl;
}

// A whole TPDU at d[p] (TS 23.040 9.2.2). SMS-DELIVER: first octet, TP-OA, TP-PID, TP-DCS, TP-SCTS, TP-UDL,
// TP-UD, ending exactly at d[n]. SMS-STATUS-REPORT: first octet, TP-MR, TP-RA, TP-SCTS, TP-DT, TP-ST, then
// possibly TP-PI and what it announces, not checked. 1 (and *h), or 0.
static int tpdu_valid(const uint8_t *d, size_t n, size_t p, struct tpdu_head *h)
{
    if (p >= n)
        return 0;
    uint8_t mti = d[p] & 3;
    size_t ap = p + (mti == 2 ? 2 : 1), a, q;
    if ((mti != 0 && mti != 2) || !(a = tp_addr_size(d, n, ap)))
        return 0;
    q = ap + a;
    h->mti = mti;
    h->first = d[p];
    h->addr_len = d[ap];
    h->addr_type = d[ap + 1];
    h->pid = h->dcs = h->udl = -1;
    if (mti == 2)
        return q + 15 <= n && tp_time_valid(d + q) && tp_time_valid(d + q + 7);
    if (q + 10 > n || !tp_time_valid(d + q + 2))
        return 0;
    int ud = tp_ud_size(d[q + 1], d[q + 9]);
    if (ud < 0 || q + 10 + (size_t)ud != n)
        return 0;
    h->pid = d[q];
    h->dcs = d[q + 1];
    h->udl = d[q + 9];
    return 1;
}

// The layout search (see above) over data of n >= 1 octets: where the TPDU starts, or -1 (not recognised).
static int sms_layout(const uint8_t *d, size_t n, struct tpdu_head *h)
{
    size_t sca = 1u + d[0];
    if (d[0] <= 12 && tpdu_valid(d, n, sca, h))
        return (int)sca;
    for (size_t k = 0; k <= 13; k++)
        if (k != sca && tpdu_valid(d, n, k, h))
            return (int)k;
    return -1;
}

// Data that can go to Android: a TPDU the layout search finds, or room for one after the SMSC address.
static int sms_usable(const uint8_t *d, size_t n)
{
    struct tpdu_head h;
    return n >= 2 && (1u + d[0] < n || sms_layout(d, n, &h) >= 0);
}

// The reader thread: an event report for this client.
static void sms_indication(const struct qmi_msg *m)
{
    uint16_t l;
    const uint8_t *v;
    struct mt_sms s;
    if (m->msg != 0x0001 || !ours(m, c_wms))
        return;
    memset(&s, 0, sizeof(s));
    if ((v = qmi_tlv(m, 0x11, &l)) && l >= 8) {
        // ack indicator (0: send an ack), transaction ID, format, length, data
        uint16_t n = qmi_le16(v + 6);
        if (8u + n > l || n > sizeof(s.pdu) || v[5] != 6 || !sms_usable(v + 8, n)) {
            QLOG("sms: a transferred message not taken (format %u, %u bytes); no ack sent", v[5], n);
            return;
        }
        s.need_ack = v[0] == 0;
        s.tid = qmi_le32(v + 1);
        s.len = n;
        memcpy(s.pdu, v + 8, n);
    } else if ((v = qmi_tlv(m, 0x10, &l)) && l >= 5) {
        s.stored = 1;
        s.storage = v[0];
        s.index = qmi_le32(v + 1);
    } else {
        return;
    }
    pthread_mutex_lock(&s_mt_mu);
    int queued = s_mt_n < MT_QUEUE;
    if (queued) {
        s_mtq[(s_mt_head + s_mt_n) % MT_QUEUE] = s;
        s_mt_n++;
        if (s_mt_started)                              // else the worker finds it when it starts
            pthread_cond_broadcast(&s_mt_cv);
    } else {
        s_mt_dropped++;
    }
    int waiting = s_mt_n;
    pthread_mutex_unlock(&s_mt_mu);
    if (queued && s.stored)
        QLOG("sms: new message stored by the modem, %d waiting", waiting);
    else if (queued)
        QLOG("sms: new message transferred (%u bytes), %d waiting", s.len, waiting);
    else
        QLOG("sms: queue full; a %s message not taken (%s)", s.stored ? "stored" : "transferred",
             s.stored ? "it stays stored" : "no ack sent");
}

// Raw read of a stored message (the worker thread). 0, or -1 (it stays stored).
static int sms_read(struct mt_sms *s)
{
    uint8_t id[5] = { s->storage, (uint8_t)s->index, (uint8_t)(s->index >> 8), (uint8_t)(s->index >> 16),
                      (uint8_t)(s->index >> 24) };
    uint8_t mode = 1, req[16];                         // message mode GSM/WCDMA
    size_t k = 0;
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    if (qmi_put_tlv(req, sizeof(req), &k, 0x01, id, 5) || qmi_put_tlv(req, sizeof(req), &k, 0x10, &mode, 1) ||
        ask(QMI_SVC_WMS, (uint8_t)c_wms, 0x0022, req, k, &m, &err) || err || !(v = qmi_tlv(&m, 0x01, &l)) || l < 4)
        return -1;
    uint16_t n = qmi_le16(v + 2);                      // tag, format, length, data
    if (4u + n > l || n > sizeof(s->pdu) || v[1] != 6 || !sms_usable(v + 4, n))
        return -1;
    s->len = n;
    memcpy(s->pdu, v + 4, n);
    return 0;
}

static void sms_deliver(const struct mt_sms *s)
{
    static uint8_t out[sizeof(s->pdu) + 1];            // the worker thread only
    static char hex[2 * sizeof(out) + 1];
    struct tpdu_head h;
    const uint8_t *d = s->pdu;
    size_t n = s->len, sca = 1u + s->pdu[0];           // the SMSC address, then the TPDU
    int at = sms_layout(s->pdu, s->len, &h);
    char where[48];
    if (at < 0) {
        snprintf(where, sizeof(where), "not recognised (SMSC length octet %u)", s->pdu[0]);
    } else if ((size_t)at == sca) {
        snprintf(where, sizeof(where), "standard");
    } else {                                           // no SMSC address ("00"), then the TPDU found
        snprintf(where, sizeof(where), "at offset %d (SMSC length octet %u)", at, s->pdu[0]);
        out[0] = 0;
        memcpy(out + 1, s->pdu + at, s->len - (size_t)at);
        d = out;
        n = 1u + s->len - (size_t)at;
        sca = 1;
    }
    int report = sca < n && (d[sca] & 3) == 2;
    const char *kind = report ? "status report" : "message";
    hex_of(d, n, hex, sizeof(hex));
    if (at < 0)
        QLOG("sms: %s given to Android as it came: TPDU %s, %u bytes", kind, where, s->len);
    else if (report)
        QLOG("sms: %s given to Android: TPDU %s, %u bytes, mti %u, first 0x%02x, ra %u semi-octets type 0x%02x", kind,
             where, s->len, h.mti, h.first, h.addr_len, h.addr_type);
    else
        QLOG("sms: %s given to Android: TPDU %s, %u bytes, mti %u, first 0x%02x, oa %u semi-octets type 0x%02x, "
             "pid %d, dcs %d, udl %d", kind, where, s->len, h.mti, h.first, h.addr_len, h.addr_type, h.pid, h.dcs, h.udl);
    // libril takes the length of the hex string (an even number), not counting its terminator.
    RIL_onUnsolicitedResponse(report ? RIL_UNSOL_RESPONSE_NEW_SMS_STATUS_REPORT : RIL_UNSOL_RESPONSE_NEW_SMS, hex,
                              strlen(hex));
}

static void *sms_worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&s_mt_mu);
        while (!s_mt_stop && (s_mt_n == 0 || s_mt_busy)) {
            if (s_mt_sent) {
                if (pthread_cond_timedwait(&s_mt_cv, &s_mt_mu, &s_mt_until) == ETIMEDOUT && s_mt_sent) {
                    QLOG("sms: no acknowledgement from Android in %d s; given up (%s)", SMS_ACK_WAIT_S,
                         s_mtq[s_mt_head].stored ? "it stays stored" : "no ack sent");
                    mt_pop_locked();
                }
            } else {
                pthread_cond_wait(&s_mt_cv, &s_mt_mu);
            }
        }
        if (s_mt_stop) {
            pthread_mutex_unlock(&s_mt_mu);
            return NULL;
        }
        struct mt_sms s = s_mtq[s_mt_head];
        s_mt_busy = 1;
        pthread_mutex_unlock(&s_mt_mu);
        int bad = s.stored && sms_read(&s);
        pthread_mutex_lock(&s_mt_mu);
        if (bad) {
            QLOG("sms: a stored message could not be read; it stays stored");
            mt_pop_locked();
            pthread_mutex_unlock(&s_mt_mu);
            continue;
        }
        s_mtq[s_mt_head] = s;
        s_mt_sent = 1;
        deadline_in(&s_mt_until, SMS_ACK_WAIT_S);
        pthread_mutex_unlock(&s_mt_mu);
        sms_deliver(&s);
    }
}

// SMS_ACKNOWLEDGE: a[0] 1 success, 0 failure (a[1]: TP-FCS 0xD3 memory full or 0xFF unspecified).
static void sms_ack(const int *a, size_t n, RIL_Token t)
{
    int ok = n >= 1 && a[0] == 1;
    uint8_t req[24];
    size_t k = 0;
    struct qmi_msg m;
    int err = 0, rc = 0;
    pthread_mutex_lock(&s_mt_mu);
    int sent = s_mt_sent;
    struct mt_sms s = s_mtq[s_mt_head];
    pthread_mutex_unlock(&s_mt_mu);
    if (!sent) {
        QLOG("sms_ack: no message waiting for it");
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        return;
    }
    const char *what;
    if (!s.stored && s.need_ack) {
        uint8_t info[6] = { (uint8_t)s.tid, (uint8_t)(s.tid >> 8), (uint8_t)(s.tid >> 16), (uint8_t)(s.tid >> 24),
                            1, (uint8_t)ok };          // transaction, 3GPP, success
        uint8_t fail[2] = { 41, 0xFF };                // RP: temporary failure; TP: unspecified
        qmi_put_tlv(req, sizeof(req), &k, 0x01, info, 6);
        if (!ok)
            qmi_put_tlv(req, sizeof(req), &k, 0x11, fail, 2);
        rc = ask(QMI_SVC_WMS, (uint8_t)c_wms, 0x0037, req, k, &m, &err);
        what = ok ? "ack sent" : "temporary failure sent";
    } else {
        what = s.stored ? "left stored" : "no ack asked for";
    }
    pthread_mutex_lock(&s_mt_mu);
    if (s_mt_sent)
        mt_pop_locked();
    pthread_mutex_unlock(&s_mt_mu);
    QLOG("sms_ack: %s by Android, %s%s", ok ? "taken" : "refused", what, rc || err ? " (the modem refused)" : "");
    RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
}

// --- SMS: SMSC address -----------------------------------------------------------------------
//
// GET: WMS get SMSC address (0x34): "+digits" for type 145 (international), else the digits. The
// value is never logged.
// SET is not offered: the modem keeps the SMSC on the SIM (EF_SMSP) or in NV, the one BB10 uses too, so
// SET_SMSC_ADDRESS is answered REQUEST_NOT_SUPPORTED and WMS set SMSC address (0x35) is never sent.

static void smsc_get(RIL_Token t)
{
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    char out[24];
    if (ask(QMI_SVC_WMS, (uint8_t)c_wms, 0x0034, NULL, 0, &m, &err) || err || !(v = qmi_tlv(&m, 0x01, &l)) || l < 4 ||
        4u + v[3] > l || v[3] == 0 || v[3] > 21) {
        RIL_onRequestComplete(t, RIL_E_MODEM_ERR, NULL, 0);
        return;
    }
    size_t n = v[3], k = 0;
    const uint8_t *d = v + 4;
    if (memcmp(v, "145", 3) == 0 && d[0] != '+')
        out[k++] = '+';
    for (size_t i = 0; i < n; i++) {
        if (!((d[i] >= '0' && d[i] <= '9') || (i == 0 && d[i] == '+'))) {
            RIL_onRequestComplete(t, RIL_E_MODEM_ERR, NULL, 0);
            return;
        }
        out[k++] = (char)d[i];
    }
    out[k] = 0;
    QLOG("get_smsc: %zu digits", n - (d[0] == '+'));
    RIL_onRequestComplete(t, RIL_E_SUCCESS, out, sizeof(char *));
}

// --- Calls -------------------------------------------------------------------------------------
//
// The modem's call list (VOICE get all call info, 0x2F) answers GET_CURRENT_CALLS; the all call status
// indication (0x2E, registered with indication register 0x03, TLV 0x13 = 1) tells telephony that it
// changed (CALL_STATE_CHANGED), rings once for a new incoming call (CALL_RING; ril.prop sets
// ro.telephony.call_ring.multiple=false, so telephony repeats it), and gives the end reason of a call
// that ended (LAST_CALL_FAIL_CAUSE). DIAL (0x20, TLVs 0x01 number and 0x11 CLIR only), ANSWER (0x22),
// the hang-ups (0x21 end call, per call), DTMF (0x29 start, 0x2A stop). Holding, conference and
// "resume the held call" are not offered (no manage calls). Mute is kept here only: the call's audio,
// and its microphone, are the audio HAL's.
//
// QMI call states: 1 origination, 2 incoming, 3 conversation, 4 call control in progress, 5 alerting,
// 6 hold, 7 waiting, 8 disconnecting, 9 end, 10 setup.

#define MAX_CALLS 8

struct qcall {
    uint8_t id, state, type, dir, mode, mpty, als;
    int pres;
    char number[82];
};

static pthread_mutex_t s_voice_mu = PTHREAD_MUTEX_INITIALIZER;
static int s_mute;
static int s_last_end = -1;           // QMI end reason of the last call that ended; -1 none, -2 refused here
static int s_last_was_up;             // that call had reached conversation
static uint8_t s_seen[MAX_CALLS][2];  // calls the indications have shown: ID, flags (1 rung, 2 reached conversation)
static int s_nseen;
static int s_dtmf_call = -1;

static int call_state_of(int q)
{
    switch (q) {
    case 1: case 4: return RIL_CALL_DIALING;
    case 2: case 10: return RIL_CALL_INCOMING;
    case 3: return RIL_CALL_ACTIVE;
    case 5: return RIL_CALL_ALERTING;
    case 6: return RIL_CALL_HOLDING;
    case 7: return RIL_CALL_WAITING;
    default: return -1;               // disconnecting, end, unknown: not listed
    }
}

// The call information TLV (count, then 7 bytes a call) and the remote party numbers TLV (count, then
// ID, presentation, length, digits) into c[]. Returns the number of calls.
static int parse_calls(const uint8_t *v, uint16_t l, const uint8_t *nums, uint16_t nl, struct qcall *c)
{
    int n = 0;
    if (!v || l < 1)
        return 0;
    for (int i = 0; i < v[0] && n < MAX_CALLS && 1u + 7u * (i + 1) <= l; i++) {
        const uint8_t *e = v + 1 + 7 * i;
        struct qcall *q = &c[n++];
        memset(q, 0, sizeof(*q));
        q->id = e[0];
        q->state = e[1];
        q->type = e[2];
        q->dir = e[3];
        q->mode = e[4];
        q->mpty = e[5];
        q->als = e[6];
        q->pres = 2;
    }
    if (nums && nl >= 1) {
        size_t off = 1;
        for (int j = 0; j < nums[0] && off + 3 <= nl; j++) {
            uint8_t len = nums[off + 2];
            if (off + 3u + len > nl)
                break;
            for (int i = 0; i < n; i++) {
                if (c[i].id != nums[off] || len >= sizeof(c[i].number))
                    continue;
                memcpy(c[i].number, nums + off + 3, len);
                c[i].number[len] = 0;
                int p = nums[off + 1];
                c[i].pres = p == 0 ? 0 : p == 1 ? 1 : p == 4 ? 3 : 2;
            }
            off += 3u + len;
        }
    }
    return n;
}

// The modem's call list: the number of calls, or -1.
static int call_list(struct qcall *c)
{
    struct qmi_msg m;
    int err;
    uint16_t l = 0, nl = 0;
    const uint8_t *v, *nums;
    if (ask(QMI_SVC_VOICE, (uint8_t)c_voice, 0x002F, NULL, 0, &m, &err) || err)
        return -1;
    v = qmi_tlv(&m, 0x10, &l);
    nums = qmi_tlv(&m, 0x11, &nl);
    return v ? parse_calls(v, l, nums, nl, c) : 0;
}

static void current_calls(RIL_Token t)
{
    struct qcall q[MAX_CALLS];
    RIL_Call calls[MAX_CALLS];
    RIL_Call *ptrs[MAX_CALLS];
    int n = call_list(q), k = 0;
    if (n < 0) {
        RIL_onRequestComplete(t, RIL_E_MODEM_ERR, NULL, 0);
        return;
    }
    for (int i = 0; i < n; i++) {
        int st = call_state_of(q[i].state);
        if (st < 0)
            continue;
        RIL_Call *c = &calls[k];
        memset(c, 0, sizeof(*c));
        c->state = (RIL_CallState)st;
        c->index = q[i].id;
        c->toa = q[i].number[0] == '+' ? 145 : 129;
        c->isMpty = (char)(q[i].mpty != 0);
        c->isMT = (char)(q[i].dir == 2);
        c->als = (char)q[i].als;
        c->isVoice = 1;
        c->number = q[i].number;
        c->numberPresentation = q[i].number[0] ? q[i].pres : 2;
        c->namePresentation = 2;
        ptrs[k++] = c;
    }
    RIL_onRequestComplete(t, RIL_E_SUCCESS, k ? ptrs : NULL, (size_t)k * sizeof(RIL_Call *));
}

// The reader thread: an all call status indication for this client. It carries every call.
static void voice_indication(const struct qmi_msg *m)
{
    struct qcall q[MAX_CALLS];
    uint16_t l, el = 0;
    const uint8_t *v, *ends;
    char states[8 * MAX_CALLS + 1];
    size_t sk = 0;
    int ring = 0, ended = 0, reason = -1;
    if (m->msg != 0x002E || !ours(m, c_voice) || !(v = qmi_tlv(m, 0x01, &l)))
        return;
    int n = parse_calls(v, l, NULL, 0, q);
    ends = qmi_tlv(m, 0x14, &el);                      // end reasons: count, then ID and a u16 each
    states[0] = 0;
    pthread_mutex_lock(&s_voice_mu);
    for (int j = 0; j < s_nseen;) {                    // calls no longer listed are forgotten
        int present = 0;
        for (int i = 0; i < n; i++)
            present |= q[i].id == s_seen[j][0];
        if (present) {
            j++;
        } else {
            s_nseen--;
            s_seen[j][0] = s_seen[s_nseen][0];
            s_seen[j][1] = s_seen[s_nseen][1];
        }
    }
    for (int i = 0; i < n; i++) {
        int j = 0;
        while (j < s_nseen && s_seen[j][0] != q[i].id)
            j++;
        if (j == s_nseen) {                            // s_nseen <= n <= MAX_CALLS here
            s_seen[j][0] = q[i].id;
            s_seen[j][1] = 0;
            s_nseen++;
        }
        uint8_t *flags = &s_seen[j][1];
        if (q[i].state == 3)
            *flags |= 2;
        if ((q[i].state == 2 || q[i].state == 10) && q[i].dir == 2 && !(*flags & 1)) {
            *flags |= 1;
            ring = 1;
        }
        if (q[i].state == 9) {
            reason = 0xFFFF;                           // ended, no reason given
            for (size_t off = 1, e = 0; ends && el >= 1 && e < ends[0] && off + 3 <= el; e++, off += 3)
                if (ends[off] == q[i].id)
                    reason = qmi_le16(ends + off + 1);
            s_last_end = reason;
            s_last_was_up = (*flags & 2) != 0;
            ended++;
        }
        sk += (size_t)snprintf(states + sk, sizeof(states) - sk, "%s%u:%u", i ? " " : "", q[i].id % 100u,
                               q[i].state % 100u);
    }
    pthread_mutex_unlock(&s_voice_mu);
    QLOG("calls: %d (id:state %s)%s", n, states, ring ? ", incoming: ring" : "");
    if (ended)
        QLOG("calls: %d ended, reason %d", ended, reason);
    RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_CALL_STATE_CHANGED, NULL, 0);
    if (ring)
        RIL_onUnsolicitedResponse(RIL_UNSOL_CALL_RING, NULL, 0);
}

// Emergency numbers: refused, nothing sent to the modem (the modem would place any of these as an
// emergency call whatever the request says). Calling them from Android is a decision the maintainer
// has not taken yet: until then Android's emergency dial fails here, with a log line. The common GSM ones and Korea's.
static int emergency_number(const char *a)
{
    static const char *const list[] = { "112", "911", "999", "000", "08", "110", "118", "119",
                                        "111", "113", "117", "122", "125", "127", "128" };
    for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++)
        if (strcmp(a, list[i]) == 0)
            return 1;
    return 0;
}

static void dial(const RIL_Dial *d, size_t len, RIL_Token t)
{
    uint8_t req[100], clir;
    size_t k = 0, n = d && len >= sizeof(RIL_Dial) && d->address ? strlen(d->address) : 0;
    struct qmi_msg m;
    int err = 0;
    uint16_t l;
    const uint8_t *v;
    if (n == 0 || n > 80 || strspn(d->address, "0123456789*#+") != n) {
        RIL_onRequestComplete(t, RIL_E_INVALID_ARGUMENTS, NULL, 0);
        return;
    }
    if (emergency_number(d->address)) {
        QLOG("dial: an emergency number, refused: emergency calls from Android await the maintainer's decision; "
             "nothing sent to the modem");
        pthread_mutex_lock(&s_voice_mu);
        s_last_end = -2;
        s_last_was_up = 0;
        pthread_mutex_unlock(&s_voice_mu);
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    qmi_put_tlv(req, sizeof(req), &k, 0x01, d->address, (uint16_t)n);
    if (d->clir == 1 || d->clir == 2) {                // RIL: 1 invocation, 2 suppression; QMI: 2, 1
        clir = d->clir == 1 ? 2 : 1;
        qmi_put_tlv(req, sizeof(req), &k, 0x11, &clir, 1);
    }
    if (ask(QMI_SVC_VOICE, (uint8_t)c_voice, 0x0020, req, k, &m, &err) || err) {
        QLOG("dial: refused by the modem (qmi error %d)", err);
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    v = qmi_tlv(&m, 0x10, &l);
    QLOG("dial: call %d started (%zu digits)", v && l >= 1 ? v[0] : -1, n);
    RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
}

// One VOICE request whose only TLV is 0x01 (a call ID, and for DTMF start the digit). 0 or -1.
static int call_op(uint16_t msg, int id, int digit)
{
    uint8_t v[2] = { (uint8_t)id, (uint8_t)digit }, req[8];
    size_t k = 0;
    struct qmi_msg m;
    int err = 0;
    if (id < 0 || id > 255)
        return -1;
    qmi_put_tlv(req, sizeof(req), &k, 0x01, v, digit >= 0 ? 2 : 1);
    return ask(QMI_SVC_VOICE, (uint8_t)c_voice, msg, req, k, &m, &err) || err ? -1 : 0;
}

// Ends every call whose QMI state is in states[]; the number ended, or -1 when the list failed.
static int end_calls(const uint8_t *states, size_t ns, int *failed)
{
    struct qcall q[MAX_CALLS];
    int n = call_list(q), done = 0;
    *failed = 0;
    if (n < 0)
        return -1;
    for (int i = 0; i < n; i++) {
        if (!memchr(states, q[i].state, ns))
            continue;
        if (call_op(0x0021, q[i].id, -1))
            (*failed)++;
        else
            done++;
    }
    return done;
}

static void hangup_states(const char *what, const uint8_t *states, size_t ns, RIL_Token t)
{
    int failed, done = end_calls(states, ns, &failed);
    QLOG("%s: %d call(s) ended%s", what, done < 0 ? 0 : done, failed ? ", the modem refused some" : "");
    RIL_onRequestComplete(t, done < 0 || failed ? RIL_E_GENERIC_FAILURE : done == 0 ? RIL_E_INVALID_STATE : RIL_E_SUCCESS,
                          NULL, 0);
}

static void hangup_waiting_or_background(RIL_Token t)
{
    static const uint8_t waiting[] = { 2, 7, 10 }, held[] = { 6 };
    struct qcall q[MAX_CALLS];
    int n = call_list(q), any = 0;
    for (int i = 0; i < n; i++)
        any |= memchr(waiting, q[i].state, sizeof(waiting)) != NULL;
    if (any)
        hangup_states("hangup_waiting", waiting, sizeof(waiting), t);
    else
        hangup_states("hangup_background", held, sizeof(held), t);
}

static void answer(RIL_Token t)
{
    struct qcall q[MAX_CALLS];
    int n = call_list(q), id = -1;
    for (int i = 0; i < n && id < 0; i++)
        if (q[i].state == 2)
            id = q[i].id;
    if (id < 0) {
        RIL_onRequestComplete(t, n < 0 ? RIL_E_MODEM_ERR : RIL_E_INVALID_STATE, NULL, 0);
        return;
    }
    int rc = call_op(0x0022, id, -1);
    QLOG("answer: call %d %s", id, rc ? "refused by the modem" : "answered");
    RIL_onRequestComplete(t, rc ? RIL_E_GENERIC_FAILURE : RIL_E_SUCCESS, NULL, 0);
}

static void last_call_fail_cause(RIL_Token t)
{
    char vendor[40];
    RIL_LastCallFailCauseInfo r;
    pthread_mutex_lock(&s_voice_mu);
    int e = s_last_end, up = s_last_was_up;
    pthread_mutex_unlock(&s_voice_mu);
    // QMI end reasons 0x19 (released normally) and 0x1D (ended by the client) are normal; a call that
    // had reached conversation and ended otherwise too (the network's clearing cause is not mapped).
    r.cause_code = e == 0x19 || e == 0x1D || (e >= 0 && up) ? CALL_FAIL_NORMAL : CALL_FAIL_ERROR_UNSPECIFIED;
    if (e == -2)
        snprintf(vendor, sizeof(vendor), "emergency number refused");
    else
        snprintf(vendor, sizeof(vendor), "qmi end reason %d", e);
    r.vendor_cause = vendor;
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
}

// DTMF on the call in conversation: DTMF_START (0x29), DTMF_STOP (0x2A), DTMF = start and stop.
static int dtmf_digit_ok(const char *s)
{
    return s && s[0] && strchr("0123456789*#ABCD", s[0]) != NULL;
}

static void dtmf(int request, const char *digit, RIL_Token t)
{
    int id = -1, rc;
    if (request != RIL_REQUEST_DTMF_STOP) {
        struct qcall q[MAX_CALLS];
        int n = call_list(q);
        if (!dtmf_digit_ok(digit)) {
            RIL_onRequestComplete(t, RIL_E_INVALID_ARGUMENTS, NULL, 0);
            return;
        }
        for (int i = 0; i < n && id < 0; i++)
            if (q[i].state == 3)
                id = q[i].id;
        if (id < 0) {
            RIL_onRequestComplete(t, RIL_E_INVALID_STATE, NULL, 0);
            return;
        }
        rc = call_op(0x0029, id, digit[0]);
        if (!rc && request == RIL_REQUEST_DTMF)
            rc = call_op(0x002A, id, -1);
        pthread_mutex_lock(&s_voice_mu);
        s_dtmf_call = !rc && request == RIL_REQUEST_DTMF_START ? id : -1;
        pthread_mutex_unlock(&s_voice_mu);
    } else {
        pthread_mutex_lock(&s_voice_mu);
        id = s_dtmf_call;
        s_dtmf_call = -1;
        pthread_mutex_unlock(&s_voice_mu);
        rc = id < 0 ? 0 : call_op(0x002A, id, -1);
    }
    QLOG("dtmf: request %d on call %d%s", request, id, rc ? ": refused by the modem" : "");
    RIL_onRequestComplete(t, rc ? RIL_E_GENERIC_FAILURE : RIL_E_SUCCESS, NULL, 0);
}

// ------------------------------------------------------------------------------------------
// Indications and the poller

static void on_indication(const struct qmi_msg *m, void *arg)
{
    (void)arg;
    if (m->svc == QMI_SVC_WMS && o_sms)
        sms_indication(m);
    else if (m->svc == QMI_SVC_VOICE && o_voice)
        voice_indication(m);
    // Both take only what is addressed to this library's own client. NAS, UIM and WDS changes are
    // picked up by the poller.
}

static int net_differs(const struct net *a, const struct net *b)
{
    return a->valid != b->valid || a->reg != b->reg || a->ps_reg != b->ps_reg || a->rat != b->rat ||
           a->mcc != b->mcc || a->mnc != b->mnc || strcmp(a->name, b->name) != 0;
}

static void *poller(void *arg)
{
    (void)arg;
    for (int round = 0;; round++) {
        struct net n;
        struct sig s;
        struct card c;
        pthread_mutex_lock(&g_mu);
        int stop = g_shutdown;
        pthread_mutex_unlock(&g_mu);
        if (stop)
            return NULL;
        read_net(&n);
        read_sig(&s);
        if (round % 3 == 0)
            read_card(&c);
        int net_changed, sig_changed, card_changed = 0, call_dropped = 0;
        pthread_mutex_lock(&g_mu);
        net_changed = net_differs(&n, &g_net);
        sig_changed = memcmp(&s, &g_sig, sizeof(s)) != 0;
        g_net = n;
        g_sig = s;
        if (round % 3 == 0) {
            card_changed = memcmp(&c, &g_card, sizeof(c)) != 0;
            g_card = c;
        }
        int call_active = g_call.active;
        pthread_mutex_unlock(&g_mu);
        if (call_active) {
            // Under the data lock: a setup or deactivate running now finishes first.
            pthread_mutex_lock(&g_data_mu);
            if (g_call.active && pkt_connected() == 0) {
                QLOG("data call dropped by the network");
                call_dropped = drop_call_locked();
            }
            pthread_mutex_unlock(&g_data_mu);
        }
        if (net_changed) {
            QLOG("network: reg %d data %d rat %d", n.reg, n.ps_reg, n.rat);
            RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED, NULL, 0);
        }
        if (sig_changed) {
            RIL_SignalStrength_v10 r;
            fill_signal(&s, &r);
            RIL_onUnsolicitedResponse(RIL_UNSOL_SIGNAL_STRENGTH, &r, sizeof(r));
        }
        if (card_changed) {
            QLOG("sim: card state %d, %d application(s)", c.state, c.napps);
            RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED, NULL, 0);
        }
        if (call_dropped)
            reply_call_list(NULL, 1);
        if (!qmi_alive()) {
            QLOG("the QMUX channel stopped; radio unavailable");
            pthread_mutex_lock(&g_mu);
            g_ready = 0;
            pthread_mutex_unlock(&g_mu);
            RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
            return NULL;
        }
        sleep(10);
    }
}

// Waits after a failed open, at most max_s seconds, without waking the CPU meanwhile. On Linux an
// inotify watch on the device's folder ends the wait early only for an event that names the device
// (created, moved in, or its mode or owner changed by ueventd). A kernel booted with q20_modem=off
// never creates the node: rild must neither spin nor exit then. A node that exists but refuses the
// open (busy with another opener, no permission) is tried again after max_s.
static void wait_for_device(const char *dev, int failure, int max_s)
{
#if defined(__linux__)
    char dir[128];
    const char *path = strncmp(dev, "unix:", 5) == 0 ? dev + 5 : dev;
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    int fd = n && n < sizeof(dir) ? inotify_init1(IN_CLOEXEC | IN_NONBLOCK) : -1;
    if (fd >= 0) {
        memcpy(dir, path, n);
        dir[n] = 0;
    }
    if (fd < 0 || inotify_add_watch(fd, dir, IN_CREATE | IN_ATTRIB | IN_MOVED_TO) < 0) {
        if (fd >= 0)
            close(fd);
        sleep((unsigned)max_s);
        return;
    }
    if (failure == -ENOENT && access(path, F_OK) == 0) {   // created since the failed open
        close(fd);
        return;
    }
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += max_s;
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long left = (until.tv_sec - now.tv_sec) * 1000 + (until.tv_nsec - now.tv_nsec) / 1000000;
        struct pollfd p = { fd, POLLIN, 0 };
        if (left <= 0 || poll(&p, 1, (int)left) <= 0)
            break;
        char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
        ssize_t got = read(fd, buf, sizeof(buf));
        int named = 0;
        for (ssize_t i = 0; got > 0 && i + (ssize_t)sizeof(struct inotify_event) <= got;) {
            const struct inotify_event *e = (const struct inotify_event *)(buf + i);
            if (e->len && strcmp(e->name, slash + 1) == 0)
                named = 1;
            i += (ssize_t)sizeof(struct inotify_event) + e->len;
        }
        if (named)
            break;
    }
    close(fd);
#else
    (void)dev;
    (void)failure;
    sleep((unsigned)max_s);
#endif
}

// The QMI clients this library holds; each one given back with CTL release client ID. The modem has
// few client IDs per service: a start that fails, or a shutdown, must not leave any behind (after a
// crash or SIGKILL the kernel releases them when the device is closed).
static void release_clients(void)
{
    static const uint8_t svcs[] = { QMI_SVC_DMS, QMI_SVC_NAS, QMI_SVC_UIM, QMI_SVC_WDS,
                                    QMI_SVC_WDA, QMI_SVC_WMS, QMI_SVC_VOICE };
    int *ids[] = { &c_dms, &c_nas, &c_uim, &c_wds, &c_wda, &c_wms, &c_voice };
    for (size_t i = 0; i < sizeof(svcs); i++) {
        if (*ids[i] > 0)
            qmi_release_client(svcs[i], (uint8_t)*ids[i]);
        *ids[i] = 0;
    }
}

// One request with a single one-byte TLV, for the start-up settings of this library's own clients.
static int ask_byte(uint8_t svc, int client, uint16_t msg, uint8_t type, uint8_t value)
{
    uint8_t req[8];
    size_t k = 0;
    struct qmi_msg m;
    int err = 0;
    qmi_put_tlv(req, sizeof(req), &k, type, &value, 1);
    return ask(svc, (uint8_t)client, msg, req, k, &m, &err) || err ? -1 : 0;
}

// 0 when the four required clients are there (WDA is optional: without it rmnet0 gets BB10's format).
// WMS and VOICE are asked for only when switched on, and are optional too: refused (the kernel without
// q20_modem_allow), their requests answer REQUEST_NOT_SUPPORTED.
static int get_clients(void)
{
    c_dms = qmi_get_client(QMI_SVC_DMS);
    c_nas = qmi_get_client(QMI_SVC_NAS);
    c_uim = qmi_get_client(QMI_SVC_UIM);
    c_wds = qmi_get_client(QMI_SVC_WDS);
    c_wda = qmi_get_client(QMI_SVC_WDA);
    if (o_sms) {
        c_wms = qmi_get_client(QMI_SVC_WMS);
        // WMS set event report, TLV 0x10 = 1: MT messages reported to this client (its own setting).
        if (c_wms > 0 && ask_byte(QMI_SVC_WMS, c_wms, 0x0001, 0x10, 1))
            QLOG("sms: MT message reports not set up; nothing will be received");
    }
    if (o_voice) {
        c_voice = qmi_get_client(QMI_SVC_VOICE);
        // VOICE indication register, TLV 0x13 = 1: call events (all call status) to this client.
        if (c_voice > 0 && ask_byte(QMI_SVC_VOICE, c_voice, 0x0003, 0x13, 1))
            QLOG("calls: call indications not set up");
    }
    return c_dms > 0 && c_nas > 0 && c_uim > 0 && c_wds > 0 ? 0 : -1;
}

static void *starter(void *arg)
{
    (void)arg;
    pthread_t p;
    for (int attempt = 0, missing = 0;; attempt++) {
        pthread_mutex_lock(&g_mu);
        int stop = g_shutdown;
        pthread_mutex_unlock(&g_mu);
        if (stop)
            return NULL;
        int rc = qmi_open(o_dev, on_indication, NULL);
        if (rc == 0) {
            if (get_clients() == 0)
                break;
            // Give back what was allocated and close: a later try starts clean.
            if (missing++ % 60 == 0)
                QLOG("a QMI client is missing; the others given back, device closed; radio unavailable");
            release_clients();
            qmi_close();
            rc = -EAGAIN;
        } else if (attempt == 0 || attempt % 60 == 0) {
            // The radio stays UNAVAILABLE meanwhile; rild keeps running. One log line at the first
            // failure and then one an hour, not one per try.
            QLOG("open %s failed (%d); radio unavailable, waiting for the device", o_dev, rc);
        }
        wait_for_device(o_dev, rc, RETRY_S);
    }
    QLOG("clients dms %d nas %d uim %d wds %d wda %d wms %d voice %d", c_dms, c_nas, c_uim, c_wds, c_wda, c_wms,
         c_voice);
    if (o_sms && c_wms <= 0)
        QLOG("sms switched on but the WMS client was refused (kernel boot word q20_modem_allow?): "
             "its requests are answered REQUEST_NOT_SUPPORTED");
    if (o_voice && c_voice <= 0)
        QLOG("voice switched on but the VOICE client was refused (kernel boot word q20_modem_allow?): "
             "its requests are answered REQUEST_NOT_SUPPORTED");
    if (o_sms && c_wms > 0) {
        cv_init_mono(&s_mt_cv);
        pthread_mutex_lock(&s_mt_mu);
        s_mt_started = 1;
        pthread_mutex_unlock(&s_mt_mu);
        pthread_create(&p, NULL, sms_worker, NULL);
        pthread_detach(p);
    }
    read_card(&g_card);
    read_net(&g_net);
    read_sig(&g_sig);
    pthread_mutex_lock(&g_mu);
    g_ready = !g_shutdown;
    pthread_mutex_unlock(&g_mu);
    RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
    RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED, NULL, 0);
    RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED, NULL, 0);
    pthread_create(&p, NULL, poller, NULL);
    pthread_detach(p);
    return NULL;
}

// RIL_REQUEST_SHUTDOWN (the phone is shutting down): the data call released as DEACTIVATE does, the
// QMI clients given back, the radio unavailable from now on. The device stays open until the process
// ends (the kernel then releases anything left).
static void shutdown_radio(void)
{
    pthread_mutex_lock(&g_data_mu);
    drop_call_locked();
    pthread_mutex_unlock(&g_data_mu);
    pthread_mutex_lock(&g_mu);
    int was_ready = g_ready;
    g_ready = 0;
    g_shutdown = 1;
    pthread_mutex_unlock(&g_mu);
    pthread_mutex_lock(&s_mt_mu);
    s_mt_stop = 1;                     // a message with Android gets no ack: the network delivers it again
    if (s_mt_started)
        pthread_cond_broadcast(&s_mt_cv);
    pthread_mutex_unlock(&s_mt_mu);
    if (was_ready)
        release_clients();
    QLOG("shutdown: QMI clients given back, radio unavailable");
}

// ------------------------------------------------------------------------------------------
// Requests

static void dms_string(uint16_t msg, uint8_t tlv, char *out, size_t cap)
{
    struct qmi_msg m;
    int err;
    uint16_t l;
    const uint8_t *v;
    out[0] = 0;
    if (ask(QMI_SVC_DMS, (uint8_t)c_dms, msg, NULL, 0, &m, &err) || err || !(v = qmi_tlv(&m, tlv, &l)))
        return;
    if (l >= cap)
        l = (uint16_t)(cap - 1);
    memcpy(out, v, l);
    out[l] = 0;
}

static void reply_ints(RIL_Token t, int a, int b, int count)
{
    int v[2] = { a, b };
    RIL_onRequestComplete(t, RIL_E_SUCCESS, v, sizeof(int) * (size_t)count);
}

static void reg_state(int data, RIL_Token t)
{
    char s[15][16];
    char *p[15];
    struct net n;
    pthread_mutex_lock(&g_mu);
    n = g_net;
    pthread_mutex_unlock(&g_mu);
    for (int i = 0; i < 15; i++)
        p[i] = NULL;
    snprintf(s[0], sizeof(s[0]), "%d", data ? n.ps_reg : n.reg);
    snprintf(s[3], sizeof(s[3]), "%d", n.rat);
    p[0] = s[0];
    p[3] = s[3];
    if (data) {
        snprintf(s[5], sizeof(s[5]), "1");
        p[5] = s[5];
        RIL_onRequestComplete(t, RIL_E_SUCCESS, p, 6 * sizeof(char *));
    } else {
        RIL_onRequestComplete(t, RIL_E_SUCCESS, p, 15 * sizeof(char *));
    }
}

static void operator_names(RIL_Token t)
{
    char lng[64], shrt[64], num[8];
    char *p[3];
    struct net n;
    pthread_mutex_lock(&g_mu);
    n = g_net;
    pthread_mutex_unlock(&g_mu);
    if (!n.valid || (n.reg != 1 && n.reg != 5) || !n.mcc) {
        p[0] = p[1] = p[2] = NULL;
        RIL_onRequestComplete(t, RIL_E_SUCCESS, p, sizeof(p));
        return;
    }
    snprintf(num, sizeof(num), n.mnc3 ? "%03d%03d" : "%03d%02d", n.mcc, n.mnc);
    snprintf(lng, sizeof(lng), "%s", n.name[0] ? n.name : num);
    snprintf(shrt, sizeof(shrt), "%s", lng);
    p[0] = lng;
    p[1] = shrt;
    p[2] = num;
    RIL_onRequestComplete(t, RIL_E_SUCCESS, p, sizeof(p));
}

static void sim_status(RIL_Token t)
{
    RIL_CardStatus_v6 r;
    struct card c;
    pthread_mutex_lock(&g_mu);
    c = g_card;
    pthread_mutex_unlock(&g_mu);
    if (!c.valid) {
        read_card(&c);
        pthread_mutex_lock(&g_mu);
        g_card = c;
        pthread_mutex_unlock(&g_mu);
    }
    memset(&r, 0, sizeof(r));
    r.card_state = c.valid ? (RIL_CardState)c.state : RIL_CARDSTATE_ABSENT;
    r.universal_pin_state = (RIL_PinState)c.upin;
    r.gsm_umts_subscription_app_index = -1;
    r.cdma_subscription_app_index = -1;
    r.ims_subscription_app_index = -1;
    r.num_applications = c.napps;
    char aids[RIL_CARD_MAX_APPS][65];
    for (int i = 0; i < c.napps; i++) {
        RIL_AppStatus *a = &r.applications[i];
        a->app_type = (RIL_AppType)c.apps[i].type;
        a->app_state = (RIL_AppState)c.apps[i].state;
        a->perso_substate = (RIL_PersoSubstate)c.apps[i].perso;
        snprintf(aids[i], sizeof(aids[i]), "%s", c.apps[i].aid);
        a->aid_ptr = aids[i];
        a->app_label_ptr = NULL;
        a->pin1_replaced = c.apps[i].univ;
        a->pin1 = (RIL_PinState)c.apps[i].pin1;
        a->pin2 = (RIL_PinState)c.apps[i].pin2;
        if ((a->app_type == RIL_APPTYPE_USIM || a->app_type == RIL_APPTYPE_SIM) && r.gsm_umts_subscription_app_index < 0)
            r.gsm_umts_subscription_app_index = i;
        if (a->app_type == RIL_APPTYPE_ISIM && r.ims_subscription_app_index < 0)
            r.ims_subscription_app_index = i;
    }
    QLOG("get_sim_status: card %d, %d application(s)", r.card_state, r.num_applications);
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
}

static void on_request(int request, void *data, size_t datalen, RIL_Token t)
{
    pthread_mutex_lock(&g_mu);
    int ready = g_ready, down = g_shutdown;
    pthread_mutex_unlock(&g_mu);
    if (request == RIL_REQUEST_SHUTDOWN) {
        if (!down)
            shutdown_radio();
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
        return;
    }
    if (down) {
        RIL_onRequestComplete(t, RIL_E_RADIO_NOT_AVAILABLE, NULL, 0);
        return;
    }
    switch (request) {
    case RIL_REQUEST_RADIO_POWER: {
        // The modem's operating mode stays as BB10 left it (no DMS set operating mode). Turning the
        // radio on is what it already is; turning it off is refused, so telephony does not believe
        // the radio is off: with airplane mode on, the cellular network stays shown. Airplane mode
        // would need DMS set operating mode, which waits for the maintainer's decision.
        int on = datalen >= sizeof(int) && data && ((const int *)data)[0] != 0;
        if (!on)
            QLOG("radio power off refused: the modem's operating mode is not changed");
        RIL_onRequestComplete(t, on ? RIL_E_SUCCESS : RIL_E_OPERATION_NOT_ALLOWED, NULL, 0);
        return;
    }
    // Answered without the modem.
    case RIL_REQUEST_SCREEN_STATE:
    case RIL_REQUEST_SEND_DEVICE_STATE:
    case RIL_REQUEST_SET_UNSOLICITED_RESPONSE_FILTER:
    case RIL_REQUEST_SET_INITIAL_ATTACH_APN: // no profile is written
    case RIL_REQUEST_SET_DATA_PROFILE:
    case RIL_REQUEST_ALLOW_DATA:
    case RIL_REQUEST_SET_LOCATION_UPDATES:
    case RIL_REQUEST_SET_UNSOL_CELL_INFO_LIST_RATE:
    case RIL_REQUEST_SET_PREFERRED_NETWORK_TYPE: // the preference stays as BB10 left it
    case RIL_REQUEST_SET_SUPP_SVC_NOTIFICATION:
    // Android's own SMS storage, full or not: not passed on (WMS set memory status would set the SIM's
    // memory-exceeded flag, which BB10 reads). A message Android cannot take is refused as a temporary
    // failure instead (sms_ack), so the network delivers it again later.
    case RIL_REQUEST_REPORT_SMS_MEMORY_STATUS:
    case RIL_REQUEST_SET_TTY_MODE:
        QLOG("request %d: success, nothing changed", request);
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        return;
    case RIL_REQUEST_SET_MUTE:         // kept here only: there is no voice audio path
        pthread_mutex_lock(&s_voice_mu);
        s_mute = datalen >= sizeof(int) && data && ((const int *)data)[0] != 0;
        pthread_mutex_unlock(&s_voice_mu);
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        return;
    case RIL_REQUEST_GET_MUTE: {
        pthread_mutex_lock(&s_voice_mu);
        int mute = s_mute;
        pthread_mutex_unlock(&s_voice_mu);
        reply_ints(t, mute, 0, 1);
        return;
    }
    case RIL_REQUEST_QUERY_NETWORK_SELECTION_MODE:
        reply_ints(t, 0, 0, 1);              // automatic
        return;
    case RIL_REQUEST_GET_PREFERRED_NETWORK_TYPE:
        reply_ints(t, PREF_NET_TYPE_LTE_GSM_WCDMA, 0, 1);
        return;
    case RIL_REQUEST_IMS_REGISTRATION_STATE:
        reply_ints(t, 0, RADIO_TECH_3GPP, 2);
        return;
    case RIL_REQUEST_QUERY_TTY_MODE:
        reply_ints(t, 0, 0, 1);
        return;
    case RIL_REQUEST_GET_NEIGHBORING_CELL_IDS:
    case RIL_REQUEST_GET_CELL_INFO_LIST:
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        return;
    case RIL_REQUEST_GET_CURRENT_CALLS:
        if (!ready || !o_voice || c_voice <= 0) {
            RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
            return;
        }
        current_calls(t);
        return;
    default:
        break;
    }
    if (!ready) {
        RIL_onRequestComplete(t, RIL_E_RADIO_NOT_AVAILABLE, NULL, 0);
        return;
    }
    switch (request) {
    case RIL_REQUEST_BASEBAND_VERSION: {
        char rev[128];
        dms_string(0x0023, 0x01, rev, sizeof(rev));
        RIL_onRequestComplete(t, rev[0] ? RIL_E_SUCCESS : RIL_E_MODEM_ERR, rev[0] ? rev : NULL, sizeof(char *));
        return;
    }
    case RIL_REQUEST_GET_IMEI:
    case RIL_REQUEST_GET_IMEISV:
    case RIL_REQUEST_DEVICE_IDENTITY: {
        char imei[32], esn[32], meid[32], sv[8];
        char *p[4];
        struct qmi_msg m;
        int err;
        uint16_t l;
        const uint8_t *v;
        imei[0] = esn[0] = meid[0] = 0;
        snprintf(sv, sizeof(sv), "00");
        if (!ask(QMI_SVC_DMS, (uint8_t)c_dms, 0x0025, NULL, 0, &m, &err) && !err) {
            if ((v = qmi_tlv(&m, 0x11, &l)) && l < sizeof(imei)) { memcpy(imei, v, l); imei[l] = 0; }
            if ((v = qmi_tlv(&m, 0x10, &l)) && l < sizeof(esn)) { memcpy(esn, v, l); esn[l] = 0; }
            if ((v = qmi_tlv(&m, 0x12, &l)) && l < sizeof(meid)) { memcpy(meid, v, l); meid[l] = 0; }
        }
        QLOG("device identity: imei %s", imei[0] ? "present" : "missing");
        if (request == RIL_REQUEST_GET_IMEI) {
            RIL_onRequestComplete(t, imei[0] ? RIL_E_SUCCESS : RIL_E_MODEM_ERR, imei[0] ? imei : NULL, sizeof(char *));
        } else if (request == RIL_REQUEST_GET_IMEISV) {
            RIL_onRequestComplete(t, RIL_E_SUCCESS, sv, sizeof(char *));
        } else {
            p[0] = imei;
            p[1] = sv;
            p[2] = esn;
            p[3] = meid;
            RIL_onRequestComplete(t, RIL_E_SUCCESS, p, sizeof(p));
        }
        return;
    }
    case RIL_REQUEST_GET_SIM_STATUS:
        sim_status(t);
        return;
    case RIL_REQUEST_GET_IMSI:
        get_imsi(t);
        return;
    case RIL_REQUEST_SIM_IO:
        if (datalen < sizeof(RIL_SIM_IO_v6)) {
            RIL_onRequestComplete(t, RIL_E_INVALID_ARGUMENTS, NULL, 0);
            return;
        }
        sim_io((const RIL_SIM_IO_v6 *)data, t);
        return;
    case RIL_REQUEST_QUERY_FACILITY_LOCK: {
        // "SC" (SIM PIN): enabled unless PIN1 is disabled; other facilities: not active.
        char **a = (char **)data;
        int on = 0;
        if (datalen >= sizeof(char *) && a[0] && strcmp(a[0], "SC") == 0) {
            pthread_mutex_lock(&g_mu);
            for (int i = 0; i < g_card.napps; i++)
                if (g_card.apps[i].type == RIL_APPTYPE_USIM || g_card.apps[i].type == RIL_APPTYPE_SIM)
                    on = g_card.apps[i].pin1 != RIL_PINSTATE_DISABLED && g_card.apps[i].pin1 != RIL_PINSTATE_UNKNOWN;
            pthread_mutex_unlock(&g_mu);
        }
        reply_ints(t, on, 0, 1);
        return;
    }
    case RIL_REQUEST_SIGNAL_STRENGTH: {
        RIL_SignalStrength_v10 r;
        struct sig s;
        pthread_mutex_lock(&g_mu);
        s = g_sig;
        pthread_mutex_unlock(&g_mu);
        fill_signal(&s, &r);
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
        return;
    }
    case RIL_REQUEST_VOICE_REGISTRATION_STATE:
        reg_state(0, t);
        return;
    case RIL_REQUEST_DATA_REGISTRATION_STATE:
        reg_state(1, t);
        return;
    case RIL_REQUEST_VOICE_RADIO_TECH: {
        pthread_mutex_lock(&g_mu);
        int rat = g_net.rat;
        pthread_mutex_unlock(&g_mu);
        reply_ints(t, rat, 0, 1);
        return;
    }
    case RIL_REQUEST_OPERATOR:
        operator_names(t);
        return;
    case RIL_REQUEST_SETUP_DATA_CALL:
        setup_data_call((char **)data, datalen / sizeof(char *), t);
        return;
    case RIL_REQUEST_DEACTIVATE_DATA_CALL:
        deactivate_data_call(t);
        return;
    case RIL_REQUEST_DATA_CALL_LIST:
        reply_call_list(t, 0);
        return;
    // SMS (ro.vendor.q20.ril.sms=on and a WMS client); else REQUEST_NOT_SUPPORTED below.
    case RIL_REQUEST_SEND_SMS:
    case RIL_REQUEST_SEND_SMS_EXPECT_MORE:
        if (!o_sms || c_wms <= 0)
            break;
        if (!data || datalen < 2 * sizeof(char *)) {
            RIL_onRequestComplete(t, RIL_E_INVALID_ARGUMENTS, NULL, 0);
            return;
        }
        sms_send((char **)data, t);
        return;
    case RIL_REQUEST_SMS_ACKNOWLEDGE:
        if (!o_sms || c_wms <= 0)
            break;
        sms_ack((const int *)data, data ? datalen / sizeof(int) : 0, t);
        return;
    case RIL_REQUEST_GET_SMSC_ADDRESS:
        if (!o_sms || c_wms <= 0)
            break;
        smsc_get(t);
        return;
    case RIL_REQUEST_SET_SMSC_ADDRESS:
        if (o_sms && c_wms > 0)
            QLOG("set_smsc: refused: the SMSC is kept on the SIM or in NV and shared with BB10; "
                 "nothing sent to the modem");
        break;
    // Calls (ro.vendor.q20.ril.voice=on and a VOICE client); else REQUEST_NOT_SUPPORTED below.
    case RIL_REQUEST_DIAL:
        if (!o_voice || c_voice <= 0)
            break;
        dial((const RIL_Dial *)data, datalen, t);
        return;
    case RIL_REQUEST_ANSWER:
        if (!o_voice || c_voice <= 0)
            break;
        answer(t);
        return;
    case RIL_REQUEST_HANGUP: {
        if (!o_voice || c_voice <= 0)
            break;
        int id = data && datalen >= sizeof(int) ? ((const int *)data)[0] : -1;
        int rc = call_op(0x0021, id, -1);
        QLOG("hangup: call %d %s", id, rc ? "not ended (refused)" : "ended");
        RIL_onRequestComplete(t, rc ? RIL_E_GENERIC_FAILURE : RIL_E_SUCCESS, NULL, 0);
        return;
    }
    case RIL_REQUEST_HANGUP_WAITING_OR_BACKGROUND:
        if (!o_voice || c_voice <= 0)
            break;
        hangup_waiting_or_background(t);
        return;
    case RIL_REQUEST_HANGUP_FOREGROUND_RESUME_BACKGROUND: {
        // Origination, conversation, call control in progress, alerting. A held call stays held.
        static const uint8_t fg[] = { 1, 3, 4, 5 };
        if (!o_voice || c_voice <= 0)
            break;
        hangup_states("hangup_foreground", fg, sizeof(fg), t);
        return;
    }
    case RIL_REQUEST_LAST_CALL_FAIL_CAUSE:
        if (!o_voice || c_voice <= 0)
            break;
        last_call_fail_cause(t);
        return;
    case RIL_REQUEST_DTMF:
    case RIL_REQUEST_DTMF_START:
    case RIL_REQUEST_DTMF_STOP:
        if (!o_voice || c_voice <= 0)
            break;
        dtmf(request, (const char *)data, t);
        return;
    default:
        break;
    }
    RIL_onRequestComplete(t, RIL_E_REQUEST_NOT_SUPPORTED, NULL, 0);
}

static RIL_RadioState on_state_request(void)
{
    pthread_mutex_lock(&g_mu);
    int ready = g_ready;
    pthread_mutex_unlock(&g_mu);
    return ready ? RADIO_STATE_ON : RADIO_STATE_UNAVAILABLE;
}

static int on_supports(int request)
{
    (void)request;
    return 1;
}

static void on_cancel(RIL_Token t)
{
    (void)t;
}

static const char *get_version(void)
{
    return "q20-ril 1 (QMI over /dev/smdcntl)";
}

static const RIL_RadioFunctions s_functions = {
    RIL_VERSION, on_request, on_state_request, on_supports, on_cancel, get_version,
};

const RIL_RadioFunctions *RIL_Init(const struct RIL_Env *env, int argc, char **argv)
{
    pthread_t p;
    s_env = env;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc)
            o_dev = argv[++i];
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            o_iface = argv[++i];
        else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            i++;
            o_llp = strcmp(argv[i], "ip") == 0 ? LLP_IP : strcmp(argv[i], "keep") == 0 ? LLP_KEEP : LLP_AUTO;
        }
    }
    o_sms = prop_on("ro.vendor.q20.ril.sms");
    o_voice = prop_on("ro.vendor.q20.ril.voice");
    QLOG("init: device %s, interface %s, sms %s, voice %s", o_dev, o_iface, o_sms ? "on" : "off", o_voice ? "on" : "off");
    pthread_create(&p, NULL, starter, NULL);
    pthread_detach(p);
    return &s_functions;
}
