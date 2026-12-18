// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// ims-call: registers with IMS as ims-reg does, stays registered, places one voice call and
// exchanges RTP, then hangs up and de-registers. It reports only outcomes and counts.
//
// The registration is ims-reg's (ims-common.h, do_register): identity from the card, the policy
// rule and table entry, the P-CSCF, REGISTER, 401, AKA, the four SAs, the protected REGISTER.
// After its 200 this program keeps the SAs and:
//   1. Listens: UDP on both protected ports and TCP on the protected server port. Requests from
//      the P-CSCF are answered where they came from (over TCP on the same connection; over UDP
//      from the protected client port to the P-CSCF's protected server port, TS 33.203 7.1).
//      Unless -T udp, its own requests go over one TCP connection from the protected client port
//      to the P-CSCF's protected server port; when the P-CSCF closes it, a new one is made from
//      the same port and requests still waiting for a final answer are sent again, once.
//   2. SUBSCRIBE to the reg event (RFC 3680); each NOTIFY is answered 200 and its registration
//      state printed as a word.
//   3. REGISTER again before the registration ends (600 s before, or at half time when it lasts
//      1200 s or less) with a new Security-Client set (new SPIs, a new bound protected client
//      port; TS 24.229 5.1.1.4.1). 200: the SAs in use stay. 401: AKA again, four new SAs, the
//      REGISTER with the response goes over them, and after its 200 the old ones are removed.
//   4. With -c FILE (first line: the number, digits with an optional '+'; never printed): INVITE
//      with an SDP offer (AMR-WB and AMR, both payload formats, telephone-event). 100, 18x; PRACK
//      when a provisional answer asks for 100rel; 200: ACK (again for every repeated 200); the
//      timer of RFC 4028 refreshed by UPDATE (re-INVITE when the other side does not allow
//      UPDATE) when the 200 names this side as the refresher; BYE from the other side: 200; BYE
//      of its own -l seconds after the answer; CANCEL when no final answer came within -w seconds.
//      OPTIONS, UPDATE, INFO and a re-INVITE from the network get 200; other requests 405, 481,
//      486 or 501.
//   5. RTP from a UDP port on the IMS address (not inside the SAs: their policies name the
//      protected ports only), to the address and port of the SDP answer: the frames of -s FILE
//      (AMR or AMR-WB storage format, RFC 4867 5; played again from its start when it ends), or
//      without -s a SID frame every 160 ms. Payload format, mode set, ptime and the codec mode
//      request of the other side are honoured: a frame of a mode that may not be sent goes out as
//      NO_DATA. RTCP sender reports unless the answer sets both RS and RR to 0. Received frames
//      are written to -r FILE in storage format (NO_DATA for what did not arrive).
//      A WAV file after -s is encoded here, and a -r name that ends in .wav gets the other side's
//      sound decoded (ims-media.h: the codecs of third_party/, the sample rate converter, the
//      buffer that orders received frames). -a: the microphone is encoded and sent and the other
//      side is played on the earpiece (ims-audio.h; -f FILE has the sound card's settings).
//   6. BYE, de-REGISTER, and everything removed as ims-reg does. Also on SIGINT, SIGTERM, SIGHUP
//      and SIGQUIT (a second signal skips the BYE).
// Without -c it stays registered for -l seconds and de-registers.
//
// Output: "IMSC <step> key=value ...", last line "IMSC RESULT rc=<n> <word>". The rules of
// ims-reg's output hold: no identity, number, address, name, key or SPI is printed. The Reason and
// Warning of a refused or ended call are printed with every word that could hold an identifier,
// and every word with four digits in a row, as '#'.
//
// Not done: preconditions (RFC 3312; the offer has none and Supported does not name them), IPv6,
// an AUTS answer to a new challenge, a codec change in the middle of a call, incoming calls (486).
//
// Host build: -DIMS_REG_HOST, as ims-reg (hosttest/).
//
// imsd.c is built around this file (its main under another name, as hosttest/media_test.c is):
// the daemon uses the registration that is kept, the call, the media and the sound of this file,
// and adds what one call from a file does not need: the places marked "imsd" below (the hooks
// hk_request and hk_event, the dialog of a call that came in, hold, mute, DTMF, the reasons a
// call ended). In ims-call they stay unset and change nothing.

#ifndef OUT_PREFIX
#define OUT_PREFIX "IMSC "
#endif
#include "ims-common.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wunused-function" // some functions here are called by imsd.c only
#endif

// The header field that lists the proxies of a request, and the one of RFC 4028.
#define RT "Ro" "ute"
#define SE "Sess" "ion-Expires"

enum {
    RC_NOT_REGISTERED = 20, // the registration did not end with 200 (its line says why)
    RC_CALL_REJECTED = 21,  // a final answer to the INVITE other than 2xx
    RC_CALL_NO_ANSWER = 22, // no final answer within -w seconds (CANCEL sent when it could be)
    RC_NO_RTP = 23,         // answered, and not one RTP packet of the agreed payload type came
    RC_CALL_FAILED = 24,    // the INVITE could not be sent, or the answer's SDP could not be used
};

static struct {
    const char *number_file, *send_file, *recv_file, *audio_file;
    u32 length_s, wait_s, depth_ms;
    int sip_uri, mode_top, no_dtx, live;
} C = { 0, 0, 0, 0, 20, 45, 60, 0, -1, 0, 0 };

struct timer {
    int on;
    u32 at;
};

static void arm(struct timer *t, u32 at)
{
    t->on = 1;
    t->at = at;
}

static int due(struct timer *t, u32 now)
{
    if (!t->on || (int)(now - t->at) < 0)
        return 0;
    t->on = 0;
    return 1;
}

// ---------------------------------------------------------------------------------------------
// Dialogs and client transactions

#define URI_MAX 320
#define HOPS 8

struct dlg {
    char call_id[128], ltag[20], rtag[80];
    char to[URI_MAX];         // the To URI
    char from[URI_MAX];       // the From URI when it is not the IMPU (imsd: a call that came in, a hidden number)
    char target[URI_MAX];     // where requests inside the dialog go (the other side's Contact)
    char hops[HOPS][URI_MAX]; // the proxies of a request inside the dialog, in order
    int nhops;
    u32 lcseq;
};
static struct dlg call, sub;
static char svc[4][URI_MAX]; // the proxies the registration's 200 gave for new requests
static int nsvc;
static int use_tcp;

// imsd: hk_request sees every request of the network first (raw: the message, head octets of it
// are the head) and returns 1 when it has answered it; hk_event is told what happened.
enum {
    EV_PROVISIONAL,  // code: the status of a provisional answer to the INVITE
    EV_ANSWERED,     // the INVITE's 2xx
    EV_REINVITE,     // code: the final answer to an INVITE inside the call (0: none)
    EV_REMOTE_DIR,   // the other side's offer inside the call changed its direction (remote_dir)
    EV_NOTIFY,       // code: the reg event's state (0 active, 1 terminated, 2 other); m: the NOTIFY
    EV_REFRESH,      // code: 1 the REGISTER again was answered 200, 0 it was not
};
static int (*hk_request)(const char *method, size_t ml, const struct sipm *m, const char *raw, size_t head,
                         const char *body, size_t blen, int from);
static void (*hk_event)(int ev, int code, const struct sipm *m);

// Why the call ended (imsd reads it when the call's state is CS_DONE).
enum { END_NONE, END_REJECTED, END_NO_ANSWER, END_REMOTE_BYE, END_LOCAL_BYE, END_FAILED };
static int end_by, end_code;

// imsd: this side holds the call (hold_local), what the other side's last offer said about its
// direction (remote_dir: 0 sendrecv, 1 sendonly, 2 recvonly, 3 inactive), the microphone muted,
// the Privacy value of the INVITE (0: no such header field), an INVITE inside the call offers
// the agreed codec only, an offer's AMR-WB goes before its AMR, the To tag of answers.
static int hold_local, remote_dir, tx_mute, reinvite_agreed, sdp_prefer_wb;
static const char *inv_privacy = "none", *sdp_more, *resp_tag;

static int we_send(void) { return remote_dir == 0 || remote_dir == 2; }
static int we_receive(void) { return (remote_dir == 0 || remote_dir == 1) && !hold_local; }
static const char *sdp_dir_word(void)
{
    return we_send() ? (we_receive() ? "sendrecv" : "sendonly") : we_receive() ? "recvonly" : "inactive";
}

enum { K_REGISTER, K_SUBSCRIBE, K_INVITE, K_CANCEL, K_PRACK, K_UPDATE, K_BYE, K_COUNT };
static const char *const KIND_METHOD[] = { "REGISTER", "SUBSCRIBE", "INVITE", "CANCEL", "PRACK", "UPDATE", "BYE" };

struct ctx {
    int used, provisional;
    char branch[32];
    u32 cseq, start, next, interval;
    size_t len;
    char msg[6000];
};
static struct ctx tx[K_COUNT]; // one of each kind at a time

#define CONNS 4
static struct conn {
    int fd; // cn[0]: the connection to the P-CSCF (its descriptor is tcp_prot); the others accepted
    size_t n;
    char buf[16384];
} cn[CONNS];
static int lis = -1;
static const char *conn_why = "none_yet";
static u32 requests_in, answers_in;

static u32 conn_epoch; // counts the connections made to the P-CSCF: what was read from an older one is dropped

static int out_raw(const char *m, size_t len)
{
    if (!use_tcp) {
        struct sockaddr_storage to;
        socklen_t tl = addr_of(&to, 0, 0, sec.port_s);
        return sendto(fd_uc, m, len, 0, (struct sockaddr *)&to, tl) == (ssize_t)len ? 0 : -1;
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        if (tcp_prot >= 0 && tcp_dead(tcp_prot)) {
            tcp_abort(&tcp_prot);
            conn_why = "closed_by_peer";
        }
        if (tcp_prot < 0) {
            tcp_prot = tcp_connect(port_uc, sec.port_s);
            cn[0].n = 0;
            conn_epoch++;
            o_begin("reconnect");
            o_kv_s("reason", conn_why);
            o_kv_s("outcome", tcp_prot < 0 ? "failed" : "connected");
            o_end();
            if (tcp_prot < 0)
                return -1;
        }
        if (!send_all(tcp_prot, m, len))
            return 0;
        tcp_abort(&tcp_prot);
        conn_why = "send_failed";
    }
    return -1;
}

static struct ctx *tx_new(int kind, u32 cseq_n)
{
    struct ctx *t = &tx[kind];
    memset(t, 0, offsetof(struct ctx, msg));
    memcpy(t->branch, "z9hG4bK", 7);
    rand_hex(t->branch + 7, 8);
    t->cseq = cseq_n;
    return t;
}

// Sends the request built in tx[kind].msg and waits for its answers in the loop. 0 or -1.
static int tx_go(int kind, size_t len)
{
    struct ctx *t = &tx[kind];
    if (!len || len >= sizeof(t->msg))
        return -1;
    t->len = len;
    t->start = now_ms();
    t->interval = T1;
    t->next = t->start + T1;
    if (out_raw(t->msg, len))
        return -1;
    t->used = 1;
    return 0;
}

static void tb_contact(struct tb *b)
{
    tb_s(b, "Contact: <sip:");
    if (id_user[0]) {
        tb_s(b, id_user);
        tb_s(b, "@");
    }
    tb_local(b);
    tb_s(b, ":");
    tb_u(b, port_us);
    if (use_tcp)
        tb_s(b, ";transport=tcp");
    tb_s(b, ">;+g.3gpp.icsi-ref=\"urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel\";+sip.instance=\"<");
    tb_s(b, id_instance);
    tb_s(b, ">\"\r\n");
}

// The start of a request: request line, Via, Max-Forwards, the proxies (preloaded: the P-CSCF's
// protected server port and then what the registration gave; else the dialog's), From, To,
// Call-ID, CSeq.
static void req_begin(struct tb *b, const char *method, const char *uri, const char *branch, const struct dlg *d,
                      u32 cseq_n, int preloaded, int to_tag)
{
    tb_s(b, method);
    tb_s(b, " ");
    tb_s(b, uri);
    tb_s(b, " SIP/2.0\r\nVia: SIP/2.0/");
    tb_s(b, use_tcp ? "TCP " : "UDP ");
    tb_local(b);
    tb_s(b, ":");
    tb_u(b, port_us);
    tb_s(b, ";branch=");
    tb_s(b, branch);
    tb_s(b, ";rport\r\nMax-Forwards: 70\r\n");
    if (preloaded) {
        tb_s(b, RT ": <sip:");
        tb_ip(b, pcscf_ip);
        tb_s(b, ":");
        tb_u(b, sec.port_s);
        tb_s(b, use_tcp ? ";lr;transport=TCP>\r\n" : ";lr>\r\n");
        for (int i = 0; i < nsvc; i++) {
            tb_s(b, RT ": ");
            tb_s(b, svc[i]);
            tb_s(b, "\r\n");
        }
    } else {
        for (int i = 0; i < d->nhops; i++) {
            tb_s(b, RT ": ");
            tb_s(b, d->hops[i]);
            tb_s(b, "\r\n");
        }
    }
    tb_s(b, "From: <");
    tb_s(b, d->from[0] ? d->from : id_impu);
    tb_s(b, ">;tag=");
    tb_s(b, d->ltag);
    tb_s(b, "\r\nTo: <");
    tb_s(b, d->to);
    tb_s(b, ">");
    if (to_tag && d->rtag[0]) {
        tb_s(b, ";tag=");
        tb_s(b, d->rtag);
    }
    tb_s(b, "\r\nCall-ID: ");
    tb_s(b, d->call_id);
    tb_s(b, "\r\nCSeq: ");
    tb_u(b, cseq_n);
    tb_s(b, " ");
    tb_s(b, method);
    tb_s(b, "\r\n");
}

