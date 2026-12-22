/***********************************************************************
 *          c_test_report_ready.c
 *
 *          Drives C_WEBSTATS through two runs of the same day and checks
 *          the report each run publishes (EV_REPORT_READY).
 *
 *          1) The access log holds REQUESTS lines of DAY: report-day DAY
 *             stores the day and publishes it (REQUESTS requests). Four
 *             of the lines fetch a piece of the page (a script, a style)
 *             and get it: from a browser, from a headless browser, from a
 *             Firefox driven by Playwright (the mark "Playwright" at the
 *             end of its user agent), and from a browser at an address of
 *             internal_networks. A program and an address of ours are no
 *             person, so one of the four is a visitor (up to 7.32.13 all
 *             four were). The day has CLIENTS clients.
 *             Two yunos (user agent "yuneta-<version>") and a browser at
 *             a private, a loopback and a link-local address are ours
 *             with no entry in internal_networks: no client, no visitor.
 *             own_yunos counts the requests of the two yunos. Up to
 *             7.34.53 all five were clients.
 *             What a visitor writes is bounded (top_n is TOP_N here):
 *               - three requests ask for a path of 606 bytes (as nginx
 *                 writes it with escape=none). A key keeps 512 bytes at
 *                 most, cut between two characters and ended with the
 *                 mark CUT_MARK, and the record counts the cuts
 *                 (cut_keys). Up to 7.32.13 a key kept 4095 bytes.
 *               - two more browsers fetch a script, and the run keeps
 *                 VISITORS visitors (max_visitors): the fetch of the third
 *                 adds to visitors.past_cap, and the mail says "at least".
 *                 The second one also fetches a script of a.example: past
 *                 the same cap of the pairs of a vhost and a visitor. Up
 *                 to 7.32.13 a run kept 200000 visitors, and 200000 in the
 *                 map of each vhost.
 *               - the requests name seven vhosts, and the run keeps
 *                 MAX_VHOSTS names (max_vhosts). The requests of the two
 *                 names past it go to other_vhosts (past_cap), and the
 *                 cut is in truncated. The record keeps the busiest TOP_N,
 *                 and other_vhosts adds up the rest. All the vhosts add up
 *                 to REQUESTS. Up to 7.32.13 the run kept up to
 *                 max_distinct_keys (200000) names, and the record kept
 *                 every name a Host header invented.
 *             What a visitor writes cannot take a line out of the report:
 *               - two probes of a scanner that sent a Basic user with a
 *                 '[' ("[" and "[31/Aug/2026"). The stamp is the field
 *                 before the request, not the first '['. Up to 7.32.13
 *                 they were of no day.
 *               - a probe whose user agent is padded to 120 KB is read
 *                 (webstats takes lines of 256 KB). Up to 7.32.13 a line
 *                 longer than 64 KB was skipped, and the scanner was out
 *                 of the probes.
 *               - two lines of 300000 bytes are skipped (too_long), and
 *                 the line after them is read. An error line that is not
 *                 UTF-8 (an overlong "/%C0%AE") is repaired (not_utf8):
 *                 ONE warning for the pass. Up to 7.32.13 a long line
 *                 overflowed the reader's buffer (ERRORs) and the lines
 *                 after it in its chunk were lost, and the error line was
 *                 dropped with no word.
 *             The error log holds the [notice] of a reload, the [warn] of
 *             the `user` directive that a nginx not run by root ignores,
 *             and six errors: the first two are no fault, so the day has
 *             ERRORS errors.
 *             Up to 7.32.13 the notice was one more. Five of the errors
 *             are written by nginx without escaping, as a visitor asks for
 *             them (one is the line that is not UTF-8, above):
 *               - a long path of characters of three bytes. Its signature
 *                 (511 bytes) and its sample (512 bytes) end inside a
 *                 character. Up to 7.32.13 jansson refused the signature
 *                 as a key and freed it, and the run then used it: the
 *                 day lost the signature, and the heap was written after
 *                 free. Its sample was refused too, and stayed empty.
 *               - a path of quotes and characters of three bytes, whose
 *                 signature, escaped for the mail, is cut inside a
 *                 character. Up to 7.32.13 the mail was no UTF-8: it was
 *                 not sent, and preview-report answered no body.
 *               - a path with a newline (%0A), which splits its line in
 *                 two: the visitor writes the second one, a date of the
 *                 day and characters of three bytes where the time goes.
 *                 It is an error with no time, and it has its signature.
 *                 Up to 7.32.13 the time was taken from byte 11, inside a
 *                 character: no signature, and an ERROR for the line.
 *             Each error must have its signature (the top TOP_N rows,
 *             each with its sample and a time or none), and
 *             preview-report must answer the body.
 *          2) The access log is emptied (as when the day has rotated
 *             away) and report-day DAY runs again: it reads nothing, keeps
 *             the stored day, and must publish THAT one. Up to 7.25.20 it
 *             mailed the stored report and published the empty one.
 *             Between the two runs the day is stored again with a
 *             top-level "gbuffer" key (a foreign or tampered record): the
 *             second run drops it, says it with a WARNING, and publishes
 *             the day. Up to 7.30.17 the publish took the integer for a
 *             gbuffer: SIGSEGV.
 *          3) The live access log is set three hours older than its '.1',
 *             a rotation that the web server never followed: the WARNING
 *             of the stalled rotation, and list-sources answers -1 with a
 *             comment that names both files and the gap, in English. Up
 *             to 7.32.13 the comment was in Spanish.
 *
 *          4) send-today, with one request of today in the access log: the
 *             report is mailed whatever send_email says (this gobj is the
 *             email service of webstats), the mail says that the day is
 *             not over, and the day is not stored.
 *
 *          The second run is posted to ourselves: EV_REPORT_READY is
 *          published from inside the run, before webstats is idle again.
 *          Between the two runs the memory of the first one is freed: what
 *          is left is less than half of what the run held when it
 *          published (checked only with CONFIG_DEBUG_TRACK_MEMORY, the
 *          one build that counts the memory). Up to 7.32.13 the maps of
 *          a run stayed until the next run.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#include <c_webstats.h>
#include "c_test_report_ready.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BASE        "/tmp/test_webstats_report_ready"
#define DAY         "2026-09-01"
#define REQUESTS    24
#define OWN_YUNOS   2                   // requests with the user agent of a yuno, from two addresses
#define VISITORS    2                   // max_visitors, as main_report_ready.c sets it
#define CLIENTS     10                  // the addresses not internal, of lines not skipped
#define ERRORS      6
#define TOP_N       4                   // as main_report_ready.c sets it
#define MAX_VHOSTS  5                   // as main_report_ready.c sets it

#define EURO        "\xe2\x82\xac"      // a character of three bytes
#define CUT_MARK    "\xe2\x80\xa6"      // "…", the end of a key that was cut
#define MAX_SIGNATURE   511             // bytes of a signature, webstats' cap
#define MAX_SAMPLE      512             // bytes of a sample, webstats' cap
#define MAX_KEY         512             // bytes of a key, webstats' cap
#define LONG_LINE       300000          // bytes of a line, above max_line_size (256 KB)
#define PADDED_LINE     120000          // bytes of the user agent of a probe, as nginx can write it
#define REPLACEMENT     "\xef\xbf\xbd"   // U+FFFD, for a byte that is no character

#define BROWSER     "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 " \
                    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
#define HEADLESS    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 " \
                    "(KHTML, like Gecko) HeadlessChrome/159.0.8154.6 Safari/537.36"
#define PLAYWRIGHT  "Mozilla/5.0 (X11; Linux x86_64; rv:142.0) Gecko/20100101 " \
                    "Firefox/142.0 Playwright"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int write_file(hgobj gobj, const char *name, const char *content);
PRIVATE int write_access_log(hgobj gobj);
PRIVATE int write_error_log(hgobj gobj);
PRIVATE int ask_report_day(hgobj gobj);
PRIVATE int check_stalled_rotation(hgobj gobj);
PRIVATE void check_first_report(hgobj gobj, json_t *kw);
PRIVATE int write_log_of_today(hgobj gobj);
PRIVATE void check_today(hgobj gobj, json_t *kw);
PRIVATE BOOL is_cut_key(const char *key);
PRIVATE BOOL is_time_or_empty(const char *at);
PRIVATE json_int_t cuts_of(hgobj gobj, json_t *kw, const char *counter);
PRIVATE json_int_t dropped_of(hgobj gobj, json_t *kw, const char *counter);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
GOBJ_DEFINE_EVENT(EV_SECOND_RUN);
GOBJ_DEFINE_EVENT(EV_RUN_TODAY);

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
PRIVATE const trace_level_t s_user_trace_level[16] = {
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj webstats;
    int runs;
    size_t mem_before;      // before the first run
    size_t mem_held;        // while the first run publishes its report
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    write_access_log(gobj);
    write_error_log(gobj);

    priv->webstats = gobj_find_service("webstats", TRUE);
    gobj_subscribe_event(priv->webstats, EV_REPORT_READY, 0, gobj);

    priv->mem_before = get_cur_system_memory();
    ask_report_day(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_unsubscribe_event(priv->webstats, EV_REPORT_READY, 0, gobj);

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Write a log file of the test
 ***************************************************************************/
