/****************************************************************************
 *          MAIN.C  —  c_llhttp_parser
 *
 *          Sanity / regression tests for the vendored llhttp parser
 *          (kernel/c/gobj-c/src/llhttp*) and the gobj wrapper around it
 *          (kernel/c/root-linux/src/ghttp_parser.{h,c}).
 *
 *          Why this test exists
 *          --------------------
 *          The c_auth_bff persistent-IdP-connection refactor (intended fix
 *          for the per-request outbound HTTP_CL leak) hit a parser bug:
 *          a long-lived C_PROT_HTTP_CL whose llhttp_t parser sat idle for
 *          ~1 s between init and first execute returned HPE_INVALID_CONSTANT
 *          on the very first valid HTTP/1.1 response.  The same code path
 *          on a per-request HTTP_CL (legacy flow) worked fine.  Yuneta
 *          swapped http-parser → llhttp years ago and the integration has
 *          been a recurring source of trouble.
 *
 *          What this test covers
 *          ---------------------
 *          Two layers, both expected to PASS today:
 *            (a) bare llhttp:        init -> [sleep N] -> execute(valid resp)
 *                                    init -> reset -> [sleep N] -> execute
 *                                    pipelined responses on one parser
 *            (b) ghttp_parser:       create -> [sleep N] -> received(valid)
 *                                    create -> reset  -> [sleep N] -> received
 *                                    pipelined responses through the wrapper
 *
 *          Reproducing the production bug requires the full
 *          c_prot_http_cl + io_uring + c_auth_bff context — outside this
 *          isolated test.  When the bug is reproduced & root-caused, add
 *          a regression case here.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <locale.h>

#include <yunetas.h>


#define TEST_OK   0
#define TEST_FAIL 1


PRIVATE int s_failures = 0;

#define EXPECT(cond, msg) do { \
    if(!(cond)) { \
        fprintf(stderr, "  ✗ FAIL: %s  (at %s:%d)\n", msg, __FILE__, __LINE__); \
        s_failures++; \
    } else { \
        fprintf(stderr, "  ✓ ok:   %s\n", msg); \
    } \
} while(0)


/****************************************************************
 *      Sample HTTP/1.1 responses (what mock-KC and real KC send)
 ****************************************************************/
PRIVATE const char *RESP_204 =
    "HTTP/1.1 204 No Content\r\n"
    "Content-Type: application/json; charset=utf-8\r\n"
    "Content-Length: 0\r\n"
    "\r\n";

PRIVATE const char *RESP_200 =
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: application/json; charset=utf-8\r\n"
    "Content-Length: 27\r\n"
    "\r\n"
    "{\"access_token\":\"abc-1234\"}";


/****************************************************************
 *      (a) Bare llhttp tests — no gobj wrapper involved
 ****************************************************************/
PRIVATE int s_llhttp_msgs = 0;
PRIVATE int llhttp_on_msg_complete(llhttp_t *parser) { (void)parser; s_llhttp_msgs++; return 0; }


PRIVATE void llhttp_init_with_lenient(llhttp_t *parser, llhttp_settings_t *settings) {
    llhttp_init(parser, HTTP_RESPONSE, settings);
    llhttp_set_lenient_headers(parser, 1);
    llhttp_set_lenient_data_after_close(parser, 1);
}

PRIVATE void test_bare_llhttp_immediate(void) {
    fprintf(stderr, "\n== bare llhttp: init + immediate execute ==\n");

    llhttp_settings_t settings;
    llhttp_settings_init(&settings);
    settings.on_message_complete = llhttp_on_msg_complete;

    llhttp_t parser;
    llhttp_init_with_lenient(&parser, &settings);

    s_llhttp_msgs = 0;
    llhttp_errno_t err = llhttp_execute(&parser, RESP_204, strlen(RESP_204));

    EXPECT(err == HPE_OK, "execute returns HPE_OK");
    EXPECT(s_llhttp_msgs == 1, "exactly 1 on_message_complete fired");
}

PRIVATE void test_bare_llhttp_idle(int seconds) {
    fprintf(stderr, "\n== bare llhttp: init + sleep %d s + execute ==\n", seconds);

    llhttp_settings_t settings;
    llhttp_settings_init(&settings);
    settings.on_message_complete = llhttp_on_msg_complete;

    llhttp_t parser;
    llhttp_init_with_lenient(&parser, &settings);

    sleep(seconds);

    s_llhttp_msgs = 0;
    llhttp_errno_t err = llhttp_execute(&parser, RESP_204, strlen(RESP_204));

    EXPECT(err == HPE_OK, "execute returns HPE_OK after idle");
    EXPECT(s_llhttp_msgs == 1, "exactly 1 on_message_complete fired");
}

PRIVATE void test_bare_llhttp_init_then_reinit_then_execute(void) {
    fprintf(stderr, "\n== bare llhttp: init + reinit + execute (mirrors connection reuse) ==\n");

    llhttp_settings_t settings;
    llhttp_settings_init(&settings);
    settings.on_message_complete = llhttp_on_msg_complete;

    llhttp_t parser;
    llhttp_init_with_lenient(&parser, &settings);
    /* Second init mirrors the destroy+create cycle done on every new
     * connection (ac_connected) now that ghttp_parser_reset is gone. */
    llhttp_init_with_lenient(&parser, &settings);

    s_llhttp_msgs = 0;
    llhttp_errno_t err = llhttp_execute(&parser, RESP_204, strlen(RESP_204));

    EXPECT(err == HPE_OK, "execute returns HPE_OK after re-init");
    EXPECT(s_llhttp_msgs == 1, "exactly 1 on_message_complete fired");
}

