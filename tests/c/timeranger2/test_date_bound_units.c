/****************************************************************************
 *          test_date_bound_units.c
 *
 *  A time bound given as a DATE ("2000-01-02T00:00:00+0000") is read in
 *  seconds and taken to the unit of its axis: milliseconds for `t` on an
 *  sf_t_ms topic, for `tm` on an sf_tm_ms one. Up to 7.27.4 get_segments()
 *  asked sf_tm_ms for the `t` bounds too: on a topic with t in ms and tm in
 *  seconds a date in from_t/to_t was compared as seconds against ms (it
 *  selected every row, or none), and the reverse on a topic with tm in ms.
 *  An END bound takes its whole second: `to_t` 23:59:59 holds a record at
 *  23:59:59.500 of an axis in ms (it was 23:59:59.000, and lost it).
 *
 *  A text time, as a bound and as a tkey, is read by ONE rule,
 *  tranger2_time_of_text(): "" is no time
 *  (no bound, no tkey value); the text of a JSON integer,
 *  -?(0|[1-9][0-9]*), is that integer in the unit of its axis; a text
 *  written as another number (" 5", "5 ", "10.5", "007", "+5", "1E5", or
 *  with a decimal comma, "1,5", or digits in groups, "5 5") is refused; any other text is a date, and
 *  one that is no date is refused. A json string is judged whole
 *  (tranger2_time_of_json_text()): one with a NUL inside is refused,
 *  "5\u0000junk" was the tkey 5. Each refusal logs
 *  a WARNING. Up to 7.29.3 approxidate() read a text that is no date as
 *  NOW in silence, and a bound with no 'T' was cut by strtoll() ("garbage"
 *  was no bound, "2000-01-02 00:00:00 +0000" the time 2000, " 5" 5, "10.5"
 *  10). An unreleased version read " 5" and "10.5" as dates (the 5th,
 *  May 10) in silence,
 *  refused "" (no bound until then) and every integer text in a tkey
 *  ("1761000000000" was a bound, and no tkey), and took "007" as 7.
 *
 *  A word more does not save a misreading: ",5", "5,", "1,5 days
 *  ago", "2026,10,01", "5 5 ago", "2026 10 01 10:00" are refused, and day
 *  month year ("01 10 2026", refused for a while) and a day and a year after a
 *  month ("Oct 1, 2026") are dates.
 *
 *  And not more than that: the hour of "3 pm" ends a run of digits
 *  ("Oct 1 2026 3 pm", refused for a while, is a date); the decimal comma of
 *  the seconds ("2026-10-01T10:00:00,500Z"), a comma before a clock time
 *  ("2026-10-01,10:00") and a two-digit year after a month name ("Oct 1
 *  26") are dates too; a day and a year after a word that is no month
 *  name ("yesterday 1 2026", read as September 30) are refused.
 *
 *  The words are those of the reader: letters and digits that touch are
 *  two ("1 2thu", "Oct1 5 friday", "5the5" are refused), and so are the
 *  parts of a date with a month name between '-' or '/' ("Oct-1 5"); a
 *  comment is passed over. An ordinal is a day ("Oct 1st 2026 3 pm" is a
 *  date; "5th 2026", "5th 2" are not), after a day and a month name only
 *  a year of 4 or 2 digits follows ("1 Oct 5" was 2005-10-01), any blank
 *  parts a count from its am/pm, and a year before a weekday is a year.
 *
 *  A comment parts a count from its am/pm as a blank does ("Oct 1 5
 *  (CEST) pm" was 2005-10-01); epoch seconds with a comment are a date
 *  ("1761000000 (UTC)" was refused for a while); a weekday names a day the
 *  text must say ("monday 10:00" was today, "2026 Thu" today in 2026); a
 *  number alone after "at" is an hour with no half of the day ("Oct 1 at
 *  10" was 2010-10-01).
 *
 *  After "at" (or "at the") no number alone is a date, of any value ("Oct
 *  1 at 24" was 2024-10-01, "at 10.30" October 30), but a day before a
 *  month name is ("at 5 Oct 2026", refused for a while); epoch seconds
 *  with a blank or a mark and no comment are a number, refused (",
 *  1761000000", "_1761000000", as " 1761000000"); a count of zero and
 *  "now" are today ("0 days ago Wed" on a Wednesday, refused for a
 *  while); "ago" with no count before it is no date ("5 (days) ago" was
 *  the 5th). A text longer than 256 bytes is refused: a long hostile one
 *  took approxidate_careful() seconds; but the text of a JSON integer is
 *  an integer, of any length, and past what a time holds it is -2.
 *
 *  "ago" follows its count ("1 day 5 ago" was October 4); right after
 *  "at", "15h" and "10h30" are clock times ("at 15h" was 15 hours back)
 *  and any other count with a unit is no date; "at 5 of October" is a
 *  date; a weekday beside "now", "today" or a count back of zero is
 *  today's, and a text says one ("now Mon" and "Mon Thu now" were today);
 *  after "at" a date of numbers with dots needs a year of 4 digits ("at
 *  10.30.00" was 2000-10-30).
 *
 *  No count back right after "at", with a minus sign or "last" either
 *  ("at -1d", "at last friday" were read); "last" goes with no am/pm
 *  ("last pm" was 13:00); am/pm only with an hour of 12 ("at 15h am",
 *  "15:00 am" were 15:00); "never" is a whole text ("now never" was the
 *  epoch); "today noon" is today's noon (before noon it was yesterday's).
 *
 *  A local time that a change of hour repeats is its first one, whatever
 *  text was read before it (in Madrid "2026-10-25 02:30" was 02:30 +0100
 *  after a text of the 26th); am/pm needs an hour ("today pm" was 23:00
 *  at 11:00); after "at" a time of day or a date ("at yesterday" was
 *  read); "never" with a zone is no date ("never (+0200)" was the epoch);
 *  "12 noon" is noon, and ends a run of digits ("Oct 1 2026 at 12 noon"
 *  was refused); an offset after a date or a day is its zone ("yesterday
 *  +0000" was refused, "yesterday UTC" read).
 *
 *  A sign glued to the digits of a date with only a day before it is no
 *  zone ("2026-10-01-10:00" was October 2 at the time of now in Madrid);
 *  it is one right after the digits of a clock time
 *  ("2026-10-01T10:00-05:00"), and after a clock time, noon or epoch
 *  seconds said before it, where no clock time can follow ("10:00
 *  2026-10-01-0500", "noon 2026-10-01-0500", "@1790000000-0500",
 *  "1790000000-0500", refused while "1790000000+0200" was read); a minus
 *  sign, a count and its unit is a duration there too ("10:00
 *  2026-10-01-1d" was refused, the -1 read as a zone), but four digits
 *  after a clock time are its offset ("10:00 -0500 hours" was 500 hours
 *  back); 12 digits with a sign after them are no date
 *  ("202610011000-0500" was the year 8390); with no clock time
 *  an offset outside -12:00..+14:00 is no date ("now-2026" was read); a
 *  count right after a month name, with no day, is no date ("Jan 1 pm"
 *  was January 21 at 13:00). An offset or a zone name with a clock time
 *  is checked against the time it says, in UTC.
 *
 *  The tools: tr2search -r and tr2list -r list, topic by topic,
 *  what each lists on that topic alone. Up to 7.29.3 tr2search handed every topic one
 *  match_cond, and the open of the first wrote the date into it in ITS
 *  unit: a topic in ms after one in seconds listed every record.
 *
 *  The tools trim a record with -f, and tr2list matches its --filter, as
 *  the json it is: a record on disk with a top-level "gbuffer" key is
 *  listed. Up to 7.30.17 they trimmed it as a kw, whose decref took the
 *  integer for a gbuffer, and the tool crashed.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP "test_date_bound_units"

#define DATABASE    "tr_date_bound_units"
#define TOPIC_T_MS  "topic_t_ms"    // t in ms, tm in seconds
#define TOPIC_TM_MS "topic_tm_ms"   // t in seconds, tm in ms
#define DATABASE_GBUFFER "tr_tools_gbuffer_record"
#define TOPIC_GBUFFER    "topic_gbuffer"
#define DATABASE_RKEY    "tr_tools_rkey"
#define TOPIC_RKEY       "topic_rkey"
#define DATABASE_MASKS   "tr_tools_masks"
#define TOPIC_MASKS      "topic_masks"
#define DAY1        946684800       // 2000-01-01
#define DAY_SECS    86400

/*
 *  The tr2search and tr2list of this checkout, given by CMakeLists.txt
 */
#ifndef TR2SEARCH_BIN
#error "TR2SEARCH_BIN is not defined: CMakeLists.txt defines it"
#endif
#ifndef TR2LIST_BIN
#error "TR2LIST_BIN is not defined: CMakeLists.txt defines it"
#endif
#ifndef TR2KEYS_BIN
#error "TR2KEYS_BIN is not defined: CMakeLists.txt defines it"
#endif

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE int expect(const char *what, const char *got, const char *expected);

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *create_topic(json_t *tranger, const char *topic_name, system_flag2_t system_flag)
{
    return tranger2_create_topic(
        tranger, topic_name, "id", "tm",
        json_pack("{s:s}", "filename_mask", "%Y-%m-%d"),
        system_flag,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0
    );
}

/*
 *  One record of day `d` (0, 1, 2), its t and its tm in the units of the topic
 */
PRIVATE void append_day(json_t *tranger, const char *topic_name, BOOL t_ms, BOOL tm_ms, int d, const char *content)
{
    uint64_t secs = DAY1 + (uint64_t)d*DAY_SECS + 3600;
    json_t *record = json_pack("{s:I, s:I, s:s}",
        "id", (json_int_t)1,
        "tm", (json_int_t)(tm_ms? secs*1000 : secs),
        "content", content
    );
    md2_record_ex_t md = {0};
    tranger2_append_record(tranger, topic_name, t_ms? secs*1000 : secs, 0, &md, record);
}

/*
 *  What a load of the key serves with `cond` (owned), as "<content> ..."
 */
PRIVATE void served(json_t *tranger, const char *topic_name, json_t *cond, char *bf, size_t bfsize)
{
    bf[0] = 0;
    json_t *data = json_array();
    json_t *it = tranger2_open_iterator(
        tranger, topic_name, "0000000000000000001", cond, NULL, "served", "", data, NULL
    );
    int idx; json_t *record;
    json_array_foreach(data, idx, record) {
        if(bf[0]) {
            strncat(bf, " ", bfsize - strlen(bf) - 1);
        }
        strncat(bf, kw_get_str(0, record, "content", "?", 0), bfsize - strlen(bf) - 1);
    }
    if(it) {
        tranger2_close_iterator(tranger, it);
    }
    JSON_DECREF(data)
}

PRIVATE int load_nothing(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record
)
{
    JSON_DECREF(jn_record)
    return 0;
}

/*
 *  The records a tool (tr2search, tr2list) lists from 2000-01-02 on: of
 *  the topic at `path`, or with `-r`, of the topic `topic` of the database
 *  at `path`. -1 if the tool did not run.
 */
PRIVATE int tool_count(const char *bin, const char *path, const char *recursive, const char *options, const char *topic)
{
    if(access(bin, X_OK) != 0) {
        printf("%sERROR%s --> tool not found at %s: %s (built by `yunetas build`)\n",
            On_Red BWhite, Color_Off, bin, strerror(errno));
        return -1;
    }
    char cmd[3*PATH_MAX];
    snprintf(cmd, sizeof(cmd), "'%s' '%s' %s %s --from-t=2000-01-02T00:00:00Z -l0 2>/dev/null",
        bin, path, recursive, options);
    FILE *f = popen(cmd, "r");
    if(!f) {
        printf("%sERROR%s --> popen(%s): %s\n", On_Red BWhite, Color_Off, cmd, strerror(errno));
        return -1;
    }
    char tail[NAME_MAX + 64];
    if(topic) {
        snprintf(tail, sizeof(tail), " %s %s: ", DATABASE, topic);
    }
    int count = topic? 0 : -1;  // a recursive tool says nothing of a topic with no record
    char line[1024];
    while(fgets(line, sizeof(line), f)) {
        char *p;
        if(topic) {
            if(strncmp(line, "====>", 5) == 0 && (p = strstr(line, tail))) {
                count = atoi(p + strlen(tail));
            }
        } else if((p = strstr(line, "(count: "))) {
            count = atoi(p + strlen("(count: "));
        }
    }
    int status = pclose(f);
    if(status != 0) {
        printf("%sERROR%s --> %s: exit status %d\n", On_Red BWhite, Color_Off, cmd, status);
        return -1;
    }
    return count;
}

