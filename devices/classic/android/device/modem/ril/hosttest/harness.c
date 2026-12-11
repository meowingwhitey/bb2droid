// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// Host harness for libq20-ril: plays libril. It calls RIL_Init with "-d unix:<socket>" (the
// simulated modem of tools/modem-sim/hosttest/fake_modem.py, DeviceModem), waits for the radio to
// come up, sends a fixed list of requests and prints every reply and unsolicited notice on standard
// output, one line each ("RESP <name> e=<errno> ..." / "UNSOL <id>"). The library's own log goes to
// standard error. Never built for the phone.
//
// With Q20_HARNESS_INTERACTIVE set, the fixed list is replaced by commands read from standard input, one
// a line, once the radio is up (the SMS and call tests drive the simulated modem's indications and the
// requests in turn): calls, dial <number> [clir], answer, hangup <id>, hangup_waiting,
// hangup_foreground, last_fail, dtmf <c>, dtmf_start <c>, dtmf_stop, mute, set_mute <n>,
// send_sms <smsc hex or -> <pdu hex>, send_sms_more <smsc or -> <pdu>, ack <1|0> [cause], smsc,
// set_smsc <address>, end. Each command prints its RESP line, then "DONE <command>"; "end" shuts the
// library down and exits.
//
//   harness <socket> [extra RIL_Init arguments]
#define RIL_SHLIB
#include <telephony/ril.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct tok {
    const char *name;
    int request;
    int done;
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static const RIL_RadioFunctions *fn;

static void print_strings(char **p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        printf(" [%zu]=%s", i, p[i] ? p[i] : "(null)");
}

