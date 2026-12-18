// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// imsd: stays registered with IMS until it is told to stop, places and takes voice calls, and is
// driven over a Unix stream socket. It is built around ims-call.c (that file's main under another
// name, as hosttest/media_test.c is): the registration, the REGISTER again before it ends, the reg
// event, the call a number starts, RTP, the codecs and the sound card are that file's. Here:
//
//   1. The registration, for as long as the program runs. It is given up and made again from the
//      start (new ports, new SAs) when the REGISTER again is refused or not answered, when a
//      NOTIFY of the reg event says "terminated", when the settings file no longer says STATE=up
//      with the address in use, or (on the phone) when the interface no longer has that address.
//      Between tries it waits: -B seconds, doubled after each failure, at most 900. The IMS data
//      call is not this program's: while the settings file does not say up, nothing is tried.
//   2. The control socket (-u PATH, mode 0660, -O and -G owner and group): lines of words and
//      key=value, one command each; every command gets one answer line; what happens is told to
//      every client as an event line. README.md has the whole list ("imsd: the daemon"); it is
//      the contract with the Android side.
//   3. Calls that come in: the INVITE on the protected server port (UDP or TCP) is checked,
//      answered 100 and 180 (reliably when it requires 100rel), or, when it asks for the QoS
//      preconditions of RFC 3312, 183 with the SDP answer sent reliably (RFC 3262), PRACK, the
//      UPDATE that says the other side's resources are there, and then 180. AMR-WB is taken
//      before AMR, in the payload format offered. "answer": 200, sent again until the ACK.
//      CANCEL: 200 and 487. "reject": 603, or 486 with "busy". Another INVITE meanwhile: 486.
//   4. One call at a time. Numbers of the emergency list (-E) are refused, so that the Android
//      side places them over the circuit-switched network.
//   5. The sound card is opened when a call is answered and closed when it ends (ims-audio.h);
//      "audio output=" changes between the earpiece and the loudspeaker, "volume level=" the
//      digital volume of the output in use.
//
// Output: "IMSD <step> key=value ...", as ims-call's. A number, a name or an address never is
// in it: they are on the control socket only. -x COMMAND makes the program a client of a running
// imsd: it sends the one command and prints what the socket says ("IMSD < ..."), with the value
// of every number= as '#'.
//
// Host build: -DIMS_REG_HOST, as ims-call (hosttest/test_imsd.py).

#define OUT_PREFIX "IMSD "
#define main ims_call_main
#include "ims-call.c"
#undef main

#include <sys/stat.h>

#define OUTPUT "out" "put"

enum { RG_UNREGISTERED, RG_REGISTERING, RG_REGISTERED };
static const char *const RG_WORDS[] = { "unregistered", "registering", "registered" };
enum { ST_NONE, ST_SETUP, ST_DIALING, ST_ALERTING, ST_INCOMING, ST_ACTIVE, ST_HELD };
static const char *const ST_WORDS[] = { "none", "setup", "dialing", "alerting", "incoming", "active", "held" };

static struct {
    const char *path, *emergency, *client_cmd, *init_name;
    long uid, gid;
    u32 backoff_s, client_wait, media_s;
    int reg, want_reg, packets, far_answer, quiet_count;
    u32 quiet_since, quiet_seen, sa_at;
    int sa_n;
    const char *reg_reason, *lost, *hint;
    // the one call
    u32 id, next_id;
    int state, mt, restricted, user_end, cancel_wanted, hold_want;
    char number[72];
    int level[3]; // by output; -1: as the settings file has it
    struct timer env_check;
    int env_bad, top_io;
} DS = { .path = "/data/local/modem/imsd.sock", .emergency = "112,911,119,110,999,000,08,118", .uid = -1, .gid = -1,
         .backoff_s = 5, .client_wait = 3, .reg_reason = "starting", .hold_want = -1, .want_reg = 1 };

// ---------------------------------------------------------------------------------------------
// The control socket

#define CLIENTS 8
#define LINE_MAX_OCTETS 512

static struct client {
    int fd;
    size_t n;
    char buf[LINE_MAX_OCTETS + 3];
} cl[CLIENTS];
static int ctl_lis = -1;
static char line[1200];
static struct tb lb;

static void ctl_drop(int i)
{
    close_fd(&cl[i].fd);
    wipe(cl[i].buf, sizeof(cl[i].buf));
    cl[i].n = 0;
}

static void l_begin(const char *word)
{
    tb_init(&lb, line, sizeof(line) - 1u);
    tb_s(&lb, word);
}

static void l_s(const char *k, const char *v)
{
    tb_s(&lb, " ");
    tb_s(&lb, k);
    tb_s(&lb, "=");
    tb_s(&lb, v);
}

static void l_u(const char *k, u32 v)
{
    tb_s(&lb, " ");
    tb_s(&lb, k);
    tb_s(&lb, "=");
    tb_u(&lb, v);
}

// A value that came from the network: letters, digits and "+*#._-" as they are, every other
// octet as %XX.
static void l_val(const char *k, const char *v)
{
    static const char HEX[] = "0123456789ABCDEF";
    tb_s(&lb, " ");
    tb_s(&lb, k);
    tb_s(&lb, "=");
    for (; *v; v++) {
        char c = *v, e[3] = { '%', HEX[((u8)c) >> 4], HEX[((u8)c) & 15u] };
        if ((lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9') || (c && strchr("+*#._-", c)))
            tb_mem(&lb, &c, 1);
        else
            tb_mem(&lb, e, 3);
    }
}

// The line to one client, or to all (-1). A client that does not take it at once is dropped.
static void l_send(int to)
{
    if (!lb.over) {
        line[lb.n] = '\n';
        for (int i = 0; i < CLIENTS; i++) {
            if (cl[i].fd < 0 || (to >= 0 && to != i))
                continue;
            ssize_t r = send(cl[i].fd, line, lb.n + 1u, MSG_DONTWAIT
#ifdef MSG_NOSIGNAL
                                                            | MSG_NOSIGNAL
#endif
            );
            if (r != (ssize_t)(lb.n + 1u))
                ctl_drop(i);
        }
    }
    wipe(line, sizeof(line));
}

static const char *output_word(void) { return AC.output == 2 ? "speaker" : "earpiece"; }

static void ev_registration(int to)
{
    l_begin("registration");
    l_s("state", RG_WORDS[DS.reg]);
    l_s("reason", DS.reg_reason);
    l_u("expires", DS.reg == RG_REGISTERED ? granted_expires : 0);
    l_send(to);
}

static void ev_audio(int to)
{
    l_begin("audio");
    l_s(OUTPUT, output_word());
    if (DS.level[AC.output] < 0)
        l_s("volume", "unset");
    else
        l_u("volume", (u32)DS.level[AC.output]);
    l_s("mute", tx_mute ? "on" : "off");
    l_send(to);
}

static void ev_call_as(int to, const char *state, const char *cause, int status)
{
    l_begin("call");
    l_u("id", DS.id);
    l_s("state", state);
    l_s("direction", DS.mt ? "mt" : "mo");
    l_val("number", DS.number);
    l_s("presentation", DS.restricted ? "restricted" : DS.number[0] ? "allowed" : "unknown");
    l_s("cause", cause);
    l_u("sip_status", (u32)status);
    l_s("remote_hold", remote_dir == 1 || remote_dir == 3 ? "on" : "off");
    l_s("codec", !media_ok ? "none" : N.wb ? "amr-wb" : "amr");
    l_send(to);
    if (to < 0) {
        o_begin("call_state");
        o_kv_u("id", DS.id);
        o_kv_s("state", state);
        o_kv_s("direction", DS.mt ? "mt" : "mo");
        o_kv_s("cause", cause);
        o_kv_u("sip_status", (u32)status);
        o_end();
    }
}

static void ev_call(int to) { ev_call_as(to, ST_WORDS[DS.state], "none", 0); }

static void ev_error(const char *reason, int status)
{
    l_begin("error");
    if (DS.state != ST_NONE)
        l_u("id", DS.id);
    l_s("reason", reason);
    l_u("sip_status", (u32)status);
    l_send(-1);
    o_begin("error");
    o_kv_s("reason", reason);
    o_kv_u("sip_status", (u32)status);
    o_end();
}

static int env_peek(u32 ip);

// Everything a client needs to know after it connects or asks "status".
static void snapshot(int to)
{
    ev_registration(to);
    l_begin("datacall");
    l_s("state", env_peek(0) > 0 ? "up" : "down");
    l_send(to);
    l_begin("emergency");
    l_s("numbers", DS.emergency[0] ? DS.emergency : "none");
    l_send(to);
    if (DS.state > ST_SETUP)
        ev_call(to);
    ev_audio(to);
}

static void reg_set(int state, const char *reason)
{
    if (DS.reg == state && str_eq(DS.reg_reason, reason))
        return;
    DS.reg = state;
    DS.reg_reason = reason;
    o_begin("registration");
    o_kv_s("state", RG_WORDS[state]);
    o_kv_s("reason", reason);
    o_end();
    ev_registration(-1);
}

static int ctl_path_ok(const char *p)
{
    struct sockaddr_un a;
    if (p[0] != '/' || strlen(p) >= sizeof(a.sun_path) || strstr(p, "/../"))
        return 0;
#ifdef IMS_REG_HOST
    return 1;
#else
    return !strncmp(p, "/dev/socket/", 12) || !strncmp(p, "/data/local/modem/", 18);
#endif
}

// The peer of a connection is root, this program's own user, or the user of -O.
static int peer_ok(int fd)
{
    long uid = -1;
#if defined(__linux__)
    struct {
        int pid;
        unsigned uid, gid;
    } c;
    socklen_t l = sizeof(c);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &l) == 0 && l == sizeof(c))
        uid = (long)c.uid;
#elif defined(__APPLE__)
    uid_t u;
    gid_t g;
    if (getpeereid(fd, &u, &g) == 0)
        uid = (long)u;
#endif
    return uid == 0 || uid == (long)geteuid() || (DS.uid >= 0 && uid == DS.uid);
}