PRIVATE int write_file(hgobj gobj, const char *name, const char *content)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), BASE, "logs", name, NULL);

    FILE *file = fopen(path, "w");
    if(!file) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write a log file of the test",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    fputs(content, file);
    fclose(file);
    return 0;
}

/***************************************************************************
 *  The access log of the day: REQUESTS requests.
 *
 *  - Three of the combined format (no $host, so the vhost "-"): a page,
 *    and a script fetched by a browser and by a headless browser.
 *  - Three for a path of 606 bytes, "/long-" and 200 characters of three
 *    bytes, as nginx writes it with escape=none: two 404 of a.example and
 *    one 502 of b.example.
 *  - One page of each of c.example, d.example, e.example and f.example.
 *
 *  So the vhosts are "-" (the most), a.example (2) and five names of one
 *  request. The run keeps the first MAX_VHOSTS names: "-", a, b, c and d;
 *  e and f come past the cap, and their requests go to other_vhosts. The
 *  busiest TOP_N are "-", a.example, b.example and c.example, the first
 *  seen of the names of one request, and d.example is the rest.
 ***************************************************************************/
PRIVATE int write_access_log(hgobj gobj)
{
    gbuffer_t *gbuf = gbuffer_create(8*1024, 2*1024*1024);
    if(!gbuf) {
        // Error already logged
        return -1;
    }

    gbuffer_printf(gbuf, "%s",
        "203.0.113.1 - - [01/Sep/2026:10:00:00 +0200] \"GET / HTTP/1.1\" 200 123 \"-\" \"Mozilla/5.0\"\n"
        "203.0.113.2 - - [01/Sep/2026:10:00:01 +0200] \"GET /app.js HTTP/1.1\" 200 123 \"-\" \"" BROWSER "\"\n"
        "203.0.113.3 - - [01/Sep/2026:10:00:02 +0200] \"GET /app.js HTTP/1.1\" 200 123 \"-\" \"" HEADLESS "\"\n"
    );

    const char *long_lines[] = {
        "404 0 \"-\" \"Mozilla/5.0\" \"a.example\"",
        "404 0 \"-\" \"Mozilla/5.0\" \"a.example\"",
        "502 0 \"-\" \"Mozilla/5.0\" \"b.example\"",
        0
    };
    for(int l = 0; long_lines[l]; l++) {
        gbuffer_printf(gbuf, "203.0.113.4 - - [01/Sep/2026:10:00:0%d +0200] \"GET /long-", 3 + l);
        for(int i = 0; i < 200; i++) {
            gbuffer_printf(gbuf, "%s", EURO);
        }
        gbuffer_printf(gbuf, " HTTP/1.1\" %s\n", long_lines[l]);
    }

    gbuffer_printf(gbuf, "%s",
        "203.0.113.5 - - [01/Sep/2026:10:00:06 +0200] \"GET / HTTP/1.1\" 200 10 \"-\" \"Mozilla/5.0\" \"c.example\"\n"
        "203.0.113.5 - - [01/Sep/2026:10:00:07 +0200] \"GET / HTTP/1.1\" 200 10 \"-\" \"Mozilla/5.0\" \"d.example\"\n"
        "203.0.113.5 - - [01/Sep/2026:10:00:14 +0200] \"GET / HTTP/1.1\" 200 10 \"-\" \"Mozilla/5.0\" \"e.example\"\n"
        "203.0.113.5 - - [01/Sep/2026:10:00:15 +0200] \"GET / HTTP/1.1\" 200 10 \"-\" \"Mozilla/5.0\" \"f.example\"\n"
    );

    /*
     *  A scanner that sends a Basic user with a '[', as nginx 1.31 writes
     *  it (the user ends at the first ':').
     */
    gbuffer_printf(gbuf, "%s",
        "203.0.113.6 - [ [01/Sep/2026:10:00:08 +0200] \"GET /.env HTTP/1.1\" 404 0 \"-\" \"scanner\"\n"
        "203.0.113.6 - [31/Aug/2026 [01/Sep/2026:10:00:09 +0200] \"GET /.git/config HTTP/1.1\" 404 0 \"-\" \"scanner\"\n"
    );

    /*
     *  A probe with a padded user agent. With the default buffers of nginx
     *  a line reaches some 120 KB (a byte above 126 is written as 4). Up to
     *  7.32.13 a line longer than 64 KB was skipped, so the scanner was not
     *  in the probes.
     */
    gbuffer_printf(gbuf, "%s",
        "203.0.113.9 - - [01/Sep/2026:10:00:16 +0200] \"GET /.aws/credentials HTTP/1.1\" 404 0 \"-\" \""
    );
    for(int i = 0; i < PADDED_LINE; i++) {
        gbuffer_append_char(gbuf, 'B');
    }
    gbuffer_printf(gbuf, "%s", "\"\n");

    /*
     *  Two lines longer than max_line_size (256 KB): skipped.
     */
    for(int l = 0; l < 2; l++) {
        gbuffer_printf(gbuf, "%s",
            "203.0.113.7 - - [01/Sep/2026:10:00:10 +0200] \"GET / HTTP/1.1\" 200 0 \"-\" \""
        );
        for(int i = 0; i < LONG_LINE; i++) {
            gbuffer_append_char(gbuf, 'A');
        }
        gbuffer_printf(gbuf, "%s", "\"\n");
    }

    /*
     *  And a line after them, in the same chunk: it must be read.
     */
    gbuffer_printf(gbuf, "%s",
        "203.0.113.5 - - [01/Sep/2026:10:00:11 +0200] \"GET /after HTTP/1.1\" 200 10 \"-\" \"Mozilla/5.0\"\n"
    );

    /*
     *  A browser at an address of internal_networks, and a QA run of
     *  Playwright with Firefox, whose user agent is a Firefox's with the
     *  mark: no visitor.
     */
    gbuffer_printf(gbuf, "%s",
        "198.51.100.7 - - [01/Sep/2026:10:00:12 +0200] \"GET /app.css HTTP/1.1\" 200 10 \"-\" \"" BROWSER "\"\n"
        "203.0.113.8 - - [01/Sep/2026:10:00:13 +0200] \"GET /app.js HTTP/1.1\" 200 10 \"-\" \"" PLAYWRIGHT "\"\n"
    );

    /*
     *  Two more visitors, and max_visitors is 2. 203.0.113.10 is the second
     *  visitor, and it also draws a page of a.example: the third pair of a
     *  vhost and a visitor, past the cap of the pairs (max_visitors too).
     *  203.0.113.11 is past the cap of the visitors: its fetch adds to
     *  visitors.past_cap. Up to 7.32.13 a run kept 200000 visitors, a
     *  fingerprint of each in the record, and 200000 visitors in the map of
     *  each vhost.
     */
    gbuffer_printf(gbuf, "%s",
        "203.0.113.10 - - [01/Sep/2026:10:00:17 +0200] \"GET /app.js HTTP/1.1\" 200 10 \"-\" \"" BROWSER "\"\n"
        "203.0.113.10 - - [01/Sep/2026:10:00:18 +0200] \"GET /app.js HTTP/1.1\" 200 10 \"-\" \"" BROWSER "\" \"a.example\"\n"
        "203.0.113.11 - - [01/Sep/2026:10:00:19 +0200] \"GET /app.css HTTP/1.1\" 200 10 \"-\" \"" BROWSER "\"\n"
    );

    /*
     *  Ours with no entry in internal_networks: two yunos at public
     *  addresses, known by their user agent, and a browser at a private, a
     *  loopback and a link-local address. No client and no visitor.
     */
    gbuffer_printf(gbuf, "%s",
        "203.0.113.20 - - [01/Sep/2026:10:00:20 +0200] \"GET /own.js HTTP/1.1\" 200 10 \"-\" \"yuneta-7.34.53\"\n"
        "2001:db8::20 - - [01/Sep/2026:10:00:21 +0200] \"GET /own.js HTTP/1.1\" 200 10 \"-\" \"yuneta-7.34.53\"\n"
        "192.168.1.20 - - [01/Sep/2026:10:00:22 +0200] \"GET /own.js HTTP/1.1\" 200 10 \"-\" \"" BROWSER "\"\n"
        "::1 - - [01/Sep/2026:10:00:23 +0200] \"GET /own.js HTTP/1.1\" 200 10 \"-\" \"" BROWSER "\"\n"
        "fe80::20 - - [01/Sep/2026:10:00:24 +0200] \"GET /own.js HTTP/1.1\" 200 10 \"-\" \"" BROWSER "\"\n"
    );

    gbuffer_append_char(gbuf, 0);
    int ret = write_file(gobj, "access.log", gbuffer_cur_rd_pointer(gbuf));
    GBUFFER_DECREF(gbuf)
    return ret;
}