// The end of a request: User-Agent, P-Access-Network-Info, the security agreement (not in ACK
// and CANCEL, RFC 3329 2.6), the body. Returns the length, 0 on overflow.
static size_t req_end(struct tb *b, int secagree, const char *sdp)
{
    if (O.user_agent) {
        tb_s(b, "User-Agent: ");
        tb_s(b, O.user_agent);
        tb_s(b, "\r\n");
    }
    if (pani[0]) {
        tb_s(b, "P-Access-Network-Info: ");
        tb_s(b, pani);
        tb_s(b, "\r\n");
    }
    if (secagree) {
        tb_s(b, "Require: sec-agree\r\nProxy-Require: sec-agree\r\nSecurity-Verify: ");
        tb_s(b, sec_verify);
        tb_s(b, "\r\n");
    }
    if (sdp)
        tb_s(b, "Content-Type: application/sdp\r\n");
    tb_s(b, "Content-Length: ");
    tb_u(b, sdp ? (u32)strlen(sdp) : 0);
    tb_s(b, "\r\n\r\n");
    if (sdp)
        tb_s(b, sdp);
    return b->over ? 0 : b->n;
}

// The entries of every header field of that name (a list of addresses), in order.
static int uri_list(const struct sipm *m, const char *name, char out[][URI_MAX], int max)
{
    const struct hdr *h;
    int n = 0;
    for (int i = 0; (h = hdr_get(m, name, 0, i)) != 0; i++)
        for (size_t k = 0; k < h->vl;) {
            size_t e = k, s, t;
            int ina = 0, inq = 0;
            while (e < h->vl && (ina || inq || h->val[e] != ',')) {
                if (h->val[e] == '"')
                    inq = !inq;
                else if (!inq && h->val[e] == '<')
                    ina = 1;
                else if (!inq && h->val[e] == '>')
                    ina = 0;
                e++;
            }
            for (s = k; s < e && h->val[s] == ' '; s++)
                ;
            for (t = e; t > s && h->val[t - 1] == ' '; t--)
                ;
            if (t > s && t - s < URI_MAX && n < max) {
                memcpy(out[n], h->val + s, t - s);
                out[n++][t - s] = 0;
            }
            k = e + 1;
        }
    return n;
}

// A header field has this word in its comma-separated values.
static int has_token(const struct sipm *m, const char *name, const char *compact, const char *word)
{
    const struct hdr *h;
    for (int i = 0; (h = hdr_get(m, name, compact, i)) != 0; i++)
        for (size_t k = 0; k < h->vl;) {
            size_t e = k, s;
            while (e < h->vl && h->val[e] != ',')
                e++;
            for (s = k; s < e && h->val[s] == ' '; s++)
                ;
            size_t t = e;
            while (t > s && h->val[t - 1] == ' ')
                t--;
            if (ci_eqn(h->val + s, t - s, word))
                return 1;
            k = e + 1;
        }
    return 0;
}

// What a 1xx or 2xx with a To tag says about the dialog: the tag, the proxies (Record-... in
// reverse order) and the target (Contact).
static int hops_fixed; // imsd: the call's dialog is made; an answer inside it does not change its proxies (RFC 3261 12.2)

static void dialog_update(struct dlg *d, const struct sipm *m)
{
    const struct hdr *to = hdr_get(m, "To", "t", 0), *ct = hdr_get(m, "Contact", "m", 0);
    const char *v;
    size_t vl;
    char rr[HOPS][URI_MAX];
    if (to && param_get(to->val, to->vl, "tag", &v, &vl) && vl && vl < sizeof(d->rtag)) {
        memcpy(d->rtag, v, vl);
        d->rtag[vl] = 0;
    }
    int n = d == &call && hops_fixed ? 0 : uri_list(m, "Record-" RT, rr, HOPS);
    if (n) {
        for (int i = 0; i < n; i++)
            memcpy(d->hops[i], rr[n - 1 - i], URI_MAX);
        d->nhops = n;
    }
    if (ct) {
        const char *lt = memchr(ct->val, '<', ct->vl), *gt = lt ? memchr(lt, '>', ct->vl - (size_t)(lt - ct->val)) : 0;
        const char *s = lt && gt ? lt + 1 : ct->val;
        size_t l = lt && gt ? (size_t)(gt - s) : ct->vl;
        if (!(lt && gt))
            for (l = 0; l < ct->vl && s[l] != ';' && s[l] != ' ' && s[l] != ','; l++)
                ;
        if (l && l < URI_MAX) {
            memcpy(d->target, s, l);
            d->target[l] = 0;
        }
    }
    wipe(rr, sizeof(rr));
}

// ---------------------------------------------------------------------------------------------
// AMR and AMR-WB frames (RFC 4867): the storage format of a file, the two RTP payload formats

static const u16 NB_BITS[16] = { 95, 103, 118, 134, 148, 159, 204, 244, 39, 0, 0, 0, 0, 0, 0, 0 };
static const u16 WB_BITS[16] = { 132, 177, 253, 285, 317, 365, 397, 461, 477, 40, 0, 0, 0, 0, 0, 0 };
#define FT_NO_DATA 15u
#define FRAMES_MAX 12

static int ft_ok(int wb, u32 ft) { return wb ? ft <= 9u || ft >= 14u : ft <= 8u || ft == 15u; }
static int ft_speech(int wb, u32 ft) { return ft < (wb ? 9u : 8u); }
static u32 ft_bytes(int wb, u32 ft) { return ((wb ? WB_BITS : NB_BITS)[ft] + 7u) / 8u; }

struct bits {
    u8 *p;
    u32 n, cap;
};

static void bits_put(struct bits *b, u32 v, u32 count)
{
    while (count--) {
        if (b->n < b->cap && ((v >> count) & 1u))
            b->p[b->n >> 3] |= (u8)(0x80u >> (b->n & 7u));
        b->n++;
    }
}

static u32 bits_get(struct bits *b, u32 count)
{
    u32 v = 0;
    while (count--) {
        v = v << 1 | (b->n < b->cap ? (b->p[b->n >> 3] >> (7u - (b->n & 7u))) & 1u : 0u);
        b->n++;
    }
    return v;
}

// One RTP payload from nf storage frames (each: the frame's header octet and its data).
static size_t amr_pack(u8 *out, size_t cap, const u8 *const *fr, int nf, int wb, int octet)
{
    const u16 *nbits = wb ? WB_BITS : NB_BITS;
    memset(out, 0, cap);
    if (octet) {
        size_t n = 0;
        out[n++] = 0xF0; // no codec mode request
        for (int i = 0; i < nf; i++)
            out[n++] = (u8)((i + 1 < nf ? 0x80u : 0u) | (fr[i][0] & 0x7Cu));
        for (int i = 0; i < nf; i++) {
            u32 l = ft_bytes(wb, (fr[i][0] >> 3) & 15u);
            memcpy(out + n, fr[i] + 1, l);
            n += l;
        }
        return n;
    }
    struct bits b = { out, 0, (u32)cap * 8u };
    bits_put(&b, 15, 4);
    for (int i = 0; i < nf; i++) {
        bits_put(&b, i + 1 < nf ? 1 : 0, 1);
        bits_put(&b, (fr[i][0] >> 3) & 15u, 4);
        bits_put(&b, (fr[i][0] >> 2) & 1u, 1);
    }
    for (int i = 0; i < nf; i++) {
        u32 count = nbits[(fr[i][0] >> 3) & 15u];
        for (u32 k = 0; k < count; k++)
            bits_put(&b, (fr[i][1 + (k >> 3)] >> (7u - (k & 7u))) & 1u, 1);
    }
    return (b.n + 7u) / 8u;
}

// The storage frames of one RTP payload, into out; their number (0: not a payload of this
// format), their types in ft[], the codec mode request in *cmr.
static int amr_unpack(const u8 *p, size_t n, int wb, int octet, u8 *out, size_t cap, size_t *outn, u8 *ft, u32 *cmr)
{
    const u16 *nbits = wb ? WB_BITS : NB_BITS;
    u8 q[FRAMES_MAX];
    int nf = 0;
    size_t o = 0;
    *outn = 0;
    if (!n)
        return 0;
    if (octet) {
        size_t i = 1;
        *cmr = p[0] >> 4;
        for (;;) {
            if (i >= n || nf >= FRAMES_MAX)
                return 0;
            ft[nf] = (p[i] >> 3) & 15u;
            q[nf++] = (p[i] >> 2) & 1u;
            if (!(p[i++] & 0x80u))
                break;
        }
        for (int k = 0; k < nf; k++) {
            u32 l = ft_bytes(wb, ft[k]);
            if (!ft_ok(wb, ft[k]) || i + l > n || o + 1u + l > cap)
                return 0;
            out[o++] = (u8)(ft[k] << 3 | q[k] << 2);
            memcpy(out + o, p + i, l);
            if (l && (nbits[ft[k]] & 7u)) // the padding of a storage frame is zero bits
                out[o + l - 1u] &= (u8)(0xFF00u >> (nbits[ft[k]] & 7u));
            o += l;
            i += l;
        }
        *outn = o;
        return nf;
    }
    struct bits b = { (u8 *)(uintptr_t)p, 0, (u32)n * 8u };
    *cmr = bits_get(&b, 4);
    for (;;) {
        if (b.n + 6u > b.cap || nf >= FRAMES_MAX)
            return 0;
        u32 more = bits_get(&b, 1);
        ft[nf] = (u8)bits_get(&b, 4);
        q[nf++] = (u8)bits_get(&b, 1);
        if (!more)
            break;
    }
    for (int k = 0; k < nf; k++) {
        u32 count = nbits[ft[k]], l = (count + 7u) / 8u;
        if (!ft_ok(wb, ft[k]) || b.n + count > b.cap || o + 1u + l > cap)
            return 0;
        out[o++] = (u8)(ft[k] << 3 | q[k] << 2);
        memset(out + o, 0, l);
        for (u32 j = 0; j < count; j++)
            if (bits_get(&b, 1))
                out[o + (j >> 3)] |= (u8)(0x80u >> (j & 7u));
        o += l;
    }
    *outn = o;
    return nf;
}

#include "ims-media.h"
#include "ims-audio.h"

// ---------------------------------------------------------------------------------------------
// SDP: the offer, and what the answer agreed

#define PT_WB_BE 115
#define PT_WB_OA 116
#define PT_NB_BE 117
#define PT_NB_OA 118
#define PT_DTMF_WB 119
#define PT_DTMF_NB 120
#define SET_WB 0x007u // modes 0, 1, 2
#define SET_NB 0x095u // modes 0, 2, 4, 7

struct neg {
    int ok, pt, wb, octet, dtmf_pt, rtcp, has_set, dir; // dir: as remote_dir
    u32 ip, mode_set, ptime, maxptime;
    u16 port, rtcp_port;
};
static struct neg N;
static u32 sdp_id, sdp_ver;
static int nb_only; // the file to send is AMR: only AMR is offered
static u16 rtp_port;

static void sdp_codec(struct tb *b, int pt, int wb, int octet, u32 set)
{
    tb_s(b, "a=rtpmap:");
    tb_u(b, (u32)pt);
    tb_s(b, wb ? " AMR-WB/16000\r\na=fmtp:" : " AMR/8000\r\na=fmtp:");
    tb_u(b, (u32)pt);
    tb_s(b, octet ? " octet-align=1; mode-change-capability=2" : " octet-align=0; mode-change-capability=2");
    if (set) {
        const char *sep = "; mode-set=";
        for (u32 m = 0; m < 9u; m++)
            if (set & (1u << m)) {
                tb_s(b, sep);
                tb_u(b, m);
                sep = ",";
            }
    }
    tb_s(b, "\r\n");
}

// The offer; or, for a request of the other side inside the call, what was agreed.
static size_t sdp_build(char *out, size_t cap, int agreed)
{
    struct tb b;
    tb_init(&b, out, cap);
    tb_s(&b, "v=0\r\no=- ");
    tb_u(&b, sdp_id);
    tb_s(&b, " ");
    tb_u(&b, ++sdp_ver);
    tb_s(&b, " IN IP4 ");
    tb_ip(&b, E.ip);
    tb_s(&b, "\r\ns=-\r\nc=IN IP4 ");
    tb_ip(&b, E.ip);
    tb_s(&b, "\r\nb=AS:49\r\nt=0 0\r\nm=audio ");
    tb_u(&b, rtp_port);
    tb_s(&b, " RTP/AVP");
    if (agreed) {
        tb_s(&b, " ");
        tb_u(&b, (u32)N.pt);
        if (N.dtmf_pt >= 0) {
            tb_s(&b, " ");
            tb_u(&b, (u32)N.dtmf_pt);
        }
    } else {
        tb_s(&b, nb_only ? " 117 118 120" : " 115 116 117 118 119 120");
    }
    tb_s(&b, "\r\nb=AS:49\r\nb=RS:0\r\nb=RR:0\r\na=");
    tb_s(&b, sdp_dir_word());
    tb_s(&b, "\r\na=ptime:20\r\na=maxptime:240\r\n");
    if (agreed) {
        sdp_codec(&b, N.pt, N.wb, N.octet, N.has_set ? N.mode_set : 0);
        if (N.dtmf_pt >= 0) {
            tb_s(&b, "a=rtpmap:");
            tb_u(&b, (u32)N.dtmf_pt);
            tb_s(&b, N.wb ? " telephone-event/16000\r\n" : " telephone-event/8000\r\n");
        }
    } else {
        if (!nb_only) {
            sdp_codec(&b, PT_WB_BE, 1, 0, SET_WB);
            sdp_codec(&b, PT_WB_OA, 1, 1, SET_WB);
        }
        sdp_codec(&b, PT_NB_BE, 0, 0, SET_NB);
        sdp_codec(&b, PT_NB_OA, 0, 1, SET_NB);
        if (!nb_only)
            tb_s(&b, "a=rtpmap:119 telephone-event/16000\r\n");
        tb_s(&b, "a=rtpmap:120 telephone-event/8000\r\n");
    }
    if (sdp_more)
        tb_s(&b, sdp_more);
    return b.over ? 0 : b.n;
}

static int starts(const char *s, size_t n, const char *word)
{
    size_t l = strlen(word);
    return n >= l && ci_eqn(s, l, word);
}