static int ctl_open(void)
{
    struct sockaddr_un a;
    struct stat st;
    if (DS.init_name) { // a socket init made and bound: its descriptor is in the environment
        extern char **environ;
        char key[80];
        struct tb b;
        u32 v = 0;
        int type = 0;
        socklen_t tl = sizeof(type);
        tb_init(&b, key, sizeof(key));
        tb_s(&b, "ANDROID_SOCKET_");
        tb_s(&b, DS.init_name);
        tb_s(&b, "=");
        for (char **e = environ; e && *e; e++)
            if (!b.over && !strncmp(*e, key, b.n) && parse_u32z(*e + b.n, &v) && v > 2u && v < 1024u) {
                int fd = (int)v;
                if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &tl) < 0 || (listen(fd, 4) < 0 && errno != EINVAL))
                    return -1;
                DS.packets = type == SOCK_SEQPACKET;
                set_cloexec(fd);
                fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
                ctl_lis = fd;
                return 0;
            }
        return -1;
    }
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, DS.path, strlen(DS.path));
    if (lstat(DS.path, &st) == 0) { // a socket an earlier run left is replaced; anything else stays
        if (!S_ISSOCK(st.st_mode))
            return -1;
        unlink(DS.path);
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    set_cloexec(fd);
    mode_t old = umask(0177);
    int r = bind(fd, (struct sockaddr *)&a, sizeof(a));
    umask(old);
    if (r < 0 || ((DS.uid >= 0 || DS.gid >= 0) && chown(DS.path, (uid_t)DS.uid, (gid_t)DS.gid) < 0) ||
        chmod(DS.path, 0660) < 0 || listen(fd, 4) < 0) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    ctl_lis = fd;
    return 0;
}

static void ctl_accept(void)
{
    int fd = accept(ctl_lis, 0, 0);
    if (fd < 0)
        return;
    set_cloexec(fd);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    if (!peer_ok(fd)) {
        o_begin("control");
        o_kv_s("client", "refused_other_user");
        o_end();
        close(fd);
        return;
    }
    for (int i = 0; i < CLIENTS; i++)
        if (cl[i].fd < 0) {
            cl[i].fd = fd;
            cl[i].n = 0;
            o_begin("control");
            o_kv_s("client", "connected");
            o_kv_u("slot", (u32)i);
            o_end();
            snapshot(i);
            return;
        }
    close(fd);
}

// ---------------------------------------------------------------------------------------------
// The sound card's two outputs and the volume

#define LEVEL_MAX 7u
#define VOLUME_TOP 84u // 0 dB, the limit of mixer_paths.xml for RX1 and RX5 Digital Volume
#define VOLUME_STEP 4u

static int volume_index(int output)
{
    static const char END[] = "Digital Volume";
    for (u32 i = 0; i < AC.nset; i++) {
        size_t n = strlen(AC.set[i].name);
        if (!AC.set[i].capture && AC.set[i].output == output && n >= sizeof(END) - 1u &&
            str_eq(AC.set[i].name + n - (sizeof(END) - 1u), END))
            return (int)i;
    }
    return -1;
}

static int output_known(int output)
{
    for (u32 i = 0; i < AC.nset; i++)
        if (AC.set[i].output == output)
            return 1;
    return 0;
}

static void volume_apply(int output)
{
    int i = volume_index(output);
    if (i >= 0 && DS.level[output] >= 0)
        au_ctl_number((u32)i, VOLUME_TOP - VOLUME_STEP * (LEVEL_MAX - (u32)DS.level[output]));
}

// The built-in list (no control in a settings file): its controls after the first are the
// earpiece's, and the loudspeaker's path of mixer_paths.xml is added (RX1 -> RX5 -> LINEOUT2 and,
// inverted, LINEOUT4). A settings file names its own: earpiece_control=, speaker_control=.
static void outputs_init(void)
{
    static const char *const SPEAKER[] = { "RX5 MIX1 INP1=RX1", "RX6 DSM MUX=DSM_INV", "RX5 Digital Volume=74",
                                           "LINEOUT2 Volume=6", "LINEOUT4 Volume=6" };
    DS.level[1] = DS.level[2] = -1;
    if (AC.own_sets)
        return;
    for (u32 i = 1; i < AC.nset; i++)
        if (!AC.set[i].capture)
            AC.set[i].output = 1;
    for (u32 i = 0; i < COUNT(SPEAKER); i++)
        if (!au_add(SPEAKER[i], strlen(SPEAKER[i]), 0))
            AC.set[AC.nset - 1u].output = 2;
    DS.level[1] = 7; // 84: what the other side was heard well with on the earpiece
    DS.level[2] = 5;
    volume_apply(1);
    volume_apply(2);
}

// ---------------------------------------------------------------------------------------------
// The call's end, and the state between two calls

static void mt_clear(void);
static int mt_stage_final(void);

static void call_reset(void)
{
    media_stop();
    au_reset();
    close_fd(&R.rec_fd);
    close_fd(&R.fd);
    close_fd(&R.fd_rtcp);
    memset(&R, 0, sizeof(R));
    R.fd = R.fd_rtcp = R.rec_fd = -1;
    R.cmr = 15;
    memset(&N, 0, sizeof(N));
    wipe(&DT, sizeof(DT));
    for (int kind = K_INVITE; kind < K_COUNT; kind++)
        wipe(&tx[kind], sizeof(tx[kind]));
    cs = CS_IDLE;
    answered = media_ok = reinvite = has_rseq = 0;
    peer_update = 1;
    last_rseq = se_s = 0;
    ack_len = 0;
    end_by = END_NONE;
    end_code = 0;
    hold_local = remote_dir = tx_mute = hops_fixed = 0;
    tm_invite.on = tm_cancel.on = tm_end.on = tm_give_up.on = tm_se.on = 0;
    wipe(number, sizeof(number));
    wipe(ruri, sizeof(ruri));
    wipe(&call, sizeof(call));
    wipe(ack_msg, sizeof(ack_msg));
    wipe(sdp, sizeof(sdp));
    if (!mt_stage_final())
        mt_clear();
    wipe(DS.number, sizeof(DS.number));
    DS.state = ST_NONE;
    DS.mt = DS.restricted = DS.user_end = DS.cancel_wanted = DS.far_answer = DS.quiet_count = 0;
    DS.hold_want = -1;
    DS.hint = 0;
}

static void call_ended(const char *cause, int status)
{
    if (answered || R.recv || R.sent)
        rtp_report();
    if (DS.state != ST_NONE)
        ev_call_as(-1, "ended", cause, status);
    call_reset();
    ev_audio(-1); // mute is off again
}

// The common code has ended the call (CS_DONE): why, as a word for the client.
static void call_done(void)
{
    const char *cause = "failed";
    int status = end_by == END_REJECTED || end_by == END_NO_ANSWER ? end_code : 0;
    if (DS.hint)
        cause = DS.hint;
    else if (end_by == END_REMOTE_BYE)
        cause = "remote_hangup";
    else if (end_by == END_LOCAL_BYE)
        cause = DS.user_end || media_ok ? "local_hangup" : "media_failed";
    else if (end_by == END_NO_ANSWER) // "timeout": nothing came from the other side at all
        cause = DS.user_end ? "local_hangup" : DS.far_answer ? "no_answer" : "timeout";
    else if (end_by == END_REJECTED)
        cause = status == 487 && DS.user_end ? "local_hangup" : status == 486 || status == 600 ? "busy"
                : status == 603 ? "declined" : status == 404 || status == 484 || status == 604 ? "not_found"
                : status == 480 || status == 408 ? "unavailable" : status == 403 ? "forbidden" : "rejected";
    call_ended(cause, status);
}

static void media_begin(u32 now)
{
    R.sending = 1;
    sound_start(now);
    arm(&R.next, now);
    arm(&R.rtcp_next, now + 2000u);
}

// ---------------------------------------------------------------------------------------------
// A call that comes in (RFC 3261 13.3, RFC 3262, RFC 3312)

enum { MS_NONE, MS_PROGRESS, MS_QOS, MS_RINGING, MS_ANSWERED, MS_FINAL };
// MS_PROGRESS: the 183 with the SDP answer has left, its PRACK has not come. MS_QOS: the PRACK
// came, the other side's resources are not there yet (its UPDATE will say so). MS_RINGING: 180
// has left, the client decides. MS_ANSWERED: 200 has left, the ACK has not come. MS_FINAL: a
// refusal has left, its ACK has not come (the call itself is over).

#define MT_T1 2000u      // the first wait before an answer is sent again (TS 24.229 7.7: T1 is 2 s here)
#define MT_GIVE_UP 32000u
#define MT_RING_MS 150000u

static struct {
    int stage, conn, udp, precond, e2e, require_rel, answer_sent, offerless, need_remote, prack_wait, answer_wanted;
    int allow_update, se_uas;
    u32 cseq, rseq, se, rtx_ms;
    struct timer rtx, give_up, ring;
    char call_id[128], branch[100];
    char head[4000];
    size_t head_len, last_len;
    char last[6000];
} MT;

static void mt_clear(void) { wipe(&MT, sizeof(MT)); }
static int mt_stage_final(void) { return MT.stage == MS_FINAL; }

static void mt_send(void)
{
    if (!MT.last_len)
        return;
    if (MT.udp) {
        struct sockaddr_storage to;
        socklen_t tl = addr_of(&to, 0, 0, sec.port_s);
        if (sendto(fd_uc, MT.last, MT.last_len, 0, (struct sockaddr *)&to, tl) < 0)
            sip_ignored++;
    } else if (MT.conn > 0 && cn[MT.conn].fd >= 0) {
        if (send_all(cn[MT.conn].fd, MT.last, MT.last_len))
            close_fd(&cn[MT.conn].fd);
    } else {
        out_raw(MT.last, MT.last_len); // the connection the INVITE came on is gone: this side's own
    }
}

static void mt_reply(int code, const char *phrase, const char *extra, const char *body)
{
    struct tb b;
    tb_init(&b, MT.last, sizeof(MT.last));
    tb_s(&b, "SIP/2.0 ");
    tb_u(&b, (u32)code);
    tb_s(&b, " ");
    tb_s(&b, phrase);
    tb_s(&b, "\r\n");
    tb_mem(&b, MT.head, MT.head_len);
    if (extra)
        tb_s(&b, extra);
    if (pani[0]) {
        tb_s(&b, "P-Access-Network-Info: ");
        tb_s(&b, pani);
        tb_s(&b, "\r\n");
    }
    if (body)
        tb_s(&b, "Content-Type: application/sdp\r\n");
    tb_s(&b, "Content-Length: ");
    tb_u(&b, body ? (u32)strlen(body) : 0);
    tb_s(&b, "\r\n\r\n");
    if (body)
        tb_s(&b, body);
    MT.last_len = b.over ? 0 : b.n;
    mt_send();
    o_begin("incoming");
    o_kv_u("answered", (u32)code);
    o_kv_yes("sdp", body != 0);
    o_kv_yes("sent", MT.last_len != 0);
    o_end();
}

