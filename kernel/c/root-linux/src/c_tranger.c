/***********************************************************************
 *          C_TRANGER.C
 *          Tranger GClass.
 *
 *          Trangers: resources with tranger

To test with CLI:

command-yuno id=1911 service=tranger command=open-list list_id=pepe topic_name=pp fields=id,__md_tranger__

command-yuno id=1911 service=tranger command=add-record topic_name=pp record='{"id":"1","tm":0}'

command-yuno id=1911 service=tranger command=close-list list_id=pepe

command-yuno id=1911 service=tranger command=open-list list_id=pepe topic_name=pp only_md=1
command-yuno id=1911 service=tranger command=get-list-data list_id=pepe
command-yuno id=1911 service=tranger command=add-record topic_name=pp record='{"id":"1","tm":0}'
command-yuno id=1911 service=tranger command=close-list list_id=pepe

command-yuno id=1911 service=tranger command=open-list list_id=pepe topic_name=pp
command-yuno id=1911 service=tranger command=get-list-data list_id=pepe
command-yuno id=1911 service=tranger command=add-record topic_name=pp record='{"id":"1","tm":0}'
command-yuno id=1911 service=tranger command=close-list list_id=pepe

Cursor pagination (open-iterator/get-page/close-iterator) and key listing:

command-yuno id=1911 service=tranger command=list-keys topic_name=pp
command-yuno id=1911 service=tranger command=delete-key topic_name=pp key=1 force=1
command-yuno id=1911 service=tranger command=delete-key-files topic_name=pp key=1 before=2026-09-21T00:00:00
command-yuno id=1911 service=tranger command=open-iterator iterator_id=it1 topic_name=pp key=1
command-yuno id=1911 service=tranger command=get-page iterator_id=it1 from_rowid=1 limit=100
command-yuno id=1911 service=tranger command=close-iterator iterator_id=it1

delete-key removes a whole key and every record it holds: irrecoverable, and
only the master of the tranger can do it. It is the one write that list-keys
had no counterpart for — a topic could be listed key by key but never pruned,
so a key born of a scan or a typo stayed in the topic for ever. A key that
still holds records needs force=1; the refusal names the record count.

delete-key-files is retention by hand: it deletes the old FILES of a key (of
every key without key=), the ones whose records were all appended before
`before` (an integer in the topic's unit of t, or a date), and keeps every
g_rowid where it was (tranger2_delete_key_files(), DESIGN-retention.md). It is
cut by file and by the time of the append: at least the period asked for is
kept, and at most one file more. Master-only, permission `delete`. A topic
whose filename_mask has no year (a queue) and a `before` that is not in the
past are refused. Without key= it walks every key in this one call.

archive-key-files is the same, and keeps what it takes: the files go, hard
linked, into a batch of the archive_directory attribute (configuration, never
a parameter), for another process to send or read
(tranger2_archive_key_files(), DESIGN-retention.md §12):

command-yuno id=1911 service=tranger command=archive-key-files topic_name=pp key=1 before=2026-09-21T00:00:00

list-keys returns, per key, its record count AND its time span taken from the
topic's cache totals: {key, records, fr_t, to_t, fr_tm, to_tm}, plus `purged`
(the rows delete-key-files took, after which its g_rowids start) for a key
that has it. A client can
therefore bound a time picker to what the key actually holds, without reading
one single record.

With `rkey` in place of `key`, open-iterator iterates EVERY key the regex
matches, laid end to end in key order — the order tr2list prints a topic in
(a rowid counts inside one key, so there is no other order across keys; sort
the page you hold). get-page positions are positions in that concatenation,
and each record names its key in __md_tranger__.key:

command-yuno id=1911 service=tranger command=open-iterator iterator_id=all1 topic_name=pp rkey=.*
command-yuno id=1911 service=tranger command=get-page iterator_id=all1 from_rowid=1 limit=100

open-iterator also accepts metadata match conditions that pre-filter the index
(0/empty = unset): from_t/to_t, from_tm/to_tm, from_rowid/to_rowid and the
user_flag conditions (user_flag, not_user_flag, user_flag_mask_set,
user_flag_mask_notset). total_rows/pagination then reflect the filtered set:

command-yuno id=1911 service=tranger command=open-iterator iterator_id=it1 topic_name=pp key=1 from_rowid=100 to_rowid=200
command-yuno id=1911 service=tranger command=open-iterator iterator_id=it2 topic_name=pp key=1 from_t=1731601280 to_tm=1731698630

`t` is the PERSISTENCE time (when the record was appended) and `tm` the MESSAGE
time (when the event it carries happened): they are two independent axes, and
the two ranges combine. Both are expressed in the TOPIC's own unit: seconds, or
milliseconds when the topic sets sf_t_ms / sf_tm_ms. `topics expanded=1` returns
each topic's system_flag, pkey and tkey, so a client can tell which unit it must
use before asking for anything else.

Realtime feed (streams new appends as EV_TRANGER_RECORD_ADDED to subscribers):

command-yuno id=1911 service=tranger command=open-rt rt_id=rt1 topic_name=pp key=1
command-yuno id=1911 service=tranger command=close-rt rt_id=rt1

The feed is EVF_AUTHZ_SUBSCRIBE: when the yuno sets enable_subscription_authz,
a remote subscription to EV_TRANGER_RECORD_ADDED needs `read` (its alias is
`__subscribe_event__`), the permission that open-rt asks. A subscriber takes
only its own feed with a `__filter__` on its `rt_id`. The appends a live list
(open-list without return_data) pushes carry the list_id as their `rt_id`.

A handle (feed, iterator, list) is its opener's: the channel the command
came by and the user it came as. Another session neither reads nor closes it
(-403, and a warning). A command-yuno relayed by the agent comes by the yuno's
one link to the agent, whoever sent it, so there the owner is the user the
agent stamped (__username__): another user is refused, two sessions of the
same user through the agent are one owner. A gobj of this yuno is trusted.

The id a PEER gives a feed (the rt_id of open-rt, the list_id of a live
open-list) is not the id the tranger knows the feed by. A replica names a
directory of the store after the id of a feed, `<topic>/disks/<id>/`, and
the store is shared with every process that follows it: the feeds of a
treedb, of this yuno or of another one, are directories there too, and their
ids can be told from its names. So a peer's id goes behind a prefix it does
not choose, `tranger-<role>^<name>-<service>-` (feed_id_of_command()), and
names no feed but the ones of this service's peers. The peer sees its own
id: in its commands, and in the `rt_id` of EV_TRANGER_RECORD_ADDED. The
whole name is one directory component, so an id that does not fit behind
the prefix is refused. The id of a C caller is used as it is. Up to 7.33.0
the peer's id was the name of the directory: with the id of the feed of
another process, the open took its directory and the other feed heard
nothing more (timeranger2 refuses that now, tranger2_open_rt_disk()), and
with the id of a feed that was not open yet, the peer's feed held the name
and its owner could not open it.

add-record appends a record (it carries the topic's pkey): permission `write`,
master-only. delete-topic, delete-key and the create-topic of a NEW topic are
master-only too: a replica answers READ-ONLY.

The data a command is handed is refused with -1 that says why, before the
tranger (which logs an ERROR for it): a WARNING when the command came from
outside (`__username__`, a peer's), an ERROR with a stack from C code, a
broken contract (log_refusal()). An unknown topic or a name that breaks the
topic rule, a system topic to delete, a create-topic of a wrong shape (a file
of the database by that name, a new topic_version over a system topic, over a
topic of a treedb or a msg2db open on the tranger -- its schema is theirs --,
or over a topic with columns without its jn_cols, which wrote its columns
empty), a record that is not a dict or whose pkey or times the topic cannot
take (__t__ and the tkey's time: 44 bits, what the md2 row keeps,
TRANGER2_MAX_TIME) or whose __t__ falls in a purged period of its key
(tranger2_record_in_purged_period()), a key that is not one directory
component, a bad rkey, and
a time bound of open-list that is neither an integer nor a string. From a peer
also: a write (add-record, delete-key, delete-topic) into a topic of a treedb
or a msg2db open on the tranger, which are written through them; a NEW topic in
their store, or named as what a store keeps (tranger2_reserved_name_fault());
and a jn_var of what the tranger keeps or types (tranger2_topic_var_fault()).
The path of print-tranger is walked whatever its length (kw_find_path(), a
loop), and a path that is not there is said by the answer.
check-json asks `read`, as print-tranger, and ANSWERS what it finds
(json_refcounts_report(): the totals and the first paths) instead of logging
an ERROR for each json -- with max_refcount=1 that was every node of a treedb;
by default it looks only for corrupted jsons. Every answer names the yuno
first (-403 included).

A column flagged 'hidden' is never answered. The tranger of a treedb is a
service too (tranger_authz of C_AUTHZ, tranger_<treedb> of C_TREEDB), and
its topics are the treedb's nodes as they are stored: the `credentials` of a
user, which the treedb answers null to who has no `update` there. So every
record that leaves this gclass -- the data of open-list and get-list-data,
a page of get-page, the record of EV_TRANGER_RECORD_ADDED -- has the columns
its topic flags 'hidden' as null (treedb_mask_hidden_cols(): the columns are
the topic's, with or without a treedb open on the tranger), and print-tranger
answers them null in every node of a treedb it shows
(treedb_view_tranger_json()). To every caller, a C one too: C code reads the
store with the tranger. `fields` picks from the masked record. Up to 7.33.0
`read` here read them whole. print-tranger knows a node by its __md_treedb__:
a message of a msg2db, or a record other code keeps in the tranger json, is
shown as stored (no msg2db schema flags a column 'hidden').

The records ONE command of a peer makes the tranger read are bounded by the
attribute max_command_records. A command runs whole inside the loop of the
yuno, and each record it reads is a json held until the answer is sent:
measured on 7.33.0 (records of 170 bytes), 4 us and 2.2 KB a record, so one
open-list or one get-page over a topic of a million records held the yuno
4 s and 2.2 GB, asked by any peer with `read`. With the limit set:
  - get-page with a `limit` above it is refused (-1) before anything is
    read: the client asks for pages of at most that many records. It is not
    cut down to the maximum: a client that computes the next from_rowid with
    the limit it asked would skip the rows that were not sent;
  - open-list is refused (-1) when more records match, a one-shot
    (return_data) and the history of a live list alike: the load stops one
    record past the maximum and nothing is answered. A list is whole or it
    is not a list; a read that does not fit is paged, with open-iterator
    and get-page, or narrowed (key, from_rowid/to_rowid, from_t/to_t);
  - a live list that reaches it with the appends it collects stops keeping
    records and drops the ones it kept, with ONE warning; get-list-data
    answers -1 from then on. Its appends are still published.
A command of C code of the yuno (no `__username__`) is not bounded.
0, the default, is no limit, as every release up to 7.33.0: a deployment
sets it.

The handles ONE owner holds open at a time are bounded by the attribute
max_owner_handles: lists, iterators and realtime feeds counted together, of
the owner a handle is refused to the others by (the channel and the user,
refuse_foreign_handle()). A handle is not free: an iterator keeps its row
index, a live list every record it collects, a feed is asked at every append
of its topic, and on a replica it is a directory of the store and an inotify
instance of the yuno's user (fs.inotify.max_user_instances for ALL its
processes). And the handles opened through the agent's relay (command-yuno)
are closed by nobody when the operator's session ends: the yuno sees only
its link to the agent. With the limit set, an open-list (live), an
open-iterator or an open-rt of a peer that already holds that many is
refused (-1) with a WARNING, before anything is opened: the owner closes one
first. Only the handles that are alive count (one that went with its topic
does not). C code of the yuno is not bounded, nor a one-shot open-list
(return_data), which leaves nothing open. 0, the default, is no limit, as
every release up to 7.33.0: a deployment sets it.

The old files of a topic can be compressed (DESIGN-compression.md of
timeranger2): attribute compress_after_days, {"<topic>": <days>}, empty by
default. A child C_TIMER0 (made at the first work, so a store that compresses
nothing has no timer) gives EV_TIMEOUT: ac_timeout() works COMPRESS_SLICE_MS
and arms it again, after COMPRESS_REST_MS while there is work and at the next
pass with none. One work is on at a time, the others wait in compress_waiting:

command-yuno id=1911 service=tranger command=compress-key-files topic_name=pp before=2026-12-01
command-yuno id=1911 service=tranger command=compress-info
command-yuno id=1911 service=tranger command=expand-key-files topic_name=pp

The old files of a topic can be deleted, or archived (DESIGN-retention.md of
timeranger2): attribute keep_days, {"<topic>": <days>}, or keep_periods,
{"<topic>": <periods>}, the periods of the file names of the topic (years with
a mask "%Y") that stay besides the one of now. A store keeps the mask that it
was made with: if its periods are shorter than the ones of the filename_mask of
the configuration, no file goes, with an ERROR. Both are empty by default. It
works as the compression, in slices of RETENTION_SLICE_MS on a C_TIMER0 of
its own, a pass an hour. Of a treedb, only a topic with 'history': true in its
schema is taken, and not the files with a record that a snap holds. The LAST file of a key is never taken, however old
it is: a device that is silent for longer than the period does not look like
one that never spoke. With an archive_directory the files are archived and not
deleted. A key that fails is logged and the next ones follow; after
RETENTION_FAILED_STOP of them with none purged in between, the work on that
topic ends (a directory that takes no batch fails them all), and the next pass
begins at the key that follows. The alert "store_retention_failed" is on
while a pass fails:

command-yuno id=1911 service=tranger command=retention-info

A coherent copy of the store, while it works (DESIGN-store-copy.md of
timeranger2): attributes copy_directory (configuration, never a parameter),
copies_kept, and copy_at, the local time "HH:MM" of a copy each day. It works
as the compression, in slices of COPY_SLICE_MS on a C_TIMER0 of its own, made
at the first copy. A copy of copy_at that the yuno missed, because it did not
run, is made after its start. A copy that fails raises the alert
"store_copy_failed" (EV_YUNO_ALERT), and it is tried again in an hour:

command-yuno id=1911 service=tranger command=copy-store
command-yuno id=1911 service=tranger command=list-copies
command-yuno id=1911 service=tranger command=delete-copy copy_id=1798201046

The journal of the store (DESIGN-live-replica.md of timeranger2): which files
changed, in rounds, for archive_sender to keep a replica in another machine.
Attributes journal_directory (configuration, never a parameter; empty: none),
journal_period and journal_max_bytes. The first write after a round starts the
C_TIMER0 that ends the next one, so a store that nobody writes has no timer.
A journal that fails raises the alert "journal_failed", the store goes on, and
another journal begins in JOURNAL_RETRY_MS:

command-yuno id=1911 service=tranger command=journal-info

A master watches the `disks/` directory of EACH topic it opens, to feed the
realtime readers of other processes (rt_by_disk followers: a replica yuno,
`tr2list --follow`): one inotify instance per open topic, of the yuno's user
(fs.inotify.max_user_instances for ALL its processes), held until the topic
is closed. A store of many topics that nobody follows from outside can spend
them all: the queues of an MQTT broker are two topics per session. The
attribute watch_rt_disks, false, opens a master's tranger with no loop
(tranger2_startup() with yev_loop 0): no topic is watched, no instance is
held, and a follower of another process gets the records that are on disk
at its open and none after, with no error on either side. The lists,
iterators and feeds of THIS yuno, its commands included, are fed from memory
and do not change. True, the default, is as every release up to 7.33.0. A
tranger that is not asked as master ignores it (its own feeds need the loop).


 *          Copyright (c) 2020 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <sys/stat.h>

#define PCRE2_STATIC
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <command_parser.h>
#include <timeranger2.h>
#include <tr2_journal.h>
#include <tr_treedb.h>

#include "msg_ievent.h"
#include "c_timer.h"
#include "c_timer0.h"
#include "c_yuno.h"
#include "c_ievent_srv.h"
#include "c_ievent_cli.h"
#include "c_tranger.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  A refusal of the data a command was handed, with the split of the
 *  command parser and of C_TREEDB: from outside -- the kw carries
 *  `__username__`, C_IEVENT_SRV's stamp (command_is_external()) -- the
 *  mistake is the peer's, a WARNING without a stack; from C code it is a
 *  broken contract, an ERROR with one.
 */
#define log_refusal(gobj_, peer_, ...)                                  \
    do {                                                                \
        if(peer_) {                                                     \
            gobj_log_warning((gobj_), 0, __VA_ARGS__);                  \
        } else {                                                        \
            gobj_log_error((gobj_), LOG_OPT_TRACE_STACK, __VA_ARGS__);  \
        }                                                               \
    } while(0)

/*
 *  The compression of the old files (compress_after_days, compress-key-files)
 */
#define COMPRESS_SLICE_MS       5               /* of work */
#define COMPRESS_REST_MS        20              /* for the rest of the yuno, after each slice */
#define COMPRESS_FIRST_MS       (10*1000)       /* the first pass, after the start */
#define COMPRESS_PASS_MS        (60*60*1000)    /* from the end of a pass to the next one */
#define COMPRESS_NOT_OPEN_MS    (60*1000)       /* the same, when a topic was not open */
#define COMPRESS_MAX_WAITING    1000            /* works asked by command */

#define MAX_DAYS_OF_TOPIC       36500           /* of compress_after_days and keep_days */
#define MAX_PERIODS_OF_TOPIC    1000000         /* of keep_periods */
#define NOT_OPEN_TRIES          5               /* passes that do not find a topic open, and it is said */

/*
 *  The retention of the old files (keep_days, keep_periods)
 */
#define RETENTION_SLICE_MS      5               /* of work, and one purge at least */
#define RETENTION_REST_MS       20              /* for the rest of the yuno, after each slice */
#define RETENTION_FIRST_MS      (60*1000)       /* the first pass, after the start of the yuno and its load */
#define RETENTION_PASS_MS       (60*60*1000)    /* from the end of a pass to the next one */
#define RETENTION_NOT_OPEN_MS   (60*1000)       /* the same, when a topic was not open */
#define RETENTION_FILES         500             /* of a key in one purge: it blocks the yuno some tens of ms, and it is one batch of the archive */
#define RETENTION_FAILED_STOP   3               /* keys that fail with none purged in between */

/*
 *  The copies of the store (copy_at, copy-store)
 */
#define COPY_SLICE_MS           5               /* of work */
#define COPY_REST_MS            5               /* for the rest of the yuno: a store written all the time has to be caught up */
#define COPY_FIRST_MS           (10*1000)       /* the look at copy_at, after the start */
#define COPY_LOOK_MS            (60*60*1000)    /* copy_at is a time of the wall clock, and that clock can be set */
#define COPY_RETRY_MS           (59*60*1000)    /* after a copy that failed: over at the next look */

/*
 *  The journal of the store (journal_directory)
 */
#define JOURNAL_SLICE_MS        5               /* of the list of the files of the store */
#define JOURNAL_REST_MS         5
#define JOURNAL_RETRY_MS        (10*60*1000)    /* after a journal that failed */
#define JOURNAL_PERIOD_MIN_MS   100
#define JOURNAL_MIN_BYTES       (1024*1024)     /* with less, each round would list all the files again */

/*
 *  The cost of a peer's rkey regex (match_topic_keys())
 */
#define RKEY_PATTERN_MAX        4096    /* bytes of the pattern */
#define RKEY_COMPILED_MAX       65536   /* bytes of the compiled pattern, a local caller's */
#define RKEY_PEER_COMPILED_MAX  1024    /* bytes of the compiled pattern, a peer's */
#define RKEY_FIRST_LIMIT        8       /* frames a position, first search */
#define RKEY_MATCH_LIMIT        1000    /* frames a position, position by position */
#define RKEY_DEPTH_LIMIT        1000    /* backtracking depth of one match */
#define RKEY_HEAP_LIMIT_KB      1024    /* heap of one match */
#define RKEY_KEY_BUDGET_US      2000    /* the time of the positions of one key */
#define RKEY_MATCH_BUDGET_MS    2000    /* the whole walk over the keys */
#define RKEY_OUT_OF_TIME        (-10000) /* rkey_judge(): its time spent, the key not judged */
#define KEYS_EXACT_MAX          10000   /* keys of one exact `key` list (list-keys) */
/*
 *  The same values and the same judgement (rkey_judge()) as timeranger2's,
 *  where the measures are written: a key costs its first search, and when
 *  it goes position by position RKEY_KEY_BUDGET_US and one position more;
 *  the clock is asked before each key and before each position of a key
 *  judged position by position. Worst measured with 64 KB of code: 146 ms
 *  a key of 255 bytes; with 1 KB, 2.6 ms, and 9 ms the first key a new
 *  matcher judges (perf_timeranger2's README). So a peer's rkey (the kw of a
 *  peer, command_is_external(), as for log_refusal()) compiles to
 *  RKEY_PEER_COMPILED_MAX, and C_TRANGER's own code to RKEY_COMPILED_MAX.
 *  A peer's live list gets the same cap: `rkey_compiled_max` in the
 *  match_cond handed to timeranger2.
 */

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE json_t *match_topic_keys(
    hgobj gobj,
    BOOL peer,
    const char *topic_name,
    const char *rkey,
    json_t **jn_comment
);
PRIVATE json_t *exact_topic_keys(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_exact
);
PRIVATE json_t *exact_key_text(json_t *jn);
PRIVATE void set_key_range(hgobj gobj, json_t *jn_row, json_t *range);
PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_mem/rt_disk, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // must be owned
);
PRIVATE int publish_rt_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // rt_mem/rt_disk, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // must be owned
);