PRIVATE void test_bare_llhttp_pipelined(void) {
    fprintf(stderr, "\n== bare llhttp: 3 pipelined responses on one parser ==\n");

    llhttp_settings_t settings;
    llhttp_settings_init(&settings);
    settings.on_message_complete = llhttp_on_msg_complete;

    llhttp_t parser;
    llhttp_init_with_lenient(&parser, &settings);

    /* Build the buffer: three responses back to back, as a keep-alive
     * connection would deliver them. */
    char buf[4096];
    int n = snprintf(buf, sizeof(buf), "%s%s%s", RESP_200, RESP_204, RESP_200);
    s_llhttp_msgs = 0;
    llhttp_errno_t err = llhttp_execute(&parser, buf, (size_t)n);

    EXPECT(err == HPE_OK, "execute returns HPE_OK on pipelined input");
    EXPECT(s_llhttp_msgs == 3, "all 3 on_message_complete fired");
}


/****************************************************************
 *      (b) ghttp_parser wrapper tests
 *
 *      The wrapper takes an hgobj; we pass NULL for these isolated
 *      tests AND pass NULL for every event name, so none of the
 *      gobj_publish_event / gobj_send_event calls inside the
 *      wrapper's callbacks ever fire.  All we exercise is
 *      create / reset / received with the same data shapes the
 *      production C_PROT_HTTP_CL feeds in.
 ****************************************************************/
PRIVATE void test_ghttp_parser_create_destroy(void) {
    fprintf(stderr, "\n== ghttp_parser: create + destroy ==\n");

    GHTTP_PARSER *parser = ghttp_parser_create(
        NULL,                   /* gobj */
        HTTP_RESPONSE,
        NULL, NULL, NULL,       /* on_header / on_body / on_message events */
        FALSE
    );
    EXPECT(parser != NULL, "ghttp_parser_create returns non-NULL");
    EXPECT(parser && parser->type == HTTP_RESPONSE, "type is HTTP_RESPONSE");
    EXPECT(parser && parser->message_completed == 0, "fresh state: message_completed=0");
    EXPECT(parser && parser->headers_completed == 0, "fresh state: headers_completed=0");
    EXPECT(parser && parser->body_size == 0, "fresh state: body_size=0");
    if(parser) {
        ghttp_parser_destroy(parser);
    }
}

PRIVATE void test_ghttp_parser_received_immediate(void) {
    fprintf(stderr, "\n== ghttp_parser: create + immediate received ==\n");

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "ghttp_parser_create returns non-NULL");

    char buf[2048];
    size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", RESP_204);
    int rc = ghttp_parser_received(parser, buf, n);
    EXPECT(rc == (int)n, "ghttp_parser_received consumed all bytes");
    EXPECT(parser && parser->message_completed == 1, "wrapper saw message_completed");

    ghttp_parser_destroy(parser);
}

PRIVATE void test_ghttp_parser_received_after_idle(int seconds) {
    fprintf(stderr, "\n== ghttp_parser: create + sleep %d s + received ==\n", seconds);

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "ghttp_parser_create returns non-NULL");

    sleep(seconds);

    char buf[2048];
    size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", RESP_204);
    int rc = ghttp_parser_received(parser, buf, n);
    EXPECT(rc == (int)n, "ghttp_parser_received consumed all bytes after idle");
    EXPECT(parser && parser->message_completed == 1, "wrapper saw message_completed after idle");

    ghttp_parser_destroy(parser);
}

PRIVATE void test_ghttp_parser_create_recreate_received(void) {
    fprintf(stderr, "\n== ghttp_parser: create + destroy+create + received (mirrors ac_connected) ==\n");

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "ghttp_parser_create returns non-NULL");

    /* This is exactly what c_prot_http_cl::ac_connected does on every
     * EV_CONNECTED now that ghttp_parser_reset is gone — destroy the
     * old parser and create a fresh one.  Make sure parsing still
     * works right after the recreate. */
    ghttp_parser_destroy(parser);
    parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "re-created ghttp_parser is non-NULL");

    char buf[2048];
    size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", RESP_204);
    int rc = ghttp_parser_received(parser, buf, n);
    EXPECT(rc == (int)n, "received OK after recreate");
    EXPECT(parser && parser->message_completed == 1, "message_completed after recreate");

    ghttp_parser_destroy(parser);
}

PRIVATE void test_ghttp_parser_create_idle_recreate_received(int seconds) {
    fprintf(stderr, "\n== ghttp_parser: create + sleep %d s + destroy+create + received ==\n", seconds);

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "ghttp_parser_create returns non-NULL");

    sleep(seconds);

    /* Recreate right before the first parse, simulating the real flow:
     *   create at mt_create → wait for TCP connect (variable time) →
     *   ac_connected destroys+creates parser → first response arrives → parse. */
    ghttp_parser_destroy(parser);
    parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "re-created ghttp_parser is non-NULL");

    char buf[2048];
    size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", RESP_204);
    int rc = ghttp_parser_received(parser, buf, n);
    EXPECT(rc == (int)n, "received OK after idle + recreate");
    EXPECT(parser && parser->message_completed == 1, "message_completed after idle + recreate");

    ghttp_parser_destroy(parser);
}