// Contact, Allow and Supported of the answers that make the dialog, and more lines after them.
static const char *mt_extra(const char *more1, const char *more2)
{
    static char extra[900];
    struct tb b;
    tb_init(&b, extra, sizeof(extra));
    tb_contact(&b);
    tb_s(&b, ALLOW_HDR "Supported: timer, 100rel\r\n");
    if (more1)
        tb_s(&b, more1);
    if (more2)
        tb_s(&b, more2);
    return b.over ? 0 : extra;
}

// The precondition lines of an offer (RFC 3312 5): the other side's own state ("local" in what
// it writes, or the end-to-end state) and how strongly each side's is wanted.
struct qos {
    int present, e2e, met;
    char curr[12], want_theirs[12], want_ours[12];
};

static int qos_word(const char *s, size_t n, const char *const *words, char *out)
{
    for (int i = 0; words[i]; i++)
        if (n == strlen(words[i]) && !memcmp(s, words[i], n)) {
            memcpy(out, words[i], n + 1u);
            return 1;
        }
    return 0;
}

static void qos_read(const char *s, size_t n, struct qos *q)
{
    static const char *const STATE[] = { "none", "send", "recv", "sendrecv", 0 };
    static const char *const STRENGTH[] = { "mandatory", "optional", "none", "failure", "unknown", 0 };
    memset(q, 0, sizeof(*q));
    memcpy(q->curr, "none", 5);
    memcpy(q->want_theirs, "mandatory", 10);
    memcpy(q->want_ours, "mandatory", 10);
    for (size_t i = 0; i < n;) {
        const char *l = s + i, *e = memchr(l, '\n', n - i);
        size_t ll = e ? (size_t)(e - l) : n - i, k, w;
        i += ll + 1u;
        if (ll && l[ll - 1] == '\r')
            ll--;
        int curr = starts(l, ll, "a=curr:qos "), des = starts(l, ll, "a=des:qos ");
        if (!curr && !des)
            continue;
        const char *word[3] = { 0, 0, 0 };
        size_t wl[3] = { 0, 0, 0 };
        for (k = curr ? 11u : 10u, w = 0; k < ll && w < 3u; w++) {
            word[w] = l + k;
            while (k < ll && l[k] != ' ')
                k++;
            wl[w] = (size_t)(l + k - word[w]);
            while (k < ll && l[k] == ' ')
                k++;
        }
        q->present = 1;
        if (curr && w >= 2u) { // a=curr:qos <local|remote|e2e> <state>
            int e2e = wl[0] == 3u && !memcmp(word[0], "e2e", 3);
            if (e2e)
                q->e2e = 1;
            if (e2e || (wl[0] == 5u && !memcmp(word[0], "local", 5)))
                qos_word(word[1], wl[1], STATE, q->curr);
        } else if (des && w >= 3u) { // a=des:qos <strength> <local|remote|e2e> <direction>
            if (wl[1] == 6u && !memcmp(word[1], "remote", 6))
                qos_word(word[0], wl[0], STRENGTH, q->want_ours);
            else
                qos_word(word[0], wl[0], STRENGTH, q->want_theirs);
            if (wl[1] == 3u && !memcmp(word[1], "e2e", 3))
                q->e2e = 1;
        }
    }
    q->met = str_eq(q->curr, "sendrecv") || !str_eq(q->want_theirs, "mandatory");
}

// The lines of the answer. This side's resources are said to be there from the start: the
// bearer of the sound is the modem's, set up by the network, and this program cannot see it.
static const char *qos_lines(const struct qos *q)
{
    static char t[260];
    struct tb b;
    tb_init(&b, t, sizeof(t));
    if (q->e2e) {
        tb_s(&b, "a=curr:qos e2e ");
        tb_s(&b, q->curr);
        tb_s(&b, "\r\na=des:qos ");
        tb_s(&b, q->want_theirs);
        tb_s(&b, " e2e sendrecv\r\n");
        if (!str_eq(q->curr, "sendrecv"))
            tb_s(&b, "a=conf:qos e2e sendrecv\r\n");
    } else {
        tb_s(&b, "a=curr:qos local sendrecv\r\na=curr:qos remote ");
        tb_s(&b, q->curr);
        tb_s(&b, "\r\na=des:qos ");
        tb_s(&b, q->want_ours);
        tb_s(&b, " local sendrecv\r\na=des:qos ");
        tb_s(&b, q->want_theirs);
        tb_s(&b, " remote sendrecv\r\n");
        if (!str_eq(q->curr, "sendrecv"))
            tb_s(&b, "a=conf:qos remote sendrecv\r\n");
    }
    return t;
}

// The SDP this side sends in an answer: the agreed codec (with the precondition lines q gives),
// or, for an INVITE that had no offer, this side's offer.
static const char *mt_sdp(const struct qos *q)
{
    sdp_more = q && q->present ? qos_lines(q) : 0;
    size_t n = sdp_build(sdp, sizeof(sdp), !MT.offerless);
    sdp_more = 0;
    return n ? sdp : 0;
}

static void mt_reliable(int code, const char *phrase, const char *body)
{
    char rel[80];
    struct tb b;
    MT.rseq = MT.rseq ? MT.rseq + 1u : 1u + rnd32() % 1000u;
    tb_init(&b, rel, sizeof(rel));
    tb_s(&b, MT.precond ? "Require: 100rel, precondition\r\nRSeq: " : "Require: 100rel\r\nRSeq: ");
    tb_u(&b, MT.rseq);
    tb_s(&b, "\r\n");
    mt_reply(code, phrase, mt_extra(rel, 0), body);
    MT.prack_wait = 1;
    MT.rtx_ms = MT_T1;
    arm(&MT.rtx, now_ms() + MT.rtx_ms);
    arm(&MT.give_up, now_ms() + MT_GIVE_UP);
}

// 180, and the client hears of the call.
static void mt_ring(void)
{
    if (MT.require_rel) {
        const char *body = MT.answer_sent ? 0 : mt_sdp(0);
        MT.answer_sent = 1;
        mt_reliable(180, "Ringing", body);
    } else {
        mt_reply(180, "Ringing", mt_extra(0, 0), 0);
    }
    MT.stage = MS_RINGING;
    arm(&MT.ring, now_ms() + MT_RING_MS);
    DS.state = ST_INCOMING;
    ev_call(-1);
}

// A refusal: the call is over for the client; the answer is kept until its ACK.
static void mt_final(int code, const char *phrase, const char *cause)
{
    mt_reply(code, phrase, 0, 0);
    MT.stage = MS_FINAL;
    MT.prack_wait = MT.ring.on = 0;
    MT.rtx_ms = T1;
    MT.rtx.on = 0;
    if (MT.udp) // RFC 3261 17.2.1: sent again over UDP until the ACK
        arm(&MT.rtx, now_ms() + MT.rtx_ms);
    arm(&MT.give_up, now_ms() + MT_GIVE_UP);
    call_ended(cause, code);
}

static void mt_answer(void)
{
    char timer[80];
    struct tb b;
    u32 now = now_ms();
    if (MT.prack_wait) { // RFC 3262 3: not before the PRACK of an answer that carried SDP
        MT.answer_wanted = 1;
        return;
    }
    tb_init(&b, timer, sizeof(timer));
    if (MT.se) {
        tb_s(&b, "Require: timer\r\n" SE ": ");
        tb_u(&b, MT.se);
        tb_s(&b, MT.se_uas ? ";refresher=uas\r\n" : ";refresher=uac\r\n");
    }
    const char *body = MT.answer_sent ? 0 : mt_sdp(0);
    MT.answer_sent = 1;
    mt_reply(200, "OK", mt_extra(timer, 0), body);
    MT.stage = MS_ANSWERED;
    MT.ring.on = 0;
    MT.rtx_ms = MT_T1;
    arm(&MT.rtx, now + MT.rtx_ms);
    arm(&MT.give_up, now + MT_GIVE_UP);
    cs = CS_ACTIVE;
    answered = 1;
    t_invite = now;
    peer_update = MT.allow_update;
    if (MT.se) {
        se_s = MT.se;
        if (MT.se_uas)
            arm(&tm_se, now + MT.se * 500u);
    }
    if (media_ok)
        media_begin(now);
    DS.state = ST_ACTIVE;
    ev_call(-1);
}

// The address of a From, To or Contact value: what is between '<' and '>', or the value up to
// its first ';'. 0, or -1 when there is none or it does not fit.
static int value_uri(const struct hdr *h, char *out, size_t cap)
{
    if (!h)
        return -1;
    const char *lt = memchr(h->val, '<', h->vl), *gt = lt ? memchr(lt, '>', h->vl - (size_t)(lt - h->val)) : 0;
    const char *s = lt && gt ? lt + 1 : h->val;
    size_t l = lt && gt ? (size_t)(gt - s) : 0;
    if (!(lt && gt))
        for (l = 0; l < h->vl && s[l] != ';' && s[l] != ' ' && s[l] != ','; l++)
            ;
    if (!l || l >= cap)
        return -1;
    memcpy(out, s, l);
    out[l] = 0;
    return 0;
}

// Who calls: the first P-Asserted-Identity that is a tel URI, else the first one, else From; the
// user part of that URI. Privacy with "id", "user" or "header", or an anonymous URI: restricted.
static const char *caller_read(const struct sipm *m)
{
    static char pai[4][URI_MAX];
    char uri[URI_MAX];
    const char *source = "from";
    const struct hdr *h;
    int n = uri_list(m, "P-Asserted-Identity", pai, 4), pick = 0;
    uri[0] = 0;
    for (int i = 0; i < n; i++)
        if (strstr(pai[i], "tel:")) {
            pick = i;
            break;
        }
    if (n) {
        struct hdr one = { 0, pai[pick], 0, strlen(pai[pick]) };
        value_uri(&one, uri, sizeof(uri));
        source = "asserted";
    } else {
        value_uri(hdr_get(m, "From", "f", 0), uri, sizeof(uri));
    }
    const char *s = uri;
    size_t l = 0;
    if (starts(uri, strlen(uri), "tel:")) {
        s = uri + 4;
        l = strcspn(s, ";");
    } else if (starts(uri, strlen(uri), "sip:") || starts(uri, strlen(uri), "sips:")) {
        s = strchr(uri, ':') + 1;
        l = strchr(s, '@') ? strcspn(s, "@;") : 0;
    }
    for (int i = 0; (h = hdr_get(m, "Privacy", 0, i)) != 0; i++)
        if (has_token(m, "Privacy", 0, "id") || has_token(m, "Privacy", 0, "user") || has_token(m, "Privacy", 0, "header"))
            DS.restricted = 1;
    if ((l == 9u && ci_eqn(s, 9, "anonymous")) || strstr(uri, "anonymous.invalid"))
        DS.restricted = 1;
    if (DS.restricted || l >= sizeof(DS.number))
        l = 0;
    memcpy(DS.number, s, l);
    DS.number[l] = 0;
    wipe(pai, sizeof(pai));
    wipe(uri, sizeof(uri));
    return DS.restricted ? "hidden" : source;
}

