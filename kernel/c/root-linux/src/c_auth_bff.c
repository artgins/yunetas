/***********************************************************************
 *          c_auth_bff.c
 *          Auth_bff GClass — Backend For Frontend (BFF) for OAuth2.
 *
 *  httpOnly cookie token storage:
 *  ========================================
 *  This GClass acts as an HTTP server (not WebSocket) that mediates
 *  between the browser SPA and the IdP authorization server.
 *  It exposes five POST endpoints, plus the CORS preflight (OPTIONS):
 *
 *    POST /auth/login
 *      Body: { "username": "…", "password": "…" }
 *      Action: Direct Access Grant (grant_type=password) with IdP,
 *              write access_token and refresh_token as httpOnly cookies,
 *              return { "success": true, "username": "…", "email": "…",
 *                       "expires_in": N, "refresh_expires_in": N }.
 *      Note:   Requires "Direct Access Grants Enabled" in the IdP
 *              client configuration.
 *
 *    A login or callback whose IdP answer has no refresh_token opens a
 *    session that cannot be refreshed: its refresh_token cookie is
 *    cleared (Max-Age=0, so no refresh_token of an earlier session stays
 *    behind), the answer carries no "refresh_expires_in", and a WARNING
 *    says it, once per process. The tokens and
 *    "expires_in"/"refresh_expires_in" of an IdP answer are data of a
 *    peer: a token that is not a string, or has a byte outside cookie-octet
 *    (it goes into a Set-Cookie), is refused (502 auth_unexpected_error, a
 *    WARNING naming it and the WARNING of the 502), a body longer than
 *    BFF_IDP_BODY_MAX, headers longer than the HTTP client takes, or an
 *    answer that breaks the protocol, are refused by the HTTP client and
 *    answered 502 auth_unexpected_error (a logout clears the cookies all
 *    the same, with a WARNING), a
 *    Retry-After of a 429 is passed on only as delay-seconds (1 to 10
 *    digits) or a real HTTP-date (any of its three forms, passed on as
 *    IMF-fixdate), and a lifetime is a JSON integer or the text of one
 *    ("300"), else its default is used, with a WARNING naming the value.
 *    A request is sent to the IdP once: when the IdP closes the connection
 *    before answering it, the answer is 502 auth_service_unavailable, and
 *    the request is not sent again on the next connection (a refresh_token
 *    used twice can end the session at the IdP). A logout is the exception
 *    (see POST /auth/logout).
 *    A lifetime of 0 is a token with no expiry (Keycloak's offline
 *    token): its cookie has no Max-Age (a cookie of the browser session),
 *    and the answer says 0.
 *
 *    POST /auth/callback
 *      Body: { "code": "…", "code_verifier": "…", "redirect_uri": "…" }
 *      Action: exchange the PKCE authorization code with IdP
 *              server-side (grant_type=authorization_code + code_verifier),
 *              write access_token and refresh_token as httpOnly cookies,
 *              return { "success": true, "username": "…", "email": "…",
 *                       "expires_in": N, "refresh_expires_in": N }.
 *
 *    POST /auth/refresh
 *      Reads the "refresh_token" httpOnly cookie from the request.
 *      Action: call IdP refresh endpoint, overwrite cookies. An IdP
 *              answer with no refresh_token leaves the browser's
 *              refresh_token cookie as it is (RFC 6749 §6: the server
 *              MAY issue a new one; when it does not, the old one stays),
 *              and the answer carries no "refresh_expires_in".
 *      Returns { "success": true, "username": "…", "email": "…",
 *                "expires_in": N, "refresh_expires_in": N }.
 *
 *    POST /auth/logout
 *      Reads the "refresh_token" httpOnly cookie from the request.
 *      Action: call IdP logout endpoint, clear cookies (Max-Age=0).
 *              With no refresh_token cookie (a session opened without
 *              one) there is nothing to end at the IdP: no IdP call. The
 *              cookies are cleared only when the request carries the
 *              access_token cookie; with no cookie at all the answer has no
 *              Set-Cookie, whatever its Origin.
 *      A logout served ends in the browser whatever happens at the IdP:
 *      every answer to it clears the cookies, its errors too (the IdP cut
 *      the connection twice or stayed silent, no endpoints, the queue
 *      full, a refresh_token cookie the BFF did not write). End-session is
 *      idempotent, so it is the one request that may go twice: when the IdP
 *      closes the connection before answering, it is sent once more on the
 *      next connection (the IdP closing a connection kept open is the
 *      commonest cut, and a session left open on a shared machine is what a
 *      logout is for). All of it, the wait for the connection, for the
 *      discovery and the resend included, ends within
 *      idp_logout_timeout_ms: a SPA gives up long before idp_timeout_ms,
 *      and an answer that comes after it clears nothing. A request the
 *      Origin refuses (403) is not served and changes nothing: its answer
 *      has no Set-Cookie, whatever the cookie it carries.
 *      Returns { "success": true }.
 *
 *    The Origin of a request: /auth/login, /auth/callback, /auth/refresh
 *    and a /auth/logout with a cookie read or change the session, so their
 *    Origin must be the SPA's (else 403 origin_not_allowed, no IdP call):
 *    exactly allowed_origin when it is set; with allowed_origin unset the
 *    BFF serves its own origin only, and the Origin must be "https://"
 *    followed by the Host of the request, or "http://" too on a connection
 *    that is not TLS: behind a proxy that ends TLS the BFF cannot know the
 *    scheme of the browser, and only allowed_origin pins it. SameSite=Strict says
 *    same SITE, not same origin: a sibling subdomain sends the cookies too,
 *    and a POST with no body needs no CORS preflight. A missing Origin or
 *    "null" is refused: a browser sends Origin with every POST.
 *
 *    A token cookie longer than any the BFF writes (name and value over
 *    BFF_COOKIE_MAX) is not one of its cookies: 400 token_too_large, in
 *    /auth/refresh, /auth/logout and /auth/token alike (a logout clears the
 *    cookies all the same).
 *
 *    The values put in the form to the IdP (credentials, code, the
 *    refresh_token of a cookie) are form-urlencoded by C_PROT_HTTP_CL, and
 *    passed whole: the BFF keeps no copy of them in a buffer of its own.
 *    Answers leave in the order of their requests (pipelining): an answer
 *    known at once waits behind a request still at the IdP.
 *
 *    POST /auth/token
 *      Reads the "access_token" httpOnly cookie from the request.
 *      Action: return the access_token in the JSON body so the SPA can
 *              forward it in a C_IEVENT_CLI identity_card to a DIFFERENT
 *              backend host (multi-backend browsing).  Synchronous — no
 *              IdP round-trip.  Gated by the `expose_access_token` attr
 *              (default false); when disabled the endpoint responds 404 as
 *              if it did not exist.  This is a DELIBERATE, opt-in
 *              relaxation: it makes the access_token readable by JavaScript,
 *              so enable it ONLY on a BFF whose SPA must forward the token
 *              cross-origin (e.g. gui_treedb).  Keep it off everywhere else.
 *              Origin-pinned (fail-closed): the token is emitted only when the
 *              request Origin exactly matches `allowed_origin`, and only when
 *              that origin is configured — so the token can never be exposed
 *              without also pinning the single SPA origin allowed to read it.
 *      Returns { "success": true, "access_token": "…" }.
 *
 *    OPTIONS *
 *      CORS preflight response.
 *
 *  What a browser can make the BFF hold:
 *  ========================================
 *    Its browser side is open to anybody, before any login, and its
 *    channels are a pool: a connection held is a channel nobody else logs
 *    in by. So the BFF gives the limits of that side to the C_PROT_HTTP_SR
 *    below it, at its start, whatever the configuration of that gobj says:
 *      browser_max_body_size       its `max_body_size`. The bodies of the
 *                                  endpoints are a few hundred bytes; a
 *                                  longer one is answered 413. Without it
 *                                  a body was held up to half the largest
 *                                  memory block of the yuno (100 MB in
 *                                  auth_bff), and parsed when json, before
 *                                  the BFF saw the request.
 *      browser_timeout_request     its `timeout_request`: a request that
 *                                  does not arrive whole in this time is
 *                                  answered 408, and a connection that
 *                                  sends no request is dropped.
 *      browser_timeout_inactivity  its `timeout_inactivity`: a connection
 *                                  kept open with nothing asked. It also
 *                                  runs while the browser waits for its
 *                                  answer, so it is longer than the longest
 *                                  wait for an IdP (idp_connect_timeout_ms
 *                                  plus idp_timeout_ms).
 *
 *  The brake of /auth/login, and the address of the browser:
 *  ========================================
 *    A login is a password grant at the IdP, and to the IdP every login
 *    comes from the BFF: its events name one address, and what stands in
 *    front of it cannot count by client. Both are opt-in:
 *      max_login_failures          0 (the default): no brake, every login
 *                                  goes to the IdP. Over 0: the logins of
 *                                  ONE user from ONE address (an ipv6 by
 *                                  its /64) that did not pass are counted,
 *                                  when they are taken; so many go with no
 *                                  wait, and from the one that reaches it
 *                                  the next login of that pair goes only
 *                                  after a wait (login_failure_wait, twice
 *                                  the one before each time, up to
 *                                  login_failure_max_wait). In between it
 *                                  is answered 429 auth_rate_limited with
 *                                  a Retry-After, and the IdP is not asked
 *                                  (the right password too). A login the
 *                                  IdP accepts forgets its pair, and so
 *                                  does time. A login the IdP did not
 *                                  judge (queue full, IdP down, a 5xx, a
 *                                  timeout) is taken off the count. The table is one for all the
 *                                  channels of the process, in memory, of
 *                                  max_login_failure_records pairs.
 *      idp_forward_client_address  the requests to the IdP carry
 *                                  "X-Forwarded-For: <address of the
 *                                  browser>". The IdP must be told to
 *                                  trust it from the BFF only.
 *    The address of the browser is the peer's of its connection. Behind a
 *    proxy every peer is the proxy: with `client_address_header` set, and
 *    only on a connection whose peer is one of `trusted_proxies`, it is
 *    the last address of that header, the one the proxy wrote (what comes
 *    before it in the header is what the browser sent, and anybody writes
 *    that). A header a trusted proxy did not write well is said with a
 *    WARNING, and the address is the proxy's.
 *
 *  Failover between IdPs (`issuers`):
 *  ========================================
 *    Two IdPs that serve the same realm (one imported from the other,
 *    with its keys) issue tokens every c_authz of the yunos accepts, but
 *    each keeps its own sessions: a code, and a refresh_token, can only
 *    be used at the IdP that issued them (the other answers invalid_grant,
 *    "Invalid token issuer"). So the IdP of a request depends on the
 *    request:
 *
 *    /auth/login     the first IdP of `issuers` that is up (or whose
 *                    idp_down_retry_ms has passed). It passes to the next
 *                    one when this one cannot be reached within
 *                    idp_failover_connect_ms, fails its OIDC discovery, or
 *                    answers 502/503/504 (a proxy whose Keycloak is down):
 *                    in all three the IdP never took it. And it passes when
 *                    the IdP does not answer it within
 *                    idp_failover_response_ms while another IdP is up: the
 *                    IdP that dies with the connection to it open (the
 *                    keep-alive of an earlier request) is only silent, and
 *                    a host that dies closes nothing. A silent IdP that was
 *                    only slow keeps a session nobody uses; one that is
 *                    slow while the others are down is waited for
 *                    (idp_timeout_ms): all the logins went to it, and that
 *                    is when it is slow. Any other login an IdP took is
 *                    never sent to another (a connection dropped after it
 *                    was sent: 502). The last IdP it tries waits
 *                    idp_connect_timeout_ms and idp_timeout_ms, and
 *                    answers as with one IdP.
 *    /auth/refresh   the IdP that issued the session: the `iss` of the
 *    /auth/logout    refresh_token (a JWT; read, not verified, only to
 *                    choose where it goes). When that IdP is down they
 *                    fail as with one IdP: the session cannot be moved.
 *    /auth/callback  the first IdP (the SPA sent the browser to it).
 *
 *    Each IdP has its own outbound connection ("<bff>-idp", "-idp2"...),
 *    and is discovered the first time a request needs it (only the first
 *    one at mt_start, which waits idp_failover_connect_ms to connect, as
 *    a login does: the requests that come meanwhile wait for it). An IdP
 *    that fails a login is DOWN: the logins skip it for
 *    idp_down_retry_ms, and the next one after that tries it again -- no
 *    timer, no polling. One that could not be reached is up again
 *    as soon as its connection opens; any answer of its own (not a 5xx)
 *    puts it up too. Its transitions are a WARNING and an INFO, with more
 *    than one IdP only. view-status lists the IdPs and their state, and
 *    the `idp_failovers` stat counts the logins passed to the next one.
 *
 *  Architecture:
 *  - Uses C_PROT_HTTP_SR as the lower transport layer.
 *  - For outbound IdP calls uses C_PROT_HTTP_CL + C_TASK
 *    (same pattern as C_TASK_AUTHENTICATE).
 *  - One IdP request is processed at a time per connection;
 *    concurrent requests are queued in PENDING_AUTH.
 *
 *  Cookie attributes:
 *    HttpOnly    — not accessible from JavaScript
 *    Secure      — HTTPS only
 *    SameSite=Strict — CSRF protection
 *    Path=/      — sent with all requests to this origin
 *    Domain=<cookie_domain> — only when `cookie_domain` is configured and
 *                the request Host is that domain or one of its
 *                subdomains (see effective_cookie_domain); a Domain has
 *                no port, so the cookie set by the BFF (on the port its
 *                yuno configures) travels with the WebSocket upgrade to
 *                the backend yuno on any port of the same host
 *
 *  One variant per cookie: a cookie with no Domain and one with a Domain
 *  are two cookies to a browser, and it sends the older first. Every
 *  answer that writes a cookie also expires its other variants it can
 *  name (host-only, Domain=<host name of the request>), before writing it,
 *  so a change of `cookie_domain` does not leave a stale token for the
 *  BFF to read (make_clear_other_variants).
 *
 *  Copyright (c) 2026, ArtGins.
 *  All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <strings.h>    /* strcasecmp(), strcasestr() */
#include <stdio.h>
#include <limits.h>
#include <time.h>
#include <ctype.h>
#include <arpa/inet.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <command_parser.h>
#include <stats_parser.h>      /* build_stats_response() for mt_stats */

#include "msg_ievent.h"
#include "c_prot_http_cl.h"
#include "c_prot_http_sr.h"
#include "c_task.h"
#include "c_tcp.h"
#include "c_timer.h"
#include "c_auth_bff.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  Pending request queue sizing.
 *
 *  `pending_queue_size` is a per-instance attr (SDF_RD) so different
 *  channels can be tuned independently — a low-traffic internal BFF
 *  keeps the default, a front-line one exposed to bursty login storms
 *  can raise it without recompiling.
 *
 *  The compile-time ceiling MAX_PENDING_QUEUE_SIZE is a safety cap so
 *  a misconfigured attr can't silently allocate gigabytes: each
 *  PENDING_AUTH entry holds the json of one request (its credentials,
 *  code or refresh_token, a few KB).
 */
#define DEFAULT_PENDING_QUEUE_SIZE    16

/*
 *  The limits of the browser side (see "What a browser can make the BFF
 *  hold"), and the texts of their defaults in attrs_table.
 *  - The body: the longest one is that of /auth/callback, a code (IdPs
 *    issue them of up to about 4 KB), a code_verifier (128 bytes at most,
 *    RFC 7636) and a redirect_uri. Four times BFF_COOKIE_MAX.
 *  - The request: as the TLS handshake before it (C_TCP's
 *    `timeout_tls_handshake`, 10 s). A request fits in one or two segments.
 *  - The inactivity: over idp_connect_timeout_ms plus idp_timeout_ms (60 s
 *    with their defaults), the longest a browser waits for an answer.
 */
#define DEFAULT_BROWSER_MAX_BODY_SIZE       16384
#define DEFAULT_BROWSER_TIMEOUT_REQUEST     10000   /* milliseconds */
#define DEFAULT_BROWSER_TIMEOUT_INACTIVITY  75      /* seconds */
#define BFF_TEXT_OF(x)                      BFF_TEXT_OF_(x)
#define BFF_TEXT_OF_(x)                     #x
#define MAX_PENDING_QUEUE_SIZE      1024
#define COOKIE_NAME_AT      "access_token"
#define COOKIE_NAME_RT      "refresh_token"

/*
 *  IdP tokens are JWTs whose size grows with roles/groups (a Keycloak
 *  access_token with many client roles exceeds 4 KB). A token travels in
 *  a cookie, and a browser keeps a cookie only when its name and value
 *  take at most 4096 bytes (RFC 6265bis, the Set-Cookie algorithm, and
 *  what Chrome and Firefox keep; RFC 6265 §6.1 is only a minimum, and
 *  counts the attributes too): a bigger one is dropped with nothing said,
 *  and the session opens with no token. So the BFF refuses a token whose
 *  cookie would pass BFF_COOKIE_MAX. One max for the stored token, the
 *  extraction buffers and the Set-Cookie build, so a token that fits one
 *  always fits the others.
 */
#define BFF_COOKIE_MAX      4096    /* name + value of one cookie */
#define BFF_TOKEN_MAX       BFF_COOKIE_MAX
#define BFF_SET_COOKIE_MAX  (BFF_TOKEN_MAX + 512)   /* + name/attrs/Domain */

/*
 *  The largest body of an IdP answer the BFF reads (its C_PROT_HTTP_CL
 *  `max_body_size`). A token answer carries tokens that fit a cookie
 *  each, and a discovery document is a few KB: a longer body is not an
 *  answer of an IdP, and is refused (502 auth_unexpected_error) after
 *  this many bytes, not read to the maximum memory block.
 */
#define BFF_IDP_BODY_MAX    (1024*1024)

/*
 *  The longest host name (RFC 1035: 253 bytes in its text form): a Host
 *  whose name is longer is not one, and effective_cookie_domain() refuses
 *  it, naming its length.
 */
#define BFF_HOST_NAME_MAX   253

/*
 *  The longest delay-seconds of a Retry-After passed on: 10 digits are
 *  more than 300 years, so a longer one is not a delay of an IdP.
 */
#define BFF_RETRY_AFTER_DIGITS_MAX  10

/*
 *  The times a logout (see get_logout_from_idp()) or an OIDC discovery (see
 *  discover_oidc()) goes to the IdP
 */
#define BFF_LOGOUT_SENDS_MAX    2
#define BFF_DISCOVERY_SENDS_MAX 2

/*
 *  The most IdPs a BFF fails over between (`issuers`): its tried ones are
 *  a bit mask in the request (`_tried`)
 */
#define BFF_IDPS_MAX            4

/*
 *  The Max-Age of a cookie whose token has no lifetime from the IdP: the
 *  cookie is written with no Max-Age, a cookie of the browser session.
 *  An IdP says "no expiry" with a lifetime of 0 (Keycloak answers
 *  "refresh_expires_in": 0 for an offline token), and Max-Age=0 would
 *  tell the browser to delete the cookie on arrival.
 */
#define BFF_SESSION_COOKIE  (-1)

/*
 *  The brake of /auth/login (see the header): the logins of a user from an
 *  address are forgotten when none came for this many times
 *  `login_failure_max_wait` (ten minutes with its default), and a full
 *  table, like a header a trusted proxy did not write, is said at most
 *  once per BFF_LOGIN_BRAKE_LOG_MS.
 */
#define BFF_LOGIN_FAILURES_FORGET_WAITS 10
#define BFF_LOGIN_BRAKE_LOG_MS          60000

/*
 *  http-parser method codes (from llhttp / http_parser).
 *  We only need GET (1), POST (3), and OPTIONS (6).
 */
#ifndef HTTP_GET
#define HTTP_GET        1
#define HTTP_POST       3
#define HTTP_OPTIONS    6
#endif

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef enum {
    BFF_CALLBACK,
    BFF_LOGIN,
    BFF_REFRESH,
    BFF_LOGOUT
} bff_action_t;

/*
 *  One queued browser request waiting for its IdP response.
 *  Stored in priv->dl_pending (dl_list).  The queue is flushed when
 *  the browser disconnects, so every entry always belongs to the
 *  browser currently plugged into this BFF instance.
 */
typedef struct _PENDING_AUTH {
    DL_ITEM_FIELDS
    bff_action_t action;
    json_t      *jn_request;            /* a request for the IdP, owned: the output_data of its task (see read_request) */
    json_t      *answer;                /* an answer built, waiting for its turn (see send_json_response); NULL: a request for the IdP */
} PENDING_AUTH;

/*
 *  One IdP of the BFF: its issuer, its endpoints and its own outbound
 *  connection. A BFF with `issuers` has one per entry; with `issuer` or
 *  explicit endpoints, one. See "Failover between IdPs" in the header.
 */
typedef struct _IDP_SLOT {
    int     idx;                        /* its position in `issuers` */
    char    name[NAME_MAX];             /* name of its gobjs (outbound, tasks) */
    char    issuer[512];                /* "" with explicit endpoints */
    char    token_url[PATH_MAX];        /* full URL — empty until discovery resolves it */
    char    end_session_url[PATH_MAX];  /* full URL — empty until discovery resolves it */
    BOOL    discovery_done;             /* TRUE once endpoints are usable */
    hgobj   gobj_idprovider;            /* C_PROT_HTTP_CL */

    BOOL        down;                   /* a login does not go to it, until down_retry */
    BOOL        down_by_connect;        /* it could not be reached: up again when it connects */
    uint64_t    down_retry;             /* msectimer: a login tries it again after it */
    char        down_cause[128];
    time_t      down_since;
} IDP_SLOT;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
GOBJ_DECLARE_EVENT(EV_DESTROY_LEFT_TASKS);  // defined with the gclass, below

PRIVATE BOOL stats_match(const char *stats, const char *name);
PRIVATE const char *action_name(bff_action_t a);
PRIVATE void process_next(hgobj gobj);
PRIVATE void create_idp_outbound(hgobj gobj, IDP_SLOT *slot, const char *http_url);
PRIVATE int find_idp_by_issuer(hgobj gobj, const char *issuer);
PRIVATE BOOL login_can_fail_over(hgobj gobj, json_t *request, int idx);
PRIVATE BOOL login_has_idp_up_to_go(hgobj gobj, json_t *request, int idx);
PRIVATE void mark_idp_down(hgobj gobj, IDP_SLOT *slot, BOOL by_connect, const char *cause);
PRIVATE void mark_idp_up(hgobj gobj, IDP_SLOT *slot);
PRIVATE void arm_connect_watchdog(hgobj gobj);
PRIVATE void set_browser_limits(hgobj gobj);
PRIVATE void clear_logout_timeout(hgobj gobj);
PRIVATE void flush_pending_with_error(hgobj gobj, int status_code,
    const char *error_code, const char *error_msg
);
PRIVATE void send_json_response(hgobj gobj, hgobj browser, int status_code,
    const char *status_text, json_t *jn_body, const char *extra_headers
);
PRIVATE void free_pending(void *item);
PRIVATE void queue_answer(hgobj gobj, hgobj browser, json_t *kw_resp);
PRIVATE void send_answers_in_turn(hgobj gobj);
PRIVATE int read_request(hgobj gobj, json_t *kw, hgobj src);
PRIVATE BOOL request_origin_allowed(hgobj gobj, const char *endpoint,
    const char *origin, const char *host, char *why, size_t why_size
);
PRIVATE BOOL redirect_uri_is_prefix(const char *allowed_ruri);
PRIVATE BOOL idp_response_refused(hgobj gobj, json_t *kw, char *what, size_t what_size);
PRIVATE void send_error_response(hgobj gobj, hgobj browser,
    int status_code, const char *status_text,
    const char *error_code, const char *error_msg,
    const char *extra_headers
);
PRIVATE void send_idp_answer_refused(hgobj gobj, hgobj browser,
    const char *error_code, const char *error_msg,
    const char *extra_headers
);
PRIVATE void answer_error_to_browser(hgobj gobj, hgobj browser,
    int status_code, const char *status_text,
    const char *error_code, const char *error_msg,
    const char *extra_headers,
    BOOL idp_answer_refused
);
PRIVATE const char *find_cookie(const char *cookie_header, const char *name,
    size_t *value_len
);
PRIVATE void send_logout_success_to_browser(
    hgobj gobj,
    hgobj browser,
    const char *cors_hdrs,
    const char *request_host,
    size_t host_name_len
);
PRIVATE void answer_logout_without_refresh_token(
    hgobj gobj,
    hgobj browser,
    const char *cors_hdrs,
    const char *cookie_hdr,
    const char *origin,
    const char *request_host,
    size_t host_name_len
);
PRIVATE void answer_request_failed(hgobj gobj, hgobj browser, json_t *request,
    int status_code, const char *error_code, const char *error_msg
);
PRIVATE void get_browser_address(hgobj gobj, hgobj browser, json_t *jn_headers,
    char *address, size_t address_size
);
PRIVATE void login_failures_key(char *key, size_t key_size,
    const char *address, const char *username
);
PRIVATE json_int_t login_waits(hgobj gobj, hgobj browser, const char *key,
    const char *username, const char *address
);
PRIVATE json_int_t login_taken(hgobj gobj, hgobj browser, const char *key,
    const char *username, const char *address
);
PRIVATE void login_passed(const char *key);
PRIVATE void login_not_judged(hgobj gobj, json_t *request);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};