GOBJ_DECLARE_EVENT(EV_STORE_SYNCED);     // defined with the machine, below

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_print_tranger(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_json(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_cipher_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_reload_keys(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_topics(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_desc(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_topic(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_topic(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_topic(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_archive_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_compress_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_expand_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_compress_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_retention_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_copy_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_journal_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_copies(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_copy(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *purge_key_files_by_command(hgobj gobj, json_t *kw, hgobj src, BOOL archive);
PRIVATE json_t *cmd_open_list(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_close_list(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_add_record(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_list_data(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_keys(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_iterator(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_page(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_close_iterator(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_rt(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_close_rt(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE int mt_subscription_deleted(hgobj gobj, json_t *subs);
PRIVATE void reap_handles_of(hgobj gobj, hgobj owner, BOOL with_iterators);
PRIVATE BOOL iterator_is_live(hgobj gobj, const char *iterator_id);
PRIVATE int close_registered_iterator(hgobj gobj, const char *iterator_id);
PRIVATE void parts_creator(hgobj gobj, char *bf, size_t bfsize);
PRIVATE void keys_watch_creator(hgobj gobj, char *bf, size_t bfsize);
PRIVATE json_t *find_keys_watch(hgobj gobj, json_t *entry);
PRIVATE void drop_handles_of_topic(hgobj gobj, const char *topic_name);
PRIVATE int start_store_sync(hgobj gobj);
PRIVATE BOOL days_of_topic_ok(json_t *jn_days);
PRIVATE BOOL periods_of_topic_ok(json_t *jn_periods);
PRIVATE void start_compress_timer(hgobj gobj, int ms);
PRIVATE void start_copy_timer(hgobj gobj, int ms);
PRIVATE void open_journal(hgobj gobj);
PRIVATE void end_journal(hgobj gobj, BOOL timer_too);
PRIVATE int parse_copy_at(const char *copy_at);
PRIVATE void end_copy(hgobj gobj, BOOL timer_too);
PRIVATE void stop_compress(hgobj gobj);
PRIVATE void forget_compress_waiting(hgobj gobj, const char *topic_name, const char *key);
PRIVATE void start_retention_timer(hgobj gobj, int ms);
PRIVATE void stop_retention(hgobj gobj);
PRIVATE void end_store_alerts(hgobj gobj);
PRIVATE void work_retention(hgobj gobj);
PRIVATE json_t *retention_report(hgobj gobj);
PRIVATE int ignore_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record
);
PRIVATE int mark_deleted_key_of_keys_watch(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *iterator,
    void *user_data
);
PRIVATE json_t *get_single_key_page(
    hgobj gobj,
    json_t *iterator,
    json_int_t from_rowid,  // based 1
    json_int_t limit,
    BOOL backward
);
PRIVATE int mark_iterator_of_deleted_key(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *iterator,
    void *user_data
);
PRIVATE const char *deleted_key_of_iterator(hgobj gobj, const char *iterator_id);
PRIVATE json_t *find_handle_by_identity(
    hgobj gobj,
    const char *topic_name,
    const char *kind,
    const char *id,
    json_t *registered_ptr
);
PRIVATE json_t *open_part(hgobj gobj, const char *iterator_id, json_t *entry, json_t *part);
PRIVATE json_int_t part_renumbered(hgobj gobj, json_t *entry, json_t *part);
PRIVATE BOOL has_absolute_rowid_bound(json_t *match_cond);
PRIVATE json_t *open_part_with_bounds_moved(
    hgobj gobj,
    const char *iterator_id,
    json_t *entry,
    json_t *part,
    json_int_t moved
);
PRIVATE json_int_t key_purged(hgobj gobj, const char *topic_name, const char *key);
PRIVATE json_int_t part_shift(hgobj gobj, json_t *entry, json_t *part);
PRIVATE json_int_t key_range_int(hgobj gobj, const char *topic_name, const char *key, const char *field);
PRIVATE const char *purged_key_of_iterator(hgobj gobj, const char *iterator_id);
PRIVATE json_int_t topic_epoch(hgobj gobj, const char *topic_name);
PRIVATE int set_store_groups(hgobj gobj);
PRIVATE void refuse_store_appends(hgobj gobj);
PRIVATE void watch_owner(hgobj gobj, hgobj src);
PRIVATE void stamp_owner_user(hgobj gobj, json_t *jn_entry, json_t *kw);
PRIVATE BOOL user_may_in_topic(
    hgobj gobj,
    const char *permission,
    const char *topic_name, // NULL: the whole tranger
    json_t *kw,             // NOT owned
    hgobj src
);
PRIVATE const char *topic_of_handle(json_t *registry, const char *id);
PRIVATE json_t *refuse_foreign_handle(
    hgobj gobj,
    json_t *jn_entry,
    const char *kind,
    const char *id,
    json_t *kw,
    hgobj src
);
PRIVATE void say_min_sdk(hgobj gobj);
PRIVATE void say_keys(hgobj gobj);
PRIVATE void min_sdk_went_up(json_t *tranger, void *user_data);
PRIVATE BOOL command_is_external(json_t *kw);
PRIVATE BOOL refuse_peer_topic_name(hgobj gobj, BOOL peer, const char *topic_name);
PRIVATE const char *schema_owner_of_topic(json_t *tranger, const char *topic_name);
PRIVATE const char *schema_owner_or_mark(json_t *tranger, const char *topic_name);
PRIVATE BOOL refuse_peer_write_of_owned_topic(
    hgobj gobj,
    BOOL peer,
    const char *cmd,
    const char *topic_name
);
PRIVATE json_t *refuse_peer_new_topic(
    hgobj gobj,
    BOOL peer,
    const char *topic_name,
    const char *pkey,
    const char *system_flag,
    json_t *jn_cols,
    json_t *jn_var
);
PRIVATE const char *refuse_peer_record(
    hgobj gobj,
    BOOL peer,
    const char *topic_name,
    json_t *record,
    json_int_t __t__
);
PRIVATE BOOL refuse_peer_key(hgobj gobj, BOOL peer, const char *topic_name, const char *key);
PRIVATE int mask_hidden_cols_of_page(hgobj gobj, const char *topic_name, json_t *page);
PRIVATE BOOL path_is_not_a_directory(const char *path);
PRIVATE void oneshot_creator(hgobj gobj, char *bf, size_t bfsize);
PRIVATE json_t *refuse_list_too_long(
    hgobj gobj,
    const char *list_id,
    const char *topic_name,
    json_int_t max_records,
    json_t *kw
);
PRIVATE const char *feed_id_of_command(
    hgobj gobj,
    json_t *kw,
    const char *topic_name,
    const char *id,
    char *bf,
    size_t bfsize
);
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE int ac_sync(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING, "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,  "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_print_tranger[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"), // TODO pon database
SDATAPM (DTP_BOOLEAN,   "expanded",     0,              0,          "No expanded (default) return [[size]]"),
SDATAPM (DTP_INTEGER,   "lists_limit",  0,              0,          "Expand lists only if size < limit. 0 no limit"),
SDATAPM (DTP_INTEGER,   "dicts_limit",  0,              0,          "Expand dicts only if size < limit. 0 no limit"),
SDATAPM (DTP_STRING,    "path",         0,              0,          "Drill into a subpath (kw_find_path style, `-delimited) to lazily expand it"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_check_json[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "max_refcount",   0,              "0",        "Also report the jsons held more than this many times (0: only the corrupted ones)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_topics[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "expanded",     0,              0,          "Return a dict per topic (topic_name, system_flag, pkey, tkey) instead of just its name"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_desc[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_open_topic[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_create_topic[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "pkey",         0,              "id",       "Primary Key"),
SDATAPM (DTP_STRING,    "tkey",         0,              "tm",       "Time Key"),
SDATAPM (DTP_STRING,    "system_flag",  0,              "sf_string_key", "System flag: sf_string_key|sf_rowid_key|sf_int_key|sf_t_ms|sf_tm_ms|sf_cipher_record (the records of the topic are written encrypted: the store needs keys, see the keys_file attribute), future: sf_zip_record"),
SDATAPM (DTP_JSON,      "jn_cols",      0,              0,          "Cols"),
SDATAPM (DTP_JSON,      "jn_var",       0,              0,          "Var"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_topic[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Force delete"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_key[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "key",          0,              0,          "Key (primary key) to delete"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Force delete: required when the key holds records"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_key_files[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "key",          0,              0,          "Key whose old files are deleted; empty: every key of the topic"),
SDATAPM (DTP_JSON,      "before",       0,              0,          "Delete the files of the records appended before this time: an integer (topic unit of t), or a date string"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_archive_key_files[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "key",          0,              0,          "Key whose old files are archived; empty: every key of the topic"),
SDATAPM (DTP_JSON,      "before",       0,              0,          "Archive the files of the records appended before this time: an integer (topic unit of t), or a date string"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_compress_key_files[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "key",          0,              0,          "Key whose old files are taken; empty: every key of the topic"),
SDATAPM (DTP_JSON,      "before",       0,              0,          "The files of the records appended before this time: an integer (topic unit of t), or a date string. Empty: every file but the one of now"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_add_record[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_INTEGER,   "__t__",        0,              0,          "Time of record (topic unit); 0 = now"),
SDATAPM (DTP_INTEGER,   "user_flag",    0,              0,          "User flag of record"),
SDATAPM (DTP_JSON,      "record",       0,              0,          "Record: a dict (or its json text) with the topic's pkey"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_open_list[] = {
/*-PM----type-----------name--------------------flag--------default-description---------- */
SDATAPM (DTP_STRING,    "list_id",              0,          0,      "Id of list"),
SDATAPM (DTP_STRING,    "topic_name",           0,          0,      "Topic name"),
SDATAPM (DTP_STRING,    "key",                  0,          0,      "match_cond:"),
SDATAPM (DTP_JSON,      "from_tm",              0,          0,      "match_cond: an integer (topic unit), or a string: a JSON integer, else a date"),
SDATAPM (DTP_JSON,      "to_tm",                0,          0,      "match_cond: an integer (topic unit), or a string: a JSON integer, else a date"),
SDATAPM (DTP_INTEGER,   "from_rowid",           0,          0,      "match_cond:"),
SDATAPM (DTP_INTEGER,   "to_rowid",             0,          0,      "match_cond:"),
SDATAPM (DTP_JSON,      "from_t",               0,          0,      "match_cond: an integer (topic unit), or a string: a JSON integer, else a date"),
SDATAPM (DTP_JSON,      "to_t",                 0,          0,      "match_cond: an integer (topic unit), or a string: a JSON integer, else a date"),
SDATAPM (DTP_STRING,    "fields",               0,          0,      "match_cond: Only this fields"),
SDATAPM (DTP_STRING,    "rkey",                 0,          0,      "match_cond: regex (PCRE2) over the keys; only for a KEYLESS list. Governs both the disk load AND the realtime feed"),
SDATAPM (DTP_BOOLEAN,   "return_data",          0,          0,      "True for return list data"),
SDATAPM (DTP_BOOLEAN,   "backward",             0,          0,      "match_cond:"),
SDATAPM (DTP_BOOLEAN,   "only_md",              0,          0,      "match_cond: don't load jn_record on loading disk"),
SDATAPM (DTP_INTEGER,   "user_flag",            0,          0,      "match_cond:"),
SDATAPM (DTP_INTEGER,   "not_user_flag",        0,          0,      "match_cond:"),
SDATAPM (DTP_INTEGER,   "user_flag_mask_set",   0,          0,      "match_cond:"),
SDATAPM (DTP_INTEGER,   "user_flag_mask_notset",0,          0,      "match_cond:"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_close_list[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "list_id",              0,          0,      "Id of list"),
SDATAPM (DTP_STRING,    "topic_name",           0,          0,      "Topic name"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_get_list_data[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "list_id",              0,          0,      "Id of list"),
SDATAPM (DTP_STRING,    "topic_name",           0,          0,      "Topic name"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_list_keys[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "topic_name",           0,          0,      "Topic name"),
SDATAPM (DTP_JSON,      "key",                  0,          0,      "Exact keys: a key, or a list of keys (at most 10000). Answers those the topic has, in the order asked. Not with rkey"),
SDATAPM (DTP_STRING,    "rkey",                 0,          0,      "Regex (PCRE2) the key must match (empty = every key). Not with key"),
SDATAPM (DTP_STRING,    "order",                0,          0,      "Sort the matching keys: 'key' (default) or 'records'"),
SDATAPM (DTP_BOOLEAN,   "desc",                 0,          0,      "Sort descending"),
SDATAPM (DTP_INTEGER,   "from",                 0,          0,      "First matching key of the page (1-based; needs limit)"),
SDATAPM (DTP_INTEGER,   "limit",                0,          0,      "Page size. 0 (default) = every matching key, answered as a plain list (as before); >0 answers a page: {total_rows, pages, data}"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_open_iterator[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "iterator_id",          0,          0,      "Id of iterator (optional, defaults to key)"),
SDATAPM (DTP_STRING,    "topic_name",           0,          0,      "Topic name"),
SDATAPM (DTP_STRING,    "key",                  0,          0,      "Key to iterate (this or rkey)"),
SDATAPM (DTP_STRING,    "rkey",                 0,          0,      "Regex (PCRE2) of the keys to iterate, concatenated in key order like tr2list ('.*' = every key; this or key)"),
SDATAPM (DTP_BOOLEAN,   "backward",             0,          0,      "Iterate backward"),
SDATAPM (DTP_INTEGER,   "from_t",               0,          0,      "match_cond: from persistence time (t, topic unit; 0=unbounded)"),
SDATAPM (DTP_INTEGER,   "to_t",                 0,          0,      "match_cond: to persistence time (t, topic unit; 0=unbounded)"),
SDATAPM (DTP_INTEGER,   "from_tm",              0,          0,      "match_cond: from message time (tm, topic unit; 0=unbounded)"),
SDATAPM (DTP_INTEGER,   "to_tm",                0,          0,      "match_cond: to message time (tm, topic unit; 0=unbounded)"),
SDATAPM (DTP_INTEGER,   "from_rowid",           0,          0,      "match_cond: first rowid (1-based; negative=from end; 0=unbounded)"),
SDATAPM (DTP_INTEGER,   "to_rowid",             0,          0,      "match_cond: last rowid (negative=from end; 0=unbounded)"),
SDATAPM (DTP_INTEGER,   "user_flag",            0,          0,      "match_cond: exact user_flag"),
SDATAPM (DTP_INTEGER,   "not_user_flag",        0,          0,      "match_cond: exclude records with this user_flag"),
SDATAPM (DTP_INTEGER,   "user_flag_mask_set",   0,          0,      "match_cond: user_flag bits that must be set"),
SDATAPM (DTP_INTEGER,   "user_flag_mask_notset",0,          0,      "match_cond: user_flag bits that must be clear"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_get_page[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "iterator_id",          0,          0,      "Id of iterator"),
SDATAPM (DTP_INTEGER,   "from_rowid",           0,          0,      "First rowid of the page (based 1)"),
SDATAPM (DTP_INTEGER,   "limit",                0,          0,      "Page size (nº of records)"),
SDATAPM (DTP_BOOLEAN,   "backward",             0,          0,      "Page backward"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_close_iterator[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "iterator_id",          0,          0,      "Id of iterator"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_open_rt[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "rt_id",                0,          0,      "Id of the realtime feed"),
SDATAPM (DTP_STRING,    "topic_name",           0,          0,      "Topic name"),
SDATAPM (DTP_STRING,    "key",                  0,          0,      "Key to follow (empty = all keys)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_close_rt[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "rt_id",                0,          0,      "Id of the realtime feed"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_delete_copy[] = {
/*-PM----type-----------name--------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "copy_id",              0,          0,      "Id of the copy, see list-copies"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-------json_fn---------description--*/
SDATACM (DTP_SCHEMA,    "help",             a_help,     pm_help,    cmd_help,       "Command's help"),
SDATACM (DTP_SCHEMA,    "authzs",           0,          pm_authzs,  cmd_authzs,     "Authorization's help"),

/*-CMD2---type----------name----------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "",                 0,              0,      0,                  0,                  "\nThe store\n---------"),
SDATACM2 (DTP_SCHEMA,   "topics",           SDF_AUTHZ_X,    0,      pm_topics,          cmd_topics,         "List topics: names, or with expanded=1 a dict per topic (system_flag tells the time unit of t/tm)"),
SDATACM2 (DTP_SCHEMA,   "print-tranger",    SDF_AUTHZ_X,    0,      pm_print_tranger,   cmd_print_tranger,  "Print tranger"),
SDATACM2 (DTP_SCHEMA,   "check-json",       SDF_AUTHZ_X,    0,      pm_check_json,      cmd_check_json, "Check json refcounts of the tranger (permission 'read', as print-tranger)"),
SDATACM2 (DTP_SCHEMA,   "cipher-info",      SDF_AUTHZ_X,    0,      0,                  cmd_cipher_info, "Encryption at rest of the store: whether it has keys, whether it encrypts its new records, and the key versions it holds. Never a key (permission 'read')"),
SDATACM2 (DTP_SCHEMA,   "reload-keys",      SDF_AUTHZ_X,    0,      0,                  cmd_reload_keys, "Encryption at rest: read the file of keys again (the keys_file attribute), and forget the keys of the groups (each one is read again at its next record), after a rotation or a delete of a key. Only the master needs it, and it writes with the new key from then on. A replica takes the new keys by itself (one built with an SDK before 7.46.0 does not: reload it before the master). A file that does not load changes nothing. It sets the groups of the config again too (groups_keys_dir, topic_groups): a store that started with no keys or with no groups gets them, and when they cannot be set it answers -1 and the appends stay refused (permission 'write')"),

/*-CMD2---type----------name----------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "",                 0,              0,      0,                  0,                  "\nTopics\n------"),
SDATACM2 (DTP_SCHEMA,   "desc",             SDF_AUTHZ_X,    0,      pm_desc,            cmd_desc,           "Schema of topic or full"),
SDATACM2 (DTP_SCHEMA,   "create-topic",     SDF_AUTHZ_X,    0,      pm_create_topic,    cmd_create_topic,   "Create topic"),
SDATACM2 (DTP_SCHEMA,   "open-topic",       SDF_AUTHZ_X,    0,      pm_open_topic,    cmd_open_topic,   "Open topic"),
SDATACM2 (DTP_SCHEMA,   "delete-topic",     SDF_AUTHZ_X,    0,      pm_delete_topic,    cmd_delete_topic,   "Delete topic"),

/*-CMD2---type----------name----------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "",                 0,              0,      0,                  0,                  "\nKeys and their old files\n------------------------"),
SDATACM2 (DTP_SCHEMA,   "list-keys",        SDF_AUTHZ_X,    0,      pm_list_keys,       cmd_list_keys,      "List the keys of a topic with their record counts and their time span (fr_t/to_t, fr_tm/to_tm)"),
SDATACM2 (DTP_SCHEMA,   "delete-key",       SDF_AUTHZ_X,    0,      pm_delete_key,      cmd_delete_key,     "Delete a whole key (primary key) and every record it holds. Irrecoverable, master-only; force=1 when the key is not empty"),
SDATACM2 (DTP_SCHEMA,   "delete-key-files", SDF_AUTHZ_X,    0,      pm_delete_key_files, cmd_delete_key_files, "Delete the old files of a key (every key without key=): the records appended before `before`, with every g_rowid kept. Irrecoverable, master-only"),
SDATACM2 (DTP_SCHEMA,   "archive-key-files",SDF_AUTHZ_X,    0,      pm_archive_key_files, cmd_archive_key_files, "As delete-key-files, and the files taken out of the topic are kept, in a batch of the archive_directory attribute, for another process. Master-only"),
SDATACM2 (DTP_SCHEMA,   "compress-key-files",SDF_AUTHZ_X,   0,      pm_compress_key_files, cmd_compress_key_files, "Compress the content of the old files of a key (every key without key=). No record is lost, and they are read as always. It works in the background: see compress-info. Master-only; permission 'write'"),
SDATACM2 (DTP_SCHEMA,   "expand-key-files", SDF_AUTHZ_X,    0,      pm_compress_key_files, cmd_expand_key_files, "Undo compress-key-files, in the background too: before a program that does not know the compressed files reads the store. Take the topic out of compress_after_days first. Master-only; permission 'write'"),
SDATACM2 (DTP_SCHEMA,   "compress-info",    SDF_AUTHZ_X,    0,      0,                  cmd_compress_info,  "The compression of the old files: what is compressed by the configuration, the work that is on, how much is waiting, and the last report of each topic (permission 'read')"),
SDATACM2 (DTP_SCHEMA,   "retention-info",   SDF_AUTHZ_X,    0,      0,                  cmd_retention_info, "The retention of the old files (keep_days, keep_periods): the days or the periods of each topic, the work that is on, and the last report of each topic (permission 'read')"),

/*-CMD2---type----------name----------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "",                 0,              0,      0,                  0,                  "\nCopies and journal of the store\n-------------------------------"),
SDATACM2 (DTP_SCHEMA,   "list-copies",      SDF_AUTHZ_X,    0,      0,                  cmd_list_copies,    "The copies of the store, the one that is on, how the last one ended, and the time of the next one (permission 'read')"),
SDATACM2 (DTP_SCHEMA,   "copy-store",       SDF_AUTHZ_X,    0,      0,                  cmd_copy_store,     "Make a coherent copy of the whole store in the copy_directory attribute, with hard links and in the background, while the yuno works: follow it with list-copies. To restore one: the program tr2restore. Master-only, permission 'write'"),
SDATACM2 (DTP_SCHEMA,   "delete-copy",      SDF_AUTHZ_X,    0,      pm_delete_copy,     cmd_delete_copy,    "Delete a copy of the store (permission 'delete')"),
SDATACM2 (DTP_SCHEMA,   "journal-info",     SDF_AUTHZ_X,    0,      0,                  cmd_journal_info,   "The journal of the store (journal_directory), for its replica in another machine: its epoch, its last round and the instant of it, the round where the list of the files is whole (base_round, -1: not yet), and the last failure (permission 'read')"),

/*-CMD2---type----------name----------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "",                 0,              0,      0,                  0,                  "\nRecords\n-------"),
SDATACM2 (DTP_SCHEMA,   "open-list",        SDF_AUTHZ_X,    0,      pm_open_list,       cmd_open_list,      "Open list. With return_data=1 loads and returns the matching records, auto-closing (one-shot read); else the list stays open collecting appends until close-list"),
SDATACM2 (DTP_SCHEMA,   "close-list",       SDF_AUTHZ_X,    0,      pm_close_list,      cmd_close_list,     "Close list"),
SDATACM2 (DTP_SCHEMA,   "get-list-data",    SDF_AUTHZ_X,    0,      pm_get_list_data,   cmd_get_list_data,  "Get list data"),
SDATACM2 (DTP_SCHEMA,   "add-record",       SDF_AUTHZ_X,    0,      pm_add_record,      cmd_add_record,     "Append a record to a topic (it carries the topic's pkey). Master-only; permission 'write'"),

/*-CMD2---type----------name----------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "",                 0,              0,      0,                  0,                  "\nPages\n-----"),
SDATACM2 (DTP_SCHEMA,   "open-iterator",    SDF_AUTHZ_X,    0,      pm_open_iterator,   cmd_open_iterator,  "Open a stateful iterator on one key (key=) or on several concatenated in key order (rkey=), index only, no upfront load, for cursor pagination; close with close-iterator"),
SDATACM2 (DTP_SCHEMA,   "get-page",         SDF_AUTHZ_X,    0,      pm_get_page,        cmd_get_page,       "Get a page of records from an open iterator: data is {total_rows, pages, data}"),
SDATACM2 (DTP_SCHEMA,   "close-iterator",   SDF_AUTHZ_X,    0,      pm_close_iterator,  cmd_close_iterator, "Close an iterator opened with open-iterator"),

/*-CMD2---type----------name----------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "",                 0,              0,      0,                  0,                  "\nRealtime\n--------"),
SDATACM2 (DTP_SCHEMA,   "open-rt",          SDF_AUTHZ_X,    0,      pm_open_rt,         cmd_open_rt,        "Open a realtime feed on a topic key (no history load); new appends are published as EV_TRANGER_RECORD_ADDED. Close with close-rt"),
SDATACM2 (DTP_SCHEMA,   "close-rt",         SDF_AUTHZ_X,    0,      pm_close_rt,        cmd_close_rt,       "Close a realtime feed opened with open-rt"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default---------description---------- */
SDATA (DTP_POINTER,     "tranger",          0,                  0,              "Tranger handler"),
SDATA (DTP_STRING,      "path",             SDF_RD|SDF_REQUIRED,"",             "Path of database"),
SDATA (DTP_STRING,      "database",         SDF_RD,             "",             "Database name"),
SDATA (DTP_STRING,      "filename_mask",    SDF_RD|SDF_REQUIRED,"%Y-%m-%d",    "Organization of tables (file name format, see strftime())"),

SDATA (DTP_INTEGER,     "xpermission",      SDF_RD,             "1528",         "Use in creation, default 1528 (02770 in octal)"),
SDATA (DTP_INTEGER,     "rpermission",      SDF_RD,             "432",          "Use in creation, default 432 (0660 in octal)"),
SDATA (DTP_INTEGER,     "on_critical_error",SDF_RD,             "2",            "exit on error (Zero to avoid restart)"),
SDATA (DTP_STRING,      "archive_directory",SDF_RD,             "",             "Where archive-key-files keeps the old files it takes out of a topic, a batch per key and purge (tranger2_archive_key_files()): an absolute path that exists, on the filesystem of the store. Empty: archive-key-files is refused"),
SDATA (DTP_STRING,      "copy_directory",   SDF_RD,             "",             "Where the copies of the store go, <copy_directory>/<database>/<copy_id>: an absolute path that exists, on the filesystem of the store, neither inside it nor holding it. The directory of a database is of ONE store: two stores with a database of the same name need two of them. Empty (the default): copy-store is refused. Configuration, never a parameter of the command"),
SDATA (DTP_INTEGER,     "copies_kept",      SDF_RD,             "1",            "The copies of the store left when a new one is whole, the oldest ones are removed. 0: all of them stay"),
SDATA (DTP_STRING,      "journal_directory",SDF_RD,             "",             "Where the store writes its journal, <journal_directory>/<database>: which files changed, in rounds, for archive_sender to keep a replica of the store in another machine. An absolute path that exists, neither inside the store nor holding it. Two stores with a database of the same name need two of them. Empty (the default): no journal. Configuration, never a parameter of a command"),
SDATA (DTP_INTEGER,     "journal_period",   SDF_RD,             "1000",         "Milliseconds from the first write after a round of the journal to the end of the next round, 100 at least. What the replica can lose if the machine dies is this time and the one of the network"),
SDATA (DTP_INTEGER,     "journal_max_bytes",SDF_RD,             "268435456",    "The size of the rounds of the journal, 1048576 at least: with more, it begins again with a new list of the files, and the one of before is removed at the next time. So the journal takes two times this in the disk, at most"),
SDATA (DTP_STRING,      "copy_at",          SDF_RD,             "",             "Make a copy of the store each day at this local time, \"HH:MM\". One that was missed because the yuno did not run is made after its start. Empty (the default): only copy-store makes them. A copy that fails raises the alert store_copy_failed, and is tried again in an hour"),
SDATA (DTP_STRING,      "keys_file",        SDF_RD,             "",             "Encryption at rest: the path of the file with the keys of the store, a json {\"keys\": {\"1\": \"<64 hex digits>\"}} that only its owner reads (0600), see tranger2_set_keys(). With it every new record of the store is written encrypted, and the store keeps a marker: opened later with no keys it refuses its appends. A file that does not load is a critical error (on_critical_error), and the store refuses its appends. Empty: a plain store. A path, never the keys: no key goes in a config"),
SDATA (DTP_STRING,      "groups_keys_dir",  SDF_RD,             "",             "Encryption at rest, the key of a group: the directory of the files of keys of the groups of the store, <dir>/<group>.keys, of its owner alone (0700). A group is a set of keys of the store with a keyring of its own (see topic_groups); a group with no file is locked: its records are not read and its appends are refused. Needs keys_file; with keys that say \"encrypt\": false the groups only read. A directory that is refused is a critical error, and the store refuses its appends. Empty: no groups"),
SDATA (DTP_BOOLEAN,     "groups_autocreate",SDF_RD,             "0",            "With groups_keys_dir: a master makes the file of keys of a group at its first record. False (the default): the keeper makes each one (create-store-key of the agent)"),
SDATA (DTP_DICT,        "topic_groups",     SDF_RD,             "{}",           "With groups_keys_dir: the group of the keys of each topic, {\"<topic>\": \"<group>\"}. The group \"{key}\" is the group named as the key itself: a keyring for each key (a device, a user). A topic that is not named is of the store. It needs groups_keys_dir: without it, or with a group that is not a name, it is a critical error and the store refuses its appends (a record of a group is never written with the key of the store)"),
SDATA (DTP_DICT,        "keep_days",        SDF_RD,             "{}",           "Retention: delete the old files of a topic, in the background: {\"<topic>\": <days>}. The records of the last <days> days stay, and one or two files more of each key. A minute after the start and then each hour, a few milliseconds at a time, the files that are older are deleted, or archived when archive_directory is set, with every g_rowid kept. The last file of a key stays always, however old it is, and so does the one before the first that stays when more than <days> days are between them (a clock that was ahead, for less than <days> days). A record that comes later with a time of a period that is gone is refused. 0: keep everything. Only a master does it, only on a topic that is open, only when the ids of its files sort as time (not a queue), and never on a topic of a msg2db. Of a treedb, only a topic whose schema says 'history': true, and not the files with a record that a snap holds. Empty, the default: nothing is deleted. A pass that fails raises the alert store_retention_failed. See retention-info"),
SDATA (DTP_DICT,        "keep_periods",     SDF_RD,             "{}",           "Retention, in periods of the files: {\"<topic>\": <periods>}. As keep_days, but it counts the periods of the filename_mask of the topic, and not days: with \"%Y\", {\"users_accesses\": 5} keeps the file of this year (UTC) and the ones of the 5 years before it. They are periods of time and not a number of files: a key that was silent for a year has no file of it. 0: keep everything. A store keeps the filename_mask that it was made with: if its files are of a shorter period than the filename_mask of the configuration, no file goes, with an ERROR. A topic goes in keep_days or here: in the two of them its old files stay, with an ERROR. Empty, the default: nothing is deleted"),
SDATA (DTP_DICT,        "compress_after_days",SDF_RD,           "{}",           "Compress the content of the old files of a topic, in the background: {\"<topic>\": <days>}. The files of today and of the <days> days before it stay as they are (0: only the ones of today), the older ones are compressed: at the start and then each hour, a few milliseconds at a time. Its records are read, and appended, as always. Only a master does it, only on a topic that is open, and only when the ids of its files sort as time (not a queue). Empty, the default: nothing is compressed. Every program that reads the store must be of an SDK that knows the compressed files. See compress-key-files, expand-key-files and compress-info"),
SDATA (DTP_INTEGER,     "sync_ms",          SDF_RD,             "0",            "Durability against a power cut: every `sync_ms` milliseconds a master asks the kernel to write to the disk what the store wrote (tranger2_start_sync(): the files that changed, without blocking the yuno). Only the first one, at the start, is a syncfs() that blocks it. 0, the default: never, the kernel writes when it wants (some seconds). Who needs to know that a record is in the disk sends EV_TRANGER_SYNC, with any sync_ms. Its timer is checked at each periodic time of the yuno (timeout_periodic of C_YUNO, 1 second by default), so the store is not synced more often than that: with a sync_ms under it, a power cut can lose up to that time. It makes the store safer, not faster"),
SDATA (DTP_BOOLEAN,     "master",           SDF_RD,             "0",            "the master is the only that can write. Read, it answers what the tranger IS: false after a lost lock"),
SDATA (DTP_BOOLEAN,     "watch_rt_disks",   SDF_RD,             "1",            "A master watches disks/ of each topic it opens, to feed the realtime readers of OTHER processes (rt_by_disk followers: a replica, tr2list --follow): one inotify instance of the yuno's user per open topic. False: no watch and no instance; such a reader gets the records on disk at its open and none after. The lists, iterators and feeds of this yuno do not change. Ignored when `master` is false"),
SDATA (DTP_INTEGER,     "max_command_records",SDF_RD,           "0",              "Maximum records ONE command of a peer (a kw with __username__) makes the tranger read, 0 no limit (the default). A get-page with a larger `limit` is refused; an open-list that matches more (return_data, or the history of a live list) is refused, after reading one record more than the maximum; a live list that reaches it with its appends drops the records it kept and get-list-data is refused, its appends are still published. C code of the yuno is not bounded"),
SDATA (DTP_INTEGER,     "max_owner_handles",SDF_RD,             "0",              "Maximum handles (live lists, iterators and realtime feeds, counted together) ONE owner holds open at a time through the commands of a peer (a kw with __username__), 0 no limit (the default). The owner is the channel the command came by and its user, as for a handle refused to another session. An open-list (live), open-iterator or open-rt past it is refused: the owner closes a handle first. C code of the yuno is not bounded"),
SDATA (DTP_POINTER,     "user_data",        0,                  0,              "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,              "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,              "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *  HACK strict ascendant value!
 *  required paired correlative strings
 *  in s_user_trace_level
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t pm_authz_create[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,       "topic_name",       0,          "",             "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_write[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,       "topic_name",       0,          "",             "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_list[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,       "topic_name",       0,          "",             "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_read[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,       "topic_name",       0,          "",             "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_delete[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,       "topic_name",       0,          "",             "Topic name"),
SDATA_END()
};

/*
 *  A subscription to EV_TRANGER_RECORD_ADDED (EVF_AUTHZ_SUBSCRIBE) asks what
 *  a read of the same records asks: `read`, found by its alias. Up to 7.25.4
 *  the feed carried no flag, so with enable_subscription_authz on a user
 *  without `read` still got every record of the feeds that others opened.
 */
PRIVATE const char *read_alias[] = {"__subscribe_event__", 0};

PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name------------flag----alias-------items---------------description--*/
SDATAAUTHZ (DTP_SCHEMA, "create",       0,      0,          pm_authz_create,    "Permission to create topics"),
SDATAAUTHZ (DTP_SCHEMA, "write",        0,      0,          pm_authz_write,     "Permission to write topics"),
SDATAAUTHZ (DTP_SCHEMA, "list",         0,      0,          pm_authz_list,      "Permission to list topics"),
SDATAAUTHZ (DTP_SCHEMA, "read",         0,      read_alias, pm_authz_read,      "Permission to read topics, and to subscribe to their realtime feed"),
SDATAAUTHZ (DTP_SCHEMA, "delete",       0,      0,          pm_authz_delete,    "Permission to delete topics and keys"),
SDATA_END()
};

/*---------------------------------------------*
 *      The retention of one topic, in a pass
 *---------------------------------------------*/
typedef struct {
    char topic_name[NAME_MAX + 1];
    json_t *jn_keys;        // the keys of the topic when it began. NULL: no work is on
    size_t first_key;       // the index where it begins, the others follow in a ring
    size_t keys_seen;
    size_t failed_in_a_row; // with none purged in between
    BOOL key_counted;       // the key that is on is in keys_purged
    json_int_t days;        // of keep_days, 0 with keep_periods
    json_int_t periods;     // of keep_periods, 0 with keep_days
    char filename_mask[NAME_MAX + 1];   // of its files
    BOOL history;           // a topic of a treedb: its snaps hold files
    json_int_t before;      // in the unit of t of the topic
    json_int_t period;      // from `before` to now, in the same unit
    json_int_t rows;
    json_int_t keys_purged;
    json_int_t keys_failed;
    const char *stopped;    // why it did not see every key, NULL if it did
} retention_work_t;

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_t *tranger;
    json_t *lists;      // open lists registry: list_id -> integer pointer of the list handle
    json_t *iterators;  // open iterators registry: iterator_id -> integer pointer of the iterator handle
    json_t *rts;        // open realtime feeds registry: rt_id -> integer pointer of the rt handle
    hgobj gobj_sync_timer;  // only with sync_ms > 0 in a master
    BOOL syncing;           // a sync is on: EV_STORE_SYNCED says its end
    uint64_t sync_gen;      // what the store had written when it began
    BOOL tell_synced;       // somebody waits for its end (EV_TRANGER_SYNCED)
    BOOL sync_again;        // somebody asked after a later write: another at its end
    BOOL sync_on_stop;      // the store is synced while it works: at its stop too
    BOOL groups_set;        // the groups of the config are in the tranger (or it asks for none)

    hgobj gobj_compress_timer;      // made at the first work of compression
    tranger2_compress_t *compress_job;  // the one that is on
    json_t *compress_waiting;       // [{topic_name, key, before, op}]
    json_t *compress_reports;       // topic_name -> the last report
    json_t *compress_not_open;      // topic_name -> passes that found it not open, one after another
    int compress_pass_ms;           // from the end of a pass to the next one
    BOOL compress_pass_on;          // the works of a pass are not all done
    uint64_t t_compress_pass;       // msectimer of the next pass, 0: none

    hgobj gobj_retention_timer;     // made with keep_days or keep_periods
    retention_work_t retention_work;    // the one that is on
    json_t *retention_waiting;      // the topics of this pass that follow it
    json_t *retention_reports;      // topic_name -> the last report
    json_t *retention_not_open;     // topic_name -> passes that found it not open, one after another
    json_t *retention_refused;      // topic_name -> why its files cannot be taken
    json_t *retention_next_key;     // topic_name -> where the next work begins, after one that was stopped
    BOOL retention_look_soon;       // a topic of this pass was not open
    BOOL retention_failed;          // a key of this pass failed
    BOOL retention_alert;           // a pass failed, and it was said

    hgobj gobj_copy_timer;          // made at the first copy of the store, or with copy_at
    tranger2_copy_t *copy_job;      // the one that is on
    BOOL copy_cleans;               // it makes no copy, it removes files
    BOOL copy_asked;                // copy-store while a job removes files: it follows
    BOOL clean_asked;               // delete-copy while a job is on: its files go after it
    BOOL copy_alert;                // the last copy failed, and it was said
    int copy_at;                    // minutes from midnight, -1: no copy each day
    uint64_t t_copy_retry;          // msectimer: not before, after a copy that failed
    uint64_t t_copy_start;          // monotonic ms
    json_t *copy_report;            // how the last copy ended

    hgobj gobj_journal_timer;       // made with journal_directory
    tranger2_journal_t *journal;    // NULL: none, or it failed and waits for the next try
    uint64_t t_journal_round;       // msectimer: the end of the round. 0: nothing was written
    BOOL journal_alert;             // it failed, and it was said
    json_t *journal_failure;        // the report of the last one that failed

} PRIVATE_DATA;





            /******************************
             *      Framework Methods
             ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->copy_at = -1;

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

    /*
     *  HACK low level service: tranger must be here in create method instead of mt_start.
     */
    json_t *jn_tranger = json_pack("{s:s, s:s, s:s, s:i, s:i, s:i, s:b}",
        "path", gobj_read_str_attr(gobj, "path"),
        "database", gobj_read_str_attr(gobj, "database"),
        "filename_mask", gobj_read_str_attr(gobj, "filename_mask"),
        "xpermission", (int)gobj_read_integer_attr(gobj, "xpermission"),
        "rpermission", (int)gobj_read_integer_attr(gobj, "rpermission"),
        "on_critical_error", (int)gobj_read_integer_attr(gobj, "on_critical_error"),
        "master", gobj_read_bool_attr(gobj, "master")
    );

    /*
     *  A master with no loop watches no disks/ (see watch_rt_disks above)
     */
    yev_loop_h yev_loop = yuno_event_loop();
    if(gobj_read_bool_attr(gobj, "master") && !gobj_read_bool_attr(gobj, "watch_rt_disks")) {
        yev_loop = 0;
    }

    priv->tranger = tranger2_startup(
        gobj,
        jn_tranger, // owned
        yev_loop
    );
    gobj_write_pointer_attr(gobj, "tranger", priv->tranger);

    /*
     *  Encryption at rest: the keys come before any topic is opened.
     *  Keys that were asked for and do not load never leave a store that
     *  writes plain records.
     */
    const char *keys_file = gobj_read_str_attr(gobj, "keys_file");
    if(priv->tranger && !empty_string(keys_file)) {
        if(tranger2_set_keys_from_file(priv->tranger, keys_file) < 0) {
            tranger2_require_keys(priv->tranger);
            gobj_log_critical(gobj, (int)gobj_read_integer_attr(gobj, "on_critical_error"),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "The keys of the store do not load: its encrypted records are not read and its appends are refused",
                "keys_file",    "%s", keys_file,
                "path",         "%s", gobj_read_str_attr(gobj, "path"),
                "database",     "%s", gobj_read_str_attr(gobj, "database"),
                NULL
            );
        }
    } else if(priv->tranger) {
        /*
         *  A store that encrypted, in a yuno whose config names no keys:
         *  said once, here, and not at each record that is refused or
         *  not read.
         */
        json_t *jn_keys_info = tranger2_keys_info(priv->tranger);
        BOOL required = kw_get_bool(gobj, jn_keys_info, "required", 0, 0);
        JSON_DECREF(jn_keys_info)
        if(required && gobj_read_bool_attr(gobj, "master")) {
            gobj_log_critical(gobj, (int)gobj_read_integer_attr(gobj, "on_critical_error"),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "The store is encrypted and this yuno has no keys_file: its encrypted records are not read and its appends are refused",
                "path",         "%s", gobj_read_str_attr(gobj, "path"),
                "database",     "%s", gobj_read_str_attr(gobj, "database"),
                NULL
            );
        } else if(required) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "The store is encrypted and this yuno has no keys_file: its encrypted records are not read",
                "path",         "%s", gobj_read_str_attr(gobj, "path"),
                "database",     "%s", gobj_read_str_attr(gobj, "database"),
                NULL
            );
        }
    }

    /*
     *  The groups, on top of the keys. Groups that were asked for and
     *  cannot be set never leave their records to the key of the store.
     */
    if(priv->tranger) {
        if(set_store_groups(gobj) < 0) {
            refuse_store_appends(gobj);
            gobj_log_critical(gobj, (int)gobj_read_integer_attr(gobj, "on_critical_error"),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "The groups of the store cannot be set: its appends are refused",
                "groups_keys_dir", "%s", gobj_read_str_attr(gobj, "groups_keys_dir"),
                "path",         "%s", gobj_read_str_attr(gobj, "path"),
                "database",     "%s", gobj_read_str_attr(gobj, "database"),
                NULL
            );
        } else {
            priv->groups_set = TRUE;
        }
    }

    say_min_sdk(gobj);
    say_keys(gobj);
    if(priv->tranger) {
        tranger2_set_min_sdk_callback(priv->tranger, min_sdk_went_up, gobj);
    }

    if(gobj_read_integer_attr(gobj, "sync_ms") > 0 && gobj_read_bool_attr(gobj, "master")) {
        priv->gobj_sync_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    }

    priv->lists = json_object();
    priv->iterators = json_object();
    priv->rts = json_object();
    priv->compress_waiting = json_array();
    priv->compress_reports = json_object();
    priv->compress_not_open = json_object();
    priv->retention_waiting = json_array();
    priv->retention_reports = json_object();
    priv->retention_not_open = json_object();
    priv->retention_refused = json_object();
    priv->retention_next_key = json_object();

    /*
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
}

/***************************************************************************
 *  Give the store the groups of the config: `groups_keys_dir` and
 *  `topic_groups`, on top of its keys. At the start, and at each
 *  reload-keys. Return 0 (none asked for too), or -1 (logged): the groups
 *  are not all there, and a topic whose group is missing would be written
 *  with the key of the store. The caller refuses the appends then.
 ***************************************************************************/
PRIVATE int set_store_groups(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *groups_keys_dir = gobj_read_str_attr(gobj, "groups_keys_dir");
    json_t *jn_topic_groups = gobj_read_json_attr(gobj, "topic_groups");
    int ret = 0;

    if(empty_string(groups_keys_dir)) {
        if(json_object_size(jn_topic_groups) == 0) {
            return 0;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "topic_groups needs groups_keys_dir, the directory of the keys of the groups",
            "path",         "%s", gobj_read_str_attr(gobj, "path"),
            "database",     "%s", gobj_read_str_attr(gobj, "database"),
            NULL
        );
        ret = -1;
    } else if(tranger2_set_groups_dir(
            priv->tranger, groups_keys_dir, gobj_read_bool_attr(gobj, "groups_autocreate")) < 0) {
        ret = -1;   // Error already logged
    }

    const char *topic_name;
    json_t *jn_group;
    json_object_foreach(jn_topic_groups, topic_name, jn_group) {
        const char *group = json_string_value(jn_group);
        if(empty_string(group)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "topic_groups: the group of a topic is a name, a string that is not empty",
                "topic",        "%s", topic_name,
                NULL
            );
            ret = -1;
        } else if(tranger2_set_topic_group(priv->tranger, topic_name, group) < 0) {
            ret = -1;   // Error already logged
        }
    }
    return ret;
}

/***************************************************************************
 *  Tell the yuno which keys the store loaded, by their fingerprint: its agent
 *  sees there that a store works with older keys than their file has
 ***************************************************************************/
PRIVATE void say_keys(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger || !kw_get_bool(gobj, priv->tranger, "master", 0, 0) ||
            !gobj_has_event(gobj_yuno(), EV_YUNO_STORE, 0)) {
        return;     // the yuno says the stores that it opened as their master
    }
    json_t *jn_info = tranger2_keys_info(priv->tranger);
    gobj_send_event(gobj_yuno(), EV_YUNO_STORE, json_pack("{s:s, s:s}",
        "path", kw_get_str(gobj, priv->tranger, "directory", "", KW_REQUIRED),
        "keys_fingerprint", kw_get_str(gobj, jn_info, "fingerprint", "", 0)
    ), gobj);
    JSON_DECREF(jn_info)
}

/***************************************************************************
 *  Tell the yuno which SDK can open the store (tranger2_min_sdk_version()):
 *  its agent does not go back to an older binary then. Said at the open, and
 *  each time it goes up. The yuno keeps the highest one of its stores.
 ***************************************************************************/
PRIVATE void say_min_sdk(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger) {
        return;     // Error already logged
    }
    const char *min_sdk_version = tranger2_min_sdk_version(
        priv->tranger,
        gobj_read_bool_attr(gobj, "master")
    );
    if(!empty_string(min_sdk_version) &&
            gobj_has_event(gobj_yuno(), EV_YUNO_MIN_SDK, 0)) {  // a yuno that is no C_YUNO has no agent
        gobj_send_event(gobj_yuno(), EV_YUNO_MIN_SDK,
            json_pack("{s:s}", "min_sdk_version", min_sdk_version),
            gobj
        );
    }
}

/***************************************************************************
 *  Callback of tranger2_set_min_sdk_callback()
 ***************************************************************************/
PRIVATE void min_sdk_went_up(json_t *tranger, void *user_data)
{
    say_min_sdk((hgobj)user_data);
}

/***************************************************************************
 *  Take the keys away and say that the store needs them: its appends are
 *  refused until a reload-keys that gives it its keys AND its groups
 ***************************************************************************/
PRIVATE void refuse_store_appends(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tranger2_set_keys(priv->tranger, NULL);
    tranger2_require_keys(priv->tranger);
    say_keys(gobj);
}

/***************************************************************************
 *  Register a handle opened for a remote client (list / iterator / rt).
 *
 *  We keep the IDENTITY of the handle, not its pointer: a topic OWNS the
 *  iterators, rt_mem and rt_disk handles opened on it, and
 *  tranger2_close_topic() closes them all and frees the topic — behind our
 *  back, since anyone can close a topic (the app closing a treedb at
 *  shutdown, a delete-topic at runtime). live_handle() asks the tranger for
 *  (topic_name, kind, id) at every use. The pointer is kept only for a
 *  "no_rt" list, which is not the topic's.
 ***************************************************************************/
PRIVATE void register_handle(
    json_t *registry,
    const char *id,
    const char *topic_name,
    json_t *handle
)
{
    json_object_set_new(registry, id, json_pack("{s:s, s:s, s:I}",
        "topic_name", topic_name?topic_name:"",
        "kind", json_string_value(json_object_get(handle, "list_type"))?
            json_string_value(json_object_get(handle, "list_type")) : "",
        "ptr", (json_int_t)(uintptr_t)handle
    ));
}

/***************************************************************************
 *  The handle registered under `id`, or NULL when the tranger already freed
 *  it (its topic was closed, maybe opened again since) — in which case there
 *  is nothing left to close and the caller must simply drop the entry.
 *  Dereferencing a cached pointer in that state is a use-after-free: it
 *  crashed a yuno on shutdown (close-treedb frees the topics, then
 *  C_TRANGER's mt_destroy walked its registry closing iterators that no
 *  longer existed), and it crashed again when the topic was open by the time
 *  the session closed.
 ***************************************************************************/
PRIVATE json_t *live_handle(hgobj gobj, json_t *registry, const char *id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *entry = json_object_get(registry, id);
    if(!entry || !priv->tranger) {
        return NULL;
    }
    const char *topic_name = kw_get_str(gobj, entry, "topic_name", "", 0);
    const char *kind = kw_get_str(gobj, entry, "kind", "", 0);
    /*  A feed is the tranger's by its own id (feed_id_of_command())  */
    const char *handle_id = kw_get_str(gobj, entry, "handle_id", id, 0);
    return find_handle_by_identity(gobj, topic_name, kind, handle_id,
        (json_t *)(uintptr_t)kw_get_int(gobj, entry, "ptr", 0, 0)
    );
}

/***************************************************************************
 *  The user a handle was opened as: the `__username__` of the command. The
 *  external entry (C_IEVENT_SRV) writes it into every command it takes in,
 *  over whatever the peer sent, and the agent forwards it in a command-yuno.
 *  Empty for a command that did not come from outside.
 ***************************************************************************/
PRIVATE void stamp_owner_user(hgobj gobj, json_t *jn_entry, json_t *kw)
{
    if(!jn_entry) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Handle not registered, its owner user cannot be stamped",
            NULL
        );
        return;
    }
    json_object_set_new(
        jn_entry,
        "src_user",
        json_string(kw_get_str(gobj, kw, "__username__", "", 0))
    );
}

/***************************************************************************
 *  Has the user of the kw `permission` on `topic_name`? NULL (or empty) is
 *  the whole tranger. It is the topic the command acts on, told by the
 *  command: up to 7.44.5 the scope of a role was compared with the kw of the
 *  client, who could add a `topic_name` that the command does not read.
 ***************************************************************************/
PRIVATE BOOL user_may_in_topic(
    hgobj gobj,
    const char *permission,
    const char *topic_name, // NULL: the whole tranger
    json_t *kw,             // NOT owned
    hgobj src
)
{
    return gobj_user_has_authz_on(
        gobj,
        permission,
        json_pack("{s:s*}",
            "topic_name", empty_string(topic_name)? NULL : topic_name
        ),
        kw,
        src
    );
}

/***************************************************************************
 *  The topic of an open list, iterator or feed: what a command that names a
 *  handle acts on. NULL when there is no such handle.
 ***************************************************************************/
PRIVATE const char *topic_of_handle(json_t *registry, const char *id)
{
    return json_string_value(json_object_get(json_object_get(registry, id), "topic_name"));
}

/***************************************************************************
 *  A handle is its opener's: the channel the command came by AND the user
 *  it came as. Asked only of a command that came from outside:
 *  - an inbound session (C_IEVENT_SRV, see watch_owner): each session is
 *    its own channel, so another session is refused;
 *  - a command relayed to this yuno over one of its OUTBOUND links
 *    (C_IEVENT_CLI): every command-yuno arrives by the yuno's single link
 *    to the agent, whoever the operator is, so the channel names nobody.
 *    The user does: the agent's own entry stamped `__username__`, and the
 *    agent forwards it. Another user is refused; two sessions of the SAME
 *    user through the agent are one owner, they cannot be told apart here.
 *  A gobj of this yuno is trusted. In 7.25.4 any session closed or read
 *  any handle by its id, and the ids are shown to every `read` user by
 *  print-tranger.
 *
 *  NULL when `src` may use it; else the refusal (the answer, kw owned).
 ***************************************************************************/
PRIVATE json_t *refuse_foreign_handle(
    hgobj gobj,
    json_t *jn_entry,
    const char *kind,
    const char *id,
    json_t *kw,
    hgobj src
)
{
    if(!src) {
        return NULL;
    }
    const char *gclass_name = gobj_gclass_name(src);
    if(strcmp(gclass_name, C_IEVENT_SRV) != 0 && strcmp(gclass_name, C_IEVENT_CLI) != 0) {
        return NULL;
    }
    hgobj owner = (hgobj)(uintptr_t)kw_get_int(gobj, jn_entry, "src_gobj", 0, 0);
    const char *owner_user = kw_get_str(gobj, jn_entry, "src_user", "", 0);
    const char *user = kw_get_str(gobj, kw, "__username__", "", 0);
    if(owner == src && strcmp(owner_user, user) == 0) {
        return NULL;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Handle of another session, refused",
        "kind",         "%s", kind,
        "id",           "%s", id,
        "src",          "%s", gobj_short_name(src),
        "user",         "%s", user,
        NULL
    );
    return msg_iev_build_response(
        gobj,
        -403,
        json_sprintf("%s: %s '%s' is not yours: another session opened it",
            gobj_yuno_role_plus_name(), kind, id),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  A command from OUTSIDE carries `__username__`: C_IEVENT_SRV stamps it on
 *  every command it delivers (and overwrites what a peer put there), and
 *  the agent forwards it in a command-yuno. A C caller sends none.
 ***************************************************************************/
PRIVATE BOOL command_is_external(json_t *kw)
{
    return !empty_string(json_string_value(json_object_get(kw, "__username__")))? TRUE : FALSE;
}

/***************************************************************************
 *  A topic named by a command that is not there (not open, not on disk),
 *  or a name that breaks the topic rule, is refused BEFORE the tranger,
 *  which logs an ERROR for it ("Cannot open topic", "Invalid topic name"):
 *  a WARNING for a peer's, an ERROR for a C caller's, a broken contract
 *  (log_refusal()). TRUE = refused.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_topic_name(hgobj gobj, BOOL peer, const char *topic_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(tranger2_name_is_identifier(topic_name) && strlen(topic_name) <= NAME_MAX) {
        if(tranger2_topic_is_open(priv->tranger, topic_name)) {
            return FALSE;
        }
        /*  A directory of the database that is not a topic (saved_schemas/
         *  under __system__) is not one: the open needs its topic_desc.json  */
        char topic_dir[PATH_MAX];
        if(tranger2_topic_path(topic_dir, sizeof(topic_dir), priv->tranger, topic_name) == 0 &&
                file_exists(topic_dir, "topic_desc.json")) {
            return FALSE;
        }
    }
    log_refusal(gobj, peer,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "topic not found, refused",
        "topic_name",   "%.64s", topic_name? topic_name : "",
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  The names tranger2_str2system_flag() knows (sf_names of timeranger2.c):
 *  it logs an ERROR for any other, and creates the topic without it.
 ***************************************************************************/
PRIVATE const char *system_flag_names[] = {
    "sf_string_key",
    "sf_rowid_key",
    "sf_int_key",
    "sf_zip_record",
    "sf_cipher_record",
    "sf_t_ms",
    "sf_tm_ms",
    "sf_deleted_instance",
    "sf_immutable_record",
    "sf_loading_from_disk",
    0
};

/***************************************************************************
 *  Whose is the topic `topic_name` of the tranger: a treedb's or a msg2db's
 *  open on it (their topics are keys of `treedbs`.<name> and of
 *  `msg2dbs`.<name> in the tranger). "treedb" or "msg2db"; NULL when it is
 *  nobody's but the tranger's.
 ***************************************************************************/
PRIVATE const char *schema_owner_of_topic(json_t *tranger, const char *topic_name)
{
    const char *name; json_t *jn_db;
    json_object_foreach(json_object_get(tranger, "treedbs"), name, jn_db) {
        if(json_is_object(json_object_get(jn_db, topic_name))) {
            return "treedb";
        }
    }
    json_object_foreach(json_object_get(tranger, "msg2dbs"), name, jn_db) {
        if(json_is_object(json_object_get(jn_db, topic_name))) {
            return "msg2db";
        }
    }
    return NULL;
}

/***************************************************************************
 *  The same, and the owner that a topic had when its treedb or msg2db is
 *  closed and the tranger goes on: the topic keeps the mark `schema_owner`
 *  while it is open. Its records are still nodes, that the next open loads.
 ***************************************************************************/
PRIVATE const char *schema_owner_or_mark(json_t *tranger, const char *topic_name)
{
    const char *owner = schema_owner_of_topic(tranger, topic_name);
    if(owner) {
        return owner;
    }
    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    return json_string_value(json_object_get(topic, "schema_owner"));
}

/***************************************************************************
 *  A write of a peer (add-record, delete-key, delete-topic) into a topic of
 *  a treedb or a msg2db of this tranger, open or closed: their topics are written
 *  through THEM (C_NODE, the msg2db's code), which validate the record,
 *  keep the immutable seeds and ask their authz. A raw record appended to
 *  `users` was that node at the next load (the newest record of a key
 *  wins), a delete-key took a node behind the treedb's back, and a
 *  delete-topic took a topic of a running treedb, whose next writes failed.
 *  A C caller is its own owner. TRUE = refused, with a
 *  WARNING.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_write_of_owned_topic(
    hgobj gobj,
    BOOL peer,
    const char *cmd,
    const char *topic_name
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!peer) {
        return FALSE;
    }
    const char *owner = schema_owner_or_mark(priv->tranger, topic_name);
    if(!owner) {
        return FALSE;
    }
    log_refusal(gobj, peer,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "write of a topic of a treedb or a msg2db, refused",
        "command",      "%s", cmd,
        "topic_name",   "%s", topic_name,
        "owner",        "%s", owner,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  What create-topic is handed for a topic is the caller's: a name of the
 *  topic rule and NAME_MAX at most, system_flag names the tranger knows
 *  and ONE key type among them, a pkey for a new topic that is not keyed
 *  by rowid, and jn_cols / jn_var as json objects (a null is none). Each
 *  one was an ERROR of the tranger (a name too long, a CRITICAL), or was
 *  dropped in silence, and two key types made a topic that refused every
 *  append. Nor a file of the database by that name (its mkrdir() was a
 *  CRITICAL), nor a new topic_version over a SYSTEM topic.
 *
 *  From a peer (`peer`), also:
 *  - the jn_var the tranger can take from outside
 *    (tranger2_topic_var_fault()): no field the tranger keeps itself, no
 *    `system_topic` (a topic nothing deletes), `topic_version` and
 *    `last_rowid_id` integers -- a string there was an ERROR with a stack
 *    at the next change of the topic's version;
 *  - for a NEW topic, a name that is the store's, not a topic's
 *    (tranger2_reserved_name_fault()), and no new topic in the store of a
 *    treedb or a msg2db open on this tranger: its topics are its own, made
 *    by it (C_TREEDB create-topic), and beside them the store keeps its
 *    files and folders (`saved_schemas/` of __system__, `.blobs`).
 *  A refusal is a WARNING for a peer, an ERROR for a C caller
 *  (log_refusal()). NULL when it can be created, else the comment of the
 *  answer (YOURS).
 ***************************************************************************/
PRIVATE json_t *refuse_peer_new_topic(
    hgobj gobj,
    BOOL peer,
    const char *topic_name,
    const char *pkey,
    const char *system_flag,
    json_t *jn_cols,
    json_t *jn_var
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *why = NULL;
    if(!tranger2_name_is_identifier(topic_name)) {
        why = "the topic name breaks the name rule (empty, '.', '..', '/' or '`')";
    } else if(strlen(topic_name) > NAME_MAX) {
        /*  A directory name: its mkdir fails, a CRITICAL that exits with
         *  the default on_critical_error  */
        why = "a topic name longer than NAME_MAX";
    } else if(!json_absent(jn_cols) && !json_is_object(jn_cols)) {
        why = "jn_cols is not a json object";
    } else if(!json_absent(jn_var) && !json_is_object(jn_var)) {
        why = "jn_var is not a json object";
    } else if(json_is_object(json_object_get(jn_var, "topic_version")) ||
            json_is_array(json_object_get(jn_var, "topic_version"))) {
        why = "the topic_version of jn_var is not a number";
    } else if(peer) {
        why = tranger2_topic_var_fault(jn_var);
    }

    if(!why) {
        int n_names = 0;
        const char **names = split2(system_flag, "|, ", &n_names);
        for(int i = 0; i < n_names; i++) {
            if(idx_in_list(system_flag_names, names[i], TRUE) < 0) {
                why = "an unknown system_flag name";
                break;
            }
        }
        split_free2(names);
    }

    if(!why) {
        system_flag2_t key_type = tranger2_str2system_flag(system_flag) & KEY_TYPE_MASK2;
        char topic_dir[PATH_MAX];
        tranger2_topic_path(topic_dir, sizeof(topic_dir), priv->tranger, topic_name);  // name rule asked above
        BOOL is_new = is_directory(topic_dir)? FALSE : TRUE;
        if(path_is_not_a_directory(topic_dir)) {
            why = "a file of the database has that name, it cannot be a topic";
        } else if(key_type & (key_type - 1)) {
            why = "more than one key type in system_flag";
        } else if(is_new && empty_string(pkey) && !(key_type & sf_rowid_key)) {
            why = "no pkey for a topic that is not keyed by rowid";
        } else if(is_new && peer && (why = tranger2_reserved_name_fault(topic_name))) {
            // the name is the store's
        } else if(is_new && peer && (json_object_size(json_object_get(priv->tranger, "treedbs")) > 0 ||
                json_object_size(json_object_get(priv->tranger, "msg2dbs")) > 0)) {
            why = "a new topic in the store of a treedb or a msg2db: its topics are made by it";
        } else if(!is_new && !file_exists(topic_dir, "topic_desc.json")) {
            why = "a directory of the database that is not a topic";
        } else if(!is_new) {
            /*
             *  A new topic_version re-writes topic_cols.json and topic_var.json
             *  of a topic that exists (the change of a schema): over a SYSTEM
             *  topic it took the mark that protects it from delete-topic, and
             *  its columns. Refused as delete-topic refuses it;
             *  the change of any other topic is the feature it is.
             */
            json_t *topic = tranger2_topic(priv->tranger, topic_name);  // NULL: logged
            json_int_t new_version = json_is_object(jn_var)?
                kw_get_int(gobj, jn_var, "topic_version", 0, KW_WILD_NUMBER) : 0;
            json_int_t version = topic?
                kw_get_int(gobj, topic, "topic_version", 0, KW_WILD_NUMBER) : 0;
            const char *owner = NULL;
            if(json_boolean_value(json_object_get(topic, "system_topic")) &&
                    new_version != 0 && new_version != version) {
                why = "a system topic: its topic_version cannot be changed";
            } else if(new_version > version &&
                    (owner = schema_owner_or_mark(priv->tranger, topic_name))) {
                /*
                 *  The rule: the schema of a topic that a
                 *  treedb or a msg2db of this tranger declares is THEIRS,
                 *  and it moves with theirs (a literal, save-schema +
                 *  apply-schema), never with a create-topic: written over
                 *  here, it lost its cols and pkey2s, and nothing wrote them
                 *  back -- the literal's version is lower.
                 */
                why = strcmp(owner, "treedb")==0?
                    "a topic of a treedb: its schema is the treedb's, changed by "
                        "save-schema + apply-schema, not by create-topic" :
                    "a topic of a msg2db: its schema is the msg2db's, not create-topic's";
            } else if(new_version > version && json_absent(jn_cols)) {
                /*
                 *  The change writes topic_cols.json from jn_cols, and the
                 *  tranger refuses a change without them with an ERROR: an
                 *  empty dict is the columns of a topic that has none
                 */
                why = "a new topic_version of a topic that exists needs its jn_cols "
                    "(an empty dict for a topic with no columns)";
            } else if(new_version > version && json_size(jn_cols) == 0 &&
                    json_size(json_object_get(topic, "cols")) > 0) {
                /*
                 *  And the version of a topic WITH columns moves with them:
                 *  written from no columns, they were wiped. A topic of a
                 *  plain tranger, with its jn_cols, keeps the feature; and so
                 *  does one that has no columns by design (timeranger2
                 *  columns are optional): there is nothing to wipe.
                 */
                why = "a new topic_version of a topic that exists needs its jn_cols: "
                    "without them its columns were written empty";
            }
        }
    }

    if(!why) {
        return NULL;
    }
    log_refusal(gobj, peer,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "topic of a wrong shape, create refused",
        "why",          "%s", why,
        "topic_name",   "%.64s", topic_name? topic_name : "",
        "system_flag",  "%.64s", system_flag? system_flag : "",
        NULL
    );
    return json_sprintf("%s: cannot create topic '%.*s': %s",
        gobj_yuno_role_plus_name(),
        utf8_prefix_len(topic_name? topic_name : "", 64), topic_name? topic_name : "",
        why
    );
}

/***************************************************************************
 *  The record add-record appends is the peer's: its pkey must be what the
 *  key type of the topic asks -- a string that is one directory component
 *  (not empty, no '/', no leading '.', NAME_MAX at most), or an integer --
 *  and its `__t__` a time the tranger can name a file by. Each one was an
 *  ERROR of the tranger with the record dumped, and an int key that was
 *  not an integer was appended in silence under the key 0. And no string
 *  of it holds a NUL (json_nul_fault(), at any depth): a frame is decoded
 *  with JSON_ALLOW_NUL, and C reads a string up to its NUL, a pkey among
 *  them. Nor does its `__t__` fall in a purged period
 *  of its key (tranger2_record_in_purged_period()): the tranger refused it
 *  with an ERROR, and the peer read "see the log". The cause when refused,
 *  said in a WARNING for a peer, an ERROR for a C caller (log_refusal());
 *  NULL when it can be appended.
 ***************************************************************************/
PRIVATE const char *refuse_peer_record(
    hgobj gobj,
    BOOL peer,
    const char *topic_name,
    json_t *record,
    json_int_t __t__
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    system_flag2_t system_flag = (system_flag2_t)json_integer_value(json_object_get(topic, "system_flag"));
    const char *pkey = json_string_value(json_object_get(topic, "pkey"));
    json_t *jn_key = pkey? json_object_get(record, pkey) : NULL;

    const char *why = json_nul_fault(record);
    if(!why) {
        switch(system_flag & KEY_TYPE_MASK2) {
            case sf_string_key:
                {
                    const char *key = json_string_value(jn_key);
                    if(empty_string(key)) {
                        why = "no pkey, or a pkey that is not a string";
                    } else if(strlen(key) > NAME_MAX) {
                        why = "a pkey longer than NAME_MAX";
                    } else if(strchr(key, '/') || key[0] == '.') {
                        why = "a pkey with a '/' or a leading '.'";
                    }
                }
                break;
            case sf_int_key:
                if(!json_is_integer(jn_key)) {
                    why = "no pkey, or a pkey that is not an integer";
                }
                break;
            default:
                break;  // rowid: no pkey; none: the topic's own fault, the tranger says it
        }
    }

    if(!why && __t__ < 0) {
        why = "a negative __t__";
    } else if(!why && (uint64_t)__t__ > TRANGER2_MAX_TIME) {
        /*  The md2 row holds 44 bits of it: the flags were written over the
         *  rest, and the record kept another time than its file's name  */
        why = "a __t__ larger than the time a record keeps (44 bits)";
    } else if(!why && __t__ > 0) {
        /*  The tranger names the file of the record by its __t__  */
        time_t secs = (time_t)((system_flag & sf_t_ms)? __t__/1000 : __t__);
        struct tm tm_;
        if(!gmtime_r(&secs, &tm_)) {
            why = "a __t__ out of the range of a date";
        }
    }
    if(!why) {
        /*
         *  The time of its tkey is the __tm__ of the row: the same 44 bits,
         *  appended cut past them. An integer is kept as it is; a string is
         *  read by tranger2_time_of_json_text(): the text of a JSON integer is
         *  that integer, another text a date (x1000 on an sf_tm_ms topic),
         *  and a text that is neither does not fit. A date has no year
         *  limit: "@<seconds> +0000" is any number of seconds,
         *  so the value the row would keep is asked, as the
         *  append computes it (tranger2_record_tkey_time()).
         */
        BOOL fits = TRUE;
        tranger2_record_tkey_time(topic, record, &fits);
        if(!fits) {
            const char *tkey = json_string_value(json_object_get(topic, "tkey"));
            json_t *jn_text = tkey? json_object_get(record, tkey) : NULL;
            json_int_t value;
            if(json_is_string(jn_text) && tranger2_time_of_json_text(
                    jn_text, (system_flag & sf_tm_ms)? TRUE : FALSE, FALSE, &value, NULL) == -1) {
                why = "a text in its tkey that is no date";
            } else {
                why = "a time in its tkey that a record cannot keep (negative, or past 44 bits)";
            }
        }
    }
    const char *msg = "record of a wrong shape, refused";
    if(!why && tranger2_record_in_purged_period(priv->tranger, topic_name, (uint64_t)__t__, record)) {
        /*
         *  The tranger refuses it with an ERROR, and the peer was told "see
         *  the log": asked here, it is the peer's data, said to the peer
         */
        why = "a __t__ in a purged period of its key: its old files were deleted";
        msg = "record of a purged period of its key, refused";
    }

    if(!why) {
        return NULL;
    }
    log_refusal(gobj, peer,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", msg,
        "why",          "%s", why,
        "topic_name",   "%s", topic_name,
        "pkey",         "%s", pkey? pkey : "",
        NULL
    );
    return why;
}

/***************************************************************************
 *  The records of a page of `topic_name` ({total_rows, pages, data}), each
 *  with the columns its topic flags 'hidden' as null: they come from the
 *  disk as they were written (treedb_mask_hidden_cols()). -1 when a record
 *  could not be masked: the page is not to be answered.
 ***************************************************************************/
PRIVATE int mask_hidden_cols_of_page(hgobj gobj, const char *topic_name, json_t *page)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *data = json_object_get(page, "data");
    size_t idx; json_t *record;
    json_array_foreach(data, idx, record) {
        json_t *shown = treedb_mask_hidden_cols(priv->tranger, topic_name, json_incref(record));
        if(!shown) {
            return -1;  // Error already logged
        }
        if(shown == record) {
            json_decref(shown);
            continue;
        }
        json_array_set_new(data, idx, shown);
    }
    return 0;
}

/***************************************************************************
 *  A key a command names is a directory of the topic, `keys/<key>/`, and
 *  the tranger reads it with no check when it opens a list, an iterator or
 *  a feed on it: `../../<another topic>/keys/<k>` read the records of
 *  another topic, under the permission asked for this one.
 *  One component: no '/', no leading '.', NAME_MAX at most -- what
 *  tranger2_delete_key() and add-record ask of a key. An empty key is none
 *  (every key). TRUE = refused, with a WARNING for a peer, an ERROR for a C
 *  caller (log_refusal()).
 ***************************************************************************/
PRIVATE BOOL refuse_peer_key(hgobj gobj, BOOL peer, const char *topic_name, const char *key)
{
    if(empty_string(key) ||
            (!strchr(key, '/') && key[0] != '.' && strlen(key) <= NAME_MAX)) {
        return FALSE;
    }
    log_refusal(gobj, peer,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "key that is not one directory component, refused",
        "topic_name",   "%s", topic_name,
        "key",          "%.64s", key,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  Something that is not a directory is there by that name: a file of the
 *  database (`__timeranger2__.json`), or a link to nothing. The mkrdir() of
 *  a topic over it was a CRITICAL of the tranger, an exit of the yuno with
 *  the default on_critical_error.
 ***************************************************************************/
PRIVATE BOOL path_is_not_a_directory(const char *path)
{
    struct stat st;
    return (lstat(path, &st) == 0 && !is_directory(path))? TRUE : FALSE;
}

/***************************************************************************
 *  The creator the iterators of a ONE-SHOT open-list (return_data) are
 *  opened under. Their id is the key, and they were opened under the
 *  list_id the peer chose: a list_id equal to the name of this service
 *  (the creator of open-iterator) collided with the iterator a client had
 *  open on that key ("Iterator already exists" ERROR, and the key was left
 *  out of the answer). Under a creator of their own they collide with
 *  nothing: each one is closed before the next is opened.
 ***************************************************************************/
PRIVATE void oneshot_creator(hgobj gobj, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s^oneshot", gobj_name(gobj));
}

/***************************************************************************
 *  The id the tranger knows a feed by, for the id a command gave it (the
 *  rt_id of open-rt, the list_id of a live open-list).
 *
 *  A replica's feed is a directory of the store named after its id,
 *  `<topic>/disks/<id>/`, beside the feeds of every other follower of the
 *  store. The id of a PEER (command_is_external()) is written behind a
 *  prefix the peer does not choose, `tranger-<role>^<name>-<service>-`, as
 *  a treedb names its own (`treedb-<role>^<name>-...`): it names no feed of
 *  another creator, of this yuno or of another one, and the yuno is the
 *  same at each start, so a restart takes its own directories back. The
 *  same on a master, whose feeds have no directory: one rule for the id,
 *  and a master that loses its lock goes on as a replica.
 *  The id of a C caller is its own choice, used as it is.
 *
 *  NULL, with a WARNING, when the whole name is not one directory entry
 *  (longer than NAME_MAX): the id is the peer's.
 ***************************************************************************/
PRIVATE const char *feed_id_of_command(
    hgobj gobj,
    json_t *kw,
    const char *topic_name,
    const char *id,
    char *bf,
    size_t bfsize
)
{
    if(!command_is_external(kw)) {
        return id;
    }
    /*
     *  The yuno as a treedb writes it in its ids: `<role>^<name>-`,
     *  `<role>-` with no name, nothing with no role
     */
    const char *role = gobj_yuno_role();
    const char *name = gobj_yuno_name();
    if(empty_string(role)) {
        role = "";
        name = "";
    } else if(empty_string(name)) {
        name = "";
    }
    int len = snprintf(bf, bfsize, "tranger-%s%s%s%s%s-%s",
        role,
        name[0]? "^" : "",
        name,
        role[0]? "-" : "",
        gobj_name(gobj),
        id
    );
    if(len < 0 || len > NAME_MAX || (size_t)len >= bfsize) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "feed id of a peer too long behind the prefix of the service, refused",
            "topic_name",   "%s", topic_name,
            "length",       "%d", len,
            "max",          "%d", NAME_MAX,
            NULL
        );
        return NULL;
    }
    return bf;
}

/***************************************************************************
 *  The handle a (topic, kind, id) names NOW, asked to the tranger by its
 *  identity -- this service is its creator -- and never the pointer kept
 *  at registration. A topic that is closed and opened again (delete-topic
 *  + create-topic, a stop/start of the service, a backup) has the same
 *  NAME and none of the handles: judged by the name, the stale pointer
 *  looked alive again and was dereferenced after being freed.
 *
 *  Asks tranger2_topic_is_open() first: the by-id getters go through
 *  tranger2_topic(), which OPENS a closed topic.
 *
 *  A "no_rt" list is not the topic's, so it has no identity to ask for:
 *  its pointer is the handle, and it outlives its topic. It is answered
 *  BEFORE the topic is asked about: answered NULL for a closed topic, every
 *  caller dropped the entry as "closed with its topic" and nobody freed the
 *  list (10 KB per list after a delete-topic).
 ***************************************************************************/
PRIVATE json_t *find_handle_by_identity(
    hgobj gobj,
    const char *topic_name,
    const char *kind,
    const char *id,
    json_t *registered_ptr
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(kind, "no_rt")==0) {
        return registered_ptr;
    }
    if(!tranger2_topic_is_open(priv->tranger, topic_name)) {
        return NULL;
    }
    if(strcmp(kind, "iterator")==0) {
        return tranger2_get_iterator_by_id(priv->tranger, topic_name, id, gobj_name(gobj));
    }
    if(strcmp(kind, "rt_mem")==0) {
        return tranger2_get_rt_mem_by_id(priv->tranger, topic_name, id, gobj_name(gobj));
    }
    if(strcmp(kind, "rt_disk")==0) {
        return tranger2_get_rt_disk_by_id(priv->tranger, topic_name, id, gobj_name(gobj));
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "Unknown kind of registered handle",
        "topic_name",   "%s", topic_name,
        "kind",         "%s", kind,
        "id",           "%s", id,
        NULL
    );
    return NULL;
}

/***************************************************************************
 *  WHICH opening of a topic a multi-key iterator was made on.
 *
 *  A multi-key iterator holds no tranger2 handle between pages, so nothing
 *  of it dies when its topic is closed -- and a topic closed and opened again
 *  must still read as gone: the row counts it
 *  pages with were taken from the opening before. So the topic gets a number
 *  the first time one is asked of it, and a topic opened again is a new json
 *  with none: the numbers differ.
 ***************************************************************************/
PRIVATE json_int_t topic_epoch(hgobj gobj, const char *topic_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return 0;   // Error already logged
    }
    json_int_t epoch = json_integer_value(json_object_get(topic, "__c_tranger_epoch__"));
    if(!epoch) {
        /*  One counter for the process, not per gobj: two C_TRANGERs over
         *  one tranger would hand the same number to two openings.  */
        static json_int_t topic_epochs = 0;
        epoch = ++topic_epochs;
        json_object_set_new(topic, "__c_tranger_epoch__", json_integer(epoch));
    }
    return epoch;
}

/***************************************************************************
 *  The creator the PARTS of a multi-key iterator are opened under. A part
 *  is named `<iterator_id>^<key>`, and a one-key iterator a client names
 *  so collided with it ("Iterator already exists", every page over that
 *  key -1): under their own creator the two are different identities.
 ***************************************************************************/
PRIVATE void parts_creator(hgobj gobj, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s^parts", gobj_name(gobj));
}

/***************************************************************************
 *  The creator the KEYS WATCH of a multi-key iterator is opened under, for
 *  the reason parts_creator() gives: its id `<iterator_id>^__keys__` is a
 *  name a client can give its own feed. Under the creator of the feeds, a
 *  client's open-rt took that id first and the iterator could not open,
 *  and a get-page of a dead iterator closed the CLIENT's feed as if it were
 *  the watch.
 ***************************************************************************/
PRIVATE void keys_watch_creator(hgobj gobj, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s^keys", gobj_name(gobj));
}

/***************************************************************************
 *  The keys watch of the multi-key iterator registered as `entry`, or NULL
 *  when its topic is closed (the watch went with it).
 ***************************************************************************/
PRIVATE json_t *find_keys_watch(hgobj gobj, json_t *entry)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *topic_name = kw_get_str(gobj, entry, "topic_name", "", 0);
    if(!tranger2_topic_is_open(priv->tranger, topic_name)) {
        return NULL;
    }
    char creator[NAME_MAX];
    keys_watch_creator(gobj, creator, sizeof(creator));
    return tranger2_get_rt_mem_by_id(
        priv->tranger,
        topic_name,
        kw_get_str(gobj, entry, "keys_watch", "", 0),
        creator
    );
}

/***************************************************************************
 *  Open ONE part of a multi-key iterator, for the page that reads it: with
 *  the match_cond the iterator was opened with. The caller closes it.
 *
 *  Its ABSOLUTE rowid bounds (a positive from_rowid / to_rowid) are g_rowids
 *  of the key as it was numbered at the open. A replica whose numbering of
 *  the key a purge moved to the master's (`renumbered`, a md2 file it could
 *  not read) moved every g_rowid of it, and the same bounds name other rows:
 *  the part is opened with them moved by the same amount, as the library
 *  moves the bounds of the iterators it holds (apply_purge_of_master()). A
 *  purge this replica had not heard is applied INSIDE the open, so the move
 *  is known only after it: the part is then opened again. A negative bound
 *  is resolved at every open, from the end of the key, and is not moved.
 ***************************************************************************/
PRIVATE json_t *open_part(
    hgobj gobj,
    const char *iterator_id,
    json_t *entry,  // not owned, the registry entry
    json_t *part    // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t moved = part_renumbered(gobj, entry, part);
    json_t *iterator = open_part_with_bounds_moved(gobj, iterator_id, entry, part, moved);
    if(!iterator) {
        return NULL;    // Error already logged
    }
    json_int_t moved_now = part_renumbered(gobj, entry, part);
    if(moved_now != moved && has_absolute_rowid_bound(json_object_get(entry, "match_cond"))) {
        tranger2_close_iterator(priv->tranger, iterator);
        iterator = open_part_with_bounds_moved(gobj, iterator_id, entry, part, moved_now);
    }
    return iterator;    // Error already logged when NULL
}

/***************************************************************************
 *  The moves of the numbering of the key of a part since the open of its
 *  iterator (see open_part()). 0 on a master, and on a replica that never
 *  had to take the master's numbering.
 ***************************************************************************/
PRIVATE json_int_t part_renumbered(hgobj gobj, json_t *entry, json_t *part)
{
    const char *topic_name = kw_get_str(gobj, entry, "topic_name", "", 0);
    const char *key = kw_get_str(gobj, part, "key", "", 0);
    return key_range_int(gobj, topic_name, key, "renumbered") -
        kw_get_int(gobj, part, "renumbered", 0, 0);
}

/***************************************************************************
 *  Does a match_cond bound its rows by an absolute g_rowid?
 ***************************************************************************/
PRIVATE BOOL has_absolute_rowid_bound(json_t *match_cond)
{
    return (json_integer_value(json_object_get(match_cond, "from_rowid")) > 0 ||
        json_integer_value(json_object_get(match_cond, "to_rowid")) > 0)? TRUE : FALSE;
}

/***************************************************************************
 *  tranger2_open_iterator() of a part, with the match_cond of its iterator
 *  and its absolute rowid bounds moved by `moved`
 ***************************************************************************/
PRIVATE json_t *open_part_with_bounds_moved(
    hgobj gobj,
    const char *iterator_id,
    json_t *entry,  // not owned, the registry entry
    json_t *part,   // not owned
    json_int_t moved
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *match_cond = json_deep_copy(json_object_get(entry, "match_cond"));
    if(moved != 0 && match_cond) {
        const char *bounds[] = {"from_rowid", "to_rowid", NULL};
        for(int b = 0; bounds[b]; b++) {
            json_int_t bound = json_integer_value(json_object_get(match_cond, bounds[b]));
            if(bound > 0) {
                json_int_t bound_moved = bound + moved;
                json_object_set_new(match_cond, bounds[b],
                    json_integer((bound_moved > 0)? bound_moved : 1)   // 0 or negative would be another bound
                );
            }
        }
    }

    const char *key = kw_get_str(gobj, part, "key", "", 0);
    json_t *jn_part_id = json_sprintf("%s^%s", iterator_id, key);
    char creator[NAME_MAX];
    parts_creator(gobj, creator, sizeof(creator));
    json_t *iterator = tranger2_open_iterator(
        priv->tranger,
        kw_get_str(gobj, entry, "topic_name", "", 0),
        key,
        match_cond,         // owned
        NULL,               // index only
        json_string_value(jn_part_id),
        creator,
        NULL,               // data
        NULL                // extra
    );
    JSON_DECREF(jn_part_id)
    return iterator;    // Error already logged when NULL
}

/***************************************************************************
 *  Is the iterator registered under `id` still alive? Both kinds: a
 *  one-key iterator (`ptr`) and a multi-key one (`parts`, see
 *  cmd_open_iterator). All the parts live on the same topic, so they die
 *  together with it.
 ***************************************************************************/
PRIVATE BOOL iterator_is_live(hgobj gobj, const char *iterator_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *entry = json_object_get(priv->iterators, iterator_id);
    if(!entry || !priv->tranger) {
        return FALSE;
    }
    json_t *parts = json_object_get(entry, "parts");
    if(!parts) {
        return live_handle(gobj, priv->iterators, iterator_id)? TRUE : FALSE;
    }
    /*  A multi-key iterator holds no tranger2 iterator: it lives while the
     *  opening of its topic it was made on is the open one.  */
    const char *topic_name = kw_get_str(gobj, entry, "topic_name", "", 0);
    if(!tranger2_topic_is_open(priv->tranger, topic_name)) {
        return FALSE;
    }
    return topic_epoch(gobj, topic_name) == kw_get_int(gobj, entry, "epoch", -1, 0);
}

/***************************************************************************
 *  Close the iterator registered under `id` (every part of a multi-key one)
 *  and drop its entry. An iterator whose topic was closed was freed with it:
 *  only the entry is dropped.
 ***************************************************************************/
PRIVATE int close_registered_iterator(hgobj gobj, const char *iterator_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *entry = json_object_get(priv->iterators, iterator_id);
    if(!entry) {
        return 0;
    }

    int result = 0;
    json_t *parts = json_object_get(entry, "parts");
    if(parts) {
        /*  A multi-key iterator holds no tranger2 iterator between pages,
         *  only the rt_mem that watches its keys for a delete.  */
        json_t *watch = find_keys_watch(gobj, entry);
        if(watch) {
            result = tranger2_close_rt_mem(priv->tranger, watch);
        }
    } else {
        json_t *iterator = live_handle(gobj, priv->iterators, iterator_id);
        if(iterator) {
            result = tranger2_close_iterator(priv->tranger, iterator);
        }
    }
    json_object_del(priv->iterators, iterator_id);

    return result;
}

/***************************************************************************
 *  key_deleted callback of every iterator this service opens.
 *
 *  An iterator holds an index of its key's rows, and tranger2_delete_key()
 *  removes the files that index points into -- whoever deletes it: this
 *  service's delete-key, or a treedb sharing the tranger. The next page of a
 *  FILTERED iterator then opened a file that is gone, a critical, and with
 *  on_critical_error=2 an exit(0) of the yuno; an unfiltered one answered a
 *  short page with the old total_rows. Only MARK it here: this runs inside
 *  tranger2_delete_key()'s walk of the topic's iterators, so closing one now
 *  would change the array being walked. get-page closes it.
 ***************************************************************************/
PRIVATE int mark_iterator_of_deleted_key(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *iterator,
    void *user_data
)
{
    json_object_set_new(iterator, "deleted_key", json_string(key));
    return 0;
}

/***************************************************************************
 *  The keys watch of a multi-key iterator: an rt_mem over every key of the
 *  topic, opened only_md and fed to nobody, kept for its key_deleted
 *  callback. A multi-key iterator holds no tranger2 iterator between pages,
 *  so no callback of the library reaches it -- and judged by the key's
 *  PRESENCE in the topic's cache, a key deleted and created again between
 *  two pages reads as intact, and is paged with the row count of the dead
 *  one.
 ***************************************************************************/
PRIVATE int ignore_record_callback(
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

PRIVATE int mark_deleted_key_of_keys_watch(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *iterator,
    void *user_data
)
{
    /*
     *  Only the keys the iterator pages: the watch is over every key of the
     *  topic, and recording every delete it hears grew without bound for the
     *  life of the iterator on a topic whose keys come and go.
     */
    if(!json_object_get(json_object_get(iterator, "watched_keys"), key)) {
        return 0;
    }
    json_t *deleted_keys = json_object_get(iterator, "deleted_keys");
    if(!deleted_keys) {
        deleted_keys = json_object();
        json_object_set_new(iterator, "deleted_keys", deleted_keys);
    }
    json_object_set_new(deleted_keys, key, json_true());
    return 0;
}

/***************************************************************************
 *  The key deleted under the iterator registered as `id` (any part of a
 *  multi-key one), or NULL while all its keys are there.
 ***************************************************************************/
PRIVATE const char *deleted_key_of_iterator(hgobj gobj, const char *iterator_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!iterator_is_live(gobj, iterator_id)) {
        return NULL;
    }
    json_t *entry = json_object_get(priv->iterators, iterator_id);
    json_t *parts = json_object_get(entry, "parts");
    if(parts) {
        /*  No iterator of its own to be marked: its keys watch was, and a
         *  key gone from the topic since the open counts as deleted too.  */
        const char *topic_name = kw_get_str(gobj, entry, "topic_name", "", 0);
        json_t *watch = find_keys_watch(gobj, entry);
        json_t *deleted_keys = watch? json_object_get(watch, "deleted_keys") : NULL;
        json_t *cache = json_object_get(tranger2_topic(priv->tranger, topic_name), "cache");
        int idx; json_t *part;
        json_array_foreach(parts, idx, part) {
            const char *key = kw_get_str(gobj, part, "key", "", 0);
            if(json_object_get(deleted_keys, key)) {
                return key;
            }
            if(!json_object_get(cache, key)) {
                return key;
            }
        }
        return NULL;
    }
    json_t *iterator = live_handle(gobj, priv->iterators, iterator_id);
    return json_string_value(json_object_get(iterator, "deleted_key"));
}

/***************************************************************************
 *  The rows a part of a multi-key iterator holds NOW. An unfiltered part is
 *  its key, which grows under the iterator: counted live, as a one-key
 *  iterator is (get_single_key_page). With the count frozen at the open, a
 *  backward page ("newest first", the whole-topic card of the treedb GUI)
 *  never shows a row appended after it.
 *
 *  A FILTERED part keeps the count taken at the open. Its index is not
 *  kept: open_part() builds it again for every page that reads the part,
 *  so it may hold rows appended since -- but counting them would mean
 *  indexing EVERY filtered part of the iterator on every page (a page opens
 *  only the parts it touches), and a whole-topic card has a part per key.
 *  So the concatenation is cut with the open's count, and a row appended to
 *  a filtered key after the open is never paged: open the iterator again.
 *  (The comment here said the index was built once and did not grow: it is
 *  rebuilt per page; the count is what does not grow.)
 ***************************************************************************/
PRIVATE json_int_t part_rows(hgobj gobj, json_t *entry, json_t *part)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(kw_get_bool(gobj, part, "indexed", 0, 0)) {
        return kw_get_int(gobj, part, "rows", 0, 0);
    }
    /*
     *  Its positions count from the base its key had at the open, as a
     *  one-key iterator's do (tranger2_iterator_get_page): the rows purged
     *  since (retention) keep their positions, empty
     */
    const char *topic_name = kw_get_str(gobj, entry, "topic_name", "", 0);
    const char *key = kw_get_str(gobj, part, "key", "", 0);
    return part_shift(gobj, entry, part) +
        (json_int_t)tranger2_topic_key_size(priv->tranger, topic_name, key);
}

/***************************************************************************
 *  The rows purged from the key of an unfiltered part since its open: a
 *  part is opened again for each page, so its own positions count from the
 *  base of NOW, and the ones of the concatenation from the base of the
 *  open. 0 when nothing was purged since.
 ***************************************************************************/
PRIVATE json_int_t part_shift(hgobj gobj, json_t *entry, json_t *part)
{
    const char *topic_name = kw_get_str(gobj, entry, "topic_name", "", 0);
    const char *key = kw_get_str(gobj, part, "key", "", 0);
    json_int_t purged = key_purged(gobj, topic_name, key);
    json_int_t base = kw_get_int(gobj, part, "base", 0, 0);
    /*
     *  A replica whose numbering moved when it took the master's base (it
     *  never counted a file it had flagged) moved every g_rowid of the key
     *  by the same amount, `renumbered`: positions do not move with it
     */
    json_int_t moved = part_renumbered(gobj, entry, part);
    json_int_t shift = purged - base - moved;
    return (shift > 0)? shift : 0;
}

/***************************************************************************
 *  The rows of a key taken by a purge of its old files (retention,
 *  delete-key-files): its g_rowids start after them. 0 for a key never
 *  purged.
 ***************************************************************************/
PRIVATE json_int_t key_purged(hgobj gobj, const char *topic_name, const char *key)
{
    return key_range_int(gobj, topic_name, key, "purged");
}

/***************************************************************************
 *  A field of the totals of a key (tranger2_topic_key_range()), 0 when it
 *  has none
 ***************************************************************************/
PRIVATE json_int_t key_range_int(hgobj gobj, const char *topic_name, const char *key, const char *field)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *range = tranger2_topic_key_range(priv->tranger, topic_name, key);
    json_int_t v = kw_get_int(gobj, range, field, 0, 0);
    JSON_DECREF(range)
    return v;
}

/***************************************************************************
 *  A FILTERED part of a multi-key iterator whose key was purged since the
 *  open, or NULL. Its index is built again for each page, from what is
 *  left, and its count is the open's: the positions after the rows purged
 *  moved, by a number that nothing kept, and a page would skip live rows.
 *  The iterator is closed instead, as for a key deleted (cmd_get_page).
 *  An unfiltered part, and a one-key iterator of either kind, page across a
 *  purge with their positions in place.
 ***************************************************************************/
PRIVATE const char *purged_key_of_iterator(hgobj gobj, const char *iterator_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *entry = json_object_get(priv->iterators, iterator_id);
    json_t *parts = json_object_get(entry, "parts");
    int idx; json_t *part;
    json_array_foreach(parts, idx, part) {
        if(kw_get_bool(gobj, part, "indexed", 0, 0) && part_shift(gobj, entry, part) > 0) {
            return kw_get_str(gobj, part, "key", "", 0);
        }
    }
    return NULL;
}

/***************************************************************************
 *  A page of a multi-key iterator: its parts are one-key iterators laid end
 *  to end in key order, as tr2list prints a topic, so `from_rowid` is a
 *  position in that concatenation (1-based). Each part counts its rows as
 *  part_rows() says: live when unfiltered, as at the open when filtered.
 *  Every record carries its key in __md_tranger__, since the page mixes them.
 *
 *  Backward counts from the end of the concatenation: the parts are read
 *  forward and the page is reversed here, so it means the same whether a
 *  part is filtered (indexed) or not.
 *
 *  Positions are not stable under appends. An unfiltered part is counted
 *  live, so a row appended to a key moves the positions after it by one:
 *  paging FORWARD after an append to an EARLIER key, or BACKWARD after an
 *  append to a LATER key, the next page repeats the last row of the page
 *  before. An append never makes a page skip a row. A client that must not
 *  see a row twice dedups by (key, rowid), which every record carries.
 ***************************************************************************/
PRIVATE json_t *get_multi_key_page(
    hgobj gobj,
    const char *iterator_id,
    json_t *entry,      // not owned, the registry entry
    json_t *parts,
    json_int_t from_rowid,  // based 1
    json_int_t limit,
    BOOL backward,
    const char **ppurged_key    // a filtered part found purged since the open, NULL page
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    *ppurged_key = NULL;

    /*
     *  Counted once for the whole page: both loops below must cut the
     *  concatenation with the same numbers.
     */
    json_t *live_rows = json_array();
    json_int_t total_rows = 0;
    int idx; json_t *part;
    json_array_foreach(parts, idx, part) {
        json_int_t rows = part_rows(gobj, entry, part);
        json_array_append_new(live_rows, json_integer(rows));
        total_rows += rows;
    }
    json_int_t pages = (limit > 0)? total_rows / limit + (total_rows % limit? 1:0) : 0;

    json_t *data = json_array();
    if(from_rowid < 1 || from_rowid > total_rows || limit <= 0) {
        JSON_DECREF(live_rows)
        return json_pack("{s:I, s:I, s:o}",
            "total_rows", total_rows,
            "pages", pages,
            "data", data
        );
    }

    /*
     *  [first, last) in 0-based positions of the concatenation.
     */
    json_int_t first = from_rowid - 1;
    json_int_t last = (limit < total_rows - first)? first + limit : total_rows;
    if(backward) {
        json_int_t r_first = total_rows - last;
        last = total_rows - first;
        first = r_first;
    }

    json_int_t offset = 0;
    json_array_foreach(parts, idx, part) {
        json_int_t rows = json_integer_value(json_array_get(live_rows, (size_t)idx));
        if(offset >= last) {
            break;
        }
        if(first < offset + rows && last > offset) {
            json_int_t local_first = (first > offset? first : offset) - offset;
            json_int_t local_last = (last < offset + rows? last : offset + rows) - offset;
            const char *key = kw_get_str(gobj, part, "key", "", 0);
            json_t *iterator = open_part(gobj, iterator_id, entry, part);
            if(!iterator) {
                JSON_DECREF(live_rows)
                JSON_DECREF(data)
                return NULL;    // Error already logged
            }
            if(kw_get_bool(gobj, part, "indexed", 0, 0) && part_shift(gobj, entry, part) > 0) {
                /*
                 *  A replica that had not heard the purge applied it in the
                 *  open of this part (purged_key_of_iterator() asked before)
                 */
                tranger2_close_iterator(priv->tranger, iterator);
                JSON_DECREF(live_rows)
                JSON_DECREF(data)
                *ppurged_key = key;
                return NULL;    // the caller closes the iterator, saying so
            }

            /*
             *  The part opened now counts from the base of NOW: the rows
             *  purged since the open of the iterator are before its first
             *  position
             */
            json_int_t shift = kw_get_bool(gobj, part, "indexed", 0, 0)?
                0 : part_shift(gobj, entry, part);
            json_int_t fresh_first = local_first - shift;
            json_int_t fresh_last = local_last - shift;
            if(fresh_first < 0) {
                fresh_first = 0;
            }
            if(fresh_last <= fresh_first) {
                tranger2_close_iterator(priv->tranger, iterator);
                offset += rows;
                continue;   // its positions in the page were all purged
            }
            json_t *page = tranger2_iterator_get_page(
                priv->tranger,
                iterator,
                fresh_first + 1,
                (size_t)(fresh_last - fresh_first),
                FALSE
            );
            tranger2_close_iterator(priv->tranger, iterator);
            if(!page) {
                JSON_DECREF(live_rows)
                JSON_DECREF(data)
                return NULL;    // Error already logged
            }
            int idx2; json_t *record;
            json_array_foreach(json_object_get(page, "data"), idx2, record) {
                json_t *md = json_object_get(record, "__md_tranger__");
                if(md) {
                    json_object_set_new(md, "key", json_string(key));
                }
                json_array_append(data, record);
            }
            JSON_DECREF(page)
        }
        offset += rows;
    }
    JSON_DECREF(live_rows)

    if(backward) {
        size_t size = json_array_size(data);
        json_t *reversed = json_array();
        for(size_t i = size; i > 0; i--) {
            json_array_append(reversed, json_array_get(data, i - 1));
        }
        JSON_DECREF(data)
        data = reversed;
    }

    return json_pack("{s:I, s:I, s:o}",
        "total_rows", total_rows,
        "pages", pages,
        "data", data
    );
}

/***************************************************************************
 *  A page of a one-key iterator, with the SAME meaning of `backward` as a
 *  multi-key one: positions counted from the END, the newest rows first.
 *
 *  tranger2_iterator_get_page() means two things by `backward`: on a
 *  filtered iterator it counts from the end, on an unfiltered one it keeps
 *  the window [from_rowid, from_rowid+limit) counted from the START and only
 *  reverses the order inside it (test_topic_pkey_integer_iterator5 pins
 *  that). So "newest first" on an unfiltered key served the oldest page,
 *  upside down. As get_multi_key_page()
 *  does, the window is taken from the end, read forward, and reversed here.
 ***************************************************************************/
PRIVATE json_t *get_single_key_page(
    hgobj gobj,
    json_t *iterator,
    json_int_t from_rowid,  // based 1
    json_int_t limit,
    BOOL backward
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The LIVE count, the one the library's own totals carry: an unfiltered
     *  key grows under its iterator, and a window cut with the count frozen
     *  at the open skips the newest rows and leaves the last pages empty.
     *  A filtered iterator pages its index, which does not grow.
     */
    json_t *index = json_object_get(iterator, "index");
    json_int_t total_rows;
    if(index) {
        total_rows = (json_int_t)json_array_size(index);
    } else {
        /*
         *  Its positions count from the base its key had at the open
         *  (tranger2_iterator_get_page): the rows purged since keep theirs
         */
        const char *topic_name = kw_get_str(gobj, iterator, "topic_name", "", 0);
        const char *key = kw_get_str(gobj, iterator, "key", "", 0);
        json_int_t purged = key_purged(gobj, topic_name, key);
        json_int_t base = kw_get_int(gobj, iterator, "base_at_open", 0, 0);
        if(base > purged) {
            base = purged;
        }
        total_rows = purged - base +
            (json_int_t)tranger2_topic_key_size(priv->tranger, topic_name, key);
    }
    if(!backward || from_rowid < 1 || from_rowid > total_rows || limit <= 0) {
        /*  Forward, or out of range: the library answers the totals  */
        return tranger2_iterator_get_page(
            priv->tranger, iterator, from_rowid, (size_t)limit, FALSE
        );
    }

    json_int_t first = from_rowid - 1;
    json_int_t last = (limit < total_rows - first)? first + limit : total_rows;
    json_int_t r_first = total_rows - last;
    json_int_t r_last = total_rows - first;

    json_t *page = tranger2_iterator_get_page(
        priv->tranger, iterator, r_first + 1, (size_t)(r_last - r_first), FALSE
    );
    if(!page) {
        return NULL;    // Error already logged
    }
    json_t *data = json_object_get(page, "data");
    json_t *reversed = json_array();
    for(json_int_t i = (json_int_t)json_array_size(data) - 1; i >= 0; i--) {
        json_array_append(reversed, json_array_get(data, (size_t)i));
    }
    json_object_set_new(page, "data", reversed);
    return page;
}

/***************************************************************************
 *      Framework Method reading
 *
 *  `master` is what the service IS, not what it was configured to be. A
 *  master that lost its lock while stopped (another process took the
 *  store) goes on as a replica, and its tranger says so (`master` false,
 *  `master_lost` true). (7.25.4: the attribute went on answering the
 *  configuration, and the feeds went on being opened as a master's --
 *  rt_mem, which only a LOCAL append fires.) Before the
 *  tranger exists (mt_create reads the configuration) the stored value is
 *  answered.
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "master")==0 && priv->tranger) {
        v.found = 1;
        v.v.b = kw_get_bool(gobj, priv->tranger, "master", 0, KW_REQUIRED);
    }
    return v;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Close what a remote client left open (it may never send close-list /
     *  close-iterator / close-rt) BEFORE shutting down the tranger they
     *  belong to. A handle whose topic is already closed was freed with it:
     *  live_handle() returns NULL and the entry is just dropped.
     */
    end_copy(gobj, FALSE);
    JSON_DECREF(priv->copy_report)
    end_journal(gobj, FALSE);
    JSON_DECREF(priv->journal_failure)
    if(priv->compress_job) {
        tranger2_close_compress(priv->compress_job);
        priv->compress_job = NULL;
    }
    JSON_DECREF(priv->compress_waiting)
    JSON_DECREF(priv->compress_reports)
    JSON_DECREF(priv->compress_not_open)
    JSON_DECREF(priv->retention_work.jn_keys)
    JSON_DECREF(priv->retention_waiting)
    JSON_DECREF(priv->retention_reports)
    JSON_DECREF(priv->retention_not_open)
    JSON_DECREF(priv->retention_refused)
    JSON_DECREF(priv->retention_next_key)

    if(priv->lists) {
        const char *list_id; json_t *jn_entry; void *tmp;
        json_object_foreach_safe(priv->lists, tmp, list_id, jn_entry) {
            json_t *list = live_handle(gobj, priv->lists, list_id);
            if(list) {
                tranger2_close_list(priv->tranger, list);
            }
            json_object_del(priv->lists, list_id);
        }
        JSON_DECREF(priv->lists)
    }

    if(priv->iterators) {
        const char *iterator_id; json_t *jn_entry; void *tmp;
        json_object_foreach_safe(priv->iterators, tmp, iterator_id, jn_entry) {
            close_registered_iterator(gobj, iterator_id);
        }
        JSON_DECREF(priv->iterators)
    }

    if(priv->rts) {
        const char *rt_id; json_t *jn_entry; void *tmp;
        json_object_foreach_safe(priv->rts, tmp, rt_id, jn_entry) {
            json_t *rt = live_handle(gobj, priv->rts, rt_id);
            if(rt) {
                tranger2_close_list(priv->tranger, rt);
            }
            json_object_del(priv->rts, rt_id);
        }
        JSON_DECREF(priv->rts)
    }

    EXEC_AND_RESET(tranger2_shutdown, priv->tranger)
    priv->tranger = 0;
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_sync_timer) {
        start_store_sync(gobj); // the first one blocks: here, before the store serves
        set_timeout_periodic(priv->gobj_sync_timer, gobj_read_integer_attr(gobj, "sync_ms"));
    }
    if(json_object_size(gobj_read_json_attr(gobj, "compress_after_days")) > 0 &&
            priv->tranger && gobj_read_bool_attr(gobj, "master")) {
        const char *topic_name;
        json_t *jn_days;
        json_object_foreach(gobj_read_json_attr(gobj, "compress_after_days"), topic_name, jn_days) {
            if(!days_of_topic_ok(jn_days)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "compress_after_days: the days of a topic are a number, 0 or more: it is not compressed",
                    "topic",        "%s", topic_name,
                    "days",         "%j", jn_days,
                    NULL
                );
            }
        }
        priv->t_compress_pass = start_msectimer(COMPRESS_FIRST_MS);
        start_compress_timer(gobj, COMPRESS_FIRST_MS);
    }
    json_t *jn_keep_days = gobj_read_json_attr(gobj, "keep_days");
    json_t *jn_keep_periods = gobj_read_json_attr(gobj, "keep_periods");
    if((json_object_size(jn_keep_days) > 0 || json_object_size(jn_keep_periods) > 0) &&
            priv->tranger && gobj_read_bool_attr(gobj, "master")) {
        const char *topic_name;
        json_t *jn_days;
        json_object_foreach(jn_keep_days, topic_name, jn_days) {
            if(!days_of_topic_ok(jn_days)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "keep_days: the days of a topic are a number, 0 or more: its old files stay",
                    "topic",        "%s", topic_name,
                    "days",         "%j", jn_days,
                    NULL
                );
            }
            if(json_object_get(jn_keep_periods, topic_name)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "A topic is in keep_days and in keep_periods: its old files stay",
                    "topic",        "%s", topic_name,
                    NULL
                );
            }
        }
        json_t *jn_periods;
        json_object_foreach(jn_keep_periods, topic_name, jn_periods) {
            if(!periods_of_topic_ok(jn_periods)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "keep_periods: the periods of a topic are a number, 0 or more: its old files stay",
                    "topic",        "%s", topic_name,
                    "periods",      "%j", jn_periods,
                    NULL
                );
            }
        }
        start_retention_timer(gobj, RETENTION_FIRST_MS);
    }

    const char *copy_at = gobj_read_str_attr(gobj, "copy_at");
    priv->copy_at = -1;
    priv->t_copy_retry = 0;
    if(!empty_string(copy_at) && priv->tranger && gobj_read_bool_attr(gobj, "master")) {
        priv->copy_at = parse_copy_at(copy_at);
        if(priv->copy_at < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "copy_at is a time of the day, \"HH:MM\": the store has no copy each day",
                "copy_at",      "%s", copy_at,
                NULL
            );
        } else {
            start_copy_timer(gobj, COPY_FIRST_MS);
        }
    }

    if(!empty_string(gobj_read_str_attr(gobj, "journal_directory")) &&
            priv->tranger && gobj_read_bool_attr(gobj, "master")) {
        open_journal(gobj);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The stop frees every handle with its topic; an entry kept past it
     *  blocks its own id at the next start ("already open"). Close what is
     *  still live, drop them all.
     */
    drop_handles_of_topic(gobj, "");
    stop_compress(gobj);
    stop_retention(gobj);
    end_copy(gobj, TRUE);
    end_journal(gobj, TRUE);
    end_store_alerts(gobj);
    if(priv->gobj_sync_timer) {
        clear_timeout(priv->gobj_sync_timer);
    }
    if(priv->sync_on_stop) {
        tranger2_sync(priv->tranger);   // Error already logged. It blocks: nothing is served now
    }
    priv->sync_on_stop = FALSE;
    priv->syncing = FALSE;
    priv->tell_synced = FALSE;
    priv->sync_again = FALSE;
    if(priv->tranger) {     // else its start failed, and that was logged
        tranger2_stop(priv->tranger);
    }
    return 0;
}

/***************************************************************************
 *  The compression of the old files works on a timer: a slice of
 *  COMPRESS_SLICE_MS, and COMPRESS_REST_MS for the rest of the yuno. With no
 *  work left the timer is the one of the next pass of compress_after_days.
 ***************************************************************************/
PRIVATE void start_compress_timer(hgobj gobj, int ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_compress_timer) {
        priv->gobj_compress_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
    }
    if(!gobj_is_running(priv->gobj_compress_timer)) {
        gobj_start(priv->gobj_compress_timer);
    }
    set_timeout0(priv->gobj_compress_timer, ms);
}

/***************************************************************************
 *  No more compression until the next start. A file that is not finished
 *  stays as it was
 ***************************************************************************/
PRIVATE void end_compress(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->compress_job) {
        tranger2_close_compress(priv->compress_job);
        priv->compress_job = NULL;
    }
    json_array_clear(priv->compress_waiting);
    json_object_clear(priv->compress_not_open);
    priv->compress_pass_on = FALSE;
    priv->t_compress_pass = 0;
}

PRIVATE void stop_compress(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_compress_timer && gobj_is_running(priv->gobj_compress_timer)) {
        clear_timeout0(priv->gobj_compress_timer);
        gobj_stop(priv->gobj_compress_timer);
    }
    end_compress(gobj);
}

/***************************************************************************
 *  The works that wait for a topic, or a key of it, that was deleted
 ***************************************************************************/
PRIVATE void forget_compress_waiting(hgobj gobj, const char *topic_name, const char *key)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(size_t idx = json_array_size(priv->compress_waiting); idx > 0; idx--) {
        json_t *jn_work = json_array_get(priv->compress_waiting, idx - 1);
        if(strcmp(kw_get_str(gobj, jn_work, "topic_name", "", KW_REQUIRED), topic_name) == 0 &&
                (empty_string(key) || strcmp(kw_get_str(gobj, jn_work, "key", "", KW_REQUIRED), key) == 0)) {
            json_array_remove(priv->compress_waiting, idx - 1);
        }
    }
}

/***************************************************************************
 *  The retention of the old files works on a timer too
 ***************************************************************************/
PRIVATE void start_retention_timer(hgobj gobj, int ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_retention_timer) {
        priv->gobj_retention_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
    }
    if(!gobj_is_running(priv->gobj_retention_timer)) {
        gobj_start(priv->gobj_retention_timer);
    }
    set_timeout0(priv->gobj_retention_timer, ms);
}

/***************************************************************************
 *  No more retention until the next start. What was purged is purged, and
 *  the first pass of the next start does the rest
 ***************************************************************************/
PRIVATE void end_retention(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->retention_work.jn_keys)
    json_array_clear(priv->retention_waiting);
    json_object_clear(priv->retention_not_open);
    json_object_clear(priv->retention_refused);
    json_object_clear(priv->retention_next_key);
    priv->retention_look_soon = FALSE;
    priv->retention_failed = FALSE;
}

PRIVATE void stop_retention(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_retention_timer && gobj_is_running(priv->gobj_retention_timer)) {
        clear_timeout0(priv->gobj_retention_timer);
        gobj_stop(priv->gobj_retention_timer);
    }
    end_retention(gobj);
}

/***************************************************************************
 *  The copy of the store works on a timer too. With none on, the timer is
 *  the one of copy_at.
 ***************************************************************************/
PRIVATE void start_copy_timer(hgobj gobj, int ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_copy_timer) {
        priv->gobj_copy_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
    }
    if(!gobj_is_running(priv->gobj_copy_timer)) {
        gobj_start(priv->gobj_copy_timer);
    }
    set_timeout0(priv->gobj_copy_timer, ms);
}

/***************************************************************************
 *  No more copies until the next start. One that is not finished is not a
 *  copy: the next one removes its files.
 ***************************************************************************/
PRIVATE void end_copy(hgobj gobj, BOOL timer_too)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(timer_too && priv->gobj_copy_timer && gobj_is_running(priv->gobj_copy_timer)) {
        clear_timeout0(priv->gobj_copy_timer);
        gobj_stop(priv->gobj_copy_timer);
    }
    if(priv->copy_job) {
        tranger2_close_copy(priv->copy_job);
        priv->copy_job = NULL;
    }
    priv->copy_asked = FALSE;
    priv->clean_asked = FALSE;
}

/***************************************************************************
 *  "HH:MM" in minutes from midnight, -1 when it is not one
 ***************************************************************************/
PRIVATE int parse_copy_at(const char *copy_at)
{
    int hours = 0;
    int minutes = 0;
    if(strlen(copy_at) != 5 || strspn(copy_at, "0123456789") != 2 || copy_at[2] != ':' ||
            strspn(copy_at + 3, "0123456789") != 2 ||
            sscanf(copy_at, "%d:%d", &hours, &minutes) != 2 || hours > 23 || minutes > 59) {
        return -1;
    }
    return hours*60 + minutes;
}

/***************************************************************************
 *  The time of copy_at `days` after the day of `now`, in local time
 ***************************************************************************/
PRIVATE time_t copy_time(hgobj gobj, time_t now, int days)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct tm tm;
    localtime_r(&now, &tm);
    tm.tm_mday += days;
    tm.tm_hour = priv->copy_at/60;
    tm.tm_min = priv->copy_at%60;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

/***************************************************************************
 *  The name of the store: of the open store, not of the attribute. A store
 *  given by its `path` alone (the one of every treedb) has the attribute
 *  empty, and tranger2_startup() takes the last segment of the path. In
 *  7.39.0 the copies were looked for by the attribute: none was found, and
 *  copy_at made one after another
 ***************************************************************************/
PRIVATE const char *store_name(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *database = priv->tranger?
        json_string_value(json_object_get(priv->tranger, "database")) : NULL;
    return database? database : gobj_read_str_attr(gobj, "database");
}

/***************************************************************************
 *  The copies of THIS store, the oldest first: in a copy_directory that two
 *  stores share by mistake there are copies of another one with a database
 *  of the same name, and those are not listed, nor deleted, nor the last
 *  copy of this one. A store that did not open has no directory to compare:
 *  all of them, somebody is looking for the one to restore.
 ***************************************************************************/
PRIVATE json_t *own_copies(hgobj gobj, int *of_others)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *of_others = 0;
    json_t *jn_copies = tranger2_list_copies(gobj,
        gobj_read_str_attr(gobj, "copy_directory"), store_name(gobj)
    );
    if(priv->tranger) {
        const char *directory = kw_get_str(gobj, priv->tranger, "directory", "", KW_REQUIRED);
        for(size_t i = json_array_size(jn_copies); i > 0; i--) {
            json_t *jn_copy = json_array_get(jn_copies, i - 1);
            if(strcmp(kw_get_str(gobj, jn_copy, "directory", "", 0), directory) != 0) {
                json_array_remove(jn_copies, i - 1);
                (*of_others)++;
            }
        }
    }
    return jn_copies;
}

/***************************************************************************
 *  An alert of the store, of its copies or its retention: on at a work that
 *  fails, over at one that is good. `said` is what was said last.
 ***************************************************************************/
PRIVATE void say_store_alert(
    hgobj gobj,
    BOOL *said,
    BOOL on,
    const char *why,
    const char *what,
    const char *detail
)
{
    if(on == *said || !gobj_has_event(gobj_yuno(), EV_YUNO_ALERT, 0)) {
        return;     // said already, or a yuno that is no C_YUNO
    }
    *said = on;
    gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:o}",
        "alert", on,
        "why", why,
        "id", store_name(gobj),
        "detail", json_sprintf("%s: %s", what, detail)
    ), gobj);
}

PRIVATE void say_copy_alert(hgobj gobj, BOOL on, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    say_store_alert(gobj, &priv->copy_alert, on,
        "store_copy_failed", "the store has no new copy", detail);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void say_retention_alert(hgobj gobj, BOOL on)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    say_store_alert(gobj, &priv->retention_alert, on,
        "store_retention_failed", "old files of the store stay", "see retention-info");
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void say_journal_alert(hgobj gobj, BOOL on, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    say_store_alert(gobj, &priv->journal_alert, on,
        "journal_failed", "the replica of the store does not have what is written now", detail);
}

/***************************************************************************
 *  The alerts of a store end with it: nobody else can say that they are
 *  over. The next start says them again if they go on.
 ***************************************************************************/
PRIVATE void end_store_alerts(hgobj gobj)
{
    say_copy_alert(gobj, FALSE, "");
    say_retention_alert(gobj, FALSE);
    say_journal_alert(gobj, FALSE, "");
}

/***************************************************************************
 *  Tell the yuno how the last work of a copy ended: its agent has the list
 *  of the stores of the node, with their copies (list-stores)
 ***************************************************************************/
PRIVATE void say_copy_try(hgobj gobj, const char *last_try, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger || !gobj_has_event(gobj_yuno(), EV_YUNO_STORE, 0)) {
        return;     // a yuno that is no C_YUNO has no agent
    }
    gobj_send_event(gobj_yuno(), EV_YUNO_STORE, json_pack("{s:s, s:s, s:s, s:I}",
        "path", kw_get_str(gobj, priv->tranger, "directory", "", KW_REQUIRED),
        "last_try", last_try,
        "last_try_cause", cause,
        "last_try_t", (json_int_t)time_in_seconds()
    ), gobj);
}

/***************************************************************************
 *  A copy did not end well: said, and tried again later if copy_at asks it
 ***************************************************************************/
PRIVATE void copy_not_made(hgobj gobj, const char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_copy_retry = start_msectimer(COPY_RETRY_MS);
    say_copy_alert(gobj, TRUE, why);
    say_copy_try(gobj, "failed", why);
}

/***************************************************************************
 *  Start a copy, or the removal of the files of the ones deleted.
 *  Return 0, or -1 (logged)
 ***************************************************************************/
PRIVATE int open_copy_job(hgobj gobj, tranger2_copy_op_t op)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->copy_job = tranger2_open_copy(
        priv->tranger,
        gobj_read_str_attr(gobj, "copy_directory"),
        (int)gobj_read_integer_attr(gobj, "copies_kept"),
        op
    );
    if(!priv->copy_job) {
        return -1;  // Error already logged
    }
    priv->copy_cleans = op == TRANGER2_COPY_CLEAN? TRUE: FALSE;
    priv->t_copy_start = time_in_milliseconds_monotonic();
    start_copy_timer(gobj, COPY_REST_MS);
    return 0;
}

/***************************************************************************
 *  A job is over: what it did
 ***************************************************************************/
PRIVATE void end_copy_job(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_report = tranger2_copy_report(priv->copy_job);
    tranger2_close_copy(priv->copy_job);
    priv->copy_job = NULL;
    if(priv->copy_cleans) {
        JSON_DECREF(jn_report)
        return;
    }

    json_int_t ms = (json_int_t)(time_in_milliseconds_monotonic() - priv->t_copy_start);
    json_object_set_new(jn_report, "t", json_integer((json_int_t)time_in_seconds()));
    json_object_set_new(jn_report, "ms", json_integer(ms));
    JSON_DECREF(priv->copy_report)
    priv->copy_report = jn_report;

    if(kw_get_bool(gobj, jn_report, "failed", 0, KW_REQUIRED)) {
        copy_not_made(gobj, kw_get_str(gobj, jn_report, "comment", "", KW_REQUIRED)); // Error already logged
        return;
    }
    priv->t_copy_retry = 0;
    say_copy_alert(gobj, FALSE, "");
    say_copy_try(gobj, "ok", "");
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Copy of the store made",
        "database",     "%s", store_name(gobj),
        "copy_id",      "%s", kw_get_str(gobj, jn_report, "copy_id", "", KW_REQUIRED),
        "files",        "%ld", (long)kw_get_int(gobj, jn_report, "files", 0, KW_REQUIRED),
        "bytes",        "%ld", (long)kw_get_int(gobj, jn_report, "bytes", 0, KW_REQUIRED),
        "ms",           "%ld", (long)ms,
        "last_round_us","%ld", (long)kw_get_int(gobj, jn_report, "last_round_us", 0, KW_REQUIRED),
        NULL
    );
}

/***************************************************************************
 *  With no job on: is there a copy to make by copy_at? A copy of a time that
 *  is still to come (a clock that was ahead) does not count.
 ***************************************************************************/
PRIVATE void look_at_copy_time(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->copy_at < 0) {
        return;
    }
    time_t now = time_in_seconds();
    time_t due = copy_time(gobj, now, 0);
    time_t next = copy_time(gobj, now, 1);
    if(due > now) {
        next = due;
        due = copy_time(gobj, now, -1);
    }

    json_int_t newest = 0;
    int of_others = 0;
    int idx; json_t *jn_copy;
    json_t *jn_copies = own_copies(gobj, &of_others);
    json_array_foreach(jn_copies, idx, jn_copy) {
        json_int_t t = kw_get_int(gobj, jn_copy, "t", 0, 0);
        if(t <= (json_int_t)now && t > newest) {
            newest = t;
        }
    }
    JSON_DECREF(jn_copies)

    if(newest < (json_int_t)due && (!priv->t_copy_retry || test_msectimer(priv->t_copy_retry))) {
        if(open_copy_job(gobj, TRANGER2_COPY) == 0) {
            return;
        }
        copy_not_made(gobj, gobj_log_last_message());   // Error already logged
    }
    json_int_t wait_ms = (json_int_t)(next - now)*1000;
    start_copy_timer(gobj, (int)MIN(MAX(wait_ms, 1000), COPY_LOOK_MS));
}

/***************************************************************************
 *  The timer of the copies: a slice of the job that is on, or what follows
 ***************************************************************************/
PRIVATE void work_copy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->copy_job) {
        if(tranger2_copy_step(priv->copy_job, COPY_SLICE_MS) > 0) {
            start_copy_timer(gobj, COPY_REST_MS);
            return;
        }
        end_copy_job(gobj);
    }
    if(!gobj_read_bool_attr(gobj, "master")) {
        end_copy(gobj, FALSE);  // it lost the lock of the store, and that was logged
        return;
    }
    if(priv->copy_asked) {
        priv->copy_asked = FALSE;
        priv->clean_asked = FALSE;  // a copy removes them too
        if(open_copy_job(gobj, TRANGER2_COPY) == 0) {
            return;
        }
        copy_not_made(gobj, gobj_log_last_message());   // Error already logged
    }
    if(priv->clean_asked) {
        priv->clean_asked = FALSE;
        if(open_copy_job(gobj, TRANGER2_COPY_CLEAN) == 0) {
            return;
        }   // else Error already logged
    }
    look_at_copy_time(gobj);
}

/***************************************************************************
 *  The journal of the store works on a timer too: a slice of the list of its
 *  files, the end of the round, or the next try after a failure
 ***************************************************************************/
PRIVATE void start_journal_timer(hgobj gobj, json_int_t ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_journal_timer) {
        priv->gobj_journal_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
    }
    if(!gobj_is_running(priv->gobj_journal_timer)) {
        gobj_start(priv->gobj_journal_timer);
    }
    set_timeout0(priv->gobj_journal_timer, ms);
}

/***************************************************************************
 *  Callback of the journal: the store writes for the first time after the
 *  last round. It is called from inside the write.
 ***************************************************************************/
PRIVATE void store_changed(void *user_data)
{
    hgobj gobj = user_data;
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t period = MAX(gobj_read_integer_attr(gobj, "journal_period"), JOURNAL_PERIOD_MIN_MS);
    priv->t_journal_round = start_msectimer((uint64_t)period);
    if(priv->journal && tranger2_journal_has_work(priv->journal)) {
        return;     // the timer is on, for the list of the files
    }
    start_journal_timer(gobj, period);
}

/***************************************************************************
 *  The journal failed, or was refused: said, and tried again later
 ***************************************************************************/
PRIVATE void journal_not_made(hgobj gobj, const char *why)
{
    if(!gobj_read_bool_attr(gobj, "master")) {
        return;     // it lost the lock of the store, and that was logged. Who has it writes its journal
    }
    say_journal_alert(gobj, TRUE, why);
    start_journal_timer(gobj, JOURNAL_RETRY_MS);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void open_journal(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_journal_round = 0;
    priv->journal = tranger2_open_journal(
        priv->tranger,
        gobj_read_str_attr(gobj, "journal_directory"),
        MAX(gobj_read_integer_attr(gobj, "journal_max_bytes"), JOURNAL_MIN_BYTES),
        store_changed,
        gobj
    );
    if(!priv->journal) {
        JSON_DECREF(priv->journal_failure)
        priv->journal_failure = json_pack("{s:b, s:s}", "failed", 1, "comment", gobj_log_last_message());
        journal_not_made(gobj, kw_get_str(gobj, priv->journal_failure, "comment", "", KW_REQUIRED)); // Error already logged
        return;
    }
    start_journal_timer(gobj, JOURNAL_REST_MS);
}

/***************************************************************************
 *  No more journal until the next start. What was written until now is in
 *  its last round.
 ***************************************************************************/
PRIVATE void end_journal(hgobj gobj, BOOL timer_too)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->journal) {
        tranger2_close_journal(priv->journal);
        priv->journal = NULL;
    }
    priv->t_journal_round = 0;
    if(timer_too && priv->gobj_journal_timer && gobj_is_running(priv->gobj_journal_timer)) {
        clear_timeout0(priv->gobj_journal_timer);
        gobj_stop(priv->gobj_journal_timer);
    }
}

/***************************************************************************
 *  The timer of the journal
 ***************************************************************************/
PRIVATE void work_journal(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->journal) {
        if(gobj_read_bool_attr(gobj, "master")) {
            open_journal(gobj);
        }
        return;
    }
    int ret = 0;
    if(priv->t_journal_round && test_msectimer(priv->t_journal_round)) {
        priv->t_journal_round = 0;
        ret = tranger2_journal_round(priv->journal);
    }
    if(ret >= 0) {
        ret = tranger2_journal_step(priv->journal, JOURNAL_SLICE_MS);
    }
    if(ret < 0) {
        JSON_DECREF(priv->journal_failure)
        priv->journal_failure = tranger2_journal_report(priv->journal);
        end_journal(gobj, FALSE);
        journal_not_made(gobj, kw_get_str(gobj, priv->journal_failure, "comment", "", KW_REQUIRED)); // Error already logged
        return;
    }
    if(ret > 0) {
        start_journal_timer(gobj, JOURNAL_REST_MS);
        return;
    }
    say_journal_alert(gobj, FALSE, "");     // the list is whole: a replica can begin
    if(priv->t_journal_round) {
        json_int_t ms = (json_int_t)priv->t_journal_round - (json_int_t)time_in_milliseconds_monotonic();
        start_journal_timer(gobj, MAX(ms, 1));
    }
}