// Every option tag of Require is one this program knows. Else the tags, for Unsupported.
static int require_ok(const struct sipm *m, struct tb *unsupported)
{
    static const char *const KNOWN[] = { "100rel", "precondition", "timer", "sec-agree" };
    const struct hdr *h;
    int ok = 1;
    for (int i = 0; (h = hdr_get(m, "Require", 0, i)) != 0; i++)
        for (size_t k = 0; k < h->vl;) {
            size_t e = k, s, t;
            int known = 0;
            while (e < h->vl && h->val[e] != ',')
                e++;
            for (s = k; s < e && h->val[s] == ' '; s++)
                ;
            for (t = e; t > s && h->val[t - 1] == ' '; t--)
                ;
            for (u32 w = 0; w < COUNT(KNOWN); w++)
                known |= ci_eqn(h->val + s, t - s, KNOWN[w]);
            if (!known && t > s) {
                tb_s(unsupported, ok ? "Unsupported: " : ", ");
                tb_mem(unsupported, h->val + s, t - s);
                ok = 0;
            }
            k = e + 1;
        }
    if (!ok)
        tb_s(unsupported, "\r\n");
    return ok;
}

static void refuse(const struct sipm *m, int from, int code, const char *phrase, const char *extra)
{
    respond(m, from, code, phrase, extra, 0);
    o_begin("incoming");
    o_kv_s("refused", "yes");
    o_kv_u("answered", (u32)code);
    o_end();
}

static void mt_invite(const struct sipm *m, const char *body, size_t blen, int from)
{
    const struct hdr *fr = hdr_get(m, "From", "f", 0), *to = hdr_get(m, "To", "t", 0), *id = hdr_get(m, "Call-ID", "i", 0);
    const struct hdr *cq = hdr_get(m, "CSeq", 0, 0), *via = hdr_get(m, "Via", "v", 0), *h;
    const char *v;
    size_t vl, k = 0;
    char unsupported[200];
    struct tb b;
    struct qos q;
    u32 n = 0;
    while (cq && k < cq->vl && cq->val[k] >= '0' && cq->val[k] <= '9')
        k++;
    if (!fr || !to || !id || !via || !cq || !parse_u32(cq->val, k, &n) || id->vl >= sizeof(MT.call_id) ||
        !param_get(via->val, via->vl, "branch", &v, &vl) || vl >= sizeof(MT.branch))
        return refuse(m, from, 400, "Bad Request", 0);
    tb_init(&b, unsupported, sizeof(unsupported));
    if (!require_ok(m, &b))
        return refuse(m, from, 420, "Bad Extension", b.over ? 0 : unsupported);
    if (blen && !is_sdp(m, blen))
        return refuse(m, from, 415, "Unsupported Media Type", "Accept: application/sdp\r\n");
    mt_clear();
    memcpy(MT.branch, v, vl);
    memcpy(MT.call_id, id->val, id->vl);
    MT.cseq = n;
    MT.conn = from;
    MT.udp = from < 0;
    // The dialog, seen from this side: the caller is the "to" of this side's requests.
    wipe(&call, sizeof(call));
    memcpy(call.call_id, id->val, id->vl);
    rand_hex(call.ltag, 6);
    call.lcseq = rnd32() % 1000u;
    int bad = value_uri(fr, call.to, sizeof(call.to)) || value_uri(to, call.from, sizeof(call.from)) ||
              value_uri(hdr_get(m, "Contact", "m", 0), call.target, sizeof(call.target));
    if (param_get(fr->val, fr->vl, "tag", &v, &vl) && vl < sizeof(call.rtag))
        memcpy(call.rtag, v, vl);
    else
        bad = 1;
    call.nhops = uri_list(m, "Record-" RT, call.hops, HOPS);
    // What every answer to this INVITE starts with
    tb_init(&b, MT.head, sizeof(MT.head));
    for (int i = 0; (h = hdr_get(m, "Via", "v", i)) != 0; i++) {
        tb_s(&b, "Via: ");
        tb_mem(&b, h->val, h->vl);
        tb_s(&b, "\r\n");
    }
    tb_s(&b, "From: ");
    tb_mem(&b, fr->val, fr->vl);
    tb_s(&b, "\r\nTo: ");
    tb_mem(&b, to->val, to->vl);
    tb_s(&b, ";tag=");
    tb_s(&b, call.ltag);
    tb_s(&b, "\r\nCall-ID: ");
    tb_mem(&b, id->val, id->vl);
    tb_s(&b, "\r\nCSeq: ");
    tb_mem(&b, cq->val, cq->vl);
    tb_s(&b, "\r\n");
    for (int i = 0; (h = hdr_get(m, "Record-" RT, 0, i)) != 0; i++) {
        tb_s(&b, "Record-" RT ": ");
        tb_mem(&b, h->val, h->vl);
        tb_s(&b, "\r\n");
    }
    MT.head_len = b.n;
    if (bad || b.over) {
        refuse(m, from, 400, "Bad Request", 0);
        mt_clear();
        wipe(&call, sizeof(call));
        return;
    }
    MT.offerless = !blen;
    if (blen)
        media_read(body, blen);
    sdp_id = rnd32() & 0x7FFFFFFFu;
    sdp_ver = 0;
    if ((blen && !media_ok) || rtp_open()) {
        refuse(m, from, blen && !media_ok ? 488 : 480, blen && !media_ok ? "Not Acceptable Here" : "Temporarily Unavailable",
               0);
        call_reset();
        return;
    }
    remote_dir = N.dir;
    hops_fixed = 1;
    cs = CS_INCOMING;
    DS.id = ++DS.next_id;
    DS.mt = 1;
    DS.state = ST_SETUP;
    const char *who = caller_read(m);
    qos_read(body, blen, &q);
    int rel_ok = has_token(m, "Supported", "k", "100rel") || has_token(m, "Require", 0, "100rel");
    MT.require_rel = has_token(m, "Require", 0, "100rel");
    MT.precond = q.present && rel_ok && !MT.offerless &&
                 (has_token(m, "Supported", "k", "precondition") || has_token(m, "Require", 0, "precondition"));
    MT.e2e = q.e2e;
    MT.need_remote = MT.precond && !q.met;
    MT.allow_update = !hdr_get(m, "Allow", 0, 0) || has_token(m, "Allow", 0, "UPDATE");
    if ((h = hdr_get(m, SE, "x", 0)) != 0 && has_token(m, "Supported", "k", "timer")) {
        for (k = 0; k < h->vl && h->val[k] >= '0' && h->val[k] <= '9'; k++)
            ;
        if (parse_u32(h->val, k, &n) && n >= 90u && n <= 1000000u) {
            MT.se = n;
            MT.se_uas = param_get(h->val, h->vl, "refresher", &v, &vl) && ci_eqn(v, vl, "uas");
        }
    }
    o_begin("incoming");
    o_kv_u("id", DS.id);
    o_kv_s("over", from >= 0 ? "tcp" : "udp");
    o_kv_s("offer", MT.offerless ? "none" : "sdp");
    o_kv_yes("preconditions", MT.precond);
    if (MT.precond)
        o_kv_s("other_side_ready", q.met ? "yes" : "no");
    o_kv_yes("reliable_required", MT.require_rel);
    o_kv_s("identity", who);
    o_kv_u("proxies", (u32)call.nhops);
    o_end();
    mt_reply(100, "Trying", 0, 0);
    if (MT.precond) {
        MT.answer_sent = 1;
        MT.stage = MS_PROGRESS;
        mt_reliable(183, "Sess" "ion Progress", mt_sdp(&q));
    } else {
        mt_ring();
    }
}