PRIVATE const char *a_help[]   = {"h", "?", 0};
PRIVATE const char *a_status[] = {"status", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name------------alias-----------items-----------json_fn-----------description---------- */
SDATACM (DTP_SCHEMA,    "help",         a_help,         pm_help,        cmd_help,         "Command's help"),
SDATACM (DTP_SCHEMA,    "view-status",  a_status,       0,              cmd_view_status,  "Snapshot of this BFF instance: queue, pending tasks and active IdP round-trip"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag----default-description*/
SDATA (DTP_STRING,      "issuer",               SDF_RD, "",     "OIDC issuer URL (e.g. https://auth.example.com/realms/foo/). Triggers discovery via /.well-known/openid-configuration. Ignored when `issuers` is set"),
SDATA (DTP_LIST,        "issuers",              SDF_RD, "[]",   "OIDC issuer URLs of the same realm, in order of preference (at most 4): a login goes to the first that answers, and passes to the next when one cannot be reached, fails its discovery, answers 502/503/504 before Keycloak takes it, or does not answer within idp_failover_response_ms while the next is up; a refresh and a logout go to the issuer of the session (the `iss` of its refresh_token). Each one is discovered the first time a request needs it. Not with token_endpoint/end_session_endpoint"),
SDATA (DTP_INTEGER,     "idp_failover_connect_ms",SDF_RD,           "4000", "With `issuers`: how long a login waits for an IdP to CONNECT before it passes to the next one (the last one it tries waits idp_connect_timeout_ms). Keep the sum under the time a SPA waits (15 s). 0 or less: idp_connect_timeout_ms"),
SDATA (DTP_INTEGER,     "idp_failover_response_ms",SDF_RD,          "5000", "With `issuers`: how long a login waits for the ANSWER of an IdP (to it, or to the OIDC discovery it waits for), once sent, before it passes to the next one -- only when the next one is up, so a slow IdP is not left for a down one (that and the last IdP wait idp_timeout_ms). It is the IdP that dies with the connection to it open: nothing says it is gone. Keep idp_failover_connect_ms plus this under the time a SPA waits (15 s). 0 or less: idp_timeout_ms"),
SDATA (DTP_INTEGER,     "idp_down_retry_ms",    SDF_RD,             "60000","With `issuers`: an IdP that failed a login is skipped by the logins for this long; the next login after it tries it again. An IdP that could not be reached is back as soon as its connection opens"),
SDATA (DTP_STRING,      "token_endpoint",       SDF_RD, "",     "Explicit OAuth2 token endpoint URL. Overrides discovery"),
SDATA (DTP_STRING,      "end_session_endpoint", SDF_RD, "",     "Explicit OIDC end_session endpoint URL. Overrides discovery"),
SDATA (DTP_STRING,      "client_id",            SDF_RD, "",     "IdP client_id (resource)"),
SDATA (DTP_STRING,      "client_secret",        SDF_RD|SDF_SECRET, "",     "Client secret (leave empty for public clients with PKCE)"),
SDATA (DTP_STRING,      "cookie_domain",        SDF_RD, "",     "Cookie Domain attribute (shared hostname without port)"),
SDATA (DTP_STRING,      "allowed_origin",       SDF_RD, "",     "The origin of the SPA (e.g. https://app.example.com): the CORS Access-Control-Allow-Origin, and the one Origin whose login, callback, refresh, logout and token are served (else 403). It is what pins the scheme. Empty: no CORS, and the Origin must be this BFF's own: https:// and the Host of the request, or http:// and it on a connection that is not TLS (behind a proxy that ends TLS the BFF cannot tell the scheme of the browser)"),
SDATA (DTP_STRING,      "allowed_redirect_uri", SDF_RD, "",     "The redirect_uri a callback may have: exactly this; or, when it ends with '/' after its scheme and host (e.g. https://app.example.com/app/), a redirect_uri starting with it whose rest is a path and query in it (visible ASCII, no '\\', no '#', no '.', '..' or empty segment, also before a ';', and no %XX in the path of a byte out of visible ASCII or of . / \\ ; ? # %). Empty: not checked"),
SDATA (DTP_BOOLEAN,     "expose_access_token",  SDF_RD, "false", "Enable POST /auth/token (returns the access_token to JS for multi-backend identity_card forwarding). DELIBERATE, opt-in relaxation of the httpOnly-cookie rule: leave false everywhere except a BFF whose SPA must forward the token to OTHER backend hosts. Requires allowed_origin to be set (the token is origin-pinned to it, fail-closed)"),
SDATA (DTP_DICT,        "crypto",               SDF_RD,             "{\"ssl_use_system_ca\": true, \"ssl_verify_mode\": \"required\"}",   "TLS crypto for IdP outbound calls. Verifying-by-default against the system CA (public IdP). For a private/self-signed IdP CA, override with {\"ssl_trusted_certificate\":\"/path/ca.pem\"}. mbedTLS has no system store: set ssl_trusted_certificate there"),
SDATA (DTP_INTEGER,     "pending_queue_size",   SDF_RD,             "16",   "Max pending IdP requests per channel; clamped to [1, 1024]. Raise for front-line BFFs under burst"),
SDATA (DTP_INTEGER,     "idp_timeout_ms",        SDF_RD,             "30000","Outbound IdP watchdog timeout in milliseconds; 0 or less is the default, 30000 (a round-trip is always bounded). When a round-trip exceeds this, the BFF sends 504 to the browser and drains the task"),
SDATA (DTP_INTEGER,     "idp_connect_timeout_ms",SDF_RD,             "30000","How long to wait for the outbound to CONNECT before giving up on the task in flight. Separate from idp_timeout_ms, which times the round-trip once connected: while unconnected C_TASK arms nothing, so without this a task waits forever (see ac_timeout). 0 disables"),
SDATA (DTP_INTEGER,     "idp_logout_timeout_ms", SDF_RD,            "10000","The whole of a logout, in milliseconds: the wait for the discovery and the connection, the end-session and its resend. When it passes, the BFF answers (504, or 502 behind a discovery) with the cookies cleared. Keep it under the time a SPA waits (15 s). 0: only idp_timeout_ms and idp_connect_timeout_ms bound a logout"),
SDATA (DTP_INTEGER,     "browser_max_body_size", SDF_RD,            BFF_TEXT_OF(DEFAULT_BROWSER_MAX_BODY_SIZE), "Largest body of a browser's request, in bytes: the max_body_size the BFF gives to the C_PROT_HTTP_SR below it at its start, whatever that gobj's configuration says. A longer one is answered 413, with ONE warning, and never reaches the BFF. 0 or less is the default, 16384 (a browser's body is always bounded: the bodies of the endpoints are a few hundred bytes)"),
SDATA (DTP_INTEGER,     "browser_timeout_request", SDF_RD,          BFF_TEXT_OF(DEFAULT_BROWSER_TIMEOUT_REQUEST), "Milliseconds a browser's request has to arrive whole, the first one from the open of the connection: the timeout_request the BFF gives to the C_PROT_HTTP_SR below it. A late request is answered 408, with ONE warning; a connection with no byte of a request is dropped in silence. A connection is a channel of the pool: this is how long a peer that sends nothing, or a byte now and then, holds one. 0 or less is the default, 10000"),
SDATA (DTP_INTEGER,     "browser_timeout_inactivity", SDF_RD,       BFF_TEXT_OF(DEFAULT_BROWSER_TIMEOUT_INACTIVITY), "SECONDS a browser's connection stays open with nothing received, between requests and while it waits for an answer: the timeout_inactivity the BFF gives to the C_PROT_HTTP_SR below it. Keep it over idp_connect_timeout_ms plus idp_timeout_ms, or a browser waiting for a slow IdP is dropped before its answer. 0 or less is the default, 75"),
SDATA (DTP_INTEGER,     "max_login_failures",   SDF_RD,             "0",    "The brake of /auth/login. 0: none, every login goes to the IdP (the default). Over 0: logins of one user from one address that did not pass, taken with no wait between them; the one that reaches it starts a wait, and until it ends a login of that user from that address is answered 429 auth_rate_limited and the IdP is not asked. Behind a proxy set client_address_header too, or every browser has the address of the proxy"),
SDATA (DTP_INTEGER,     "login_failure_wait",   SDF_RD,             "1000", "Milliseconds of the first wait after max_login_failures; each login after it waits twice the one before, up to login_failure_max_wait"),
SDATA (DTP_INTEGER,     "login_failure_max_wait",SDF_RD,            "60000","Milliseconds, the longest wait between two logins of one user from one address that go to the IdP. Its logins are forgotten when the IdP accepts one, or 10 times this after the last one"),
SDATA (DTP_INTEGER,     "max_login_failure_records",SDF_RD,         "10000","Pairs (user, address) whose logins are kept in memory, for all the channels of the process; 0 no limit. A full table forgets the one whose last login is the oldest"),
SDATA (DTP_BOOLEAN,     "idp_forward_client_address",SDF_RD,        "false","The requests to the IdP carry X-Forwarded-For with the address of the browser, so the IdP's events and what stands in front of it see the client and not the BFF. The IdP must trust that header from the BFF only (Keycloak: proxy-headers xforwarded, and proxy-trusted-addresses with the address of the BFF)"),
SDATA (DTP_STRING,      "client_address_header",SDF_RD,             "",     "Behind a proxy: the header in which the proxy writes the address of the browser (X-Real-IP, X-Forwarded-For). Read only on a connection whose peer is one of trusted_proxies, and its LAST address is taken (the proxy must write it: a header it only passes on is the browser's). Empty: the address of the browser is the peer's"),
SDATA (DTP_LIST,        "trusted_proxies",      SDF_RD,             "[\"127.0.0.1\", \"::1\"]", "Addresses of the proxies whose client_address_header is believed"),
SDATA (DTP_POINTER,     "user_data",            0,                  0,      "user data"),
SDATA (DTP_POINTER,     "user_data2",           0,                  0,      "more user data"),
SDATA (DTP_POINTER,     "subscriber",           0,                  0,      "subscriber of output-events. If it's null then subscriber is the parent."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,   /* High-level request flow */
    TRACE_TRAFFIC   = 0x0002,   /* Full HTTP payloads (sensitive fields masked) */
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",    "Trace request flow: connect, request, queue, IdP round-trip, response"},
{"traffic",     "Trace full payloads: headers, bodies, IdP data (passwords/tokens/codes masked)"},
{0, 0}
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    /*
     *  Pending request queue.  Each browser request that arrives while
     *  an earlier request is still in flight is parked here until
     *  process_next picks it up.  The queue is **flushed on browser
     *  disconnect** (ac_on_close) so every item always belongs to the
     *  browser currently plugged into this BFF instance.
     */
    dl_list_t       dl_pending;
    int             queue_size_max;     /* cap from attr, for 503 rejection */
    int             q_answers;          /* entries of dl_pending that are an answer waiting for its turn */
    BOOL            answer_in_turn;     /* the request being read is answered after the ones before it */

    /* Current outbound Identity Provider connection */
    BOOL            processing;
    hgobj           gobj_task;          /* C_TASK */
    hgobj           gobj_timer;         /* C_TIMER: watchdog over the task in flight */
    hgobj           gobj_logout_timer;  /* C_TIMER: the time of the logout at the head, armed once (arm_logout_timeout) */
    BOOL            logout_timer_armed;

    /*
     *  task_valid flags whether the in-flight task's reply (or timeout)
     *  still belongs to a live browser.  Set TRUE in process_next when
     *  a task is dispatched; cleared in ac_on_close when the browser
     *  disconnects.  The result handlers and ac_end_task check it to
     *  avoid forwarding a reply / 504 to no-one (or, worse, to a
     *  different browser that reconnected on a persistent channel).
     *
     *  Replaces the browser_gen counter — since the queue is flushed on
     *  disconnect, there is always at most one in-flight task and its
     *  validity is binary, not a generation count.
     */
    BOOL            task_valid;

    /*
     *  The IdPs, and the one of what is in flight (`cur`: a task or a
     *  discovery, never both). Their endpoints are resolved in mt_create
     *  from one of:
     *    1. Explicit token_endpoint + end_session_endpoint attrs (one IdP)
     *    2. OIDC discovery (<issuer>/.well-known/openid-configuration),
     *       of each issuer the first time a request needs it
     *  process_next gates on discovery_done so requests queue while
     *  discovery is in flight. `cur` always points to a slot: with no IdP
     *  configured (n_idps 0) to an empty one.
     */
    IDP_SLOT    idps[BFF_IDPS_MAX];
    int         n_idps;
    IDP_SLOT   *cur;
    BOOL        can_fail_over;          /* what is in flight is a login another IdP can take */
    BOOL        answer_can_fail_over;   /* ...and its IdP has idp_failover_response_ms to answer it */
    hgobj       gobj_discovery_task;    /* one-shot OIDC discovery task; NULL when idle */

    /*
     *  What the connect watchdog saw when it ended the task in flight
     *  (ac_timeout): said by the end of that task (ac_end_task), in the
     *  one ERROR of the failure.
     */
    BOOL        connect_timed_out;
    BOOL        connect_was_connected;
    const char *connect_tcp_state;
    BOOL        logout_timed_out;   /* it was the time of a logout that fired */

    /*
     *  Statistics — plain counters in PRIVATE_DATA, NOT SDF_*STATS
     *  attributes, so the hot path stays a single ++ instruction with
     *  no JSON cost.  Exposed via mt_stats() below; mt_stats also
     *  honours the standard "__reset__" stat name to zero them.
     */
    uint64_t        st_requests_total;  /* requests accepted (any endpoint) */
    uint64_t        st_q_max_seen;      /* high-water mark of q_count */
    uint64_t        st_q_full_drops;    /* requests rejected because q full */
    uint64_t        st_idp_calls;        /* IdP round-trips started */
    uint64_t        st_idp_ok;           /* IdP round-trips with status 200 */
    uint64_t        st_idp_errors;       /* IdP round-trips with non-200 */
    uint64_t        st_bff_errors;      /* 4xx/5xx returned to the browser */
    uint64_t        st_responses_dropped; /* IdP replies dropped because browser closed */
    uint64_t        st_idp_timeouts;     /* an IdP task ended by timeout (request or discovery) */
    uint64_t        st_idp_failovers;    /* logins passed to the next IdP */
    uint64_t        st_logins_braked;    /* logins answered 429 by the brake, the IdP not asked */
} PRIVATE_DATA;

PRIVATE BOOL no_refresh_token_said = FALSE;    /* the WARNING of a login with no refresh_token, once per process */
PRIVATE BOOL unknown_issuer_said = FALSE;      /* the WARNING of a refresh_token of no issuer of `issuers`, once per process */

/*
 *  The brake of /auth/login, of the process: a browser takes any channel of
 *  the pool, and each channel is a C_AUTH_BFF. "address username" -> the
 *  logins of the pair that did not pass (a KEY, not a kw path), the oldest
 *  login first. It lives while a C_AUTH_BFF does (mt_create, mt_destroy).
 */
PRIVATE json_t *login_failures = NULL;
PRIVATE int login_failures_holders = 0;         /* the C_AUTH_BFF alive */
PRIVATE uint64_t t_login_failures_full = 0;     /* msectimer: no log of a full table before it */
PRIVATE json_int_t login_failures_evicted = 0;  /* pairs a full table forgot since its last log */
PRIVATE uint64_t t_proxy_header_said = 0;       /* msectimer: no log of a bad client_address_header before it */




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Initialise the pending-request list and cache the size cap.
     */
    dl_init(&priv->dl_pending, gobj);

    if(login_failures_holders == 0) {
        login_failures = json_object();
        t_login_failures_full = 0;
        login_failures_evicted = 0;
        t_proxy_header_said = 0;
    }
    login_failures_holders++;

    int requested = (int)gobj_read_integer_attr(gobj, "pending_queue_size");
    if(requested < 1) {
        requested = DEFAULT_PENDING_QUEUE_SIZE;
    } else if(requested > MAX_PENDING_QUEUE_SIZE) {
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_PARAMETER,
            "msg",              "%s", "pending_queue_size clamped to MAX_PENDING_QUEUE_SIZE",
            "requested",        "%d", requested,
            "max",              "%d", MAX_PENDING_QUEUE_SIZE,
            NULL
        );
        requested = MAX_PENDING_QUEUE_SIZE;
    }
    priv->queue_size_max = requested;

    const char *allowed_ruri = gobj_read_str_attr(gobj, "allowed_redirect_uri");
    size_t allowed_ruri_len = strlen(allowed_ruri? allowed_ruri : "");
    if(allowed_ruri_len > 0 && allowed_ruri[allowed_ruri_len-1] == '/' &&
            !redirect_uri_is_prefix(allowed_ruri)) {
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_PARAMETER,
            "msg",                  "%s", "👤BFF allowed_redirect_uri ends with '/' with no "
                                          "scheme and host before it: a redirect_uri must be "
                                          "exactly it",
            "allowed_redirect_uri", "%s", allowed_ruri,
            NULL
        );
    }

    /*
     *  The IdPs. OIDC endpoint resolution priority:
     *    1. `issuers`                                         -> one slot per entry,
     *                                                            each discovered when needed
     *    2. Explicit token_endpoint + end_session_endpoint    -> one slot, used directly
     *    3. issuer                                            -> one slot, discovered at startup
     *    4. None                                              -> error, BFF unusable
     */
    priv->cur = &priv->idps[0];

    json_t *jn_issuers               = gobj_read_json_attr(gobj, "issuers");
    const char *token_endpoint       = gobj_read_str_attr(gobj, "token_endpoint");
    const char *end_session_endpoint = gobj_read_str_attr(gobj, "end_session_endpoint");
    const char *issuer               = gobj_read_str_attr(gobj, "issuer");

    if(json_array_size(jn_issuers) > 0) {
        if(!empty_string(token_endpoint) || !empty_string(end_session_endpoint)) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset",   "%s", MSGSET_PARAMETER,
                "msg",      "%s", "👤BFF no IdP configured: set 'issuers' or "
                                  "'token_endpoint'+'end_session_endpoint', not both",
                NULL
            );
        } else {
            if(!empty_string(issuer)) {
                gobj_log_warning(gobj, 0,
                    "function", "%s", __FUNCTION__,
                    "msgset",   "%s", MSGSET_PARAMETER,
                    "msg",      "%s", "👤BFF 'issuer' ignored: 'issuers' is set",
                    "issuer",   "%s", issuer,
                    NULL
                );
            }
            size_t idx;
            json_t *jn_issuer;
            json_array_foreach(jn_issuers, idx, jn_issuer) {
                const char *iss = json_string_value(jn_issuer);
                if(empty_string(iss) || !strstr(iss, "://") ||
                        strlen(iss) >= sizeof(priv->idps[0].issuer)) {
                    gobj_log_error(gobj, 0,
                        "function", "%s", __FUNCTION__,
                        "msgset",   "%s", MSGSET_PARAMETER,
                        "msg",      "%s", "👤BFF an entry of 'issuers' is not an issuer URL, ignored",
                        "index",    "%d", (int)idx,
                        NULL
                    );
                    continue;
                }
                if(find_idp_by_issuer(gobj, iss) >= 0) {
                    gobj_log_error(gobj, 0,
                        "function", "%s", __FUNCTION__,
                        "msgset",   "%s", MSGSET_PARAMETER,
                        "msg",      "%s", "👤BFF an issuer is twice in 'issuers', ignored",
                        "issuer",   "%s", iss,
                        NULL
                    );
                    continue;
                }
                if(priv->n_idps >= BFF_IDPS_MAX) {
                    gobj_log_error(gobj, 0,
                        "function", "%s", __FUNCTION__,
                        "msgset",   "%s", MSGSET_PARAMETER,
                        "msg",      "%s", "👤BFF too many 'issuers', the rest ignored",
                        "max",      "%d", BFF_IDPS_MAX,
                        "issuer",   "%s", iss,
                        NULL
                    );
                    break;
                }
                IDP_SLOT *slot = &priv->idps[priv->n_idps];
                slot->idx = priv->n_idps;
                priv->n_idps++;
                snprintf(slot->issuer, sizeof(slot->issuer), "%s", iss);
                slot->discovery_done = FALSE;
                create_idp_outbound(gobj, slot, slot->issuer);
            }
        }
    } else if(!empty_string(token_endpoint) && !empty_string(end_session_endpoint)) {
        IDP_SLOT *slot = &priv->idps[0];
        priv->n_idps = 1;
        snprintf(slot->token_url, sizeof(slot->token_url), "%s",
            token_endpoint);
        snprintf(slot->end_session_url, sizeof(slot->end_session_url), "%s",
            end_session_endpoint);
        slot->discovery_done = TRUE;
        create_idp_outbound(gobj, slot, token_endpoint);
    } else if(!empty_string(issuer)) {
        IDP_SLOT *slot = &priv->idps[0];
        priv->n_idps = 1;
        snprintf(slot->issuer, sizeof(slot->issuer), "%s", issuer);
        slot->discovery_done = FALSE;
        create_idp_outbound(gobj, slot, issuer);
    } else {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_PARAMETER,
            "msg",      "%s", "👤BFF no IdP configured: set 'issuer' or 'token_endpoint'+'end_session_endpoint'",
            NULL
        );
    }

    priv->gobj_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    priv->gobj_logout_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    dl_flush(&priv->dl_pending, free_pending);
    priv->q_answers = 0;

    login_failures_holders--;
    if(login_failures_holders == 0) {
        JSON_DECREF(login_failures)
    }
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
/***************************************************************************
 *  Launch the one-shot OIDC discovery task.
 *
 *  Called from mt_start and, when that first attempt failed, again from
 *  process_next as soon as a browser request needs the endpoints.
 *
 *  Retrying ON DEMAND rather than from a background timer is deliberate:
 *  a timer re-issuing the same query is the polling pattern the framework
 *  discards, and there is nothing to poll for — the endpoints are only
 *  needed when somebody logs in.  The cost of the first failure is one
 *  502 auth_service_unavailable for each request queued behind it (see
 *  ac_end_task); the next request resolves it.
 *
 *  Returns TRUE if a task was started (or one was already in flight).
 ***************************************************************************/
/***************************************************************************
 *  Arm the connect-gap watchdog for the task just started.
 *
 *  Only while the outbound is DISCONNECTED: once connected, C_TASK's
 *  exec_timeout owns the round-trip, and ac_on_open disarms this one.
 *  See ac_timeout for why the gap exists at all.
 ***************************************************************************/
PRIVATE void arm_connect_watchdog(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->connect_timed_out = FALSE;    /* a new task: nothing fired for it yet */
    priv->connect_was_connected = FALSE;
    priv->connect_tcp_state = NULL;

    if(!priv->cur->gobj_idprovider) {
        return;
    }
    if(gobj_read_bool_attr(priv->cur->gobj_idprovider, "connected")) {
        return;
    }

    /*
     *  Somebody is waiting NOW — demand information the transport does
     *  not have. After an outage c_tcp's reconnect backoff has grown to
     *  its cap (30 s), so without this nudge the first login after the
     *  IdP comes back waits out that backoff and the watchdog below
     *  gives up first. EV_CONNECT in ST_DISCONNECTED is c_tcp's own
     *  on-demand reconnection entry point.
     */
    hgobj tcp = gobj_bottom_gobj(priv->cur->gobj_idprovider);
    if(tcp && gobj_current_state(tcp) == ST_DISCONNECTED) {
        gobj_send_event(tcp, EV_CONNECT, 0, gobj);
    }

    /*
     *  A login another IdP can take waits less: the SPA gives up after 15 s
     */
    json_int_t connect_timeout_ms =
        gobj_read_integer_attr(gobj, "idp_connect_timeout_ms");
    json_int_t failover_ms =
        gobj_read_integer_attr(gobj, "idp_failover_connect_ms");
    if(priv->can_fail_over && failover_ms > 0) {
        connect_timeout_ms = failover_ms;
    }
    if(connect_timeout_ms <= 0) {
        return;     /* explicitly disabled */
    }

    set_timeout(priv->gobj_timer, connect_timeout_ms);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL start_oidc_discovery(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->cur->discovery_done) {
        return FALSE;
    }
    if(priv->gobj_discovery_task) {
        return TRUE;        /* already in flight */
    }
    if(empty_string(priv->cur->issuer) || !priv->cur->gobj_idprovider) {
        return FALSE;
    }

    {
        json_int_t idp_timeout_ms = gobj_read_integer_attr(gobj, "idp_timeout_ms");
        if(idp_timeout_ms <= 0) {
            idp_timeout_ms = 30000;
        }

        /*
         *  What waits for a discovery another IdP can take (a login, or
         *  the start with `issuers`) waits less for its ANSWER too, as a
         *  login does: an IdP that connects and stays silent. Up to 7.31.29
         *  it waited idp_timeout_ms.
         */
        PENDING_AUTH *head = dl_first(&priv->dl_pending);
        json_t *head_request = head? head->jn_request : NULL;
        if(priv->can_fail_over &&
                (!head_request || login_has_idp_up_to_go(gobj, head_request, priv->cur->idx))) {
            json_int_t answer_ms = gobj_read_integer_attr(gobj, "idp_failover_response_ms");
            if(answer_ms > 0 && answer_ms < idp_timeout_ms) {
                idp_timeout_ms = answer_ms;
                priv->answer_can_fail_over = TRUE;
            }
        }

        json_t *kw_task = json_pack(
            "{s:o, s:o, s:o, s:["
                "{s:s, s:s, s:I}"
            "]}",
            "gobj_jobs",    json_integer((json_int_t)(uintptr_t)gobj),
            "gobj_results", json_integer((json_int_t)(uintptr_t)priv->cur->gobj_idprovider),
            "output_data",  json_object(),
            "jobs",
                "exec_action",  "discover_oidc",
                "exec_result",  "save_oidc_discovery",
                "exec_timeout", idp_timeout_ms
        );

        priv->gobj_discovery_task = gobj_create(
            priv->cur->name, C_TASK, kw_task, gobj);
        gobj_subscribe_event(priv->gobj_discovery_task, EV_END_TASK, NULL, gobj);
        gobj_set_volatil(priv->gobj_discovery_task, TRUE);

        gobj_start(priv->gobj_discovery_task);
        if(!gobj_is_running(priv->cur->gobj_idprovider)) {
            gobj_start(priv->cur->gobj_idprovider);
        }

        /*
         *  Watchdog over the CONNECT gap only; see ac_timeout.
         */
        arm_connect_watchdog(gobj);

        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj,
                "👤BFF OIDC discovery started: issuer=%s",
                priv->cur->issuer);
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The limits of the browser side, given to the HTTP server below: see
 *  "What a browser can make the BFF hold". The tree of a channel is made
 *  by the configuration of the yuno, so the server exists at the start,
 *  not at the creation; it takes them for its next connection.
 ***************************************************************************/
PRIVATE void set_browser_limits(hgobj gobj)
{
    hgobj browser = gobj_bottom_gobj(gobj);
    if(!browser || gobj_gclass_name(browser) != C_PROT_HTTP_SR) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "👤BFF with no C_PROT_HTTP_SR below it: the limits of the browser side are not set",
            "bottom",       "%s", browser? gobj_short_name(browser) : "",
            NULL
        );
        return;
    }

    json_int_t max_body_size = gobj_read_integer_attr(gobj, "browser_max_body_size");
    if(max_body_size <= 0) {
        max_body_size = DEFAULT_BROWSER_MAX_BODY_SIZE;
    }
    json_int_t timeout_request = gobj_read_integer_attr(gobj, "browser_timeout_request");
    if(timeout_request <= 0) {
        timeout_request = DEFAULT_BROWSER_TIMEOUT_REQUEST;
    }
    json_int_t timeout_inactivity = gobj_read_integer_attr(gobj, "browser_timeout_inactivity");
    if(timeout_inactivity <= 0) {
        timeout_inactivity = DEFAULT_BROWSER_TIMEOUT_INACTIVITY;
    }

    gobj_write_integer_attr(browser, "max_body_size", max_body_size);
    gobj_write_integer_attr(browser, "timeout_request", timeout_request);
    gobj_write_integer_attr(browser, "timeout_inactivity", timeout_inactivity);
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->gobj_timer);

    set_browser_limits(gobj);

    /*
     *  If `issuer` was configured (and the operator did not override the
     *  endpoints explicitly), fetch /.well-known/openid-configuration
     *  before serving any browser request.  Browser requests that arrive
     *  before discovery completes queue in dl_pending; process_next gates
     *  on priv->cur->discovery_done so they're held until the endpoints are
     *  cached.
     *
     *  A failure here is NOT terminal: see start_oidc_discovery.
     *
     *  With `issuers`, only the first is discovered now: the others are
     *  the first time a request needs them. What waits for it is most
     *  likely a login, and another IdP can take one: it waits
     *  idp_failover_connect_ms (up to 7.31.29 idp_connect_timeout_ms, and
     *  so did every login that came in the meantime).
     */
    priv->cur = &priv->idps[0];
    priv->can_fail_over = (priv->n_idps > 1)? TRUE : FALSE;
    start_oidc_discovery(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->gobj_timer);
    if(gobj_is_running(priv->gobj_timer)) {
        gobj_stop(priv->gobj_timer);
    }
    clear_logout_timeout(gobj);

    /*
     *  A stopped task is not destroyed by anyone else: the owner does it
     */
    if(priv->gobj_discovery_task) {
        if(gobj_is_running(priv->gobj_discovery_task)) {
            gobj_stop(priv->gobj_discovery_task);
        }
        gobj_destroy(priv->gobj_discovery_task);
        priv->gobj_discovery_task = NULL;
    }

    if(priv->gobj_task) {
        if(gobj_is_running(priv->gobj_task)) {
            gobj_stop(priv->gobj_task);
        }
        gobj_destroy(priv->gobj_task);
        priv->gobj_task = NULL;
    }
    priv->processing = FALSE;

    for(int i = 0; i < priv->n_idps; i++) {
        hgobj idprovider = priv->idps[i].gobj_idprovider;
        if(idprovider && gobj_is_running(idprovider)) {
            gobj_stop(idprovider);
        }
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stats
 *
 *  Statistics live as plain uint64_t fields in PRIVATE_DATA so the hot
 *  path stays a single ++ instruction (no JSON cost per increment).
 *  This is the override hook called by gobj_stats() — it builds the
 *  stats dict on demand from priv fields and honours the standard
 *  "__reset__" stat name to zero the resettable counters (mirroring
 *  what the default stats_parser.c does for SDF_RSTATS attributes).
 *
 *  `stats` semantics, matching stats_parser.c:
 *    - NULL or ""        → return all stats
 *    - "__reset__"       → reset resettable counters then return all
 *    - "<name|prefix>"   → stats_match() two-stage case-insensitive
 *                          filter: full name OR underscore-prefix of
 *                          the stat's own name appears in <stats>.
 ***************************************************************************/
PRIVATE json_t *mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(stats && strcmp(stats, "__reset__") == 0) {
        /*
         *  Reset resettable counters.  q_count is a live gauge mirroring
         *  the current ring depth, not a counter — leave it alone.
         *  q_max_seen restarts from the current depth so the new
         *  high-water mark is anchored to "now".
         */
        priv->st_requests_total = 0;
        priv->st_q_max_seen     = (uint64_t)dl_size(&priv->dl_pending);
        priv->st_q_full_drops       = 0;
        priv->st_idp_calls           = 0;
        priv->st_idp_ok              = 0;
        priv->st_idp_errors          = 0;
        priv->st_bff_errors         = 0;
        priv->st_responses_dropped  = 0;
        priv->st_idp_timeouts        = 0;
        priv->st_idp_failovers       = 0;
        priv->st_logins_braked       = 0;
        stats = "";  /* fall through and return the (now zeroed) snapshot */
    }

    /*
     *  Build a flat dict of every counter.  Filter by name/prefix if
     *  the caller provided one (same convention as stats_parser.c).
     */
    json_t *jn_data = json_object();

#define STAT_INT(name_, value_) do { \
    if(stats_match(stats, name_)) { \
        json_object_set_new(jn_data, name_, json_integer((json_int_t)(value_))); \
    } \
} while(0)

    STAT_INT("requests_total",      priv->st_requests_total);
    STAT_INT("q_count",             dl_size(&priv->dl_pending));  /* live gauge */
    STAT_INT("q_max_seen",          priv->st_q_max_seen);
    STAT_INT("q_full_drops",        priv->st_q_full_drops);
    STAT_INT("idp_calls",            priv->st_idp_calls);
    STAT_INT("idp_ok",               priv->st_idp_ok);
    STAT_INT("idp_errors",           priv->st_idp_errors);
    STAT_INT("bff_errors",          priv->st_bff_errors);
    STAT_INT("responses_dropped",   priv->st_responses_dropped);
    STAT_INT("idp_timeouts",         priv->st_idp_timeouts);
    STAT_INT("idp_failovers",        priv->st_idp_failovers);
    STAT_INT("logins_braked",        priv->st_logins_braked);