/***************************************************************************
 *  The error log of the day: a reload, and the six errors.
 *
 *  nginx writes the error log as it is, with no escaping: the path of a
 *  request for "/x%E2%82%AC..." is written as text of three-byte
 *  characters, and one for "/%22%22..." as quotes.
 *
 *  - The long path: its signature, "[error] open() \"/srv/www/x" (26 bytes)
 *    and the characters, reaches the cap of 511 bytes two bytes into a
 *    character; its sample, the first 512 bytes of the line, too.
 *  - The quotes: each one is 6 bytes in the mail (&quot;). 330 of them
 *    and the start of the signature are 2010 bytes, and the escape of the
 *    mail stops at 2041: 31 bytes into the characters that follow, one
 *    byte into the eleventh one.
 ***************************************************************************/
PRIVATE int write_error_log(hgobj gobj)
{
    gbuffer_t *gbuf = gbuffer_create(4*1024, 64*1024);
    if(!gbuf) {
        // Error already logged
        return -1;
    }

    gbuffer_printf(gbuf, "%s",
        "2026/09/01 10:00:00 [notice] 1234#1234: signal process started\n"
        "2026/09/01 10:00:00 [warn] 1234#1234: the \"user\" directive makes sense only if the "
        "master process runs with super-user privileges, ignored in /yuneta/bin/nginx/conf/nginx.conf:24\n"
        "2026/09/01 10:00:01 [error] 1234#1234: *5 open() \"/srv/www/missing.png\" failed "
        "(2: No such file or directory), client: 203.0.113.2, server: example.com, "
        "request: \"GET /missing.png HTTP/1.1\", host: \"example.com\"\n"
    );

    gbuffer_printf(gbuf, "%s", "2026/09/01 10:00:02 [error] 1234#1234: *6 open() \"/srv/www/x");
    for(int i = 0; i < 200; i++) {
        gbuffer_printf(gbuf, "%s", EURO);
    }
    gbuffer_printf(gbuf, "%s",
        "\" failed (2: No such file or directory), client: 203.0.113.2, server: example.com, "
        "request: \"GET /x HTTP/1.1\", host: \"example.com\"\n"
    );

    gbuffer_printf(gbuf, "%s", "2026/09/01 10:00:03 [error] 1234#1234: *7 open() \"/srv/www/");
    for(int i = 0; i < 330; i++) {
        gbuffer_printf(gbuf, "%s", "\"");
    }
    for(int i = 0; i < 40; i++) {
        gbuffer_printf(gbuf, "%s", EURO);
    }
    gbuffer_printf(gbuf, "%s",
        "\" failed (2: No such file or directory), client: 203.0.113.2, server: example.com, "
        "request: \"GET /q HTTP/1.1\", host: \"example.com\"\n"
    );

    /*
     *  An overlong '.' (C0 AE) of a traversal probe, decoded by nginx: no
     *  UTF-8.
     */
    gbuffer_printf(gbuf, "%s",
        "2026/09/01 10:00:04 [error] 1234#1234: *8 open() \"/srv/www/\xc0\xae\xc0\xae/etc/passwd\" "
        "failed (2: No such file or directory), client: 203.0.113.6, server: example.com, "
        "request: \"GET /%C0%AE%C0%AE/etc/passwd HTTP/1.1\", host: \"example.com\"\n"
    );

    /*
     *  A request with a newline (%0A) in its path splits its error line in
     *  two, and the visitor writes the second one: a date of the day, then
     *  text of three-byte characters where the time goes. Byte 11 is inside
     *  a character. Up to 7.32.13 the time was taken from there: no UTF-8,
     *  so the signature was not built, with an ERROR of 512 bytes of the
     *  line for each such request.
     */
    gbuffer_printf(gbuf, "%s",
        "2026/09/01 10:00:05 [error] 1234#1234: *9 open() \"/srv/www/x\n"
        "2026/09/01" EURO ":" EURO EURO EURO "\" failed (2: No such file or directory), "
        "client: 203.0.113.6, server: example.com, "
        "request: \"GET /x%0A2026/09/01%E2%82%AC:%E2%82%AC%E2%82%AC%E2%82%AC HTTP/1.1\", "
        "host: \"example.com\"\n"
    );

    gbuffer_append_char(gbuf, 0);
    int ret = write_file(gobj, "error.log", gbuffer_cur_rd_pointer(gbuf));
    GBUFFER_DECREF(gbuf)
    return ret;
}