// PRACK, UPDATE, CANCEL and ACK of the call that comes in, and its INVITE sent again. 1: answered
// here. 0: the common code answers (a request inside the answered call, 486 for another INVITE).
static int mt_request(const char *method, size_t ml, const struct sipm *m, const char *raw, size_t head, const char *body,
                      size_t blen, int from)
{
    const struct hdr *id = hdr_get(m, "Call-ID", "i", 0), *cq = hdr_get(m, "CSeq", 0, 0), *h;
    int mine = MT.stage != MS_NONE && id && id->vl == strlen(MT.call_id) && !memcmp(id->val, MT.call_id, id->vl);
    const char *v;
    size_t vl, k = 0;
    u32 n = 0;
    (void)raw;
    (void)head;
    while (cq && k < cq->vl && cq->val[k] >= '0' && cq->val[k] <= '9')
        k++;
    if (cq)
        parse_u32(cq->val, k, &n);
    if (ci_eqn(method, ml, "INVITE")) {
        const struct hdr *to = hdr_get(m, "To", "t", 0);
        if (!to || param_get(to->val, to->vl, "tag", &v, &vl))
            return 0;
        if (mine && n == MT.cseq) { // sent again: the last answer once more
            mt_send();
            o_begin("incoming");
            o_kv_s("invite", "repeated");
            o_end();
            return 1;
        }
        if (mine || DS.reg != RG_REGISTERED || cs != CS_IDLE || DS.state != ST_NONE || MT.stage != MS_NONE)
            return 0;
        int clients = 0;
        for (int i = 0; i < CLIENTS; i++)
            clients += cl[i].fd >= 0;
        if (!clients) { // nobody to tell: not ringing into the void
            refuse(m, from, 480, "Temporarily Unavailable", 0);
            return 1;
        }
        mt_invite(m, body, blen, from);
        return 1;
    }
    if (!mine)
        return 0;
    if (ci_eqn(method, ml, "ACK")) {
        if (MT.stage == MS_ANSWERED) {
            int late = MT.offerless && !media_ok;
            if (late && is_sdp(m, blen))
                media_read(body, blen);
            mt_clear();
            o_begin("incoming");
            o_kv_s("ack", "received");
            o_end();
            if (late && media_ok && cs == CS_ACTIVE) {
                media_begin(now_ms());
            } else if (!media_ok && cs == CS_ACTIVE) {
                DS.hint = "media_failed";
                bye_send();
            }
        } else if (MT.stage == MS_FINAL) {
            mt_clear();
        }
        return 1;
    }
    if (ci_eqn(method, ml, "CANCEL")) {
        resp_tag = call.ltag[0] ? call.ltag : 0;
        respond(m, from, 200, "OK", 0, 0);
        resp_tag = 0;
        if (MT.stage < MS_ANSWERED)
            mt_final(487, "Request Terminated", "missed");
        return 1;
    }
    if (MT.stage >= MS_ANSWERED)
        return 0;
    if (ci_eqn(method, ml, "PRACK")) {
        u32 rseq = 0, cseq_n = 0;
        h = hdr_get(m, "RAck", 0, 0);
        for (k = 0; h && k < h->vl && h->val[k] >= '0' && h->val[k] <= '9'; k++)
            ;
        size_t s = k;
        while (h && s < h->vl && h->val[s] == ' ')
            s++;
        size_t e = s;
        while (h && e < h->vl && h->val[e] >= '0' && h->val[e] <= '9')
            e++;
        if (!h || !MT.prack_wait || !parse_u32(h->val, k, &rseq) || !parse_u32(h->val + s, e - s, &cseq_n) ||
            rseq != MT.rseq || cseq_n != MT.cseq) {
            respond(m, from, 481, "Call/Transaction Does Not Exist", 0, 0);
            return 1;
        }
        MT.prack_wait = MT.rtx.on = MT.give_up.on = 0;
        if (is_sdp(m, blen) && MT.offerless && !media_ok) { // the answer to this side's offer
            media_read(body, blen);
            respond(m, from, 200, "OK", 0, 0);
        } else if (is_sdp(m, blen)) { // another offer
            struct qos q;
            media_read(body, blen);
            qos_read(body, blen, &q);
            if (MT.precond)
                MT.need_remote = !q.met;
            respond(m, from, 200, "OK", 0, mt_sdp(MT.precond ? &q : 0));
        } else {
            respond(m, from, 200, "OK", 0, 0);
        }
        o_begin("incoming");
        o_kv_s("prack", "received");
        o_end();
        if (MT.stage == MS_PROGRESS) {
            if (MT.need_remote)
                MT.stage = MS_QOS;
            else
                mt_ring();
        } else if (MT.stage == MS_RINGING && MT.answer_wanted) {
            mt_answer();
        }
        return 1;
    }
    if (ci_eqn(method, ml, "UPDATE")) {
        struct qos q;
        memset(&q, 0, sizeof(q));
        if (is_sdp(m, blen)) {
            media_read(body, blen);
            qos_read(body, blen, &q);
            remote_dir = N.dir;
            if (MT.precond)
                MT.need_remote = !q.met;
        }
        respond(m, from, 200, "OK", mt_extra(0, 0), is_sdp(m, blen) && media_ok ? mt_sdp(MT.precond ? &q : 0) : 0);
        o_begin("incoming");
        o_kv_s("update", is_sdp(m, blen) ? "sdp" : "no_sdp");
        if (MT.precond)
            o_kv_s("other_side_ready", MT.need_remote ? "no" : "yes");
        o_end();
        if (MT.stage == MS_QOS && !MT.need_remote)
            mt_ring();
        return 1;
    }
    return 0;
}

static void mt_timers(u32 now)
{
    if (MT.stage == MS_NONE)
        return;
    if (due(&MT.rtx, now)) {
        mt_send();
        MT.rtx_ms = MT.rtx_ms * 2u > 8000u ? 8000u : MT.rtx_ms * 2u;
        arm(&MT.rtx, now + MT.rtx_ms);
    }
    if (due(&MT.give_up, now)) {
        MT.rtx.on = 0;
        if (MT.stage == MS_FINAL) {
            mt_clear();
        } else if (MT.stage == MS_ANSWERED) { // no ACK
            mt_clear();
            DS.hint = "no_ack";
            if (cs == CS_ACTIVE)
                bye_send();
        } else if (MT.prack_wait) { // RFC 3262 3: no PRACK
            mt_final(504, "Server Time-out", "failed");
        }
    }
    if (MT.stage == MS_RINGING && due(&MT.ring, now))
        mt_final(480, "Temporarily Unavailable", "missed");
}

// ---------------------------------------------------------------------------------------------
// What the common code tells

static void on_event(int ev, int code, const struct sipm *m)
{
    if (ev == EV_PROVISIONAL) {
        if (code > 100)
            DS.far_answer = 1;
        if (code == 180 && DS.state == ST_DIALING) {
            DS.state = ST_ALERTING;
            ev_call(-1);
        }
    } else if (ev == EV_ANSWERED) {
        hops_fixed = 1;
        DS.far_answer = 1;
        DS.state = ST_ACTIVE;
        ev_call(-1);
    } else if (ev == EV_REINVITE) {
        if (DS.hold_want < 0)
            return;
        if (code >= 200 && code < 300) {
            DS.state = DS.hold_want ? ST_HELD : ST_ACTIVE;
            ev_call(-1);
        } else {
            hold_local = !DS.hold_want;
            ev_error(DS.hold_want ? "hold_failed" : "resume_failed", code);
            if (cs != CS_ACTIVE) // the common code hangs up when the dialog is gone (408, 481, no answer)
                DS.hint = "call_lost";
        }
        DS.hold_want = -1;
    } else if (ev == EV_REMOTE_DIR) {
        if (DS.state == ST_ACTIVE || DS.state == ST_HELD)
            ev_call(-1);
    } else if (ev == EV_NOTIFY) {
        const struct hdr *h = m ? hdr_get(m, "Subscription-State", 0, 0) : 0;
        if (code == 1)
            DS.lost = "terminated_by_network";
        else if (h && starts(h->val, h->vl, "terminated") && !tx[K_SUBSCRIBE].used)
            subscribe_send(); // the subscription ended, the registration did not
    } else if (ev == EV_REFRESH) {
        if (!code)
            DS.lost = "refresh_failed";
        else
            ev_registration(-1);
    }
}

// ---------------------------------------------------------------------------------------------
// Commands

struct tok {
    const char *k, *v; // v: 0 for a word without '='
    size_t kl, vl;
};
#define TOKS 8

static const struct tok *tok_get(const struct tok *t, int nt, const char *key)
{
    for (int i = 1; i < nt; i++)
        if (t[i].v && t[i].kl == strlen(key) && !memcmp(t[i].k, key, t[i].kl))
            return &t[i];
    return 0;
}

static int tok_word(const struct tok *t, int nt, const char *word)
{
    for (int i = 1; i < nt; i++)
        if (!t[i].v && t[i].kl == strlen(word) && !memcmp(t[i].k, word, t[i].kl))
            return 1;
    return 0;
}

static int tok_is(const struct tok *t, const char *word) { return t && t->vl == strlen(word) && !memcmp(t->v, word, t->vl); }

static int emergency(const char *digits)
{
    size_t n = strlen(digits);
    for (const char *p = DS.emergency; *p;) {
        size_t l = strcspn(p, ",");
        if (l == n && !memcmp(p, digits, n))
            return 1;
        p += l + (p[l] == ',' ? 1u : 0u);
    }
    return 0;
}

// The call of a command: its id must be the one call's. 0, or the word of the error.
static const char *call_of(const struct tok *t, int nt)
{
    const struct tok *id = tok_get(t, nt, "id");
    u32 v;
    if (!id || !parse_u32(id->v, id->vl, &v))
        return "no_id";
    return DS.state <= ST_SETUP || v != DS.id ? "no_such_call" : 0;
}

static const char *cmd_dial(const struct tok *t, int nt)
{
    const struct tok *num = tok_get(t, nt, "number"), *clir = tok_get(t, nt, "clir");
    size_t k = num && num->vl && num->v[0] == '+' ? 1u : 0u, d;
    if (!num || num->vl - k < 1u || num->vl - k > 32u)
        return "bad_number";
    for (d = k; d < num->vl; d++)
        if (num->v[d] < '0' || num->v[d] > '9')
            return "bad_number";
    if (clir && !tok_is(clir, "on") && !tok_is(clir, "off") && !tok_is(clir, "default"))
        return "bad_clir";
    memcpy(number, num->v, num->vl);
    number[num->vl] = 0;
    if (emergency(number)) {
        wipe(number, sizeof(number));
        return "emergency_not_supported";
    }
    if (DS.reg != RG_REGISTERED || DS.lost) {
        wipe(number, sizeof(number));
        return "not_registered";
    }
    if (DS.state != ST_NONE || cs != CS_IDLE || (MT.stage != MS_NONE && MT.stage != MS_FINAL)) {
        wipe(number, sizeof(number));
        return "busy";
    }
    wipe(&call, sizeof(call));
    C.sip_uri = 0;
    ruri_build();
    rand_hex(call.call_id, 16);
    rand_hex(call.ltag, 6);
    memcpy(call.to, ruri, sizeof(ruri));
    inv_privacy = tok_is(clir, "on") ? "id" : tok_is(clir, "off") ? "none" : 0;
    if (tok_is(clir, "on")) // RFC 3323 4.1: nothing of the caller in From
        memcpy(call.from, "sip:anonymous@anonymous.invalid", 32);
    sdp_id = rnd32() & 0x7FFFFFFFu;
    sdp_ver = 0;
    if (rtp_open()) {
        call_reset();
        return "not_sent";
    }
    memcpy(DS.number, number, sizeof(number) < sizeof(DS.number) ? sizeof(number) : sizeof(DS.number));
    DS.id = ++DS.next_id;
    DS.mt = 0;
    DS.state = ST_DIALING;
    invite_send(0);
    if (cs != CS_INVITING) {
        DS.state = ST_NONE;
        call_reset();
        return "not_sent";
    }
    return 0;
}

static const char *cmd_hangup(int busy)
{
    DS.user_end = 1;
    if (DS.state == ST_INCOMING) {
        if (busy)
            mt_final(486, "Busy Here", "rejected");
        else
            mt_final(603, "Decline", "rejected");
    } else if (cs == CS_ACTIVE) {
        bye_send();
    } else if (cs == CS_INVITING) {
        if (tx[K_INVITE].provisional)
            cancel_send();
        else
            DS.cancel_wanted = 1; // RFC 3261 9.1: not before a provisional answer
    }
    return 0;
}