#undef STAT_INT

    KW_DECREF(kw)
    return build_stats_response(
        gobj,
        0,          /* result */
        0,          /* jn_comment */
        0,          /* jn_schema */
        jn_data     /* jn_data, owned */
    );
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *  cmd help
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  cmd view-status — snapshot of this C_AUTH_BFF instance.
 *
 *  Returned data shape:
 *  {
 *      "name":            "bff-3",
 *      "full_name":       "...",
 *      "processing":      true,
 *      "has_active_http": true,
 *      "active_http":     "C_PROT_HTTP_CL^bff-3",
 *      "q_count":         2,
 *      "q_max":           16,
 *      "queue": [
 *          {"action": "login"},
 *          {"action": "callback"}
 *      ]
 *  }
 *
 *  C_AUTH_BFF_YUNO's view-bff-status command aggregates this across
 *  every per-channel instance via gobj_command(child, "view-status", ...).
 ***************************************************************************/
PRIVATE json_t *cmd_view_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_queue = json_array();
    PENDING_AUTH *pa;
    DL_FOREACH(&priv->dl_pending, pa) {
        json_t *jn_entry = json_pack("{s:s}",
            "action",       pa->answer? "answer" : action_name(pa->action)
        );
        json_array_append_new(jn_queue, jn_entry);
    }

    json_t *jn_idps = json_array();
    for(int i = 0; i < priv->n_idps; i++) {
        IDP_SLOT *slot = &priv->idps[i];
        json_array_append_new(jn_idps, json_pack("{s:s, s:s, s:s, s:s, s:b, s:b, s:b, s:s, s:I}",
            "name",                 slot->name,
            "issuer",               slot->issuer,
            "token_endpoint",       slot->token_url,
            "end_session_endpoint", slot->end_session_url,
            "discovery_done",       slot->discovery_done? 1:0,
            "connected",            gobj_read_bool_attr(slot->gobj_idprovider, "connected")? 1:0,
            "down",                 slot->down? 1:0,
            "down_cause",           slot->down? slot->down_cause : "",
            "down_since",           (json_int_t)(slot->down? slot->down_since : 0)
        ));
    }

    json_t *jn_data = json_pack("{s:s, s:s, s:b, s:b, s:s, s:I, s:i, s:o, s:b, s:s, s:s, s:s, s:o}",
        "name",                 gobj_name(gobj),
        "full_name",            gobj_short_name(gobj),
        "processing",           priv->processing ? 1 : 0,
        "has_active_http",      priv->cur->gobj_idprovider ? 1 : 0,
        "active_http",          priv->cur->gobj_idprovider ? gobj_short_name(priv->cur->gobj_idprovider) : "",
        "q_count",              (json_int_t)dl_size(&priv->dl_pending),
        "q_max",                priv->queue_size_max,
        "queue",                jn_queue,
        "discovery_done",       priv->cur->discovery_done ? 1 : 0,
        "issuer",               priv->cur->issuer,
        "token_endpoint",       priv->cur->token_url,
        "end_session_endpoint", priv->cur->end_session_url,
        "idps",                 jn_idps
    );

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_data,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Filter predicate matching stats_parser.c::_build_stats().
 *
 *  Two-stage match, mirroring the default parser so an mt_stats override
 *  behaves identically from the caller's point of view:
 *
 *    1. Exact/substring — the stat's full `name` appears inside `stats`.
 *    2. Prefix fallback — extract `name`'s own prefix up to the first '_'
 *       and look for that inside `stats`.  This is what lets a caller
 *       pass "idp_" (or "idp") and receive every `idp_*` counter.
 *
 *  Both lookups are case-insensitive so ad-hoc filters ("IDP", "bff")
 *  work the same as the canonical lowercase names.
 ***************************************************************************/
PRIVATE BOOL stats_match(const char *stats, const char *name)
{
    if(empty_string(stats)) {
        return TRUE;
    }
    if(strcasestr(stats, name) != NULL) {
        return TRUE;
    }
    const char *p = strchr(name, '_');
    if(p) {
        char prefix[32];
        size_t ln = (size_t)(p - name);
        if(ln >= sizeof(prefix)) {
            ln = sizeof(prefix) - 1;
        }
        memcpy(prefix, name, ln);
        prefix[ln] = '\0';
        if(strcasestr(stats, prefix) != NULL) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *              Helper: HTTP status text
 ***************************************************************************/
PRIVATE const char *status_str(int code)
{
    switch(code) {
        case 200: return "200 OK";
        case 204: return "204 No Content";
        case 400: return "400 Bad Request";
        case 401: return "401 Unauthorized";
        case 403: return "403 Forbidden";
        case 404: return "404 Not Found";
        case 405: return "405 Method Not Allowed";
        case 429: return "429 Too Many Requests";
        case 500: return "500 Internal Server Error";
        case 502: return "502 Bad Gateway";
        case 503: return "503 Service Unavailable";
        case 504: return "504 Gateway Timeout";
        default:
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "👤BFF HTTP status without its text, answered as 500",
                "status",       "%d", code,
                NULL
            );
            return "500 Internal Server Error";
    }
}

/***************************************************************************
 *  Build Set-Cookie header string for one token.
 *  `max_age`: its Max-Age in seconds (0 deletes the cookie), or
 *  BFF_SESSION_COOKIE for none: a cookie of the browser session.
 *  Returns a heap-allocated string (caller must GBMEM_FREE it), or NULL
 *  when the value does not fit: a truncated cookie is a corrupted token
 *  that fails signature checks with no evidence — refuse to emit it.
 ***************************************************************************/
PRIVATE char *make_set_cookie(hgobj gobj, const char *name, const char *value,
    int max_age, const char *domain)
{
    char buf[BFF_SET_COOKIE_MAX];
    char max_age_attr[32] = "";
    BOOL with_domain = !empty_string(domain);
    if(max_age != BFF_SESSION_COOKIE) {
        snprintf(max_age_attr, sizeof(max_age_attr), " Max-Age=%d;", max_age);
    }
    int n = snprintf(buf, sizeof(buf),
        "Set-Cookie: %s=%s;%s Path=/; HttpOnly; Secure; SameSite=Strict%s%s\r\n",
        name, value, max_age_attr,
        with_domain? "; Domain=" : "",
        with_domain? domain : ""
    );
    if(n < 0 || n >= (int)sizeof(buf)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Set-Cookie truncated, dropping cookie",
            "cookie",       "%s", name,
            "value_len",    "%d", (int)strlen(value),
            "domain_len",   "%d", (int)strlen(domain? domain : ""),
            NULL
        );
        return NULL;
    }
    return gbmem_strdup(buf);
}

/***************************************************************************
 *  Build a "clear cookie" Set-Cookie header (Max-Age=0).
 ***************************************************************************/
PRIVATE char *make_clear_cookie(hgobj gobj, const char *name, const char *domain)
{
    return make_set_cookie(gobj, name, "", 0, domain);
}

/***************************************************************************
 *  Is `name` (`len` bytes, not NUL-terminated) a host name the BFF may
 *  write into a Domain attribute: 1 to BFF_HOST_NAME_MAX bytes of letters,
 *  digits, '.' and '-'. A Host is a peer's bytes: a ';' in it would add an
 *  attribute of its own to the Set-Cookie.
 ***************************************************************************/