/***************************************************************************
 *  The days of a topic in compress_after_days or keep_days: up to a hundred
 *  years
 ***************************************************************************/
PRIVATE BOOL days_of_topic_ok(json_t *jn_days)
{
    json_int_t days = json_integer_value(jn_days);
    return (json_is_integer(jn_days) && days >= 0 && days <= MAX_DAYS_OF_TOPIC)? TRUE: FALSE;
}

/***************************************************************************
 *  The periods of a topic in keep_periods
 ***************************************************************************/
PRIVATE BOOL periods_of_topic_ok(json_t *jn_periods)
{
    json_int_t periods = json_integer_value(jn_periods);
    return (json_is_integer(jn_periods) && periods >= 0 && periods <= MAX_PERIODS_OF_TOPIC)?
        TRUE: FALSE;
}

/***************************************************************************
 *  A pass found a topic of its configuration not open. It is looked for
 *  again in the next minutes, because the yuno can open it later. After
 *  NOT_OPEN_TRIES it is said, once, and each pass goes on looking for it.
 *  Return TRUE if the next pass must come soon.
 ***************************************************************************/
PRIVATE BOOL topic_not_open(
    hgobj gobj,
    json_t *jn_not_open,    // not owned, topic_name -> passes
    const char *topic_name,
    const char *msg
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t tries = json_integer_value(json_object_get(jn_not_open, topic_name)) + 1;
    json_object_set_new(jn_not_open, topic_name, json_integer(tries));
    if(tries == NOT_OPEN_TRIES) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", msg,
            "topic",        "%s", topic_name,
            "directory",    "%s", kw_get_str(gobj, priv->tranger, "directory", "", 0),
            NULL
        );
    }
    return tries < NOT_OPEN_TRIES? TRUE: FALSE;
}