/***************************************************************************
 *  The report of the first run: what it must say. Every difference is
 *  named in one error.
 ***************************************************************************/
PRIVATE void check_first_report(hgobj gobj, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_wrong = json_array();

    json_int_t requests = kw_get_int(gobj, kw, "totals`requests", -1, 0);
    if(requests != REQUESTS) {
        json_array_append_new(jn_wrong, json_sprintf("requests %ld, not %d", (long)requests, REQUESTS));
    }
    json_int_t visitors = kw_get_int(gobj, kw, "visitors`count", -1, 0);
    if(visitors != VISITORS) {
        json_array_append_new(jn_wrong, json_sprintf("visitors %ld, not %d", (long)visitors, VISITORS));
    }
    json_int_t clients = kw_get_int(gobj, kw, "totals`clients", -1, 0);
    if(clients != CLIENTS) {
        json_array_append_new(jn_wrong, json_sprintf("clients %ld, not %d", (long)clients, CLIENTS));
    }
    json_int_t errors = kw_get_int(gobj, kw, "errors`total", -1, 0);
    if(errors != ERRORS) {
        json_array_append_new(jn_wrong, json_sprintf("errors %ld, not %d", (long)errors, ERRORS));
    }

    /*
     *  Every error has its signature, and every signature its sample.
     */
    json_int_t distinct = kw_get_int(gobj, kw, "errors`distinct", -1, 0);
    if(distinct != ERRORS) {
        json_array_append_new(jn_wrong, json_sprintf("signatures %ld, not %d", (long)distinct, ERRORS));
    }
    json_t *jn_by_signature = kw_get_list(gobj, kw, "errors`by_signature", 0, 0);
    if((json_int_t)json_array_size(jn_by_signature) != TOP_N) {
        json_array_append_new(jn_wrong, json_sprintf("rows of signatures %d, not %d",
            (int)json_array_size(jn_by_signature), TOP_N
        ));
    }
    size_t idx;
    json_t *jn_row;
    json_array_foreach(jn_by_signature, idx, jn_row) {
        const char *signature = kw_get_str(gobj, jn_row, "signature", "", 0);
        const char *sample = kw_get_str(gobj, jn_row, "sample", "", 0);
        if(strlen(signature) > MAX_SIGNATURE) {
            json_array_append_new(jn_wrong, json_sprintf("a signature of %d bytes",
                (int)strlen(signature)
            ));
        }
        if(empty_string(sample) || strlen(sample) > MAX_SAMPLE) {
            json_array_append_new(jn_wrong, json_sprintf("a sample of %d bytes, signature '%.40s'",
                (int)strlen(sample), signature
            ));
        }
        const char *first = kw_get_str(gobj, jn_row, "first", "", 0);
        if(!is_time_or_empty(first) || !is_time_or_empty(kw_get_str(gobj, jn_row, "last", "", 0))) {
            json_array_append_new(jn_wrong, json_sprintf("a time '%s', signature '%.40s'",
                first, signature
            ));
        }
    }

    /*
     *  What a visitor writes is bounded: the long path is a key of MAX_KEY
     *  bytes at most, ended with the mark, and the record counts the cuts.
     */
    json_t *jn_first_404 = json_array_get(kw_get_list(gobj, kw, "top`not_found", 0, 0), 0);
    const char *key_404 = kw_get_str(gobj, jn_first_404, "key", "", 0);
    if(!is_cut_key(key_404) || kw_get_int(gobj, jn_first_404, "count", 0, 0) != 2) {
        json_array_append_new(jn_wrong, json_sprintf("the long 404 path: %d bytes, %ld requests, %s",
            (int)strlen(key_404), (long)kw_get_int(gobj, jn_first_404, "count", 0, 0),
            is_cut_key(key_404)? "cut" : "not cut"
        ));
    }
    const char *path_5xx = kw_get_str(gobj,
        json_array_get(kw_get_list(gobj, kw, "server_errors", 0, 0), 0), "path", "", 0
    );
    if(!is_cut_key(path_5xx)) {
        json_array_append_new(jn_wrong, json_sprintf("the path of the 5xx: %d bytes, not cut",
            (int)strlen(path_5xx)
        ));
    }
    if(cuts_of(gobj, kw, "paths") != 3 || cuts_of(gobj, kw, "not_found") != 2 ||
            cuts_of(gobj, kw, "server_errors") != 1) {
        json_array_append_new(jn_wrong, json_sprintf("cut_keys: paths %ld, not_found %ld, server_errors %ld",
            (long)cuts_of(gobj, kw, "paths"), (long)cuts_of(gobj, kw, "not_found"),
            (long)cuts_of(gobj, kw, "server_errors")
        ));
    }

    /*
     *  The run keeps MAX_VHOSTS names, the record the busiest TOP_N, and
     *  the rest is added up: the figures of the day add up.
     */
    json_t *jn_by_vhost = kw_get_dict(gobj, kw, "by_vhost", 0, 0);
    if(json_object_size(jn_by_vhost) != TOP_N ||
            !json_object_get(jn_by_vhost, "-") ||
            !json_object_get(jn_by_vhost, "a.example") ||
            !json_object_get(jn_by_vhost, "b.example") ||
            !json_object_get(jn_by_vhost, "c.example")) {
        json_array_append_new(jn_wrong, json_sprintf(
            "by_vhost holds %d names, not '-', a.example, b.example, c.example",
            (int)json_object_size(jn_by_vhost)
        ));
    }
    json_int_t vhost_requests = kw_get_int(gobj, kw, "other_vhosts`requests", 0, 0);
    const char *host;
    json_t *jn_vhost;
    json_object_foreach(jn_by_vhost, host, jn_vhost) {
        vhost_requests += kw_get_int(gobj, jn_vhost, "requests", 0, 0);
    }
    if(kw_get_int(gobj, kw, "other_vhosts`names", 0, 0) != 1 ||
            kw_get_int(gobj, kw, "other_vhosts`requests", 0, 0) != 3 ||
            kw_get_int(gobj, kw, "other_vhosts`past_cap", 0, 0) != 2 ||
            vhost_requests != REQUESTS) {
        json_array_append_new(jn_wrong, json_sprintf(
            "other_vhosts: %ld names, %ld requests, %ld past the cap; all vhosts %ld requests",
            (long)kw_get_int(gobj, kw, "other_vhosts`names", 0, 0),
            (long)kw_get_int(gobj, kw, "other_vhosts`requests", 0, 0),
            (long)kw_get_int(gobj, kw, "other_vhosts`past_cap", 0, 0),
            (long)vhost_requests
        ));
    }
    if(dropped_of(gobj, kw, "by_vhost") != 2) {
        json_array_append_new(jn_wrong, json_sprintf("truncated by_vhost: %ld dropped, not 2",
            (long)dropped_of(gobj, kw, "by_vhost")
        ));
    }

    /*
     *  The run keeps VISITORS visitors, and as many pairs of a vhost and a
     *  visitor: the fetch past each cap is in truncated, and the one of the
     *  third visitor in visitors.past_cap.
     */
    if(kw_get_int(gobj, kw, "visitors`past_cap", -1, 0) != 1 ||
            dropped_of(gobj, kw, "visitors") != 1 ||
            dropped_of(gobj, kw, "visitors_by_vhost") != 1 ||
            kw_get_int(gobj, json_object_get(jn_by_vhost, "-"), "visitors", -1, 0) != 2 ||
            kw_get_int(gobj, json_object_get(jn_by_vhost, "a.example"), "visitors", -1, 0) != 0) {
        json_array_append_new(jn_wrong, json_sprintf(
            "visitors: past_cap %ld, truncated visitors %ld and visitors_by_vhost %ld, "
            "visitors of '-' %ld and of a.example %ld",
            (long)kw_get_int(gobj, kw, "visitors`past_cap", -1, 0),
            (long)dropped_of(gobj, kw, "visitors"),
            (long)dropped_of(gobj, kw, "visitors_by_vhost"),
            (long)kw_get_int(gobj, json_object_get(jn_by_vhost, "-"), "visitors", -1, 0),
            (long)kw_get_int(gobj, json_object_get(jn_by_vhost, "a.example"), "visitors", -1, 0)
        ));
    }
    if(json_array_size(kw_get_list(gobj, kw, "visitor_keys", 0, 0)) != VISITORS) {
        json_array_append_new(jn_wrong, json_sprintf("%d visitor keys, not %d",
            (int)json_array_size(kw_get_list(gobj, kw, "visitor_keys", 0, 0)), VISITORS
        ));
    }

    /*
     *  Our yunos, known by their user agent, have a figure of their own.
     */
    if(kw_get_int(gobj, kw, "own_yunos`requests", -1, 0) != OWN_YUNOS ||
            kw_get_int(gobj, kw, "own_yunos`clients", -1, 0) != OWN_YUNOS ||
            json_array_size(kw_get_list(gobj, kw, "own_yunos`top_clients", 0, 0)) != OWN_YUNOS) {
        json_array_append_new(jn_wrong, json_sprintf("own_yunos: %ld requests from %ld addresses, not %d from %d",
            (long)kw_get_int(gobj, kw, "own_yunos`requests", -1, 0),
            (long)kw_get_int(gobj, kw, "own_yunos`clients", -1, 0),
            OWN_YUNOS, OWN_YUNOS
        ));
    }

    /*
     *  The top rows, most seen first, TOP_N at most.
     */
    json_t *jn_top_paths = kw_get_list(gobj, kw, "top`paths", 0, 0);
    json_int_t previous = -1;
    json_array_foreach(jn_top_paths, idx, jn_row) {
        json_int_t count = kw_get_int(gobj, jn_row, "count", 0, 0);
        if(previous >= 0 && count > previous) {
            json_array_append_new(jn_wrong, json_sprintf("top paths out of order at row %d", (int)idx));
        }
        previous = count;
    }
    if(json_array_size(jn_top_paths) != TOP_N) {
        json_array_append_new(jn_wrong, json_sprintf("top paths has %d rows, not %d",
            (int)json_array_size(jn_top_paths), TOP_N
        ));
    }

    /*
     *  The scanner with a '[' in its user: its two probes are of the day,
     *  at their own hour. And the probe of 120 KB is read: 3 probes from 2
     *  clients.
     */
    if(kw_get_int(gobj, kw, "probes`requests", 0, 0) != 3 ||
            kw_get_int(gobj, kw, "probes`clients", 0, 0) != 2) {
        json_array_append_new(jn_wrong, json_sprintf("probes %ld from %ld clients, not 3 from 2",
            (long)kw_get_int(gobj, kw, "probes`requests", 0, 0),
            (long)kw_get_int(gobj, kw, "probes`clients", 0, 0)
        ));
    }
    json_int_t at_ten = json_integer_value(json_array_get(kw_get_list(gobj, kw, "by_hour", 0, 0), 10));
    if(at_ten != REQUESTS) {
        json_array_append_new(jn_wrong, json_sprintf("requests at 10h %ld, not %d", (long)at_ten, REQUESTS));
    }

    /*
     *  The lines the reader did not take as they were: counted per file.
     */
    json_int_t too_long = 0;
    json_int_t not_utf8 = 0;
    json_array_foreach(kw_get_list(gobj, kw, "sources", 0, 0), idx, jn_row) {
        too_long += kw_get_int(gobj, jn_row, "too_long", 0, 0);
        not_utf8 += kw_get_int(gobj, jn_row, "not_utf8", 0, 0);
    }
    if(too_long != 2 || not_utf8 != 1) {
        json_array_append_new(jn_wrong, json_sprintf("too_long %ld (not 2), not_utf8 %ld (not 1)",
            (long)too_long, (long)not_utf8
        ));
    }
    BOOL repaired = FALSE;
    json_array_foreach(jn_by_signature, idx, jn_row) {
        if(strstr(kw_get_str(gobj, jn_row, "signature", "", 0), REPLACEMENT)) {
            repaired = TRUE;
        }
    }
    if(!repaired) {
        json_array_append_new(jn_wrong, json_string("no signature of the line that is not UTF-8"));
    }

    /*
     *  The mail of the day, as it would be sent.
     */
    json_t *jn_resp = gobj_command(priv->webstats, "preview-report report_date=" DAY, 0, gobj);
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    json_t *jn_html = kw_get_dict_value(gobj, jn_resp, "data", 0, 0);
    if(result < 0 || !json_is_string(jn_html) || json_string_length(jn_html) == 0) {
        json_array_append_new(jn_wrong, json_sprintf("preview-report gave no body (result %d): %s",
            result, kw_get_str(gobj, jn_resp, "comment", "", 0)
        ));
    } else if(!strstr(json_string_value(jn_html), "at least 2 visitors")) {
        json_array_append_new(jn_wrong, json_string("the mail does not say 'at least 2 visitors'"));
    } else if(!strstr(json_string_value(jn_html), "2 requests of our yunos, from 2 addresses")) {
        json_array_append_new(jn_wrong, json_string("the mail does not count the requests of our yunos"));
    }
    JSON_DECREF(jn_resp)

    if(json_array_size(jn_wrong) == 0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "First run published the day",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "First run published a wrong report",
            "wrong",        "%j", jn_wrong,
            NULL
        );
    }
    JSON_DECREF(jn_wrong)
}