static void on_complete(RIL_Token t, RIL_Errno e, void *r, size_t len)
{
    struct tok *k = (struct tok *)t;
    pthread_mutex_lock(&mu);
    printf("RESP %s e=%d len=%zu", k->name, e, len);
    if ((k->request == RIL_REQUEST_SEND_SMS || k->request == RIL_REQUEST_SEND_SMS_EXPECT_MORE) && r &&
        len == sizeof(RIL_SMS_Response))
        printf(" ref=%d code=%d", ((RIL_SMS_Response *)r)->messageRef, ((RIL_SMS_Response *)r)->errorCode);
    if (e == RIL_E_SUCCESS && r) {
        switch (k->request) {
        case RIL_REQUEST_BASEBAND_VERSION:
        case RIL_REQUEST_GET_IMEI:
        case RIL_REQUEST_GET_IMEISV:
        case RIL_REQUEST_GET_IMSI:
            printf(" value=%s", (char *)r);
            break;
        case RIL_REQUEST_DEVICE_IDENTITY:
        case RIL_REQUEST_VOICE_REGISTRATION_STATE:
        case RIL_REQUEST_DATA_REGISTRATION_STATE:
        case RIL_REQUEST_OPERATOR:
            print_strings((char **)r, len / sizeof(char *));
            break;
        case RIL_REQUEST_GET_SIM_STATUS: {
            RIL_CardStatus_v6 *c = r;
            printf(" card=%d upin=%d gsm=%d cdma=%d ims=%d apps=%d", c->card_state, c->universal_pin_state,
                   c->gsm_umts_subscription_app_index, c->cdma_subscription_app_index, c->ims_subscription_app_index,
                   c->num_applications);
            for (int i = 0; i < c->num_applications; i++)
                printf(" app%d=type:%d,state:%d,perso:%d,pin1:%d,pin2:%d,aid:%s", i, c->applications[i].app_type,
                       c->applications[i].app_state, c->applications[i].perso_substate, c->applications[i].pin1,
                       c->applications[i].pin2, c->applications[i].aid_ptr ? c->applications[i].aid_ptr : "(null)");
            break;
        }
        case RIL_REQUEST_SIM_IO: {
            RIL_SIM_IO_Response *s = r;
            printf(" sw=%02x%02x data=%s", s->sw1, s->sw2, s->simResponse ? s->simResponse : "(null)");
            break;
        }
        case RIL_REQUEST_SIGNAL_STRENGTH: {
            RIL_SignalStrength_v10 *s = r;
            printf(" gw=%d lte=%d,%d,%d,%d cdma=%d", s->GW_SignalStrength.signalStrength,
                   s->LTE_SignalStrength.signalStrength, s->LTE_SignalStrength.rsrp, s->LTE_SignalStrength.rsrq,
                   s->LTE_SignalStrength.rssnr, s->CDMA_SignalStrength.dbm);
            break;
        }
        case RIL_REQUEST_SETUP_DATA_CALL:
        case RIL_REQUEST_DATA_CALL_LIST: {
            RIL_Data_Call_Response_v11 *d = r;
            for (size_t i = 0; i < len / sizeof(*d); i++)
                printf(" status=%d retry=%d cid=%d active=%d type=%s ifname=%s addresses=%s dnses=%s gateways=%s mtu=%d",
                       d[i].status, d[i].suggestedRetryTime, d[i].cid, d[i].active, d[i].type, d[i].ifname,
                       d[i].addresses, d[i].dnses, d[i].gateways, d[i].mtu);
            break;
        }
        case RIL_REQUEST_QUERY_NETWORK_SELECTION_MODE:
        case RIL_REQUEST_QUERY_FACILITY_LOCK:
        case RIL_REQUEST_GET_PREFERRED_NETWORK_TYPE:
        case RIL_REQUEST_VOICE_RADIO_TECH:
        case RIL_REQUEST_GET_MUTE:
            printf(" int=%d", *(int *)r);
            break;
        case RIL_REQUEST_GET_SMSC_ADDRESS:
            printf(" value=%s", (char *)r);
            break;
        case RIL_REQUEST_LAST_CALL_FAIL_CAUSE: {
            RIL_LastCallFailCauseInfo *c = r;
            printf(" cause=%d vendor=%s", c->cause_code, c->vendor_cause ? c->vendor_cause : "(null)");
            break;
        }
        case RIL_REQUEST_GET_CURRENT_CALLS: {
            RIL_Call **c = r;
            for (size_t i = 0; i < len / sizeof(RIL_Call *); i++)
                printf(" call=index:%d,state:%d,mt:%d,mpty:%d,voice:%d,als:%d,toa:%d,pres:%d,number:%s", c[i]->index,
                       c[i]->state, c[i]->isMT, c[i]->isMpty, c[i]->isVoice, c[i]->als, c[i]->toa,
                       c[i]->numberPresentation, c[i]->number ? c[i]->number : "(null)");
            break;
        }
        default:
            break;
        }
    }
    printf("\n");
    fflush(stdout);
    k->done = 1;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
}

static void on_unsol(int id, const void *data, size_t len)
{
    pthread_mutex_lock(&mu);
    printf("UNSOL %d len=%zu", id, len);
    if (id == RIL_UNSOL_SIGNAL_STRENGTH && data && len == sizeof(RIL_SignalStrength_v10))
        printf(" lte_rsrp=%d", ((const RIL_SignalStrength_v10 *)data)->LTE_SignalStrength.rsrp);
    if ((id == RIL_UNSOL_RESPONSE_NEW_SMS || id == RIL_UNSOL_RESPONSE_NEW_SMS_STATUS_REPORT) && data)
        printf(" pdu=%.*s", (int)len, (const char *)data);   // libril: the hex digits, no terminator counted
    printf("\n");
    fflush(stdout);
    pthread_mutex_unlock(&mu);
}

static void on_timed(RIL_TimedCallback cb, void *p, const struct timeval *tv)
{
    (void)cb;
    (void)p;
    (void)tv;
}

static void on_ack(RIL_Token t) { (void)t; }

static const struct RIL_Env env = { on_complete, on_unsol, on_timed, on_ack };

struct concurrent {
    const char *name;
    char **args;
};

static void req(const char *name, int request, void *data, size_t len);

static void *setup_thread(void *arg)
{
    struct concurrent *c = arg;
    req(c->name, RIL_REQUEST_SETUP_DATA_CALL, c->args, 7 * sizeof(char *));
    return NULL;
}