PRIVATE BOOL is_dns_host_name(const char *name, size_t len)
{
    if(!name || len == 0 || len > BFF_HOST_NAME_MAX) {
        return FALSE;
    }
    for(size_t i = 0; i < len; i++) {
        char c = name[i];
        if(!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '.' || c == '-')) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The Set-Cookie lines that expire the OTHER variants of the cookie
 *  `name`, which the BFF is writing with the Domain `cookie_domain` (""
 *  none: a host-only cookie).
 *
 *  To a browser a host-only cookie and one with Domain=<host> or
 *  Domain=<parent> are different cookies of one name, and it sends them
 *  all, the OLDER first -- the one find_cookie() takes. So a change of
 *  `cookie_domain` left the old cookie in every browser that had it, and
 *  the BFF read it: on 2026-11-20 a BFF whose cookie_domain had gone from
 *  its host to "" took a refresh_token of a session ended weeks before,
 *  and every session "expired" at its first refresh (invalid_grant
 *  "Session not active"). So every cookie the BFF writes is written in
 *  ONE variant, and the others it can name are expired: the host-only
 *  one, and Domain=<the host name of the request>. A Domain of a parent
 *  other than the one configured cannot be named, and is not.
 *
 *  The lines go BEFORE the cookie written: a browser that took two
 *  variants for one cookie deletes it, then writes it again.
 *  `request_host` / `host_name_len` as in effective_cookie_domain().
 *  Returns a gbmem string the caller frees ("" when there is none).
 ***************************************************************************/
PRIVATE char *make_clear_other_variants(
    hgobj gobj,
    const char *name,
    const char *cookie_domain,
    const char *request_host,
    size_t host_name_len)
{
    char *host_only = NULL;
    char *host_domain = NULL;

    if(!empty_string(cookie_domain)) {
        host_only = make_clear_cookie(gobj, name, "");
    }
    if(is_dns_host_name(request_host, host_name_len)) {
        char host[BFF_HOST_NAME_MAX + 1];
        memcpy(host, request_host, host_name_len);
        host[host_name_len] = '\0';
        if(strcasecmp(host, cookie_domain? cookie_domain : "") != 0) {
            host_domain = make_clear_cookie(gobj, name, host);
        }
    }

    size_t len = (host_only? strlen(host_only) : 0) +
        (host_domain? strlen(host_domain) : 0) + 1;
    char *lines = gbmem_malloc(len);
    snprintf(lines, len, "%s%s",
        host_only? host_only : "",
        host_domain? host_domain : ""
    );
    GBMEM_FREE(host_only)
    GBMEM_FREE(host_domain)
    return lines;
}

/***************************************************************************
 *  The value of a named cookie in a Cookie: header string: a pointer to
 *  its first byte and its length in `value_len`, or NULL when the header
 *  has no such cookie.
 ***************************************************************************/
PRIVATE const char *find_cookie(const char *cookie_header, const char *name,
    size_t *value_len)
{
    if(empty_string(cookie_header) || empty_string(name)) {
        return NULL;
    }
    size_t name_len = strlen(name);
    const char *p = cookie_header;

    while(p && *p) {
        /* skip leading whitespace */
        while(*p == ' ') {
            p++;
        }

        if(strncmp(p, name, name_len) == 0 && p[name_len] == '=') {
            const char *val_start = p + name_len + 1;
            const char *val_end   = strchr(val_start, ';');
            *value_len = val_end ? (size_t)(val_end - val_start) : strlen(val_start);
            return val_start;
        }
        p = strchr(p, ';');
        if(p) {
            p++;
        }
    }
    return NULL;
}

/***************************************************************************
 *  A token cookie of a request (access_token or refresh_token), by the
 *  rule of the cookies the BFF writes: its name and value take at most
 *  BFF_COOKIE_MAX bytes (see send_token_to_browser). TOKEN_COOKIE_FOUND:
 *  its value is in `out` (BFF_TOKEN_MAX bytes); TOKEN_COOKIE_ABSENT: no
 *  such cookie, or empty; TOKEN_COOKIE_TOO_LARGE: longer than any the BFF
 *  writes (not one of its cookies), its length in `value_len`.
 ***************************************************************************/
typedef enum {
    TOKEN_COOKIE_FOUND,
    TOKEN_COOKIE_ABSENT,
    TOKEN_COOKIE_TOO_LARGE
} token_cookie_t;

PRIVATE token_cookie_t read_token_cookie(const char *cookie_header, const char *name,
    char *out, size_t *value_len)
{
    *value_len = 0;
    const char *value = find_cookie(cookie_header, name, value_len);
    if(!value || *value_len == 0) {
        return TOKEN_COOKIE_ABSENT;
    }
    if(*value_len > BFF_COOKIE_MAX - strlen(name)) {
        return TOKEN_COOKIE_TOO_LARGE;
    }
    memcpy(out, value, *value_len);
    out[*value_len] = '\0';
    return TOKEN_COOKIE_FOUND;
}

/***************************************************************************
 *  The error of a token cookie longer than any the BFF writes: 400
 *  token_too_large, the same for every endpoint that reads one.
 ***************************************************************************/
PRIVATE void answer_token_cookie_too_large(hgobj gobj, hgobj browser,
    const char *name, size_t value_len, const char *cors_hdrs)
{
    char error_msg[160];
    snprintf(error_msg, sizeof(error_msg),
        "%s cookie of %zu bytes: the BFF writes none longer than %zu "
        "(a cookie name and value take at most %d bytes)",
        name, value_len, (size_t)(BFF_COOKIE_MAX - strlen(name)), BFF_COOKIE_MAX);
    send_error_response(gobj, browser, 400, status_str(400),
        "token_too_large", error_msg, cors_hdrs);
}

/***************************************************************************
 *  The first byte of `value` that a cookie value cannot carry: outside
 *  cookie-octet (RFC 6265 §4.1.1: no control byte, space, DQUOTE, comma,
 *  semicolon, backslash, nor any byte over 0x7E), or -1 when there is
 *  none. A token goes into a Set-Cookie: a ";" would add an attribute of
 *  the IdP's choosing, a CR LF a header.
 ***************************************************************************/
PRIVATE int first_non_cookie_octet(const char *value)
{
    for(int i = 0; value[i]; i++) {
        unsigned char c = (unsigned char)value[i];
        if(c < 0x21 || c > 0x7E || c == '"' || c == ',' || c == ';' || c == '\\') {
            return i;
        }
    }
    return -1;
}

/***************************************************************************
 *  Read `n` digits at *p into *v, moving *p past them
 ***************************************************************************/
PRIVATE BOOL take_digits(const char **p, int n, int *v)
{
    int value = 0;
    for(int i = 0; i < n; i++) {
        char c = (*p)[i];
        if(c < '0' || c > '9') {
            return FALSE;
        }
        value = value*10 + (c - '0');
    }
    *p += n;
    *v = value;
    return TRUE;
}

/***************************************************************************
 *  Read the literal `text` at *p, moving *p past it
 ***************************************************************************/
PRIVATE BOOL take_text(const char **p, const char *text)
{
    size_t len = strlen(text);
    if(strncmp(*p, text, len) != 0) {
        return FALSE;
    }
    *p += len;
    return TRUE;
}

/***************************************************************************
 *  Read one of `count` names at *p (case-sensitive, as RFC 9110 writes
 *  them), moving *p past it: its index in *idx
 ***************************************************************************/
PRIVATE BOOL take_name(const char **p, const char *const *names, int count, int *idx)
{
    for(int i = 0; i < count; i++) {
        if(take_text(p, names[i])) {
            *idx = i;
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  "HH:MM:SS", 00:00:00 to 23:59:60 (a leap second)
 ***************************************************************************/
PRIVATE BOOL take_time_of_day(const char **p, int *hour, int *min, int *sec)
{
    return take_digits(p, 2, hour) && take_text(p, ":") &&
        take_digits(p, 2, min) && take_text(p, ":") &&
        take_digits(p, 2, sec) &&
        *hour <= 23 && *min <= 59 && *sec <= 60;
}

/***************************************************************************
 *  The days from 1970-01-01 to a date of the proleptic Gregorian calendar
 *  (month 1 to 12): no time zone, no libc
 ***************************************************************************/
PRIVATE long days_from_civil(int year, int month, int day)
{
    long y = month <= 2? year - 1 : year;
    long era = (y >= 0? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (month > 2? month - 3 : month + 9) + 2) / 5 + day - 1;
    long doe = yoe * 365 + yoe/4 - yoe/100 + doy;
    return era * 146097 + doe - 719468;
}

/***************************************************************************
 *  A date of the proleptic Gregorian calendar (month 1 to 12) in seconds
 *  from 1970-01-01, to compare two of them
 ***************************************************************************/
PRIVATE long long seconds_from_civil(int year, int month, int day, int hour, int min, int sec)
{
    return (long long)days_from_civil(year, month, day)*86400 + hour*3600 + min*60 + sec;
}

/***************************************************************************
 *  The year of an RFC 850 date, which writes two digits of it (RFC 9110
 *  §5.6.7: a timestamp that appears to be more than 50 years in the future
 *  is the most recent year in the past with those digits): the latest year
 *  with those digits that is not more than 50 years ahead of now, in the
 *  next century when it fits, so in 2060 "05" is 2105 and "15" is 2015.
 ***************************************************************************/
PRIVATE int rfc850_year(int yy, int month, int day, int hour, int min, int sec)
{
    struct tm now;
    time_t t = time(NULL);
    gmtime_r(&t, &now);
    int this_year = now.tm_year + 1900;
    long long latest = seconds_from_civil(this_year + 50, now.tm_mon + 1, now.tm_mday,
        now.tm_hour, now.tm_min, now.tm_sec);

    int year = this_year - this_year % 100 + 100 + yy;
    while(seconds_from_civil(year, month, day, hour, min, sec) > latest) {
        year -= 100;
    }
    return year;
}

/***************************************************************************
 *  A Retry-After of the IdP that the BFF can pass on (RFC 9110 §10.2.3),
 *  written in `out`:
 *    - delay-seconds of 1 to BFF_RETRY_AFTER_DIGITS_MAX digits, as it is;
 *    - an HTTP-date in any of its three forms, IMF-fixdate
 *      "Sun, 06 Nov 1994 08:49:37 GMT", RFC 850
 *      "Sunday, 06-Nov-94 08:49:37 GMT" or asctime
 *      "Sun Nov  6 08:49:37 1994", that is a date (its day in its month,
 *      00:00:00 to 23:59:60, its day-name the one of that day), written as
 *      IMF-fixdate, the form a sender must write. The two-digit year of
 *      RFC 850 is read as rfc850_year() says.
 *  The blanks around the value (OWS) are not part of it. Anything else,
 *  a list of values ("120, 60") among them, is not passed on (FALSE), so
 *  a value of the IdP can never write more than this one header.
 ***************************************************************************/
PRIVATE BOOL read_retry_after(const char *value, char *out, size_t out_size)
{
    static const char *const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const days_long[] = {"Sunday", "Monday", "Tuesday", "Wednesday",
        "Thursday", "Friday", "Saturday"};
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

    while(*value == ' ' || *value == '\t') {
        value++;
    }
    size_t len = strlen(value);
    while(len > 0 && (value[len-1] == ' ' || value[len-1] == '\t')) {
        len--;
    }
    char text[64];
    if(len == 0 || len >= sizeof(text)) {
        return FALSE;
    }
    memcpy(text, value, len);
    text[len] = '\0';

    if(strspn(text, "0123456789") == len) {
        if(len > BFF_RETRY_AFTER_DIGITS_MAX) {
            return FALSE;
        }
        snprintf(out, out_size, "%s", text);
        return TRUE;
    }

    int wday = 0, day = 0, month = 0, year = 0, hour = 0, min = 0, sec = 0;
    BOOL read = FALSE;
    const char *imf = text;
    const char *rfc850 = text;
    const char *asctime_ = text;
    const char *p = text;
    if(take_name(&imf, days, 7, &wday) && take_text(&imf, ", ")) {
        /*  IMF-fixdate  */
        p = imf;
        read = take_digits(&p, 2, &day) && take_text(&p, " ") &&
            take_name(&p, months, 12, &month) && take_text(&p, " ") &&
            take_digits(&p, 4, &year) && take_text(&p, " ") &&
            take_time_of_day(&p, &hour, &min, &sec) && take_text(&p, " GMT");
    } else if(take_name(&rfc850, days_long, 7, &wday) && take_text(&rfc850, ", ")) {
        /*  RFC 850  */
        int yy = 0;
        p = rfc850;
        read = take_digits(&p, 2, &day) && take_text(&p, "-") &&
            take_name(&p, months, 12, &month) && take_text(&p, "-") &&
            take_digits(&p, 2, &yy) && take_text(&p, " ") &&
            take_time_of_day(&p, &hour, &min, &sec) && take_text(&p, " GMT");
        if(read) {
            year = rfc850_year(yy, month + 1, day, hour, min, sec);
        }
    } else if(take_name(&asctime_, days, 7, &wday) && take_text(&asctime_, " ")) {
        /*  asctime: the day is two digits, or a space and one  */
        p = asctime_;
        read = take_name(&p, months, 12, &month) && take_text(&p, " ");
        if(read && *p == ' ') {
            p++;
            read = take_digits(&p, 1, &day);
        } else if(read) {
            read = take_digits(&p, 2, &day);
        }
        read = read && take_text(&p, " ") &&
            take_time_of_day(&p, &hour, &min, &sec) && take_text(&p, " ") &&
            take_digits(&p, 4, &year);
    }
    if(!read || *p != '\0') {
        return FALSE;
    }

    static const int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    BOOL leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    int days_in_month = month_days[month] + (month == 1 && leap? 1 : 0);
    if(day < 1 || day > days_in_month) {
        return FALSE;
    }
    long days_since_epoch = days_from_civil(year, month + 1, day);
    int real_wday = (int)(((days_since_epoch % 7) + 11) % 7);   /* 1970-01-01 was a Thursday */
    if(real_wday != wday) {
        return FALSE;
    }
    snprintf(out, out_size, "%s, %02d %s %04d %02d:%02d:%02d GMT",
        days[wday], day, months[month], year, hour, min, sec);
    return TRUE;
}

/***************************************************************************
 *  A text of a peer said in a 403: itself, quoted, when it is visible
 *  ASCII and short (an Origin or a Host are), else its length
 ***************************************************************************/
PRIVATE void quote_peer_text(char *buf, size_t size, const char *text)
{
    size_t len = strlen(text);
    if(len == 0) {
        snprintf(buf, size, "none");
        return;
    }
    BOOL visible = len <= 128;
    for(size_t i = 0; visible && i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        if(c < 0x21 || c > 0x7E) {
            visible = FALSE;
        }
    }
    if(visible) {
        snprintf(buf, size, "'%s'", text);
    } else {
        snprintf(buf, size, "a text of %zu bytes", len);
    }
}

/***************************************************************************
 *  A request that reads or changes the session (/auth/login,
 *  /auth/callback, /auth/refresh, a /auth/logout with a cookie) is
 *  refused to any other origin than the SPA's. The cookies are
 *  SameSite=Strict, but that says same SITE, not same origin: a sibling
 *  subdomain sends them too, and a POST with no body (a refresh, a logout)
 *  needs no CORS preflight, so it reaches the BFF.
 *    - allowed_origin set: the Origin must be exactly it.
 *    - allowed_origin unset: the BFF serves its own origin only, and the
 *      Origin must be "https://" followed by the Host of the request (a
 *      proxy in front must pass the Host on, with its port), or "http://"
 *      followed by it on a connection that is not TLS. The scheme is tied
 *      to the connection only when that is TLS: behind a proxy that ends
 *      TLS the BFF sees http and the browser says https, which is the
 *      normal way to deploy it, so a plain connection tells nothing about
 *      the scheme of the browser. Only allowed_origin pins it there.
 *      A Host that is a list (two Host lines joined, RFC 9110 §7.2: a
 *      request with more than one is invalid) is no Host.
 *  A missing Origin, "null", or any other text is not (a browser sends
 *  Origin with every POST, same-origin included). On a refusal `why` says
 *  the Origin received and the one expected, for the 403 and its WARNING.
 ***************************************************************************/
PRIVATE BOOL request_origin_allowed(hgobj gobj, const char *endpoint,
    const char *origin, const char *host, char *why, size_t why_size)
{
    const char *allowed_origin = gobj_read_str_attr(gobj, "allowed_origin");
    hgobj browser = gobj_bottom_gobj(gobj);
    BOOL tls = gobj_has_bottom_attr(browser, "use_ssl") &&
        gobj_read_bool_attr(browser, "use_ssl");
    if(!origin) {
        origin = "";
    }
    if(!host) {
        host = "";
    }
    if(!empty_string(allowed_origin)) {
        if(strcmp(origin, allowed_origin) == 0) {
            return TRUE;
        }
    } else if(!empty_string(host) && !strpbrk(host, ", \t")) {
        const char *rest = NULL;
        if(strncmp(origin, "https://", 8) == 0) {
            rest = origin + 8;
        } else if(!tls && strncmp(origin, "http://", 7) == 0) {
            rest = origin + 7;
        }
        if(rest && strcasecmp(rest, host) == 0) {
            return TRUE;
        }
    }

    char quoted_origin[160];
    quote_peer_text(quoted_origin, sizeof(quoted_origin), origin);
    if(!empty_string(allowed_origin)) {
        snprintf(why, why_size,
            "Origin %s not allowed for %s: allowed_origin is '%s'",
            quoted_origin, endpoint, allowed_origin);
    } else {
        char quoted_host[160];
        quote_peer_text(quoted_host, sizeof(quoted_host), host);
        snprintf(why, why_size,
            "Origin %s not allowed for %s: allowed_origin is not set, so the "
            "Origin must be this BFF's own, %s and the Host (%s)",
            quoted_origin, endpoint, tls? "https://" : "http:// or https://", quoted_host);
    }
    return FALSE;
}

/***************************************************************************
 *  allowed_redirect_uri is a prefix, not a whole redirect_uri, when it
 *  ends with "/" right after a scheme and a host or after a path
 *  ("https://app.example.com/", "https://app.example.com/app/"): what
 *  follows cannot change the host then.
 ***************************************************************************/
PRIVATE BOOL redirect_uri_is_prefix(const char *allowed_ruri)
{
    size_t len = strlen(allowed_ruri);
    if(len == 0 || allowed_ruri[len-1] != '/') {
        return FALSE;
    }
    const char *authority = strstr(allowed_ruri, "://");
    if(!authority || authority == allowed_ruri) {
        return FALSE;
    }
    authority += 3;
    const char *path = strchr(authority, '/');
    return path && path > authority;
}

/***************************************************************************
 *  The value of a hex digit, -1 when it is not one
 ***************************************************************************/
PRIVATE int hex_digit(char c)
{
    if(c >= '0' && c <= '9') {
        return c - '0';
    }
    if(c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if(c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/***************************************************************************
 *  The %XX at `p` in a path under a prefix: well written, and of a visible
 *  ASCII byte that means nothing to a path. A server may decode the path
 *  before it reads it, so "." "/" "\" ";" "?" "#" stand for what they
 *  say, a "%" is a second pass of the same (%252e), and a byte out of
 *  visible ASCII is a control or an overlong UTF-8 of one of them (%c0%ae).
 ***************************************************************************/
PRIVATE BOOL path_escape_allowed(const char *p)
{
    int high = hex_digit(p[1]);
    int low = high >= 0? hex_digit(p[2]) : -1;
    if(high < 0 || low < 0) {
        return FALSE;
    }
    int byte = high*16 + low;
    return byte > 0x20 && byte < 0x7F && !strchr("./\\;?#%", byte);
}

/***************************************************************************
 *  The path `rest` (up to path_len) of a redirect_uri, under a prefix, stays
 *  in it: its escapes are allowed (path_escape_allowed()), and no segment
 *  is "." or "..", counting what a server reads of it: the text before a
 *  ";" (the path parameters of RFC 3986 §3.3, "..;/" is ".." in Tomcat). No
 *  segment is empty either, but the last ("/app/", "/app/x/"): under
 *  "https://app.example.com/" the path "//evil.com/" is a URL with no
 *  scheme to whoever repeats it in a relative Location.
 ***************************************************************************/
PRIVATE BOOL path_stays_in_prefix(const char *rest, size_t path_len)
{
    for(size_t i = 0; i < path_len; i++) {
        if(rest[i] == '%' && !path_escape_allowed(rest + i)) {
            return FALSE;
        }
    }
    const char *seg = rest;
    const char *end = rest + path_len;
    while(seg <= end) {
        size_t seg_len = 0;
        while(seg + seg_len < end && seg[seg_len] != '/') {
            seg_len++;
        }
        size_t name_len = 0;
        while(name_len < seg_len && seg[name_len] != ';') {
            name_len++;
        }
        if((name_len == 1 && seg[0] == '.') ||
                (name_len == 2 && seg[0] == '.' && seg[1] == '.') ||
                (name_len == 0 && seg < end)) {
            return FALSE;
        }
        seg += seg_len + 1;
    }
    return TRUE;
}

/***************************************************************************
 *  The redirect_uri of a /auth/callback that allowed_redirect_uri lets go
 *  to the IdP:
 *    - allowed_redirect_uri empty: any (not checked);
 *    - a prefix (redirect_uri_is_prefix()): a redirect_uri that starts with
 *      it and whose rest stays in it: visible ASCII only, no "\" (a
 *      browser reads it as "/"), no "#" (RFC 6749 §3.1.2: no fragment), and
 *      a path, up to its query, that stays in the prefix for any server
 *      that reads it (path_stays_in_prefix());
 *    - else: exactly it.
 *  So "https://app.example.com.evil.com/" and "https://app.example.com@evil/"
 *  never pass "https://app.example.com/", nor "https://app.example.com/app/../x",
 *  ".../app/..%2Fx" or ".../app/..;/x" pass "https://app.example.com/app/". A
 *  prefix match is a strict rule: what RFC 3986 lets through and some server
 *  normalizes out of the prefix is refused, though the IdP checks it again.
 ***************************************************************************/
PRIVATE BOOL redirect_uri_allowed(const char *allowed_ruri, const char *ruri)
{
    if(empty_string(allowed_ruri)) {
        return TRUE;
    }
    if(!redirect_uri_is_prefix(allowed_ruri)) {
        return strcmp(ruri, allowed_ruri) == 0;
    }
    size_t prefix_len = strlen(allowed_ruri);
    if(strncmp(ruri, allowed_ruri, prefix_len) != 0) {
        return FALSE;
    }
    const char *rest = ruri + prefix_len;
    for(const char *c = rest; *c; c++) {
        unsigned char b = (unsigned char)*c;
        if(b < 0x21 || b > 0x7E || b == '\\' || b == '#') {
            return FALSE;
        }
    }
    return path_stays_in_prefix(rest, strcspn(rest, "?"));
}

/***************************************************************************
 *  Return the effective cookie domain for the current request.
 *
 *  If `cookie_domain` is configured but the request's Host header hostname
 *  doesn't match it, the browser would reject the cookie ("invalid domain").
 *  This happens during local development when the BFF is configured with a
 *  production domain (e.g. "treedb.yunetas.com") but accessed via localhost.
 *
 *  In that case, return "" (empty) so make_set_cookie() omits the Domain
 *  attribute entirely, letting the cookie bind to the exact request host.
 *  A request with no Host says no host to match, so it gets no Domain
 *  either: Domain is written only when the Host is that domain or one of
 *  its subdomains. A Host whose name is longer than a host name
 *  (BFF_HOST_NAME_MAX) gets no Domain, with a WARNING.
 *
 *  `host_name_len` is the length of the name of the Host (without its
 *  port), the bytes of `request_host` before its ':'.
 ***************************************************************************/
PRIVATE const char *effective_cookie_domain(
    hgobj gobj,
    const char *cookie_domain,
    const char *request_host,
    size_t host_name_len)
{
    if(empty_string(cookie_domain)) {
        return "";  /* not configured — no Domain attribute */
    }
    if(empty_string(request_host)) {
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_PROTOCOL,
            "msg",              "%s", "request without Host, omitting Domain attribute",
            "cookie_domain",    "%s", cookie_domain,
            NULL
        );
        return "";
    }

    /*
     *  The hostname is the Host without its port ("localhost:5173" →
     *  "localhost"), compared in place. Accept exact match or subdomain
     *  match (host ends with "."+domain).
     */
    const char *hostname = request_host;
    size_t host_len = host_name_len;
    size_t domain_len = strlen(cookie_domain);

    if(host_len > BFF_HOST_NAME_MAX) {
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_PROTOCOL,
            "msg",              "%s", "request Host longer than a host name, "
                                      "omitting Domain attribute",
            "cookie_domain",    "%s", cookie_domain,
            "host_len",         "%d", (int)host_len,
            "host_name_max",    "%d", BFF_HOST_NAME_MAX,
            "request_host",     "%.64s", request_host,
            NULL
        );
        return "";
    }

    if(host_len == domain_len && strncmp(hostname, cookie_domain, domain_len) == 0) {
        return cookie_domain;  /* exact match */
    }
    if(host_len > domain_len + 1 &&
            hostname[host_len - domain_len - 1] == '.' &&
            strncmp(hostname + host_len - domain_len, cookie_domain, domain_len) == 0) {
        return cookie_domain;  /* subdomain match */
    }

    /* Mismatch — omit Domain so the cookie binds to the exact host */
    gobj_log_warning(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msg",              "%s", "cookie_domain does not match request Host, "
                                  "omitting Domain attribute",
        "cookie_domain",    "%s", cookie_domain,
        "request_host",     "%s", request_host,
        NULL
    );
    return "";
}

/***************************************************************************
 *  A text of a json of a peer (a body of the browser, an answer of the
 *  IdP): its value, "" when the key is absent or holds another type.
 *  kw_get_str() is for json of ours: on a value of another type it logs an
 *  ERROR with a stack, and those bytes are a peer's. The caller answers
 *  the "" as the text that is missing.
 ***************************************************************************/
PRIVATE const char *peer_json_str(json_t *jn, const char *key)
{
    const char *value = json_string_value(json_object_get(jn, key));
    return value? value : "";
}

/***************************************************************************
 *  The name of the type of a json, for a log.
 ***************************************************************************/
PRIVATE const char *json_kind_name(const json_t *jn)
{
    switch(json_typeof(jn)) {
        case JSON_OBJECT:   return "object";
        case JSON_ARRAY:    return "array";
        case JSON_STRING:   return "string";
        case JSON_INTEGER:  return "integer";
        case JSON_REAL:     return "real";
        case JSON_TRUE:     return "true";
        case JSON_FALSE:    return "false";
        case JSON_NULL:     return "null";
        default:            return "?";
    }
}

/***************************************************************************
 *  A token of a success of the IdP: its text, "" when the answer has none
 *  (absent or null), NULL when it has one of another type -- said with a
 *  WARNING, as data of a peer.
 ***************************************************************************/
PRIVATE const char *get_token_from_idp_answer(
    hgobj gobj,
    json_t *jn_body,
    const char *key,
    bff_action_t action)
{
    json_t *jn = json_object_get(jn_body, key);
    if(json_absent(jn)) {
        return "";
    }
    if(!json_is_string(jn)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF IdP answered a token that is not a string",
            "action",       "%s", action_name(action),
            "token",        "%s", key,
            "type",         "%s", json_kind_name(jn),
            NULL
        );
        return NULL;
    }
    return json_string_value(jn);
}

/***************************************************************************
 *  A lifetime in seconds of a success of the IdP ("expires_in",
 *  "refresh_expires_in"): a JSON integer, or the text of one ("300", as
 *  some IdPs send it), from 0 to INT_MAX (it becomes a Max-Age; 0 is a
 *  token with no expiry, see BFF_SESSION_COOKIE). Absent or null: the
 *  default. Anything else: the default, with a WARNING naming the value,
 *  as data of a peer.
 ***************************************************************************/
PRIVATE int get_seconds_from_idp_answer(
    hgobj gobj,
    json_t *jn_body,
    const char *key,
    int default_value,
    bff_action_t action)
{
    json_t *jn = json_object_get(jn_body, key);
    if(json_absent(jn)) {
        return default_value;
    }

    long long v = -1;
    if(json_is_integer(jn)) {
        v = (long long)json_integer_value(jn);
    } else if(json_is_string(jn)) {
        const char *text = json_string_value(jn);
        size_t len = strlen(text);
        BOOL digits = (len > 0 && len <= 10 && strspn(text, "0123456789") == len &&
            (text[0] != '0' || len == 1));
        if(digits) {
            v = strtoll(text, NULL, 10);
        }
    }
    if(v < 0 || v > INT_MAX) {
        char value_text[40] = "";
        if(json_is_string(jn)) {
            snprintf(value_text, sizeof(value_text), "%.32s", json_string_value(jn));
        } else {
            char *dump = json2uglystr(jn);
            snprintf(value_text, sizeof(value_text), "%.32s", dump? dump : "");
            GBMEM_FREE(dump)
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF IdP answered a lifetime that is not a number "
                                  "of seconds, its default is used",
            "action",       "%s", action_name(action),
            "key",          "%s", key,
            "type",         "%s", json_kind_name(jn),
            "value",        "%s", value_text,
            "default",      "%d", default_value,
            NULL
        );
        return default_value;
    }
    return (int)v;
}

/***************************************************************************
 *  Trace helpers
 ***************************************************************************/
PRIVATE const char *action_name(bff_action_t a)
{
    switch(a) {
        case BFF_CALLBACK: return "callback";
        case BFF_LOGIN:    return "login";
        case BFF_REFRESH:  return "refresh";
        case BFF_LOGOUT:   return "logout";
        default:           return "?";
    }
}

/*
 *  Return a deep copy of `jn` with sensitive string fields replaced
 *  by "<N chars>".  Used by TRACE_TRAFFIC so payloads can be inspected
 *  in production logs without leaking secrets.
 *  Caller owns the returned object.
 *
 *  Keys are matched case-insensitively against the object's real keys
 *  so HTTP headers (e.g. "Cookie" / "cookie" / "COOKIE") are redacted
 *  regardless of how the transport normalised them.
 */
PRIVATE json_t *redact_for_trace(json_t *jn)
{
    if(!jn) {
        return json_object();
    }
    json_t *out = json_deep_copy(jn);
    if(!json_is_object(out)) {
        return out;
    }
    static const char *secret_keys[] = {
        "password",
        "code",
        "code_verifier",
        "access_token",
        "refresh_token",
        "id_token",
        "client_secret",
        "cookie",       /* HTTP header may carry the same tokens */
        NULL
    };

    /*
     *  First pass: find every object key whose name matches one of
     *  secret_keys[] case-insensitively.  We snapshot the matched
     *  keys into a local buffer because json_object_set_new during
     *  json_object_foreach iteration is not safe.
     */
    char matched[16][64];
    int n_matched = 0;
    const char *key;
    json_t *value;
    json_object_foreach(out, key, value) {
        if(!json_is_string(value)) {
            continue;
        }
        for(int i = 0; secret_keys[i]; i++) {
            if(strcasecmp(key, secret_keys[i]) == 0) {
                if(n_matched < (int)(sizeof(matched)/sizeof(matched[0]))) {
                    snprintf(matched[n_matched], sizeof(matched[0]), "%s", key);
                    n_matched++;
                }
                break;
            }
        }
    }

    for(int i = 0; i < n_matched; i++) {
        json_t *v = json_object_get(out, matched[i]);
        if(!json_is_string(v)) {
            continue;
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "<%zu chars>",
            strlen(json_string_value(v)));
        json_object_set_new(out, matched[i], json_string(buf));
    }

    return out;
}

/***************************************************************************
 *  Send an HTTP JSON response to the browser client.
 *
 *  extra_headers: raw header lines ("Set-Cookie: …\r\nSet-Cookie: …\r\n")
 *                 or NULL.
 *
 *  Answers leave in the order of their requests (RFC 9112 §9.3.2: a
 *  client may pipeline them on one connection). An answer built while
 *  reading a request (ac_on_message) with an earlier one still
 *  unanswered (an IdP round-trip in flight, or queued) is queued behind
 *  it, and process_next() sends it in its turn.
 ***************************************************************************/
PRIVATE void send_json_response(hgobj gobj, hgobj browser, int status_code,
    const char *status_text, json_t *jn_body, const char *extra_headers)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw_resp = json_pack("{s:s, s:s, s:O}",
        "code",    status_text,
        "headers", extra_headers ? extra_headers : "",
        "body",    jn_body
    );
    if(priv->answer_in_turn) {
        queue_answer(gobj, browser, kw_resp);
        return;
    }
    gobj_send_event(browser, EV_SEND_MESSAGE, kw_resp, 0);
}

/***************************************************************************
 *  Send an HTTP error JSON response and log it on the server.
 *
 *  Browser contract (see c_auth_bff.h for the full code catalogue):
 *      { "success":    false,
 *        "error_code": "<stable_snake_case_code>",
 *        "error":      "<english developer fallback>" }
 *
 *  The GUI MUST use `error_code` as its i18n translation key.  `error`
 *  is only a fallback and is also mirrored into the server log line.
 *
 *  Log severity is determined by HTTP status class:
 *    - 4xx  →  gobj_log_warning "👤BFF request rejected"
 *              Expected business outcomes: wrong password, expired
 *              session, malformed request, bad endpoint.  NOT an error
 *              — the server is doing exactly what it should.
 *    - 5xx  →  gobj_log_error "👤BFF server error"
 *              Something is genuinely broken: upstream down, config
 *              wrong.  The operator should look.
 *  except for the 502 of send_idp_answer_refused(), a WARNING, and the
 *  503 server_busy (the pending queue full): the load of a peer, a
 *  WARNING "👤BFF request rejected" like a 4xx.
 ***************************************************************************/
PRIVATE void send_error_response(hgobj gobj, hgobj browser,
    int status_code, const char *status_text,
    const char *error_code, const char *error_msg,
    const char *extra_headers)
{
    answer_error_to_browser(gobj, browser, status_code, status_text,
        error_code, error_msg, extra_headers, FALSE);
}

/***************************************************************************
 *  A success of the IdP whose content is refused (a body that is not a
 *  JSON object, a token that is not a string, no access_token): 502 to
 *  the browser, logged as a WARNING
 *  "👤BFF IdP answer refused" -- bad data of a peer, not a fault of the
 *  BFF. The caller has already said what in the answer is wrong, or says
 *  it in `error_msg`.
 ***************************************************************************/
PRIVATE void send_idp_answer_refused(hgobj gobj, hgobj browser,
    const char *error_code, const char *error_msg,
    const char *extra_headers)
{
    answer_error_to_browser(gobj, browser, 502, status_str(502),
        error_code, error_msg, extra_headers, TRUE);
}

/***************************************************************************
 *  The error answer and its log; `idp_answer_refused`: the 5xx is caused
 *  by the content of an answer of the IdP, a WARNING.
 ***************************************************************************/
PRIVATE void answer_error_to_browser(hgobj gobj, hgobj browser,
    int status_code, const char *status_text,
    const char *error_code, const char *error_msg,
    const char *extra_headers,
    BOOL idp_answer_refused)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->st_bff_errors++;

    if(empty_string(error_code)) {
        /*
         *  Every error answered carries a code of the catalog (c_auth_bff.h):
         *  one without it is a broken caller, and answers internal_error
         */
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "👤BFF error response without error_code",
            "status",       "%d", status_code,
            "error",        "%s", error_msg ? error_msg : "",
            NULL
        );
        error_code = "internal_error";
    }

    /*
     *  Tag the log line with the connection origin (peername/sockname),
     *  so rejected requests can be traced back to who tried to enter.
     *  browser is the connection gobj; the attrs live on its bottom (c_tcp).
     */
    const char *peername = "";
    const char *sockname = "";
    if(gobj_has_bottom_attr(browser, "peername")) {
        peername = gobj_read_str_attr(browser, "peername");
    }
    if(gobj_has_bottom_attr(browser, "sockname")) {
        sockname = gobj_read_str_attr(browser, "sockname");
    }

    if(status_code >= 500 && idp_answer_refused) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF IdP answer refused",
            "status",       "%d", status_code,
            "status_text",  "%s", status_text ? status_text : "",
            "error_code",   "%s", error_code,
            "error",        "%s", error_msg ? error_msg : "",
            "peername",     "%s", peername ? peername : "",
            "sockname",     "%s", sockname ? sockname : "",
            NULL
        );
    } else if(status_code >= 500 && status_code != 503) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF server error",
            "status",       "%d", status_code,
            "status_text",  "%s", status_text ? status_text : "",
            "error_code",   "%s", error_code,
            "error",        "%s", error_msg ? error_msg : "",
            "peername",     "%s", peername ? peername : "",
            "sockname",     "%s", sockname ? sockname : "",
            NULL
        );
    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF request rejected",
            "status",       "%d", status_code,
            "status_text",  "%s", status_text ? status_text : "",
            "error_code",   "%s", error_code,
            "error",        "%s", error_msg ? error_msg : "",
            "peername",     "%s", peername ? peername : "",
            "sockname",     "%s", sockname ? sockname : "",
            NULL
        );
    }

    json_t *jn_body = json_pack("{s:b, s:s, s:s}",
        "success",    0,
        "error_code", error_code,
        "error",      error_msg ? error_msg : ""
    );
    send_json_response(gobj, browser, status_code, status_text, jn_body, extra_headers);
    JSON_DECREF(jn_body)
}

/***************************************************************************
 *  CORS response headers string (no CRLF terminator after last value —
 *  send_json_response wraps everything in Content-Type + Content-Length).
 ***************************************************************************/
PRIVATE void build_cors_headers(hgobj gobj, const char *origin,
    char *buf, size_t buf_size, BOOL preflight)
{
    const char *allowed_origin = gobj_read_str_attr(gobj, "allowed_origin");
    if(empty_string(allowed_origin)) {
        /*
         *  Never reflect an arbitrary Origin or fall back to "*".
         *  If allowed_origin is not configured, deny cross-origin access
         *  by omitting the CORS headers entirely.
         */
        buf[0] = '\0';
        return;
    }
    int n = snprintf(buf, buf_size,
        "Access-Control-Allow-Origin: %s\r\n"
        "Access-Control-Allow-Credentials: true\r\n"
        "Access-Control-Expose-Headers: Retry-After\r\n"
        "Vary: Origin\r\n",
        allowed_origin);
    if(preflight && n < (int)buf_size) {
        snprintf(buf + n, buf_size - n,
            "Access-Control-Allow-Methods: POST, OPTIONS\r\n"
            "Access-Control-Allow-Headers: Content-Type\r\n"
            "Access-Control-Max-Age: 86400\r\n");
    }
}

/***************************************************************************
 *  Enqueue a pending browser request.  The caller passes a template on
 *  the stack; we copy it into a heap-allocated PENDING_AUTH appended to
 *  dl_pending.  Returns 0 on success, -1 if the queue cap is hit.
 ***************************************************************************/
PRIVATE int enqueue(hgobj gobj, const PENDING_AUTH *pa)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if((int)dl_size(&priv->dl_pending) - priv->q_answers >= priv->queue_size_max) {
        priv->st_q_full_drops++;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF pending queue full",
            "queue_size",   "%d", priv->queue_size_max,
            NULL
        );
        return -1;
    }
    PENDING_AUTH *entry = GBMEM_MALLOC(sizeof(*entry));
    if(!entry) {
        /* Error already logged by gbmem_malloc */
        return -1;
    }
    *entry = *pa;
    entry->answer = NULL;
    entry->jn_request = json_incref(pa->jn_request);
    dl_add(&priv->dl_pending, entry);

    priv->st_requests_total++;
    uint64_t depth = (uint64_t)(dl_size(&priv->dl_pending) - priv->q_answers);
    if(depth > priv->st_q_max_seen) {
        priv->st_q_max_seen = depth;
    }
    return 0;
}

/***************************************************************************
 *  Detach the oldest pending request and return it.  The caller owns
 *  the returned pointer and must GBMEM_FREE it when done.
 ***************************************************************************/
PRIVATE PENDING_AUTH *dequeue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    PENDING_AUTH *pa = dl_first(&priv->dl_pending);
    if(!pa) {
        return NULL;
    }
    dl_delete(&priv->dl_pending, pa, 0);
    if(pa->answer) {
        priv->q_answers--;
    }
    return pa;
}

/***************************************************************************
 *  Queue an answer behind the requests not answered yet (see
 *  send_json_response). Takes `kw_resp`. At most queue_size_max answers
 *  wait: a client that pipelines more than that is not a browser, and its
 *  connection is dropped, with a WARNING.
 ***************************************************************************/
PRIVATE void queue_answer(hgobj gobj, hgobj browser, json_t *kw_resp)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->q_answers >= priv->queue_size_max) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF too many pipelined requests waiting for their "
                                  "answer, connection dropped",
            "answers",      "%d", priv->q_answers,
            "queue_size",   "%d", priv->queue_size_max,
            NULL
        );
        JSON_DECREF(kw_resp)
        gobj_send_event(browser, EV_DROP, 0, gobj);
        return;
    }
    PENDING_AUTH *entry = GBMEM_MALLOC(sizeof(*entry));
    if(!entry) {
        // Error already logged
        JSON_DECREF(kw_resp)
        gobj_send_event(browser, EV_DROP, 0, gobj);
        return;
    }
    entry->answer = kw_resp;
    dl_add(&priv->dl_pending, entry);
    priv->q_answers++;
}

/***************************************************************************
 *  Free an entry of dl_pending
 ***************************************************************************/
PRIVATE void free_pending(void *item)
{
    PENDING_AUTH *pa = item;
    JSON_DECREF(pa->answer)
    JSON_DECREF(pa->jn_request)
    gbmem_free(pa);
}

/***************************************************************************
 *  Send the answers at the head of the queue: their requests come before
 *  any request still waiting for the IdP.
 ***************************************************************************/
PRIVATE void send_answers_in_turn(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    PENDING_AUTH *pa;
    while((pa = dl_first(&priv->dl_pending)) && pa->answer) {
        dequeue(gobj);
        json_t *kw_resp = pa->answer;
        pa->answer = NULL;
        GBMEM_FREE(pa)
        gobj_send_event(gobj_bottom_gobj(gobj), EV_SEND_MESSAGE, kw_resp, 0);
    }
}

/***************************************************************************
 *  Answer every queued request with the same error and drop the queue.
 *
 *  Used when the requests became unservable through no fault of their
 *  own — today, an OIDC discovery that failed, so there are no endpoints
 *  to call.  The alternative, leaving them queued, is worse than an
 *  error: the browser waits on a socket that will never produce bytes,
 *  and nothing is logged at the moment the user notices.
 *
 *  Each item carries its own Origin, so CORS headers are rebuilt per
 *  request rather than reused.
 ***************************************************************************/
PRIVATE void flush_pending_with_error(hgobj gobj, int status_code,
    const char *error_code, const char *error_msg
)
{
    PENDING_AUTH *pa;

    send_answers_in_turn(gobj);
    while((pa = dequeue(gobj))) {
        if(pa->answer) {
            json_t *kw_resp = pa->answer;
            pa->answer = NULL;
            GBMEM_FREE(pa)
            gobj_send_event(gobj_bottom_gobj(gobj), EV_SEND_MESSAGE, kw_resp, 0);
            continue;
        }
        answer_request_failed(gobj, gobj_bottom_gobj(gobj), pa->jn_request,
            status_code, error_code, error_msg);
        free_pending(pa);
    }
}

/***************************************************************************
 *  The address of a text "address:port" as the peer names of the yuno are
 *  ("1.2.3.4:5678", "[2001:db8::1]:5678"), or of a bare address: without
 *  its port, brackets and scope, an ipv4 on a dual-stack socket as its
 *  ipv4, and in the one text inet_ntop() gives to it. FALSE: not an
 *  address (`address` is then the text, cut).
 ***************************************************************************/
PRIVATE BOOL read_address(const char *text, size_t text_len, char *address, size_t address_size)
{
    char ip[NAME_MAX];

    snprintf(ip, sizeof(ip), "%.*s", (int)MIN(text_len, sizeof(ip) - 1), text);
    if(ip[0] == '[') {
        memmove(ip, ip + 1, strlen(ip));
        char *p = strchr(ip, ']');
        if(p) {
            *p = 0;
        }
    } else {
        char *p = strchr(ip, ':');
        if(p && !strchr(p + 1, ':')) {
            *p = 0; // one ':' is the port of an ipv4; more is a bare ipv6
        }
    }
    char *scope = strchr(ip, '%');  // the interface of a link-local address
    if(scope) {
        *scope = 0;
    }

    const char *v4_mapped = "::ffff:";
    size_t len = strlen(v4_mapped);
    if(strncasecmp(ip, v4_mapped, len)==0 && strchr(ip + len, '.')) {
        memmove(ip, ip + len, strlen(ip + len) + 1);
    }

    struct in_addr addr4;
    struct in6_addr addr6;
    if(inet_pton(AF_INET, ip, &addr4) == 1) {
        if(inet_ntop(AF_INET, &addr4, address, (socklen_t)address_size)) {
            return TRUE;
        }
    } else if(inet_pton(AF_INET6, ip, &addr6) == 1) {
        if(inet_ntop(AF_INET6, &addr6, address, (socklen_t)address_size)) {
            return TRUE;
        }
    }
    snprintf(address, address_size, "%s", ip);
    return FALSE;
}

/***************************************************************************
 *  The address of the browser of a request (see the header): the peer's
 *  of the connection; or, with `client_address_header` set and a peer
 *  that is one of `trusted_proxies`, the LAST address of that header, the
 *  one the proxy wrote. The names of the headers are in upper case in
 *  `jn_headers`, and a header that came twice is one, joined with ", ".
 *  A trusted proxy whose header is missing or is no address is a proxy to
 *  configure: said with a WARNING, at most once per BFF_LOGIN_BRAKE_LOG_MS,
 *  and the address is the peer's.
 ***************************************************************************/