static const char *cmd_hold(int hold)
{
    if (cs != CS_ACTIVE || (DS.state != ST_ACTIVE && DS.state != ST_HELD) || MT.stage != MS_NONE)
        return "bad_state";
    if ((DS.state == ST_HELD) == hold)
        return 0;
    if (tx[K_INVITE].used || DS.hold_want >= 0)
        return "busy";
    hold_local = hold;
    DS.hold_want = hold;
    reinvite_agreed = 1;
    invite_send(1);
    if (!tx[K_INVITE].used) {
        hold_local = !hold;
        DS.hold_want = -1;
        return "failed";
    }
    return 0;
}

// One line of a client. The answer: "ok cmd=<command> ..." or "error cmd=<command> reason=<word>",
// with seq=<value> when the command had one.
static void command(int ci, char *l, size_t n)
{
    static const char *const VERBS[] = { "dial", "answer", "reject", "hangup", "dtmf", "mute", "hold", "resume",
                                         "audio", "volume", "status", "quit", "register", "deregister", "set" };
    struct tok t[TOKS], seq_tok;
    const struct tok *seq = 0;
    int nt = 0, verb = -1, with_id = 0;
    const char *err = 0;
    u32 v;
    for (size_t i = 0; i < n; i++)
        if (l[i] < 0x20 || l[i] > 0x7e)
            err = "bad_characters";
    for (size_t i = 0, bad = err != 0; !bad && i < n;) {
        while (i < n && l[i] == ' ')
            i++;
        if (i >= n)
            break;
        size_t s = i;
        while (i < n && l[i] != ' ')
            i++;
        const char *eq = memchr(l + s, '=', i - s);
        struct tok one = { l + s, eq ? eq + 1 : 0, eq ? (size_t)(eq - (l + s)) : i - s, eq ? (size_t)(l + i - (eq + 1)) : 0 };
        if (one.v && one.kl == 3u && !memcmp(one.k, "seq", 3)) {
            seq_tok = one; // wherever it is, so that also a refusal carries it
            seq = &seq_tok;
        } else if (nt == TOKS) {
            err = "too_many_words";
        } else {
            t[nt++] = one;
        }
    }
    for (u32 i = 0; !err && nt && !t[0].v && i < COUNT(VERBS); i++)
        if (t[0].kl == strlen(VERBS[i]) && !memcmp(t[0].k, VERBS[i], t[0].kl))
            verb = (int)i;
    if (seq) {
        int good = seq->vl >= 1u && seq->vl <= 16u;
        for (size_t i = 0; good && i < seq->vl; i++)
            good = (lower(seq->v[i]) >= 'a' && lower(seq->v[i]) <= 'z') || (seq->v[i] >= '0' && seq->v[i] <= '9');
        if (!good)
            seq = 0;
    }
    if (!err && verb < 0)
        err = nt ? "unknown_command" : "empty";
    const char *name = verb >= 0 ? VERBS[verb] : "unknown";
    if (err) {
        // nothing more to look at
    } else if (str_eq(name, "dial")) {
        err = cmd_dial(t, nt);
        with_id = !err;
    } else if (str_eq(name, "status")) {
        snapshot(ci);
    } else if (str_eq(name, "quit")) {
        got_signal = SIGTERM;
    } else if (str_eq(name, "register") || str_eq(name, "deregister")) {
        DS.want_reg = name[0] == 'r';
    } else if (str_eq(name, "set")) { // the IMEI of +sip.instance, for the registrations made after this
        const struct tok *im = tok_get(t, nt, "imei");
        size_t d = 0;
        while (im && d < im->vl && im->v[d] >= '0' && im->v[d] <= '9')
            d++;
        if (!im || d != im->vl || (d != 14u && d != 15u)) {
            err = "bad_imei";
        } else {
            memcpy(imei_given, im->v, d);
            imei_given[d] = 0;
        }
    } else if (str_eq(name, "audio")) {
        const struct tok *o = tok_get(t, nt, OUTPUT);
        int want = tok_is(o, "earpiece") ? 1 : tok_is(o, "speaker") ? 2 : 0;
        if (!want)
            err = "bad_" OUTPUT;
        else if (!output_known(want) && want == 2)
            err = "no_speaker_controls";
        else
            au_output(want);
    } else if (str_eq(name, "volume")) {
        const struct tok *lv = tok_get(t, nt, "level");
        if (!lv || !parse_u32(lv->v, lv->vl, &v) || v > LEVEL_MAX) {
            err = "bad_level";
        } else if (volume_index(AC.output) < 0) {
            err = "no_volume_control";
        } else {
            DS.level[AC.output] = (int)v;
            volume_apply(AC.output);
        }
    } else if ((err = call_of(t, nt)) != 0) {
        // answer, reject, hangup, dtmf, mute, hold, resume: all need the call
    } else if (str_eq(name, "answer")) {
        if (DS.state != ST_INCOMING || MT.stage != MS_RINGING)
            err = "bad_state";
        else
            mt_answer();
    } else if (str_eq(name, "reject")) {
        const struct tok *why = tok_get(t, nt, "reason");
        if (DS.state != ST_INCOMING)
            err = "bad_state";
        else
            cmd_hangup(tok_word(t, nt, "busy") || tok_is(why, "busy"));
    } else if (str_eq(name, "hangup")) {
        cmd_hangup(0);
    } else if (str_eq(name, "dtmf")) {
        const struct tok *dg = tok_get(t, nt, "digits"), *du = tok_get(t, nt, "duration");
        v = 160;
        if (cs != CS_ACTIVE || !R.sending)
            err = "bad_state";
        else if (!we_send() || hold_local)
            err = "held";
        else if (!dg || !dg->vl || (du && (!parse_u32(du->v, du->vl, &v) || v < 40u || v > 2000u)))
            err = "bad_digits";
        else if (N.dtmf_pt < 0)
            err = "dtmf_not_negotiated";
        else if (dtmf_queue(dg->v, dg->vl, v))
            err = "bad_digits";
    } else if (str_eq(name, "mute")) {
        const struct tok *st = tok_get(t, nt, "state");
        int on = tok_word(t, nt, "on") || tok_is(st, "on"), off = tok_word(t, nt, "off") || tok_is(st, "off");
        if (on == off)
            err = "bad_state_word";
        else
            tx_mute = on;
    } else {
        err = cmd_hold(str_eq(name, "hold"));
    }
    l_begin(err ? "error" : "ok");
    l_s("cmd", name);
    if (err)
        l_s("reason", err);
    if (with_id)
        l_u("id", DS.id);
    if (seq) {
        tb_s(&lb, " seq=");
        tb_mem(&lb, seq->v, seq->vl);
    }
    l_send(ci);
    o_begin("control");
    o_kv_s("command", name);
    o_kv_s("outcome", err ? err : "ok");
    o_end();
    if (err)
        return;
    if (str_eq(name, "dial"))
        ev_call(-1);
    else if (str_eq(name, "audio") || str_eq(name, "volume") || str_eq(name, "mute"))
        ev_audio(-1);
}

static void ctl_read(int i)
{
    struct client *c = &cl[i];
    ssize_t r = recv(c->fd, c->buf + c->n, sizeof(c->buf) - 2u - c->n, MSG_DONTWAIT);
    if (r < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        return;
    if (r <= 0)
        return ctl_drop(i);
    c->n += (size_t)r;
    if (DS.packets && c->buf[c->n - 1u] != '\n') // one packet is one command, with or without the line end
        c->buf[c->n++] = '\n';
    for (;;) {
        char *nl = memchr(c->buf, '\n', c->n);
        if (!nl)
            break;
        size_t len = (size_t)(nl - c->buf), rest = c->n - len - 1u;
        static char one[LINE_MAX_OCTETS + 2];
        memcpy(one, c->buf, len);
        memmove(c->buf, nl + 1, rest);
        c->n = rest;
        if (len && one[len - 1] == '\r')
            len--;
        command(i, one, len);
        wipe(one, sizeof(one));
        if (c->fd < 0)
            return;
    }
    if (c->n > LINE_MAX_OCTETS) {
        l_begin("error");
        l_s("cmd", "unknown");
        l_s("reason", "line_too_long");
        l_send(i);
        o_begin("control");
        o_kv_s("command", "unknown");
        o_kv_s("outcome", "line_too_long");
        o_end();
        ctl_drop(i);
    }
}

// The control socket inside every wait. Not while a step of the kept registration waits for the
// card (a new challenge): a command must not start anything in the middle of that step.
static int ctl_more(struct pollfd *p, int max)
{
    int n = 0;
    if (!DS.top_io && DS.reg == RG_REGISTERED)
        return 0;
    if (ctl_lis >= 0 && n < max) {
        p[n].fd = ctl_lis;
        p[n].events = POLLIN;
        p[n++].revents = 0;
    }
    for (int i = 0; i < CLIENTS && n < max; i++)
        if (cl[i].fd >= 0) {
            p[n].fd = cl[i].fd;
            p[n].events = POLLIN;
            p[n++].revents = 0;
        }
    return n;
}

static void ctl_served(const struct pollfd *p, int n)
{
    for (int k = 0; k < n; k++) {
        if (!p[k].revents)
            continue;
        if (p[k].fd == ctl_lis) {
            ctl_accept();
            continue;
        }
        for (int i = 0; i < CLIENTS; i++)
            if (cl[i].fd == p[k].fd) {
                ctl_read(i);
                break;
            }
    }
}

// ---------------------------------------------------------------------------------------------
// The settings file and the interface, looked at again while the program runs

// 1: STATE=up on the interface of -i (and, when ip is not 0, with that address). 0: not up, or
// the file cannot be read. -1: up with another address.
static int env_peek(u32 ip)
{
    static char t[4096];
    int fd = open(O.env, O_RDONLY | O_CLOEXEC), up = 0, iface = 0;
    ssize_t n = fd >= 0 ? read(fd, t, sizeof(t) - 1u) : -1;
    u32 got = 0;
    if (fd >= 0)
        close(fd);
    for (ssize_t i = 0; i < n;) {
        const char *l = t + i, *e = memchr(l, '\n', (size_t)(n - i));
        size_t ll = e ? (size_t)(e - l) : (size_t)(n - i);
        i += (ssize_t)ll + 1;
        if (ll == 8u && !memcmp(l, "STATE=up", 8))
            up = 1;
        else if (ll > 6u && !memcmp(l, "IFACE=", 6))
            iface = ll - 6u == strlen(O.iface) && !memcmp(l + 6, O.iface, ll - 6u);
        else if (ll > 5u && !memcmp(l, "IPV4=", 5))
            parse_ipv4(l + 5, ll - 5u, &got);
    }
    wipe(t, sizeof(t));
    if (n <= 0 || !up || !iface || !got)
        return 0;
    return ip && got != ip ? -1 : 1;
}

#ifndef IMS_REG_HOST
// The interface has the address the registration uses.
static int iface_has(u32 ip)
{
    struct ifreq r;
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), ok = 0;
    if (fd < 0)
        return 1;
    memset(&r, 0, sizeof(r));
    memcpy(r.ifr_name, O.iface, strlen(O.iface));
    r.ifr_addr.sa_family = AF_INET;
    if (ioctl(fd, SIOCGIFADDR, &r) == 0)
        ok = ntohl(((struct sockaddr_in *)&r.ifr_addr)->sin_addr.s_addr) == ip;
    close(fd);
    return ok;
}
#endif