/*
 *  TRUE if the tool runs on the topic at `path` with -l3 and exits 0
 *  printing `text`
 */
PRIVATE BOOL tool_prints(const char *bin, const char *path, const char *options, const char *text)
{
    if(access(bin, X_OK) != 0) {
        printf("%sERROR%s --> tool not found at %s: %s (built by `yunetas build`)\n",
            On_Red BWhite, Color_Off, bin, strerror(errno));
        return FALSE;
    }
    char cmd[3*PATH_MAX];
    snprintf(cmd, sizeof(cmd), "'%s' '%s' %s -l3 2>&1", bin, path, options);
    FILE *f = popen(cmd, "r");
    if(!f) {
        printf("%sERROR%s --> popen(%s): %s\n", On_Red BWhite, Color_Off, cmd, strerror(errno));
        return FALSE;
    }
    BOOL printed = FALSE;
    char line[1024];
    while(fgets(line, sizeof(line), f)) {
        if(strstr(line, text)) {
            printed = TRUE;
        }
    }
    int status = pclose(f);
    if(status != 0) {
        printf("%sERROR%s --> %s: exit status %d\n", On_Red BWhite, Color_Off, cmd, status);
        return FALSE;
    }
    return printed;
}

/*
 *  The exit status of the tool on `path` with `options` (-1 if it did not
 *  run), and in *printed whether it printed `text`, stdout or stderr
 */
PRIVATE int tool_status(const char *bin, const char *path, const char *options,
    const char *text, BOOL *printed)
{
    *printed = FALSE;
    if(access(bin, X_OK) != 0) {
        printf("%sERROR%s --> tool not found at %s: %s (built by `yunetas build`)\n",
            On_Red BWhite, Color_Off, bin, strerror(errno));
        return -1;
    }
    char cmd[3*PATH_MAX];
    snprintf(cmd, sizeof(cmd), "'%s' '%s' %s 2>&1", bin, path, options);
    FILE *f = popen(cmd, "r");
    if(!f) {
        printf("%sERROR%s --> popen(%s): %s\n", On_Red BWhite, Color_Off, cmd, strerror(errno));
        return -1;
    }
    char line[1024];
    while(fgets(line, sizeof(line), f)) {
        if(!empty_string(text) && strstr(line, text)) {
            *printed = TRUE;
        }
    }
    int status = pclose(f);
    return (status >= 0 && WIFEXITED(status))? WEXITSTATUS(status) : -1;
}