/***************************************************************************
 *  A key that webstats cut: MAX_KEY bytes at most, ended with the mark.
 ***************************************************************************/
PRIVATE BOOL is_cut_key(const char *key)
{
    size_t len = strlen(key);
    size_t mark = strlen(CUT_MARK);

    return len <= MAX_KEY && len > mark && strcmp(key + len - mark, CUT_MARK) == 0;
}

/***************************************************************************
 *  The time of a signature: "HH:MM:SS", or empty when the line had none.
 ***************************************************************************/
PRIVATE BOOL is_time_or_empty(const char *at)
{
    if(empty_string(at)) {
        return TRUE;
    }
    if(strlen(at) != 8 || at[2] != ':' || at[5] != ':') {
        return FALSE;
    }
    for(int i = 0; i < 8; i++) {
        if(i != 2 && i != 5 && (at[i] < '0' || at[i] > '9')) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  How many keys of a counter the record says were dropped at its cap.
 ***************************************************************************/
PRIVATE json_int_t dropped_of(hgobj gobj, json_t *kw, const char *counter)
{
    size_t idx;
    json_t *jn_entry;
    json_array_foreach(kw_get_list(gobj, kw, "truncated", 0, 0), idx, jn_entry) {
        if(strcmp(kw_get_str(gobj, jn_entry, "counter", "", 0), counter) == 0) {
            return kw_get_int(gobj, jn_entry, "dropped", 0, 0);
        }
    }
    return 0;
}

/***************************************************************************
 *  How many keys of a counter the record says were cut.
 ***************************************************************************/
PRIVATE json_int_t cuts_of(hgobj gobj, json_t *kw, const char *counter)
{
    size_t idx;
    json_t *jn_entry;
    json_array_foreach(kw_get_list(gobj, kw, "cut_keys", 0, 0), idx, jn_entry) {
        if(strcmp(kw_get_str(gobj, jn_entry, "counter", "", 0), counter) == 0) {
            return kw_get_int(gobj, jn_entry, "cut", 0, 0);
        }
    }
    return 0;
}

/***************************************************************************
 *  report-day DAY, not mailed
 ***************************************************************************/
PRIVATE int ask_report_day(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->webstats, "report-day report_date=" DAY " send=0", 0, gobj);
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    JSON_DECREF(jn_resp)
    if(result < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "report-day refused",
            NULL
        );
        set_yuno_must_die();
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The access log with one request of now. The month is written by hand:
 *  %b follows the locale.
 ***************************************************************************/
PRIVATE int write_log_of_today(hgobj gobj)
{
    const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);

    char line[512];
    snprintf(line, sizeof(line),
        "203.0.113.30 - - [%02d/%s/%04d:%02d:%02d:%02d +0000] \"GET / HTTP/1.1\" 200 10 \"-\" \"Mozilla/5.0\"\n",
        tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec
    );
    return write_file(gobj, "access.log", line);
}

/***************************************************************************
 *  The report of send-today: published, and not in the store
 ***************************************************************************/
PRIVATE void check_today(hgobj gobj, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw_get = json_pack("{s:s}", "report_date", kw_get_str(gobj, kw, "date", "", 0));
    json_t *jn_resp = gobj_command(priv->webstats, "get-report", kw_get, gobj);
    BOOL stored = kw_get_int(gobj, jn_resp, "result", 0, 0) >= 0;
    JSON_DECREF(jn_resp)

    json_int_t requests = kw_get_int(gobj, kw, "totals`requests", -1, 0);

    if(requests == 1 && !stored) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Today was published and not stored",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "send-today published a wrong report, or stored it",
            "requests",     "%ld", (long)requests,
            "stored",       "%d", stored,
            NULL
        );
    }
}