/***************************************************************************
 *  A pass of compress_after_days: a work for each of its topics.
 *  Return the milliseconds until the next pass.
 ***************************************************************************/
PRIVATE int add_compress_pass(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int pass_ms = COMPRESS_PASS_MS;
    json_t *jn_topics = json_object_get(priv->tranger, "topics");
    const char *topic_name;
    json_t *jn_days;
    json_object_foreach(gobj_read_json_attr(gobj, "compress_after_days"), topic_name, jn_days) {
        json_t *topic = json_object_get(jn_topics, topic_name);
        if(!topic) {
            if(topic_not_open(gobj, priv->compress_not_open, topic_name,
                    "compress_after_days names a topic that is not open: its old files are not compressed")) {
                pass_ms = COMPRESS_NOT_OPEN_MS;
            }
            continue;
        }
        json_object_del(priv->compress_not_open, topic_name);
        if(!days_of_topic_ok(jn_days)) {
            continue;   // Error already logged, at the start
        }
        json_int_t before = (json_int_t)time_in_seconds() - json_integer_value(jn_days) * 24*60*60;
        before = MAX(before, 0);
        if((system_flag2_t)json_integer_value(json_object_get(topic, "system_flag")) & sf_t_ms) {
            before *= 1000;
        }
        json_array_append_new(priv->compress_waiting, json_pack("{s:s, s:s, s:I, s:i}",
            "topic_name", topic_name,
            "key", "",
            "before", before,
            "op", TRANGER2_COMPRESS_NEW
        ));
    }
    return pass_ms;
}