PRIVATE void test_ghttp_parser_finish_eof(void) {
    fprintf(stderr, "\n== ghttp_parser: EOF-terminated response fires on_message_complete via finish ==\n");

    /* HTTP/1.0 response with no Content-Length — the message ends
     * only when the peer closes the socket.  Without ghttp_parser_finish()
     * on_message_complete never fires and EV_ON_MESSAGE is lost. */
    const char *RESP_10_EOF =
        "HTTP/1.0 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "hello world";

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "ghttp_parser_create returns non-NULL");

    char buf[256];
    size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", RESP_10_EOF);
    int rc = ghttp_parser_received(parser, buf, n);
    EXPECT(rc == (int)n, "received consumed all bytes");
    EXPECT(parser && parser->message_completed == 0, "no message_completed yet (waiting for EOF)");

    int fr = ghttp_parser_finish(parser);
    EXPECT(fr == 0, "ghttp_parser_finish returns 0");
    EXPECT(parser && parser->message_completed == 1, "message_completed fired by finish (EOF)");

    ghttp_parser_destroy(parser);
}

PRIVATE void test_ghttp_parser_pipelined(void) {
    fprintf(stderr, "\n== ghttp_parser: pipelined responses on one parser ==\n");

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "ghttp_parser_create returns non-NULL");

    /* Send two responses in a row.  After each on_message_complete the
     * wrapper resets its per-message state internally (see comment in
     * ghttp_parser.c::on_message_complete) but does NOT re-init llhttp,
     * so the parser must stay healthy across messages.  This is the
     * keep-alive pump — the very pattern the persistent-IdP refactor
     * needs to work. */
    char buf[4096];
    size_t n = (size_t)snprintf(buf, sizeof(buf), "%s%s", RESP_200, RESP_204);
    int rc = ghttp_parser_received(parser, buf, n);
    EXPECT(rc == (int)n, "pipelined received consumed all bytes");
    /* After the FIRST on_message_complete the wrapper zeroes its
     * message_completed flag, so we can't easily check it here without
     * intercepting events.  The fact that rc == n and llhttp didn't
     * complain is the success criterion. */

    ghttp_parser_destroy(parser);
}


/****************************************************************
 *      Entry point
 ****************************************************************/
/***************************************************************************
 *  Regression for f001: on_url() accumulates the URL across chunks and does
 *  `pos = strlen(parser->url)` on every chunk, so each chunk MUST leave the
 *  accumulator NUL-terminated. Feeding a request one byte at a time fires
 *  on_url repeatedly, exercising the gbmem_realloc grow path; without the
 *  terminator write the next strlen() over-reads adjacent heap and corrupts
 *  `pos`, mangling the reassembled URL. Assert it comes back byte-for-byte.
 *  (on_message_event is NULL, so the wrapper keeps parser->url and
 *  message_completed instead of freeing/resetting them on completion.)
 ***************************************************************************/
PRIVATE void test_ghttp_parser_fragmented_url(void) {
    fprintf(stderr, "\n== ghttp_parser: fragmented URL reassembled (f001 regression) ==\n");

    static const char EXPECTED_URL[] = "/api/v1/aaaa/bbbb/cccc/dddd/eeee/ffff/gggg";
    char req[256];
    int reqlen = snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\nHost: h\r\n\r\n", EXPECTED_URL);

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
    EXPECT(parser != NULL, "ghttp_parser_create (request) returns non-NULL");

    int consumed = 0;
    for(int i = 0; i < reqlen; i++) {       /* one byte per call => on_url fires repeatedly */
        int rc = ghttp_parser_received(parser, req + i, 1);
        if(rc < 0) {
            break;
        }
        consumed += rc;
    }
    EXPECT(consumed == reqlen, "byte-by-byte feed consumed the whole request");
    EXPECT(parser && parser->message_completed == 1, "wrapper saw message_completed");
    EXPECT(parser && parser->url && strcmp(parser->url, EXPECTED_URL) == 0,
        "fragmented URL reassembled exactly (no over-read / pos corruption)");

    ghttp_parser_destroy(parser);
}

/***************************************************************************
 *  Feed `len` bytes to the parser in pieces of `chunk` bytes, as a socket
 *  hands them. Returns the bytes consumed, or -1 at the first refusal.
 ***************************************************************************/
PRIVATE int feed_in_chunks(GHTTP_PARSER *parser, char *bf, size_t len, size_t chunk)
{
    size_t consumed = 0;
    while(consumed < len) {
        size_t n = MIN(chunk, len - consumed);
        int rc = ghttp_parser_received(parser, bf + consumed, n);
        if(rc < 0) {
            return -1;
        }
        consumed += (size_t)rc;
    }
    return (int)consumed;
}

/***************************************************************************
 *  A request whose one header holds `value_len` bytes
 ***************************************************************************/