/***************************************************************************
 *  A stalled rotation: the live access log three hours older than its
 *  '.1', as when the web server never reopened its log. list-sources
 *  answers an error that names both files and the gap, in English.
 *  Up to 7.32.13 that answer was in Spanish.
 ***************************************************************************/
PRIVATE int check_stalled_rotation(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char live[PATH_MAX];
    char rotated[PATH_MAX];
    if(!build_path(live, sizeof(live), BASE, "logs", "access.log", NULL)) {
        return -1;  // Error already logged
    }
    if(!build_path(rotated, sizeof(rotated), BASE, "logs", "access.log.1", NULL)) {
        return -1;  // Error already logged
    }

    time_t now = time(NULL);
    struct timeval tv_live[2] = {{now - 3*3600, 0}, {now - 3*3600, 0}};
    struct timeval tv_rotated[2] = {{now, 0}, {now, 0}};
    if(utimes(live, tv_live) < 0 || utimes(rotated, tv_rotated) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot set the times of the access log of the test",
            "errno",        "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    char expected[2*PATH_MAX + 512];
    snprintf(expected, sizeof(expected),
        "%s: 1 stalled log rotation(s). '%s' is 3 hours newer than '%s': "
        "the web server never reopened its log, it still writes to the rotated file",
        gobj_yuno_role_plus_name(),
        rotated,
        live
    );

    json_t *jn_resp = gobj_command(priv->webstats, "list-sources", 0, gobj);
    int result = (int)kw_get_int(gobj, jn_resp, "result", 0, KW_REQUIRED);
    const char *comment = kw_get_str(gobj, jn_resp, "comment", "", 0);
    int ret = 0;
    if(result != -1 || strcmp(comment, expected) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "list-sources did not answer the stalled rotation as expected",
            "result",       "%d", result,
            "comment",      "%s", comment,
            "expected",     "%s", expected,
            NULL
        );
        ret = -1;
    } else {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "list-sources answered the stalled rotation",
            NULL
        );
    }
    JSON_DECREF(jn_resp)
    return ret;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A run ended: the report it publishes
 ***************************************************************************/