PRIVATE void get_browser_address(hgobj gobj, hgobj browser, json_t *jn_headers,
    char *address, size_t address_size)
{
    const char *peername = "";
    if(gobj_has_bottom_attr(browser, "peername")) {
        peername = gobj_read_str_attr(browser, "peername");
    }
    read_address(peername, strlen(peername), address, address_size);

    const char *header = gobj_read_str_attr(gobj, "client_address_header");
    if(empty_string(header)) {
        return;
    }

    BOOL trusted = FALSE;
    size_t idx;
    json_t *jn_proxy;
    json_array_foreach(gobj_read_json_attr(gobj, "trusted_proxies"), idx, jn_proxy) {
        const char *proxy = json_string_value(jn_proxy);
        char proxy_address[INET6_ADDRSTRLEN];
        if(proxy && read_address(proxy, strlen(proxy), proxy_address, sizeof(proxy_address)) &&
                strcmp(proxy_address, address) == 0) {
            trusted = TRUE;
            break;
        }
    }
    if(!trusted) {
        return;
    }

    char name[64];
    snprintf(name, sizeof(name), "%s", header);
    strntoupper(name, strlen(name));
    const char *value = json_string_value(json_object_get(jn_headers, name));   // a KEY
    const char *last = value? strrchr(value, ',') : NULL;
    last = last? last + 1 : value;
    while(last && (*last == ' ' || *last == '\t')) {
        last++;
    }
    size_t last_len = last? strlen(last) : 0;
    while(last_len > 0 && (last[last_len - 1] == ' ' || last[last_len - 1] == '\t')) {
        last_len--;
    }

    char proxied[INET6_ADDRSTRLEN];
    if(last_len > 0 && read_address(last, last_len, proxied, sizeof(proxied))) {
        snprintf(address, address_size, "%s", proxied);
        return;
    }
    if(t_proxy_header_said == 0 || test_msectimer(t_proxy_header_said)) {
        t_proxy_header_said = start_msectimer(BFF_LOGIN_BRAKE_LOG_MS);
        char quoted[128];
        quote_peer_text(quoted, sizeof(quoted), value? value : "");
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF a trusted proxy did not write the address of the "
                                  "browser in client_address_header: the address is the "
                                  "proxy's",
            "header",       "%s", header,
            "value",        "%s", quoted,
            "peername",     "%s", peername,
            NULL
        );
    }
}

/***************************************************************************
 *  The key of the logins of a user from an address: "address username".
 *  An ipv6 is its /64: a host has every address of its own /64, so by
 *  address it would never wait. The username is the peer's text, in lower
 *  case (an IdP takes "Alice" and "alice" for one user: by its text each
 *  would have its own count), capped at a whole character, and a KEY of
 *  the table (json_object_get/set), never a kw path.
 ***************************************************************************/
PRIVATE void login_failures_key(char *key, size_t key_size,
    const char *address, const char *username)
{
    char ip[INET6_ADDRSTRLEN];
    struct in6_addr addr6;

    snprintf(ip, sizeof(ip), "%s", address);
    if(strchr(ip, ':') && inet_pton(AF_INET6, ip, &addr6) == 1) {
        memset(addr6.s6_addr + 8, 0, 8);
        if(!inet_ntop(AF_INET6, &addr6, ip, sizeof(ip))) {
            snprintf(ip, sizeof(ip), "%s", address);    // cannot be: it fits
        }
    }

    int n = snprintf(key, key_size, "%s %.*s", ip, NAME_MAX, username);
    if(n >= (int)key_size) {
        n = (int)key_size - 1;
    }
    int name = (int)strlen(ip) + 1;
    if((int)strlen(username) > n - name) {
        /*
         *  A username that was cut: not in the middle of a character, the
         *  key is a json string (the bytes of the last one, if it is not
         *  whole, go)
         */
        int lead = n - 1;
        while(lead > name && ((unsigned char)key[lead] & 0xC0) == 0x80) {
            lead--;
        }
        unsigned char c = (unsigned char)key[lead];
        int char_len = c < 0x80? 1 : (c & 0xE0) == 0xC0? 2 : (c & 0xF0) == 0xE0? 3 : 4;
        if(lead >= name && lead + char_len > n) {
            n = lead;
            key[n] = 0;
        }
    }
    for(int i = name; i < n; i++) {
        key[i] = (char)tolower((unsigned char)key[i]);
    }
}

/***************************************************************************
 *  The seconds a login of this pair (user, address) has to wait, 0 when it
 *  goes to the IdP now: the wait its logins started has not ended. Said
 *  once per wait, a WARNING: the logins refused after it are counted
 *  (`not_checked`), and the next log of the pair says how many. The
 *  seconds are those of the whole wait: its Retry-After never says less.
 ***************************************************************************/
PRIVATE json_int_t login_waits(hgobj gobj, hgobj browser, const char *key,
    const char *username, const char *address)
{
    if(gobj_read_integer_attr(gobj, "max_login_failures") <= 0) {
        return 0;
    }
    json_t *record = json_object_get(login_failures, key);
    if(!record) {
        return 0;
    }
    if(test_msectimer((uint64_t)json_integer_value(json_object_get(record, "t_forget")))) {
        json_object_del(login_failures, key);
        return 0;
    }
    uint64_t t_wait = (uint64_t)json_integer_value(json_object_get(record, "t_wait"));
    if(t_wait == 0 || test_msectimer(t_wait)) {
        return 0;
    }

    json_int_t wait = json_integer_value(json_object_get(record, "wait"));
    json_int_t not_checked = json_integer_value(json_object_get(record, "not_checked")) + 1;
    json_object_set_new(record, "not_checked", json_integer(not_checked));
    if(not_checked == 1) {
        char quoted[160];
        quote_peer_text(quoted, sizeof(quoted), username);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "👤BFF login refused and not sent to the IdP: too many "
                                  "logins of this user from this address with none accepted",
            "username",     "%s", quoted,
            "address",      "%s", address,
            "peername",     "%s", gobj_has_bottom_attr(browser, "peername")?
                                    gobj_read_str_attr(browser, "peername") : "",
            "failures",     "%ld", (long)json_integer_value(json_object_get(record, "failures")),
            "wait_ms",      "%ld", (long)wait,
            NULL
        );
    }
    return (wait + 999)/1000;
}

/***************************************************************************
 *  A login goes to the IdP: counted for its pair (user, address) now, not
 *  when it is answered, so that the logins in flight on other channels
 *  count too; the one the IdP accepts forgets the pair (login_passed()).
 *  From `max_login_failures` on, each login starts a wait, twice the one
 *  before up to `login_failure_max_wait`, said with ONE WARNING (a login
 *  is taken once per wait at most). The table is kept with the oldest
 *  login first: the pairs with no login for BFF_LOGIN_FAILURES_FORGET_WAITS
 *  times the longest wait go from its head, and so does the oldest one
 *  when the table is full, which is said at most once per
 *  BFF_LOGIN_BRAKE_LOG_MS. Return the end of the wait this login starts (a
 *  msectimer), 0 with none: login_not_judged() needs it.
 ***************************************************************************/
PRIVATE json_int_t login_taken(hgobj gobj, hgobj browser, const char *key,
    const char *username, const char *address)
{
    json_int_t max_failures = gobj_read_integer_attr(gobj, "max_login_failures");
    if(max_failures <= 0) {
        return 0;
    }
    json_int_t first_wait = gobj_read_integer_attr(gobj, "login_failure_wait");
    json_int_t max_wait = gobj_read_integer_attr(gobj, "login_failure_max_wait");
    json_int_t max_records = gobj_read_integer_attr(gobj, "max_login_failure_records");
    if(first_wait < 1) {
        first_wait = 1;
    }
    if(max_wait < first_wait) {
        max_wait = first_wait;
    }
    const char *peername = gobj_has_bottom_attr(browser, "peername")?
        gobj_read_str_attr(browser, "peername") : "";

    /*
     *  The forgotten ones, from the head
     */
    void *iter;
    while((iter = json_object_iter(login_failures))) {
        json_t *oldest = json_object_iter_value(iter);
        if(!test_msectimer((uint64_t)json_integer_value(json_object_get(oldest, "t_forget")))) {
            break;
        }
        json_object_del(login_failures, json_object_iter_key(iter));
    }

    json_int_t failures = 0;
    json_int_t not_checked = 0;
    json_t *record = json_object_get(login_failures, key);
    if(record) {
        failures = json_integer_value(json_object_get(record, "failures"));
        not_checked = json_integer_value(json_object_get(record, "not_checked"));
        json_object_del(login_failures, key);   // set again below, the last of the table
    } else if(max_records > 0) {
        while((json_int_t)json_object_size(login_failures) >= max_records) {
            iter = json_object_iter(login_failures);
            json_object_del(login_failures, json_object_iter_key(iter));
            login_failures_evicted++;
        }
        if(login_failures_evicted > 0 &&
                (t_login_failures_full == 0 || test_msectimer(t_login_failures_full))) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "👤BFF table of logins that did not pass full: the "
                                      "oldest are forgotten",
                "max_login_failure_records", "%ld", (long)max_records,
                "forgotten",    "%ld", (long)login_failures_evicted,
                "address",      "%s", address,
                "peername",     "%s", peername,
                NULL
            );
            t_login_failures_full = start_msectimer(BFF_LOGIN_BRAKE_LOG_MS);
            login_failures_evicted = 0;
        }
    }
    failures++;

    json_int_t wait = 0;
    if(failures >= max_failures) {
        wait = first_wait;
        for(json_int_t i = max_failures; i < failures && wait < max_wait; i++) {
            wait *= 2;
        }
        if(wait > max_wait) {
            wait = max_wait;
        }
        char quoted[160];
        quote_peer_text(quoted, sizeof(quoted), username);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "👤BFF the logins of a user from an address, none of them "
                                  "accepted yet, reach max_login_failures: its next one is "
                                  "not sent to the IdP until a wait ends",
            "username",     "%s", quoted,
            "address",      "%s", address,
            "peername",     "%s", peername,
            "failures",     "%ld", (long)failures,
            "wait_ms",      "%ld", (long)wait,
            "not_checked",  "%ld", (long)not_checked,
            NULL
        );
        not_checked = 0;
    }

    json_int_t t_wait = wait > 0? (json_int_t)start_msectimer((uint64_t)wait) : 0;
    json_object_set_new(
        login_failures,
        key,
        json_pack("{s:I, s:I, s:I, s:I, s:I}",
            "failures", failures,
            "wait", wait,
            "t_wait", t_wait,
            "t_forget", (json_int_t)start_msectimer(
                (uint64_t)max_wait * BFF_LOGIN_FAILURES_FORGET_WAITS
            ),
            "not_checked", not_checked
        )
    );
    return t_wait;
}

/***************************************************************************
 *  The IdP accepted a login: the logins of its pair (user, address) are
 *  forgotten
 ***************************************************************************/
PRIVATE void login_passed(const char *key)
{
    if(!empty_string(key)) {
        json_object_del(login_failures, key);
    }
}

/***************************************************************************
 *  A request answered with no judgement of the IdP on its password (the
 *  queue full, the IdP down, a 5xx, no answer in time): if it is a login,
 *  login_taken() of it is undone, once. The wait it started ends too; one
 *  started by a later login of the pair goes on while the count is at
 *  max_login_failures. The browser learns nothing of the password from
 *  such an answer, so it is no free guess.
 ***************************************************************************/
PRIVATE void login_not_judged(hgobj gobj, json_t *request)
{
    const char *key = json_string_value(json_object_get(request, "_brake_key"));
    json_t *record = empty_string(key)? NULL : json_object_get(login_failures, key);
    if(!record) {
        return;     // not a login, no brake, or its pair already forgotten
    }

    json_int_t failures = json_integer_value(json_object_get(record, "failures")) - 1;
    json_int_t t_wait = json_integer_value(json_object_get(record, "t_wait"));
    if(failures <= 0) {
        json_object_del(login_failures, key);
    } else {
        json_object_set_new(record, "failures", json_integer(failures));
        if(failures < gobj_read_integer_attr(gobj, "max_login_failures") ||
                t_wait == json_integer_value(json_object_get(request, "_brake_t_wait"))) {
            json_object_set_new(record, "wait", json_integer(0));
            json_object_set_new(record, "t_wait", json_integer(0));
        }
    }
    json_object_del(request, "_brake_key");     // `key` dies here
}

/***************************************************************************
 *  Shared result handler for callback and refresh.
 *  Reads IdP token response, sets httpOnly cookies, responds to browser.
 *
 *  An answer with no refresh_token (RFC 6749 §6: the IdP MAY issue a new
 *  one; when it does not, the client keeps the one it has): at a refresh
 *  the browser keeps its refresh_token cookie, so no Set-Cookie is sent
 *  for it; at a login or callback there is none to keep, so the cookie is
 *  cleared (Max-Age=0: no refresh_token of an earlier session stays
 *  behind), and a WARNING says, once per process, that such a session
 *  cannot be refreshed. In both cases the answer carries no
 *  refresh_expires_in: no cookie was written for it to describe.
 *
 *  A lifetime of 0 is a token with no expiry (Keycloak answers
 *  "refresh_expires_in": 0 for an offline token): its cookie is written
 *  with no Max-Age, a cookie of the browser session, and the answer says
 *  0.
 ***************************************************************************/