// The audio part of an SDP answer: the first AMR-WB or AMR payload type of its m= line.
static int sdp_parse(const char *s, size_t n, struct neg *g)
{
    struct {
        u32 pt, set;
        int kind, octet, has_set; // kind 1 AMR-WB, 2 AMR, 3 telephone-event/16000, 4 telephone-event/8000
    } p[16];
    int np = 0, in_audio = 0, after = 0, rs = -1, rr = -1;
    u32 ip = 0, v;
    memset(g, 0, sizeof(*g));
    memset(p, 0, sizeof(p));
    g->ptime = 20;
    g->dtmf_pt = -1;
    for (size_t i = 0; i < n;) {
        const char *l = s + i, *nlp = memchr(l, '\n', n - i);
        size_t ll = nlp ? (size_t)(nlp - l) : n - i;
        i += ll + 1u;
        if (ll && l[ll - 1] == '\r')
            ll--;
        if (after || ll < 2u || l[1] != '=')
            continue;
        if (l[0] == 'm') {
            if (in_audio) {
                after = 1; // another medium: not looked at
                continue;
            }
            if (!starts(l, ll, "m=audio "))
                continue;
            size_t k = 8, e = k;
            while (e < ll && l[e] != ' ' && l[e] != '/')
                e++;
            if (!parse_u32(l + k, e - k, &v) || v > 65535u)
                return 0;
            g->port = (u16)v;
            in_audio = 1;
            for (int word = 0; e < ll;) { // the transport, then the payload types
                while (e < ll && l[e] != ' ')
                    e++;
                while (e < ll && l[e] == ' ')
                    e++;
                k = e;
                while (e < ll && l[e] != ' ')
                    e++;
                if (word++ && e > k && np < 16 && parse_u32(l + k, e - k, &v))
                    p[np++].pt = v;
            }
        } else if (starts(l, ll, "c=IN IP4 ")) {
            size_t e = 9;
            while (e < ll && l[e] != ' ' && l[e] != '/')
                e++;
            parse_ipv4(l + 9, e - 9u, &ip);
        } else if (ll == 10u && (starts(l, ll, "a=sendrecv") || starts(l, ll, "a=sendonly") || starts(l, ll, "a=recvonly") ||
                                 starts(l, ll, "a=inactive"))) {
            g->dir = lower(l[2]) == 'i' ? 3 : lower(l[2]) == 'r' ? 2 : lower(l[6]) == 'o' ? 1 : 0;
        } else if (in_audio && starts(l, ll, "b=RS:") && parse_u32(l + 5, ll - 5u, &v)) {
            rs = (int)(v > 0);
        } else if (in_audio && starts(l, ll, "b=RR:") && parse_u32(l + 5, ll - 5u, &v)) {
            rr = (int)(v > 0);
        } else if (in_audio && starts(l, ll, "a=ptime:") && parse_u32(l + 8, ll - 8u, &v)) {
            g->ptime = v;
        } else if (in_audio && starts(l, ll, "a=maxptime:") && parse_u32(l + 11, ll - 11u, &v)) {
            g->maxptime = v;
        } else if (in_audio && starts(l, ll, "a=rtcp:")) {
            size_t e = 7;
            while (e < ll && l[e] >= '0' && l[e] <= '9')
                e++;
            if (parse_u32(l + 7, e - 7u, &v) && v && v <= 65535u)
                g->rtcp_port = (u16)v;
        } else if (in_audio && (starts(l, ll, "a=rtpmap:") || starts(l, ll, "a=fmtp:"))) {
            int map = l[2] == 'r' || l[2] == 'R';
            size_t k = map ? 9u : 7u, e = k;
            while (e < ll && l[e] != ' ')
                e++;
            if (!parse_u32(l + k, e - k, &v))
                continue;
            for (int j = 0; j < np; j++) {
                if (p[j].pt != v)
                    continue;
                const char *a = l + e;
                size_t al = ll - e;
                while (al && *a == ' ') {
                    a++;
                    al--;
                }
                if (map) {
                    p[j].kind = starts(a, al, "AMR-WB/16000") ? 1 : starts(a, al, "AMR/8000") ? 2
                                : starts(a, al, "telephone-event/16000") ? 3 : starts(a, al, "telephone-event/8000") ? 4 : 0;
                } else {
                    const char *pv;
                    size_t pl;
                    if (param_get(a, al, "octet-align", &pv, &pl))
                        p[j].octet = pl == 1u && pv[0] == '1';
                    for (size_t x = 0; x + 9u <= al; x++)
                        if (ci_eqn(a + x, 9, "mode-set=") && (x == 0 || a[x - 1] == ';' || a[x - 1] == ' ')) {
                            p[j].has_set = 1;
                            for (x += 9u; x < al && ((a[x] >= '0' && a[x] <= '9') || a[x] == ','); x++)
                                if (a[x] != ',' && a[x] <= '8')
                                    p[j].set |= 1u << (a[x] - '0');
                        }
                }
            }
        }
    }
    for (int pass = sdp_prefer_wb ? 1 : 0; pass < 3 && !g->ok; pass += pass ? 1 : 3)
        for (int j = 0; j < np && !g->ok; j++)
            if (pass ? p[j].kind == pass : p[j].kind == 1 || p[j].kind == 2) {
                g->ok = 1;
                g->pt = (int)p[j].pt;
                g->wb = p[j].kind == 1;
                g->octet = p[j].octet;
                g->has_set = p[j].has_set;
                g->mode_set = p[j].has_set ? p[j].set : g->wb ? SET_WB : SET_NB;
            }
    for (int j = 0; j < np; j++)
        if (g->ok && p[j].kind == (g->wb ? 3 : 4))
            g->dtmf_pt = (int)p[j].pt;
    g->ip = ip;
    g->rtcp = !(rs == 0 && rr == 0);
    if (!g->rtcp_port)
        g->rtcp_port = (u16)(g->port + 1u);
    if (!g->ok || !g->port || !ip || g->ptime < 20u || g->ptime > 20u * FRAMES_MAX || g->ptime % 20u)
        g->ok = 0;
    return g->ok;
}

// ---------------------------------------------------------------------------------------------
// RTP and RTCP (RFC 3550)

static struct {
    int fd, fd_rtcp, rec_fd, sending, rec_header;
    u32 ssrc, ts, tick, loops;
    u16 seq;
    struct timer next, rtcp_next;
    u32 known_ms;                                 // when the answer's SDP was read
    u32 sent, sent_octets, blocked_set, blocked_cmr, send_errors;
    u32 recv, early, other_source, malformed, other_pt, dtmf, late, filled;
    u32 base_seq, max_seq, cycles, jitter_q4, last_transit, last_ts, their_ssrc, first_ms;
    int has_last;
    u32 modes, cmrs, pts[8], npts, cmr;           // modes and requests seen (bit per value); the last request
    u32 rtcp_sent, rtcp_recv;
    u32 file_len, file_pos, file_first, file_frames;
    int file_wb, file_ok;
    // Sound that is encoded here (-s with a WAV file, or the microphone of -a) and decoded here (-r with a
    // name that ends in .wav, or the earpiece of -a)
    int file_wav, encoding, decoding, rec_wav, spoke, codec_failed;
    struct wav wav;
    struct rs wav_rs;
    u32 wav_pos, rec_octets;
    struct timer play;
    u32 enc_frames, enc_speech, enc_sid, enc_silent, enc_modes;
} R = { .fd = -1, .fd_rtcp = -1, .rec_fd = -1, .cmr = 15 };

static u8 sfile[16u * 1024u * 1024u];
static const char *send_file_why = "not_amr_not_wav";
static const u8 FRAME_NO_DATA[1] = { 0x7C };
static const u8 FRAME_SID_WB[6] = { 9u << 3 | 4u, 0, 0, 0, 0, 0x10 }; // SID_UPDATE, all parameters 0
static const u8 FRAME_SID_NB[6] = { 8u << 3 | 4u, 0, 0, 0, 0, 0x10 };

static void put32(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24);
    p[1] = (u8)(v >> 16);
    p[2] = (u8)(v >> 8);
    p[3] = (u8)v;
}

static u32 get32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