PRIVATE int ac_report_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t requests = kw_get_int(gobj, kw, "totals`requests", -1, 0);
    priv->runs++;

    if(priv->runs == 1) {
        priv->mem_held = get_cur_system_memory();
        check_first_report(gobj, kw);

        /*
         *  The day stored again with a top-level "gbuffer" key, as a
         *  foreign or tampered record would have it: the second run keeps
         *  it and publishes it. Up to 7.30.17 the publish increfed it as a
         *  kw, gbuffer_incref() of the integer: SIGSEGV.
         */
        hgobj gobj_tranger = gobj_find_service("tranger_webstats", TRUE);
        json_t *tranger = gobj_tranger? gobj_read_pointer_attr(gobj_tranger, "tranger") : NULL;
        json_t *poisoned = json_deep_copy(kw);
        json_object_set_new(poisoned, "gbuffer", json_integer(4096));
        md2_record_ex_t md = {0};
        if(!tranger || tranger2_append_record(tranger, "daily_stats", 0, 0, &md, poisoned) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "The day with a gbuffer key was not stored",
                NULL
            );
        }

        write_file(gobj, "access.log", "");
        write_file(gobj, "error.log", "");
        gobj_post_event(gobj, EV_SECOND_RUN, 0, gobj);

    } else if(priv->runs == 2) {
        if(requests == REQUESTS) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Second run published the stored day",
                NULL
            );
            check_stalled_rotation(gobj);   // Error already logged
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Second run published the empty report, not the stored one",
                "requests",     "%ld", (long)requests,
                NULL
            );
        }
        gobj_post_event(gobj, EV_RUN_TODAY, 0, gobj);

    } else {
        check_today(gobj, kw);
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The first run is over: the same day again, with nothing to read
 ***************************************************************************/
PRIVATE int ac_second_run(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *  The first run is over: its maps and its record are freed. What is
     *  left is the store's (31 KB here), less than half of what the run
     *  held when it published (143 KB). Up to 7.32.13 the run left all of
     *  it until the next run, a day later: the peak of a day under attack
     *  stayed reserved.
     *  Only a build with CONFIG_DEBUG_TRACK_MEMORY counts the memory:
     *  without it get_cur_system_memory() is always 0, and there is
     *  nothing to compare.
     */
#ifdef CONFIG_DEBUG_TRACK_MEMORY
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t left = get_cur_system_memory() - priv->mem_before;
    size_t held = priv->mem_held - priv->mem_before;
    if(held == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The memory of the run is not counted",
            NULL
        );
    } else if(left >= held / 2) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The run left its maps behind",
            "left",         "%lu", (unsigned long)left,
            "held",         "%lu", (unsigned long)held,
            NULL
        );
    }