PRIVATE json_t *send_token_to_browser(
    hgobj gobj,
    const char *lmethod,
    json_t *kw,
    hgobj src_task
)
{
    /*
     *  Retrieve and remove the pending request that triggered this call.
     *  (It was passed via output_data of the task.)
     */
    json_t *output_data = gobj_read_json_attr(src_task, "output_data");
    bff_action_t action = (bff_action_t)kw_get_int(
        gobj, output_data, "_action", 0, KW_REQUIRED);

    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, KW_REQUIRED);
    const char *origin = kw_get_str(gobj, output_data, "_origin", "", 0);

    {
        /*
         *  Count any 2xx as success.  IdP's /token endpoint
         *  returns 200 on the happy path, but the 2xx range is the
         *  right semantic net — mirrors send_logout_to_browser below.
         */
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        if(status >= 200 && status < 300) {
            priv->st_idp_ok++;
        } else {
            priv->st_idp_errors++;
        }
    }

    if(action == BFF_LOGIN && status == 200) {
        /*
         *  The password was the right one, whatever comes of this answer
         *  and whether its browser is still there
         */
        login_passed(kw_get_str(gobj, output_data, "_brake_key", "", 0));
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj,
            "👤BFF ⏪ IdP: action=%s status=%d",
            action_name(action), status
        );
    }
    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        json_t *jn_full_body = kw_get_dict(gobj, kw, "body", NULL, 0);
        if(jn_full_body) {
            json_t *jn_redact = redact_for_trace(jn_full_body);
            gobj_trace_json(gobj, jn_redact, "👤BFF ⏪ IdP body (redacted)");
            JSON_DECREF(jn_redact)
        }
    }

    /*
     *  Drop the reply if the browser that fired this task is no longer
     *  on the wire.  task_valid is cleared in ac_on_close when the
     *  browser disconnects; if a new browser reconnects on the same
     *  persistent channel, task_valid stays FALSE until the next
     *  process_next kicks off a fresh task — so the stale reply can
     *  never be forwarded to a different user.
     *
     *  Stats already reflect what the IdP said (idp_ok / idp_errors
     *  bumped above), so charts stay truthful; only the forward to
     *  the wrong socket is skipped.  CONTINUE_TASK so the task
     *  finishes normally and ac_end_task runs its cleanup.
     */
    {
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        if(!priv->task_valid) {
            priv->st_responses_dropped++;
            if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
                gobj_trace_msg(gobj,
                    "👤BFF browser gone — dropping response: "
                    "action=%s status=%d",
                    action_name(action), status
                );
            }
            KW_DECREF(kw)
            CONTINUE_TASK()
        }
    }

    {
        /*
         *  A login answered 502/503/504 by what stands in front of the IdP
         *  (a proxy whose Keycloak is down) was not taken: another IdP of
         *  `issuers` takes it (ac_end_task). Any other answer is the IdP's.
         */
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        if(action == BFF_LOGIN && (status == 502 || status == 503 || status == 504) &&
                login_can_fail_over(gobj, output_data, priv->cur->idx)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "👤BFF IdP failed a login, it goes to the next IdP",
                "issuer",       "%s", priv->cur->issuer,
                "idp_status",   "%d", status,
                NULL
            );
            mark_idp_down(gobj, priv->cur, FALSE, "a login answered 502/503/504");
            json_object_set_new(output_data, "_failover", json_true());
            KW_DECREF(kw)
            STOP_TASK()
        }
        if(status > 0 && status < 500) {
            mark_idp_up(gobj, priv->cur);
        }
    }

    char cors_hdrs[1024];
    build_cors_headers(gobj, origin, cors_hdrs, sizeof(cors_hdrs), FALSE);

    char refused[160];
    if(idp_response_refused(gobj, kw, refused, sizeof(refused))) {
        // The HTTP client said it, with a WARNING
        char error_msg[256];
        snprintf(error_msg, sizeof(error_msg),
            "Authentication service answered %s", refused);
        send_idp_answer_refused(gobj, gobj_bottom_gobj(gobj),
            "auth_unexpected_error", error_msg, cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }

    if(status != 200) {
        /*
         *  Map IdP failures to stable browser-facing error codes.
         *  Never leak the word "IdP" to the browser — that's an
         *  internal implementation detail.  The operator gets the IdP's
         *  own answer in the log emitted below, next to the mapping.
         *
         *  IdP's /token endpoint replies with an RFC-6749 error
         *  envelope: { "error": "<rfc_code>", "error_description": "..." }.
         *  We parse that body when present to distinguish the real cause.
         *
         *  See the error-code catalogue at the top of c_auth_bff.h.
         */
        int         browser_status = 502;
        const char *browser_code   = "auth_unexpected_error";
        const char *browser_msg    = "Unexpected authentication error";

        /*
         *  The RFC-6749 error envelope { error, error_description } is only
         *  present when the IdP itself answered. On a genuine server error the
         *  body is often not that JSON at all — a reverse proxy's HTML 502 when
         *  the IdP is down, or an empty body — so kw_get_dict() returns NULL.
         *  Only path into it when it really is a dict; idp_err/idp_desc stay ""
         *  otherwise and the generic auth_unexpected_error mapping applies.
         */
        json_t *jn_err_body = kw_get_dict(gobj, kw, "body", NULL, 0);
        const char *idp_err  = peer_json_str(jn_err_body, "error");
        const char *idp_desc = peer_json_str(jn_err_body, "error_description");

        if(strcmp(idp_err, "invalid_grant") == 0 &&
                (status == 400 || status == 401)) {
            /*
             *  IdP packs several distinct outcomes under invalid_grant:
             *    - "Invalid user credentials"      → wrong user/pass
             *    - "Account is not fully set up"   → disabled/incomplete
             *    - "Account disabled"              → disabled
             *    - "Invalid refresh token"         → expired/rotated RT
             *    - "Token is not active"           → refresh_token expired
             *    - "Code not valid"                → PKCE code reused/expired
             *
             *  The right browser-facing mapping depends on BOTH the human
             *  description AND the action that triggered the IdP call:
             *
             *    * A disabled account is a disabled account regardless of
             *      whether we got there via /auth/login or /auth/refresh,
             *      so that check is action-agnostic.
             *
             *    * An invalid_grant from /auth/login means "user typed the
             *      wrong password" → invalid_credentials.
             *
             *    * An invalid_grant from /auth/refresh or /auth/callback
             *      means "the refresh_token or authorization code we were
             *      carrying is no longer valid" — NOT that the user typed
             *      anything wrong.  Mapping it to invalid_credentials would
             *      show "Usuario o contraseña incorrectos" after a silent
             *      background refresh, which is actively misleading.  Map
             *      to session_expired so the GUI renders "your session has
             *      expired, please log in again" instead.
             */
            if(strcasestr(idp_desc, "disabled") ||
               strcasestr(idp_desc, "not fully set up")) {
                browser_status = 403;
                browser_code   = "account_disabled";
                browser_msg    = "Account disabled or not fully configured";
            } else if(action == BFF_LOGIN) {
                browser_status = 401;
                browser_code   = "invalid_credentials";
                browser_msg    = "Invalid username or password";
            } else {
                /* BFF_REFRESH or BFF_CALLBACK */
                browser_status = 401;
                browser_code   = "session_expired";
                browser_msg    = "Session expired, please log in again";
            }
        } else if((status == 400 || status == 401) &&
                strcmp(idp_err, "invalid_client") == 0) {
            /*
             *  401 belongs here as much as 400: Keycloak answers 401 for a
             *  client_id that does not exist, or whose secret is wrong. With
             *  400 alone the commonest misconfiguration of all — a client
             *  deleted or renamed in the IdP — fell into the generic bucket
             *  and reported an outage.
             */
            browser_status = 500;
            browser_code   = "auth_config_error";
            browser_msg    = "Authentication configuration error";
        } else if(status == 429) {
            browser_status = 429;
            browser_code   = "auth_rate_limited";
            browser_msg    = "Too many login attempts, please try again later";
        } else if(status >= 500 && status < 600) {
            login_not_judged(gobj, output_data);
            browser_status = 502;
            browser_code   = "auth_service_unavailable";
            browser_msg    = "Authentication service unavailable";
        }

        /*
         *  What the IdP answered IS the diagnosis, and the mapping above
         *  deliberately hides it from the browser. The specific mappings
         *  name the cause by themselves, so they travel on the single line
         *  of send_error_response; the generic ones name nothing, and
         *  without this the log says only "auth_unexpected_error" — a
         *  deleted client_id then looks exactly like an IdP outage.
         */
        if(strcmp(browser_code, "auth_unexpected_error") == 0 ||
           strcmp(browser_code, "auth_config_error") == 0 ||
           strcmp(browser_code, "auth_service_unavailable") == 0) {
            gobj_log_error(gobj, 0,
                "function",         "%s",       __FUNCTION__,
                "msgset",           "%s",       MSGSET_PROTOCOL,
                "msg",              "%s",       "👤BFF IdP rejected the request",
                "action",           "%s",       action_name(action),
                "idp_status",       "%d",       status,
                "idp_error",        "%.128s",   idp_err,
                "idp_description",  "%.256s",   idp_desc,
                "client_id",        "%s",       gobj_read_str_attr(gobj, "client_id"),
                "browser_code",     "%s",       browser_code,
                NULL
            );
        }

        /*
         *  A 429 of the IdP passes on its Retry-After, when it is one: the
         *  browser waits what the IdP asks, not a delay of its own
         */
        char extra_hdrs[sizeof(cors_hdrs) + 64];
        snprintf(extra_hdrs, sizeof(extra_hdrs), "%s", cors_hdrs);
        if(browser_status == 429) {
            json_t *jn_idp_headers = kw_get_dict(gobj, kw, "headers", NULL, 0);
            const char *retry_after = jn_idp_headers?
                kw_get_str(gobj, jn_idp_headers, "RETRY-AFTER", "", 0) : "";
            char retry_after_out[64];
            if(read_retry_after(retry_after, retry_after_out, sizeof(retry_after_out))) {
                size_t n = strlen(extra_hdrs);
                snprintf(extra_hdrs + n, sizeof(extra_hdrs) - n,
                    "Retry-After: %s\r\n", retry_after_out);
            } else if(!empty_string(retry_after)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "👤BFF IdP answered a Retry-After that is not "
                                          "delay-seconds (1 to 10 digits) nor an HTTP-date, "
                                          "not passed on",
                    "action",       "%s", action_name(action),
                    "value",        "%.64s", retry_after,
                    NULL
                );
            }
        }

        send_error_response(gobj, gobj_bottom_gobj(gobj), browser_status,
            status_str(browser_status), browser_code, browser_msg, extra_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }

    json_t *jn_body = json_object_get(kw, "body");
    if(!json_is_object(jn_body)) {
        char error_msg[128];
        if(!jn_body) {
            // Not labelled JSON (a gbuffer), or labelled and not JSON (the parser warned)
            snprintf(error_msg, sizeof(error_msg),
                "Authentication service answered success with a body that is not JSON");
        } else if(kw_get_int(gobj, kw, "body_size", 0, 0) == 0) {
            snprintf(error_msg, sizeof(error_msg),
                "Authentication service answered success with an empty body");
        } else {
            snprintf(error_msg, sizeof(error_msg),
                "Authentication service answered success with a body that is a JSON %s, "
                "not an object", json_kind_name(jn_body));
        }
        send_idp_answer_refused(gobj, gobj_bottom_gobj(gobj),
            "auth_empty_response", error_msg, cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }

    const char *access_token  = get_token_from_idp_answer(gobj, jn_body, "access_token", action);
    const char *refresh_token = get_token_from_idp_answer(gobj, jn_body, "refresh_token", action);
    if(!access_token || !refresh_token) {
        // Warning already logged
        send_idp_answer_refused(gobj, gobj_bottom_gobj(gobj),
            "auth_unexpected_error",
            !access_token?
                "Authentication service answered an access_token that is not a string" :
                "Authentication service answered a refresh_token that is not a string",
            cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }
    int expires_in = get_seconds_from_idp_answer(gobj, jn_body, "expires_in", 300, action);
    int ref_exp_in = get_seconds_from_idp_answer(gobj, jn_body, "refresh_expires_in", 1800, action);

    /*
     *  A success with no access_token is no session: its cookie would be
     *  empty, and the browser would be told it logged in.
     */
    if(empty_string(access_token)) {
        send_idp_answer_refused(gobj, gobj_bottom_gobj(gobj),
            "auth_unexpected_error",
            "Authentication service answered success with no access_token", cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*
     *  A token is written into a Set-Cookie as it is: one with a byte a
     *  cookie value cannot carry is refused, whole, not escaped.
     */
    int at_bad = first_non_cookie_octet(access_token);
    int rt_bad = first_non_cookie_octet(refresh_token);
    if(at_bad >= 0 || rt_bad >= 0) {
        const char *token = at_bad >= 0? COOKIE_NAME_AT : COOKIE_NAME_RT;
        const char *value = at_bad >= 0? access_token : refresh_token;
        int pos = at_bad >= 0? at_bad : rt_bad;
        char byte_hex[8];
        snprintf(byte_hex, sizeof(byte_hex), "0x%02X", (unsigned)(unsigned char)value[pos]);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF IdP answered a token that is not a cookie value",
            "action",       "%s", action_name(action),
            "token",        "%s", token,
            "position",     "%d", pos,
            "byte",         "%s", byte_hex,
            NULL
        );
        char error_msg[128];
        snprintf(error_msg, sizeof(error_msg),
            "Authentication service answered %s with a byte a cookie cannot carry",
            at_bad >= 0? "an access_token" : "a refresh_token");
        send_idp_answer_refused(gobj, gobj_bottom_gobj(gobj),
            "auth_unexpected_error", error_msg, cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*
     *  A token travels in a cookie, and comes back in one: a browser drops
     *  a cookie whose name and value pass BFF_COOKIE_MAX. A bigger token is
     *  refused here, by its size, before anything reads it.
     */
    size_t at_len = strlen(access_token);
    size_t rt_len = strlen(refresh_token);
    size_t at_max = BFF_COOKIE_MAX - strlen(COOKIE_NAME_AT);
    size_t rt_max = BFF_COOKIE_MAX - strlen(COOKIE_NAME_RT);
    if(at_len > at_max || rt_len > rt_max) {
        char error_msg[256];
        snprintf(error_msg, sizeof(error_msg),
            "Token too large for a browser cookie: access_token %zu bytes "
            "(limit %zu), refresh_token %zu bytes (limit %zu); a cookie name "
            "and value take at most %d bytes",
            at_len, at_max, rt_len, rt_max, BFF_COOKIE_MAX
        );
        send_error_response(gobj, gobj_bottom_gobj(gobj), 500, status_str(500),
            "token_too_large", error_msg, cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }

    /* Extract username/email from JWT payload (middle segment) */
    /*
     *  The claims are data of a peer, of any length a token holds: they are
     *  not copied into a buffer of the BFF. A copy cut at a byte left half
     *  a multibyte character at its end, the answer could not be built, and
     *  a login the IdP had accepted was answered 500, its cookies lost.
     *  `jn_claims` lives until the answer is sent.
     */
    json_t *jn_claims = NULL;
    const char *username = "";
    const char *email    = "";
    if(!empty_string(access_token)) {
        /*
         *  Quick base64url decode of the payload without a full JWT library.
         *  Sized for the whole token, which fits BFF_TOKEN_MAX (checked
         *  above): a payload that is not read is a payload that cannot be
         *  read, never one too big.
         */
        BOOL claims_read = FALSE;
        const char *p1 = strchr(access_token, '.');
        const char *p2 = p1? strchr(p1 + 1, '.') : NULL;
        if(p2) {
            size_t payload_len = (size_t)(p2 - p1 - 1);
            char payload_b64[BFF_TOKEN_MAX + 4];
            if(payload_len < sizeof(payload_b64) - 4) {
                memcpy(payload_b64, p1 + 1, payload_len);
                /* Re-pad to standard base64 */
                while(payload_len % 4) {
                    payload_b64[payload_len++] = '=';
                }
                payload_b64[payload_len] = '\0';
                /* Replace URL-safe chars */
                for(size_t i = 0; i < payload_len; i++) {
                    if(payload_b64[i] == '-') {
                        payload_b64[i] = '+';
                    } else if(payload_b64[i] == '_') {
                        payload_b64[i] = '/';
                    }
                }
                /* Decode */
                gbuffer_t *gbuf = gbuffer_base64_to_binary(payload_b64, payload_len);
                if(gbuf) {
                    json_error_t jerr;
                    jn_claims = json_loadb(
                        gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf), 0, &jerr
                    );
                    if(jn_claims) {
                        const char *u = peer_json_str(jn_claims, "preferred_username");
                        email = peer_json_str(jn_claims, "email");
                        username = !empty_string(u)? u : email;
                        claims_read = TRUE;
                    }
                    gbuffer_decref(gbuf);
                }
            }
        }
        if(!claims_read) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "👤BFF access_token payload not readable, "
                                      "username and email answered empty",
                "token_len",    "%d", (int)strlen(access_token),
                NULL
            );
        }
    }

    // No refresh_token: a refresh keeps the browser's, a login clears it (see above)
    BOOL with_refresh_token = !empty_string(refresh_token);
    BOOL clear_refresh_cookie = FALSE;
    if(!with_refresh_token && action != BFF_REFRESH) {
        clear_refresh_cookie = TRUE;
        if(!no_refresh_token_said) {
            no_refresh_token_said = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "👤BFF IdP answered a login with no refresh_token: "
                                      "its session cannot be refreshed, it ends with its "
                                      "access_token (said once)",
                "action",       "%s", action_name(action),
                "client_id",    "%s", gobj_read_str_attr(gobj, "client_id"),
                "expires_in",   "%d", expires_in,
                NULL
            );
        }
    }

    /* Build Set-Cookie headers */
    const char *cookie_domain_cfg = gobj_read_str_attr(gobj, "cookie_domain");
    const char *request_host = kw_get_str(gobj, output_data, "_host", "", 0);
    size_t host_name_len = (size_t)kw_get_int(gobj, output_data, "_host_name_len", 0, 0);
    const char *cookie_domain = effective_cookie_domain(
        gobj, cookie_domain_cfg, request_host, host_name_len);
    char *at_cookie = make_set_cookie(gobj, COOKIE_NAME_AT, access_token,
        expires_in > 0? expires_in : BFF_SESSION_COOKIE, cookie_domain);
    char *rt_cookie = NULL;
    if(with_refresh_token) {
        rt_cookie = make_set_cookie(gobj, COOKIE_NAME_RT, refresh_token,
            ref_exp_in > 0? ref_exp_in : BFF_SESSION_COOKIE, cookie_domain);
    } else if(clear_refresh_cookie) {
        rt_cookie = make_clear_cookie(gobj, COOKIE_NAME_RT, cookie_domain);
    }
    if(!at_cookie || ((with_refresh_token || clear_refresh_cookie) && !rt_cookie)) {
        /* Error already logged: a truncated cookie would break auth silently */
        GBMEM_FREE(at_cookie)
        GBMEM_FREE(rt_cookie)
        JSON_DECREF(jn_claims)
        send_error_response(gobj, gobj_bottom_gobj(gobj), 500, status_str(500),
            "token_too_large",
            "Token too large for cookie", cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*
     *  extra_headers = CORS + the other variants of each cookie written,
     *  expired (make_clear_other_variants), + one or two Set-Cookie lines
     */
    const char *rt_line = rt_cookie? rt_cookie : "";
    char *at_others = make_clear_other_variants(gobj, COOKIE_NAME_AT,
        cookie_domain, request_host, host_name_len);
    char *rt_others = rt_cookie?
        make_clear_other_variants(gobj, COOKIE_NAME_RT,
            cookie_domain, request_host, host_name_len) :
        gbmem_strdup("");
    size_t extra_len = strlen(cors_hdrs) + strlen(at_others) + strlen(rt_others) +
        strlen(at_cookie) + strlen(rt_line) + 4;
    char *extra = gbmem_malloc(extra_len);
    snprintf(extra, extra_len, "%s%s%s%s%s",
        cors_hdrs, at_others, rt_others, at_cookie, rt_line);
    GBMEM_FREE(at_others)
    GBMEM_FREE(rt_others)

    // A refresh answers the identity too: the tokens are httpOnly, a reloaded SPA learns it here
    json_t *jn_resp = json_pack("{s:b, s:s, s:s, s:I}",
        "success",          1,
        "username",         username,
        "email",            email,
        "expires_in",       (json_int_t)expires_in
    );
    if(!jn_resp) {
        /*
         *  Cannot be: the claims are strings jansson read, valid UTF-8. An
         *  answer that is not built is never sent as it is (a NULL kw to
         *  the HTTP server is answered 500 with nothing logged here)
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "👤BFF cannot build the answer of a session opened",
            "action",       "%s", action_name(action),
            NULL
        );
        GBMEM_FREE(at_cookie)
        GBMEM_FREE(rt_cookie)
        GBMEM_FREE(extra)
        JSON_DECREF(jn_claims)
        send_error_response(gobj, gobj_bottom_gobj(gobj), 500, status_str(500),
            "internal_error", "Cannot build the answer", cors_hdrs);
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(with_refresh_token) {
        json_object_set_new(jn_resp, "refresh_expires_in", json_integer(ref_exp_in));
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        char ref_exp_text[16] = "none";
        if(with_refresh_token) {
            snprintf(ref_exp_text, sizeof(ref_exp_text), "%d", ref_exp_in);
        }
        gobj_trace_msg(gobj,
            "👤BFF ⏩ browser: action=%s status=200 username=%s email=%s "
            "expires_in=%d refresh_expires_in=%s",
            action_name(action),
            username, email,
            expires_in, ref_exp_text
        );
    }

    send_json_response(gobj, gobj_bottom_gobj(gobj), 200, status_str(200), jn_resp, extra);

    JSON_DECREF(jn_resp)
    JSON_DECREF(jn_claims)
    GBMEM_FREE(at_cookie)
    GBMEM_FREE(rt_cookie)
    GBMEM_FREE(extra)

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  A response of the IdP that C_PROT_HTTP_CL refused: it is published
 *  with no body (its status may be 200) and one of `body_too_large`,
 *  `headers_too_large` (their limit) or `protocol_error` (the reason of
 *  the parser), after the WARNING of the HTTP client. TRUE, and what was
 *  refused in `what`, for the one log and the answer of the caller.
 ***************************************************************************/
PRIVATE BOOL idp_response_refused(hgobj gobj, json_t *kw, char *what, size_t what_size)
{
    json_int_t body_too_large = kw_get_int(gobj, kw, "body_too_large", 0, 0);
    json_int_t headers_too_large = kw_get_int(gobj, kw, "headers_too_large", 0, 0);
    const char *protocol_error = kw_get_str(gobj, kw, "protocol_error", "", 0);
    if(body_too_large > 0) {
        snprintf(what, what_size, "a body longer than %d bytes", (int)body_too_large);
    } else if(headers_too_large > 0) {
        snprintf(what, what_size, "headers longer than %d bytes", (int)headers_too_large);
    } else if(!empty_string(protocol_error)) {
        snprintf(what, what_size, "an answer that breaks the HTTP protocol (%.64s)",
            protocol_error);
    } else {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  C_TASK runs the job of a task again each time the connection to the
 *  IdP opens, so a request whose connection closed before its answer (the
 *  IdP restarted, an answer the HTTP client could not parse) would be sent
 *  again on the next one: a second password grant, or a refresh_token
 *  used twice, which an IdP that rotates them takes for a stolen one. A
 *  request is sent once: run again, the job answers the browser 502
 *  auth_service_unavailable (TRUE: the caller ends the task).
 ***************************************************************************/
PRIVATE BOOL idp_request_sent_before(hgobj gobj, json_t *output_data)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!kw_get_bool(gobj, output_data, "_sent", FALSE, 0)) {
        json_object_set_new(output_data, "_sent", json_true());
        return FALSE;
    }
    priv->st_idp_errors++;
    if(priv->task_valid) {
        answer_request_failed(gobj, gobj_bottom_gobj(gobj), output_data, 502,
            "auth_service_unavailable",
            "Authentication service closed the connection before answering, "
            "the request is not sent again");
    }
    return TRUE;
}

/***************************************************************************
 *  With `idp_forward_client_address`: the request to the IdP says the
 *  address of the browser it is for (see get_browser_address()), in
 *  X-Forwarded-For. One address, the BFF's own finding: nothing the
 *  browser sent is passed on.
 ***************************************************************************/
PRIVATE void add_forwarded_for(hgobj gobj, json_t *jn_headers, json_t *request)
{
    if(!gobj_read_bool_attr(gobj, "idp_forward_client_address")) {
        return;
    }
    const char *address = kw_get_str(gobj, request, "_client_address", "", 0);
    if(!empty_string(address)) {
        json_object_set_new(jn_headers, "X-Forwarded-For", json_string(address));
    }
}

/***************************************************************************
 *  Send the authorization_code or refresh_token request to IdP.
 ***************************************************************************/
PRIVATE json_t *get_token_from_idp(
    hgobj gobj,
    const char *lmethod,
    json_t *kw,
    hgobj src_task
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *output_data = gobj_read_json_attr(src_task, "output_data");
    bff_action_t action = (bff_action_t)kw_get_int(
        gobj, output_data, "_action", 0, KW_REQUIRED);

    if(idp_request_sent_before(gobj, output_data)) {
        // Error already logged
        KW_DECREF(kw)
        STOP_TASK()
    }

    char resource[PATH_MAX];
    {
        char ep_schema[32], ep_host[256], ep_port[16];
        if(parse_url(gobj,
                priv->cur->token_url,
                ep_schema, sizeof(ep_schema),
                ep_host,   sizeof(ep_host),
                ep_port,   sizeof(ep_port),
                resource,  sizeof(resource),
                NULL, 0,
                FALSE) < 0) {
            gobj_log_error(gobj, 0,
                "function",  "%s", __FUNCTION__,
                "msgset",    "%s", MSGSET_PROTOCOL,
                "msg",       "%s", "👤BFF invalid token_endpoint URL",
                "token_url", "%s", priv->cur->token_url,
                NULL
            );
            if(priv->task_valid) {
                answer_request_failed(gobj, gobj_bottom_gobj(gobj), output_data, 500,
                    "auth_config_error", "Authentication configuration error");
            }
            KW_DECREF(kw)
            STOP_TASK()
        }
    }

    json_t *jn_headers = json_pack("{s:s}",
        "Content-Type", "application/x-www-form-urlencoded"
    );
    add_forwarded_for(gobj, jn_headers, output_data);

    const char *client_id     = gobj_read_str_attr(gobj, "client_id");
    const char *client_secret = gobj_read_str_attr(gobj, "client_secret");
    json_t *jn_data;

    if(action == BFF_CALLBACK) {
        const char *code          = kw_get_str(gobj, output_data, "_secret_code",          "", 0);
        const char *code_verifier = kw_get_str(gobj, output_data, "_secret_code_verifier", "", 0);
        const char *redirect_uri  = kw_get_str(gobj, output_data, "_redirect_uri",  "", 0);

        jn_data = json_pack("{s:s, s:s, s:s, s:s, s:s}",
            "grant_type",    "authorization_code",
            "code",          code,
            "code_verifier", code_verifier,
            "redirect_uri",  redirect_uri,
            "client_id",     client_id
        );
        if(!empty_string(client_secret)) {
            json_object_set_new(jn_data, "client_secret",
                json_string(client_secret));
        }

    } else if(action == BFF_LOGIN) {
        const char *username = kw_get_str(gobj, output_data, "_username", "", 0);
        const char *password = kw_get_str(gobj, output_data, "_password", "", 0);

        jn_data = json_pack("{s:s, s:s, s:s, s:s}",
            "grant_type",    "password",
            "username",      username,
            "password",      password,
            "client_id",     client_id
        );
        if(!empty_string(client_secret)) {
            json_object_set_new(jn_data, "client_secret",
                json_string(client_secret));
        }

    } else {
        /* BFF_REFRESH */
        const char *refresh_token = kw_get_str(gobj, output_data, "_refresh_token", "", 0);

        jn_data = json_pack("{s:s, s:s, s:s}",
            "grant_type",    "refresh_token",
            "refresh_token", refresh_token,
            "client_id",     client_id
        );
        if(!empty_string(client_secret)) {
            json_object_set_new(jn_data, "client_secret",
                json_string(client_secret));
        }
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj,
            "👤BFF get_token_from_idp: action=%s resource=%s",
            action_name(action), resource
        );
    }
    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        json_t *jn_redact = redact_for_trace(jn_data);
        gobj_trace_json(gobj, jn_redact, "👤BFF ⏩ IdP data (redacted)");
        JSON_DECREF(jn_redact)
    }

    json_t *query = json_pack("{s:s, s:s, s:s, s:o, s:o}",
        "method",   "POST",
        "resource", resource,
        "query",    "",
        "headers",  jn_headers,
        "data",     jn_data
    );
    gobj_send_event(priv->cur->gobj_idprovider, EV_SEND_MESSAGE, query, gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  IdP logout action.
 *
 *  C_TASK runs it again each time the connection to the IdP opens. End-
 *  session is idempotent, so a logout whose connection closed before its
 *  answer goes once more: not sending it would leave the session open at
 *  the IdP, on a machine the user may be leaving, for the commonest cut of
 *  all (the IdP closing a connection kept open as the request left). A
 *  second cut is an IdP that does not answer: the browser ends its side.
 ***************************************************************************/
PRIVATE json_t *get_logout_from_idp(
    hgobj gobj,
    const char *lmethod,
    json_t *kw,
    hgobj src_task
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *output_data   = gobj_read_json_attr(src_task, "output_data");
    const char *rt        = kw_get_str(gobj, output_data, "_refresh_token", "", 0);
    const char *client_id = gobj_read_str_attr(gobj, "client_id");
    const char *cs        = gobj_read_str_attr(gobj, "client_secret");

    int sends = (int)kw_get_int(gobj, output_data, "_sends", 0, 0);
    if(sends >= BFF_LOGOUT_SENDS_MAX) {
        priv->st_idp_errors++;
        if(priv->task_valid) {
            answer_request_failed(gobj, gobj_bottom_gobj(gobj), output_data, 502,
                "auth_service_unavailable",
                "Authentication service closed the connection before answering "
                "the logout, the cookies are cleared");
        }
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(sends > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF IdP closed the connection before answering a "
                                  "logout, it is sent again",
            NULL
        );
    }
    json_object_set_new(output_data, "_sends", json_integer(sends + 1));

    char resource[PATH_MAX];
    {
        char ep_schema[32], ep_host[256], ep_port[16];
        if(parse_url(gobj,
                priv->cur->end_session_url,
                ep_schema, sizeof(ep_schema),
                ep_host,   sizeof(ep_host),
                ep_port,   sizeof(ep_port),
                resource,  sizeof(resource),
                NULL, 0,
                FALSE) < 0) {
            gobj_log_error(gobj, 0,
                "function",        "%s", __FUNCTION__,
                "msgset",          "%s", MSGSET_PROTOCOL,
                "msg",             "%s", "👤BFF invalid end_session_endpoint URL",
                "end_session_url", "%s", priv->cur->end_session_url,
                NULL
            );
            if(priv->task_valid) {
                answer_request_failed(gobj, gobj_bottom_gobj(gobj), output_data, 500,
                    "auth_config_error", "Authentication configuration error");
            }
            KW_DECREF(kw)
            STOP_TASK()
        }
    }

    json_t *jn_headers = json_pack("{s:s}", "Content-Type",
        "application/x-www-form-urlencoded");
    add_forwarded_for(gobj, jn_headers, output_data);
    json_t *jn_data = json_pack("{s:s, s:s}",
        "refresh_token", rt,
        "client_id",     client_id
    );
    if(!empty_string(cs)) {
        json_object_set_new(jn_data, "client_secret", json_string(cs));
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj,
            "👤BFF get_logout_from_idp: resource=%s rt_len=%zu",
            resource, strlen(rt)
        );
    }
    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        json_t *jn_redact = redact_for_trace(jn_data);
        gobj_trace_json(gobj, jn_redact, "👤BFF ⏩ IdP logout data (redacted)");
        JSON_DECREF(jn_redact)
    }

    json_t *query = json_pack("{s:s, s:s, s:s, s:o, s:o}",
        "method",   "POST",
        "resource", resource,
        "query",    "",
        "headers",  jn_headers,
        "data",     jn_data
    );
    gobj_send_event(priv->cur->gobj_idprovider, EV_SEND_MESSAGE, query, gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  The headers of an answer that ends a session in the browser: the CORS
 *  ones and both cookies cleared (Max-Age=0). Returns a gbmem string the
 *  caller frees. `request_host` / `host_name_len` as in
 *  effective_cookie_domain().
 ***************************************************************************/
PRIVATE char *build_logout_headers(
    hgobj gobj,
    const char *cors_hdrs,
    const char *request_host,
    size_t host_name_len)
{
    const char *cookie_domain = effective_cookie_domain(
        gobj, gobj_read_str_attr(gobj, "cookie_domain"), request_host, host_name_len);
    char *at_clear = make_clear_cookie(gobj, COOKIE_NAME_AT, cookie_domain);
    char *rt_clear = make_clear_cookie(gobj, COOKIE_NAME_RT, cookie_domain);
    if(!at_clear) {
        at_clear = gbmem_strdup("");    /* Error already logged (unreachable: "" value) */
    }
    if(!rt_clear) {
        rt_clear = gbmem_strdup("");    /* Error already logged (unreachable: "" value) */
    }
    char *at_others = make_clear_other_variants(gobj, COOKIE_NAME_AT,
        cookie_domain, request_host, host_name_len);
    char *rt_others = make_clear_other_variants(gobj, COOKIE_NAME_RT,
        cookie_domain, request_host, host_name_len);

    size_t extra_len = strlen(cors_hdrs) + strlen(at_others) + strlen(rt_others) +
        strlen(at_clear) + strlen(rt_clear) + 4;
    char *extra = gbmem_malloc(extra_len);
    snprintf(extra, extra_len, "%s%s%s%s%s",
        cors_hdrs, at_others, rt_others, at_clear, rt_clear);
    GBMEM_FREE(at_others)
    GBMEM_FREE(rt_others)
    GBMEM_FREE(at_clear)
    GBMEM_FREE(rt_clear)
    return extra;
}

/***************************************************************************
 *  The error answer of a request that was not served, kept in `request`
 *  (the output_data of its task): a logout ends in the browser whatever
 *  failed, so its error clears the cookies too (the SPA reads the error:
 *  the session may still be open at the IdP).
 ***************************************************************************/
PRIVATE void answer_request_failed(hgobj gobj, hgobj browser, json_t *request,
    int status_code, const char *error_code, const char *error_msg)
{
    login_not_judged(gobj, request);

    char cors_hdrs[1024];
    build_cors_headers(gobj, kw_get_str(gobj, request, "_origin", "", 0),
        cors_hdrs, sizeof(cors_hdrs), FALSE);

    if(kw_get_int(gobj, request, "_action", BFF_CALLBACK, 0) != BFF_LOGOUT) {
        send_error_response(gobj, browser, status_code, status_str(status_code),
            error_code, error_msg, cors_hdrs);
        return;
    }
    char *extra = build_logout_headers(gobj, cors_hdrs,
        kw_get_str(gobj, request, "_host", "", 0),
        (size_t)kw_get_int(gobj, request, "_host_name_len", 0, 0)
    );
    send_error_response(gobj, browser, status_code, status_str(status_code),
        error_code, error_msg, extra);
    GBMEM_FREE(extra)
}

/***************************************************************************
 *  The end of a logout in the browser: both cookies cleared (Max-Age=0)
 *  and { "success": true }. `request_host` / `host_name_len` as in
 *  effective_cookie_domain().
 ***************************************************************************/
PRIVATE void send_logout_success_to_browser(
    hgobj gobj,
    hgobj browser,
    const char *cors_hdrs,
    const char *request_host,
    size_t host_name_len)
{
    char *extra = build_logout_headers(gobj, cors_hdrs, request_host, host_name_len);

    json_t *jn_resp = json_pack("{s:b}", "success", 1);
    send_json_response(gobj, browser, 200, status_str(200), jn_resp, extra);
    JSON_DECREF(jn_resp)
    GBMEM_FREE(extra)

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "👤BFF ⏩ browser: logout status=200");
    }
}

/***************************************************************************
 *  A logout with no refresh_token cookie: nothing to end at the IdP.
 *    - no access_token cookie either: 200 success with NO Set-Cookie, there
 *      is nothing to end (a cross-site request carries no cookie);
 *    - the access_token cookie: the Origin of the SPA
 *      (request_origin_allowed()), else 403 origin_not_allowed; then both
 *      cookies are cleared, 200 success.
 ***************************************************************************/
PRIVATE void answer_logout_without_refresh_token(
    hgobj gobj,
    hgobj browser,
    const char *cors_hdrs,
    const char *cookie_hdr,
    const char *origin,
    const char *request_host,
    size_t host_name_len)
{
    size_t at_len = 0;
    if(!find_cookie(cookie_hdr, COOKIE_NAME_AT, &at_len) || at_len == 0) {
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj, "👤BFF /auth/logout: no cookie, nothing to end");
        }
        json_t *jn_resp = json_pack("{s:b}", "success", 1);
        send_json_response(gobj, browser, 200, status_str(200), jn_resp, cors_hdrs);
        JSON_DECREF(jn_resp)
        return;
    }

    char why[512];
    if(!request_origin_allowed(gobj, "/auth/logout", origin, request_host, why, sizeof(why))) {
        send_error_response(gobj, browser, 403, status_str(403),
            "origin_not_allowed", why, cors_hdrs);
        return;
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "👤BFF /auth/logout: no refresh_token cookie, no IdP call");
    }
    send_logout_success_to_browser(gobj, browser, cors_hdrs, request_host, host_name_len);
}

/***************************************************************************
 *  Result of IdP logout.
 ***************************************************************************/
PRIVATE json_t *send_logout_to_browser(
    hgobj gobj,
    const char *lmethod,
    json_t *kw,
    hgobj src_task
)
{
    json_t *output_data = gobj_read_json_attr(src_task, "output_data");
    hgobj browser_src   = gobj_bottom_gobj(gobj);
    const char *origin  = kw_get_str(gobj, output_data, "_origin", "", 0);

    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);

    {
        /*
         *  IdP returns 204 No Content on a successful logout
         *  (RFC 6749 / OIDC RP-Initiated Logout), not 200.  Count any
         *  2xx response as success so the idp_ok / idp_errors counters
         *  reflect real IdP behaviour.
         */
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        if(status >= 200 && status < 300) {
            priv->st_idp_ok++;
        } else {
            priv->st_idp_errors++;
        }
        if(status > 0 && status < 500) {
            mark_idp_up(gobj, priv->cur);
        }
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "👤BFF ⏪ IdP logout: status=%d", status);
    }
    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        json_t *jn_full_body = kw_get_dict(gobj, kw, "body", NULL, 0);
        if(jn_full_body) {
            json_t *jn_redact = redact_for_trace(jn_full_body);
            gobj_trace_json(gobj, jn_redact, "👤BFF ⏪ IdP logout body (redacted)");
            JSON_DECREF(jn_redact)
        }
    }

    /*
     *  Same browser-generation gate as send_token_to_browser.  Drops
     *  the reply if the connection we were logging out of has been
     *  closed or replaced.  Stats already reflect IdP's reply;
     *  only the forward to the wrong socket is skipped.
     */
    {
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        if(!priv->task_valid) {
            priv->st_responses_dropped++;
            if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
                gobj_trace_msg(gobj,
                    "👤BFF browser gone — dropping logout reply: status=%d",
                    status
                );
            }
            KW_DECREF(kw)
            CONTINUE_TASK()
        }
    }

    char cors_hdrs[1024];
    build_cors_headers(gobj, origin, cors_hdrs, sizeof(cors_hdrs), FALSE);

    /*
     *  The logout ends in the browser whatever the IdP answered (its
     *  session there ends by its own timeout): an answer refused and a
     *  5xx are said (a 4xx is the session already gone there), and the
     *  cookies are cleared all the same
     */
    char refused[160];
    if(idp_response_refused(gobj, kw, refused, sizeof(refused))) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF IdP answer to a logout refused, the cookies are cleared",
            "refused",      "%s", refused,
            NULL
        );
    } else if(status >= 500) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "👤BFF IdP failed a logout, the cookies are cleared",
            "status",       "%d", status,
            NULL
        );
    }

    if(browser_src) {
        send_logout_success_to_browser(gobj, browser_src, cors_hdrs,
            kw_get_str(gobj, output_data, "_host", "", 0),
            (size_t)kw_get_int(gobj, output_data, "_host_name_len", 0, 0)
        );
    }

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  OIDC discovery: GET <issuer>/.well-known/openid-configuration.
 *  Action job of the discovery task fired in mt_start.
 *
 *  A GET goes again when the connection is cut before its answer, but
 *  twice at most: an IdP that always cuts is not asked again on every new
 *  connection while the browsers behind it wait.
 ***************************************************************************/