// Every two seconds; what is wrong twice in a row ends the registration.
static void env_watch(u32 now)
{
    const char *why = 0;
    if (!due(&DS.env_check, now))
        return;
    arm(&DS.env_check, now + 2000u);
    int e = env_peek(E.ip);
    if (e <= 0)
        why = e ? "address_changed" : "ims_data_call_down";
#ifndef IMS_REG_HOST
    else if (!iface_has(E.ip))
        why = "interface_address_lost";
#endif
    if (!why)
        DS.env_bad = 0;
    else if (++DS.env_bad >= 2)
        DS.lost = why;
}

// -M SECONDS: an answered call that neither holds nor is held and gets no RTP and no RTCP for
// that long is ended (BYE, cause=media_timeout).
static void media_watch(u32 now)
{
    u32 seen = R.recv + R.rtcp_recv;
    if (!DS.media_s || cs != CS_ACTIVE || !R.sending || hold_local || remote_dir || MT.stage != MS_NONE) {
        DS.quiet_count = 0;
        return;
    }
    if (!DS.quiet_count || seen != DS.quiet_seen) {
        DS.quiet_count = 1;
        DS.quiet_seen = seen;
        DS.quiet_since = now;
    } else if (now - DS.quiet_since >= DS.media_s * 1000u) {
        DS.quiet_count = 0;
        DS.hint = "media_timeout";
        bye_send();
    }
}

// ---------------------------------------------------------------------------------------------
// The registration: kept, given up, made again

static void kept_start(void)
{
    for (int i = 0; i < CONNS; i++)
        cn[i].fd = -1;
    use_tcp = O.transport != 1;
    transport_prot = use_tcp ? 2 : 1;
    nsvc = uri_list(&ans, "Service-" RT, svc, (int)COUNT(svc));
    if (use_tcp) {
        lis = sock_new(SOCK_STREAM, port_us, 0);
        if (lis >= 0 && listen(lis, 4) < 0)
            close_fd(&lis);
        if (lis >= 0)
            fcntl(lis, F_SETFL, fcntl(lis, F_GETFL) | O_NONBLOCK);
    }
    if (tcp_prot >= 0)
        fcntl(tcp_prot, F_SETFL, fcntl(tcp_prot, F_GETFL) | O_NONBLOCK);
    o_begin("kept");
    o_kv_s("transport", use_tcp ? "tcp" : "udp");
    o_kv_s("listen", !use_tcp ? "udp" : lis >= 0 ? "udp_tcp" : "udp_only_tcp_failed");
    o_kv_u("proxies_given", (u32)nsvc);
    o_kv_u("expires", granted_expires);
    o_end();
    refresh_arm();
    subscribe_send();
    DS.lost = 0;
    DS.env_bad = 0;
    DS.sa_n = nxs;
    DS.sa_at = now_ms();
    arm(&DS.env_check, now_ms() + 2000u);
}

// From the registration's 200 until it is lost or the program is told to stop. Returns why.
static const char *kept_loop(void)
{
    int leaving = 0;
    stop_signal = 0;
    for (;;) {
        u32 now = now_ms();
        run_ms = now - run_start + 120000u; // steps of the common code that look at the run's deadline
        if ((got_signal && !stop_signal) || (!DS.want_reg && !leaving)) {
            if (got_signal) {
                stop_signal = got_signal;
                got_signal = 0;
            }
            leaving = 1;
            o_begin(stop_signal ? "signal" : "deregister");
            o_kv_s("stopping", DS.state != ST_NONE ? "call_first" : "now");
            o_end();
            if (DS.state == ST_NONE)
                break;
            cmd_hangup(0);
            arm(&tm_stop, now + 1500u);
        } else if (got_signal) {
            break; // a second one
        }
        timers(now);
        mt_timers(now);
        env_watch(now);
        media_watch(now);
        // The SAs have a lifetime (in case the program is killed). A REGISTER again that the network
        // answers without a new challenge keeps them, so five minutes before their end, and with no
        // call, the registration is made again from the start.
        if (nxs != DS.sa_n) {
            DS.sa_n = nxs;
            DS.sa_at = now;
        } else if ((now - DS.sa_at) / 1000u + 300u >= O.timeout_s + 300u + sa_extra_s && DS.state == ST_NONE &&
                   MT.stage == MS_NONE && !DS.lost) {
            DS.lost = "sa_lifetime";
        }
        if (DS.cancel_wanted && cs == CS_INVITING && tx[K_INVITE].provisional) {
            DS.cancel_wanted = 0;
            cancel_send();
        } else if (DS.cancel_wanted && cs == CS_ACTIVE) {
            DS.cancel_wanted = 0;
            bye_send();
        }
        if (cs == CS_DONE)
            call_done();
        if (DS.lost || (leaving && (DS.state == ST_NONE || due(&tm_stop, now))))
            break;
        int cap = 1000;
        if (MT.rtx.on && (int)(MT.rtx.at - now) < cap)
            cap = (int)(MT.rtx.at - now) < 0 ? 0 : (int)(MT.rtx.at - now);
        DS.top_io = 1;
        loop_io(cap);
        DS.top_io = 0;
    }
    tm_stop.on = 0;
    if (stop_signal)
        got_signal = stop_signal;
    return stop_signal ? "stopping" : DS.lost ? DS.lost : "deregistered";
}

// Everything of one registration is given back, so that the next one starts as the first did.
// dereg: with a de-REGISTER (the program stops), else without (the registration is gone already).
static void kept_end(int dereg)
{
    int keep = O.keep;
    if (DS.state != ST_NONE || cs != CS_IDLE)
        call_ended(dereg ? "local_hangup" : "registration_lost", 0);
    mt_clear();
    close_fd(&lis);
    close_fd(&fd_uc_old);
    for (int i = 1; i < CONNS; i++)
        close_fd(&cn[i].fd);
    for (int i = 0; i < CONNS; i++) {
        wipe(cn[i].buf, sizeof(cn[i].buf));
        cn[i].n = 0;
    }
    wipe(&sub, sizeof(sub));
    wipe(svc, sizeof(svc));
    wipe(tx, sizeof(tx));
    tm_refresh.on = tm_se.on = DS.env_check.on = 0;
    refresh_stage = 0;
    nsvc = 0;
    conn_why = "none_yet";
    if (!dereg)
        O.keep = 1;
    finish_cleanup(0);
    O.keep = keep;
    registered = deregistered = sas_up = 0;
    nxs = 0;
    nc = nc_protected = 0;
    next_sc.set = 0;
    v6 = 0;
    pcscf_ip = 0;
    pcscf_port = 0;
    transport_unprot = transport_prot = 0;
    granted_expires = 0;
    has_isim = has_usim = id_from_isim = 0;
    isim_aid_len = 0;
    n_pcscf_ef = 0;
    memset(pcscf_ef, 0, sizeof(pcscf_ef));
    rx_len = 0;
    q_other = 0;
    xfrm_removed_sa = xfrm_removed_pol = xfrm_remove_errors = 0;
    memset(&sec, 0, sizeof(sec));
    memset(&E, 0, sizeof(E));
    DS.lost = 0;
}

// Waits ms (the control socket is served). Ends early: 1 on a signal or "quit", 2 when the
// settings file's state changes (was_up: what it said when the wait began), 3 when a client
// has said "register" or "deregister".
static int idle(u32 ms, int was_up)
{
    u32 start = now_ms(), last = start;
    int was_want = DS.want_reg;
    while (now_ms() - start < ms) {
        struct pollfd p[1 + WAIT_MORE];
        if (got_signal)
            return 1;
        if (DS.want_reg != was_want)
            return 3;
        p[0].fd = sig_pipe[0];
        p[0].events = POLLIN;
        p[0].revents = 0;
        DS.top_io = 1;
        int more = ctl_more(p + 1, WAIT_MORE);
        int r = poll(p, (nfds_t)(1 + more), 250);
        if (r > 0)
            ctl_served(p + 1, more);
        DS.top_io = 0;
        if (now_ms() - last >= 1000u) {
            last = now_ms();
            if ((env_peek(0) > 0) != was_up)
                return 2;
        }
    }
    return 0;
}