/***************************************************************************
 *  A work is over: what it did
 ***************************************************************************/
PRIVATE void end_compress_job(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_report = tranger2_compress_report(priv->compress_job);
    tranger2_close_compress(priv->compress_job);
    priv->compress_job = NULL;

    const char *topic_name = kw_get_str(gobj, jn_report, "topic_name", "", KW_REQUIRED);
    if(kw_get_int(gobj, jn_report, "files", 0, KW_REQUIRED) > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Old files of a topic compressed or expanded",
            "topic",        "%s", topic_name,
            "files",        "%ld", (long)kw_get_int(gobj, jn_report, "files", 0, KW_REQUIRED),
            "bytes_before", "%ld", (long)kw_get_int(gobj, jn_report, "bytes_before", 0, KW_REQUIRED),
            "bytes_after",  "%ld", (long)kw_get_int(gobj, jn_report, "bytes_after", 0, KW_REQUIRED),
            NULL
        );
    }
    json_object_set_new(jn_report, "t", json_integer((json_int_t)time_in_seconds()));
    json_object_set_new(priv->compress_reports, topic_name, jn_report);
}

/***************************************************************************
 *  A store keeps the filename_mask that it was made with, and the one of its
 *  configuration changes nothing later. Would the periods of its files take
 *  more records than the same periods of the configuration? With "%Y" in the
 *  configuration and files of days, 5 years were 5 days (up to 7.48.0).
 *  The other way round nothing is lost: more stays than it asks.
 ***************************************************************************/
PRIVATE BOOL periods_take_more_than_asked(
    hgobj gobj,
    const char *filename_mask,  // of the files
    json_int_t now,
    int periods
)
{
    json_int_t asked = tranger2_period_start(gobj_read_str_attr(gobj, "filename_mask"), now, periods);
    return asked >= 0 && tranger2_period_start(filename_mask, now, periods) > asked;
}

/***************************************************************************
 *  The next topic of a pass of keep_days and keep_periods: its work, if its
 *  old files can be taken. What cannot be is said once, and it is looked at
 *  again in each pass.
 ***************************************************************************/
PRIVATE void open_retention_work(hgobj gobj, const char *topic_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t days = json_integer_value(    // 0: it is of keep_periods
        json_object_get(gobj_read_json_attr(gobj, "keep_days"), topic_name)
    );
    json_int_t periods = json_integer_value(
        json_object_get(gobj_read_json_attr(gobj, "keep_periods"), topic_name)
    );

    /*
     *  The topic as it is: who has it closed did not ask to open it
     */
    json_t *topic = json_object_get(json_object_get(priv->tranger, "topics"), topic_name);
    if(!topic) {
        if(topic_not_open(gobj, priv->retention_not_open, topic_name, periods > 0?
                "keep_periods names a topic that is not open: its old files stay":
                "keep_days names a topic that is not open: its old files stay")) {
            priv->retention_look_soon = TRUE;
        }
        return;
    }
    json_object_del(priv->retention_not_open, topic_name);

    const char *filename_mask = json_string_value(json_object_get(topic, "filename_mask"));
    BOOL mask_of_store = empty_string(filename_mask);
    if(mask_of_store) {
        filename_mask = json_string_value(json_object_get(priv->tranger, "filename_mask"));
    }
    json_int_t now = (json_int_t)time_in_seconds();
    const char *why = NULL;
    const char *owner = schema_owner_of_topic(priv->tranger, topic_name);
    BOOL history = owner && strcmp(owner, "treedb")==0 &&
        json_is_true(json_object_get(topic, "history"));    // as tranger2_delete_key_files()
    if(owner && !history) {
        why = "it is a topic of a treedb or a msg2db, and its schema does not say that it is a history: its keys are its nodes";
    } else if(!owner && json_object_get(topic, "schema_owner")) {
        why = "its treedb or msg2db is closed: nobody can say what it has in them";
    } else if(!tranger2_mask_sorts_as_time(filename_mask)) {
        why = "the names of its files do not sort as time";
    } else if(periods > 0 && mask_of_store &&
            periods_take_more_than_asked(gobj, filename_mask, now, (int)periods)) {
        why = "the store was made with files of a shorter period than the filename_mask of the configuration, "
            "and more would go than it asks: write the filename_mask of the store in the configuration, "
            "and count in its periods";
    }
    if(why) {
        if(!json_object_get(priv->retention_refused, topic_name)) {
            json_object_set_new(priv->retention_refused, topic_name, json_string(why));
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", periods > 0?
                    "keep_periods names a topic whose old files cannot be taken: they stay":
                    "keep_days names a topic whose old files cannot be taken: they stay",
                "topic",        "%s", topic_name,
                "cause",        "%s", why,
                "filename_mask","%s", filename_mask? filename_mask: "",
                "asked_mask",   "%s", gobj_read_str_attr(gobj, "filename_mask"),
                NULL
            );
        }
        return;
    }
    json_object_del(priv->retention_refused, topic_name);

    retention_work_t *work = &priv->retention_work;
    memset(work, 0, sizeof(*work));
    snprintf(work->topic_name, sizeof(work->topic_name), "%s", topic_name);
    work->history = history;
    work->days = days;
    work->periods = periods;
    snprintf(work->filename_mask, sizeof(work->filename_mask), "%s", filename_mask);
    work->before = periods > 0?
        tranger2_period_start(filename_mask, now, (int)periods):    // the mask sorts as time: asked above
        MAX(now - days*24*60*60, 0);
    work->period = periods > 0? now - work->before: days*24*60*60;
    if((system_flag2_t)json_integer_value(json_object_get(topic, "system_flag")) & sf_t_ms) {
        work->before *= 1000;
        work->period *= 1000;
    }
    work->jn_keys = tranger2_list_keys(priv->tranger, topic_name);
    size_t keys = json_array_size(work->jn_keys);
    if(keys > 0) {
        work->first_key = (size_t)json_integer_value(
            json_object_get(priv->retention_next_key, topic_name)
        ) % keys;
    }
    json_object_del(priv->retention_next_key, topic_name);
}

/***************************************************************************
 *  Where to cut a key: the files with older records than this time go. Never
 *  its last file, and RETENTION_FILES at most. When the first file that stays
 *  begins more than the days of the retention after the one before, that one
 *  stays too: the files that stay can be of a clock that was ahead, and the
 *  one before is where the key writes when the clock is well again (a purged
 *  period is refused).
 *  Return 0 when no file of it goes: no read of the disk to know it.
 ***************************************************************************/
PRIVATE uint64_t retention_cut(json_t *topic, const char *key, json_int_t before, json_int_t period)
{
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    json_t *files = json_object_get(key_cache, "files");
    size_t n = json_array_size(files);
    if(n < 2) {
        return 0;
    }
    json_int_t last_t = json_integer_value(
        json_object_get(json_object_get(key_cache, "total"), "to_t")
    );
    json_int_t cut = MIN(before, last_t);
    size_t first = 0;       // the first file that stays, by halves: they are in order of time
    size_t end = n-1;
    while(first < end) {
        size_t middle = (first + end)/2;
        if(json_integer_value(json_object_get(json_array_get(files, middle), "to_t")) < cut) {
            first = middle + 1;
        } else {
            end = middle;
        }
    }
    if(first > 0) {
        json_int_t first_t = json_integer_value(
            json_object_get(json_array_get(files, first), "fr_t")
        );
        json_int_t previous_t = json_integer_value(
            json_object_get(json_array_get(files, first-1), "to_t")
        );
        if(previous_t > 0 && first_t - previous_t > period) {
            cut = previous_t;
        }
    }
    if(json_integer_value(json_object_get(json_array_get(files, 0), "fr_t")) >= cut) {
        return 0;
    }
    if(n > RETENTION_FILES) {
        json_int_t t = json_integer_value(
            json_object_get(json_array_get(files, RETENTION_FILES), "fr_t")
        );
        if(t > 0) {
            cut = MIN(cut, t);
        }
    }
    return cut > 0? (uint64_t)cut: 0;
}

/***************************************************************************
 *  A slice of the work that is on.
 *  Return TRUE if there is more
 ***************************************************************************/
PRIVATE BOOL purge_retention_slice(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    retention_work_t *work = &priv->retention_work;

    const char *archive_directory = gobj_read_str_attr(gobj, "archive_directory");
    size_t keys = json_array_size(work->jn_keys);
    uint64_t t_slice = start_msectimer(RETENTION_SLICE_MS);

    while(work->keys_seen < keys) {
        json_t *topic = json_object_get(
            json_object_get(priv->tranger, "topics"), work->topic_name
        );
        if(!topic) {
            work->stopped = "the topic was closed";
            return FALSE;
        }
        if(work->history && !schema_owner_of_topic(priv->tranger, work->topic_name)) {
            work->stopped = "its treedb was closed";
            return FALSE;
        }
        size_t idx = (work->first_key + work->keys_seen) % keys;
        const char *key = json_string_value(json_array_get(work->jn_keys, idx));
        json_int_t rows = 0;
        uint64_t cut = retention_cut(topic, key, work->before, work->period);
        if(cut > 0 && work->history) {
            json_int_t history_cut = treedb_history_cut(
                priv->tranger, work->topic_name, key, (json_int_t)cut
            );
            if(history_cut < 0) {
                rows = -1;  // Error already logged
                cut = 0;
            } else {
                cut = (uint64_t)history_cut;
            }
        }
        if(cut > 0) {
            rows = empty_string(archive_directory)?
                tranger2_delete_key_files(priv->tranger, work->topic_name, key, cut) :
                tranger2_archive_key_files(priv->tranger, work->topic_name, key, cut, archive_directory);
        }
        if(rows > 0) {
            work->rows += rows;
            work->failed_in_a_row = 0;
            if(!work->key_counted) {
                work->key_counted = TRUE;
                work->keys_purged++;
            }
            // the same key again: it can have more than RETENTION_FILES
        } else {
            work->key_counted = FALSE;
            work->keys_seen++;
            if(rows < 0) {
                work->keys_failed++;    // Error already logged
                work->failed_in_a_row++;
                if(work->failed_in_a_row >= RETENTION_FAILED_STOP && work->keys_seen < keys) {
                    json_object_set_new(priv->retention_next_key, work->topic_name,
                        json_integer((json_int_t)((idx + 1) % keys))
                    );
                    work->stopped = "its keys fail one after another";
                    return FALSE;
                }
            }
        }
        if(test_msectimer(t_slice)) {
            break;
        }
    }
    return work->keys_seen < keys? TRUE: FALSE;
}

/***************************************************************************
 *  What the work that is on did until now. Return is yours
 ***************************************************************************/
PRIVATE json_t *retention_report(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    retention_work_t *work = &priv->retention_work;

    return json_pack("{s:s, s:I, s:I, s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:s}",
        "topic_name", work->topic_name,
        "days", work->days,
        "periods", work->periods,
        "filename_mask", work->filename_mask,
        "before", work->before,
        "keys", (json_int_t)json_array_size(work->jn_keys),
        "keys_seen", (json_int_t)work->keys_seen,
        "keys_purged", work->keys_purged,
        "rows", work->rows,
        "keys_failed", work->keys_failed,
        "stopped", work->stopped? work->stopped: ""
    );
}

/***************************************************************************
 *  A work is over: what it did
 ***************************************************************************/
PRIVATE void end_retention_work(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    retention_work_t *work = &priv->retention_work;

    const char *archive_directory = gobj_read_str_attr(gobj, "archive_directory");
    json_t *jn_report = retention_report(gobj);
    json_object_set_new(jn_report, "t", json_integer((json_int_t)time_in_seconds()));

    if(work->keys_failed > 0) {
        priv->retention_failed = TRUE;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The retention of a topic failed: keys with old files that stay",
            "topic",        "%s", work->topic_name,
            "archive_directory", "%s", archive_directory,
            "report",       "%j", jn_report,
            NULL
        );
    } else if(work->rows > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", empty_string(archive_directory)?
                "Old files of a topic deleted": "Old files of a topic archived",
            "topic",        "%s", work->topic_name,
            "archive_directory", "%s", archive_directory,
            "days",         "%ld", (long)work->days,
            "periods",      "%ld", (long)work->periods,
            "keys",         "%ld", (long)work->keys_purged,
            "rows",         "%ld", (long)work->rows,
            NULL
        );
    }
    json_object_set_new(priv->retention_reports, work->topic_name, jn_report);
    JSON_DECREF(work->jn_keys)
}

/***************************************************************************
 *  The timer of the retention: a slice of the work that is on, or what
 *  follows
 ***************************************************************************/
PRIVATE void work_retention(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    retention_work_t *work = &priv->retention_work;

    if(!gobj_read_bool_attr(gobj, "master")) {
        end_retention(gobj);    // it lost the lock of the store, and that was logged
        return;
    }

    if(!work->jn_keys && json_array_size(priv->retention_waiting) == 0) {
        priv->retention_look_soon = FALSE;
        priv->retention_failed = FALSE;
        json_t *jn_keep_days = gobj_read_json_attr(gobj, "keep_days");
        json_t *jn_keep_periods = gobj_read_json_attr(gobj, "keep_periods");
        const char *topic_name;
        json_t *jn_days;
        json_object_foreach(jn_keep_days, topic_name, jn_days) {
            if(days_of_topic_ok(jn_days) && json_integer_value(jn_days) > 0 &&
                    !json_object_get(jn_keep_periods, topic_name)) {
                json_array_append_new(priv->retention_waiting, json_string(topic_name));
            }   // else Error already logged, at the start; or 0: keep everything
        }
        json_t *jn_periods;
        json_object_foreach(jn_keep_periods, topic_name, jn_periods) {
            if(periods_of_topic_ok(jn_periods) && json_integer_value(jn_periods) > 0 &&
                    !json_object_get(jn_keep_days, topic_name)) {
                json_array_append_new(priv->retention_waiting, json_string(topic_name));
            }   // else Error already logged, at the start; or 0: keep everything
        }
    }
    if(!work->jn_keys && json_array_size(priv->retention_waiting) > 0) {
        json_t *jn_topic_name = json_incref(json_array_get(priv->retention_waiting, 0));
        json_array_remove(priv->retention_waiting, 0);
        open_retention_work(gobj, json_string_value(jn_topic_name));
        JSON_DECREF(jn_topic_name)
    }
    if(work->jn_keys && !purge_retention_slice(gobj)) {
        end_retention_work(gobj);
    }

    if(work->jn_keys || json_array_size(priv->retention_waiting) > 0) {
        start_retention_timer(gobj, RETENTION_REST_MS);
        return;
    }
    say_retention_alert(gobj, priv->retention_failed);
    start_retention_timer(gobj, priv->retention_look_soon? RETENTION_NOT_OPEN_MS: RETENTION_PASS_MS);
}

/***************************************************************************
 *  The end of a sync that was on (the callback of tranger2_start_sync()),
 *  from the loop: an event of this gobj.
 ***************************************************************************/
PRIVATE void store_synced(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    hgobj gobj = user_data;
    json_t *kw = json_pack("{s:I, s:i}", "gen", (json_int_t)gen, "result", result);
    gobj_send_event(gobj, EV_STORE_SYNCED, kw, gobj);
}

/***************************************************************************
 *  What the store wrote goes to its disk; with a sync on already, nothing
 *  is done. Its end is EV_STORE_SYNCED. When there is nothing to wait for
 *  (all was in the disk, or the first sync, which blocks) the event is
 *  posted if somebody waits for it (tell_synced), and there is none if not.
 *
 *  Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int start_store_sync(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->syncing || !priv->tranger) {
        return 0;   // no tranger: its open logged it
    }
    priv->sync_on_stop = TRUE;
    priv->sync_gen = tranger2_write_gen();
    int ret = tranger2_start_sync(priv->tranger, store_synced, gobj);
    if(ret > 0) {
        priv->syncing = TRUE;
        return 0;
    }
    if(!priv->tell_synced) {
        return ret; // Error already logged
    }
    json_t *kw = json_pack("{s:I, s:i}", "gen", (json_int_t)priv->sync_gen, "result", ret);
    if(gobj_post_event(gobj, EV_STORE_SYNCED, kw, gobj) < 0) {
        priv->tell_synced = FALSE;
        return -1;  // Error already logged
    }
    priv->syncing = TRUE;
    return 0;
}

/***************************************************************************
 *  Drop the entries of `topic_name` (all of them when empty) from the three
 *  registries, closing the handle when the tranger still has it. An entry
 *  whose topic is gone or opened again names nothing: kept, it answered
 *  "already open" to its own id for ever.
 ***************************************************************************/
PRIVATE void drop_handles_of_topic(hgobj gobj, const char *topic_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *registries[] = {priv->lists, priv->rts, priv->iterators, NULL};
    for(int i = 0; registries[i]; i++) {
        const char *id; json_t *entry; void *tmp;
        json_object_foreach_safe(registries[i], tmp, id, entry) {
            const char *entry_topic = kw_get_str(gobj, entry, "topic_name", "", 0);
            if(!empty_string(topic_name) && strcmp(entry_topic, topic_name)!=0) {
                continue;
            }
            if(registries[i] == priv->iterators) {
                close_registered_iterator(gobj, id);    // Errors already logged
            } else {
                json_t *handle = live_handle(gobj, registries[i], id);
                if(handle) {
                    tranger2_close_list(priv->tranger, handle);
                }
                json_object_del(registries[i], id);
            }
        }
    }
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE size_t mt_topic_size(
    hgobj gobj,
    const char *topic_name,
    const char *key
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return tranger2_topic_key_size(priv->tranger, topic_name, key);
}




            /***************************
             *      Commands
             ***************************/




/***************************************************************************
 *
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
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *  The tranger json, bounded, its addresses masked: tranger2_view_json().
 *  The nodes of the treedbs open on the tranger are in it as they are
 *  stored: their columns flagged 'hidden' are answered null
 *  (treedb_view_tranger_json(), as C_NODE's print-tranger).
 ***************************************************************************/
PRIVATE json_t *cmd_print_tranger(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    BOOL expanded = kw_get_bool(gobj, kw, "expanded", 0, KW_WILD_NUMBER);
    int lists_limit = (int)kw_get_int(gobj, kw, "lists_limit", 100, KW_WILD_NUMBER);
    int dicts_limit = (int)kw_get_int(gobj, kw, "dicts_limit", 100, KW_WILD_NUMBER);
    const char *path = kw_get_str(gobj, kw, "path", "", 0);

    /*
     *  No address of the process goes out (up to 7.31.29 a caller with
     *  `read` got them all), and only the part shown is copied: the path
     *  is walked on the tranger itself. A path that is not there is said
     *  by the answer only.
     */
    json_t *shown = treedb_view_tranger_json(
        priv->tranger, path, expanded, lists_limit, dicts_limit
    );
    if(!shown) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: path not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(path, 64), path),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(gobj,
        0,
        0,
        0,
        shown,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_cipher_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        tranger2_keys_info(priv->tranger),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_reload_keys(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "write";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *keys_file = gobj_read_str_attr(gobj, "keys_file");
    if(empty_string(keys_file)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the store '%s' has no keys_file", gobj_yuno_role_plus_name(), gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  The keys of the groups are read again at their next record
     */
    tranger2_forget_group(priv->tranger, NULL);
    if(tranger2_set_keys_from_file(priv->tranger, keys_file) < 0) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the keys of '%s' do not load, the store keeps the keys it had",
                gobj_yuno_role_plus_name(), keys_file),
            0,
            tranger2_keys_info(priv->tranger),
            kw  // owned
        );
    }

    say_keys(gobj);

    /*
     *  The groups again, as in mt_create: keys that did not load at the
     *  start left the store with no groups, and a group that could not be
     *  set left it with no keys. The store has its keys now, so a group
     *  that is still missing would give its records to the key of the
     *  store: the keys are taken away again. A store whose groups were set
     *  keeps them.
     */
    if(set_store_groups(gobj) < 0) {
        // Error already logged
        if(!priv->groups_set) {
            refuse_store_appends(gobj);
        }
        return msg_iev_build_response(
            gobj,
            -1,
            priv->groups_set?
                json_sprintf("%s: keys of the store '%s' read again, but its groups cannot be set again (see the log): it keeps the groups it had",
                    gobj_yuno_role_plus_name(), gobj_name(gobj)):
                json_sprintf("%s: the groups of the store '%s' cannot be set (see the log): its appends are refused",
                    gobj_yuno_role_plus_name(), gobj_name(gobj)),
            0,
            tranger2_keys_info(priv->tranger),
            kw  // owned
        );
    }
    priv->groups_set = TRUE;

    /*
     *  An old copy of the file, or versions that somebody took away: the
     *  store works, and the records of those versions are not read
     */
    json_t *jn_info = tranger2_keys_info(priv->tranger);
    char *lacking = json_object_get(jn_info, "versions_lacking")?
        json2uglystr(json_object_get(jn_info, "versions_lacking")): NULL;
    json_t *jn_comment = lacking?
        json_sprintf("%s: keys of the store '%s' read again, and they LACK versions the store was written with: %s. The records of those versions are not read",
            gobj_yuno_role_plus_name(), gobj_name(gobj), lacking):
        json_sprintf("%s: keys of the store '%s' read again", gobj_yuno_role_plus_name(), gobj_name(gobj));
    GBMEM_FREE(lacking)
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        jn_info,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_check_json(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *
     *  `read`, the permission of print-tranger: both walk the tranger
     *  json and change nothing.
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  What it finds is the ANSWER: json_check_refcounts() logged an ERROR,
     *  and a json trace, for every json held more than max_refcount times
     *  -- with the default 1, every node of a treedb, held by its indexes
     *  and its parents' hooks: a reader filled the log.
     *  Only a corrupted json is our own broken invariant, and is logged.
     */
    json_int_t max_refcount = kw_get_int(gobj, kw, "max_refcount", 0, 0);
    json_t *jn_report = json_refcounts_report(priv->tranger, max_refcount, 20);
    if(!jn_report) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: no tranger to check", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );  // Error already logged
    }
    json_int_t corrupted = kw_get_int(gobj, jn_report, "corrupted", 0, 0);
    json_int_t over_max = kw_get_int(gobj, jn_report, "over_max", 0, 0);
    BOOL truncated = kw_get_bool(gobj, jn_report, "truncated", 0, 0);
    if(corrupted > 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Corrupted jsons in the tranger",
            "corrupted",    "%" JSON_INTEGER_FORMAT, corrupted,
            NULL
        );
    }

    /*
     *  -1 is a fault: a corrupted json, or a walk that stopped short. What
     *  is held more than max_refcount times is the answer to the question
     *  asked, a 0: with max_refcount=1 a sound treedb answered -1
     */
    json_t *jn_comment;
    if(max_refcount > 0) {
        jn_comment = json_sprintf(
            "%s: check refcounts of tranger: %" JSON_INTEGER_FORMAT " corrupted, "
            "%" JSON_INTEGER_FORMAT " held more than %" JSON_INTEGER_FORMAT " times%s",
            gobj_yuno_role_plus_name(), corrupted, over_max, max_refcount,
            truncated? " (the walk stopped short: no memory left, see the log)" : ""
        );
    } else {
        jn_comment = json_sprintf(
            "%s: check refcounts of tranger: %" JSON_INTEGER_FORMAT " corrupted%s",
            gobj_yuno_role_plus_name(), corrupted,
            truncated? " (the walk stopped short: no memory left, see the log)" : ""
        );
    }
    return msg_iev_build_response(gobj,
        (corrupted > 0 || truncated)? -1 : 0,
        jn_comment,
        0,
        jn_report,  // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_topic(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "create";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    const char *pkey = kw_get_str(gobj, kw, "pkey", "", 0);
    const char *tkey = kw_get_str(gobj, kw, "tkey", "", 0);
    const char *system_flag_ = kw_get_str(gobj, kw, "system_flag", "", 0);
    json_t *jn_cols = json_object_get(kw, "jn_cols");
    json_t *jn_var = json_object_get(kw, "jn_var");

    json_t *refused = refuse_peer_new_topic(
        gobj, command_is_external(kw), topic_name, pkey, system_flag_, jn_cols, jn_var
    );
    if(refused) {
        return msg_iev_build_response(
            gobj,
            -1,
            refused,
            0,
            0,
            kw  // owned
        );
    }
    if(json_is_null(jn_cols)) {
        jn_cols = NULL;
    }
    if(json_is_null(jn_var)) {
        jn_var = NULL;
    }

    /*
     *  A topic that is not there is created by the master only (asked
     *  before the library: what the tranger IS), as add-record appends
     */
    char topic_dir[PATH_MAX];
    tranger2_topic_path(topic_dir, sizeof(topic_dir), priv->tranger, topic_name);  // name rule asked above
    if(!is_directory(topic_dir) && !gobj_read_bool_attr(gobj, "master")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: tranger '%s' is READ-ONLY, this yuno is not its master: "
                "create-topic of a new topic runs on the master",
                gobj_yuno_role_plus_name(), gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    system_flag2_t system_flag = tranger2_str2system_flag(system_flag_);

    json_t *topic = tranger2_create_topic( // WARNING returned json IS NOT YOURS, HACK IDEMPOTENT function
        priv->tranger,      // If topic exists then only needs (tranger, topic_name) parameters
        topic_name,
        pkey,
        tkey,
        NULL,
        system_flag,
        json_incref(jn_cols),    // owned
        json_incref(jn_var)      // owned
    );

    return msg_iev_build_response(gobj,
        topic?0:-1,
        topic?
            json_sprintf("%s: Topic created: '%s'", gobj_yuno_role_plus_name(), topic_name):
            json_sprintf("%s: cannot create topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
        0,
        topic? tranger2_topic_desc(priv->tranger, topic_name) : NULL,  // not the topic itself, see open-topic
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_open_topic(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_t *topic = tranger2_open_topic( // WARNING returned json IS NOT YOURS
        priv->tranger,      // If topic exists then only needs (tranger, topic_name) parameters
        topic_name,
        TRUE    // a topic that is there and does not open is no peer's fault: said
    );

    return msg_iev_build_response(gobj,
        topic?0:-1,
        topic?
            json_sprintf("%s: Topic opened: '%s'", gobj_yuno_role_plus_name(), topic_name):
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
        0,
        /*
         *  The description of the topic, what `desc` answers. Up to 7.33.0
         *  the answer was the topic the tranger works with (IS NOT YOURS):
         *  to a peer, its cache of every key and file, its open files, and
         *  its lists, feeds and iterators with their pointers and the ids
         *  other sessions gave them; to a C caller, a json to break it with.
         */
        topic? tranger2_topic_desc(priv->tranger, topic_name) : NULL,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_topic(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "delete";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*  KW_WILD_NUMBER: `force=1` arrives as an integer from the command line  */
    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);
    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_write_of_owned_topic(gobj, command_is_external(kw), "delete-topic", topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: '%s' is a topic of a treedb or a msg2db: it is written through it, "
                "not by delete-topic", gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The tranger refuses both with an ERROR: what the tranger IS (only the
     *  master deletes), and a topic marked system_topic
     */
    if(!gobj_read_bool_attr(gobj, "master")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: tranger '%s' is READ-ONLY, this yuno is not its master: "
                "delete-topic runs on the master",
                gobj_yuno_role_plus_name(), gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    if(json_boolean_value(json_object_get(topic, "system_topic"))) {
        log_refusal(gobj, command_is_external(kw),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "system topic, delete refused",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: '%s' is a system topic, it cannot be deleted",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    uint64_t topic_size = tranger2_topic_size(priv->tranger, topic_name);
    if(topic_size != 0) {
        if(!force) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: '%s' topic with records, you must force to delete",
                    gobj_yuno_role_plus_name(), topic_name),
                0,
                0,
                kw  // owned
            );
        }
    }
    if(!force && tranger2_topic_key_unreadable(priv->tranger, topic_name, "")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: '%s' topic with keys that could not be read (see the log), you must force to delete",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    int ret = tranger2_delete_topic(priv->tranger, topic_name);
    drop_handles_of_topic(gobj, topic_name);    // the topic was closed, deleted or not
    if(ret >= 0) {
        forget_compress_waiting(gobj, topic_name, "");
    }

    return msg_iev_build_response(gobj,
        ret,
        ret>=0?
            json_sprintf("%s: Topic deleted: '%s'", gobj_yuno_role_plus_name(), topic_name):
            json_sprintf("%s: cannot delete topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
        0,
        0,
        kw  // owned
    );
}
/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "delete";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    const char *key = kw_get_str(gobj, kw, "key", "", 0);
    if(empty_string(key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What key?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_write_of_owned_topic(gobj, command_is_external(kw), "delete-key", topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: '%s' is a topic of a treedb or a msg2db: it is written through it, "
                "not by delete-key", gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*  Only the master deletes: the tranger refuses it with an ERROR  */
    if(!gobj_read_bool_attr(gobj, "master")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: tranger '%s' is READ-ONLY, this yuno is not its master: "
                "delete-key runs on the master",
                gobj_yuno_role_plus_name(), gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  tranger2_delete_key() answers 0 for a key that was never there (it only
     *  logs, then drops it from the cache), so a bare call would report a
     *  delete that deleted nothing. Ask the disk who is there first.
     */
    json_t *jn_keys = tranger2_list_keys(priv->tranger, topic_name);
    BOOL exists = json_str_in_list(gobj, jn_keys, key, FALSE);
    JSON_DECREF(jn_keys)
    if(!exists) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Key not found in topic '%s': '%s'",
                gobj_yuno_role_plus_name(), topic_name, key),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Same guard as delete-topic: the delete is irrecoverable, so a key that
     *  still holds records takes an explicit force. The count travels in the
     *  refusal, which is what tells the operator what force would cost.
     */
    uint64_t records = tranger2_topic_key_size(priv->tranger, topic_name, key);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);
    if(records != 0 && !force) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Key '%s' of topic '%s' holds %lu records, you must force to delete",
                gobj_yuno_role_plus_name(),
                key,
                topic_name,
                (unsigned long)records
            ),
            0,
            0,
            kw  // owned
        );
    }
    if(!force && tranger2_topic_key_unreadable(priv->tranger, topic_name, key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Key '%s' of topic '%s' has files that could not be read (see the log), "
                "you must force to delete",
                gobj_yuno_role_plus_name(), key, topic_name),
            0,
            0,
            kw  // owned
        );
    }

    int ret = tranger2_delete_key(priv->tranger, topic_name, key);
    if(ret >= 0) {
        forget_compress_waiting(gobj, topic_name, key);
    }

    return msg_iev_build_response(gobj,
        ret,
        ret>=0?
            json_sprintf("%s: key '%s' deleted from topic '%s', %lu records",
                gobj_yuno_role_plus_name(),
                key,
                topic_name,
                (unsigned long)records
            ):
            json_sprintf("%s: cannot delete key '%s' of topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), key, topic_name),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Retention by hand: tranger2_delete_key_files() on one key, or on every
 *  key of the topic. With every key it runs them all in this call, and the
 *  yuno does nothing else meanwhile: about 1-2 ms per key purged on the
 *  slowest node measured (DESIGN-retention.md §6). An owner that purges on
 *  a timer does a slice of keys per tick instead.
 ***************************************************************************/
PRIVATE json_t *cmd_delete_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return purge_key_files_by_command(gobj, kw, src, FALSE);
}

/***************************************************************************
 *  The same, with tranger2_archive_key_files() into the archive_directory
 *  attribute: the directory is the configuration's, never the caller's,
 *  or a peer could have the files of the store linked wherever the yuno
 *  can write (a directory a web server serves).
 ***************************************************************************/
PRIVATE json_t *cmd_archive_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return purge_key_files_by_command(gobj, kw, src, TRUE);
}

/***************************************************************************
 *  The time of a parameter `before`: an integer in the unit of t of the topic,
 *  or a text (see purge_key_files_by_command()). 0 when it is no time, or
 *  one in the future.
 ***************************************************************************/
PRIVATE json_int_t time_in_the_past(json_t *jn_before, system_flag2_t system_flag)
{
    json_int_t before = 0;
    if(json_is_integer(jn_before)) {
        before = json_integer_value(jn_before);
    } else if(json_is_string(jn_before)) {
        if(tranger2_time_of_json_text(
                jn_before,
                (system_flag & sf_t_ms)? TRUE : FALSE,
                FALSE,
                &before,
                NULL) < 0) {
            return 0;
        }
    }
    json_int_t now = (system_flag & sf_t_ms)?
        (json_int_t)time_in_milliseconds() : (json_int_t)time_in_seconds();
    return (before <= 0 || before > now)? 0: before;
}

/***************************************************************************
 *  compress-key-files and expand-key-files: the work goes to the queue of the
 *  compression, and the answer does not wait for it. A topic of a treedb is
 *  taken too: no record changes.
 ***************************************************************************/
PRIVATE json_t *compress_by_command(hgobj gobj, json_t *kw, hgobj src, BOOL expand)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *command = expand? "expand-key-files": "compress-key-files";

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "write";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    BOOL peer = command_is_external(kw);
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *key = kw_get_str(gobj, kw, "key", "", 0);
    json_t *jn_before = json_object_get(kw, "before");
    json_t *topic = NULL;
    json_t *jn_refusal = NULL;
    json_int_t before = 0;

    if(!gobj_is_running(gobj)) {
        jn_refusal = json_sprintf("%s: tranger '%s' is stopped: %s works on a timer of it",
            gobj_yuno_role_plus_name(), gobj_name(gobj), command);
    } else if(empty_string(topic_name)) {
        jn_refusal = json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name());
    } else if(refuse_peer_topic_name(gobj, peer, topic_name)) {
        jn_refusal = json_sprintf("%s: Topic not found: '%.*s'",
            gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name);
    } else if(refuse_peer_key(gobj, peer, topic_name, key)) {
        jn_refusal = json_sprintf("%s: key '%.*s' is not one directory component",
            gobj_yuno_role_plus_name(), utf8_prefix_len(key, 64), key);
    } else if(!(topic = tranger2_topic(priv->tranger, topic_name))) {
        jn_refusal = json_sprintf("%s: cannot open topic '%s' (see the log)",
            gobj_yuno_role_plus_name(), topic_name);
    } else if(!gobj_read_bool_attr(gobj, "master")) {
        jn_refusal = json_sprintf("%s: tranger '%s' is READ-ONLY, this yuno is not its master: "
            "%s runs on the master", gobj_yuno_role_plus_name(), gobj_name(gobj), command);
    } else {
        system_flag2_t system_flag = (system_flag2_t)json_integer_value(
            json_object_get(topic, "system_flag")
        );
        const char *filename_mask = json_string_value(json_object_get(topic, "filename_mask"));
        if(empty_string(filename_mask)) {
            filename_mask = json_string_value(json_object_get(priv->tranger, "filename_mask"));
        }
        if(json_absent(jn_before) ||
                (json_is_string(jn_before) && empty_string(json_string_value(jn_before)))) {
            before = (system_flag & sf_t_ms)?
                (json_int_t)time_in_milliseconds(): (json_int_t)time_in_seconds();
        } else {
            before = time_in_the_past(jn_before, system_flag);
        }
        if(!tranger2_mask_sorts_as_time(filename_mask)) {
            log_refusal(gobj, peer,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "topic whose files do not sort as time, refused",
                "topic_name",   "%s", topic_name,
                "filename_mask","%s", filename_mask? filename_mask : "",
                NULL
            );
            jn_refusal = json_sprintf("%s: the files of topic '%s' do not sort as time (filename_mask '%s'): "
                "its old files cannot be told apart",
                gobj_yuno_role_plus_name(), topic_name, filename_mask? filename_mask : "");
        } else if(before <= 0) {
            log_refusal(gobj, peer,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "before that is no time in the past, refused",
                "topic_name",   "%s", topic_name,
                "before",       "%j", jn_before? jn_before : json_null(),
                NULL
            );
            jn_refusal = json_sprintf("%s: What before? A time in the past: an integer in the unit of t "
                "of topic '%s', or a date", gobj_yuno_role_plus_name(), topic_name);
        } else if(!empty_string(key) && !json_object_get(json_object_get(topic, "cache"), key)) {
            jn_refusal = json_sprintf("%s: Key not found in topic '%s': '%s'",
                gobj_yuno_role_plus_name(), topic_name, key);
        } else if(json_array_size(priv->compress_waiting) >= COMPRESS_MAX_WAITING) {
            jn_refusal = json_sprintf("%s: there are %d works of compression waiting: see compress-info",
                gobj_yuno_role_plus_name(), COMPRESS_MAX_WAITING);
        }
    }
    if(jn_refusal) {
        return msg_iev_build_response(gobj, -1, jn_refusal, 0, 0, kw);
    }

    json_array_append_new(priv->compress_waiting, json_pack("{s:s, s:s, s:I, s:i}",
        "topic_name", topic_name,
        "key", key,
        "before", before,
        "op", expand? TRANGER2_EXPAND: TRANGER2_COMPRESS
    ));
    if(!priv->compress_job) {
        start_compress_timer(gobj, COMPRESS_REST_MS);
    }
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s of topic '%s' started: follow it with compress-info",
            gobj_yuno_role_plus_name(), command, topic_name),
        0,
        0,
        kw  // owned
    );
}

PRIVATE json_t *cmd_compress_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return compress_by_command(gobj, kw, src, FALSE);
}

PRIVATE json_t *cmd_expand_key_files(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return compress_by_command(gobj, kw, src, TRUE);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_compress_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        json_pack("{s:O, s:O, s:o, s:I, s:O}",
            "compress_after_days", gobj_read_json_attr(gobj, "compress_after_days"),
            "not_open", priv->compress_not_open,
            "working", priv->compress_job?
                tranger2_compress_report(priv->compress_job): json_null(),
            "waiting", (json_int_t)json_array_size(priv->compress_waiting),
            "last", priv->compress_reports
        ),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_journal_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        json_pack("{s:s, s:I, s:I, s:o, s:O?}",
            "journal_directory", gobj_read_str_attr(gobj, "journal_directory"),
            "journal_period", (json_int_t)gobj_read_integer_attr(gobj, "journal_period"),
            "journal_max_bytes", (json_int_t)gobj_read_integer_attr(gobj, "journal_max_bytes"),
            "journal", priv->journal? tranger2_journal_report(priv->journal): json_null(),
            "last_failure", priv->journal_failure
        ),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_retention_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        json_pack("{s:O, s:O, s:s, s:O, s:O, s:o, s:I, s:O}",
            "keep_days", gobj_read_json_attr(gobj, "keep_days"),
            "keep_periods", gobj_read_json_attr(gobj, "keep_periods"),
            "archive_directory", gobj_read_str_attr(gobj, "archive_directory"),
            "not_open", priv->retention_not_open,
            "refused", priv->retention_refused,
            "working", priv->retention_work.jn_keys? retention_report(gobj): json_null(),
            "waiting", (json_int_t)json_array_size(priv->retention_waiting),
            "last", priv->retention_reports
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  What the three commands of the copies ask before: the permission, and for
 *  the ones that write a running master with a copy_directory.
 *  Return NULL, or the answer (kw is spent)
 ***************************************************************************/
PRIVATE json_t *refuse_copy_command(
    hgobj gobj,
    const char *command,
    const char *permission,
    BOOL writes,
    json_t *kw,
    hgobj src
)
{
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    if(!writes) {
        return NULL;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *jn_refusal = NULL;
    if(!gobj_is_running(gobj)) {
        jn_refusal = json_sprintf("%s: tranger '%s' is stopped: %s works on a timer of it",
            gobj_yuno_role_plus_name(), gobj_name(gobj), command);
    } else if(!priv->tranger) {
        // With no store, nothing says which copies are its own
        jn_refusal = json_sprintf("%s: the store of tranger '%s' is not open: see the log",
            gobj_yuno_role_plus_name(), gobj_name(gobj));
    } else if(!gobj_read_bool_attr(gobj, "master")) {
        jn_refusal = json_sprintf("%s: tranger '%s' is READ-ONLY, this yuno is not its master: "
            "%s runs on the master", gobj_yuno_role_plus_name(), gobj_name(gobj), command);
    } else if(empty_string(gobj_read_str_attr(gobj, "copy_directory"))) {
        jn_refusal = json_sprintf("%s: tranger '%s' has no copy_directory configured: "
            "set the attribute, an absolute path in the filesystem of the store and out of it",
            gobj_yuno_role_plus_name(), gobj_name(gobj));
    }
    return jn_refusal? msg_iev_build_response(gobj, -1, jn_refusal, 0, 0, kw): NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_copy_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_refused = refuse_copy_command(gobj, "copy-store", "write", TRUE, kw, src);
    if(jn_refused) {
        return jn_refused;
    }
    if(priv->copy_asked || (priv->copy_job && !priv->copy_cleans)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a copy of the store is on: follow it with list-copies",
                gobj_yuno_role_plus_name()),
            0, 0, kw
        );
    }
    if(priv->copy_job) {
        priv->copy_asked = TRUE;    // after the removal that is on
    } else if(open_copy_job(gobj, TRANGER2_COPY) < 0) {
        // Error already logged
        say_copy_try(gobj, "failed", gobj_log_last_message());
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), gobj_log_last_message()),
            0, 0, kw
        );
    }
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: copy of the store started: follow it with list-copies",
            gobj_yuno_role_plus_name()),
        0, 0, kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_copies(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_refused = refuse_copy_command(gobj, "list-copies", "read", FALSE, kw, src);
    if(jn_refused) {
        return jn_refused;
    }
    const char *copy_directory = gobj_read_str_attr(gobj, "copy_directory");
    json_int_t next = 0;
    if(priv->copy_at >= 0) {
        time_t now = time_in_seconds();
        next = (json_int_t)copy_time(gobj, now, 0);
        if(next <= (json_int_t)now) {
            next = (json_int_t)copy_time(gobj, now, 1);
        }
    }
    int of_others = 0;
    json_t *jn_copies = empty_string(copy_directory)? json_array(): own_copies(gobj, &of_others);
    return msg_iev_build_response(
        gobj,
        0,
        of_others? json_sprintf("%s: %d copies of another store are in copy_directory too: give each store its own",
            gobj_yuno_role_plus_name(), of_others): 0,
        0,
        json_pack("{s:o, s:o, s:O, s:s, s:I, s:s, s:I}",
            "copies", jn_copies,
            "working", priv->copy_job && !priv->copy_cleans?
                tranger2_copy_report(priv->copy_job): json_null(),
            "last", priv->copy_report? priv->copy_report: json_null(),
            "copy_directory", copy_directory,
            "copies_kept", (json_int_t)gobj_read_integer_attr(gobj, "copies_kept"),
            "copy_at", gobj_read_str_attr(gobj, "copy_at"),
            "next_t", next
        ),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_copy(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_refused = refuse_copy_command(gobj, "delete-copy", "delete", TRUE, kw, src);
    if(jn_refused) {
        return jn_refused;
    }
    const char *copy_id = kw_get_str(gobj, kw, "copy_id", "", 0);
    const char *copy_directory = gobj_read_str_attr(gobj, "copy_directory");
    const char *database = store_name(gobj);
    BOOL found = FALSE;
    int of_others = 0;
    int idx; json_t *jn_copy;
    json_t *jn_copies = own_copies(gobj, &of_others);
    json_array_foreach(jn_copies, idx, jn_copy) {
        if(strcmp(kw_get_str(gobj, jn_copy, "copy_id", "", 0), copy_id) == 0) {
            found = TRUE;
            break;
        }
    }
    JSON_DECREF(jn_copies)
    if(!found) {
        return msg_iev_build_response(gobj, -1,
            of_others > 0?
                json_sprintf("%s: Copy not found: '%.*s'. In copy_directory there are %d copies of another store too",
                    gobj_yuno_role_plus_name(), utf8_prefix_len(copy_id, 64), copy_id, of_others):
                json_sprintf("%s: Copy not found: '%.*s'",
                    gobj_yuno_role_plus_name(), utf8_prefix_len(copy_id, 64), copy_id),
            0, 0, kw
        );
    }
    if(tranger2_delete_copy(gobj, copy_directory, database, copy_id) < 0) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), gobj_log_last_message()),
            0, 0, kw
        );
    }
    if(priv->copy_job) {
        priv->clean_asked = TRUE;
    } else {
        open_copy_job(gobj, TRANGER2_COPY_CLEAN);   // Error already logged: the next copy removes its files
    }
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: copy '%s' deleted", gobj_yuno_role_plus_name(), copy_id),
        0, 0, kw
    );
}