// -s: the whole file in memory (at most the buffer; cut at a frame's end). 0, or -1.
static int send_file_load(void)
{
    int fd = open(C.send_file, O_RDONLY | O_CLOEXEC);
    size_t n = 0;
    while (fd >= 0 && n < sizeof(sfile)) {
        ssize_t r = read(fd, sfile + n, sizeof(sfile) - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        n += (size_t)r;
    }
    if (fd >= 0)
        close(fd);
    if (n >= 4u && !memcmp(sfile, "RIFF", 4)) {
        send_file_why = wav_parse(sfile, n, &R.wav);
        R.file_wav = !send_file_why;
        return R.file_wav ? 0 : -1;
    }
    if (n >= 9u && !memcmp(sfile, "#!AMR-WB\n", 9)) {
        R.file_wb = 1;
        R.file_first = 9;
    } else if (n >= 6u && !memcmp(sfile, "#!AMR\n", 6)) {
        R.file_first = 6;
    } else {
        return -1;
    }
    u32 pos = R.file_first;
    while (pos < n) {
        u32 ft = (sfile[pos] >> 3) & 15u;
        if (!ft_ok(R.file_wb, ft) || pos + 1u + ft_bytes(R.file_wb, ft) > n)
            break;
        pos += 1u + ft_bytes(R.file_wb, ft);
        R.file_frames++;
    }
    R.file_len = pos;
    R.file_pos = R.file_first;
    R.file_ok = R.file_frames > 0;
    return R.file_ok ? 0 : -1;
}

// The RTP port (even) and the RTCP port after it, on the IMS address.
static int rtp_open(void)
{
    for (int i = 0; i < 40 && R.fd < 0; i++) {
        u16 p = (u16)((33000u + rnd32() % 28000u) & ~1u), got;
        R.fd = sock_new_family(0, SOCK_DGRAM, p, &got);
        if (R.fd < 0)
            continue;
        R.fd_rtcp = sock_new_family(0, SOCK_DGRAM, (u16)(p + 1u), 0);
        if (R.fd_rtcp < 0) {
            close_fd(&R.fd);
            continue;
        }
        rtp_port = got;
    }
    if (R.fd < 0)
        return -1;
    fcntl(R.fd, F_SETFL, fcntl(R.fd, F_GETFL) | O_NONBLOCK);
    fcntl(R.fd_rtcp, F_SETFL, fcntl(R.fd_rtcp, F_GETFL) | O_NONBLOCK);
    R.ssrc = rnd32();
    R.seq = (u16)rnd32();
    R.ts = rnd32();
    return 0;
}

static void rtp_to(struct sockaddr_in *a, u16 port) { sin_of(a, N.ip, port); }

// The next frame to send and whether it may go out as it is.
static const u8 *next_frame(void)
{
    if (!R.file_ok || R.file_wb != N.wb)
        return N.wb ? FRAME_SID_WB : FRAME_SID_NB;
    if (R.file_pos >= R.file_len) {
        R.file_pos = R.file_first;
        R.loops++;
    }
    const u8 *f = sfile + R.file_pos;
    u32 ft = (f[0] >> 3) & 15u;
    R.file_pos += 1u + ft_bytes(N.wb, ft);
    if (ft_speech(N.wb, ft)) {
        if (!(N.mode_set & (1u << ft))) {
            R.blocked_set++;
            return FRAME_NO_DATA;
        }
        if (R.cmr < 15u && ft > R.cmr) {
            R.blocked_cmr++;
            return FRAME_NO_DATA;
        }
    }
    return f;
}

// 20 ms of the sound to send, at the codec's rate: the microphone, or the WAV file (again from
// its start when it ends).
static void sound_next(s16 *pcm, u32 n)
{
    if (!R.file_wav) {
        au_capture(pcm, n);
        return;
    }
    for (u32 got = 0; got < n;) {
        s16 in[256];
        u32 room = rs_room(&R.wav_rs), k = room < COUNT(in) ? room : (u32)COUNT(in);
        got += rs_pull(&R.wav_rs, pcm + got, n - got);
        if (got == n)
            break;
        for (u32 i = 0; i < k; i++) {
            in[i] = wav_sample(&R.wav, R.wav_pos++);
            if (R.wav_pos >= R.wav.frames) {
                R.wav_pos = 0;
                R.loops++;
            }
        }
        rs_push(&R.wav_rs, in, k);
    }
}

// The next frame, encoded here. The mode: -b, or 12.65 kbit/s (AMR-WB) and 12.2 kbit/s (AMR), lowered to
// what the answer's mode set and the other side's last codec mode request allow. An answer without a mode
// set allows every mode.
static const u8 *encode_next(u8 *out)
{
    s16 pcm[PCM_FRAME_MAX];
    u32 all = N.wb ? 0x1FFu : 0xFFu, want = C.mode_top >= 0 ? (u32)C.mode_top : N.wb ? 2u : 7u;
    u32 mode = codec_mode(N.has_set ? N.mode_set & all : all, want > (N.wb ? 8u : 7u) ? (N.wb ? 8u : 7u) : want, R.cmr);
    sound_next(pcm, N.wb ? 320u : 160u);
    if (tx_mute || hold_local) // imsd: the microphone is read and silence is encoded
        memset(pcm, 0, sizeof(pcm));
    codec_encode(mode, pcm, out);
    u32 ft = (out[0] >> 3) & 15u;
    R.enc_frames++;
    if (ft_speech(N.wb, ft)) {
        R.enc_speech++;
        R.enc_modes |= 1u << ft;
    } else if (ft == FT_NO_DATA) {
        R.enc_silent++;
    } else {
        R.enc_sid++;
    }
    return out;
}

// imsd: digits sent as telephone-events (RFC 4733) in place of the sound: every packet interval
// one packet with the event's first timestamp and the duration so far, the marker in the first,
// the last one three times with the end bit, then a pause before the next digit.
static struct {
    char q[36];
    u32 n, at, ticks, total, pause, gap, ts, events, packets;
} DT;

static int dtmf_code(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c == '*' ? 10 : c == '#' ? 11 : lower(c) >= 'a' && lower(c) <= 'd' ? 12 + lower(c) - 'a'
           : -1;
}

// Queues digits; each lasts ms. 0, or -1 (no telephone-event agreed, a character that is no digit,
// more than the queue holds).
static int dtmf_queue(const char *d, size_t n, u32 ms)
{
    u32 step = N.ptime ? N.ptime : 20u;
    if (!N.ok || N.dtmf_pt < 0 || !n || DT.n + n > sizeof(DT.q))
        return -1;
    for (size_t i = 0; i < n; i++)
        if (dtmf_code(d[i]) < 0)
            return -1;
    memcpy(DT.q + DT.n, d, n);
    DT.n += (u32)n;
    DT.total = (ms + step - 1u) / step < 2u ? 2u : (ms + step - 1u) / step;
    DT.pause = (80u + step - 1u) / step;
    return 0;
}

// One packet interval: 1 when it belongs to a digit or to the pause after one (no sound goes out).
static int dtmf_tick(u32 samples)
{
    u8 pkt[16];
    struct sockaddr_in to;
    if (DT.at >= DT.n) {
        if (DT.n) {
            wipe(DT.q, sizeof(DT.q));
            DT.n = DT.at = 0;
        }
        return 0;
    }
    if (DT.gap) {
        if (!--DT.gap) {
            DT.at++;
            DT.ticks = 0;
        }
        return 1;
    }
    if (!DT.ticks)
        DT.ts = R.ts;
    DT.ticks++;
    int end = DT.ticks >= DT.total;
    u32 dur = DT.ticks * samples > 0xFFFFu ? 0xFFFFu : DT.ticks * samples;
    rtp_to(&to, N.port);
    for (int k = 0; k < (end ? 3 : 1); k++) {
        pkt[0] = 0x80;
        pkt[1] = (u8)((DT.ticks == 1u ? 0x80u : 0u) | (u32)N.dtmf_pt);
        pkt[2] = (u8)(R.seq >> 8);
        pkt[3] = (u8)R.seq;
        put32(pkt + 4, DT.ts);
        put32(pkt + 8, R.ssrc);
        pkt[12] = (u8)dtmf_code(DT.q[DT.at]);
        pkt[13] = (u8)((end ? 0x80u : 0u) | 10u);
        pkt[14] = (u8)(dur >> 8);
        pkt[15] = (u8)dur;
        if (sendto(R.fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)sizeof(pkt)) {
            R.sent++;
            DT.packets++;
        } else {
            R.send_errors++;
        }
        R.seq++;
    }
    if (end) {
        DT.gap = DT.pause;
        DT.events++;
    }
    return 1;
}

static void rtp_send_due(u32 now)
{
    u32 per = N.ptime / 20u, samples = (N.wb ? 320u : 160u) * per;
    int from_file = R.file_ok && R.file_wb == N.wb;
    while (R.sending && due(&R.next, now)) {
        const u8 *fr[FRAMES_MAX];
        u8 pkt[12 + 2 + FRAMES_MAX * 62], enc[FRAMES_MAX][FRAME_OCTETS_MAX];
        int nf = 0, send = from_file, speech = 0, start = !R.sent;
        if (R.encoding) { // a packet when one of its frames is speech or SID; the marker where speech starts again
            for (; nf < (int)per; nf++) {
                fr[nf] = encode_next(enc[nf]);
                send |= fr[nf][0] != FRAME_NO_DATA[0];
                speech |= ft_speech(N.wb, (fr[nf][0] >> 3) & 15u);
            }
            start |= speech && !R.spoke;
            R.spoke = speech;
        } else if (from_file)
            for (; nf < (int)per; nf++)
                fr[nf] = next_frame();
        else if ((R.tick * per) % 8u < per) { // comfort noise: one SID frame every 160 ms
            fr[nf++] = next_frame();
            send = 1;
        }
        if (!we_send()) // imsd: the other side holds the call
            send = 0;
        else if (dtmf_tick(samples))
            send = 0;
        if (send) {
            struct sockaddr_in to;
            pkt[0] = 0x80;
            pkt[1] = (u8)((start ? 0x80u : 0u) | (u32)N.pt);
            pkt[2] = (u8)(R.seq >> 8);
            pkt[3] = (u8)R.seq;
            put32(pkt + 4, R.ts);
            put32(pkt + 8, R.ssrc);
            size_t pl = amr_pack(pkt + 12, sizeof(pkt) - 12u, fr, nf, N.wb, N.octet);
            rtp_to(&to, N.port);
            if (sendto(R.fd, pkt, 12u + pl, 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)(12u + pl)) {
                R.sent++;
                R.sent_octets += (u32)pl;
            } else {
                R.send_errors++;
            }
            R.seq++;
        }
        R.ts += samples;
        R.tick++;
        u32 at = R.next.at + 20u * per;
        if ((int)(now - at) > 200) // far behind (the program was held up): no burst
            at = now + 20u * per;
        arm(&R.next, at);
    }
}

// A sender report with one reception block once something was received, an SDES CNAME (random)
// and, at the end, BYE.
static void rtcp_send(int bye)
{
    static char cname[9];
    u8 p[96];
    struct timespec ts;
    struct sockaddr_in to;
    u32 n = 0, rc = R.recv ? 1u : 0u;
    if (!N.rtcp || !N.ok)
        return;
    if (!cname[0])
        rand_hex(cname, 4);
    clock_gettime(CLOCK_REALTIME, &ts);
    p[n++] = (u8)(0x80u | rc);
    p[n++] = 200;
    p[n++] = 0;
    p[n++] = (u8)(6u + 6u * rc);
    put32(p + n, R.ssrc);
    put32(p + n + 4, (u32)ts.tv_sec + 2208988800u);
    put32(p + n + 8, (u32)(((u64)ts.tv_nsec << 32) / 1000000000u));
    put32(p + n + 12, R.ts);
    put32(p + n + 16, R.sent);
    put32(p + n + 20, R.sent_octets);
    n += 24u;
    if (rc) {
        u32 ext = R.cycles + R.max_seq, expected = ext - R.base_seq + 1u;
        u32 lost = expected > R.recv ? expected - R.recv : 0;
        put32(p + n, R.their_ssrc);
        put32(p + n + 4, lost & 0xFFFFFFu);
        put32(p + n + 8, ext);
        put32(p + n + 12, R.jitter_q4 >> 4);
        put32(p + n + 16, 0);
        put32(p + n + 20, 0);
        n += 24u;
    }
    p[n++] = 0x81;
    p[n++] = 202;
    p[n++] = 0;
    p[n++] = 4;
    put32(p + n, R.ssrc);
    n += 4u;
    p[n++] = 1;
    p[n++] = 8;
    memcpy(p + n, cname, 8);
    n += 8u;
    p[n++] = 0;
    p[n++] = 0;
    if (bye) {
        p[n++] = 0x81;
        p[n++] = 203;
        p[n++] = 0;
        p[n++] = 1;
        put32(p + n, R.ssrc);
        n += 4u;
    }
    rtp_to(&to, N.rtcp_port);
    if (sendto(R.fd_rtcp, p, n, 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)n)
        R.rtcp_sent++;
}

static void rec_write(const u8 *p, size_t n)
{
    while (R.rec_fd >= 0 && n) {
        ssize_t r = write(R.rec_fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            close_fd(&R.rec_fd);
            break;
        }
        p += r;
        n -= (size_t)r;
    }
}

static void rtp_receive(u32 now)
{
    u8 p[1600], frames[FRAMES_MAX * 62], ft[FRAMES_MAX];
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    ssize_t r = recvfrom(R.fd, p, sizeof(p), 0, (struct sockaddr *)&from, &fl);
    size_t n = r > 0 ? (size_t)r : 0, hl, fn;
    u32 cmr = 15;
    if (r <= 0)
        return;
    if (!N.ok) {
        R.early++;
        return;
    }
    if (ntohl(from.sin_addr.s_addr) != N.ip) {
        R.other_source++;
        return;
    }
    hl = 12u + 4u * (p[0] & 15u);
    if (n >= hl + 4u && (p[0] & 0x10u))
        hl += 4u + 4u * ((size_t)p[hl + 2] << 8 | p[hl + 3]);
    if (n >= 12u && (p[0] & 0x20u) && p[n - 1] < n)
        n -= p[n - 1];
    if (n < hl || (p[0] >> 6) != 2u) {
        R.malformed++;
        return;
    }
    u32 pt = p[1] & 0x7Fu, seq = (u32)p[2] << 8 | p[3], ts = get32(p + 4);
    u32 i;
    for (i = 0; i < R.npts && R.pts[i] != pt; i++)
        ;
    if (i == R.npts && R.npts < COUNT(R.pts))
        R.pts[R.npts++] = pt;
    if ((int)pt == N.dtmf_pt) {
        R.dtmf++;
        return;
    }
    if ((int)pt != N.pt) {
        R.other_pt++;
        return;
    }
    int nf = amr_unpack(p + hl, n - hl, N.wb, N.octet, frames, sizeof(frames), &fn, ft, &cmr);
    if (!nf) {
        R.malformed++;
        return;
    }
    // Sequence numbers, loss and jitter as RFC 3550 A.1, A.3 and A.8 have them.
    u32 rate_ms = N.wb ? 16u : 8u, transit = now * rate_ms - ts, samples = N.wb ? 320u : 160u;
    int in_order = 1;
    if (!R.recv) {
        R.base_seq = R.max_seq = seq;
        R.first_ms = now - R.known_ms;
    } else {
        u32 d = (seq - R.max_seq) & 0xFFFFu;
        if (d && d < 0x8000u) {
            if (seq < R.max_seq)
                R.cycles += 0x10000u;
            R.max_seq = seq;
        } else {
            in_order = 0;
            R.late++;
        }
        int dj = (int)(transit - R.last_transit);
        R.jitter_q4 += (u32)(dj < 0 ? -dj : dj) - ((R.jitter_q4 + 8u) >> 4);
    }
    R.last_transit = transit;
    R.recv++;
    R.their_ssrc = get32(p + 8);
    R.cmr = cmr;
    R.cmrs |= 1u << cmr;
    for (int k = 0; k < nf; k++)
        R.modes |= 1u << ft[k];
    if (R.decoding)
        jb_put(N.wb, ts, frames, nf);
    if (!in_order || R.rec_fd < 0 || R.rec_wav)
        return;
    if (!R.rec_header) {
        rec_write((const u8 *)(N.wb ? "#!AMR-WB\n" : "#!AMR\n"), N.wb ? 9 : 6);
        R.rec_header = 1;
    }
    if (R.has_last) { // what did not arrive between the last frame written and this one
        u32 gap = (ts - R.last_ts) / samples;
        if ((int)(ts - R.last_ts) > 0 && gap <= 250u)
            for (; gap; gap--, R.filled++)
                rec_write(FRAME_NO_DATA, 1);
    }
    rec_write(frames, fn);
    R.last_ts = ts + (u32)nf * samples;
    R.has_last = 1;
}

// Every 20 ms: the next frame of the other side, decoded, to the WAV file of -r and to the earpiece.
static void play_due(u32 now)
{
    if (!R.play.on || (int)(now - R.play.at) < 0)
        return;
    for (int k = 0; k < 16; k++) // what has arrived by now is put in order first
        rtp_receive(now);
    while (due(&R.play, now)) {
        s16 pcm[PCM_FRAME_MAX];
        u8 le[2u * PCM_FRAME_MAX];
        int live = jb_get(N.wb, pcm);
        if (live && R.rec_wav && R.rec_fd >= 0) {
            for (u32 i = 0; i < J.samples; i++) {
                le[2u * i] = (u8)pcm[i];
                le[2u * i + 1u] = (u8)((u16)pcm[i] >> 8);
            }
            rec_write(le, 2u * J.samples);
            R.rec_octets += 2u * J.samples;
        }
        if (C.live)
            au_play(pcm, J.samples);
        u32 at = R.play.at + 20u;
        if ((int)(now - at) > 200)
            at = now + 20u;
        arm(&R.play, at);
    }
}

// The answer is there: what this side encodes and decodes is set up for the codec agreed.
static void sound_start(u32 now)
{
    int enc = R.file_wav || (C.live && !C.send_file), dec = C.live || (C.recv_file && R.rec_wav);
    u32 rate = N.wb ? 16000u : 8000u;
    if ((!enc && !dec) || R.encoding || R.decoding || R.codec_failed)
        return;
    if (codec_open(N.wb, !C.no_dtx) || (R.file_wav && rs_init(&R.wav_rs, R.wav.rate, rate))) {
        R.codec_failed = 1;
        return;
    }
    if (C.live)
        au_start(rate);
    R.encoding = enc;
    R.decoding = dec;
    if (dec) {
        jb_init(N.wb, (C.depth_ms + 19u) / 20u);
        if (R.rec_wav && R.rec_fd >= 0) {
            u8 h[44];
            wav_header(h, rate, 0);
            rec_write(h, sizeof(h));
        }
        arm(&R.play, now + 20u);
    }
}

static void sound_stop(void)
{
    R.play.on = 0;
    if (R.rec_wav && R.rec_fd >= 0 && R.decoding) { // the sizes of the header, now that they are known
        u8 h[44];
        wav_header(h, N.wb ? 16000u : 8000u, R.rec_octets);
        if (lseek(R.rec_fd, 0, SEEK_SET) == 0)
            rec_write(h, sizeof(h));
        close_fd(&R.rec_fd);
    }
    au_stop();
    R.encoding = R.decoding = 0;
    rs_free(&R.wav_rs);
    codec_close();
}

static void rtcp_receive(void)
{
    u8 p[1600];
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    ssize_t r = recvfrom(R.fd_rtcp, p, sizeof(p), 0, (struct sockaddr *)&from, &fl);
    if (r >= 8 && N.ok && ntohl(from.sin_addr.s_addr) == N.ip && (p[0] >> 6) == 2u && (p[1] == 200 || p[1] == 201))
        R.rtcp_recv++;
}

static void o_bits(const char *k, u32 mask, u32 skip)
{
    const char *sep = "";
    o_c(' ');
    o_s(k);
    o_c('=');
    mask &= ~skip;
    if (!mask)
        o_s("none");
    for (u32 i = 0; i < 16u; i++)
        if (mask & (1u << i)) {
            o_s(sep);
            o_u(i);
            sep = ",";
        }
}

static void rtp_report(void)
{
    u32 expected = R.recv ? R.cycles + R.max_seq - R.base_seq + 1u : 0;
    o_begin("rtp");
    o_kv_u("sent", R.sent);
    o_kv_u("sent_kb", R.sent_octets / 1000u);
    o_kv_s("source", R.enc_frames ? (R.file_wav ? "wav" : "microphone") : R.codec_failed ? "comfort_noise_codec_failed"
           : !R.file_ok ? "comfort_noise" : R.file_wb != N.wb ? "comfort_noise_file_is_other_codec" : "file");
    o_kv_u("file_loops", R.loops);
    o_kv_u("blocked_by_mode_set", R.blocked_set);
    o_kv_u("blocked_by_cmr", R.blocked_cmr);
    o_kv_u("send_errors", R.send_errors);
    o_end();
    o_begin("rtp");
    o_kv_u("received", R.recv);
    o_kv_u("lost", expected > R.recv ? expected - R.recv : 0);
    o_kv_u("late", R.late);
    o_kv_u("jitter_ms", (R.jitter_q4 >> 4) / (N.wb ? 16u : 8u));
    if (R.recv)
        o_kv_u("first_packet_ms", R.first_ms);
    else
        o_kv_s("first_packet_ms", "none");
    o_s(" payload_types=");
    if (!R.npts)
        o_s("none");
    for (u32 i = 0; i < R.npts; i++) {
        if (i)
            o_c(',');
        o_u(R.pts[i]);
    }
    o_bits("modes", R.modes, 0);
    o_bits("cmr", R.cmrs, 1u << 15);
    o_kv_u("dtmf", R.dtmf);
    o_kv_u("other_payload_type", R.other_pt);
    o_kv_u("other_source", R.other_source);
    o_kv_u("malformed", R.malformed);
    o_kv_u("before_answer", R.early);
    o_kv_u("frames_filled", R.filled);
    o_kv_u("rtcp_sent", R.rtcp_sent);
    o_kv_u("rtcp_received", R.rtcp_recv);
    o_end();
    if (R.enc_frames) {
        o_begin("encoded");
        o_kv_u("frames", R.enc_frames);
        o_kv_u("speech", R.enc_speech);
        o_kv_u("sid", R.enc_sid);
        o_kv_u("not_sent", R.enc_silent);
        o_bits("modes", R.enc_modes, 0);
        o_kv_yes("dtx", !C.no_dtx);
        o_end();
    }
    if (J.samples) {
        o_begin("decoded");
        o_kv_u("frames", J.played);
        o_kv_u("speech", J.speech);
        o_kv_u("sid", J.sid);
        o_kv_u("comfort_noise", J.noise);
        o_kv_u("concealed", J.concealed);
        o_kv_u("before_first", J.silent);
        o_kv_u("late", J.late);
        o_kv_u("repeated", J.repeated);
        o_kv_u("bad_quality", J.bad_quality);
        o_kv_u("passed_over", J.passed_over);
        o_kv_u("delay_moved", J.moved);
        o_kv_u("restarted", J.restarted);
        o_kv_u("depth_ms", J.depth * 20u);
        o_end();
    }
}

// ---------------------------------------------------------------------------------------------
// The call

enum { CS_IDLE, CS_INVITING, CS_CANCELLING, CS_ACTIVE, CS_ENDING, CS_DONE, CS_INCOMING }; // CS_INCOMING: imsd, before its 200
static int cs = CS_IDLE, answered, media_ok, call_rc = RC_CALL_FAILED, peer_update = 1, reinvite;
static char number[40], ruri[URI_MAX], ack_msg[3000], sdp[1400];
static size_t ack_len;
static u32 invite_cseq, t_invite, last_rseq, acks_again, se_s, notifies, refreshes;
static int has_rseq;
static struct timer tm_invite, tm_cancel, tm_end, tm_give_up, tm_se, tm_refresh, tm_stop;

static const char *call_word(int code)
{
    static const struct {
        int code;
        const char *word;
    } W[] = { { 180, "ringing" }, { 181, "forwarded" }, { 182, "queued" }, { 183, "progress" },
              { 422, "interval_too_small" }, { 481, "no_such_dialog" }, { 484, "address_incomplete" },
              { 486, "busy_here" }, { 487, "request_terminated" }, { 488, "not_acceptable_here" } };
    for (u32 i = 0; i < COUNT(W); i++)
        if (W[i].code == code)
            return W[i].word;
    return status_word(code);
}

// -c: the first line of the file: '+' or not, then 2 to 32 digits.
static int number_read(void)
{
    char t[64];
    int fd = open(C.number_file, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, t, sizeof(t)) : -1;
    size_t k = 0, d;
    if (fd >= 0)
        close(fd);
    if (n > 0 && t[0] == '+')
        number[k++] = '+';
    for (d = k; n > 0 && d < (size_t)n && t[d] >= '0' && t[d] <= '9' && d < sizeof(number) - 1u; d++)
        number[d] = t[d];
    number[d] = 0;
    int ok = n > 0 && d - k >= 2u && d - k <= 32u && (d == (size_t)n || t[d] == '\n' || t[d] == '\r');
    wipe(t, sizeof(t));
    return ok ? 0 : -1;
}

// tel:+N for a number with '+', else tel:N;phone-context=<home domain> (TS 24.229 5.1.2A.1.3);
// with -S the same as a SIP URI of the home domain with user=phone.
static void ruri_build(void)
{
    struct tb b;
    int global = number[0] == '+';
    tb_init(&b, ruri, sizeof(ruri));
    tb_s(&b, C.sip_uri ? "sip:" : "tel:");
    tb_s(&b, number);
    if (!global) {
        tb_s(&b, ";phone-context=");
        tb_s(&b, id_domain);
    }
    if (C.sip_uri) {
        tb_s(&b, "@");
        tb_s(&b, id_domain);
        tb_s(&b, ";user=phone");
    }
}

static void print_reasons(const struct sipm *m)
{
    static const char *const NAMES[] = { "Reason", "Warning" };
    const struct hdr *h;
    for (u32 k = 0; k < COUNT(NAMES); k++)
        for (int i = 0; (h = hdr_get(m, NAMES[k], 0, i)) != 0; i++) {
            o_begin("call_reason");
            o_kv_s("header", k ? "warning" : "reason");
            o_s(" value=");
            o_shown(h->val, h->vl);
            o_end();
        }
}

static void call_failed(const char *why)
{
    o_begin("call");
    o_kv_s("outcome", "failed");
    o_kv_s("reason", why);
    o_end();
    end_by = END_FAILED;
    end_code = 0;
    cs = CS_DONE;
}

// INVITE: the first one (re == 0) or one inside the call that refreshes the timer.
static void invite_send(int re)
{
    struct tb b;
    struct ctx *t = tx_new(K_INVITE, ++call.lcseq);
    size_t sl = sdp_build(sdp, sizeof(sdp), re && reinvite_agreed);
    tb_init(&b, t->msg, sizeof(t->msg));
    req_begin(&b, "INVITE", re ? call.target : ruri, t->branch, &call, t->cseq, !re, re);
    tb_contact(&b);
    tb_s(&b, "Accept-Contact: *;+g.3gpp.icsi-ref=\"urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel\"\r\n"
             "P-Preferred-Identity: <");
    tb_s(&b, id_impu);
    tb_s(&b, ">\r\nP-Preferred-Service: urn:urn-7:3gpp-service.ims.icsi.mmtel\r\nP-Early-Media: supported\r\n");
    if (inv_privacy) {
        tb_s(&b, "Privacy: ");
        tb_s(&b, inv_privacy);
        tb_s(&b, "\r\n");
    }
    tb_s(&b, "Supported: timer, 100rel\r\n" SE ": ");
    tb_u(&b, re && se_s ? se_s : 1800);
    tb_s(&b, re ? ";refresher=uac" : "");
    tb_s(&b, "\r\nMin-SE: 90\r\nAllow: INVITE,ACK,CANCEL,BYE,NOTIFY,UPDATE,OPTIONS,PRACK,INFO\r\n"
             "Accept: application/sdp,application/3gpp-ims+xml\r\n");
    size_t len = sl ? req_end(&b, 1, sdp) : 0;
    reinvite = re;
    if (!re) {
        invite_cseq = t->cseq;
        t_invite = now_ms();
    }
    o_begin(re ? "reinvite" : "invite");
    o_kv_s("transport", use_tcp ? "tcp" : "udp");
    o_kv_u("bytes", (u32)len);
    o_kv_u("sdp_bytes", (u32)sl);
    if (!re) {
        o_kv_s("uri", C.sip_uri ? "sip" : "tel");
        o_kv_yes("global_number", number[0] == '+');
        o_kv_u("proxies", (u32)nsvc + 1u);
    }
    o_end();
    if (tx_go(K_INVITE, len)) {
        if (re)
            return;
        call_failed("invite_not_sent");
    } else if (!re) {
        cs = CS_INVITING;
        arm(&tm_cancel, t_invite + C.wait_s * 1000u);
    }
}

// ACK. For a 2xx: a request of its own inside the dialog, kept to be sent again for each repeated
// 2xx. For another final answer: part of the INVITE's exchange (its branch, URI and proxies).
static void ack_send(int for_2xx, const struct sipm *m)
{
    struct tb b;
    char branch[32];
    const struct ctx *t = &tx[K_INVITE];
    tb_init(&b, ack_msg, sizeof(ack_msg));
    if (for_2xx) {
        memcpy(branch, "z9hG4bK", 7);
        rand_hex(branch + 7, 8);
        req_begin(&b, "ACK", call.target, branch, &call, t->cseq, 0, 1);
    } else {
        const struct hdr *to = hdr_get(m, "To", "t", 0);
        const char *v;
        size_t vl;
        struct dlg d = call;
        d.rtag[0] = 0;
        if (to && param_get(to->val, to->vl, "tag", &v, &vl) && vl < sizeof(d.rtag)) {
            memcpy(d.rtag, v, vl);
            d.rtag[vl] = 0;
        }
        req_begin(&b, "ACK", reinvite ? call.target : ruri, t->branch, &d, t->cseq, !reinvite, 1);
        wipe(&d, sizeof(d));
    }
    ack_len = req_end(&b, 0, 0);
    if (ack_len)
        out_raw(ack_msg, ack_len);
}

// A request inside the call's dialog without a body: PRACK, UPDATE, BYE.
static int in_dialog_send(int kind, const char *extra)
{
    struct tb b;
    struct ctx *t = tx_new(kind, ++call.lcseq);
    tb_init(&b, t->msg, sizeof(t->msg));
    req_begin(&b, KIND_METHOD[kind], call.target, t->branch, &call, t->cseq, 0, 1);
    if (extra)
        tb_s(&b, extra);
    return tx_go(kind, req_end(&b, 1, 0));
}

static void cancel_send(void)
{
    struct tb b;
    struct ctx *t = &tx[K_CANCEL], *inv = &tx[K_INVITE];
    memset(t, 0, offsetof(struct ctx, msg));
    memcpy(t->branch, inv->branch, sizeof(t->branch));
    t->cseq = inv->cseq;
    tb_init(&b, t->msg, sizeof(t->msg));
    req_begin(&b, "CANCEL", ruri, t->branch, &call, t->cseq, 1, 0);
    int r = tx_go(K_CANCEL, req_end(&b, 0, 0));
    o_begin("cancel");
    o_kv_s("sent", r ? "no" : "yes");
    o_kv_u("after_ms", now_ms() - t_invite);
    o_end();
    cs = CS_CANCELLING;
    arm(&tm_give_up, now_ms() + 10000u);
}

static void media_stop(void)
{
    if (R.sending)
        rtcp_send(1);
    R.sending = R.next.on = R.rtcp_next.on = 0;
    sound_stop();
}

static void bye_send(void)
{
    int r = in_dialog_send(K_BYE, 0);
    o_begin("bye");
    o_kv_s("sent", r ? "no" : "yes");
    o_kv_u("after_answer_ms", now_ms() - t_invite);
    o_end();
    media_stop();
    cs = r ? CS_DONE : CS_ENDING;
    arm(&tm_give_up, now_ms() + 8000u);
}

// The answer's SDP (in a provisional answer or the 200): where RTP goes and in what form.
static void media_read(const char *body, size_t n)
{
    struct neg g;
    int ok = sdp_parse(body, n, &g);
    if (ok || !media_ok) {
        N = g;
        if (ok && !media_ok)
            R.known_ms = now_ms();
        media_ok = ok;
    }
    o_begin("sdp");
    o_kv_s("answer", ok ? "ok" : "unusable");
    if (ok) {
        o_kv_s("codec", g.wb ? "amr-wb" : "amr");
        o_kv_u("payload_type", (u32)g.pt);
        o_kv_u("octet_align", (u32)g.octet);
        if (g.has_set)
            o_bits("mode_set", g.mode_set, 0);
        else
            o_kv_s("mode_set", "not_given");
        o_kv_u("ptime", g.ptime);
        o_kv_u("maxptime", g.maxptime);
        if (g.dtmf_pt >= 0)
            o_kv_u("telephone_event", (u32)g.dtmf_pt);
        o_kv_yes("rtcp", g.rtcp);
    }
    o_end();
}

static int is_sdp(const struct sipm *m, size_t blen)
{
    const struct hdr *h = hdr_get(m, "Content-Type", "c", 0);
    return blen && h && starts(h->val, h->vl, "application/sdp");
}

// The timer of RFC 4028 as a 2xx gives it: when this side is the refresher, it refreshes at half
// time.
static void timer_read(const struct sipm *m)
{
    const struct hdr *h = hdr_get(m, SE, "x", 0);
    const char *v;
    size_t vl, k = 0;
    u32 s;
    tm_se.on = 0;
    if (!h)
        return;
    while (k < h->vl && h->val[k] >= '0' && h->val[k] <= '9')
        k++;
    if (!parse_u32(h->val, k, &s) || !s || s > 1000000u)
        return;
    se_s = s;
    if (param_get(h->val, h->vl, "refresher", &v, &vl) && ci_eqn(v, vl, "uac"))
        arm(&tm_se, now_ms() + s * 500u);
}

static void invite_provisional(int code, const struct sipm *m, const char *body, size_t blen)
{
    const struct hdr *rs = hdr_get(m, "RSeq", 0, 0);
    u32 rseq = 0;
    int reliable = rs && parse_u32(rs->val, rs->vl, &rseq) && has_token(m, "Require", 0, "100rel");
    int again = reliable && has_rseq && rseq <= last_rseq;
    if (reinvite)
        return;
    o_begin("call");
    o_kv_u("provisional", (u32)code);
    o_kv_s("word", call_word(code));
    o_kv_u("ms", now_ms() - t_invite);
    o_kv_yes("sdp", is_sdp(m, blen));
    o_kv_yes("reliable", reliable);
    if (again)
        o_kv_s("repeated", "yes");
    o_end();
    if (code > 100)
        dialog_update(&call, m);
    if (is_sdp(m, blen) && !again)
        media_read(body, blen);
    if (hk_event && !again)
        hk_event(EV_PROVISIONAL, code, m);
    if (reliable && !again && call.target[0]) {
        struct tb b;
        char rack[64];
        tb_init(&b, rack, sizeof(rack));
        tb_s(&b, "RAck: ");
        tb_u(&b, rseq);
        tb_s(&b, " ");
        tb_u(&b, invite_cseq);
        tb_s(&b, " INVITE\r\n");
        last_rseq = rseq;
        has_rseq = 1;
        int r = in_dialog_send(K_PRACK, rack);
        o_begin("prack");
        o_kv_s("sent", r ? "no" : "yes");
        o_end();
    }
}

static void end_now(const char *by)
{
    o_begin("call");
    o_kv_s("ended_by", by);
    o_kv_u("after_answer_ms", now_ms() - t_invite);
    o_end();
}

static void invite_final(int code, const struct sipm *m, const char *body, size_t blen)
{
    u32 now = now_ms();
    if (reinvite) { // the refresh inside the call
        o_begin("timer");
        o_kv_s("refresh", "reinvite");
        if (code)
            o_kv_u("status", (u32)code);
        else
            o_kv_s("status", "none");
        o_end();
        if (code >= 200 && code < 300) {
            dialog_update(&call, m);
            ack_send(1, m);
            timer_read(m);
        } else {
            if (code)
                ack_send(0, m);
            if ((code == 0 || code == 408 || code == 481) && cs == CS_ACTIVE)
                bye_send();
        }
        reinvite = 0;
        if (hk_event)
            hk_event(EV_REINVITE, code, m);
        return;
    }
    tm_cancel.on = 0;
    if (code >= 200 && code < 300) {
        int cancelled = cs == CS_CANCELLING;
        dialog_update(&call, m);
        if (is_sdp(m, blen))
            media_read(body, blen);
        ack_send(1, m);
        answered = 1;
        peer_update = !hdr_get(m, "Allow", 0, 0) || has_token(m, "Allow", 0, "UPDATE");
        timer_read(m);
        o_begin("call");
        o_kv_s("outcome", "answered");
        o_kv_u("status", (u32)code);
        o_kv_u("ms", now - t_invite);
        o_kv_yes("sdp", is_sdp(m, blen));
        o_kv_yes("ack_sent", ack_len != 0);
        if (hdr_get(m, SE, "x", 0)) {
            o_kv_u("timer_s", se_s);
            o_kv_s("refresher", tm_se.on ? "this_side" : "other_side");
            o_kv_s("refresh_by", peer_update ? "update" : "reinvite");
        }
        o_end();
        t_invite = now; // from here on: the time of the answer
        cs = CS_ACTIVE;
        tm_give_up.on = 0;
        if (cancelled || !media_ok) { // answered after the CANCEL left, or nothing to send RTP to
            if (!media_ok)
                call_rc = RC_CALL_FAILED;
            bye_send();
            return;
        }
        R.sending = 1;
        sound_start(now);
        arm(&R.next, now);
        arm(&R.rtcp_next, now + 2000u);
        if (C.length_s) // imsd: 0, the call lasts until one side ends it
            arm(&tm_end, now + C.length_s * 1000u);
        if (hk_event)
            hk_event(EV_ANSWERED, code, m);
        return;
    }
    if (code)
        ack_send(0, m);
    o_begin("call");
    if (cs == CS_CANCELLING && (code == 487 || !code)) {
        o_kv_s("outcome", "no_answer");
        call_rc = RC_CALL_NO_ANSWER;
        end_by = END_NO_ANSWER;
    } else if (!code) {
        o_kv_s("outcome", "no_final_answer");
        call_rc = RC_CALL_NO_ANSWER;
        end_by = END_NO_ANSWER;
    } else {
        o_kv_s("outcome", "rejected");
        call_rc = RC_CALL_REJECTED;
        end_by = END_REJECTED;
    }
    end_code = code;
    if (code) {
        o_kv_u("status", (u32)code);
        o_kv_s("word", call_word(code));
    }
    o_kv_u("ms", now - t_invite);
    o_end();
    if (code)
        print_reasons(m);
    cs = CS_DONE;
}

// ---------------------------------------------------------------------------------------------
// The registration, kept: the reg event and the REGISTER before it ends

static int fd_uc_old = -1, refresh_stage; // refresh_stage: 0 none, 1 inside the SAs in use, 2 after a new challenge

static void subscribe_send(void)
{
    struct tb b;
    struct ctx *t;
    rand_hex(sub.call_id, 16);
    rand_hex(sub.ltag, 6);
    tb_init(&b, sub.to, sizeof(sub.to));
    tb_s(&b, id_impu);
    t = tx_new(K_SUBSCRIBE, ++sub.lcseq);
    tb_init(&b, t->msg, sizeof(t->msg));
    req_begin(&b, "SUBSCRIBE", id_impu, t->branch, &sub, t->cseq, 1, 0);
    tb_contact(&b);
    tb_s(&b, "Event: reg\r\nAccept: application/reginfo+xml\r\nExpires: 600000\r\n");
    size_t len = req_end(&b, 1, 0);
    int r = tx_go(K_SUBSCRIBE, len);
    o_begin("subscribe");
    o_kv_s("event", "reg");
    o_kv_s("sent", r ? "no" : "yes");
    o_kv_u("bytes", (u32)len);
    o_end();
}

static void refresh_arm(void)
{
    u32 g = granted_expires;
    if (g)
        arm(&tm_refresh, now_ms() + (g > 1200u ? g - 600u : g / 2u) * 1000u);
}

static int refresh_send(int stage)
{
    struct ctx *t = tx_new(K_REGISTER, ++cseq);
    size_t len = build_register(stage, t->branch, 0);
    if (len && len < sizeof(t->msg))
        memcpy(t->msg, req, len);
    wipe(req, sizeof(req));
    nc_protected = nc;
    int r = tx_go(K_REGISTER, len);
    o_begin("send");
    o_kv_s("stage", STAGES[STAGE_REFRESH]);
    o_kv_s("transport", use_tcp ? "tcp" : "udp");
    o_kv_yes("protected", 1);
    o_kv_s("sas", stage == STAGE_PROTECTED ? "new" : "in_use");
    o_kv_u("bytes", (u32)len);
    o_kv_u("cseq", cseq);
    o_kv_u("expires", expires_asked);
    if (r)
        o_kv_s("sent", "no");
    o_end();
    return r;
}

// REGISTER inside the SAs in use, with a new set in Security-Client: two new SPIs and a new
// protected client port, bound now so that it is this program's when a new challenge needs it.
static void refresh_start(void)
{
    u16 p = 0;
    int fd = sock_random_port(&p);
    if (fd < 0)
        return;
    close_fd(&fd_uc_old);
    fd_uc_old = fd; // held until the answer says whether it is needed
    next_sc.port_c = p;
    do
        next_sc.spi_c = rnd32();
    while (next_sc.spi_c < 0x100u || next_sc.spi_c == spi_uc || next_sc.spi_c == spi_us);
    do
        next_sc.spi_s = rnd32();
    while (next_sc.spi_s < 0x100u || next_sc.spi_s == next_sc.spi_c || next_sc.spi_s == spi_uc || next_sc.spi_s == spi_us);
    next_sc.set = 1;
    refresh_stage = 1;
    refreshes++;
    if (refresh_send(STAGE_REFRESH))
        refresh_stage = 0;
}

static void refresh_done(const char *outcome, int code, const char *sas)
{
    o_begin("refresh");
    o_kv_s("outcome", outcome);
    if (code)
        o_kv_u("status", (u32)code);
    if (sas)
        o_kv_s("sas", sas);
    o_end();
    next_sc.set = 0;
    refresh_stage = 0;
    close_fd(&fd_uc_old);
    if (hk_event)
        hk_event(EV_REFRESH, str_eq(outcome, "ok"), 0);
}

static void refresh_answer(int code, const struct sipm *m, const char *raw)
{
    int stage = refresh_stage;
    o_begin("answer");
    o_kv_s("stage", STAGES[STAGE_REFRESH]);
    if (code) {
        o_kv_u("status", (u32)code);
        o_kv_s("word", status_word(code));
    } else {
        o_kv_s("status", "none");
    }
    o_end();
    if (!code || !stage)
        return refresh_done("no_answer", 0, 0);
    ans = *m; // what the shared readers of an answer look at
    if (O.verbose) {
        print_names(STAGES[STAGE_REFRESH], &ans);
        print_values(STAGES[STAGE_REFRESH], &ans, raw);
    }
    if (code >= 200 && code < 300) {
        report_registered();
        if (stage == 2) { // the new SAs are the ones in use now
            xfrm_drop_old();
            o_begin("cleanup");
            o_kv_s("of", "old_sas");
            o_kv_u("states_removed", xfrm_removed_sa);
            o_kv_u("policies_removed", xfrm_removed_pol);
            o_kv_u("remove_errors", xfrm_remove_errors);
            o_end();
        }
        refresh_done("ok", code, stage == 2 ? "new" : "kept");
        refresh_arm();
        return;
    }
    if (code != 401 || stage != 1)
        return refresh_done("rejected", code, 0);
    // A new challenge: AKA again, the new set of SAs, and the REGISTER with the response over them.
    u8 auts[14];
    u32 t0 = now_ms();
    if (read_challenge())
        return refresh_done("no_usable_challenge", code, 0);
    nc = 0;
    if (read_security_server())
        return refresh_done("no_usable_security_server", code, 0);
    int rc = uim_aka(has_isim, ch.rand, ch.autn, aka_res, &aka_res_len, aka_ck, aka_ik, auts);
    wipe(auts, sizeof(auts));
    o_begin("aka");
    o_kv_s("app", has_isim ? "isim" : "usim");
    o_kv_s("context", has_isim ? "ims" : "3g");
    o_kv_s("outcome", rc == 0 ? "ok" : rc == 1 ? "sync_failure" : rc == 2 ? "mac_failure" : "failed");
    if (rc == 0)
        o_kv_u("res_bytes", aka_res_len);
    o_kv_u("ms", now_ms() - t0);
    o_end();
    if (rc)
        return refresh_done("aka_failed", code, 0);
    int old = fd_uc; // from here on this program sends from the new protected client port
    fd_uc = fd_uc_old;
    fd_uc_old = old;
    port_uc = next_sc.port_c;
    spi_uc = next_sc.spi_c;
    spi_us = next_sc.spi_s;
    next_sc.set = 0;
    close_fd(&tcp_prot);
    conn_why = "new_sas";
    if (xfrm_setup())
        return refresh_done("xfrm_failed", code, 0);
    refresh_stage = 2;
    if (refresh_send(STAGE_PROTECTED))
        refresh_done("not_sent", 0, 0);
}

// ---------------------------------------------------------------------------------------------
// Answers and requests from the network

static void tx_done(int kind, int code, const struct sipm *m, const char *raw, const char *body, size_t blen)
{
    if (kind == K_INVITE)
        return invite_final(code, m, body, blen);
    if (kind == K_REGISTER)
        return refresh_answer(code, m, raw);
    o_begin(kind == K_SUBSCRIBE ? "subscribe" : kind == K_CANCEL ? "cancel" : kind == K_PRACK ? "prack"
            : kind == K_UPDATE ? "timer" : "bye");
    if (kind == K_UPDATE)
        o_kv_s("refresh", "update");
    if (code) {
        o_kv_u("status", (u32)code);
        o_kv_s("word", call_word(code));
    } else {
        o_kv_s("status", "none");
    }
    o_end();
    if (kind == K_SUBSCRIBE) {
        if (code >= 200 && code < 300)
            dialog_update(&sub, m);
        if (tm_invite.on) // the INVITE need not wait any longer
            arm(&tm_invite, now_ms());
    } else if (kind == K_UPDATE) {
        if (code >= 200 && code < 300)
            timer_read(m);
        else if ((code == 0 || code == 408 || code == 481) && cs == CS_ACTIVE)
            bye_send();
    } else if (kind == K_BYE) {
        end_now("this_side");
        end_by = END_LOCAL_BYE;
        end_code = code;
        cs = CS_DONE;
    }
}

static void on_response(int code, const struct sipm *m, const char *raw, const char *body, size_t blen)
{
    const struct hdr *v = hdr_get(m, "Via", "v", 0), *c = hdr_get(m, "CSeq", 0, 0);
    const char *br;
    size_t brl, k = 0;
    u32 n;
    answers_in++;
    if (!v || !c || !param_get(v->val, v->vl, "branch", &br, &brl))
        goto other;
    while (k < c->vl && c->val[k] >= '0' && c->val[k] <= '9')
        k++;
    if (!parse_u32(c->val, k, &n))
        goto other;
    while (k < c->vl && c->val[k] == ' ')
        k++;
    for (int kind = 0; kind < K_COUNT; kind++) {
        struct ctx *t = &tx[kind];
        if (!t->branch[0] || t->cseq != n || !ci_eqn(br, brl, t->branch) || !ci_eqn(c->val + k, c->vl - k, KIND_METHOD[kind]))
            continue;
        if (!t->used) { // a repeated final answer: a 2xx to the INVITE gets its ACK again
            if (kind == K_INVITE && code >= 200 && code < 300 && answered && ack_len) {
                out_raw(ack_msg, ack_len);
                acks_again++;
            }
            return;
        }
        if (code < 200) {
            t->provisional = 1;
            if (kind == K_INVITE)
                invite_provisional(code, m, body, blen);
            return;
        }
        t->used = 0;
        tx_done(kind, code, m, raw, body, blen);
        return;
    }
other:
    sip_ignored++;
}

// An answer to a request of the network: its Via, From, To (with a tag), Call-ID and CSeq, on the
// connection the request came on, or over UDP from the protected client port to the P-CSCF's
// protected server port.
static void respond(const struct sipm *rq, int from, int code, const char *phrase, const char *extra, const char *body)
{
    static char out[6000];
    static const char *const ECHO[][2] = { { "From", "f" }, { "To", "t" }, { "Call-ID", "i" }, { "CSeq", 0 } };
    struct tb b;
    const struct hdr *h;
    tb_init(&b, out, sizeof(out));
    tb_s(&b, "SIP/2.0 ");
    tb_u(&b, (u32)code);
    tb_s(&b, " ");
    tb_s(&b, phrase);
    tb_s(&b, "\r\n");
    for (int i = 0; (h = hdr_get(rq, "Via", "v", i)) != 0; i++) {
        tb_s(&b, "Via: ");
        tb_mem(&b, h->val, h->vl);
        tb_s(&b, "\r\n");
    }
    for (u32 k = 0; k < COUNT(ECHO); k++) {
        const char *v;
        size_t vl;
        if ((h = hdr_get(rq, ECHO[k][0], ECHO[k][1], 0)) == 0)
            continue;
        tb_s(&b, ECHO[k][0]);
        tb_s(&b, ": ");
        tb_mem(&b, h->val, h->vl);
        if (k == 1 && !param_get(h->val, h->vl, "tag", &v, &vl) && code > 100) {
            char tag[20];
            rand_hex(tag, 6);
            tb_s(&b, ";tag=");
            tb_s(&b, resp_tag ? resp_tag : tag);
        }
        tb_s(&b, "\r\n");
    }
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
    if (b.over)
        return;
    if (from > 0 && cn[from].fd >= 0) {
        if (send_all(cn[from].fd, out, b.n))
            close_fd(&cn[from].fd);
    } else if (from == 0 && tcp_prot >= 0) {
        if (send_all(tcp_prot, out, b.n))
            tcp_abort(&tcp_prot);
    } else {
        struct sockaddr_storage to;
        socklen_t tl = addr_of(&to, 0, 0, sec.port_s);
        if (sendto(fd_uc, out, b.n, 0, (struct sockaddr *)&to, tl) < 0)
            sip_ignored++;
    }
    wipe(out, sizeof(out));
}

#define ALLOW_HDR "Allow: INVITE,ACK,CANCEL,BYE,NOTIFY,UPDATE,OPTIONS,PRACK,INFO\r\n"

// The state of the first registration element of a reg event body, as a word.
static const char *reg_state(const char *body, size_t n)
{
    static const char *const W[] = { "active", "terminated", "init" };
    for (size_t i = 0; i + 14u < n; i++)
        if (!memcmp(body + i, "<registration ", 14)) {
            for (size_t k = i; k + 7u < n && body[k] != '>'; k++)
                if (!memcmp(body + k, "state=\"", 7))
                    for (u32 w = 0; w < COUNT(W); w++)
                        if (k + 7u + strlen(W[w]) < n && !memcmp(body + k + 7, W[w], strlen(W[w])) &&
                            body[k + 7u + strlen(W[w])] == '"')
                            return W[w];
            return "other";
        }
    return "none";
}

static void on_request(const char *method, size_t ml, const struct sipm *m, const char *raw, size_t head,
                       const char *body, size_t blen, int from)
{
    const struct hdr *id = hdr_get(m, "Call-ID", "i", 0);
    int in_call = id && call.call_id[0] && id->vl == strlen(call.call_id) && !memcmp(id->val, call.call_id, id->vl);
    int in_sub = id && sub.call_id[0] && id->vl == strlen(sub.call_id) && !memcmp(id->val, sub.call_id, id->vl);
    int live = in_call && (cs == CS_ACTIVE || cs == CS_ENDING);
    const char *word = "other";
    int code = 501;
    requests_in++;
    if (hk_request && hk_request(method, ml, m, raw, head, body, blen, from))
        return;
    if (ci_eqn(method, ml, "ACK"))
        return;
    if (ci_eqn(method, ml, "NOTIFY")) {
        word = "notify";
        code = in_sub ? 200 : 481;
        if (in_sub) {
            notifies++;
            o_begin("notify");
            o_kv_s("event", "reg");
            o_kv_s("state", reg_state(body, blen));
            o_kv_u("bytes", (u32)blen);
            o_kv_s("over", from >= 0 ? "tcp" : "udp");
            o_end();
        }
        respond(m, from, code, in_sub ? "OK" : "Call/Transaction Does Not Exist", 0, 0);
        if (in_sub && hk_event) {
            const char *st = reg_state(body, blen);
            hk_event(EV_NOTIFY, str_eq(st, "active") ? 0 : str_eq(st, "terminated") ? 1 : 2, m);
        }
    } else if (ci_eqn(method, ml, "BYE")) {
        word = "bye";
        code = live ? 200 : 481;
        respond(m, from, code, live ? "OK" : "Call/Transaction Does Not Exist", 0, 0);
        if (live) {
            media_stop();
            end_now("other_side");
            print_reasons(m);
            end_by = END_REMOTE_BYE;
            end_code = 0;
            cs = CS_DONE;
        }
    } else if (ci_eqn(method, ml, "OPTIONS")) {
        word = "options";
        code = 200;
        respond(m, from, 200, "OK", ALLOW_HDR "Accept: application/sdp\r\n", 0);
    } else if (ci_eqn(method, ml, "INFO") || ci_eqn(method, ml, "UPDATE") || ci_eqn(method, ml, "INVITE")) {
        int info = lower(method[1]) == 'n' && ml == 4u, invite = ml == 6u && lower(method[0]) == 'i';
        word = info ? "info" : invite ? "invite" : "update";
        if (!live) {
            code = invite && !in_call ? 486 : 481;
            respond(m, from, code, code == 486 ? "Busy Here" : "Call/Transaction Does Not Exist", 0, 0);
        } else if (info) {
            code = 200;
            respond(m, from, 200, "OK", 0, 0);
        } else {
            // A refresh or a new offer: the same media as agreed, and the timer as the request has it.
            static char extra[700];
            struct tb b;
            const struct hdr *se = hdr_get(m, SE, "x", 0);
            const char *v;
            size_t vl;
            tb_init(&b, extra, sizeof(extra));
            tb_contact(&b);
            tb_s(&b, ALLOW_HDR);
            if (se) {
                tb_s(&b, "Require: timer\r\n" SE ": ");
                tb_mem(&b, se->val, se->vl);
                if (!param_get(se->val, se->vl, "refresher", &v, &vl))
                    tb_s(&b, ";refresher=uac");
                tb_s(&b, "\r\n");
            }
            code = 200;
            // An offer: what it says about the direction is answered in kind; an address or port
            // that moved is followed when the codec stays the agreed one.
            struct neg g;
            int was = remote_dir;
            if (is_sdp(m, blen) && media_ok && sdp_parse(body, blen, &g)) {
                remote_dir = g.dir;
                if (g.pt == N.pt && g.wb == N.wb && g.octet == N.octet) {
                    N.ip = g.ip;
                    N.port = g.port;
                    N.rtcp_port = g.rtcp_port;
                }
            }
            size_t sl = (invite || is_sdp(m, blen)) && media_ok ? sdp_build(sdp, sizeof(sdp), 1) : 0;
            respond(m, from, 200, "OK", b.over ? 0 : extra, sl ? sdp : 0);
            if (hk_event && was != remote_dir)
                hk_event(EV_REMOTE_DIR, remote_dir, m);
        }
    } else if (ci_eqn(method, ml, "CANCEL") || ci_eqn(method, ml, "PRACK")) {
        word = "cancel_or_prack";
        code = 481;
        respond(m, from, 481, "Call/Transaction Does Not Exist", 0, 0);
    } else if (ci_eqn(method, ml, "MESSAGE") || ci_eqn(method, ml, "REFER") || ci_eqn(method, ml, "SUBSCRIBE") ||
               ci_eqn(method, ml, "PUBLISH") || ci_eqn(method, ml, "REGISTER")) {
        word = "not_allowed";
        code = 405;
        respond(m, from, 405, "Method Not Allowed", ALLOW_HDR, 0);
    } else {
        respond(m, from, 501, "Not Implemented", ALLOW_HDR, 0);
    }
    if (!ci_eqn(method, ml, "NOTIFY") || !in_sub) {
        o_begin("request");
        o_kv_s("method", word);
        o_kv_u("answered", (u32)code);
        o_kv_s("over", from >= 0 ? "tcp" : "udp");
        o_end();
    }
}

// One whole message (head and body).
static void on_sip(char *msg, size_t len, size_t head, int from)
{
    static struct sipm s;
    const char *body = msg + head;
    size_t blen = len - head, ml = 0;
    if (sip_parse(msg, head - 2u, &s)) {
        sip_ignored++;
        return;
    }
    if (s.code)
        return on_response(s.code, &s, msg, body, blen);
    while (ml < head && msg[ml] != ' ' && msg[ml] != '\r')
        ml++;
    if (!ml || msg[ml] != ' ') {
        sip_ignored++;
        return;
    }
    on_request(msg, ml, &s, msg, head, body, blen, from);
}

// The length of the head (with its empty line) and of the whole first message in a buffer; 0 when
// it is not all there yet.
static size_t frame(const char *b, size_t n, size_t *head)
{
    size_t h = 0, body = 0;
    for (size_t i = 0; i + 3u < n; i++)
        if (b[i] == '\r' && b[i + 1] == '\n' && b[i + 2] == '\r' && b[i + 3] == '\n') {
            h = i + 4u;
            break;
        }
    if (!h)
        return 0;
    for (size_t i = 0; i + 2u < h; i++)
        if ((i == 0 || b[i - 1] == '\n') && ((i + 15u < h && ci_eqn(b + i, 15, "content-length:")) || ci_eqn(b + i, 2, "l:"))) {
            size_t k = i + (b[i + 1] == ':' ? 2u : 15u);
            u32 v = 0;
            while (k < h && b[k] == ' ')
                k++;
            while (k < h && b[k] >= '0' && b[k] <= '9' && v < 100000u)
                v = v * 10u + (u32)(b[k++] - '0');
            body = v;
            break;
        }
    *head = h;
    return n >= h + body ? h + body : 0;
}

// Reads what a TCP connection has. Returns -1 when the other side closed it (or sent a message
// too long for the buffer).
static int conn_read(int i, int fd)
{
    struct conn *c = &cn[i];
    ssize_t r = recv(fd, c->buf + c->n, sizeof(c->buf) - c->n, MSG_DONTWAIT);
    if (r < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        return 0;
    if (r <= 0)
        return -1;
    c->n += (size_t)r;
    for (;;) {
        size_t head = 0, skip = 0, len;
        while (skip + 1u < c->n && c->buf[skip] == '\r' && c->buf[skip + 1] == '\n')
            skip += 2u; // empty lines between messages
        if (skip) {
            memmove(c->buf, c->buf + skip, c->n - skip);
            c->n -= skip;
        }
        len = frame(c->buf, c->n, &head);
        if (!len)
            break;
        u32 epoch = conn_epoch;
        on_sip(c->buf, len, head, i);
        if (i == 0 && (epoch != conn_epoch || tcp_prot != fd))
            return 0; // answering it replaced the connection: the rest of the old one's data is gone
        memmove(c->buf, c->buf + len, c->n - len);
        c->n -= len;
    }
    return c->n == sizeof(c->buf) ? -1 : 0;
}

static void udp_read(int fd)
{
    static char dg[16384];
    struct sockaddr_storage from, want;
    socklen_t fl = sizeof(from);
    size_t head = 0;
    ssize_t r = recvfrom(fd, dg, sizeof(dg) - 1u, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
    if (r <= 0)
        return;
    addr_of(&want, 0, 0, 0);
    if (!same_host(&from, &want) || !frame(dg, (size_t)r, &head)) {
        sip_ignored++;
        return;
    }
    on_sip(dg, (size_t)r, head, -1);
}

static void accept_one(void)
{
    struct sockaddr_storage from, want;
    socklen_t fl = sizeof(from);
    int fd = accept(lis, (struct sockaddr *)&from, &fl);
    if (fd < 0)
        return;
    set_cloexec(fd);
    addr_of(&want, 0, 0, 0);
    for (int i = 1; i < CONNS; i++)
        if (cn[i].fd < 0 && same_host(&from, &want)) {
            cn[i].fd = fd;
            cn[i].n = 0;
            return;
        }
    sip_ignored++;
    close(fd);
}

// ---------------------------------------------------------------------------------------------
// The loop: from the registration's 200 to the end of the call (or of -l without a call)

static int stop_signal;

static void timers(u32 now)
{
    for (int kind = 0; kind < K_COUNT; kind++) {
        struct ctx *t = &tx[kind];
        if (!t->used)
            continue;
        // Signed: a request sent in this turn of the loop started after "now" was read.
        if ((int)(now - t->start) >= (int)TIMER_F && !(kind == K_INVITE && t->provisional)) { // RFC 3261 timers B and F
            t->used = 0;
            tx_done(kind, 0, 0, 0, 0, 0);
        } else if (!use_tcp && (int)(now - t->next) >= 0 && !(kind == K_INVITE && t->provisional)) {
            out_raw(t->msg, t->len); // RFC 3261 17.1.1.2 (timer A) and 17.1.2.2 (timer E)
            t->interval = kind == K_INVITE ? t->interval * 2u : t->interval * 2u > T2 ? T2 : t->interval * 2u;
            t->next = now + t->interval;
        }
    }
    if (due(&tm_refresh, now) && registered && !tx[K_REGISTER].used)
        refresh_start();
    if (due(&tm_invite, now) && cs == CS_IDLE)
        invite_send(0);
    if (due(&tm_cancel, now) && cs == CS_INVITING) {
        if (tx[K_INVITE].provisional) {
            cancel_send();
        } else { // RFC 3261 9.1: no CANCEL before a provisional answer
            tx[K_INVITE].used = 0;
            invite_final(0, 0, 0, 0);
        }
    }
    if (due(&tm_give_up, now) && (cs == CS_CANCELLING || cs == CS_ENDING)) {
        if (cs == CS_CANCELLING) {
            tx[K_INVITE].used = 0;
            invite_final(0, 0, 0, 0);
        } else {
            end_now("this_side_no_answer_to_bye");
        }
        cs = CS_DONE;
    }
    if (due(&tm_se, now) && cs == CS_ACTIVE) {
        if (peer_update && !tx[K_UPDATE].used) {
            struct tb b;
            static char extra[700];
            tb_init(&b, extra, sizeof(extra));
            tb_contact(&b);
            tb_s(&b, "Supported: timer\r\n" SE ": ");
            tb_u(&b, se_s);
            tb_s(&b, ";refresher=uac\r\n");
            in_dialog_send(K_UPDATE, extra);
        } else if (!peer_update && !tx[K_INVITE].used) {
            invite_send(1);
        }
    }
    if (cs == CS_ACTIVE && due(&tm_end, now))
        bye_send();
    rtp_send_due(now);
    play_due(now);
    au_tick(now);
    if (R.sending && due(&R.rtcp_next, now)) {
        rtcp_send(0);
        arm(&R.rtcp_next, now + 5000u);
    }
}

static int wait_ms(u32 now)
{
    const struct timer *const T[] = { &tm_invite, &tm_cancel, &tm_end, &tm_give_up, &tm_se, &tm_refresh, &tm_stop,
                                      &R.next, &R.rtcp_next, &R.play };
    int best = 1000;
    for (u32 i = 0; i < COUNT(T); i++)
        if (T[i]->on && (int)(T[i]->at - now) < best)
            best = (int)(T[i]->at - now);
    for (int kind = 0; kind < K_COUNT; kind++)
        if (tx[kind].used && !use_tcp && (int)(tx[kind].next - now) < best)
            best = (int)(tx[kind].next - now);
    return best < 0 ? 0 : best;
}

// One wait (at most cap ms, less when a timer is due before) and what became readable: RTP, RTCP,
// SIP over UDP and TCP, new connections, the P-CSCF closing the connection. A program that serves
// descriptors of its own (wait_more, wait_served of ims-common.h) has them served here as well.
static void loop_io(int cap)
{
    struct pollfd p[6 + CONNS + 2 + WAIT_MORE];
    int n = 0, i_main = -1, i_lis = -1, i_cn[CONNS], i_rtp = -1, i_rtcp = -1, i_uc = -1, i_us = -1, i_more, more;
    u32 now;
#define ADD(f) (p[n].fd = (f), p[n].events = POLLIN, p[n].revents = 0, n++)
    ADD(sig_pipe[0]);
    if (fd_uc >= 0)
        i_uc = ADD(fd_uc);
    if (fd_us >= 0)
        i_us = ADD(fd_us);
    if (lis >= 0)
        i_lis = ADD(lis);
    if (tcp_prot >= 0)
        i_main = ADD(tcp_prot);
    for (int i = 1; i < CONNS; i++)
        i_cn[i] = cn[i].fd >= 0 ? ADD(cn[i].fd) : -1;
    if (R.fd >= 0) {
        i_rtp = ADD(R.fd);
        i_rtcp = ADD(R.fd_rtcp);
    }
#undef ADD
    i_more = n;
    more = wait_more ? wait_more(p + n, WAIT_MORE) : 0;
    int wait = wait_ms(now_ms());
    int r = poll(p, (nfds_t)(n + more), wait < cap ? wait : cap);
    if (r <= 0)
        return;
    now = now_ms();
    if (i_rtp >= 0 && p[i_rtp].revents)
        for (int k = 0; k < 16; k++) // what has queued up, without starving the rest
            rtp_receive(now);
    if (i_rtcp >= 0 && p[i_rtcp].revents)
        rtcp_receive();
    if (i_uc >= 0 && p[i_uc].revents)
        udp_read(p[i_uc].fd);
    if (i_us >= 0 && p[i_us].revents)
        udp_read(p[i_us].fd);
    if (i_lis >= 0 && p[i_lis].revents)
        accept_one();
    for (int i = 1; i < CONNS; i++)
        if (i_cn[i] >= 0 && p[i_cn[i]].revents && cn[i].fd == p[i_cn[i]].fd && conn_read(i, cn[i].fd))
            close_fd(&cn[i].fd);
    if (i_main >= 0 && p[i_main].revents && tcp_prot == p[i_main].fd && conn_read(0, tcp_prot)) {
        // The P-CSCF closed the connection: a new one when something waits for an answer.
        u32 waiting = 0;
        tcp_abort(&tcp_prot);
        conn_why = "closed_by_peer";
        for (int kind = 0; kind < K_COUNT; kind++)
            waiting += tx[kind].used ? 1u : 0u;
        o_begin("tcp");
        o_kv_s("closed_by", "peer");
        o_kv_u("waiting_for_an_answer", waiting);
        o_end();
        for (int kind = 0; kind < K_COUNT; kind++)
            if (tx[kind].used && out_raw(tx[kind].msg, tx[kind].len)) {
                tx[kind].used = 0;
                tx_done(kind, 0, 0, 0, 0, 0);
            }
    }
    if (more && wait_served)
        wait_served(p + i_more, more);
}

static void loop(void)
{
    for (;;) {
        u32 now = now_ms();
        if (got_signal) {
            char c[16];
            if (stop_signal)
                break; // a second signal
            stop_signal = got_signal;
            got_signal = 0;
            while (read(sig_pipe[0], c, sizeof(c)) > 0)
                ;
            o_begin("signal");
            o_kv_s("stopping", cs == CS_ACTIVE ? "bye" : cs == CS_INVITING ? "cancel" : "now");
            o_end();
            if (cs == CS_ACTIVE)
                bye_send();
            else if (cs == CS_INVITING && tx[K_INVITE].provisional)
                cancel_send();
            else if (cs != CS_ENDING && cs != CS_CANCELLING)
                break;
            arm(&tm_stop, now + 5000u);
        }
        timers(now);
        if (cs == CS_DONE || due(&tm_stop, now) || (!C.number_file && due(&tm_end, now)))
            break;
        loop_io(1000);
    }
    if (stop_signal)
        got_signal = stop_signal;
}

// ---------------------------------------------------------------------------------------------
// The run

static int usage(void)
{
    o_begin("usage [-c NUMBER_FILE] [-l SECONDS] [-w SECONDS] [-s AMR_OR_WAV_FILE] [-r AMR_OR_WAV_FILE] [-b MODE] "
            "[-j MILLISECONDS] [-n] [-a] [-f AUDIO_SETTINGS_FILE] [-S] [-d /dev/smdcntlN] "
            "[-e ENV] [-i IFACE] [-p IPV4[:PORT]] [-P PORT] [-T udp|tcp] [-t SECONDS] [-x EXPIRES] [-m IMEI_FILE] "
            "[-A USER_AGENT] [-D DOMAIN] [-u] [-N] [-k] [-v] | -C [-i IFACE]");
    o_end();
    return result(RC_USAGE);
}

static int call_arg(const char *a, const char *b)
{
    u32 v;
    if (str_eq(a, "-S") || str_eq(a, "-n") || str_eq(a, "-a")) {
        *(a[1] == 'S' ? &C.sip_uri : a[1] == 'n' ? &C.no_dtx : &C.live) = 1;
        return 1;
    }
    if (str_eq(a, "-c") || str_eq(a, "-s") || str_eq(a, "-r") || str_eq(a, "-f")) {
        if (!b || b[0] != '/')
            return -1;
        *(a[1] == 'c' ? &C.number_file : a[1] == 's' ? &C.send_file : a[1] == 'r' ? &C.recv_file : &C.audio_file) = b;
        return 2;
    }
    if (str_eq(a, "-b") || str_eq(a, "-j")) {
        int m = a[1] == 'b';
        if (!b || !parse_u32z(b, &v) || v < (m ? 0u : 20u) || v > (m ? 8u : 400u))
            return -1;
        if (m)
            C.mode_top = (int)v;
        else
            C.depth_ms = v;
        return 2;
    }
    if (str_eq(a, "-l") || str_eq(a, "-w")) {
        int l = a[1] == 'l';
        if (!b || !parse_u32z(b, &v) || v < (l ? 1u : 5u) || v > (l ? 3600u : 180u))
            return -1;
        *(l ? &C.length_s : &C.wait_s) = v;
        return 2;
    }
    return 0;
}

static int ended(int rc, const char *word)
{
    sound_stop();
    if (R.rec_fd >= 0)
        close_fd(&R.rec_fd);
    close_fd(&R.fd);
    close_fd(&R.fd_rtcp);
    close_fd(&lis);
    close_fd(&fd_uc_old);
    for (int i = 1; i < CONNS; i++)
        close_fd(&cn[i].fd);
    wipe(number, sizeof(number));
    wipe(ruri, sizeof(ruri));
    wipe(&call, sizeof(call));
    wipe(&sub, sizeof(sub));
    wipe(svc, sizeof(svc));
    wipe(ack_msg, sizeof(ack_msg));
    wipe(sdp, sizeof(sdp));
    wipe(tx, sizeof(tx));
    for (int i = 0; i < CONNS; i++)
        wipe(cn[i].buf, sizeof(cn[i].buf));
    int got = finish_cleanup(rc);
    if (got != rc)
        word = RC_WORDS[got < (int)COUNT(RC_WORDS) ? got : 1];
    return result_word(got, word);
}

static int run(void)
{
    for (int i = 0; i < CONNS; i++)
        cn[i].fd = -1;
    shown_digits = 4;
    sa_extra_s = C.wait_s + C.length_s + 120u;
    o_begin("options");
    o_kv_yes("call", C.number_file != 0);
    o_kv_u("length_s", C.length_s);
    o_kv_u("wait_s", C.wait_s);
    o_kv_yes("send_file", C.send_file != 0);
    o_kv_yes("receive_file", C.recv_file != 0);
    o_end();
    au_defaults();
    if (C.live || C.audio_file) {
        int line = C.audio_file ? au_load(C.audio_file) : 0;
        o_begin("audio");
        o_kv_s("settings", !C.audio_file ? "built_in" : line ? "unusable" : "file");
        if (line > 0)
            o_kv_u("line", (u32)line);
        o_end();
        if (line || !C.live)
            return result_word(RC_SETUP, RC_WORDS[RC_SETUP]);
        if (C.send_file)
            AC.capture = 0; // the file is what is sent: the microphone and its controls are left alone
    }
    if (C.recv_file) {
        size_t l = strlen(C.recv_file);
        R.rec_wav = l > 4u && ci_eqn(C.recv_file + l - 4u, 4, ".wav");
    }
    if (C.number_file && number_read()) {
        o_begin("number");
        o_kv_s("file", "unusable");
        o_end();
        return result_word(RC_SETUP, RC_WORDS[RC_SETUP]);
    }
    if (C.send_file) {
        int bad = send_file_load();
        o_begin("send_file");
        o_kv_s("read", bad ? "unusable" : "ok");
        if (bad) {
            o_kv_s("reason", send_file_why);
        } else if (R.file_wav) {
            o_kv_s("format", "wav");
            o_kv_u("rate", R.wav.rate);
            o_kv_u("channels", R.wav.channels);
            o_kv_u("ms", (u32)((u64)R.wav.frames * 1000u / R.wav.rate));
        } else {
            o_kv_s("codec", R.file_wb ? "amr-wb" : "amr");
            o_kv_u("frames", R.file_frames);
        }
        o_end();
        if (bad)
            return result_word(RC_SETUP, RC_WORDS[RC_SETUP]);
        nb_only = !R.file_wav && !R.file_wb;
    }
    int rc = do_register();
    if (rc || !registered || !sas_up) {
        o_begin("registration");
        o_kv_s("outcome", "failed");
        o_kv_u("code", (u32)rc);
        o_kv_s("reason", rc ? RC_WORDS[rc < (int)COUNT(RC_WORDS) ? rc : 1] : "registered_without_sas");
        o_end();
        if (rc == RC_SIGNAL || got_signal)
            return ended(RC_SIGNAL, RC_WORDS[RC_SIGNAL]);
        return ended(RC_NOT_REGISTERED, "not_registered");
    }
    // Kept from here on. The 200 is still in ans: the proxies for new requests.
    u32 now = now_ms();
    run_ms = now - run_start + (C.wait_s + C.length_s + 120u) * 1000u;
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
    if (C.number_file) {
        ruri_build();
        rand_hex(call.call_id, 16);
        rand_hex(call.ltag, 6);
        memcpy(call.to, ruri, sizeof(ruri));
        sdp_id = rnd32() & 0x7FFFFFFFu;
        if (rtp_open()) {
            call_failed("no_rtp_port");
        } else {
            if (C.recv_file)
                R.rec_fd = open(C.recv_file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            arm(&tm_invite, now + 1000u); // the SUBSCRIBE leaves first
        }
    } else {
        arm(&tm_end, now + C.length_s * 1000u);
    }
    loop();
    o_begin("kept");
    o_kv_u("requests_received", requests_in);
    o_kv_u("answers_received", answers_in);
    o_kv_u("notify", notifies);
    o_kv_u("register_again", refreshes);
    o_kv_u("ack_again", acks_again);
    o_end();
    if (!C.number_file)
        return ended(got_signal ? RC_SIGNAL : RC_OK, got_signal ? RC_WORDS[RC_SIGNAL] : "registered");
    if (answered || R.recv || R.sent)
        rtp_report();
    if (got_signal)
        return ended(RC_SIGNAL, RC_WORDS[RC_SIGNAL]);
    if (!answered)
        return ended(call_rc, call_rc == RC_CALL_REJECTED ? "call_rejected" : call_rc == RC_CALL_NO_ANSWER ? "no_answer"
                     : "call_failed");
    if (!media_ok)
        return ended(RC_CALL_FAILED, "call_failed");
    return R.recv ? ended(RC_OK, "ok") : ended(RC_NO_RTP, "answered_no_rtp");
}

int main(int argc, char **argv)
{
#ifdef IMS_REG_HOST
    if (argc < 2)
        return usage();
#endif
    if (!parse_args_with(argc, argv, call_arg) || O.want6 || O.pcscf_is6)
        return usage();
    return O.cleanup ? cleanup_only() : run();
}