PRIVATE char *build_big_header_request(size_t value_len, size_t *len)
{
    const char *head = "GET / HTTP/1.1\r\nX-Big: ";
    const char *tail = "\r\n\r\n";
    *len = strlen(head) + value_len + strlen(tail);
    char *req = gbmem_malloc(*len + 1);
    if(!req) {
        return NULL;
    }
    memcpy(req, head, strlen(head));
    memset(req + strlen(head), 'a', value_len);
    memcpy(req + strlen(head) + value_len, tail, strlen(tail) + 1);
    return req;
}

/***************************************************************************
 *  The best of three times, in ns of CPU of this process, of parsing a header
 *  of `value_len` bytes that arrives in pieces of 4 KB (the rx buffer of
 *  C_TCP). CPU time: a wall clock also counts the other processes of a busy
 *  machine, and then the ratio below says nothing.
 ***************************************************************************/
PRIVATE uint64_t time_big_header(size_t value_len, BOOL *whole)
{
    size_t len;
    char *req = build_big_header_request(value_len, &len);
    if(!req) {
        *whole = FALSE;
        return 0;
    }
    uint64_t best = 0;
    *whole = TRUE;
    for(int i = 0; i < 3; i++) {
        GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
        parser->max_header_size = 16*1024*1024;    // capped to half the max block: 8 MB
        struct timespec cpu0, cpu1;
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu0);
        int rc = feed_in_chunks(parser, req, len, 4096);
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu1);
        uint64_t ns = (uint64_t)(cpu1.tv_sec - cpu0.tv_sec)*1000000000ULL +
            (uint64_t)cpu1.tv_nsec - (uint64_t)cpu0.tv_nsec;
        const char *v = json_string_value(json_object_get(parser->jn_headers, "X-BIG"));
        if(rc != (int)len || !parser->message_completed || !v || strlen(v) != value_len) {
            *whole = FALSE;
        }
        if(best == 0 || ns < best) {
            best = ns;
        }
        ghttp_parser_destroy(parser);
    }
    gbmem_free(req);
    return best;
}

/***************************************************************************
 *  A header that arrives in many pieces is put together in linear time:
 *  each byte copied once. Eight times the bytes must cost about eight
 *  times the time; a header copied whole again for each piece costs
 *  about sixty-four times.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_header_time_linear(void)
{
    fprintf(stderr, "\n== ghttp_parser: a big header costs linear time ==\n");

    BOOL whole1, whole8;
    uint64_t t1 = time_big_header(512*1024, &whole1);
    uint64_t t8 = time_big_header(4*1024*1024, &whole8);
    double ratio = t1? (double)t8 / (double)t1 : 0;
    fprintf(stderr, "  512 KB: %.3f ms, 4 MB: %.3f ms, ratio %.1f (linear 8, quadratic 64)\n",
        (double)t1/1e6, (double)t8/1e6, ratio);
    EXPECT(whole1 && whole8, "the big header arrives whole into jn_headers");
    EXPECT(t1 > 0 && ratio < 24.0, "eight times the bytes cost less than 24 times the time");
}

/***************************************************************************
 *  The head of a request is refused past max_header_size (the target, the
 *  names and the values count): at the limit it passes, one byte more it
 *  is refused (headers_refused, -1), and nothing more is parsed.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_header_cap(void)
{
    fprintf(stderr, "\n== ghttp_parser: the head is refused past its limit ==\n");

    /*  "/" + "X-Big" + value + the cost of the one header  */
    size_t at_limit = GHTTP_MAX_HEADER_SIZE - 1 - 5 - GHTTP_HEADER_COST;
    for(int extra = 0; extra < 2; extra++) {
        size_t len;
        char *req = build_big_header_request(at_limit + (size_t)extra, &len);
        GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
        int rc = feed_in_chunks(parser, req, len, 4096);
        if(extra == 0) {
            EXPECT(rc == (int)len && parser->message_completed && !parser->headers_refused,
                "a head of exactly max_header_size is parsed");
        } else {
            EXPECT(rc == -1 && parser->headers_refused && !parser->message_completed,
                "a head one byte over max_header_size is refused");
            EXPECT(ghttp_parser_received(parser, "GET", 3) == -1,
                "a refused parser parses nothing more");
        }
        ghttp_parser_destroy(parser);
        gbmem_free(req);
    }
}