#endif

    ask_report_day(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The report of today, so far
 ***************************************************************************/
PRIVATE int ac_run_today(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    write_log_of_today(gobj);

    json_t *jn_resp = gobj_command(priv->webstats, "send-today", 0, gobj);
    if(kw_get_int(gobj, jn_resp, "result", -1, 0) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "send-today refused",
            NULL
        );
        set_yuno_must_die();
    }
    JSON_DECREF(jn_resp)

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The mail of send-today: the only run that sends one
 ***************************************************************************/
PRIVATE int ac_send_email(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *subject = kw_get_str(gobj, kw, "subject", "", 0);
    const char *body = kw_get_str(gobj, kw, "body", "", 0);

    if(strstr(subject, "(so far): 1 requests") && strstr(body, "The day is not over")) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The mail of today says that the day is not over",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A wrong mail of today",
            "subject",      "%s", subject,
            NULL
        );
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
    .mt_create = mt_create,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_REPORT_READY);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass ALREADY created",
            "gclass",       "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_idle[] = {
        {EV_REPORT_READY,           ac_report_ready,            0},
        {EV_SECOND_RUN,             ac_second_run,              0},
        {EV_RUN_TODAY,              ac_run_today,               0},
        {EV_SEND_EMAIL,             ac_send_email,              0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_REPORT_READY,   0},
        {EV_SECOND_RUN,     0},
        {EV_RUN_TODAY,      0},
        {EV_SEND_EMAIL,     0},
        {0, 0}
    };

    /*----------------------------------------*
     *          Create the gclass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        0,  // command_table,
        s_user_trace_level,
        0   // gcflag_t
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_test_report_ready(void)
{
    return create_gclass(C_TEST_REPORT_READY);
}