/***************************************************************************
 *  delete-key-files and archive-key-files
 ***************************************************************************/
PRIVATE json_t *purge_key_files_by_command(hgobj gobj, json_t *kw, hgobj src, BOOL archive)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *command = archive? "archive-key-files" : "delete-key-files";

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "delete";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *archive_directory = NULL;
    if(archive) {
        archive_directory = gobj_read_str_attr(gobj, "archive_directory");
        if(empty_string(archive_directory)) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: tranger '%s' has no archive_directory configured: "
                    "archive-key-files keeps the files there", gobj_yuno_role_plus_name(), gobj_name(gobj)),
                0,
                0,
                kw  // owned
            );
        }
    }

    BOOL peer = command_is_external(kw);
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    const char *key = kw_get_str(gobj, kw, "key", "", 0);

    if(refuse_peer_topic_name(gobj, peer, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_key(gobj, peer, topic_name, key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: key '%.*s' is not one directory component",
                gobj_yuno_role_plus_name(), utf8_prefix_len(key, 64), key),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  Refused for EVERY caller, not only a peer: its keys are the nodes of
     *  the treedb, and a purge of every key took every node whose last
     *  record was older than the cut
     */
    const char *owner = schema_owner_or_mark(priv->tranger, topic_name);
    if(owner) {
        log_refusal(gobj, peer,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "purge of a topic of a treedb or a msg2db, refused",
            "topic_name",   "%s", topic_name,
            "owner",        "%s", owner,
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: '%s' is a topic of a %s: it is written through it, "
                "not by %s", gobj_yuno_role_plus_name(), topic_name, owner, command),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*  Only the master deletes: the tranger refuses it with an ERROR  */
    if(!gobj_read_bool_attr(gobj, "master")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: tranger '%s' is READ-ONLY, this yuno is not its master: "
                "%s runs on the master",
                gobj_yuno_role_plus_name(), gobj_name(gobj), command),
            0,
            0,
            kw  // owned
        );
    }

    const char *filename_mask = json_string_value(json_object_get(topic, "filename_mask"));
    if(empty_string(filename_mask)) {
        filename_mask = json_string_value(json_object_get(priv->tranger, "filename_mask"));
    }
    if(!tranger2_mask_sorts_as_time(filename_mask)) {
        log_refusal(gobj, peer,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "topic whose files do not sort as time, refused",
            "topic_name",   "%s", topic_name,
            "filename_mask","%s", filename_mask? filename_mask : "",
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the files of topic '%s' do not sort as time (filename_mask '%s'): "
                "its old files cannot be told apart",
                gobj_yuno_role_plus_name(), topic_name, filename_mask? filename_mask : ""),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  `before`: an integer in the topic's unit of t, or a text read as
     *  timeranger2 reads a time bound (tranger2_time_of_json_text()): the
     *  text of a JSON integer is that integer, another text a date. A text
     *  the parser leaves as text (it is no json) and written as a number,
     *  "007", "+5" or "1,5", was a date here (the 7th, the 5th, May 1), and
     *  the files before it were purged; so was "<a date>\u0000junk".
     */
    system_flag2_t system_flag = (system_flag2_t)json_integer_value(
        json_object_get(topic, "system_flag")
    );
    json_t *jn_before = json_object_get(kw, "before");
    json_int_t before = time_in_the_past(jn_before, system_flag);
    if(before <= 0) {
        log_refusal(gobj, peer,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "before that is no time in the past, refused",
            "topic_name",   "%s", topic_name,
            "before",       "%j", jn_before? jn_before : json_null(),
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What before? A time in the past: an integer in the unit of t "
                "of topic '%s', or a date", gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  One key, or every key of the topic
     */
    json_t *jn_keys;
    if(!empty_string(key)) {
        json_t *range = tranger2_topic_key_range(priv->tranger, topic_name, key);
        if(!range) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Key not found in topic '%s': '%s'",
                    gobj_yuno_role_plus_name(), topic_name, key),
                0,
                0,
                kw  // owned
            );
        }
        JSON_DECREF(range)
        jn_keys = json_pack("[s]", key);
    } else {
        jn_keys = tranger2_list_keys(priv->tranger, topic_name);
    }

    json_int_t rows = 0;
    json_int_t keys_purged = 0;
    json_int_t keys_failed = 0;
    int idx; json_t *jn_key;
    json_array_foreach(jn_keys, idx, jn_key) {
        json_int_t deleted = archive?
            tranger2_archive_key_files(
                priv->tranger, topic_name, json_string_value(jn_key), (uint64_t)before,
                archive_directory
            ) :
            tranger2_delete_key_files(
                priv->tranger, topic_name, json_string_value(jn_key), (uint64_t)before
            );
        if(deleted < 0) {
            keys_failed++;     // Error already logged
        } else if(deleted > 0) {
            rows += deleted;
            keys_purged++;
        }
    }
    json_int_t keys_seen = (json_int_t)json_array_size(jn_keys);
    JSON_DECREF(jn_keys)

    return msg_iev_build_response(gobj,
        keys_failed? -1 : 0,
        keys_failed?
            json_sprintf("%s: topic '%s': %ld rows %s from %ld keys of %ld, "
                "%ld keys failed (see the log)",
                gobj_yuno_role_plus_name(), topic_name, (long)rows,
                archive? "archived" : "deleted",
                (long)keys_purged, (long)keys_seen, (long)keys_failed):
            json_sprintf("%s: topic '%s': %ld rows %s from %ld keys of %ld",
                gobj_yuno_role_plus_name(), topic_name, (long)rows,
                archive? "archived" : "deleted",
                (long)keys_purged, (long)keys_seen),
        0,
        json_pack("{s:I, s:I, s:I, s:I}",
            "rows", rows,
            "keys_purged", keys_purged,
            "keys", keys_seen,
            "keys_failed", keys_failed
        ),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_topics(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "list";
    if(!user_may_in_topic(gobj, permission, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    BOOL expanded = kw_get_bool(gobj, kw, "expanded", 0, KW_WILD_NUMBER);

    json_t *topics = kw_get_dict(gobj, priv->tranger, "topics", 0, KW_REQUIRED);
    json_t *topic_list = json_array();

    const char *topic_name; json_t *topic;
    json_object_foreach(topics, topic_name, topic) {
        if(!json_is_object(topic)) {
            continue;
        }
        if(!expanded) {
            json_array_append_new(topic_list, json_string(topic_name));
            continue;
        }

        /*
         *  Expanded: the topic desc (topic_name, pkey, tkey, system_flag,
         *  topic_version). Above all system_flag, which says whether t/tm
         *  are seconds or milliseconds (sf_t_ms / sf_tm_ms).
         */
        json_t *desc = tranger2_topic_desc(priv->tranger, topic_name);
        if(!desc) {
            continue;   // Error already logged
        }
        json_array_append_new(topic_list, desc);
    }

    return msg_iev_build_response(gobj,
        topics?0:-1,
        topics?0:json_sprintf("%s: cannot list the topics (see the log)",
            gobj_yuno_role_plus_name()),
        0,
        topic_list,
        kw  // owned
    );
}

/***************************************************************************
 *  Return description (schema) of the topic
 ***************************************************************************/
PRIVATE json_t *cmd_desc(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    // By keys: a timeranger2 topic name may hold a '.', and kwid paths split at it
    json_t *cols_ = KWID_GET_BY_KEYS(gobj, priv->tranger, 0, "topics", topic_name, "cols");
    json_t *desc = cols_? kwid_new_dict(gobj, cols_, 0, "%s", "") : NULL;   // "" = cols_ itself

    return msg_iev_build_response(gobj,
        desc?0:-1,
        desc?0:json_sprintf("%s: cannot read the columns of topic '%s' (see the log)",
            gobj_yuno_role_plus_name(), topic_name),
        0,
        desc,
        kw  // owned
    );
}

/***************************************************************************
 *  The handles of `registry` that are alive and whose owner is (src, user):
 *  the owner refuse_foreign_handle() knows a handle by.
 ***************************************************************************/
PRIVATE int count_handles_of_owner(
    hgobj gobj,
    json_t *registry,
    BOOL iterators,
    hgobj src,
    const char *user
)
{
    int count = 0;
    const char *id; json_t *jn_entry;
    json_object_foreach(registry, id, jn_entry) {
        if((hgobj)(uintptr_t)kw_get_int(gobj, jn_entry, "src_gobj", 0, 0) != src) {
            continue;
        }
        if(strcmp(kw_get_str(gobj, jn_entry, "src_user", "", 0), user) != 0) {
            continue;
        }
        /*  One that went with its topic holds nothing: its entry is dropped
         *  at the next use of its id, or when its owner goes  */
        BOOL live = iterators?
            iterator_is_live(gobj, id) :
            (live_handle(gobj, registry, id)? TRUE : FALSE);
        if(live) {
            count++;
        }
    }
    return count;
}

/***************************************************************************
 *  The refusal of a peer's open (a live list, an iterator, a feed) when its
 *  owner already holds max_owner_handles handles (the answer, kw owned), or
 *  NULL when it may open one more. Asked before anything is opened. A
 *  WARNING: the handles are the peer's, and it is told how many it holds.
 *  C code of the yuno (no `__username__`) is not bounded.
 ***************************************************************************/
PRIVATE json_t *refuse_handle_over_maximum(
    hgobj gobj,
    const char *kind,
    const char *id,
    json_t *kw,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!command_is_external(kw)) {
        return NULL;
    }
    json_int_t max_handles = gobj_read_integer_attr(gobj, "max_owner_handles");
    if(max_handles <= 0) {
        return NULL;
    }
    const char *user = kw_get_str(gobj, kw, "__username__", "", 0);
    int held =
        count_handles_of_owner(gobj, priv->lists, FALSE, src, user) +
        count_handles_of_owner(gobj, priv->iterators, TRUE, src, user) +
        count_handles_of_owner(gobj, priv->rts, FALSE, src, user);
    if(held < max_handles) {
        return NULL;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "owner with max_owner_handles handles open, one more refused",
        "kind",         "%s", kind,
        "id",           "%s", id,
        "src",          "%s", src? gobj_short_name(src) : "",
        "user",         "%s", user,
        "held",         "%d", held,
        "max_owner_handles", "%lld", (long long)max_handles,
        NULL
    );
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: cannot open %s '%s': you hold %d handles open (lists, iterators and realtime feeds) and max_owner_handles is %lld: close one first (close-list, close-iterator, close-rt)",
            gobj_yuno_role_plus_name(), kind, id, held, (long long)max_handles),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  The refusal of a peer's open-list that matches more records than
 *  max_command_records (the answer, kw owned): a WARNING, the list is the
 *  peer's. Its read stopped one record past the maximum.
 ***************************************************************************/
PRIVATE json_t *refuse_list_too_long(
    hgobj gobj,
    const char *list_id,
    const char *topic_name,
    json_int_t max_records,
    json_t *kw  // owned
)
{
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "list of more records than max_command_records, refused",
        "topic_name",   "%s", topic_name,
        "list_id",      "%s", list_id,
        "max",          "%lld", (long long)max_records,
        NULL
    );
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: list '%s' matches more than max_command_records (%lld) records of topic '%s': narrow it (key, from_rowid/to_rowid, from_t/to_t), or page it with open-iterator and get-page",
            gobj_yuno_role_plus_name(), list_id, (long long)max_records, topic_name),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_open_list(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *list_id = kw_get_str(gobj, kw, "list_id", "", 0);
    /*  KW_WILD_NUMBER: booleans/integers arrive as strings when the command
     *  is forwarded (command-yuno/command-agent skip type coercion).  */
    BOOL return_data = kw_get_bool(gobj, kw, "return_data", 0, KW_WILD_NUMBER);

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);

    if(empty_string(list_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What list_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    if(kw_has_key(priv->lists, list_id) && !live_handle(gobj, priv->lists, list_id)) {
        json_object_del(priv->lists, list_id);  // went with its topic: the id is free
    }
    if(kw_has_key(priv->lists, list_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: List is already open: '%s'",
                gobj_yuno_role_plus_name(), list_id),
            0,
            0,
            kw  // owned
        );
    }

    if(!return_data) {
        /*  A live list stays open: one handle more of its owner  */
        json_t *refused = refuse_handle_over_maximum(gobj, "list", list_id, kw, src);
        if(refused) {
            return refused;
        }
    }

    BOOL  backward = kw_get_bool(gobj, kw, "backward", 0, KW_WILD_NUMBER);
    BOOL  only_md = kw_get_bool(gobj, kw, "only_md", 0, KW_WILD_NUMBER);
    int64_t from_rowid = (int64_t)kw_get_int(gobj, kw, "from_rowid", 0, KW_WILD_NUMBER);
    int64_t to_rowid = (int64_t)kw_get_int(gobj, kw, "to_rowid", 0, KW_WILD_NUMBER);
    uint32_t user_flag = (uint32_t)kw_get_int(gobj, kw, "user_flag", 0, KW_WILD_NUMBER);
    uint32_t not_user_flag = (uint32_t)kw_get_int(gobj, kw, "not_user_flag", 0, KW_WILD_NUMBER);
    uint32_t user_flag_mask_set = (uint32_t)kw_get_int(gobj, kw, "user_flag_mask_set", 0, KW_WILD_NUMBER);
    uint32_t user_flag_mask_notset = (uint32_t)kw_get_int(gobj, kw, "user_flag_mask_notset", 0, KW_WILD_NUMBER);
    const char *key = kw_get_str(gobj, kw, "key", 0, 0);
    const char *rkey = kw_get_str(gobj, kw, "rkey", 0, 0);
    const char *fields = kw_get_str(gobj, kw, "fields", 0, 0);

    if(refuse_peer_key(gobj, command_is_external(kw), topic_name, key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: key '%.*s' is not one directory component",
                gobj_yuno_role_plus_name(), utf8_prefix_len(key, 64), key),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A time bound is what timeranger2 takes: an integer (the topic's
     *  unit, negative from the last record), or a string read by
     *  tranger2_time_of_json_text() -- the text of a JSON integer is that
     *  number, another a date, and one that is neither is refused by the
     *  tranger, with a warning. They were DTP_STRING, and an integer
     *  from a kw was refused by the command parser.
     */
    static const char *time_bounds[] = {"from_t", "to_t", "from_tm", "to_tm", NULL};
    for(int i = 0; time_bounds[i]; i++) {
        json_t *jn_bound = json_object_get(kw, time_bounds[i]);
        if(!json_absent(jn_bound) && !json_is_string(jn_bound) && !json_is_integer(jn_bound)) {
            log_refusal(gobj, command_is_external(kw),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "time bound of a wrong type, refused",
                "topic_name",   "%s", topic_name,
                "bound",        "%s", time_bounds[i],
                NULL
            );
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: %s must be an integer or a date string",
                    gobj_yuno_role_plus_name(), time_bounds[i]),
                0,
                0,
                kw  // owned
            );
        }
    }

    json_t *match_cond = json_pack("{s:b, s:b}",
        "backward", backward,
        "only_md", only_md
    );
    if(command_is_external(kw)) {
        /*  A peer's rkey compiles to 1 KB in the live list too  */
        json_object_set_new(match_cond, "rkey_compiled_max", json_integer(RKEY_PEER_COMPILED_MAX));
    }
    /*
     *  A peer's list is bounded (max_command_records). The maximum goes in
     *  the match_cond, which every iterator of the load and the feed of a
     *  live list carry: load_record_callback() reads it there, as `fields`
     */
    json_int_t max_records = command_is_external(kw)?
        gobj_read_integer_attr(gobj, "max_command_records") : 0;
    if(max_records > 0) {
        json_object_set_new(match_cond, "max_records", json_integer(max_records));
    }
    if(from_rowid) {
        json_object_set_new(match_cond, "from_rowid", json_integer(from_rowid));
    }
    if(to_rowid) {
        json_object_set_new(match_cond, "to_rowid", json_integer(to_rowid));
    }
    if(user_flag) {
        json_object_set_new(match_cond, "user_flag", json_integer(user_flag));
    }
    if(not_user_flag) {
        json_object_set_new(match_cond, "not_user_flag", json_integer(not_user_flag));
    }
    if(user_flag_mask_set) {
        json_object_set_new(match_cond, "user_flag_mask_set", json_integer(user_flag_mask_set));
    }
    if(user_flag_mask_notset) {
        json_object_set_new(match_cond, "user_flag_mask_notset", json_integer(user_flag_mask_notset));
    }
    if(key) {
        json_object_set_new(match_cond, "key", json_string(key));
    }
    if(rkey) {
        json_object_set_new(match_cond, "rkey", json_string(rkey));
    }
    for(int i = 0; time_bounds[i]; i++) {
        json_t *jn_bound = json_object_get(kw, time_bounds[i]);
        if(!json_absent(jn_bound)) {
            json_object_set(match_cond, time_bounds[i], jn_bound);
        }
    }
    if(!empty_string(fields)) {
        json_object_set_new(
            match_cond,
            "fields",
            json_string(fields)
        );
    }

    if(return_data) {
        /*
         *  One-shot snapshot read: load the matching records per key with
         *  short-lived iterators, closed before returning — a remote client
         *  (e.g. a SPA) may never send close-list.
         */
        json_t *jn_data = json_array();
        json_t *jn_keys;
        if(!empty_string(key)) {
            jn_keys = json_pack("[s]", key);
        } else {
            if(empty_string(rkey)) {
                jn_keys = tranger2_list_keys(priv->tranger, topic_name);
            } else {
                /*
                 *  PCRE2, the same engine timeranger2 now matches rkey with
                 *  (and list-keys): one flavour of regex per parameter, or
                 *  the same rkey would mean two different things depending
                 *  on which half of open-list ran it. And the same limits
                 *  of cost (match_topic_keys()): up to 7.31.29 this copy of
                 *  the match had none.
                 */
                json_t *jn_comment = NULL;
                json_t *jn_matched = match_topic_keys(
                    gobj, command_is_external(kw), topic_name, rkey, &jn_comment
                );
                if(!jn_matched) {
                    // Error already logged
                    JSON_DECREF(jn_data)
                    JSON_DECREF(match_cond)
                    return msg_iev_build_response(
                        gobj,
                        -1,
                        jn_comment,
                        0,
                        0,
                        kw  // owned
                    );
                }
                jn_keys = json_array();
                int m_idx; json_t *jn_m;
                json_array_foreach(jn_matched, m_idx, jn_m) {
                    json_array_append(jn_keys, json_object_get(jn_m, "key"));
                }
                JSON_DECREF(jn_matched)
            }
        }

        char creator[NAME_MAX];
        oneshot_creator(gobj, creator, sizeof(creator));
        int idx; json_t *jn_key;
        json_array_foreach(jn_keys, idx, jn_key) {
            if(max_records > 0 && (json_int_t)json_array_size(jn_data) > max_records) {
                break;  // the callback stopped the load: no other key is opened
            }
            const char *key_ = json_string_value(jn_key);
            json_t *iterator = tranger2_open_iterator(
                priv->tranger,
                topic_name,
                key_,
                json_deep_copy(match_cond), // owned; one per key: a negative bound is resolved per key
                load_record_callback,       // collects into extra's `data`
                "",         // iterator id (defaults to the key)
                creator,
                NULL,       // data (the callback collects, applying fields/only_md)
                json_pack("{s:O}", "data", jn_data) // extra, owned
            );
            if(!iterator) {
                // Error already logged
                continue;
            }
            tranger2_close_iterator(priv->tranger, iterator);
        }
        JSON_DECREF(jn_keys)
        JSON_DECREF(match_cond)

        if(max_records > 0 && (json_int_t)json_array_size(jn_data) > max_records) {
            JSON_DECREF(jn_data)
            return refuse_list_too_long(gobj, list_id, topic_name, max_records, kw);
        }

        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: List loaded: '%s', %d records",
                gobj_yuno_role_plus_name(), list_id, (int)json_array_size(jn_data)),
            0,
            jn_data,
            kw  // owned
        );
    }

    /*
     *  Stateful list: collects the loaded records and the realtime appends
     *  in its `data` until close-list; appends are also published as
     *  EV_TRANGER_RECORD_ADDED (see load_record_callback).
     */
    /*
     *  `rkey` used to be refused here: the realtime paths did not honour it, so
     *  a live list would have loaded the matching keys from disk and then fed
     *  the caller the appends of EVERY key. timeranger2 applies it to both
     *  halves now (the disk load and rt_mem/rt_disk alike), so a live list can
     *  finally be opened on a SUBSET of the topic's keys.
     */
    json_object_set_new(
        match_cond,
        "load_record_callback",
        json_integer((json_int_t)(uintptr_t)load_record_callback)
    );
    char feed_id_bf[NAME_MAX + 1];
    const char *feed_id = feed_id_of_command(
        gobj, kw, topic_name, list_id, feed_id_bf, sizeof(feed_id_bf)
    );
    if(!feed_id) {
        // Error already logged
        JSON_DECREF(match_cond)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: list_id too long: with the prefix of this service it is longer than %d bytes",
                gobj_yuno_role_plus_name(), NAME_MAX),
            0,
            0,
            kw  // owned
        );
    }
    json_t *extra = json_pack("{s:s, s:s, s:o, s:I}",
        "id", list_id,
        "rt_id", list_id,   // the `rt_id` of its pushes: the id its opener gave
        "data", json_array(),
        "gobj", (json_int_t)(uintptr_t)gobj
    );
    /*
     *  The cause of a refusal goes to the peer, who cannot read the log:
     *  timeranger2 says it in the last message (a bad rkey, a load out of
     *  time).
     */
    gobj_log_set_last_message("%s", "");
    json_t *list = tranger2_open_list(
        priv->tranger,
        topic_name,
        match_cond,     // owned
        extra,          // owned
        feed_id,        // rt_id
        !gobj_read_bool_attr(gobj, "master"),   // non-master follows appends via disk
        gobj_name(gobj) // creator
    );
    if(!list) {
        const char *cause = gobj_log_last_message();
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open list '%s' on topic '%s': %s",
                gobj_yuno_role_plus_name(), list_id, topic_name,
                empty_string(cause)? "see the log" : cause),
            0,
            0,
            kw  // owned
        );
    }
    if(max_records > 0 &&
            (json_int_t)json_array_size(json_object_get(list, "data")) > max_records) {
        /*
         *  The history of a peer's list is bounded as its one-shot read is:
         *  the callback stopped the load one record past the maximum
         */
        tranger2_close_list(priv->tranger, list);   // an error is logged
        return refuse_list_too_long(gobj, list_id, topic_name, max_records, kw);
    }
    register_handle(priv->lists, list_id, topic_name, list);
    json_object_set_new(
        json_object_get(priv->lists, list_id),
        "handle_id",
        json_string(feed_id)
    );
    json_object_set_new(
        json_object_get(priv->lists, list_id),
        "src_gobj",
        json_integer((json_int_t)(uintptr_t)src)
    );
    stamp_owner_user(gobj, json_object_get(priv->lists, list_id), kw);
    watch_owner(gobj, src);

    /*
     *  The keys its rkey could not judge are not in the list: said when it
     *  opens too, as get-list-data says it (up to 7.31.29 a key out of its
     *  time was not in the list, with nothing said)
     */
    size_t unjudged = json_array_size(json_object_get(list, "rkey_unjudged_keys"));
    return msg_iev_build_response(
        gobj,
        0,
        unjudged > 0?
            json_sprintf("%s: List opened: '%s', %d keys not judged: its rkey could not judge them (too costly)",
                gobj_yuno_role_plus_name(), list_id, (int)unjudged) :
            json_sprintf("%s: List opened: '%s'", gobj_yuno_role_plus_name(), list_id),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_close_list(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(
        gobj, permission, topic_of_handle(priv->lists, kw_get_str(gobj, kw, "list_id", "", 0)), kw, src
    )) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *list_id = kw_get_str(gobj, kw, "list_id", "", 0);

    if(empty_string(list_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What list_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_ptr = json_object_get(priv->lists, list_id);
    if(!jn_ptr) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: List not found: '%s'", gobj_yuno_role_plus_name(), list_id),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refusal = refuse_foreign_handle(gobj, jn_ptr, "list", list_id, kw, src);
    if(refusal) {
        return refusal;
    }
    json_t *list = live_handle(gobj, priv->lists, list_id);
    json_object_del(priv->lists, list_id);
    if(!list) {
        /*  Its topic was closed: the tranger closed the list with it.  */
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: list was already closed with its topic: '%s'",
                gobj_yuno_role_plus_name(), list_id),
            0,
            0,
            kw  // owned
        );
    }

    int result = tranger2_close_list(priv->tranger, list);

    return msg_iev_build_response(
        gobj,
        result,
        result>=0?
            json_sprintf("%s: List closed: '%s'", gobj_yuno_role_plus_name(), list_id):
            json_sprintf("%s: cannot close list '%s' (see the log)",
                gobj_yuno_role_plus_name(), list_id),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Append a record to a topic: tranger2_append_record(). Permission
 *  `write`, MASTER-ONLY (asked before the library: what the tranger IS). The record carries the topic's pkey (and its tkey,
 *  when the topic has one); `__t__` 0 is now, `user_flag` 0 by default.
 *
 *  Forwarded by command-yuno the parameters arrive as strings, with no
 *  type coercion: the numbers are read with KW_WILD_NUMBER, and a record
 *  that arrives as a string is parsed.
 *
 *  It was a stub of the v7 port, documented as working, that answered -1
 *  "Pending to review" and logged an ERROR with a stack.
 ***************************************************************************/
PRIVATE json_t *cmd_add_record(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "write";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(!gobj_read_bool_attr(gobj, "master")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: tranger '%s' is READ-ONLY, this yuno is not its master: "
                "add-record runs on the master",
                gobj_yuno_role_plus_name(), gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A topic that is not there is the caller's mistake: asked of the disk
     *  first (tranger2_topic() logs a miss). One that is there and cannot be
     *  opened is logged by the open.
     */
    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_write_of_owned_topic(gobj, command_is_external(kw), "add-record", topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: '%s' is a topic of a treedb or a msg2db: it is written through it, "
                "not by add-record", gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(!tranger2_topic(priv->tranger, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_record = kw_get_dict_value(gobj, kw, "record", 0, 0);
    json_t *record = NULL;  // yours
    const char *not_a_record = "the record is not a json object";
    BOOL said = FALSE;
    if(json_is_string(jn_record)) {
        const char *s = json_string_value(jn_record);
        if(json_string_length(jn_record) != strlen(s)) {
            /*  Its json text, parsed up to the NUL  */
            not_a_record = "the json text of the record holds a NUL";
        } else {
            /*
             *  Json text of a peer: its "gbuffer" keys (a binary field
             *  name) are dropped, as of every json of a peer
             */
            record = anystring2json_from_peer(gobj, s, strlen(s), src);
            if(!record) {
                not_a_record = "the json text of the record is not json";
                said = TRUE;    // a WARNING of anystring2json_from_peer()
            }
        }
    } else if(jn_record) {
        record = json_incref(jn_record);
    }
    if(!json_is_object(record)) {
        /*  A peer's data: it answered -1 with no log  */
        if(!said || !command_is_external(kw)) {
            log_refusal(gobj, command_is_external(kw),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "record of a wrong shape, refused",
                "why",          "%s", not_a_record,
                "topic_name",   "%s", topic_name,
                NULL
            );
        }
        JSON_DECREF(record)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What record? It must be a dict with the pkey of topic '%s'",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_int_t __t__ = (json_int_t)kw_get_int(gobj, kw, "__t__", 0, KW_WILD_NUMBER);
    uint16_t user_flag = (uint16_t)kw_get_int(gobj, kw, "user_flag", 0, KW_WILD_NUMBER);

    const char *why = refuse_peer_record(gobj, command_is_external(kw), topic_name, record, __t__);
    if(why) {
        JSON_DECREF(record)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: record refused by topic '%s': %s",
                gobj_yuno_role_plus_name(), topic_name, why),
            0,
            0,
            kw  // owned
        );
    }

    md2_record_ex_t md_record = {0};
    int ret = tranger2_append_record(
        priv->tranger,
        topic_name,
        (uint64_t)__t__,    // 0: now
        user_flag,
        &md_record,
        record      // owned
    );
    if(ret < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot add the record to topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: record added to topic '%s', rowid %lu",
            gobj_yuno_role_plus_name(), topic_name, (unsigned long)md_record.g_rowid),
        0,
        json_pack("{s:s, s:I, s:I, s:I}",
            "topic_name", topic_name,
            "rowid", (json_int_t)md_record.g_rowid,   // the rowid of the key, as get-page counts
            "t", (json_int_t)md_record.__t__,
            "tm", (json_int_t)md_record.__tm__
        ),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_get_list_data(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(
        gobj, permission, topic_of_handle(priv->lists, kw_get_str(gobj, kw, "list_id", "", 0)), kw, src
    )) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *list_id = kw_get_str(gobj, kw, "list_id", "", 0);

    if(empty_string(list_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What list_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_ptr = json_object_get(priv->lists, list_id);
    if(!jn_ptr) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: List not found: '%s'", gobj_yuno_role_plus_name(), list_id),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refusal = refuse_foreign_handle(gobj, jn_ptr, "list", list_id, kw, src);
    if(refusal) {
        return refusal;
    }
    json_t *list = live_handle(gobj, priv->lists, list_id);
    if(!list) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: list was already closed with its topic: '%s'",
                gobj_yuno_role_plus_name(), list_id),
            0,
            0,
            kw  // owned
        );
    }

    if(json_object_get(list, "data_dropped")) {
        /*  Said with a WARNING when it happened (load_record_callback())  */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: list '%s' keeps no records: its appends took it past max_command_records (%d). Its appends are still published; read the records with open-iterator and get-page",
                gobj_yuno_role_plus_name(), list_id,
                (int)json_integer_value(
                    json_object_get(json_object_get(list, "match_cond"), "max_records"))),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The keys its rkey could not judge (too costly) are not in it: said
     *  in the answer, not only in the log (timeranger2's rkey_unjudged())
     */
    json_t *jn_comment = NULL;
    size_t unjudged = json_array_size(json_object_get(list, "rkey_unjudged_keys"));
    if(unjudged > 0) {
        jn_comment = json_sprintf("%s: %d keys not in the list: its rkey could not judge them (too costly)",
            gobj_yuno_role_plus_name(), (int)unjudged);
    }

    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        json_incref(kw_get_list(gobj, list, "data", 0, KW_REQUIRED)),
        kw  // owned
    );
}

/***************************************************************************
 *  List the keys of a topic with their record counts.
 ***************************************************************************/
/***************************************************************************
 *  Sort a [{key, records}] list in place, by key or by record count.
 *
 *  Sorting HERE is what lets the page be the right page: a client that only
 *  receives 50 of 100.000 keys cannot sort what it was not given. And that
 *  same cardinality is why this is qsort over a plain pointer array, not an
 *  insertion sort over the json array: the sort runs INSIDE the event loop,
 *  and O(n²) with a jansson refcount round-trip per swap stalls the yuno
 *  for the very topics this command was paginated for. Ties on the record
 *  count break by key, so equal counts page deterministically.
 *
 *  Returns -1 if it could NOT sort. The caller must then refuse the command:
 *  an unsorted list paged as if it were sorted is a WRONG page (`from`/`limit`
 *  cut it at positions that mean nothing), and a client has no way to tell —
 *  it asked for order, and the answer says it got it.
 ***************************************************************************/
PRIVATE int cmp_rows_by_key(const void *a, const void *b)
{
    const char *ka = json_string_value(json_object_get(*(json_t * const *)a, "key"));
    const char *kb = json_string_value(json_object_get(*(json_t * const *)b, "key"));
    return strcmp(ka?ka:"", kb?kb:"");
}

PRIVATE int cmp_rows_by_records(const void *a, const void *b)
{
    json_int_t ra = json_integer_value(json_object_get(*(json_t * const *)a, "records"));
    json_int_t rb = json_integer_value(json_object_get(*(json_t * const *)b, "records"));
    if(ra != rb) {
        return (ra < rb)? -1 : 1;
    }
    return cmp_rows_by_key(a, b);
}

PRIVATE int sort_keys(json_t *jn_list, BOOL by_records, BOOL desc)
{
    size_t size = json_array_size(jn_list);
    if(size < 2) {
        return 0;
    }

    json_t **rows = gbmem_malloc(size * sizeof(json_t *));
    if(!rows) {
        return -1;     // Error already logged
    }
    for(size_t i = 0; i < size; i++) {
        rows[i] = json_incref(json_array_get(jn_list, i));
    }

    qsort(rows, size, sizeof(json_t *), by_records? cmp_rows_by_records : cmp_rows_by_key);

    json_array_clear(jn_list);
    for(size_t i = 0; i < size; i++) {
        json_t *row = desc? rows[size - 1 - i] : rows[i];
        json_array_append_new(jn_list, row);    // transfers the incref above
    }
    gbmem_free(rows);

    return 0;
}

/***************************************************************************
 *  Judge `key`: 1 it matches, PCRE2_ERROR_NOMATCH it does not, another < 0
 *  not judged (a pcre2 error, a limit, or RKEY_OUT_OF_TIME). The judgement
 *  of timeranger2 (rkey_judge() there, with the measures): first with
 *  RKEY_FIRST_LIMIT frames a position, no clock; when that is hit, position
 *  by position (anchored), with RKEY_MATCH_LIMIT frames a position, the
 *  clock asked before each: RKEY_KEY_BUDGET_US from there, and
 *  `total_deadline`. A startline pattern only at the start and after a \n.
 ***************************************************************************/
PRIVATE int rkey_judge(
    pcre2_code *re,
    pcre2_match_data *match_data,
    pcre2_match_context *match_context,
    BOOL anchored,              // the pattern matches at the start only
    BOOL startline,             // only at the start or after a \n
    const char *key,
    uint64_t total_deadline     // msectimer, 0 none
)
{
    size_t len = strlen(key);
    pcre2_set_match_limit(match_context, RKEY_FIRST_LIMIT);
    int ret = pcre2_match(re, (PCRE2_SPTR)key, len, 0, 0, match_data, match_context);
    if(ret != PCRE2_ERROR_MATCHLIMIT) {
        return (ret >= 0)? 1 : ret;     // a match, no match, or not judged
    }

    uint64_t key_deadline = start_usectimer(RKEY_KEY_BUDGET_US);
    pcre2_set_match_limit(match_context, RKEY_MATCH_LIMIT);
    for(size_t pos = 0; pos <= len; pos++) {
        if(startline && pos > 0 && key[pos-1] != '\n') {
            continue;
        }
        if(test_usectimer(key_deadline) || (total_deadline && test_msectimer(total_deadline))) {
            ret = RKEY_OUT_OF_TIME;
            break;
        }
        ret = pcre2_match(re, (PCRE2_SPTR)key, len, pos, PCRE2_ANCHORED, match_data, match_context);
        if(ret >= 0) {
            ret = 1;
            break;
        }
        if(ret != PCRE2_ERROR_NOMATCH || anchored) {
            break;
        }
    }
    pcre2_set_match_limit(match_context, RKEY_FIRST_LIMIT);
    return ret;
}

/***************************************************************************
 *  A form of a pattern rkey_judge() would answer differently from one
 *  search: (*COMMIT) and (*SKIP) act across start positions, \G is true at
 *  every start, (*NOTEMPTY_ATSTART) locks out an empty match at every
 *  start. Looked for in the text, wherever it is written. The same as
 *  timeranger2's rkey_refused_form(). NULL: none.
 ***************************************************************************/
PRIVATE const char *rkey_refused_form(const char *rkey)
{
    static const struct {
        const char *text;   // (*COMMIT:NAME) and (*SKIP:NAME) too
        const char *said;
    } verbs[] = {
        {"(*COMMIT",            "(*COMMIT)"},
        {"(*SKIP",              "(*SKIP)"},
        {"(*NOTEMPTY_ATSTART)", "(*NOTEMPTY_ATSTART)"},
        {0, 0}
    };
    for(int i = 0; verbs[i].text; i++) {
        if(strstr(rkey, verbs[i].text)) {
            return verbs[i].said;
        }
    }
    for(const char *p = rkey; *p; p++) {
        if(*p == '\\') {
            p++;    // an escape takes the next byte, \c the next two
            if(*p == 'G') {
                return "\\G";
            }
            if(*p == 'c' && p[1]) {
                p++;
            }
            if(!*p) {
                break;
            }
        }
    }
    return NULL;
}

PRIVATE void *rkey_gbmem_malloc(PCRE2_SIZE size, void *data)
{
    return gbmem_malloc(size);
}

PRIVATE void rkey_gbmem_free(void *ptr, void *data)
{
    gbmem_free(ptr);
}

/***************************************************************************
 *  The keys of a topic that `rkey` matches (every key when it is empty), as
 *  a [{key, records}] list in the order the tranger lists them.
 *
 *  A topic can hold a hundred thousand keys, and until now the answer was
 *  ALWAYS every one of them: a client that only wanted the keys of one
 *  device had to be handed the lot and filter them itself. `rkey` filters
 *  HERE. list-keys pages the result; open-iterator concatenates the keys it
 *  names into one multi-key iterator.
 *
 *  PCRE2 and not POSIX regcomp(): every yuno already links libpcre2-8
 *  (tools/cmake/project.cmake) and gobj-c already speaks it
 *  (json_replace_vars.c), and this is the one place in the read path that
 *  runs the SAME pattern against up to a hundred thousand subjects — the
 *  case its JIT exists for. The pattern is compiled and JIT-compiled ONCE,
 *  outside the loop. (A JIT that is not there is not an error: pcre2_match
 *  falls back to the interpreter on its own.)
 *
 *  The rkey is a peer's, so its cost is bounded: its compilation by a
 *  compile context (RKEY_PATTERN_MAX, RKEY_COMPILED_MAX), each key by
 *  rkey_judge() (frames a position, and RKEY_KEY_BUDGET_US asked before
 *  each position when it goes position by position), and the whole walk by
 *  RKEY_MATCH_BUDGET_MS, asked before every key and every position. A limit
 *  reached, or anything else the pattern causes, refuses the request with a
 *  WARNING: an answer that skipped keys it could not judge would be a wrong
 *  answer. Up to 7.31.29 pcre2's defaults applied (ten million steps a
 *  key), and a pattern such as ^(a+)+$ held the yuno for minutes over the
 *  keys of a topic. The memory of pcre2 goes through gbmem (a general
 *  context), so the memory audit sees it.
 *
 *  Returns NULL on a bad regex, a limit reached or no memory, with the
 *  reason for the client in *jn_comment (owned by the caller). The failure
 *  is logged here.
 ***************************************************************************/
PRIVATE json_t *match_topic_keys(
    hgobj gobj,
    BOOL peer,      // the rkey is a peer's: a bad one is a WARNING (log_refusal())
    const char *topic_name,
    const char *rkey,
    json_t **jn_comment
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    pcre2_general_context *general = NULL;
    pcre2_code *re = NULL;
    pcre2_match_data *match_data = NULL;
    pcre2_match_context *match_context = NULL;
    BOOL anchored = FALSE;
    BOOL startline = FALSE;
    if(!empty_string(rkey)) {
        const char *form = rkey_refused_form(rkey);
        if(form) {
            log_refusal(gobj, peer,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad rkey regex",
                "rkey",         "%.256s", rkey,
                "error",        "%s", form,
                NULL
            );
            *jn_comment = json_sprintf("%s: Bad rkey regex '%.256s': %s is refused in an rkey",
                gobj_yuno_role_plus_name(), rkey, form);
            return NULL;
        }
        general = pcre2_general_context_create(rkey_gbmem_malloc, rkey_gbmem_free, NULL);
        pcre2_compile_context *compile_context = general?
            pcre2_compile_context_create(general) : NULL;
        if(!compile_context) {
            if(general) {
                pcre2_general_context_free(general);
            }
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "pcre2 contexts not created",
                NULL
            );
            *jn_comment = json_sprintf("%s: No memory for the rkey matcher", gobj_yuno_role_plus_name());
            return NULL;
        }
        pcre2_set_max_pattern_length(compile_context, RKEY_PATTERN_MAX);
        pcre2_set_max_pattern_compiled_length(compile_context,
            peer? RKEY_PEER_COMPILED_MAX : RKEY_COMPILED_MAX);
        pcre2_set_compile_extra_options(compile_context, PCRE2_EXTRA_NEVER_CALLOUT);
        pcre2_set_newline(compile_context, PCRE2_NEWLINE_LF);

        /*
         *  As bytes (PCRE2_NEVER_UTF: a key that is not UTF-8 is never an
         *  error, and `.` is a byte), with no Unicode properties
         *  (PCRE2_NEVER_UCP), no \C and no callout, and LF the only newline
         *  (a pattern that sets another one is refused below)
         */
        int errornumber = 0;
        PCRE2_SIZE erroroffset = 0;
        re = pcre2_compile(
            (PCRE2_SPTR)rkey, PCRE2_ZERO_TERMINATED,
            PCRE2_NEVER_UTF|PCRE2_NEVER_UCP|PCRE2_NEVER_BACKSLASH_C,
            &errornumber, &erroroffset, compile_context
        );
        pcre2_compile_context_free(compile_context);
        if(!re) {
            PCRE2_UCHAR err[256];
            pcre2_get_error_message(errornumber, err, sizeof(err));
            log_refusal(gobj, peer,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad rkey regex",
                "rkey",         "%.256s", rkey,
                "offset",       "%d", (int)erroroffset,
                "error",        "%s", (char *)err,
                NULL
            );
            *jn_comment = json_sprintf("%s: Bad rkey regex '%.256s' at %d: %s",
                gobj_yuno_role_plus_name(), rkey, (int)erroroffset, (char *)err);
            pcre2_general_context_free(general);
            return NULL;
        }
        uint32_t newline = 0;
        uint32_t all_options = 0;
        uint32_t first_code_type = 0;
        pcre2_pattern_info(re, PCRE2_INFO_NEWLINE, &newline);
        pcre2_pattern_info(re, PCRE2_INFO_ALLOPTIONS, &all_options);
        pcre2_pattern_info(re, PCRE2_INFO_FIRSTCODETYPE, &first_code_type);
        anchored = (all_options & PCRE2_ANCHORED)? TRUE : FALSE;
        startline = (first_code_type == 2)? TRUE : FALSE;
        if(newline != PCRE2_NEWLINE_LF) {
            log_refusal(gobj, peer,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad rkey regex",
                "rkey",         "%.256s", rkey,
                "error",        "%s", "a newline other than LF",
                NULL
            );
            *jn_comment = json_sprintf("%s: Bad rkey regex '%.256s': a newline other than LF",
                gobj_yuno_role_plus_name(), rkey);
            pcre2_code_free(re);
            pcre2_general_context_free(general);
            return NULL;
        }
        pcre2_jit_compile(re, PCRE2_JIT_COMPLETE);

        match_data = pcre2_match_data_create_from_pattern(re, general);
        match_context = pcre2_match_context_create(general);
        if(!match_data || !match_context) {
            if(match_data) {
                pcre2_match_data_free(match_data);
            }
            if(match_context) {
                pcre2_match_context_free(match_context);
            }
            pcre2_code_free(re);
            pcre2_general_context_free(general);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "pcre2_match_data_create_from_pattern() FAILED",
                NULL
            );
            *jn_comment = json_sprintf("%s: No memory for the rkey matcher", gobj_yuno_role_plus_name());
            return NULL;
        }
        pcre2_set_match_limit(match_context, RKEY_FIRST_LIMIT);
        pcre2_set_depth_limit(match_context, RKEY_DEPTH_LIMIT);
        pcre2_set_heap_limit(match_context, RKEY_HEAP_LIMIT_KB);
    }

    /*
     *  Every MATCHING key with its record count. The count is a cache lookup,
     *  so it is cheap enough to do for the whole matching set — which is what
     *  lets `order=records` sort by it and `total_rows` be exact. The key's
     *  time span is NOT: it copies the cache totals into a fresh dict, so it
     *  is built only for the keys that actually travel (the page).
     */
    json_t *jn_keys = tranger2_list_keys(priv->tranger, topic_name);
    json_t *jn_matched = json_array();
    uint64_t budget = re? start_msectimer(RKEY_MATCH_BUDGET_MS) : 0;
    const char *limit_reached = NULL;
    PCRE2_UCHAR pattern_err[256] = "";
    int match_error = 0;
    int idx; json_t *jn_key;
    json_array_foreach(jn_keys, idx, jn_key) {
        const char *key = json_string_value(jn_key);
        if(!key) {
            key = "";
        }
        if(re) {
            if(test_msectimer(budget)) {    // every key: a match may cost a few ms
                limit_reached = "the time of the whole match (RKEY_MATCH_BUDGET_MS)";
                break;
            }
            int m = rkey_judge(re, match_data, match_context, anchored, startline, key, budget);
            if(m > 0) {
                // a match
            } else if(m == PCRE2_ERROR_NOMATCH) {
                continue;
            } else if(m == RKEY_OUT_OF_TIME) {
                limit_reached = "the time of one key (RKEY_KEY_BUDGET_US) or of the whole match";
                break;
            } else if(m == PCRE2_ERROR_MATCHLIMIT || m == PCRE2_ERROR_DEPTHLIMIT ||
                    m == PCRE2_ERROR_HEAPLIMIT || m == PCRE2_ERROR_JIT_STACKLIMIT) {
                limit_reached = "a limit of one match (frames, depth or memory)";
                break;
            } else if(m == PCRE2_ERROR_NOMEMORY || m == PCRE2_ERROR_INTERNAL) {
                match_error = m;    // ours: the key was not judged
                limit_reached = "an error of the regex engine";
                break;
            } else {
                /*
                 *  What else the peer's pattern caused (a recursion loop,
                 *  -52; a \K a lookaround sets past the end, -75): "too
                 *  costly", a WARNING. Up to 7.31.29 the key was left out
                 *  as if it did not match.
                 */
                pcre2_get_error_message(m, pattern_err, sizeof(pattern_err));
                limit_reached = (const char *)pattern_err;
                break;
            }
        }
        json_array_append_new(jn_matched, json_pack("{s:s, s:I}",
            "key", key,
            "records", (json_int_t)tranger2_topic_key_size(priv->tranger, topic_name, key)
        ));
    }
    JSON_DECREF(jn_keys)
    if(re) {
        pcre2_match_context_free(match_context);
        pcre2_match_data_free(match_data);
        pcre2_code_free(re);
        pcre2_general_context_free(general);
    }

    if(match_error) {
        PCRE2_UCHAR err[256];
        pcre2_get_error_message(match_error, err, sizeof(err));
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "pcre2_match() FAILED, a key not judged: refused",
            "topic_name",   "%s", topic_name,
            "rkey",         "%.256s", rkey,
            "error",        "%s", (char *)err,
            NULL
        );
        *jn_comment = json_sprintf("%s: rkey regex could not be matched: %s",
            gobj_yuno_role_plus_name(), (char *)err);
        JSON_DECREF(jn_matched)
        return NULL;
    }
    if(limit_reached) {
        log_refusal(gobj, peer,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "rkey regex too costly, refused",
            "topic_name",   "%s", topic_name,
            "rkey",         "%.256s", rkey,
            "limit",        "%s", limit_reached,
            NULL
        );
        *jn_comment = json_sprintf("%s: rkey regex too costly: it reached %s",
            gobj_yuno_role_plus_name(), limit_reached);
        JSON_DECREF(jn_matched)
        return NULL;
    }

    return jn_matched;
}