/***************************************************************************
 *  A header with an empty value is kept, as "", and a header split at
 *  every byte comes back whole. A name that comes again is one field, its
 *  values joined in order with ", " (RFC 9110 §5.3), a COOKIE with "; ";
 *  a SET-COOKIE is never joined: the last one is kept.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_header_pieces(void)
{
    fprintf(stderr, "\n== ghttp_parser: empty values and headers in pieces ==\n");

    char req[] = "GET /x HTTP/1.1\r\nX-Empty:\r\nX-Two: one two\r\nx-two: three\r\nHost: h\r\n"
        "Retry-After: 120\r\nRetry-After: 60\r\nCookie: a=1\r\nCookie: b=2\r\n"
        "Set-Cookie: s=1; Expires=Wed, 21 Oct 2026 07:28:00 GMT\r\nSet-Cookie: s=2\r\n\r\n";
    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
    int rc = feed_in_chunks(parser, req, strlen(req), 1);
    EXPECT(rc == (int)strlen(req) && parser->message_completed, "the request is parsed byte by byte");
    const char *empty = json_string_value(json_object_get(parser->jn_headers, "X-EMPTY"));
    EXPECT(empty && strcmp(empty, "") == 0, "an empty header value is kept as \"\"");
    const char *two = json_string_value(json_object_get(parser->jn_headers, "X-TWO"));
    EXPECT(two && strcmp(two, "one two, three") == 0, "a name that comes again joins its values with \", \"");
    const char *ra = json_string_value(json_object_get(parser->jn_headers, "RETRY-AFTER"));
    EXPECT(ra && strcmp(ra, "120, 60") == 0, "two Retry-After are one field \"120, 60\", not the last one");
    const char *cookie = json_string_value(json_object_get(parser->jn_headers, "COOKIE"));
    EXPECT(cookie && strcmp(cookie, "a=1; b=2") == 0, "two Cookie are joined with \"; \"");
    const char *set_cookie = json_string_value(json_object_get(parser->jn_headers, "SET-COOKIE"));
    EXPECT(set_cookie && strcmp(set_cookie, "s=2") == 0, "a Set-Cookie is never joined: the last one is kept");
    const char *host = json_string_value(json_object_get(parser->jn_headers, "HOST"));
    EXPECT(host && strcmp(host, "h") == 0, "a header given byte by byte comes back whole");
    ghttp_parser_destroy(parser);
}

/***************************************************************************
 *  The OWS around a value (spaces and tabs, RFC 9110 5.5) is not part of
 *  it, whole or byte by byte; inside it stays. Up to 7.30.15 the trailing
 *  OWS stayed, and a 101 with "Upgrade: websocket " was refused.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_header_ows(void)
{
    fprintf(stderr, "\n== ghttp_parser: the OWS around a header value ==\n");

    for(size_t chunk = 1; chunk <= 4096; chunk += 4095) {
        char resp[] = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket \r\n"
            "Connection:\t Upgrade \t\r\nX-Inner: a \t b\t\r\nX-Blank:  \t \r\n"
            "X-Two: one \r\nX-Two:  two\r\n\r\n";
        GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
        int rc = feed_in_chunks(parser, resp, strlen(resp), chunk);
        EXPECT(rc == (int)strlen(resp), chunk == 1? "the head is parsed byte by byte" : "the head is parsed whole");
        const char *upgrade = json_string_value(json_object_get(parser->jn_headers, "UPGRADE"));
        EXPECT(upgrade && strcmp(upgrade, "websocket") == 0, "a trailing space is not part of the value");
        const char *connection = json_string_value(json_object_get(parser->jn_headers, "CONNECTION"));
        EXPECT(connection && strcmp(connection, "Upgrade") == 0, "nor the tabs and spaces around it");
        const char *inner = json_string_value(json_object_get(parser->jn_headers, "X-INNER"));
        EXPECT(inner && strcmp(inner, "a \t b") == 0, "the spaces inside a value stay");
        const char *blank = json_string_value(json_object_get(parser->jn_headers, "X-BLANK"));
        EXPECT(blank && strcmp(blank, "") == 0, "a value of OWS only is \"\"");
        const char *two = json_string_value(json_object_get(parser->jn_headers, "X-TWO"));
        EXPECT(two && strcmp(two, "one, two") == 0, "a name that comes again joins its values without their OWS");
        ghttp_parser_destroy(parser);
    }
}

/***************************************************************************
 *  Each header costs GHTTP_HEADER_COST bytes against max_header_size, what
 *  it holds in memory beyond its text: many empty headers of a repeated
 *  name are refused like one huge one. At the limit they pass, one more is
 *  refused, and a head that never ends cannot hold more than that.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_header_cost(void)
{
    fprintf(stderr, "\n== ghttp_parser: a header costs memory, and is charged for it ==\n");

    const char *head = "GET / HTTP/1.1\r\n";
    size_t at_limit = (GHTTP_MAX_HEADER_SIZE - 1) / (1 + GHTTP_HEADER_COST);
    for(int extra = 0; extra < 2; extra++) {
        size_t n = at_limit + (size_t)extra;
        size_t len = strlen(head) + n*4 + 2;
        char *req = gbmem_malloc(len + 1);
        size_t pos = (size_t)snprintf(req, len + 1, "%s", head);
        for(size_t i = 0; i < n; i++) {
            memcpy(req + pos, "a:\r\n", 4);
            pos += 4;
        }
        memcpy(req + pos, "\r\n", 3);
        GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
        int rc = feed_in_chunks(parser, req, len, 4096);
        if(extra == 0) {
            EXPECT(rc == (int)len && parser->message_completed && !parser->headers_refused,
                "as many headers as fit in max_header_size are parsed");
        } else {
            EXPECT(rc == -1 && parser->headers_refused, "one header more is refused");
        }
        ghttp_parser_destroy(parser);
        gbmem_free(req);
    }

    size_t n = 60000;
    size_t len = strlen(head) + n*4;
    char *req = gbmem_malloc(len + 1);
    size_t pos = (size_t)snprintf(req, len + 1, "%s", head);
    for(size_t i = 0; i < n; i++) {
        memcpy(req + pos, "a:\r\n", 4);
        pos += 4;
    }
    size_t mem0 = get_cur_system_memory();
    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
    size_t most = 0;
    for(size_t i = 0; i < len; i += 512) {  // small pieces: the most is seen before the refusal frees it
        if(ghttp_parser_received(parser, req + i, MIN((size_t)512, len - i)) < 0) {
            break;
        }
        most = MAX(most, get_cur_system_memory() - mem0);
    }
    fprintf(stderr, "  240 KB of empty repeated headers held %lu bytes at most\n", (unsigned long)most);
    EXPECT(parser->headers_refused, "60000 empty headers are refused");
#ifdef CONFIG_DEBUG_TRACK_MEMORY
    EXPECT(most > 0, "the memory of the headers is seen");
#endif
    EXPECT(most < 512*1024, "they never held more than 512 KB of memory");
    ghttp_parser_destroy(parser);
    gbmem_free(req);
}

PRIVATE json_int_t warnings_logged(void);

/***************************************************************************
 *  The chunked trailers enter the headers with the same rules: a name that
 *  comes again leaves a string, never a list. A field that a trailer must
 *  not carry (RFC 9110 6.5.1) stays out, in any case, whether the head had
 *  it or not.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_trailers(void)
{
    fprintf(stderr, "\n== ghttp_parser: trailers ==\n");

    char req[] = "POST /x HTTP/1.1\r\nHost: h\r\nX-A: one\r\nCookie: a=1\r\nSet-Cookie: s=1\r\n"
        "Content-Type: text/plain\r\nTransfer-Encoding: chunked\r\n\r\n"
        "2\r\nok\r\n0\r\nHost: evil\r\nhost: evil\r\nX-A: two\r\nX-A: three\r\nCookie: b=2\r\n"
        "Set-Cookie: s=2\r\nContent-Type: application/json\r\n"
        "Origin: evil\r\nX-New: 1\r\nX-New: 2\r\n\r\n";
    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
    int rc = feed_in_chunks(parser, req, strlen(req), 4096);
    EXPECT(rc == (int)strlen(req) && parser->message_completed, "the request with trailers is parsed");
    const char *host = json_string_value(json_object_get(parser->jn_headers, "HOST"));
    EXPECT(host && strcmp(host, "h") == 0, "a trailer Host is left out");
    const char *a = json_string_value(json_object_get(parser->jn_headers, "X-A"));
    EXPECT(a && strcmp(a, "one, two, three") == 0, "two trailers that repeat a header are joined in order");
    const char *cookie = json_string_value(json_object_get(parser->jn_headers, "COOKIE"));
    EXPECT(cookie && strcmp(cookie, "a=1") == 0, "a trailer Cookie is left out");
    const char *set_cookie = json_string_value(json_object_get(parser->jn_headers, "SET-COOKIE"));
    EXPECT(set_cookie && strcmp(set_cookie, "s=1") == 0, "a trailer Set-Cookie is left out");
    const char *content_type = json_string_value(json_object_get(parser->jn_headers, "CONTENT-TYPE"));
    EXPECT(content_type && strcmp(content_type, "text/plain") == 0, "a trailer Content-Type is left out");
    EXPECT(json_object_get(parser->jn_headers, "ORIGIN") == NULL,
        "a trailer Origin the head did not have is left out");
    const char *x_new = json_string_value(json_object_get(parser->jn_headers, "X-NEW"));
    EXPECT(x_new && strcmp(x_new, "1, 2") == 0, "a name that comes only in the trailers is joined too");
    ghttp_parser_destroy(parser);

    /*
     *  The framing never gets that far: llhttp refuses it, the whole message
     */
    const char *framing[] = {"Content-Length: 2", "Transfer-Encoding: chunked"};
    for(size_t i = 0; i < sizeof(framing)/sizeof(framing[0]); i++) {
        char framed[256];
        int n = snprintf(framed, sizeof(framed),
            "POST /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n%s\r\n\r\n", framing[i]);
        parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
        EXPECT(ghttp_parser_received(parser, framed, (size_t)n) == -1, "a trailer that frames the body is a violation");
        ghttp_parser_destroy(parser);
    }

    /*
     *  With no gobj the reading of its `peername` warns too, so what counts
     *  is that the figure does not grow with the fields of a message
     */
    char one[] = "POST /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "0\r\nHost: evil\r\n\r\n";
    char many[] = "POST /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "0\r\nHost: evil\r\nCookie: a=1\r\nExpect: 100-continue\r\n\r\n";
    char two[] = "POST /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "0\r\nHost: evil\r\n\r\n"
        "POST /y HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "0\r\nHost: evil\r\n\r\n";
    char allowed[] = "POST /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
        "0\r\nX-Checksum: 1\r\n\r\n";

    parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
    json_int_t warnings = warnings_logged();
    feed_in_chunks(parser, one, strlen(one), 4096);
    json_int_t said = warnings_logged() - warnings;
    EXPECT(said > 0, "a field left out of the trailers is said");

    warnings = warnings_logged();
    feed_in_chunks(parser, many, strlen(many), 4096);
    EXPECT(warnings_logged() - warnings == said, "three fields left out are said as one");

    warnings = warnings_logged();
    feed_in_chunks(parser, two, strlen(two), 4096);
    EXPECT(warnings_logged() - warnings == 2*said, "the next message says it again");

    warnings = warnings_logged();
    feed_in_chunks(parser, allowed, strlen(allowed), 4096);
    EXPECT(warnings_logged() - warnings == 0, "another trailer says nothing");
    EXPECT(json_object_get(parser->jn_headers, "X-CHECKSUM") != NULL, "and it joins the headers");
    ghttp_parser_destroy(parser);
}