PRIVATE int expect(const char *what, const char *got, const char *expected)
{
    if(strcmp(got, expected) != 0) {
        printf("%sERROR%s --> %s: '%s', expected '%s'\n",
            On_Red BWhite, Color_Off, what, got, expected);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    char bf[256];
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);
    mkrdir(path_root, 02770);

    set_expected_results(
        "date bounds: setup",
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = tranger2_startup(0,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root,
            "database", DATABASE,
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK
        ),
        yev_loop
    );
    if(!tranger ||
            !create_topic(tranger, TOPIC_T_MS, sf_int_key|sf_t_ms) ||
            !create_topic(tranger, TOPIC_TM_MS, sf_int_key|sf_tm_ms)) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    const char *contents[] = {"D1", "D2", "D3"};
    for(int d = 0; d < 3; d++) {
        append_day(tranger, TOPIC_T_MS, TRUE, FALSE, d, contents[d]);
        append_day(tranger, TOPIC_TM_MS, FALSE, TRUE, d, contents[d]);
        if(d == 1) {
            /*  The last half second of day 2, on the axis in ms  */
            uint64_t last = DAY1 + 2*DAY_SECS - 1;
            md2_record_ex_t md = {0};
            tranger2_append_record(tranger, TOPIC_T_MS, last*1000 + 500, 0, &md,
                json_pack("{s:I, s:I, s:s}", "id", (json_int_t)1, "tm", (json_int_t)last, "content", "D2b")
            );
            tranger2_append_record(tranger, TOPIC_TM_MS, last, 0, &md,
                json_pack("{s:I, s:I, s:s}", "id", (json_int_t)1, "tm", (json_int_t)(last*1000 + 500), "content", "D2b")
            );
        }
    }
    result += test_json(NULL);

    set_expected_results("date bounds: each axis in its own unit", NULL, NULL, NULL, 1);
    const char *topics[] = {TOPIC_T_MS, TOPIC_TM_MS, NULL};
    for(int i = 0; topics[i]; i++) {
        char what[128];
        served(tranger, topics[i],
            json_pack("{s:s, s:s}",
                "from_t", "2000-01-02T00:00:00+0000",
                "to_t", "2000-01-02T23:59:59+0000"
            ),
            bf, sizeof(bf)
        );
        snprintf(what, sizeof(what), "%s: a day by t", topics[i]);
        result += expect(what, bf, "D2 D2b");

        served(tranger, topics[i],
            json_pack("{s:s, s:s}",
                "from_tm", "2000-01-02T00:00:00+0000",
                "to_tm", "2000-01-02T23:59:59+0000"
            ),
            bf, sizeof(bf)
        );
        snprintf(what, sizeof(what), "%s: a day by tm", topics[i]);
        result += expect(what, bf, "D2 D2b");

        served(tranger, topics[i],
            json_pack("{s:s}", "from_t", "2000-01-02T00:00:00+0000"),
            bf, sizeof(bf)
        );
        snprintf(what, sizeof(what), "%s: from a day by t", topics[i]);
        result += expect(what, bf, "D2 D2b D3");
    }
    result += test_json(NULL);

    /*
     *  A bound that is no date is refused, the iterator or the feed not
     *  opened; a date with no 'T' is a date, an integer text that integer
     */
    set_expected_results(
        "date bounds: a text that is no date is refused",
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "match_cond refused: a time bound is no date",
            "msg", "match_cond refused: a time bound is no date",
            "msg", "match_cond refused: a time bound is no date",
            "msg", "match_cond refused: a time bound is no date"
        ),
        NULL, NULL, 1
    );
    {
        served(tranger, TOPIC_T_MS, json_pack("{s:s}", "from_t", "garbage"), bf, sizeof(bf));
        result += expect("from_t 'garbage'", bf, "");

        served(tranger, TOPIC_TM_MS, json_pack("{s:s}", "to_tm", "12abc"), bf, sizeof(bf));
        result += expect("to_tm '12abc'", bf, "");

        served(tranger, TOPIC_T_MS,
            json_pack("{s:s}", "from_t", "2000-01-02 00:00:00 +0000"), bf, sizeof(bf));
        result += expect("from_t, a date with no 'T'", bf, "D2 D2b D3");

        served(tranger, TOPIC_T_MS,
            json_pack("{s:s}", "from_t", "946771200000"), bf, sizeof(bf));
        result += expect("from_t, an integer text", bf, "D2 D2b D3");

        json_t *mem = tranger2_open_rt_mem(tranger, TOPIC_T_MS, "",
            json_pack("{s:s}", "from_t", "garbage"), load_nothing, "mem", "", NULL);
        if(mem) {
            printf("%sERROR%s --> an rt_mem opened with from_t 'garbage'\n", On_Red BWhite, Color_Off);
            tranger2_close_rt_mem(tranger, mem);
            result += -1;
        }

        json_t *list = tranger2_open_list(tranger, TOPIC_T_MS,
            json_pack("{s:s, s:I}",
                "to_t", "garbage",
                "load_record_callback", (json_int_t)(size_t)load_nothing
            ),
            NULL, "", FALSE, ""
        );
        if(list) {
            printf("%sERROR%s --> a list opened with to_t 'garbage'\n", On_Red BWhite, Color_Off);
            tranger2_close_list(tranger, list);
            result += -1;
        }
    }
    result += test_json(NULL);

    /*
     *  A bound written as a number that is not the text of a JSON integer
     *  is refused: an unreleased version read " 5", "5 " and "10.5" as
     *  dates (0 rows here, in
     *  silence; up to 7.29.3 strtoll() made them 5 and 10), and "007" as 7
     */
    {
        const char *refused[] = {
            " 5", "5 ", "10.5", "007", "+5", "1E5", "-007",
            "1,5", "10,5", " 1,5 ", "-1,5",     // approxidate() read "1,5" as May 1
            "5 5", "2026 10 01", NULL           // May 5, January 10 of 2026
        };
        json_t *expected = json_array();
        for(int i = 0; refused[i]; i++) {
            for(int j = 0; j < 2; j++) {   // the iterator, then the list
                json_array_append_new(expected,
                    json_pack("{s:s}", "msg", "match_cond refused: a time bound is no date"));
            }
        }
        set_expected_results(
            "date bounds: a number that is not a JSON integer is refused",
            expected, NULL, NULL, 1
        );
        for(int i = 0; refused[i]; i++) {
            char what[64];
            served(tranger, TOPIC_T_MS, json_pack("{s:s}", "from_t", refused[i]), bf, sizeof(bf));
            snprintf(what, sizeof(what), "from_t '%s'", refused[i]);
            result += expect(what, bf, "");

            json_t *list = tranger2_open_list(tranger, TOPIC_T_MS,
                json_pack("{s:s, s:I}",
                    "to_t", refused[i],
                    "load_record_callback", (json_int_t)(size_t)load_nothing
                ),
                NULL, "", FALSE, ""
            );
            if(list) {
                printf("%sERROR%s --> a list opened with to_t '%s'\n", On_Red BWhite, Color_Off, refused[i]);
                tranger2_close_list(tranger, list);
                result += -1;
            }
        }
    }
    result += test_json(NULL);

    /*
     *  A bound with a NUL inside is refused, judged whole: its C text
     *  stops at the NUL, and "<a date>\u0000garbage" was that date
     */
    {
        static const char nul_date[] = "2000-01-02T00:00:00+0000\0garbage";
        set_expected_results(
            "date bounds: a text with a NUL inside is refused",
            json_pack("[{s:s}, {s:s}]",
                "msg", "match_cond refused: a time bound is no date",
                "msg", "match_cond refused: a time bound is no date"
            ),
            NULL, NULL, 1
        );
        served(tranger, TOPIC_T_MS,
            json_pack("{s:s%}", "from_t", nul_date, sizeof(nul_date) - 1), bf, sizeof(bf));
        result += expect("from_t '<date>\\0garbage'", bf, "");

        json_t *list = tranger2_open_list(tranger, TOPIC_T_MS,
            json_pack("{s:s%, s:I}",
                "to_t", nul_date, sizeof(nul_date) - 1,
                "load_record_callback", (json_int_t)(size_t)load_nothing
            ),
            NULL, "", FALSE, ""
        );
        if(list) {
            printf("%sERROR%s --> a list opened with to_t '<date>\\0garbage'\n", On_Red BWhite, Color_Off);
            tranger2_close_list(tranger, list);
            result += -1;
        }
    }
    result += test_json(NULL);

    /*
     *  "" is no bound (as up to 7.29.3; an unreleased version refused it),
     *  "-0" is 0 (no
     *  bound), "1761000000000" that integer: no WARNING
     */
    set_expected_results("date bounds: '', '-0' and an integer text", NULL, NULL, NULL, 1);
    {
        served(tranger, TOPIC_T_MS, json_pack("{s:s}", "from_t", ""), bf, sizeof(bf));
        result += expect("from_t ''", bf, "D1 D2 D2b D3");

        served(tranger, TOPIC_T_MS, json_pack("{s:s}", "to_t", ""), bf, sizeof(bf));
        result += expect("to_t ''", bf, "D1 D2 D2b D3");

        served(tranger, TOPIC_TM_MS, json_pack("{s:s, s:s}", "from_tm", "-0", "to_tm", ""), bf, sizeof(bf));
        result += expect("from_tm '-0', to_tm ''", bf, "D1 D2 D2b D3");

        served(tranger, TOPIC_T_MS, json_pack("{s:s}", "to_t", "1761000000000"), bf, sizeof(bf));
        result += expect("to_t '1761000000000'", bf, "D1 D2 D2b D3");
    }
    result += test_json(NULL);

    /*
     *  A text tkey that is no date is refused, nothing written: "garbage"
     *  was NOW*1000 in milliseconds up to 7.29.3
     */
    set_expected_results(
        "date bounds: a text tkey that is no date is refused",
        json_pack("[{s:s}]",
            "msg", "Cannot append record, its tkey is a text that is no date"
        ),
        NULL, NULL, 1
    );
    {
        const char *refused[] = {"garbage"};
        for(int i = 0; i < 1; i++) {
            md2_record_ex_t md = {0};
            int ret = tranger2_append_record(tranger, TOPIC_TM_MS, 0, 0, &md,
                json_pack("{s:I, s:s, s:s}", "id", (json_int_t)2, "tm", refused[i], "content", "X")
            );
            if(ret >= 0) {
                printf("%sERROR%s --> tkey '%s' appended, __tm__ %" PRIu64 "\n",
                    On_Red BWhite, Color_Off, refused[i], (uint64_t)md.__tm__);
                result += -1;
            }
        }

        json_t *jn = json_pack("{s:I, s:s}", "id", (json_int_t)2, "tm", "garbage");
        BOOL fits = TRUE;
        tranger2_record_tkey_time(tranger2_topic(tranger, TOPIC_TM_MS), jn, &fits);
        if(fits) {
            printf("%sERROR%s --> tkey 'garbage' fits\n", On_Red BWhite, Color_Off);
            result += -1;
        }
        JSON_DECREF(jn)

        md2_record_ex_t md = {0};
        int ret = tranger2_append_record(tranger, TOPIC_TM_MS, 0, 0, &md,
            json_pack("{s:I, s:s, s:s}", "id", (json_int_t)2, "tm", "2000-01-03T12:00:00+0000", "content", "Y")
        );
        if(ret < 0 || md.__tm__ != 946900800000ULL) {
            printf("%sERROR%s --> tkey of a date: ret %d, __tm__ %" PRIu64 "\n",
                On_Red BWhite, Color_Off, ret, (uint64_t)md.__tm__);
            result += -1;
        }
        if(tranger2_topic_key_size(tranger, TOPIC_TM_MS, "0000000000000000002") != 1) {
            printf("%sERROR%s --> key 2 has %d rows, expected 1\n", On_Red BWhite, Color_Off,
                (int)tranger2_topic_key_size(tranger, TOPIC_TM_MS, "0000000000000000002"));
            result += -1;
        }
    }
    result += test_json(NULL);

    /*
     *  A text tkey written as a number that is not the text of a JSON
     *  integer is refused, as a bound is: an unreleased version appended
     *  " 5", "5 ", "10.5"
     *  and "007" as dates (the 5th, May 10, the 7th), in silence
     */
    {
        const char *refused[] = {" 5", "5 ", "10.5", "007", "1,5", "10,5", "garbage", NULL};
        json_t *expected = json_array();
        for(int i = 0; refused[i]; i++) {
            json_array_append_new(expected,
                json_pack("{s:s}", "msg", "Cannot append record, its tkey is a text that is no date"));
        }
        set_expected_results(
            "date bounds: a text tkey that is a number but no JSON integer is refused",
            expected, NULL, NULL, 1
        );
        for(int i = 0; refused[i]; i++) {
            json_t *jn = json_pack("{s:I, s:s}", "id", (json_int_t)3, "tm", refused[i]);
            BOOL fits = TRUE;
            tranger2_record_tkey_time(tranger2_topic(tranger, TOPIC_TM_MS), jn, &fits);
            if(fits) {
                printf("%sERROR%s --> tkey '%s' fits\n", On_Red BWhite, Color_Off, refused[i]);
                result += -1;
            }
            JSON_DECREF(jn)

            /*
             *  The last one with a large content: the trace shows the first
             *  bytes of the record, it dumped the whole of it
             */
            json_t *record = json_pack("{s:I, s:s, s:s}", "id", (json_int_t)3, "tm", refused[i], "content", "X");
            if(!refused[i+1]) {
                char *big = gbmem_malloc(64*1024 + 1);
                memset(big, 'x', 64*1024);
                big[64*1024] = 0;
                json_object_set_new(record, "content", json_string(big));
                gbmem_free(big);
            }
            md2_record_ex_t md = {0};
            int ret = tranger2_append_record(tranger, TOPIC_TM_MS, 0, 0, &md, record);
            if(ret >= 0) {
                printf("%sERROR%s --> tkey '%s' appended, __tm__ %" PRIu64 "\n",
                    On_Red BWhite, Color_Off, refused[i], (uint64_t)md.__tm__);
                result += -1;
            }
        }
    }
    result += test_json(NULL);

    /*
     *  A text tkey with a NUL inside is refused, judged whole:
     *  "5\u0000junk" was appended with __tm__ 5
     */
    set_expected_results(
        "date bounds: a text tkey with a NUL inside is refused",
        json_pack("[{s:s}]",
            "msg", "Cannot append record, its tkey is a text that is no date"
        ),
        NULL, NULL, 1
    );
    {
        static const char nul_tkey[] = "5\0junk";
        json_t *jn = json_pack("{s:I, s:s%}",
            "id", (json_int_t)3, "tm", nul_tkey, sizeof(nul_tkey) - 1);
        BOOL fits = TRUE;
        tranger2_record_tkey_time(tranger2_topic(tranger, TOPIC_TM_MS), jn, &fits);
        if(fits) {
            printf("%sERROR%s --> tkey '5\\0junk' fits\n", On_Red BWhite, Color_Off);
            result += -1;
        }
        JSON_DECREF(jn)

        md2_record_ex_t md = {0};
        int ret = tranger2_append_record(tranger, TOPIC_TM_MS, 0, 0, &md,
            json_pack("{s:I, s:s%, s:s}",
                "id", (json_int_t)3, "tm", nul_tkey, sizeof(nul_tkey) - 1, "content", "X")
        );
        if(ret >= 0) {
            printf("%sERROR%s --> tkey '5\\0junk' appended, __tm__ %" PRIu64 "\n",
                On_Red BWhite, Color_Off, (uint64_t)md.__tm__);
            result += -1;
        }
    }
    result += test_json(NULL);

    /*
     *  The text of a JSON integer is that integer, in the unit of the tm
     *  axis, as a bound is: an unreleased version refused "1761000000000"
     *  (ms) and "-0". ""
     *  is no tkey value, as a missing one: 0
     */
    set_expected_results("date bounds: a text tkey that is a JSON integer, or ''", NULL, NULL, NULL, 1);
    {
        static const struct {
            const char *text;
            uint64_t tm;
        } taken[] = {
            {"1761000000000",   1761000000000ULL},
            {"-0",              0},
            {"",                0},
        };
        for(size_t i = 0; i < sizeof(taken)/sizeof(taken[0]); i++) {
            md2_record_ex_t md = {0};
            int ret = tranger2_append_record(tranger, TOPIC_TM_MS, 0, 0, &md,
                json_pack("{s:I, s:s, s:s}", "id", (json_int_t)4, "tm", taken[i].text, "content", "Z")
            );
            if(ret < 0 || md.__tm__ != taken[i].tm) {
                printf("%sERROR%s --> tkey '%s': ret %d, __tm__ %" PRIu64 ", expected %" PRIu64 "\n",
                    On_Red BWhite, Color_Off, taken[i].text, ret, (uint64_t)md.__tm__, taken[i].tm);
                result += -1;
            }
        }
        if(tranger2_topic_key_size(tranger, TOPIC_TM_MS, "0000000000000000003") != 0) {
            printf("%sERROR%s --> key 3 has %d rows, expected 0\n", On_Red BWhite, Color_Off,
                (int)tranger2_topic_key_size(tranger, TOPIC_TM_MS, "0000000000000000003"));
            result += -1;
        }
        if(tranger2_topic_key_size(tranger, TOPIC_TM_MS, "0000000000000000004") != 3) {
            printf("%sERROR%s --> key 4 has %d rows, expected 3\n", On_Red BWhite, Color_Off,
                (int)tranger2_topic_key_size(tranger, TOPIC_TM_MS, "0000000000000000004"));
            result += -1;
        }
    }
    result += test_json(NULL);

    /*
     *  The rule itself, tranger2_time_of_text()
     */
    set_expected_results("date bounds: tranger2_time_of_text()", NULL, NULL, NULL, 1);
    {
        static const struct {
            const char *text;
            BOOL in_ms;
            BOOL end;
            int ret;
            json_int_t value;
        } cases[] = {
            {"",                            FALSE,  FALSE,   0, 0},
            {"0",                           FALSE,  FALSE,   0, 0},
            {"-0",                          FALSE,  FALSE,   0, 0},
            {"5",                           TRUE,   TRUE,    0, 5},
            {"-86400",                      FALSE,  FALSE,   0, -86400},
            {"1761000000000",               TRUE,   FALSE,   0, 1761000000000LL},
            {"9223372036854775807",         FALSE,  FALSE,   0, INT64_MAX},
            {"9223372036854775808",         FALSE,  FALSE,  -2, 0},
            {" 5",                          FALSE,  FALSE,  -1, 0},
            {"5 ",                          FALSE,  FALSE,  -1, 0},
            {"\t5\n",                       FALSE,  FALSE,  -1, 0},
            {"10.5",                        FALSE,  FALSE,  -1, 0},
            {"007",                         FALSE,  FALSE,  -1, 0},
            {"-007",                        FALSE,  FALSE,  -1, 0},
            {"+5",                          FALSE,  FALSE,  -1, 0},
            {".5",                          FALSE,  FALSE,  -1, 0},
            {"5.",                          FALSE,  FALSE,  -1, 0},
            {"1E5",                         FALSE,  FALSE,  -1, 0},
            {"2.0",                         FALSE,  FALSE,  -1, 0},
            {"0x10",                        FALSE,  FALSE,  -1, 0},
            {"1,5",                         FALSE,  FALSE,  -1, 0},
            {"10,5",                        FALSE,  FALSE,  -1, 0},
            {" 1,5 ",                       FALSE,  FALSE,  -1, 0},
            {"-1,5",                        FALSE,  FALSE,  -1, 0},
            {"+1,5",                        FALSE,  FALSE,  -1, 0},
            {"5 5",                         FALSE,  FALSE,  -1, 0},
            {"10 5",                        FALSE,  FALSE,  -1, 0},
            {" 2026 10 01 ",                FALSE,  FALSE,  -1, 0},
            {"-5 5",                        FALSE,  FALSE,  -1, 0},
            /*  A comma that is no number, and a word more  */
            {",5",                          FALSE,  FALSE,  -1, 0},
            {"5,",                          FALSE,  FALSE,  -1, 0},
            {" ,5 ",                        FALSE,  FALSE,  -1, 0},
            {", 5",                         FALSE,  FALSE,  -1, 0},
            {"5 ,",                         FALSE,  FALSE,  -1, 0},
            {"5 , 5",                       FALSE,  FALSE,  -1, 0},
            {"1,5 days ago",                FALSE,  FALSE,  -1, 0},
            {"1,5days ago",                 FALSE,  FALSE,  -1, 0},
            {"5,5 hours ago",               FALSE,  FALSE,  -1, 0},
            {"2026,10,01",                  FALSE,  FALSE,  -1, 0},
            {"2026, 10, 01",                FALSE,  FALSE,  -1, 0},
            {"5 5 ago",                     FALSE,  FALSE,  -1, 0},
            {"1 5 days ago",                FALSE,  FALSE,  -1, 0},
            {"2026 10 01 10:00",            FALSE,  FALSE,  -1, 0},
            {"12 2026 10:00",               FALSE,  FALSE,  -1, 0},
            {"10:00 1 5",                   FALSE,  FALSE,  -1, 0},
            {"10 2026",                     FALSE,  FALSE,  -1, 0},
            {"01 10 26",                    FALSE,  FALSE,  -1, 0},
            {"-01 10 2026",                 FALSE,  FALSE,  -1, 0},
            /*  Day month year, and a day and a year after a month  */
            {"01 10 2026 00:00:00 +0000",   FALSE,  FALSE,   0, 1790812800},
            {"1 2 2026 00:00:00 +0000",     FALSE,  FALSE,   0, 1769904000},
            {"Oct 1 2026 00:00:00 +0000",   FALSE,  FALSE,   0, 1790812800},
            {"Oct 1, 2026 00:00:00 +0000",  FALSE,  FALSE,   0, 1790812800},
            {"Oct 1,2026 00:00:00 +0000",   FALSE,  FALSE,   0, 1790812800},
            {"1 Oct, 2026 00:00:00 +0000",  FALSE,  FALSE,   0, 1790812800},
            {"Thu, 01 Oct 2026 10:00:00 +0000", FALSE, FALSE, 0, 1790848800},
            /*  An hour with am/pm ends a run of digits, and is not in it  */
            {"29 Oct 2026 10 am +0000",     FALSE,  FALSE,   0, 1793268000},
            {"29 Oct 2026 10 AM +0000",     FALSE,  FALSE,   0, 1793268000},
            {"Oct 1 2026 3 pm +0000",       FALSE,  FALSE,   0, 1790866800},
            {"Oct 1 2026 3 Pm +0000",       FALSE,  FALSE,   0, 1790866800},
            {"10 May 2026 3 pm +0000",      FALSE,  FALSE,   0, 1778425200},
            {"10 May 2026 3pm +0000",       FALSE,  FALSE,   0, 1778425200},
            {"Oct 29 2026 3 PM +0000",      FALSE,  FALSE,   0, 1793286000},
            {"01 10 2026 3 pm +0000",       FALSE,  FALSE,   0, 1790866800},
            {"Oct 1 2026 at 3 pm +0000",    FALSE,  FALSE,   0, 1790866800},
            {"1 2 3 pm",                    FALSE,  FALSE,  -1, 0},
            {"2026 10 01 10 am",            FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 2026 pm",          FALSE,  FALSE,  -1, 0},
            /*  The decimal comma of the seconds, and a comma before a clock time  */
            {"2026-10-01T10:00:00,500Z",    FALSE,  FALSE,   0, 1790848800},
            {"2026-10-01T10:00:00,5+0000",  FALSE,  FALSE,   0, 1790848800},
            {"2026-10-01 10:00:00,500 +0000", FALSE, FALSE,  0, 1790848800},
            {"2026-10-01,10:00 +0000",      FALSE,  FALSE,   0, 1790848800},
            {"2026-10-01,10:00:00 +0000",   FALSE,  FALSE,   0, 1790848800},
            {"10:00,5",                     FALSE,  FALSE,  -1, 0},
            {"10:00:00,5,5",                FALSE,  FALSE,  -1, 0},
            {"2026-10-01,10",               FALSE,  FALSE,  -1, 0},
            {"10:00:00,500 1 Oct 2026 +0000", FALSE, FALSE,  0, 1790848800},
            {"1,10:00 5 5",                 FALSE,  FALSE,  -1, 0},
            /*  A two-digit year after a month name and a day  */
            {"Oct 1 26 00:00:00 +0000",     FALSE,  FALSE,   0, 1790812800},
            {"Oct 1, 26 00:00:00 +0000",    FALSE,  FALSE,   0, 1790812800},
            {"Oct 1,26 00:00:00 +0000",     FALSE,  FALSE,   0, 1790812800},
            {"october 1 26 00:00:00 +0000", FALSE,  FALSE,   0, 1790812800},
            {"Oct. 1 2026 00:00:00 +0000",  FALSE,  FALSE,   0, 1790812800},
            {"5,26 days ago",               FALSE,  FALSE,  -1, 0},
            {"Oct 1 026",                   FALSE,  FALSE,  -1, 0},
            /*  After the name of a month, not after any word  */
            {"yesterday 1 2026",            FALSE,  FALSE,  -1, 0},
            {"Mon 1 2026",                  FALSE,  FALSE,  -1, 0},
            {"today 1, 2026",               FALSE,  FALSE,  -1, 0},
            {"at 1 2026",                   FALSE,  FALSE,  -1, 0},
            {"yesterday 1,2026",            FALSE,  FALSE,  -1, 0},
            {"1700000000 +0000",            FALSE,  FALSE,   0, 1700000000},
            {"garbage",                     FALSE,  FALSE,  -1, 0},
            {"2000-01-02T00:00:00+0000",    FALSE,  FALSE,   0, 946771200},
            {"2000-01-02 00:00:00 +0000",   TRUE,   FALSE,   0, 946771200000LL},
            {"2000-01-02T00:00:00+0000",    TRUE,   TRUE,    0, 946771200999LL},
            {" 2000-01-02T00:00:00+0000 ",  FALSE,  FALSE,   0, 946771200},
            {"@9300000000000000 +0000",     TRUE,   FALSE,  -2, 0},
            {"@9300000000000000 +0000",     FALSE,  FALSE,   0, 9300000000000000LL},
            /*  A comma before an hour closes a date, or it is refused  */
            {"1 2,10:00",                   FALSE,  FALSE,  -1, 0},
            {"5 5,10:00 ago",               FALSE,  FALSE,  -1, 0},
            {"12 2026,10:00",               FALSE,  FALSE,  -1, 0},
            {"1,5:29",                      FALSE,  FALSE,  -1, 0},
            {"2026,10:00",                  FALSE,  FALSE,  -1, 0},
            {"5 5,3 pm",                    FALSE,  FALSE,  -1, 0},
            {"01 10 2026,10:00 +0000",      FALSE,  FALSE,   0, 1790848800},
            {"1 Oct 2026,10:00 +0000",      FALSE,  FALSE,   0, 1790848800},
            {"1 Oct 2026,3 pm +0000",       FALSE,  FALSE,   0, 1790866800},
            {"Oct 1 2026,3 pm +0000",       FALSE,  FALSE,   0, 1790866800},
            /*  A number before a count (an hour with am/pm, a unit) is a date's, or it is refused  */
            {"12 10 pm",                    FALSE,  FALSE,  -1, 0},
            {"5 5 pm",                      FALSE,  FALSE,  -1, 0},
            {"12 10pm",                     FALSE,  FALSE,  -1, 0},
            {"5 at 3 pm",                   FALSE,  FALSE,  -1, 0},
            {"2026 3 pm",                   FALSE,  FALSE,  -1, 0},
            {"1 5days ago",                 FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 3 pm. +0000",      FALSE,  FALSE,   0, 1790866800},
            {"Oct 1 2026 3 pm+0000",        FALSE,  FALSE,   0, 1790866800},
            /*  The words and separators approxidate passes over  */
            {"Oct.. 1 2026 00:00:00 +0000", FALSE,  FALSE,   0, 1790812800},
            {"Oct_1_2026 00:00:00 +0000",   FALSE,  FALSE,   0, 1790812800},
            {"march on 5 2026 00:00:00 +0000", FALSE, FALSE, 0, 1772668800},
            {"march the 5 2026 00:00:00 +0000", FALSE, FALSE, 0, 1772668800},
            {"march of 5 2026 00:00:00 +0000", FALSE, FALSE, 0, 1772668800},
            {"Oct Thu 1 2026 00:00:00 +0000", FALSE, FALSE,  0, 1790812800},
            {"5 the 5",                     FALSE,  FALSE,  -1, 0},
            {"5 at 5 ago",                  FALSE,  FALSE,  -1, 0},
            {"5_5",                         FALSE,  FALSE,  -1, 0},
            {"5_5 ago",                     FALSE,  FALSE,  -1, 0},
            {"5. 5 ago",                    FALSE,  FALSE,  -1, 0},
            {"1_5 days ago",                FALSE,  FALSE,  -1, 0},
            {"2026_10_01",                  FALSE,  FALSE,  -1, 0},
            {"2026. 10. 01",                FALSE,  FALSE,  -1, 0},
            {"Mon the 1 2026",              FALSE,  FALSE,  -1, 0},
            /*  A count after a comma is no year of a date  */
            {"Oct 1,50 days ago",           FALSE,  FALSE,  -1, 0},
            {"Oct 1,26 fridays",            FALSE,  FALSE,  -1, 0},
            /*  A weekday after a date names it: the year before it is no count  */
            {"Oct 1 2026 Thu 00:00:00 +0000", FALSE, FALSE,  0, 1790812800},
            {"1 Oct 2026 Thu 00:00:00 +0000", FALSE, FALSE,  0, 1790812800},
            {"Oct 5 2026 friday 00:00:00 +0000", FALSE, FALSE, 0, 1791158400},
            {"Oct 1,26 friday 00:00:00 +0000", FALSE, FALSE,  0, 1790812800},
            {"5 5 friday",                  FALSE,  FALSE,  -1, 0},
            /*  An ordinal is a day: a year and an hour may follow it after a month  */
            {"Oct 1st 2026 3 pm +0000",     FALSE,  FALSE,   0, 1790866800},
            {"July 5th 2026 3 pm +0000",    FALSE,  FALSE,   0, 1783263600},
            {"October 1st, 2026 at 3 pm +0000", FALSE, FALSE, 0, 1790866800},
            {"Thursday, October 1st, 2026 3 pm +0000", FALSE, FALSE, 0, 1790866800},
            {"Oct 1st, 26 00:00:00 +0000",  FALSE,  FALSE,   0, 1790812800},
            {"1st Oct 2026 00:00:00 +0000", FALSE,  FALSE,   0, 1790812800},
            {"1st 10 2026 00:00:00 +0000",  FALSE,  FALSE,   0, 1790812800},
            {"Oct 2026 5th 00:00:00 +0000", FALSE,  FALSE,   0, 1791158400},
            {"5th 2026 3 pm",               FALSE,  FALSE,  -1, 0},
            {"5th 2026",                    FALSE,  FALSE,  -1, 0},
            {"5th 2",                       FALSE,  FALSE,  -1, 0},
            {"1st 10",                      FALSE,  FALSE,  -1, 0},
            {"Oct 1st 2",                   FALSE,  FALSE,  -1, 0},
            {"1st Oct 5",                   FALSE,  FALSE,  -1, 0},
            /*  After a day and a month name, only a year of 4 or 2 digits  */
            {"1 Oct 5",                     FALSE,  FALSE,  -1, 0},
            {"01-Oct 5",                    FALSE,  FALSE,  -1, 0},
            {"Oct 1 10:00 5",               FALSE,  FALSE,  -1, 0},
            {"1 Oct 10:00 5",               FALSE,  FALSE,  -1, 0},
            {"Thu Oct 1 10:00:00 2026 +0000", FALSE, FALSE,  0, 1790848800},
            {"Oct 10:00 1 2026 +0000",      FALSE,  FALSE,   0, 1790848800},
            /*  Letters and digits that touch are two words, as for approxidate  */
            {"1 2thu",                      FALSE,  FALSE,  -1, 0},
            {"12 2026Thu",                  FALSE,  FALSE,  -1, 0},
            {"5 5thu",                      FALSE,  FALSE,  -1, 0},
            {"01 10thu",                    FALSE,  FALSE,  -1, 0},
            {"Oct1 5 friday",               FALSE,  FALSE,  -1, 0},
            {"1Oct 5 friday",               FALSE,  FALSE,  -1, 0},
            {"October1 5 Thu",              FALSE,  FALSE,  -1, 0},
            {"5the5",                       FALSE,  FALSE,  -1, 0},
            {"5on5",                        FALSE,  FALSE,  -1, 0},
            {"5ago5",                       FALSE,  FALSE,  -1, 0},
            {"2026on10on01",                FALSE,  FALSE,  -1, 0},
            {"Oct1 2026 00:00:00 +0000",    FALSE,  FALSE,   0, 1790812800},
            {"1Oct2026 00:00:00 +0000",     FALSE,  FALSE,   0, 1790812800},
            {"20261001T1000 +0000",         FALSE,  FALSE,   0, 1790848800},
            /*  The '-' or '/' of a date with a month name parts its words  */
            {"Oct-1 5 Thu",                 FALSE,  FALSE,  -1, 0},
            {"Oct-1 5",                     FALSE,  FALSE,  -1, 0},
            {"Oct-1-5",                     FALSE,  FALSE,  -1, 0},
            {"Oct-01-2026 00:00:00 +0000",  FALSE,  FALSE,   0, 1790812800},
            {"2026-Oct-01 00:00:00 +0000",  FALSE,  FALSE,   0, 1790812800},
            {"01/Oct/2026:10:00:00 +0000",  FALSE,  FALSE,   0, 1790848800},
            /*  A comment is passed over whole, as approxidate passes over it  */
            {"Oct 1 2026 (x 5 5 y) 00:00:00 +0000", FALSE, FALSE, 0, 1790812800},
            {"26 (CEST)",                   FALSE,  FALSE,  -1, 0},
            /*  Any blank parts a count from its am/pm; a year is no count of weekdays  */
            {"Oct 1 2026 10\vpm +0000",     FALSE,  FALSE,   0, 1790892000},
            {"Oct 1 2026 10\rpm +0000",     FALSE,  FALSE,   0, 1790892000},
            {"Oct 1 2026 thursdays",        FALSE,  FALSE,  -1, 0},
            /*  Glued and spaced: the same verdict  */
            {"1, 2thu",                     FALSE,  FALSE,  -1, 0},
            {"1, 2 thu",                    FALSE,  FALSE,  -1, 0},
            {"Oct 1 5Thu",                  FALSE,  FALSE,  -1, 0},
            {"Oct 1 5 Thu",                 FALSE,  FALSE,  -1, 0},
            {"1 Oct 5Thu",                  FALSE,  FALSE,  -1, 0},
            {"1 Oct 5 Thu",                 FALSE,  FALSE,  -1, 0},
            {"5 5pm",                       FALSE,  FALSE,  -1, 0},
            {"2026 3pm",                    FALSE,  FALSE,  -1, 0},
            {"Oct 1st 2Thu",                FALSE,  FALSE,  -1, 0},
            {"Oct 1st 2 Thu",               FALSE,  FALSE,  -1, 0},
            {"5th 2026Thu",                 FALSE,  FALSE,  -1, 0},
            {"5th 2026 Thu",                FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 5Thu",             FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 5 Thu",            FALSE,  FALSE,  -1, 0},
            {"Oct 1 10:00 5Thu",            FALSE,  FALSE,  -1, 0},
            {"Oct 1 10:00 5 Thu",           FALSE,  FALSE,  -1, 0},
            {"Oct-1 5Thu",                  FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 5pm +0000",        FALSE,  FALSE,   0, 1790874000},
            {"Oct 1 2026 5 pm +0000",       FALSE,  FALSE,   0, 1790874000},
            /*  A comment between a count and its am/pm or unit is passed over  */
            {"Oct 1 2026 5 (CEST) pm",      FALSE,  FALSE,   0, 1790866800},
            {"1 Oct 2026 5 (UTC) pm",       FALSE,  FALSE,   0, 1790874000},
            {"Oct 1 2026 5 (x) pm +0000",   FALSE,  FALSE,   0, 1790874000},
            /*  Epoch seconds and a comment  */
            {"1761000000 (UTC)",            FALSE,  FALSE,   0, 1761000000},
            {"(EST) 1761000000",            FALSE,  FALSE,   0, 1761000000},
            {"1761000000 UTC",              FALSE,  FALSE,   0, 1761000000},
            {"1761000000 (UTC)",            TRUE,   TRUE,    0, 1761000000999LL},
            {"0761000000 (UTC)",            FALSE,  FALSE,  -1, 0},
            {"+1761000000 (UTC)",           FALSE,  FALSE,  -1, 0},
            {"1761000000 (UTC) 5",          FALSE,  FALSE,  -1, 0},
            {"1761000000 1761000000",       FALSE,  FALSE,  -1, 0},
            {"99999999 (UTC)",              FALSE,  FALSE,  -1, 0},
            {", 1761000000 (UTC)",          FALSE,  FALSE,   0, 1761000000},
            /*  With no comment, epoch seconds and a blank or a mark are numbers  */
            {" 1761000000",                 FALSE,  FALSE,  -1, 0},
            {", 1761000000",                FALSE,  FALSE,  -1, 0},
            {"_1761000000",                 FALSE,  FALSE,  -1, 0},
            {". 1761000000",                FALSE,  FALSE,  -1, 0},
            {"1761000000_",                 FALSE,  FALSE,  -1, 0},
            /*  A weekday names a day the text must say  */
            {"monday 10:00",                FALSE,  FALSE,  -1, 0},
            {"10:00 monday",                FALSE,  FALSE,  -1, 0},
            {"2026 Thu",                    FALSE,  FALSE,  -1, 0},
            {"Oct 2026 Thu",                FALSE,  FALSE,  -1, 0},
            {"Thu, 01 Oct 2026 00:00:00 +0000", FALSE, FALSE, 0, 1790812800},
            /*  A year is no count of weekdays: write weeks  */
            {"2000 mondays ago",            FALSE,  FALSE,  -1, 0},
            /*  A number alone after "at" is an hour with no half of the day  */
            {"Oct 1 at 10",                 FALSE,  FALSE,  -1, 0},
            {"1 Oct at 10",                 FALSE,  FALSE,  -1, 0},
            {"at 10",                       FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 at 10",            FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 at 10 pm +0000",   FALSE,  FALSE,   0, 1790892000},
            {"Oct 1 2026 at 10:00 +0000",   FALSE,  FALSE,   0, 1790848800},
            /*  ... and so is any number alone after "at", or "at the"  */
            {"Oct 1 2026 at 24",            FALSE,  FALSE,  -1, 0},
            {"Oct 1 at 30",                 FALSE,  FALSE,  -1, 0},
            {"Oct 1 at 2026",               FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 at the 10",        FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 at 10.30",         FALSE,  FALSE,  -1, 0},
            {"at 10.30",                    FALSE,  FALSE,  -1, 0},
            /*  but a day before a month name  */
            {"at 5 Oct 2026 00:00:00 +0000",  FALSE, FALSE,  0, 1791158400},
            {"at 26 Oct 2026 00:00:00 +0000", FALSE, FALSE,  0, 1792972800},
            /*  "ago" needs a count  */
            {"5 (days) ago",                FALSE,  FALSE,  -1, 0},
            {"5 ago",                       FALSE,  FALSE,  -1, 0},
            /*  ... right before it  */
            {"1 day 5 ago",                 FALSE,  FALSE,  -1, 0},
            {"yesterday 5 ago",             FALSE,  FALSE,  -1, 0},
            /*  After "at", "15h" and "10h30" are clock times, another count is no date  */
            {"Oct 1 2026 at 15h +0000",     FALSE,  FALSE,   0, 1790866800},
            {"Oct 1 2026 at 10h30 +0000",   FALSE,  FALSE,   0, 1790850600},
            {"at 15h ago",                  FALSE,  FALSE,  -1, 0},
            {"at 5 days",                   FALSE,  FALSE,  -1, 0},
            {"at 2 hours ago",              FALSE,  FALSE,  -1, 0},
            /*  "of" between a day and its month name after "at"  */
            {"at 5 of October 2026 00:00:00 +0000", FALSE, FALSE, 0, 1791158400},
            /*  One weekday in a text  */
            {"Mon Thu, 01 Oct 2026",        FALSE,  FALSE,  -1, 0},
            /*  After "at" a date of numbers with dots needs a year of 4 digits  */
            {"at 10.30.00",                 FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 at 10.30.00",      FALSE,  FALSE,  -1, 0},
            {"at 1.10.2026 00:00:00 +0000", FALSE,  FALSE,   0, 1790812800},
            /*  No count back right after "at", with a minus sign or "last" either  */
            {"at -1d",                      FALSE,  FALSE,  -1, 0},
            {"at -5 days",                  FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 at -2 days",       FALSE,  FALSE,  -1, 0},
            {"at last friday",              FALSE,  FALSE,  -1, 0},
            {"at last week",                FALSE,  FALSE,  -1, 0},
            {"last pm",                     FALSE,  FALSE,  -1, 0},
            /*  am/pm only with an hour of 12  */
            {"Oct 1 2026 at 15h am +0000",  FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 at 12h am +0000",  FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 15:00 am +0000",   FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 noon am +0000",    FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 3:00 pm +0000",    FALSE,  FALSE,   0, 1790866800},
            {"Oct 1 2026 noon +0000",       FALSE,  FALSE,   0, 1790856000},
            /*  "never" is a whole text  */
            {"never",                       FALSE,  FALSE,   0, 0},
            {"now never",                   FALSE,  FALSE,  -1, 0},
            {"never 10:00",                 FALSE,  FALSE,  -1, 0},
            /*  "10.2026" is no date, after "at" or not  */
            {"at 10.2026",                  FALSE,  FALSE,  -1, 0},
            {"10.2026",                     FALSE,  FALSE,  -1, 0},
            /*  am/pm needs an hour  */
            {"pm",                          FALSE,  FALSE,  -1, 0},
            {"today pm",                    FALSE,  FALSE,  -1, 0},
            {"pm 3",                        FALSE,  FALSE,  -1, 0},
            {"Oct 1st 2026 am +0000",       FALSE,  FALSE,  -1, 0},
            /*  After "at" a time of day or a date  */
            {"at yesterday",                FALSE,  FALSE,  -1, 0},
            {"at now",                      FALSE,  FALSE,  -1, 0},
            {"at today",                    FALSE,  FALSE,  -1, 0},
            {"at never",                    FALSE,  FALSE,  -1, 0},
            /*  "never" with no zone  */
            {"never (+0200)",               FALSE,  FALSE,  -1, 0},
            {"never (CEST)",                FALSE,  FALSE,  -1, 0},
            /*  "12 noon" is noon  */
            {"12 noon Oct 1 2026 +0000",    FALSE,  FALSE,   0, 1790856000},
            {"Oct 1 2026 at 12 noon +0000", FALSE,  FALSE,   0, 1790856000},
            {"Oct 1 2026 at the 12 noon +0000", FALSE, FALSE, 0, 1790856000},
            {"Oct 1 2026 12 noon +0000",    FALSE,  FALSE,  -1, 0},
            {"2026 12 noon",                FALSE,  FALSE,  -1, 0},
            /*  A sign glued to the digits of a date with only a day before it is no zone  */
            {"2026-10-01-10:00",            FALSE,  FALSE,  -1, 0},
            {"10/01/2026-10:00",            FALSE,  FALSE,  -1, 0},
            {"1.10.2026-23",                FALSE,  FALSE,  -1, 0},
            {"2026.10-2026.10",             FALSE,  FALSE,  -1, 0},
            /*  Right after the digits of a clock time it is a zone  */
            {"2026-10-01T10:00-05:00",      FALSE,  FALSE,   0, 1790866800},
            {"2026-10-01 10:00:00-05:00",   FALSE,  FALSE,   0, 1790866800},
            /*  And after a clock time, noon or epoch seconds said before it  */
            {"10:00 2026-10-01-0500",       FALSE,  FALSE,   0, 1790866800},
            {"noon 2026-10-01-0500",        FALSE,  FALSE,   0, 1790874000},
            {"3pm 10/01/2026-10:00",        FALSE,  FALSE,   0, 1790902800},
            {"@1790000000-0500",            FALSE,  FALSE,   0, 1790000000},
            {"1790000000-0500",             FALSE,  FALSE,   0, 1790000000},
            {"1790000000+0200",             FALSE,  FALSE,   0, 1790000000},
            /*  12 digits are a date and a time with no 'T', not epoch seconds  */
            {"202610011000-0500",           FALSE,  FALSE,  -1, 0},
            {"202610011000+0500",           FALSE,  FALSE,  -1, 0},
            {"202610011000",                FALSE,  FALSE,   0, 202610011000LL},
            {"20261001T1000-0500",          FALSE,  FALSE,   0, 1790866800},
            /*  After a clock time four digits are its offset, a unit after them or not  */
            {"10:00 -0500 hours",           FALSE,  FALSE,  -1, 0},
            {"2026-10-01 10:00 -5 hours +0000", FALSE, FALSE, 0, 1790830800},
            /*  A minus sign, a count and its unit is a duration, there too  */
            {"10:00 2026-10-01-1d +0000",   FALSE,  FALSE,   0, 1790762400},
            {"2026-10-01 10:00 -1d +0000",  FALSE,  FALSE,   0, 1790762400},
            {"2026-10-01T10:00Z -1d",       FALSE,  FALSE,   0, 1790762400},
            /*  With no clock time, an offset of a zone there is  */
            {"now-2026",                    FALSE,  FALSE,  -1, 0},
            {"yesterday -2300",             FALSE,  FALSE,  -1, 0},
            {"2026-10-01 +1500",            FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 10:00 +2300",      FALSE,  FALSE,   0, 1790766000},
            /*  A count right after a month name with no day  */
            {"Jan 1 pm",                    FALSE,  FALSE,  -1, 0},
            {"Oct 1 pm",                    FALSE,  FALSE,  -1, 0},
            {"Oct 5 days ago",              FALSE,  FALSE,  -1, 0},
            {"Oct 1 2026 1 pm +0000",       FALSE,  FALSE,   0, 1790859600},
            /*  An integer past what a time holds, of any length  */
            {"9223372036854775808",         FALSE,  FALSE,  -2, 0},
        };
        for(size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
            json_int_t value = -12345;
            const char *why = NULL;
            int ret = tranger2_time_of_text(cases[i].text, cases[i].in_ms, cases[i].end, &value, &why);
            if(ret != cases[i].ret || (ret == 0 && value != cases[i].value) ||
                    (ret < 0 && empty_string(why)) || (ret == 0 && why)) {
                printf("%sERROR%s --> tranger2_time_of_text('%s'): %d %" JSON_INTEGER_FORMAT
                    " (%s), expected %d %" JSON_INTEGER_FORMAT "\n",
                    On_Red BWhite, Color_Off, cases[i].text, ret, value, why? why : "",
                    cases[i].ret, cases[i].value);
                result += -1;
            }
        }

        /*
         *  A text longer than 256 bytes is refused: 256 bytes of a date and
         *  blanks are a date, 257 are not, and nor is a long hostile text
         *  (approxidate_careful() took seconds on "at", 20000 comments,
         *  "on", 20000 "the"). The text of a JSON integer is an integer of
         *  any length: past what a time holds (-2), as one of 20 digits is
         *  (a development version answered -1, "longer than 256 bytes",
         *  from 257 digits on)
         */
        {
            char digits[302];
            for(int sign = 0; sign <= 1; sign++) {
                memset(digits, '9', sizeof(digits));
                digits[0] = sign? '-' : '9';
                digits[300] = 0;
                json_int_t v = -12345;
                const char *w = NULL;
                int r = tranger2_time_of_text(digits, FALSE, FALSE, &v, &w);
                json_t *jn_text = json_string(digits);
                json_int_t vj = -12345;
                const char *wj = NULL;
                int rj = tranger2_time_of_json_text(jn_text, FALSE, FALSE, &vj, &wj);
                JSON_DECREF(jn_text)
                if(r != -2 || !w || strcmp(w, "an integer past what a time holds") != 0 ||
                        rj != -2 || !wj || strcmp(wj, w) != 0) {
                    printf("%sERROR%s --> an integer of 300 bytes: %d (%s), json %d (%s), expected -2\n",
                        On_Red BWhite, Color_Off, r, w? w : "", rj, wj? wj : "");
                    result += -1;
                }
            }
            memset(digits, '9', sizeof(digits));
            digits[300] = 'x';
            digits[301] = 0;
            json_int_t v = -12345;
            const char *w = NULL;
            int r = tranger2_time_of_text(digits, FALSE, FALSE, &v, &w);
            if(r != -1 || !w || strcmp(w, "a time text longer than 256 bytes") != 0) {
                printf("%sERROR%s --> 300 digits and a letter: %d (%s), expected -1\n",
                    On_Red BWhite, Color_Off, r, w? w : "");
                result += -1;
            }
        }
        {
            char bf[300];
            const char *date = "2026-10-01T00:00:00+0000";
            for(int len = 256; len <= 257; len++) {
                memset(bf, ' ', sizeof(bf));
                memcpy(bf, date, strlen(date));
                bf[len] = 0;
                json_int_t v = -12345;
                const char *w = NULL;
                int r = tranger2_time_of_text(bf, FALSE, FALSE, &v, &w);
                json_t *jn_text = json_string(bf);
                json_int_t vj = -12345;
                const char *wj = NULL;
                int rj = tranger2_time_of_json_text(jn_text, FALSE, FALSE, &vj, &wj);
                JSON_DECREF(jn_text)
                BOOL ok = (len == 256)?
                    (r == 0 && v == 1790812800 && rj == 0 && vj == 1790812800) :
                    (r == -1 && w && strcmp(w, "a time text longer than 256 bytes") == 0 &&
                        rj == -1 && wj && strcmp(wj, w) == 0);
                if(!ok) {
                    printf("%sERROR%s --> a time text of %d bytes: %d %" JSON_INTEGER_FORMAT
                        " (%s), json %d (%s)\n",
                        On_Red BWhite, Color_Off, len, r, v, w? w : "", rj, wj? wj : "");
                    result += -1;
                }
            }

            const int n = 20000;
            size_t size = 2 + (size_t)n*3 + 3 + (size_t)n*4 + 1;
            char *hostile = gbmem_malloc(size);
            if(!hostile) {
                printf("%sERROR%s --> no memory for the long text\n", On_Red BWhite, Color_Off);
                result += -1;
            } else {
                char *p = hostile;
                memcpy(p, "at", 2);
                p += 2;
                for(int i = 0; i < n; i++) {
                    memcpy(p, "(x)", 3);
                    p += 3;
                }
                memcpy(p, " on", 3);
                p += 3;
                for(int i = 0; i < n; i++) {
                    memcpy(p, " the", 4);
                    p += 4;
                }
                *p = 0;
                json_int_t v = -12345;
                const char *w = NULL;
                uint64_t timer = start_msectimer(100);
                int r = tranger2_time_of_text(hostile, FALSE, FALSE, &v, &w);
                BOOL too_slow = test_msectimer(timer);
                if(r != -1 || !w || strcmp(w, "a time text longer than 256 bytes") != 0 || too_slow) {
                    printf("%sERROR%s --> a hostile time text of %zu bytes: %d (%s)%s\n",
                        On_Red BWhite, Color_Off, strlen(hostile), r, w? w : "",
                        too_slow? ", 100 ms passed" : "");
                    result += -1;
                }
                gbmem_free(hostile);
            }
        }

        /*
         *  A day month year with no time takes the time of day of NOW: only
         *  its day is checked. An unreleased version refused it, and 7.29.3
         *  read it right.
         */
        json_int_t value = 0;
        const char *why = NULL;
        int ret = tranger2_time_of_text("01 10 2026", FALSE, FALSE, &value, &why);
        if(ret != 0 || value < 1790812800 - DAY_SECS || value > 1790812800 + 2*DAY_SECS) {
            printf("%sERROR%s --> tranger2_time_of_text('01 10 2026'): %d %" JSON_INTEGER_FORMAT
                " (%s), expected 2026-10-01\n",
                On_Red BWhite, Color_Off, ret, value, why? why : "");
            result += -1;
        }

        /*
         *  Dates with no year or no clock time, read against NOW: only that
         *  they are dates is checked
         */
        static const char *dates_of_now[] = {
            "Oct 1,3 pm",
            "Oct 1 2026 5 days ago",
            "01 10 2026 5 days ago",
            "Oct 1, 50 days ago",
            "1st 5 days ago",
            "1st 3 pm",
            "Oct 1 10\vpm",
            "2\vdays ago",
            "2 (x) days ago",
            "0 days ago",
            "now 2026",
            NULL
        };
        for(int i = 0; dates_of_now[i]; i++) {
            ret = tranger2_time_of_text(dates_of_now[i], FALSE, FALSE, &value, &why);
            if(ret != 0) {
                printf("%sERROR%s --> tranger2_time_of_text('%s'): %d (%s), expected a date\n",
                    On_Red BWhite, Color_Off, dates_of_now[i], ret, why? why : "");
                result += -1;
            }
        }

        /*
         *  A number alone is never an hour: "Oct 29 10" is 2010-10-29, a
         *  year of 2 digits, as "Oct 1 26" is
         */
        ret = tranger2_time_of_text("Oct 29 10", FALSE, FALSE, &value, &why);
        if(ret != 0 || value < 1288310400 - DAY_SECS || value > 1288310400 + 2*DAY_SECS) {
            printf("%sERROR%s --> tranger2_time_of_text('Oct 29 10'): %d %" JSON_INTEGER_FORMAT
                " (%s), expected 2010-10-29\n",
                On_Red BWhite, Color_Off, ret, value, why? why : "");
            result += -1;
        }

        /*
         *  A comment between a count and its am/pm is passed over, as a
         *  blank: "Oct 1 5 (CEST) pm" is October 1 of this year (or of
         *  the year before) at 17:00, it was 2005-10-01
         */
        static const char *hours_of_this_year[] = {
            "Oct 1 5 (CEST) pm",
            "Oct 29 3 (CEST) PM",
            "1 Oct 5 (CEST) pm",
            "Oct 1 5 (x) pm",
            NULL
        };
        time_t now = time(NULL);

        /*
         *  A weekday beside "now", "today" or a count back of zero must be
         *  today's (on another day "now Mon" was today), and a text says
         *  one weekday ("Mon Thu now" was today). Read against the real
         *  clock: a case whose day changed during the call is not judged,
         *  and says so.
         */
        static const char *weekday_names[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        static const char *with_weekday[] = {"now %s", "today %s", "0 days ago %s", "zero days ago %s"};
        for(size_t i = 0; i < sizeof(with_weekday)/sizeof(with_weekday[0]); i++) {
            for(int shift = 0; shift < 7; shift += 3) {
                struct tm before, after;
                time_t t0 = time(NULL);
                localtime_r(&t0, &before);
                char text[64];
                snprintf(text, sizeof(text), with_weekday[i], weekday_names[(before.tm_wday + shift)%7]);
                ret = tranger2_time_of_text(text, FALSE, FALSE, &value, &why);
                time_t t1 = time(NULL);
                localtime_r(&t1, &after);
                if(before.tm_wday != after.tm_wday) {
                    printf("  skipped '%s': the day changed during the call\n", text);
                    continue;
                }
                if((shift == 0 && ret != 0) || (shift != 0 && ret != -1)) {
                    printf("%sERROR%s --> tranger2_time_of_text('%s'): %d (%s), expected %s\n",
                        On_Red BWhite, Color_Off, text, ret, why? why : "",
                        shift == 0? "today" : "no date");
                    result += -1;
                }
            }
        }
        ret = tranger2_time_of_text("Mon Thu now", FALSE, FALSE, &value, &why);
        if(ret != -1) {
            printf("%sERROR%s --> tranger2_time_of_text('Mon Thu now'): %d (%s), expected no date\n",
                On_Red BWhite, Color_Off, ret, why? why : "");
            result += -1;
        }

        /*
         *  noon is of the day the text names: "today noon" is today's
         *  noon, before noon too (it was yesterday's), and its weekday is
         *  today's. Against the real clock: a case whose day changed
         *  during the call is not judged, and says so.
         */
        for(int with_weekday = 0; with_weekday <= 1; with_weekday++) {
            struct tm before, after;
            time_t t0 = time(NULL);
            localtime_r(&t0, &before);
            char text[64];
            snprintf(text, sizeof(text), "today noon%s%s",
                with_weekday? " " : "", with_weekday? weekday_names[before.tm_wday] : "");
            ret = tranger2_time_of_text(text, FALSE, FALSE, &value, &why);
            time_t t1 = time(NULL);
            localtime_r(&t1, &after);
            if(before.tm_mday != after.tm_mday) {
                printf("  skipped '%s': the day changed during the call\n", text);
                continue;
            }
            struct tm noon = before;
            noon.tm_hour = 12;
            noon.tm_min = 0;
            noon.tm_sec = 0;
            noon.tm_isdst = -1;
            time_t today_noon = mktime(&noon);
            if(ret != 0 || value != (json_int_t)today_noon) {
                printf("%sERROR%s --> tranger2_time_of_text('%s'): %d %" JSON_INTEGER_FORMAT
                    " (%s), expected %" JSON_INTEGER_FORMAT " (today at noon)\n",
                    On_Red BWhite, Color_Off, text, ret, value, why? why : "",
                    (json_int_t)today_noon);
                result += -1;
            }
        }

        /*
         *  Two texts that say the same time: "12 noon" is noon, and an
         *  offset after a date or a day is read as a zone name is.
         *  Against the real clock: a case whose second changed during
         *  the calls is not judged, and says so.
         */
        static const char *same_time[][2] = {
            {"12 noon",                     "noon"},
            {"12 midnight",                 "midnight"},
            {"yesterday 12 noon",           "yesterday noon"},
            {"yesterday +0000",             "yesterday UTC"},
            {"2026-10-01 +0000",            "2026-10-01 UTC"},
            {"2026-10-01 -0500",            "2026-10-01 EST"},
        };
        for(size_t i = 0; i < sizeof(same_time)/sizeof(same_time[0]); i++) {
            json_int_t value2 = 0;
            const char *why2 = NULL;
            time_t t0 = time(NULL);
            ret = tranger2_time_of_text(same_time[i][0], FALSE, FALSE, &value, &why);
            int ret2 = tranger2_time_of_text(same_time[i][1], FALSE, FALSE, &value2, &why2);
            if(time(NULL) != t0) {
                printf("  skipped '%s' and '%s': the second changed during the calls\n",
                    same_time[i][0], same_time[i][1]);
                continue;
            }
            if(ret != 0 || ret2 != 0 || value != value2) {
                printf("%sERROR%s --> tranger2_time_of_text('%s'): %d %" JSON_INTEGER_FORMAT
                    " (%s), expected that of '%s': %d %" JSON_INTEGER_FORMAT " (%s)\n",
                    On_Red BWhite, Color_Off, same_time[i][0], ret, value, why? why : "",
                    same_time[i][1], ret2, value2, why2? why2 : "");
                result += -1;
            }
        }

        /*
         *  An offset, and the zone name of that offset, are the zone of the
         *  clock time and of the day the text counts: checked against the
         *  time each says, worked out here, in UTC so that a reader that
         *  took the local zone instead would be wrong. "now" is now in any
         *  zone. Against the real clock: a case whose second changed
         *  during the call is not judged, and says so.
         */
        {
            char *tz_utc_before = getenv("TZ")? gbmem_strdup(getenv("TZ")) : NULL;
            setenv("TZ", "UTC", 1);
            tzset();
            static const struct {
                const char *text;
                long offset;        // seconds east of UTC
                int days_back;      // -1: now
            } zoned[] = {
                {"today 10:00 +0200",           7200,   0},
                {"today 10:00 CEST",            7200,   0},
                {"yesterday 10:00 -0500",       -18000, 1},
                {"yesterday 10:00 EST",         -18000, 1},
                {"now +0200",                   7200,   -1},
                {"now CEST",                    7200,   -1},
            };
            for(size_t i = 0; i < sizeof(zoned)/sizeof(zoned[0]); i++) {
                time_t t0 = time(NULL);
                ret = tranger2_time_of_text(zoned[i].text, FALSE, FALSE, &value, &why);
                if(time(NULL) != t0) {
                    printf("  skipped '%s': the second changed during the call\n", zoned[i].text);
                    continue;
                }
                json_int_t expected = (json_int_t)t0;
                if(zoned[i].days_back >= 0) {
                    time_t in_zone = t0 + zoned[i].offset;
                    json_int_t day = (json_int_t)(in_zone/DAY_SECS) - zoned[i].days_back;
                    expected = day*DAY_SECS + 10*3600 - zoned[i].offset;
                }
                if(ret != 0 || value != expected) {
                    printf("%sERROR%s --> tranger2_time_of_text('%s'): %d %" JSON_INTEGER_FORMAT
                        " (%s), expected %" JSON_INTEGER_FORMAT "\n",
                        On_Red BWhite, Color_Off, zoned[i].text, ret, value, why? why : "", expected);
                    result += -1;
                }
            }
            if(tz_utc_before) {
                setenv("TZ", tz_utc_before, 1);
                gbmem_free(tz_utc_before);
            } else {
                unsetenv("TZ");
            }
            tzset();
        }

        /*
         *  A local time that a change of hour repeats is the first one,
         *  and one that it skips is read with the offset before the
         *  change, whatever text was read before it (in Madrid
         *  "2026-10-25 02:30" was 02:30 +0100 after a text of the 26th,
         *  and 02:30 +0200 after one of 01:30 that day)
         */
        char *tz_before = getenv("TZ")? gbmem_strdup(getenv("TZ")) : NULL;
        setenv("TZ", "Europe/Madrid", 1);
        tzset();
        static const struct {
            const char *text;
            json_int_t value;
        } changes_of_hour[] = {
            {"2026-10-25 01:30",            1792884600},
            {"2026-10-25 02:30",            1792888200},    // 02:30 +0200
            {"2026-10-26 10:00",            1793005200},
            {"2026-10-25 02:30",            1792888200},
            {"2026-10-25 02:30 +0100",      1792891800},
            {"2026-03-28 10:00",            1774688400},
            {"2026-03-29 02:30",            1774747800},    // 03:30 +0200
            {"2026-03-30 10:00",            1774857600},
            {"2026-03-29 02:30",            1774747800},
        };
        for(size_t i = 0; i < sizeof(changes_of_hour)/sizeof(changes_of_hour[0]); i++) {
            ret = tranger2_time_of_text(changes_of_hour[i].text, FALSE, FALSE, &value, &why);
            if(ret != 0 || value != changes_of_hour[i].value) {
                printf("%sERROR%s --> tranger2_time_of_text('%s') in Madrid: %d %" JSON_INTEGER_FORMAT
                    " (%s), expected %" JSON_INTEGER_FORMAT "\n",
                    On_Red BWhite, Color_Off, changes_of_hour[i].text, ret, value, why? why : "",
                    changes_of_hour[i].value);
                result += -1;
            }
        }
        if(tz_before) {
            setenv("TZ", tz_before, 1);
            gbmem_free(tz_before);
        } else {
            unsetenv("TZ");
        }
        tzset();

        for(int i = 0; hours_of_this_year[i]; i++) {
            ret = tranger2_time_of_text(hours_of_this_year[i], FALSE, FALSE, &value, &why);
            if(ret != 0 || value < (json_int_t)now - 367*DAY_SECS || value > (json_int_t)now + 11*DAY_SECS) {
                printf("%sERROR%s --> tranger2_time_of_text('%s'): %d %" JSON_INTEGER_FORMAT
                    " (%s), expected a date of the last year\n",
                    On_Red BWhite, Color_Off, hours_of_this_year[i], ret, value, why? why : "");
                result += -1;
            }
        }
    }
    result += test_json(NULL);

    /*
     *  tranger2_time_of_json_text(): the whole of a json string
     */
    set_expected_results("date bounds: tranger2_time_of_json_text()", NULL, NULL, NULL, 1);
    {
        static const char nul_tkey[] = "5\0junk";
        static const char nul_date[] = "2000-01-02T00:00:00+0000\0garbage";
        static const char nul_end[] = "5\0";
        struct {
            const char *what;
            json_t *jn;
            int ret;
            json_int_t value;
        } cases[] = {
            {"'5'",                     json_string("5"),                                   0, 5},
            {"''",                      json_string(""),                                    0, 0},
            {"a date",                  json_string("2000-01-02T00:00:00+0000"),            0, 946771200},
            {"'5\\0junk'",            json_stringn(nul_tkey, sizeof(nul_tkey) - 1),      -1, 0},
            {"'<date>\\0garbage'",    json_stringn(nul_date, sizeof(nul_date) - 1),      -1, 0},
            {"'5\\0'",                json_stringn(nul_end, sizeof(nul_end) - 1),        -1, 0},
            {"'1,5'",                   json_string("1,5"),                                -1, 0},
            {"an integer",              json_integer(5),                                   -1, 0},
            {"NULL",                    NULL,                                              -1, 0},
        };
        for(size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
            json_int_t value = -12345;
            const char *why = NULL;
            int ret = tranger2_time_of_json_text(cases[i].jn, FALSE, FALSE, &value, &why);
            if(ret != cases[i].ret || (ret == 0 && value != cases[i].value) ||
                    (ret < 0 && empty_string(why)) || (ret == 0 && why)) {
                printf("%sERROR%s --> tranger2_time_of_json_text(%s): %d %" JSON_INTEGER_FORMAT
                    " (%s), expected %d %" JSON_INTEGER_FORMAT "\n",
                    On_Red BWhite, Color_Off, cases[i].what, ret, value, why? why : "",
                    cases[i].ret, cases[i].value);
                result += -1;
            }
            JSON_DECREF(cases[i].jn)
        }
    }
    result += test_json(NULL);

    set_expected_results("date bounds: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    /*
     *  The tools: a recursive listing reads a text bound in the unit of
     *  EACH topic. Up to 7.29.3 tr2search handed one match_cond to every
     *  topic, and the open of the first wrote the bound into it as an
     *  integer in ITS unit: the next topic read that integer as is.
     */
    set_expected_results("date bounds: a recursive tool, each topic in its unit", NULL, NULL, NULL, 1);
    {
        const struct {
            const char *bin;
            const char *options;
        } tools[] = {
            {TR2SEARCH_BIN, "--search-content-key=content --search-content-text=D"},
            {TR2LIST_BIN,   ""},
        };
        for(size_t i = 0; i < sizeof(tools)/sizeof(tools[0]); i++) {
            for(int t = 0; topics[t]; t++) {
                char path_topic[PATH_MAX];
                build_path(path_topic, sizeof(path_topic), path_database, topics[t], NULL);
                char what[PATH_MAX + 128];
                int alone = tool_count(tools[i].bin, path_topic, "", tools[i].options, NULL);
                int recursive = tool_count(tools[i].bin, path_database, "-r", tools[i].options, topics[t]);
                snprintf(what, sizeof(what), "%s -r, %s", tools[i].bin, topics[t]);
                if(alone <= 0 || recursive != alone) {
                    printf("%sERROR%s --> %s: %d records, alone %d\n",
                        On_Red BWhite, Color_Off, what, recursive, alone);
                    result += -1;
                }
            }
        }
    }
    result += test_json(NULL);

    /*
     *  The tools trim a record with -f (and tr2list matches its --filter)
     *  as the json it is: a top-level "gbuffer" in a record on disk is
     *  data. Up to 7.30.17 they trimmed it as a kw, whose decref took the
     *  integer for a gbuffer: the tool crashed.
     */
    set_expected_results(
        "a record with a gbuffer key: the tools trim it",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    {
        char path_database2[PATH_MAX];
        char path_topic[PATH_MAX];
        build_path(path_database2, sizeof(path_database2), path_root, DATABASE_GBUFFER, NULL);
        build_path(path_topic, sizeof(path_topic), path_database2, TOPIC_GBUFFER, NULL);
        rmrdir(path_database2);
        json_t *tranger2 = tranger2_startup(0,
            json_pack("{s:s, s:s, s:b, s:i}",
                "path", path_root,
                "database", DATABASE_GBUFFER,
                "master", 1,
                "on_critical_error", LOG_OPT_TRACE_STACK
            ),
            yev_loop
        );
        if(!tranger2 || !create_topic(tranger2, TOPIC_GBUFFER, sf_int_key)) {
            result += -1;
        } else {
            md2_record_ex_t md = {0};
            tranger2_append_record(tranger2, TOPIC_GBUFFER, DAY1 + DAY_SECS + 3600, 0, &md,
                json_pack("{s:I, s:I, s:s, s:I}",
                    "id", (json_int_t)1,
                    "tm", (json_int_t)(DAY1 + DAY_SECS + 3600),
                    "content", "kept",
                    "gbuffer", (json_int_t)4096
                )
            );
        }
        if(tranger2) {
            tranger2_shutdown(tranger2);
            for(int i = 0; i < 10; i++) {
                yev_loop_run_once(yev_loop);
            }
        }
        const struct {
            const char *bin;
            const char *options;
        } runs[] = {
            {TR2LIST_BIN,   "-m table -f id,content"},
            {TR2LIST_BIN,   "--filter='{\"content\":\"kept\"}'"},
            {TR2SEARCH_BIN, "--search-content-key=content -f id,content"},
        };
        for(size_t i = 0; i < sizeof(runs)/sizeof(runs[0]); i++) {
            if(!tool_prints(runs[i].bin, path_topic, runs[i].options, "kept")) {
                printf("%sERROR%s --> %s %s: a record with a gbuffer key\n",
                    On_Red BWhite, Color_Off, runs[i].bin, runs[i].options);
                result += -1;
            }
        }
        rmrdir(path_database2);
    }
    result += test_json(NULL);

    /*
     *  A refused --rkey: tr2list says why and exits 1, a topic alone and
     *  with -r over the database (up to the fix, -r exited 0)
     */
    set_expected_results("tr2list: a refused --rkey exits 1", NULL, NULL, NULL, 1);
    {
        char path_topic[PATH_MAX];
        build_path(path_topic, sizeof(path_topic), path_database, TOPIC_T_MS, NULL);
        const struct {
            const char *path;
            const char *options;
        } refused[] = {
            {path_topic,    "-l0 --rkey='a(*COMMIT)b'"},
            {path_database, "-l0 -r --rkey='a(*COMMIT)b'"},
        };
        for(size_t i = 0; i < sizeof(refused)/sizeof(refused[0]); i++) {
            BOOL printed = FALSE;
            int status = tool_status(TR2LIST_BIN, refused[i].path, refused[i].options,
                "(*COMMIT) is refused in an rkey", &printed);
            if(status != 1 || !printed) {
                printf("%sERROR%s --> tr2list %s %s: exit %d (1), the cause %s\n",
                    On_Red BWhite, Color_Off, refused[i].path, refused[i].options, status,
                    printed? "printed" : "NOT printed");
                result += -1;
            }
        }
    }
    result += test_json(NULL);

    /*
     *  The masks of the flags, in decimal and in hexadecimal. Up to 7.44.5
     *  a mask in hexadecimal was 0 (it filtered nothing), and the ones of
     *  the system flag filtered nothing at all.
     */
    set_expected_results(
        "tr2list, tr2search: the masks of the flags",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    {
        char path_database4[PATH_MAX];
        char path_topic[PATH_MAX];
        build_path(path_database4, sizeof(path_database4), path_root, DATABASE_MASKS, NULL);
        build_path(path_topic, sizeof(path_topic), path_database4, TOPIC_MASKS, NULL);
        rmrdir(path_database4);
        json_t *tranger4 = tranger2_startup(0,
            json_pack("{s:s, s:s, s:b, s:i}",
                "path", path_root,
                "database", DATABASE_MASKS,
                "master", 1,
                "on_critical_error", LOG_OPT_TRACE_STACK
            ),
            yev_loop
        );
        if(!tranger4 || !create_topic(tranger4, TOPIC_MASKS, sf_int_key)) {
            result += -1;
        } else {
            static const uint16_t user_flags[] = {0x00, 0x10, 0x11, 0x20};
            for(size_t i = 0; i < sizeof(user_flags)/sizeof(user_flags[0]); i++) {
                uint64_t secs = DAY1 + DAY_SECS + 3600 + (uint64_t)i;
                md2_record_ex_t md = {0};
                tranger2_append_record(tranger4, TOPIC_MASKS, secs, user_flags[i], &md,
                    json_pack("{s:I, s:I, s:s}",
                        "id", (json_int_t)1, "tm", (json_int_t)secs, "content", "D")
                );
            }
        }
        if(tranger4) {
            tranger2_shutdown(tranger4);
            for(int i = 0; i < 10; i++) {
                yev_loop_run_once(yev_loop);
            }
        }
        const struct {
            const char *bin;
            const char *options;
        } tools[] = {
            {TR2LIST_BIN,   ""},
            {TR2SEARCH_BIN, "--search-content-key=content --search-content-text=D"},
        };
        const struct {
            const char *options;
            int count;          // -1: refused
        } masks[] = {
            {"--user-flag-set=16",                              2},
            {"--user-flag-set=0x10",                            2},
            {"--user-flag-set=0X11",                            1},
            {"--user-flag-not-set=0x10",                        2},
            {"--user-flag-set=0x10 --user-flag-not-set=0x01",   1},
            {"--system-flag-set=0x4",                           4},     // sf_int_key
            {"--system-flag-set=0x20",                          0},     // sf_cipher_record
            {"--system-flag-not-set=0x20",                      4},
            {"--system-flag-not-set=4",                         0},
            {"--from-rowid=-2",                                 2},
            {"--user-flag-set=zz",                              -1},
            {"--user-flag-set=0x",                              -1},
            {"--user-flag-set=16x",                             -1},
            {"--user-flag-set=-1",                              -1},
            {"--user-flag-set=0x10000",                         -1},
            {"--from-rowid=0x2",                                -1},
            {"--from-rowid=two",                                -1},
        };
        for(size_t t = 0; t < sizeof(tools)/sizeof(tools[0]); t++) {
            for(size_t i = 0; i < sizeof(masks)/sizeof(masks[0]); i++) {
                char options[256];
                snprintf(options, sizeof(options), "%s %s", tools[t].options, masks[i].options);
                if(masks[i].count < 0) {
                    BOOL printed = FALSE;
                    int status = tool_status(tools[t].bin, path_topic, options, " refused, it is not", &printed);
                    if(status == 0 || !printed) {
                        printf("%sERROR%s --> %s %s: exit %d, the refusal %s\n",
                            On_Red BWhite, Color_Off, tools[t].bin, options, status,
                            printed? "printed" : "NOT printed");
                        result += -1;
                    }
                    continue;
                }
                int count = tool_count(tools[t].bin, path_topic, "", options, NULL);
                if(count != masks[i].count) {
                    printf("%sERROR%s --> %s %s: %d records, expected %d\n",
                        On_Red BWhite, Color_Off, tools[t].bin, options, count, masks[i].count);
                    result += -1;
                }
            }
        }
        rmrdir(path_database4);
    }
    result += test_json(NULL);

    /*
     *  tr2keys --rkey is judged by timeranger2 as tr2list's is
     *  (tranger2_list_keys_by_rkey()): the forms tr2list refuses are
     *  refused, exit 1 with the cause, and the keys listed are the same
     *  (a tr2keys that compiles --rkey itself, with no options and no
     *  limits, lists with (*COMMIT) and (*UTF)). --key is looked up as a
     *  key.
     */
    set_expected_results(
        "tr2keys --rkey judges as tr2list",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    {
        char path_database3[PATH_MAX];
        char path_topic[PATH_MAX];
        build_path(path_database3, sizeof(path_database3), path_root, DATABASE_RKEY, NULL);
        build_path(path_topic, sizeof(path_topic), path_database3, TOPIC_RKEY, NULL);
        rmrdir(path_database3);
        json_t *tranger3 = tranger2_startup(0,
            json_pack("{s:s, s:s, s:b, s:i}",
                "path", path_root,
                "database", DATABASE_RKEY,
                "master", 1,
                "on_critical_error", LOG_OPT_TRACE_STACK
            ),
            yev_loop
        );
        if(!tranger3 || !create_topic(tranger3, TOPIC_RKEY, sf_string_key)) {
            result += -1;
        } else {
            const char *keys[] = {"dev-1", "dev-2", "other"};
            for(size_t k = 0; k < sizeof(keys)/sizeof(keys[0]); k++) {
                md2_record_ex_t md = {0};
                tranger2_append_record(tranger3, TOPIC_RKEY, DAY1 + 3600, 0, &md,
                    json_pack("{s:s, s:I, s:s}",
                        "id", keys[k], "tm", (json_int_t)(DAY1 + 3600), "content", "x"
                    )
                );
            }
        }
        if(tranger3) {
            tranger2_shutdown(tranger3);
            for(int i = 0; i < 10; i++) {
                yev_loop_run_once(yev_loop);
            }
        }
        const struct {
            const char *bin;
            const char *options;
            const char *text;
            int status;
            BOOL printed;
        } runs[] = {
            {TR2KEYS_BIN, "--rkey='^dev-'",         "dev-2",                            0, TRUE},
            {TR2KEYS_BIN, "--rkey='^dev-'",         "other",                            0, FALSE},
            {TR2LIST_BIN, "-l0 --rkey='^dev-'",     "",                                 0, FALSE},
            {TR2KEYS_BIN, "--rkey='a(*COMMIT)b'",   "(*COMMIT) is refused in an rkey",  1, TRUE},
            {TR2KEYS_BIN, "--rkey='(*UTF)dev'",     "Bad rkey regex",                   1, TRUE},
            {TR2KEYS_BIN, "--key=dev-1",            "dev-1",                            0, TRUE},
            {TR2KEYS_BIN, "--key=nosuch",           "Keys",                             0, FALSE},
        };
        for(size_t i = 0; i < sizeof(runs)/sizeof(runs[0]); i++) {
            BOOL printed = FALSE;
            int status = tool_status(runs[i].bin, path_topic, runs[i].options, runs[i].text, &printed);
            if(status != runs[i].status || printed != runs[i].printed) {
                printf("%sERROR%s --> %s %s: exit %d (%d), '%s' %s (%s)\n",
                    On_Red BWhite, Color_Off, runs[i].bin, runs[i].options,
                    status, runs[i].status, runs[i].text,
                    printed? "printed" : "not printed", runs[i].printed? "printed" : "not printed");
                result += -1;
            }
        }
        rmrdir(path_database3);
    }
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