static void req(const char *name, int request, void *data, size_t len)
{
    struct tok k = { name, request, 0 };
    fn->onRequest(request, data, len, &k);
    pthread_mutex_lock(&mu);
    while (!k.done)
        pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
}

// The SMS and call tests: one command a line from standard input (see the top of this file).
static void interactive(void)
{
    char line[1024];
    printf("READY\n");
    fflush(stdout);
    while (fgets(line, sizeof(line), stdin)) {
        char cmd[32] = "", a[512] = "", b[512] = "";
        line[strcspn(line, "\r\n")] = 0;
        int n = sscanf(line, "%31s %511s %511s", cmd, a, b);
        if (n < 1)
            continue;
        if (strcmp(cmd, "calls") == 0) {
            req("current_calls", RIL_REQUEST_GET_CURRENT_CALLS, NULL, 0);
        } else if (strcmp(cmd, "dial") == 0) {
            RIL_Dial d = { a, n >= 3 ? atoi(b) : 0, NULL };
            req("dial", RIL_REQUEST_DIAL, &d, sizeof(d));
        } else if (strcmp(cmd, "answer") == 0) {
            req("answer", RIL_REQUEST_ANSWER, NULL, 0);
        } else if (strcmp(cmd, "hangup") == 0) {
            int id = atoi(a);
            req("hangup", RIL_REQUEST_HANGUP, &id, sizeof(id));
        } else if (strcmp(cmd, "hangup_waiting") == 0) {
            req("hangup_waiting", RIL_REQUEST_HANGUP_WAITING_OR_BACKGROUND, NULL, 0);
        } else if (strcmp(cmd, "hangup_foreground") == 0) {
            req("hangup_foreground", RIL_REQUEST_HANGUP_FOREGROUND_RESUME_BACKGROUND, NULL, 0);
        } else if (strcmp(cmd, "last_fail") == 0) {
            req("last_fail", RIL_REQUEST_LAST_CALL_FAIL_CAUSE, NULL, 0);
        } else if (strcmp(cmd, "dtmf") == 0) {
            req("dtmf", RIL_REQUEST_DTMF, a, sizeof(char *));
        } else if (strcmp(cmd, "dtmf_start") == 0) {
            req("dtmf_start", RIL_REQUEST_DTMF_START, a, sizeof(char *));
        } else if (strcmp(cmd, "dtmf_stop") == 0) {
            req("dtmf_stop", RIL_REQUEST_DTMF_STOP, NULL, 0);
        } else if (strcmp(cmd, "mute") == 0) {
            req("mute", RIL_REQUEST_GET_MUTE, NULL, 0);
        } else if (strcmp(cmd, "set_mute") == 0) {
            int on = atoi(a);
            req("set_mute", RIL_REQUEST_SET_MUTE, &on, sizeof(on));
        } else if (strcmp(cmd, "send_sms") == 0 || strcmp(cmd, "send_sms_more") == 0) {
            char *sms[2] = { strcmp(a, "-") == 0 ? NULL : a, b };
            int more = strcmp(cmd, "send_sms_more") == 0;
            req(more ? "send_sms_more" : "send_sms", more ? RIL_REQUEST_SEND_SMS_EXPECT_MORE : RIL_REQUEST_SEND_SMS,
                sms, sizeof(sms));
        } else if (strcmp(cmd, "ack") == 0) {
            int ack[2] = { atoi(a), n >= 3 ? atoi(b) : 0 };
            req("ack", RIL_REQUEST_SMS_ACKNOWLEDGE, ack, sizeof(ack));
        } else if (strcmp(cmd, "smsc") == 0) {
            req("smsc", RIL_REQUEST_GET_SMSC_ADDRESS, NULL, 0);
        } else if (strcmp(cmd, "set_smsc") == 0) {
            req("set_smsc", RIL_REQUEST_SET_SMSC_ADDRESS, a, sizeof(char *));
        } else if (strcmp(cmd, "end") == 0) {
            req("shutdown", RIL_REQUEST_SHUTDOWN, NULL, 0);
            break;
        } else {
            printf("UNKNOWN %s\n", cmd);
        }
        printf("DONE %s\n", cmd);
        fflush(stdout);
    }
    printf("END\n");
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}