/***************************************************************************
 *  Without on_message_event (raw_body_data, a websocket handshake) a
 *  message is kept until the next one begins, which starts clean: on a
 *  keep-alive connection the headers of one are not joined to the next.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_state_between_messages(void)
{
    fprintf(stderr, "\n== ghttp_parser: a message starts clean on a keep-alive connection ==\n");

    char resp[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"
        "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nokok";
    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    int rc = feed_in_chunks(parser, resp, strlen(resp), 4096);
    EXPECT(rc == (int)strlen(resp), "two responses are parsed");
    const char *cl = json_string_value(json_object_get(parser->jn_headers, "CONTENT-LENGTH"));
    EXPECT(cl && strcmp(cl, "4") == 0, "the second response has only its own headers");
    EXPECT(parser->message_completed == 1, "the last message stays there until the next one");
    ghttp_parser_destroy(parser);
}

/***************************************************************************
 *  max_header_size is per message: two heads of 40 KB on one connection
 *  pass, however their bytes add up
 ***************************************************************************/
PRIVATE void test_ghttp_parser_head_size_per_message(void)
{
    fprintf(stderr, "\n== ghttp_parser: the limit of the head is per message ==\n");

    for(int with_message_event = 0; with_message_event < 2; with_message_event++) {
        size_t len;
        char *req = build_big_header_request(40*1024, &len);
        GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
        for(int i = 0; i < 2; i++) {
            int rc = feed_in_chunks(parser, req, len, 4096);
            EXPECT(rc == (int)len && !parser->headers_refused,
                i == 0? "a head of 40 KB is parsed" : "a second head of 40 KB is parsed");
        }
        ghttp_parser_destroy(parser);
        gbmem_free(req);
    }
}