/***************************************************************************
 *  The key's time span in a row of list-keys, straight from the cache
 *  totals (`range`, tranger2_topic_key_range(), NULL: unknown): it lets a
 *  client bound a time picker to what the key really holds without
 *  reading a single record. Both axes (t: persistence, tm: message) in
 *  the topic's own unit, 0 when unknown (a key with no cache totals yet).
 *  A key whose old files were deleted (delete-key-files) says how many
 *  rows went: its g_rowids start after them. A key never purged has no
 *  `purged`.
 ***************************************************************************/
PRIVATE void set_key_range(hgobj gobj, json_t *jn_row, json_t *range)
{
    static const char *range_keys[] = {"fr_t", "to_t", "fr_tm", "to_tm", NULL};
    for(int i = 0; range_keys[i] != NULL; i++) {
        json_int_t v = range? (json_int_t)kw_get_int(gobj, range, range_keys[i], 0, 0) : 0;
        json_object_set_new(jn_row, range_keys[i], json_integer(v));
    }
    json_int_t purged = range? kw_get_int(gobj, range, "purged", 0, 0) : 0;
    if(purged > 0) {
        json_object_set_new(jn_row, "purged", json_integer(purged));
    }
}

/***************************************************************************
 *  A key of list-keys' `key` as the command parser hands it: a text, or
 *  what a text read as json became, an integer (`key=861234567890123`)
 *  or a boolean, as its text again (a JSON integer's text is its decimal
 *  digits). NULL for anything else: a null, a real (its text is lost:
 *  1.50 is 1.5), a dict, a list.
 ***************************************************************************/
PRIVATE json_t *exact_key_text(json_t *jn)
{
    if(json_is_string(jn)) {
        return json_incref(jn);
    }
    if(json_is_integer(jn)) {
        return json_sprintf("%"JSON_INTEGER_FORMAT, json_integer_value(jn));
    }
    if(json_is_boolean(jn)) {
        return json_string(json_is_true(jn)? "true" : "false");
    }
    return NULL;
}

/***************************************************************************
 *  The keys of `jn_exact` (a list of strings, checked by the caller) that
 *  the topic has, as match_topic_keys() answers them: [{key, records}], in
 *  the order asked, each key once. No regex: a key is looked up as a KEY,
 *  once: its totals give the records and the time span of the page.
 ***************************************************************************/
PRIVATE json_t *exact_topic_keys(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_exact    // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_found = json_array();
    json_t *seen = json_object();
    size_t idx; json_t *jn_key;
    json_array_foreach(jn_exact, idx, jn_key) {
        const char *key = json_string_value(jn_key);
        if(empty_string(key) || json_object_get(seen, key)) {
            continue;
        }
        json_object_set_new(seen, key, json_true());
        json_t *range = tranger2_topic_key_range(priv->tranger, topic_name, key);
        if(!range) {
            continue;   // not in the topic
        }
        json_t *jn_row = json_pack("{s:s, s:I}",
            "key", key,
            "records", (json_int_t)kw_get_int(gobj, range, "rows", 0, 0)
        );
        set_key_range(gobj, jn_row, range);
        JSON_DECREF(range)
        json_array_append_new(jn_found, jn_row);
    }
    JSON_DECREF(seen)
    return jn_found;
}

PRIVATE json_t *cmd_list_keys(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    const char *rkey = kw_get_str(gobj, kw, "rkey", "", 0);
    const char *order = kw_get_str(gobj, kw, "order", "", 0);
    BOOL desc = kw_get_bool(gobj, kw, "desc", 0, KW_WILD_NUMBER);
    json_int_t from = (json_int_t)kw_get_int(gobj, kw, "from", 0, KW_WILD_NUMBER);
    json_int_t limit = (json_int_t)kw_get_int(gobj, kw, "limit", 0, KW_WILD_NUMBER);

    /*
     *  `key`: the exact keys asked (a GUI that restores what it showed),
     *  looked up as keys, no regex. One key or a list of them; an empty
     *  text is no `key`. The parser reads the text of this DTP_JSON as
     *  json, on a command line and in a kw: a key that reads as an
     *  integer or a boolean comes as one, and is turned into its text
     *  again (exact_key_text()). A null is refused: it is no key, and
     *  "no key" is every key of the topic.
     */
    json_t *jn_exact = NULL;    // owned
    const char *refused = NULL;
    json_t *jn_key_param = json_object_get(kw, "key");
    if(json_is_array(jn_key_param)) {
        if(json_array_size(jn_key_param) > KEYS_EXACT_MAX) {
            refused = "too many keys in key (KEYS_EXACT_MAX, 10000)";
        } else {
            jn_exact = json_array();
            size_t idx; json_t *jn_k;
            json_array_foreach(jn_key_param, idx, jn_k) {
                json_t *jn_text = exact_key_text(jn_k);
                if(!jn_text) {
                    refused = json_is_real(jn_k)?
                        "a key that reads as a number with decimals is written in quotes: [\"1.5\"]" :
                        "key must be a key or a list of keys";
                    break;
                }
                json_array_append_new(jn_exact, jn_text);
            }
        }
    } else if(jn_key_param && json_is_null(jn_key_param)) {
        refused = "key=null is no key: give a key, or no key for every key";
    } else if(jn_key_param) {
        json_t *jn_text = exact_key_text(jn_key_param);
        if(!jn_text) {
            refused = json_is_real(jn_key_param)?
                "a key that reads as a number with decimals is written in quotes: key='\"1.5\"'" :
                "key must be a key or a list of keys";
        } else if(json_string_length(jn_text) > 0) {
            jn_exact = json_pack("[o]", jn_text);
        } else {
            JSON_DECREF(jn_text)
        }
    }
    if(jn_exact && !refused) {
        if(!empty_string(rkey)) {
            refused = "key and rkey together: ask with one of them";
        } else {
            size_t idx; json_t *jn_k;
            json_array_foreach(jn_exact, idx, jn_k) {
                if(strlen(json_string_value(jn_k)) != json_string_length(jn_k)) {
                    refused = "a key with a NUL in it";
                    break;
                }
            }
        }
    }
    if(refused) {
        log_refusal(gobj, command_is_external(kw),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "list-keys: key refused",
            "topic_name",   "%s", topic_name,
            "error",        "%s", refused,
            "keys",         "%d", (int)json_array_size(jn_key_param),
            NULL
        );
        JSON_DECREF(jn_exact)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), refused),
            0,
            0,
            kw  // owned
        );
    }

    if(!empty_string(order) && strcmp(order, "key")!=0 && strcmp(order, "records")!=0) {
        JSON_DECREF(jn_exact)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Unknown order: '%s' (key|records)",
                gobj_yuno_role_plus_name(), order),
            0,
            0,
            kw  // owned
        );
    }
    if(from < 1) {
        from = 1;
    }
    if(limit < 0) {
        limit = 0;
    }

    json_t *jn_comment = NULL;
    json_t *jn_matched = NULL;
    if(jn_exact) {
        jn_matched = exact_topic_keys(gobj, topic_name, jn_exact);
        JSON_DECREF(jn_exact)
    } else {
        jn_matched = match_topic_keys(gobj, command_is_external(kw), topic_name, rkey, &jn_comment);
    }
    if(!jn_matched) {
        return msg_iev_build_response(
            gobj,
            -1,
            jn_comment,     // Error already logged
            0,
            0,
            kw  // owned
        );
    }

    int sorted = 0;
    if(!empty_string(order)) {
        sorted = sort_keys(jn_matched, strcmp(order, "records")==0, desc);
    } else if(desc) {
        sorted = sort_keys(jn_matched, FALSE, TRUE);
    }
    if(sorted < 0) {
        JSON_DECREF(jn_matched)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot sort the keys of topic '%s', no memory",
                gobj_yuno_role_plus_name(),
                topic_name
            ),
            0,
            0,
            kw  // owned
        );
    }

    json_int_t total_rows = (json_int_t)json_array_size(jn_matched);
    json_int_t first = limit > 0 ? from : 1;
    json_int_t last = (limit > 0 && limit <= total_rows - from)? (from + limit - 1) : total_rows;

    json_t *jn_data = json_array();
    for(json_int_t i = first; i <= last && i <= total_rows; i++) {
        json_t *jn_row = json_incref(json_array_get(jn_matched, (size_t)(i-1)));
        if(!jn_row) {
            continue;   // Cannot happen (i is bounded by total_rows), be safe
        }

        if(!json_object_get(jn_row, "fr_t")) {   // exact_topic_keys() set it
            const char *key = kw_get_str(gobj, jn_row, "key", "", 0);
            json_t *range = tranger2_topic_key_range(priv->tranger, topic_name, key);
            set_key_range(gobj, jn_row, range);
            JSON_DECREF(range)
        }

        json_array_append_new(jn_data, jn_row);
    }
    JSON_DECREF(jn_matched)

    /*
     *  With no `limit` the answer is the plain list it has always been — every
     *  client written before this keeps working. Asking for a PAGE gets the
     *  same envelope get-page uses, so a client pages keys exactly as it pages
     *  records.
     */
    json_t *jn_result = jn_data;
    if(limit > 0) {
        json_int_t pages = total_rows / limit + (total_rows % limit? 1:0);
        if(pages < 1) {
            pages = 1;
        }
        jn_result = json_pack("{s:I, s:I, s:o}",
            "total_rows", total_rows,
            "pages", pages,
            "data", jn_data
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_result,
        kw  // owned
    );
}

/***************************************************************************
 *  open-iterator with `rkey`: one iterator per matching key, laid end to end
 *  in key order — the order tr2list prints a topic in. There is no global
 *  order across keys in a tranger (a rowid counts inside ONE key), and a
 *  client that wants another one sorts the page it holds.
 *
 *  Each part is an ordinary one-key iterator with the same match_cond, so a
 *  filter bounds every key alike (absolute rowid bounds moved with the
 *  numbering of a replica, see open_part()). Its row count is taken at open, and it is
 *  what get-page cuts the concatenation with for a FILTERED part; an
 *  unfiltered one is counted live at every page (part_rows).
 *  Registered like a one-key iterator, with `parts` in place of `ptr`.
 *  Takes ownership of match_cond and of kw.
 ***************************************************************************/
PRIVATE json_t *open_multi_key_iterator(
    hgobj gobj,
    const char *topic_name,
    const char *rkey,
    const char *iterator_id,
    json_t *match_cond,     // owned
    json_t *kw,             // owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_comment = NULL;
    json_t *jn_keys = match_topic_keys(gobj, command_is_external(kw), topic_name, rkey, &jn_comment);
    if(!jn_keys || sort_keys(jn_keys, FALSE, FALSE) < 0) {
        JSON_DECREF(jn_keys)
        JSON_DECREF(match_cond)
        return msg_iev_build_response(
            gobj,
            -1,
            jn_comment? jn_comment : json_sprintf("%s: cannot sort the keys of topic '%s', no memory",
                gobj_yuno_role_plus_name(), topic_name),   // Error already logged
            0,
            0,
            kw  // owned
        );
    }

    json_t *parts = json_array();
    json_int_t total_rows = 0;
    int idx; json_t *jn_key;
    json_array_foreach(jn_keys, idx, jn_key) {
        const char *key = kw_get_str(gobj, jn_key, "key", "", 0);
        json_t *jn_part_id = json_sprintf("%s^%s", iterator_id, key);
        char creator[NAME_MAX];
        parts_creator(gobj, creator, sizeof(creator));
        json_t *iterator = tranger2_open_iterator(
            priv->tranger,
            topic_name,
            key,
            json_deep_copy(match_cond), // owned
            NULL,               // index only, get-page reads lazily
            json_string_value(jn_part_id),
            creator,
            NULL,               // data
            json_pack("{s:I}",  // extra, owned
                "src_gobj", (json_int_t)(uintptr_t)src
            )
        );
        JSON_DECREF(jn_part_id)
        if(!iterator) {
            /*  The parts counted so far are closed already  */
            JSON_DECREF(parts)
            JSON_DECREF(jn_keys)
            JSON_DECREF(match_cond)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: cannot open iterator '%s' on key '%s' of topic '%s' (see the log)",
                    gobj_yuno_role_plus_name(), iterator_id, key, topic_name),
                0,
                0,
                kw  // owned
            );
        }
        /*
         *  Counted and CLOSED: a part is opened again only while a page
         *  reads it (get_multi_key_page). Held for the life of the card, one
         *  iterator per key cost keys x files of memory -- 1000 keys with 60
         *  daily files, +147 MB for one whole-topic card, which the treedb
         *  GUI reopened on every visit.
         */
        json_int_t rows = (json_int_t)tranger2_iterator_size(iterator);
        BOOL indexed = json_object_get(iterator, "index")? TRUE : FALSE;
        tranger2_close_iterator(priv->tranger, iterator);
        total_rows += rows;
        json_array_append_new(parts, json_pack("{s:s, s:I, s:b, s:I, s:I}",
            "key", key,
            "rows", rows,
            "indexed", indexed,
            "base", key_purged(gobj, topic_name, key),  // where its positions count from
            "renumbered", key_range_int(gobj, topic_name, key, "renumbered")
        ));
    }
    JSON_DECREF(jn_keys)

    /*
     *  The keys watch (see mark_deleted_key_of_keys_watch): fed to nobody,
     *  it is the handle the library tells of a deleted key.
     */
    json_t *jn_watch_id = json_sprintf("%s^__keys__", iterator_id);
    char watch_creator[NAME_MAX];
    keys_watch_creator(gobj, watch_creator, sizeof(watch_creator));
    json_t *watch = tranger2_open_rt_mem(
        priv->tranger,
        topic_name,
        "",                 // every key
        json_pack("{s:b}", "only_md", 1),   // match_cond, owned
        ignore_record_callback,
        json_string_value(jn_watch_id),
        watch_creator,
        json_pack("{s:I}",  // extra, owned
            "src_gobj", (json_int_t)(uintptr_t)src
        )
    );
    if(!watch) {
        JSON_DECREF(jn_watch_id)
        JSON_DECREF(parts)
        JSON_DECREF(match_cond)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open the keys watch of iterator '%s' on topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), iterator_id, topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *watched_keys = json_object();
    json_array_foreach(parts, idx, jn_key) {
        json_object_set_new(watched_keys, kw_get_str(gobj, jn_key, "key", "", 0), json_true());
    }
    json_object_set_new(watch, "watched_keys", watched_keys);
    tranger2_set_rt_key_deleted_callback(watch, mark_deleted_key_of_keys_watch, gobj);

    json_object_set_new(priv->iterators, iterator_id, json_pack("{s:s, s:I, s:I, s:o, s:o, s:b, s:o}",
        "topic_name", topic_name,
        "src_gobj", (json_int_t)(uintptr_t)src,
        "epoch", topic_epoch(gobj, topic_name),
        "parts", parts,
        "match_cond", match_cond,   // owned
        "backward", kw_get_bool(gobj, kw, "backward", 0, KW_WILD_NUMBER),
        "keys_watch", jn_watch_id   // owned
    ));
    stamp_owner_user(gobj, json_object_get(priv->iterators, iterator_id), kw);
    watch_owner(gobj, src);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Iterator opened: '%s', %d keys",
            gobj_yuno_role_plus_name(), iterator_id, (int)json_array_size(parts)),
        0,
        json_pack("{s:s, s:I, s:I}",
            "iterator_id", iterator_id,
            "total_rows", total_rows,
            "keys", (json_int_t)json_array_size(parts)
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  Open a stateful per-key iterator for cursor pagination. It builds only
 *  the key's row index (no upfront record load, no realtime feed); the
 *  records are read lazily by get-page. Registered until close-iterator or
 *  mt_destroy.
 ***************************************************************************/
PRIVATE json_t *cmd_open_iterator(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *key = kw_get_str(gobj, kw, "key", "", 0);
    const char *rkey = kw_get_str(gobj, kw, "rkey", "", 0);
    const char *iterator_id = kw_get_str(gobj, kw, "iterator_id", "", 0);
    /*  KW_WILD_NUMBER: booleans arrive as strings when forwarded.  */
    BOOL backward = kw_get_bool(gobj, kw, "backward", 0, KW_WILD_NUMBER);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(key) && empty_string(rkey)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What key? (key, or rkey for several)",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(!empty_string(key) && !empty_string(rkey)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: key or rkey, not both", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_key(gobj, command_is_external(kw), topic_name, key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: key '%.*s' is not one directory component",
                gobj_yuno_role_plus_name(), utf8_prefix_len(key, 64), key),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(iterator_id)) {
        iterator_id = empty_string(key)? rkey : key;
    }
    if(kw_has_key(priv->iterators, iterator_id) && !iterator_is_live(gobj, iterator_id)) {
        close_registered_iterator(gobj, iterator_id);   // went with its topic: the id is free
    }
    if(kw_has_key(priv->iterators, iterator_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Iterator is already open: '%s'",
                gobj_yuno_role_plus_name(), iterator_id),
            0,
            0,
            kw  // owned
        );
    }

    json_t *refused = refuse_handle_over_maximum(gobj, "iterator", iterator_id, kw, src);
    if(refused) {
        return refused;
    }

    /*
     *  Base match_cond + the optional metadata conditions actually
     *  supplied (0/empty = unset). Every key here is honored per RECORD:
     *  a filtered iterator builds its row index at open, so total_rows,
     *  `pages` and the pages themselves count only matching records, and
     *  get-page's from_rowid is a position among them (not a global rowid).
     *  (Record-FIELD filters are not indexable this way — those stay
     *  client-side in the SPA.)
     */
    json_t *match_cond = json_pack("{s:b}", "backward", backward);
    static const char *cond_keys[] = {
        "from_t", "to_t", "from_tm", "to_tm",
        "from_rowid", "to_rowid",
        "user_flag", "not_user_flag",
        "user_flag_mask_set", "user_flag_mask_notset",
        NULL
    };
    for(int i = 0; cond_keys[i] != NULL; i++) {
        json_int_t v = (json_int_t)kw_get_int(gobj, kw, cond_keys[i], 0, KW_WILD_NUMBER);
        if(v != 0) {
            json_object_set_new(match_cond, cond_keys[i], json_integer(v));
        }
    }

    if(!empty_string(rkey)) {
        return open_multi_key_iterator(
            gobj, topic_name, rkey, iterator_id, match_cond, kw, src
        );
    }

    json_t *iterator = tranger2_open_iterator(
        priv->tranger,
        topic_name,
        key,
        match_cond,         // owned
        NULL,               // no load_record_callback: index only, get-page reads lazily
        iterator_id,
        gobj_name(gobj),    // creator
        NULL,               // data
        json_pack("{s:I}",  // extra, owned: the OWNER, see cmd_open_rt
            "src_gobj", (json_int_t)(uintptr_t)src
        )
    );
    if(!iterator) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open iterator '%s' on key '%s' of topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), iterator_id, key, topic_name),
            0,
            0,
            kw  // owned
        );
    }
    tranger2_set_rt_key_deleted_callback(iterator, mark_iterator_of_deleted_key, gobj);
    register_handle(priv->iterators, iterator_id, topic_name, iterator);
    json_object_set_new(
        json_object_get(priv->iterators, iterator_id),
        "src_gobj",
        json_integer((json_int_t)(uintptr_t)src)
    );
    stamp_owner_user(gobj, json_object_get(priv->iterators, iterator_id), kw);
    json_object_set_new(
        json_object_get(priv->iterators, iterator_id),
        "backward",
        json_boolean(backward)
    );
    watch_owner(gobj, src);

    json_int_t total_rows = (json_int_t)tranger2_iterator_size(iterator);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Iterator opened: '%s'",
            gobj_yuno_role_plus_name(), iterator_id),
        0,
        json_pack("{s:s, s:I}",
            "iterator_id", iterator_id,
            "total_rows", total_rows
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  Get a page of records from an open iterator. Returns
 *  {total_rows, pages, data} as computed by tranger2_iterator_get_page().
 ***************************************************************************/
PRIVATE json_t *cmd_get_page(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(
        gobj, permission, topic_of_handle(priv->iterators, kw_get_str(gobj, kw, "iterator_id", "", 0)), kw, src
    )) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *iterator_id = kw_get_str(gobj, kw, "iterator_id", "", 0);
    if(empty_string(iterator_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What iterator_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_ptr = json_object_get(priv->iterators, iterator_id);
    if(!jn_ptr) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Iterator not found: '%s'",
                gobj_yuno_role_plus_name(), iterator_id),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refusal = refuse_foreign_handle(gobj, jn_ptr, "iterator", iterator_id, kw, src);
    if(refusal) {
        return refusal;
    }
    if(!iterator_is_live(gobj, iterator_id)) {
        close_registered_iterator(gobj, iterator_id);   // the id is free again
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: iterator was already closed with its topic: '%s'",
                gobj_yuno_role_plus_name(), iterator_id),
            0,
            0,
            kw  // owned
        );
    }

    const char *deleted_key = deleted_key_of_iterator(gobj, iterator_id);
    if(deleted_key) {
        json_t *comment = json_sprintf(
            "%s: iterator '%s' closed, its key '%s' was deleted: open it again",
            gobj_yuno_role_plus_name(), iterator_id, deleted_key
        );
        close_registered_iterator(gobj, iterator_id);   // Errors already logged
        return msg_iev_build_response(
            gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }
    const char *purged_key = purged_key_of_iterator(gobj, iterator_id);
    if(purged_key) {
        json_t *comment = json_sprintf(
            "%s: iterator '%s' closed, old rows of its key '%s' were purged since it opened: open it again",
            gobj_yuno_role_plus_name(), iterator_id, purged_key
        );
        close_registered_iterator(gobj, iterator_id);   // Errors already logged
        return msg_iev_build_response(
            gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }

    json_int_t from_rowid = (json_int_t)kw_get_int(gobj, kw, "from_rowid", 1, KW_WILD_NUMBER);
    json_int_t limit = (json_int_t)kw_get_int(gobj, kw, "limit", 100, KW_WILD_NUMBER);
    /*
     *  A peer's page is bounded (max_command_records), before anything is
     *  counted or read. Refused, not cut: a client that computes its next
     *  from_rowid with the limit it asked would skip the rows not sent.
     */
    json_int_t max_records = command_is_external(kw)?
        gobj_read_integer_attr(gobj, "max_command_records") : 0;
    if(max_records > 0 && limit > max_records) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "page of more records than max_command_records, refused",
            "iterator_id",  "%s", iterator_id,
            "limit",        "%lld", (long long)limit,
            "max",          "%lld", (long long)max_records,
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: limit %lld is above max_command_records (%lld): ask for pages of at most that many records",
                gobj_yuno_role_plus_name(), (long long)limit, (long long)max_records),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  The direction of the pages is get-page's; one not given here is the
     *  one the iterator was OPENED with. `open-iterator backward=1` did
     *  nothing, and a client that set it only there read page 1 oldest
     *  first.
     */
    BOOL backward = kw_has_key(kw, "backward")?
        kw_get_bool(gobj, kw, "backward", 0, KW_WILD_NUMBER) :
        kw_get_bool(gobj, jn_ptr, "backward", 0, 0);

    json_t *page;
    json_t *parts = json_object_get(jn_ptr, "parts");
    if(parts) {
        const char *purged_key_now = NULL;
        page = get_multi_key_page(
            gobj,
            iterator_id,
            jn_ptr,
            parts,
            from_rowid,
            limit>0?limit:0,
            backward,
            &purged_key_now
        );
        if(!page && purged_key_now) {
            json_t *comment = json_sprintf(
                "%s: iterator '%s' closed, old rows of its key '%s' were purged since it opened: open it again",
                gobj_yuno_role_plus_name(), iterator_id, purged_key_now
            );
            close_registered_iterator(gobj, iterator_id);   // Errors already logged
            return msg_iev_build_response(
                gobj,
                -1,
                comment,
                0,
                0,
                kw  // owned
            );
        }
    } else {
        page = get_single_key_page(
            gobj,
            live_handle(gobj, priv->iterators, iterator_id),
            from_rowid,
            limit>0?limit:0,
            backward
        );
    }
    if(page && mask_hidden_cols_of_page(
            gobj, kw_get_str(gobj, jn_ptr, "topic_name", "", 0), page) < 0) {
        // Error already logged
        JSON_DECREF(page)
    }
    if(!page) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot read a page of iterator '%s' (see the log)",
                gobj_yuno_role_plus_name(), iterator_id),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        page,
        kw  // owned
    );
}