PRIVATE json_t *discover_oidc(
    hgobj gobj,
    const char *lmethod,
    json_t *kw,
    hgobj src_task
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *output_data = gobj_read_json_attr(src_task, "output_data");
    int sends = (int)kw_get_int(gobj, output_data, "_sends", 0, 0);
    if(sends >= BFF_DISCOVERY_SENDS_MAX) {
        gobj_log_warning(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_PROTOCOL,
            "msg",      "%s", "👤BFF IdP closed the connection before answering the OIDC discovery",
            "sends",    "%d", sends,
            "issuer",   "%s", priv->cur->issuer,
            NULL
        );
        KW_DECREF(kw)
        STOP_TASK()
    }
    json_object_set_new(output_data, "_sends", json_integer(sends + 1));

    char ep_schema[32], ep_host[256], ep_port[16], ep_path[1024];
    if(parse_url(gobj,
            priv->cur->issuer,
            ep_schema, sizeof(ep_schema),
            ep_host,   sizeof(ep_host),
            ep_port,   sizeof(ep_port),
            ep_path,   sizeof(ep_path),
            NULL, 0,
            FALSE) < 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_PROTOCOL,
            "msg",      "%s", "👤BFF discovery: invalid issuer URL",
            "issuer",   "%s", priv->cur->issuer,
            NULL
        );
        KW_DECREF(kw)
        STOP_TASK()
    }

    char resource[PATH_MAX];
    if(!build_path(resource, sizeof(resource),
            ep_path, ".well-known", "openid-configuration", NULL)) {
        // Error already logged
        KW_DECREF(kw)
        STOP_TASK()
    }

    json_t *jn_headers = json_pack("{s:s}",
        "Accept", "application/json"
    );
    json_t *query = json_pack("{s:s, s:s, s:s, s:o, s:o}",
        "method",   "GET",
        "resource", resource,
        "query",    "",
        "headers",  jn_headers,
        "data",     json_object()
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "👤BFF ⏩ discovery: GET %s", resource);
    }

    gobj_send_event(priv->cur->gobj_idprovider, EV_SEND_MESSAGE, query, gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  OIDC discovery: parse response body, cache token_endpoint and
 *  end_session_endpoint, drain pending requests via process_next.
 ***************************************************************************/
PRIVATE json_t *save_oidc_discovery(
    hgobj gobj,
    const char *lmethod,
    json_t *kw,
    hgobj src_task
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);
    if(status != 200) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_PROTOCOL,
            "msg",      "%s", "👤BFF OIDC discovery failed",
            "status",   "%d", status,
            "issuer",   "%s", priv->cur->issuer,
            NULL
        );
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*
     *  What a discovery answers is data of a peer: bad data gives a WARNING,
     *  as the same answer does at a login. The ERROR of the failure, for
     *  whoever runs the BFF, is the 502 of each request it leaves unserved.
     */
    char refused[160];
    if(idp_response_refused(gobj, kw, refused, sizeof(refused))) {
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_PROTOCOL,
            "msg",              "%s", "👤BFF OIDC discovery failed: answer refused",
            "refused",          "%s", refused,
            "issuer",           "%s", priv->cur->issuer,
            NULL
        );
        KW_DECREF(kw)
        STOP_TASK()
    }

    json_t *jn_body = kw_get_dict(gobj, kw, "body", NULL, 0);
    const char *token_ep = peer_json_str(jn_body, "token_endpoint");
    const char *end_session_ep = peer_json_str(jn_body, "end_session_endpoint");

    if(empty_string(token_ep) || empty_string(end_session_ep)) {
        gobj_log_warning(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_PROTOCOL,
            "msg",                  "%s", "👤BFF OIDC discovery: missing required endpoints in response",
            "token_endpoint",       "%.256s", token_ep,
            "end_session_endpoint", "%.256s", end_session_ep,
            NULL
        );
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*
     *  Refused here, or each request would fail at its job: an endpoint is
     *  kept for the life of the BFF
     */
    if(!strstr(token_ep, "://") || !strstr(end_session_ep, "://") ||
            strlen(token_ep) >= sizeof(priv->cur->token_url) ||
            strlen(end_session_ep) >= sizeof(priv->cur->end_session_url)) {
        gobj_log_warning(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_PROTOCOL,
            "msg",                  "%s", "👤BFF OIDC discovery: an endpoint is not a URL",
            "token_endpoint",       "%.256s", token_ep,
            "end_session_endpoint", "%.256s", end_session_ep,
            NULL
        );
        KW_DECREF(kw)
        STOP_TASK()
    }

    snprintf(priv->cur->token_url, sizeof(priv->cur->token_url), "%s", token_ep);
    snprintf(priv->cur->end_session_url, sizeof(priv->cur->end_session_url), "%s", end_session_ep);
    priv->cur->discovery_done = TRUE;
    mark_idp_up(gobj, priv->cur);

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj,
            "👤BFF ⏪ discovery OK: token=%s end_session=%s",
            priv->cur->token_url, priv->cur->end_session_url);
    }

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  The time of the logout at the head of the queue: its own C_TIMER, armed
 *  once when its turn comes, because neither of the other two bounds it. A
 *  C_TASK times the end-session (idp_timeout_ms, longer than a SPA waits)
 *  from its first send, and the connect watchdog goes when the connection
 *  opens and starts again with the next one. What it waits for from there,
 *  the discovery included, comes under this time.
 ***************************************************************************/
PRIVATE void arm_logout_timeout(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    PENDING_AUTH *pa = dl_first(&priv->dl_pending);
    if(priv->logout_timer_armed || pa->action != BFF_LOGOUT) {
        return;
    }
    json_int_t timeout_ms = gobj_read_integer_attr(gobj, "idp_logout_timeout_ms");
    if(timeout_ms <= 0) {
        return;     /* explicitly disabled */
    }
    priv->logout_timer_armed = TRUE;
    set_timeout(priv->gobj_logout_timer, timeout_ms);
}

/***************************************************************************
 *  The logout has its answer, or nobody waits for it
 ***************************************************************************/
PRIVATE void clear_logout_timeout(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->logout_timer_armed = FALSE;
    clear_timeout(priv->gobj_logout_timer);
}

/***************************************************************************
 *  The outbound of an IdP: C_PROT_HTTP_CL over C_TCP, started on demand.
 *  `http_url` is the URL of the connection (only host/port matter; the
 *  path of each request is set per call via its `resource`). The first
 *  IdP keeps the name of the BFF's only one ("<bff>-idp"), the others are
 *  "<bff>-idp2", "<bff>-idp3"...
 ***************************************************************************/
PRIVATE void create_idp_outbound(hgobj gobj, IDP_SLOT *slot, const char *http_url)
{
    if(slot->idx == 0) {
        snprintf(slot->name, sizeof(slot->name), "%s-idp", gobj_name(gobj));
    } else {
        snprintf(slot->name, sizeof(slot->name), "%s-idp%d", gobj_name(gobj), slot->idx + 1);
    }

    /*
     *  One dict for every IdP: each C_TCP verifies its server against the
     *  host of its own url, and writes nothing in the dict
     */
    json_t *jn_crypto = json_incref(gobj_read_json_attr(gobj, "crypto"));
    if(!jn_crypto) {
        jn_crypto = json_object();  /* not a dict: json2item logged it */
    }

    slot->gobj_idprovider = gobj_create(
        slot->name,
        C_PROT_HTTP_CL,
        json_pack("{s:s, s:i}",
            "url", http_url,
            "max_body_size", BFF_IDP_BODY_MAX
        ),
        gobj
    );
    gobj_unsubscribe_event(slot->gobj_idprovider, NULL, NULL, gobj);
    gobj_subscribe_event(slot->gobj_idprovider, EV_ON_OPEN, NULL, gobj);
    gobj_subscribe_event(slot->gobj_idprovider, EV_ON_CLOSE, NULL, gobj);
    gobj_set_manual_start(slot->gobj_idprovider, TRUE);

    gobj_set_bottom_gobj(
        slot->gobj_idprovider,
        gobj_create_pure_child(
            slot->name,
            C_TCP,
            json_pack("{s:s, s:o, s:i, s:i}",
                "url", http_url,
                "crypto", jn_crypto,
                /*
                 *  Fast first retry (100 ms) for a transient IdP blip, but
                 *  back off exponentially up to 30 s so a persistent failure
                 *  (e.g. an IdP cert that won't verify) does not flood the
                 *  log at the base cadence.
                 */
                "timeout_between_connections", 100,
                "timeout_between_connections_max", 30000
            ),
            slot->gobj_idprovider
        )
    );
}

/***************************************************************************
 *  The slot of an issuer, -1 if none. An issuer is compared without the
 *  '/' at its end: the config writes it, Keycloak's `iss` does not.
 ***************************************************************************/
PRIVATE int find_idp_by_issuer(hgobj gobj, const char *issuer)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(issuer)) {
        return -1;
    }
    size_t len = strlen(issuer);
    while(len > 0 && issuer[len-1] == '/') {
        len--;
    }
    for(int i = 0; i < priv->n_idps; i++) {
        const char *own = priv->idps[i].issuer;
        size_t own_len = strlen(own);
        while(own_len > 0 && own[own_len-1] == '/') {
            own_len--;
        }
        if(own_len == len && own_len > 0 && strncmp(own, issuer, len) == 0) {
            return i;
        }
    }
    return -1;
}

/***************************************************************************
 *  The slot of the IdP that issued a refresh_token: the `iss` of its
 *  payload, a JWT (Keycloak's refresh_token is one). Only to choose where
 *  the token goes: its signature is not checked, the IdP checks it, and a
 *  token whose `iss` was changed goes to an IdP that refuses it.
 *  With one IdP it is not read. A token that is not a JWT, or whose
 *  issuer is none of `issuers`, goes to the first (a WARNING, once per
 *  process).
 ***************************************************************************/
PRIVATE int idp_of_refresh_token(hgobj gobj, const char *token)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->n_idps <= 1) {
        return 0;
    }

    char iss[256] = "";
    const char *p1 = strchr(token, '.');
    const char *p2 = p1? strchr(p1 + 1, '.') : NULL;
    size_t len = (p1 && p2)? (size_t)(p2 - p1 - 1) : 0;
    char b64[BFF_TOKEN_MAX + 4];
    if(len > 0 && len % 4 != 1 && len < sizeof(b64) - 4) {
        /*
         *  base64url to base64: the decoder knows only the second
         */
        size_t n = 0;
        for(const char *c = p1 + 1; c < p2; c++) {
            b64[n++] = (*c == '-')? '+' : (*c == '_')? '/' : *c;
        }
        while(n % 4) {
            b64[n++] = '=';
        }
        b64[n] = '\0';

        gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, b64, n);
        if(gbuf) {
            json_t *jn_payload = gbuf2json_from_peer(gobj, gbuf, gobj_bottom_gobj(gobj));
            if(jn_payload) {
                snprintf(iss, sizeof(iss), "%s", peer_json_str(jn_payload, "iss"));
                JSON_DECREF(jn_payload)
            }
        }
    }

    int idx = find_idp_by_issuer(gobj, iss);
    if(idx < 0) {
        if(!unknown_issuer_said) {
            unknown_issuer_said = TRUE;
            gobj_log_warning(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset",   "%s", MSGSET_PROTOCOL,
                "msg",      "%s", "👤BFF a refresh_token of no issuer of 'issuers' "
                                  "(or not a JWT): it goes to the first; said once",
                "iss",      "%.128s", iss,
                NULL
            );
        }
        return 0;
    }
    return idx;
}

/***************************************************************************
 *  Can a login whose IdP `idx` failed go to another one: one it has not
 *  tried (`_tried`, a bit mask of slots)
 ***************************************************************************/
PRIVATE BOOL login_can_fail_over(hgobj gobj, json_t *request, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(kw_get_int(gobj, request, "_action", BFF_CALLBACK, 0) != BFF_LOGIN) {
        return FALSE;
    }
    json_int_t tried = kw_get_int(gobj, request, "_tried", 0, 0);
    for(int i = 0; i < priv->n_idps; i++) {
        if(i != idx && !(tried & (1 << i))) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Has a login whose IdP is `idx` another one to go to that is up (or
 *  whose idp_down_retry_ms has passed): one it has not tried
 ***************************************************************************/
PRIVATE BOOL login_has_idp_up_to_go(hgobj gobj, json_t *request, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t tried = kw_get_int(gobj, request, "_tried", 0, 0);
    for(int i = 0; i < priv->n_idps; i++) {
        IDP_SLOT *slot = &priv->idps[i];
        if(i != idx && !(tried & (1 << i)) &&
                (!slot->down || test_msectimer(slot->down_retry))) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The IdP of a login: the first it has not tried that is up, or whose
 *  idp_down_retry_ms has passed; when all of them are down, the first it
 *  has not tried (a down IdP may be back). -1: it tried them all.
 ***************************************************************************/
PRIVATE int idp_for_login(hgobj gobj, json_t *request)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t tried = kw_get_int(gobj, request, "_tried", 0, 0);
    for(int i = 0; i < priv->n_idps; i++) {
        IDP_SLOT *slot = &priv->idps[i];
        if(!(tried & (1 << i)) && (!slot->down || test_msectimer(slot->down_retry))) {
            return i;
        }
    }
    for(int i = 0; i < priv->n_idps; i++) {
        if(!(tried & (1 << i))) {
            return i;
        }
    }
    return -1;
}

/***************************************************************************
 *  An IdP failed: the logins skip it for idp_down_retry_ms. Said once, on
 *  the transition, and only with more than one IdP: with one there is
 *  nowhere else to go, and the failure itself is said where it happened.
 ***************************************************************************/
PRIVATE void mark_idp_down(hgobj gobj, IDP_SLOT *slot, BOOL by_connect, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t retry_ms = gobj_read_integer_attr(gobj, "idp_down_retry_ms");
    if(retry_ms <= 0) {
        retry_ms = 60000;
    }
    slot->down_retry = start_msectimer((uint64_t)retry_ms);
    slot->down_by_connect = by_connect;
    if(slot->down) {
        return;
    }
    slot->down = TRUE;
    slot->down_since = time(NULL);
    snprintf(slot->down_cause, sizeof(slot->down_cause), "%s", cause);

    if(priv->n_idps > 1) {
        gobj_log_warning(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_PROTOCOL,
            "msg",      "%s", "👤BFF IdP down, the logins go to the next IdP",
            "issuer",   "%s", slot->issuer,
            "cause",    "%s", cause,
            NULL
        );
    }
}

/***************************************************************************
 *  An IdP answered, or could be reached again after it could not
 ***************************************************************************/
PRIVATE void mark_idp_up(hgobj gobj, IDP_SLOT *slot)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!slot->down) {
        return;
    }
    slot->down = FALSE;
    slot->down_by_connect = FALSE;
    if(priv->n_idps > 1) {
        gobj_log_info(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_PROTOCOL,
            "msg",      "%s", "👤BFF IdP up again",
            "issuer",   "%s", slot->issuer,
            "down_s",   "%d", (int)(time(NULL) - slot->down_since),
            NULL
        );
    }
}

/***************************************************************************
 *  The slot whose outbound is `src`, NULL if none
 ***************************************************************************/
PRIVATE IDP_SLOT *idp_of_outbound(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < priv->n_idps; i++) {
        if(priv->idps[i].gobj_idprovider == src) {
            return &priv->idps[i];
        }
    }
    return NULL;
}

/***************************************************************************
 *  A login its IdP did not take goes back to the head of the queue, for
 *  the next IdP: it was at the head when it was taken, and the answers of
 *  the requests behind it wait for its own. Takes a copy of `request`.
 ***************************************************************************/
PRIVATE void requeue_login_for_next_idp(hgobj gobj, json_t *request)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    PENDING_AUTH *entry = GBMEM_MALLOC(sizeof(*entry));
    if(!entry) {
        // Error already logged
        answer_request_failed(gobj, gobj_bottom_gobj(gobj), request, 500,
            "internal_error", "Cannot keep the request for the IdP");
        return;
    }
    json_t *jn_request = json_deep_copy(request);
    int idx = (int)kw_get_int(gobj, jn_request, "_idp", 0, 0);
    json_int_t tried = kw_get_int(gobj, jn_request, "_tried", 0, 0);
    json_object_set_new(jn_request, "_tried", json_integer(tried | (1 << idx)));
    json_object_del(jn_request, "_idp");
    json_object_del(jn_request, "_sent");
    json_object_del(jn_request, "_failover");

    entry->action = BFF_LOGIN;
    entry->jn_request = jn_request;
    entry->answer = NULL;
    dl_insert(&priv->dl_pending, entry);
    priv->st_idp_failovers++;

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "👤BFF login passed to the next IdP: failed=%s",
            priv->idps[idx].issuer);
    }
}

/***************************************************************************
 *  Start processing the next pending auth request.
 ***************************************************************************/
PRIVATE void process_next(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->processing) {
        return;
    }
    send_answers_in_turn(gobj);
    if(dl_size(&priv->dl_pending) == 0) {
        return;
    }
    arm_logout_timeout(gobj);
    if(priv->n_idps == 0) {
        /*
         *  No IdP configured (the ERROR of mt_create): nothing will serve
         *  the queue, so it is answered now, a logout with its cookies
         *  cleared
         */
        clear_logout_timeout(gobj);
        flush_pending_with_error(gobj,
            500, "auth_config_error", "Authentication configuration error: no IdP configured");
        return;
    }
    if(priv->gobj_discovery_task) {
        /*
         *  The discovery of an IdP is in flight (`cur` is its IdP): the
         *  head waits for it, and is routed when it ends
         */
        return;
    }

    /*
     *  The IdP of the request at the head: a refresh and a logout carry
     *  the one of their session (read_request), a login is given one here
     *  and keeps it while it waits for its discovery.
     */
    json_t *head_request = ((PENDING_AUTH *)dl_first(&priv->dl_pending))->jn_request;
    int idx = (int)kw_get_int(gobj, head_request, "_idp", -1, 0);
    if(idx < 0) {
        idx = idp_for_login(gobj, head_request);
        if(idx < 0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset",   "%s", MSGSET_INTERNAL,
                "msg",      "%s", "👤BFF a login has tried every IdP, and is still queued",
                NULL
            );
            idx = 0;
        }
        json_object_set_new(head_request, "_idp", json_integer(idx));
    }
    if(idx >= priv->n_idps) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "👤BFF a request bound to an IdP that does not exist, sent to the first",
            "idp",      "%d", idx,
            NULL
        );
        idx = 0;
    }
    priv->cur = &priv->idps[idx];
    priv->can_fail_over = login_can_fail_over(gobj, head_request, idx);
    priv->answer_can_fail_over = FALSE;

    if(!priv->cur->discovery_done) {
        /*
         *  OIDC endpoints not yet resolved.  Keep the request queued and
         *  make sure a discovery task is actually running: the one fired
         *  from mt_start may have FAILED — the classic case is a machine
         *  reboot, where the yuno starts before the network is usable and
         *  the IdP is unreachable for a few seconds.
         *
         *  Before this retry, that first failure was terminal: nothing
         *  re-armed discovery, so `discovery_done` stayed FALSE forever
         *  and every later request queued here and was NEVER answered —
         *  the browser just hung with no error anywhere.
         *
         *  process_next runs on every new request, so the retry rides on
         *  the next login attempt instead of on a background timer.
         */
        start_oidc_discovery(gobj);
        return;
    }

    PENDING_AUTH *pa = dequeue(gobj);
    if(!pa) {
        return;
    }

    priv->processing = TRUE;
    priv->task_valid = TRUE;

    const char *target_url =
        (pa->action == BFF_LOGOUT) ? priv->cur->end_session_url : priv->cur->token_url;

    priv->st_idp_calls++;

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj,
            "👤BFF ⏩ IdP: action=%s url=%s queue_after=%d",
            action_name(pa->action), target_url, (int)dl_size(&priv->dl_pending)
        );
    }

    /*
     *  The task output_data is the request. The browser-identity gate is
     *  a BOOL on priv (task_valid) rather than a per-request generation,
     *  because the queue is flushed on browser disconnect — so at most
     *  one task is in flight and its validity is binary.
     */
    json_t *kw_output = pa->jn_request;
    pa->jn_request = NULL;
    bff_action_t action = pa->action;
    free_pending(pa);

    /*
     *  Timeout for the IdP round-trip, applied at two levels because one
     *  is not enough. C_TASK's exec_timeout covers the ACTION: when the
     *  IdP is connected but doesn't reply, C_TASK publishes EV_END_TASK
     *  with result=-2 and ac_end_task turns that into a 504. It does NOT
     *  cover waiting to CONNECT — see the watchdog armed below.
     */
    json_int_t idp_timeout_ms = gobj_read_integer_attr(gobj, "idp_timeout_ms");
    if(idp_timeout_ms <= 0) {
        idp_timeout_ms = 30000;
    }

    /*
     *  A login waits less for the answer when another IdP that is up can
     *  take it: an IdP that died with the connection open is only silent
     */
    if(action == BFF_LOGIN && priv->can_fail_over &&
            login_has_idp_up_to_go(gobj, kw_output, priv->cur->idx)) {
        json_int_t answer_ms = gobj_read_integer_attr(gobj, "idp_failover_response_ms");
        if(answer_ms > 0 && answer_ms < idp_timeout_ms) {
            idp_timeout_ms = answer_ms;
            priv->answer_can_fail_over = TRUE;
        }
    }

    /*
     *  Single-job task: the handler returns CONTINUE_TASK on the happy
     *  path and C_TASK ends naturally with result=0 when the list is
     *  exhausted.  STOP_TASK (→ result=-1) is used only by result_*
     *  after already sending a 4xx/5xx to the browser.  No "terminator"
     *  dummy action is needed.
     */
    json_t *kw_task;
    if(action == BFF_CALLBACK || action == BFF_LOGIN || action == BFF_REFRESH) {
        kw_task = json_pack(
            "{s:o, s:o, s:o, s:["
                "{s:s, s:s, s:I}"
            "]}",
            "gobj_jobs",    json_integer((json_int_t)(uintptr_t)gobj),
            "gobj_results", json_integer((json_int_t)(uintptr_t)priv->cur->gobj_idprovider),
            "output_data",  kw_output,
            "jobs",
                "exec_action",  "get_token_from_idp",
                "exec_result",  "send_token_to_browser",
                "exec_timeout", idp_timeout_ms
        );
    } else {
        /* BFF_LOGOUT */
        kw_task = json_pack(
            "{s:o, s:o, s:o, s:["
                "{s:s, s:s, s:I}"
            "]}",
            "gobj_jobs",    json_integer((json_int_t)(uintptr_t)gobj),
            "gobj_results", json_integer((json_int_t)(uintptr_t)priv->cur->gobj_idprovider),
            "output_data",  kw_output,
            "jobs",
                "exec_action",  "get_logout_from_idp",
                "exec_result",  "send_logout_to_browser",
                "exec_timeout", idp_timeout_ms
        );
    }

    if(priv->gobj_task) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gobj_task already set",
            NULL
        );
    }
    priv->gobj_task = gobj_create(priv->cur->name, C_TASK, kw_task, gobj);
    gobj_subscribe_event(priv->gobj_task, EV_END_TASK, NULL, gobj);
    gobj_set_volatil(priv->gobj_task, TRUE);

    gobj_start(priv->gobj_task);
    if(!priv->gobj_task) {
        return;     // the browser went inside the job of the task: ac_on_close() left it
    }
    if(!gobj_is_running(priv->cur->gobj_idprovider)) {
        gobj_start(priv->cur->gobj_idprovider);
    }

    /*
     *  Watchdog over the CONNECT gap only; see ac_timeout.
     */
    arm_connect_watchdog(gobj);
}



                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Connection from browser or IdProvider.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gclass_name_t gclass_src_name = gobj_gclass_name(src);
    if(gclass_src_name == C_PROT_HTTP_CL) {
        /*
         *  Connection from IdProvider.
         *
         *  The connect gap is over, so the watchdog hands the deadline to
         *  C_TASK: execute_action runs now and arms its own exec_timeout.
         *  Keeping ours armed would double-time the same round-trip and
         *  report a reachable-but-silent IdP as unreachable. Only the
         *  connection of the IdP in flight: another one that opens (a down
         *  IdP reconnecting by itself) has no task to time.
         *
         *  An IdP that could not be reached is up again when it connects.
         */
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        if(src == priv->cur->gobj_idprovider) {
            clear_timeout(priv->gobj_timer);
        }
        IDP_SLOT *slot = idp_of_outbound(gobj, src);
        if(slot && slot->down && slot->down_by_connect) {
            mark_idp_up(gobj, slot);
        }

    } else if(gclass_src_name == C_PROT_HTTP_SR) {
        /*
         *  Connection from browser
         */
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj,
                "👤BFF connection OPEN from %s",
                gobj_short_name(src)
            );
        }
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "What merde is message from?",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Browser HTTP connection closed (before we could respond, or after).
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gclass_name_t gclass_src_name = gobj_gclass_name(src);
    if(gclass_src_name == C_PROT_HTTP_CL) {
        /*
         *  Disconnection from IdProvider.
         *  If the browser is no longer on the wire, tear down the
         *  outbound chain so the TCP/HTTP stack doesn't linger.
         *  Guard with gobj_is_running: during yuno teardown the IdP
         *  close event races with the top-down stop, and by the time
         *  ac_on_close fires the idprovider may already be stopping.
         */
        if(!gobj_read_bool_attr(gobj_bottom_gobj(gobj), "connected") &&
                gobj_is_running(src)) {
            gobj_stop(src);
        }

    } else if(gclass_src_name == C_PROT_HTTP_SR) {
        /*
         *  Disconnection from browser.
         *
         *  Flush every queued request: a new browser reconnecting on
         *  this BFF instance (persistent_channels=true) is almost
         *  certainly a different user and should not inherit pending
         *  work from the previous session.
         *
         *  If a task is in flight, invalidate it and tear down the
         *  outbound IdP chain so:
         *    - the upstream server observes the close
         *    - any reply already in flight can't reach us after the
         *      TCP is down
         *    - the C_TASK will eventually time out (result=-2); the
         *      task_valid=FALSE gate keeps ac_end_task from replying
         *      504 to a socket that no longer belongs to this request.
         */
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj,
                "👤BFF connection CLOSE from %s (q_count=%d processing=%d)",
                gobj_short_name(src),
                (int)dl_size(&priv->dl_pending), priv->processing
            );
        }

        dl_flush(&priv->dl_pending, free_pending);
        priv->q_answers = 0;
        clear_logout_timeout(gobj);

        if(priv->processing) {
            priv->task_valid = FALSE;

            /*
             *  Close the upstream so the IdP observes the abandon and
             *  cancels its pending slot.
             */
            if(gobj_is_running(priv->cur->gobj_idprovider)) {
                gobj_stop(priv->cur->gobj_idprovider);
            }

            /*
             *  End the in-flight task synchronously.  Otherwise its
             *  exec_timeout (idp_timeout_ms, seconds) would keep
             *  processing=TRUE and block any request from the next
             *  browser for the full timeout window.  Stopped, a task
             *  publishes no end (an end already decided included), and
             *  nothing destroys it but its owner.
             *
             *  Destroyed in the next turn: the close can come inside the
             *  task, when its answer to the browser is what fails to be
             *  written, and the task goes on after it (up to 7.44.5 with
             *  its memory freed).
             */
            if(priv->gobj_task) {
                hgobj task = priv->gobj_task;
                priv->gobj_task = NULL;
                priv->processing = FALSE;
                if(gobj_is_running(task)) {
                    gobj_stop(task);
                }
                if(gobj_post_event(gobj, EV_DESTROY_LEFT_TASKS, 0, gobj) < 0) {
                    // Error already logged: the task stays, destroyed with this gobj
                }
            }
        }

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "What merde is message from?",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Incoming HTTP request from browser.
 *  kw: { url, request_method, headers (json), body (json) }
 *  Its answer leaves after the answers of the requests before it (see
 *  send_json_response).
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->answer_in_turn = priv->processing || dl_size(&priv->dl_pending) > 0;
    int ret = read_request(gobj, kw, src);
    priv->answer_in_turn = FALSE;

    process_next(gobj);
    return ret;
}

/***************************************************************************
 *  A request of the browser: answered here, or queued for the IdP.
 *  kw: { url, request_method, headers (json), body (json) }
 ***************************************************************************/