/***************************************************************************
 *  A header value that is not utf-8 is left out, and said: ONE warning for
 *  the message, however many it has.
 ***************************************************************************/
PRIVATE json_int_t warnings_logged(void)
{
    json_t *jn_logs = gobj_get_log_data();
    json_int_t warnings = json_integer_value(json_object_get(jn_logs, "warning"));
    JSON_DECREF(jn_logs)
    return warnings;
}

/***************************************************************************
 *  The warnings of parsing `bad` headers that are not utf-8, in one message.
 *  With no gobj the reading of its `peername` warns too, so what counts is
 *  that the figure does not grow with `bad`.
 ***************************************************************************/
PRIVATE json_int_t warnings_of_bad_headers(GHTTP_PARSER *parser, int bad)
{
    gbuffer_t *gbuf = gbuffer_create(64*1024, 64*1024);
    gbuffer_printf(gbuf, "GET / HTTP/1.1\r\nHost: h\r\n");
    for(int i = 0; i < bad; i++) {
        gbuffer_printf(gbuf, "X-%d: \xff\r\n", i);
    }
    gbuffer_printf(gbuf, "\r\n");
    json_int_t warnings = warnings_logged();
    size_t len = gbuffer_leftbytes(gbuf);
    int rc = feed_in_chunks(parser, gbuffer_cur_rd_pointer(gbuf), len, 4096);
    EXPECT(rc == (int)len, "the message is parsed, its bad headers left out");
    GBUFFER_DECREF(gbuf)
    return warnings_logged() - warnings;
}

PRIVATE void test_ghttp_parser_invalid_utf8_warns_once(void)
{
    fprintf(stderr, "\n== ghttp_parser: ONE warning per message for invalid utf-8 ==\n");

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_REQUEST, NULL, NULL, NULL, FALSE);
    json_int_t one = warnings_of_bad_headers(parser, 1);
    EXPECT(one > 0, "a bad header is said");
    EXPECT(warnings_of_bad_headers(parser, 100) == one, "100 bad headers are said as one, in a message of their own");
    EXPECT(json_object_get(parser->jn_headers, "X-1") == NULL, "a bad header is left out");
    ghttp_parser_destroy(parser);
}

/***************************************************************************
 *  A response has begun when its status line came, not at its first byte:
 *  garbage is no response, and is not published as one
 ***************************************************************************/
PRIVATE void test_ghttp_parser_response_begun(void)
{
    fprintf(stderr, "\n== ghttp_parser: what is a response begun ==\n");

    struct {
        const char *bytes;
        char begun;
        const char *what;
    } cases[] = {
        {"GARBAGE\r\n",                         0, "garbage is no response begun"},
        {"HTTP/1.1 ",                             0, "a status line not ended is no response begun"},
        {"HTTP/1.1 200 OK\r\n",                 1, "a status line begins a response"},
        {"HTTP/1.1 200\r\n",                    1, "a status line with no text begins a response"},
        {"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok", 0, "a whole response is no response begun"},
    };
    for(size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
        GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
        char buf[256];
        size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", cases[i].bytes);
        (void)ghttp_parser_received(parser, buf, n);
        EXPECT(parser->message_begun == cases[i].begun, cases[i].what);
        ghttp_parser_destroy(parser);
    }
}