int main(int argc, char **argv)
{
    char dev[256];
    char *args[16];
    int n = 0;
    if (argc < 2)
        return 2;
    snprintf(dev, sizeof(dev), "unix:%s", argv[1]);
    args[n++] = (char *)"-d";
    args[n++] = dev;
    for (int i = 2; i < argc && n < 15; i++)
        args[n++] = argv[i];
    fn = RIL_Init(&env, n, args);
    printf("INIT version=%d ril=%s\n", fn->version, fn->getVersion());
    req("radio_power_before_ready", RIL_REQUEST_BASEBAND_VERSION, NULL, 0);
    printf("STATE_AT_START %d\n", fn->onStateRequest());
    // Q20_HARNESS_WAIT_MS: how long to wait for the radio (default 15 s).
    const char *w = getenv("Q20_HARNESS_WAIT_MS");
    int waits = w ? atoi(w) / 50 : 300;
    for (int i = 0; i < waits && fn->onStateRequest() != RADIO_STATE_ON; i++)
        usleep(50000);
    printf("STATE %d\n", fn->onStateRequest());
    fflush(stdout);
    if (getenv("Q20_HARNESS_INTERACTIVE"))
        interactive();

    int on = 1, off = 0;
    req("radio_power", RIL_REQUEST_RADIO_POWER, &on, sizeof(on));
    req("radio_power_off", RIL_REQUEST_RADIO_POWER, &off, sizeof(off));
    printf("STATE_AFTER_POWER_OFF %d\n", fn->onStateRequest());
    req("baseband", RIL_REQUEST_BASEBAND_VERSION, NULL, 0);
    req("imei", RIL_REQUEST_GET_IMEI, NULL, 0);
    req("identity", RIL_REQUEST_DEVICE_IDENTITY, NULL, 0);
    req("sim_status", RIL_REQUEST_GET_SIM_STATUS, NULL, 0);
    char *aid = NULL;
    req("imsi", RIL_REQUEST_GET_IMSI, &aid, sizeof(aid));
    RIL_SIM_IO_v6 io;
    memset(&io, 0, sizeof(io));
    io.command = 192;
    io.fileid = 0x2FE2;
    io.path = (char *)"3F00";
    io.p3 = 15;
    req("sim_io_iccid_attributes", RIL_REQUEST_SIM_IO, &io, sizeof(io));
    io.command = 176;
    io.p3 = 10;
    req("sim_io_iccid_read", RIL_REQUEST_SIM_IO, &io, sizeof(io));
    io.command = 192;
    io.fileid = 0x6F40;
    io.path = (char *)"3F007FFF";
    req("sim_io_msisdn_attributes", RIL_REQUEST_SIM_IO, &io, sizeof(io));
    io.command = 178;
    io.p1 = 1;
    io.p2 = 4;
    io.p3 = 28;
    req("sim_io_msisdn_record", RIL_REQUEST_SIM_IO, &io, sizeof(io));
    io.command = 176;
    io.fileid = 0x6F46;
    io.p1 = io.p2 = 0;
    io.p3 = 17;
    req("sim_io_missing_file", RIL_REQUEST_SIM_IO, &io, sizeof(io));
    io.command = 214;
    io.data = (char *)"00";
    req("sim_io_update_refused", RIL_REQUEST_SIM_IO, &io, sizeof(io));
    req("signal", RIL_REQUEST_SIGNAL_STRENGTH, NULL, 0);
    req("voice_reg", RIL_REQUEST_VOICE_REGISTRATION_STATE, NULL, 0);
    req("data_reg", RIL_REQUEST_DATA_REGISTRATION_STATE, NULL, 0);
    req("operator", RIL_REQUEST_OPERATOR, NULL, 0);
    req("selection_mode", RIL_REQUEST_QUERY_NETWORK_SELECTION_MODE, NULL, 0);
    char *fac[4] = { (char *)"SC", (char *)"", (char *)"7", NULL };
    req("facility_sc", RIL_REQUEST_QUERY_FACILITY_LOCK, fac, sizeof(fac));
    req("preferred_network", RIL_REQUEST_GET_PREFERRED_NETWORK_TYPE, NULL, 0);
    int pref = 0;
    req("set_preferred_network", RIL_REQUEST_SET_PREFERRED_NETWORK_TYPE, &pref, sizeof(pref));
    req("initial_attach_apn", RIL_REQUEST_SET_INITIAL_ATTACH_APN, NULL, 0);
    char *setup[7] = { (char *)"16", (char *)"0", (char *)"internet.example", (char *)"", (char *)"", (char *)"0",
                       (char *)"IPV4V6" };
    req("setup_data_call", RIL_REQUEST_SETUP_DATA_CALL, setup, sizeof(setup));
    req("data_call_list", RIL_REQUEST_DATA_CALL_LIST, NULL, 0);
    req("setup_data_call_again", RIL_REQUEST_SETUP_DATA_CALL, setup, sizeof(setup));
    char *other[7] = { (char *)"16", (char *)"1", (char *)"other.example", (char *)"", (char *)"", (char *)"0",
                       (char *)"IP" };
    req("setup_data_call_other_apn", RIL_REQUEST_SETUP_DATA_CALL, other, sizeof(other));
    char *deact[2] = { (char *)"1", (char *)"0" };
    req("deactivate", RIL_REQUEST_DEACTIVATE_DATA_CALL, deact, sizeof(deact));
    req("data_call_list_after", RIL_REQUEST_DATA_CALL_LIST, NULL, 0);
    // Q20_HARNESS_RELEASE: the library's properties file (Q20_RIL_PROPS); "setprop vendor.q20.ril.data on"
    // happens here, between the first setups and the concurrent ones.
    const char *release = getenv("Q20_HARNESS_RELEASE");
    if (release) {
        FILE *f = fopen(release, "a");
        if (f) {
            fputs("vendor.q20.ril.data=on\n", f);
            fclose(f);
        }
        fprintf(stderr, "HARNESS data released\n");
        fflush(stderr);
    }
    // Two setups at the same time (libril calls from several binder threads): one call only.
    struct concurrent ca = { "setup_concurrent_a", setup }, cb = { "setup_concurrent_b", setup };
    pthread_t ta, tb;
    pthread_create(&ta, NULL, setup_thread, &ca);
    pthread_create(&tb, NULL, setup_thread, &cb);
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
    req("deactivate_concurrent", RIL_REQUEST_DEACTIVATE_DATA_CALL, deact, sizeof(deact));
    static char long_apn[121];
    memset(long_apn, 'a', 120);
    char *too_long[7] = { (char *)"16", (char *)"0", long_apn, (char *)"", (char *)"", (char *)"0", (char *)"IP" };
    req("setup_long_apn", RIL_REQUEST_SETUP_DATA_CALL, too_long, sizeof(too_long));
    char *sms[2] = { NULL, (char *)"0001000a8121436587090000" };
    req("send_sms", RIL_REQUEST_SEND_SMS, sms, sizeof(sms));
    RIL_Dial d = { (char *)"0123456789", 0, NULL };
    req("dial", RIL_REQUEST_DIAL, &d, sizeof(d));
    req("current_calls", RIL_REQUEST_GET_CURRENT_CALLS, NULL, 0);
    req("unknown_request", RIL_REQUEST_SET_BAND_MODE, NULL, 0);
    req("setup_before_shutdown", RIL_REQUEST_SETUP_DATA_CALL, setup, sizeof(setup));
    req("shutdown", RIL_REQUEST_SHUTDOWN, NULL, 0);
    printf("STATE_AFTER_SHUTDOWN %d\n", fn->onStateRequest());
    req("baseband_after_shutdown", RIL_REQUEST_BASEBAND_VERSION, NULL, 0);
    printf("END\n");
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}