/***************************************************************************
 *  Close an iterator opened with open-iterator.
 ***************************************************************************/
PRIVATE json_t *cmd_close_iterator(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(
        gobj, permission, topic_of_handle(priv->iterators, kw_get_str(gobj, kw, "iterator_id", "", 0)), kw, src
    )) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *iterator_id = kw_get_str(gobj, kw, "iterator_id", "", 0);
    if(empty_string(iterator_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What iterator_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_ptr = json_object_get(priv->iterators, iterator_id);
    if(!jn_ptr) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: Iterator not found: '%s'",
                gobj_yuno_role_plus_name(), iterator_id),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refusal = refuse_foreign_handle(gobj, jn_ptr, "iterator", iterator_id, kw, src);
    if(refusal) {
        return refusal;
    }
    if(!iterator_is_live(gobj, iterator_id)) {
        json_object_del(priv->iterators, iterator_id);
        /*  Its topic was closed: the tranger closed the iterator with it.  */
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: iterator was already closed with its topic: '%s'",
                gobj_yuno_role_plus_name(), iterator_id),
            0,
            0,
            kw  // owned
        );
    }

    int result = close_registered_iterator(gobj, iterator_id);

    return msg_iev_build_response(
        gobj,
        result,
        result>=0?
            json_sprintf("%s: Iterator closed: '%s'",
                gobj_yuno_role_plus_name(), iterator_id):
            json_sprintf("%s: cannot close iterator '%s' (see the log)",
                gobj_yuno_role_plus_name(), iterator_id),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Open a realtime feed on a topic key (no history load): each NEW append
 *  is streamed to subscribers as EV_TRANGER_RECORD_ADDED. rt-by-memory on
 *  the master (fires on tranger2_append_record), rt-by-disk on a reader
 *  (fires on the inotify watcher). Registered until close-rt or mt_destroy.
 ***************************************************************************/
PRIVATE json_t *cmd_open_rt(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(gobj, permission, kw_get_str(gobj, kw, "topic_name", "", 0), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *rt_id = kw_get_str(gobj, kw, "rt_id", "", 0);
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *key = kw_get_str(gobj, kw, "key", "", 0);

    if(empty_string(rt_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What rt_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  A replica names a directory after the id of an rt_disk feed, and a
     *  name longer than a directory entry can be is a feed that never
     *  delivers. It answered "opened" all the same. Refused here for the
     *  master's rt_mem too: one rule for the id, whichever side opens it.
     */
    if(strlen(rt_id) > NAME_MAX) {
        log_refusal(gobj, command_is_external(kw),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "rt_id too long",
            "topic_name",   "%s", topic_name,
            "length",       "%d", (int)strlen(rt_id),
            "max",          "%d", NAME_MAX,
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: rt_id longer than %d bytes",
                gobj_yuno_role_plus_name(), NAME_MAX),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, command_is_external(kw), topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_key(gobj, command_is_external(kw), topic_name, key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: key '%.*s' is not one directory component",
                gobj_yuno_role_plus_name(), utf8_prefix_len(key, 64), key),
            0,
            0,
            kw  // owned
        );
    }
    if(kw_has_key(priv->rts, rt_id) && !live_handle(gobj, priv->rts, rt_id)) {
        json_object_del(priv->rts, rt_id);  // went with its topic: the id is free
    }
    if(kw_has_key(priv->rts, rt_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Realtime feed is already open: '%s'",
                gobj_yuno_role_plus_name(), rt_id),
            0,
            0,
            kw  // owned
        );
    }

    json_t *refused = refuse_handle_over_maximum(gobj, "realtime feed", rt_id, kw, src);
    if(refused) {
        return refused;
    }

    char feed_id_bf[NAME_MAX + 1];
    const char *feed_id = feed_id_of_command(
        gobj, kw, topic_name, rt_id, feed_id_bf, sizeof(feed_id_bf)
    );
    if(!feed_id) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: rt_id too long: with the prefix of this service it is longer than %d bytes",
                gobj_yuno_role_plus_name(), NAME_MAX),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  master writes -> rt by memory (fires on append);
     *  non-master reads -> rt by disk (fires on the master's disk mirror).
     */
    /*
     *  Stamp the OWNER (the gobj that asked for the feed) into the rt.
     *  A remote client that dies without close-rt (browser reload, dropped
     *  websocket) would otherwise leave its feed open forever, and each
     *  surviving feed re-publishes every append: N zombie feeds = N copies
     *  of the same record for everybody. mt_subscription_deleted() closes
     *  the feeds of a subscriber that is gone. The pointer is only ever
     *  COMPARED, never dereferenced.
     */
    json_t *rt;
    if(gobj_read_bool_attr(gobj, "master")) {
        rt = tranger2_open_rt_mem(
            priv->tranger,
            topic_name,
            key,                // empty = all keys, else only this key
            json_object(),      // match_cond, owned
            publish_rt_callback,
            feed_id,
            gobj_name(gobj),    // creator
            json_pack("{s:I, s:s}", // extra, owned
                "src_gobj", (json_int_t)(uintptr_t)src,
                "rt_id", rt_id  // the `rt_id` of its pushes: the id its opener gave
            )
        );
    } else {
        rt = tranger2_open_rt_disk(
            priv->tranger,
            topic_name,
            key,                // empty = all keys, else only this key
            json_object(),      // match_cond, owned
            publish_rt_callback,
            feed_id,            // rt_id REQUIRED for rt_disk
            gobj_name(gobj),    // creator
            json_pack("{s:I, s:s}", // extra, owned
                "src_gobj", (json_int_t)(uintptr_t)src,
                "rt_id", rt_id  // the `rt_id` of its pushes: the id its opener gave
            )
        );
    }
    if(!rt) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot open realtime feed '%s' on topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), rt_id, topic_name),
            0,
            0,
            kw  // owned
        );
    }
    register_handle(priv->rts, rt_id, topic_name, rt);
    json_object_set_new(
        json_object_get(priv->rts, rt_id),
        "handle_id",
        json_string(feed_id)
    );
    json_object_set_new(
        json_object_get(priv->rts, rt_id),
        "src_gobj",
        json_integer((json_int_t)(uintptr_t)src)
    );
    stamp_owner_user(gobj, json_object_get(priv->rts, rt_id), kw);
    watch_owner(gobj, src);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Realtime feed opened: '%s'",
            gobj_yuno_role_plus_name(), rt_id),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Close a realtime feed opened with open-rt.
 ***************************************************************************/
PRIVATE json_t *cmd_close_rt(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in_topic(
        gobj, permission, topic_of_handle(priv->rts, kw_get_str(gobj, kw, "rt_id", "", 0)), kw, src
    )) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *rt_id = kw_get_str(gobj, kw, "rt_id", "", 0);
    if(empty_string(rt_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What rt_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_ptr = json_object_get(priv->rts, rt_id);
    if(!jn_ptr) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: Realtime feed not found: '%s'",
                gobj_yuno_role_plus_name(), rt_id),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refusal = refuse_foreign_handle(gobj, jn_ptr, "realtime feed", rt_id, kw, src);
    if(refusal) {
        return refusal;
    }
    json_t *rt = live_handle(gobj, priv->rts, rt_id);
    json_object_del(priv->rts, rt_id);
    if(!rt) {
        /*  Its topic was closed: the tranger closed the feed with it.  */
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: realtime feed was already closed with its topic: '%s'",
                gobj_yuno_role_plus_name(), rt_id),
            0,
            0,
            kw  // owned
        );
    }

    /*  tranger2_close_list dispatches by list_type (rt_mem / rt_disk).  */
    int result = tranger2_close_list(priv->tranger, rt);

    return msg_iev_build_response(
        gobj,
        result,
        result>=0?
            json_sprintf("%s: Realtime feed closed: '%s'",
                gobj_yuno_role_plus_name(), rt_id):
            json_sprintf("%s: cannot close realtime feed '%s' (see the log)",
                gobj_yuno_role_plus_name(), rt_id),
        0,
        0,
        kw  // owned
    );
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_topic(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", KW_REQUIRED);

    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Topic not found: '%s'", topic_name),
            0,
            0,
            kw  // owned
        );
    }

    KW_DECREF(kw)
    return topic;
}

/***************************************************************************
 *  Collect each record into the list's shared `data` array (set in the
 *  `extra` of cmd_open_list, merged by timeranger2 into the iterators and
 *  the rt list). Records appended in realtime (not loaded from disk) are
 *  also published as EV_TRANGER_RECORD_ADDED.
 ***************************************************************************/
PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_mem/rt_disk, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // must be owned
)
{
    hgobj gobj = (hgobj)(uintptr_t)kw_get_int(0, tranger, "gobj", 0, KW_REQUIRED);
    json_t *match_cond = kw_get_dict(gobj, list, "match_cond", 0, KW_REQUIRED);
    json_t *list_data = kw_get_list(gobj, list, "data", 0, KW_REQUIRED);
    if(!list_data) {
        // Error already logged
        JSON_DECREF(jn_record)
        return -1;
    }

    /*
     *  The list of a peer is bounded (`max_records` of its match_cond:
     *  max_command_records, set by cmd_open_list). Its LOAD stops one
     *  record past the maximum: the open sees it and refuses the list. The
     *  APPENDS of a live list that reach the maximum are no longer kept,
     *  and the ones kept are dropped -- a list that is not whole is not
     *  answered (get-list-data) --, said once; they are still published.
     */
    BOOL loading = (md_record_ex->system_flag & sf_loading_from_disk)? TRUE : FALSE;
    BOOL keep_record = TRUE;
    json_int_t max_records = json_integer_value(json_object_get(match_cond, "max_records"));
    if(max_records > 0) {
        if(loading) {
            if((json_int_t)json_array_size(list_data) > max_records) {
                JSON_DECREF(jn_record)
                return -1;  // refused by the open, which says it
            }
        } else if(json_object_get(list, "data_dropped")) {
            keep_record = FALSE;
        } else if((json_int_t)json_array_size(list_data) >= max_records) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "live list past max_command_records: its records are no longer kept, its appends are still published",
                "topic_name",   "%s", tranger2_topic_name(topic),
                "list_id",      "%s", json_string_value(json_object_get(list, "id"))?
                                        json_string_value(json_object_get(list, "id")) : "",
                "max",          "%lld", (long long)max_records,
                NULL
            );
            /*  A new array: an answer on its way may hold the old one  */
            json_object_set_new(list, "data", json_array());
            json_object_set_new(list, "data_dropped", json_true());
            keep_record = FALSE;
        }
    }

    if(!jn_record) {
        /*  only_md load: the content is not read from disk — synthesize a
         *  md-only record so the list still reflects the matched rows.  */
        jn_record = json_pack("{s:s, s:{s:I, s:I, s:I, s:i, s:i}}",
            "key", key?key:"",
            "__md_tranger__",
                "rowid", (json_int_t)md_record_ex->rowid,
                "t", (json_int_t)md_record_ex->__t__,
                "tm", (json_int_t)md_record_ex->__tm__,
                "system_flag", (int)md_record_ex->system_flag,
                "user_flag", (int)md_record_ex->user_flag
        );
    } else {
        /*
         *  Before `fields`, which reads paths: of a hidden column it picks
         *  the null. A copy when it masks: an appended record is ONE json
         *  for every list of the topic, the treedb's among them
         */
        jn_record = treedb_mask_hidden_cols(tranger, tranger2_topic_name(topic), jn_record);
        if(!jn_record) {
            // Error already logged
            return -1;
        }
    }

    const char *fields = kw_get_str(gobj, match_cond, "fields", "", 0);
    if(!empty_string(fields)) {
        /*
         *  A record read from disk is a json, not a kw: a top-level
         *  "gbuffer" in it is data. Trimmed as a kw (kw_clone_by_path), its
         *  decref took the integer for a gbuffer and crashed the yuno.
         */
        const char **field_keys = split2(fields, ", ", 0);
        if(field_keys && field_keys[0]) {
            json_t *jn_fields = json_object();
            for(int i = 0; field_keys[i]; i++) {
                json_t *jn_value = kw_get_dict_value(gobj, jn_record, field_keys[i], 0, 0);
                if(jn_value) {
                    json_object_set(jn_fields, field_keys[i], jn_value);
                }
            }
            JSON_DECREF(jn_record)
            jn_record = jn_fields;
        }
        split_free2(field_keys);
    }
    if(keep_record) {
        json_array_append(list_data, jn_record);
    }

    if(!(md_record_ex->system_flag & sf_loading_from_disk)) {
        /*
         *  The id of the list is the `rt_id` of its pushes, as the id of a
         *  feed is (see publish_rt_callback): a subscriber filters on it.
         *  Up to 7.25.4 a live list pushed no rt_id, so a filtered
         *  subscriber never got them and an unfiltered one got every
         *  append once per live list of the topic.
         */
        const char *list_id = json_string_value(json_object_get(list, "rt_id"));
        json_t *jn_data = json_pack("{s:s, s:s, s:s, s:I, s:O}",
            "topic_name", tranger2_topic_name(topic),
            "key", key?key:"",
            "rt_id", list_id?list_id:"",
            "rowid", rowid,
            "record", jn_record
        );
        gobj_publish_event(gobj, EV_TRANGER_RECORD_ADDED, jn_data);
    }

    JSON_DECREF(jn_record)

    return 0;
}

/***************************************************************************
 *  Realtime-only callback (open-rt): stream each NEW append as
 *  EV_TRANGER_RECORD_ADDED, WITHOUT retaining it anywhere (the feed loads
 *  no history and keeps no data list — the subscriber gets the pushes).
 *  The record arrives with the __md_tranger__ timeranger2 attaches for the
 *  feeds that take it, the same dict get-page emits, so the consumer renders
 *  live and paged records identically.
 ***************************************************************************/
PRIVATE int publish_rt_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // rt_mem/rt_disk, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // must be owned
)
{
    hgobj gobj = (hgobj)(uintptr_t)kw_get_int(0, tranger, "gobj", 0, KW_REQUIRED);

    if(!jn_record) {
        /*  content not available for this append — nothing to stream  */
        return 0;
    }

    /*
     *  A copy when it masks: the record is ONE json for every list of the
     *  topic, the treedb's among them
     */
    jn_record = treedb_mask_hidden_cols(tranger, tranger2_topic_name(topic), jn_record);
    if(!jn_record) {
        // Error already logged
        return -1;
    }

    /*
     *  The `rt_id` ADDRESSES the record: this callback runs once per OPEN
     *  FEED, so without it two feeds on the same key publish the same append
     *  twice and every subscriber sees a duplicate. A subscriber filters on
     *  its own rt_id (__filter__), so it only ever gets the records of the
     *  feed IT opened.
     */
    const char *rt_id = json_string_value(json_object_get(list, "rt_id"));

    json_t *jn_data = json_pack("{s:s, s:s, s:s, s:I, s:O}",
        "topic_name", tranger2_topic_name(topic),
        "key", key?key:"",
        "rt_id", rt_id?rt_id:"",
        "rowid", rowid,
        "record", jn_record
    );
    gobj_publish_event(gobj, EV_TRANGER_RECORD_ADDED, jn_data);

    JSON_DECREF(jn_record)

    return 0;
}

/***************************************************************************
 *  Close every realtime feed OWNED by `owner`, and its iterators and
 *  stateful lists too when `with_iterators` (see mt_subscription_deleted
 *  for when they are not).
 *
 *  The owner was stamped into the handle as `src_gobj` (see cmd_open_rt /
 *  cmd_open_iterator / cmd_open_list). The pointer is only COMPARED here,
 *  never used.
 ***************************************************************************/
PRIVATE void reap_handles_of(hgobj gobj, hgobj owner, BOOL with_iterators)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->rts) {
        const char *rt_id; json_t *jn_entry; void *tmp;
        json_object_foreach_safe(priv->rts, tmp, rt_id, jn_entry) {
            json_t *rt = live_handle(gobj, priv->rts, rt_id);
            if(!rt) {
                /*  Closed with its topic: nothing to close, drop the entry.  */
                json_object_del(priv->rts, rt_id);
                continue;
            }
            if((hgobj)(uintptr_t)kw_get_int(gobj, rt, "src_gobj", 0, 0) != owner) {
                continue;
            }
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Closing realtime feed of a gone subscriber",
                "rt_id",        "%s", rt_id,
                "subscriber",   "%s", gobj_short_name(owner),
                NULL
            );
            tranger2_close_list(priv->tranger, rt);
            json_object_del(priv->rts, rt_id);
        }
    }

    if(priv->iterators && with_iterators) {
        const char *iterator_id; json_t *jn_entry; void *tmp;
        json_object_foreach_safe(priv->iterators, tmp, iterator_id, jn_entry) {
            if(!iterator_is_live(gobj, iterator_id)) {
                /*  Closed with its topic: nothing to close, drop the entry.  */
                json_object_del(priv->iterators, iterator_id);
                continue;
            }
            if((hgobj)(uintptr_t)kw_get_int(gobj, jn_entry, "src_gobj", 0, 0) != owner) {
                continue;
            }
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Closing iterator of a gone subscriber",
                "iterator_id",  "%s", iterator_id,
                "subscriber",   "%s", gobj_short_name(owner),
                NULL
            );
            close_registered_iterator(gobj, iterator_id);
        }
    }

    /*
     *  A stateful list goes with the iterators: it is read, not pushed
     *  (its appends are published, but a Live card owns an rt, not a list),
     *  and it collects every append in memory until close-list.
     */
    if(priv->lists && with_iterators) {
        const char *list_id; json_t *jn_entry; void *tmp;
        json_object_foreach_safe(priv->lists, tmp, list_id, jn_entry) {
            json_t *list = live_handle(gobj, priv->lists, list_id);
            if(!list) {
                /*  Closed with its topic: nothing to close, drop the entry.  */
                json_object_del(priv->lists, list_id);
                continue;
            }
            if((hgobj)(uintptr_t)kw_get_int(gobj, jn_entry, "src_gobj", 0, 0) != owner) {
                continue;
            }
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Closing list of a gone subscriber",
                "list_id",      "%s", list_id,
                "subscriber",   "%s", gobj_short_name(owner),
                NULL
            );
            tranger2_close_list(priv->tranger, list);
            json_object_del(priv->lists, list_id);
        }
    }
}

/***************************************************************************
 *  Watch the session that just opened a handle, so its death reaches us.
 *
 *  mt_subscription_deleted() reaps what a SUBSCRIBER leaked, and that is
 *  every client with a Live card. A client that only PAGES subscribes to
 *  nothing -- `open-iterator` + `get-page` and no `open-rt` -- so nothing
 *  ever told this service its session had died, and its iterators lived
 *  until mt_stop: one per Rows card per dead session, each pinning its row
 *  index (one rowid per matching record), which over a wide time range is
 *  not a handle but an array.
 *
 *  So the session is watched directly: C_IEVENT_SRV publishes EV_ON_CLOSE
 *  when it goes, and that is a subscription of OURS to IT -- it asks
 *  nothing of the client and needs no new command.
 *
 *  C_IEVENT_SRV BY NAME, and the coupling is deliberate. The inbound
 *  session is the only `src` worth watching: a local caller is some gobj
 *  of this yuno, which publishes no EV_ON_CLOSE and does not outlive us
 *  anyway. And the one thing that must NOT be subscribed to is the other
 *  side of the pair: C_IEVENT_CLI's mt_subscription_added forwards every
 *  explicit subscription to the REMOTE peer (its own source carries a TODO
 *  saying local subscriptions are read as remote ones), so a watch there
 *  would leave this yuno asking a backend for an event it never wanted.
 *  A gobj_has_output_event() test cannot tell the two apart -- both
 *  publish EV_ON_CLOSE.
 *
 *  Once per session. gobj_subscribe_event() is NOT idempotent: given the
 *  same (event, filter, subscriber) again it logs "subscription(s)
 *  REPEATED" (a warning), deletes the one there and creates it anew -- so
 *  every handle after the first of a session was a warning in the log.
 *  Ask first.
 ***************************************************************************/
PRIVATE void watch_owner(hgobj gobj, hgobj src)
{
    if(!src || src == gobj) {
        return;
    }
    if(strcmp(gobj_gclass_name(src), C_IEVENT_SRV) != 0) {
        return;
    }
    json_t *subs = gobj_find_subscriptions(src, EV_ON_CLOSE, 0, gobj);
    BOOL watched = json_array_size(subs) > 0;
    JSON_DECREF(subs)
    if(watched) {
        return;
    }
    gobj_subscribe_event(src, EV_ON_CLOSE, 0, gobj);
}

/***************************************************************************
 *  A subscriber is gone (its session/channel died, or it unsubscribed):
 *  close the realtime feeds and iterators IT opened. A remote client that
 *  dies without close-rt / close-iterator (browser reload, dropped
 *  websocket) used to leave them open forever — and a surviving feed keeps
 *  re-publishing every append, so N zombie feeds meant N copies of the same
 *  record for EVERY subscriber, not just for the one that leaked them.
 *
 *  The owner was stamped into the rt/iterator as `src_gobj` (see
 *  cmd_open_rt / cmd_open_iterator). The pointer is only COMPARED here.
 ***************************************************************************/
PRIVATE int mt_subscription_deleted(
    hgobj gobj,
    json_t *subs    // NOT owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj subscriber = (hgobj)(uintptr_t)kw_get_int(gobj, subs, "subscriber", 0, KW_REQUIRED);
    if(!subscriber || !priv->tranger) {
        return 0;
    }

    /*  The subscriber may still hold other subscriptions to this service
     *  (a tab with several live views closing one of them): only reap when
     *  its LAST subscription goes. gobj calls us BEFORE removing `subs`,
     *  so the one being deleted is still in the list — hence > 1.  */
    json_t *subscribings = gobj_find_subscribings(subscriber, 0, 0, gobj);
    size_t remaining = json_array_size(subscribings);
    JSON_DECREF(subscribings)
    if(remaining > 1) {
        return 0;
    }

    /*
     *  Its feeds, always. Its ITERATORS only when nothing else will reap
     *  them: a SESSION is watched (watch_owner) and its EV_ON_CLOSE takes
     *  them when it dies. A session that closes its last Live card is
     *  alive, and its Rows cards still page -- they answered "Iterator not
     *  found" from then on.
     */
    json_t *watch = gobj_find_subscriptions(subscriber, EV_ON_CLOSE, 0, gobj);
    BOOL watched = json_array_size(watch) > 0;
    JSON_DECREF(watch)

    reap_handles_of(gobj, subscriber, !watched);

    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A slice of the compression or the retention of the old files, of a copy
 *  of the store or of its journal
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_copy_timer) {
        work_copy(gobj);
        KW_DECREF(kw)
        return 0;
    }
    if(src == priv->gobj_retention_timer) {
        work_retention(gobj);
        KW_DECREF(kw)
        return 0;
    }
    if(src == priv->gobj_journal_timer) {
        work_journal(gobj);
        KW_DECREF(kw)
        return 0;
    }

    if(!gobj_read_bool_attr(gobj, "master")) {
        end_compress(gobj);     // it lost the lock of the store, and that was logged
        KW_DECREF(kw)
        return 0;
    }

    if(!priv->compress_job && json_array_size(priv->compress_waiting) == 0 &&
            priv->t_compress_pass > 0) {
        priv->compress_pass_ms = add_compress_pass(gobj);
        priv->compress_pass_on = TRUE;
    }
    if(!priv->compress_job && json_array_size(priv->compress_waiting) > 0) {
        json_t *jn_work = json_incref(json_array_get(priv->compress_waiting, 0));
        json_array_remove(priv->compress_waiting, 0);
        priv->compress_job = tranger2_open_compress(
            priv->tranger,
            kw_get_str(gobj, jn_work, "topic_name", "", KW_REQUIRED),
            kw_get_str(gobj, jn_work, "key", "", KW_REQUIRED),
            (uint64_t)kw_get_int(gobj, jn_work, "before", 0, KW_REQUIRED),
            (tranger2_compress_op_t)kw_get_int(gobj, jn_work, "op", 0, KW_REQUIRED)
        );  // NULL: Error already logged
        JSON_DECREF(jn_work)
    }
    if(priv->compress_job && tranger2_compress_step(priv->compress_job, COMPRESS_SLICE_MS) == 0) {
        end_compress_job(gobj);
    }

    if(priv->compress_job || json_array_size(priv->compress_waiting) > 0) {
        start_compress_timer(gobj, COMPRESS_REST_MS);
    } else if(priv->t_compress_pass > 0) {
        /*
         *  A work asked by command does not put the next pass off
         */
        if(priv->compress_pass_on) {
            priv->compress_pass_on = FALSE;
            priv->t_compress_pass = start_msectimer((uint64_t)priv->compress_pass_ms);
        }
        uint64_t now = time_in_milliseconds_monotonic();
        start_compress_timer(gobj, priv->t_compress_pass > now? (int)(priv->t_compress_pass - now): 1);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The sync timer (sync_ms)
 ***************************************************************************/
PRIVATE int ac_sync(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    start_store_sync(gobj);     // Error already logged

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Somebody of this yuno wants to know when what the store has written so
 *  far is in its disk. The answer is EV_TRANGER_SYNCED, never inside this
 *  event. Asked while a sync is on that began before the last write: another
 *  one follows it, one for all who asked meanwhile.
 *
 *  Return 0: the answer will come. -1 (logged): it will not.
 ***************************************************************************/
PRIVATE int ac_tranger_sync(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    if(!priv->tranger || !gobj_read_bool_attr(gobj, "master") || !gobj_is_running(gobj)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Only a running master syncs its store",
            "database",     "%s", store_name(gobj),
            "src",          "%s", gobj_short_name(src),
            NULL
        );
        return -1;
    }

    if(!priv->syncing) {
        priv->tell_synced = TRUE;
        return start_store_sync(gobj);
    }
    if(priv->sync_gen == tranger2_write_gen()) {
        priv->tell_synced = TRUE;   // nothing written since it began: its end answers this too
    } else {
        priv->sync_again = TRUE;
    }
    return 0;
}

/***************************************************************************
 *  A sync ended. Published only when somebody asked (EV_TRANGER_SYNC). A
 *  failure is published also to who asked while the sync was on, for the
 *  one after it: what was appended meanwhile may be lost with the rest, and
 *  the next sync can answer 0.
 ***************************************************************************/
PRIVATE int ac_store_synced(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL failed = kw_get_int(gobj, kw, "result", -1, KW_REQUIRED) < 0;
    BOOL tell = priv->tell_synced || (failed && priv->sync_again);
    priv->syncing = FALSE;
    priv->tell_synced = priv->sync_again;
    priv->sync_again = FALSE;
    if(priv->tell_synced) {
        start_store_sync(gobj);     // Error already logged
    }

    if(tell) {
        gobj_publish_event(gobj, EV_TRANGER_SYNCED, kw_incref(kw));
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The session that opened handles here is gone.
 *
 *  This is the half mt_subscription_deleted() cannot see: a client that
 *  only PAGES subscribes to nothing, so nothing was ever deleted for it.
 *  `src` is the session gobj, the same pointer stamped into the handles it
 *  opened, so the reap is the one the subscriber path already does.
 *
 *  The subscription goes with it: this service asked for it when that
 *  session opened its first handle, and there is nothing left to watch.
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    reap_handles_of(gobj, src, TRUE);
    gobj_unsubscribe_event(src, EV_ON_CLOSE, 0, gobj);

    KW_DECREF(kw)
    return 0;
}




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tranger_add_record(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger NULL",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  Get parameters
     */
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    uint64_t __t__ = kw_get_int(gobj, kw, "__t__", 0, 0);
    uint32_t user_flag = kw_get_int(gobj, kw, "user_flag", 0, 0);
    json_t *record = kw_get_dict(gobj, kw, "record", 0, 0);

    json_t *__temp__ = kw_get_dict_value(gobj, kw, "__temp__", 0, KW_REQUIRED);
    JSON_INCREF(__temp__) // Save to __answer__

    int result = 0;
    json_t *jn_comment = 0;

    do {
        /*
         *  Check parameters
         */
        json_t *topic = tranger2_topic(priv->tranger, topic_name);
        if(!topic) {
            jn_comment = json_sprintf("%s: Topic not found: '%s'", gobj_yuno_role_plus_name(), topic_name);
            result = -1;
            break;
        }
        if(!record) {
            jn_comment = json_sprintf("%s: What record?", gobj_yuno_role_plus_name());
            result = -1;
            break;
        }

        /*
         *  Append record to tranger topic
         */
        md2_record_ex_t md_record;
        result = tranger2_append_record(
            priv->tranger,
            topic_name,
            __t__,                  // if 0 then the time will be set by TimeRanger with now time
            user_flag,
            &md_record,             // required
            json_incref(record)     // owned
        );

        if(result<0) {
            jn_comment = json_sprintf("%s: cannot append the record to topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name);
            break;
        } else {
            jn_comment = json_sprintf("%s: Record added", gobj_yuno_role_plus_name());
        }
    } while(0);

    /*
     *  Response
     */
    json_t *kw_response = msg_iev_build_response(
        gobj,
        result,
        jn_comment,
        0,
        0,
        kw
    );

    json_object_set_new(kw_response, "__temp__", __temp__);  // Set the channel
    gbuffer_t *gbuf = iev_create_to_gbuffer(
        gobj,
        event,
        kw_response  // owned and serialized
    );
    if(!gbuf) {
        // error already logged
        return -1;
    }
    json_t *kw_send = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    return gobj_send_event(src,
        EV_SEND_MESSAGE, // original is "EV_SEND_IEV" TODO check
        kw_send,
        gobj
    );
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_reading = mt_reading,
    .mt_topic_size = mt_topic_size,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_subscription_deleted = mt_subscription_deleted,
};

/*---------------------------------------------*
 *              Local methods table
 *---------------------------------------------*/
PRIVATE LMETHOD lmt[] = {
    {"get_topic",         get_topic,   "read"},
    {0, 0, 0}
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TRANGER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_TRANGER_ADD_RECORD);
GOBJ_DEFINE_EVENT(EV_TRANGER_RECORD_ADDED);
GOBJ_DEFINE_EVENT(EV_TRANGER_SYNC);
GOBJ_DEFINE_EVENT(EV_TRANGER_SYNCED);
GOBJ_DEFINE_EVENT(EV_STORE_SYNCED);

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
        {EV_TRANGER_ADD_RECORD,       ac_tranger_add_record,      0},
        {EV_ON_CLOSE,                 ac_on_close,                0},
        {EV_TIMEOUT_PERIODIC,         ac_sync,                    0},
        {EV_TIMEOUT,                  ac_timeout,                 0},
        {EV_STOPPED,                  0,                          0},     // the timers of the compression and of the copies: nothing waits for them
        {EV_TRANGER_SYNC,             ac_tranger_sync,            0},
        {EV_STORE_SYNCED,             ac_store_synced,            0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TRANGER_RECORD_ADDED,       EVF_OUTPUT_EVENT|EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
        {EV_TRANGER_ADD_RECORD,         0},
        /*  The death of a session that opened handles here: this service
         *  subscribes to it (watch_owner), the client asks for nothing.  */
        {EV_ON_CLOSE,                   0},
        /*  The sync timer, a child that exists only with sync_ms > 0  */
        {EV_TIMEOUT_PERIODIC,           0},
        /*  The timers of the compression and of the copies, each one a child
         *  made at its first work  */
        {EV_TIMEOUT,                    0},
        {EV_STOPPED,                    0},
        /*  Asked and answered inside the yuno: an ack that waits for the disk  */
        {EV_TRANGER_SYNC,               0},
        {EV_TRANGER_SYNCED,             EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        /*  The end of a sync, from this gobj to itself  */
        {EV_STORE_SYNCED,               0},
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
        lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,  // authz_table,
        command_table,  // command_table,
        s_user_trace_level,  // s_user_trace_level
        0   // gclass_flag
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
PUBLIC int register_c_tranger(void)
{
    return create_gclass(C_TRANGER);
}