/***************************************************************************
 *  A stopped parser takes every byte and parses none
 ***************************************************************************/
PRIVATE void test_ghttp_parser_stop(void)
{
    fprintf(stderr, "\n== ghttp_parser: a stopped parser parses nothing ==\n");

    GHTTP_PARSER *parser = ghttp_parser_create(NULL, HTTP_RESPONSE, NULL, NULL, NULL, FALSE);
    ghttp_parser_stop(parser);
    char buf[256];
    size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", RESP_204);
    int rc = ghttp_parser_received(parser, buf, n);
    EXPECT(rc == (int)n, "a stopped parser takes every byte");
    EXPECT(parser->message_completed == 0, "a stopped parser completes no message");
    EXPECT(ghttp_parser_finish(parser) == 0, "finish on a stopped parser is quiet");
    ghttp_parser_destroy(parser);
}

/***************************************************************************
 *  `Transfer-Encoding: chunked` with a tab after the value is chunked
 *  (llhttp 9.5.0, nodejs/llhttp#875). Up to llhttp 9.4.4 a request with
 *  it was refused, and a response with it was not decoded: its body was
 *  the raw chunks, and it ended only at the close.
 ***************************************************************************/
PRIVATE void test_ghttp_parser_chunked_with_tab(void)
{
    fprintf(stderr, "\n== ghttp_parser: Transfer-Encoding chunked with a tab after it ==\n");

    struct {
        llhttp_type_t type;
        const char *bytes;
        const char *what;
    } cases[] = {
        {HTTP_RESPONSE,
            "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\t\r\n\r\n5\r\nhello\r\n0\r\n\r\n",
            "a response"},
        {HTTP_REQUEST,
            "POST /x HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\t\r\n\r\n5\r\nhello\r\n0\r\n\r\n",
            "a request"},
    };
    for(size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
        GHTTP_PARSER *parser = ghttp_parser_create(NULL, cases[i].type, NULL, NULL, NULL, FALSE);
        char buf[256];
        size_t n = (size_t)snprintf(buf, sizeof(buf), "%s", cases[i].bytes);
        int rc = ghttp_parser_received(parser, buf, n);
        fprintf(stderr, "  %s:\n", cases[i].what);
        EXPECT(rc == (int)n, "received consumed all bytes");
        EXPECT(parser->message_completed == 1, "the message ends at its last chunk");
        EXPECT(parser->body_size == 5, "the body is the decoded chunk, 5 bytes");
        ghttp_parser_destroy(parser);
    }
}

int main(int argc, char *argv[])
{
    setlocale(LC_ALL, "");

    /*----------------------------------*
     *      Startup gobj system
     *  ghttp_parser uses GBMEM_MALLOC + json calls; needs gobj alive.
     *----------------------------------*/
    sys_malloc_fn_t  malloc_func;
    sys_realloc_fn_t realloc_func;
    sys_calloc_fn_t  calloc_func;
    sys_free_fn_t    free_func;

    gbmem_get_allocators(&malloc_func, &realloc_func, &calloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    gobj_start_up(
        argc, argv,
        NULL, NULL, NULL, NULL, NULL, NULL
    );

    fprintf(stderr, "================================================\n");
    fprintf(stderr, "  c_llhttp_parser — sanity tests\n");
    fprintf(stderr, "================================================\n");

    /* (a) bare llhttp */
    test_bare_llhttp_immediate();
    test_bare_llhttp_idle(1);
    test_bare_llhttp_idle(2);
    test_bare_llhttp_init_then_reinit_then_execute();
    test_bare_llhttp_pipelined();

    /* (b) ghttp_parser wrapper */
    test_ghttp_parser_create_destroy();
    test_ghttp_parser_received_immediate();
    test_ghttp_parser_received_after_idle(1);
    test_ghttp_parser_received_after_idle(2);
    test_ghttp_parser_create_recreate_received();
    test_ghttp_parser_create_idle_recreate_received(1);
    test_ghttp_parser_create_idle_recreate_received(2);
    test_ghttp_parser_pipelined();
    test_ghttp_parser_finish_eof();
    test_ghttp_parser_fragmented_url();
    test_ghttp_parser_header_pieces();
    test_ghttp_parser_header_ows();
    test_ghttp_parser_header_cap();
    test_ghttp_parser_stop();
    test_ghttp_parser_header_cost();
    test_ghttp_parser_trailers();
    test_ghttp_parser_state_between_messages();
    test_ghttp_parser_head_size_per_message();
    test_ghttp_parser_invalid_utf8_warns_once();
    test_ghttp_parser_response_begun();
    test_ghttp_parser_header_time_linear();
    test_ghttp_parser_chunked_with_tab();

    gobj_end();

    fprintf(stderr, "\n================================================\n");
    if(s_failures == 0) {
        fprintf(stderr, "  ALL OK\n");
        fprintf(stderr, "================================================\n");
        return TEST_OK;
    } else {
        fprintf(stderr, "  %d FAILURE(S)\n", s_failures);
        fprintf(stderr, "================================================\n");
        return TEST_FAIL;
    }
}