PRIVATE int read_request(hgobj gobj, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gclass_name_t gclass_src_name = gobj_gclass_name(src);
    if(gclass_src_name == C_PROT_HTTP_SR) {
        /*
         *  message from browser
         */
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "What merde is message from?",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    int method = (int)kw_get_int(gobj, kw, "request_method", 0, 0);
    const char *url    = kw_get_str(gobj, kw, "url", "", 0);
    json_t *jn_headers = kw_get_dict(gobj, kw, "headers", NULL, 0);
    json_t *jn_body    = kw_get_dict(gobj, kw, "body",    NULL, 0);

    const char *origin = jn_headers ?
        kw_get_str(gobj, jn_headers, "ORIGIN", "", 0) : "";
    const char *cookie_hdr = jn_headers ?
        kw_get_str(gobj, jn_headers, "COOKIE", "", 0) : "";
    const char *host_hdr = jn_headers ?
        kw_get_str(gobj, jn_headers, "HOST", "", 0) : "";

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj,
            "👤BFF request: method=%d url=%s host=%s origin=%s from=%s",
            method, url, host_hdr, origin, gobj_short_name(src)
        );
    }
    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        if(jn_headers) {
            json_t *jn_redact = redact_for_trace(jn_headers);
            gobj_trace_json(gobj, jn_redact, "👤BFF request headers");
            JSON_DECREF(jn_redact)
        }
        if(jn_body) {
            json_t *jn_redact = redact_for_trace(jn_body);
            gobj_trace_json(gobj, jn_redact, "👤BFF request body (redacted)");
            JSON_DECREF(jn_redact)
        }
    }

    /* Build CORS headers for response */
    char cors_hdrs[1024];
    build_cors_headers(gobj, origin, cors_hdrs, sizeof(cors_hdrs), FALSE);

    /* ---- OPTIONS preflight ---- */
    if(method == HTTP_OPTIONS) {
        char preflight_hdrs[2048];
        build_cors_headers(gobj, origin, preflight_hdrs,
            sizeof(preflight_hdrs), TRUE);
        json_t *jn_empty = json_object();
        send_json_response(gobj, src, 204, "204 No Content", jn_empty, preflight_hdrs);
        JSON_DECREF(jn_empty)
        KW_DECREF(kw)
        return 0;
    }

    /* ---- POST only from here ---- */
    if(method != HTTP_POST) {
        send_error_response(gobj, src, 405, "405 Method Not Allowed",
            "method_not_allowed", "Only POST is allowed", cors_hdrs);
        KW_DECREF(kw)
        return 0;
    }

    /*
     *  The request for the IdP is the output_data of its task: the values
     *  of the browser are kept whole, as json, and form-urlencoded into the
     *  form to the IdP by C_PROT_HTTP_CL
     */
    PENDING_AUTH pa;
    memset(&pa, 0, sizeof(pa));
    size_t host_name_len = strcspn(host_hdr, ":");
    char why[512];
    char client_address[INET6_ADDRSTRLEN];
    get_browser_address(gobj, src, jn_headers, client_address, sizeof(client_address));

    if(strcmp(url, "/auth/callback") == 0) {
        /* POST /auth/callback  { code, code_verifier, redirect_uri } */
        if(!request_origin_allowed(gobj, url, origin, host_hdr, why, sizeof(why))) {
            send_error_response(gobj, src, 403, status_str(403),
                "origin_not_allowed", why, cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        if(!jn_body) {
            send_error_response(gobj, src, 400, status_str(400),
                "missing_body", "Missing JSON body", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        const char *code    = peer_json_str(jn_body, "code");
        const char *cv      = peer_json_str(jn_body, "code_verifier");
        const char *ruri    = peer_json_str(jn_body, "redirect_uri");

        if(empty_string(code) || empty_string(cv) || empty_string(ruri)) {
            send_error_response(gobj, src, 400, status_str(400),
                "missing_params",
                "code, code_verifier, and redirect_uri are required", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }

        /*
         *  The BFF does not forward a redirect_uri that allowed_redirect_uri
         *  does not allow: an open redirect of the code (see
         *  redirect_uri_allowed()).
         */
        if(!redirect_uri_allowed(gobj_read_str_attr(gobj, "allowed_redirect_uri"), ruri)) {
            send_error_response(gobj, src, 400, status_str(400),
                "redirect_uri_not_allowed", "redirect_uri not allowed", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }

        pa.action = BFF_CALLBACK;
        pa.jn_request = json_pack("{s:s, s:s, s:s, s:i}",
            "_secret_code",             code,   /* a name that C_TASK masks in its traces */
            "_secret_code_verifier",    cv,
            "_redirect_uri",            ruri,
            "_idp",                     0   /* the first IdP: the SPA sent the browser to it */
        );
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            char quoted[160];
            quote_peer_text(quoted, sizeof(quoted), ruri);
            gobj_trace_msg(gobj,
                "👤BFF /auth/callback: code_len=%zu cv_len=%zu redirect_uri=%s",
                strlen(code), strlen(cv), quoted
            );
        }

    } else if(strcmp(url, "/auth/login") == 0) {
        /* POST /auth/login  { username, password } — Direct Access Grant (ROPC) */
        if(!request_origin_allowed(gobj, url, origin, host_hdr, why, sizeof(why))) {
            send_error_response(gobj, src, 403, status_str(403),
                "origin_not_allowed", why, cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        if(!jn_body) {
            send_error_response(gobj, src, 400, status_str(400),
                "missing_body", "Missing JSON body", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        const char *username = peer_json_str(jn_body, "username");
        const char *password = peer_json_str(jn_body, "password");

        if(empty_string(username) || empty_string(password)) {
            send_error_response(gobj, src, 400, status_str(400),
                "missing_params",
                "username and password are required", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }

        /*
         *  The brake (see the header): a pair (user, address) that waits is
         *  answered here, and the IdP is not asked
         */
        char brake_key[2*NAME_MAX + 2];
        login_failures_key(brake_key, sizeof(brake_key), client_address, username);
        json_int_t wait_s = login_waits(gobj, src, brake_key, username, client_address);
        if(wait_s > 0) {
            // Warning already logged: the first one of each wait, the rest counted
            priv->st_logins_braked++;
            char brake_hdrs[sizeof(cors_hdrs) + 64];
            snprintf(brake_hdrs, sizeof(brake_hdrs), "%sRetry-After: %lld\r\n",
                cors_hdrs, (long long)wait_s);
            send_error_response(gobj, src, 429, status_str(429),
                "auth_rate_limited",
                "Too many login attempts, please try again later", brake_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        json_int_t t_wait = login_taken(gobj, src, brake_key, username, client_address);

        pa.action = BFF_LOGIN;
        pa.jn_request = json_pack("{s:s, s:s, s:s, s:I}",
            "_username",    username,
            "_password",    password,
            "_brake_key",   brake_key,
            "_brake_t_wait", t_wait
        );
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            char quoted[160];
            quote_peer_text(quoted, sizeof(quoted), username);
            gobj_trace_msg(gobj,
                "👤BFF /auth/login: username=%s password=<%zu chars>",
                quoted, strlen(password)
            );
        }

    } else if(strcmp(url, "/auth/refresh") == 0) {
        /* POST /auth/refresh  (reads httpOnly cookie) */
        if(!request_origin_allowed(gobj, url, origin, host_hdr, why, sizeof(why))) {
            send_error_response(gobj, src, 403, status_str(403),
                "origin_not_allowed", why, cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        char rt[BFF_TOKEN_MAX];
        size_t rt_len = 0;
        token_cookie_t found = read_token_cookie(cookie_hdr, COOKIE_NAME_RT, rt, &rt_len);
        if(found == TOKEN_COOKIE_TOO_LARGE) {
            answer_token_cookie_too_large(gobj, src, COOKIE_NAME_RT, rt_len, cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        if(found == TOKEN_COOKIE_ABSENT) {
            send_error_response(gobj, src, 401, status_str(401),
                "missing_refresh_token",
                "Missing refresh_token cookie", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        pa.action = BFF_REFRESH;
        pa.jn_request = json_pack("{s:s, s:i}",
            "_refresh_token",   rt,
            "_idp",             idp_of_refresh_token(gobj, rt)
        );
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj, "👤BFF /auth/refresh: rt_len=%zu", strlen(rt));
        }

    } else if(strcmp(url, "/auth/logout") == 0) {
        /* POST /auth/logout  (reads httpOnly cookie; with none, answer_logout_without_refresh_token) */
        char rt[BFF_TOKEN_MAX];
        size_t rt_len = 0;
        token_cookie_t found = read_token_cookie(cookie_hdr, COOKIE_NAME_RT, rt, &rt_len);
        if(found == TOKEN_COOKIE_ABSENT) {
            answer_logout_without_refresh_token(gobj, src, cors_hdrs,
                cookie_hdr, origin, host_hdr, host_name_len);
            KW_DECREF(kw)
            return 0;
        }
        if(!request_origin_allowed(gobj, url, origin, host_hdr, why, sizeof(why))) {
            send_error_response(gobj, src, 403, status_str(403),
                "origin_not_allowed", why, cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        if(found == TOKEN_COOKIE_TOO_LARGE) {
            char *extra = build_logout_headers(gobj, cors_hdrs, host_hdr, host_name_len);
            answer_token_cookie_too_large(gobj, src, COOKIE_NAME_RT, rt_len, extra);
            GBMEM_FREE(extra)
            KW_DECREF(kw)
            return 0;
        }
        pa.action = BFF_LOGOUT;
        pa.jn_request = json_pack("{s:s, s:i}",
            "_refresh_token",   rt,
            "_idp",             idp_of_refresh_token(gobj, rt)
        );
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj, "👤BFF /auth/logout: rt_len=%zu", strlen(rt));
        }

    } else if(strcmp(url, "/auth/token") == 0) {
        /*
         *  POST /auth/token — return the access_token from the httpOnly
         *  cookie so the SPA can forward it in a C_IEVENT_CLI identity_card
         *  to a DIFFERENT backend host (multi-backend browsing).  Synchronous:
         *  no IdP round-trip, so it is answered inline here (like OPTIONS) and
         *  never enters the PENDING_AUTH queue.
         *
         *  Gated by `expose_access_token` (default false): a DELIBERATE,
         *  opt-in relaxation of the httpOnly-cookie rule.  When disabled the endpoint is invisible
         *  (404 unknown_endpoint), so a BFF that does not opt in keeps its
         *  tokens unreadable by JavaScript exactly as before.
         */
        if(!gobj_read_bool_attr(gobj, "expose_access_token")) {
            send_error_response(gobj, src, 404, "404 Not Found",
                "unknown_endpoint", "Unknown endpoint", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        /*
         *  Origin pinning (fail-closed).  The token is handed out ONLY to the
         *  exact SPA origin configured in `allowed_origin`.  CORS already stops
         *  a cross-origin browser from READING the response; this hard,
         *  server-side check additionally refuses to EMIT the token for
         *  anything but the pinned origin, and — critically — makes exposing
         *  the token IMPOSSIBLE unless an origin is pinned at all (a BFF that
         *  sets expose_access_token=true but leaves allowed_origin empty gets
         *  403, never the token).  A missing or mismatched Origin → 403.
         */
        const char *token_origin = gobj_read_str_attr(gobj, "allowed_origin");
        if(empty_string(token_origin)) {
            send_error_response(gobj, src, 403, status_str(403),
                "origin_not_allowed",
                "Origin not allowed for /auth/token: allowed_origin is not set, "
                "and the token is given only to it", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        if(!request_origin_allowed(gobj, url, origin, host_hdr, why, sizeof(why))) {
            send_error_response(gobj, src, 403, status_str(403),
                "origin_not_allowed", why, cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        char at[BFF_TOKEN_MAX];
        size_t at_len = 0;
        token_cookie_t found = read_token_cookie(cookie_hdr, COOKIE_NAME_AT, at, &at_len);
        if(found == TOKEN_COOKIE_TOO_LARGE) {
            answer_token_cookie_too_large(gobj, src, COOKIE_NAME_AT, at_len, cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        if(found == TOKEN_COOKIE_ABSENT) {
            send_error_response(gobj, src, 401, status_str(401),
                "missing_access_token",
                "Missing access_token cookie", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj, "👤BFF /auth/token: at_len=%zu", strlen(at));
        }
        json_t *jn_body = json_pack("{s:b, s:s}",
            "success",      1,
            "access_token", at
        );
        if(!jn_body) {
            send_error_response(gobj, src, 500, status_str(500),
                "internal_error",
                "Cannot build token response", cors_hdrs);
            KW_DECREF(kw)
            return 0;
        }
        send_json_response(gobj, src, 200, "200 OK", jn_body, cors_hdrs);
        JSON_DECREF(jn_body)
        KW_DECREF(kw)
        return 0;

    } else {
        send_error_response(gobj, src, 404, "404 Not Found",
            "unknown_endpoint", "Unknown endpoint", cors_hdrs);
        KW_DECREF(kw)
        return 0;
    }

    BOOL request_kept = pa.jn_request != NULL;
    if(!request_kept) {
        pa.jn_request = json_object();
    }
    json_object_set_new(pa.jn_request, "_action", json_integer((json_int_t)pa.action));
    json_object_set_new(pa.jn_request, "_origin", json_string(origin));
    json_object_set_new(pa.jn_request, "_host", json_string(host_hdr));
    json_object_set_new(pa.jn_request, "_host_name_len", json_integer((json_int_t)host_name_len));
    json_object_set_new(pa.jn_request, "_client_address", json_string(client_address));

    if(!request_kept) {
        answer_request_failed(gobj, src, pa.jn_request, 500,
            "internal_error", "Cannot keep the request for the IdP");
    } else if(enqueue(gobj, &pa) < 0) {
        answer_request_failed(gobj, src, pa.jn_request, 503,
            "server_busy", "Server busy, retry in a moment");
    }
    JSON_DECREF(pa.jn_request)

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Watchdog over the CONNECT gap of the task in flight (discovery or a
 *  browser request).
 *
 *  Covers the gap C_TASK's exec_timeout leaves open: that one is armed
 *  inside execute_action, and execute_action only runs once the channel
 *  is connected (c_task.c, mt_start). While the IdP is UNREACHABLE the
 *  task sits waiting for a connection that never arrives — unarmed and
 *  unbounded — so it never publishes EV_END_TASK and every browser
 *  request queues behind it forever, with nothing logged. That is what a
 *  machine reboot produces: the yuno starts before the network is usable.
 *
 *  Strictly the CONNECT gap: it is not armed when the outbound is already
 *  connected, and ac_on_open disarms it the moment it connects. From
 *  there the round-trip belongs to C_TASK's exec_timeout — timing it
 *  twice would report a reachable-but-silent IdP as unreachable.
 *
 *  Hence its OWN budget, `idp_connect_timeout_ms`, not `idp_timeout_ms`:
 *  the two bound different things, and an IdP that is merely slow to
 *  appear (the outbound still in its reconnect backoff) must not be
 *  failed at the round-trip deadline.
 *
 *  The task is failed through its OWN path (EV_TIMEOUT -> stop_task(-2))
 *  rather than torn down here, so the existing EV_END_TASK handling
 *  applies unchanged: 504 to the browser for a request, drain-with-502
 *  plus a re-armable discovery for discovery.
 *
 *  The time of a logout (arm_logout_timeout) ends here the same way, what
 *  the logout is waiting for: its task, or the discovery it waits behind.
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_logout_timer) {
        priv->logout_timer_armed = FALSE;   /* a one-shot, spent */
    }

    hgobj stuck = priv->gobj_discovery_task?
        priv->gobj_discovery_task:
        priv->gobj_task;

    if(!stuck) {
        /*
         *  The task answered just as the watchdog fired; ac_end_task
         *  already cleared it. Nothing to fail.
         */
        KW_DECREF(kw)
        return 0;
    }

    hgobj tcp = gobj_bottom_gobj(priv->cur->gobj_idprovider);

    /*
     *  Said by the end of the task (ac_end_task), which comes on the next
     *  turn: one ERROR for the failure, with what the watchdog saw.
     */
    priv->logout_timed_out = src == priv->gobj_logout_timer;
    priv->connect_timed_out = TRUE;
    priv->connect_was_connected = gobj_read_bool_attr(priv->cur->gobj_idprovider, "connected");
    priv->connect_tcp_state = tcp? gobj_current_state(tcp) : "?";
    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "👤BFF IdP unreachable, task watchdog fired: task=%s, tcp_state=%s",
            gobj_short_name(stuck), priv->connect_tcp_state
        );
    }

    /*
     *  Abort the connect that just burned its whole budget.
     *
     *  It is NOT stuck forever — the kernel always completes it, but a
     *  blackholed peer costs the full SYN retry ladder first
     *  (tcp_syn_retries=6 → ~127 s), and until that completion arrives
     *  the socket is busy, so no fresh attempt can start. Each attempt
     *  does re-resolve (yev_setup_connect_event calls getaddrinfo), so
     *  aborting is what lets the next one pick up a changed address
     *  instead of waiting out the ladder.
     *
     *  Only here, never at task start, where the connect may be fresh.
     */
    if(tcp && gobj_current_state(tcp) == ST_WAIT_CONNECTED) {
        gobj_send_event(tcp, EV_DROP, 0, gobj);
    }

    gobj_send_event(stuck, EV_TIMEOUT, 0, gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  IdP task completed — clean up, process next queued request.
 *
 *  EV_END_TASK kw shape (from c_task::stop_task):
 *      { result, last_job, input_data, output_data }
 *
 *  result semantics:
 *      0   normal end (no more jobs)
 *     -1   a result_X or action_X returned STOP_TASK; the handler
 *          already produced the browser response (200, 4xx, 502...)
 *     -2   a timeout fired — either C_TASK's exec_timeout (IdP connected
 *          but silent) or this gclass's watchdog (IdP never reachable,
 *          see ac_timeout) — and no result handler ran.  Convert into 504
 *          here so the browser unblocks and the operator gets a log.
 ***************************************************************************/
PRIVATE int ac_end_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Only the end of a task in flight: a task this gclass let go (the
     *  browser closed, the BFF stopped) is no longer one of them, and its
     *  end must not finish the request that took its place.
     */
    if(!src || (src != priv->gobj_discovery_task && src != priv->gobj_task)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "👤BFF EV_END_TASK of a task not in flight, ignored",
            "task",         "%s", src? gobj_short_name(src) : "",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    /*
     *  Discovery task ends separately from the auth tasks: it never
     *  has a browser waiting, moves no idp_* counter but idp_timeouts
     *  (an IdP timeout is one, whatever the task), and must drain the
     *  pending queue once the endpoints are cached.
     */
    clear_timeout(priv->gobj_timer);    /* the task answered within its budget */

    /*
     *  Who ended a task by timeout: the connect watchdog (the IdP could
     *  not be reached, ac_timeout), or C_TASK's exec_timeout (connected,
     *  and the IdP did not answer)
     */
    BOOL connect_timed_out = priv->connect_timed_out;
    BOOL was_connected = priv->connect_was_connected;
    BOOL answer_can_fail_over = priv->answer_can_fail_over;
    const char *tcp_state = priv->connect_tcp_state? priv->connect_tcp_state : "";
    priv->answer_can_fail_over = FALSE;
    priv->connect_timed_out = FALSE;
    priv->connect_was_connected = FALSE;
    priv->connect_tcp_state = NULL;
    if(!connect_timed_out) {
        /*
         *  What the outbound is now, as the connect watchdog says what it
         *  saw: the task ended by itself, the outbound is not stopped yet
         */
        hgobj tcp = gobj_bottom_gobj(priv->cur->gobj_idprovider);
        was_connected = gobj_read_bool_attr(priv->cur->gobj_idprovider, "connected");
        tcp_state = tcp? gobj_current_state(tcp) : "?";
    }
    const char *timeout_cause = connect_timed_out?
        (priv->can_fail_over?
            "idp_failover_connect_ms: the IdP could not be reached" :
            "idp_connect_timeout_ms: the IdP could not be reached") :
        (answer_can_fail_over?
            (src == priv->gobj_discovery_task?
                "idp_failover_response_ms: the IdP did not answer the discovery" :
                "idp_failover_response_ms: the IdP did not answer a login") :
            "idp_timeout_ms: the IdP did not answer");
    if(priv->logout_timed_out) {
        timeout_cause = "idp_logout_timeout_ms: the logout did not end in its time";
        priv->logout_timed_out = FALSE;
    }

    if(src == priv->gobj_discovery_task) {
        priv->gobj_discovery_task = NULL;  /* volatile: it destroys itself after this end */
        int discovery_result = (int)kw_get_int(gobj, kw, "result", 0, 0);
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj,
                "👤BFF discovery task ended (result=%d, discovery_done=%d)",
                discovery_result, priv->cur->discovery_done ? 1 : 0
            );
        }
        KW_DECREF(kw)
        if(discovery_result == -2) {
            /*
             *  No result handler ran, so this is the one ERROR of the
             *  cause, and the requests it leaves unserved; each of them
             *  answered says its 502 (send_error_response). Every other
             *  failure was said by the handler that stopped the task.
             */
            priv->st_idp_timeouts++;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "👤BFF OIDC discovery: IdP did not answer in time",
                "cause",        "%s", timeout_cause,
                "connected",    "%d", was_connected? 1:0,
                "tcp_state",    "%s", tcp_state,
                "queued",       "%d", (int)dl_size(&priv->dl_pending),
                "issuer",       "%s", priv->cur->issuer,
                NULL
            );
        }

        /*
         *  A discovery abandoned with its GET sent: drop the outbound, as
         *  a task abandoned does. The connection is keep-alive and nothing
         *  pairs an answer with its request: the late answer would go to
         *  the next task on it, and from there each answer to the request
         *  after its own -- a browser got the tokens of another (up to
         *  7.31.29). start_oidc_discovery() and process_next() start the
         *  outbound again.
         */
        if(discovery_result == -2 &&
                gobj_read_bool_attr(priv->cur->gobj_idprovider, "connected") &&
                gobj_is_running(priv->cur->gobj_idprovider)) {
            gobj_stop(priv->cur->gobj_idprovider);
        }
        if(priv->cur->discovery_done) {
            process_next(gobj);
            return 0;
        }
        clear_logout_timeout(gobj);     /* the queue is answered below */

        /*
         *  Discovery FAILED.  What is queued for this IdP cannot be served —
         *  there are no endpoints — so answer it instead of leaving the
         *  browser waiting on a socket that will never produce bytes. A
         *  login another IdP can take goes to it instead (`issuers`).
         *
         *  The queue is answered from its head, in order, up to the first
         *  request another IdP serves; with one IdP that is all of it. It
         *  is not retried in place: the retry belongs to the NEXT request
         *  (process_next re-arms discovery), and a browser that got an
         *  explicit error can decide to try again, which is precisely what
         *  re-arms it.
         *
         *  502, not 503: c_auth_bff.h pins auth_service_unavailable to
         *  502 ("IdP unreachable or 5xx"), which is exactly this case,
         *  and 503 already means server_busy (pending queue full). One
         *  code must not answer with two statuses — the GUI branches on
         *  both.
         */
        IDP_SLOT *failed = priv->cur;
        mark_idp_down(gobj, failed, connect_timed_out && !was_connected,
            "the OIDC discovery failed");

        BOOL draining_said = FALSE;
        PENDING_AUTH *pa;
        while(TRUE) {
            send_answers_in_turn(gobj);
            pa = dl_first(&priv->dl_pending);
            if(!pa) {
                break;
            }
            json_t *request = pa->jn_request;
            int idx = (int)kw_get_int(gobj, request, "_idp", -1, 0);
            if(login_can_fail_over(gobj, request, failed->idx)) {
                /*
                 *  Not to this IdP again, given to it or not yet
                 */
                json_int_t tried = kw_get_int(gobj, request, "_tried", 0, 0);
                json_object_set_new(request, "_tried",
                    json_integer(tried | (1 << failed->idx)));
                if(idx == failed->idx) {
                    json_object_del(request, "_idp");
                    priv->st_idp_failovers++;
                }
                break;
            }
            if(idx >= 0 && idx != failed->idx) {
                break;  /* the request of another IdP */
            }
            if(!draining_said) {
                /*
                 *  The cause is already said (one ERROR), and each request
                 *  answered says its 502 (send_error_response): this is
                 *  only how many.
                 */
                draining_said = TRUE;
                gobj_log_info(gobj, 0,
                    "function", "%s", __FUNCTION__,
                    "msgset",   "%s", MSGSET_PROTOCOL,
                    "msg",      "%s", "👤BFF OIDC discovery failed, draining queue",
                    "queued",   "%d", (int)dl_size(&priv->dl_pending),
                    "issuer",   "%s", failed->issuer,
                    NULL
                );
            }
            dequeue(gobj);
            answer_request_failed(gobj, gobj_bottom_gobj(gobj), request,
                502, "auth_service_unavailable",
                "Authentication service is not reachable yet");
            free_pending(pa);
        }
        if(dl_size(&priv->dl_pending) > 0) {
            process_next(gobj);
        }
        return 0;
    }

    priv->gobj_task = NULL;  /* volatile: it destroys itself after this end */
    priv->processing = FALSE;
    clear_logout_timeout(gobj);

    int result = (int)kw_get_int(gobj, kw, "result", 0, 0);
    json_t *output_data = kw_get_dict(gobj, kw, "output_data", NULL, 0);

    if(result == -2) {
        priv->st_idp_timeouts++;

        gobj_log_error(gobj, 0,
            "function",   "%s", __FUNCTION__,
            "msgset",     "%s", MSGSET_PROTOCOL,
            "msg",        "%s", "👤BFF IdP outbound watchdog fired",
            "cause",      "%s", timeout_cause,
            "connected",  "%d", was_connected? 1:0,
            "tcp_state",  "%s", tcp_state,
            "task_valid", "%d", priv->task_valid ? 1 : 0,
            NULL
        );

        /*
         *  Reply 504 only if the browser that fired the task is still
         *  on the wire (task_valid).  If it disconnected, the queue was
         *  already flushed in ac_on_close and the outbound torn down;
         *  any "reply" to whoever is on the socket now would be noise.
         */
        BOOL unreachable = connect_timed_out && !was_connected;
        BOOL silent = !connect_timed_out && answer_can_fail_over;
        if(unreachable) {
            mark_idp_down(gobj, priv->cur, TRUE, timeout_cause);
        } else if(silent) {
            /*
             *  Down until an answer of its own or idp_down_retry_ms: its
             *  connection opening says nothing, it was open
             */
            mark_idp_down(gobj, priv->cur, FALSE, timeout_cause);
        }
        if(priv->task_valid) {
            if((unreachable || silent) && output_data &&
                    login_can_fail_over(gobj, output_data, priv->cur->idx)) {
                /*
                 *  The login never left, or its IdP is silent: another
                 *  IdP takes it (a silent one that was only slow keeps a
                 *  session nobody uses)
                 */
                requeue_login_for_next_idp(gobj, output_data);
            } else {
                answer_request_failed(gobj, gobj_bottom_gobj(gobj), output_data, 504,
                    "auth_timeout", "Authentication service did not respond in time");
            }
        }

        /*
         *  Drop the outbound to the IdP — we've abandoned this round-trip,
         *  so the upstream server should observe the close.
         */
        if(gobj_read_bool_attr(priv->cur->gobj_idprovider, "connected")) {
            gobj_stop(priv->cur->gobj_idprovider);
        }

    } else if(result == -1 && priv->task_valid && output_data &&
            kw_get_bool(gobj, output_data, "_failover", FALSE, 0)) {
        /*
         *  A login answered 502/503/504 before the IdP took it
         *  (send_token_to_browser): another IdP takes it
         */
        requeue_login_for_next_idp(gobj, output_data);
    }

    priv->task_valid = FALSE;

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "👤BFF IdP task ended (result=%d); pending=%d",
            result, (int)dl_size(&priv->dl_pending));
    }

    KW_DECREF(kw)

    /* Immediately process next pending request if any */
    process_next(gobj);

    return 0;
}

/***************************************************************************
 *  The tasks left by a browser that closed (ac_on_close), stopped there:
 *  every C_TASK that is not one in flight. One that ended by itself, and
 *  waits for its own destroy, goes here too.
 ***************************************************************************/
PRIVATE int ac_destroy_left_tasks(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj child = gobj_first_child(gobj);
    while(child) {
        hgobj next = gobj_next_child(child);
        if(gobj_gclass_name(child) == C_TASK &&
                child != priv->gobj_task && child != priv->gobj_discovery_task) {
            gobj_destroy(child);
        }
        child = next;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_stats   = mt_stats,
};

PRIVATE LMETHOD lmt[] = {
    {"discover_oidc",           discover_oidc,          0},
    {"save_oidc_discovery",     save_oidc_discovery,    0},
    {"get_token_from_idp",      get_token_from_idp,     0},
    {"send_token_to_browser",   send_token_to_browser,  0},
    {"get_logout_from_idp",     get_logout_from_idp,    0},
    {"send_logout_to_browser",  send_logout_to_browser, 0},
    {0, 0, 0}
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_AUTH_BFF);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_DESTROY_LEFT_TASKS);   // private: posted to itself, the tasks of a browser that went

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL);
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_ON_OPEN,    ac_on_open,         0},
        {EV_ON_MESSAGE, ac_on_message,      0},
        {EV_ON_CLOSE,   ac_on_close,        0},
        {EV_END_TASK,   ac_end_task,        0},
        {EV_TIMEOUT,    ac_timeout,         0},
        {EV_STOPPED,    ac_stopped,         0},
        {EV_DESTROY_LEFT_TASKS, ac_destroy_left_tasks, 0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_ON_OPEN,    0},
        {EV_ON_MESSAGE, 0},
        {EV_ON_CLOSE,   0},
        {EV_END_TASK,   0},
        {EV_TIMEOUT,    0},
        {EV_STOPPED,    0},
        {EV_DESTROY_LEFT_TASKS, 0},
        {0, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                  /* authz_table */
        command_table,
        s_user_trace_level,
        0                   /* gclass_flag */
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }
    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_auth_bff(void)
{
    return create_gclass(C_AUTH_BFF);
}