static int daemon_run(void)
{
    u32 wait_s = 0;
    u8 probe[4];
    for (int i = 0; i < CLIENTS; i++)
        cl[i].fd = -1;
    for (int i = 0; i < CONNS; i++)
        cn[i].fd = -1;
    shown_digits = 4;
    sa_extra_s = O.expires + 600u; // the SAs outlast the registration they protect; removed at its end
    o_begin("options");
    o_kv_u("wait_s", C.wait_s);
    o_kv_u("back_off_s", DS.backoff_s);
    o_kv_yes("emergency_list", DS.emergency[0] != 0);
    o_end();
    au_defaults();
    int bad = C.audio_file ? au_load(C.audio_file) : 0;
    o_begin("audio");
    o_kv_s("settings", !C.audio_file ? "built_in" : bad ? "unusable" : "file");
    if (bad > 0)
        o_kv_u("line", (u32)bad);
    o_end();
    if (bad)
        return result_word(RC_SETUP, RC_WORDS[RC_SETUP]);
    outputs_init();
    if (signals_init() || rnd(probe, sizeof(probe)) || ctl_open()) {
        o_begin("control");
        o_kv_s("socket", "failed");
        o_kv_u("errno", (u32)errno);
        o_end();
        return result_word(RC_SETUP, RC_WORDS[RC_SETUP]);
    }
    o_begin("control");
    o_kv_s("socket", "listening");
    o_end();
    wait_more = ctl_more;
    wait_served = ctl_served;
    hk_request = mt_request;
    hk_event = on_event;
    sdp_prefer_wb = 1;
    // What a run that was killed left: the rule and the table entry (as -C). Its SAs cannot be
    // found again (their SPIs were random): they end with their lifetime.
#ifdef IMS_REG_HOST
    if_index = 7;
#else
    if_index = if_nametoindex(O.iface);
#endif
    int left_rule = rt_rule(0, 0), left_entry = rt_entry(0, if_index != 0);
    nl_close();
    o_begin("leftovers");
    o_kv_s("rule", !left_rule ? "removed" : left_rule == -ENOENT ? "absent" : "failed");
    o_kv_s("table_entry", !left_entry ? "removed" : left_entry == -ESRCH || left_entry == -ENOENT ? "absent" : "failed");
    o_end();
    dereg_ms = 2000u;
    while (!got_signal) {
        const char *why;
        if (!DS.want_reg) {
            reg_set(RG_UNREGISTERED, "deregistered");
            wait_s = 0;
            idle(3600000u, env_peek(0) > 0);
            continue;
        }
        if (env_peek(0) <= 0) {
            reg_set(RG_UNREGISTERED, "ims_data_call_down");
            wait_s = 0;
            idle(3600000u, 0);
            continue;
        }
        reg_set(RG_REGISTERING, DS.reg_reason);
        int rc = do_register();
        if (rc == RC_OK && registered && sas_up) {
            wait_s = 0;
            kept_start();
            reg_set(RG_REGISTERED, "none");
            why = kept_loop();
            o_begin("registration lost");
            o_kv_s("reason", why);
            o_end();
            DS.reg = RG_UNREGISTERED; // commands are refused while the registration is taken down
            kept_end(str_eq(why, "stopping") || str_eq(why, "deregistered"));
            DS.reg = RG_REGISTERED;
        } else {
            why = got_signal ? "stopping" : rc == RC_OK ? "registered_without_sas" : "register_failed";
            o_begin("registration");
            o_kv_s("outcome", "failed");
            o_kv_u("code", (u32)rc);
            o_kv_s("word", RC_WORDS[rc < (int)COUNT(RC_WORDS) ? rc : 1]);
            o_end();
            DS.reg = RG_UNREGISTERED;
            kept_end(rc == RC_OK);
            DS.reg = RG_REGISTERING;
        }
        reg_set(RG_UNREGISTERED, why);
        if (got_signal)
            break;
        if (!DS.want_reg)
            continue;
        wait_s = !wait_s ? DS.backoff_s : wait_s * 2u > 900u ? 900u : wait_s * 2u;
        o_begin("retry");
        o_kv_u("in_s", wait_s);
        o_end();
        if (idle(wait_s * 1000u, 1) >= 2)
            wait_s = 0; // the data call went away (tried again as soon as it is back), or a client said so
    }
    reg_set(RG_UNREGISTERED, "stopping");
    for (int i = 0; i < CLIENTS; i++)
        ctl_drop(i);
    close_fd(&ctl_lis);
    if (!DS.init_name)
        unlink(DS.path);
    close_fd(&sig_pipe[0]);
    close_fd(&sig_pipe[1]);
    return result_word(RC_OK, "stopped");
}

// ---------------------------------------------------------------------------------------------
// -x: a client of a running imsd

// Whether the n bytes at p hold " cmd=". (memmem is not declared by every C library for the
// computer's build: glibc 2.31 has it under _GNU_SOURCE only.)
static int has_cmd(const char *p, size_t n)
{
    for (size_t i = 0; i + 5u <= n; i++)
        if (!memcmp(p + i, " cmd=", 5))
            return 1;
    return 0;
}

static int client_run(void)
{
    static char buf[4096];
    struct sockaddr_un a;
    struct tb b;
    size_t n = 0;
    int rc = 4, fd = socket(AF_UNIX, SOCK_STREAM, 0);
    u32 start = now_ms();
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, DS.path, strlen(DS.path));
    tb_init(&b, line, sizeof(line));
    tb_s(&b, DS.client_cmd);
    if (C.number_file) { // -c: the number of "dial" from a file, as ims-call's
        if (number_read())
            return result_word(RC_SETUP, "number_file_unusable");
        tb_s(&b, " number=");
        tb_s(&b, number);
        wipe(number, sizeof(number));
    }
    tb_s(&b, "\n");
    if (fd < 0 || b.over || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || write(fd, line, b.n) != (ssize_t)b.n) {
        wipe(line, sizeof(line));
        return result_word(RC_SETUP, "no_daemon");
    }
    wipe(line, sizeof(line));
    while (now_ms() - start < DS.client_wait * 1000u) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 200) <= 0)
            continue;
        ssize_t r = read(fd, buf + n, sizeof(buf) - 1u - n);
        if (r <= 0)
            break;
        n += (size_t)r;
        for (char *nl; (nl = memchr(buf, '\n', n)) != 0;) {
            size_t len = (size_t)(nl - buf);
            o_begin("<");
            o_c(' ');
            for (size_t i = 0; i < len; i++) { // the value of number= is not shown
                if (i + 7u <= len && !memcmp(buf + i, "number=", 7) && (i == 0 || buf[i - 1] == ' ')) {
                    o_s("number=#");
                    for (i += 7u; i < len && buf[i] != ' '; i++)
                        ;
                    i--;
                } else {
                    o_c(buf[i] >= 0x20 && buf[i] < 0x7f ? buf[i] : '?');
                }
            }
            o_end();
            if (len >= 3u && !memcmp(buf, "ok ", 3))
                rc = RC_OK;
            else if (len >= 6u && !memcmp(buf, "error ", 6) && has_cmd(buf, len))
                rc = RC_REJECTED;
            memmove(buf, nl + 1, n - len - 1u);
            n -= len + 1u;
        }
        if (n == sizeof(buf) - 1u)
            n = 0;
    }
    close(fd);
    wipe(buf, sizeof(buf));
    return result_word(rc, rc == RC_OK ? "ok" : rc == RC_REJECTED ? "refused" : "no_answer");
}

// ---------------------------------------------------------------------------------------------
// Options

static int d_usage(void)
{
    o_begin("usage [-u SOCKET | -s INIT_SOCKET_NAME] [-O UID] [-G GID] [-E NUMBER,NUMBER,...|none] [-B SECONDS] "
            "[-M SECONDS] [-w SECONDS] [-b MODE] "
            "[-j MILLISECONDS] [-n] [-f AUDIO_SETTINGS_FILE] [-d /dev/smdcntlN] [-e ENV] [-i IFACE] [-p IPV4[:PORT]] "
            "[-P PORT] [-T udp|tcp] [-t SECONDS] [-x EXPIRES] [-m IMEI_FILE] [-A USER_AGENT] [-D DOMAIN] [-U] [-N] [-v] "
            "| -X COMMAND [-c NUMBER_FILE] [-W SECONDS] [-u SOCKET] | -C [-i IFACE]");
    o_end();
    return result(RC_USAGE);
}

static int d_arg(const char *a, const char *b)
{
    u32 v;
    if (str_eq(a, "-U")) {
        O.usim_only = 1;
        return 1;
    }
    if (str_eq(a, "-u")) {
        if (!b || !ctl_path_ok(b))
            return -1;
        DS.path = b;
        return 2;
    }
    if (str_eq(a, "-O") || str_eq(a, "-G")) {
        if (!b || !parse_u32z(b, &v) || v > 0x7FFFFFFFu)
            return -1;
        *(a[1] == 'O' ? &DS.uid : &DS.gid) = (long)v;
        return 2;
    }
    if (str_eq(a, "-E")) {
        if (!b || !b[0] || strlen(b) > 200u)
            return -1;
        for (const char *p = b; *p && !str_eq(b, "none"); p++)
            if (!((*p >= '0' && *p <= '9') || (*p == ',' && p != b && p[-1] != ',' && p[1])))
                return -1;
        DS.emergency = str_eq(b, "none") ? "" : b;
        return 2;
    }
    if (str_eq(a, "-B") || str_eq(a, "-W") || str_eq(a, "-M")) {
        int w = a[1] == 'W', m = a[1] == 'M';
        if (!b || !parse_u32z(b, &v) || v < (m ? 0u : 1u) || v > (w ? 3600u : 600u))
            return -1;
        *(w ? &DS.client_wait : m ? &DS.media_s : &DS.backoff_s) = v;
        return 2;
    }
    if (str_eq(a, "-s")) { // the name of a socket init made: ANDROID_SOCKET_<name> holds its descriptor
        size_t n = b ? strlen(b) : 0;
        if (!n || n > 40u)
            return -1;
        for (size_t i = 0; i < n; i++)
            if (!((b[i] >= 'a' && b[i] <= 'z') || (b[i] >= '0' && b[i] <= '9') || b[i] == '-' || b[i] == '_'))
                return -1;
        DS.init_name = b;
        return 2;
    }
    if (str_eq(a, "-X")) {
        size_t n = b ? strlen(b) : 0;
        if (!n || n > 400u)
            return -1;
        for (size_t i = 0; i < n; i++)
            if (b[i] < 0x20 || b[i] > 0x7e)
                return -1;
        DS.client_cmd = b;
        return 2;
    }
    if (str_eq(a, "-k") || str_eq(a, "-6"))
        return -1;
    if (str_eq(a, "-w") || str_eq(a, "-b") || str_eq(a, "-j") || str_eq(a, "-n") || str_eq(a, "-f") || str_eq(a, "-c"))
        return call_arg(a, b);
    return 0;
}

int main(int argc, char **argv)
{
    C.length_s = 0;
    C.wait_s = 120;
    C.live = 1;
#ifdef IMS_REG_HOST
    if (argc < 2)
        return d_usage();
#endif
    if (!parse_args_with(argc, argv, d_arg) || O.want6 || O.pcscf_is6 || (C.number_file && !DS.client_cmd))
        return d_usage();
    if (DS.client_cmd)
        return client_run();
    return O.cleanup ? cleanup_only() : daemon_run();
}
