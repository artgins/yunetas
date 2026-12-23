/***********************************************************************
 *          TIMERANGER2.C
 *
 *          Time Ranger 2, a series time-key-value database over flat files
 *
 *          Copyright (c) 2017-2018 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <inttypes.h>
#include <fcntl.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include <ctype.h>
#include <signal.h>
#include <unistd.h>
#include <sys/resource.h>
#include <fnmatch.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/uio.h>

#define PCRE2_STATIC
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <testing.h>
#include <gobj.h>
#include "fs_watcher.h"
#include "timeranger2.h"
#include "tr2_cipher.h"
#include "tr2_sync.h"

extern void jsonp_free(void *ptr); // json low level

/***************************************************************
 *              Constants
 ***************************************************************/
/*
 *  The cost of a peer's rkey regex: see rkey_judge(). c_tranger.c has the
 *  same values. The verdicts a list keeps (rkey_verdicts) cost about 100 to
 *  140 bytes and the key, each.
 */
#define RKEY_PATTERN_MAX        4096    /* bytes of the pattern */
#define RKEY_COMPILED_MAX       65536   /* bytes of the compiled pattern, the most */
#define RKEY_FIRST_LIMIT        8       /* frames a position, first search */
#define RKEY_MATCH_LIMIT        1000    /* frames a position, position by position */
#define RKEY_DEPTH_LIMIT        1000    /* backtracking depth of one match */
#define RKEY_HEAP_LIMIT_KB      1024    /* heap of one match */
#define RKEY_KEY_BUDGET_US      2000    /* the time of the positions of one key */
#define RKEY_SLOW_US            1000    /* a first search this long makes a key costly */
#define RKEY_LOAD_BUDGET_MS     2000    /* the time of the judgements of the load of a list */
#define RKEY_MEMO_MAX           16384   /* verdicts a list keeps; a costly one is kept past it */
#define RKEY_OUT_OF_TIME        (-10000) /* rkey_judge(): its time spent, the key not judged */

/*
 *  The kernel writes to the disk what waits in its memory after 30 s
 *  (vm.dirty_expire_centisecs). See time_of_contents_on_disk()
 */
#define CONTENTS_ON_DISK_S      3600

/*
 *  The most of one write of tranger2_append_records()
 */
#define BATCH_MAX_ROWS          256
#define BATCH_MAX_BYTES         (1024*1024)

/*
 *  The levels tranger2_view_json() masks down: past them, or at a container
 *  met again on the walk, "<cut>". Deeper than what kw_collapse() answers
 *  (64 levels of dicts and lists, and a container met again collapsed), so
 *  nothing it answers is cut: a guard of the mask's own
 */
#define VIEW_MAX_DEPTH          128

/*
 *  The descriptors a tranger keeps, in all its topics: half of the soft
 *  limit of open files, never fewer than FD_CACHE_MIN_FILES. They are
 *  counted when the tranger has opened as many files as it had room for at
 *  the last count, and never before a part (FD_CACHE_CHECK_DIVISOR) of the
 *  ceiling: a count walks the keys kept. A follower counts, and closes,
 *  only the files no feed checked the life of. FD_CACHE_TRANGERS: the
 *  trangers whose room is remembered; one more counts at every open.
 *  See trim_fd_files().
 */
#define FD_CACHE_LIMIT_DIVISOR  2
#define FD_CACHE_MIN_FILES      128
#define FD_CACHE_CHECK_DIVISOR  8
#define FD_CACHE_TRANGERS       8

PRIVATE const char *topic_fields[] = {
    "topic_name",
    "pkey",
    "tkey",
    "system_flag",
    "cols",
    "directory",
    "wr_fd_files",
    "rd_fd_files",
    "rd_fd_life",
    "lists",
    "disks",            /*  the volatile keys of an open topic: a topic_var  */
    "iterators",        /*  that carried them replaced them, and with lists  */
    "iterators_by_id",  /*  now asked as lists a wrong type is an error      */
    "cache",
    "rowid_mark",       /*  treedb's: see last_rowid_id() in tr_treedb.c     */
    "delete_seq",       /*  and the run-time state of deletes and long keys  */
    "delete_seq_max",
    "deletes_applied",
    "delete_ref_keys",
    "long_key_refs",
    "long_key_hashes",
    "publishing_key",   /*  the key whose new records the feeds are told     */
    "fs_event_master",
    "filename_mask",
    "xpermission",
    "rpermission",

    0
};

PRIVATE const char *sf_names[16+1] = {
    "sf_string_key",            // 0x0001
    "sf_rowid_key",             // 0x0002
    "sf_int_key",               // 0x0004
    "",                         // 0x0008
    "sf_zip_record",            // 0x0010
    "sf_cipher_record",         // 0x0020
    "",                         // 0x0040
    "",                         // 0x0080
    "sf_t_ms",                  // 0x0100
    "sf_tm_ms",                 // 0x0200
    "sf_deleted_instance",      // 0x0400
    "sf_immutable_record",      // 0x0800

    // Non-inherited
    "sf_loading_from_disk",     // 0x1000
    "",                         // 0x2000
    "",                         // 0x4000
    "",                         // 0x8000
    0
};

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  The compiled rkey of a keyless list (rkey_arm()), its memory in gbmem
 */
typedef struct {
    pcre2_general_context   *general;
    pcre2_code              *re;
    pcre2_match_data        *md;
    pcre2_match_context     *mc;
    BOOL                    anchored;   /* the pattern matches at the start only */
    BOOL                    startline;  /* only at the start or after a \n */
    json_t                  *verdicts;  /* rkey_verdicts of the list, borrowed */
} rkey_matcher_t;

#pragma pack(1)

typedef struct { // Size: 32 bytes — fields are big-endian on disk
    uint64_t __t__;     // HACK: 16 high bits for user_flag, remain for time
    uint64_t __tm__;    // HACK: 16 high bits for system_flag, remain for time

    uint64_t __offset__;
    uint64_t __size__;
} md2_record_t;

#pragma pack()

/*
 *  The md2 rows a scan reads, a block at a time: one pread() serves
 *  MD_BLOCK_ROWS rows, where read_md() makes an lseek() and a read() per
 *  32-byte row. A block holds only rows the scan's segment already counts
 *  (a file a master appends to is not read past them), and is read again
 *  after any write of md2 rows by this process (md_write_gen): a user_flag
 *  rewritten from a callback of the scan is seen.
 */
#define MD_BLOCK_ROWS   1024    // 32 KB

typedef struct {
    char file_id[NAME_MAX];     // the md2 file of the rows held, "" none
    uint64_t first;             // rowid (relative to 1) of rows[0]
    uint64_t count;             // rows held
    uint64_t gen;               // md_write_gen when they were read
    BOOL backward;              // the direction of the scan: what to read ahead
    md2_record_t rows[MD_BLOCK_ROWS];
} md_block_t;

/*
 *  A scan's match_cond, parsed once: the matcher runs on every row, and its
 *  json gets were most of its cost. parse_match_cond() reads the match_cond
 *  AS IT IS when the scan starts -- after get_segments(), which resolves a
 *  negative t/tm bound and writes it back -- and a scan never keeps one
 *  from the previous scan: the iterator's json match_cond stays the only
 *  lasting form.
 */
typedef struct {
    BOOL backward;
    json_int_t from_rowid;
    json_int_t to_rowid;
    json_int_t from_t;
    json_int_t to_t;
    json_int_t from_tm;
    json_int_t to_tm;
    uint16_t user_flag;
    uint16_t not_user_flag;
    uint16_t user_flag_mask_set;
    uint16_t user_flag_mask_notset;
} match_cond_t;

/*
 *  The segment a scan is in, read once from its json: seg_view_of() reads
 *  it again only when the scan moves to another segment
 */
typedef struct {
    json_t *segment;            // the json it was read from, NULL none
    json_int_t first_row;
    json_int_t last_row;
    const char *file_id;        // borrowed from the segment
    BOOL t_ordered;
} seg_view_t;

/*
 *  The five integers of a cache cell or of a key's totals, looked up once:
 *  an append reads and rewrites them, and each lookup hashes its key
 */
typedef struct {
    json_t *fr_t;
    json_t *to_t;
    json_t *fr_tm;
    json_t *to_tm;
    json_t *rows;
} cache_range_t;

/*
 *  The five integers of a cache cell after update_cache_cell(), read of the
 *  json it wrote: what reading the cell again answers
 */
typedef struct {
    json_int_t fr_t;
    json_int_t to_t;
    json_int_t fr_tm;
    json_int_t to_tm;
    json_int_t rows;
} cache_values_t;

#define TIME_FLAG_MASK  TRANGER2_MAX_TIME      /* Maximum date: UTC 559444-03-08T09:40:15+0000 */
#define USER_FLAG_MASK  0x0FFFF00000000000ULL

/*
 *  The flags of every read of a record's content. json_dumps() writes a
 *  NUL of a string as the escape "\u0000", and jansson reads it back only
 *  with JSON_ALLOW_NUL: without it, an append takes a record that no read
 *  can read.
 */
#define RECORD_LOAD_FLAGS   (JSON_DECODE_ANY|JSON_ALLOW_NUL)

/*
 *  What check_torn_md2_tail() returns when the tail is not cut
 */
#define TORN_TAIL_NOT_CUT       (-1)    // the check found a tail that must not be cut
#define TORN_TAIL_NOT_CHECKED   (-2)    // the check could not run: a file or memory failure

/*
 *  What md2_row_content_is_whole() returns (-1 when the check cannot run)
 */
#define CONTENT_NOT_WHOLE       0
#define CONTENT_WHOLE           1
#define CONTENT_TOO_LARGE       2   // it can be whole, this process cannot parse it
#define CONTENT_NO_KEY          3   // it is the frame of an encrypted record, and this process has not its key
#define CONTENT_BAD_TAG         4   // it is the frame of an encrypted record, and its tag does not verify

#define CAUSE_BAD_TAG \
    "the content of the row is the frame of an encrypted record, and its tag does not verify: the keys given are of another store, or the content is damaged"

/*
 *  The part of a content read at a time when it is too large to read whole
 */
#define CONTENT_SCAN_PART       (64*1024)

/*
 *  The digits of the smallest epoch seconds approxidate_careful() reads
 *  from a bare number, 100000000 (DATE_EPOCH_MIN of helpers.c)
 */
#define DATE_EPOCH_DIGITS   9

/*
 *  The longest text a time may be, in bytes. No date needs more ("Thu Oct
 *  01 2026 10:00:00 GMT+0200 (Central European Summer Time)" is 66), and
 *  a text that comes from a peer or a command line is read in time that
 *  grows with its length: a longer one is refused, not read.
 */
#define TIME_TEXT_MAX       256
#define TIME_TEXT_TOO_LONG  "a time text longer than 256 bytes"

/*
 *  The base of a key whose old files were deleted, in its directory
 *  (tranger2_delete_key_files(), DESIGN-retention.md). No file id and no
 *  key starts with '.', so the name cannot be taken for either.
 */
#define PURGED_FILENAME         ".purged"

/*
 *  Did a parse of a record's content fail for MEMORY, not for its text?
 *  The allocator refused a block: the largest is MEM_MAX_BLOCK, set per
 *  yuno. A text smaller than that block can need more to parse: jansson
 *  doubles the buffer of a string token, and the table of an array or an
 *  object. jansson says json_error_out_of_memory (with the lexer fix of
 *  Yuneta's jansson, linux-ext-libs/HACKS.md: before it, the lexer ignored
 *  a failed save and wrote past its buffer, and the parser set no error
 *  for the other failures). A failure with no error text did not
 *  find the text wrong: it is taken for memory too. `error` must be
 *  zeroed before the parse: jansson does not set the code of a parse that
 *  sets no error.
 */
static inline BOOL parse_failed_for_memory(const json_error_t *error) {
    if(!error->text[0] || json_error_code(error) == json_error_out_of_memory) {
        return TRUE;
    }
    return FALSE;
}

static inline uint16_t get_user_flag(const md2_record_t *md_record) {
    return (uint16_t )((md_record->__t__ & USER_FLAG_MASK) >> 44);
}
static inline uint16_t get_system_flag(const md2_record_t *md_record) {
    return (uint16_t)((md_record->__tm__ & USER_FLAG_MASK) >> 44);
}
static inline uint64_t get_time_t(const md2_record_t *md_record) {
    return md_record->__t__ & TIME_FLAG_MASK;
}
static inline uint64_t get_time_tm(const md2_record_t *md_record) {
    return md_record->__tm__ & TIME_FLAG_MASK;
}

static inline void set_user_flag(md2_record_t *md_record, uint16_t user_flag_) {
    // Clear the user flag bits (44-59) in md_record->__t__
    md_record->__t__ &= ~USER_FLAG_MASK;

    // Set the new user flag by shifting it to the correct position and OR-ing it into __t__
    uint64_t user_flag = user_flag_;
    md_record->__t__ |= (user_flag & 0xFFFF) << 44;
}

static inline void set_system_flag(md2_record_t *md_record, uint16_t system_flag_) {
    // Clear the user flag bits (44-59) in md_record->__t__
    md_record->__tm__ &= ~USER_FLAG_MASK;

    // Set the new user flag by shifting it to the correct position and OR-ing it into __t__
    uint64_t system_flag = system_flag_;
    md_record->__tm__ |= (system_flag & 0xFFFF) << 44;
}

static inline BOOL is_deleted_instance(const md2_record_ex_t *md_record_ex) {
    return (md_record_ex->system_flag & sf_deleted_instance) != 0;
}


/***************************************************************
 *              Prototypes
 ***************************************************************/
typedef gbuffer_t * (*filter_callback_t) (   // Remember to free returned gbuffer
    void *user_data,  // topic user_data
    json_t *tranger,
    json_t *topic,
    gbuffer_t * gbuf  // must be owned
);

PRIVATE BOOL topic_name_is_confined(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    const char *caller
);
PRIVATE void add_iterator_to_topic(hgobj gobj, json_t *topic, json_t *iterator);
PRIVATE BOOL marker_fits(
    char *marker,
    size_t marker_size,
    const char *topic_directory,
    const char *key,
    const char *file_id,
    const char *mark
);
PRIVATE void feed_path_too_long(
    hgobj gobj,
    json_t *rt,
    const char *key,
    const char *filename
);
PRIVATE void mark_file_unordered(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    json_t *cache_cell,
    const char *mark
);
PRIVATE void mark_file_before_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    json_t *cell,
    md2_record_t *md_record
);
PRIVATE int widen_cell_from_rows(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    const char *file_id,
    json_t *cache_cell,
    json_int_t from_row
);
PRIVATE void join_cell_ranges(json_t *cell, json_t *other);
PRIVATE void merge_cache_cell(json_t *cur_cache_cell, json_t *new_cache_cell);
PRIVATE void remove_iterator_from_index(json_t *topic, json_t *iterator);
PRIVATE int close_fd_opened_files(
    hgobj gobj,
    json_t *topic,
    const char *key
);
PRIVATE int close_fd_wr_files(
    hgobj gobj,
    json_t *topic,
    const char *key
);
PRIVATE tr2_sync_t *tranger_sync(json_t *tranger);
PRIVATE void touch_renamed(json_t *tranger, const char *from, const char *to);
PRIVATE int close_fd_rd_files(
    hgobj gobj,
    json_t *topic,
    const char *key
);
PRIVATE void trim_fd_files(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
);
PRIVATE size_t *fd_cache_room(const json_t *tranger);

PRIVATE int json_array_find_idx(
    json_t *jn_list,
    json_t *item
);

PRIVATE int build_topic_cache_from_disk(
    hgobj gobj,
    json_t *topic,
    BOOL master
);
PRIVATE log_opt_t critical_opt(hgobj gobj, json_t *tranger, BOOL keep_running);
PRIVATE json_t *get_key_cache(
    json_t *topic,
    const char *key
);
PRIVATE json_t *create_cache_key(void);
PRIVATE void set_cache_int(json_t *dict, const char *key, json_int_t value);
PRIVATE void build_int_key(char *bf, size_t bfsize, uint64_t i);
PRIVATE void get_cache_range(json_t *dict, cache_range_t *range);
PRIVATE void put_cache_int(json_t *dict, const char *key, json_t **pjn_value, json_int_t value);
PRIVATE json_t *find_cache_cell(
    json_t *topic,
    const char *key,
    const char *file_id,
    json_int_t *pfile_base,
    int *pinsert_idx
);
PRIVATE json_t *find_cell_in_key_cache(
    json_t *key_cache,
    const char *file_id,
    json_int_t *pfile_base,
    int *pinsert_idx
);
PRIVATE json_t *load_key_cache_from_disk(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    BOOL master
);
PRIVATE void unflag_file_readable_again(
    hgobj gobj,
    json_t *topic,
    const char *key,
    const char *file_id
);
PRIVATE int count_flagged_file_again(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
);
PRIVATE int recount_flagged_file(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
);
PRIVATE int relist_key_before_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE int relist_key(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE void retry_key_flags(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE void cut_back_content(
    hgobj gobj,
    json_t *topic,
    const char *key,
    const char *file_id,
    off_t offset
);
PRIVATE json_t *load_cache_cell_from_disk(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    char *filename, // md2 filename with extension, WARNING modified, .md2 removed
    json_t *known_cell, // the cell this file already has in memory, or NULL
    const dir_array_t *key_files,   // the key directory, listed and sorted, or NULL (see the function)
    BOOL master,        // a master cuts a torn last row back, a replica reads the whole rows
    int md2_fd,         // the md2 already open, or -1: opened by its path
    time_t written_after // the content of a md2 older than this is on the disk, 0: not known. See time_of_contents_on_disk()
);
PRIVATE BOOL key_file_listed(const dir_array_t *key_files, const char *name);
PRIVATE json_int_t load_first_and_last_record_md(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    const char *filename,
    BOOL master,
    int md2_fd,     // the md2 already open (not closed here), or -1: opened by its path
    BOOL *pcontent_short,   // NULL: the content file is not asked. See size_of_rows_with_content()
    time_t written_after,   // nor is it when the md2 is older than this. See time_of_contents_on_disk()
    md2_record_t *md_first_record,
    md2_record_t *md_last_record
);
PRIVATE int check_content_before_append(
    hgobj gobj,
    json_t *topic,
    const char *key,
    json_t *key_cache,
    const char *file_id
);
PRIVATE BOOL old_file_is_short(
    hgobj gobj,
    json_t *key_cache,
    const char *file_id,
    json_t *file_cell,
    int md2_fd,
    off_t md2_size,
    off_t content_size
);
PRIVATE int check_torn_md2_tail(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    const char *file_id,
    int fd,
    off_t md2_size,
    off_t content_end
);
PRIVATE void flag_file_unreadable_at_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
);

PRIVATE json_int_t update_new_record_from_mem(
    hgobj gobj,
    json_t *topic,
    const char *key,
    json_t *key_cache,      // the key's cache (get_key_cache)
    const char *file_id,    // the file the record was written to
    json_t *cell,           // the file's cell (find_cell_in_key_cache), or NULL
    json_int_t file_base,   // from the same find_cell_in_key_cache()
    int insert_idx,         // from the same find_cell_in_key_cache()
    md2_record_t *md_record
);
PRIVATE json_int_t update_totals_of_key_cache(
    hgobj gobj,
    json_t *topic,
    const char *key
);
PRIVATE json_int_t update_totals_of_key_cache2(
    json_t *key_cache,
    json_t *cache_cell,
    json_int_t rows_added
);
PRIVATE json_int_t update_key_totals(
    json_t *key_cache,
    const cache_values_t *cell,
    json_int_t rows_added
);

PRIVATE json_int_t get_topic_key_rows(hgobj gobj, json_t *topic, const char *key);
PRIVATE json_int_t get_topic_key_purged(json_t *topic, const char *key);

PRIVATE rkey_matcher_t *rkey_compile(hgobj gobj, const char *rkey, size_t compiled_max);
PRIVATE void rkey_matcher_free(rkey_matcher_t *matcher);
PRIVATE int rkey_arm(hgobj gobj, json_t *list, const char *key, json_t *match_cond);
PRIVATE void rkey_disarm(json_t *list);
PRIVATE BOOL list_wants_key(json_t *list, const char *key);
PRIVATE int list_judge_key(json_t *list, const char *key, uint64_t total_deadline);
PRIVATE BOOL feed_closed(json_t *feed, uint64_t close_gen);
PRIVATE json_t *judge_keys_of_list(hgobj gobj, json_t *list, json_t *jn_keys);
PRIVATE json_t *lists_opened_since(json_t *topic, json_t **pknown, uint64_t close_gen);
PRIVATE BOOL rkey_peer_caused(int ret);
PRIVATE const char *rkey_refused_form(const char *rkey);
PRIVATE int rkey_judge(
    rkey_matcher_t *matcher,
    const char *key,
    uint64_t total_deadline,
    BOOL *costly
);
PRIVATE void rkey_handover(json_t *loader, json_t *list);

PRIVATE json_t *get_cache_files(json_t *topic, const char *key);
PRIVATE json_t *get_cache_total(json_t *topic, const char *key);

PRIVATE BOOL match_cond_selects_records(json_t *match_cond);
PRIVATE json_t *build_iterator_index(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *segments,
    json_t *match_cond
);
PRIVATE json_t *segment_of_rowid(json_t *segments, json_int_t rowid);

PRIVATE json_t *get_segments(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *match_cond, // NOT owned but can be modified
    BOOL *realtime
);
PRIVATE int read_time_bounds_of_match_cond(
    hgobj gobj,
    json_t *topic,
    json_t *match_cond  // NOT owned but can be modified
);
PRIVATE int get_md_by_rowid( // Get record metadata by rowid
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const seg_view_t *sv,
    uint64_t rowid, // relative to 1
    md_block_t *blk, // NULL: one read per row
    md2_record_ex_t *md_record_ex
);
PRIVATE void parse_match_cond(json_t *match_cond, match_cond_t *mc);
PRIVATE void seg_view_of(seg_view_t *sv, json_t *segment);
PRIVATE void md_block_init(md_block_t *blk, BOOL backward);
PRIVATE void md2_row_to_ex(md2_record_t md_record, uint64_t rowid, md2_record_ex_t *md_record_ex);
PRIVATE int read_md_blocked(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    uint64_t rowid,     // relative to 1
    uint64_t max_rowid, // the last row the scan may read
    md_block_t *blk,
    md2_record_ex_t *md_record_ex
);
PRIVATE int read_md(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    uint64_t rowid, // relative to 1
    md2_record_ex_t *md_record_ex
);
PRIVATE json_t *read_record_content(
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    md2_record_ex_t *md_record_ex
);
PRIVATE json_int_t first_segment_row(
    json_t *segments,
    json_t *cache_total,
    json_t *match_cond,  // not owned
    json_int_t *rowid
);
PRIVATE json_int_t next_segment_row(
    json_t *segments,
    BOOL backward,
    const seg_view_t *sv,   // the view of cur_segment
    json_int_t cur_segment,
    json_int_t *rowid
);
PRIVATE BOOL segment_t_ordered(json_t *segment);
PRIVATE int cmp_file_ids(const char *a, const char *b);
PRIVATE BOOL md2_path_of(
    char *bf,
    size_t bfsize,
    const char *topic_directory,
    const char *key,
    const char *file_id
);
PRIVATE json_t *read_key_purged(
    hgobj gobj,
    const char *key_directory,
    BOOL say,
    int *read_errno
);
PRIVATE void flag_key_purged_unreadable(
    hgobj gobj,
    json_t *key_cache,
    const char *topic_directory,
    const char *key,
    int read_errno
);
PRIVATE int remove_purged_files(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    json_t *file_ids
);
PRIVATE json_int_t purge_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t,
    const char *archive_directory
);
PRIVATE int check_archive_directory(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *archive_directory
);
PRIVATE int archive_purged_files(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *file_ids,
    json_int_t base_before,
    json_int_t rows,
    uint64_t purge_t,
    const char *archive_directory,
    char *batch_path,
    size_t batch_path_size
);
PRIVATE void mark_batch_ready(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const char *archive_directory,
    const char *batch_path
);
PRIVATE json_t *key_cache_stamp(json_t *topic, const char *key);
PRIVATE void forget_segments_of_key(json_t *topic, const char *key);
PRIVATE void retake_segments_of_key(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE void retake_segments_after_purge(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE BOOL tranger2_match_metadata(
    const match_cond_t *mc,
    json_int_t purged,
    json_int_t total_rows,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    BOOL t_ordered,
    BOOL *end
);
PRIVATE fs_event_t *monitor_disks_directory_by_master(
    hgobj gobj,
    yev_loop_h yev_loop,
    json_t *tranger,
    json_t *topic
);
PRIVATE int master_fs_callback(fs_event_t *fs_event);
PRIVATE int claim_rt_disk_directory(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *id,
    const char *creator
);
PRIVATE fs_event_t *monitor_rt_disk_by_client(
    hgobj gobj,
    yev_loop_h yev_loop,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *id
);
PRIVATE int client_fs_callback(fs_event_t *fs_event);
PRIVATE int master_to_update_client_load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list, // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *record      // must be owned
);
PRIVATE json_int_t update_new_records_from_disk(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    char *filename,
    const char *rt_id,
    const struct stat *pin, // the md2 of the life read (its link, open); NULL: by path
    int life_md2_fd         // the md2 descriptor already checked to be `pin`, or -1
);
PRIVATE int consume_link_by_fd(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    int dir_fd,
    const char *key,
    const char *link_name
);
PRIVATE int scan_key_dir_by_fd(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    int dir_fd,
    const char *key
);
PRIVATE json_int_t publish_new_rt_disk_records(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *old_file_cache,
    json_t *new_file_cache,
    json_int_t file_base,
    const char *rt_id
);

PRIVATE int update_key_by_hard_link(
    hgobj gobj,
    json_t *tranger,
    char *path // WARNING path modified
);
typedef enum {
    DELETE_FIRST_HEARD = 1, // a sequence above what was applied: the key is forgotten
    DELETE_KNOWN,           // applied before (by another feed, or made here in a master)
    DELETE_TOLD,            // told to this feed at its last overflow: nothing to do
} delete_heard_t;
typedef struct {    // who a key directory is: another one made under its path is not it
    json_int_t wd;      // its watch, whose descriptor is that very directory; -1: none
    json_int_t ino;     // without a descriptor (wd -1): inode and birth, by path
    json_int_t bsec;
    json_int_t bnsec;
} dir_id_t;
typedef struct {
    dir_id_t id;
    BOOL alive;
} seen_dir_t;
PRIVATE void client_key_deleted(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *deleted_key,
    delete_heard_t heard
);
PRIVATE json_t *feed_of_watcher(
    json_t *watched_topic,
    fs_event_t *fs_event
);
PRIVATE void key_delete_ref(
    const char *key,
    char *bf,
    size_t bfsize
);
PRIVATE void open_delete_seq(
    hgobj gobj,
    json_t *tranger,
    json_t *topic
);
PRIVATE void sweep_left_delete_signals(
    hgobj gobj,
    json_t *topic,
    const char *feed_path
);
PRIVATE void name_delete_ref(
    json_t *topic,
    const char *ref,
    const char *key
);
PRIVATE BOOL parse_delete_signal(
    const char *name,
    json_int_t *seq,
    char *ref,
    size_t refsize
);
PRIVATE delete_heard_t hear_delete_signal(
    json_t *topic,
    json_t *disk,
    const char *ref,
    json_int_t seq
);
PRIVATE BOOL key_of_delete_ref(
    json_t *topic,
    const char *ref,
    char *bf,
    size_t bfsize
);
PRIVATE const char *long_key_of_ref(
    json_t *topic,
    const char *ref
);
PRIVATE BOOL key_is_publishing(json_t *topic, const char *key);
PRIVATE void drop_feed_marks_upto(json_t *topic, const char *key, const char *upto);
PRIVATE void drop_gone_head_cells(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE void carry_renumbered(json_t *topic, const char *key, json_t *new_key_cache);
PRIVATE void sweep_deleted_keys_left(hgobj gobj, const char *topic_dir);
PRIVATE unsigned long long process_start_time(pid_t pid);
PRIVATE unsigned long long own_process_start_time(void);
PRIVATE int build_closing_path(char *closing_path, size_t size, const char *topic_directory);
PRIVATE void remove_closing_directory(hgobj gobj, const char *closing_path);
PRIVATE BOOL parse_purge_signal(
    const char *name,
    char *ref,
    size_t refsize
);
PRIVATE void apply_purge_of_master(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE void check_purge_before_read(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
);
PRIVATE void apply_delete_made_here(
    json_t *topic,
    const char *key,
    json_int_t seq
);
PRIVATE void start_feed_delete_seq(
    json_t *topic,
    json_t *disk
);
PRIVATE void prune_deletes_applied(
    json_t *topic
);
PRIVATE void defer_key_dir_scan(
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *key,
    uint64_t at,
    int wd
);
PRIVATE void place_new_key_dir_scans(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    uint64_t reached
);
PRIVATE void place_key_dir_scan(
    json_t *disk,
    const char *key,
    uint64_t at,
    uint64_t until,
    const dir_id_t *seen
);
PRIVATE void run_due_key_dir_scans(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    uint64_t reached
);
PRIVATE BOOL key_dir_scan_waits(
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *key
);
PRIVATE void owe_key_dir_scan(
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *key,
    const dir_id_t *seen,
    BOOL relook,
    int err
);
PRIVATE void run_owed_key_dir_scans(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event
);
PRIVATE BOOL errno_is_transient(int err);
PRIVATE char *format_path(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *fmt,
    ...
) __attribute__((format(printf, 4, 5)));
PRIVATE void tell_deletes_lost_in_overflow(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event
);

PRIVATE int scan_disks_key_for_new_file(
    hgobj gobj,
    json_t *tranger,
    char *path
);

PRIVATE int scan_content_in_parts(
    hgobj gobj,
    int content_fd,
    const char *content_path,
    uint64_t offset,
    uint64_t size,
    BOOL zeros,
    BOOL *pnul,
    BOOL *pnonzero
);
PRIVATE tr2_keyring_t *tranger_keyring(json_t *tranger);
PRIVATE tr2_keyring_t *keyring_of_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *topic_name,
    const char *key,
    int *pwhy
);
PRIVATE int cipher_open(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const char *file_id,
    uint64_t offset,
    uint64_t t,
    uint64_t tm,
    const uint8_t *frame,
    size_t frame_len,
    char *plain
);
PRIVATE json_t *tranger_of_path(const char *path);
PRIVATE tr2_keyring_t *group_keyring(hgobj gobj, json_t *tranger, const char *group, BOOL make);
PRIVATE void forget_group_keyrings(json_t *tranger);
PRIVATE void unregister_keyring(tr2_keyring_t *keyring);
PRIVATE void apply_store_cipher(json_t *tranger, json_t *topic);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE uint64_t md_write_gen = 0;  // raised by every write of md2 rows: see md_block_t
PRIVATE BOOL old_files_not_looked_at = FALSE;    // the open of some key skipped old files: time_of_contents_on_disk()
PRIVATE BOOL content_short_seen = FALSE;    // some file of this process had less content than its rows say
PRIVATE uint8_t small_frame[2048];  // the frame of a usual encrypted record: no block for it
PRIVATE uint64_t feed_close_gen = 0; // raised by every close of a feed: see feed_closed()

/*
 *  The keyrings of the trangers of this process, by the directory of their
 *  store: the checks that have a path and no tranger (the torn tail of a
 *  md2 file) find the keyring of a content file here. See
 *  tranger2_set_keys() and keyring_of_path(). It grows with the stores
 *  with keys of the process, and it is freed when the last one goes.
 */
#define KEYRING_TRANGERS    4       // the slots it starts with, and grows by
#define CIPHER_MARKER       "__timeranger2__.encrypted"
typedef struct {
    char *directory;        // gbmem
    tr2_keyring_t *keyring; // owned by its tranger
    json_t *tranger;        // NOT owned: the tranger of the keyring
} keyring_slot_t;
PRIVATE keyring_slot_t *keyring_registry = NULL;    // gbmem
PRIVATE int keyring_registry_size = 0;

/*
 *  The cipher, known only through its functions: set by the first
 *  tranger2_set_keys() of the process. NULL: no store of this process has
 *  keys. See tranger2_install_keyring().
 */
PRIVATE const tr2_cipher_ops_t *cipher_ops = NULL;

/***************************************************************************
 *  Startup TimeRanger database
 ***************************************************************************/
PUBLIC json_t *tranger2_startup(
    hgobj gobj,
    json_t *jn_tranger, // owned, See tranger2_json_desc for parameters
    yev_loop_h yev_loop
)
{
    json_t *tranger = create_json_record(gobj, tranger2_json_desc); // no master by default
    json_object_update_existing(tranger, jn_tranger);
    json_object_set_new(tranger, "gobj", json_integer((json_int_t)(uintptr_t)gobj));
    JSON_DECREF(jn_tranger)

    char path[PATH_MAX];
    if(1) {
        const char *path_ = kw_get_str(gobj, tranger, "path", "", KW_REQUIRED);
        if(empty_string(path_)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot startup TimeRanger. What path?",
                NULL
            );
            json_decref(tranger);
            return 0;
        }
        if(!build_path(path, sizeof(path), path_, "", NULL)) { // I want to modify the path
            json_decref(tranger);
            return 0;   // Error already logged
        }
    }

    const char *database = kw_get_str(gobj, tranger, "database", "", KW_REQUIRED);
    if(empty_string(database)) {
        database = pop_last_segment(path);
        if(empty_string(database)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot startup TimeRanger. What database?",
                NULL
            );
            json_decref(tranger);
            return 0;
        }
        json_object_set_new(tranger, "path", json_string(path));
        json_object_set_new(tranger, "database", json_string(database));
    }

    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory), path, database, NULL)) {
        json_decref(tranger);
        return 0;   // Error already logged: the store is not made in the directory above
    }
    kw_set_dict_value(gobj, tranger, "directory", json_string(directory));

    /*-------------------------------------*
     *  Build database directory and
     *  __timeranger2__.json metadata file
     *-------------------------------------*/
    log_opt_t on_critical_error = kw_get_int(
        gobj,
        tranger,
        "on_critical_error",
        0,
        KW_REQUIRED
    );
    BOOL master = kw_get_bool(
        gobj,
        tranger,
        "master",
        0,
        KW_REQUIRED|KW_WILD_NUMBER
    );

    int fd = -1;
    BOOL metadata_exists = file_exists(directory, "__timeranger2__.json");
    if(metadata_exists && master) {
        /*
         *  Empty: the write of a first open did not end (a full disk, a
         *  crash between its create and its write). A master makes it again,
         *  as if it were not there. Up to 7.30.18 the store never opened
         *  again: "bad json" at each try, with the disk back.
         */
        char metadata_path[PATH_MAX];
        struct stat st;
        if(build_path(metadata_path, sizeof(metadata_path), directory, "__timeranger2__.json", NULL) &&
                stat(metadata_path, &st) == 0 && st.st_size == 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "__timeranger2__.json is empty (its first write did not end): made again",
                "path",         "%s", directory,
                NULL
            );
            /*
             *  Its mode may be 0440 already: the chmod of its save reached
             *  the disk and its data did not. Up to 7.30.19 the write of
             *  the new one failed there (EACCES) and the yuno exited.
             */
            if(chmod(metadata_path, (mode_t)kw_get_int(gobj, tranger, "rpermission", 0660, KW_REQUIRED)) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot make the empty __timeranger2__.json writable",
                    "path",         "%s", metadata_path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            }
            metadata_exists = FALSE;
        }
    }
    if(metadata_exists) {
        /*
         *  Pass on_critical_error here, NOT LOG_NONE — this is the single-master
         *  guard, and the level and the exit are the SAME knob. When a store is
         *  already locked, this exclusive probe fails and logs a CRITICAL; with
         *  the default on_critical_error == 2 (LOG_OPT_EXIT_ZERO) that CRITICAL
         *  calls exit(0) *inside the log*, before the non-master fallback below
         *  is even reached. exit(0) is deliberate: the watcher does not relaunch
         *  a clean exit, so a second instance that loses the lock stays down and
         *  exactly one master owns the store. Silencing this probe (LOG_NONE
         *  drops both the log and the EXIT_ZERO bit) would let that second
         *  instance fall through and run as a rogue non-master. The fallback is
         *  reached only for stores configured on_critical_error == 0 (read-only
         *  replicas that are meant to run non-master); test_tranger_startup
         *  drives it with LOG_OPT_TRACE_STACK so it can exercise that path
         *  without exiting.
         */
        json_t *jn_disk_tranger = load_persistent_json(
            gobj,
            directory,
            "__timeranger2__.json",
            on_critical_error,
            &fd,
            master? TRUE:FALSE, //exclusive
            TRUE // silence
        );
        if(!jn_disk_tranger) {
            // If can't open in exclusive mode then be a not master
            jn_disk_tranger = load_persistent_json(
                gobj,
                directory,
                "__timeranger2__.json",
                on_critical_error,
                &fd,
                FALSE, // exclusive
                TRUE // silence
            );
            if(jn_disk_tranger) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Open as not master, __timeranger2__.json locked",
                    "path",         "%s", directory,
                    NULL
                );
            } else {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Cannot open __timeranger__",
                    "path",         "%s", directory,
                    NULL
                );
                json_decref(tranger);
                return 0;
            }
            master = FALSE;
            json_object_set_new(tranger, "master", json_false());
        }
        json_object_update_existing(tranger, jn_disk_tranger);
        json_decref(jn_disk_tranger);

    } else { // __timeranger2__.json not exist
        if(!master) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot startup TimeRanger. __timeranger2__.json not found and not master",
                "path",         "%s", directory,
                NULL
            );
            json_decref(tranger);
            return 0;
        }
        /*
         *  I'm MASTER and  __timeranger2__.json not exist, create it
         */
        const char *filename_mask = kw_get_str(gobj, tranger, "filename_mask", "%Y-%m-%d", KW_REQUIRED);
        int xpermission = (int)kw_get_int(gobj, tranger, "xpermission", 02770, KW_REQUIRED);
        int rpermission = (int)kw_get_int(gobj, tranger, "rpermission", 0660, KW_REQUIRED);

        json_t *jn_tranger_ = json_object();
        kw_get_str(gobj, jn_tranger_, "filename_mask", filename_mask, KW_CREATE);
        kw_get_int(gobj, jn_tranger_, "rpermission", rpermission, KW_CREATE);
        kw_get_int(gobj, jn_tranger_, "xpermission", xpermission, KW_CREATE);
        save_json_to_file(
            gobj,
            directory,
            "__timeranger2__.json",
            xpermission,
            rpermission,
            on_critical_error,
            TRUE,   //create
            TRUE,  //only_read
            jn_tranger_  // owned
        );
        // Re-open
        json_t *jn_disk_tranger = load_persistent_json(
            gobj,
            directory,
            "__timeranger2__.json",
            on_critical_error,
            &fd,
            TRUE, //exclusive
            TRUE // silence
        );
        if(!jn_disk_tranger) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Cannot create __timeranger2__.json",
                "path",         "%s", directory,
                NULL
            );
            json_decref(tranger);
            return 0;
        }

        json_object_update_existing(tranger, jn_disk_tranger);
        json_decref(jn_disk_tranger);

        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Creating __timeranger2__.json",
            "path",         "%s", directory,
            NULL
        );
    }

    /*
     *  Load Only read, volatil, defining in run-time
     */
    kw_set_dict_value(gobj, tranger, "fd_opened_files", json_object());
    kw_set_dict_value(gobj, tranger, "topics", json_object());
    kw_set_subdict_value(gobj, tranger, "fd_opened_files", "__timeranger2__.json", json_integer(fd));
    kw_set_dict_value(gobj, tranger, "yev_loop", json_integer((json_int_t)(uintptr_t)yev_loop));

    *fd_cache_room(tranger) = 0;    // a tranger gone had this address: counted at the first open

    /*
     *  A store that was given keys to encrypt with keeps a marker: opened
     *  again without them, it refuses its appends. It never writes plain
     *  records because a key file was lost or a config forgot it.
     */
    if(file_exists(directory, CIPHER_MARKER)) {
        json_object_set_new(tranger, "cipher_required", json_true());
    }

    return tranger;
}

/***************************************************************************
 *  Close TimeRanger database
 *  Close topics without remove memory to give time to close yev_events
 ***************************************************************************/
PUBLIC int tranger2_stop(json_t *tranger)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    const char *key;
    json_t *jn_value;
    void *temp;
    json_t *jn_topics = kw_get_dict(gobj, tranger, "topics", 0, KW_REQUIRED);
    json_object_foreach_safe(jn_topics, temp, key, jn_value) {
        tranger2_close_topic(tranger, key);
    }

    /*
     *  A closed fd is marked -1: the number is free for anybody from now
     *  on, and a second stop closed whatever took it.
     */
    json_t *opened_files = kw_get_dict(gobj, tranger, "fd_opened_files", 0, KW_REQUIRED);
    json_object_foreach(opened_files, key, jn_value) {
        /*  The value of the iteration, not the key read again as a path: a
         *  file name with '`' answered the default 0, and close(0).  */
        int fd = json_is_integer(jn_value)? (int)json_integer_value(jn_value) : -1;
        if(fd >= 0) {
            close(fd);
        }
        json_object_set_new(opened_files, key, json_integer(-1));
    }
    json_object_set_new(tranger, "__closed__", json_true());

    tr2_sync_free(tranger_sync(tranger));
    json_object_del(tranger, "__sync__");

    return 0;
}

/***************************************************************************
 *  A tranger used again after tranger2_stop() is alive again: its shutdown
 *  must close what it opens from now on. And a master gave its lock back
 *  at the stop, so it takes it again, or it is not the master any more --
 *  another process may have taken the store meanwhile.
 *
 *  When another process HOLDS the lock (flock() says EWOULDBLOCK), that is
 *  the startup's single-master conflict, and it is answered the same way,
 *  with the same knob: a CRITICAL at `on_critical_error`. With a yuno's
 *  default (LOG_OPT_EXIT_ZERO) the process exits(0) inside the log and
 *  stays down, like a second instance at the startup; the other process
 *  owns the store. Any OTHER failure to take it -- the lock file cannot be
 *  opened (EMFILE, ENOENT...), flock() fails otherwise (ENOLCK, EINTR) --
 *  says nothing of another master: it is an ERROR and the process goes on.
 *  Either way the tranger goes on as a replica: `master` false, and
 *  `master_lost` true to say why. It reads, and every write refuses
 *  (tranger_is_master).
 *
 *  A demoted master never takes the lock again, not even once it is free:
 *  what it holds in memory (the caches of its topics, the lists a treedb
 *  opened as master, rt_mem and not rt_disk) did not follow what the other
 *  master wrote meanwhile, and appending on top of it would number rows
 *  that exist. To be the master again it is shut down and started again
 *  (tranger2_shutdown() + tranger2_startup()), which reads the store anew.
 *
 *  Only the lock is taken: the tranger's settings were read at the startup.
 ***************************************************************************/
PRIVATE void revive_stopped_tranger(hgobj gobj, json_t *tranger)
{
    if(!json_is_true(json_object_get(tranger, "__closed__"))) {
        return;     // on the hot path of every append: no kw path lookup
    }
    json_object_del(tranger, "__closed__");

    if(!json_boolean_value(json_object_get(tranger, "master"))) {
        return;
    }

    const char *directory = kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED);
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), directory, "__timeranger2__.json", NULL)) {
        json_object_set_new(tranger, "master", json_false());
        json_object_set_new(tranger, "master_lost", json_true());
        return;     // Error already logged: the lock file cannot be named, go on as not master
    }

    log_opt_t on_critical_error = (log_opt_t)kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED);

    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        /*
         *  Not a conflict: nobody is known to hold the store (EMFILE,
         *  ENOENT, EACCES...). An ERROR, and a replica: exiting here, with
         *  a yuno's default, would leave the store with no master and the
         *  yuno down, not relaunched.
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Master lock NOT retaken after a stop: cannot open the lock file, go on as not master",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        json_object_set_new(tranger, "master", json_false());
        json_object_set_new(tranger, "master_lost", json_true());
        return;
    }
    if(flock(fd, LOCK_EX|LOCK_NB) < 0) {
        int err = errno;
        close(fd);
        if(err == EWOULDBLOCK || err == EAGAIN) {
            /*
             *  Another process holds the store: the startup's conflict
             */
            gobj_log_critical(gobj, on_critical_error,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Master lock NOT retaken after a stop: another process holds it, go on as not master",
                "path",         "%s", path,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
        } else {
            /*
             *  ENOLCK, EINTR...: nobody is known to hold it, as above
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Master lock NOT retaken after a stop: flock() FAILED, go on as not master",
                "path",         "%s", path,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
        }
        json_object_set_new(tranger, "master", json_false());
        json_object_set_new(tranger, "master_lost", json_true());
        return;
    }
    kw_set_subdict_value(gobj, tranger, "fd_opened_files", "__timeranger2__.json", json_integer(fd));
}

/***************************************************************************
 *  May this tranger write? Asked by every write path BEFORE it writes: a
 *  stopped master takes its lock again first (revive_stopped_tranger), and
 *  the answer is what it holds NOW. (7.25.4: it was read from the
 *  `master` of the stop, and tranger2_create_topic() wrote the topic files
 *  into the store of the process that had taken it meanwhile.)
 ***************************************************************************/
PRIVATE BOOL tranger_is_master(hgobj gobj, json_t *tranger)
{
    revive_stopped_tranger(gobj, tranger);
    return json_boolean_value(json_object_get(tranger, "master"))? TRUE: FALSE;
}

/***************************************************************************
 *  Shutdown TimeRanger database
 ***************************************************************************/
PUBLIC int tranger2_shutdown(json_t *tranger)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    BOOL __closed__ = kw_get_bool(gobj, tranger, "__closed__", 0, 0);
    if(!__closed__) {
        tranger2_stop(tranger);
    }
    forget_group_keyrings(tranger);
    tr2_keyring_t *keyring = tranger_keyring(tranger);
    if(keyring) {
        unregister_keyring(keyring);
        cipher_ops->destroy(keyring);
    }
    JSON_DECREF(tranger)
    return 0;
}

/***************************************************************************
 *  The keyring of a tranger, or NULL
 ***************************************************************************/
PRIVATE tr2_keyring_t *tranger_keyring(json_t *tranger)
{
    return (tr2_keyring_t *)(size_t)json_integer_value(json_object_get(tranger, "__keyring__"));
}

/***************************************************************************
 *  The tranger with keys of the store that holds `path` (a file of a
 *  topic), or NULL
 ***************************************************************************/
PRIVATE json_t *tranger_of_path(const char *path)
{
    for(int i = 0; i < keyring_registry_size; i++) {
        const char *directory = keyring_registry[i].directory;
        if(!directory) {
            continue;
        }
        size_t len = strlen(directory);
        if(strncmp(path, directory, len) == 0 && path[len] == '/') {
            return keyring_registry[i].tranger;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Take a keyring out of the registry
 ***************************************************************************/
PRIVATE void unregister_keyring(tr2_keyring_t *keyring)
{
    BOOL in_use = FALSE;
    for(int i = 0; i < keyring_registry_size; i++) {
        if(keyring_registry[i].keyring == keyring) {
            GBMEM_FREE(keyring_registry[i].directory)
            keyring_registry[i].keyring = NULL;
            keyring_registry[i].tranger = NULL;
        }
        if(keyring_registry[i].directory) {
            in_use = TRUE;
        }
    }
    if(!in_use) {
        GBMEM_FREE(keyring_registry)
        keyring_registry_size = 0;
    }
}

/***************************************************************************
 *  A slot of the registry for a keyring: the one of `old_keyring`, a free
 *  one, or a new one (the registry grows). Return -1 with no memory
 *  (logged).
 ***************************************************************************/
PRIVATE int keyring_slot(tr2_keyring_t *old_keyring)
{
    int slot = -1;
    for(int i = 0; i < keyring_registry_size; i++) {
        if(old_keyring && keyring_registry[i].keyring == old_keyring) {
            return i;
        }
        if(slot < 0 && !keyring_registry[i].directory) {
            slot = i;
        }
    }
    if(slot >= 0) {
        return slot;
    }

    int size = keyring_registry_size + KEYRING_TRANGERS;
    keyring_slot_t *registry = gbmem_malloc(sizeof(keyring_slot_t) * size);
    if(!registry) {
        return -1;  // Error already logged
    }
    memset(registry, 0, sizeof(keyring_slot_t) * size);
    if(keyring_registry) {
        memcpy(registry, keyring_registry, sizeof(keyring_slot_t) * keyring_registry_size);
        gbmem_free(keyring_registry);
    }
    slot = keyring_registry_size;
    keyring_registry = registry;
    keyring_registry_size = size;
    return slot;
}

/***************************************************************************
 *  A store that encrypts (the "encrypt" of its keys, or the marker that an
 *  earlier encrypt left: "cipher_required") writes every new record
 *  encrypted: its open topics carry sf_cipher_record in memory, marked
 *  "cipher_by_store" so that it can be taken back. Without keys the
 *  appends are then refused. The
 *  topic_desc.json of the topic is not written: a topic created with
 *  sf_cipher_record keeps its own bit whatever the store does.
 ***************************************************************************/
PRIVATE void apply_store_cipher(json_t *tranger, json_t *topic)
{
    BOOL encrypt = json_is_true(json_object_get(tranger, "cipher_records")) ||
        json_is_true(json_object_get(tranger, "cipher_required"));
    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    BOOL by_store = json_is_true(json_object_get(topic, "cipher_by_store"));

    if(encrypt && !(system_flag & sf_cipher_record)) {
        json_object_set_new(topic, "system_flag", json_integer(system_flag | sf_cipher_record));
        json_object_set_new(topic, "cipher_by_store", json_true());
    } else if(!encrypt && by_store) {
        json_object_set_new(topic, "system_flag", json_integer(system_flag & ~sf_cipher_record));
        json_object_del(topic, "cipher_by_store");
    }
}

/***************************************************************************
 *  A name of a group is the name of its file of keys: not empty, no '/',
 *  no leading '.', and room for ".keys". See the header.
 ***************************************************************************/
PUBLIC BOOL tranger2_group_name_ok(const char *group)
{
    if(empty_string(group) || group[0] == '.' || strchr(group, '/') ||
            strlen(group) > NAME_MAX - 8) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The name of a topic in its encrypted records (the info of their data
 *  key and their associated data): the "topic_name" of its topic_desc.json.
 *  It is not the name of its directory, nor the name it was opened with:
 *  a directory that was renamed (tranger2_backup_topic() does it) keeps
 *  its topic_desc.json, and its records are still read. The append, the
 *  read and the check of a torn tail take the name from here, so that
 *  they agree in every topic.
 ***************************************************************************/
PRIVATE const char *cipher_topic_name(json_t *topic)
{
    const char *name = json_string_value(json_object_get(topic, "topic_name"));
    return name? name: "";
}

/***************************************************************************
 *  cipher_topic_name() of the open topic of a directory, for the checks
 *  that have a path and no topic. `tranger`: the one of the store, or NULL.
 *  `topic_name` is the answer when the tranger has no such topic open.
 ***************************************************************************/
PRIVATE const char *cipher_topic_name_of_directory(
    json_t *tranger,
    const char *topic_directory,
    const char *topic_name
)
{
    const char *name;
    json_t *topic;
    json_object_foreach(json_object_get(tranger, "topics"), name, topic) {
        const char *directory = json_string_value(json_object_get(topic, "directory"));
        if(directory && strcmp(directory, topic_directory) == 0) {
            return cipher_topic_name(topic);
        }
    }
    return topic_name;
}

/***************************************************************************
 *  The text of a group id, as the key of "cipher_group_ids"
 ***************************************************************************/
PRIVATE void group_id_text(const uint8_t *id, char *bf, size_t bfsize)
{
    static const char digits[] = "0123456789abcdef";
    size_t n = 0;
    for(int i = 0; i < TR2_GROUP_ID_SIZE && n + 2 < bfsize; i++) {
        bf[n++] = digits[id[i] >> 4];
        bf[n++] = digits[id[i] & 0x0F];
    }
    bf[n] = 0;
}

/***************************************************************************
 *  The group of a key of a topic, or NULL: its records are of the store.
 *  First what was said for the key (tranger2_set_key_group()), then for
 *  the topic (tranger2_set_topic_group(); "{key}" is the group named as
 *  the key), then the resolver of the tranger. `bf` (NAME_MAX+1) holds the
 *  name when the resolver gives it.
 ***************************************************************************/
PRIVATE const char *resolve_group(
    json_t *tranger,
    json_t *topic,
    const char *topic_name,
    const char *key,
    char *bf,
    size_t bfsize
)
{
    const char *group = json_string_value(
        json_object_get(
            json_object_get(json_object_get(tranger, "cipher_key_groups"), topic_name),
            key
        )
    );
    if(group) {
        return empty_string(group)? NULL: group;    // "": of the store, said for the key
    }
    group = json_string_value(
        json_object_get(json_object_get(tranger, "cipher_topic_groups"), topic_name)
    );
    if(!empty_string(group)) {
        return strcmp(group, "{key}") == 0? key: group;
    }
    tranger2_group_resolver_t resolver = (tranger2_group_resolver_t)(size_t)json_integer_value(
        json_object_get(tranger, "__group_resolver__")
    );
    if(resolver) {
        void *user_data = (void *)(size_t)json_integer_value(
            json_object_get(tranger, "__group_resolver_data__")
        );
        bf[0] = 0;
        if(resolver(tranger, topic_name, key, bf, bfsize, user_data) == 0 && bf[0]) {
            return bf;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Were the keys of a group deleted? tranger2_keys_file_delete() leaves a
 *  mark beside the file (TR2_GONE_SUFFIX). The mark of a group that has
 *  keys again says nothing: ask only when there is no file of keys.
 ***************************************************************************/
PRIVATE BOOL group_is_gone(json_t *tranger, const char *group)
{
    const char *directory = json_string_value(json_object_get(tranger, "cipher_groups_dir"));
    if(empty_string(directory) || !tranger2_group_name_ok(group)) {
        return FALSE;
    }
    char filename[NAME_MAX + 1];
    char path[PATH_MAX];
    snprintf(filename, sizeof(filename), "%s" TR2_GONE_SUFFIX, group);
    if(!build_path(path, sizeof(path), directory, filename, NULL)) {
        return FALSE;   // Error already logged
    }
    return access(path, F_OK) == 0? TRUE: FALSE;
}

/***************************************************************************
 *  The keyring of a group, loaded from its file of keys the first time
 *  (<cipher_groups_dir>/<group>.keys) and kept. With `make` (an append)
 *  and the autocreate of the directory, a NEW group with no file gets one.
 *  A group whose keys were deleted does not: new keys under the same id
 *  and version make its old records look changed, and each new record would
 *  be acknowledged behind a history that no list loads.
 *  NULL: the group is locked (no file), or its file does not load (logged).
 ***************************************************************************/
PRIVATE tr2_keyring_t *group_keyring(hgobj gobj, json_t *tranger, const char *group, BOOL make)
{
    json_t *jn_keyrings = json_object_get(tranger, "__group_keyrings__");
    tr2_keyring_t *keyring = (tr2_keyring_t *)(size_t)json_integer_value(
        json_object_get(jn_keyrings, group)
    );
    if(keyring) {
        return keyring;
    }
    const char *directory = json_string_value(json_object_get(tranger, "cipher_groups_dir"));
    if(empty_string(directory) || !cipher_ops || !jn_keyrings || !tranger2_group_name_ok(group)) {
        return NULL;
    }

    char filename[NAME_MAX + 1];
    char path[PATH_MAX];
    snprintf(filename, sizeof(filename), "%s" TR2_KEYS_SUFFIX, group);
    if(!build_path(path, sizeof(path), directory, filename, NULL)) {
        return NULL;    // Error already logged
    }
    if(access(path, F_OK) != 0) {
        if(!make || !json_is_true(json_object_get(tranger, "cipher_groups_autocreate")) ||
                !json_is_true(json_object_get(tranger, "master")) ||
                group_is_gone(tranger, group)) {
            return NULL;    // a locked group
        }
        if(cipher_ops->make_file(gobj, path) < 0) {
            return NULL;    // Error already logged
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Keys of a group created at its first record",
            "group",        "%s", group,
            "path",         "%s", path,
            NULL
        );
    }

    uint8_t id[TR2_GROUP_ID_SIZE];
    char id_text[2*TR2_GROUP_ID_SIZE + 1];
    if(cipher_ops->group_id(gobj, group, id) < 0) {
        return NULL;    // Error already logged
    }
    group_id_text(id, id_text, sizeof(id_text));
    const char *same_id = json_string_value(
        json_object_get(json_object_get(tranger, "cipher_group_ids"), id_text)
    );
    if(same_id && strcmp(same_id, group) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Two groups of the store have the same id: the second one is not used, rename it",
            "group",        "%s", group,
            "other",        "%s", same_id,
            NULL
        );
        return NULL;
    }

    keyring = cipher_ops->load(gobj, path, group);
    if(!keyring) {
        return NULL;    // Error already logged
    }
    json_object_set_new(jn_keyrings, group, json_integer((json_int_t)(size_t)keyring));
    json_object_set_new(json_object_get(tranger, "cipher_group_ids"), id_text, json_string(group));
    return keyring;
}

/***************************************************************************
 *  The name of the group of an id (the one a frame carries), or NULL. An
 *  id that is not known is looked for among the files of the directory of
 *  the groups, read again only when the directory changed.
 ***************************************************************************/
PRIVATE const char *group_of_id(hgobj gobj, json_t *tranger, const uint8_t *id)
{
    char id_text[2*TR2_GROUP_ID_SIZE + 1];
    group_id_text(id, id_text, sizeof(id_text));
    json_t *jn_ids = json_object_get(tranger, "cipher_group_ids");
    const char *group = json_string_value(json_object_get(jn_ids, id_text));
    if(group) {
        return group;
    }

    const char *directory = json_string_value(json_object_get(tranger, "cipher_groups_dir"));
    struct stat st;
    if(empty_string(directory) || !cipher_ops || !jn_ids) {
        return NULL;    // a store with no groups: its caller says it
    }
    if(stat(directory, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot list the directory of the keys of the groups: the records of a group not used yet are not read",
            "path",         "%s", directory,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }
    json_int_t stamp = (json_int_t)st.st_mtim.tv_sec*1000000000LL + (json_int_t)st.st_mtim.tv_nsec;
    if(stamp == json_integer_value(json_object_get(tranger, "cipher_groups_dir_stamp"))) {
        return NULL;    // read already, and the id was not there
    }

    DIR *dp = opendir(directory);
    if(!dp) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot list the directory of the keys of the groups: the records of a group not used yet are not read",
            "path",         "%s", directory,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }
    struct dirent *entry;
    while((entry = readdir(dp)) != NULL) {
        size_t len = strlen(entry->d_name);
        if(entry->d_name[0] == '.' || len <= 5 || strcmp(entry->d_name + len - 5, ".keys") != 0) {
            continue;   // not a file of keys
        }
        char name[NAME_MAX + 1];
        snprintf(name, sizeof(name), "%.*s", (int)(len - 5), entry->d_name);
        uint8_t file_id[TR2_GROUP_ID_SIZE];
        char file_id_text[2*TR2_GROUP_ID_SIZE + 1];
        if(cipher_ops->group_id(gobj, name, file_id) < 0) {
            continue;   // Error already logged
        }
        group_id_text(file_id, file_id_text, sizeof(file_id_text));
        if(!json_object_get(jn_ids, file_id_text)) {
            json_object_set_new(jn_ids, file_id_text, json_string(name));
        }
    }
    closedir(dp);
    json_object_set_new(tranger, "cipher_groups_dir_stamp", json_integer(stamp));

    return json_string_value(json_object_get(jn_ids, id_text));
}

/***************************************************************************
 *  Forget the keyrings of the groups: each one is read again from its
 *  file at its next record
 ***************************************************************************/
PRIVATE void forget_group_keyrings(json_t *tranger)
{
    json_t *jn_keyrings = json_object_get(tranger, "__group_keyrings__");
    const char *group;
    json_t *jn_keyring;
    json_object_foreach(jn_keyrings, group, jn_keyring) {
        tr2_keyring_t *keyring = (tr2_keyring_t *)(size_t)json_integer_value(jn_keyring);
        if(keyring && cipher_ops) {
            cipher_ops->destroy(keyring);
        }
    }
    if(jn_keyrings) {
        json_object_clear(jn_keyrings);
    }
    json_t *jn_ids = json_object_get(tranger, "cipher_group_ids");
    if(jn_ids) {
        json_object_clear(jn_ids);
    }
    json_object_del(tranger, "cipher_groups_dir_stamp");
}

/***************************************************************************
 *  The keyring that encrypts the records of a key: the one of the group of
 *  the key when it has one, else the one of the store.
 *  A key with a group is never written with the key of the store: a group
 *  that is locked refuses, and so does a group that was said in a tranger
 *  with no directory of groups ("cipher_by_group" is there when a
 *  directory was given or a group was said: a store with no groups asks
 *  nothing more). `topic_name` is the name the groups were said for.
 *  NULL when there is none, with a TR2_CIPHER_* in `*pwhy`. An append asks
 *  for it before it makes any file.
 ***************************************************************************/
PRIVATE tr2_keyring_t *keyring_of_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *topic_name,
    const char *key,
    int *pwhy
)
{
    tr2_keyring_t *keyring = tranger_keyring(tranger);
    if(!keyring || !cipher_ops) {
        *pwhy = TR2_CIPHER_NO_KEY;
        return NULL;
    }
    if(json_object_get(tranger, "cipher_by_group")) {
        char bf[NAME_MAX + 1];
        const char *group = resolve_group(tranger, topic, topic_name, key, bf, sizeof(bf));
        if(group) {
            if(!json_object_get(tranger, "cipher_groups_dir")) {
                *pwhy = TR2_CIPHER_NO_GROUPS_DIR;
                return NULL;
            }
            keyring = group_keyring(gobj, tranger, group, TRUE);
            if(!keyring) {
                *pwhy = group_is_gone(tranger, group)? TR2_CIPHER_GROUP_GONE: TR2_CIPHER_NO_KEY;
            }
        }
    }
    return keyring;
}

/***************************************************************************
 *  Decrypt a frame with the keys of a tranger (NULL: no keys), or only
 *  verify it: a frame of a group with the keyring of the group that its
 *  id names, a frame of the store with the keyring of the store.
 ***************************************************************************/
PRIVATE int cipher_open(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const char *file_id,
    uint64_t offset,
    uint64_t t,
    uint64_t tm,
    const uint8_t *frame,
    size_t frame_len,
    char *plain
)
{
    if(tr2_cipher_check_frame(frame, frame_len) < 0) {
        return TR2_CIPHER_BAD_FRAME;
    }
    if(!tranger || !cipher_ops) {
        return TR2_CIPHER_NO_KEY;
    }
    tr2_keyring_t *keyring;
    if(frame[0] == TR2_FRAME_VERSION_GROUP) {
        const char *group = group_of_id(gobj, tranger, frame + 4);
        keyring = group? group_keyring(gobj, tranger, group, FALSE): NULL;
    } else {
        keyring = tranger_keyring(tranger);
    }
    if(!keyring) {
        return TR2_CIPHER_NO_KEY;
    }
    return cipher_ops->open(gobj, keyring, topic_name, key, file_id, offset, t, tm, frame, frame_len, plain);
}

/***************************************************************************
 *  The directory of the keys of the groups of a tranger. Called by
 *  tranger2_set_groups_dir() (tr2_cipher.c), see tranger2_install_keyring().
 ***************************************************************************/
int tranger2_install_groups_dir(
    json_t *tranger,
    const char *directory,
    BOOL autocreate,
    const tr2_cipher_ops_t *ops
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    forget_group_keyrings(tranger);
    if(empty_string(directory)) {
        json_object_del(tranger, "cipher_groups_dir");
        json_object_del(tranger, "cipher_groups_autocreate");
        return 0;
    }
    struct stat st;
    if(stat(directory, &st) < 0 && errno == ENOENT && autocreate &&
            json_is_true(json_object_get(tranger, "master"))) {
        /*
         *  A master that makes the keys of its groups makes their directory
         */
        if(mkrdir(directory, 0700) < 0) {
            return -1;  // Error already logged
        }
    }
    if(stat(directory, &st) < 0 || !S_ISDIR(st.st_mode)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The directory of the keys of the groups is not a directory",
            "path",         "%s", directory,
            NULL
        );
        return -1;
    }
    if(st.st_mode & 077) {
        char mode_text[16];
        snprintf(mode_text, sizeof(mode_text), "0%o", (unsigned)(st.st_mode & 07777));
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The directory of the keys of the groups must be of its owner alone (0700): refused",
            "path",         "%s", directory,
            "mode",         "%s", mode_text,
            NULL
        );
        return -1;
    }
    /*
     *  The groups sit on the keys of the store: without them a key with
     *  no group would be written plain. Keys that do not encrypt (the way
     *  back to a plain store) take the directory too: the records of the
     *  groups are still read with it.
     */
    if(!tranger_keyring(tranger)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The groups need the keys of the store: give them first (tranger2_set_keys)",
            "path",         "%s", directory,
            NULL
        );
        return -1;
    }
    if(!cipher_ops) {
        cipher_ops = ops;
    }
    json_object_set_new(tranger, "cipher_groups_dir", json_string(directory));
    json_object_set_new(tranger, "cipher_by_group", json_true());
    json_object_set_new(tranger, "cipher_groups_autocreate", autocreate? json_true(): json_false());
    if(!json_object_get(tranger, "__group_keyrings__")) {
        json_object_set_new(tranger, "__group_keyrings__", json_object());
        json_object_set_new(tranger, "cipher_group_ids", json_object());
    }
    return 0;
}

/***************************************************************************
 *  The groups of a store. See the header.
 ***************************************************************************/
PUBLIC int tranger2_set_topic_group(json_t *tranger, const char *topic_name, const char *group)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(empty_string(topic_name) ||
            (!empty_string(group) && strcmp(group, "{key}") != 0 && !tranger2_group_name_ok(group))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot set the group of a topic: no topic, or a name that is not one of a file",
            "topic",        "%s", topic_name? topic_name: "",
            "group",        "%s", group? group: "",
            NULL
        );
        return -1;
    }
    json_t *jn_map = json_object_get(tranger, "cipher_topic_groups");
    if(empty_string(group)) {
        if(jn_map) {
            json_object_del(jn_map, topic_name);
        }
        return 0;
    }
    if(!jn_map) {
        jn_map = json_object();
        json_object_set_new(tranger, "cipher_topic_groups", jn_map);
    }
    json_object_set_new(jn_map, topic_name, json_string(group));
    json_object_set_new(tranger, "cipher_by_group", json_true());
    return 0;
}

PUBLIC int tranger2_set_key_group(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const char *group
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(empty_string(topic_name) || empty_string(key) || (group && group[0] && !tranger2_group_name_ok(group))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot set the group of a key: no topic, no key, or a name that is not one of a file",
            "topic",        "%s", topic_name? topic_name: "",
            "group",        "%s", group? group: "",
            NULL
        );
        return -1;
    }
    /*
     *  The names come from data: keys of a json, never paths
     */
    json_t *jn_topics = json_object_get(tranger, "cipher_key_groups");
    json_t *jn_map = json_object_get(jn_topics, topic_name);
    if(!group) {
        if(jn_map) {
            json_object_del(jn_map, key);
        }
        return 0;
    }
    if(!jn_topics) {
        jn_topics = json_object();
        json_object_set_new(tranger, "cipher_key_groups", jn_topics);
    }
    if(!jn_map) {
        jn_map = json_object();
        json_object_set_new(jn_topics, topic_name, jn_map);
    }
    json_object_set_new(jn_map, key, json_string(group));
    json_object_set_new(tranger, "cipher_by_group", json_true());
    return 0;
}

PUBLIC int tranger2_set_group_resolver(
    json_t *tranger,
    tranger2_group_resolver_t resolver,
    void *user_data
)
{
    if(!resolver) {
        json_object_del(tranger, "__group_resolver__");
        json_object_del(tranger, "__group_resolver_data__");
        return 0;
    }
    json_object_set_new(tranger, "__group_resolver__", json_integer((json_int_t)(size_t)resolver));
    json_object_set_new(tranger, "__group_resolver_data__", json_integer((json_int_t)(size_t)user_data));
    json_object_set_new(tranger, "cipher_by_group", json_true());
    return 0;
}

PUBLIC int tranger2_forget_group(json_t *tranger, const char *group)
{
    if(empty_string(group)) {
        forget_group_keyrings(tranger);
        return 0;
    }
    json_t *jn_keyrings = json_object_get(tranger, "__group_keyrings__");
    tr2_keyring_t *keyring = (tr2_keyring_t *)(size_t)json_integer_value(
        json_object_get(jn_keyrings, group)
    );
    if(keyring && cipher_ops) {
        cipher_ops->destroy(keyring);
    }
    if(jn_keyrings) {
        json_object_del(jn_keyrings, group);
    }
    return 0;
}

/***************************************************************************
 *  The marker of a store that encrypts (CIPHER_MARKER) says which keys it
 *  was written with, {"fingerprints": {"1": "<32 hex digits>"}}: a
 *  fingerprint of each key version, never a key.
 *  Return the fingerprints, yours: an empty dict when there is no marker,
 *  or it is empty. NULL (logged): there is one and it cannot be read.
 ***************************************************************************/
PRIVATE json_t *load_marker(hgobj gobj, const char *directory)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), directory, CIPHER_MARKER, NULL)) {
        return NULL;    // Error already logged
    }
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0 && errno == ENOENT) {
        return json_object();
    }
    struct stat st;
    if(fd < 0 || fstat(fd, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the marker of a store that encrypts: its keys cannot be checked, refused",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(fd >= 0) {
            close(fd);
        }
        return NULL;
    }
    if(st.st_size == 0) {
        close(fd);
        return json_object();
    }
    json_error_t error;
    json_t *jn_marker = json_loadfd(fd, 0, &error);
    close(fd);
    json_t *jn_fingerprints = json_incref(json_object_get(jn_marker, "fingerprints"));
    JSON_DECREF(jn_marker)
    if(!json_is_object(jn_fingerprints)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "The marker of a store that encrypts has not the fingerprints of its keys: they cannot be checked, refused",
            "path",         "%s", path,
            NULL
        );
        JSON_DECREF(jn_fingerprints)
        return NULL;
    }
    return jn_fingerprints;
}

/***************************************************************************
 *  Write the marker, whole or not at all: a file beside it, synced, then
 *  renamed, and the directory synced. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int save_marker(
    hgobj gobj,
    json_t *tranger,
    const char *directory,
    json_t *jn_fingerprints     // NOT owned
)
{
    char path[PATH_MAX];
    char tmp_path[PATH_MAX];
    if(!build_path(path, sizeof(path), directory, CIPHER_MARKER, NULL) ||
            !build_path(tmp_path, sizeof(tmp_path), directory, CIPHER_MARKER ".tmp", NULL)) {
        return -1;  // Error already logged
    }

    json_t *jn_marker = json_pack("{s:O}", "fingerprints", jn_fingerprints);
    const char *failed = NULL;
    unlink(tmp_path);   // of a master that died here
    int fd = open(
        tmp_path,
        O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,
        (mode_t)kw_get_int(gobj, tranger, "rpermission", 0660, 0)
    );
    if(fd < 0) {
        failed = "open";
    } else if(!jn_marker || json_dumpfd(jn_marker, fd, JSON_INDENT(4)) < 0) {
        failed = "write";
    } else if(fsync(fd) < 0) {
        failed = "fsync";
    }
    int err = errno;
    if(fd >= 0) {
        close(fd);
    }
    JSON_DECREF(jn_marker)
    if(!failed && rename(tmp_path, path) < 0) {
        failed = "rename";
        err = errno;
    }
    if(failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write the marker of a store that encrypts: opened again with no keys, this store would write plain records",
            "path",         "%s", path,
            "step",         "%s", failed,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        unlink(tmp_path);
        return -1;
    }

    /*
     *  The name of the marker reaches the disk now too
     */
    int dir_fd = open(directory, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(dir_fd < 0 || fsync(dir_fd) < 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot sync the directory of the store after writing its marker",
            "path",         "%s", directory,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    if(dir_fd >= 0) {
        close(dir_fd);
    }
    return 0;
}

/***************************************************************************
 *  Has a version of the keys given another fingerprint in the marker?
 *  Return 0, or -1 (logged). A version that the marker has not is new.
 ***************************************************************************/
PRIVATE int check_known_keys(
    hgobj gobj,
    const char *directory,
    json_t *jn_given,           // NOT owned
    json_t *jn_known            // NOT owned
)
{
    const char *version;
    json_t *jn_fingerprint;
    json_object_foreach(jn_given, version, jn_fingerprint) {
        json_t *jn_expected = json_object_get(jn_known, version);
        if(jn_expected && !json_equal(jn_expected, jn_fingerprint)) {
            const char *expected = json_string_value(jn_expected);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "These are not the keys of this store: a version of them is another key than the one it was written with. Refused",
                "directory",    "%s", directory,
                "version",      "%s", version,
                "fingerprint",  "%s", json_string_value(jn_fingerprint),
                "expected",     "%s", expected? expected: "",
                NULL
            );
            return -1;
        }
    }
    return 0;
}

/***************************************************************************
 *  Put a keyring in a tranger, or take it away (`keyring` NULL). Called by
 *  tranger2_set_keys() (tr2_cipher.c), which made the keyring: this file
 *  reaches the cipher only through `ops`, so a binary that never gives
 *  keys to a store does not link the crypto library. See tr2_cipher.h.
 *  `keyring` is owned. Return 0, or -1 (logged) with nothing changed.
 ***************************************************************************/
int tranger2_install_keyring(
    json_t *tranger,
    tr2_keyring_t *keyring,
    BOOL encrypt,
    const tr2_cipher_ops_t *ops
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    const char *directory = json_string_value(json_object_get(tranger, "directory"));
    tr2_keyring_t *old_keyring = tranger_keyring(tranger);

    /*
     *  Other keys under a version the store was written with (the file of
     *  another store, or a lost file made again) are refused, before
     *  anything changes: what they write is lost with the good ones, and
     *  the load of each key stops at the first of those records.
     */
    json_t *jn_given = NULL;    // {"<version>": "<fingerprint>"} of `keyring`
    json_t *jn_known = NULL;    // the same, of the marker of the store
    if(keyring && directory) {
        jn_given = ops->fingerprints(gobj, keyring);
        jn_known = jn_given? load_marker(gobj, directory): NULL;
        if(!jn_known || check_known_keys(gobj, directory, jn_given, jn_known) < 0) {
            // Error already logged
            JSON_DECREF(jn_given)
            JSON_DECREF(jn_known)
            ops->destroy(keyring);
            return -1;
        }
    }

    if(keyring) {
        /*
         *  The copy and the slot before anything is taken away: a failure
         *  leaves the store with the keys it had. The slot of the old
         *  keyring is taken again, so the registry does not go away
         *  between its unregister and the new entry.
         */
        char *directory_copy = directory? gbmem_strdup(directory): NULL;
        int slot = directory_copy? keyring_slot(old_keyring): -1;
        if(slot < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Cannot give the store its keys: no memory",
                "directory",    "%s", directory? directory: "",
                NULL
            );
            GBMEM_FREE(directory_copy)
            JSON_DECREF(jn_given)
            JSON_DECREF(jn_known)
            ops->destroy(keyring);
            return -1;
        }
        if(old_keyring) {
            GBMEM_FREE(keyring_registry[slot].directory)
            cipher_ops->destroy(old_keyring);
        }
        cipher_ops = ops;
        keyring_registry[slot].directory = directory_copy;
        keyring_registry[slot].keyring = keyring;
        keyring_registry[slot].tranger = tranger;
        json_object_set_new(
            tranger, "__keyring__", json_integer((json_int_t)(size_t)keyring)
        );
    } else {
        encrypt = FALSE;
        forget_group_keyrings(tranger);
        if(old_keyring) {
            unregister_keyring(old_keyring);
            cipher_ops->destroy(old_keyring);
            json_object_del(tranger, "__keyring__");
        }
    }
    json_object_set_new(tranger, "cipher_records", encrypt? json_true(): json_false());
    if(!keyring && json_object_get(tranger, "cipher_groups_dir")) {
        /*
         *  A store with no keys has no groups: a key with no group would
         *  be written plain
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The keys of the store were taken away: its groups are taken away too",
            "directory",    "%s", directory? directory: "",
            NULL
        );
        forget_group_keyrings(tranger);
        json_object_del(tranger, "cipher_groups_dir");
        json_object_del(tranger, "cipher_groups_autocreate");
    } else if(!encrypt && json_object_get(tranger, "cipher_groups_dir")) {
        /*
         *  The way back to a plain store: the directory of the groups
         *  stays, because their records are read with it. The new records
         *  are plain, those of the keys of a group too.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The store does not encrypt any more: the keys of its groups only read",
            "directory",    "%s", directory? directory: "",
            NULL
        );
    }

    /*
     *  The marker of a store that encrypts: a master writes it with its
     *  first keys that encrypt, and takes it away only when it is given
     *  keys that say "encrypt": false. Keys taken away (NULL) or refused
     *  leave it: the store then refuses its appends.
     */
    if(directory && json_is_true(json_object_get(tranger, "master"))) {
        char marker_path[PATH_MAX];
        if(build_path(marker_path, sizeof(marker_path), directory, CIPHER_MARKER, NULL)) {
            if(encrypt) {
                /*
                 *  Asked to the disk, not to "cipher_required": the handle
                 *  can have it from tranger2_require_keys(), with no marker
                 */
                json_object_update_missing(jn_given, jn_known);
                if(access(marker_path, F_OK) != 0 || !json_equal(jn_given, jn_known)) {
                    save_marker(gobj, tranger, directory, jn_given);    // Error already logged
                }
                json_object_set_new(tranger, "cipher_required", json_true());
            } else if(keyring && json_is_true(json_object_get(tranger, "cipher_required"))) {
                if(unlink(marker_path) < 0 && errno != ENOENT) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SYSTEM,
                        "msg",          "%s", "Cannot remove the marker of a store that encrypts",
                        "path",         "%s", marker_path,
                        "errno",        "%d", errno,
                        "serrno",       "%s", strerror(errno),
                        NULL
                    );
                } else {
                    json_object_del(tranger, "cipher_required");
                }
            }
        }   // else Error already logged
    }
    JSON_DECREF(jn_given)
    JSON_DECREF(jn_known)

    const char *topic_name;
    json_t *topic;
    json_object_foreach(json_object_get(tranger, "topics"), topic_name, topic) {
        apply_store_cipher(tranger, topic);
    }

    return 0;
}


/***************************************************************************
 *  The handle refuses its appends until it gets keys. See the header.
 ***************************************************************************/
PUBLIC int tranger2_require_keys(json_t *tranger)
{
    json_object_set_new(tranger, "cipher_required", json_true());

    const char *topic_name;
    json_t *topic;
    json_object_foreach(json_object_get(tranger, "topics"), topic_name, topic) {
        apply_store_cipher(tranger, topic);
    }
    return 0;
}

/***************************************************************************
 *  What the store remembers of its files to sync, or NULL: nobody called
 *  tranger2_start_sync() yet
 ***************************************************************************/
PRIVATE tr2_sync_t *tranger_sync(json_t *tranger)
{
    return (tr2_sync_t *)(size_t)json_integer_value(json_object_get(tranger, "__sync__"));
}

/***************************************************************************
 *  See tr2_sync.h
 ***************************************************************************/
PUBLIC void tr2_touch_path(json_t *tranger, const char *path)
{
    tr2_sync_t *sync = tranger_sync(tranger);
    if(sync) {
        tr2_sync_touch(sync, path);
    }
}

PUBLIC void tr2_touch_file(json_t *tranger, const char *directory, const char *filename)
{
    char path[PATH_MAX];
    if(tranger_sync(tranger) && build_path(path, sizeof(path), directory, filename, NULL)) {
        tr2_touch_path(tranger, path);
        tr2_touch_path(tranger, directory);
    }   // else Error already logged
}

PUBLIC void tr2_touch_parent(json_t *tranger, const char *path)
{
    tr2_sync_t *sync = tranger_sync(tranger);
    if(!sync) {
        return;
    }
    const char *slash = strrchr(path, '/');
    if(!slash || slash == path) {
        return;     // the root, or a relative name: not a file of a store
    }
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%.*s", (int)(slash - path), path);
    tr2_sync_touch(sync, parent);
}

/***************************************************************************
 *  A directory of the store has another name: what was touched in it is
 *  under the new one
 ***************************************************************************/
PRIVATE void touch_renamed(json_t *tranger, const char *from, const char *to)
{
    tr2_sync_t *sync = tranger_sync(tranger);
    if(sync) {
        tr2_sync_renamed(sync, from, to);
        tr2_touch_path(tranger, to);
        tr2_touch_parent(tranger, from);
        tr2_touch_parent(tranger, to);
    }
}

/***************************************************************************
 *  Close the files open to write of every topic: the next write of each
 *  one opens it, and that touches it (get_topic_wr_fd())
 ***************************************************************************/
PRIVATE void close_every_wr_file(hgobj gobj, json_t *tranger)
{
    const char *topic_name; json_t *topic;
    json_object_foreach(json_object_get(tranger, "topics"), topic_name, topic) {
        close_fd_wr_files(gobj, topic, "");
    }
}

/***************************************************************************
 *  One syncfs() on the directory of the store: 0, or -1 (logged)
 ***************************************************************************/
PRIVATE int sync_whole_disk(hgobj gobj, json_t *tranger)
{
    json_int_t gen = (json_int_t)md_write_gen;
    const char *directory = json_string_value(json_object_get(tranger, "directory"));
    int fd = open(directory? directory: "", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(fd < 0 || syncfs(fd) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot sync the store to its disk",
            "directory",    "%s", directory? directory: "",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(fd >= 0) {
            close(fd);
        }
        return -1;
    }
    close(fd);
    json_object_set_new(tranger, "sync_gen", json_integer(gen));

    tr2_sync_t *sync = tranger_sync(tranger);
    if(sync) {
        close_every_wr_file(gobj, tranger);
        tr2_sync_all_done(sync);
    }
    return 0;
}

/***************************************************************************
 *  Ask the kernel to write to the disk what the store wrote. See the header.
 ***************************************************************************/
PUBLIC int tranger2_sync(json_t *tranger)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!json_is_true(json_object_get(tranger, "master")) ||
            json_is_true(json_object_get(tranger, "__closed__"))) {
        return 0;
    }
    json_int_t synced_gen = json_integer_value(json_object_get(tranger, "sync_gen"));
    tr2_sync_t *sync = tranger_sync(tranger);
    if((json_int_t)md_write_gen == synced_gen && !(sync && tr2_sync_is_pending(sync))) {
        return 0;   // nothing written since the last sync
    }
    if(sync_whole_disk(gobj, tranger) < 0) {
        return -1;  // Error already logged
    }
    return 1;
}

/***************************************************************************
 *  The same without blocking. See the header.
 ***************************************************************************/
PUBLIC int tranger2_start_sync(
    json_t *tranger,
    tranger2_sync_callback_t callback,
    void *user_data
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!json_is_true(json_object_get(tranger, "master")) ||
            json_is_true(json_object_get(tranger, "__closed__"))) {
        return 0;
    }

    tr2_sync_t *sync = tranger_sync(tranger);
    if(!sync) {
        /*
         *  The first time nothing is remembered: neither what this handle
         *  wrote before, nor what a process that died left in the kernel
         */
        if(sync_whole_disk(gobj, tranger) < 0) {
            return -1;  // Error already logged
        }
        yev_loop_h yev_loop = (yev_loop_h)(size_t)json_integer_value(
            json_object_get(tranger, "yev_loop")
        );
        if(yev_loop) {
            sync = tr2_sync_new(gobj, tranger, yev_loop);
            if(!sync) {
                return -1;  // Error already logged
            }
            json_object_set_new(tranger, "__sync__", json_integer((json_int_t)(size_t)sync));
            close_every_wr_file(gobj, tranger);
        }
        return 0;
    }

    if(tr2_sync_is_running(sync)) {
        return 1;
    }
    close_every_wr_file(gobj, tranger);
    return tr2_sync_start(sync, md_write_gen, callback, user_data);
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC uint64_t tranger2_write_gen(void)
{
    return md_write_gen;
}

/***************************************************************************
 *  What a tranger does with its keys. See the header.
 ***************************************************************************/
PUBLIC json_t *tranger2_keys_info(json_t *tranger)
{
    tr2_keyring_t *keyring = tranger_keyring(tranger);
    json_t *jn_info = json_pack("{s:b, s:b, s:b, s:i, s:o, s:{s:I, s:I}}",
        "keys", keyring? 1: 0,
        "encrypt", json_is_true(json_object_get(tranger, "cipher_records"))? 1: 0,
        "required", json_is_true(json_object_get(tranger, "cipher_required"))? 1: 0,
        "current", keyring? cipher_ops->current(keyring): 0,
        "versions", keyring? cipher_ops->versions(keyring): json_array(),
        "not_read",
            "no_key", json_integer_value(json_object_get(tranger, "cipher_reads_no_key")),
            "bad_tag", json_integer_value(json_object_get(tranger, "cipher_reads_bad_tag"))
    );
    if(keyring) {
        json_t *jn_fingerprint = cipher_ops->fingerprint(
            (hgobj)json_integer_value(json_object_get(tranger, "gobj")), keyring
        );
        if(jn_fingerprint) {
            json_object_set_new(jn_info, "fingerprint", jn_fingerprint);
        }   // else Error already logged
    }
    const char *groups_dir = json_string_value(json_object_get(tranger, "cipher_groups_dir"));
    if(groups_dir) {
        json_t *jn_groups = json_array();
        const char *group;
        json_t *jn_keyring;
        json_object_foreach(json_object_get(tranger, "__group_keyrings__"), group, jn_keyring) {
            tr2_keyring_t *group_kr = (tr2_keyring_t *)(size_t)json_integer_value(jn_keyring);
            json_array_append_new(jn_groups, json_pack("{s:s, s:i}",
                "group", group,
                "current", cipher_ops->current(group_kr)
            ));
        }
        json_object_set_new(jn_info, "groups_dir", json_string(groups_dir));
        json_object_set_new(jn_info, "groups", jn_groups);

        /*
         *  A name with a fault names a topic that is never open, and the
         *  records of the topic that was meant go with the keys of the
         *  store: this is where it is seen
         */
        json_t *jn_topic_groups = json_array();
        const char *topic_name;
        json_t *jn_group;
        json_object_foreach(json_object_get(tranger, "cipher_topic_groups"), topic_name, jn_group) {
            json_array_append_new(jn_topic_groups, json_pack("{s:s, s:O, s:b}",
                "topic", topic_name,
                "group", jn_group,
                "open", json_object_get(json_object_get(tranger, "topics"), topic_name)? 1: 0
            ));
        }
        json_object_set_new(jn_info, "topic_groups", jn_topic_groups);
    }
    return jn_info;
}

/***************************************************************************
   Convert string (..|..|...) to system_flag_t integer
 ***************************************************************************/
PUBLIC system_flag2_t tranger2_str2system_flag(const char *system_flag)
{
    uint32_t bitmask = 0;

    int list_size;
    const char **names = split2(system_flag, "|, ", &list_size);

    for(int i=0; i<list_size; i++) {
        const char *name = *(names +i);
        int idx = idx_in_list(sf_names, name, TRUE);
        if(idx < 0) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Unknown system_flag name, ignored",
                "system_flag",  "%s", system_flag,
                "name",         "%s", name,
                NULL
            );
            continue;
        }
        bitmask |= 1 << idx;    // sf_names[idx] is bit (1 << idx)
    }

    split_free2(names);

    return bitmask;
}

/***************************************************************************
 *  The order of the columns is part of a schema: it is the order a table
 *  paints them in, and the order a form asks for them.
 *
 *  topic_cols.json is deliberately frozen until `topic_version` rises -- the
 *  persisted file is what a topic opens with, and a change to WHAT a column
 *  declares has to announce itself with a version, or the two schemas drift
 *  apart in silence. A change to the ORDER declares nothing new: same
 *  columns, same content, different sequence. That one is let through, so an
 *  order fixed at the source reaches a store that already exists without
 *  every topic in the tree having to bump its version.
 *
 *  Return TRUE when only the order moved.
 ***************************************************************************/
PRIVATE BOOL only_the_order_moved(
    json_t *stored_cols,    // not owned
    json_t *new_cols        // not owned
)
{
    if(!json_is_object(stored_cols) || !json_is_object(new_cols)) {
        return FALSE;
    }
    if(json_object_size(stored_cols) != json_object_size(new_cols)) {
        return FALSE;
    }

    const char *col_name; json_t *col;
    json_object_foreach(new_cols, col_name, col) {
        json_t *stored_col = json_object_get(stored_cols, col_name);
        if(!stored_col || !json_equal(stored_col, col)) {
            return FALSE;
        }
    }

    /*
     *  Same columns saying the same things: only the sequence can differ.
     */
    void *new_iter = json_object_iter(new_cols);
    void *stored_iter = json_object_iter(stored_cols);
    while(new_iter && stored_iter) {
        if(strcmp(
            json_object_iter_key(new_iter),
            json_object_iter_key(stored_iter)
        )!=0) {
            return TRUE;
        }
        new_iter = json_object_iter_next(new_cols, new_iter);
        stored_iter = json_object_iter_next(stored_cols, stored_iter);
    }

    return FALSE;
}

/***************************************************************************
 *  A topic name is ONE directory component under the database, and it is
 *  also a segment of the backtick kw paths (`topics`<name>`cols`). Refuse
 *  what could escape the database or split a path: empty, "." and "..",
 *  '/' and '`'. Unlike a key, a leading '.' is legit: MQTT queues are
 *  "<client_id>-IN/-OUT" and the broker accepts a client_id such as ".foo".
 ***************************************************************************/
PRIVATE BOOL name_escapes_its_directory(const char *name)
{
    if(empty_string(name) ||
       strcmp(name, ".")==0 ||
       strcmp(name, "..")==0 ||
       strchr(name, '/') != NULL) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  THE name rule (see timeranger2.h): treedb applies the same one.
 ***************************************************************************/
PUBLIC BOOL tranger2_name_is_identifier(const char *name)
{
    if(name_escapes_its_directory(name) || strchr(name, '`') != NULL) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The names of a store's directory that are not a topic's (see
 *  timeranger2.h)
 ***************************************************************************/
PUBLIC const char *tranger2_reserved_name_fault(const char *name)
{
    if(empty_string(name)) {
        return NULL;    // the name rule's
    }
    size_t ln = strlen(name);
    if(name[0] == '.') {
        return "a name starting with '.' is a hidden file of the store";
    }
    if(strncmp(name, "__", 2)==0) {
        return "a name starting with '__' is of the system";
    }
    if(ln >= strlen(".json") && strcmp(name + ln - strlen(".json"), ".json")==0) {
        return "a name ending in '.json' is a file of the store";
    }
    if(ln >= strlen(".bak") && strcmp(name + ln - strlen(".bak"), ".bak")==0) {
        return "a name ending in '.bak' is the backup of a topic";
    }
    return NULL;
}

/***************************************************************************
 *  A topic_var.json from outside (see timeranger2.h)
 ***************************************************************************/
PUBLIC const char *tranger2_topic_var_fault(json_t *jn_var)
{
    if(json_absent(jn_var)) {
        return NULL;
    }
    if(!json_is_object(jn_var)) {
        return "jn_var is not a json object";
    }
    for(int i = 0; topic_fields[i]; i++) {
        if(json_object_get(jn_var, topic_fields[i])) {
            return "jn_var has a field the tranger keeps itself";
        }
    }
    if(json_object_get(jn_var, "system_topic")) {
        return "jn_var marks a system topic, which nothing deletes";
    }
    json_t *jn_version = json_object_get(jn_var, "topic_version");
    if(!json_absent(jn_version) && (!json_is_integer(jn_version) ||
            json_integer_value(jn_version) < 0 ||
            json_integer_value(jn_version) > TRANGER2_VERSION_MAX)) {
        return "the topic_version of jn_var is not an integer from 0 to 2147483647";
    }
    json_t *jn_rowid = json_object_get(jn_var, "last_rowid_id");
    if(!json_absent(jn_rowid) && (!json_is_integer(jn_rowid) || json_integer_value(jn_rowid) < 0)) {
        return "the last_rowid_id of jn_var is not an integer, 0 or more";
    }
    return NULL;
}

PRIVATE BOOL topic_name_is_confined(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    const char *caller
)
{
    if(!tranger2_name_is_identifier(topic_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", caller,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid topic name (path metacharacters not allowed)",
            "database",     "%s", kw_get_str(gobj, tranger, "directory", "", 0),
            "topic_name",   "%s", topic_name?topic_name:"",
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The id of a disk feed is a directory too, `<topic>/disks/<id>/`, and
 *  the follower rmrdir()s it before creating it: the directory half of the
 *  topic-name rule, or an id from the wire removes whatever it points at.
 *  And one component: longer than NAME_MAX, the mkdir fails and the feed
 *  answered "opened" while it could never receive anything.
 *  A backtick is fine here: an rt id is not a segment of any kw path, and
 *  treedb names its own feeds `<treedb>`<topic>`<id>`. A leading '.' is
 *  not: `disks/.<name>` is where a feed goes while it is removed
 *  (tranger2_close_rt_disk()), and nobody feeds or tells it.
 *
 *  The id may come from a peer (open-rt / open-list of C_TRANGER): a
 *  refusal is a WARNING, with no stack -- nothing of ours is broken.
 ***************************************************************************/
PRIVATE BOOL rt_id_is_confined(
    hgobj gobj,
    json_t *topic,
    const char *id,
    const char *caller
)
{
    if(empty_string(id)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", caller,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid rt id (empty)",
            "topic_name",   "%s", tranger2_topic_name(topic),
            NULL
        );
        gobj_log_set_last_message("Invalid rt id: empty");
        return FALSE;
    }
    if(name_escapes_its_directory(id)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", caller,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid rt id (path metacharacters not allowed)",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "id",           "%s", id?id:"",
            NULL
        );
        gobj_log_set_last_message("Invalid rt id '%s'", id?id:"");
        return FALSE;
    }
    if(id[0] == '.') {
        gobj_log_warning(gobj, 0,
            "function",     "%s", caller,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid rt id (a leading dot is reserved)",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "id",           "%s", id,
            NULL
        );
        gobj_log_set_last_message("Invalid rt id '%s': a leading dot is reserved", id);
        return FALSE;
    }
    if(strlen(id) > NAME_MAX) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", caller,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid rt id (longer than NAME_MAX)",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "length",       "%d", (int)strlen(id),
            "max",          "%d", NAME_MAX,
            NULL
        );
        gobj_log_set_last_message("Invalid rt id: longer than %d", NAME_MAX);
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Replace a json file of a topic WHOLE, through a temporary file and a
 *  rename(): at every instant the file on disk is the old one or the new
 *  one, never a truncated one.
 *
 *  The temporary `<filename>.new` is unlinked first and created
 *  O_EXCL|O_NOFOLLOW with the tranger's rpermission (0440 when
 *  `only_read`): a `.new` left behind by a process that died is not
 *  reused, so it lends the file neither its mode nor its owner, and one
 *  that is a symlink is not followed (an open with O_TRUNC does both).
 *
 *  `durable` also fsyncs the temporary file before the rename and the
 *  directory after it, so the new file survives a power cut too. It costs
 *  two disk flushes: it is asked where the file changes rarely, not on the
 *  hot path of treedb's rowid counter (every create of a rowid-key node),
 *  which is safe against the death of the process and not against a power
 *  cut.
 *
 *  Return 0, or -1 (logged) with the old file untouched, or 1 (logged)
 *  when the file was replaced but its directory could not be fsync'ed: the
 *  new file is there, and may not survive a power cut. Only a caller that
 *  needs the replacement to be durable before it goes on asks for the 1
 *  (tranger2_delete_key_files()); for the rest it is a 0.
 ***************************************************************************/
PRIVATE int replace_json_file(
    hgobj gobj,
    json_t *tranger,
    const char *directory,
    const char *filename,
    json_t *jn,             // NOT owned
    BOOL durable,
    BOOL only_read
)
{
    char name_new[NAME_MAX];
    if(snprintf(name_new, sizeof(name_new), "%s.new", filename) >= (int)sizeof(name_new)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot replace a topic file, its name is too long",
            "directory",    "%s", directory,
            "filename",     "%s", filename,
            NULL
        );
        return -1;
    }
    char path_new[PATH_MAX];
    char path[PATH_MAX];
    if(!build_path(path_new, sizeof(path_new), directory, name_new, NULL) ||
            !build_path(path, sizeof(path), directory, filename, NULL)) {
        return -1;  // Error already logged
    }

    char msg[NAME_MAX + 64];
    if(unlink(path_new) < 0 && errno != ENOENT) {
        snprintf(msg, sizeof(msg), "Cannot replace %s, cannot remove a temporary file left behind", filename);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", msg,
            "path",         "%s", path_new,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    int mode = only_read? 0440 : (int)kw_get_int(gobj, tranger, "rpermission", 0, KW_REQUIRED);
    int fd = open(path_new, O_CREAT|O_EXCL|O_RDWR|O_NOFOLLOW|O_CLOEXEC, mode);
    if(fd < 0) {
        snprintf(msg, sizeof(msg), "Cannot replace %s, cannot create the temporary file", filename);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", msg,
            "path",         "%s", path_new,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    const char *failed = NULL;
    int err = 0;
    if(fchmod(fd, (mode_t)mode) < 0) {
        failed = "fchmod() FAILED";     // the umask of the process took bits off
        err = errno;
    } else {
        /*
         *  json_dumpfd() fails on a short write too, and a short write
         *  does not set errno: errno says something only if a call set it
         */
        errno = 0;
        if(json_dumpfd(jn, fd, JSON_INDENT(4)) < 0) {
            err = errno;
            failed = err? "write FAILED" :
                "short write: the file size limit or the disk is full";
        } else if(durable && fsync(fd) < 0) {
            failed = "fsync() FAILED";
            err = errno;
        }
    }
    if(close(fd) < 0 && !failed) {
        failed = "close() FAILED";
        err = errno;
    }
    if(!failed && rename(path_new, path) < 0) {
        failed = "rename() FAILED";
        err = errno;
    }
    if(failed) {
        snprintf(msg, sizeof(msg), "Cannot replace %s, %s", filename, failed);
        if(err) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", msg,
                "path",         "%s", path,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", msg,
                "path",         "%s", path,
                NULL
            );
        }
        unlink(path_new);
        return -1;
    }

    int ret = 0;
    if(durable) {
        int dir_fd = open(directory, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if(dir_fd < 0 || fsync(dir_fd) < 0) {
            ret = 1;
            snprintf(msg, sizeof(msg), "%s replaced, but its directory cannot be fsync'ed", filename);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", msg,
                "path",         "%s", directory,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        if(dir_fd >= 0) {
            close(dir_fd);
        }
    }
    tr2_touch_path(tranger, path);
    tr2_touch_path(tranger, directory);
    return ret;
}

/***************************************************************************
 *  Replace a topic's topic_var.json WHOLE (no merge with what it held),
 *  see replace_json_file(): a process that dies half way loses neither the
 *  topic_version nor the `last_rowid_id` counter treedb keeps there.
 *
 *  The topic in memory takes the new values only when the file did.
 ***************************************************************************/
PRIVATE int replace_topic_var(
    hgobj gobj,
    json_t *tranger,
    const char *directory,
    const char *topic_name,
    json_t *jn_topic_var,  // owned
    BOOL durable
)
{
    if(replace_json_file(gobj, tranger, directory, "topic_var.json", jn_topic_var, durable, FALSE) < 0) {
        JSON_DECREF(jn_topic_var)
        return -1;  // Error already logged
    }

    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(topic) {
        kw_update_except(gobj, topic, jn_topic_var, topic_fields); // data from topic disk are inmutable!
    }
    JSON_DECREF(jn_topic_var)
    return 0;
}

/***************************************************************************
 *  A create that failed half way: the topic directory it made is removed
 *  (it did not exist before the create), so the next create starts again
 *  from nothing, and no half topic is ever opened.
 *
 *  The failures of the create are logged with the exit bits of
 *  on_critical_error dropped (critical_opt(..., TRUE)), and this is the
 *  CRITICAL at the tranger's own on_critical_error: with LOG_OPT_EXIT_ZERO
 *  (the default of C_TRANGER, C_TREEDB and the broker's queues) the process
 *  exits HERE, once what was made is gone. Up to 7.25.4 it exited in the
 *  log of the first failure, before the removal, and the next start opened
 *  the half topic (or could not open it at all, when the failure was the
 *  write of its topic_desc.json).
 ***************************************************************************/
PRIVATE void abandon_topic_create(
    hgobj gobj,
    json_t *tranger,
    const char *directory,
    const char *topic_name
)
{
    if(is_directory(directory)) {
        rmrdir(directory);  // a failure is logged by rmrdir
    }
    gobj_log_critical(gobj, critical_opt(gobj, tranger, FALSE),
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "Cannot create topic: it is not whole, what was made is removed",
        "topic",        "%s", topic_name,
        "directory",    "%s", directory,
        NULL
    );
    gobj_log_set_last_message("Cannot create topic '%s': it is not whole", topic_name);
}

/***************************************************************************
   Create topic if not exist. Alias create table.
   HACK IDEMPOTENT function
 ***************************************************************************/
PUBLIC json_t *tranger2_create_topic( // WARNING returned json IS NOT YOURS
    json_t *tranger,    // If the topic exists then only needs (tranger, topic_name) parameters
    const char *topic_name,
    const char *pkey,
    const char *tkey,
    json_t *jn_topic_ext, // owned, See topic_json_desc for parameters, overwrite certain tranger params.
    system_flag2_t system_flag,
    json_t *jn_cols,    // owned
    json_t *jn_var      // owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    BOOL master = tranger_is_master(gobj, tranger);

    /*-------------------------------*
     *      Some checks
     *-------------------------------*/
    if(!jn_cols) {
        jn_cols = json_object();
    }
    if(!jn_var) {
        jn_var = json_object();
    }
    if(!pkey) {
        pkey = "";
    }
    if(!tkey) {
        tkey = "";
    }
    if(!topic_name_is_confined(gobj, tranger, topic_name, __FUNCTION__)) {
        JSON_DECREF(jn_cols)
        JSON_DECREF(jn_var)
        JSON_DECREF(jn_topic_ext)
        return 0;
    }
    json_int_t topic_new_version = kw_get_int(gobj, jn_var, "topic_version", 0, KW_WILD_NUMBER);
    json_int_t topic_old_version = 0;

    /*-------------------------------*
     *      Check directory
     *-------------------------------*/
    char directory[PATH_MAX-30];
    snprintf(
        directory,
        sizeof(directory),
        "%s/%s",
        kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
        topic_name
    );

    if(!is_directory(directory)) {
        /*-------------------------------*
         *  Create topic if master
         *-------------------------------*/
        if(!master) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "directory",    "%s", directory,
                "msg",          "%s", "Cannot open TimeRanger topic. Not found and no master",
                NULL
            );
            JSON_DECREF(jn_cols)
            JSON_DECREF(jn_var)
            JSON_DECREF(jn_topic_ext)
            return 0;
        }

        system_flag2_t system_flag_key_type = system_flag & KEY_TYPE_MASK2;
        if(system_flag_key_type & sf_rowid_key) {
            pkey = "__rowid__";
        }

        if(empty_string(pkey)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "database",     "%s", kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
                "msg",          "%s", "tranger_create_topic(): What pkey?",
                NULL
            );
            JSON_DECREF(jn_cols)
            JSON_DECREF(jn_var)
            JSON_DECREF(jn_topic_ext)
            return 0;
        }

        /*
         *  Every failure of the create is logged without its exit bits:
         *  abandon_topic_create() removes what was made, THEN logs the
         *  critical that exits (see it).
         */
        log_opt_t create_critical_opt = critical_opt(gobj, tranger, TRUE);

        if(mkrdir(directory, (int)kw_get_int(gobj, tranger, "xpermission", 0, KW_REQUIRED))<0) {
            gobj_log_critical(gobj, create_critical_opt,
                "function",     "%s", __FUNCTION__,
                "path",         "%s", directory,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create TimeRanger subdir. mkrdir() FAILED",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            abandon_topic_create(gobj, tranger, directory, topic_name);
            JSON_DECREF(jn_cols)
            JSON_DECREF(jn_var)
            JSON_DECREF(jn_topic_ext)
            return NULL;
        }
        tr2_touch_parent(tranger, directory);
        tr2_touch_path(tranger, directory);

        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Creating topic",
            "topic",        "%s", topic_name,
            "path",         "%s", directory,
            NULL
        );

        /*----------------------------------------*
         *      Create topic_desc.json
         *----------------------------------------*/
        json_t *jn_topic_desc = json_object();
        kw_get_str(gobj, jn_topic_desc, "topic_name", topic_name, KW_CREATE);
        kw_get_str(gobj, jn_topic_desc, "pkey", pkey, KW_CREATE);
        kw_get_str(gobj, jn_topic_desc, "tkey", tkey, KW_CREATE);

        if(!system_flag_key_type) {
            if(!empty_string(pkey)) {
                system_flag |= sf_string_key;   // set default
            } else {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "database",     "%s", kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
                    "msg",          "%s", "tranger_create_topic(): What key type?",
                    NULL
                );
                JSON_DECREF(jn_topic_desc)
                abandon_topic_create(gobj, tranger, directory, topic_name);
                JSON_DECREF(jn_cols)
                JSON_DECREF(jn_var)
                JSON_DECREF(jn_topic_ext)
                return 0;
            }
        }
        kw_get_int(gobj, jn_topic_desc, "system_flag", system_flag, KW_CREATE);

        if(jn_topic_ext) {
            json_t *jn_topic_ext_ = create_json_record(gobj, topic_json_desc); // no master by default
            json_object_update_existing(jn_topic_ext_, jn_topic_ext);
            json_object_update(jn_topic_desc, jn_topic_ext_);
            JSON_DECREF(jn_topic_ext_)
        }

        json_t *topic_desc = kw_clone_by_path(
            gobj,
            jn_topic_desc, // owned
            topic_fields
        );
        BOOL created = TRUE;
        if(save_json_to_file(
            gobj,
            directory,
            "topic_desc.json",
            (int)kw_get_int(gobj, tranger, "xpermission", 0, KW_REQUIRED),
            (int)kw_get_int(gobj, tranger, "rpermission", 0, KW_REQUIRED),
            create_critical_opt,
            master? TRUE:FALSE, //create
            TRUE,  //only_read
            topic_desc  // owned
        ) < 0) {
            created = FALSE;    // Error already logged
        } else {
            tr2_touch_file(tranger, directory, "topic_desc.json");
        }

        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Creating topic_desc.json",
                "path",         "%s", directory,
                "topic",        "%s", topic_name,
                NULL
            );
        }

        /*----------------------------------------*
         *      Create topic_cols.json
         *----------------------------------------*/
        if(created) {
            JSON_INCREF(jn_cols)
            if(tranger2_write_topic_cols(
                tranger,
                topic_name,
                jn_cols
            ) < 0) {
                created = FALSE;    // Error already logged
            }
        }
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Creating topic_cols.json",
                "path",         "%s", directory,
                "topic",        "%s", topic_name,
                NULL
            );
        }

        /*----------------------------------------*
         *      Create topic_var.json
         *----------------------------------------*/
        if(created) {
            JSON_INCREF(jn_var)
            if(tranger2_write_topic_var(
                tranger,
                topic_name,
                jn_var
            ) < 0) {
                created = FALSE;    // Error already logged
            }
        }
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Creating topic_var.json",
                "path",         "%s", directory,
                "topic",        "%s", topic_name,
                NULL
            );
        }

        /*----------------------------------------*
         *      Create data directory
         *----------------------------------------*/
        char full_path[PATH_MAX];
        if(!format_path(gobj, full_path, sizeof(full_path), "%s/keys", directory)) {
            created = FALSE;    // Error already logged
        } else if(created && mkrdir(full_path, (int)kw_get_int(gobj, tranger, "xpermission", 0, KW_REQUIRED))<0) {
            gobj_log_critical(gobj, create_critical_opt,
                "function",     "%s", __FUNCTION__,
                "path",         "%s", full_path,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create TimeRanger subdir. mkrdir() FAILED",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            created = FALSE;
        }

        /*----------------------------------------*
         *      Create data directory
         *----------------------------------------*/
        if(!format_path(gobj, full_path, sizeof(full_path), "%s/disks", directory)) {
            created = FALSE;    // Error already logged
        } else if(created && mkrdir(full_path, (int)kw_get_int(gobj, tranger, "xpermission", 0, KW_REQUIRED))<0) {
            gobj_log_critical(gobj, create_critical_opt,
                "function",     "%s", __FUNCTION__,
                "path",         "%s", full_path,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create TimeRanger subdir. mkrdir() FAILED",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            created = FALSE;
        }

        if(created) {
            tr2_touch_file(tranger, directory, "keys");
            tr2_touch_file(tranger, directory, "disks");
        }

        /*
         *  A topic that is not whole is not a topic: what was made is
         *  removed, and nothing is opened. Up to 7.25.4 every failure
         *  here was logged and the create went on, and a topic without
         *  its keys/ (or disks/) was opened and returned as created: a
         *  queue backup took it as the new topic, and a replica had no
         *  disks/ to watch.
         */
        if(!created) {
            abandon_topic_create(gobj, tranger, directory, topic_name);
            JSON_DECREF(jn_cols)
            JSON_DECREF(jn_var)
            JSON_DECREF(jn_topic_ext)
            return NULL;
        }

    } else if (master) {
        /*---------------------------------------------*
         *  Exists the directory but check
         *      topic_var.json (USE TO CHANGE VERSION)
         *      topic_version
         *      topic_cols.json
         *---------------------------------------------*/
        snprintf(
            directory,
            sizeof(directory),
            "%s/%s",
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
            topic_name
        );

        BOOL version_changed = FALSE;
        json_int_t last_rowid_id = 0;
        if(topic_new_version) {
            /*----------------------------------------*
             *      Check topic_version
             *----------------------------------------*/
            json_t *topic_var = load_json_from_file(
                gobj,
                directory,
                "topic_var.json",
                0
            );
            topic_old_version = kw_get_int(gobj, topic_var, "topic_version", 0, KW_WILD_NUMBER);
            last_rowid_id = kw_get_int(gobj, topic_var, "last_rowid_id", 0, 0);
            JSON_DECREF(topic_var)

            /*
             *  A version that goes UP publishes a change. One that goes DOWN
             *  does too while a treedb imposes its schema from C (see
             *  treedb_open_db, option "impose"): the newer stored topic is
             *  then a change being reverted, not one to keep.
             */
            BOOL imposing = json_boolean_value(json_object_get(tranger, "__schema_imposing__"));
            if(topic_new_version > topic_old_version ||
                (imposing && topic_new_version < topic_old_version)
            ) {
                if(topic_new_version < topic_old_version) {
                    gobj_log_info(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_INFO,
                        "msg",              "%s", "Imposing topic_version from C over a newer one",
                        "database",         "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                        "topic",            "%s", topic_name,
                        "topic_version",    "%lld", (long long)topic_new_version,
                        "stored_version",   "%lld", (long long)topic_old_version,
                        NULL
                    );
                }
                version_changed = TRUE;
            }
        }

        if(version_changed) {
            /*----------------------------------------*
             *  Replace topic_cols.json FIRST
             *
             *  The version is what says the cols moved: it is written only
             *  once the cols are. Up to 7.25.4 topic_cols.json was REMOVED
             *  first, the write's result ignored and "Re-Creating" logged
             *  all the same, and the new version saved: the topic opened
             *  with no cols file under a version that said it had the new
             *  ones. A cols file
             *  that cannot be replaced leaves both files as they were, and
             *  the topic is not opened; the next create tries again.
             *----------------------------------------*/
            JSON_INCREF(jn_cols)
            if(tranger2_write_topic_cols(tranger, topic_name, jn_cols) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Cannot re-create topic_cols.json for a new topic_version: the topic keeps its version, and is not opened",
                    "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                    "topic",        "%s", topic_name,
                    "topic_version", "%lld", (long long)topic_new_version,
                    "stored_version", "%lld", (long long)topic_old_version,
                    NULL
                );
                gobj_log_set_last_message(
                    "Cannot re-create topic_cols.json of topic '%s' for topic_version %lld",
                    topic_name, (long long)topic_new_version
                );
                JSON_DECREF(jn_cols)
                JSON_DECREF(jn_var)
                JSON_DECREF(jn_topic_ext)
                return NULL;
            }

            /*----------------------------------------*
             *  Replace topic_var.json
             *
             *  The version change re-creates topic_var.json from the
             *  schema, so a key the schema no longer carries (pkey2s)
             *  goes away with it. `last_rowid_id` is not schema: it is the
             *  counter treedb keeps there so a rowid id is never handed out
             *  twice, and re-seeding it from the ids still alive would hand
             *  out the deleted highest one again. It survives the change.
             *  The file is REPLACED, never removed first: a process dying
             *  between a remove and the write-back lost the counter.
             *----------------------------------------*/
            json_t *new_var = json_deep_copy(jn_var);
            if(last_rowid_id > 0) {
                json_object_set_new(new_var, "last_rowid_id", json_integer(last_rowid_id));
            }
            int ret_var = replace_topic_var(gobj, tranger, directory, topic_name, new_var, TRUE);
            if(ret_var==0) {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "Re-Creating topic_var.json",
                    "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                    "topic",        "%s", topic_name,
                    NULL
                );
            }
            gobj_log_info(gobj, 0,      // written above, said after the var as it always was
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Re-Creating topic_cols.json",
                "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                "topic",        "%s", topic_name,
                NULL
            );
            if(ret_var < 0) {
                /*
                 *  Error already logged: the old topic_var.json is still
                 *  there, with the old version, over the new cols. The next
                 *  create sees the version go up again and writes both.
                 */
                gobj_log_set_last_message(
                    "Cannot re-create topic_var.json of topic '%s' for topic_version %lld",
                    topic_name, (long long)topic_new_version
                );
                JSON_DECREF(jn_cols)
                JSON_DECREF(jn_var)
                JSON_DECREF(jn_topic_ext)
                return NULL;
            }

        } else if(!file_exists(directory, "topic_var.json")) {
            /*----------------------------------------*
             *      Create topic_var.json
             *----------------------------------------*/
            JSON_INCREF(jn_var)
            if(tranger2_write_topic_var(
                tranger,
                topic_name,
                jn_var
            )==0) {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "Re-Creating topic_var.json",
                    "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                    "topic",        "%s", topic_name,
                    NULL
                );
            } else {
                // Error already logged
            }
        }


        if(version_changed) {
            // topic_cols.json written above
        } else if(!file_exists(directory, "topic_cols.json")) {
            /*----------------------------------------*
             *      Create topic_cols.json
             *----------------------------------------*/
            JSON_INCREF(jn_cols);
            if(tranger2_write_topic_cols(
                tranger,
                topic_name,
                jn_cols
            )==0) {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "Re-Creating topic_cols.json",
                    "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                    "topic",        "%s", topic_name,
                    NULL
                );
            } else {
                // Error already logged: the topic opens with no cols file, as it was
            }
        } else {
            /*----------------------------------------*
             *      Re-order topic_cols.json
             *----------------------------------------*/
            json_t *stored_cols = load_json_from_file(
                gobj,
                directory,
                "topic_cols.json",
                0
            );
            if(only_the_order_moved(stored_cols, jn_cols)) {
                JSON_INCREF(jn_cols);
                tranger2_write_topic_cols(
                    tranger,
                    topic_name,
                    jn_cols
                );
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "Re-ordering topic_cols.json",
                    "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                    "topic",        "%s", topic_name,
                    NULL
                );
            }
            JSON_DECREF(stored_cols)
        }
    }

    JSON_DECREF(jn_cols)
    JSON_DECREF(jn_var)
    JSON_DECREF(jn_topic_ext)

    return tranger2_open_topic(tranger, topic_name, TRUE);
}

/***************************************************************************
   Open topic
 ***************************************************************************/
PUBLIC json_t *tranger2_open_topic( // WARNING returned json IS NOT YOURS
    json_t *tranger,
    const char *topic_name,
    BOOL verbose
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-------------------------------*
     *      Some checks
     *-------------------------------*/
    if(!topic_name_is_confined(gobj, tranger, topic_name, __FUNCTION__)) {
        return NULL;
    }

    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(topic) {
        return topic;
    }

    /*-------------------------------*
     *      Check directory
     *-------------------------------*/
    char directory[PATH_MAX];
    snprintf(
        directory,
        sizeof(directory),
        "%s/%s",
        kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
        topic_name
    );

    if(!is_directory(directory)) {
        if(verbose) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "tranger_open_topic(): directory not found",
                "directory",    "%s", kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
                NULL
            );
        }
        return NULL;
    }

    /*
     *  A directory that is not a topic is not a critical: the name may come
     *  from a peer, and with on_critical_error=2 the critical is an exit(0).
     */
    if(!file_exists(directory, "topic_desc.json")) {
        if(verbose) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Not a topic: topic_desc.json not found",
                "directory",    "%s", directory,
                NULL
            );
        }
        return NULL;
    }

    /*-------------------------------*
     *      Load topic files
     *-------------------------------*/
    /*
     *  topic_desc
     */
    topic = load_persistent_json(
        gobj,
        directory,
        "topic_desc.json",
        0,      // a failed READ never exits: the name may come from a peer
        0,
        FALSE, // exclusive
        FALSE // silence
    );
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open topic: topic_desc.json does not load",
            "directory",    "%s", directory,
            NULL
        );
        return NULL;
    }

    /*
     *  topic_var
     */
    json_t *topic_var = load_json_from_file(
        gobj,
        directory,
        "topic_var.json",
        0
    );

    kw_update_except(gobj, topic, topic_var, topic_fields); // data from topic disk are inmutable!
    json_decref(topic_var);

    /*
     *  topic_cols
     */
    json_t *topic_cols = load_json_from_file(
        gobj,
        directory,
        "topic_cols.json",
        0
    );
    json_object_set_new(
        topic,
        "cols",
        topic_cols
    );

    /*
     *  Add the topic to topics
     */
    revive_stopped_tranger(gobj, tranger);
    kw_set_subdict_value(gobj, tranger, "topics", topic_name, topic);
    apply_store_cipher(tranger, topic);

    /*
     *  Load volatil, defining in run-time
     */
    kw_get_str(gobj, topic, "directory", directory, KW_CREATE);
    kw_get_dict(gobj, topic, "wr_fd_files", json_object(), KW_CREATE);
    kw_get_dict(gobj, topic, "rd_fd_files", json_object(), KW_CREATE);
    kw_get_dict(gobj, topic, "cache", json_object(), KW_CREATE);
    kw_get_list(gobj, topic, "lists", json_array(), KW_CREATE);
    kw_get_list(gobj, topic, "disks", json_array(), KW_CREATE);
    kw_get_list(gobj, topic, "iterators", json_array(), KW_CREATE);
    kw_get_dict(gobj, topic, "iterators_by_id", json_object(), KW_CREATE);

    /*-------------------------------------*
     *  Load keys and metadata from disk
     *-------------------------------------*/
    if(build_topic_cache_from_disk(
        gobj, topic, json_is_true(json_object_get(tranger, "master"))
    ) < 0) {
        /*
         *  keys/ cannot be listed: the topic is not opened. Opened empty, a
         *  key nobody read looked like a key that does not exist (a treedb
         *  create of its id was accepted), and no flag can name keys that
         *  were never listed. The next tranger2_topic() tries again.
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot open topic: its keys cannot be listed",
            "directory",    "%s", directory,
            NULL
        );
        json_object_del(json_object_get(tranger, "topics"), topic_name);
        return NULL;
    }

    if(json_is_true(json_object_get(tranger, "master"))) {
        open_delete_seq(gobj, tranger, topic);  // Errors already logged
        sweep_deleted_keys_left(gobj, directory);   // Errors already logged
    }

    /*
     *  Monitoring the disk to realtime disk lists
     */
    yev_loop_h yev_loop = (yev_loop_h)kw_get_int(gobj, tranger, "yev_loop", 0, KW_REQUIRED);
    if(yev_loop) {
        BOOL master = json_boolean_value(json_object_get(tranger, "master"));
        if(master) {
            // (1) MONITOR (MI) /disks/
            // Master will monitor the (topic) directory where clients will mark their rt disks.

            if(gobj_global_trace_level() & TRACE_FS) {
                gobj_log_debug(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_YEV_LOOP,
                    "msg",              "%s", "MASTER:  MONITOR INOTIFY (MI) /disks/",
                    "msg2",             "%s", "👓🔷 MASTER:  MONITOR INOTIFY (MI) /disks/",
                    "directory",        "%s", directory,
                    NULL
                );
            }

            /*
             *  HACK this function will open mem lists for directories found in /disk
             */
            fs_event_t *fs_event_master = monitor_disks_directory_by_master(
                gobj,
                yev_loop,
                tranger,
                topic
            );
            kw_set_dict_value(
                gobj,
                topic,
                "fs_event_master",
                json_integer((json_int_t)(uintptr_t)fs_event_master)
            );
        }
    }

    return topic;
}

/***************************************************************************
   Get topic by his topic_name.
   HACK topic can exist in disk, but it's not opened until tranger_open_topic()
 ***************************************************************************/
PUBLIC json_t *tranger2_topic( // WARNING returned JSON IS NOT YOURS
    json_t *tranger,
    const char *topic_name
)
{
    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(!topic) {
        hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
        topic = tranger2_open_topic(tranger, topic_name, FALSE);
        if(!topic) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot open topic",
                "topic",        "%s", topic_name,
                NULL
            );
            return 0;
        }
    }

    return topic;
}

/***************************************************************************
 *  Return in bf the path of topic
 ***************************************************************************/
PUBLIC int tranger2_topic_path(
    char *bf,
    size_t bfsize,
    json_t *tranger,
    const char *topic_name
) {
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!topic_name_is_confined(gobj, tranger, topic_name, __FUNCTION__)) {
        if(bfsize > 0) {
            *bf = 0;
        }
        return -1;
    }
    if(!format_path(gobj, bf, bfsize, "%s/%s",
            kw_get_str(0, tranger, "directory", "", KW_REQUIRED),
            topic_name)) {
        if(bfsize > 0) {
            *bf = 0;
        }
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  Return a list of topic names
 ***************************************************************************/
PUBLIC json_t *tranger2_list_topics( // return is yours
    json_t *tranger
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *jn_list = json_array();

    json_t *jn_topics = kw_get_dict(gobj, tranger, "topics", 0, KW_REQUIRED);
    const char *key; json_t *jn_value;
    json_object_foreach(jn_topics, key, jn_value) {
        json_array_append_new(jn_list, json_string(key));
    }

    return jn_list;
}

/***************************************************************************
 *  Return a list of topic names found in the tranger database directory
 *  on disk (subdirectories of the tranger directory)
 ***************************************************************************/
PUBLIC json_t *tranger2_list_topic_names( // return is yours, WARNING works in disk, not in memory
    json_t *tranger
)
{
    hgobj gobj = (hgobj)json_integer_value(
        json_object_get(tranger, "gobj")
    );

    const char *directory = kw_get_str(
        gobj, tranger, "directory", "", KW_REQUIRED
    );

    /*
     *  A store that cannot be listed is a failure, not a store with no
     *  topic: up to 7.25.4 it answered [] with no log, and
     *  `mark-tm-order all=1` answered "0 topic(s)" OK.
     */
    DIR *dir = opendir(directory);
    if(!dir) {
        int err = errno;    // the log below does not keep it
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot list the topics of the store",
            "path",         "%s", directory,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        gobj_log_set_last_message("Cannot list the topics of the store: %s", strerror(err));
        return NULL;
    }

    json_t *jn_list = json_array();
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {   // errno tells the end from a failure
        if(entry->d_name[0] == '.') {
            continue;
        }
        char full_path[PATH_MAX];
        snprintf(
            full_path, sizeof(full_path),
            "%s/%s", directory, entry->d_name
        );
        if(is_directory(full_path)) {
            json_array_append_new(
                jn_list, json_string(entry->d_name)
            );
        }
    }
    if(errno != 0) {
        int err = errno;    // the log below does not keep it
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot list the topics of the store, readdir() FAILED",
            "path",         "%s", directory,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        gobj_log_set_last_message("Cannot list the topics of the store: %s", strerror(err));
        closedir(dir);
        JSON_DECREF(jn_list)
        return NULL;
    }
    closedir(dir);

    return jn_list;
}

/***************************************************************************
   Return list of keys of the topic
 ***************************************************************************/
PUBLIC json_t *tranger2_list_keys(// return is yours, WARNING fn slow for thousands of keys!
    json_t *tranger,
    const char *topic_name
) {
    json_t *topic = tranger2_topic( // WARNING returned json IS NOT YOURS
        tranger,
        topic_name
    );

    json_t *topic_cache = json_object_get(topic, "cache");
    json_t *jn_keys = json_array();

    void *iter = json_object_iter(topic_cache);
    while(iter) {
        const char *key = json_object_iter_key(iter);
        json_array_append_new(jn_keys, json_string(key));
        iter = json_object_iter_next(topic_cache, iter);
    }

    return jn_keys;
}

/***************************************************************************
   Get topic size (number of records of all keys)
 ***************************************************************************/
PUBLIC uint64_t tranger2_topic_size( // WARNING fn slow for thousands of keys!
    json_t *tranger,
    const char *topic_name
) {
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        return 0;
    }

    uint64_t total = 0;
    json_t *topic_cache = json_object_get(topic, "cache");
    void *iter = json_object_iter(topic_cache);
    while(iter) {
        const char *key = json_object_iter_key(iter);
        total += get_topic_key_rows(gobj, topic, key);
        iter = json_object_iter_next(topic_cache, iter);
    }

    return total;
}

/***************************************************************************
   Get key size (number of records of key)
 ***************************************************************************/
PUBLIC uint64_t tranger2_topic_key_size(
    json_t *tranger,
    const char *topic_name,
    const char *key
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        return 0;
    }
    if(empty_string(key)) {
        return tranger2_topic_size(tranger, topic_name);

    } else {
        return get_topic_key_rows(gobj, topic, key);
    }
}

/***************************************************************************
   Get the time span of a key: a copy of its cache totals
   {fr_t, to_t, fr_tm, to_tm, rows}, in the topic's own time unit.
 ***************************************************************************/
PUBLIC json_t *tranger2_topic_key_range( // return is yours
    json_t *tranger,
    const char *topic_name,
    const char *key
)
{
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        return NULL;    // Error already logged
    }
    json_t *cache_total = get_cache_total(topic, key);
    if(!cache_total) {
        return NULL;    // Unknown key: silent, it's a legitimate question
    }

    return json_deep_copy(cache_total);
}

/***************************************************************************
   TRUE if the topic is open in this tranger. Silent: a closed topic is a
   legitimate answer here, not an error.
 ***************************************************************************/
PUBLIC BOOL tranger2_topic_is_open(
    json_t *tranger,
    const char *topic_name
)
{
    if(!tranger || empty_string(topic_name)) {
        return FALSE;
    }
    json_t *topics = json_object_get(tranger, "topics");

    return json_object_get(topics, topic_name)? TRUE:FALSE;
}

/***************************************************************************
   Return topic name of topic.
 ***************************************************************************/
PUBLIC const char *tranger2_topic_name(
    json_t *topic
)
{
    return kw_get_str(0, topic, "topic_name", "", KW_REQUIRED);
}

/***************************************************************************
   Close record topic.
 ***************************************************************************/
PUBLIC int tranger2_close_topic(
    json_t *tranger,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger_close_topic(): Topic not found",
            "database",     "%s", kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
            "topic",        "%s", topic_name,
            NULL
        );
        return -1;
    }

    close_fd_opened_files(gobj, topic, NULL);

    // MONITOR Master Unwatching (MI) topic /disks/
    yev_loop_h yev_loop = (yev_loop_h)kw_get_int(gobj, tranger, "yev_loop", 0, KW_REQUIRED);
    BOOL master = json_boolean_value(json_object_get(tranger, "master"));
    if(yev_loop && master) {
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_debug(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_YEV_LOOP,
                "msg",              "%s", "MASTER: Unwatching (MI) topic /disks/",
                "msg2",             "%s", "👓🔶 MASTER:  Unwatching (MI) topic /disks/",
                "action",           "%s", "fs_stop_watcher_event()",
                NULL
            );
        }

        fs_event_t *fs_event_master = (fs_event_t *)kw_get_int(
            gobj, topic, "fs_event_master", 0, KW_REQUIRED
        );
        if(fs_event_master) {
            fs_stop_watcher_event(fs_event_master);
        }
    }

    tranger2_close_all_lists(tranger, topic_name, "", "");

    json_t *jn_topics = kw_get_dict_value(gobj, tranger, "topics", 0, KW_REQUIRED);
    json_object_del(jn_topics, topic_name);

    return 0;
}

/***************************************************************************
   Delete topic. Alias delete table.
 ***************************************************************************/
PUBLIC int tranger2_delete_topic(
    json_t *tranger,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    BOOL master = tranger_is_master(gobj, tranger);

    if(!master) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can delete",
            "topic_name",   "%s", topic_name?topic_name:"",
            NULL
        );
        return -1;
    }
    if(!topic_name_is_confined(gobj, tranger, topic_name, __FUNCTION__)) {
        return -1;
    }

    /*
     *  Build directory path first so we can check existence without
     *  the ERROR log that tranger2_topic() emits for missing topics.
     */
    char directory[PATH_MAX];
    if(!format_path(gobj, directory, sizeof(directory), "%s/%s",
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
            topic_name)) {
        return -1;  // Error already logged
    }

    if(access(directory, F_OK) != 0) {
        /*
         *  Topic directory does not exist on disk — nothing to delete.
         *  This is not an error: the caller may be doing a pre-creation
         *  cleanup and the topic was never created.
         */
        return 0;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Topic not found",
            "topic",        "%s", topic_name,
            NULL
        );
        return -1;
    }

    if(json_boolean_value(json_object_get(topic, "system_topic"))) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete topic: system topic",
            "topic",        "%s", topic_name,
            NULL
        );
        return -1;
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Deleting topic",
        "topic",        "%s", topic_name,
        "directory",    "%s", directory,
        NULL
    );

    /*
     *  Close topic
     */
    tranger2_close_topic(tranger, topic_name);

    /*
     *  Check if the topic already exists
     */
    int ret = rmrdir(directory);
    tr2_touch_parent(tranger, directory);
    return ret;
}

/***************************************************************************
 *  A backup that failed after the topic was closed: the topic is still
 *  where it was, whole, and it is opened again. Up to 7.25.4 it was left
 *  closed, and a queue whose backup failed (tr_queue) had no topic for the
 *  rest of its life.
 ***************************************************************************/
PRIVATE void reopen_topic_not_backed_up(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name
)
{
    if(!tranger2_open_topic(tranger, topic_name, TRUE)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Backup of topic failed, and the topic cannot be opened again",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "Backup of topic failed: the topic is opened again as it was, not backed up",
        "topic_name",   "%s", topic_name,
        NULL
    );
}

/***************************************************************************
 *  The backup moved the topic and could not create it again: what the
 *  create left is removed, the backup is moved back, and the topic opened
 *  again. When the backup cannot be moved back the data is still in it,
 *  and that is said CRITICAL, with both paths.
 ***************************************************************************/
PRIVATE void put_back_topic_not_backed_up(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    const char *directory,
    const char *backup_directory
)
{
    if(json_object_get(json_object_get(tranger, "topics"), topic_name)) {
        tranger2_close_topic(tranger, topic_name);
    }
    if(is_directory(directory)) {
        rmrdir(directory);  // what the create left; a failure is logged, and the rename fails
    }
    if(rename(backup_directory, directory) < 0) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Backup of topic failed, and the backup cannot be moved back: the data of the topic is in the backup",
            "topic_name",   "%s", topic_name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            "backup",       "%s", backup_directory,
            "path",         "%s", directory,
            NULL
        );
        return;
    }
    touch_renamed(tranger, backup_directory, directory);
    reopen_topic_not_backed_up(gobj, tranger, topic_name);
}

/***************************************************************************
   Backup topic and re-create it.
   If ``backup_path`` is empty then it will be used the topic path
   If ``backup_name`` is empty then it will be used ``topic_name``.bak
   If overwrite_backup is TRUE and backup exists then it will be overwrited.
   Return the new topic, or NULL (logged): when the failure comes after the
   topic was closed, the topic is opened again as it was -- when it comes
   after the move (the new topic cannot be created), the backup is moved
   back first.
 ***************************************************************************/
PUBLIC json_t *tranger2_backup_topic(
    json_t *tranger,
    const char *topic_name,
    const char *backup_path,
    const char *backup_name,
    BOOL overwrite_backup,
    tranger_backup_deleting_callback_t tranger_backup_deleting_callback
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    BOOL master = tranger_is_master(gobj, tranger);

    if(!master) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can back up",
            "topic_name",   "%s", topic_name?topic_name:"",
            NULL
        );
        return 0;
    }
    if(!topic_name_is_confined(gobj, tranger, topic_name, __FUNCTION__)) {
        return 0;
    }

    /*
     *  Close topic
     */
    tranger2_close_topic(tranger, topic_name);

    /*-------------------------------*
     *  Get original directory
     *-------------------------------*/
    char directory[PATH_MAX];
    if(!format_path(gobj, directory, sizeof(directory), "%s/%s",
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
            topic_name)) {
        reopen_topic_not_backed_up(gobj, tranger, topic_name);
        return 0;   // Error already logged
    }

    /*
     *  Check if topic already exists
     */
    if(!is_directory(directory)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot back up topic, its directory not found",
            "topic_name",   "%s", topic_name,
            "path",         "%s", directory,
            NULL
        );
        return 0;
    }

    /*-------------------------------*
     *  Get backup directory
     *-------------------------------*/
    /*
     *  Cut, the backup directory is another one, and an overwrite_backup
     *  removed it (up to 7.29.3)
     */
    char backup_directory[PATH_MAX];
    const char *backup_base = empty_string(backup_path)?
        kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED) : backup_path;
    size_t backup_base_len = strlen(backup_base);
    const char *backup_sep = (backup_base_len > 0 && backup_base[backup_base_len-1] == '/')?
        "" : "/";
    if(!format_path(gobj, backup_directory, sizeof(backup_directory),
            empty_string(backup_name)? "%s%s%s.bak" : "%s%s%s",
            backup_base, backup_sep, empty_string(backup_name)? topic_name : backup_name)) {
        reopen_topic_not_backed_up(gobj, tranger, topic_name);
        return 0;   // Error already logged
    }

    if(is_directory(backup_directory)) {
        if(overwrite_backup) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Backup timeranger topic, deleting",
                "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
                "topic",        "%s", topic_name,
                "path",         "%s", backup_directory,
                NULL
            );
            BOOL notmain = FALSE;
            if(tranger_backup_deleting_callback) {
                notmain = tranger_backup_deleting_callback(tranger, topic_name, backup_directory);
            }
            if(!notmain) {
                rmrdir(backup_directory);
            }
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "backup_directory EXISTS",
                "path",         "%s", backup_directory,
                NULL
            );
            reopen_topic_not_backed_up(gobj, tranger, topic_name);
            return 0;
        }
    }

    /*-------------------------------*
     *      Load topic files
     *-------------------------------*/
    /*
     *  topic_desc
     */
    json_t *topic_desc = load_persistent_json(
        gobj,
        directory,
        "topic_desc.json",
        0,
        0,
        FALSE, // exclusive
        FALSE // silence
    );
    if(!topic_desc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot load topic_desc.json",
            NULL
        );
        reopen_topic_not_backed_up(gobj, tranger, topic_name);
        return 0;
    }

    /*
     *  topic_cols
     */
    json_t *topic_cols = load_json_from_file(
        gobj,
        directory,
        "topic_cols.json",
        0
    );

    /*
     *  topic_var
     */
    json_t *jn_topic_var = load_json_from_file(
        gobj,
        directory,
        "topic_var.json",
        0
    );

    /*-------------------------------*
     *      Move!
     *-------------------------------*/
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Backup timeranger topic, moving",
        "database",     "%s", kw_get_str(gobj, tranger, "database", "", KW_REQUIRED),
        "topic",        "%s", topic_name,
        "src",          "%s", directory,
        "dst",          "%s", backup_directory,
        NULL
    );
    if(rename(directory, backup_directory)<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "cannot backup topic",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            "src",          "%s", directory,
            "dst",          "%s", backup_directory,
            NULL
        );
        JSON_DECREF(topic_desc)
        JSON_DECREF(topic_cols)
        JSON_DECREF(jn_topic_var)
        reopen_topic_not_backed_up(gobj, tranger, topic_name);
        return 0;
    }
    touch_renamed(tranger, directory, backup_directory);

    if(!jn_topic_var) {
        jn_topic_var = json_object();
    }

    /*
     *  A create that fails here is recovered below (the backup is moved
     *  back), so its CRITICALs do not end the process: the exit bits of
     *  on_critical_error are off during the create. Up to 7.25.4 a tranger
     *  opened with LOG_OPT_EXIT_ZERO (the MQTT broker's queues, C_TRANGER's
     *  default) exited at the first failed mkdir, before the put-back, and
     *  the data of the topic stayed in the backup until moved back by hand.
     */
    json_int_t on_critical_error = kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED);
    json_object_set_new(
        tranger,
        "on_critical_error",
        json_integer(on_critical_error & ~(json_int_t)(LOG_OPT_EXIT_ZERO|LOG_OPT_EXIT_NEGATIVE|LOG_OPT_ABORT))
    );
    json_t *topic = tranger2_create_topic(
        tranger,
        topic_name,
        kw_get_str(gobj, topic_desc, "pkey", "", KW_REQUIRED),
        kw_get_str(gobj, topic_desc, "tkey", "", KW_REQUIRED),
        json_incref(topic_desc),
        (system_flag2_t)kw_get_int(gobj, topic_desc, "system_flag", 0, KW_REQUIRED),
        topic_cols,     // owned
        jn_topic_var    // owned
    );
    json_object_set_new(tranger, "on_critical_error", json_integer(on_critical_error));

    JSON_DECREF(topic_desc)

    if(!topic) {
        /*
         *  Moved, and the new topic cannot be created (ENOSPC, a mkdir
         *  that fails): the backup is put back where the topic was, and
         *  the topic opened again, as for a failure before the move. Up to
         *  7.25.4 the data stayed in the backup and nothing was opened:
         *  a queue had no topic until a restart, and its size read 0, so
         *  the backup was never tried again.
         */
        put_back_topic_not_backed_up(gobj, tranger, topic_name, directory, backup_directory);
        return 0;
    }
    return topic;
}

/***************************************************************************
   Write topic var
 ***************************************************************************/
PUBLIC int tranger2_write_topic_var(
    json_t *tranger,
    const char *topic_name,
    json_t *jn_topic_var  // owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!jn_topic_var) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "jn_topic_var EMPTY",
            NULL
        );
        return -1;
    }
    if(!json_is_object(jn_topic_var)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "jn_topic_var is NOT DICT",
            NULL
        );
        JSON_DECREF(jn_topic_var)
        return -1;
    }

    BOOL master = tranger_is_master(gobj, tranger);
    if(!master) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can write",
            NULL
        );
        JSON_DECREF(jn_topic_var)
        return -1;
    }
    if(!topic_name_is_confined(gobj, tranger, topic_name, __FUNCTION__)) {
        JSON_DECREF(jn_topic_var)
        return -1;
    }
    char directory[PATH_MAX];
    snprintf(
        directory,
        sizeof(directory),
        "%s/%s",
        kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
        topic_name
    );

    json_t *topic_var = load_json_from_file(
        gobj,
        directory,
        "topic_var.json",
        0
    );
    if(!topic_var) {
        topic_var = json_object();
    }
    json_object_update(topic_var, jn_topic_var);
    json_decref(jn_topic_var);

    /*
     *  Through a temporary file and a rename, never in place: this runs on
     *  every create of a rowid-key node (treedb's `last_rowid_id`), and a
     *  process that dies between a truncate and a write leaves the file
     *  empty (7.25.4 wrote it in place). Not fsync'ed: see
     *  replace_topic_var.
     */
    return replace_topic_var(gobj, tranger, directory, topic_name, topic_var, FALSE);
}

/***************************************************************************
   Write topic cols
   It REPLACES the topic's `cols`: treedb keeps a reading of a topic's
   columns while its `cols` is the same json, so a description of a
   column is never changed in place (see YUNO_TREEDB.md, 3.5)
 ***************************************************************************/
PUBLIC int tranger2_write_topic_cols(
    json_t *tranger,
    const char *topic_name,
    json_t *jn_topic_cols  // owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!jn_topic_cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "jn_topic_cols EMPTY",
            NULL
        );
        return -1;
    }
    if(!json_is_object(jn_topic_cols) && !json_is_array(jn_topic_cols)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "jn_topic_cols MUST BE dict or list",
            NULL
        );
        JSON_DECREF(jn_topic_cols)
        return -1;
    }

    BOOL master = tranger_is_master(gobj, tranger);
    if(!master) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can write",
            NULL
        );
        JSON_DECREF(jn_topic_cols)
        return -1;
    }
    if(!topic_name_is_confined(gobj, tranger, topic_name, __FUNCTION__)) {
        JSON_DECREF(jn_topic_cols)
        return -1;
    }
    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory),
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED), topic_name, NULL)) {
        JSON_DECREF(jn_topic_cols)
        return -1;  // Error already logged
    }

    /*
     *  Replaced, never written in place, and the memory takes the new cols
     *  only when the file did: up to 7.25.4 it took them BEFORE the write,
     *  whose result was ignored, and answered 0. Durable (fsync of the
     *  file and of its directory, see replace_json_file()): a
     *  topic_version change writes these cols and THEN a durable
     *  topic_var.json with the new version, and the version must never
     *  survive a power cut that the cols did not. The cols are written when a topic
     *  is created, re-versioned or re-ordered: rarely, never per record.
     */
    if(replace_json_file(gobj, tranger, directory, "topic_cols.json", jn_topic_cols, TRUE, FALSE) < 0) {
        JSON_DECREF(jn_topic_cols)
        return -1;  // Error already logged
    }

    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(topic) {
        json_object_set(topic, "cols", jn_topic_cols);
    }
    JSON_DECREF(jn_topic_cols)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tranger2_topic_desc( // Return MUST be decref
    json_t *tranger,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        // Error already logged
        return 0;
    }
    /*
     *  `pkey2s` travels with the descriptor: a topic whose pkey is
     *  synthetic (a `rowid`/`uuid` flagged id) is unreadable without it,
     *  because the name a human knows the record by lives in the
     *  secondary key. A viewer that only gets the pkey can do nothing
     *  but print the rowid. Absent keys are skipped, so a topic without
     *  secondary keys is unaffected.
     *
     *  So do the two marks a topic can carry beyond its columns:
     *  `system_topic` (it cannot be deleted) and `main_topic` (the tree
     *  of the treedb hangs from it, stamped by treedb_open_db from the
     *  schema). A viewer draws both, and neither is readable from `cols`.
     */
    const char *fields[] = {
        "topic_name",
        "pkey",
        "pkey2s",
        "tkey",
        "system_flag",
        "topic_version",
        "system_topic",
        "main_topic",
        0
    };

    /*
     *  The topic is a json, not a kw: what topic_var.json gave it is merged
     *  into it, a "gbuffer" key included, and a clone as a kw
     *  (kw_clone_by_path) took that integer for a gbuffer (up to 7.30.17).
     */
    json_t *desc = json_object();
    for(int i = 0; fields[i]; i++) {
        json_t *jn_value = json_object_get(topic, fields[i]);
        if(jn_value) {
            json_object_set(desc, fields[i], jn_value);
        }
    }

    json_t *cols = kwid_new_list(gobj, topic, KW_VERBOSE, "cols");
    json_object_set_new(desc, "cols", cols);

    return desc;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tranger2_list_topic_desc_cols( // Return MUST be decref
    json_t *tranger,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        // Error already logged
        return 0;
    }
    return kwid_new_list(gobj, topic, KW_VERBOSE, "cols");
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tranger2_dict_topic_desc_cols( // Return MUST be decref
    json_t *tranger,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        // Error already logged
        return 0;
    }

    /*
     *  The cols of a topic are a dict: what kwid_new_dict() answers for a
     *  dict is the dict, increfed, and the treedb asks for it 3 or 4 times
     *  per write of a node. Read directly, without the formatting and the
     *  split of the path. A list (the cols of an older schema) or anything
     *  else is still answered by kwid_new_dict().
     */
    json_t *cols = json_object_get(topic, "cols");
    if(json_is_object(cols)) {
        return json_incref(cols);
    }
    return kwid_new_dict(gobj, topic, KW_VERBOSE, "cols");
}

/***************************************************************************
 *  Get fullpath of filename in content or md2 level
 *  The directory will be create if it's master
 ***************************************************************************/
PRIVATE char *get_file_id(
    char *bf,
    int bfsize,
    json_t *tranger,
    json_t *topic,
    uint64_t __t__ // WARNING must be in seconds!
)
{
    hgobj gobj = 0;
    *bf = 0;

    struct tm *tm = gmtime((time_t *)&__t__);
    if(!tm) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gmtime() FAILED",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }

    const char *filename_mask = json_string_value(json_object_get(topic, "filename_mask"));
    if(empty_string(filename_mask)) {
        filename_mask = json_string_value(json_object_get(tranger, "filename_mask"));
    }

    if(empty_string(filename_mask) || strftime(bf, (size_t)bfsize, filename_mask, tm) == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "filename_mask gives no file id",
            "filename_mask","%s", filename_mask?filename_mask:"",
            "t",            "%lu", (unsigned long)__t__,
            NULL
        );
        *bf = 0;
        return NULL;
    }
    return bf;
}

/***************************************************************************
 *  Get fullpath of filename in content or md2 level
 *  The directory will be create if it's master
 ***************************************************************************/
PRIVATE char *get_t_filename(
    char *bf,
    int bfsize,
    json_t *tranger,
    json_t *topic,
    BOOL for_data,  // TRUE for data, FALSE for md2
    uint64_t __t__ // WARNING must be in seconds!
)
{
    char filename[NAME_MAX];
    if(!get_file_id(filename, sizeof(filename), tranger, topic, __t__)) {
        // Error already logged
        if(bfsize > 0) {
            *bf = 0;
        }
        return NULL;
    }

    snprintf(bf, bfsize, "%s.%s",
        filename,
        for_data?"json":"md2"
    );

    return bf;
}

/***************************************************************************
 *  The critical of a file that cannot be created leaves the process when
 *  the tranger's on_critical_error says so, except with `keep_running`:
 *  then its exit bits are dropped, and the caller -- an append with content
 *  to take back -- logs the critical that exits once it has done so.
 ***************************************************************************/
PRIVATE log_opt_t critical_opt(hgobj gobj, json_t *tranger, BOOL keep_running)
{
    log_opt_t opt = (log_opt_t)kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED);
    if(keep_running) {
        opt &= ~(LOG_OPT_EXIT_ZERO|LOG_OPT_EXIT_NEGATIVE|LOG_OPT_ABORT);
    }
    return opt;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_file(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *full_path,
    BOOL keep_running   // see critical_opt()
)
{
    BOOL master = json_boolean_value(json_object_get(tranger, "master"));
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));

    /*----------------------------------------*
     *  Create (only)the new file if master
     *----------------------------------------*/
    if(!master) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "path",         "%s", full_path,
            "msg",          "%s", "Only master can write",
            NULL
        );
        return -1;
    }

    /*------------------------------*
     *      Check key directory
     *      create it not exist
     *------------------------------*/
    char path_key[PATH_MAX];
    if(!format_path(gobj, path_key, sizeof(path_key), "%s/keys/%s", topic_dir, key)) {
        return -1;  // Error already logged
    }
    if(!is_directory(path_key)) {
        if(master) {
            int xpermission = (int)kw_get_int(
                gobj,
                topic,
                "xpermission",
                (int)kw_get_int(gobj, tranger, "xpermission", 02770, KW_REQUIRED),
                0
            );
            if(mkrdir(path_key, xpermission)<0) {
                gobj_log_critical(gobj, critical_opt(gobj, tranger, keep_running),
                    "function",     "%s", __FUNCTION__,
                    "path",         "%s", path_key,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot create subdir. mkrdir() FAILED",
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            }
            tr2_touch_parent(tranger, path_key);
        } else {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "path",         "%s", path_key,
                "msg",          "%s", "key directory not found",
                NULL
            );
            return -1;
        }
    }

    /*-----------------------------------------*
     *  Check if there are many files opened
     *-----------------------------------------*/
    json_t *wr_fd = kw_get_subdict_value(gobj, topic, "wr_fd_files", key, 0, 0); // no required
    // it could be the first time
    if(json_object_size(wr_fd)>=2) {
        close_fd_wr_files(gobj, topic, key);
    }

    int fp = newfile(full_path, (int)kw_get_int(gobj, tranger, "rpermission", 0, KW_REQUIRED), FALSE);
    if(fp < 0) {
        if(errno == EMFILE) {
            struct rlimit rl = {0};
            getrlimit(RLIMIT_NOFILE, &rl);

            gobj_log_error(gobj, 0,
                "function",             "%s", __FUNCTION__,
                "msgset",               "%s", MSGSET_INTERNAL,
                "path",                 "%s", full_path,
                "msg",                  "%s", "TOO MANY OPEN FILES 1",
                "current soft limit",   "%d", rl.rlim_cur,
                "current hard limit",   "%d", rl.rlim_max,
                NULL
            );
            close_fd_wr_files(gobj, topic, "");

            fp = newfile(full_path, (int)kw_get_int(gobj, tranger, "rpermission", 0, KW_REQUIRED), FALSE);
            if(fp < 0) {
                gobj_log_critical(gobj, critical_opt(gobj, tranger, keep_running),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot create json file, after close files",
                    "path",         "%s", full_path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
                return -1;
            }
        } else {
            gobj_log_critical(gobj, critical_opt(gobj, tranger, keep_running),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create json file",
                "path",         "%s", full_path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return -1;
        }
    }
    tr2_touch_path(tranger, path_key);

    return fp;
}

/***************************************************************************
 *  The key of a record of an integer key topic, as
 *  snprintf(bf, bfsize, "%0*"PRIu64, 19, i) writes it (at least 19 digits,
 *  zeros on the left, cut at bfsize-1 bytes), without the formatter: it is
 *  built on every append
 ***************************************************************************/
PRIVATE void build_int_key(char *bf, size_t bfsize, uint64_t i)
{
    char digits[24];    // uint64_t has 20 digits at most
    size_t n = 0;
    do {
        digits[n++] = (char)('0' + (i % 10));
        i /= 10;
    } while(i);
    while(n < 19) {
        digits[n++] = '0';
    }

    if(bfsize == 0) {
        return;
    }
    size_t len = MIN(n, bfsize - 1);
    for(size_t k = 0; k < len; k++) {
        bf[k] = digits[n - 1 - k];
    }
    bf[len] = 0;
}

/***************************************************************************
 *  "<file_id>.<ext>" in bf, as snprintf(bf, bfsize, "%s.%s", file_id, ext)
 *  writes it, without the formatter: an append names two files, a read of
 *  a record one. A NULL file_id or a name that does not fit is logged
 ***************************************************************************/
PRIVATE void build_file_name(char *bf, size_t bfsize, const char *file_id, const char *ext)
{
    if(bfsize == 0) {
        return;
    }
    if(!file_id) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "file_id NULL",
            "ext",          "%s", ext,
            NULL
        );
        file_id = "";
    }
    size_t room = bfsize - 1;
    size_t ln_id = strlen(file_id);
    size_t ln_ext = strlen(ext);
    if(ln_id + 1 + ln_ext > room) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "file name too long, cut",
            "file_id",      "%s", file_id,
            "ext",          "%s", ext,
            "size",         "%d", (int)bfsize,
            NULL
        );
    }
    size_t n = MIN(ln_id, room);
    memcpy(bf, file_id, n);
    if(n < room) {
        bf[n++] = '.';
        size_t m = MIN(ln_ext, room - n);
        memcpy(bf + n, ext, m);
        n += m;
    }
    bf[n] = 0;
}

/***************************************************************************
 *  snprintf() of a path into bf. A path that does not fit is refused:
 *  NULL, with an ERROR naming the format and the part that fitted. Cut by
 *  snprintf(), it is another path, and up to 7.29.3 it was read, written
 *  or made in silence.
 ***************************************************************************/
PRIVATE char *format_path(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *fmt,
    ...
)
{
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(bf, bfsize, fmt, ap);
    va_end(ap);
    if(len < 0 || (size_t)len >= bfsize) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Path too long, it does not fit in its buffer",
            "format",       "%s", fmt,
            "path",         "%s", bfsize? bf : "",
            "length",       "%d", len,
            "size",         "%d", (int)bfsize,
            NULL
        );
        return NULL;
    }
    return bf;
}

/***************************************************************************
 *  Called only from master
 ***************************************************************************/
PRIVATE int get_topic_wr_fd( // optimized
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    BOOL for_data,
    const char *file_id,    // get_file_id() of the record's __t__
    BOOL keep_running       // see critical_opt()
)
{
    char full_path[PATH_MAX];
    char relative_path[PATH_MAX];
    char filename[NAME_MAX*2];

    /*-----------------------------*
     *      Check file
     *-----------------------------*/
    build_file_name(filename, sizeof(filename), file_id, for_data?"json":"md2");

    /*------------------------------------------*
     *  Open content file fd,
     *  look if already opened else create it
     *------------------------------------------*/
    int fd = (int)json_integer_value(
        json_object_get(
            json_object_get(
                json_object_get(
                    topic,
                    "wr_fd_files"
                ),
                key
            ),
            filename
        )
    );

    if(fd<=0) {
        BOOL master = json_boolean_value(json_object_get(tranger, "master"));
        const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
        if(!format_path(gobj, full_path, sizeof(full_path), "%s/keys/%s/%s", topic_dir, key, filename)) {
            return -1;  // Error already logged: no file is written at a cut path
        }

        if(master) {
            trim_fd_files(gobj, tranger, topic, key, file_id);
            fd = open(full_path, O_RDWR|O_NOFOLLOW|O_CLOEXEC, 0);
            if(fd < 0) {
                if(errno == EMFILE) {
                    struct rlimit rl = {0};
                    getrlimit(RLIMIT_NOFILE, &rl);

                    gobj_log_error(gobj, 0,
                        "function",             "%s", __FUNCTION__,
                        "msgset",               "%s", MSGSET_INTERNAL,
                        "path",                 "%s", full_path,
                        "msg",                  "%s", "TOO MANY OPEN FILES 2",
                        "current soft limit",   "%d", rl.rlim_cur,
                        "current hard limit",   "%d", rl.rlim_max,
                        NULL
                    );

                    close_fd_wr_files(gobj, topic, "");
                    fd = open(full_path, O_RDWR|O_NOFOLLOW|O_CLOEXEC, 0);
                }
                if(fd < 0) {
                    fd = create_file(gobj, tranger, topic, key, full_path, keep_running);
                }
            }
        } else {
            fd = open(full_path, O_RDONLY|O_CLOEXEC, 0);
        }

        if(fd<0) {
            gobj_log_critical(gobj,
                master? critical_opt(gobj, tranger, keep_running) : 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open file to write",
                "path",         "%s", full_path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return -1;
        }
        if(master) {
            /*
             *  Once for each open, not for each write: a sync closes the
             *  files open to write, so the next write of a file comes here
             */
            tr2_touch_path(tranger, full_path);
        }

        snprintf(relative_path, sizeof(relative_path), "%s`%s", key, filename);

        // change to native jansson functions
        // kw_set_dict_value(
        //     gobj,
        //     kw_get_dict(
        //         gobj,
        //         topic,
        //         "wr_fd_files",
        //         0,
        //         KW_REQUIRED
        //     ),
        //     relative_path,
        //     json_integer(fd)
        // );
        json_t *wr_fd_files = json_object_get(topic, "wr_fd_files");
        json_t *key_dict = json_object_get(wr_fd_files, key);
        if(!key_dict) {
            key_dict = json_object();
            json_object_set_new(wr_fd_files, key, key_dict);
        }
        json_object_set_new(key_dict, filename, json_integer(fd));
    }

    return fd;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int get_topic_rd_fd(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    BOOL for_data
)
{
    char full_path[PATH_MAX];
    char relative_path[NAME_MAX*2];
    char filename[NAME_MAX];

    /*-----------------------------*
     *      Check file
     *-----------------------------*/
    //const char *file_id = json_string_value(json_object_get(segment, "id"));
    build_file_name(filename, sizeof(filename), file_id, for_data?"json":"md2");

    int fd = (int)json_integer_value(
        json_object_get(
            json_object_get(
                json_object_get(
                    topic,
                    "rd_fd_files"
                ),
                key
            ),
            filename
        )
    );

    if(fd<=0) {
        const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
        if(!format_path(gobj, full_path, sizeof(full_path), "%s/keys/%s/%s", topic_dir, key, filename)) {
            return -1;  // Error already logged: no file is read at a cut path
        }

        /*-----------------------------*
         *      Open content file
         *-----------------------------*/
        trim_fd_files(gobj, tranger, topic, key, file_id);
        fd = open(full_path, O_RDONLY|O_CLOEXEC, 0);
        if(fd < 0) {
            if(errno == EMFILE) {
                struct rlimit rl = {0};
                getrlimit(RLIMIT_NOFILE, &rl);

                gobj_log_error(gobj, 0,
                    "function",             "%s", __FUNCTION__,
                    "msgset",               "%s", MSGSET_INTERNAL,
                    "path",                 "%s", full_path,
                    "msg",                  "%s", "TOO MANY OPEN FILES 3",
                    "current soft limit",   "%d", rl.rlim_cur,
                    "current hard limit",   "%d", rl.rlim_max,
                    NULL
                );

                close_fd_rd_files(gobj, topic, "");
                fd = open(full_path, O_RDONLY|O_CLOEXEC, 0);
            }
        }
        if(fd<0) {
            /*
             *  A failed READ never leaves the process, on_critical_error or
             *  not: nothing was written, and the caller answers an error. It
             *  is reached by a key deleted under an open iterator, and with
             *  on_critical_error=2 it was an exit(0) nobody relaunches.
             *  A file that is not there (ENOENT) is that race -- its key
             *  deleted under the reader, a follower reading by path -- not
             *  a broken system: a warning.
             */
            int last_errno = errno;
            char key_path[PATH_MAX];
            build_path(key_path, sizeof(key_path), topic_dir, "keys", key, NULL);
            if(last_errno == ENOENT &&
                    json_boolean_value(json_object_get(tranger, "master")) &&
                    is_directory(key_path)) {
                /*
                 *  The master deletes a key whole, in this process, before
                 *  any read can follow: a file missing from a key still on
                 *  disk is a store damaged, not a race (up to 7.25.21 it was
                 *  a warning too)
                 */
                gobj_log_critical(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot open file to read",
                    "reason",       "%s", "missing from a key that is on disk: the store is damaged",
                    "path",         "%s", full_path,
                    "errno",        "%d", last_errno,
                    "serrno",       "%s", strerror(last_errno),
                    NULL
                );
            } else if(last_errno == ENOENT) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Cannot open file to read",
                    "reason",       "%s", "gone: its key deleted under the reader, or the file purged",
                    "path",         "%s", full_path,
                    NULL
                );
            } else {
                gobj_log_critical(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot open file to read",
                    "path",         "%s", full_path,
                    "errno",        "%d", last_errno,
                    "serrno",       "%s", strerror(last_errno),
                    NULL
                );
            }
            return -1;
        }

        snprintf(relative_path, sizeof(relative_path), "%s`%s", key, filename);

        // change to native jansson functions
        // kw_set_dict_value(
        //     gobj,
        //     kw_get_dict(
        //         gobj,
        //         topic,
        //         "rd_fd_files",
        //         0,
        //         KW_REQUIRED
        //     ),
        //     relative_path,
        //     json_integer(fd)
        // );
        json_t *rd_fd_files = json_object_get(topic, "rd_fd_files");
        json_t *key_dict = json_object_get(rd_fd_files, key);
        if(!key_dict) {
            key_dict = json_object();
            json_object_set_new(rd_fd_files, key, key_dict);
        }
        json_object_set_new(key_dict, filename, json_integer(fd));
    }

    return fd;
}

/*
 *  The size read_record_content() last read (fstat) of a content file, and
 *  the read descriptor it is of; -1: none. Forgotten when a kept
 *  descriptor is closed (close_key_fd_files()).
 */
PRIVATE int last_content_fd = -1;
PRIVATE uint64_t last_content_size = 0;

/***************************************************************************
 *  Close the descriptors of one key (`jn_value`: its files, by name) and
 *  forget it
 ***************************************************************************/
PRIVATE void close_key_fd_files(
    hgobj gobj,
    json_t *fd_files,
    const char *key,
    json_t *jn_value
)
{
    last_content_fd = -1;   // a closed number can be another file's next

    if(json_is_object(jn_value)) {
        json_t *jn_value2;
        const char *key2;
        void *tmp2;
        json_object_foreach_safe(jn_value, tmp2, key2, jn_value2) {
            /*  The value of the iteration (a file name is a key, not a path)  */
            int fd = json_is_integer(jn_value2)? (int)json_integer_value(jn_value2) : -1;
            if(fd >= 0) {
                close(fd);
            }
            json_object_del(jn_value, key2);
        }
    } else {
        int fd = (int)json_integer_value(jn_value);
        if(json_is_integer(jn_value) && fd >= 0) {
            close(fd);
        }
    }
    json_object_del(fd_files, key);
}

/***************************************************************************
 *  Close the descriptors of `key_`, or of every key if it is empty. One key
 *  is looked up: up to 7.25.21 every open key was walked to find it, at
 *  every delete of a key (a follower: once per feed that heard it).
 ***************************************************************************/
PRIVATE int close_fd_files(
    hgobj gobj,
    json_t *fd_files,
    const char *key_
)
{
    if(!empty_string(key_)) {
        json_t *jn_value = json_object_get(fd_files, key_);
        if(jn_value) {
            close_key_fd_files(gobj, fd_files, key_, jn_value);
        }
        return 0;
    }

    json_t *jn_value;
    const char *key;
    void *tmp;
    json_object_foreach_safe(fd_files, tmp, key, jn_value) {
        close_key_fd_files(gobj, fd_files, key, jn_value);
    }

    return 0;
}

/***************************************************************************
 *  The descriptors a tranger keeps open have a ceiling.
 *
 *  A descriptor is kept from the first write or read of its file until
 *  its topic is closed, two a file of a key (its md2 and its content). A
 *  topic of N keys written, or loaded, in the life of the process held
 *  2*N of them, and so did ONE key read across N files (a file a day, read
 *  over its history): the process ran out (EMFILE) in whatever opened a
 *  file next -- an accept(), the topic_var.json of a rowid create --
 *  before the timeranger did, the only one that reacts to it (it closes
 *  the descriptors of that topic and opens again).
 *
 *  Called when a file of `key` (`file_id`: its md2 or its content) is
 *  going to be opened and kept in a cache of `topic`. The tranger has a
 *  room: the files it can open before its descriptors are counted again
 *  (fd_cache_room()). With no room left the descriptors kept in every
 *  cache of the tranger are counted, and at the ceiling
 *  (FD_CACHE_LIMIT_DIVISOR) they are all closed but those of `file_id` of
 *  `key` in `topic`, to write and to read: a caller can hold one of them
 *  while it asks for the other (an append: its content, then its md2).
 *  No descriptor is held across a callback, and nothing is kept IN a
 *  descriptor (an append seeks the end, a read gives its offset): a
 *  closed file is opened again by its next write or read. Below the
 *  ceiling nothing changes. Up to 7.33.0 nothing was counted; then the
 *  KEYS were, when one entered a cache, and a key of many files was one.
 *
 *  The key whose new records the feeds are being told (`publishing_key`)
 *  is left: a callback of the batch may read another key.
 *
 *  A FOLLOWER has only descriptors to read, and some of them are more than
 *  a cache: the ones an rt_disk feed checked to be the life of a link
 *  (keys_are_the_life_of(), `rd_fd_life`) hold the files of that life, and
 *  the next records of the key are read through them whatever keys/<key>/
 *  is by then. Those are neither counted nor closed. The others were opened
 *  by path, by a load or a page, checked against nothing: closed, the next
 *  read opens the path again, as the first one did.
 *
 *  A MASTER that feeds itself by disk (a configuration of tests) has those
 *  marks too, and needs none: keys/<key>/ is what it wrote, and it forgets
 *  the descriptors of a key when it deletes it. Its files are closed like
 *  any other, and their mark with them (`rd_fd_life` says what the
 *  descriptors KEPT were checked to be).
 ***************************************************************************/
typedef struct {
    const json_t *tranger;  // compared, never read: a tranger gone leaves its slot to be reused
    size_t room;            // the files it can still open before its descriptors are counted
} fd_cache_room_t;

PRIVATE size_t *fd_cache_room(const json_t *tranger)
{
    static fd_cache_room_t rooms[FD_CACHE_TRANGERS];
    static unsigned int next_slot = 0;

    for(int i = 0; i < FD_CACHE_TRANGERS; i++) {
        if(rooms[i].tranger == tranger) {
            return &rooms[i].room;
        }
    }
    fd_cache_room_t *slot = &rooms[next_slot++ % FD_CACHE_TRANGERS];
    slot->tranger = tranger;
    slot->room = 0;     // counted at its next open
    return &slot->room;
}

PRIVATE size_t fd_files_kept(json_t *fd_files)
{
    size_t kept = 0;
    const char *key_; json_t *jn_value;
    json_object_foreach(fd_files, key_, jn_value) {
        kept += json_is_object(jn_value)? json_object_size(jn_value) : 1;
    }
    return kept;
}

PRIVATE BOOL fd_file_is_of(const char *filename, const char *file_id)
{
    size_t ln = strlen(file_id);
    return (strncmp(filename, file_id, ln) == 0 && filename[ln] == '.')? TRUE : FALSE;
}

PRIVATE void trim_fd_files(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
)
{
    size_t *room = fd_cache_room(tranger);
    if(*room > 0) {
        (*room)--;
        return;
    }

    struct rlimit rl = {0};
    if(getrlimit(RLIMIT_NOFILE, &rl) < 0 || rl.rlim_cur == RLIM_INFINITY) {
        *room = FD_CACHE_MIN_FILES;
        return;     // no limit known: the reaction to EMFILE stays
    }
    size_t max_files = (size_t)(rl.rlim_cur / FD_CACHE_LIMIT_DIVISOR);
    if(max_files < FD_CACHE_MIN_FILES) {
        max_files = FD_CACHE_MIN_FILES;
    }

    if(!file_id) {
        file_id = "";   // Error already logged (build_file_name())
    }
    BOOL master = json_boolean_value(json_object_get(tranger, "master"));
    json_t *topics = json_object_get(tranger, "topics");
    const char *caches[] = {"wr_fd_files", "rd_fd_files", NULL};

    size_t kept = 0;
    const char *topic_name; json_t *topic_;
    json_object_foreach(topics, topic_name, topic_) {
        size_t of_topic = fd_files_kept(json_object_get(topic_, "wr_fd_files")) +
            fd_files_kept(json_object_get(topic_, "rd_fd_files"));
        if(!master) {
            /*  The md2 and the content of each file checked to be a life  */
            size_t of_lives = 2 * fd_files_kept(json_object_get(topic_, "rd_fd_life"));
            of_topic = (of_topic > of_lives)? of_topic - of_lives : 0;
        }
        kept += of_topic;
    }

    if(kept >= max_files) {
        kept = 0;
        json_object_foreach(topics, topic_name, topic_) {
            json_t *fd_life = json_object_get(topic_, "rd_fd_life");
            for(int i = 0; caches[i]; i++) {
                json_t *cache = json_object_get(topic_, caches[i]);
                json_t *files;
                const char *key_;
                void *tmp;
                json_object_foreach_safe(cache, tmp, key_, files) {
                    if(key_is_publishing(topic_, key_)) {
                        kept += json_is_object(files)? json_object_size(files) : 1;
                        continue;
                    }
                    BOOL in_hand = (topic_ == topic && strcmp(key_, key) == 0)? TRUE : FALSE;
                    json_t *life = (i == 1)? json_object_get(fd_life, key_) : NULL;
                    if(!json_is_object(files) || (!in_hand && (master || !life))) {
                        if(life) {
                            json_object_del(fd_life, key_);
                        }
                        close_key_fd_files(gobj, cache, key_, files);
                        continue;
                    }

                    json_t *jn_fd;
                    const char *filename;
                    void *tmp2;
                    json_object_foreach_safe(files, tmp2, filename, jn_fd) {
                        if(in_hand && fd_file_is_of(filename, file_id)) {
                            kept++;
                            continue;
                        }
                        const char *ext = strrchr(filename, '.');
                        size_t ln_id = ext? (size_t)(ext - filename) : strlen(filename);
                        json_t *checked = life? json_object_getn(life, filename, ln_id) : NULL;
                        if(checked && !master) {
                            continue;   // of the life of a link: what a feed reads the key through
                        }
                        if(checked) {
                            json_object_deln(life, filename, ln_id);
                        }
                        int fd = json_is_integer(jn_fd)? (int)json_integer_value(jn_fd) : -1;
                        if(fd >= 0) {
                            close(fd);
                        }
                        last_content_fd = -1;   // a closed number can be another file's next
                        json_object_del(files, filename);
                    }
                    if(life && json_object_size(life) == 0) {
                        json_object_del(fd_life, key_);
                    }
                    if(json_object_size(files) == 0) {
                        json_object_del(cache, key_);   // the last: key_ is of this dict
                    }
                }
            }
        }
    }

    /*
     *  The open that follows takes one. What could not be closed can leave
     *  no room: the count comes back after a part of the ceiling, not at
     *  every open (it walks the keys kept)
     */
    size_t min_room = max_files / FD_CACHE_CHECK_DIVISOR;
    *room = (kept + 1 < max_files)? max_files - kept - 1 : 0;
    if(*room < min_room) {
        *room = min_room;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int close_fd_wr_files(
    hgobj gobj,
    json_t *topic,
    const char *key
)
{
    json_t *fd_files = kw_get_dict(gobj, topic, "wr_fd_files", 0, KW_REQUIRED);
    return close_fd_files(gobj, fd_files, key);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int close_fd_rd_files(
    hgobj gobj,
    json_t *topic,
    const char *key
)
{
    json_t *fd_files = kw_get_dict(gobj, topic, "rd_fd_files", 0, KW_REQUIRED);
    json_t *fd_life = json_object_get(topic, "rd_fd_life");   // what they were checked to be
    if(empty_string(key)) {
        json_object_clear(fd_life);
    } else {
        json_object_del(fd_life, key);
    }
    return close_fd_files(gobj, fd_files, key);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int close_fd_opened_files(
    hgobj gobj,
    json_t *topic,
    const char *key
)
{
    close_fd_wr_files(gobj, topic, key);
    close_fd_rd_files(gobj, topic, key);
    return 0;
}

/***************************************************************************
 *  Return json object with record metadata
 *  Built for every record read and every realtime one: the keys are ASCII
 *  literals, so the _nocheck setter (no UTF-8 check of the key) stores
 *  exactly what json_object_set_new() would.
 ***************************************************************************/
PRIVATE json_t *md2json(
    md2_record_ex_t *md_record_ex
)
{
    json_t *jn_md = json_object();
    json_object_set_new_nocheck(jn_md, "g_rowid", json_integer((json_int_t)md_record_ex->g_rowid));
    json_object_set_new_nocheck(jn_md, "i_rowid", json_integer((json_int_t)md_record_ex->rowid));
    json_object_set_new_nocheck(jn_md, "t", json_integer((json_int_t)md_record_ex->__t__));
    json_object_set_new_nocheck(jn_md, "tm", json_integer((json_int_t)md_record_ex->__tm__));
    json_object_set_new_nocheck(jn_md, "offset", json_integer((json_int_t)md_record_ex->__offset__));
    json_object_set_new_nocheck(jn_md, "size", json_integer((json_int_t)md_record_ex->__size__));
    json_object_set_new_nocheck(jn_md, "system_flag", json_integer(md_record_ex->system_flag));
    json_object_set_new_nocheck(jn_md, "user_flag", json_integer(md_record_ex->user_flag));

    return jn_md;
}

/***************************************************************************
 *  A feed (rt_mem list or rt_disk) opened with only_md wants a record's
 *  metadata but not its body — the realtime paths honor it like the
 *  historical iterator (tranger2_open_iterator) already does.
 ***************************************************************************/
PRIVATE BOOL feed_wants_only_md(json_t *feed)
{
    json_t *match_cond = json_object_get(feed, "match_cond");
    if(!match_cond) {
        return FALSE;
    }
    return json_boolean_value(json_object_get(match_cond, "only_md"))? TRUE : FALSE;
}

/***************************************************************************
 *  The __tm__ an append keeps of the tkey value `jn_tval`: an integer as
 *  it is, a string read by tranger2_time_of_json_text() (whole: one with a
 *  NUL inside is no time; the text of a JSON integer as that integer, a
 *  date in the unit of the tm axis, "" as no value), 0 when there is none
 *  (NULL) or it is of another type.
 *  *not_a_date TRUE (and 0 returned) for a string that is no time, *why
 *  saying why: up to 7.29.3 approxidate() read a text that is no date as
 *  NOW, in silence. *wrapped TRUE (and 0 returned) for a time past what a
 *  json_int_t holds. The rest of what does not fit is a returned value
 *  past TRANGER2_MAX_TIME (a negative integer too): the append asks it
 *  with one compare, together with its __t__.
 ***************************************************************************/
static inline uint64_t tkey_time_of_value(
    system_flag2_t system_flag,
    json_t *jn_tval,
    BOOL *wrapped,
    BOOL *not_a_date,
    const char **why
)
{
    *wrapped = FALSE;
    *not_a_date = FALSE;
    if(why) {
        *why = NULL;
    }
    if(json_is_string(jn_tval)) {
        json_int_t value = 0;
        int ret = tranger2_time_of_json_text(
            jn_tval,
            (system_flag & sf_tm_ms)? TRUE : FALSE,
            FALSE,
            &value,
            why
        );
        if(ret == -1) {
            *not_a_date = TRUE;
            return 0;
        }
        if(ret == -2) {
            *wrapped = TRUE;
            return 0;
        }
        return (uint64_t)value;
    }
    if(json_is_integer(jn_tval)) {
        return (uint64_t)json_integer_value(jn_tval);
    }
    return 0;   // No tkey value, mark with 0
}

/***************************************************************************
 *  The __tm__ an append keeps of the tkey of `record` (tkey_time_of_value())
 ***************************************************************************/
static inline uint64_t tkey_time_of_record(
    const char *tkey,
    system_flag2_t system_flag,
    json_t *record,
    BOOL *wrapped,
    BOOL *not_a_date,
    const char **why
)
{
    *wrapped = FALSE;
    *not_a_date = FALSE;
    if(why) {
        *why = NULL;
    }
    if(empty_string(tkey)) {
        return 0;   // No tkey value, mark with 0
    }
    return tkey_time_of_value(system_flag, json_object_get(record, tkey), wrapped, not_a_date, why);
}

/***************************************************************************
 *  Refuse an append whose tkey is a text that is no time. The text comes
 *  from a peer or a user: a WARNING, with the first bytes of it.
 ***************************************************************************/
PRIVATE void log_tkey_not_a_date(
    hgobj gobj,
    const char *topic_name,
    const char *tkey,
    json_t *jn_tval,    // NOT owned
    const char *why
)
{
    const char *text = json_string_value(jn_tval);
    if(!text) {
        text = "";
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "Cannot append record, its tkey is a text that is no date",
        "why",          "%s", why? why : "",
        "topic",        "%s", topic_name,
        "tkey",         "%s", tkey? tkey : "",
        "value",        "%.*s", utf8_prefix_len(text, 64), text,
        NULL
    );
}

/***************************************************************************
 *  The time an append keeps as the __tm__ of `record`, and whether an md2
 *  row keeps it whole (see the header)
 ***************************************************************************/
PUBLIC uint64_t tranger2_record_tkey_time(
    json_t *topic,      // NOT owned
    json_t *record,     // NOT owned
    BOOL *fits
)
{
    BOOL wrapped = FALSE;
    BOOL not_a_date = FALSE;
    uint64_t tm = tkey_time_of_record(
        json_string_value(json_object_get(topic, "tkey")),
        (system_flag2_t)json_integer_value(json_object_get(topic, "system_flag")),
        record,
        &wrapped,
        &not_a_date,
        NULL
    );
    *fits = (!wrapped && !not_a_date && tm <= TRANGER2_MAX_TIME)? TRUE : FALSE;
    return tm;
}

/***************************************************************************
 *  What an append that is refused shows in the trace: the record, or
 *  the first bytes of its text (an append of a text has no json)
 ***************************************************************************/
#define REFUSED_TEXT_DUMP_SIZE (256)

PRIVATE void trace_refused_record(
    hgobj gobj,
    json_t *record,         // NOT owned, NULL for an append of a text
    const char *content,
    size_t content_len,
    const char *msg
)
{
    if(record) {
        gobj_trace_json(gobj, record, "%s", msg);
    } else {
        gobj_trace_dump(gobj,
            content,
            content_len < REFUSED_TEXT_DUMP_SIZE? content_len : REFUSED_TEXT_DUMP_SIZE,
            "%s", msg
        );
    }
}

/***************************************************************************
 *  What an append refused for what its record holds shows in the trace:
 *  the first bytes of its json, masked and walked on a budget
 *  (json_mask_secrets_capped(), the kernel's rule for a kw from a peer).
 *  The record comes from a peer or a user, and its whole dump came with
 *  every refused append.
 ***************************************************************************/
PRIVATE void trace_refused_peer_record(
    hgobj gobj,
    json_t *record,         // NOT owned
    const char *msg
)
{
    char bf[REFUSED_TEXT_DUMP_SIZE + 1];
    memset(bf, 0, sizeof(bf));  // json_dumpb() skips the chunk that does not fit, and all after it
    json_t *shown = json_mask_secrets_capped(record, 4*sizeof(bf));
    if(shown) {
        json_dumpb(shown, bf, sizeof(bf) - 1, JSON_COMPACT|JSON_ENCODE_ANY);
        JSON_DECREF(shown)
    }   // else Error already logged
    trace_refused_record(gobj, NULL, bf, strlen(bf), msg);
}

/***************************************************************************
 *  A string key becomes a directory name under <topic_dir>/keys/:
 *  not empty, at most NAME_MAX, and not a path (see the checks)
 ***************************************************************************/
PRIVATE int check_string_key(
    hgobj gobj,
    const char *topic_name,
    const char *pkey,
    const char *key_value
)
{
    if(empty_string(key_value)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Cannot append record, no pkey",
            "topic",        "%s", topic_name,
            "pkey",         "%s", pkey,
            NULL
        );
        return -1;
    }
    if(strlen(key_value) > NAME_MAX) {
        // Key will be a directory name, cannot be greater than NAME_MAX
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append record, pkey too long",
            "topic",        "%s", topic_name,
            "key_value",    "%s", pkey,
            "size",         "%d", strlen(key_value),
            "maxsize",      "%d", NAME_MAX,
            NULL
        );
        return -1;
    }
    /*
     *  The key becomes a single directory component under
     *  <topic_dir>/keys/. It must not contain a path separator
     *  nor be a relative-path element ('.' or '..'), otherwise it
     *  escapes the keys/ directory (path traversal). Reject any
     *  value containing '/' or beginning with '.'.
     */
    if(strchr(key_value, '/') != NULL || key_value[0] == '.') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append record, invalid pkey (path traversal)",
            "topic",        "%s", topic_name,
            "key_value",    "%s", key_value,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Give back the frame of an encrypted record
 ***************************************************************************/
PRIVATE void free_sealed_content(uint8_t *frame)    // of seal_content()
{
    if(frame != small_frame) {
        gbmem_free(frame);
    }
}

/***************************************************************************
 *  The frame of a record that goes encrypted. Out of append_content(): a
 *  store with no keys does not carry its buffer in each append.
 *  Return NULL (logged) when it cannot be encrypted: nothing is written.
 ***************************************************************************/
PRIVATE __attribute__((noinline)) uint8_t *seal_content(
    hgobj gobj,
    json_t *topic,
    tr2_keyring_t *keyring,
    const char *topic_name,
    const char *key_value,
    const char *file_id,
    off_t __offset__,
    md2_record_t *md_record,
    const char *content,
    size_t content_len,
    size_t *frame_size
)
{
    int sealed = TR2_CIPHER_FAILED;
    uint8_t *frame = small_frame;
    if(content_len + TR2_FRAME_MAX_OVERHEAD > sizeof(small_frame)) {
        frame = gbmem_malloc(content_len + TR2_FRAME_MAX_OVERHEAD);
    }
    if(frame) {
        sealed = cipher_ops->seal(
            gobj, keyring, cipher_topic_name(topic), key_value, file_id, (uint64_t)__offset__,
            get_time_t(md_record), get_time_tm(md_record), content, content_len, frame
        );
    }
    if(sealed < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot append record, it must be encrypted and it cannot be: nothing written",
            "cause",        "%s", tr2_cipher_strerror(sealed),
            "topic",        "%s", topic_name,
            "key",          "%s", key_value,
            NULL
        );
        if(frame) {
            free_sealed_content(frame);
        }
        return NULL;
    }
    *frame_size = (size_t)sealed;
    return frame;
}

/***************************************************************************
 *  Give a record just appended to the realtime lists of its topic that
 *  want its key.
 *  `record` is NOT owned: its json, or NULL for an append of a text
 ***************************************************************************/
PRIVATE void feed_realtime_lists(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *topic_name,
    const char *key_value,
    md2_record_ex_t *md_record_ex,
    const char *content,
    size_t content_len,
    json_t *record
)
{
    /*
     *  The caller has the metadata in md_record_ex. The record gets a
     *  __md_tranger__ only when a realtime list below takes it (it wants
     *  the key and not only its metadata), built once, before the first.
     */
    BOOL md_attached = FALSE;
    json_t *jn_parsed = NULL;   // a text append's record, parsed for the first list that wants it
    BOOL unparsable = FALSE;    // ...and that parse failed: the lists that only want md still get it

    /*--------------------------------------------*
     *      FEED the lists
     *      Call callbacks of realtime lists
     *--------------------------------------------*/
    json_t *lists = json_object_get(topic, "lists");
    int idx;
    json_t *list;
    json_array_foreach(lists, idx, list) {
        if(list_wants_key(list, key_value)) {
            tranger2_load_record_callback_t load_record_callback =
                (tranger2_load_record_callback_t)(size_t)json_integer_value(
                    json_object_get(list, "load_record_callback")
                );

            if(load_record_callback) {
                BOOL only_md = feed_wants_only_md(list);
                if(!only_md && !record) {
                    if(unparsable) {
                        continue;   // Error already logged
                    }
                    jn_parsed = json_loadb(content, content_len, RECORD_LOAD_FLAGS, 0);
                    if(!jn_parsed) {
                        gobj_log_error(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_JSON,
                            "msg",          "%s", "Appended record cannot be parsed for its realtime lists: the lists that want the record do not get it",
                            "topic",        "%s", topic_name,
                            "key",          "%s", key_value,
                            "g_rowid",      "%ld", (long)md_record_ex->g_rowid,
                            NULL
                        );
                        unparsable = TRUE;
                        continue;
                    }
                    record = jn_parsed;
                }
                if(!only_md && !md_attached) {
                    json_object_set_new(record, "__md_tranger__", md2json(md_record_ex));
                    md_attached = TRUE;
                }
                // Inform to the user list: record real time from memory
                load_record_callback(
                    tranger,
                    topic,
                    key_value,
                    list,
                    (json_int_t)md_record_ex->g_rowid,
                    md_record_ex,
                    only_md? NULL : json_incref(record)
                );
            }
        }
    }

    JSON_DECREF(jn_parsed)
}

/***************************************************************************
 *  The part of an append that writes: the content (`content_len` bytes
 *  of json text and the NUL after them, written whole), its md2 row, the
 *  cache, and the realtime lists. Both appends end here, a json record
 *  and a text, so both write the same way.
 *  `record` is NOT owned: the json of the record, or NULL for an append
 *  of a text (parsed here only if a realtime list wants the record).
 ***************************************************************************/
PRIVATE int append_content(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *topic_name,
    system_flag2_t system_flag,
    uint64_t __t__,
    uint64_t __tm__,
    BOOL tm_wrapped,
    uint16_t user_flag,
    md2_record_ex_t *md_record_ex,
    const char *key_value,
    const char *content,
    size_t content_len,
    json_t *record
)
{
    system_flag2_t system_flag_key_type = system_flag & KEY_TYPE_MASK2;

    /*--------------------------------------------*
     *  If time not specified, use the now time
     *--------------------------------------------*/
    if(!__t__) {
        if(system_flag & (sf_t_ms)) {
            __t__ = time_in_milliseconds();
        } else {
            __t__ = time_in_seconds();
        }
    }

    /*--------------------------------------------*
     *  Prepare new record metadata
     *--------------------------------------------*/
    md2_record_t md_record;
    memset(&md_record, 0, sizeof(md2_record_t));
    md_record.__t__ = __t__;
    md_record.__tm__ = __tm__;

    /*
     *  An md2 row keeps 44 bits of each time: the flags go over the rest.
     *  A time past them is appended cut, as it always was -- and said: it
     *  was cut without a word. A caller that takes
     *  the time from a peer refuses it first (tranger2_record_tkey_time()).
     */
    if((md_record.__t__ | md_record.__tm__) > TRANGER2_MAX_TIME || tm_wrapped) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Record time past what an md2 row keeps (44 bits): appended CUT",
            "topic",        "%s", topic_name,
            "key",          "%s", key_value? key_value : "",
            "__t__",        "%" PRIu64, (uint64_t)md_record.__t__,
            "__tm__",       "%" PRIu64, (uint64_t)md_record.__tm__,
            "tm_wrapped",   "%d", tm_wrapped? 1 : 0,
            NULL
        );
    }

    // TEST performance 600000

    /*------------------------------------------------------*
     *  The file of the record, named by its __t__:
     *  the data and md2 files and the cache cell share it
     *------------------------------------------------------*/
    char file_id[NAME_MAX];
    if(!get_file_id(
        file_id,
        sizeof(file_id),
        tranger,
        topic,
        (system_flag & sf_t_ms)? __t__/1000:__t__
    )) {
        // Error already logged
        trace_refused_record(gobj, record, content, content_len, "Cannot append record, cannot name its file");
        return -1;
    }

    /*------------------------------------------------------*
     *  The key's cache, looked up once for the append:
     *  NULL for a key with no record yet
     *------------------------------------------------------*/
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key_value);

    /*------------------------------------------------------*
     *  A key flagged unlisted is listed again first
     *------------------------------------------------------*/
    if(json_object_get(key_cache, "unlisted")) {
        if(relist_key_before_append(gobj, tranger, topic, key_value) < 0) {
            // Error already logged
            return -1;
        }
        key_cache = json_object_get(json_object_get(topic, "cache"), key_value);
    }

    /*------------------------------------------------------*
     *  A file flagged unreadable is counted again first
     *------------------------------------------------------*/
    if(json_array_size(json_object_get(key_cache, "unreadable")) > 0) {
        if(count_flagged_file_again(gobj, tranger, topic, key_value, file_id) < 0) {
            // Error already logged
            return -1;
        }
        key_cache = json_object_get(json_object_get(topic, "cache"), key_value);
    }

    /*------------------------------------------------------*
     *  A file whose content is shorter than its rows say
     *  takes no append
     *------------------------------------------------------*/
    if(content_short_seen && json_object_get(key_cache, "content_short")) {
        if(check_content_before_append(gobj, topic, key_value, key_cache, file_id) < 0) {
            // Error already logged
            return -1;
        }
    }

    /*------------------------------------------------------*
     *  A record of a purged period is refused: its file
     *  would be taken for a purged one, and removed, at
     *  the next open. Lowering the base to keep it would
     *  move every g_rowid of the key.
     *------------------------------------------------------*/
    json_t *jn_purged = json_object_get(key_cache, "purged");
    if(jn_purged) {
        const char *purged_upto = json_string_value(json_object_get(jn_purged, "upto"));
        if(purged_upto && cmp_file_ids(file_id, purged_upto) <= 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot append record, it falls in a purged period of its key",
                "topic",        "%s", topic_name,
                "key",          "%s", key_value,
                "file_id",      "%s", file_id,
                "purged_upto",  "%s", purged_upto,
                "__t__",        "%" PRIu64, (uint64_t)__t__,
                NULL
            );
            return -1;
        }
    }

    /*------------------------------------------------------*
     *  The keyring of an encrypted record, asked before the
     *  file is made: a refused append leaves no empty file,
     *  which the next open would list as a key
     *------------------------------------------------------*/
    tr2_keyring_t *keyring = NULL;
    if(system_flag & sf_cipher_record) {
        int why = TR2_CIPHER_NO_KEY;
        keyring = keyring_of_append(gobj, tranger, topic, topic_name, key_value, &why);
        if(!keyring) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Cannot append record, it must be encrypted and it cannot be: nothing written",
                "cause",        "%s", tr2_cipher_strerror(why),
                "topic",        "%s", topic_name,
                "key",          "%s", key_value,
                NULL
            );
            return -1;
        }
    }

    /*------------------------------------------------------*
     *  Save content, to file
     *------------------------------------------------------*/
    int content_fp = get_topic_wr_fd(gobj, tranger, topic, key_value, TRUE, file_id, FALSE);

    // TEST performance 475000

    /*--------------------------------------------*
     *  New record always at the end
     *--------------------------------------------*/
    off_t __offset__ = 0;
    if(content_fp >= 0) {
        __offset__ = lseek(content_fp, 0, SEEK_END);
        if(__offset__ < 0) {
            gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot append record, lseek() FAILED",
                "topic",        "%s", topic_name,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            trace_refused_record(gobj, record, content, content_len, "Cannot append record, lseek() FAILED");
            return -1;
        }
        md_record.__offset__ = __offset__;

        /*
         *  Saving: an encrypted record (sf_cipher_record) is written as a
         *  frame (tr2_cipher.h), and nothing is written when it cannot be
         *  encrypted. sf_zip_record is not implemented: when it is,
         *  compress first, encrypt second.
         */
        const char *wr_content = content;
        size_t wr_size = content_len + 1; // put the final null
        uint8_t *frame = NULL;
        if(system_flag & sf_cipher_record) {
            frame = seal_content(
                gobj, topic, keyring, topic_name, key_value, file_id, __offset__,
                &md_record, content, content_len, &wr_size
            );
            if(!frame) {
                // Error already logged
                return -1;
            }
            wr_content = (const char *)frame;
        }

        md_record.__size__ = wr_size;

        /*-------------------------*
         *  Write record content
         *-------------------------*/
        ssize_t ln = write( // write new (record content)
            content_fp,
            wr_content,
            md_record.__size__
        );
        if(frame) {
            int write_errno = errno;
            free_sealed_content(frame);
            errno = write_errno;
        }
        if(ln != (ssize_t)md_record.__size__) {
            /*
             *  A short write returns a count and leaves errno as it was:
             *  errno says something only when write() returned -1
             */
            int err = errno;
            cut_back_content(gobj, topic, key_value, file_id, __offset__);  // a part of it
            if(ln < 0) {
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot append record, write FAILED",
                    "topic",        "%s", topic_name,
                    "errno",        "%d", err,
                    "serrno",       "%s", strerror(err),
                    NULL
                );
            } else {
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot append record, short write of its content: the file size limit or the disk is full",
                    "topic",        "%s", topic_name,
                    "written",      "%ld", (long)ln,
                    "expected",     "%ld", (long)md_record.__size__,
                    NULL
                );
            }
            trace_refused_record(gobj, record, content, content_len, "Cannot append record, write FAILED");
            return -1;
        }
    } else {
        // Error already logged by get_topic_wr_fd
        return -1;
    }

    // TEST performance 170000

    /*--------------------------------------------*
     *  Write record metadata
     *--------------------------------------------*/
    set_user_flag(&md_record, user_flag);
    set_system_flag(&md_record, system_flag & ~NOT_INHERITED_MASK);

    /*
     *  From here on a failure leaves the content without its row: the
     *  append is not acknowledged, and its content is cut back
     *  (cut_back_content). The cut comes BEFORE the critical: with the
     *  exit bit of on_critical_error -- the default of C_TRANGER and
     *  C_TREEDB -- the process leaves inside the log call, and a cut after
     *  it would never run. A kill or a power cut here leaves the
     *  same shape, which the cache build ignores with a warning.
     */
    json_int_t g_rowid = 0;
    json_int_t i_rowid = 0;
    int md2_fd = get_topic_wr_fd(gobj, tranger, topic, key_value, FALSE, file_id, TRUE);

    if(md2_fd >= 0) {
        off_t offset = lseek(md2_fd, 0, SEEK_END);
        if(offset < 0) {
            int err = errno;
            cut_back_content(gobj, topic, key_value, file_id, __offset__);
            gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot append record, lseek() FAILED",
                "topic",        "%s", topic_name,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
            trace_refused_record(gobj, record, content, content_len, "Cannot append record, lseek() FAILED");
            return -1;
        }

        /*
         *  A md2 that does not end on a row boundary ends in a torn row:
         *  an earlier append wrote its row in part and could not cut it
         *  back, and that append was refused. The row of THIS append is
         *  written after the whole rows, never after the torn one: there
         *  no read finds it. The md2 is cut back first, as a master's open
         *  does (load_first_and_last_record_md), and only when its tail is
         *  a torn row after good rows (check_torn_md2_tail). If the tail
         *  must not be cut, the append is refused and the file is flagged,
         *  as the open flags it (flag_file_unreadable_at_append). If the
         *  check cannot run (a file or memory failure), the append is
         *  refused and the file is NOT flagged: the check found nothing,
         *  and the next append checks again (with the exit bit of
         *  on_critical_error, the default, the refusal ends the yuno, and
         *  the next start checks the file at its open). If the cut fails,
         *  the append is refused; the whole rows stay readable, and the
         *  next append tries the cut again.
         */
        off_t torn = offset % (off_t)sizeof(md2_record_t);
        if(torn != 0) {
            off_t whole = offset - torn;
            int checked = check_torn_md2_tail(
                gobj,
                json_string_value(json_object_get(topic, "directory")),
                key_value,
                file_id,
                md2_fd,
                offset,
                __offset__
            );
            if(checked == TORN_TAIL_NOT_CHECKED) {
                // The cause is already logged
                cut_back_content(gobj, topic, key_value, file_id, __offset__);
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Cannot append record, the torn tail of its md2 file cannot be checked now: the append is refused, the file is not flagged",
                    "topic",        "%s", topic_name,
                    "key",          "%s", key_value,
                    "file_id",      "%s", file_id,
                    "md2_size",     "%ld", (long)offset,
                    NULL
                );
                return -1;
            }
            if(checked < 0) {
                // The cause is already logged
                cut_back_content(gobj, topic, key_value, file_id, __offset__);
                flag_file_unreadable_at_append(gobj, tranger, topic, key_value, file_id);
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Cannot append record, its md2 file ends in a part of a row that must not be cut back: the append is refused",
                    "topic",        "%s", topic_name,
                    "key",          "%s", key_value,
                    "file_id",      "%s", file_id,
                    "md2_size",     "%ld", (long)offset,
                    NULL
                );
                return -1;
            }
            if(ftruncate(md2_fd, whole) < 0 || lseek(md2_fd, whole, SEEK_SET) != whole) {
                int err = errno;
                cut_back_content(gobj, topic, key_value, file_id, __offset__);
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot append record, its md2 file ends in a part of a row that cannot be cut back: the append is refused",
                    "topic",        "%s", topic_name,
                    "key",          "%s", key_value,
                    "file_id",      "%s", file_id,
                    "old_size",     "%ld", (long)offset,
                    "new_size",     "%ld", (long)whole,
                    "errno",        "%d", err,
                    "serrno",       "%s", strerror(err),
                    NULL
                );
                return -1;
            }
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "md2 file of the key ends in a part of a row: an append that was never acknowledged was cut back",
                "topic",        "%s", topic_name,
                "key",          "%s", key_value,
                "file_id",      "%s", file_id,
                "old_size",     "%ld", (long)offset,
                "new_size",     "%ld", (long)whole,
                NULL
            );
            offset = whole;
        }

        i_rowid = (json_int_t)(offset/sizeof(md2_record_t)) + 1;

        /*--------------------------------------------*
         *  The cell of the record's file, found once:
         *  the marker and the cache update both use it,
         *  and between them only the marker flags on
         *  this same cell change.
         *--------------------------------------------*/
        if(!key_cache) {
            key_cache = get_key_cache(topic, key_value);    // the key's first record
        }
        json_int_t file_base = 0;
        int insert_idx = 0;
        json_t *file_cell = find_cell_in_key_cache(key_cache, file_id, &file_base, &insert_idx);

        /*--------------------------------------------*
         *  An old file of the key, whose content the
         *  open did not look at
         *--------------------------------------------*/
        if(old_files_not_looked_at && file_cell &&
                (size_t)insert_idx + 1 < json_array_size(json_object_get(key_cache, "files"))) {
            if(old_file_is_short(gobj, key_cache, file_id, file_cell, md2_fd, offset, __offset__)) {
                cut_back_content(gobj, topic, key_value, file_id, __offset__);
                check_content_before_append(gobj, topic, key_value, key_cache, file_id);    // it says it
                return -1;
            }
        }

        /*--------------------------------------------*
         *  The marker of an out-of-order record goes
         *  down BEFORE its row (see the function)
         *--------------------------------------------*/
        mark_file_before_append(gobj, tranger, topic, key_value, file_id, file_cell, &md_record);

        /*--------------------------------------------*
         *  write md2 in big endian
         *--------------------------------------------*/
        md2_record_t big_endian;
        big_endian.__t__ = htonll(md_record.__t__);
        big_endian.__tm__ = htonll(md_record.__tm__);
        big_endian.__offset__ = htonll(md_record.__offset__);
        big_endian.__size__ = htonll(md_record.__size__);

        md_write_gen++;
        ssize_t ln = write( // write md
            md2_fd,
            &big_endian,
            sizeof(md2_record_t)
        );
        if(ln != (ssize_t)sizeof(md2_record_t)) {
            int err = errno;    // only when ln < 0: a short write leaves errno as it was
            if(ftruncate(md2_fd, offset) < 0) {     // a part of a row
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot cut back the md2 of an append whose row was not written whole: its size is not a whole number of rows",
                    "topic",        "%s", tranger2_topic_name(topic),
                    "key",          "%s", key_value,
                    "file_id",      "%s", file_id,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            }
            cut_back_content(gobj, topic, key_value, file_id, __offset__);
            if(ln < 0) {
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot save record metadata, write FAILED",
                    "topic",        "%s", tranger2_topic_name(topic),
                    "errno",        "%d", err,
                    "serrno",       "%s", strerror(err),
                    NULL
                );
            } else {
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot save record metadata, short write: the file size limit or the disk is full",
                    "topic",        "%s", tranger2_topic_name(topic),
                    "written",      "%ld", (long)ln,
                    "expected",     "%ld", (long)sizeof(md2_record_t),
                    NULL
                );
            }
            return -1;
        }

        /*
         *  Update cache
         */
        g_rowid = update_new_record_from_mem(
            gobj, topic, key_value, key_cache, file_id, file_cell, file_base, insert_idx, &md_record
        );
        if(system_flag_key_type & sf_rowid_key) {
            if(g_rowid != i_rowid) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_JSON,
                    "msg",          "%s", "g_rowid != i_rowid",
                    "topic",        "%s", topic_name,
                    "g_rowid",      "%lu", (unsigned long) g_rowid,
                    "i_rowid",      "%lu", (unsigned long) i_rowid,
                    NULL
                );
            }
        }
    } else {
        /*
         *  get_topic_wr_fd() logged the cause without leaving: the
         *  content is cut back, THEN the critical that may exit
         */
        cut_back_content(gobj, topic, key_value, file_id, __offset__);
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot append record, its md2 file cannot be opened: its content was cut back",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key_value,
            "file_id",      "%s", file_id,
            NULL
        );
        return -1;
    }

    // TEST performance with sf_save_md_in_record 98000
    // TEST performance sin sf_save_md_in_record 124000

    /*-----------------------------------------------------*
     *  Add the message metadata to the record
     *  Could be useful for records with the same __t__
     *  for example, to distinguish them by the readers.
     *-----------------------------------------------------*/
    md_record_ex->__t__ = get_time_t(&md_record);
    md_record_ex->__tm__ = get_time_tm(&md_record);
    md_record_ex->__offset__ = md_record.__offset__;
    md_record_ex->__size__ = md_record.__size__;
    md_record_ex->system_flag = get_system_flag(&md_record);
    md_record_ex->user_flag = get_user_flag(&md_record);
    md_record_ex->rowid = i_rowid;
    md_record_ex->g_rowid = g_rowid;

    if(json_array_size(json_object_get(topic, "lists")) > 0) {
        feed_realtime_lists(
            gobj, tranger, topic, topic_name, key_value, md_record_ex, content, content_len, record
        );
    }
    return 0;
}

/***************************************************************************
    Append a new item to record.
    The 'pkey' and 'tkey' are getting according to the topic schema.
    Return the new record's metadata.
 ***************************************************************************/
PUBLIC int tranger2_append_record(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,         // if 0 then the time will be set by TimeRanger with now time
    uint16_t user_flag,
    md2_record_ex_t *md_record_ex, // required, to return the metadata
    json_t *record       // JSON owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!record || record->refcount <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot append record, record NULL",
            "topic",        "%s", topic_name,
            NULL
        );
        return -1;
    }

    // TEST performance 800.000

    BOOL master = tranger_is_master(gobj, tranger);
    if(!master) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append record, NO master",
            "topic",        "%s", topic_name,
            NULL
        );
        gobj_trace_json(gobj, record, "Cannot append record, NO master");
        JSON_DECREF(record)
        return -1;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot append record, topic not found",
            "topic",        "%s", topic_name,
            NULL
        );
        gobj_trace_json(gobj, record, "Cannot append record, topic not found");
        JSON_DECREF(record)
        return -1;
    }

    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));

    // TEST performance 700000

    /*-----------------------------------*
     *  Get the primary-key
     *-----------------------------------*/
    const char *pkey = json_string_value(json_object_get(topic, "pkey"));
    system_flag2_t system_flag_key_type = system_flag & KEY_TYPE_MASK2;

    const char *key_value = NULL;
    char key_int[NAME_MAX+1];

    switch(system_flag_key_type) {
        case sf_string_key:
            {
                key_value = json_string_value(json_object_get(record, pkey));
                if(check_string_key(gobj, topic_name, pkey, key_value) < 0) {
                    // Error already logged
                    trace_refused_peer_record(gobj, record, "Cannot append record, bad pkey");
                    JSON_DECREF(record)
                    return -1;
                }
            }
            break;

        case sf_int_key:
            {
                uint64_t i = json_integer_value(json_object_get(record, pkey));
                build_int_key(key_int, sizeof(key_int), i);
                key_value = key_int;
            }
            break;

        case sf_rowid_key:
            {
                key_value = "__rowid__";
                json_object_set_new(record, "__rowid__", json_string("__rowid__"));
            }
            break;

        default:
            // No pkey
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_JSON,
                "msg",          "%s", "Cannot append record, no pkey type",
                "topic",        "%s", topic_name,
                "pkey",         "%s", pkey,
                NULL
            );
            gobj_trace_json(gobj, record, "Cannot append record, no pkey type");
            JSON_DECREF(record)
            return -1;
    }

    // TEST performance 630000

    /*--------------------------------------------*
     *  Get and save the t-key if exists
     *--------------------------------------------*/
    BOOL tm_wrapped;
    BOOL tm_not_a_date;
    const char *tm_why;
    const char *tkey = json_string_value(json_object_get(topic, "tkey"));
    uint64_t __tm__ = tkey_time_of_record(
        tkey,
        system_flag,
        record,
        &tm_wrapped,
        &tm_not_a_date,
        &tm_why
    );
    if(tm_not_a_date) {
        log_tkey_not_a_date(gobj, topic_name, tkey, json_object_get(record, tkey), tm_why);
        trace_refused_peer_record(gobj, record, "Cannot append record, its tkey is no date");
        JSON_DECREF(record)
        return -1;
    }

    /*--------------------------------------------*
     *  Get the record's content, always json.
     *  A __md_tranger__ the record carries (from an earlier append, or
     *  from a load) is the metadata of THAT record, not content.
     *--------------------------------------------*/
    json_object_del(record, "__md_tranger__");
    char *srecord = json_dumps(record, JSON_COMPACT|JSON_ENCODE_ANY);
    if(!srecord) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Cannot append record, json_dumps() FAILED",
            "topic",        "%s", topic_name,
            NULL
        );
        gobj_trace_json(gobj, record, "Cannot append record, json_dumps() FAILED");
        JSON_DECREF(record)
        return -1;
    }

    int ret = append_content(
        gobj,
        tranger,
        topic,
        topic_name,
        system_flag,
        __t__,
        __tm__,
        tm_wrapped,
        user_flag,
        md_record_ex,
        key_value,
        srecord,
        strlen(srecord),
        record
    );

    jsonp_free(srecord);
    JSON_DECREF(record)
    return ret;
}

/***************************************************************************
 *  The key of a record as the append takes it, or NULL
 ***************************************************************************/
PRIVATE const char *key_of_record(
    json_t *topic,
    system_flag2_t system_flag,
    json_t *record,
    char *key_int,
    size_t key_int_size
)
{
    json_t *jn_key = json_object_get(record, json_string_value(json_object_get(topic, "pkey")));
    switch(system_flag & KEY_TYPE_MASK2) {
        case sf_string_key:
            return json_string_value(jn_key);
        case sf_int_key:
            build_int_key(key_int, key_int_size, json_integer_value(jn_key));
            return key_int;
        case sf_rowid_key:
            return "__rowid__";
        default:
            return NULL;    // the append of the record says it
    }
}

/***************************************************************************
 *  The records of a batch that follow one just appended and go to its same
 *  file, written with one write of contents and one of md2 rows.
 *
 *  That first record went by the usual append, which checked the key and the
 *  file (listed, readable, not purged, no torn tail). What this function finds
 *  out of the usual is not its work: it writes nothing and returns, and the
 *  record goes by the usual append too, which does it, or refuses it and says
 *  why. So does each record when a write here fails: what it left is cut back.
 *
 *  Return how many records it appended, or -1 (logged) when a write failed.
 ***************************************************************************/
PRIVATE int append_records_to_same_file(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,
    uint16_t user_flag,
    md2_record_ex_t *md_records,    // of the whole batch
    json_t *jn_records,             // not owned
    int first                       // the record after the one just appended
)
{
    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(!topic) {
        return 0;   // a list closed it: the next append says it
    }
    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));

    char key_int[NAME_MAX+1];
    char other_int[NAME_MAX+1];
    const char *key_value = key_of_record(
        topic, system_flag, json_array_get(jn_records, first - 1), key_int, sizeof(key_int)
    );
    if(!key_value) {
        return 0;
    }

    if(!__t__) {
        __t__ = (system_flag & sf_t_ms)? time_in_milliseconds(): time_in_seconds();
    }
    char file_id[NAME_MAX];
    char last_file_id[NAME_MAX];
    uint64_t last_t = md_records[first - 1].__t__;
    if(__t__ > TRANGER2_MAX_TIME ||
            !get_file_id(file_id, sizeof(file_id), tranger, topic,
                (system_flag & sf_t_ms)? __t__/1000: __t__) ||
            !get_file_id(last_file_id, sizeof(last_file_id), tranger, topic,
                (system_flag & sf_t_ms)? last_t/1000: last_t) ||
            strcmp(file_id, last_file_id) != 0) {
        return 0;
    }

    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key_value);
    if(!key_cache || json_object_get(key_cache, "unlisted") ||
            json_array_size(json_object_get(key_cache, "unreadable")) > 0 ||
            (content_short_seen && json_object_get(key_cache, "content_short"))) {
        return 0;
    }
    json_int_t file_base = 0;
    int insert_idx = 0;
    json_t *file_cell = find_cell_in_key_cache(key_cache, file_id, &file_base, &insert_idx);
    if(!file_cell ||
            __t__ < (uint64_t)json_integer_value(json_object_get(file_cell, "to_t")) ||
            json_is_true(json_object_get(file_cell, "unordered_not_on_disk"))) {
        return 0;   // see mark_file_before_append()
    }

    tr2_keyring_t *keyring = NULL;
    if(system_flag & sf_cipher_record) {
        int why = TR2_CIPHER_NO_KEY;
        keyring = keyring_of_append(gobj, tranger, topic, topic_name, key_value, &why);
        if(!keyring) {
            return 0;
        }
    }

    int content_fd = get_topic_wr_fd(gobj, tranger, topic, key_value, TRUE, file_id, FALSE);
    int md2_fd = content_fd < 0? -1:
        get_topic_wr_fd(gobj, tranger, topic, key_value, FALSE, file_id, TRUE);
    if(content_fd < 0 || md2_fd < 0) {
        return 0;   // Error already logged
    }
    if(get_topic_wr_fd(gobj, tranger, topic, key_value, TRUE, file_id, FALSE) != content_fd ||
            md2_fd == content_fd) {
        /*
         *  Out of descriptors, the open of the md2 closed the content
         *  (get_topic_wr_fd()), and its number can be the one of the md2.
         *  One by one, a record writes its content before that open.
         */
        return 0;
    }
    off_t content_size = lseek(content_fd, 0, SEEK_END);
    off_t md2_size = lseek(md2_fd, 0, SEEK_END);
    if(content_size < 0 || md2_size < 0 || md2_size % (off_t)sizeof(md2_record_t) != 0) {
        return 0;
    }

    /*--------------------------------------------*
     *  The contents and the rows, in memory
     *--------------------------------------------*/
    struct iovec contents[BATCH_MAX_ROWS];
    md2_record_t rows[BATCH_MAX_ROWS];
    md2_record_t rows_be[BATCH_MAX_ROWS];
    int n = 0;
    size_t batch_size = 0;
    int n_records = (int)json_array_size(jn_records);
    const char *tkey = json_string_value(json_object_get(topic, "tkey"));

    while(n < BATCH_MAX_ROWS && first + n < n_records && batch_size < BATCH_MAX_BYTES) {
        json_t *record = json_array_get(jn_records, first + n);
        const char *key = json_is_object(record)?
            key_of_record(topic, system_flag, record, other_int, sizeof(other_int)): NULL;
        if(!key || strcmp(key, key_value) != 0) {
            break;
        }

        BOOL tm_wrapped;
        BOOL tm_not_a_date;
        const char *tm_why;
        uint64_t __tm__ = tkey_time_of_record(
            tkey, system_flag, record, &tm_wrapped, &tm_not_a_date, &tm_why
        );
        if(tm_not_a_date || tm_wrapped || __tm__ > TRANGER2_MAX_TIME) {
            break;
        }

        if((system_flag & KEY_TYPE_MASK2) == sf_rowid_key) {
            json_object_set_new(record, "__rowid__", json_string("__rowid__"));
        }
        json_object_del(record, "__md_tranger__");
        char *text = json_dumps(record, JSON_COMPACT|JSON_ENCODE_ANY);
        if(!text) {
            break;
        }
        size_t size = strlen(text) + 1; // with the final null

        md2_record_t *row = &rows[n];
        memset(row, 0, sizeof(*row));
        row->__t__ = __t__;
        row->__tm__ = __tm__;
        row->__offset__ = content_size + batch_size;
        if(keyring) {
            uint8_t *frame = seal_content(
                gobj, topic, keyring, topic_name, key_value, file_id, (off_t)row->__offset__,
                row, text, size - 1, &size
            );
            jsonp_free(text);
            if(!frame) {
                break;      // Error already logged
            }
            if(frame == small_frame) {
                frame = gbmem_malloc(size);     // each record of the batch has its own
                if(!frame) {
                    break;      // Error already logged
                }
                memcpy(frame, small_frame, size);
            }
            text = (char *)frame;
        }
        row->__size__ = size;
        set_user_flag(row, user_flag);
        set_system_flag(row, system_flag & ~NOT_INHERITED_MASK);

        rows_be[n].__t__ = htonll(row->__t__);
        rows_be[n].__tm__ = htonll(row->__tm__);
        rows_be[n].__offset__ = htonll(row->__offset__);
        rows_be[n].__size__ = htonll(row->__size__);
        contents[n].iov_base = text;
        contents[n].iov_len = size;
        batch_size += size;
        n++;
    }

    /*--------------------------------------------*
     *  The contents first, their rows after
     *--------------------------------------------*/
    const char *failed = NULL;
    int err = 0;
    if(n > 0) {
        ssize_t ln = writev(content_fd, contents, n);
        if(ln != (ssize_t)batch_size) {
            err = ln < 0? errno: 0;
            failed = "contents";
        } else {
            size_t rows_size = (size_t)n * sizeof(md2_record_t);
            md_write_gen += (uint64_t)n;
            ln = write(md2_fd, rows_be, rows_size);
            if(ln != (ssize_t)rows_size) {
                err = ln < 0? errno: 0;
                failed = "md2 rows";
                if(ftruncate(md2_fd, md2_size) < 0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SYSTEM,
                        "msg",          "%s", "Cannot cut back the md2 of a batch whose rows were not written whole",
                        "topic",        "%s", topic_name,
                        "key",          "%s", key_value,
                        "file_id",      "%s", file_id,
                        "errno",        "%d", errno,
                        "serrno",       "%s", strerror(errno),
                        NULL
                    );
                }
            }
        }
    }
    if(failed) {
        cut_back_content(gobj, topic, key_value, file_id, content_size);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Batch of records not written: it was cut back, and its records are appended one by one",
            "what",         "%s", failed,
            "topic",        "%s", topic_name,
            "key",          "%s", key_value,
            "file_id",      "%s", file_id,
            "records",      "%d", n,
            "errno",        "%d", err,
            "serrno",       "%s", err? strerror(err): "short write: the file size limit or the disk is full",
            NULL
        );
    }

    /*--------------------------------------------*
     *  All in the files: the cache, the metadata
     *--------------------------------------------*/
    if(!failed) {
        for(int i = 0; i < n; i++) {
            md2_record_ex_t *md_record_ex = &md_records[first + i];
            json_int_t g_rowid = update_new_record_from_mem(
                gobj, topic, key_value, key_cache, file_id, file_cell, file_base, insert_idx, &rows[i]
            );
            md_record_ex->__t__ = get_time_t(&rows[i]);
            md_record_ex->__tm__ = get_time_tm(&rows[i]);
            md_record_ex->__offset__ = rows[i].__offset__;
            md_record_ex->__size__ = rows[i].__size__;
            md_record_ex->system_flag = get_system_flag(&rows[i]);
            md_record_ex->user_flag = get_user_flag(&rows[i]);
            md_record_ex->rowid = md2_size/(off_t)sizeof(md2_record_t) + 1 + i;
            md_record_ex->g_rowid = g_rowid;
        }
    }

    for(int i = 0; i < n; i++) {
        if(keyring) {
            gbmem_free(contents[i].iov_base);
        } else {
            jsonp_free(contents[i].iov_base);
        }
    }
    if(failed) {
        return -1;
    }

    /*--------------------------------------------*
     *  The realtime lists, record by record. A
     *  list can close or delete the topic.
     *--------------------------------------------*/
    if(json_array_size(json_object_get(topic, "lists")) > 0) {
        snprintf(other_int, sizeof(other_int), "%s", key_value);    // the record of the key can change
        json_incref(topic);
        for(int i = 0; i < n; i++) {
            if(json_object_get(json_object_get(tranger, "topics"), topic_name) != topic) {
                break;
            }
            feed_realtime_lists(
                gobj, tranger, topic, topic_name, other_int, &md_records[first + i],
                NULL, 0, json_array_get(jn_records, first + i)
            );
        }
        json_decref(topic);
    }

    return n;
}

/***************************************************************************
 *  Append several records in one call. See the header.
 ***************************************************************************/
PUBLIC int tranger2_append_records(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,         // if 0 then the time will be set by TimeRanger with now time
    uint16_t user_flag,
    md2_record_ex_t *md_records, // required: as many as records, to return their metadata
    json_t *jn_records      // owned, a list of records
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!json_is_array(jn_records) || !md_records) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append records, they are not a list or there is no place for their metadata",
            "topic",        "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_records)
        return -1;
    }

    int n_records = (int)json_array_size(jn_records);
    int done = 0;
    BOOL one_by_one = FALSE;    // a write of a batch failed: the disk is full, not tried at each record
    while(done < n_records) {
        if(tranger2_append_record(
            tranger, topic_name, __t__, user_flag, &md_records[done],
            json_incref(json_array_get(jn_records, done))
        ) < 0) {
            break;      // Error already logged
        }
        done++;
        if(done < n_records && !one_by_one) {
            int n = append_records_to_same_file(
                gobj, tranger, topic_name, __t__, user_flag, md_records, jn_records, done
            );
            if(n < 0) {
                one_by_one = TRUE;  // Error already logged
            } else {
                done += n;
            }
        }
    }

    JSON_DECREF(jn_records)
    return done;
}

/***************************************************************************
 *  Append a record whose content is already TEXT: one json object,
 *  `content_len` bytes followed by a NUL. See the header.
 ***************************************************************************/
PUBLIC int tranger2_append_record_text(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,         // if 0 then the time will be set by TimeRanger with now time
    uint16_t user_flag,
    md2_record_ex_t *md_record_ex, // required, to return the metadata
    const char *content,    // NOT owned: content_len bytes of json text, and a NUL
    size_t content_len
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!content || content[content_len] != 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append record, content NULL or not followed by a NUL",
            "topic",        "%s", topic_name,
            NULL
        );
        return -1;
    }

    BOOL master = tranger_is_master(gobj, tranger);
    if(!master) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append record, NO master",
            "topic",        "%s", topic_name,
            NULL
        );
        trace_refused_record(gobj, NULL, content, content_len, "Cannot append record, NO master");
        return -1;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot append record, topic not found",
            "topic",        "%s", topic_name,
            NULL
        );
        trace_refused_record(gobj, NULL, content, content_len, "Cannot append record, topic not found");
        return -1;
    }

    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    system_flag2_t system_flag_key_type = system_flag & KEY_TYPE_MASK2;
    const char *pkey = json_string_value(json_object_get(topic, "pkey"));
    const char *tkey = json_string_value(json_object_get(topic, "tkey"));

    if((system_flag_key_type != sf_string_key && system_flag_key_type != sf_int_key) ||
            empty_string(pkey)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append record as text: only a topic keyed by a string or an integer takes one",
            "topic",        "%s", topic_name,
            "pkey",         "%s", pkey? pkey : "",
            "system_flag",  "0x%x", (unsigned)system_flag,
            NULL
        );
        trace_refused_record(gobj, NULL, content, content_len, "Cannot append record as text, key type");
        return -1;
    }

    /*-----------------------------------------------------*
     *  The text must be what a read of the record parses:
     *  one json object (RECORD_LOAD_FLAGS). Its pkey and
     *  tkey are read from it.
     *-----------------------------------------------------*/
    json_member_span_t members[3] = {
        {.key = pkey},
        {.key = "__md_tranger__"},
        {.key = tkey},
    };
    int n_members = 2;
    int tkey_idx = -1;
    if(!empty_string(tkey)) {
        if(strcmp(tkey, pkey) == 0) {
            tkey_idx = 0;
        } else if(strcmp(tkey, "__md_tranger__") == 0) {
            tkey_idx = 1;
        } else {
            tkey_idx = 2;
            n_members = 3;
        }
    }

    if(json_scan_object_members(content, content_len, JSON_ALLOW_NUL, members, n_members) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Cannot append record, its content is not one json object",
            "topic",        "%s", topic_name,
            "len",          "%ld", (long)content_len,
            NULL
        );
        trace_refused_record(gobj, NULL, content, content_len, "Cannot append record, not one json object");
        return -1;
    }
    if(members[1].count > 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot append record as text, it carries a __md_tranger__ (the metadata of another append)",
            "topic",        "%s", topic_name,
            NULL
        );
        trace_refused_record(gobj, NULL, content, content_len, "Cannot append record as text, __md_tranger__");
        return -1;
    }

    /*-----------------------------------*
     *  Get the primary-key
     *-----------------------------------*/
    char key_bf[NAME_MAX+1];
    const char *key_value = key_bf;
    json_t *jn_key = NULL;
    if(members[0].count > 0) {
        jn_key = json_loadb(
            content + members[0].value_offset,
            members[0].value_length,
            JSON_DECODE_ANY|JSON_ALLOW_NUL,
            0
        );
    }

    if(system_flag_key_type == sf_string_key) {
        const char *s = json_string_value(jn_key);
        if(s && strlen(s) != json_string_length(jn_key)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot append record, its pkey has a NUL in it",
                "topic",        "%s", topic_name,
                "pkey",         "%s", pkey,
                NULL
            );
            trace_refused_record(gobj, NULL, content, content_len, "Cannot append record, pkey with a NUL");
            JSON_DECREF(jn_key)
            return -1;
        }
        if(check_string_key(gobj, topic_name, pkey, s) < 0) {
            // Error already logged
            trace_refused_record(gobj, NULL, content, content_len, "Cannot append record, bad pkey");
            JSON_DECREF(jn_key)
            return -1;
        }
        snprintf(key_bf, sizeof(key_bf), "%s", s);
    } else {
        uint64_t i = json_integer_value(jn_key);
        build_int_key(key_bf, sizeof(key_bf), i);
    }
    JSON_DECREF(jn_key)

    /*--------------------------------------------*
     *  Get the t-key if exists
     *--------------------------------------------*/
    BOOL tm_wrapped = FALSE;
    uint64_t __tm__ = 0;
    if(tkey_idx >= 0 && members[tkey_idx].count > 0) {
        json_t *jn_tval = json_loadb(
            content + members[tkey_idx].value_offset,
            members[tkey_idx].value_length,
            JSON_DECODE_ANY|JSON_ALLOW_NUL,
            0
        );
        BOOL tm_not_a_date = FALSE;
        const char *tm_why = NULL;
        __tm__ = tkey_time_of_value(system_flag, jn_tval, &tm_wrapped, &tm_not_a_date, &tm_why);
        if(tm_not_a_date) {
            log_tkey_not_a_date(
                gobj, topic_name, json_string_value(json_object_get(topic, "tkey")), jn_tval, tm_why
            );
            trace_refused_record(gobj, NULL, content, content_len, "Cannot append record, its tkey is no date");
            JSON_DECREF(jn_tval)
            return -1;
        }
        JSON_DECREF(jn_tval)
    }

    return append_content(
        gobj,
        tranger,
        topic,
        topic_name,
        system_flag,
        __t__,
        __tm__,
        tm_wrapped,
        user_flag,
        md_record_ex,
        key_value,
        content,
        content_len,
        NULL
    );
}


/***************************************************************************
 *  Fire registered key-delete callbacks for every in-memory subscriber
 *  whose filter matches the deleted key, on the master's delete path.
 *
 *  Subscribers live in three arrays on the topic:
 *      topic.lists[]       — rt_mem
 *      topic.iterators[]   — open_iterator
 *      topic.disks[]       — rt_disk
 *
 *  An entry is told the keys it wants (list_wants_key()): its `key`, or
 *  the keys its `rkey` matches, or every key. Up to 7.25.20 only `key` was
 *  looked at, and a feed opened with an rkey heard every key deleted.
 *
 *  A feed with an fs_watcher (an rt_disk with a loop) is NOT fired here: it
 *  hears of the delete through its own directory (client_fs_callback ->
 *  fire_key_deleted_to_feed()), exactly once.
 ***************************************************************************/
PRIVATE void fire_key_deleted_locally(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *deleted_key
)
{
    /*
     *  The key is gone: drop its watermark from every disk feed, whatever the
     *  band this call is fanning out to. Two reasons, and the second is a bug:
     *
     *   - `published` holds one mark PER KEY, and a keyless feed takes every
     *     key of the topic. On a topic that cycles its keys (an hourly bucket)
     *     the mark set would grow for as long as the feed lives, with a mark
     *     for every key that ever existed.
     *   - a key RE-CREATED in the same file would inherit the dead key's mark,
     *     and a mark above the new key's rowids is a ceiling, not a watermark:
     *     the records of the reborn key would be served to nobody.
     */
    json_t *disks_ = json_object_get(topic, "disks");
    int idx_; json_t *disk_;
    json_array_foreach(disks_, idx_, disk_) {
        json_t *published = json_object_get(disk_, "published");
        if(published) {
            json_object_del(published, deleted_key);
        }
    }

    const char *bands[] = { "lists", "iterators", "disks", NULL };
    for(int b = 0; bands[b]; b++) {
        json_t *band = json_object_get(topic, bands[b]);
        if(!json_is_array(band)) {
            continue;
        }
        int idx;
        json_t *entry;
        json_array_foreach(band, idx, entry) {
            if(json_integer_value(json_object_get(entry, "fs_event_client"))) {
                continue;   // Its directory tells it
            }
            if(!list_wants_key(entry, deleted_key)) {
                continue;
            }
            tranger2_key_deleted_callback_t cb =
                (tranger2_key_deleted_callback_t)(uintptr_t)json_integer_value(
                    json_object_get(entry, "key_deleted_callback"));
            if(!cb) {
                continue;
            }
            void *user_data = (void *)(uintptr_t)json_integer_value(
                json_object_get(entry, "key_deleted_user_data"));
            cb(tranger, topic, deleted_key, entry, user_data);
        }
    }
}

/***************************************************************************
 *  Tell ONE rt_disk feed that a key was deleted: when the feed wants the
 *  key (list_wants_key(): its key or its rkey), call its key_deleted
 *  callback. Its watermark of the key is its caller's (client_key_deleted()).
 *  The callback may close the feed: `disk` is not touched after it.
 ***************************************************************************/
PRIVATE void fire_key_deleted_to_feed(
    json_t *tranger,
    json_t *topic,
    json_t *disk,
    const char *deleted_key
)
{
    if(!list_wants_key(disk, deleted_key)) {
        return;
    }
    tranger2_key_deleted_callback_t cb =
        (tranger2_key_deleted_callback_t)(uintptr_t)json_integer_value(
            json_object_get(disk, "key_deleted_callback"));
    if(!cb) {
        return;
    }
    void *user_data = (void *)(uintptr_t)json_integer_value(
        json_object_get(disk, "key_deleted_user_data"));
    cb(tranger, topic, deleted_key, disk, user_data);
}

/***************************************************************************
 *  The delete sequence of a topic: the order in which its master deleted
 *  keys, in `<topic>/delete_seq.json`. It goes in the NAME of every delete
 *  signal (mirror_key_delete_to_disks()), and it is what a follower uses to
 *  tell a delete it applied from a new one (hear_delete_signal()). It only
 *  grows, across the restarts of the master, so it is recorded (durable)
 *  before the signal that carries it is made.
 *
 *  A follower reads it at an overflow: every delete up to it happened
 *  before the keys/ it lists then (tell_deletes_lost_in_overflow()).
 *  Return the sequence, 0 when the topic never signalled a delete, -1 when
 *  the file cannot be read (logged).
 ***************************************************************************/
PRIVATE json_int_t read_delete_seq(hgobj gobj, json_t *topic)
{
    json_t *jn_seq = json_object_get(topic, "delete_seq");   // the master's, in memory
    if(jn_seq) {
        return json_integer_value(jn_seq);
    }
    const char *directory = json_string_value(json_object_get(topic, "directory"));
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), directory, "delete_seq.json", NULL)) {
        return -1;  // Error already logged
    }
    if(access(path, F_OK) < 0 && errno == ENOENT) {
        return 0;
    }
    json_t *jn = load_persistent_json(gobj, directory, "delete_seq.json", 0, 0, FALSE, FALSE);
    if(!jn) {
        return -1;  // Error already logged
    }
    json_t *jn_v = json_object_get(jn, "delete_seq");
    if(!json_is_integer(jn_v) || json_integer_value(jn_v) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "delete_seq.json holds no delete sequence",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "path",         "%s", path,
            NULL
        );
        JSON_DECREF(jn)
        return -1;
    }
    json_int_t seq = json_integer_value(jn_v);
    JSON_DECREF(jn)
    return seq;
}

/***************************************************************************
 *  MASTER: record the delete sequence `seq` of the topic (durable: it only
 *  grows, across a power cut too). -1 when it cannot be written (logged).
 ***************************************************************************/
PRIVATE int record_delete_seq(hgobj gobj, json_t *tranger, json_t *topic, json_int_t seq)
{
    json_t *jn = json_pack("{s:I}", "delete_seq", seq);
    int ret = replace_json_file(
        gobj,
        tranger,
        json_string_value(json_object_get(topic, "directory")),
        "delete_seq.json",
        jn,
        TRUE,
        FALSE
    );
    JSON_DECREF(jn)
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot record the delete sequence",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "delete_seq",   "%lld", (long long)seq,
            NULL
        );
    }
    return ret;
}

/***************************************************************************
 *  MASTER: the next delete sequence of the topic, recorded before it is
 *  used. -1 when the sequence of now cannot be read (logged): no number
 *  is given, and the record is left as it is (a failed read counted from
 *  0 and wrote 1 over the real record: every follower took the next
 *  deletes for ones it had applied, or heard them twice).
 *
 *  A record that cannot be written: with `must_record`, -1 and the
 *  sequence in memory put back -- a follower reads the RECORD, and one
 *  that listed keys/ in between would bound the key by the old number
 *  (reserve_delete_seq()). Without it (a feed born after the key was
 *  removed, mirror_key_delete_to_disks()) the number is used anyway: the
 *  key is gone already, and its signal must go out.
 ***************************************************************************/
PRIVATE json_int_t next_delete_seq(hgobj gobj, json_t *tranger, json_t *topic, BOOL must_record)
{
    json_int_t seq = read_delete_seq(gobj, topic);
    if(seq < 0) {
        return -1;  // Error already logged
    }
    json_object_set_new(topic, "delete_seq", json_integer(seq + 1));
    if(record_delete_seq(gobj, tranger, topic, seq + 1) < 0) {
        if(must_record) {
            json_object_set_new(topic, "delete_seq", json_integer(seq));
            return -1;  // Error already logged
        }
    }
    return seq + 1;
}

/***************************************************************************
 *  MASTER, at the open of a topic: the record of the delete sequence made
 *  when there is none (a topic of 7.25.22 or older, or a new
 *  one). The record is what a follower takes as the sign that the master
 *  signals deletes with their sequence (check_master_delete_protocol()).
 *  A record that cannot be read is logged, and every delete of the topic
 *  is refused until it can (next_delete_seq()).
 *
 *  Made NOT durable: it holds 0, and a record lost to a power cut is made
 *  again at the next open -- every number above 0 is written durably
 *  (record_delete_seq()). Durable, it cost two fsyncs per topic opened as
 *  master for the first time: creating 10 topics took twice as long, a
 *  treedb seed of 400 topics 55% longer. A record left EMPTY by that cut
 *  (renamed, its content not flushed) is the same lost 0: removed and made
 *  again, not read as a damaged record that refuses every delete.
 ***************************************************************************/
PRIVATE void open_delete_seq(hgobj gobj, json_t *tranger, json_t *topic)
{
    const char *directory = json_string_value(json_object_get(topic, "directory"));
    char path[PATH_MAX];
    struct stat st;
    if(build_path(path, sizeof(path), directory, "delete_seq.json", NULL) &&
            stat(path, &st) == 0 && st.st_size == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "delete_seq.json is empty (its creation lost to a power cut): made again with 0",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "path",         "%s", path,
            NULL
        );
        unlink(path);
    }
    json_int_t seq = read_delete_seq(gobj, topic);
    if(seq < 0) {
        return; // Error already logged
    }
    if(seq == 0 && !file_exists(directory, "delete_seq.json")) {
        json_t *jn = json_pack("{s:I}", "delete_seq", (json_int_t)0);
        if(replace_json_file(gobj, tranger, directory, "delete_seq.json", jn, FALSE, FALSE) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create delete_seq.json: the followers of the topic take its master for one older than 7.26.0",
                "topic_name",   "%s", tranger2_topic_name(topic),
                NULL
            );
        }
        JSON_DECREF(jn)
    }
}

/***************************************************************************
 *  CLIENT, at the open of an rt_disk feed: a master that signals deletes
 *  with their sequence (7.26.0 and up) keeps `delete_seq.json` in the
 *  topic from its open on (open_delete_seq()). Without it the master is
 *  older -- its signal is the key's directory, which this follower takes
 *  for the end of that directory and nothing else -- or it has not opened
 *  the topic since it was upgraded: the feed hears no delete, which is
 *  said, an ERROR per feed; and when the feed hears its first signal
 *  after all (the master opened the topic later: the boot of an upgrade
 *  that starts every yuno at once), that is said too. Up to the release
 *  that changed the signal the mismatch was silent: master and followers
 *  of a topic upgrade together.
 ***************************************************************************/
PRIVATE BOOL check_master_delete_protocol(hgobj gobj, json_t *topic, const char *rt_id)
{
    const char *directory = json_string_value(json_object_get(topic, "directory"));
    if(file_exists(directory, "delete_seq.json")) {
        return TRUE;
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "The master of the topic does not signal key deletes as this follower hears them: it is older than 7.26.0, or has not opened the topic since its upgrade. This feed hears no key delete until it does",
        "topic_name",   "%s", tranger2_topic_name(topic),
        "rt_id",        "%s", rt_id,
        "directory",    "%s", directory,
        NULL
    );
    return FALSE;
}

/***************************************************************************
 *  MASTER: the sequence of a delete about to be made, taken BEFORE the
 *  key leaves keys/ (tranger2_delete_key()), when the topic has a feed to
 *  tell: a follower that lists keys/ at an overflow and reads the
 *  sequence after (tell_deletes_lost_in_overflow()) bounds every key it
 *  found missing with a sequence at or above its delete. 0: no feed to
 *  tell; -1: the sequence cannot be read (logged).
 *
 *  Up to the release that brought the sequence it was taken after the
 *  key was removed: a follower that read it in between applied that
 *  delete one below its own, and took its signal for a second delete.
 ***************************************************************************/
PRIVATE json_int_t reserve_delete_seq(hgobj gobj, json_t *tranger, json_t *topic)
{
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
    if(!topic_dir) {
        return 0;
    }
    char disks_root[PATH_MAX];
    if(!build_path(disks_root, sizeof(disks_root), topic_dir, "disks", NULL)) {
        return 0;   // Error already logged
    }
    /*
     *  disks/ that cannot be listed may hold feeds: the sequence is taken
     *  (the failure is logged by mirror_key_delete_to_disks(), which lists
     *  it again)
     */
    DIR *dir = opendir(disks_root);
    if(!dir) {
        if(errno == ENOENT) {
            return 0;   // no feed
        }
        return next_delete_seq(gobj, tranger, topic, TRUE);
    }
    BOOL a_feed = FALSE;
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        if(entry->d_name[0] == '.') {
            continue;
        }
        char rt_path[PATH_MAX];
        if(!build_path(rt_path, sizeof(rt_path), disks_root, entry->d_name, NULL)) {
            a_feed = TRUE;  // Error already logged: what cannot be looked at may be a feed
            break;
        }
        if(is_directory(rt_path)) {
            a_feed = TRUE;
            break;
        }
    }
    if(!entry && errno != 0) {
        a_feed = TRUE;
    }
    closedir(dir);
    if(!a_feed) {
        return 0;
    }
    return next_delete_seq(gobj, tranger, topic, TRUE);
}

/***************************************************************************
 *  What a delete is called in the accounting of the followers: the key,
 *  or `/<sha256 of the key>` for a key too long to go in the name of its
 *  signal (`.d<seq>.<key>` is NAME_MAX at most: 2 + 20 digits + 1 + the
 *  key). The choice depends on the LENGTH of the key alone, so a key is
 *  always called the same; and no key holds a '/', so no key is called
 *  like the hash of another (a key may start with any other character: a
 *  `#` prefix would let a short key `#<hash>` stand for a long one).
 ***************************************************************************/
#define DELETE_SIGNAL_MAX_KEY   (NAME_MAX - 23)
PRIVATE void key_delete_ref(const char *key, char *bf, size_t bfsize)
{
    if(strlen(key) <= DELETE_SIGNAL_MAX_KEY) {
        snprintf(bf, bfsize, "%s", key);
        return;
    }
    char hex[65];
    sha256_hex(key, strlen(key), hex, sizeof(hex));
    snprintf(bf, bfsize, "/%s", hex);
}

/***************************************************************************
 *  CLIENT: `.d<seq>.<key>` or `.h<seq>.<sha256>` -> the sequence and the
 *  ref of the delete (key_delete_ref()). FALSE: no delete signal (the hash
 *  of a `.h` is 64 hex digits, and nothing else).
 ***************************************************************************/
PRIVATE BOOL parse_delete_signal(const char *name, json_int_t *seq, char *ref, size_t refsize)
{
    if(name[0] != '.' || (name[1] != 'd' && name[1] != 'h')) {
        return FALSE;
    }
    char *end = NULL;
    errno = 0;
    long long v = strtoll(name + 2, &end, 10);
    if(errno || end == name + 2 || *end != '.' || v <= 0 || empty_string(end + 1)) {
        return FALSE;
    }
    *seq = (json_int_t)v;
    if(name[1] == 'd') {
        snprintf(ref, refsize, "%s", end + 1);
        return TRUE;
    }
    const char *hex = end + 1;
    if(strlen(hex) != 64 || strspn(hex, "0123456789abcdef") != 64) {
        return FALSE;
    }
    snprintf(ref, refsize, "/%s", hex);
    return TRUE;
}

/***************************************************************************
 *  A cache of the key built again from disk (relist_key(), a failed delete)
 *  keeps the `renumbered` of the one it replaces: it counts the moves of
 *  the numbering of the key in this process (apply_purge_of_master()), and
 *  whoever compares it with a value taken before must not see it go back.
 ***************************************************************************/
PRIVATE void carry_renumbered(json_t *topic, const char *key, json_t *new_key_cache)
{
    json_t *old_total = json_object_get(
        json_object_get(json_object_get(topic, "cache"), key), "total"
    );
    json_int_t renumbered = json_integer_value(json_object_get(old_total, "renumbered"));
    if(renumbered) {
        json_object_set_new(json_object_get(new_key_cache, "total"), "renumbered",
            json_integer(renumbered)
        );
    }
}

/***************************************************************************
 *  CLIENT: are the new records of `key` being handed to the feeds
 *  (update_new_records_from_disk())? A read from one of their callbacks
 *  must not change the cells of the key under that code.
 ***************************************************************************/
PRIVATE BOOL key_is_publishing(json_t *topic, const char *key)
{
    const char *publishing = json_string_value(json_object_get(topic, "publishing_key"));
    return (publishing && strcmp(publishing, key) == 0)? TRUE : FALSE;
}

/***************************************************************************
 *  CLIENT: `.p.<key>` or `.q.<sha256>` -> the ref of the key whose old
 *  files were purged (key_delete_ref()). FALSE: no purge signal.
 ***************************************************************************/
PRIVATE BOOL parse_purge_signal(const char *name, char *ref, size_t refsize)
{
    if(name[0] != '.' || (name[1] != 'p' && name[1] != 'q') || name[2] != '.' ||
            empty_string(name + 3)) {
        return FALSE;
    }
    if(name[1] == 'p') {
        snprintf(ref, refsize, "%s", name + 3);
        return TRUE;
    }
    const char *hex = name + 3;
    if(strlen(hex) != 64 || strspn(hex, "0123456789abcdef") != 64) {
        return FALSE;
    }
    snprintf(ref, refsize, "/%s", hex);
    return TRUE;
}

/***************************************************************************
 *  CLIENT: the flags of the files a purge took (`unreadable`, and their
 *  state). A file that is gone is never counted again, so its flag would
 *  fail every load of the key for the life of the process: a replica that
 *  listed the key while the master was purging it flags the md2 it found
 *  gone. Return how many went.
 ***************************************************************************/
PRIVATE int drop_flags_of_purged_files(json_t *key_cache, const char *upto)
{
    json_t *unreadable = json_object_get(key_cache, "unreadable");
    json_t *states = json_object_get(key_cache, "unreadable_state");
    int dropped = 0;
    for(size_t i = json_array_size(unreadable); i > 0; i--) {
        const char *file_id = json_string_value(json_array_get(unreadable, i - 1));
        if(file_id && cmp_file_ids(file_id, upto) <= 0) {
            json_object_del(states, file_id);
            json_array_remove(unreadable, i - 1);
            dropped++;
        }
    }
    if(unreadable && json_array_size(unreadable) == 0) {
        json_object_del(key_cache, "unreadable");
    }
    if(states && json_object_size(states) == 0) {
        json_object_del(key_cache, "unreadable_state");
    }
    return dropped;
}

/***************************************************************************
 *  The marks of the feeds of a key (`published[key]`, one per file) of the
 *  files at or before `upto`, gone with a purge: the marks of a key are no
 *  more than its cells. Every path that takes files of a key out of its
 *  cells calls it (the master's purge, a replica applying the base or
 *  dropping the cells whose files are gone)
 ***************************************************************************/
PRIVATE void drop_feed_marks_upto(json_t *topic, const char *key, const char *upto)
{
    if(empty_string(upto)) {
        return;
    }
    json_t *disks = json_object_get(topic, "disks");
    int idx; json_t *disk;
    json_array_foreach(disks, idx, disk) {
        json_t *marks = json_object_get(json_object_get(disk, "published"), key);
        const char *file_id; json_t *mark; void *tmp;
        json_object_foreach_safe(marks, tmp, file_id, mark) {
            if(cmp_file_ids(file_id, upto) <= 0) {
                json_object_del(marks, file_id);
            }
        }
    }
}

/***************************************************************************
 *  CLIENT: a purge whose base cannot be read: the cells at the head of the
 *  key whose md2 is gone go to its base (`total.purged`), as the purge
 *  takes them -- the rows they counted, so the numbering does not move --,
 *  their descriptors are closed, and the iterators take their segments
 *  again. The live rows are served while the purge waits, and the disk of
 *  the files gone is freed. The base, read later, corrects whatever these
 *  cells missed (apply_purge_of_master()).
 ***************************************************************************/
PRIVATE void drop_gone_head_cells(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    json_t *cache_files = json_object_get(key_cache, "files");
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    json_int_t rows_gone = 0;
    char last_gone[NAME_MAX] = "";
    while(json_array_size(cache_files) > 0) {
        json_t *cell = json_array_get(cache_files, 0);
        const char *file_id = json_string_value(json_object_get(cell, "id"));
        char path[PATH_MAX];
        struct stat st;
        if(!file_id || !md2_path_of(path, sizeof(path), topic_directory, key, file_id) ||
                stat(path, &st) == 0 || errno != ENOENT) {
            break;  // there (or not known gone): the purge stops here
        }
        rows_gone += json_integer_value(json_object_get(cell, "rows"));
        snprintf(last_gone, sizeof(last_gone), "%s", file_id);
        json_array_remove(cache_files, 0);
    }
    if(rows_gone == 0) {
        return;
    }
    close_fd_opened_files(gobj, topic, key);
    drop_feed_marks_upto(topic, key, last_gone);
    json_t *cache_total = json_object_get(key_cache, "total");
    json_object_set_new(cache_total, "purged", json_integer(
        json_integer_value(json_object_get(cache_total, "purged")) + rows_gone
    ));
    update_totals_of_key_cache(gobj, topic, key);   // Errors already logged
    retake_segments_after_purge(gobj, tranger, topic, key);
}

/***************************************************************************
 *  CLIENT: apply what the base of a key says (`keys/<key>/.purged`): the
 *  cells at or before its `upto` go, and its `rows` is the base the key
 *  counts from. Idempotent: a base already applied changes nothing, so the
 *  signal of every feed, and a check before every read, cost one read of
 *  a small file. The descriptors of the files gone are closed (they hold
 *  their disk), the marks of the feeds in them go, and the iterators of the
 *  key take their segments again.
 *  A master applies its own purges as it makes them: nothing to do here.
 ***************************************************************************/
PRIVATE void apply_purge_of_master(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    if(json_is_true(json_object_get(tranger, "master"))) {
        return;
    }
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    if(!key_cache) {
        return;     // nothing of the key held here: its open reads the base
    }
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    char key_directory[PATH_MAX];
    if(!build_path(key_directory, sizeof(key_directory), topic_directory, "keys", key, NULL)) {
        return;     // Error already logged
    }
    char purged_path[PATH_MAX];
    if(!build_path(purged_path, sizeof(purged_path), key_directory, PURGED_FILENAME, NULL)) {
        return;     // Error already logged
    }
    if(access(purged_path, F_OK) < 0) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot look for the base of a purged key: the purge is applied at its next read",
                "path",         "%s", purged_path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        return;     // no base: the key deleted meanwhile (its delete is heard), or never purged
    }
    /*
     *  A base that cannot be read now (EMFILE, EIO, a file being replaced)
     *  does not flag the key: its cells sum the rows it counted of the files
     *  purged, which is the master's base unless it missed some of them (a
     *  late row appended into a file and purged before this replica read
     *  it), so the numbering of its new records stays the master's, and the
     *  purge is applied at the next try that reads the base -- a load, a
     *  page, the next signal. Flagged instead, the key would refuse its new
     *  records while their links were consumed, and lose them. Meanwhile the
     *  cells at its head whose files are gone go to its base, as the purge
     *  would take them: the same numbering, the live rows served, and their
     *  descriptors closed (they held the disk). Said once per state of the
     *  file, the retries are quiet
     */
    struct stat st_purged;
    json_t *jn_state = NULL;
    if(stat(purged_path, &st_purged) == 0) {
        jn_state = json_pack("{s:I, s:I}",
            "ctime", (json_int_t)st_purged.st_ctim.tv_sec * 1000000000LL + st_purged.st_ctim.tv_nsec,
            "size", (json_int_t)st_purged.st_size
        );
    }
    json_t *failed_state = json_object_get(key_cache, "purged_read_failed");
    BOOL say = (!failed_state || !json_equal(failed_state, jn_state))? TRUE : FALSE;
    json_t *jn_purged = read_key_purged(gobj, key_directory, say, NULL);
    if(!jn_purged) {
        if(say) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "The base of a purged key cannot be read: the purge waits, the key keeps its cells and its numbering",
                "topic",        "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                NULL
            );
            json_object_set_new(key_cache, "purged_read_failed", jn_state? jn_state : json_object());
        } else {
            JSON_DECREF(jn_state)
        }
        drop_gone_head_cells(gobj, tranger, topic, key);
        return;
    }
    JSON_DECREF(jn_state)
    BOOL waited = failed_state? TRUE : FALSE;
    if(failed_state) {
        json_object_del(key_cache, "purged_read_failed");
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The base of a purged key read at last: the purge is applied",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
    }
    const char *upto = json_string_value(json_object_get(jn_purged, "upto"));
    json_int_t purged = json_integer_value(json_object_get(jn_purged, "rows"));

    json_t *cache_files = json_object_get(key_cache, "files");
    json_t *cache_total = json_object_get(key_cache, "total");
    json_t *file_ids = json_array();
    json_int_t old_purged = json_integer_value(json_object_get(cache_total, "purged"));
    json_int_t rows_removed = 0;
    while(json_array_size(cache_files) > 0) {
        json_t *cell = json_array_get(cache_files, 0);
        const char *file_id = json_string_value(json_object_get(cell, "id"));
        if(!file_id || cmp_file_ids(file_id, upto) > 0) {
            break;
        }
        rows_removed += json_integer_value(json_object_get(cell, "rows"));
        json_array_append_new(file_ids, json_string(file_id));
        json_array_remove(cache_files, 0);
    }
    int flags_dropped = drop_flags_of_purged_files(key_cache, upto);
    if(json_array_size(file_ids) == 0 && flags_dropped == 0 &&
            json_integer_value(json_object_get(cache_total, "purged")) == purged) {
        /*
         *  Kept all the same: a purge that waited for its base had its cells
         *  dropped already (drop_gone_head_cells()), and without its `upto`
         *  a late link of a file of the purged period was taken as new rows
         */
        json_object_set_new(key_cache, "purged", jn_purged);
        JSON_DECREF(file_ids)
        return;     // applied already
    }

    close_fd_opened_files(gobj, topic, key);
    json_object_set_new(key_cache, "purged", jn_purged);
    json_object_set_new(cache_total, "purged", json_integer(purged));
    update_totals_of_key_cache(gobj, topic, key);   // Errors already logged

    drop_feed_marks_upto(topic, key, upto);     // the cells dropped meanwhile too (drop_gone_head_cells())
    JSON_DECREF(file_ids)

    json_int_t delta = (purged - old_purged) - rows_removed;
    if(delta != 0) {
        /*
         *  The records this replica handed before were numbered without the
         *  rows it had not counted of the files purged (a purge that waited
         *  for its base and missed late rows, a file it flagged unreadable,
         *  a file purged while it built the key's cache): their g_rowids are
         *  `delta` below the master's, and a consumer that dedups by them may
         *  meet the same number twice. Up to 7.27.6 it was said only when the
         *  purge had waited
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The numbering of the key moved to the master's: the records handed before had g_rowids below the master's",
            "cause",        "%s", waited?
                "the purge waited for its base" :
                "rows of the files purged that this replica had not counted",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "delta",        "%ld", (long)delta,
            NULL
        );
        /*
         *  Counted in the totals (`renumbered`, from tranger2_topic_key_range()):
         *  whoever keeps positions of the key outside its iterators (the parts
         *  of a multi-key iterator of C_TRANGER) moves them by it too
         */
        json_object_set_new(cache_total, "renumbered", json_integer(
            json_integer_value(json_object_get(cache_total, "renumbered")) + delta
        ));
        /*
         *  The base of the master counts rows this replica never counted (a
         *  file it flagged unreadable): every g_rowid that stays moves by the
         *  same delta to the master's (they all come after the files purged).
         *  So do the g_rowids an index holds and the base an unfiltered
         *  iterator counts its positions from: no position moves, and no
         *  index names another row. Built again, an index lost the positions
         *  of the rows purged, and a client paging forward skipped live rows.
         *  So do the absolute rowid bounds of its match_cond (a positive one,
         *  or a negative one resolved at the open): the segments are taken
         *  again with them below, and a bound left behind cut the rows its
         *  index had moved out of every segment ("indexed rowid without
         *  segment")
         */
        json_t *iterators = json_object_get(topic, "iterators");
        int idx; json_t *iterator;
        json_array_foreach(iterators, idx, iterator) {
            const char *key_ = json_string_value(json_object_get(iterator, "key"));
            if(!key_ || strcmp(key_, key) != 0) {
                continue;
            }
            json_t *match_cond = json_object_get(iterator, "match_cond");
            const char *bounds[] = {"from_rowid", "to_rowid", NULL};
            for(int b = 0; bounds[b]; b++) {
                json_t *jn_bound = json_object_get(match_cond, bounds[b]);
                if(json_is_integer(jn_bound) && json_integer_value(jn_bound) > 0) {
                    json_int_t moved = json_integer_value(jn_bound) + delta;
                    json_object_set_new(match_cond, bounds[b],
                        json_integer((moved > 0)? moved : 1)   // 0 or negative would be another bound
                    );
                }
            }
            json_t *index = json_object_get(iterator, "index");
            if(index) {
                size_t i; json_t *jn_rowid;
                json_array_foreach(index, i, jn_rowid) {
                    json_integer_set(jn_rowid, json_integer_value(jn_rowid) + delta);
                }
            } else {
                json_object_set_new(iterator, "base_at_open", json_integer(
                    json_integer_value(json_object_get(iterator, "base_at_open")) + delta
                ));
            }
        }
    }
    retake_segments_after_purge(gobj, tranger, topic, key);
}

/***************************************************************************
 *  CLIENT: before a read of a key, has the master purged old files of it
 *  that this replica still holds? A purge deletes a PREFIX of the files of
 *  a key, so it is enough to ask for the first one -- and for the first
 *  file flagged unreadable, which has no cell: gone, the base of the key is
 *  read and applied (apply_purge_of_master()). One stat() per load or page,
 *  two on a key with a flagged file. It makes up for a purge signal this replica did not hear (an
 *  overflow, a follower down while the master purged), before the read
 *  and not in the middle of it: applied in the middle of a scan, it would
 *  free the segments the scan walks.
 ***************************************************************************/
PRIVATE void check_purge_before_read(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    if(json_is_true(json_object_get(tranger, "master")) || key_is_publishing(topic, key)) {
        return;     // a master purges itself; a key being published: its next read
    }
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    if(json_object_get(key_cache, "purged_read_failed")) {
        apply_purge_of_master(gobj, tranger, topic, key);  // a base that could not be read: tried again, quiet
        return;
    }
    json_t *first_cell = json_array_get(json_object_get(key_cache, "files"), 0);
    const char *ids[2] = {
        json_string_value(json_object_get(first_cell, "id")),
        json_string_value(json_array_get(json_object_get(key_cache, "unreadable"), 0))  // it has no cell
    };
    for(int i = 0; i < 2; i++) {
        if(!ids[i]) {
            continue;
        }
        char path[PATH_MAX];
        if(!md2_path_of(path, sizeof(path),
                json_string_value(json_object_get(topic, "directory")), key, ids[i])) {
            return;     // Error already logged
        }
        struct stat st;
        if(stat(path, &st) < 0 && errno == ENOENT) {
            apply_purge_of_master(gobj, tranger, topic, key);
            return;
        }
    }
    // there, or not a file gone: the read says what it is
}

/***************************************************************************
 *  Mirror the key deletion into the directory of EVERY feed, followers
 *  watching their `disks/<rt_id>/` hear it:
 *
 *    - `disks/<rt_id>/<key>/`, when the feed has one, is removed: what it
 *      held is gone with the key. That is NOT the signal (a follower takes
 *      it as the end of that directory, nothing else).
 *    - then the signal: a directory `.d<seq>.<key>` (`.h<seq>.<sha256>` for
 *      a key too long, key_delete_ref()) made and removed at once. Its
 *      name carries the master's order of deletes: a follower that heard
 *      a delete knows it again in the signal of every other feed, however
 *      late it hears it, and a new delete of the key by its higher
 *      sequence (hear_delete_signal()). No key starts with '.', so no
 *      signal is taken for a key.
 *
 *  `seq` is the one reserved before the key was removed
 *  (reserve_delete_seq()); 0 when there was no feed then: it is taken
 *  here for a feed born meanwhile. Return it, 0 when no feed was told.
 *
 *  Up to 7.25.22 the signal was the key's own directory, removed, or made
 *  and removed, with nothing to tell one delete from another: a follower
 *  matched them by their place in each feed's queue, and two holes were
 *  left (a second delete of the key taken for the first, a feed opened
 *  after the first feed heard a delete taking its signal for a new one).
 *  The protocol changes with it: master and followers upgrade together.
 ***************************************************************************/
PRIVATE json_int_t mirror_key_delete_to_disks(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_int_t seq
)
{
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
    if(!topic_dir) {
        return 0;
    }

    char disks_root[PATH_MAX];
    if(!build_path(disks_root, sizeof(disks_root), topic_dir, "disks", NULL)) {
        return 0;   // Error already logged
    }

    /*
     *  No disks/, no feed to tell. Any other failure to list it is a
     *  replica that will not hear of the delete: logged (up to 7.25.4 it
     *  was silent, and so was a readdir() that failed half way).
     */
    DIR *dir = opendir(disks_root);
    if(!dir) {
        if(errno == ENOENT) {
            return 0;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot tell the rt_disk feeds that a key was deleted, opendir() of disks/ FAILED",
            "path",         "%s", disks_root,
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return 0;
    }

    char ref[NAME_MAX+2];
    key_delete_ref(key, ref, sizeof(ref));
    BOOL named = FALSE;
    char signal_name[NAME_MAX+32];

    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {   // errno tells the end from a failure
        if(entry->d_name[0] == '.') {
            continue;   // ".", "..", and a feed being removed (no rt id starts with '.')
        }
        char rt_path[PATH_MAX];
        if(!build_path(rt_path, sizeof(rt_path), disks_root, entry->d_name, NULL)) {
            continue;   // Error already logged: the feed is not told, and nothing above it touched
        }
        if(!is_directory(rt_path)) {
            continue;
        }
        if(!named) {
            if(seq <= 0) {
                seq = next_delete_seq(gobj, tranger, topic, FALSE);
            }
            if(seq <= 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "No delete sequence: the feeds are not told of the delete",
                    "topic_name",   "%s", tranger2_topic_name(topic),
                    "key",          "%s", key,
                    NULL
                );
                seq = 0;
                errno = 0;  // no readdir() failure: the loop is left on purpose
                break;
            }
            named = TRUE;
            int len = snprintf(signal_name, sizeof(signal_name), ".%c%lld.%s",
                ref[0] == '/'? 'h' : 'd', (long long)seq, ref[0] == '/'? ref + 1 : ref
            );
            if(len < 0 || len > NAME_MAX) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "delete signal name longer than NAME_MAX: the feeds are not told",
                    "key",          "%s", key,
                    "delete_seq",   "%lld", (long long)seq,
                    NULL
                );
                seq = 0;
                errno = 0;  // no readdir() failure: the loop is left on purpose
                break;
            }
        }
        /*
         *  disks/<rt_id>/<key> is longer than keys/<key>: a key that does
         *  not fit there has no directory in this feed to remove. Up to
         *  7.29.3 the cut path was the feed's own directory, removed whole.
         */
        char key_path[PATH_MAX];
        BOOL key_path_fits = build_path(
            key_path, sizeof(key_path), disks_root, entry->d_name, key, NULL
        )? TRUE : FALSE;    // FALSE: Error already logged
        if(key_path_fits && is_directory(key_path)) {
            if(rmrdir(key_path) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "rmrdir() on disks/<rt_id>/<key>/ FAILED",
                    "path",         "%s", key_path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            }
        }
        char signal_path[PATH_MAX];
        if(!build_path(signal_path, sizeof(signal_path), disks_root, entry->d_name, signal_name, NULL)) {
            continue;   // Error already logged: this feed is not told of the delete
        }
        if(mkdir(signal_path, json_integer_value(json_object_get(tranger, "xpermission")))<0 ||
           rmdir(signal_path)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cannot signal the key delete in disks/<rt_id>/",
                "path",         "%s", signal_path,
                "key",          "%s", key,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    if(errno != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot tell every rt_disk feed that a key was deleted, readdir() of disks/ FAILED",
            "path",         "%s", disks_root,
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    closedir(dir);
    return named? seq : 0;
}

/***************************************************************************
 *  Tell EVERY feed that the old files of a key were purged
 *  (tranger2_delete_key_files()): a directory `.p.<key>` (`.q.<sha256>`
 *  for a key too long, key_delete_ref()) made and removed at once in
 *  `disks/<rt_id>/`, the way a delete is signalled.
 *
 *  It carries no sequence: a purge is idempotent and convergent. The state
 *  of a purged key is its `.purged`, and applying it -- drop every cell at
 *  or before its `upto`, take its `rows` as the base -- gives the same
 *  result applied twice, or late (apply_purge_of_master()). A signal lost
 *  (an overflow, a follower that was down) is made up for before the next
 *  read of the key (check_purge_before_read()).
 *
 *  A follower from before this signal ignores it: a dot name it cannot
 *  parse. Master and followers of a topic upgrade together.
 ***************************************************************************/
PRIVATE void mirror_key_purge_to_disks(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
    char disks_root[PATH_MAX];
    if(!topic_dir || !build_path(disks_root, sizeof(disks_root), topic_dir, "disks", NULL)) {
        return;     // Error already logged
    }

    DIR *dir = opendir(disks_root);
    if(!dir) {
        if(errno == ENOENT) {
            return;     // No disks/, no feed to tell
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot tell the rt_disk feeds that old files of a key were purged, opendir() of disks/ FAILED",
            "path",         "%s", disks_root,
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }

    char ref[NAME_MAX+2];
    key_delete_ref(key, ref, sizeof(ref));
    char signal_name[NAME_MAX+32];
    snprintf(signal_name, sizeof(signal_name), ".%c.%s",
        ref[0] == '/'? 'q' : 'p', ref[0] == '/'? ref + 1 : ref
    );

    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {   // errno tells the end from a failure
        if(entry->d_name[0] == '.') {
            continue;   // ".", "..", and a feed being removed (no rt id starts with '.')
        }
        char rt_path[PATH_MAX];
        if(!build_path(rt_path, sizeof(rt_path), disks_root, entry->d_name, NULL)) {
            continue;   // Error already logged
        }
        if(!is_directory(rt_path)) {
            continue;
        }
        /*
         *  Up to 7.29.3 a signal path too long was cut to the feed's
         *  directory, and an empty feed was removed by the rmdir() below
         */
        char signal_path[PATH_MAX];
        if(!build_path(signal_path, sizeof(signal_path), rt_path, signal_name, NULL)) {
            continue;   // Error already logged: its follower finds the purge before its next read
        }
        /*
         *  A signal of this key left there (a master that died between the
         *  two calls) is signalled by its rmdir(): a purge is idempotent, and
         *  a follower that hears it late applies the base of now
         */
        BOOL made = (mkdir(signal_path, json_integer_value(json_object_get(tranger, "xpermission"))) == 0 ||
            errno == EEXIST)? TRUE : FALSE;
        if(!made || rmdir(signal_path) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cannot signal the purge of old files of a key in disks/<rt_id>/: its follower finds it before its next read",
                "path",         "%s", signal_path,
                "key",          "%s", key,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    if(errno != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot tell every rt_disk feed that old files of a key were purged, readdir() of disks/ FAILED",
            "path",         "%s", disks_root,
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    closedir(dir);
}

/***************************************************************************
 *  The name of a key directory moved aside to be removed, in the topic's
 *  directory: `.deleted_key.<pid>.<start>.<n>`. No key and no topic file starts
 *  with '.'; a master removes the ones left at its next open of the topic
 *  (sweep_deleted_keys_left()).
 ***************************************************************************/
#define DELETED_KEY_PREFIX  ".deleted_key."

/***************************************************************************
 *  Remove the directory of a key. A key must not lose some of its files and
 *  keep the others: its rows are numbered by position, so the rows after a
 *  hole move, and its next records take g_rowids that followers and clients
 *  have seen. Nor lose its base (`.purged`) and keep files, or the reverse.
 *  So it is first moved out of keys/, whole, to a name of its own -- a
 *  rename() is atomic: the key is there whole, or its name is gone -- and
 *  then removed. A failure of the move leaves the key as it was; a failure
 *  of the removal leaves the moved directory, and the key is gone all the
 *  same (logged; swept at the master's next open). Up to 7.27.5 a key
 *  without a base was removed in place, file by file, and a removal that
 *  failed half way renumbered it.
 *  Return 0, or -1 (logged) with the key as it was. errno is the cause.
 ***************************************************************************/
PRIVATE int remove_key_directory(
    hgobj gobj,
    json_t *tranger,
    const char *topic_dir,
    const char *path_key
)
{
    /*
     *  Its name: the pid and the start of this process (a pid comes back
     *  after a reboot), and a number of this process; one taken by a
     *  leftover that could not be removed is passed over
     */
    static unsigned deleted_seq = 0;
    unsigned long long started = own_process_start_time();
    char away[PATH_MAX];
    int err = 0;
    for(int tries = 0; tries < 100; tries++) {
        char away_name[NAME_MAX];
        snprintf(away_name, sizeof(away_name), DELETED_KEY_PREFIX "%d.%llu.%u",
            (int)getpid(), started, ++deleted_seq
        );
        if(!build_path(away, sizeof(away), topic_dir, away_name, NULL)) {
            return -1;  // Error already logged
        }
        if(rename(path_key, away) == 0) {
            err = 0;
            break;
        }
        err = errno;
        if(err != EEXIST && err != ENOTEMPTY) {
            break;
        }
    }
    if(err) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot delete key, rename() of its directory out of keys/ FAILED: the key stays as it was",
            "path",         "%s", path_key,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        errno = err;
        return -1;
    }
    tr2_touch_parent(tranger, path_key);
    tr2_touch_path(tranger, topic_dir);

    if(rmrdir(away) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Key deleted, but its directory moved aside cannot be removed: it is swept at the next open of the topic",
            "path",         "%s", away,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    return 0;
}

/***************************************************************************
 *  MASTER: remove the key directories a delete moved aside and could not
 *  remove (remove_key_directory())
 ***************************************************************************/
PRIVATE void sweep_deleted_keys_left(hgobj gobj, const char *topic_dir)
{
    DIR *dir = opendir(topic_dir);
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot look for the deleted keys left in the topic, opendir() FAILED",
            "path",         "%s", topic_dir,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        if(strncmp(entry->d_name, DELETED_KEY_PREFIX, sizeof(DELETED_KEY_PREFIX) - 1) != 0) {
            continue;
        }
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), topic_dir, entry->d_name, NULL)) {
            continue;   // Error already logged
        }
        if(rmrdir(path) < 0) {
            continue;   // Error already logged by rmrdir
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "A directory of a deleted key, left by a delete, was removed",
            "path",         "%s", path,
            NULL
        );
    }
    if(errno != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot look for every deleted key left in the topic, readdir() FAILED",
            "path",         "%s", topic_dir,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    closedir(dir);
}

/***************************************************************************
    Delete a whole record (= primary key) from a topic.
    Removes the `keys/<key>/` directory and every instance it holds.
    Irrecoverable. Only the master can delete.

    Removes the live key dir FIRST, and announces the delete only once it
    is done: then it mirrors the rmrdir into `topic/disks/<rt_id>/<key>/`
    so followers pick it up via inotify, and fires the in-process
    `key_deleted_callback`s on rt_mem / iterators / rt_disk subscribers.
    The key dir is moved out of keys/ whole before it is removed, so a
    delete that fails (-1) leaves the key as it was: nothing is announced,
    the cache of the key is read again from the disk, and its iterators take
    their segments again from it. A moved directory that cannot be removed
    is the key deleted all the same (0), swept at the master's next open. When it cannot even be
    stat'ed (any errno but ENOENT), -1 with nothing done.
 ***************************************************************************/
PUBLIC int tranger2_delete_key(
    json_t *tranger,
    const char *topic_name,
    const char *key
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    BOOL master = tranger_is_master(gobj, tranger);

    /*----------------------------------------*
     *  Delete key only if master
     *----------------------------------------*/
    if(!master) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can delete",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *  Validate key BEFORE it reaches any
     *  filesystem path: a legitimate key is a
     *  single directory component. Reject any
     *  embedded '/' (path traversal / absolute
     *  path), "." / ".." and any leading '.'
     *  (dot-relative or hidden component) so a
     *  caller-supplied id cannot escape the
     *  topic's keys/ dir and drive rmrdir()
     *  against an out-of-tree directory.
     *----------------------------------------*/
    if(empty_string(key) ||
       strchr(key, '/') != NULL ||
       key[0] == '.') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid key (path metacharacters not allowed)",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_topic() failed",
            "topic",        "%s", topic_name,
            NULL
        );
        return -1;
    }

    /*
     *  Close opened files
     */
    close_fd_opened_files(gobj, topic, key);

    /*
     *  Remove directory of topic's key FIRST: the delete is announced only
     *  once it is done. Up to 7.25.4 it was announced before the rmrdir(),
     *  so a key whose directory could not be removed was heard deleted by
     *  every follower and subscriber while it was still on disk, and still
     *  in this cache.
     */
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
    json_t *topic_cache = json_object_get(topic, "cache");

    char path_key[PATH_MAX];
    if(!build_path(path_key, sizeof(path_key), topic_dir, "keys", key, NULL)) {
        return -1;  // Error already logged
    }

    /*
     *  Only ENOENT says the key is not on disk. Any other failure of the
     *  stat() (EACCES on keys/, EIO) says nothing of it: nothing is
     *  deleted, nothing announced. Up to 7.25.4 it was taken as "not
     *  found": the key was dropped from the cache, the delete announced to
     *  every feed and follower, and 0 answered -- over files still on disk,
     *  which came back at the next open.
     */
    struct stat st;
    BOOL key_on_disk = FALSE;
    if(stat(path_key, &st) == 0) {
        key_on_disk = S_ISDIR(st.st_mode)? TRUE: FALSE;
    } else if(errno != ENOENT) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot delete key, stat() of its directory FAILED",
            "path",         "%s", path_key,
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    json_int_t delete_seq = reserve_delete_seq(gobj, tranger, topic);
    if(delete_seq < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot delete key: the delete sequence of the topic cannot be read or recorded, and its rt_disk feeds could not be told",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    if(key_on_disk) {
        if(remove_key_directory(gobj, tranger, topic_dir, path_key)<0) {
            gobj_log_critical(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "path",         "%s", path_key,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot delete subdir key: its directory cannot be moved out of keys/, the key stays as it was",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            /*
             *  The key is on disk as it was (the move is atomic). Its cache
             *  is read again from it all the same, as an open reads it, and
             *  the iterators take their segments again from it -- an
             *  unfiltered one at its next page, a filtered one now, its
             *  index built again as an open builds it. Nothing is
             *  announced. Up to 7.25.4 a filtered iterator lost its index
             *  here, and read an EMPTY key that was still on disk until it
             *  was opened again.
             */
            json_t *key_cache = load_key_cache_from_disk(
                gobj, topic_dir, key, json_is_true(json_object_get(tranger, "master"))
            );
            if(json_array_size(json_object_get(key_cache, "files")) > 0 ||
                    json_array_size(json_object_get(key_cache, "unreadable")) > 0 ||
                    json_object_get(key_cache, "unlisted") ||
                    json_object_get(key_cache, "purged")) {     // a key purged whole: its base numbers it
                carry_renumbered(topic, key, key_cache);
                json_object_set_new(topic_cache, key, key_cache);
                update_totals_of_key_cache(gobj, topic, key);   // Errors already logged
            } else {
                JSON_DECREF(key_cache)
                json_object_del(topic_cache, key);
            }
            /*
             *  The sequence taken stays taken: a gap the followers do not
             *  mind. Given back, the next delete would reuse a number a
             *  follower may have read at an overflow meanwhile, and take
             *  that delete for one it was told
             */
            retake_segments_of_key(gobj, tranger, topic, key);
            return -1;
        }
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "path",         "%s", path_key,
            "msg",          "%s", "key directory not found",
            NULL
        );
        // Don't return -1, if key not exist let remove from memory
    }

    /*
     *  Remove key from topic_cache
     */
    json_object_del(topic_cache, key);
    forget_segments_of_key(topic, key);

    /*
     *  Propagate the delete to external followers first (rmrdir of
     *  topic/disks/<rt_id>/<key>/ — inotify fan-out on their side),
     *  then to local in-process subscribers.
     */
    json_int_t seq = mirror_key_delete_to_disks(gobj, tranger, topic, key, delete_seq);
    if(seq > 0) {
        apply_delete_made_here(topic, key, seq);
    }
    fire_key_deleted_locally(gobj, tranger, topic, key);  // in-process non-watcher subs

    return 0;
}

/***************************************************************************
 *  Does a record fall in a purged period of its key? (see the header)
 ***************************************************************************/
PUBLIC BOOL tranger2_record_in_purged_period(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,
    json_t *record      // not owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(__t__ == 0) {
        return FALSE;   // now: a cut in the future is refused, so no purge reaches it
    }
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        return FALSE;   // Error already logged
    }
    system_flag2_t system_flag = (system_flag2_t)json_integer_value(json_object_get(topic, "system_flag"));
    const char *pkey = json_string_value(json_object_get(topic, "pkey"));
    char key_int[NAME_MAX+1];   // as the append names it
    const char *key = NULL;
    switch(system_flag & KEY_TYPE_MASK2) {
        case sf_string_key:
            key = json_string_value(json_object_get(record, pkey? pkey : ""));
            break;
        case sf_int_key:
            {
                json_t *jn_key = json_object_get(record, pkey? pkey : "");
                if(json_is_integer(jn_key)) {
                    build_int_key(key_int, sizeof(key_int), (uint64_t)json_integer_value(jn_key));
                    key = key_int;
                }
            }
            break;
        case sf_rowid_key:
            key = "__rowid__";
            break;
        default:
            break;
    }
    if(empty_string(key)) {
        return FALSE;   // the append says why
    }

    if(__t__ > TRANGER2_MAX_TIME) {
        return FALSE;   // the append says why
    }
    time_t secs = (time_t)((system_flag & sf_t_ms)? __t__/1000 : __t__);
    struct tm tm_;
    if(!gmtime_r(&secs, &tm_)) {
        return FALSE;   // the append says why
    }

    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    json_t *jn_purged = json_object_get(key_cache, "purged");
    json_t *jn_purged_read = NULL;
    if(!jn_purged && json_object_get(key_cache, "unlisted")) {
        /*
         *  A key flagged unlisted has no base in its cache (its .purged, or
         *  its directory, could not be read at the open): the append lists
         *  it again first (relist_key_before_append) and refuses with the
         *  base it finds. Read here the base it would find, quietly -- one
         *  that cannot be read now is the append's to say
         */
        char key_directory[PATH_MAX];
        if(build_path(key_directory, sizeof(key_directory),
                json_string_value(json_object_get(topic, "directory")), "keys", key, NULL)) {
            jn_purged_read = read_key_purged(gobj, key_directory, FALSE, NULL);
        }
        jn_purged = jn_purged_read;
    }
    const char *purged_upto = json_string_value(json_object_get(jn_purged, "upto"));
    if(!purged_upto) {
        JSON_DECREF(jn_purged_read)
        return FALSE;   // never purged
    }
    char file_id[NAME_MAX];
    if(!get_file_id(file_id, sizeof(file_id), tranger, topic, (uint64_t)secs)) {
        JSON_DECREF(jn_purged_read)
        return FALSE;   // Error already logged
    }
    BOOL in_purged = (cmp_file_ids(file_id, purged_upto) <= 0)? TRUE : FALSE;
    JSON_DECREF(jn_purged_read)
    return in_purged;
}

/***************************************************************************
 *  Do the file ids of a mask sort as time? (see timeranger2.h)
 *
 *  The ids are compared as strings (cmp_file_ids()), so every field must be
 *  numeric, of a fixed width, the year first, and each one the NEXT field
 *  down from the one before -- a field left out mixes the ones below it
 *  (%Y-%d puts the 9th of March before the 10th of February). Literal text
 *  goes anywhere. The fields that may follow each one:
 *      start   %Y %G %F (%Y-%m-%d)
 *      %Y      %m %j
 *      %m      %d
 *      %G      %V (the week of the year of the week)
 *      %V      %u (its day)
 *      %F %j %d %u     %H %R (%H:%M) %T (%H:%M:%S)
 *      %H      %M
 *      %M %R   %S
 *  and any of them may end the mask, except %G. %s is refused: the epoch
 *  has no fixed width (9 digits before 2001-09-09). So is a modifier (%E,
 *  %O): glibc prints most pairs as literal text ("%OY", "%Em"), and in
 *  another LC_TIME the others give alternative digits.
 ***************************************************************************/
PUBLIC BOOL tranger2_mask_sorts_as_time(const char *filename_mask)
{
    static const struct {
        char conv;
        const char *next;   // the conversions that may follow it
        BOOL may_end;
    } fields[] = {
        {'Y', "mj",   TRUE},
        {'G', "V",    FALSE},
        {'F', "HRT",  TRUE},
        {'m', "d",    TRUE},
        {'j', "HRT",  TRUE},
        {'d', "HRT",  TRUE},
        {'V', "u",    TRUE},
        {'u', "HRT",  TRUE},
        {'H', "M",    TRUE},
        {'R', "S",    TRUE},
        {'M', "S",    TRUE},
        {'T', "",     TRUE},
        {'S', "",     TRUE},
        {0, NULL, FALSE}
    };
    const char *allowed = "YGF";    // what may come first
    int last = -1;
    for(const char *p = filename_mask; p && *p; p++) {
        if(*p != '%') {
            continue;   // literal text
        }
        p++;
        if(*p == '%') {
            continue;   // a literal '%'
        }
        if(*p == 'E' || *p == 'O') {
            return FALSE;   // glibc prints most of them as text (%OY, %Em), and another locale its own digits
        }
        if(!*p || !strchr(allowed, *p)) {
            return FALSE;   // not numeric, not of a fixed width, not the next field down, or unknown
        }
        for(last = 0; fields[last].conv != *p; last++) {
            // the field: strchr() above found it in `allowed`, a subset of them
        }
        allowed = fields[last].next;
    }
    return (last >= 0 && fields[last].may_end)? TRUE : FALSE;
}

/***************************************************************************
 *  Is the topic a topic of a treedb or a msg2db open on the tranger? They
 *  are written through them: their nodes live in their keys.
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
    Delete the old files of a key: every file whose id sorts before the id
    of the file that `before_t` would go to, with g_rowid intact
    (DESIGN-retention.md). Only the master can delete.

    The rows of the files deleted go to the base of the key,
    `keys/<key>/.purged`, written durable BEFORE any file is deleted: a
    crash leaves the key as it was, or purged, never renumbered.
    Refused (-1, logged, nothing deleted): a cut in the future (it would
    delete the file being written, and every append of the current period
    would be refused), a mask whose ids do not sort as time (tranger2_mask_sorts_as_time()),
    and a key whose cells are not whole (unlisted, or an unreadable file in
    the period cut: its rows are in no cell, and the base would miss them).
 ***************************************************************************/
PUBLIC json_int_t tranger2_delete_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t
)
{
    return purge_key_files(tranger, topic_name, key, before_t, NULL);
}

/***************************************************************************
    The same purge as tranger2_delete_key_files(), and the files it takes
    out of the topic are kept, hard-linked, in a BATCH of
    `archive_directory` (DESIGN-retention.md §12). What is done with the
    batches is the job of another process.
 ***************************************************************************/
PUBLIC json_int_t tranger2_archive_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t,
    const char *archive_directory
)
{
    if(empty_string(archive_directory)) {
        hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot archive the old files of a key, what archive_directory?",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    return purge_key_files(tranger, topic_name, key, before_t, archive_directory);
}

/***************************************************************************
 *  The purge of tranger2_delete_key_files() and tranger2_archive_key_files().
 *  With an `archive_directory` the files chosen are hard-linked into a batch
 *  of it, made durable BEFORE the base: so the open of the master, which
 *  finishes a purge cut by a crash by deleting, never deletes a file that
 *  was not archived yet, and it needs to know nothing of the archive.
 ***************************************************************************/
PRIVATE json_int_t purge_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t,
    const char *archive_directory
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!tranger_is_master(gobj, tranger)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can delete",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    /*
     *  The same key rule as tranger2_delete_key(): one directory component
     */
    if(empty_string(key) ||
       strchr(key, '/') != NULL ||
       key[0] == '.') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid key (path metacharacters not allowed)",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_topic() failed",
            "topic",        "%s", topic_name,
            NULL
        );
        return -1;
    }

    /*-----------------------------------*
     *  The guards
     *-----------------------------------*/
    const char *owner = schema_owner_of_topic(tranger, topic_name);
    if(owner) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete the old files of a key of a topic of a treedb or a msg2db: its keys are its nodes, written through it",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "owner",        "%s", owner,
            NULL
        );
        return -1;
    }
    const char *filename_mask = json_string_value(json_object_get(topic, "filename_mask"));
    if(empty_string(filename_mask)) {
        filename_mask = json_string_value(json_object_get(tranger, "filename_mask"));
    }
    if(!tranger2_mask_sorts_as_time(filename_mask)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete the old files of a key, the file ids of the file name mask of its topic do not sort as time",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "filename_mask","%s", filename_mask?filename_mask:"",
            NULL
        );
        return -1;
    }

    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    char cut_id[NAME_MAX];
    char now_id[NAME_MAX];
    if(!get_file_id(cut_id, sizeof(cut_id), tranger, topic,
            (system_flag & sf_t_ms)? before_t/1000 : before_t) ||
       !get_file_id(now_id, sizeof(now_id), tranger, topic, time_in_seconds())) {
        return -1;  // Error already logged
    }
    if(cmp_file_ids(cut_id, now_id) > 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete the old files of a key, the cut is in the future: the file being written would go",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "before_t",     "%" PRIu64, before_t,
            "cut_file",     "%s", cut_id,
            "now_file",     "%s", now_id,
            NULL
        );
        return -1;
    }

    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    if(!key_cache) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete the old files of a key, key not found",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    if(json_object_get(key_cache, "unlisted")) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot delete the old files of a key flagged unlisted: its files are not counted",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    json_t *unreadable = json_object_get(key_cache, "unreadable");
    const char *first_unreadable = json_string_value(json_array_get(unreadable, 0));
    if(first_unreadable && cmp_file_ids(first_unreadable, cut_id) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot delete the old files of a key, a file of the period is flagged unreadable: its rows are in no cell, the base would miss them",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "file_id",      "%s", first_unreadable,
            NULL
        );
        return -1;
    }
    if(archive_directory &&
            check_archive_directory(gobj, tranger, topic, key, archive_directory) < 0) {
        return -1;  // Error already logged
    }

    /*-----------------------------------*
     *  1. Choose
     *-----------------------------------*/
    json_t *cache_files = json_object_get(key_cache, "files");
    json_t *file_ids = json_array();
    json_int_t rows_deleted = 0;
    int idx; json_t *cell;
    json_array_foreach(cache_files, idx, cell) {
        const char *file_id = json_string_value(json_object_get(cell, "id"));
        if(!file_id || cmp_file_ids(file_id, cut_id) >= 0) {
            break;
        }
        json_array_append_new(file_ids, json_string(file_id));
        rows_deleted += json_integer_value(json_object_get(cell, "rows"));
    }
    size_t n_files = json_array_size(file_ids);
    if(n_files == 0) {
        JSON_DECREF(file_ids)
        return 0;
    }

    json_t *cache_total = json_object_get(key_cache, "total");
    json_int_t base_before = json_integer_value(json_object_get(cache_total, "purged"));
    uint64_t purge_t = time_in_seconds();

    /*-----------------------------------*
     *  Archive: the batch, durable,
     *  before the base
     *-----------------------------------*/
    char batch_path[PATH_MAX] = {0};
    if(archive_directory) {
        if(archive_purged_files(
                gobj, tranger, topic, key, file_ids, base_before, rows_deleted, purge_t,
                archive_directory, batch_path, sizeof(batch_path)) < 0) {
            // Error already logged: nothing deleted, the key as it was
            JSON_DECREF(file_ids)
            return -1;
        }
    }

    /*-----------------------------------*
     *  2. Decide: the base, durable.
     *  From here the purge happened.
     *-----------------------------------*/
    json_int_t purged = base_before + rows_deleted;
    json_t *jn_purged = json_pack("{s:s, s:I, s:I}",
        "upto", json_string_value(json_array_get(file_ids, n_files - 1)),
        "rows", purged,
        "t", (json_int_t)purge_t
    );

    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
    char key_dir[PATH_MAX];
    int written = -1;
    if(build_path(key_dir, sizeof(key_dir), topic_dir, "keys", key, NULL)) {
        written = replace_json_file(gobj, tranger, key_dir, PURGED_FILENAME, jn_purged, TRUE, FALSE);
    }
    if(written < 0) {
        /*
         *  Error already logged: nothing deleted, the key as it was. The
         *  batch is a copy of files still live: it goes
         */
        if(batch_path[0] && rmrdir(batch_path) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot remove the batch of an archive whose purge did not happen: it holds files still live in the topic",
                "topic",        "%s", topic_name,
                "key",          "%s", key,
                "path",         "%s", batch_path,
                NULL
            );
        }
        JSON_DECREF(jn_purged)
        JSON_DECREF(file_ids)
        return -1;
    }
    if(batch_path[0]) {
        mark_batch_ready(gobj, tranger, topic_name, key, archive_directory, batch_path);
    }

    /*-----------------------------------*
     *  3. The cache: what the base says
     *-----------------------------------*/
    close_fd_opened_files(gobj, topic, key);
    for(size_t i = 0; i < n_files; i++) {
        json_array_remove(cache_files, 0);
    }
    json_object_set_new(key_cache, "purged", jn_purged);
    json_object_set_new(cache_total, "purged", json_integer(purged));
    update_totals_of_key_cache(gobj, topic, key);   // Errors already logged

    /*
     *  The marks of the feeds count inside each file (one per file of a
     *  key): the ones of the files gone go with them
     */
    drop_feed_marks_upto(topic, key, json_string_value(json_array_get(file_ids, n_files - 1)));

    retake_segments_after_purge(gobj, tranger, topic, key);

    if(written > 0) {
        /*
         *  The base is there, and may not survive a power cut: the files stay
         *  (counted in it, and removed by the next open)
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Old files of the key purged in its base, but the base may not be durable: the files stay until the next open",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        /*
         *  The purge is applied here: the followers apply it too, or they
         *  serve the rows of the old files until the master opens again
         */
        mirror_key_purge_to_disks(gobj, tranger, topic, key);
        JSON_DECREF(file_ids)
        return -1;
    }

    /*-----------------------------------*
     *  4. Delete
     *-----------------------------------*/
    remove_purged_files(gobj, topic_dir, key, file_ids);   // Errors already logged: removed at the next open
    tr2_touch_path(tranger, key_dir);

    /*-----------------------------------*
     *  5. Tell the followers
     *-----------------------------------*/
    mirror_key_purge_to_disks(gobj, tranger, topic, key);

    JSON_DECREF(file_ids)
    return rows_deleted;
}

/***************************************************************************
    Get md record from disk to re-rewrite or re-read
    Return fd and offset
 ***************************************************************************/
PRIVATE int get_md_record_for_wr(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,      // In old tranger with 'rowid' was enough to get a record md
    const char *key,    // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t i_rowid,
    md2_record_t *md_record,
    off_t *p_offset
)
{
    memset(md_record, 0, sizeof(md2_record_t));
    *p_offset = 0;

    if(i_rowid == 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "rowid 0",
            "topic",        "%s", tranger2_topic_name(topic),
            "i_rowid",      "%lu", (unsigned long)i_rowid,
            NULL
        );
        return -1;
    }

    /*
     *  This is a READ before a modify, and the whole of the pure read
     *  tranger2_read_user_flag(): a (key, __t__) with no md2 file is the
     *  caller's, and get_topic_wr_fd() would CREATE the file on a master.
     *  None of the three criticals below exits: they return before writing.
     */
    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    char file_id[NAME_MAX];
    if(!get_file_id(
        file_id,
        sizeof(file_id),
        tranger,
        topic,
        (system_flag & sf_t_ms)? __t__/1000:__t__
    )) {
        // Error already logged
        return -1;
    }
    char filename[NAME_MAX*2];
    snprintf(filename, sizeof(filename), "%s.md2", file_id);

    /*
     *  A file this process holds open is there: only the first row asked of
     *  a file pays the path and its stat() (each ack of a queue paid them).
     */
    int md2_fd = (int)json_integer_value(
        json_object_get(
            json_object_get(
                json_object_get(topic, "wr_fd_files"),
                key
            ),
            filename
        )
    );
    if(md2_fd <= 0) {
        char full_path[PATH_MAX];
        if(!build_path(full_path, sizeof(full_path),
                json_string_value(json_object_get(topic, "directory")), "keys", key, filename, NULL)) {
            return -1;  // Error already logged
        }
        if(!is_regular_file(full_path)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Record metadata file not found",
                "topic",        "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                "__t__",        "%lu", (unsigned long)__t__,
                "path",         "%s", full_path,
                NULL
            );
            return -1;
        }

        md2_fd = get_topic_wr_fd(gobj, tranger, topic, key, FALSE, file_id, FALSE);
        if(md2_fd < 0) {
            // Error already logged
            return -1;
        }
    }

    off_t offset = (off_t) ((i_rowid-1) * sizeof(md2_record_t));
    *p_offset = offset;

    ssize_t ln = pread( // read direct md
        md2_fd,
        md_record,
        sizeof(md2_record_t),
        offset
    );
    if(ln < 0) {
        gobj_log_critical(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record metadata, read FAILED",
            "topic",        "%s", tranger2_topic_name(topic),
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            "offset",       "%lu", (unsigned long)offset,
            "md2_fd",       "%d", (int)md2_fd,
            NULL
        );
        return -1;
    }
    if(ln != (ssize_t)sizeof(md2_record_t)) {
        /*
         *  A short read returns a count and leaves errno as it was
         */
        gobj_log_critical(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record metadata, short read",
            "topic",        "%s", tranger2_topic_name(topic),
            "offset",       "%lu", (unsigned long)offset,
            "md2_fd",       "%d", (int)md2_fd,
            "read",         "%ld", (long)ln,
            "expected",     "%ld", (long)sizeof(md2_record_t),
            NULL
        );
        return -1;
    }

    md_record->__t__ = ntohll(md_record->__t__);
    md_record->__tm__ = ntohll(md_record->__tm__);
    md_record->__offset__ = ntohll(md_record->__offset__);
    md_record->__size__ = ntohll(md_record->__size__);

    if(get_time_t(md_record) != __t__) {
        gobj_log_critical(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "__t__ not match, topic_idx.md corrupted",
            "topic",        "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "t1",           "%lu", (unsigned long)get_time_t(md_record),
            "t2",           "%lu", (unsigned long)__t__,
            NULL
        );
        return -1;
    }

    return md2_fd;
}

/***************************************************************************
    Re-Write new record metadata to file
    This function works directly in disk,
        WARNING cache segments in memory are not used or updated
 ***************************************************************************/
PRIVATE int rewrite_md_to_file(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    int md2_fd,
    off_t offset_,
    md2_record_t *md_record
)
{
    off_t offset = lseek(md2_fd, offset_, SEEK_SET);
    if(offset != offset_) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED) | LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "lseek() failed, topic_idx.md corrupted",
            "topic",        "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "offset",       "%lu", (unsigned long)offset,
            "offset_",      "%lu", (unsigned long)md_record->__offset__,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------*
     *  re-write md2 in big endian
     *--------------------------------------------*/
    md2_record_t big_endian;
    big_endian.__t__ = htonll(md_record->__t__);
    big_endian.__tm__ = htonll(md_record->__tm__);
    big_endian.__offset__ = htonll(md_record->__offset__);
    big_endian.__size__ = htonll(md_record->__size__);

    md_write_gen++;
    ssize_t ln = write( // write md
        md2_fd,
        &big_endian,
        sizeof(md2_record_t)
    );
    if(ln < 0) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot re-write record metadata, write FAILED",
            "topic",        "%s", tranger2_topic_name(topic),
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    if(ln != (ssize_t)sizeof(md2_record_t)) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot re-write record metadata, short write: the file size limit or the disk is full",
            "topic",        "%s", tranger2_topic_name(topic),
            "written",      "%ld", (long)ln,
            "expected",     "%ld", (long)sizeof(md2_record_t),
            NULL
        );
        return -1;
    }

    /*
     *  Update cache
     */
    // NO! This function is to low-level management of records as queues

    return 0;
}

/***************************************************************************
    Write record user flag
    This function works directly in disk, segments in memory not used or updated
 ***************************************************************************/
PUBLIC int tranger2_write_user_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t rowid,         // Must be real rowid in the file, not in topic global rowid
    uint16_t user_flag
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*
     *  A rewrite of a md2 row in place is a write: on a replica (or a
     *  master that lost its lock) the fd is read-only, and the failed
     *  write was a CRITICAL up to 7.25.4 -- an exit(0) with the default
     *  on_critical_error.
     */
    if(!tranger_is_master(gobj, tranger)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can write",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot open topic",
            "topic",        "%s", topic_name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    if(system_flag & sf_rowid_key) {
        key = "__rowid__";
    }

    off_t offset;
    md2_record_t md_record;
    int md_fd = get_md_record_for_wr(
        gobj,
        tranger,
        topic,
        key,
        __t__,
        rowid,
        &md_record,
        &offset
    );
    if(md_fd < 0) {
        // Error already logged
        return -1;
    }

    set_user_flag(&md_record, user_flag);

    if(rewrite_md_to_file(
        gobj,
        tranger,
        topic,
        key,
        md_fd,
        offset,
        &md_record
    )<0) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
    Write record user flag using mask
    This function works directly in disk, segments in memory not used or updated
 ***************************************************************************/
PUBLIC int tranger2_set_user_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t i_rowid,         // Must be real rowid in the file, not in topic global rowid
    uint16_t mask,
    BOOL set
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*
     *  A rewrite of a md2 row in place is a write: on a replica (or a
     *  master that lost its lock) the fd is read-only, and the failed
     *  write was a CRITICAL up to 7.25.4 -- an exit(0) with the default
     *  on_critical_error.
     */
    if(!tranger_is_master(gobj, tranger)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can write",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot open topic",
            "topic",        "%s", topic_name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    if(system_flag & sf_rowid_key) {
        key = "__rowid__";
    }

    off_t offset;
    md2_record_t md_record;
    int md_fd = get_md_record_for_wr(
        gobj,
        tranger,
        topic,
        key,
        __t__,
        i_rowid,
        &md_record,
        &offset
    );
    if(md_fd < 0) {
        // Error already logged
        return -1;
    }

    uint16_t user_flag = get_user_flag(&md_record);
    if(set) {
        /*
         *  Set
         */
        user_flag |= mask;

    } else {
        /*
         *  Reset
         */
        user_flag  &= ~mask;
    }
    set_user_flag(&md_record, user_flag);

    if(rewrite_md_to_file(
        gobj,
        tranger,
        topic,
        key,
        md_fd,
        offset,
        &md_record
    )<0) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
    Set/reset writable system flag bits using a mask.
    Only sf_immutable_record is writable through this API; any other bit
    is refused so a caller cannot flip key-type / ms / tombstone / loading
    bits. This function works directly in disk, segments in memory not used
    or updated.
 ***************************************************************************/
PUBLIC int tranger2_set_system_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t i_rowid,       // Must be real rowid in the file, not in topic global rowid
    uint16_t mask,
    BOOL set
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*
     *  A rewrite of a md2 row in place is a write: on a replica (or a
     *  master that lost its lock) the fd is read-only, and the failed
     *  write was a CRITICAL up to 7.25.4 -- an exit(0) with the default
     *  on_critical_error.
     */
    if(!tranger_is_master(gobj, tranger)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can write",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    /*
     *  Gate: only the immutable-record bit may be written through this API.
     */
    if(mask & ~(uint16_t)sf_immutable_record) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot set system_flag: bit not writable",
            "topic_name",   "%s", topic_name,
            "mask",         "%d", (int)mask,
            NULL
        );
        return -1;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot open topic",
            "topic",        "%s", topic_name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    system_flag2_t topic_flag = json_integer_value(json_object_get(topic, "system_flag"));
    if(topic_flag & sf_rowid_key) {
        key = "__rowid__";
    }

    off_t offset;
    md2_record_t md_record;
    int md_fd = get_md_record_for_wr(
        gobj,
        tranger,
        topic,
        key,
        __t__,
        i_rowid,
        &md_record,
        &offset
    );
    if(md_fd < 0) {
        // Error already logged
        return -1;
    }

    uint16_t system_flag = get_system_flag(&md_record);
    if(set) {
        system_flag |= mask;
    } else {
        system_flag &= ~mask;
    }
    set_system_flag(&md_record, system_flag);

    if(rewrite_md_to_file(
        gobj,
        tranger,
        topic,
        key,
        md_fd,
        offset,
        &md_record
    )<0) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
    Delete a single instance (one row of the per-key .md2 index).
    Mutates the .md2 row in place: OR `sf_deleted_instance` into
    the system_flag bits. Read paths (iterator history, iterator
    pages, rt_by_disk follower) skip rows with the bit set.

    If zero_payload, also overwrites the matching __size__ bytes
    at __offset__ in `data/<mask>.json` with zeros (sensitive-data
    wipe). Opt-in: after the wipe the .json file is no longer a
    parseable concatenation — only the .md2 index makes sense of it.

    Irrecoverable. Master-only. Segments in memory and topic_cache
    are not updated (see header doc).
 ***************************************************************************/
PUBLIC int tranger2_delete_instance(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t __t__,
    uint64_t rowid,
    BOOL zero_payload
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    BOOL master = tranger_is_master(gobj, tranger);

    if(!master) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only master can delete",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot open topic",
            "topic",        "%s", topic_name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    system_flag2_t topic_flag = json_integer_value(json_object_get(topic, "system_flag"));
    if(topic_flag & sf_rowid_key) {
        key = "__rowid__";
    }

    /*----------------------------------------*
     *  Defense-in-depth: `key` is forwarded as
     *  a single keys/<key>/ path component to
     *  get_md_record_for_wr / get_topic_wr_fd
     *  (which mkrdir on master). Reject path
     *  metacharacters here too, with the SAME
     *  predicate as the append/delete boundary,
     *  so a future direct caller passing an
     *  unvalidated key cannot escape keys/. The
     *  sf_rowid_key value ("__rowid__") passes.
     *----------------------------------------*/
    if(empty_string(key) ||
       strchr(key, '/') != NULL ||
       key[0] == '.') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid key (path metacharacters not allowed)",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *  Load the md row, OR the tombstone bit
     *----------------------------------------*/
    off_t offset;
    md2_record_t md_record;
    int md_fd = get_md_record_for_wr(
        gobj,
        tranger,
        topic,
        key,
        __t__,
        rowid,
        &md_record,
        &offset
    );
    if(md_fd < 0) {
        // Error already logged
        return -1;
    }

    /*
     *  Capture payload locator BEFORE we touch the md row (we need
     *  __offset__/__size__ for the optional wipe below).
     */
    uint64_t payload_offset = md_record.__offset__;
    uint64_t payload_size   = md_record.__size__;

    uint16_t system_flag = get_system_flag(&md_record);
    if(system_flag & sf_immutable_record) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete instance: immutable record",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    if(system_flag & sf_deleted_instance) {
        // Already dead. Nothing to do, but not an error.
        return 0;
    }
    system_flag |= sf_deleted_instance;
    set_system_flag(&md_record, system_flag);

    if(rewrite_md_to_file(
        gobj,
        tranger,
        topic,
        key,
        md_fd,
        offset,
        &md_record
    )<0) {
        // Error already logged
        return -1;
    }

    /*----------------------------------------*
     *  Optional payload wipe
     *----------------------------------------*/
    if(zero_payload && payload_size > 0) {
        char file_id[NAME_MAX];
        if(!get_file_id(
            file_id,
            sizeof(file_id),
            tranger,
            topic,
            (topic_flag & sf_t_ms)? __t__/1000:__t__
        )) {
            // Error already logged
            return -1;
        }
        int data_fd = get_topic_wr_fd(gobj, tranger, topic, key, TRUE, file_id, FALSE);
        if(data_fd < 0) {
            // Error already logged
            return -1;
        }

        /*
         *  Bound the wipe to within the data file before zeroing. payload_offset/
         *  payload_size come straight off the on-disk md row; a forged/corrupt
         *  header would otherwise drive a zeroing write across an arbitrary span
         *  of the data file (cross-record overwrite / data-destruction). Same
         *  offset+size-vs-filesize validation as read_record_content. Order
         *  matters: check offset <= filesize first so the subtraction can't wrap.
         */
        struct stat data_st;
        if(fstat(data_fd, &data_st) < 0) {
            gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED) | LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "fstat() on data file FAILED",
                "topic",        "%s", topic_name,
                "key",          "%s", key,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return -1;
        }
        if(payload_offset > (uint64_t)data_st.st_size ||
                payload_size > (uint64_t)data_st.st_size - payload_offset) {
            gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED) | LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Bad on-disk record: __offset__/__size__ out of range; refusing payload wipe",
                "topic",        "%s", topic_name,
                "key",          "%s", key,
                "offset",       "%lu", (unsigned long)payload_offset,
                "size",         "%lu", (unsigned long)payload_size,
                "filesize",     "%lu", (unsigned long)data_st.st_size,
                NULL
            );
            return -1;
        }

        off_t off_ = lseek(data_fd, (off_t)payload_offset, SEEK_SET);
        if(off_ != (off_t)payload_offset) {
            gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED) | LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "lseek() on data file FAILED",
                "topic",        "%s", topic_name,
                "key",          "%s", key,
                "offset",       "%lu", (unsigned long)payload_offset,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return -1;
        }

        char buf[4096];
        memset(buf, 0, sizeof(buf));
        uint64_t remaining = payload_size;
        while(remaining > 0) {
            size_t chunk = (remaining > sizeof(buf))? sizeof(buf) : (size_t)remaining;
            ssize_t wrote = write(data_fd, buf, chunk);
            if(wrote < 0) {
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED) | LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "write() zero payload FAILED",
                    "topic",        "%s", topic_name,
                    "key",          "%s", key,
                    "remaining",    "%lu", (unsigned long)remaining,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
                return -1;
            }
            if(wrote != (ssize_t)chunk) {
                /*
                 *  A short write returns a count and leaves errno as it was
                 */
                gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED) | LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot zero the payload, short write: the file size limit or the disk is full",
                    "topic",        "%s", topic_name,
                    "key",          "%s", key,
                    "remaining",    "%lu", (unsigned long)remaining,
                    "written",      "%ld", (long)wrote,
                    "expected",     "%ld", (long)chunk,
                    NULL
                );
                return -1;
            }
            remaining -= chunk;
        }
    }

    return 0;
}

/***************************************************************************
    Read record user flag
    This function works directly in disk, segments in memory not used or updated
 ***************************************************************************/
PUBLIC uint16_t tranger2_read_user_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t rowid          // Must be real rowid in the file, not in topic global rowid
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot open topic",
            "topic",        "%s", topic_name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return 0;
    }

    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    if(system_flag & sf_rowid_key) {
        key = "__rowid__";
    }

    off_t offset;
    md2_record_t md_record;
    int md_fd = get_md_record_for_wr(
        gobj,
        tranger,
        topic,
        key,
        __t__,
        rowid,
        &md_record,
        &offset
    );
    if(md_fd < 0) {
        // Error already logged
        return -1;
    }
    uint16_t user_flag = get_user_flag(&md_record);
    return user_flag;
}

/***************************************************************************
 *  Open realtime by mem
 ***************************************************************************/
PUBLIC json_t *tranger2_open_rt_mem(
    json_t *tranger,
    const char *topic_name,
    const char *key,        // if empty receives all keys, else only this key
    json_t *match_cond,     // owned
    tranger2_load_record_callback_t load_record_callback,   // called on append new record on mem
    const char *id,         // list id, optional
    const char *creator,
    json_t *extra           // owned, user data, this json will be added to the return iterator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!match_cond) {
        match_cond = json_object();
    }
    if(!key) {
        key="";
    }
    if(!creator) {
        creator="";
    }

    /*
     *  Here the topic is opened if it's not opened
     */
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_open_rt_mem: what topic?",
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    if(!load_record_callback) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_open_rt_mem: what load_record_callback?",
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    if(read_time_bounds_of_match_cond(gobj, topic, match_cond) < 0) {
        // Error already logged
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    json_t *mem = json_object();
    char id_[64];
    if(empty_string(id)) {
        snprintf(id_, sizeof(id_), "%"PRIu64, (uint64_t )(size_t)mem);
        id = id_;
    }

    if(tranger2_get_rt_mem_by_id(tranger, topic_name, id, creator)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_open_rt_mem(): Mem already exists",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "id",           "%s", id,
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(mem)
        JSON_DECREF(extra)
        return NULL;
    }

    json_object_update_new(mem, json_pack("{s:s, s:s, s:s, s:s, s:o, s:I}",
        "id", id,
        "creator", creator,
        "topic_name", topic_name,
        "key", key,
        "match_cond", match_cond,
        "load_record_callback", (json_int_t)(uintptr_t)load_record_callback
    ));
    json_object_set_new(mem, "list_type", json_string("rt_mem"));
    json_object_update_missing_new(mem, extra);

    /*
     *  A KEYLESS feed receives every key of the topic — unless its match_cond
     *  carries an `rkey`, which narrows it to the keys that match. A malformed
     *  rkey refuses the open: degrading it to "every key" would push the client
     *  exactly the records it asked not to receive.
     */
    if(rkey_arm(gobj, mem, key, json_object_get(mem, "match_cond"))<0) {
        JSON_DECREF(mem)    // Error already logged
        return NULL;
    }

    /*
     *  Add the mem to the topic
     */
    json_array_append_new(
        kw_get_dict_value(gobj, topic, "lists", 0, KW_REQUIRED),
        mem
    );

    if(gobj_global_trace_level() & TRACE_FS) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_YEV_LOOP,
            "msg",              "%s", "open rt mem",
            "msg2",             "%s", "📝🔷 open rt mem",
            "topic_name",       "%s", topic_name,
            "key",              "%s", key,
            "rt_id",            "%s", id?id:"",
            "creator",          "%s", creator?creator:"",
            "p",                "%p", mem,
            NULL
        );
    }

    return mem;
}

/***************************************************************************
 *  Close realtime list
 ***************************************************************************/
PUBLIC int tranger2_close_rt_mem(
    json_t *tranger,
    json_t *mem
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!mem) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_rt_mem(): mem NULL",
            NULL
        );
        return -1;
    }

    const char *id = kw_get_str(gobj, mem, "id", "", 0);
    const char *topic_name = kw_get_str(gobj, mem, "topic_name", "", KW_REQUIRED);

    if(gobj_global_trace_level() & TRACE_FS) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_YEV_LOOP,
            "msg",              "%s", "open rt mem",
            "msg2",             "%s", "📝🔶 close rt mem",
            "topic_name",       "%s", topic_name,
            "id",               "%s", id,
            "p",                "%p", mem,
            NULL
        );
    }

    json_t *topic = kw_get_subdict_value(gobj, tranger, "topics", topic_name, 0, KW_REQUIRED);

    json_t *lists = kw_get_dict_value(gobj, topic, "lists", 0, KW_REQUIRED);
    if(!lists) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_rt_mem(): lists not found",
            NULL
        );
        return -1;
    }

    rkey_disarm(mem);   /*  its compiled rkey dies with it  */

    int idx = json_array_find_idx(lists, mem);
    if(idx >=0 && idx < json_array_size(lists)) {
        json_object_set_new(mem, "list_closed", json_true()); // for a batch that holds it
        feed_close_gen++;
        json_array_remove(
            lists,
            idx
        );
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_rt_mem(): list not found",
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Get realtime list by his id
 ***************************************************************************/
PUBLIC json_t *tranger2_get_rt_mem_by_id(
    json_t *tranger,
    const char *topic_name,
    const char *id,  // rt_id
    const char *creator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(empty_string(id)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_get_rt_mem_by_id: what id?",
            NULL
        );
        return 0;
    }
    if(!creator) {
        creator = "";
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(topic) {
        json_t *lists = kw_get_list(gobj, topic, "lists", 0, KW_REQUIRED);
        int idx; json_t *list;
        json_array_foreach(lists, idx, list) {
            const char *rt_id = kw_get_str(gobj, list, "id", "", 0);
            if(strcmp(id, rt_id)==0) {
                const char *creator_ = json_string_value(
                    json_object_get(list, "creator")
                );
                if(empty_string(creator) && empty_string(creator_)) {
                    return list;
                }
                if(strcmp(creator, creator_)==0) {
                    return list;
                } else {
                    continue;
                }
            }
        }
    }

    // Be silence, check at top.
    return 0;
}

/***************************************************************************
 *  Open realtime by disk,
 *  valid when the yuno is the master writing or not-master reading,
 *  realtime messages from events of disk
 *  WARNING could arrives the last message
 *      or an middle message (by example, a deleted message or md changed)
 ***************************************************************************/
PUBLIC json_t *tranger2_open_rt_disk(
    json_t *tranger,
    const char *topic_name,
    const char *key,        // if empty receives all keys, else only this key
    json_t *match_cond,     // owned
    tranger2_load_record_callback_t load_record_callback,   // called on append new record on disk
    const char *id,         // disk id, REQUIRED: the name of disks/<id>/ (empty is refused)
    const char *creator,
    json_t *extra           // owned, user data, this json will be added to the return iterator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!match_cond) {
        match_cond = json_object();
    }
    if(!key) {
        key="";
    }
    if(!creator) {
        creator="";
    }

    /*
     *  Here the topic is opened if it's not opened
     */
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "what topic?",
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    if(!load_record_callback) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "what load_record_callback?",
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    if(read_time_bounds_of_match_cond(gobj, topic, match_cond) < 0) {
        // Error already logged
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    /*
     *  The id may come from a peer (C_TRANGER's open-rt / open-list): an
     *  empty one is refused like any other bad id, with a warning.
     */
    if(!rt_id_is_confined(gobj, topic, id, __FUNCTION__)) {
        // Error already logged
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    BOOL protocol_unknown = FALSE;
    if(!json_is_true(json_object_get(tranger, "master"))) {
        protocol_unknown = !check_master_delete_protocol(gobj, topic, id);  // an error is logged
    }

    json_t *disk = json_object();
    if(protocol_unknown) {
        json_object_set_new(disk, "master_protocol_unknown", json_true());
    }

    /*
     *  The directory `disks/<id>/` is keyed by the id ALONE, and an open
     *  rmrdir()s it before creating it: a second feed with the id of a live
     *  one, under another creator, took its directory over, and its close
     *  removed it -- the first feed (a treedb's, on a replica) stopped
     *  receiving for good, without a log. One id, one feed, whoever opens it.
     *  The same creator opening it twice is the same refusal, and the same
     *  warning: the id may come from a peer in both cases.
     *
     *  This list is this tranger's: the feed of ANOTHER tranger (another
     *  process that follows the store, or another tranger of this one) is
     *  not in it, and is refused below, by the lock of its directory
     *  (claim_rt_disk_directory()).
     */
    json_t *disks_ = kw_get_list(gobj, topic, "disks", 0, KW_REQUIRED);
    int idx_; json_t *disk_;
    json_array_foreach(disks_, idx_, disk_) {
        if(strcmp(kw_get_str(gobj, disk_, "id", "", 0), id)==0) {
            BOOL same_creator = strcmp(kw_get_str(gobj, disk_, "creator", "", 0), creator)==0;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", same_creator?
                    "rt disk id already in use by the same creator, refused" :
                    "rt disk id already in use by another creator, refused",
                "topic_name",   "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                "id",           "%s", id,
                "creator",      "%s", creator,
                "owner",        "%s", kw_get_str(gobj, disk_, "creator", "", 0),
                NULL
            );
            gobj_log_set_last_message("rt disk id '%s' already in use", id);
            JSON_DECREF(match_cond)
            JSON_DECREF(disk)
            JSON_DECREF(extra)
            return NULL;
        }
    }

    json_object_update_new(disk, json_pack("{s:s, s:s, s:s, s:s, s:o, s:I}",
        "id", id,
        "creator", creator,
        "topic_name", topic_name,
        "key", key,
        "match_cond", match_cond,
        "load_record_callback", (json_int_t)(uintptr_t)load_record_callback
    ));
    json_object_update_missing_new(disk, extra);
    json_object_set_new(disk, "list_type", json_string("rt_disk"));

    /*
     *  Same contract as rt_mem: keyless + rkey = only the keys that match it.
     */
    if(rkey_arm(gobj, disk, key, json_object_get(disk, "match_cond"))<0) {
        JSON_DECREF(disk)   // Error already logged
        return NULL;
    }

    /*
     *  The directory of the feed, made here and kept under its lock while
     *  the feed lives. Without a loop there is no directory (nothing
     *  watches it), and nothing to take.
     */
    if(kw_get_int(gobj, tranger, "yev_loop", 0, KW_REQUIRED)) {
        int owner_fd = claim_rt_disk_directory(gobj, tranger, topic, key, id, creator);
        if(owner_fd < 0) {
            // Error already logged
            rkey_disarm(disk);
            JSON_DECREF(disk)
            return NULL;
        }
        json_object_set_new(disk, "owner_fd", json_integer(owner_fd));
    }

    /*
     *  Add the list to the topic
     */
    json_array_append_new(
        kw_get_dict_value(gobj, topic, "disks", 0, KW_REQUIRED),
        disk
    );

    if(gobj_global_trace_level() & TRACE_FS) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_YEV_LOOP,
            "msg",              "%s", "open rt disk",
            "msg2",             "%s", "💽🔷 open rt disk",
            "topic_name",       "%s", topic_name,
            "key",              "%s", key,
            "rt_id",            "%s", id?id:"",
            "creator",          "%s", creator?creator:"",
            "p",                "%p", disk,
            NULL
        );
    }

    /*
     *  Create in disk the realtime disk directory and monitor
     */
    yev_loop_h yev_loop = (yev_loop_h)kw_get_int(gobj, tranger, "yev_loop", 0, KW_REQUIRED);
    if(yev_loop) {
        // Master can operate as a non-master and operate through the disk (NOT SENSE, only to test)
        // BOOL master = json_boolean_value(json_object_get(tranger, "master"));
        if(1) {
            // (2) MONITOR (C) (MI)r /disks/rt_id/
            // The directory was made above (claim_rt_disk_directory())
            // log FS inside this function

            fs_event_t *fs_event_client = monitor_rt_disk_by_client(
                gobj,
                yev_loop,
                tranger,
                topic,
                key,
                id
            );
            kw_set_dict_value(
                gobj,
                disk,
                "fs_event_client",
                json_integer((json_int_t)(uintptr_t)fs_event_client)
            );
            if(fs_event_client) {
                start_feed_delete_seq(topic, disk);
            }
        }
    }

    return disk;
}

/***************************************************************************
 *  Close realtime disk
 ***************************************************************************/
/***************************************************************************
 *  CLIENT: the directory of a feed closed, `disks/<rt_id>/`, renamed away
 *  and then removed. The master goes on linking into it until it hears
 *  that it went: removed where it is, a key directory the master made in
 *  between made the removal fail (*"Directory not empty"*), the directory
 *  stayed, and the master went on feeding it for ever (up to 7.25.21; seen
 *  at 3000 records/s). Renamed, the master cannot reach it -- its links
 *  name the old path --, and it hears the rename as the delete
 *  (FS_FLAG_MOVED_AS_DELETED). `.closing.<pid>-<start>.<seq>`: a leading
 *  dot is no rt id (rt_id_is_confined()), and the master removes at its
 *  next open the ones of a process that is gone. <start> is when the
 *  process started (process_start_time()): a pid reused by another process
 *  is not the one that left it (up to 7.25.21 the name had the pid alone,
 *  and a leftover stayed while an unrelated process held that pid).
 ***************************************************************************/
PRIVATE unsigned long long process_start_time(pid_t pid)
{
    char path[PATH_MAX];
    char bf[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return 0;   // gone, or no /proc: unknown
    }
    ssize_t n = read(fd, bf, sizeof(bf) - 1);
    close(fd);
    if(n <= 0) {
        return 0;
    }
    bf[n] = 0;
    const char *p = strrchr(bf, ')');  // the name may hold spaces and parens
    unsigned long long start = 0;
    if(!p || sscanf(p + 1,
            " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu",
            &start) != 1) {
        return 0;
    }
    return start;   // field 22: clock ticks since boot
}

/***************************************************************************
 *  process_start_time() of this process. It does not change while the
 *  process lives, and a delete of a key asked for it every time (a read of
 *  /proc/self/stat, ~5 us of a delete, performance/c/README.md 7.27.7):
 *  read once per process, by pid, so a child after a fork() reads its own.
 *  An unknown start (0) is asked again the next time, as it was.
 ***************************************************************************/
PRIVATE unsigned long long own_process_start_time(void)
{
    static pid_t known_pid = 0;
    static unsigned long long known_start = 0;

    pid_t pid = getpid();
    if(pid != known_pid || known_start == 0) {
        known_start = process_start_time(pid);
        known_pid = pid;
    }
    return known_start;
}

/***************************************************************************
 *  The path of a directory of feed renamed away, new at each call
 ***************************************************************************/
PRIVATE int build_closing_path(char *closing_path, size_t size, const char *topic_directory)
{
    static unsigned closing_seq = 0;
    char closing_name[NAME_MAX];
    snprintf(closing_name, sizeof(closing_name), ".closing.%d-%llu.%u",
        (int)getpid(), own_process_start_time(), ++closing_seq
    );
    if(!build_path(closing_path, size, topic_directory, "disks", closing_name, NULL)) {
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  Remove a directory of feed renamed away. A link the master was making
 *  when the rename came may land in it: rmrdir() walks a directory filled
 *  meanwhile once more, and logs only when that fails too (up to 7.25.21
 *  the first failure was an ERROR even when the retry removed it)
 ***************************************************************************/
PRIVATE void remove_closing_directory(hgobj gobj, const char *closing_path)
{
    if(rmrdir(closing_path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove the directory of a closed rt_disk feed: the master removes it at its next open",
            "path",         "%s", closing_path,
            NULL
        );
    }
}

PRIVATE void remove_rt_disk_directory(
    hgobj gobj,
    const char *topic_directory,
    const char *rt_id
)
{
    char full_path[PATH_MAX];
    char closing_path[PATH_MAX];
    /*
     *  A cut path is disks/ itself: up to 7.29.3 its rename() failed and
     *  the rmrdir() of the fallback removed every feed of the topic
     */
    if(!build_path(full_path, sizeof(full_path), topic_directory, "disks", rt_id, NULL)) {
        return;     // Error already logged
    }
    if(build_closing_path(closing_path, sizeof(closing_path), topic_directory) < 0) {
        return;     // Error already logged
    }

    if(gobj_global_trace_level() & TRACE_FS) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_YEV_LOOP,
            "msg",              "%s", "CLIENT: (D) /disks/rt_id/",
            "msg2",             "%s", "👓🔶 CLIENT: (D) /disks/rt_id/",
            "action",           "%s", "rename() and rmrdir()",
            "full_path",        "%s", full_path,
            "closing_path",     "%s", closing_path,
            NULL
        );
    }

    if(rename(full_path, closing_path) < 0) {
        if(errno == ENOENT) {
            return; // nothing to remove
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot rename the directory of a closed rt_disk feed: removed where it is",
            "path",         "%s", full_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        rmrdir(full_path);  // a failure is logged by rmrdir
        return;
    }

    remove_closing_directory(gobj, closing_path);
}

PUBLIC int tranger2_close_rt_disk(
    json_t *tranger,
    json_t *disk
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!disk) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_rt_disk(): disk NULL",
            NULL
        );
        return -1;
    }

    const char *id = kw_get_str(gobj, disk, "id", "", 0);
    const char *topic_name = kw_get_str(gobj, disk, "topic_name", "", KW_REQUIRED);

    if(gobj_global_trace_level() & TRACE_FS) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_YEV_LOOP,
            "msg",              "%s", "open rt mem",
            "msg2",             "%s", "💽🔶 close rt disk",
            "topic_name",       "%s", topic_name,
            "id",               "%s", id,
            "p",                "%p", disk,
            NULL
        );
    }

    rkey_disarm(disk);  /*  its compiled rkey dies with it  */

    json_t *topic = kw_get_subdict_value(gobj, tranger, "topics", topic_name, 0, KW_REQUIRED);

    yev_loop_h yev_loop = (yev_loop_h)kw_get_int(gobj, tranger, "yev_loop", 0, KW_REQUIRED);
    if(yev_loop) {
        // MONITOR Client Unwatching (MI) topic /disks/rt_id/
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_debug(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_YEV_LOOP,
                "msg",              "%s", "CLIENT: Unwatching (MI) topic /disks/rt_id/",
                "msg2",             "%s", "👓🔶 CLIENT: Unwatching (MI) topic /disks/rt_id/",
                "action",           "%s", "fs_stop_watcher_event()",
                NULL
            );
        }

        fs_event_t *fs_event_client = (fs_event_t *)kw_get_int(
            gobj, disk, "fs_event_client", 0, KW_REQUIRED
        );
        if(fs_event_client) {
            fs_stop_watcher_event(fs_event_client);
        }

        // MONITOR (D) /disks/rt_id/
        const char *directory = kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED);
        remove_rt_disk_directory(gobj, directory, kw_get_str(gobj, disk, "id", "", KW_REQUIRED));
    }

    /*
     *  The lock of the directory, given back AFTER the directory left its
     *  name: released before, another follower could take the directory
     *  this close is about to remove.
     */
    json_t *jn_owner_fd = json_object_get(disk, "owner_fd");
    if(jn_owner_fd) {
        close((int)json_integer_value(jn_owner_fd));
        json_object_del(disk, "owner_fd");
    }

    json_t *disks = kw_get_dict_value(gobj, topic, "disks", 0, KW_REQUIRED);
    if(!disks) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_rt_disk(): disks not found",
            NULL
        );
        return -1;
    }

    int idx = json_array_find_idx(disks, disk);
    if(idx >=0 && idx < json_array_size(disks)) {
        json_object_set_new(disk, "list_closed", json_true()); // for a batch that holds it
        feed_close_gen++;
        json_array_remove(
            disks,
            idx
        );
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_rt_disk(): disk not found",
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Get realtime disk by his id
 ***************************************************************************/
PUBLIC json_t *tranger2_get_rt_disk_by_id(
    json_t *tranger,
    const char *topic_name,
    const char *id,  // rt_id
    const char *creator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(empty_string(id)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_get_rt_disk_by_id: what id?",
            NULL
        );
        return 0;
    }
    if(!creator) {
        creator = "";
    }
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(topic) {
        json_t *disks = kw_get_list(gobj, topic, "disks", 0, KW_REQUIRED);
        int idx; json_t *disk;
        json_array_foreach(disks, idx, disk) {
            const char *rt_id = kw_get_str(gobj, disk, "id", "", 0);
            if(strcmp(id, rt_id)==0) {
                const char *creator_ = json_string_value(
                    json_object_get(disk, "creator")
                );
                if(empty_string(creator) && empty_string(creator_)) {
                    return disk;
                }
                if(strcmp(creator, creator_)==0) {
                    return disk;
                } else {
                    continue;
                }
            }
        }
    }

    // Be silence, check at top.
    return 0;
}

/***************************************************************************
 *  Register a key-delete callback on a rt_mem / rt_disk / iterator
 *  handle. See typedef tranger2_key_deleted_callback_t in the header.
 *
 *  Stored on the handle as two int slots so it survives across
 *  master/follower processes when the handle is serialized.
 ***************************************************************************/
PUBLIC int tranger2_set_rt_key_deleted_callback(
    json_t *list,
    tranger2_key_deleted_callback_t cb,
    void *user_data
)
{
    if(!list) {
        return -1;
    }
    json_object_set_new(list,
        "key_deleted_callback",
        json_integer((json_int_t)(uintptr_t)cb));
    json_object_set_new(list,
        "key_deleted_user_data",
        json_integer((json_int_t)(uintptr_t)user_data));
    return 0;
}

/***************************************************************************
 *  MASTER: find realtime disks of clients
 ***************************************************************************/
PRIVATE BOOL find_rt_disk_cb(
    hgobj gobj,
    void *user_data,
    wd_found_type type,     // type found
    char *full_path,        // directory+filename found
    const char *directory,  // directory of found filename
    char *filename,         // dname[255]
    int level,              // level of tree where file found
    wd_option opt           // option parameter
)
{
    char full_path2[PATH_MAX];
    // Copy the full path to use later, this will be destroyed
    snprintf(full_path2, sizeof(full_path2), "%s", full_path);

    json_t *tranger = user_data;
    char *rt_id = pop_last_segment(full_path);
    char *disks = pop_last_segment(full_path);
    char *topic_name = pop_last_segment(full_path);

    if(strcmp(disks, "disks")!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Bad path master 0 /disks/rt_id/",
            "directory",    "%s", directory,
            "filename",     "%s", filename,
            NULL
        );
        return TRUE; // continue
    }

    if(strncmp(rt_id, ".stale_signal.", 14) == 0) {
        /*
         *  An old delete signal moved out of a feed whose removal failed
         *  (sweep_left_delete_signals()): nobody hears it here
         */
        if(rmdir(full_path2) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot remove an old delete signal moved out of a feed",
                "path",         "%s", full_path2,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        return TRUE; // continue
    }

    if(rt_id[0] == '.') {
        /*
         *  A feed being removed (remove_rt_disk_directory()): not fed. The
         *  one of a process that is gone (it died while removing it) is
         *  removed here: nobody else is removing it
         */
        unsigned closing_pid = 0;
        unsigned long long closing_start = 0;
        int n = sscanf(rt_id, ".closing.%u-%llu.", &closing_pid, &closing_start);
        if(n >= 1 && closing_pid > 0) {
            BOOL gone = (kill((pid_t)closing_pid, 0) < 0 && errno == ESRCH)? TRUE : FALSE;
            if(!gone && n == 2 && closing_start != 0) {
                unsigned long long now_start = process_start_time((pid_t)closing_pid);
                if(now_start != 0 && now_start != closing_start) {
                    gone = TRUE;    // its pid reused by another process
                }
            }
            if(gone) {
                rmrdir(full_path2);     // a failure is logged by rmrdir
            }
        }
        return TRUE; // continue
    }

    if(tranger2_get_rt_mem_by_id(tranger, topic_name, rt_id, "")) {
        /*
         *  Already fed: a rescan after lost events (rescan_rt_disks_by_master)
         *  meets the directories it knows too
         */
        return TRUE; // continue
    }

    /*
     *  A delete signal the master made and did not remove (it died in
     *  between, or the rmdir() failed) is removed now, before anything of
     *  this topic is written
     */
    sweep_left_delete_signals(
        gobj,
        json_object_get(json_object_get(tranger, "topics"), topic_name),
        full_path2
    );

    json_t *rt = tranger2_open_rt_mem(
        tranger,
        topic_name,
        "",         // key, if empty receives all keys, else only this key
        json_pack("{s:b}",  // match_cond, all records, only_md
            "only_md", 1
        ),
        master_to_update_client_load_record_callback,   // called on append new record
        rt_id,
        "", // creator
        NULL
    );

    json_object_set_new(rt, "disk_path", json_string(full_path2));
    json_object_set_new(rt, "master_to_update_client", json_true());

    return TRUE; // to continue
}
/***************************************************************************
 *  MASTER, at the open of a topic: remove the delete signals left in the
 *  directory of a feed (the master died between their mkdir() and rmdir(),
 *  or the rmdir() failed).
 *
 *  The one of the LAST delete (its sequence is the record's, no number was
 *  taken after it) is removed in place: the feed hears it now, as it
 *  would have. An older one was followed by other deletes the feed heard:
 *  told now, after them, it could take out of the cache a key written
 *  again since. It is moved out of the feed's directory (into disks/,
 *  where a `.stale_signal.*` is removed at the next open if this fails)
 *  before it is removed, so the feed does not hear it, and that is said
 *  (its failure was logged when it was made). With the record unreadable
 *  none is told.
 ***************************************************************************/
PRIVATE void sweep_left_delete_signals(hgobj gobj, json_t *topic, const char *feed_path)
{
    DIR *dir = opendir(feed_path);
    if(!dir) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot list the directory of an rt_disk feed: a delete signal left in it is not removed",
                "path",         "%s", feed_path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        return;
    }
    json_t *left = json_array();    // {seq, name}, by sequence
    json_t *left_purges = json_array();
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        json_int_t seq;
        char ref[NAME_MAX+2];
        if(parse_purge_signal(entry->d_name, ref, sizeof(ref))) {
            json_array_append_new(left_purges, json_string(entry->d_name));
            continue;
        }
        if(!parse_delete_signal(entry->d_name, &seq, ref, sizeof(ref))) {
            continue;
        }
        size_t at = 0;
        while(at < json_array_size(left) &&
                json_integer_value(json_object_get(json_array_get(left, at), "seq")) < seq) {
            at++;
        }
        json_array_insert_new(left, at, json_pack("{s:I, s:s}", "seq", seq, "name", entry->d_name));
    }
    if(errno != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the directory of an rt_disk feed whole: a delete signal left in it may stay",
            "path",         "%s", feed_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    closedir(dir);

    /*
     *  The record names the last delete taken, mostly the last signalled:
     *  a delete that could not remove its key leaves its number taken (a
     *  gap), and then a leftover of the delete before it is taken for an
     *  old one -- removed unheard, and said. Unknown (the record cannot be
     *  read): no leftover is told -- a delete missed is logged, a delete
     *  told late can forget a key written again
     */
    json_int_t last_seq = read_delete_seq(gobj, topic);    // -1: unknown, logged
    char disks_dir[PATH_MAX];
    snprintf(disks_dir, sizeof(disks_dir), "%s", feed_path);
    pop_last_segment(disks_dir);

    int idx; json_t *jn;
    json_array_foreach(left, idx, jn) {
        json_int_t seq = json_integer_value(json_object_get(jn, "seq"));
        const char *name = json_string_value(json_object_get(jn, "name"));
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), feed_path, name, NULL)) {
            continue;   // Error already logged: a cut path is the feed, moved or removed up to 7.29.3
        }
        BOOL heard = (last_seq >= 0 && seq >= last_seq)? TRUE : FALSE;
        if(!heard) {
            char away[PATH_MAX];
            char away_name[NAME_MAX];
            static unsigned stale_seq = 0;
            snprintf(away_name, sizeof(away_name), ".stale_signal.%d.%u", (int)getpid(), ++stale_seq);
            if(!build_path(away, sizeof(away), disks_dir, away_name, NULL)) {  // out of the watched directory
                continue;   // Error already logged: the signal stays
            }
            if(rename(path, away) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot move away an old delete signal left in the directory of an rt_disk feed: it stays",
                    "path",         "%s", path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
                continue;
            }
            snprintf(path, sizeof(path), "%s", away);
        }
        if(rmdir(path) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot remove a delete signal left by the master",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            continue;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", heard?
                "A delete signal left by the master was removed: the feed hears it now" :
                "An old delete signal left by the master was removed unheard: the feed missed that delete",
            "feed",         "%s", feed_path,
            "signal",       "%s", name,
            "delete_seq",   "%lld", (long long)seq,
            "last_delete_seq", "%lld", (long long)last_seq,
            NULL
        );
    }
    JSON_DECREF(left)

    /*
     *  A purge signal left (the master died between its mkdir() and its
     *  rmdir()): removed in place, so the feed hears it now. A purge carries
     *  no sequence and applying it twice changes nothing, so it is never old
     *  (mirror_key_purge_to_disks()). Left there, every later purge of the
     *  key found its mkdir() refused
     */
    json_array_foreach(left_purges, idx, jn) {
        const char *name = json_string_value(jn);
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), feed_path, name, NULL)) {
            continue;   // Error already logged: a cut path is the feed
        }
        if(rmdir(path) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot remove a purge signal left by the master",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            continue;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "A purge signal left by the master was removed: the feed hears it now",
            "feed",         "%s", feed_path,
            "signal",       "%s", name,
            NULL
        );
    }
    JSON_DECREF(left_purges)
}

PRIVATE void find_rt_disk(json_t *tranger, const char *path)
{
    walk_dir_tree(
        0,
        path,
        0,
        WD_MATCH_DIRECTORY|WD_HIDDENFILES,  // a feed being removed is seen: skipped, or its leftover removed
        find_rt_disk_cb,
        tranger
    );
}

/***************************************************************************
 *  MASTER: the watcher of disks/ lost events (inotify IN_Q_OVERFLOW). The
 *  feeds are the directories of disks/: close the ones whose directory
 *  went (the reader closed it), open the ones that came without a feed.
 ***************************************************************************/
PRIVATE void rescan_rt_disks_by_master(
    hgobj gobj,
    json_t *tranger,
    fs_event_t *fs_event
)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s", fs_event->path);
    char *disks = pop_last_segment(path);
    char *topic_name = pop_last_segment(path);
    if(strcmp(disks, "disks")!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Bad path master 3 /disks",
            "path",         "%s", fs_event->path,
            NULL
        );
        return;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    json_t *gone = json_array();
    int idx; json_t *list;
    json_array_foreach(json_object_get(topic, "lists"), idx, list) {
        if(!json_is_true(json_object_get(list, "master_to_update_client"))) {
            continue;
        }
        const char *disk_path = json_string_value(json_object_get(list, "disk_path"));
        if(!empty_string(disk_path) && !is_directory(disk_path)) {
            json_array_append_new(gone, json_string(json_string_value(json_object_get(list, "id"))));
        }
    }
    json_t *jn_id;
    json_array_foreach(gone, idx, jn_id) {
        json_t *rt = tranger2_get_rt_mem_by_id(tranger, topic_name, json_string_value(jn_id), "");
        if(rt) {
            tranger2_close_rt_mem(tranger, rt);
        }
    }

    find_rt_disk(tranger, fs_event->path);   // opens only what is not fed yet

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "rt_disk feeds rescanned after lost inotify events",
        "topic_name",   "%s", topic_name,
        "feeds_closed", "%d", (int)json_array_size(gone),
        NULL
    );
    JSON_DECREF(gone)
}

/***************************************************************************
 *  MASTER Watch create/delete subdirectories of disk realtime id's
 *      that creates/deletes non-master
 ***************************************************************************/
PRIVATE fs_event_t *monitor_disks_directory_by_master(
    hgobj gobj,
    yev_loop_h yev_loop,
    json_t *tranger,
    json_t *topic
)
{
    char full_path[PATH_MAX];
    const char *directory = kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED);
    if(!format_path(gobj, full_path, sizeof(full_path), "%s/disks", directory)) {
        return NULL;    // Error already logged
    }

    /*
     *  Find current rt_id's of clients, open a tranger2_open_rt_mem for each
     */
    find_rt_disk(tranger, full_path);

    /*
     *  Monitor future rt_id's of clients, will open a tranger2_open_rt_mem for each
     */
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        full_path,
        FS_FLAG_MOVED_AS_DELETED,   // a feed closed is renamed away first
        master_fs_callback,
        gobj,
        tranger,    // user_data
        (void *)1           // user_data2
    );
    if(!fs_event) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "fs_create_watcher_event FAILED",
            NULL
        );
        return NULL;
    }
    if(fs_start_watcher_event(fs_event) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot start the watch of disks/: new feeds are not heard",
            "path",         "%s", full_path,
            NULL
        );
        fs_stop_watcher_event(fs_event);   // not running: destroyed now
        return NULL;
    }
    return fs_event;
}

/***************************************************************************
 *  MASTER
 *  Clients will create a rt disk directory in /disks when open a rt disk
 ***************************************************************************/
PRIVATE int master_fs_callback(fs_event_t *fs_event)
{
    hgobj gobj = fs_event->gobj;
    json_t *tranger = fs_event->user_data;

    char full_path[PATH_MAX];
    if(!format_path(gobj, full_path, sizeof(full_path),
            "%s/%s",
            (char *)fs_event->directory,
            (char *)fs_event->filename) &&
            (fs_event->fs_type == FS_SUBDIR_CREATED_TYPE ||
                fs_event->fs_type == FS_SUBDIR_DELETED_TYPE)) {
        return 0;   // Error already logged: a cut path names another feed
    }

    switch(fs_event->fs_type) {
        case FS_SUBDIR_CREATED_TYPE:
            {
                // (3) MONITOR Client has opened a rt disk for the topic,
                // Master to open a mem rt to update /disks/rt_id/

                char full_path2[PATH_MAX];
                snprintf(full_path2, sizeof(full_path2),
                    "%s/%s",
                    (char *)fs_event->directory,
                    (char *)fs_event->filename
                );

                char *rt_id = pop_last_segment(full_path);
                char *disks = pop_last_segment(full_path);
                char *topic_name = pop_last_segment(full_path);

                if(gobj_global_trace_level() & TRACE_FS) {
                    gobj_log_debug(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_YEV_LOOP,
                        "msg",              "%s", "MASTER: Directory created by client",
                        "msg2",             "%s", "💾🔷 MASTER: Directory created by client",
                        "full_path",        "%s", full_path2,
                        "action",           "%s", "tranger2_open_rt_mem()",
                        "topic_name",       "%s", topic_name,
                        "disks",            "%s", disks,
                        "rt_id",            "%s", rt_id,
                        NULL
                    );
                }

                if(strcmp(disks, "disks")!=0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "Bad path master 1 /disks/rt_id/",
                        "directory",    "%s", fs_event->directory,
                        "filename",     "%s", fs_event->filename,
                        NULL
                    );
                    break;
                }
                if(rt_id[0] == '.') {
                    break;  // no rt id (rt_id_is_confined()): a feed being removed
                }

                json_t *rt = tranger2_open_rt_mem(
                    tranger,
                    topic_name,
                    "",         // key, if empty receives all keys, else only this key
                    json_pack("{s:b}",  // match_cond, all records, only_md
                        "only_md", 1
                    ),
                    master_to_update_client_load_record_callback, // called on append new record
                    rt_id,
                    "", // creator
                    NULL
                );

                json_object_set_new(rt, "disk_path", json_string(full_path2));
                json_object_set_new(rt, "master_to_update_client", json_true());
            }
            break;
        case FS_SUBDIR_DELETED_TYPE:
            {
                // MONITOR Client has closed a rt disk for the topic,
                // Master to close the mem rt
                char full_path2[PATH_MAX];
                snprintf(full_path2, sizeof(full_path2),
                    "%s/%s",
                    (char *)fs_event->directory,
                    (char *)fs_event->filename
                );

                char *rt_id = pop_last_segment(full_path);
                char *disks = pop_last_segment(full_path);
                char *topic_name = pop_last_segment(full_path);

                if(gobj_global_trace_level() & TRACE_FS) {
                    gobj_log_debug(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_YEV_LOOP,
                        "msg",              "%s", "MASTER: Directory deleted by client",
                        "msg2",             "%s", "💾🔶 MASTER: Directory deleted by client",
                        "full_path",        "%s", full_path2,
                        "action",           "%s", "tranger2_close_rt_mem()",
                        "topic_name",       "%s", topic_name,
                        "disks",            "%s", disks,
                        "rt_id",            "%s", rt_id,
                        NULL
                    );
                }

                if(strcmp(disks, "disks")!=0) {
                    /*
                     *  Ignore, must be a key, i.e. /disks/rt_id/key
                     */
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "Bad path master 2 /disks/rt_id/",
                        "directory",    "%s", fs_event->directory,
                        "filename",     "%s", fs_event->filename,
                        NULL
                    );
                    break;
                }
                if(rt_id[0] == '.') {
                    break;  // the removal of a feed already closed (renamed away)
                }

                json_t *rt = tranger2_get_rt_mem_by_id(
                    tranger,
                    topic_name,
                    rt_id,
                    ""
                );
                tranger2_close_rt_mem(tranger, rt);
            }
            break;
        case FS_OVERFLOW_TYPE:
            rescan_rt_disks_by_master(gobj, tranger, fs_event);
            break;
        case FS_RESCAN_DIR_TYPE:
            break;  // disks/ is rescanned whole at FS_OVERFLOW_TYPE
        case FS_BATCH_END_TYPE:
            break;  // not asked (no FS_FLAG_BATCH_END)
        case FS_WATCHER_GONE_TYPE:
            /*
             *  The watch of disks/ failed: the topic forgets its watcher (it
             *  is freed when this returns), and no new feed is heard of
             */
            {
                const char *topic_name; json_t *topic;
                json_object_foreach(json_object_get(tranger, "topics"), topic_name, topic) {
                    if((fs_event_t *)(uintptr_t)json_integer_value(
                            json_object_get(topic, "fs_event_master")) == fs_event) {
                        json_object_set_new(topic, "fs_event_master", json_integer(0));
                        gobj_log_error(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_TRANGER,
                            "msg",          "%s", "the master's watch of disks/ is gone: new feeds are not heard",
                            "topic_name",   "%s", topic_name,
                            "path",         "%s", fs_event->path,
                            NULL
                        );
                    }
                }
            }
            break;
        case FS_FILE_CREATED_TYPE:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "FS_FILE_CREATED_TYPE master fs_event NOT processed",
                NULL
            );
            break;
        case FS_FILE_DELETED_TYPE:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "FS_FILE_DELETED_TYPE master fs_event NOT processed",
                NULL
            );
            break;
        case FS_FILE_MODIFIED_TYPE:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "FS_FILE_MODIFIED_TYPE master fs_event NOT processed",
                NULL
            );
            break;
        case FS_FILE_RENAME_TYPE:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "FS_FILE_RENAME_TYPE master fs_event NOT processed",
                NULL
            );
            break;
    }

    return 0;
}

/***************************************************************************
 *  MASTER mem rt callback to update /disks/rt_id/
 ***************************************************************************/
PRIVATE int master_to_update_client_load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list, // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *record      // must be owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    char full_path_dest[PATH_MAX];
    char full_path_orig[PATH_MAX];

    // (4) MONITOR update directory /disks/rt_id/ on new records
    // Create a hard link of md2 file
    // Log is below

    json_t *rt = list;
    const char *disk_path = json_string_value(json_object_get(rt, "disk_path"));

    /*
     *  Defense-in-depth (behind the append-boundary key validation):
     *  `key` is the record pkey and is used unsanitized to build the
     *  /disks/<rt_id>/<key> mkdir target and the link() destination below.
     *  A traversing key would let mkdir create a directory and link create a
     *  hard link outside disks/<rt_id>/. Use the SAME predicate as the append
     *  boundary ('/' or a leading '.'): a single path component without '/'
     *  that does not start with '.' (so neither '.' nor '..') cannot escape.
     *  Matching the append rule keeps this mirror from silently skipping a key
     *  the master legitimately accepted (e.g. an embedded ".." like "a..b").
     */
    if(empty_string(key) || strchr(key, '/') || key[0] == '.') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "rt mem callback: invalid key, possible path traversal",
            "key",          "%s", key?key:"",
            "disk_path",    "%s", disk_path?disk_path:"",
            NULL
        );
        JSON_DECREF(record)
        return 0;
    }

    /*
     *  Create the directory for the key
     */
    int len = snprintf(full_path_dest, sizeof(full_path_dest), "%s/%s", disk_path, key);
    if(len < 0 || (size_t)len >= sizeof(full_path_dest)) {
        feed_path_too_long(gobj, rt, key, "");
        JSON_DECREF(record)
        return 0;   // Error logged once for this key of this feed
    }
    if(!is_directory(full_path_dest)) {
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_debug(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_YEV_LOOP,
                "msg",              "%s", "MASTER: rt mem callback",
                "action",           "%s", "create directory of key",
                "path",              "%s", full_path_dest,
                NULL
            );
        }
        if(mkdir(full_path_dest, json_integer_value(json_object_get(tranger, "xpermission")))<0) {
            if(errno == ENOENT && !is_directory(disk_path)) {
                /*
                 *  The feed is closing: its directory was renamed away
                 *  (remove_rt_disk_directory()), and its close is heard
                 *  next (FS_SUBDIR_DELETED_TYPE)
                 */
                JSON_DECREF(record)
                return 0;
            }
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "mkdir() FAILED",
                "path",         "%s", full_path_dest,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }

    /*
     *  Create the hard link for the md2 file
     */
    char filename[NAME_MAX*2];
    system_flag2_t system_flag = md_record_ex->system_flag;

    if(!get_t_filename(
        filename,
        sizeof(filename),
        tranger,
        topic,
        FALSE,
        (system_flag & sf_t_ms)? md_record_ex->__t__/1000 : md_record_ex->__t__
    )) {
        // Error already logged: no file to link into the feed's directory
        JSON_DECREF(record)
        return 0;
    }
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
    len = snprintf(full_path_dest, sizeof(full_path_dest), "%s/%s/%s", disk_path, key, filename);
    if(len < 0 || (size_t)len >= sizeof(full_path_dest)) {
        feed_path_too_long(gobj, rt, key, filename);
        JSON_DECREF(record)
        return 0;   // Error logged once for this key of this feed: no link to a cut path
    }
    if(!format_path(gobj, full_path_orig, sizeof(full_path_orig), "%s/keys/%s/%s", topic_dir, key, filename)) {
        // The master's own file, written by this append: its path fitted
        JSON_DECREF(record)
        return 0;   // Error already logged: no link from a cut path
    }

    if(!is_regular_file(full_path_dest)) {
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_debug(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_YEV_LOOP,
                "msg",              "%s", "MASTER: rt mem callback",
                "action",           "%s", "update directory /disks/rt_id/, create hard link",
                "src",              "%s", full_path_orig,
                "dst",              "%s", full_path_dest,
                NULL
            );
        }

        if(link(full_path_orig, full_path_dest)<0 &&
                !(errno == ENOENT && !is_directory(disk_path))) {  // ENOENT: the feed is closing
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "link() FAILED",
                "src",          "%s", full_path_orig,
                "dst",          "%s", full_path_dest,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }

    JSON_DECREF(record)
    return 0;
}

/***************************************************************************
 *  MASTER: the path of a record's link into a feed, disks/<rt_id>/<key>
 *  or disks/<rt_id>/<key>/<file>, does not fit in PATH_MAX (it can be
 *  longer than keys/<key>/<file>, which fitted). The records of that key
 *  do not reach that feed. Logged ONCE for the key of the feed, at its
 *  first record: the path is the same for every record (the file name has
 *  one length), and an unreleased development version logged an ERROR
 *  with a stack for every record and every feed. The flag is looked up
 *  only on this path,
 *  never for a record whose path fits.
 *  `key` is data: a KEY of the dict, never a path.
 ***************************************************************************/
PRIVATE void feed_path_too_long(
    hgobj gobj,
    json_t *rt,
    const char *key,
    const char *filename
)
{
    json_t *keys = json_object_get(rt, "keys_path_too_long");
    if(!json_is_object(keys)) {
        keys = json_object();
        json_object_set_new(rt, "keys_path_too_long", keys);
    }
    if(json_object_get(keys, key)) {
        return; // Error already logged, at the first record of this key
    }
    json_object_set_new(keys, key, json_true());

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "Path too long, the records of this key do not reach this feed (logged once)",
        "rt_id",        "%s", json_string_value(json_object_get(rt, "id")),
        "disk_path",    "%s", json_string_value(json_object_get(rt, "disk_path")),
        "key",          "%s", key,
        "filename",     "%s", filename,
        NULL
    );
}

/***************************************************************************
 *  The directory open in fd is the one that the path names now
 ***************************************************************************/
PRIVATE BOOL fd_is_of_path(int fd, const char *path)
{
    struct stat st_fd;
    struct stat st_path;
    return fstat(fd, &st_fd) == 0 && lstat(path, &st_path) == 0 &&
        st_fd.st_dev == st_path.st_dev && st_fd.st_ino == st_path.st_ino;
}

/***************************************************************************
 *  CLIENT: take `disks/<id>/`, the directory of a feed that is opening, and
 *  answer the descriptor that holds its lock (to close with the feed), or
 *  -1, logged: the feed is not opened.
 *
 *  The directory is named by the id ALONE, the store is shared by every
 *  process that follows it, and the open of a feed deletes the directory
 *  and makes it again (what the dead owner of the id left in it is not
 *  this feed's, and the master hears the new one). Up to 7.33.0 it was
 *  deleted whoever had it: a second follower that opened a feed with the
 *  id of a live feed of ANOTHER process took its directory, and the first
 *  feed heard nothing more, with no log -- its watcher is on a directory
 *  that is not there. The id may come from a peer (open-rt / open-list of
 *  a C_TRANGER that is a replica), and the ids of the feeds of a treedb
 *  can be told from its names.
 *
 *  So the owner of a feed holds a lock on its directory, flock() as the
 *  master holds the store's (it goes with the process, whatever its end),
 *  and a directory is deleted only by who has its lock:
 *      - locked by another: the id is in use, by another process or by
 *        another tranger of this one. Refused with a WARNING, nothing is
 *        touched;
 *      - not locked: its owner is gone (or is a process older than this
 *        lock, which holds none: taken as before). Renamed away, as the
 *        close of a feed does (remove_rt_disk_directory()), made again,
 *        locked, and the renamed one is removed. The master does not know
 *        that the owner is gone, and makes the directory of a key in it at
 *        each append: up to 7.34.57 it was removed where it was, the
 *        removal failed with ENOTEMPTY and the feed was not opened.
 *  The lock is on the directory itself: no file is added to what the
 *  master and the feed read there. Two followers that open the same id at
 *  once: one gets the lock of the directory that stays under the name, the
 *  other is refused or tries again (a directory locked and then deleted by
 *  the other is not the one under the name).
 *
 *  A failure that says nothing of another owner (the directory cannot be
 *  opened or made, flock() fails otherwise) is an ERROR, and the feed is
 *  not opened either: a directory is not taken without its lock.
 ***************************************************************************/
PRIVATE int claim_rt_disk_directory(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *id,
    const char *creator
)
{
    char full_path[PATH_MAX];
    const char *directory = kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED);
    if(!build_path(full_path, sizeof(full_path), directory, "disks", id, NULL)) {
        return -1;  // Error already logged
    }
    mode_t xpermission = (mode_t)json_integer_value(json_object_get(tranger, "xpermission"));

    const char *failed = NULL;
    int err = 0;
    BOOL in_use = FALSE;

    for(int attempt = 0; attempt < 4 && !failed && !in_use; attempt++) {
        /*
         *  What is there by that name: renamed away only under its lock,
         *  and removed. Its failure to be removed is no failure of the feed
         */
        int fd = open(full_path, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(fd >= 0) {
            if(flock(fd, LOCK_EX|LOCK_NB) < 0) {
                err = errno;
                close(fd);
                if(err == EWOULDBLOCK || err == EAGAIN) {
                    in_use = TRUE;
                } else {
                    failed = "flock() FAILED";
                }
                continue;
            }
            if(!fd_is_of_path(fd, full_path)) {
                close(fd);
                continue;   // another follower renamed it meanwhile: the one under the name can be its feed
            }
            char closing_path[PATH_MAX];
            if(build_closing_path(closing_path, sizeof(closing_path), directory) < 0) {
                close(fd);
                return -1;  // Error already logged
            }
            if(rename(full_path, closing_path) < 0) {
                err = errno;
                close(fd);
                failed = "rename() FAILED";
                continue;
            }
            remove_closing_directory(gobj, closing_path);
            close(fd);
        } else if(errno != ENOENT) {
            err = errno;
            failed = "open() FAILED";
            continue;
        }

        if(mkdir(full_path, xpermission) < 0) {
            if(errno == EEXIST) {
                continue;   // another follower made it meanwhile: its lock is asked
            }
            err = errno;
            failed = "mkdir() FAILED";
            continue;
        }
        fd = open(full_path, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(fd < 0) {
            if(errno == ENOENT) {
                continue;   // deleted by another follower that took it: again
            }
            err = errno;
            failed = "open() FAILED";
            continue;
        }
        if(flock(fd, LOCK_EX|LOCK_NB) < 0) {
            err = errno;
            close(fd);
            if(err == EWOULDBLOCK || err == EAGAIN) {
                in_use = TRUE;
            } else {
                failed = "flock() FAILED";
            }
            continue;
        }
        if(fd_is_of_path(fd, full_path)) {
            return fd;
        }
        close(fd);  // locked, and not the one under the name any more: again
    }

    if(failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot take the directory of the rt_disk feed under its lock: feed not opened",
            "cause",        "%s", failed,
            "topic_name",   "%s", tranger2_topic_name(topic),
            "id",           "%s", id,
            "path",         "%s", full_path,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        gobj_log_set_last_message("cannot take the directory of rt disk id '%s'", id);
        return -1;
    }

    /*
     *  The id may come from a peer: a WARNING, with no stack
     */
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "rt disk id already in use by another follower of the store, refused",
        "topic_name",   "%s", tranger2_topic_name(topic),
        "key",          "%s", key,
        "id",           "%s", id,
        "creator",      "%s", creator,
        "path",         "%s", full_path,
        NULL
    );
    gobj_log_set_last_message("rt disk id '%s' already in use", id);
    return -1;
}

/***************************************************************************
 *  CLIENT (or MASTER) Watch create/delete subdirectories
 *  and files of disk realtime id's that creates/deletes master
 ***************************************************************************/
PRIVATE fs_event_t *monitor_rt_disk_by_client(
    hgobj gobj,
    yev_loop_h yev_loop,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *id
)
{
    if(empty_string(id)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "rt_id cannot be empty",
            NULL
        );
        return NULL;
    }

    char full_path[PATH_MAX];
    const char *directory = kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED);
    if(!format_path(gobj, full_path, sizeof(full_path), "%s/disks/%s", directory, id)) {
        return NULL;    // Error already logged
    }

    if(gobj_global_trace_level() & TRACE_FS) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_YEV_LOOP,
            "msg",              "%s", "MONITOR INOTIFY (MI)r /disks/{rt_id}/",
            "msg2",             "%s", "👓🔷 MONITOR INOTIFY (MI)r /disks/{rt_id}/",
            "action",           "%s", "fs_create_watcher_event recursive",
            "path",             "%s", full_path,
            "rt_id",            "%s", id,
            NULL
        );
    }

    /*
     *  The directory was deleted and made again by the open of the feed,
     *  under its lock (claim_rt_disk_directory()): after reading all
     *  records, to signalize to master to update after now
     */

    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        full_path,
        FS_FLAG_RECURSIVE_PATHS|FS_FLAG_BATCH_END|  // fs_flag: the end of a batch runs the deferred scans
            FS_FLAG_DIR_FDS,    // each key directory read and consumed through its own descriptor
        client_fs_callback,
        gobj,
        tranger,  // user_data
        topic     // user_data2 — needed to resolve key-delete fan-out
    );
    if(!fs_event) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "fs_create_watcher_event FAILED",
            NULL
        );
        return NULL;
    }
    if(fs_start_watcher_event(fs_event) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot start the watch of the rt_disk feed: the feed is deaf",
            "path",         "%s", full_path,
            NULL
        );
        fs_stop_watcher_event(fs_event);   // not running: destroyed now
        return NULL;
    }
    return fs_event;
}

/***************************************************************************
 *  CLIENT: The MASTER signalize a new record appended
 *
 *  Path schema:
 *      /yuneta/store/{SERVICE}/{OWNER}/{REALM_ID}/{TIMERANGER}/{TOPIC}/disks/{CLIENT}/{KEY}
 *  Example:
 *      .../disks/C_ENERGY_HISTORY^energy_history/DVES_000000
 *
 ***************************************************************************/
PRIVATE int client_fs_callback(fs_event_t *fs_event)
{
    hgobj gobj = fs_event->gobj;
    json_t *tranger = fs_event->user_data;
    json_t *watched_topic = fs_event->user_data2;   // set by monitor_rt_disk_by_client

    char full_path[PATH_MAX];
    BOOL full_path_fits = format_path(gobj, full_path, sizeof(full_path), "%s/%s",
        (char *)fs_event->directory,
        (char *)fs_event->filename
    )? TRUE : FALSE;    // FALSE: Error already logged

    /*
     *  The scans of key directories that waited for the stream to be past
     *  this point (defer_key_dir_scan()), before this event
     */
    if(watched_topic && fs_event->fs_type != FS_WATCHER_GONE_TYPE) {
        run_due_key_dir_scans(gobj, tranger, watched_topic, fs_event, fs_event->offset);
        if(fs_event->stop_requested) {
            return 0;   // a callback closed the feed
        }
    }

    if(!full_path_fits &&
            (fs_event->fs_type == FS_SUBDIR_CREATED_TYPE ||
                fs_event->fs_type == FS_FILE_CREATED_TYPE)) {
        return 0;   // Error already logged: nothing is scanned or linked at a cut path
    }

    switch(fs_event->fs_type) {
        case FS_BATCH_END_TYPE:
            /*
             *  The due scans ran above; the reads a passing failure left
             *  owed are tried again (run_owed_key_dir_scans()), and the
             *  key directories noted in this batch (or slice of the pass)
             *  are placed now
             */
            if(watched_topic) {
                run_owed_key_dir_scans(gobj, tranger, watched_topic, fs_event);
                if(fs_event->stop_requested) {
                    return 0;   // a callback closed the feed
                }
                place_new_key_dir_scans(gobj, tranger, watched_topic, fs_event, fs_event->offset);
            }
            break;

        case FS_SUBDIR_CREATED_TYPE: /*  */
            /*
             *  - Key directory created, ignore
             */

            //(5) MONITOR notify of update directory /disks/rt_id/ on new records
            /*
                inotify(7) — Linux manual page

                If monitoring an entire directory subtree, and a new subdirectory
                is created in that tree or an existing directory is renamed into
                that tree, be aware that by the time you create a watch for the
                new subdirectory, new files (and subdirectories) may already
                exist inside the subdirectory.  Therefore, you may want to scan
                the contents of the subdirectory immediately after adding the
                watch (and, if desired, recursively add watches for any
                subdirectories that it contains).
             */
            {
                if(gobj_global_trace_level() & TRACE_FS) {
                    gobj_log_debug(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_YEV_LOOP,
                        "msg",              "%s", "CLIENT: Directory created",
                        "msg2",             "%s", "💾🔷 CLIENT: Directory created",
                        "action",           "%s", "ignored",
                        "full_path",        "%s", full_path,
                        NULL
                    );
                }
                /*
                 *  A key directory is read once the stream is past what
                 *  could still remove it (defer_key_dir_scan())
                 */
                if(watched_topic &&
                        strcmp((const char *)fs_event->directory, fs_event->path)==0) {
                    if(((const char *)fs_event->filename)[0] == '.') {
                        break;  // a delete signal: heard when it is removed
                    }
                    defer_key_dir_scan(watched_topic, fs_event,
                        (const char *)fs_event->filename, fs_event->offset, fs_event->subdir_wd
                    );
                } else if(is_directory(full_path)) {
                    scan_disks_key_for_new_file(gobj, tranger, full_path);
                }
            }
            break;

        case FS_SUBDIR_DELETED_TYPE:
            /*
             *  Right under this watcher's root (the root itself going is
             *  the feed closing):
             *    - `<key>`: the feed's directory of the key is gone (the
             *      master removes it before it signals a delete); a scan of
             *      it still waiting has nothing to read;
             *    - `.d<seq>.<key>` / `.h<seq>.<sha256>`: the master's signal
             *      of a tranger2_delete_key(), made in the directory of
             *      every feed, so each feed hears it once, from its own
             *      watcher (mirror_key_delete_to_disks()).
             */
            if(watched_topic &&
               strcmp((const char *)fs_event->directory, fs_event->path)==0) {
                const char *name = (const char *)fs_event->filename;
                json_t *disk = feed_of_watcher(watched_topic, fs_event);
                if(name[0] != '.') {
                    json_object_del(json_object_get(disk, "scans_pending"), name);  // its entry in scans_order is skipped when due
                    json_object_del(json_object_get(disk, "scans_new"), name);
                    json_object_del(json_object_get(disk, "scans_owed"), name);
                    break;
                }
                json_int_t seq;
                char ref[NAME_MAX+2];
                if(parse_purge_signal(name, ref, sizeof(ref))) {
                    /*
                     *  `.p.<key>` / `.q.<sha256>`: the master purged old
                     *  files of the key (mirror_key_purge_to_disks()).
                     *  Every feed hears it: applied once, the rest find
                     *  nothing to do
                     */
                    const char *purged_key = (ref[0] == '/')?
                        long_key_of_ref(watched_topic, ref) : ref;
                    if(gobj_global_trace_level() & TRACE_FS) {
                        gobj_log_debug(gobj, 0,
                            "function",         "%s", __FUNCTION__,
                            "msgset",           "%s", MSGSET_YEV_LOOP,
                            "msg",              "%s", "CLIENT: Key purge signal",
                            "msg2",             "%s", "💾🔶 CLIENT: Key purge signal",
                            "ref",              "%s", ref,
                            "full_path",        "%s", full_path,
                            NULL
                        );
                    }
                    if(purged_key) {
                        apply_purge_of_master(gobj, tranger, watched_topic, purged_key);
                    }
                    break;
                }
                if(!parse_delete_signal(name, &seq, ref, sizeof(ref))) {
                    break;  // no signal of ours
                }
                if(disk && json_object_get(disk, "master_protocol_unknown")) {
                    json_object_del(disk, "master_protocol_unknown");
                    gobj_log_info(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TRANGER,
                        "msg",          "%s", "The master signals key deletes as this follower hears them: the feed hears them from now on",
                        "topic_name",   "%s", tranger2_topic_name(watched_topic),
                        "path",         "%s", fs_event->path,
                        NULL
                    );
                }
                delete_heard_t heard = DELETE_KNOWN;
                if(disk) {
                    json_int_t heard_before = json_integer_value(
                        json_object_get(disk, "delete_seq_heard")
                    );
                    if(seq <= heard_before) {
                        /*
                         *  A feed hears the signals in the master's order:
                         *  one at or below the last it heard is a sequence
                         *  that went back (delete_seq.json lost, rewritten
                         *  or restored). It is taken for what it says.
                         */
                        gobj_log_error(gobj, 0,
                            "function",         "%s", __FUNCTION__,
                            "msgset",           "%s", MSGSET_TRANGER,
                            "msg",              "%s", "Delete signal below the last one this feed heard: the master's delete sequence went back, this follower may take deletes for ones it applied",
                            "topic_name",       "%s", tranger2_topic_name(watched_topic),
                            "path",             "%s", fs_event->path,
                            "delete_seq",       "%lld", (long long)seq,
                            "delete_seq_heard", "%lld", (long long)heard_before,
                            NULL
                        );
                    }
                    heard = hear_delete_signal(watched_topic, disk, ref, seq);
                }
                char deleted_key[NAME_MAX+2];
                BOOL named = key_of_delete_ref(watched_topic, ref, deleted_key, sizeof(deleted_key));
                if(gobj_global_trace_level() & TRACE_FS) {
                    gobj_log_debug(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_YEV_LOOP,
                        "msg",              "%s", "CLIENT: Key delete signal",
                        "msg2",             "%s", "💾🔶 CLIENT: Key delete signal",
                        "ref",              "%s", ref,
                        "delete_seq",       "%lld", (long long)seq,
                        "heard",            "%s", heard==DELETE_FIRST_HEARD? "first":
                                                  heard==DELETE_TOLD? "told at the overflow": "known",
                        "full_path",        "%s", full_path,
                        NULL
                    );
                }
                if(heard != DELETE_TOLD && named) {
                    /*
                     *  A key too long for the name of its signal that is
                     *  not in the cache: this follower holds nothing of it
                     */
                    client_key_deleted(gobj, tranger, watched_topic, fs_event, deleted_key, heard);
                }
                if(!fs_event->stop_requested) {
                    prune_deletes_applied(watched_topic);
                }
            }
            break;

        case FS_OVERFLOW_TYPE:
            /*
             *  Events were lost. A deleted key leaves nothing behind in
             *  disks/<rt_id>/: found here, once. The records are found by
             *  the pass that follows (FS_RESCAN_DIR_TYPE).
             */
            if(watched_topic) {
                json_object_del(feed_of_watcher(watched_topic, fs_event), "scans_pending");  // the pass reads them
                json_object_del(feed_of_watcher(watched_topic, fs_event), "scans_order");
                json_object_del(feed_of_watcher(watched_topic, fs_event), "scans_order_next");
                json_object_del(feed_of_watcher(watched_topic, fs_event), "scans_new");
                json_object_del(feed_of_watcher(watched_topic, fs_event), "scans_postponed_until");
                json_object_del(feed_of_watcher(watched_topic, fs_event), "scans_owed");
                tell_deletes_lost_in_overflow(gobj, tranger, watched_topic, fs_event);
            }
            break;

        case FS_WATCHER_GONE_TYPE:
            /*
             *  The read of the feed's watcher failed: it is freed when this
             *  returns. The feed forgets it -- every reader of
             *  `fs_event_client` skips a feed without one -- and is deaf
             *  from now on, which is said. What it owed it will not hear.
             */
            if(watched_topic) {
                json_t *disk = feed_of_watcher(watched_topic, fs_event);
                if(disk) {
                    json_object_set_new(disk, "fs_event_client", json_integer(0));
                    json_object_del(disk, "deletes_told");
                    json_object_del(disk, "deletes_told_upto");
                    json_object_del(disk, "scans_pending");
                    json_object_del(disk, "scans_order");
                    json_object_del(disk, "scans_order_next");
                    json_object_del(disk, "scans_new");
                    json_object_del(disk, "scans_postponed_until");
                    json_object_del(disk, "scans_owed");
                    json_object_del(disk, "scans_owed_said");
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TRANGER,
                        "msg",          "%s", "rt_disk feed deaf: its watcher is gone",
                        "topic_name",   "%s", tranger2_topic_name(watched_topic),
                        "rt_id",        "%s", json_string_value(json_object_get(disk, "id")),
                        "path",         "%s", fs_event->path,
                        NULL
                    );
                }
            }
            break;

        case FS_RESCAN_DIR_TYPE:
            /*
             *  A directory of disks/<rt_id>/ in the pass after lost events:
             *  a key directory, whose links are records not handed over yet
             *  (the root holds only the key directories)
             */
            if(strcmp((const char *)fs_event->directory, fs_event->path)!=0) {
                char key_dir[PATH_MAX];
                snprintf(key_dir, sizeof(key_dir), "%s", (const char *)fs_event->directory);
                char *key = pop_last_segment(key_dir);
                if(watched_topic && strcmp(key_dir, fs_event->path)==0) {
                    if(key[0] == '.') {
                        break;  // a delete signal left by the master: no key directory
                    }
                    /*
                     *  The key may be born again while its delete waits
                     *  behind the overflow: read like a directory just made
                     *  (defer_key_dir_scan()), at the place the stream is
                     */
                    defer_key_dir_scan(watched_topic, fs_event, key, fs_event->offset, fs_event->event_wd);
                } else {
                    snprintf(key_dir, sizeof(key_dir), "%s", (const char *)fs_event->directory);
                    scan_disks_key_for_new_file(gobj, tranger, key_dir);
                }
            }
            break;

        case FS_FILE_CREATED_TYPE:
            /*
             *  - Record to key added, read
             *  - Delete the hard link of md2 file when read
             */
            // (5) MONITOR notify of update directory /disks/rt_id/ on new records
            {
                if(gobj_global_trace_level() & TRACE_FS) {
                    gobj_log_debug(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_YEV_LOOP,
                        "msg",              "%s", "CLIENT: File created",
                        "msg2",             "%s", "💾🔷 CLIENT: File created",
                        "path",             "%s", full_path,
                        "action",           "%s", "update_key_by_hard_link()",
                        NULL
                    );
                }
                if(watched_topic) {
                    char key_dir[PATH_MAX];
                    snprintf(key_dir, sizeof(key_dir), "%s", (const char *)fs_event->directory);
                    const char *key = pop_last_segment(key_dir);
                    if(strcmp(key_dir, fs_event->path)==0) {
                        if(key_dir_scan_waits(watched_topic, fs_event, key)) {
                            /*
                             *  The scan of the directory, waiting, reads
                             *  this link with the rest, in their order: read
                             *  here first, a second file of a new key was
                             *  taken before the first ([R1 R1], R2 lost)
                             */
                            break;
                        }
                        /*
                         *  Consumed and read through the descriptor of the
                         *  directory the event came from: by path, an event
                         *  of a directory deleted and made again (the key
                         *  written again) consumed the NEW life's link and
                         *  read it against the old life's cache (up to
                         *  7.25.21; ext4 even gives the new directory the
                         *  inode, and on 6.x kernels the birth time, of the
                         *  old one)
                         */
                        int dir_fd = fs_watcher_dir_fd(fs_event, fs_event->event_wd);
                        if(dir_fd >= 0) {
                            if(consume_link_by_fd(gobj, tranger, watched_topic, fs_event,
                                    dir_fd, key, (const char *)fs_event->filename) < 0 &&
                                    errno_is_transient(errno)) {
                                /*
                                 *  The link is left: the master links a
                                 *  file once, so no event of it comes again
                                 */
                                dir_id_t seen = {fs_event->event_wd, 0, 0, 0};
                                owe_key_dir_scan(watched_topic, fs_event, key, &seen, FALSE, errno);
                            }
                            break;
                        }
                        if(errno == ENOENT) {
                            if(gobj_global_trace_level() & TRACE_FS) {
                                gobj_log_debug(gobj, 0,
                                    "function",         "%s", __FUNCTION__,
                                    "msgset",           "%s", MSGSET_YEV_LOOP,
                                    "msg",              "%s", "CLIENT: link of a key directory gone, not read",
                                    "full_path",        "%s", full_path,
                                    NULL
                                );
                            }
                            break;  // its life is gone, its delete is heard
                        }
                        // ENOTSUP: watched without a descriptor, by its path
                    }
                }
                update_key_by_hard_link(gobj, tranger, full_path); // full_path modified */
            }
            break;

        case FS_FILE_DELETED_TYPE:
            /*
             *  - Key file deleted, ignore, it's me
             */
            if(gobj_global_trace_level() & TRACE_FS) {
                gobj_log_debug(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_YEV_LOOP,
                    "msg",              "%s", "CLIENT: File delete",
                    "msg2",             "%s", "💾🔶 CLIENT: File delete",
                    "action",           "%s", "ignore",
                    "full_path",        "%s", full_path,
                    NULL
                );
            }
            break;

        case FS_FILE_MODIFIED_TYPE:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "FS_FILE_MODIFIED_TYPE client fs_event NOT processed",
                NULL
            );
            break;

        case FS_FILE_RENAME_TYPE:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "FS_FILE_RENAME_TYPE client fs_event NOT processed",
                NULL
            );
            break;
    }

    return 0;
}

/***************************************************************************
 *  CLIENT:
 ***************************************************************************/
PRIVATE int scan_disks_key_for_new_file(
    hgobj gobj,
    json_t *tranger,
    char *path
)
{
    dir_array_t da;

    if(find_files_with_suffix_array(
        gobj,
        path,
        ".md2",
        &da
    ) < 0) {
        return -1;  // Error already logged
    }

    dir_array_sort(&da);

    int found = da.count;
    for(int i=0; i<da.count; i++) {
        char *filename = da.items[i];
        char full_path[PATH_MAX];
        if(!build_path(full_path, sizeof(full_path), path, filename, NULL)) {
            continue;   // Error already logged
        }
        update_key_by_hard_link(gobj, tranger, full_path); // full_path modified */
    }

    dir_array_free(&da);

    return found;   // the records found (links of md2 files)
}

PRIVATE int cmp_link_names(const void *a, const void *b)
{
    return strcmp(*(const char * const *)a, *(const char * const *)b);
}

/***************************************************************************
 *  CLIENT: the links (*.md2) of a key directory, read through its
 *  descriptor, in name order: each one consumed (consume_link_by_fd()).
 *  Returns the links found, or -1 (logged) with the cause in errno: the
 *  listing failed, or a link was left for a passing cause (the links after
 *  it are left too).
 ***************************************************************************/
PRIVATE int scan_key_dir_by_fd(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    int dir_fd,
    const char *key
)
{
    /*
     *  A descriptor of its own for the listing: one dup()ed shares the
     *  offset of the watcher's, and a listing would leave it at the end
     */
    int list_fd = openat(dir_fd, ".", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(list_fd < 0) {
        int err = errno;
        if(err == ENOENT) {
            return 0;   // gone meanwhile
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open a key directory to list its links",
            "key",          "%s", key,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        errno = err;
        return -1;
    }
    DIR *dir = fdopendir(list_fd);
    if(!dir) {
        int err = errno;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "fdopendir() FAILED: the links of a key directory are not read",
            "key",          "%s", key,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        close(list_fd);
        errno = err;
        return -1;
    }

    json_t *names = json_array();
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        size_t len = strlen(entry->d_name);
        if(len > 4 && strcmp(entry->d_name + len - 4, ".md2") == 0) {
            json_array_append_new(names, json_string(entry->d_name));
        }
    }
    if(errno != 0) {
        int err = errno;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "readdir() FAILED: the links of a key directory are not read",
            "key",          "%s", key,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        closedir(dir);
        JSON_DECREF(names)
        errno = err;
        return -1;
    }
    closedir(dir);

    size_t n = json_array_size(names);
    const char **sorted = n? GBMEM_MALLOC(n * sizeof(char *)) : NULL;
    if(n && !sorted) {
        // Error already logged
        JSON_DECREF(names)
        errno = ENOMEM;
        return -1;
    }
    for(size_t i = 0; i < n; i++) {
        sorted[i] = json_string_value(json_array_get(names, i));
    }
    if(n) {
        qsort(sorted, n, sizeof(char *), cmp_link_names);
    }
    /*
     *  A link left for a passing cause stops the scan: a later file read
     *  before it would hand its records out of order. The scan is owed
     *  (scan_key_dir()), and reads them all again in order.
     */
    int left_err = 0;
    for(size_t i = 0; i < n && !fs_event->stop_requested; i++) {
        if(consume_link_by_fd(gobj, tranger, watched_topic, fs_event, dir_fd, key, sorted[i]) < 0 &&
                errno_is_transient(errno)) {
            left_err = errno;
            break;
        }
    }
    GBMEM_FREE(sorted)
    JSON_DECREF(names)

    if(left_err) {
        errno = left_err;   // Error already logged
        return -1;
    }
    return (int)n;
}

/***************************************************************************
 *  CLIENT: the md2 descriptor kept to read `file_id` of the key, if it is
 *  `pin` and was checked to be its life (keys_are_the_life_of()); -1 if not.
 *  Nothing is opened here.
 ***************************************************************************/
PRIVATE int known_life_md2_fd(
    json_t *topic,
    const char *key,
    const char *file_id,
    const struct stat *pin
)
{
    json_t *life = json_object_get(json_object_get(topic, "rd_fd_life"), key);
    if(json_integer_value(json_object_get(life, file_id)) != (json_int_t)pin->st_ino) {
        return -1;
    }
    char filename[NAME_MAX+8];
    int written = snprintf(filename, sizeof(filename), "%s.md2", file_id);
    if(written < 0 || (size_t)written >= sizeof(filename)) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "md2 filename too long: the record is read the slow way",
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            NULL
        );
        return -1;
    }
    int fd = (int)json_integer_value(
        json_object_get(json_object_get(json_object_get(topic, "rd_fd_files"), key), filename)
    );
    struct stat st;
    if(fd <= 0 || fstat(fd, &st) < 0 || st.st_ino != pin->st_ino || st.st_dev != pin->st_dev) {
        return -1;
    }
    return fd;
}

/***************************************************************************
 *  CLIENT: a link of a key directory of disks/<rt_id>/, consumed through
 *  the descriptor of that directory, and its records read.
 *
 *  The link IS the md2 of its life (a hard link the master made): open, it
 *  holds that inode, which no other file can then take, and the read
 *  checks against it that keys/<key>/ is still that life
 *  (update_new_records_from_disk()). A link of a directory gone (the key
 *  deleted, maybe written again: a directory made again has links of its
 *  own) is not read: its life is gone, and its delete is heard.
 *
 *  Returns -1 (logged) with the cause in errno when the link is LEFT in
 *  the directory (it cannot be opened, or removed); a record that cannot
 *  be read once the link is consumed is read with the key's next link.
 ***************************************************************************/
PRIVATE int consume_link_by_fd(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    int dir_fd,
    const char *key,
    const char *link_name
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    const char *rt_id = json_string_value(json_object_get(disk, "id"));
    if(!rt_id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no rt_disk feed owns this watcher",
            "key",          "%s", key,
            "path",         "%s", fs_event->path,
            NULL
        );
        errno = EINVAL;
        return -1;
    }

    /*
     *  The usual case: the md2 of the key is kept open to read, and checked
     *  already to be the life of a link of this file. The link is looked at
     *  while it exists: it and that descriptor hold their inodes, and two
     *  inodes alive at once never share a number. Equal, it is that life:
     *  no need to open the link.
     */
    struct stat pin;
    int life_md2_fd = -1;
    int link_fd = -1;
    char file_id[NAME_MAX+1];
    snprintf(file_id, sizeof(file_id), "%s", link_name);
    char *dot = strrchr(file_id, '.');
    if(dot) {
        *dot = 0;
    }
    if(fstatat(dir_fd, link_name, &pin, AT_SYMLINK_NOFOLLOW) == 0) {
        life_md2_fd = known_life_md2_fd(watched_topic, key, file_id, &pin);
    }
    if(life_md2_fd < 0) {
        link_fd = openat(dir_fd, link_name, O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    }
    if(life_md2_fd < 0 && link_fd < 0) {
        if(errno != ENOENT) {
            int err = errno;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open the link of a new record",
                "key",          "%s", key,
                "link",         "%s", link_name,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
            errno = err;
            return -1;
        }
        struct stat st;
        if(fstat(dir_fd, &st) == 0 && st.st_nlink == 0) {
            if(gobj_global_trace_level() & TRACE_FS) {
                gobj_log_debug(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_YEV_LOOP,
                    "msg",              "%s", "CLIENT: link of a key directory gone, not read",
                    "key",              "%s", key,
                    "link",             "%s", link_name,
                    NULL
                );
            }
            return 0;
        }
        /*
         *  Consumed already, by the other path (the directory's scan and
         *  the link's IN_CREATE both meet a link made in between). Not read
         *  again: that path unlinked it and read it AFTER, so it read every
         *  record made before; one made since finds no link and makes a new
         *  one, with its own IN_CREATE. Read again by path, keys/<key>/ could
         *  be a new life of the key by now, read against the old one's cache
         *  (and that path may have left the link unread for being another
         *  life).
         */
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_debug(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_YEV_LOOP,
                "msg",              "%s", "CLIENT: link consumed already, not read again",
                "key",              "%s", key,
                "link",             "%s", link_name,
                NULL
            );
        }
        return 0;
    } else if(link_fd >= 0 && fstat(link_fd, &pin) < 0) {
        int err = errno;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "fstat() of the link of a new record FAILED",
            "key",          "%s", key,
            "link",         "%s", link_name,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        close(link_fd);
        errno = err;
        return -1;
    }

    /*
     *  A link left (unlinkat() failed) is read now, and is owed all the
     *  same: the master links a file once, so the key's next records in it
     *  bring no event (the read is idempotent: nothing is handed twice)
     */
    int left_err = 0;
    if(unlinkat(dir_fd, link_name, 0) < 0 && errno != ENOENT) {
        left_err = errno;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "unlinkat() FAILED",
            "key",          "%s", key,
            "link",         "%s", link_name,
            "errno",        "%d", left_err,
            "serrno",       "%s", strerror(left_err),
            NULL
        );
    }

    char md2[NAME_MAX+1];
    snprintf(md2, sizeof(md2), "%s", link_name);
    update_new_records_from_disk(
        gobj,
        tranger,
        watched_topic,
        key,
        md2,
        rt_id,
        &pin,       // the link open, or its life's md2 known
        life_md2_fd
    );
    if(link_fd >= 0) {
        close(link_fd);
    }
    if(left_err) {
        errno = left_err;   // Error already logged
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  CLIENT: are `path` and `fd` the same file? (an open file holds its
 *  inode: no other file takes its number meanwhile)
 ***************************************************************************/
PRIVATE BOOL path_is_file(const char *path, const struct stat *st_file)
{
    struct stat st;
    if(stat(path, &st) < 0) {
        return FALSE;
    }
    return (st.st_ino == st_file->st_ino && st.st_dev == st_file->st_dev)? TRUE : FALSE;
}

/***************************************************************************
 *  CLIENT: the read descriptor kept of `file_id` of the key, its md2 or its
 *  content, named as get_topic_rd_fd() names it; 0 if none is kept
 ***************************************************************************/
PRIVATE int rd_fd_of_file(
    json_t *topic,
    const char *key,
    const char *file_id,
    BOOL for_data
)
{
    char filename[NAME_MAX];
    snprintf(filename, sizeof(filename), "%s.%s", file_id, for_data?"json":"md2");
    return (int)json_integer_value(
        json_object_get(json_object_get(json_object_get(topic, "rd_fd_files"), key), filename)
    );
}

/***************************************************************************
 *  CLIENT: the paths of the md2 and of the content of `file_id` of the key
 ***************************************************************************/
PRIVATE BOOL build_md2_and_data_paths(
    hgobj gobj,
    const char *topic_dir,
    const char *key,
    const char *file_id,
    char *md2_path,
    char *data_path,
    size_t path_size    // of each of them
)
{
    char md2_name[NAME_MAX+1];
    char data_name[NAME_MAX+1];
    int md2_len = snprintf(md2_name, sizeof(md2_name), "%s.md2", file_id);
    int data_len = snprintf(data_name, sizeof(data_name), "%s.json", file_id);
    if(md2_len < 0 || (size_t)md2_len >= sizeof(md2_name) ||
            data_len < 0 || (size_t)data_len >= sizeof(data_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "file_id too long for a filename: the records are not read",
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            NULL
        );
        return FALSE;
    }
    if(!build_path(md2_path, path_size, topic_dir, "keys", key, md2_name, NULL) ||
            !build_path(data_path, path_size, topic_dir, "keys", key, data_name, NULL)) {
        return FALSE;   // Error already logged
    }
    return TRUE;
}

/***************************************************************************
 *  CLIENT: the descriptors kept to read the records of `file_id` (its md2
 *  and its content) are the life of the link (`pin`, its md2). The md2 is
 *  compared with the pin, whose inode no other file can take while the
 *  link is open; the content is checked once per life, by path, while the
 *  md2 there is still that life (`rd_fd_life` remembers it until the
 *  descriptors are closed). Read through them, the records are that
 *  life's even if keys/<key>/ is another one by now: they come before its
 *  delete, as they happened. A descriptor of another life (its delete not
 *  heard yet) is closed and opened again, once, while keys/<key>/ is the
 *  pin's.
 ***************************************************************************/
PRIVATE BOOL keys_are_the_life_of(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    const struct stat *pin,
    int *md2_fd_     // the descriptor kept to read its md2: the life itself
)
{
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));

    for(int tries = 0; tries < 2; tries++) {
        int md2_fd = get_topic_rd_fd(gobj, tranger, topic, key, file_id, FALSE);
        if(md2_fd < 0) {
            return FALSE;   // Error already logged
        }
        struct stat st_md2;
        if(fstat(md2_fd, &st_md2) == 0 &&
                st_md2.st_ino == pin->st_ino && st_md2.st_dev == pin->st_dev) {
            json_t *life = json_object_get(json_object_get(topic, "rd_fd_life"), key);
            if(json_integer_value(json_object_get(life, file_id)) == (json_int_t)pin->st_ino) {
                *md2_fd_ = md2_fd;
                return TRUE;    // its content checked already
            }
            int data_fd = get_topic_rd_fd(gobj, tranger, topic, key, file_id, TRUE);
            if(data_fd < 0) {
                return FALSE;   // Error already logged
            }
            if(rd_fd_of_file(topic, key, file_id, FALSE) != md2_fd) {
                /*
                 *  Out of descriptors, the open of the content closed every
                 *  read descriptor (get_topic_rd_fd()), the md2 and `life`
                 *  too: kept, the md2 was read through a number the content
                 *  had taken
                 */
                if(tries == 0) {
                    continue;
                }
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Out of descriptors: the new records of the key not read",
                    "topic_name",   "%s", tranger2_topic_name(topic),
                    "key",          "%s", key,
                    "file_id",      "%s", file_id,
                    NULL
                );
                return FALSE;
            }
            struct stat st_data;
            char md2_path[PATH_MAX];
            char data_path[PATH_MAX];
            if(!build_md2_and_data_paths(gobj, topic_dir, key, file_id,
                    md2_path, data_path, PATH_MAX)) {
                return FALSE;   // Error already logged
            }
            if(fstat(data_fd, &st_data) == 0 &&
                    path_is_file(data_path, &st_data) &&
                    path_is_file(md2_path, pin)) {
                json_t *fd_life = json_object_get(topic, "rd_fd_life");
                if(!fd_life) {
                    fd_life = json_object();    // made by the first follower read: only a follower has it
                    json_object_set_new(topic, "rd_fd_life", fd_life);
                }
                life = json_object_get(fd_life, key);
                if(!life) {
                    life = json_object();
                    json_object_set_new(fd_life, key, life);
                }
                json_object_set_new(life, file_id, json_integer((json_int_t)pin->st_ino));
                *md2_fd_ = md2_fd;
                return TRUE;
            }
        }
        char md2_path[PATH_MAX];
        char data_path[PATH_MAX];
        if(!build_md2_and_data_paths(gobj, topic_dir, key, file_id, md2_path, data_path, PATH_MAX)) {
            return FALSE;   // Error already logged
        }
        if(!path_is_file(md2_path, pin)) {
            return FALSE;   // keys/<key>/ is another life: its files cannot be opened
        }
        close_fd_rd_files(gobj, topic, key);    // of another life: opened again
    }
    return FALSE;
}

/***************************************************************************
 *  CLIENT: the master deleted the key (a delete signal heard in
 *  disks/<rt_id>/, or found at an overflow): tell the ONE feed whose
 *  directory fired.
 *
 *  The key is forgotten by the FIRST feed to hear the delete (a sequence
 *  above what the follower applied, hear_delete_signal()): out of the
 *  cache the feeds share, its segments, and the watermark of every feed.
 *  A feed that hears it later leaves all that alone: the key may have come
 *  back meanwhile, loaded by a feed that heard its new record -- and a new
 *  record seeds the watermark of every feed that wants the key. Up to
 *  7.25.20 every feed that heard a delete forgot the key: a slow one took
 *  the live key out of the cache and dropped its own fresh watermark.
 *
 *  In a MASTER nothing is forgotten here: tranger2_delete_key() forgot the
 *  key (cache, segments, every watermark) when it deleted it, and the
 *  master's own rt_disk feeds (a configuration of tests: a master feeds
 *  its lists from memory) hear only that delete, maybe after the master
 *  wrote the key again. Up to 7.25.20 that echo took the live key out of
 *  the master's cache.
 ***************************************************************************/
PRIVATE void client_key_deleted(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *deleted_key,
    delete_heard_t heard
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);

    if(json_is_true(json_object_get(tranger, "master"))) {
        heard = DELETE_KNOWN;   // forgotten by tranger2_delete_key() already
    } else {
        /*
         *  The files of the key are gone: the descriptors the follower
         *  holds on them go too, as the master's in tranger2_delete_key().
         *  Kept, the key written again in the same file (one a day is the
         *  usual mask) was read through the old file's descriptor: its
         *  first record with the OLD content, the rest a short read
         *  ("Cannot read record metadata") and lost. A feed that pays may
         *  find files of the key born again open: they are opened again
         *  on the next read.
         */
        close_fd_rd_files(gobj, watched_topic, deleted_key);
    }
    if(heard == DELETE_FIRST_HEARD) {
        json_t *cache = json_object_get(watched_topic, "cache");
        if(cache) {
            json_object_del(cache, deleted_key);
        }
        forget_segments_of_key(watched_topic, deleted_key);
        int idx; json_t *disk_;
        json_array_foreach(json_object_get(watched_topic, "disks"), idx, disk_) {
            json_t *published = json_object_get(disk_, "published");
            if(published) {
                json_object_del(published, deleted_key);
            }
        }
    }

    if(disk) {
        fire_key_deleted_to_feed(tranger, watched_topic, disk, deleted_key);
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no rt_disk feed owns this watcher",
            "deleted_key",  "%s", deleted_key,
            "path",         "%s", fs_event->path,
            NULL
        );
    }
}

/***************************************************************************
 *  CLIENT: the rt_disk feed whose directory the watcher watches
 ***************************************************************************/
PRIVATE json_t *feed_of_watcher(
    json_t *watched_topic,
    fs_event_t *fs_event
)
{
    int idx; json_t *disk;
    json_array_foreach(json_object_get(watched_topic, "disks"), idx, disk) {
        fs_event_t *fs = (fs_event_t *)(uintptr_t)json_integer_value(
            json_object_get(disk, "fs_event_client")
        );
        if(fs == fs_event) {
            return disk;
        }
    }
    return NULL;
}

/***************************************************************************
 *  CLIENT: a feed heard the signal of the master's delete `seq` of `ref`
 *  (key_delete_ref()). Every feed of the topic hears each delete once,
 *  each from its own watcher, but the cache they share forgets the key
 *  with the FIRST one. The master's order says which one that is: the
 *  follower keeps, per key, the highest sequence it applied
 *  (`deletes_applied`, on the topic). A signal above it is a delete not
 *  applied yet (DELETE_FIRST_HEARD); one at or below it, a delete another
 *  feed heard first, or this one again (DELETE_KNOWN). However late a feed
 *  hears a signal, and whenever it was opened, the sequence tells it.
 *
 *  A feed told at its last overflow the deletes of some keys, each up to
 *  the master's sequence then (`deletes_told`, {ref: seq}): a signal of
 *  one of those heard after, queued behind the overflow, is not told again
 *  (DELETE_TOLD). A signal above every one of them says the feed is past
 *  what was queued behind that overflow (signals come in order): the set
 *  goes. The deletes not told there (of a key on disk again, or that no
 *  feed had heard) are told by their signal, as any other.
 *
 *  Each feed hears the signals in the master's order (the master signals
 *  a delete to every feed before the next one), so the last one it heard
 *  (`delete_seq_heard`) says that it will hear none below: what was
 *  applied below every feed's is never asked again (prune_deletes_applied()).
 *
 *  Up to 7.25.22 a signal carried no order, and a delete was matched by
 *  its place in each feed's queue: a second delete of a key could be taken
 *  for the first, and a feed opened after the first feed heard a delete
 *  took its signal for a new one -- the key forgotten again (a key written
 *  again meanwhile went with it) and a debt left that no signal paid.
 ***************************************************************************/
PRIVATE delete_heard_t hear_delete_signal(
    json_t *topic,
    json_t *disk,
    const char *ref,
    json_int_t seq
)
{
    /*
     *  Where the feed is in the master's order moves with every signal it
     *  hears, told ones included: a feed that heard only told signals would
     *  hold every delete in `deletes_applied` for good
     *  (prune_deletes_applied())
     */
    if(seq > json_integer_value(json_object_get(disk, "delete_seq_heard"))) {
        json_object_set_new(disk, "delete_seq_heard", json_integer(seq));
    }
    if(seq > json_integer_value(json_object_get(topic, "delete_seq_max"))) {
        json_object_set_new(topic, "delete_seq_max", json_integer(seq));
    }

    json_t *told = json_object_get(disk, "deletes_told");
    if(told) {
        if(seq <= json_integer_value(json_object_get(told, ref))) {
            return DELETE_TOLD;
        }
        if(seq > json_integer_value(json_object_get(disk, "deletes_told_upto"))) {
            json_object_del(disk, "deletes_told");
            json_object_del(disk, "deletes_told_upto");
        }
    }

    json_t *applied = json_object_get(topic, "deletes_applied");
    if(!applied) {
        applied = json_object();
        json_object_set_new(topic, "deletes_applied", applied);
    }
    if(seq <= json_integer_value(json_object_get(applied, ref))) {
        return DELETE_KNOWN;
    }
    json_object_set_new(applied, ref, json_integer(seq));
    return DELETE_FIRST_HEARD;
}

/***************************************************************************
 *  CLIENT: the key a delete ref names (key_delete_ref()): the ref itself,
 *  or, for `/<sha256>`, the key it was named for when the delete was
 *  applied (`delete_ref_keys`, name_delete_ref()), else the key of the
 *  cache with that hash -- and then the name is kept, for the feeds that
 *  hear the delete after the cache forgot the key. FALSE: a key too long
 *  for its signal's name that the follower does not hold (there is nothing
 *  of it to forget, nor to tell: no feed had its records).
 *
 *  Up to the release that brought the hash, only the cache was looked at:
 *  the first feed forgot the key, and every other feed found no key and
 *  was not told.
 ***************************************************************************/
PRIVATE BOOL key_of_delete_ref(json_t *topic, const char *ref, char *bf, size_t bfsize)
{
    if(ref[0] != '/') {
        snprintf(bf, bfsize, "%s", ref);
        return TRUE;
    }
    const char *named = json_string_value(
        json_object_get(json_object_get(topic, "delete_ref_keys"), ref)
    );
    if(named) {
        snprintf(bf, bfsize, "%s", named);
        return TRUE;
    }
    const char *key = long_key_of_ref(topic, ref);
    if(!key) {
        return FALSE;
    }
    snprintf(bf, bfsize, "%s", key);
    name_delete_ref(topic, ref, key);
    return TRUE;
}

/***************************************************************************
 *  CLIENT: the long key of the cache that a `/<sha256>` ref names, NULL
 *  when none does. The refs of the long keys of the cache
 *  (`long_key_refs`, {ref: key}) are made again from the cache when a ref
 *  is not among them -- each key hashed once in its life
 *  (`long_key_hashes`, {key: ref}), not once per signal; the keys gone
 *  from the cache leave both with the remake.
 ***************************************************************************/
PRIVATE const char *long_key_of_ref(json_t *topic, const char *ref)
{
    json_t *cache = json_object_get(topic, "cache");
    json_t *index = json_object_get(topic, "long_key_refs");
    const char *key = json_string_value(json_object_get(index, ref));
    if(!key || !json_object_get(cache, key)) {
        json_t *hashes = json_object_get(topic, "long_key_hashes");
        json_t *new_index = json_object();
        json_t *new_hashes = json_object();
        const char *key_; json_t *v;
        json_object_foreach(cache, key_, v) {
            if(strlen(key_) <= DELETE_SIGNAL_MAX_KEY) {
                continue;
            }
            const char *known = json_string_value(json_object_get(hashes, key_));
            char ref_[NAME_MAX+2];
            if(known) {
                snprintf(ref_, sizeof(ref_), "%s", known);
            } else {
                key_delete_ref(key_, ref_, sizeof(ref_));
            }
            json_object_set_new(new_index, ref_, json_string(key_));
            json_object_set_new(new_hashes, key_, json_string(ref_));
        }
        json_object_set_new(topic, "long_key_refs", new_index);
        json_object_set_new(topic, "long_key_hashes", new_hashes);
        key = json_string_value(json_object_get(new_index, ref));
    }
    return key;
}

/***************************************************************************
 *  CLIENT: keep the key a `/<sha256>` ref names while its delete is in
 *  `deletes_applied` (prune_deletes_applied() lets both go together).
 *  A short key is its own ref: nothing to keep.
 ***************************************************************************/
PRIVATE void name_delete_ref(json_t *topic, const char *ref, const char *key)
{
    if(ref[0] != '/') {
        return;
    }
    json_t *names = json_object_get(topic, "delete_ref_keys");
    if(!names) {
        names = json_object();
        json_object_set_new(topic, "delete_ref_keys", names);
    }
    json_object_set_new(names, ref, json_string(key));
}

/***************************************************************************
 *  MASTER: the key was deleted here, with sequence `seq`, and the master's
 *  own watched rt_disk feeds (a configuration of tests) hear it from their
 *  directories, like a follower's. The master forgot the key at once: the
 *  delete is applied, so no signal of it is a new delete -- it would take
 *  the key out of the cache after the master wrote it again.
 ***************************************************************************/
PRIVATE void apply_delete_made_here(json_t *topic, const char *key, json_int_t seq)
{
    BOOL watched = FALSE;
    int idx; json_t *disk;
    json_array_foreach(json_object_get(topic, "disks"), idx, disk) {
        if(json_integer_value(json_object_get(disk, "fs_event_client"))) {
            watched = TRUE;
            break;
        }
    }
    if(!watched) {
        return; // nobody hears it here: nothing to keep
    }
    char ref[NAME_MAX+2];
    key_delete_ref(key, ref, sizeof(ref));
    json_t *applied = json_object_get(topic, "deletes_applied");
    if(!applied) {
        applied = json_object();
        json_object_set_new(topic, "deletes_applied", applied);
    }
    json_object_set_new(applied, ref, json_integer(seq));
    name_delete_ref(topic, ref, key);
}

/***************************************************************************
 *  CLIENT: a feed was just watched. The signals it can hear were made
 *  after, or while it was being watched: the delete in flight then is the
 *  last one another feed may have heard already (`delete_seq_max`), and
 *  none below it can reach this feed.
 ***************************************************************************/
PRIVATE void start_feed_delete_seq(json_t *topic, json_t *disk)
{
    json_int_t max = json_integer_value(json_object_get(topic, "delete_seq_max"));
    json_object_set_new(disk, "delete_seq_heard", json_integer(max > 0? max - 1 : 0));
    json_object_del(disk, "deletes_told");
    json_object_del(disk, "deletes_told_upto");
}

/***************************************************************************
 *  CLIENT: forget the deletes no feed can hear again: every watched feed
 *  hears the signals in order, so a delete at or below the lowest
 *  `delete_seq_heard` reaches none of them. With no watched feed, below
 *  what a feed opened now could hear (start_feed_delete_seq()). It keeps
 *  `deletes_applied` as short as the deletes in flight.
 ***************************************************************************/
PRIVATE void prune_deletes_applied(json_t *topic)
{
    json_t *applied = json_object_get(topic, "deletes_applied");
    if(json_object_size(applied) == 0) {
        json_object_del(topic, "delete_ref_keys");
        return;
    }
    BOOL any = FALSE;
    json_int_t lowest = 0;
    int idx; json_t *disk;
    json_array_foreach(json_object_get(topic, "disks"), idx, disk) {
        if(!json_integer_value(json_object_get(disk, "fs_event_client"))) {
            continue;
        }
        json_int_t heard = json_integer_value(json_object_get(disk, "delete_seq_heard"));
        if(!any || heard < lowest) {
            lowest = heard;
        }
        any = TRUE;
    }
    if(!any) {
        json_int_t max = json_integer_value(json_object_get(topic, "delete_seq_max"));
        lowest = max > 0? max - 1 : 0;
    }
    const char *ref; json_t *v; void *tmp;
    json_object_foreach_safe(applied, tmp, ref, v) {
        if(json_integer_value(v) <= lowest) {
            json_object_del(applied, ref);
        }
    }
    json_object_foreach_safe(json_object_get(topic, "delete_ref_keys"), tmp, ref, v) {
        if(!json_object_get(applied, ref)) {
            json_object_del(json_object_get(topic, "delete_ref_keys"), ref);
        }
    }
}

/***************************************************************************
 *  CLIENT: who a directory is (inode and birth), to tell it from another
 *  made under the same path. The birth is left -1 where the filesystem
 *  does not keep it, and where statx() is refused (EPERM from a seccomp
 *  profile, ENOSYS): the identity is then lstat()'s inode alone.
 *
 *  FALSE when the directory is gone (ENOENT, ENOTDIR: nothing to read in
 *  it, in silence), or when it cannot be known: logged, once per errno in
 *  a row. The cause is left in errno: for a passing one the caller owes
 *  the read of the directory (owe_key_dir_scan()).
 ***************************************************************************/
PRIVATE BOOL no_btime_said = FALSE;   // the warning of a filesystem with no birth, once per process
PRIVATE int dir_identity_errno_said = 0;

PRIVATE BOOL dir_identity(const char *path, json_int_t *ino, json_int_t *bsec, json_int_t *bnsec)
{
    struct statx stx;
    BOOL have_btime = FALSE;
    if(statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_INO|STATX_BTIME, &stx) == 0) {
        *ino = (json_int_t)stx.stx_ino;
        if(stx.stx_mask & STATX_BTIME) {
            have_btime = TRUE;
            *bsec = (json_int_t)stx.stx_btime.tv_sec;
            *bnsec = (json_int_t)stx.stx_btime.tv_nsec;
        }
    } else {
        struct stat st;
        int err = errno;
        if((err == EPERM || err == ENOSYS) && lstat(path, &st) == 0) {
            *ino = (json_int_t)st.st_ino;
        } else {
            if(err == EPERM || err == ENOSYS) {
                err = errno;    // of the lstat()
            }
            if(err == ENOENT || err == ENOTDIR) {
                errno = err;
                return FALSE;   // gone: nothing to read in it
            }
            if(err != dir_identity_errno_said) {
                dir_identity_errno_said = err;
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot tell which directory a key directory is: it is not read now; for a passing cause (EIO, ENOMEM...) its read is owed to the next batch of events of the feed (said once per errno in a row)",
                    "path",         "%s", path,
                    "errno",        "%d", err,
                    "serrno",       "%s", strerror(err),
                    NULL
                );
            }
            errno = err;
            return FALSE;
        }
    }
    dir_identity_errno_said = 0;

    if(!have_btime) {
        *bsec = -1;
        *bnsec = -1;
        if(!no_btime_said) {
            /*
             *  Some NFS, ext4 with 128-byte inodes: the identity is the
             *  inode alone, and an inode freed by a delete can be given to
             *  the key written again. Said, once: up to 7.25.21 nothing did.
             */
            no_btime_said = TRUE;
            gobj_log_warning(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "No birth time of a directory (the filesystem keeps none, or statx() is refused): a key deleted and written again may not be told from the old one by a follower",
                "path",         "%s", path,
                NULL
            );
        }
    }
    return TRUE;
}

/***************************************************************************
 *  CLIENT: scan a key directory and hand its records, if it is still the
 *  directory `seen` (looked at before the end of the queue was asked:
 *  place_new_key_dir_scans()). Gone: nothing in it. Another one: it is
 *  read by its own IN_CREATE, after the delete of this one.
 *
 *  A read that fails for a passing cause (no descriptor, no memory, an i/o
 *  error) is OWED (owe_key_dir_scan()): its links stay, and the master
 *  links a file once, so nothing else would bring them back.
 *  Returns 0, or -1 (logged) with the cause in errno.
 ***************************************************************************/
PRIVATE int scan_key_dir(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *key,
    uint64_t at,
    const dir_id_t *seen
)
{
    char key_[NAME_MAX+1];
    snprintf(key_, sizeof(key_), "%s", key);
    int ret;
    if(seen->wd >= 0) {
        /*
         *  The very directory looked at, through its descriptor: one made
         *  since under its path is not reached
         */
        int dir_fd = fs_watcher_dir_fd(fs_event, (int)seen->wd);
        struct stat st;
        if(dir_fd < 0 || fstat(dir_fd, &st) < 0 || st.st_nlink == 0) {
            return 0; // gone: the signal of a delete, or deleted since
        }
        ret = scan_key_dir_by_fd(gobj, tranger, watched_topic, fs_event, dir_fd, key_);
    } else {
        /*
         *  Watched by its path (its descriptor could not be opened then):
         *  opened now, and read through that descriptor if it is the
         *  directory seen -- the one opened, not one made since under the
         *  path. Up to 7.27.6 it was listed by path, and a listing that
         *  failed (EMFILE) left its links for good.
         */
        char key_dir[PATH_MAX];
        if(!build_path(key_dir, sizeof(key_dir), fs_event->path, key, NULL)) {
            return -1; // Error already logged
        }
        int dir_fd = open(key_dir, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if(dir_fd < 0) {
            int err = errno;
            if(err == ENOENT || err == ENOTDIR) {
                return 0; // gone: the signal of a delete, or deleted since
            }
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open a key directory to read its links",
                "path",         "%s", key_dir,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
            ret = -1;
            errno = err;
        } else {
            dir_id_t now;
            struct stat st;
            if(!dir_identity(key_dir, &now.ino, &now.bsec, &now.bnsec)) {
                ret = errno_is_transient(errno)? -1 : 0;    // gone, or logged
            } else if(fstat(dir_fd, &st) < 0 || (json_int_t)st.st_ino != now.ino ||
                    now.ino != seen->ino || now.bsec != seen->bsec || now.bnsec != seen->bnsec) {
                ret = 0;    // another directory: its own IN_CREATE reads it
            } else {
                ret = scan_key_dir_by_fd(gobj, tranger, watched_topic, fs_event, dir_fd, key_);
            }
            int err = errno;
            close(dir_fd);
            errno = err;
        }
    }
    if(ret < 0) {
        int err = errno;
        if(errno_is_transient(err)) {
            owe_key_dir_scan(watched_topic, fs_event, key_, seen, FALSE, err);
        }
        errno = err;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  CLIENT: a key directory was made in disks/<rt_id>/ (its IN_CREATE at
 *  `at`), or is met by the pass after an overflow: what it holds is read
 *  when the stream is past every event queued by now, not now.
 *
 *  What it holds NOW may be younger than this place of the stream. The
 *  master signals a delete to a feed without the key's directory by making
 *  it and removing it, and if it wrote the key again before the follower
 *  read that signal, the directory is there again with the NEW key's
 *  links, while the delete is still queued. Read at the signal's place,
 *  the new key's file was taken against the OLD key's cell of the cache:
 *  one new record was never handed, five came as rowids 4 and 5, and the
 *  delete heard after took the live key out of the cache. Up to 7.25.20 it
 *  was so (and so after an overflow, the pass reading a key born again
 *  while its delete waited behind the overflow).
 *
 *  The master is one process, and writes the key again only after it
 *  signalled this feed: every event that can still remove the directory
 *  read here is queued by now. So the directory is noted here
 *  (`scans_new`); at the end of the batch, or of the slice of the pass,
 *  each directory noted is looked at (inode and birth) and THEN where the
 *  queued events end is asked (place_new_key_dir_scans()); its scan waits
 *  until the stream is past that end (`scans_pending` / `scans_order`,
 *  done by run_due_key_dir_scans() at the first event or batch end past
 *  it); a delete of the key heard before drops it (the directory's own
 *  IN_CREATE, later, reads it); and it reads the directory only if it is
 *  still the one looked at. Only with nothing queued after the batch does
 *  it read at once, and then too only the directory looked at. A link
 *  heard meanwhile in the directory is left to its scan
 *  (key_dir_scan_waits()). For ANY key: a key the follower never saw may
 *  have been born, deleted and written again in the part of the stream not
 *  read yet, and a key may be deleted and written again more than once
 *  there -- read early, its records came before a delete still ahead of
 *  them ([R1 DEL], [DEL R1 DEL]), and that delete took the live key out of
 *  the cache (a key not in the cache and not owed was read at once, up to
 *  7.25.20). The watch of the directory is already set (fs_watcher), so a
 *  link made from now on has its own IN_CREATE. A flood of new keys pays a
 *  note per key and one FIONREAD per batch -- none while its backlog is
 *  deep: the notes wait, and an overflow in that backlog drops them (the
 *  pass reads the directories) -- and a stat and an entry for each
 *  directory that has to wait.
 ***************************************************************************/
PRIVATE void defer_key_dir_scan(
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *key,
    uint64_t at,
    int wd      // the watch of the directory: -1 if it was gone at its IN_CREATE
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    if(!disk) {
        return; // the feed is gone
    }
    json_t *fresh = json_object_get(disk, "scans_new");
    if(!fresh) {
        fresh = json_object();
        json_object_set_new(disk, "scans_new", fresh);
    }
    char note[2*21];   // "<at> <wd>"
    snprintf(note, sizeof(note), "%" PRIu64 " %d", at, wd);
    json_object_set_new(fresh, key, json_string(note));
}

#define SCANS_POSTPONE_BYTES    (256*1024)  // a backlog deeper than this: notes wait
#define SCANS_POSTPONE_NOTES    (128*1024)  // up to this many
#define SCANS_PLACE_CHUNK       256         // directories looked at, then one question

/***************************************************************************
 *  CLIENT: the batch (or the slice of the pass) is over: the key
 *  directories noted in it are placed. Each one is looked at first (who it
 *  is), and then where the events queued by now end is asked, once for a
 *  chunk of them -- FIONREAD walks the whole queue, and asked per directory
 *  it made a flood of new keys quadratic (18 s of a drain of 21). In that
 *  order: whatever the master does to a directory after it was looked at
 *  is either queued before that end or makes it another directory, which
 *  is not read. A directory gone is forgotten (the signal of a delete);
 *  with nothing queued after the batch it is read now; else it waits
 *  (scans_pending, scans_order).
 ***************************************************************************/
PRIVATE void place_new_key_dir_scans(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    uint64_t reached
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    json_t *fresh = json_object_get(disk, "scans_new");
    if(!fresh) {
        return; // the common case
    }
    /*
     *  A deep backlog: every directory noted would wait for all of it. The
     *  notes wait instead (cheaply: a number each), until the stream is
     *  past the end the backlog had when it was found deep, and are placed
     *  then whatever the backlog is (a follower that stays behind still
     *  reads its new keys, a backlog later). Later is always safe: an end
     *  asked later covers more. Meanwhile the queue is not asked again
     *  (FIONREAD walks it whole). A flood of new keys that overflows drops
     *  its notes at the overflow, which is in that backlog (the pass reads
     *  the directories): placed, each cost a stat and two entries for
     *  nothing -- half of the placements of a 69632-key flood.
     */
    json_t *jn_postponed = json_object_get(disk, "scans_postponed_until");
    if(jn_postponed && json_object_size(fresh) < SCANS_POSTPONE_NOTES &&
            reached < (uint64_t)json_integer_value(jn_postponed)) {
        return;
    }
    if(json_object_size(fresh) == 0) {
        json_object_del(disk, "scans_new");     // all dropped by deletes
        return;
    }

    /*
     *  Who each directory is, looked at BEFORE the end of the queue is
     *  asked: what the master did to it before the question is queued
     *  before that end, and the scan reads it only if it is still the one
     *  looked at.
     *  Looked at after the question, a key deleted and written again in
     *  between -- the scans and the record callbacks of the keys before it
     *  in the batch run there -- was read as the NEW directory while its
     *  delete was queued past the end ([R1 DEL], the key out of the cache).
     *  In chunks: a look, the question, the placement.
     */
    seen_dir_t seen[SCANS_PLACE_CHUNK];
    BOOL first_chunk = TRUE;
    void *it = json_object_iter(fresh);
    while(it) {
        void *it_chunk = it;
        size_t n_seen = 0;
        for(; it && n_seen < SCANS_PLACE_CHUNK; it = json_object_iter_next(fresh, it)) {
            /*
             *  The directory looked at is the one of its watch (the inode
             *  of its descriptor): there, or gone. Without a descriptor, by
             *  its path: inode and birth (ext4 on 6.x kernels can give a
             *  directory made again both of the old one).
             */
            unsigned long long at_ = 0;
            int wd = -1;
            sscanf(json_string_value(json_object_iter_value(it))? json_string_value(json_object_iter_value(it)) : "",
                "%llu %d", &at_, &wd);
            memset(&seen[n_seen], 0, sizeof(seen[n_seen]));
            seen[n_seen].id.wd = wd;
            int dir_fd = wd >= 0? fs_watcher_dir_fd(fs_event, wd) : -1;
            if(dir_fd >= 0) {
                struct stat st;
                seen[n_seen].alive = fstat(dir_fd, &st) == 0 && st.st_nlink > 0;
            } else if(wd >= 0 && errno == ENOTSUP) {
                char key_dir[PATH_MAX];
                seen[n_seen].id.wd = -1;
                seen[n_seen].alive = build_path(key_dir, sizeof(key_dir), fs_event->path,
                        json_object_iter_key(it), NULL) &&
                    dir_identity(key_dir, &seen[n_seen].id.ino, &seen[n_seen].id.bsec,
                        &seen[n_seen].id.bnsec);
                if(!seen[n_seen].alive && errno_is_transient(errno)) {
                    /*
                     *  Not known who it is (logged): looked at again
                     *  later, through its watch
                     */
                    dir_id_t watch = {wd, 0, 0, 0};
                    owe_key_dir_scan(watched_topic, fs_event, json_object_iter_key(it),
                        &watch, TRUE, errno);
                }
            } else {
                seen[n_seen].alive = FALSE;     // gone at its IN_CREATE, or since
            }
            n_seen++;
        }
        uint64_t until = fs_queued_events_end(fs_event);
        if(first_chunk) {
            first_chunk = FALSE;
            if(!jn_postponed && json_object_size(fresh) < SCANS_POSTPONE_NOTES &&
                    until - reached > SCANS_POSTPONE_BYTES) {
                json_object_set_new(disk, "scans_postponed_until", json_integer((json_int_t)until));
                return;
            }
            json_object_del(disk, "scans_postponed_until");
            json_incref(fresh);
            json_object_del(disk, "scans_new");
        }

        void *it_ = it_chunk;
        for(size_t i = 0; i < n_seen; i++, it_ = json_object_iter_next(fresh, it_)) {
            if(fs_event->stop_requested || !disk) {
                json_decref(fresh);
                return;     // a callback closed the feed
            }
            if(!seen[i].alive) {
                continue;   // gone at the look: the signal of a delete, nothing in it
            }
            const char *key = json_object_iter_key(it_);
            unsigned long long at_ = 0;
            sscanf(json_string_value(json_object_iter_value(it_))? json_string_value(json_object_iter_value(it_)) : "",
                "%llu", &at_);
            uint64_t at = (uint64_t)at_;
            if(until <= reached) {
                scan_key_dir(gobj, tranger, watched_topic, fs_event, key, at, &seen[i].id);
                disk = feed_of_watcher(watched_topic, fs_event);    // a callback may have closed the feed
                continue;
            }
            place_key_dir_scan(disk, key, at, until, &seen[i].id);
        }
    }
    json_decref(fresh);
}

/***************************************************************************
 *  CLIENT: the scan of a key directory waits until the stream is past
 *  `until`
 ***************************************************************************/
PRIVATE void place_key_dir_scan(
    json_t *disk,
    const char *key,
    uint64_t at,
    uint64_t until,
    const dir_id_t *seen
)
{
    /*
     *  By key (a delete drops it), and in the order they come due: the end
     *  of the stream only grows, so the order of arrival is that order,
     *  and a flood of new keys costs one look at the head per event
     */
    json_t *pending = json_object_get(disk, "scans_pending");
    json_t *order = json_object_get(disk, "scans_order");
    if(!pending || !order) {
        pending = json_object();
        order = json_array();
        json_object_set_new(disk, "scans_pending", pending);
        json_object_set_new(disk, "scans_order", order);
        json_object_set_new(disk, "scans_order_next", json_integer(0));
    }
    /*
     *  Two strings per directory, not two json containers: a flood notes
     *  them by the tens of thousands
     */
    char entry[6*21];   // six 64-bit numbers of up to 20 characters, a blank or the NUL after each
    int written = snprintf(entry, sizeof(entry), "%" PRIu64 " %" PRIu64 " %" PRId64 " %" PRId64 " %" PRId64 " %" PRId64,
        until, at, (int64_t)seen->wd, (int64_t)seen->ino, (int64_t)seen->bsec, (int64_t)seen->bnsec);
    if(written < 0 || (size_t)written >= sizeof(entry)) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The scan of a key directory cannot be noted (its note does not fit): its records are not read",
            "key",          "%s", key,
            NULL
        );
        return;
    }
    json_object_set_new(pending, key, json_string(entry));
    char head[NAME_MAX + 32];
    snprintf(head, sizeof(head), "%" PRIu64 " %s", until, key);
    json_array_append_new(order, json_string(head));
}

/***************************************************************************
 *  CLIENT: the stream of the feed reached `reached`: the scans waiting for
 *  it are done, each if its directory is still the one seen when it was
 *  deferred (another made since under the path is read by its own
 *  IN_CREATE).
 ***************************************************************************/
PRIVATE void run_due_key_dir_scans(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event,
    uint64_t reached
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    json_t *order = json_object_get(disk, "scans_order");
    if(!order) {
        return; // the common case
    }
    /*
     *  `scans_order_next` is the head: an array shifted at each one done
     *  is quadratic in a flood of new keys (69632 of them after an
     *  overflow); the part done is cut off now and then. An entry of
     *  the order is "<until> <key>"; `scans_pending` holds for the key
     *  "<until> <at> <wd> <inode> <birth sec> <birth nsec>" of its live entry (a
     *  delete drops it, a later note replaces it).
     */
    size_t next = (size_t)json_integer_value(json_object_get(disk, "scans_order_next"));
    size_t first = next;
    while(next < json_array_size(order) && !fs_event->stop_requested) {
        const char *head = json_string_value(json_array_get(order, next));
        char *rest = NULL;
        uint64_t until = strtoull(head? head : "", &rest, 10);
        if(until > reached) {
            break;  // the rest come due later
        }
        next++;
        if(!rest || *rest != ' ') {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "bad entry in the order of the key directory scans",
                "entry",        "%s", head? head : "",
                NULL
            );
            continue;
        }
        char key_[NAME_MAX+1];
        snprintf(key_, sizeof(key_), "%s", rest + 1);
        json_t *pending = json_object_get(disk, "scans_pending");
        const char *entry = json_string_value(json_object_get(pending, key_));
        uint64_t until_ = 0, at = 0;
        int64_t wd = -1, ino = 0, bsec = 0, bnsec = 0;
        if(!entry) {
            continue;   // dropped by a delete
        }
        if(sscanf(entry, "%" SCNu64 " %" SCNu64 " %" SCNd64 " %" SCNd64 " %" SCNd64 " %" SCNd64,
                &until_, &at, &wd, &ino, &bsec, &bnsec) != 6) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "bad pending scan of a key directory",
                "key",          "%s", key_,
                "entry",        "%s", entry,
                NULL
            );
            json_object_del(pending, key_);
            continue;
        }
        if(until_ != until) {
            continue;   // noted again later: that entry of the order reads it
        }
        json_object_del(pending, key_);

        dir_id_t seen = {(json_int_t)wd, (json_int_t)ino, (json_int_t)bsec, (json_int_t)bnsec};
        json_object_set_new(disk, "scans_order_next", json_integer((json_int_t)next));
        scan_key_dir(gobj, tranger, watched_topic, fs_event, key_, at, &seen);
        disk = feed_of_watcher(watched_topic, fs_event);    // a callback may have closed the feed
        order = json_object_get(disk, "scans_order");
        if(!order) {
            return;
        }
    }
    if(next == first) {
        return;
    }
    if(next >= json_array_size(order)) {
        json_object_del(disk, "scans_order");
        json_object_del(disk, "scans_order_next");
        json_object_del(disk, "scans_pending");
    } else if(next > 1024 && next > json_array_size(order)/2) {
        json_t *rest = json_array();
        for(size_t i = next; i < json_array_size(order); i++) {
            json_array_append(rest, json_array_get(order, i));
        }
        json_object_set_new(disk, "scans_order", rest);
        json_object_set_new(disk, "scans_order_next", json_integer(0));
    } else {
        json_object_set_new(disk, "scans_order_next", json_integer((json_int_t)next));
    }
}

/***************************************************************************
 *  CLIENT: the scan of the key's directory is noted, waits, or is owed: a
 *  link heard in it is left to that scan, which reads every link of the
 *  directory in order (read at its own event, a later file came before
 *  the ones the scan owes)
 ***************************************************************************/
PRIVATE BOOL key_dir_scan_waits(
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *key
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    if(json_object_get(json_object_get(disk, "scans_new"), key)) {
        return TRUE;
    }
    if(json_object_get(json_object_get(disk, "scans_pending"), key)) {
        return TRUE;
    }
    if(json_object_get(json_object_get(disk, "scans_owed"), key)) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  CLIENT: a key directory could not be read for a passing cause (no
 *  descriptor, no memory, an i/o error: errno_is_transient()): its links
 *  stay, and nothing brings them back by itself -- the master links a file
 *  once (only if the link is not there), so the key's next records in the
 *  same file make no event, and the key waited for its next FILE (a new
 *  day) or for the feed to be opened again. Up to 7.27.6 it was so: a
 *  follower out of descriptors for a moment kept every key it failed on
 *  behind the master for good.
 *
 *  The read is OWED (`scans_owed`, by key: `<relook> <wd> <ino> <birth sec>
 *  <birth nsec>`, the directory seen) and tried again at the end of the
 *  next batch of events of the feed (run_owed_key_dir_scans()). No timer:
 *  a feed that hears no event at all keeps it owed until it hears one --
 *  a record of any key that makes a link, a new file, a delete, the echo
 *  of a link it consumes itself. `relook`: who the directory is was not
 *  known (dir_identity() failed): it is looked at again, as a directory
 *  just met (defer_key_dir_scan(), through its watch `wd`).
 *
 *  Said once per feed while it owes reads, then once more when it owes
 *  none (every failure is logged where it happens).
 ***************************************************************************/
PRIVATE void owe_key_dir_scan(
    json_t *watched_topic,
    fs_event_t *fs_event,
    const char *key,
    const dir_id_t *seen,
    BOOL relook,
    int err
)
{
    if(fs_event->stop_requested) {
        return; // a callback closed the feed
    }
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    if(!disk) {
        return; // the feed is gone
    }
    char entry[5*21];   // five numbers of up to 20 characters, a blank or the NUL after each
    snprintf(entry, sizeof(entry), "%d %" PRId64 " %" PRId64 " %" PRId64 " %" PRId64,
        relook? 1 : 0, (int64_t)seen->wd, (int64_t)seen->ino, (int64_t)seen->bsec, (int64_t)seen->bnsec);
    json_t *owed = json_object_get(disk, "scans_owed");
    if(!owed) {
        owed = json_object();
        json_object_set_new(disk, "scans_owed", owed);
    }
    json_object_set_new(owed, key, json_string(entry));

    if(!json_object_get(disk, "scans_owed_said")) {
        json_object_set_new(disk, "scans_owed_said", json_true());
        gobj_log_warning(fs_event->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "rt_disk feed: a key directory could not be read for a passing cause, its read is owed to the end of the next batch of events of the feed (the next ones not said)",
            "topic_name",   "%s", tranger2_topic_name(watched_topic),
            "rt_id",        "%s", json_string_value(json_object_get(disk, "id")),
            "key",          "%s", key,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
    }
}

/***************************************************************************
 *  CLIENT: the end of a batch (or of a slice of the pass): the reads owed
 *  (owe_key_dir_scan()) are tried again, each if its directory is still
 *  the one seen. The first that fails again for a passing cause ends the
 *  round: the cause is still there, and the rest wait for the next batch
 *  (one failure logged per batch, not one per key). A key whose scan is
 *  noted or waits is read by that scan.
 ***************************************************************************/
PRIVATE void run_owed_key_dir_scans(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    json_t *owed = json_object_get(disk, "scans_owed");
    if(!owed && !json_object_get(disk, "scans_owed_said")) {
        return; // the common case
    }

    if(owed) {
        json_incref(owed);
        json_object_del(disk, "scans_owed");   // a read that fails again owes itself anew
        BOOL failed_again = FALSE;
        const char *key; json_t *jn_entry;
        json_object_foreach(owed, key, jn_entry) {
            if(fs_event->stop_requested) {
                break;  // a callback closed the feed
            }
            disk = feed_of_watcher(watched_topic, fs_event);
            if(!disk) {
                break;  // the feed is gone
            }
            if(failed_again) {
                json_t *again = json_object_get(disk, "scans_owed");
                if(!again) {
                    again = json_object();
                    json_object_set_new(disk, "scans_owed", again);
                }
                json_object_set(again, key, jn_entry);
                continue;
            }
            if(key_dir_scan_waits(watched_topic, fs_event, key)) {
                continue;   // its scan, noted or waiting, reads it
            }
            int relook = 0;
            int64_t wd = -1, ino = 0, bsec = 0, bnsec = 0;
            const char *entry = json_string_value(jn_entry);
            if(!entry || sscanf(entry, "%d %" SCNd64 " %" SCNd64 " %" SCNd64 " %" SCNd64,
                    &relook, &wd, &ino, &bsec, &bnsec) != 5) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "bad owed read of a key directory: not read",
                    "key",          "%s", key,
                    "entry",        "%s", entry? entry : "",
                    NULL
                );
                continue;
            }
            if(relook) {
                defer_key_dir_scan(watched_topic, fs_event, key, fs_event->offset, (int)wd);
                continue;
            }
            dir_id_t seen = {(json_int_t)wd, (json_int_t)ino, (json_int_t)bsec, (json_int_t)bnsec};
            if(scan_key_dir(gobj, tranger, watched_topic, fs_event, key, fs_event->offset, &seen) < 0 &&
                    errno_is_transient(errno)) {
                failed_again = TRUE;    // owed anew (logged): the rest wait for the next batch
            }
        }
        json_decref(owed);

        disk = feed_of_watcher(watched_topic, fs_event);
        if(fs_event->stop_requested || !disk) {
            return; // a callback closed the feed
        }
    }

    /*
     *  Read, or dropped by the deletes of their keys or by an overflow (the
     *  pass reads every directory)
     */
    if(!json_object_get(disk, "scans_owed") && json_object_get(disk, "scans_owed_said")) {
        json_object_del(disk, "scans_owed_said");
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "rt_disk feed: no read of a key directory owed any more",
            "topic_name",   "%s", tranger2_topic_name(watched_topic),
            "rt_id",        "%s", json_string_value(json_object_get(disk, "id")),
            NULL
        );
    }
}

/***************************************************************************
 *  CLIENT: the watcher lost events (inotify IN_Q_OVERFLOW): delete signals
 *  of this feed may be among them, and a signal leaves nothing behind.
 *  Every delete up to the master's sequence of now (`delete_seq.json`,
 *  read FIRST) happened before the keys/ listed next, read once -- one
 *  directory, not a stat() per key:
 *
 *    - a key in the cache and not on disk: deleted and heard by no feed
 *      yet. Forgotten here, and applied up to that sequence: its signal,
 *      when another feed hears it, is known;
 *    - a delete applied above what this feed heard: another feed heard
 *      it, and the cache forgot it then. Told to this feed, unless the key
 *      is on disk again (deleted and written again while the events were
 *      lost: it lives, nothing is said).
 *
 *  The keys told here are noted (`deletes_told`): a signal of theirs queued
 *  behind the overflow is not told again when it comes. A delete NOT told
 *  here -- of a key on disk again, or of a key in the cache and on disk
 *  that no feed had heard deleted -- is told by its signal if it is still
 *  behind the overflow (hear_delete_signal()). The records lost
 *  with the events are found by the pass of fs_watcher that follows
 *  (FS_RESCAN_DIR_TYPE): the master's hard link of an md2 stays in
 *  disks/<rt_id>/<key>/ until this reader consumes it.
 ***************************************************************************/
PRIVATE void tell_deletes_lost_in_overflow(
    hgobj gobj,
    json_t *tranger,
    json_t *watched_topic,
    fs_event_t *fs_event
)
{
    json_t *disk = feed_of_watcher(watched_topic, fs_event);
    if(!disk) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no rt_disk feed owns this watcher",
            "path",         "%s", fs_event->path,
            NULL
        );
        return;
    }
    const char *topic_dir = json_string_value(json_object_get(watched_topic, "directory"));
    char path_keys[PATH_MAX];
    if(!build_path(path_keys, sizeof(path_keys), topic_dir, "keys", NULL)) {
        return; // Error already logged
    }
    DIR *dir = opendir(path_keys);
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot list the keys: a key deleted while the events were lost is not heard",
            "path",         "%s", path_keys,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }
    json_t *on_disk = json_object();
    struct dirent *de;
    while((de = readdir(dir)) != NULL) {
        if(strcmp(de->d_name, ".")==0 || strcmp(de->d_name, "..")==0) {
            continue;
        }
        json_object_set_new(on_disk, de->d_name, json_true());
    }
    closedir(dir);

    /*
     *  The sequence AFTER the list: the master takes a delete's sequence
     *  before the key leaves keys/ (reserve_delete_seq()), so every key
     *  found missing was deleted at or below it. Read before, a key removed
     *  in between was applied one below its delete, and its signal taken
     *  for a second one
     */
    json_int_t now_seq = read_delete_seq(gobj, watched_topic);
    if(now_seq < 0) {
        JSON_DECREF(on_disk)
        return; // Error already logged
    }

    json_t *cache = json_object_get(watched_topic, "cache");
    json_t *applied = json_object_get(watched_topic, "deletes_applied");
    if(!applied) {
        applied = json_object();
        json_object_set_new(watched_topic, "deletes_applied", applied);
    }
    json_int_t heard = json_integer_value(json_object_get(disk, "delete_seq_heard"));

    json_t *gone = json_array();
    const char *key; json_t *v;
    json_object_foreach(cache, key, v) {
        if(!json_object_get(on_disk, key)) {
            json_array_append_new(gone, json_string(key));
        }
    }
    size_t heard_by_nobody = json_array_size(gone);
    int idx; json_t *jn_key;
    json_array_foreach(gone, idx, jn_key) {
        char ref[NAME_MAX+2];
        key_delete_ref(json_string_value(jn_key), ref, sizeof(ref));
        if(json_integer_value(json_object_get(applied, ref)) < now_seq) {
            json_object_set_new(applied, ref, json_integer(now_seq));
        }
        name_delete_ref(watched_topic, ref, json_string_value(jn_key));
    }
    json_t *told_before = json_object_get(disk, "deletes_told");
    json_object_foreach(applied, key, v) {
        if(json_integer_value(v) <= heard) {
            continue;   // heard
        }
        if(json_integer_value(json_object_get(told_before, key)) >= json_integer_value(v)) {
            continue;   // told at an overflow before, its signal not heard yet
        }
        char named[NAME_MAX+2];
        if(!key_of_delete_ref(watched_topic, key, named, sizeof(named))) {
            continue;   // a key too long that the follower does not hold
        }
        if(!json_object_get(on_disk, named) && !json_object_get(cache, named)) {
            json_array_append_new(gone, json_string(named));
        }
    }
    JSON_DECREF(on_disk)

    if(json_array_size(gone) > 0) {
        json_t *told = json_object_get(disk, "deletes_told");
        if(!told) {
            told = json_object();
            json_object_set_new(disk, "deletes_told", told);
        }
        json_array_foreach(gone, idx, jn_key) {
            char ref[NAME_MAX+2];
            key_delete_ref(json_string_value(jn_key), ref, sizeof(ref));
            json_object_set_new(told, ref, json_integer(now_seq));
        }
        json_object_set_new(disk, "deletes_told_upto", json_integer(now_seq));
    }

    json_array_foreach(gone, idx, jn_key) {
        if(fs_event->stop_requested) {
            break;  // a key_deleted callback closed the feed
        }
        client_key_deleted(gobj, tranger, watched_topic, fs_event, json_string_value(jn_key),
            (size_t)idx < heard_by_nobody? DELETE_FIRST_HEARD : DELETE_KNOWN
        );
    }
    if(json_array_size(gone) > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "keys deleted while the inotify events were lost",
            "topic_name",   "%s", tranger2_topic_name(watched_topic),
            "path",         "%s", fs_event->path,
            "keys_deleted", "%d", (int)json_array_size(gone),
            NULL
        );
    }
    JSON_DECREF(gone)
    if(!fs_event->stop_requested) {
        prune_deletes_applied(watched_topic);
    }
}

/***************************************************************************
 *  CLIENT:
 ***************************************************************************/
PRIVATE int update_key_by_hard_link(
    hgobj gobj,
    json_t *tranger,
    char *path // WARNING path modified
)
{
    if(gobj_global_trace_level() & TRACE_FS) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_YEV_LOOP,
            "msg",              "%s", "CLIENT: unlink hard key and update_new_records_from_disk",
            "path",             "%s", path,
            NULL
        );
    }
    if(unlink(path)<0) { // WARNING it's a bit slow!
        if(errno == ENOENT) {
            /*
             *  Not an error: the notification was ALREADY consumed by the other
             *  path. A brand-new key reaches us twice, by construction:
             *
             *    - fs_watcher, on the IN_CREATE of the key directory, adds the
             *      watch on it FIRST and calls us AFTER (fs_watcher.c). In the
             *      window between the two, the master (another process) hard-
             *      links the .md2 inside — so the file gets its OWN IN_CREATE
             *      (FS_FILE_CREATED_TYPE -> here) *and* is found by the
             *      directory scan (scan_disks_key_for_new_file -> here).
             *
             *  Whichever runs second finds the file gone. That is the hazard
             *  the inotify(7) note quoted at FS_SUBDIR_CREATED_TYPE warns about,
             *  and the scan exists precisely to cover it — it just cannot know
             *  which files the watch will also report. Logging it as an ERROR
             *  put one in the log of every follower on every new key (an hourly
             *  bucket = an hourly error) for something that is working exactly
             *  as designed.
             *
             *  The read below still runs: it is idempotent (it publishes only
             *  the rows the cache does not have yet), so consuming twice costs
             *  a re-read and nothing else — while SKIPPING it would lose the
             *  records if the other path had unlinked and then failed.
             */
            if(gobj_global_trace_level() & TRACE_FS) {
                gobj_log_debug(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_YEV_LOOP,
                    "msg",              "%s", "CLIENT: hard link already consumed",
                    "msg2",             "%s", "💾🔶 CLIENT: hard link already consumed",
                    "path",             "%s", path,
                    NULL
                );
            }
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "unlink() FAILED",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }

    char *md2 = pop_last_segment(path);
    char *key = pop_last_segment(path);
    char *rt_id = pop_last_segment(path);
    char *disks = pop_last_segment(path);
    char *topic_name = pop_last_segment(path);
    if(strcmp(disks, "disks")!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Bad path client 2 /disks/rt_id/key/md2",
            "path",         "%s", path,
            "topic_name",   "%s", topic_name,
            "disks",        "%s", disks,
            "rt_id",        "%s", rt_id,
            "key",          "%s", key,
            "md2",          "%s", md2,
            NULL
        );
        return -1;
    }

    json_t *topic = tranger2_topic(tranger, topic_name);

    /*
     *  The `rt_id` in the path is not decoration: the master hard-links the
     *  md2 into the directory of EVERY feed that wants the key, so this
     *  notification belongs to ONE feed — the one whose directory fired.
     */
    update_new_records_from_disk(
        gobj,
        tranger,
        topic,
        key,
        md2,
        rt_id,
        NULL,
        -1
    );

    return 0;
}

/***************************************************************************
 *  CLIENT
 *  Call from a client realtime disk

    The last record of files  - {topic}/cache/{key}/files/[{r}] -
    has the last record appended.
        {
            "id": "2000-01-03",
            "fr_t": 946857600,
            "to_t": 946864799,
            "fr_tm": 946857600,
            "to_tm": 946864799,
            "rows": 226651,
        }

    Here, with the information of master in the file, we know:
        - {topic} (topic_name)
        - {key}
        - md2 (filename .md2) without his extension is the id of the [{r}]

    Find the segment, normally will be the last segment:
        - If the id of the last segment matchs with the md2,
            see the rows of the new md2,
            see the difference and load the new records and publish.
        - If the id of the last segment doesn't match with md2,
            do a full reload of the cache segments

            IT'S necessary to load and publish only the new records!
            !!! How are you going to repeats records to the client? You fool? !!!

 *  Return -1 if error and if successful return total rows ( > 0)
 ***************************************************************************/
PRIVATE json_int_t update_new_records_from_disk(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    char *filename,
    const char *rt_id,  // the feed whose /disks/<rt_id>/ directory fired
    const struct stat *pin, // the md2 of the life read (its link, open); NULL: by path
    int life_md2_fd         // the md2 descriptor already checked to be `pin`, or -1
)
{
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));

    /*
     *  The cell this file already has, found BEFORE the load: a marked
     *  file is then read from the row after the ones the cell counted.
     */
    char file_id_[NAME_MAX];
    if(snprintf(file_id_, sizeof(file_id_), "%s", filename) >= (int)sizeof(file_id_)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "md2 filename too long",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "filename",     "%s", filename,
            NULL
        );
        return -1;
    }
    char *ext = strrchr(file_id_, '.');
    if(ext) {
        *ext = 0;
    }
    /*
     *  A key whose directory could not be listed has no cell: the cell of
     *  this file alone would count its rows as the first of the key, and
     *  publish them with rowids that belong to older rows. The key is
     *  listed again first; while it cannot be listed, nothing is read.
     *  Listed, the cell of THIS file is left out of the cache built again:
     *  its rows, which nobody was handed, are counted and published below
     *  as new ones. The rows of the other files are history, for a load.
     */
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    if(json_object_get(key_cache, "unlisted")) {
        if(relist_key(gobj, tranger, topic, key) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "New records of the key not read: its directory cannot be listed",
                "topic_name",   "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                "filename",     "%s", filename,
                NULL
            );
            return -1;
        }
        json_t *cache_files = json_object_get(
            json_object_get(json_object_get(topic, "cache"), key), "files"
        );
        int idx; json_t *cell;
        json_array_foreach(cache_files, idx, cell) {
            const char *cell_id = json_string_value(json_object_get(cell, "id"));
            if(cell_id && strcmp(cell_id, file_id_) == 0) {
                json_array_remove(cache_files, (size_t)idx);
                update_totals_of_key_cache(gobj, topic, key);   // Errors already logged
                break;
            }
        }
    }

    /*
     *  A file of a purged period (its files still on disk: a base whose
     *  directory could not be fsync'ed, an unlink that failed, a crash): its
     *  rows are in the base of the key. Taken as a new cell, they were handed
     *  again with the g_rowids of live rows, and every later row moved. The
     *  master refuses an append there; a row of it heard here is a late one
     *  the purge took. Asked before the life of the link, which opens the
     *  files it reads and keeps them open
     */
    json_t *jn_purged_base = json_object_get(
        json_object_get(json_object_get(topic, "cache"), key), "purged"
    );
    const char *purged_upto = json_string_value(json_object_get(jn_purged_base, "upto"));
    if(purged_upto && cmp_file_ids(file_id_, purged_upto) <= 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "New records of a file of a purged period not read: the purge took them, they are in the base of the key",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "file_id",      "%s", file_id_,
            "purged_upto",  "%s", purged_upto,
            NULL
        );
        return 0;
    }

    /*
     *  The life of the link: keys/<key>/ is that life, and so are the files
     *  the records are read from. Another one (the key deleted and written
     *  again since the link was made): not read, its delete is heard, and
     *  the new life's rows come with its own notifications.
     */
    if(pin && life_md2_fd < 0 &&
            !keys_are_the_life_of(gobj, tranger, topic, key, file_id_, pin, &life_md2_fd)) {
        if(gobj_global_trace_level() & TRACE_FS) {
            gobj_log_debug(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_YEV_LOOP,
                "msg",              "%s", "CLIENT: link of another life of the key, not read",
                "topic_name",       "%s", tranger2_topic_name(topic),
                "key",              "%s", key,
                "filename",         "%s", filename,
                NULL
            );
        }
        return 0;
    }

    json_int_t file_base = 0;
    int insert_idx = 0;
    json_t *cur_cache_cell = find_cache_cell(
        topic,
        key,
        file_id_,
        &file_base,
        &insert_idx
    );

    json_t *new_cache_cell = load_cache_cell_from_disk( // A bit slow, open/read/close file
        gobj,
        topic_directory,
        key,
        filename,   // warning .md2 removed
        cur_cache_cell,
        NULL,       // no listing: the markers are looked for on disk
        json_is_true(json_object_get(tranger, "master")),
        life_md2_fd,// the md2 of the life of the link, or -1: by its path
        0
    );
    if(!new_cache_cell) {
        // Error already logged
        return -1;
    }
    if(!cur_cache_cell && json_integer_value(json_object_get(new_cache_cell, "rows")) == 0) {
        /*
         *  No whole row yet: the master is writing the first row of the
         *  file. A cell of 0 rows has the range of a zeroed row (1970);
         *  the row is counted when the next notification of the file comes.
         */
        JSON_DECREF(new_cache_cell)
        return 0;
    }

    // Publish new data to iterator
    // TODO WARNING here publishing records without totals updated!!
    /*
     *  While the feeds are told, the cache of the key holds still: a
     *  callback that reads the key (an iterator, a page) must not apply a
     *  purge or count a flagged file again under the cell and the insert
     *  index found above (key_is_publishing())
     */
    json_object_set_new(topic, "publishing_key", json_string(key));
    json_int_t rows_added = publish_new_rt_disk_records(
        gobj,
        tranger,
        topic,
        key,
        cur_cache_cell,
        new_cache_cell,
        file_base,
        rt_id
    );
    json_object_del(topic, "publishing_key");

    /*
     *  UPDATE CACHE from disk
     */
    if(!cur_cache_cell) {
        json_t *key_cache = get_key_cache(topic, key);
        json_t *cache_files = json_object_get(key_cache, "files");
        json_array_insert_new(cache_files, (size_t)insert_idx, new_cache_cell);
        unflag_file_readable_again(gobj, topic, key, file_id_);  // counted whole now
    } else {
        merge_cache_cell(cur_cache_cell, new_cache_cell);
    }

    json_int_t totals = update_totals_of_key_cache2(
        json_object_get(json_object_get(topic, "cache"), key),
        cur_cache_cell?cur_cache_cell:new_cache_cell,
        rows_added
    );

    return totals;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_int_t publish_new_rt_disk_records( // return # of new records
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *old_cache_cell,
    json_t *new_cache_cell,
    json_int_t file_base, // rows of the files before this one
    const char *rt_id   // the feed whose /disks/<rt_id>/ directory fired
)
{
    BOOL master = json_boolean_value(json_object_get(tranger, "master"));
    json_t *disks = json_object_get(topic, "disks");

    json_int_t from_rowid = json_integer_value(json_object_get(old_cache_cell, "rows"));
    if(from_rowid == 0) {
        from_rowid = 1;
    } else {
        from_rowid++;
    }
    json_int_t to_rowid = json_integer_value(json_object_get(new_cache_cell, "rows"));

    const char *file_id = json_string_value(json_object_get(new_cache_cell, "id"));

    /*
     *  Rowids here are RELATIVE TO THE FILE (read_md seeks (rowid-1) records
     *  into <file_id>.md2), and a topic rotates its file (filename_mask, by
     *  default one a day). The key's GLOBAL rowid — what the callback's
     *  contract promises and what the master's rt_mem path already delivers
     *  (update_new_record_from_mem returns g_rowid) — is that position plus
     *  the rows of every file BEFORE this one: `file_base`, counted by
     *  find_cache_cell() in the order of the files, not "every cell before
     *  the last", which an out-of-order file is not.
     */

    /*
     *  ONE feed owns this notification.
     *
     *  The master hard-links the new md2 into the directory of EVERY feed that
     *  wants the key (master_to_update_client_load_record_callback), so an
     *  append on a key watched by N feeds wakes us N times — once per feed.
     *  Publishing to every feed on each of those wake-ups gave each feed N
     *  copies of every record (N x N publishes): with a per-key Live card and a
     *  whole-topic Live card open on the same key, the rows came out DOUBLED in
     *  BOTH cards. Serve the feed whose directory fired, and nobody else.
     *
     *  Its watermark is its own, too: the shared key cache advances with the
     *  FIRST wake-up, so a feed served by a later one would find "nothing new"
     *  and lose the record. `published` remembers, per key, the last rowid this
     *  feed was given.
     */
    json_t *fired_disk = NULL;
    if(!empty_string(rt_id)) {
        int idx; json_t *disk;
        json_array_foreach(disks, idx, disk) {
            const char *disk_id = json_string_value(json_object_get(disk, "id"));
            if(disk_id && strcmp(disk_id, rt_id)==0) {
                fired_disk = disk;
                break;
            }
        }
        if(!fired_disk) {
            /*  Its feed is gone (closed while its hard link was in flight):
             *  the records are still new to the tranger, so the cache and the
             *  in-process mem lists below must still see them.  */
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "rt disk feed of the fired directory is gone",
                "topic_name",   "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                "rt_id",        "%s", rt_id,
                NULL
            );
        }
    }

    /*
     *  Seed the watermark of EVERY feed that wants this key and has none yet —
     *  at from_rowid-1, the batch start, while it is still known. The shared
     *  cache advances when THIS (first) wake-up returns, so a feed whose
     *  directory fires later in the same batch cannot recover the start from
     *  the cache: unseeded, it computed "nothing new" and permanently lost the
     *  first records after it opened (they reached the sibling card and never
     *  this one).
     *
     *  A mark counts in ONE FILE: its rowid is relative to that file, and the
     *  topic rotates (a new md2 restarts at rowid 1). So there is one mark
     *  per (feed, key, FILE): published[key] = {file_id: rowid, ...}.
     *  It was one per (feed, key), reseeded whenever another file came, and
     *  a batch that touched two files of a key -- a late record and a
     *  current one, or a plain rotation while the follower was busy --
     *  reseeded a feed's mark on the second file before that feed had read
     *  the first: it lost the records of BOTH. Only a MISSING mark is
     *  seeded, and never over another file's. Presence is what says
     *  "seeded" -- a rowid of 0 is legit (a
     *  batch starting at rowid 1: a brand-new key, or a fresh file). The
     *  marks of a key are no more than its cells, and go with the key.
     */
    if(1) {
        int idx; json_t *disk;
        json_array_foreach(disks, idx, disk) {
            if(!list_wants_key(disk, key)) {
                continue;
            }
            json_t *published = json_object_get(disk, "published");
            if(!published) {
                published = json_object();
                json_object_set_new(disk, "published", published);
            }
            json_t *marks = json_object_get(published, key);
            if(!json_is_object(marks)) {
                marks = json_object();
                json_object_set_new(published, key, marks);
            }
            if(!json_object_get(marks, file_id?file_id:"")) {
                json_object_set_new(marks, file_id?file_id:"",
                    json_integer((json_int_t)(from_rowid - 1)));
            }
        }
    }

    json_int_t from_disk_rowid = from_rowid;
    if(fired_disk) {
        json_t *published = json_object_get(fired_disk, "published");
        json_t *marks = published? json_object_get(published, key) : NULL;
        json_t *mark = marks? json_object_get(marks, file_id?file_id:"") : NULL;
        if(mark) {
            from_disk_rowid = json_integer_value(mark) + 1;
            json_object_set_new(marks, file_id?file_id:"", json_integer(to_rowid));
        }
    }

    /*
     *  Read once, serve two audiences: the feed that fired (from ITS watermark)
     *  and, on a follower, the in-process rt_mem lists (from the shared cache,
     *  so they see each record once no matter how many disk feeds are open).
     */
    json_int_t first_rowid = (from_disk_rowid < from_rowid)? from_disk_rowid : from_rowid;

    /*
     *  A feed opened with only_md wants the metadata but not the body: skip the
     *  per-record disk read when no audience of this key needs the content, and
     *  hand NULL to the only_md feeds below. The historical iterator already
     *  honors only_md; the realtime feed must too.
     */
    BOOL fired_only_md = fired_disk? feed_wants_only_md(fired_disk) : FALSE;

    /*
     *  The key is the same for the whole batch: the feed that fired is
     *  asked once. (The mem lists are asked in the loop: a verdict kept
     *  makes the question a lookup.)
     */
    BOOL fired_wants = (fired_disk && list_wants_key(fired_disk, key))? TRUE : FALSE;

    /*
     *  The in-process mem lists of a follower are fed the records the cache
     *  of the key has not counted yet. An append wakes the follower once per
     *  disk feed of the key, and only the first wake-up has such records:
     *  the others read no list.
     */
    BOOL feed_mem = (!master && to_rowid >= from_rowid)? TRUE : FALSE;

    /*
     *  A callback can close a feed (the one that fired, or a mem list) and
     *  open a list.
     *
     *  - The feed that fired and the mem lists open at the start of the
     *    batch are held for the batch, and the close marks them
     *    (`list_closed`): one closed is not fed again, whoever closed it.
     *    Up to 7.31.29 the next record read the feed that fired FREED, and a
     *    mem list closed in its callback made the next list miss the record
     *    (the array moved under the loop). The mark costs a record nothing
     *    while no feed is closed (feed_closed()).
     *  - A list opened during the batch has loaded the key from its cache,
     *    which counts the batch only after it: it is fed the whole batch
     *    after the lists of the batch, in one more pass, and so is one
     *    opened in that pass. Up to 7.31.29 it was fed only the records
     *    that came after it opened.
     */
    json_incref(fired_disk);
    uint64_t close_gen = feed_close_gen;
    json_t *known_lists = feed_mem? json_copy(json_object_get(topic, "lists")) : NULL;
    json_t *mem_lists = json_incref(known_lists);

    for(int pass = 0; ; pass++) {
        BOOL need_body = (pass == 0 && fired_disk && !fired_only_md)? TRUE : FALSE;
        if(!need_body) {
            int i; json_t *l;
            json_array_foreach(mem_lists, i, l) {
                if(list_wants_key(l, key) && !feed_wants_only_md(l)) {
                    need_body = TRUE;
                    break;
                }
            }
        }

        md_block_t blk;
        md_block_init(&blk, FALSE);
        for(json_int_t rowid=(pass == 0)? first_rowid : from_rowid; rowid<=to_rowid; rowid++) {
            md2_record_ex_t md_record_ex;
            if(read_md_blocked(
                gobj,
                tranger,
                topic,
                key,
                file_id,
                (uint64_t)rowid,
                (uint64_t)to_rowid,
                &blk,
                &md_record_ex
            )<0) {
                // Error already logged; md_record_ex is uninitialized on failure, skip it
                continue;
            }
            if(is_deleted_instance(&md_record_ex)) {
                continue;
            }

            /*
             *  What the consumer is given is the GLOBAL rowid of the key (the
             *  master's rt_mem path hands it g_rowid): a file-relative one
             *  restarts at 1 with every rotation, and a consumer that dedupes or
             *  pages by it (the SPA's Live cards do) sees the new file's records
             *  as records it already had.
             */
            json_int_t g_rowid = file_base + rowid;
            md_record_ex.g_rowid = g_rowid;

            json_t *record = NULL;
            BOOL body_lost = FALSE;
            if(need_body) {
                record = read_record_content(
                    tranger,
                    topic,
                    key,
                    file_id,
                    &md_record_ex
                );
                if(!record) {
                    /*
                     *  Error already logged. Not handed with a NULL body to a
                     *  feed that wants the body: on the by-path fallback that is
                     *  a record of a life already deleted (its delete comes
                     *  next), and a consumer takes NULL for a record. A feed of
                     *  metadata only is fed: up to 7.25.21 it lost the record too
                     */
                    body_lost = TRUE;
                } else {
                    json_object_set_new(record, "__md_tranger__", md2json(&md_record_ex));
                }
            }

            /*----------------------------*
             *      FEED the feed that fired
             *----------------------------*/
            int idx;
            if(pass == 0 && fired_wants && rowid >= from_disk_rowid && !feed_closed(fired_disk, close_gen)) {
                tranger2_load_record_callback_t load_record_callback =
                    (tranger2_load_record_callback_t)(size_t)json_integer_value(
                        json_object_get(fired_disk, "load_record_callback")
                    );

                if(load_record_callback && !(body_lost && !fired_only_md)) {
                    // Inform to the user list: record realtime from disk
                    load_record_callback(
                        tranger,
                        topic,
                        key,
                        fired_disk,
                        g_rowid,
                        &md_record_ex,
                        fired_only_md? NULL : json_incref(record)
                    );
                }
            }

            /*----------------------------*
             *      FEED the in-process mem lists (a follower reads from disk):
             *      once per record, whatever the number of disk feeds open.
             *----------------------------*/
            if(feed_mem && rowid >= from_rowid) {
                json_t *list;
                json_array_foreach(mem_lists, idx, list) {
                    if(list_wants_key(list, key) && !feed_closed(list, close_gen) &&
                            !(body_lost && !feed_wants_only_md(list))) {
                        tranger2_load_record_callback_t load_record_callback =
                            (tranger2_load_record_callback_t)(size_t)json_integer_value(
                                json_object_get(list, "load_record_callback")
                            );

                        if(load_record_callback) {
                            // Inform to the user list: record real time from memory
                            load_record_callback(
                                tranger,
                                topic,
                                key,
                                list,
                                g_rowid,
                                &md_record_ex,
                                feed_wants_only_md(list)? NULL : json_incref(record)
                            );
                        }
                    }
                }
            }

            JSON_DECREF(record)
        }
        JSON_DECREF(mem_lists)

        if(!feed_mem) {
            break;
        }
        mem_lists = lists_opened_since(topic, &known_lists, close_gen);
        if(!mem_lists) {
            break;
        }
    }
    JSON_DECREF(known_lists)
    JSON_DECREF(fired_disk)

    return to_rowid - from_rowid + 1;
}

/***************************************************************************
 ***************************************************************************/
// PRIVATE json_t *find_keys_in_disk(
//     hgobj gobj,
//     const char *directory,
//     const char *rkey
// )
// {
//     json_t *jn_keys = json_array();
//
//     const char *pattern;
//     if(!empty_string(rkey)) {
//         pattern = rkey;
//     } else {
//         pattern = ".*";
//     }
//
//     int dirs_size;
//     char **dirs = get_ordered_filename_array(
//         gobj,
//         directory,
//         pattern,
//         WD_MATCH_DIRECTORY|WD_ONLY_NAMES,
//         &dirs_size
//     );
//
//     for(int i=0; i<dirs_size; i++) {
//         json_array_append_new(jn_keys, json_string(dirs[i]));
//     }
//     free_ordered_filename_array(dirs, dirs_size);
//
//     return jn_keys;
// }

/***************************************************************************
 *  Returns list of keys that exist on disk
 *  directory: path to search
 *  cb: callback called for each match
 *  Return: number of directories found, or -1 (logged) when `keys/` exists
 *  and cannot be listed: a topic read without its keys is a topic whose
 *  history nothing flags as missing (up to 7.25.4 it opened EMPTY, and a
 *  treedb accepted a create of an id whose records were never read).
 ***************************************************************************/
struct find_keys_s {
    hgobj gobj;
    json_t *topic;
    const char *directory;
    const char *key;
    BOOL master;
};

typedef int (*find_keys_cb_fn)(struct find_keys_s *find_keys);

/***************************************************************************
 *  Compare two key names, for qsort()
 ***************************************************************************/
PRIVATE int cmp_key_names(const void *a, const void *b)
{
    return strcmp(*(const char **)a, *(const char **)b);
}

PRIVATE int find_keys_in_disk(
    hgobj gobj,
    json_t *topic,
    BOOL master,
    find_keys_cb_fn cb
)
{
    const char *directory = json_string_value(json_object_get(topic, "directory"));
    struct dirent *entry;
    int match_count = 0;
    char full_path[PATH_MAX];
    if(!format_path(gobj, full_path, sizeof(full_path), "%s/keys", directory)) {
        return -1;  // Error already logged
    }

    DIR *dir = opendir(full_path);
    if(!dir) {
        if(errno == ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "find tranger2 keys: directory not found",
                "path",         "%s", full_path,
               NULL
            );
            return 0;   // no keys/, no key on disk: nothing is missing
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot list the keys of the topic",
            "path",         "%s", full_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
           NULL
        );
        return -1;
    }

    struct find_keys_s find_keys = {
        .gobj = gobj,
        .topic = topic,
        .directory = directory,
        .key = 0,
        .master = master
    };

    /*
     *  HACK Collect the names first, and read them back SORTED.
     *
     *  readdir() hands the keys back in whatever order the filesystem keeps
     *  them -- hash order on ext4 -- and that order is not an internal
     *  detail: it is the order the keys enter the topic cache, therefore the
     *  order a keyless list loads its records in, therefore the order the
     *  nodes of a treedb sit in memory, and therefore the order of the
     *  columns of a schema rebuilt from its __system__ projection. Sorted,
     *  a store reads back the same way twice, and two replicas of it read
     *  back the same way as each other.
     */
    json_t *jn_keys = json_array();
    while((errno = 0, entry = readdir(dir)) != NULL) {   // errno tells the end from a failure
        if(entry->d_name[0] == '.' &&
          (entry->d_name[1] == '\0' ||
           (entry->d_name[1] == '.' && entry->d_name[2] == '\0'))) {
            continue;
        }

        int is_dir = 0;

        /*
         *  No d_type (XFS with ftype=0, NFS, FUSE, overlay): ask the inode.
         *  The entry lives in keys/, so that is the directory to join, not
         *  the topic's: stat'ing <topic>/<key> found nothing, and the topic
         *  opened with an empty cache over files that were all there.
         *  lstat(), not stat(): a symbolic link is not a key, as DT_LNK is
         *  not one (stat() followed it, and made a key of another key).
         */
        #ifdef DT_DIR
        BOOL ask_stat = (entry->d_type == DT_UNKNOWN)? TRUE: FALSE;
        if(entry->d_type == DT_DIR) {
            is_dir = 1;
        }
        #else
        BOOL ask_stat = TRUE;
        #endif
        if(ask_stat) {
            struct stat st;
            char path[PATH_MAX];
            if(!build_path(path, sizeof(path), full_path, entry->d_name, NULL)) {
                /*
                 *  Error already logged. Taken as a key, as DT_DIR takes it,
                 *  and its load flags it (load_key_cache_from_disk())
                 */
                is_dir = 1;
            } else if(lstat(path, &st) == 0) {
                if(S_ISDIR(st.st_mode)) {
                    is_dir = 1;
                }
            } else if(errno == EACCES) {
                /*
                 *  keys/ can be read and not searched: no entry can be asked
                 *  its type. It is taken as a key, as DT_DIR takes one there,
                 *  and the listing of the key says the EACCES and flags it
                 *  (flag_key_unlisted). Up to 7.25.4 it was taken as "not
                 *  a directory" and left out with no log, only without d_type.
                 */
                is_dir = 1;
            } else if(errno != ENOENT) {
                /*
                 *  A key lost, not a key gone (ENOENT: removed between the
                 *  readdir() and the lstat()): the listing fails, as
                 *  find_files_with_suffix_array() fails for a file (EIO,
                 *  ELOOP...; EACCES lists the entry in both). Up to 7.25.4
                 *  the key was taken as "not a directory" and left out with
                 *  no log, and the topic opened without it.
                 */
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot list the keys of the topic, lstat() FAILED",
                    "path",         "%s", path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                   NULL
                );
                closedir(dir);
                json_decref(jn_keys);
                return -1;
            }
        }

        if(!is_dir) {
            continue;
        }

        json_array_append_new(jn_keys, json_string(entry->d_name));
    }
    if(errno != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot list the keys of the topic, readdir() FAILED",
            "path",         "%s", full_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
           NULL
        );
        closedir(dir);
        json_decref(jn_keys);
        return -1;
    }

    closedir(dir);

    /*
     *  The array owns the names; this one only points at them, to be sorted.
     */
    size_t keys_size = json_array_size(jn_keys);
    char **names = keys_size? gbmem_malloc(keys_size * sizeof(char *)): NULL;
    if(names) {
        for(size_t i = 0; i < keys_size; i++) {
            names[i] = (char *)json_string_value(json_array_get(jn_keys, i));
        }
        qsort(names, keys_size, sizeof(char *), cmp_key_names);
    }

    for(size_t i = 0; i < keys_size; i++) {
        /*
         *  With no room for the index the keys come back in the filesystem's
         *  order: worse than sorted, but still every one of them.
         *  Error already logged by gbmem_malloc().
         */
        find_keys.key = names?
            names[i]:
            json_string_value(json_array_get(jn_keys, i));

        // Call user callback
        if(cb(&find_keys) < 0) {
            break; // user requested stop
        }

        match_count++;
    }

    GBMEM_FREE(names)
    json_decref(jn_keys);

    return match_count;
}

/***************************************************************************
 *  Load metadata of topic in cache:
 *      keys with its range of time available
 ***************************************************************************/
PRIVATE int find_keys_cb(struct find_keys_s *find_keys)
{
    json_t *topic_cache = json_object_get(find_keys->topic, "cache");
    json_t *key_cache = load_key_cache_from_disk(
        find_keys->gobj,
        find_keys->directory,
        find_keys->key,
        find_keys->master
    );
    json_object_set_new(topic_cache, find_keys->key, key_cache);
    update_totals_of_key_cache(find_keys->gobj, find_keys->topic, find_keys->key);
    return 0; // don't break
}

PRIVATE int build_topic_cache_from_disk(
    hgobj gobj,
    json_t *topic,
    BOOL master
) {
    return find_keys_in_disk(gobj, topic, master, find_keys_cb);
}

/***************************************************************************
 *  Create the tree ("cache`%s`files", key) if not exist
    "cache": {
        "{key}": {key_cache},
        "{key2}": {key_cache2}
        ...
     }

    {key_cache} = {
        "files": [
            {
                "id": "tracks-2024-11-14",
                "fr_t": 1731601280,
                "to_t": 1731606678,
                "fr_tm": 1731601189,
                "to_tm": 1731606678,
                "rows": 184,
            },
            ...
        ],
        "total": {
            "fr_t": 1731601280,
            "to_t": 1731698630,
            "fr_tm": 1731601189,
            "to_tm": 1731698630,
            "rows": 1791
        }
    }
 ***************************************************************************/
PRIVATE json_t *create_cache_key(void)
{
    json_t *key_cache = json_object();
    json_object_set_new(key_cache, "files", json_array());
    json_object_set_new(key_cache, "total", json_object());

    return key_cache;
}

/***************************************************************************
 *  Return key_cache, create ("cache`%s`files", key) if not exist
 ***************************************************************************/
PRIVATE json_t *get_key_cache(
    json_t *topic,
    const char *key
)
{
    // "cache`%s`files", key
    json_t *topic_cache = json_object_get(topic, "cache");
    json_t *key_cache = json_object_get(topic_cache, key);

    if(!key_cache) {
        // NEW KEY in CACHE
        key_cache = create_cache_key();
        json_object_set_new(topic_cache, key, key_cache);
    }
    return key_cache;
}

/***************************************************************************
 *  Order of two file ids, as the load orders the md2 files: by their NAME
 *  (dir_array_sort), suffix included. The suffix changes the order when
 *  one id is the start of the other: "a-b" < "a" by name ("a-b.md2" <
 *  "a.md2", '-' < '.'), while strcmp() of the ids says the opposite.
 *
 *  The result is strcmp("<a>.md2", "<b>.md2"), compared in place: each
 *  cursor goes on into ".md2" where its id ends. Building the two names
 *  with snprintf() was most of the cost of a find_cache_cell(), which runs on
 *  every append. test_cmp_file_ids checks it against the names.
 ***************************************************************************/
PRIVATE int cmp_file_ids(const char *a, const char *b)
{
    static const char suffix[] = ".md2";
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    BOOL x_in_suffix = FALSE;
    BOOL y_in_suffix = FALSE;

    while(TRUE) {
        if(!*x && !x_in_suffix) {
            x = (const unsigned char *)suffix;
            x_in_suffix = TRUE;
        }
        if(!*y && !y_in_suffix) {
            y = (const unsigned char *)suffix;
            y_in_suffix = TRUE;
        }
        if(*x != *y || !*x) {
            return (int)*x - (int)*y;
        }
        x++;
        y++;
    }
}

/***************************************************************************
 *  Return the cache cell of `file_id` in the key's cells, or NULL if the
 *  file has none yet. Create the tree ("cache`%s`files", key) if not exist.
 *
 *  The cells are in the order the load gives them (one per md2 file, by
 *  name), and a global rowid is a position in that order. A record whose
 *  __t__ belongs to an EARLIER file goes to that file's cell: looking only
 *  at the LAST cell, it got a second cell of the same file at the end, and
 *  the segments served the FIRST record of that file in its place.
 *
 *  *pfile_base: the rows of every file before this one, the purged ones
 *  included (the key's base, DESIGN-retention.md).
 *  *pinsert_idx: where a new cell of this file must go.
 ***************************************************************************/
PRIVATE json_t *find_cache_cell(
    json_t *topic,
    const char *key,
    const char *file_id,
    json_int_t *pfile_base,
    int *pinsert_idx
)
{
    return find_cell_in_key_cache(
        get_key_cache(topic, key),
        file_id,
        pfile_base,
        pinsert_idx
    );
}

/***************************************************************************
 *  find_cache_cell() in a key's cache the caller already has
 *  (get_key_cache): the append looks the key's cache up once.
 ***************************************************************************/
PRIVATE json_t *find_cell_in_key_cache(
    json_t *key_cache,
    const char *file_id,
    json_int_t *pfile_base,
    int *pinsert_idx
)
{
    json_t *cache_files = json_object_get(key_cache, "files");
    json_t *cache_total = json_object_get(key_cache, "total");

    /*
     *  The rows of the files purged from the key come before every cell
     *  (tranger2_delete_key_files()): its numbering starts after them.
     */
    json_int_t purged = json_integer_value(json_object_get(cache_total, "purged"));

    /*
     *  The LAST cell first: it is where almost every record goes (the
     *  current file) or after which it goes (a new one). Its base is the
     *  key's total minus its own rows, so neither case walks the cells.
     *  The walk below, from the first cell, cost O(files of the key) on
     *  every append -- 3.7 us at one file, 318 us at 3650.
     */
    size_t n_cells = json_array_size(cache_files);
    if(n_cells > 0) {
        json_t *last_cell = json_array_get(cache_files, n_cells - 1);
        const char *last_id = json_string_value(json_object_get(last_cell, "id"));
        int cmp = cmp_file_ids(last_id?last_id:"", file_id);
        if(cmp <= 0) {
            json_int_t total_rows = json_integer_value(json_object_get(cache_total, "rows"));
            if(cmp == 0) {
                *pfile_base = purged + total_rows -
                    json_integer_value(json_object_get(last_cell, "rows"));
                *pinsert_idx = (int)(n_cells - 1);
                return last_cell;
            }
            *pfile_base = purged + total_rows;
            *pinsert_idx = (int)n_cells;
            return NULL;
        }
    }

    json_int_t file_base = purged;
    int insert_idx = (int)json_array_size(cache_files);
    json_t *found = NULL;

    int idx; json_t *cache_cell;
    json_array_foreach(cache_files, idx, cache_cell) {
        const char *file_id_ = json_string_value(json_object_get(cache_cell, "id"));
        int cmp = cmp_file_ids(file_id_?file_id_:"", file_id);
        if(cmp == 0) {
            found = cache_cell;
            insert_idx = idx;
            break;
        }
        if(cmp > 0) {
            insert_idx = idx;
            break;
        }
        file_base += json_integer_value(json_object_get(cache_cell, "rows"));
    }

    *pfile_base = file_base;
    *pinsert_idx = insert_idx;
    return found;
}

/***************************************************************************
 *  Path of the md2 file of a key. FALSE (logged) when it does not fit.
 ***************************************************************************/
PRIVATE BOOL md2_path_of(
    char *bf,
    size_t bfsize,
    const char *topic_directory,
    const char *key,
    const char *file_id
)
{
    char name[NAME_MAX + 8];
    snprintf(name, sizeof(name), "%s.md2", file_id);
    return build_path(bf, bfsize, topic_directory, "keys", key, name, NULL)? TRUE: FALSE;
}

/***************************************************************************
 *  What a flagged file looked like when it was flagged:
 *  key_cache["unreadable_state"][file_id] = {open_failed, ctime, size}.
 *  A load tries a flag again only when that changed (flag_cause_gone):
 *  otherwise every load of the key read a damaged file again, and logged
 *  its damage again.
 ***************************************************************************/
PRIVATE void note_flag_state(
    json_t *key_cache,
    const char *topic_directory,
    const char *key,
    const char *file_id
)
{
    char path[PATH_MAX];
    if(!md2_path_of(path, sizeof(path), topic_directory, key, file_id)) {
        return; // Error already logged
    }
    json_t *state = json_object();
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        json_object_set_new(state, "open_failed", json_true());
    } else {
        close(fd);
    }
    struct stat st;
    if(stat(path, &st) == 0) {
        json_object_set_new(state, "ctime",
            json_integer((json_int_t)st.st_ctim.tv_sec * 1000000000LL + st.st_ctim.tv_nsec));
        json_object_set_new(state, "size", json_integer((json_int_t)st.st_size));
    }
    json_t *states = json_object_get(key_cache, "unreadable_state");
    if(!states) {
        states = json_object();
        json_object_set_new(key_cache, "unreadable_state", states);
    }
    json_object_set_new(states, file_id, state);
}

/***************************************************************************
 *  TRUE when the cause of a file's flag may be gone: the file changed
 *  since it was flagged (its mode, its content: ctime or size), or it
 *  could not be opened then and can be opened now (EMFILE, EACCES).
 *  Silent: a file that looks as it did is not read again.
 ***************************************************************************/
PRIVATE BOOL flag_cause_gone(
    json_t *topic,
    const char *key,
    const char *file_id
)
{
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    json_t *state = json_object_get(
        json_object_get(json_object_get(json_object_get(topic, "cache"), key), "unreadable_state"),
        file_id
    );
    if(!state) {
        return TRUE;    // nothing noted: try
    }
    char path[PATH_MAX];
    if(!md2_path_of(path, sizeof(path), topic_directory, key, file_id)) {
        return FALSE;   // Error already logged
    }
    struct stat st;
    if(stat(path, &st) < 0) {
        return FALSE;   // not reachable now either
    }
    json_int_t ctime_ns = (json_int_t)st.st_ctim.tv_sec * 1000000000LL + st.st_ctim.tv_nsec;
    if(ctime_ns != json_integer_value(json_object_get(state, "ctime")) ||
            (json_int_t)st.st_size != json_integer_value(json_object_get(state, "size"))) {
        return TRUE;
    }
    if(json_is_true(json_object_get(state, "open_failed"))) {
        int fd = open(path, O_RDONLY|O_CLOEXEC);
        if(fd >= 0) {
            close(fd);
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  What the directory of a key flagged unlisted looked like when it was
 *  flagged, "unlisted_state" in its cache: {"open_failed": true} when it
 *  could not be opened, and its "ctime" (ns). A directory that opened and
 *  could not be LISTED (readdir() failed: EIO, ENOMEM) has no
 *  "open_failed". See key_dir_flag_cause_gone().
 ***************************************************************************/
PRIVATE void note_unlisted_state(
    json_t *key_cache,
    const char *topic_directory,
    const char *key
)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), topic_directory, "keys", key, NULL)) {
        return; // Error already logged
    }
    json_t *state = json_object();
    DIR *dir = opendir(path);
    if(!dir) {
        json_object_set_new(state, "open_failed", json_true());
    } else {
        closedir(dir);
    }
    struct stat st;
    if(stat(path, &st) == 0) {
        json_object_set_new(state, "ctime",
            json_integer((json_int_t)st.st_ctim.tv_sec * 1000000000LL + st.st_ctim.tv_nsec));
    }
    json_object_set_new(key_cache, "unlisted_state", state);
}

/***************************************************************************
 *  TRUE for the errno of a read that may work the next time with nothing
 *  changed on disk: no descriptor, no memory, an i/o error.
 ***************************************************************************/
PRIVATE BOOL errno_is_transient(int err)
{
    switch(err) {
        case EIO:
        case EMFILE:
        case ENFILE:
        case ENOMEM:
        case EINTR:
        case EAGAIN:
            return TRUE;
        default:
            return FALSE;
    }
}

/***************************************************************************
 *  TRUE when the cause of a key's unlisted flag may be gone: its
 *  directory changed since it was flagged (its mode, its entries: ctime),
 *  or it could not be opened then and can be opened now. Silent: a
 *  directory that looks as it did is not listed, and its failure not
 *  logged, again at every load. Up to 7.25.4 a directory that opened and
 *  could not be listed was listed again, and logged again, at every load.
 ***************************************************************************/
PRIVATE BOOL key_dir_flag_cause_gone(json_t *topic, const char *key)
{
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    json_t *state = json_object_get(
        json_object_get(json_object_get(topic, "cache"), key), "unlisted_state"
    );
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), topic_directory, "keys", key, NULL)) {
        return FALSE;   // Error already logged
    }
    struct stat st;
    if(stat(path, &st) < 0) {
        return FALSE;   // not reachable now either
    }
    if(!state) {
        return TRUE;    // nothing noted: try
    }
    json_int_t ctime_ns = (json_int_t)st.st_ctim.tv_sec * 1000000000LL + st.st_ctim.tv_nsec;
    if(ctime_ns != json_integer_value(json_object_get(state, "ctime"))) {
        return TRUE;
    }
    if(json_object_get(state, "purged_ctime")) {
        /*
         *  Flagged for its base (flag_key_purged_unreadable()): tried again
         *  when the base changed. The same file is not read again at every
         *  load (an append still reads the key again: relist_key_before_append),
         *  unless what failed was the read itself, for a cause that goes away
         *  and changes nothing on disk: up to 7.27.6 an EMFILE kept the key of
         *  a replica flagged, every load of it empty, until a new file or a
         *  new purge (DESIGN-retention.md §4.4)
         */
        if(errno_is_transient((int)json_integer_value(json_object_get(state, "purged_errno")))) {
            return TRUE;
        }
        char purged_path[PATH_MAX];
        struct stat st_purged;
        if(build_path(purged_path, sizeof(purged_path), path, PURGED_FILENAME, NULL) &&
                stat(purged_path, &st_purged) == 0) {
            json_int_t purged_ctime_ns = (json_int_t)st_purged.st_ctim.tv_sec * 1000000000LL +
                st_purged.st_ctim.tv_nsec;
            if(purged_ctime_ns != json_integer_value(json_object_get(state, "purged_ctime")) ||
                    (json_int_t)st_purged.st_size != json_integer_value(json_object_get(state, "purged_size"))) {
                return TRUE;
            }
            return FALSE;
        }
    }
    if(json_is_true(json_object_get(state, "open_failed"))) {
        DIR *dir = opendir(path);
        if(dir) {
            closedir(dir);
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A md2 file of the key that the cache build cannot count: the key is
 *  flagged, `"unreadable": [file_id, ...]` in its cache, sorted like the
 *  cells. Its rows are in no cell, and every load of the key says
 *  `load_failed` (tranger2_open_iterator) and stops where the file is.
 ***************************************************************************/
PRIVATE void flag_key_unreadable(
    hgobj gobj,
    json_t *key_cache,
    const char *topic_directory,
    const char *key,
    const char *file_id,
    const char *cause
)
{
    gobj_log_error(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_TRANGER,
        "msg",              "%s", "md2 file of the key unreadable when its cache was built: every load of the key says load_failed",
        "cause",            "%s", cause,
        "topic_directory",  "%s", topic_directory,
        "key",              "%s", key,
        "file_id",          "%s", file_id,
        NULL
    );
    json_t *unreadable = json_object_get(key_cache, "unreadable");
    if(!unreadable) {
        unreadable = json_array();
        json_object_set_new(key_cache, "unreadable", unreadable);
    }
    json_array_append_new(unreadable, json_string(file_id));
    note_flag_state(key_cache, topic_directory, key, file_id);
}

/***************************************************************************
 *  A key whose directory the cache build cannot LIST: none of its files is
 *  known, so none is flagged by name. The key is flagged whole,
 *  `"unlisted": true` in its cache: every load of the key says
 *  `load_failed` (tranger2_open_iterator), and an append into it lists the
 *  key again first, or is refused (relist_key_before_append). Up to 7.25.4
 *  it loaded as an EMPTY key that nothing flagged.
 ***************************************************************************/
PRIVATE void flag_key_unlisted(
    hgobj gobj,
    json_t *key_cache,
    const char *topic_directory,
    const char *key
)
{
    gobj_log_error(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_TRANGER,
        "msg",              "%s", "key directory cannot be listed when its cache was built: every load of the key says load_failed",
        "topic_directory",  "%s", topic_directory,
        "key",              "%s", key,
        NULL
    );
    json_object_set_new(key_cache, "unlisted", json_true());
    note_unlisted_state(key_cache, topic_directory, key);
}

/***************************************************************************
 *  Index of `file_id` in the key's "unreadable" list, or -1
 ***************************************************************************/
PRIVATE int flagged_file_index(json_t *topic, const char *key, const char *file_id)
{
    json_t *unreadable = json_object_get(
        json_object_get(json_object_get(topic, "cache"), key), "unreadable"
    );
    int idx; json_t *jn_file_id;
    json_array_foreach(unreadable, idx, jn_file_id) {
        const char *file_id_ = json_string_value(jn_file_id);
        if(file_id_ && strcmp(file_id_, file_id) == 0) {
            return idx;
        }
    }
    return -1;
}

/***************************************************************************
 *  A flagged file has a cell now that counts every row of it: the flag,
 *  whose cause is gone, goes with it. A flag that outlives its cause keeps
 *  every load of the key failing for the life of the process.
 ***************************************************************************/
PRIVATE void unflag_file_readable_again(
    hgobj gobj,
    json_t *topic,
    const char *key,
    const char *file_id
)
{
    int idx = flagged_file_index(topic, key, file_id);
    if(idx < 0) {
        return;
    }
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    json_t *unreadable = json_object_get(key_cache, "unreadable");
    json_array_remove(unreadable, (size_t)idx);
    if(json_array_size(unreadable) == 0) {
        json_object_del(key_cache, "unreadable");
    }
    json_object_del(json_object_get(key_cache, "unreadable_state"), file_id);
    if(json_object_size(json_object_get(key_cache, "unreadable_state")) == 0) {
        json_object_del(key_cache, "unreadable_state");
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "md2 file of the key readable again: it is counted, and the key is not flagged for it",
        "topic",        "%s", tranger2_topic_name(topic),
        "key",          "%s", key,
        "file_id",      "%s", file_id,
        NULL
    );
}

/***************************************************************************
 *  An append found its file with a tail that must not be cut back
 *  (check_torn_md2_tail): the file is flagged as the cache build flags it.
 *  Its cell goes, and its file_id goes into the key's "unreadable" list,
 *  in the order of the cells. So every load of the key says load_failed,
 *  as after an open of the same file, and the next append into the file
 *  counts it again first (count_flagged_file_again): it is refused while
 *  the file is not repaired. Without the flag, the process kept the rows
 *  its cache counted before the file changed, until the next open.
 ***************************************************************************/
PRIVATE void flag_file_unreadable_at_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "md2 file of the key flagged unreadable at an append: every load of the key says load_failed",
        "topic",        "%s", tranger2_topic_name(topic),
        "key",          "%s", key,
        "file_id",      "%s", file_id,
        NULL
    );

    json_t *key_cache = get_key_cache(topic, key);
    json_t *cache_files = json_object_get(key_cache, "files");
    BOOL had_cell = FALSE;
    int idx; json_t *cache_cell;
    json_array_foreach(cache_files, idx, cache_cell) {
        const char *cell_id = json_string_value(json_object_get(cache_cell, "id"));
        if(cell_id && strcmp(cell_id, file_id) == 0) {
            json_array_remove(cache_files, (size_t)idx);
            had_cell = TRUE;
            break;
        }
    }

    if(flagged_file_index(topic, key, file_id) < 0) {
        json_t *unreadable = json_object_get(key_cache, "unreadable");
        if(!unreadable) {
            unreadable = json_array();
            json_object_set_new(key_cache, "unreadable", unreadable);
        }
        size_t insert_idx = json_array_size(unreadable);
        json_t *jn_file_id;
        json_array_foreach(unreadable, idx, jn_file_id) {
            const char *flagged_id = json_string_value(jn_file_id);
            if(flagged_id && cmp_file_ids(flagged_id, file_id) > 0) {
                insert_idx = (size_t)idx;
                break;
            }
        }
        json_array_insert_new(unreadable, insert_idx, json_string(file_id));
    }
    note_flag_state(
        key_cache, json_string_value(json_object_get(topic, "directory")), key, file_id
    );

    if(had_cell) {
        update_totals_of_key_cache(gobj, topic, key);   // Errors already logged
        retake_segments_of_key(gobj, tranger, topic, key);  // the rowids after it moved
    }
}

/***************************************************************************
 *  A file the cache build (or an append) flagged unreadable is counted
 *  again: if it can be read now, it gets its cell and loses its flag, and
 *  the iterators of the key take their segments again. Return 0 when the
 *  file is counted (or was not flagged), -1 (logged) when it still cannot
 *  be read: it stays flagged.
 ***************************************************************************/
PRIVATE int recount_flagged_file(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
)
{
    if(flagged_file_index(topic, key, file_id) < 0) {
        return 0;
    }

    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    char filename[NAME_MAX];
    if(snprintf(filename, sizeof(filename), "%s.md2", file_id) >= (int)sizeof(filename)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "md2 filename too long",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            NULL
        );
        return -1;
    }

    json_t *cache_cell = load_cache_cell_from_disk(
        gobj,
        topic_directory,
        key,
        filename,   // warning .md2 removed
        NULL,       // the file has no cell: it was flagged
        NULL,       // no listing: the markers are looked for on disk
        json_is_true(json_object_get(tranger, "master")),
        -1,
        0
    );
    if(!cache_cell) {
        return -1;  // Error already logged, the file is still flagged
    }

    if(json_integer_value(json_object_get(cache_cell, "rows")) > 0) {
        json_int_t file_base = 0;
        int insert_idx = 0;
        find_cache_cell(topic, key, file_id, &file_base, &insert_idx);
        json_t *key_cache = get_key_cache(topic, key);
        json_t *cache_files = json_object_get(key_cache, "files");
        if(json_object_get(cache_cell, "content_short")) {
            json_object_set_new(key_cache, "content_short", json_true());
        }
        json_array_insert_new(cache_files, (size_t)insert_idx, cache_cell);
        update_totals_of_key_cache(gobj, topic, key);   // Errors already logged
        unflag_file_readable_again(gobj, topic, key, file_id);
        retake_segments_of_key(gobj, tranger, topic, key);  // the rowids after it moved
    } else {
        JSON_DECREF(cache_cell)     // no rows: the append makes its first
        unflag_file_readable_again(gobj, topic, key, file_id);
    }

    return 0;
}

/***************************************************************************
 *  An append into a file the cache build flagged: its rows are in no cell,
 *  and a row appended after them would be counted as the file's first --
 *  a load read one of the OLD rows in its place. The file is counted
 *  again first: if it can be read now, it gets its cell and loses its flag
 *  (the append goes on); if not, the append is refused.
 *  Return 0 when the append can go on, -1 (logged) when not.
 ***************************************************************************/
PRIVATE int count_flagged_file_again(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id
)
{
    if(recount_flagged_file(gobj, tranger, topic, key, file_id) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot append record, its file is flagged unreadable: its row would follow rows no cell counts",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A key flagged unlisted (flag_key_unlisted) is listed again: if its
 *  directory can be listed now, its cache is built again from the disk
 *  (with the flags of the files that still cannot be read) and replaces
 *  the flagged one, and the iterators of the key take their segments again.
 *  Return 0 when listed, -1 (logged) when it still cannot be listed: the
 *  key stays flagged.
 ***************************************************************************/
PRIVATE int relist_key(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    json_t *key_cache = load_key_cache_from_disk(
        gobj, topic_directory, key, json_is_true(json_object_get(tranger, "master"))
    );
    if(json_is_true(json_object_get(key_cache, "unlisted"))) {
        /*
         *  Still unlisted: the flag keeps what the directory looks like
         *  NOW, so a load does not list it again until it changes
         */
        json_t *flagged_key_cache = json_object_get(json_object_get(topic, "cache"), key);
        json_t *state = json_object_get(key_cache, "unlisted_state");
        if(flagged_key_cache && state) {
            json_object_set(flagged_key_cache, "unlisted_state", state);
        }
        JSON_DECREF(key_cache)
        return -1;  // Error already logged
    }

    carry_renumbered(topic, key, key_cache);
    json_object_set_new(json_object_get(topic, "cache"), key, key_cache);
    update_totals_of_key_cache(gobj, topic, key);   // Errors already logged
    retake_segments_of_key(gobj, tranger, topic, key);
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "key directory listed again: its files are counted, and the key is not flagged",
        "topic",        "%s", tranger2_topic_name(topic),
        "key",          "%s", key,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  A load of a key flagged unlisted, or with files flagged unreadable,
 *  tries the flags again first: a cause that is gone (the mode of a
 *  directory or a file put back, a descriptor free again) must not keep
 *  every load of the key failing until the topic is opened again. On a
 *  replica nothing else would ever try: only the appends of a master and
 *  the notifications of the file that changed count a flagged file again.
 *  What still cannot be read stays flagged, and the load says load_failed.
 *  A flag is tried only when its cause may be gone (key_dir_flag_cause_gone,
 *  flag_cause_gone): a load does not read a damaged file, and log its
 *  damage, again and again.
 ***************************************************************************/
PRIVATE void retry_key_flags(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    if(key_is_publishing(topic, key)) {
        return;     // its cache holds still while its feeds are told: the next load tries
    }
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    if(json_object_get(key_cache, "unlisted")) {
        if(!key_dir_flag_cause_gone(topic, key)) {
            return; // looks as when it was flagged: the load says load_failed
        }
        if(relist_key(gobj, tranger, topic, key) < 0) {
            return; // Error already logged, the key stays flagged
        }
        key_cache = json_object_get(json_object_get(topic, "cache"), key);
    }

    json_t *unreadable = json_object_get(key_cache, "unreadable");
    if(json_array_size(unreadable) == 0) {
        return;
    }
    json_t *file_ids = json_deep_copy(unreadable);  // the flags go as the files are counted
    int idx; json_t *jn_file_id;
    json_array_foreach(file_ids, idx, jn_file_id) {
        const char *file_id = json_string_value(jn_file_id);
        if(!file_id || !flag_cause_gone(topic, key, file_id)) {
            continue;   // looks as when it was flagged: not read again
        }
        if(recount_flagged_file(gobj, tranger, topic, key, file_id) < 0) {
            // Error already logged: flagged still, as it looks now
            note_flag_state(
                json_object_get(json_object_get(topic, "cache"), key),
                json_string_value(json_object_get(topic, "directory")),
                key,
                file_id
            );
        }
    }
    JSON_DECREF(file_ids)
}

/***************************************************************************
 *  An append into a key flagged unlisted (flag_key_unlisted): none of its
 *  files is in a cell, and a row appended now would be counted as the
 *  first of its file -- a load read one of the OLD rows in its place. The
 *  key is listed again first: if it can be listed now, its cache is built
 *  again from the disk (and the append goes on); if not, the append is
 *  refused.
 *  Return 0 when the append can go on, -1 (logged) when not.
 ***************************************************************************/
PRIVATE int relist_key_before_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    if(relist_key(gobj, tranger, topic, key) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot append record, its key cannot be listed: its row would follow rows no cell counts",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  An append whose md2 row was not written was not acknowledged: its
 *  content is cut back, so the file does not keep a record no row names.
 ***************************************************************************/
PRIVATE void cut_back_content(
    hgobj gobj,
    json_t *topic,
    const char *key,
    const char *file_id,
    off_t offset
)
{
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    char content_name[NAME_MAX + 8];
    char content_path[PATH_MAX];
    snprintf(content_name, sizeof(content_name), "%s.json", file_id);
    if(!build_path(content_path, sizeof(content_path), topic_directory, "keys", key, content_name, NULL)) {
        return;     // Error already logged
    }
    if(truncate(content_path, offset) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot cut back the content of an append whose md2 row was not written: the content file keeps a record no row names",
            "path",         "%s", content_path,
            "offset",       "%ld", (long)offset,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
}

/***************************************************************************
 *  The base of a key, `keys/<key>/.purged` (tranger2_delete_key_files()):
 *      {"upto": "<the last file id deleted>", "rows": <the rows they held>,
 *       "t": <when the last purge happened>}
 *  Return it (owned), or NULL (logged) when it cannot be read or does not
 *  say what a base says. Called only when the listing of the key has it.
 *  `read_errno` (optional) gets the errno of a file that could not be
 *  read, 0 for a file read that says no base.
 ***************************************************************************/
PRIVATE json_t *read_key_purged(
    hgobj gobj,
    const char *key_directory,
    BOOL say,       // FALSE: a failure said already, quiet
    int *read_errno
)
{
    if(read_errno) {
        *read_errno = 0;
    }
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), key_directory, PURGED_FILENAME, NULL)) {
        return NULL;    // Error already logged
    }
    json_error_t error;
    errno = 0;
    json_t *jn_purged = json_load_file(path, 0, &error);
    if(!jn_purged) {
        int last_errno = errno;
        if(read_errno) {
            *read_errno = last_errno;
        }
        if(!say) {
            return NULL;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot read the base of a purged key",
            "path",         "%s", path,
            "text",         "%s", error.text,
            "errno",        "%d", last_errno,
            "serrno",       "%s", last_errno? strerror(last_errno): "",
            NULL
        );
        return NULL;
    }
    const char *upto = json_string_value(json_object_get(jn_purged, "upto"));
    json_t *jn_rows = json_object_get(jn_purged, "rows");
    if(empty_string(upto) || !json_is_integer(jn_rows) || json_integer_value(jn_rows) < 0) {
        if(!say) {
            JSON_DECREF(jn_purged)
            return NULL;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The base of a purged key says no base: no 'upto' file id, or no 'rows'",
            "path",         "%s", path,
            "purged",       "%j", jn_purged,
            NULL
        );
        JSON_DECREF(jn_purged)
        return NULL;
    }
    return jn_purged;
}

/***************************************************************************
 *  A key whose base (`.purged`) cannot be read. It is not a base of 0,
 *  which would number the key from 1 again in silence: the key is flagged
 *  unlisted, as a key whose directory cannot be listed -- every load of it
 *  says load_failed, and an append into it reads the key again first, or
 *  is refused. The state of the `.purged` is noted beside the directory's,
 *  so a load tries again once it changed (key_dir_flag_cause_gone()), and
 *  so is the errno of a file that could not be read: a transient one is
 *  tried again at every load.
 ***************************************************************************/
PRIVATE void flag_key_purged_unreadable(
    hgobj gobj,
    json_t *key_cache,
    const char *topic_directory,
    const char *key,
    int read_errno      // 0: the file was read, and says no base
)
{
    gobj_log_error(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_TRANGER,
        "msg",              "%s", "The base of a purged key cannot be read: the key is flagged unlisted, every load of it says load_failed",
        "topic_directory",  "%s", topic_directory,
        "key",              "%s", key,
        NULL
    );
    json_object_set_new(key_cache, "unlisted", json_true());
    note_unlisted_state(key_cache, topic_directory, key);

    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), topic_directory, "keys", key, PURGED_FILENAME, NULL)) {
        return; // Error already logged
    }
    json_t *state = json_object_get(key_cache, "unlisted_state");
    if(state && read_errno) {
        json_object_set_new(state, "purged_errno", json_integer(read_errno));
    }
    struct stat st;
    if(state && stat(path, &st) == 0) {
        json_object_set_new(state, "purged_ctime",
            json_integer((json_int_t)st.st_ctim.tv_sec * 1000000000LL + st.st_ctim.tv_nsec));
        json_object_set_new(state, "purged_size", json_integer((json_int_t)st.st_size));
    }
}

/***************************************************************************
 *  Remove the hard links of the md2 files of a key that a purge deleted
 *  (`file_ids`) and a feed has not consumed (`disks/<rt_id>/<key>/<id>.md2`:
 *  a dead follower leaves them, and they keep the inode, and the disk, in
 *  use). What is not there is not an error.
 *  Return the links that could not be removed (logged), 0 when none.
 ***************************************************************************/
PRIVATE int remove_purged_links(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    json_t *file_ids    // not owned
)
{
    int failed = 0;
    char disks_root[PATH_MAX];
    if(!build_path(disks_root, sizeof(disks_root), topic_directory, "disks", NULL)) {
        return 1;   // Error already logged
    }
    DIR *dir = opendir(disks_root);
    if(!dir) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot remove the feeds' links of a purged period, opendir() of disks/ FAILED: the files of the period stay, removed at the next open",
                "path",         "%s", disks_root,
                "key",          "%s", key,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            failed++;
        }
        return failed;
    }
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        if(entry->d_name[0] == '.') {
            continue;   // ".", "..", a signal, a feed being removed (no rt id starts with '.')
        }
        int idx; json_t *jn_file_id;
        json_array_foreach(file_ids, idx, jn_file_id) {
            char filename[NAME_MAX + 1];
            char path[PATH_MAX];
            if(snprintf(filename, sizeof(filename), "%s.md2", json_string_value(jn_file_id)) >= (int)sizeof(filename)) {
                continue;   // a name no file can have
            }
            if(!build_path(path, sizeof(path), disks_root, entry->d_name, key, filename, NULL)) {
                failed++;
                continue;   // Error already logged
            }
            if(unlink(path) < 0 && errno != ENOENT && errno != ENOTDIR) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot remove a feed's link of a purged period, unlink() FAILED: the files of the period stay, removed at the next open",
                    "path",         "%s", path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
                failed++;
            }
        }
    }
    if(errno != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove every feed's link of a purged period, readdir() of disks/ FAILED: the files of the period stay, removed at the next open",
            "path",         "%s", disks_root,
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        failed++;
    }
    closedir(dir);
    return failed;
}

/***************************************************************************
 *  Remove the files of a key that a purge deleted (`file_ids`): the hard
 *  links of their md2 in the feeds' directories (remove_purged_links()),
 *  THEN their content, their md2 and the markers of the md2. The open of
 *  the master finishes a removal cut half way, and it finds the files to
 *  remove in keys/<key>/ only: so the links go first, and while one of
 *  them stays, so do the files of keys/ (up to 7.27.6 they went first, and
 *  a link left by a crash or a failed unlink() between the two was never
 *  removed: its inode kept the disk in use). What is not there is not an
 *  error.
 *  Return the files that could not be removed (logged), 0 when none.
 ***************************************************************************/
PRIVATE int remove_purged_files(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    json_t *file_ids    // not owned
)
{
    static const char *suffixes[] = {".json", ".md2", ".unordered", ".tm_unordered", NULL};

    int failed = remove_purged_links(gobj, topic_directory, key, file_ids);
    if(failed > 0) {
        return failed;  // Error already logged: the files stay, for the next open
    }

    char key_directory[PATH_MAX];
    if(!build_path(key_directory, sizeof(key_directory), topic_directory, "keys", key, NULL)) {
        return (int)json_array_size(file_ids);  // Error already logged
    }

    int idx; json_t *jn_file_id;
    json_array_foreach(file_ids, idx, jn_file_id) {
        const char *file_id = json_string_value(jn_file_id);
        for(int i = 0; suffixes[i]; i++) {
            char filename[NAME_MAX + 1];
            char path[PATH_MAX];
            if(snprintf(filename, sizeof(filename), "%s%s", file_id, suffixes[i]) >= (int)sizeof(filename)) {
                continue;   // a name no file can have
            }
            if(!build_path(path, sizeof(path), key_directory, filename, NULL)) {
                failed++;
                continue;   // Error already logged
            }
            if(unlink(path) < 0 && errno != ENOENT) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot remove a file of a purged period, unlink() FAILED: it is removed at the next open",
                    "path",         "%s", path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
                failed++;
            }
        }
    }
    return failed;
}

/***************************************************************************
 *  fsync() of a directory: its entries survive a power cut.
 *  Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int fsync_directory(hgobj gobj, const char *directory)
{
    int dir_fd = open(directory, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(dir_fd < 0 || fsync(dir_fd) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot fsync a directory",
            "path",         "%s", directory,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(dir_fd >= 0) {
            close(dir_fd);
        }
        return -1;
    }
    close(dir_fd);
    return 0;
}

/***************************************************************************
 *  Can the old files of a key go to `archive_directory`? It must be an
 *  absolute path of a directory that exists, on the filesystem of the topic
 *  (a hard link cannot cross filesystems), and neither inside the directory
 *  of the tranger nor holding it: the batches would land in the store.
 *  Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int check_archive_directory(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *archive_directory
)
{
    const char *topic_name = tranger2_topic_name(topic);
    const char *refusal = NULL;
    int err = 0;
    char real_archive[PATH_MAX];
    char real_tranger[PATH_MAX];
    struct stat st_archive;
    struct stat st_topic;

    if(archive_directory[0] != '/') {
        refusal = "Cannot archive the old files of a key, archive_directory is not an absolute path";
    } else if(!realpath(archive_directory, real_archive) || stat(real_archive, &st_archive) < 0) {
        refusal = "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist";
        err = errno;
    } else if(!S_ISDIR(st_archive.st_mode)) {
        refusal = "Cannot archive the old files of a key, archive_directory is not a directory";
    } else if(!realpath(json_string_value(json_object_get(tranger, "directory")), real_tranger) ||
            stat(json_string_value(json_object_get(topic, "directory")), &st_topic) < 0) {
        refusal = "Cannot archive the old files of a key, the directory of the tranger cannot be resolved";
        err = errno;
    } else if(st_archive.st_dev != st_topic.st_dev) {
        refusal = "Cannot archive the old files of a key, archive_directory is on another filesystem than the topic: a hard link cannot cross it";
    } else {
        size_t la = strlen(real_archive);
        size_t lt = strlen(real_tranger);
        if((strncmp(real_archive, real_tranger, lt) == 0 &&
                (real_archive[lt] == '/' || real_archive[lt] == 0)) ||
           (strncmp(real_tranger, real_archive, la) == 0 &&
                (real_tranger[la] == '/' || la == 1))) {
            refusal = "Cannot archive the old files of a key, archive_directory is inside the directory of the tranger, or holds it";
        }
    }

    if(refusal) {
        if(err) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_PARAMETER,
                "msg",              "%s", refusal,
                "topic",            "%s", topic_name,
                "key",              "%s", key,
                "archive_directory","%s", archive_directory,
                "errno",            "%d", err,
                "serrno",           "%s", strerror(err),
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_PARAMETER,
                "msg",              "%s", refusal,
                "topic",            "%s", topic_name,
                "key",              "%s", key,
                "archive_directory","%s", archive_directory,
                NULL
            );
        }
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The directory of the batches of a key,
 *  `<archive_directory>/<database>/<topic>/<key>`, made level by level: a
 *  level created is fsync'ed into its parent, so the path of a batch
 *  survives a power cut. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int make_archive_key_directory(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *archive_directory,
    char *directory,
    size_t directory_size
)
{
    int xpermission = (int)kw_get_int(gobj, tranger, "xpermission", 02770, KW_REQUIRED);
    const char *levels[] = {
        json_string_value(json_object_get(tranger, "database")),
        tranger2_topic_name(topic),
        key,
        NULL
    };

    if(!build_path(directory, directory_size, archive_directory, NULL)) {
        return -1;  // Error already logged
    }
    for(int i = 0; levels[i]; i++) {
        char parent[PATH_MAX];
        snprintf(parent, sizeof(parent), "%s", directory);
        if(!build_path(directory, directory_size, parent, levels[i], NULL)) {
            return -1;  // Error already logged
        }
        struct stat st;
        if(lstat(directory, &st) == 0) {
            if(!S_ISDIR(st.st_mode)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot archive the old files of a key, a level of its archive is not a directory",
                    "path",         "%s", directory,
                    NULL
                );
                return -1;
            }
            continue;
        }
        if(mkrdir(directory, xpermission) < 0) {
            return -1;  // Error already logged
        }
        if(fsync_directory(gobj, parent) < 0) {
            return -1;  // Error already logged
        }
    }
    return 0;
}

/***************************************************************************
 *  Hard-link the files a purge takes (`file_ids`) into a new BATCH of the
 *  archive, `<archive_directory>/<database>/<topic>/<key>/<upto>@<t>/`, with
 *  topic_desc.json and topic_cols.json (the schema of the rows, as it is
 *  now) and a manifest.json that says what the batch holds and from which
 *  g_rowid. It is built as `.new-<upto>@<t>` and renamed when it is whole
 *  and durable: a name that starts with '.' is a batch not finished, and
 *  a left-over one (a crash) is removed here. Nothing of the topic is
 *  touched. Return 0 with the path of the batch, or -1 (logged) with no
 *  batch.
 ***************************************************************************/
PRIVATE int archive_purged_files(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *file_ids,
    json_int_t base_before,
    json_int_t rows,
    uint64_t purge_t,
    const char *archive_directory,
    char *batch_path,
    size_t batch_path_size
)
{
    static const char *suffixes[] = {".json", ".md2", ".unordered", ".tm_unordered", NULL};
    static const char *topic_files[] = {"topic_desc.json", "topic_cols.json", NULL};
    const char *topic_name = tranger2_topic_name(topic);
    const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
    size_t n_files = json_array_size(file_ids);
    const char *upto = json_string_value(json_array_get(file_ids, n_files - 1));

    batch_path[0] = 0;

    char key_archive[PATH_MAX];
    if(make_archive_key_directory(
            gobj, tranger, topic, key, archive_directory, key_archive, sizeof(key_archive)) < 0) {
        return -1;  // Error already logged
    }

    /*
     *  A batch left half built by a crash: its purge did not happen
     */
    DIR *dir = opendir(key_archive);
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot archive the old files of a key, opendir() of its archive FAILED",
            "path",         "%s", key_archive,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(strncmp(entry->d_name, ".new-", 5) != 0) {
            continue;
        }
        char left[PATH_MAX];
        if(!build_path(left, sizeof(left), key_archive, entry->d_name, NULL) ||
                rmrdir(left) < 0) {
            closedir(dir);
            return -1;  // Error already logged
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Batch of an archive that was not finished removed: its purge did not happen",
            "path",         "%s", left,
            NULL
        );
    }
    closedir(dir);

    char batch_name[NAME_MAX + 1];
    char new_name[NAME_MAX + 1];
    char new_path[PATH_MAX];
    char final_path[PATH_MAX];
    if(snprintf(batch_name, sizeof(batch_name), "%s@%" PRIu64, upto, purge_t) >= (int)sizeof(batch_name) ||
       snprintf(new_name, sizeof(new_name), ".new-%s", batch_name) >= (int)sizeof(new_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot archive the old files of a key, the name of the batch is too long",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "upto",         "%s", upto,
            NULL
        );
        return -1;
    }
    if(!build_path(new_path, sizeof(new_path), key_archive, new_name, NULL) ||
       !build_path(final_path, sizeof(final_path), key_archive, batch_name, NULL)) {
        return -1;  // Error already logged
    }
    struct stat st;
    if(lstat(final_path, &st) == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot archive the old files of a key, its batch already exists",
            "path",         "%s", final_path,
            NULL
        );
        return -1;
    }
    int xpermission = (int)kw_get_int(gobj, tranger, "xpermission", 02770, KW_REQUIRED);
    if(mkrdir(new_path, xpermission) < 0) {
        return -1;  // Error already logged
    }

    /*
     *  The links: the content and the md2 of every file must be there, the
     *  markers only if they are
     */
    const char *failed = NULL;
    int err = 0;    // the errno of a link() that failed; 0 for a path too long (build_path() logged it)
    char src[PATH_MAX] = "";
    char dst[PATH_MAX] = "";
    int idx; json_t *jn_file_id;
    json_array_foreach(file_ids, idx, jn_file_id) {
        const char *file_id = json_string_value(jn_file_id);
        for(int i = 0; suffixes[i] && !failed; i++) {
            char filename[NAME_MAX + 1];
            if(snprintf(filename, sizeof(filename), "%s%s", file_id, suffixes[i]) >= (int)sizeof(filename)) {
                continue;   // a name no file can have
            }
            dst[0] = 0;     // a src that does not fit leaves no dst of the file before in the log
            if(!build_path(src, sizeof(src), topic_dir, "keys", key, filename, NULL) ||
               !build_path(dst, sizeof(dst), new_path, filename, NULL)) {
                failed = "the path of a file is too long";
                break;
            }
            if(link(src, dst) < 0 && !(errno == ENOENT && i >= 2)) {
                err = errno;
                failed = "link() of a file FAILED";
            }
        }
        if(failed) {
            break;
        }
    }
    for(int i = 0; topic_files[i] && !failed; i++) {
        dst[0] = 0;
        if(!build_path(src, sizeof(src), topic_dir, topic_files[i], NULL) ||
           !build_path(dst, sizeof(dst), new_path, topic_files[i], NULL)) {
            failed = "the path of a file is too long";
            break;
        }
        if(link(src, dst) < 0 && !(errno == ENOENT && i >= 1)) {
            err = errno;
            failed = "link() of a file of the topic FAILED";
        }
    }
    if(failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot archive the old files of a key, the batch cannot be built: nothing deleted",
            "reason",       "%s", failed,
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "src",          "%s", src,
            "dst",          "%s", dst,
            "errno",        "%d", err,
            "serrno",       "%s", err? strerror(err) : "",
            NULL
        );
        rmrdir(new_path);   // a failure here is logged by it, and removed at the next archive
        return -1;
    }

    /*
     *  The manifest: written durable, which fsyncs the batch directory too
     *  (its links), then the rename makes the batch whole
     */
    json_t *manifest = json_pack("{s:s, s:s, s:s, s:O, s:I, s:I, s:I, s:s, s:I}",
        "database", json_string_value(json_object_get(tranger, "database")),
        "topic", topic_name,
        "key", key,
        "files", file_ids,
        "rows", rows,
        "first_g_rowid", base_before + 1,
        "last_g_rowid", base_before + rows,
        "upto", upto,
        "t", (json_int_t)purge_t
    );
    int written = replace_json_file(gobj, tranger, new_path, "manifest.json", manifest, TRUE, TRUE);
    JSON_DECREF(manifest)
    if(written != 0) {
        // Error already logged: a batch that may not be durable deletes nothing
        rmrdir(new_path);
        return -1;
    }
    if(rename(new_path, final_path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot archive the old files of a key, rename() of its batch FAILED: nothing deleted",
            "path",         "%s", new_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        rmrdir(new_path);
        return -1;
    }
    if(fsync_directory(gobj, key_archive) < 0) {
        // Error already logged: the batch may not survive a power cut, nothing deleted
        rmrdir(final_path);
        return -1;
    }

    snprintf(batch_path, batch_path_size, "%s", final_path);
    return 0;
}

/***************************************************************************
 *  Archive: the batch is whole and its purge happened. A mark in
 *  <archive_directory>/.ready/ tells it to whoever ships the archive: it
 *  watches that one directory, not the tree (a rename() is told by no fs
 *  event, and a watch per key does not scale). The name of the mark is the
 *  path of the batch under the archive, <database>/<topic>/<key>/<batch>,
 *  with '%' written %25 and '/' written %2F. A hint, not a record: it is
 *  not fsync'ed, and a batch without one is found by the scan of the tree
 *  its reader makes when it starts.
 ***************************************************************************/
PRIVATE void mark_batch_ready(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const char *archive_directory,
    const char *batch_path
)
{
    const char *batch_name = strrchr(batch_path, '/');
    batch_name = batch_name? batch_name + 1 : batch_path;
    const char *parts[] = {
        json_string_value(json_object_get(tranger, "database")),
        topic_name,
        key,
        batch_name,
        NULL
    };

    char mark[NAME_MAX + 1];
    size_t len = 0;
    BOOL too_long = FALSE;
    for(int i = 0; parts[i] && !too_long; i++) {
        if(i > 0) {
            if(len + 3 > NAME_MAX) {
                too_long = TRUE;
                break;
            }
            memcpy(mark + len, "%2F", 3);
            len += 3;
        }
        for(const char *c = parts[i]; *c; c++) {
            size_t need = (*c == '%')? 3 : 1;
            if(len + need > NAME_MAX) {
                too_long = TRUE;
                break;
            }
            if(*c == '%') {
                memcpy(mark + len, "%25", 3);
            } else {
                mark[len] = *c;
            }
            len += need;
        }
    }
    mark[len] = 0;
    if(too_long) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Archive: the ready mark of a batch is longer than a file name: its reader finds it at its next scan",
            "path",         "%s", batch_path,
            NULL
        );
        return;
    }

    char ready_dir[PATH_MAX];
    char mark_path[PATH_MAX];
    if(!build_path(ready_dir, sizeof(ready_dir), archive_directory, ".ready", NULL) ||
       !build_path(mark_path, sizeof(mark_path), ready_dir, mark, NULL)) {
        return;  // Error already logged
    }
    if(!is_directory(ready_dir)) {
        int xpermission = (int)kw_get_int(gobj, tranger, "xpermission", 02770, KW_REQUIRED);
        if(mkrdir(ready_dir, xpermission) < 0) {
            return;  // Error already logged
        }
    }
    int rpermission = (int)kw_get_int(gobj, tranger, "rpermission", 0660, KW_REQUIRED);
    int fd = open(mark_path, O_CREAT|O_WRONLY|O_CLOEXEC, rpermission);
    if(fd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Archive: cannot write the ready mark of a batch: its reader finds it at its next scan",
            "path",         "%s", mark_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }
    close(fd);
    tr2_touch_path(tranger, ready_dir);
}

/***************************************************************************
 *  CLIENT, building the cache of a key: a md2 file listed and gone when it
 *  was opened. The master may have purged it meanwhile: its base, read
 *  again, covers the file. Then the base is the new one, the cells already
 *  counted of the files it covers go (their rows are in it), and the file
 *  is no flag. Up to 7.27.6 the file was flagged unreadable: the key was
 *  numbered without its rows, below the master, until a read applied the
 *  purge and renumbered it. Return TRUE when the base covers the file.
 ***************************************************************************/
PRIVATE BOOL purged_while_listed(
    hgobj gobj,
    json_t *key_cache,
    const char *topic_directory,
    const char *key,
    const char *file_id
)
{
    char md2_path[PATH_MAX];
    if(!md2_path_of(md2_path, sizeof(md2_path), topic_directory, key, file_id)) {
        return FALSE;   // Error already logged
    }
    if(access(md2_path, F_OK) == 0 || errno != ENOENT) {
        return FALSE;   // there: not a purge
    }
    char key_directory[PATH_MAX];
    if(!build_path(key_directory, sizeof(key_directory), topic_directory, "keys", key, NULL)) {
        return FALSE;   // Error already logged
    }
    json_t *jn_purged = read_key_purged(gobj, key_directory, FALSE, NULL);
    if(!jn_purged) {
        return FALSE;   // no base, or none readable: the key deleted, or damage; the flag says it
    }
    const char *upto = json_string_value(json_object_get(jn_purged, "upto"));
    if(cmp_file_ids(file_id, upto) > 0) {
        JSON_DECREF(jn_purged)
        return FALSE;
    }

    json_t *cache_files = json_object_get(key_cache, "files");
    while(json_array_size(cache_files) > 0) {
        const char *cell_id = json_string_value(json_object_get(json_array_get(cache_files, 0), "id"));
        if(!cell_id || cmp_file_ids(cell_id, upto) > 0) {
            break;
        }
        json_array_remove(cache_files, 0);
    }
    drop_flags_of_purged_files(key_cache, upto);
    json_object_set_new(json_object_get(key_cache, "total"), "purged",
        json_integer(json_integer_value(json_object_get(jn_purged, "rows")))
    );

    gobj_log_info(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_INFO,
        "msg",              "%s", "md2 file of the key purged by the master while its cache was built: its rows are in the base, read again",
        "topic_directory",  "%s", topic_directory,
        "key",              "%s", key,
        "file_id",          "%s", file_id,
        "upto",             "%s", upto,
        NULL
    );
    json_object_set_new(key_cache, "purged", jn_purged);
    return TRUE;
}

/***************************************************************************
 *  The time before which a md2 of the key was written with its contents
 *  already on the disk, or 0 when it is not known.
 *
 *  A power cut leaves rows without content (size_of_rows_with_content()) only
 *  in the files written in its last seconds: the kernel writes the rest to the
 *  disk before. The last file of the key, written at its mtime, says that the
 *  machine was alive then, so a file written an hour before it is not one of
 *  those, and its content file is not looked at: a stat() for each file is
 *  some 20% of the open of a store with many (measured, 7.36.0). The last file
 *  is always looked at.
 *  A copy that does not keep the times gives all of them the same one: every
 *  file is looked at.
 ***************************************************************************/
PRIVATE time_t time_of_contents_on_disk(const char *key_directory, const dir_array_t *key_files)
{
    const char *last = NULL;
    int md2_files = 0;
    for(int i = (int)key_files->count - 1; i >= 0 && md2_files < 2; i--) {
        size_t ln = strlen(key_files->items[i]);
        if(ln > 4 && strcmp(key_files->items[i] + ln - 4, ".md2") == 0) {
            md2_files++;
            last = last? last: key_files->items[i];
        }
    }
    char path[PATH_MAX];
    struct stat st;
    if(md2_files < 2 ||     // the only one is looked at
            !build_path(path, sizeof(path), key_directory, last, NULL) ||
            stat(path, &st) < 0) {
        return 0;   // not an error: every file is looked at
    }
    return st.st_mtim.tv_sec - CONTENTS_ON_DISK_S;
}

/***************************************************************************
 *  Get range time of a key
 *
 *  A md2 file that cannot be counted is not a file of 0 rows: its rows
 *  exist, and a key read without them is a SHORTER key that nothing
 *  flags. Up to 7.25.4 it was read so: a treedb came up after a restart
 *  with the node absent, and a create of its id wrote over the records
 *  nobody read. The key is flagged instead
 *  (flag_key_unreadable), for a md2 that cannot be opened or read. A md2
 *  whose size is not a whole number of rows is not damage: its last row is
 *  torn, an append that was never acknowledged (see
 *  load_first_and_last_record_md). A master cuts it back, a replica reads
 *  its whole rows.
 *
 *  A md2 of 0 rows gets no cell (a cell of 0 rows has the range of a
 *  zeroed row, 1970) and flags nothing. When its content file is not
 *  empty, that is what an append that was never acknowledged leaves: the
 *  content is written first and the md2 row after, and the row was never
 *  written (the md2 could not be created or written, or the process died
 *  between the two). It is not damage: flagging it would hide every
 *  acknowledged row of the files after it from a forward load, and make a
 *  treedb node with good older rows disappear. It is said with a warning
 *  naming the file, and the file is ignored. 7.25.4 ignored its rows too,
 *  without a warning.
 ***************************************************************************/
PRIVATE json_t *load_key_cache_from_disk(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    BOOL master
) {
    // NEW KEY in CACHE
    json_t *key_cache = create_cache_key();
    json_t *cache_files = json_object_get(key_cache, "files");

    char full_path[PATH_MAX];
    if(!build_path(full_path, sizeof(full_path), topic_directory, "keys", key, NULL)) {
        // Error already logged: a cut path is keys/ or above, not this key
        flag_key_unlisted(gobj, key_cache, topic_directory, key);
        return key_cache;
    }

    /*
     *  A master lists EVERY file of the key: the marker of its md2 files
     *  (`<file>.unordered`) is looked for in that listing, instead of a
     *  stat() per md2 file -- which made an open of a clean store slower
     *  than 7.25.4.
     *  Nobody else writes the store of a master, so the listing is still
     *  true once the files are read. A replica looks for the markers on
     *  disk AFTER reading each md2: the master writes a marker before its
     *  row, so a row the replica read has its marker there by then, and a
     *  listing taken before might not have it. A replica lists every file
     *  too, for the base of the key (below), with no syscall more.
     */
    dir_array_t da;

    if(find_files_with_suffix_array(
        gobj,
        full_path,
        NULL,
        &da
    ) < 0) {
        // Error already logged, the cause
        flag_key_unlisted(gobj, key_cache, topic_directory, key);
        return key_cache;
    }

    dir_array_sort(&da);

    /*
     *  The base of a key whose old files were deleted (DESIGN-retention.md,
     *  tranger2_delete_key_files()). The files at or before its `upto` are
     *  not counted: a master removes the ones still there, finishing a purge
     *  that a crash cut after its base was written, and a replica skips
     *  them. A base that cannot be read is not a base of 0, which would
     *  number the key from 1 again: the key is flagged.
     *  A `.purged.new` is a purge that did not happen (the crash came before
     *  its rename): the master removes it.
     */
    const char *purged_upto = NULL;
    if(master && key_file_listed(&da, PURGED_FILENAME ".new")) {
        char path_new[PATH_MAX];
        if(build_path(path_new, sizeof(path_new), full_path, PURGED_FILENAME ".new", NULL)) {
            if(unlink(path_new) < 0 && errno != ENOENT) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot remove the base of a purge that did not happen, unlink() FAILED",
                    "path",         "%s", path_new,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            } else {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "Base of a purge that did not happen removed: the key is as it was before it",
                    "path",         "%s", path_new,
                    NULL
                );
            }
        }
    }
    if(key_file_listed(&da, PURGED_FILENAME)) {
        int read_errno;
        json_t *jn_purged = read_key_purged(gobj, full_path, TRUE, &read_errno);
        if(!jn_purged) {
            // Error already logged
            dir_array_free(&da);
            flag_key_purged_unreadable(gobj, key_cache, topic_directory, key, read_errno);
            return key_cache;
        }
        json_object_set_new(key_cache, "purged", jn_purged);
        json_object_set_new(json_object_get(key_cache, "total"), "purged",
            json_integer(json_integer_value(json_object_get(jn_purged, "rows")))
        );
        purged_upto = json_string_value(json_object_get(jn_purged, "upto"));
    }

    /*
     *  The files a purge cut by a crash left behind, by their id: an md2,
     *  and a content or a marker whose md2 went first
     */
    json_t *purge_left = NULL;
    if(master && purged_upto) {
        static const char *suffixes[] = {".md2", ".json", ".unordered", ".tm_unordered", NULL};
        for(int i=0; i<da.count; i++) {
            const char *filename = da.items[i];
            if(filename[0] == '.') {
                continue;   // the base itself: no file id starts with '.'
            }
            size_t filename_len = strlen(filename);
            for(int j = 0; suffixes[j]; j++) {
                size_t suffix_len = strlen(suffixes[j]);
                if(filename_len <= suffix_len ||
                        strcmp(filename + filename_len - suffix_len, suffixes[j]) != 0) {
                    continue;
                }
                char file_id[NAME_MAX];
                snprintf(file_id, sizeof(file_id), "%.*s", (int)(filename_len - suffix_len), filename);
                if(cmp_file_ids(file_id, purged_upto) <= 0) {
                    if(!purge_left) {
                        purge_left = json_array();
                    }
                    size_t n = json_array_size(purge_left);
                    const char *prev = n? json_string_value(json_array_get(purge_left, n - 1)) : NULL;
                    if(!prev || strcmp(prev, file_id) != 0) {
                        json_array_append_new(purge_left, json_string(file_id));
                    }
                }
                break;
            }
        }
    }

    time_t written_after = time_of_contents_on_disk(full_path, &da);
    if(written_after) {
        old_files_not_looked_at = TRUE;
    }

    for(int i=0; i<da.count; i++) {
        char *filename = da.items[i];
        size_t filename_len = strlen(filename);
        if(filename_len < sizeof(".md2") - 1 ||
                strcmp(filename + filename_len - (sizeof(".md2") - 1), ".md2") != 0) {
            continue;   // a content file, a marker: the listing of a master has them all
        }
        char file_id[NAME_MAX];
        snprintf(file_id, sizeof(file_id), "%s", filename);
        char *dot = strrchr(file_id, '.');
        if(dot) {
            *dot = 0;
        }

        if(purged_upto && cmp_file_ids(file_id, purged_upto) <= 0) {
            continue;   // purged: its rows are in the base (a master removes it below)
        }

        char md2_name[NAME_MAX];    // a copy: the listing must stay sorted for key_file_listed()
        snprintf(md2_name, sizeof(md2_name), "%s", filename);
        json_t *cache_cell = load_cache_cell_from_disk(
            gobj,
            topic_directory,
            key,
            md2_name,   // warning .md2 removed
            NULL,       // no cell yet: the cache is being built
            master? &da: NULL,
            master,
            -1,
            written_after
        );
        if(!cache_cell) {
            // Error already logged, the cause
            if(!master && purged_while_listed(gobj, key_cache, topic_directory, key, file_id)) {
                purged_upto = json_string_value(
                    json_object_get(json_object_get(key_cache, "purged"), "upto")
                );
                continue;   // its rows are in the base the master wrote meanwhile
            }
            flag_key_unreadable(gobj, key_cache, topic_directory, key, file_id,
                "the md2 file cannot be read (see the log before)"
            );
            continue;
        }
        if(json_integer_value(json_object_get(cache_cell, "rows")) == 0) {
            JSON_DECREF(cache_cell)
            char content_name[NAME_MAX + 8];
            char content_path[PATH_MAX];
            snprintf(content_name, sizeof(content_name), "%s.json", file_id);
            if(!build_path(content_path, sizeof(content_path), full_path, content_name, NULL)) {
                // Error already logged: a name no file can have, no content lost
                continue;
            }
            off_t content_size = filesize(content_path);
            if(content_size > 0) {
                gobj_log_warning(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_TRANGER,
                    "msg",              "%s", "md2 file of the key with no rows and a content file that is not empty: an append that was never acknowledged, the file is ignored",
                    "topic_directory",  "%s", topic_directory,
                    "key",              "%s", key,
                    "file_id",          "%s", file_id,
                    "content_size",     "%ld", (long)content_size,
                    NULL
                );
            }
            continue;
        }
        if(json_object_get(cache_cell, "content_short")) {
            json_object_set_new(key_cache, "content_short", json_true());
        }
        json_array_append_new(cache_files, cache_cell);
    }

    dir_array_free(&da);

    if(purge_left) {
        gobj_log_info(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INFO,
            "msg",              "%s", "Files of a purged period still on disk, a purge cut by a crash: removed now",
            "topic_directory",  "%s", topic_directory,
            "key",              "%s", key,
            "files",            "%j", purge_left,
            NULL
        );
        remove_purged_files(gobj, topic_directory, key, purge_left);   // Errors already logged
        JSON_DECREF(purge_left)
    }

    return key_cache;
}

/***************************************************************************
 *  Write an integer field of a cache cell or of a key's totals.
 *  The cache is rewritten on every append: reuse the integer already there
 *  instead of allocating a new one and freeing the old (10 of each per
 *  append). Safe because nothing holds a reference to these integers:
 *  every reader copies the value, or deep-copies the cell (get_segments,
 *  tranger2_topic_key_range).
 ***************************************************************************/
PRIVATE void set_cache_int(json_t *dict, const char *key, json_int_t value)
{
    json_t *jn_value = json_object_get(dict, key);
    put_cache_int(dict, key, &jn_value, value);
}

/***************************************************************************
 *  The five integers of a cache cell or of a key's totals (NULL those it
 *  has not), to read and to write with put_cache_int() without looking
 *  them up again
 ***************************************************************************/
PRIVATE void get_cache_range(json_t *dict, cache_range_t *range)
{
    range->fr_t = json_object_get(dict, "fr_t");
    range->to_t = json_object_get(dict, "to_t");
    range->fr_tm = json_object_get(dict, "fr_tm");
    range->to_tm = json_object_get(dict, "to_tm");
    range->rows = json_object_get(dict, "rows");
}

/***************************************************************************
 *  set_cache_int() of a value already looked up: `*pjn_value` is what
 *  `key` holds in `dict` (NULL if nothing), and is left pointing to what
 *  it holds after the write
 ***************************************************************************/
PRIVATE void put_cache_int(json_t *dict, const char *key, json_t **pjn_value, json_int_t value)
{
    if(json_is_integer(*pjn_value)) {
        json_integer_set(*pjn_value, value);
    } else {
        json_t *jn_value = json_integer(value);
        if(json_object_set_new(dict, key, jn_value) == 0) {
            *pjn_value = jn_value;  // the dict holds it
        } else {
            *pjn_value = NULL;      // spent by the failed set
        }
    }
}

/***************************************************************************
 *  Update a cache cell with a new record metadata
 *  HACK tranger is only append. No update, no insert.
 *  The record can be deleted (it's unrecoverable).
 *  Only the master can write or delete, non-master only can read.
 *  The metadata `md2_record_t` can be updated only in two cases:
 *    - any bit in `user_flag`
 ***************************************************************************/
PRIVATE json_t *update_cache_cell(
    json_t *file_cache,
    const char *file_id,
    md2_record_t *md_record,
    int operation,  // -1 to subtract (NOT USED), 0 to set, +1 to add
    uint64_t rows_,
    cache_values_t *values  // what the cell holds after it, or NULL
)
{
    uint64_t file_from_t = (uint64_t)(-1);
    uint64_t file_to_t = 0;
    uint64_t file_from_tm = (uint64_t)(-1);
    uint64_t file_to_tm = 0;
    uint64_t rows = 0;
    cache_range_t range = {0};

    if(!file_cache) {
        file_cache = json_object();
        json_object_set_new(file_cache, "id", json_string(file_id));
    } else {
        get_cache_range(file_cache, &range);
        file_from_t = json_integer_value(range.fr_t);
        file_to_t = json_integer_value(range.to_t);
        file_from_tm = json_integer_value(range.fr_tm);
        file_to_tm = json_integer_value(range.to_tm);
        rows = json_integer_value(range.rows);
    }

    if(operation > 0) {
        rows += rows_;
    } else if(operation == 0) {
        rows = rows_;

    } else { // < 0
        // NOT USED
        rows -= rows_;
    }

    /*
     *  WARNING the times MUST be read through the accessors: in a
     *  md2_record_t the 16 high bits of __t__ carry the user_flag and those
     *  of __tm__ the system_flag (see USER_FLAG_MASK). The disk path arrives
     *  here already masked (load_first_and_last_record_md), the append path
     *  does NOT — taking the raw field stored a time with the flags baked in
     *  (a record with any user_flag or system_flag bit set poisoned the
     *  cache range, and every range check against it — get_segments' file
     *  selection included — went wrong).
     */
    uint64_t record_t = get_time_t(md_record);
    uint64_t record_tm = get_time_tm(md_record);

    if(record_t < file_from_t) {
        file_from_t = record_t;
    }
    if(record_t > file_to_t) {
        file_to_t = record_t;
    }

    if(record_tm < file_from_tm) {
        file_from_tm = record_tm;
    }
    if(record_tm > file_to_tm) {
        file_to_tm = record_tm;
    }

    put_cache_int(file_cache, "fr_t", &range.fr_t, (json_int_t)file_from_t);
    put_cache_int(file_cache, "to_t", &range.to_t, (json_int_t)file_to_t);
    put_cache_int(file_cache, "fr_tm", &range.fr_tm, (json_int_t)file_from_tm);
    put_cache_int(file_cache, "to_tm", &range.to_tm, (json_int_t)file_to_tm);
    put_cache_int(file_cache, "rows", &range.rows, (json_int_t)rows);

    if(values) {
        /*
         *  put_cache_int() leaves each pointer at what the cell holds now
         *  (NULL when it could not write it, and then the cell holds no
         *  integer there): reading them is reading the cell again
         */
        values->fr_t = json_integer_value(range.fr_t);
        values->to_t = json_integer_value(range.to_t);
        values->fr_tm = json_integer_value(range.fr_tm);
        values->to_tm = json_integer_value(range.to_tm);
        values->rows = json_integer_value(range.rows);
    }

    return file_cache;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *load_cache_cell_from_disk(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    char *filename, // md2 filename with extension, WARNING modified, .md2 removed
    json_t *known_cell, // the cell this file already has in memory, or NULL
    const dir_array_t *key_files,   // the key directory, listed and sorted, or NULL (see the function)
    BOOL master,        // a master cuts a torn last row back, a replica reads the whole rows
    int md2_fd,         // the md2 already open, or -1: opened by its path
    time_t written_after // the content of a md2 older than this is on the disk, 0: not known. See time_of_contents_on_disk()
)
{
    /*----------------------------------*
     *  Get the first and last record
     *----------------------------------*/
    md2_record_t md_first_record = {0};
    md2_record_t md_last_record = {0};

    BOOL content_short = FALSE;
    json_int_t file_rows = load_first_and_last_record_md(
        gobj,
        topic_directory,
        key,
        filename,
        master,
        md2_fd,
        known_cell? NULL: &content_short,   // a file already counted: only its new rows are read
        written_after,
        &md_first_record,
        &md_last_record
    );
    if(file_rows < 0) {
        // Error already logged
        return NULL;
    }

    /*---------------------------*
     *      Create the cell
     *---------------------------*/
    char *p = strrchr(filename, '.');
    if(p) {
        *p = 0;
        // Now filename is file_id
    }
    json_t *file_cache = update_cache_cell(0, filename, &md_first_record, 0, 1, NULL);
    update_cache_cell(file_cache, filename, &md_last_record, 0, file_rows, NULL);
    if(content_short) {
        json_object_set_new(file_cache, "content_short", json_true());
        content_short_seen = TRUE;
    }

    /*
     *  The first and the last row give the file's range only while its rows
     *  are in time order. A late record (a __t__ below the file's to_t) is
     *  the LAST row with a lower time, and the range read from it hides the
     *  file from time-range queries. The master marks such a file
     *  (mark_file_unordered); a marked one is read whole -- 32 bytes a row,
     *  sequentially -- and only that one.
     *  The tm range of a file not read whole is its first and last rows: an
     *  approximation when its __tm__ goes back. No query trusts it (a tm
     *  condition is a filter on every row); list-keys reports it. A
     *  `<file>.tm_unordered` left by 7.25.5..7.25.22 is ignored.
     */
    char marker[NAME_MAX+1];
    BOOL t_marked;
    if(!marker_fits(marker, sizeof(marker), topic_directory, key, filename, "unordered")) {
        /*
         *  A marker of this file cannot exist, its name or its path is too
         *  long (the master could not write it either, and logged it once):
         *  the file is taken as marked, read whole, never trusted. Not
         *  logged: a replica loads the file at every append of the master,
         *  and up to 7.29.3 an ERROR came with each load (name too
         *  long; a path too long was not seen, the file was taken as in
         *  order and a late row's file hidden from a t query).
         */
        t_marked = TRUE;
    } else if(key_files) {
        t_marked = key_file_listed(key_files, marker);
    } else {
        char key_directory[PATH_MAX];
        build_path(key_directory, sizeof(key_directory), topic_directory, "keys", key, NULL);
        t_marked = file_exists(key_directory, marker);
    }
    if(t_marked) {
        /*
         *  The rows already read need no second reading: a follower wakes
         *  up on every append of the master, and read the marked file WHOLE
         *  each time. A cell flagged in memory holds the range of every row
         *  it counted (it was read whole); only the rows after them are
         *  read, and the two ranges are joined.
         */
        json_int_t from_row = 1;
        if(known_cell && json_is_true(json_object_get(known_cell, "unordered"))) {
            join_cell_ranges(file_cache, known_cell);
            from_row = json_integer_value(json_object_get(known_cell, "rows")) + 1;
        }
        if(widen_cell_from_rows(gobj, topic_directory, key, filename, file_cache, from_row) < 0) {
            // Error already logged: the cell keeps the first/last range
        }
        json_object_set_new(file_cache, "unordered", json_true());
    }

    return file_cache;
}

/***************************************************************************
 *  Is `name` in the listing of a key directory? `key_files` is sorted by
 *  name (dir_array_sort, strcmp), so it is a binary search.
 ***************************************************************************/
PRIVATE BOOL key_file_listed(const dir_array_t *key_files, const char *name)
{
    json_int_t lo = 0;
    json_int_t hi = key_files->count;
    while(lo < hi) {
        json_int_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(key_files->items[mid], name);
        if(cmp == 0) {
            return TRUE;
        }
        if(cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Widen `cell`'s ranges (t and tm) to hold `other`'s too.
 ***************************************************************************/
PRIVATE void join_cell_ranges(json_t *cell, json_t *other)
{
    const char *lows[] = {"fr_t", "fr_tm", NULL};
    const char *highs[] = {"to_t", "to_tm", NULL};
    for(int i = 0; lows[i]; i++) {
        json_int_t a = json_integer_value(json_object_get(cell, lows[i]));
        json_int_t b = json_integer_value(json_object_get(other, lows[i]));
        if(b < a) {
            set_cache_int(cell, lows[i], b);
        }
    }
    for(int i = 0; highs[i]; i++) {
        json_int_t a = json_integer_value(json_object_get(cell, highs[i]));
        json_int_t b = json_integer_value(json_object_get(other, highs[i]));
        if(b > a) {
            set_cache_int(cell, highs[i], b);
        }
    }
}

/***************************************************************************
 *  Read the rows of a md2 file from `from_row` (1-based) on and widen the
 *  cell's ranges (t and tm) to what they really hold. Only for a file the
 *  master marked unordered; from row 1 it is the whole file.
 ***************************************************************************/
PRIVATE int widen_cell_from_rows(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    const char *file_id,
    json_t *cache_cell,
    json_int_t from_row
)
{
    char filename[NAME_MAX];
    snprintf(filename, sizeof(filename), "%s.md2", file_id);
    char full_path[PATH_MAX];
    if(!build_path(full_path, sizeof(full_path), topic_directory, "keys", key, filename, NULL)) {
        return -1;  // Error already logged: a cut path is a directory, open() takes it
    }

    int fd = open(full_path, O_RDONLY|O_CLOEXEC, 0);
    if(fd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open md2 file to widen its range",
            "path",         "%s", full_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    if(from_row > 1) {
        off_t offset = (off_t)(from_row - 1) * (off_t)sizeof(md2_record_t);
        if(lseek(fd, offset, SEEK_SET) != offset) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot seek md2 file to widen its range",
                "path",         "%s", full_path,
                "from_row",     "%ld", (long)from_row,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            close(fd);
            return -1;
        }
    }

    uint64_t fr_t = (uint64_t)json_integer_value(json_object_get(cache_cell, "fr_t"));
    uint64_t to_t = (uint64_t)json_integer_value(json_object_get(cache_cell, "to_t"));
    uint64_t fr_tm = (uint64_t)json_integer_value(json_object_get(cache_cell, "fr_tm"));
    uint64_t to_tm = (uint64_t)json_integer_value(json_object_get(cache_cell, "to_tm"));

    md2_record_t rows[1024];
    ssize_t ln;
    while((ln = read(fd, rows, sizeof(rows))) > 0) {
        size_t n = (size_t)ln / sizeof(md2_record_t);
        for(size_t i = 0; i < n; i++) {
            uint64_t t = (ntohll(rows[i].__t__)) & TIME_FLAG_MASK;
            uint64_t tm = (ntohll(rows[i].__tm__)) & TIME_FLAG_MASK;
            if(t < fr_t) {
                fr_t = t;
            }
            if(t > to_t) {
                to_t = t;
            }
            if(tm < fr_tm) {
                fr_tm = tm;
            }
            if(tm > to_tm) {
                to_tm = tm;
            }
        }
    }
    int ret = 0;
    if(ln < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read md2 file to widen its range",
            "path",         "%s", full_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        ret = -1;
    }
    close(fd);

    set_cache_int(cache_cell, "fr_t", (json_int_t)fr_t);
    set_cache_int(cache_cell, "to_t", (json_int_t)to_t);
    set_cache_int(cache_cell, "fr_tm", (json_int_t)fr_tm);
    set_cache_int(cache_cell, "to_tm", (json_int_t)to_tm);
    return ret;
}

/***************************************************************************
 *  Can the marker `<file_id>.<mark>` of a md2 file exist? Its name must fit
 *  in `marker` (NAME_MAX+1) and its path, <topic_directory>/keys/<key>/
 *  <marker>, in PATH_MAX. The writer (mark_file_unordered) and the reader
 *  (load_cache_cell_from_disk) ask the SAME question, so a marker that
 *  cannot exist is never looked for and its file is read whole. The length
 *  is the sum of the parts: build_path() makes it, or a shorter one (it
 *  drops a repeated '/'), so a marker that fits here fits there.
 ***************************************************************************/
PRIVATE BOOL marker_fits(
    char *marker,
    size_t marker_size,
    const char *topic_directory,
    const char *key,
    const char *file_id,
    const char *mark
)
{
    int len = snprintf(marker, marker_size, "%s.%s", file_id, mark);
    if(len < 0 || (size_t)len >= marker_size) {
        return FALSE;
    }
    size_t path_len = strlen(topic_directory) + strlen("/keys/") + strlen(key) + 1 + (size_t)len;
    return path_len < PATH_MAX? TRUE: FALSE;
}

/***************************************************************************
 *  A record arrived that the first and the last row of its file do not
 *  bound any more. Leave a marker beside the md2 so a load reads the file
 *  whole (see load_cache_cell_from_disk), and flag the cell. `mark`:
 *      "unordered"     a __t__ below the file's to_t (a late record)
 *  The marker is `<file>.<mark>`. Once per file: the cell remembers. A
 *  marker whose name or path is too long (marker_fits) is logged once and
 *  never tried again: a load reads that file whole.
 *
 *  The cell is flagged WHATEVER the disk says: this process then reads the
 *  file whole. A marker that cannot be written is logged, and the cell says
 *  so (`<mark>_not_on_disk`): every later append to the file tries it again
 *  (mark_file_before_append), because until it is there a reload -- or a
 *  replica -- misreads the file's range.
 *
 *  No fsync: an append is not fsync'ed either. Written before the md2 row
 *  (mark_file_before_append), the marker is never behind the row it
 *  describes for a process that dies; after a power cut the order holds on
 *  a journaled filesystem that commits its metadata in order (ext4).
 ***************************************************************************/
PRIVATE void mark_file_unordered(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    json_t *cache_cell,
    const char *mark
)
{
    char not_on_disk[NAME_MAX];
    snprintf(not_on_disk, sizeof(not_on_disk), "%s_not_on_disk", mark);
    BOOL retry = json_is_true(json_object_get(cache_cell, not_on_disk));
    if(json_is_true(json_object_get(cache_cell, mark)) && !retry) {
        return;
    }
    json_object_set_new(cache_cell, mark, json_true());

    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    char marker[NAME_MAX+1];
    char path[PATH_MAX];
    if(!marker_fits(marker, sizeof(marker), topic_directory, key, file_id, mark) ||
            !build_path(path, sizeof(path), topic_directory, "keys", key, marker, NULL)) {
        /*
         *  The marker can never be written: its name or its path is too
         *  long, and they do not change. Logged ONCE for the file: no
         *  `<mark>_not_on_disk`, nothing to try again, and the cell keeps
         *  `<mark>`, so a later append returns above. A load does not
         *  look for it either (marker_fits()), it reads the file whole.
         *  Up to 7.29.3 every late append tried it again and
         *  build_path() logged an ERROR with a stack each time.
         */
        json_object_del(cache_cell, not_on_disk);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot mark md2 file, the marker name or path is too long: a load reads it whole (logged once)",
            "topic",        "%s", tranger2_topic_name(topic),
            "topic_directory", "%s", topic_directory,
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "mark",         "%s", mark,
            NULL
        );
        return;
    }
    int fd = newfile(path, (int)kw_get_int(gobj, tranger, "rpermission", 0660, KW_REQUIRED), FALSE);
    if(fd < 0 && !is_regular_file(path)) {
        if(!retry) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot mark md2 file, a reload will misread its time range",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        // else: Error already logged when the marker was first missed
        json_object_set_new(cache_cell, not_on_disk, json_true());
        return;
    }
    if(fd >= 0) {
        close(fd);
        tr2_touch_path(tranger, path);
        tr2_touch_parent(tranger, path);
    }
    if(retry) {
        json_object_del(cache_cell, not_on_disk);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "md2 file marked, the marker missed earlier is written",
            "path",         "%s", path,
            NULL
        );
    }
}

/***************************************************************************
 *  Mark the record's file BEFORE its md2 row is written, when the record
 *  is one the first and the last row of the file do not bound (see
 *  mark_file_unordered). A process that dies between the two leaves a
 *  marker with no row behind it -- which costs a whole read of the file
 *  at the next load -- and never a row with no marker, which hid rows.
 *  A marker still missing is tried again here, on any append to the file.
 ***************************************************************************/
PRIVATE void mark_file_before_append(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    json_t *cell,           // the file's cell (find_cache_cell), or NULL
    md2_record_t *md_record
)
{
    if(!cell) {
        return;     // The first row of the file: nothing to be out of order with
    }
    if(get_time_t(md_record) < (uint64_t)json_integer_value(json_object_get(cell, "to_t")) ||
            json_is_true(json_object_get(cell, "unordered_not_on_disk"))) {
        mark_file_unordered(gobj, tranger, topic, key, file_id, cell, "unordered");
    }
}

/***************************************************************************
 *  A cell read again from disk (a follower's update): its RANGE is the
 *  union of what was known and what was read, never what was read alone.
 *  The read gives the first/last rows, and after a late record the last
 *  row is not the file's maximum.
 ***************************************************************************/
PRIVATE void merge_cache_cell(json_t *cur_cache_cell, json_t *new_cache_cell)
{
    const char *mins[] = {"fr_t", "fr_tm", NULL};
    const char *maxs[] = {"to_t", "to_tm", NULL};
    for(int i = 0; mins[i]; i++) {
        json_int_t a = json_integer_value(json_object_get(cur_cache_cell, mins[i]));
        json_int_t b = json_integer_value(json_object_get(new_cache_cell, mins[i]));
        if(a < b) {
            json_object_set_new(new_cache_cell, mins[i], json_integer(a));
        }
    }
    for(int i = 0; maxs[i]; i++) {
        json_int_t a = json_integer_value(json_object_get(cur_cache_cell, maxs[i]));
        json_int_t b = json_integer_value(json_object_get(new_cache_cell, maxs[i]));
        if(a > b) {
            json_object_set_new(new_cache_cell, maxs[i], json_integer(a));
        }
    }
    json_object_update_new(cur_cache_cell, new_cache_cell);
}

/***************************************************************************
 *  Read one md2 row at `offset`. Return 0, or -1 (logged).
 *  A short read returns a count and leaves errno as it was: errno says
 *  something only when read() returned -1.
 ***************************************************************************/
PRIVATE int read_md2_row(
    hgobj gobj,
    int fd,
    const char *full_path,
    off_t offset,
    md2_record_t *md_record,
    uint16_t *psystem_flag, // the system_flag of the row, or NULL
    const char *which   // "first", "last", "before last" or "end" (the 32 bytes at the end of a torn md2)
)
{
    ssize_t ln = pread(fd, md_record, sizeof(md2_record_t), offset);
    if(ln < 0) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read a record of md2 file, read FAILED",
            "path",         "%s", full_path,
            "row",          "%s", which,
            "offset",       "%ld", (long)offset,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    if(ln != (ssize_t)sizeof(md2_record_t)) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read a record of md2 file, short read",
            "path",         "%s", full_path,
            "row",          "%s", which,
            "offset",       "%ld", (long)offset,
            "read",         "%ld", (long)ln,
            "expected",     "%ld", (long)sizeof(md2_record_t),
            NULL
        );
        return -1;
    }
    md_record->__t__ = (ntohll(md_record->__t__)) & TIME_FLAG_MASK;
    md_record->__tm__ = ntohll(md_record->__tm__);
    if(psystem_flag) {
        *psystem_flag = get_system_flag(md_record);
    }
    md_record->__tm__ &= TIME_FLAG_MASK;
    md_record->__offset__ = ntohll(md_record->__offset__);
    md_record->__size__ = ntohll(md_record->__size__);
    return 0;
}

/***************************************************************************
 *  Read `size` bytes of the content at `offset` in parts, with no block of
 *  their size. Set `*pnul` when one of them is a NUL, `*pnonzero` when one
 *  is not. The read stops when a NUL is found and, with `zeros` (the
 *  question is whether every byte is 0), a byte that is not 0 too.
 *
 *  Return 0, or -1 (a CRITICAL logged) when the content file cannot be
 *  read, or no memory.
 ***************************************************************************/
PRIVATE int scan_content_in_parts(
    hgobj gobj,
    int content_fd,
    const char *content_path,
    uint64_t offset,
    uint64_t size,
    BOOL zeros,
    BOOL *pnul,
    BOOL *pnonzero
)
{
    *pnul = FALSE;
    *pnonzero = FALSE;

    size_t part = CONTENT_SCAN_PART;
    if(part > gbmem_get_maximum_block()) {
        part = gbmem_get_maximum_block();
    }
    if(part > size) {
        part = (size_t)size;
    }
    char *p = gbmem_malloc(part);
    if(!p) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Cannot check the torn tail of a md2 file, no memory to read a content: not cut",
            "path",         "%s", content_path,
            "size",         "%lu", (unsigned long)part,
            NULL
        );
        return -1;
    }

    uint64_t done = 0;
    while(done < size) {
        size_t want = (size - done < part)? (size_t)(size - done): part;
        ssize_t ln = pread(content_fd, p, want, (off_t)(offset + done));
        if(ln != (ssize_t)want) {
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot check the torn tail of a md2 file, its content file cannot be read: not cut",
                "path",         "%s", content_path,
                "offset",       "%lu", (unsigned long)(offset + done),
                "read",         "%ld", (long)ln,
                "errno",        "%d", ln < 0? errno: 0,
                "serrno",       "%s", ln < 0? strerror(errno): "short read",
                NULL
            );
            gbmem_free(p);
            return -1;
        }
        for(size_t i = 0; i < want; i++) {
            if(p[i] == 0) {
                *pnul = TRUE;
            } else {
                *pnonzero = TRUE;
            }
        }
        done += want;
        if(*pnul && (!zeros || *pnonzero)) {
            break;
        }
    }
    gbmem_free(p);
    return 0;
}

/***************************************************************************
 *  md2_row_content_is_whole() for the row of an encrypted record, whose
 *  content is inside the content file: see there.
 ***************************************************************************/
PRIVATE int md2_row_frame_is_whole(
    hgobj gobj,
    const char *topic_name,
    const char *key,
    const char *file_id,
    int content_fd,
    const char *content_path,
    const md2_record_t *row,
    uint16_t system_flag
)
{
    BOOL deleted = (system_flag & sf_deleted_instance)? TRUE: FALSE;
    BOOL large = (row->__size__ > gbmem_get_maximum_block())? TRUE: FALSE;

    if(row->__size__ <= TR2_FRAME_OVERHEAD && !deleted) {
        return CONTENT_NOT_WHOLE;
    }

    size_t want = large? TR2_FRAME_HEADER_SIZE: (size_t)row->__size__;
    if(want > row->__size__) {
        want = (size_t)row->__size__;
    }
    uint8_t *p = gbmem_malloc(want);
    if(!p) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Cannot check the torn tail of a md2 file, no memory to read a content: not cut",
            "path",         "%s", content_path,
            "size",         "%lu", (unsigned long)want,
            NULL
        );
        return -1;
    }
    ssize_t ln = pread(content_fd, p, want, (off_t)row->__offset__);
    if(ln != (ssize_t)want) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot check the torn tail of a md2 file, its content file cannot be read: not cut",
            "path",         "%s", content_path,
            "offset",       "%lu", (unsigned long)row->__offset__,
            "read",         "%ld", (long)ln,
            "errno",        "%d", ln < 0? errno: 0,
            "serrno",       "%s", ln < 0? strerror(errno): "short read",
            NULL
        );
        gbmem_free(p);
        return -1;
    }

    int whole = CONTENT_NOT_WHOLE;
    if(deleted && p[0] == 0) {
        /*
         *  A deleted instance: every byte is 0
         */
        if(large) {
            BOOL nul;
            BOOL nonzero;
            gbmem_free(p);
            if(scan_content_in_parts(
                    gobj, content_fd, content_path, row->__offset__, row->__size__,
                    TRUE, &nul, &nonzero) < 0) {
                return -1;  // Error already logged
            }
            return nonzero? CONTENT_NOT_WHOLE: CONTENT_WHOLE;
        }
        whole = CONTENT_WHOLE;
        for(uint64_t i = 0; i < row->__size__; i++) {
            if(p[i] != 0) {
                whole = CONTENT_NOT_WHOLE;
                break;
            }
        }
    } else if(row->__size__ > TR2_FRAME_OVERHEAD &&
            tr2_cipher_check_frame(p, (size_t)row->__size__) == 0) {
        if(large) {
            whole = CONTENT_TOO_LARGE;
        } else {
            int opened = cipher_open(
                gobj,
                tranger_of_path(content_path),
                topic_name,
                key,
                file_id,
                row->__offset__,
                get_time_t(row),
                get_time_tm(row),
                p,
                (size_t)row->__size__,
                NULL
            );
            if(opened >= 0) {
                whole = CONTENT_WHOLE;
            } else if(opened == TR2_CIPHER_NO_KEY) {
                whole = CONTENT_NO_KEY;
            } else if(opened == TR2_CIPHER_BAD_TAG) {
                whole = CONTENT_BAD_TAG;
            } else if(opened == TR2_CIPHER_FAILED) {
                gbmem_free(p);
                return -1;  // Error already logged
            }
        }
    }
    gbmem_free(p);
    return whole;
}

/***************************************************************************
 *  Is the content that `row` names WHOLE: what an append wrote for it?
 *  An append writes the text of a json value and one NUL after it (see
 *  tranger2_append_record: json_dumps() and __size__ = its length + 1), so
 *  the content is whole when:
 *    - it is inside the content file (up to `content_size`), and
 *    - its last byte is the NUL, no other byte is a NUL, and the bytes
 *      before the NUL are one json value, read with the flags of a read
 *      of a record (RECORD_LOAD_FLAGS), or
 *    - the row is a deleted instance (sf_deleted_instance) and every byte
 *      is 0: tranger2_delete_instance() zeroes it.
 *  The content of an encrypted record (sf_cipher_record in its row) is a
 *  frame (tr2_cipher.h), with no NUL at its end. It is whole when it is
 *  inside the content file, its header is the header of a frame, and its
 *  tag verifies with the key of the store: a stronger check than a parse.
 *  The tag covers the topic, the key, the file, the offset and the two
 *  times of the row, so a frame that another row names does not verify. Without the key of the frame
 *  (a store with no keys, another key version) the check cannot tell:
 *  CONTENT_NO_KEY. A frame whose tag does not verify is CONTENT_BAD_TAG:
 *  its bytes changed, or the row names another place, or this process was
 *  given the keys of another store. A frame larger than the largest memory
 *  block is CONTENT_TOO_LARGE when its header is good.
 *  sf_zip_record is not implemented: an append writes no other content.
 *  If it is implemented, this check must know its content too.
 *
 *  A content that this process cannot parse is not a content that is not
 *  a record. MEM_MAX_BLOCK is set per yuno, and the yuno that wrote the
 *  content can have a larger one. Two cases:
 *    - the content is larger than the largest memory block: its bytes are
 *      read in parts. A NUL before its last byte says that it is not whole
 *      (and, for a deleted instance, a byte that is not 0), with no block
 *      of its size. When its only NUL is the last byte, the check cannot
 *      tell: CONTENT_TOO_LARGE.
 *    - the content fits in the block, and its parse fails for memory (a
 *      long string, a long array or object: see parse_failed_for_memory).
 *      The check cannot tell either: CONTENT_TOO_LARGE.
 *  The caller does not cut on CONTENT_TOO_LARGE.
 *
 *  Return CONTENT_WHOLE, CONTENT_NOT_WHOLE, CONTENT_TOO_LARGE,
 *  CONTENT_NO_KEY, CONTENT_BAD_TAG, or -1 (a CRITICAL logged) when the
 *  check cannot run: the
 *  content file cannot be read, or no memory.
 ***************************************************************************/
PRIVATE int md2_row_content_is_whole(
    hgobj gobj,
    const char *topic_name,
    const char *key,
    const char *file_id,
    int content_fd,
    const char *content_path,
    const md2_record_t *row,
    uint16_t system_flag,
    uint64_t content_size
)
{
    if(row->__size__ < 2 ||
            row->__offset__ > content_size ||
            row->__size__ > content_size - row->__offset__) {
        return CONTENT_NOT_WHOLE;
    }

    if(system_flag & sf_cipher_record) {
        /*
         *  A frame starts with its version, and a deleted one with a 0.
         *  Another first byte is a plain record that carries the flag (a
         *  topic created with sf_cipher_record up to 7.35.0): checked
         *  below as the plain content it is.
         */
        uint8_t first = 0;
        ssize_t first_ln = pread(content_fd, &first, 1, (off_t)row->__offset__);
        if(first_ln != 1) {
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot check the torn tail of a md2 file, its content file cannot be read: not cut",
                "path",         "%s", content_path,
                "offset",       "%lu", (unsigned long)row->__offset__,
                "read",         "%ld", (long)first_ln,
                "errno",        "%d", first_ln < 0? errno: 0,
                "serrno",       "%s", first_ln < 0? strerror(errno): "short read",
                NULL
            );
            return -1;
        }
        if(tr2_is_frame_version(first) || first == 0) {
            return md2_row_frame_is_whole(
                gobj, topic_name, key, file_id, content_fd, content_path, row, system_flag
            );
        }
    }

    /*
     *  The last byte first: it is a NUL for every whole content, and a row
     *  that is not one fails here without a read of its size
     */
    char last = 1;
    off_t last_at = (off_t)(row->__offset__ + row->__size__ - 1);
    ssize_t ln = pread(content_fd, &last, 1, last_at);
    if(ln != 1) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot check the torn tail of a md2 file, its content file cannot be read: not cut",
            "path",         "%s", content_path,
            "offset",       "%ld", (long)last_at,
            "read",         "%ld", (long)ln,
            "errno",        "%d", ln < 0? errno: 0,
            "serrno",       "%s", ln < 0? strerror(errno): "short read",
            NULL
        );
        return -1;
    }
    if(last != 0) {
        return CONTENT_NOT_WHOLE;
    }

    if(row->__size__ > gbmem_get_maximum_block()) {
        BOOL deleted = (system_flag & sf_deleted_instance)? TRUE: FALSE;
        BOOL nul;
        BOOL nonzero;
        if(scan_content_in_parts(
                gobj, content_fd, content_path, row->__offset__, row->__size__ - 1,
                deleted, &nul, &nonzero) < 0) {
            return -1;  // Error already logged
        }
        if(!nul) {
            return CONTENT_TOO_LARGE;
        }
        if(deleted && !nonzero) {
            return CONTENT_WHOLE;
        }
        return CONTENT_NOT_WHOLE;
    }

    char *p = gbmem_malloc(row->__size__);
    if(!p) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Cannot check the torn tail of a md2 file, no memory to read a content: not cut",
            "path",         "%s", content_path,
            "size",         "%lu", (unsigned long)row->__size__,
            NULL
        );
        return -1;
    }
    ln = pread(content_fd, p, row->__size__, (off_t)row->__offset__);
    if(ln != (ssize_t)row->__size__) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot check the torn tail of a md2 file, its content file cannot be read: not cut",
            "path",         "%s", content_path,
            "offset",       "%lu", (unsigned long)row->__offset__,
            "read",         "%ld", (long)ln,
            "errno",        "%d", ln < 0? errno: 0,
            "serrno",       "%s", ln < 0? strerror(errno): "short read",
            NULL
        );
        gbmem_free(p);
        return -1;
    }

    int whole = CONTENT_NOT_WHOLE;
    if(!memchr(p, 0, row->__size__ - 1)) {
        json_error_t error = {0};
        json_t *jn = json_loadb(p, row->__size__ - 1, RECORD_LOAD_FLAGS, &error);
        if(jn) {
            whole = CONTENT_WHOLE;
            JSON_DECREF(jn)
        } else if(parse_failed_for_memory(&error)) {
            whole = CONTENT_TOO_LARGE;
        }
    } else if(system_flag & sf_deleted_instance) {
        whole = CONTENT_WHOLE;
        for(uint64_t i = 0; i < row->__size__; i++) {
            if(p[i] != 0) {
                whole = CONTENT_NOT_WHOLE;
                break;
            }
        }
    }
    gbmem_free(p);
    return whole;
}

/***************************************************************************
 *  The rules of check_torn_md2_tail(), with the md2 (`fd`) and its content
 *  file (`content_fd`) open. Return 0 when the tail can be cut, or (a
 *  CRITICAL logged) TORN_TAIL_NOT_CUT when it must not be cut, or
 *  TORN_TAIL_NOT_CHECKED when a row or a content cannot be read.
 ***************************************************************************/
PRIVATE int check_torn_md2_rows(
    hgobj gobj,
    const char *topic_name,
    const char *key,
    const char *file_id,
    int fd,
    const char *md2_path,
    off_t md2_size,
    int content_fd,
    const char *content_path,
    uint64_t content_size
)
{
    off_t row_size = (off_t)sizeof(md2_record_t);

    /*
     *  Rule 1: the 32 bytes at the end are not a row of its own
     */
    off_t end_at = md2_size - row_size;
    md2_record_t end_row;
    uint16_t end_flag;
    if(read_md2_row(gobj, fd, md2_path, end_at, &end_row, &end_flag, "end") < 0) {
        return TORN_TAIL_NOT_CHECKED;  // Error already logged
    }
    const char *end_cause = NULL;
    if(end_row.__size__ > 0 &&
            end_row.__offset__ < content_size &&
            end_row.__size__ == content_size - end_row.__offset__) {
        end_cause = "its content ends the content file";
    } else {
        int whole = md2_row_content_is_whole(
            gobj, topic_name, key, file_id, content_fd, content_path, &end_row, end_flag, content_size
        );
        if(whole < 0) {
            return TORN_TAIL_NOT_CHECKED;  // Error already logged
        }
        if(whole == CONTENT_WHOLE) {
            end_cause = "its content is a whole record of the content file";
        } else if(whole == CONTENT_TOO_LARGE) {
            end_cause = "its content has no NUL but the one at its end, and this process has not the memory to parse it (MEM_MAX_BLOCK): it can be a record written by a yuno with a larger block";
        } else if(whole == CONTENT_NO_KEY) {
            end_cause = "its content is the frame of an encrypted record, and this process has not its key (tranger2_set_keys): it cannot be checked";
        }
    }
    if(end_cause) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "md2 file of the key ends in a whole row that is not on a row boundary: written by 7.25.4 after a torn row; not cut, repair it by hand",
            "cause",        "%s", end_cause,
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "path",         "%s", md2_path,
            "md2_size",     "%ld", (long)md2_size,
            "content_size", "%lu", (unsigned long)content_size,
            "row_at",       "%ld", (long)end_at,
            "__offset__",   "%lu", (unsigned long)end_row.__offset__,
            "__size__",     "%lu", (unsigned long)end_row.__size__,
            NULL
        );
        return TORN_TAIL_NOT_CUT;
    }

    /*
     *  Rule 2: the last whole row, and the row before it, are good rows
     */
    off_t last_at = md2_size - (md2_size % row_size) - row_size;
    md2_record_t last_row;
    uint16_t last_flag;
    if(read_md2_row(gobj, fd, md2_path, last_at, &last_row, &last_flag, "last") < 0) {
        return TORN_TAIL_NOT_CHECKED;  // Error already logged
    }
    const char *cause = NULL;
    BOOL why_not_checked = FALSE;   // for want of the good keys: nothing to repair yet
    off_t bad_at = last_at;
    md2_record_t *bad_row = &last_row;
    md2_record_t prev_row;
    int whole = md2_row_content_is_whole(
        gobj, topic_name, key, file_id, content_fd, content_path, &last_row, last_flag, content_size
    );
    if(whole < 0) {
        return TORN_TAIL_NOT_CHECKED;  // Error already logged
    }
    if(whole == CONTENT_TOO_LARGE) {
        cause = "this process has not the memory to parse its content (MEM_MAX_BLOCK): it cannot be checked";
    } else if(whole == CONTENT_NO_KEY) {
        cause = "its content is the frame of an encrypted record, and this process has not its key (tranger2_set_keys): it cannot be checked";
        why_not_checked = TRUE;
    } else if(whole == CONTENT_BAD_TAG) {
        cause = CAUSE_BAD_TAG;
        why_not_checked = TRUE;
    } else if(whole == CONTENT_NOT_WHOLE) {
        if(last_row.__size__ == 0 ||
                last_row.__offset__ > content_size ||
                last_row.__size__ > content_size - last_row.__offset__) {
            cause = "its content is not inside the content file";
        } else {
            cause = "its content is not a record";
        }
    } else if(last_at >= row_size) {
        uint16_t prev_flag;
        if(read_md2_row(gobj, fd, md2_path, last_at - row_size, &prev_row, &prev_flag,
                "before last") < 0) {
            return TORN_TAIL_NOT_CHECKED;  // Error already logged
        }
        whole = md2_row_content_is_whole(
            gobj, topic_name, key, file_id, content_fd, content_path, &prev_row, prev_flag, content_size
        );
        if(whole < 0) {
            return TORN_TAIL_NOT_CHECKED;  // Error already logged
        }
        if(whole == CONTENT_TOO_LARGE) {
            cause = "this process has not the memory to parse the content of the whole row before it (MEM_MAX_BLOCK): it cannot be checked";
            bad_at = last_at - row_size;
            bad_row = &prev_row;
        } else if(whole == CONTENT_NO_KEY) {
            cause = "the content of the whole row before it is the frame of an encrypted record, and this process has not its key (tranger2_set_keys): it cannot be checked";
            why_not_checked = TRUE;
            bad_at = last_at - row_size;
            bad_row = &prev_row;
        } else if(whole == CONTENT_BAD_TAG) {
            cause = CAUSE_BAD_TAG;
            why_not_checked = TRUE;
            bad_at = last_at - row_size;
            bad_row = &prev_row;
        } else if(whole == CONTENT_NOT_WHOLE) {
            cause = "the whole row before it is not a good row";
            bad_at = last_at - row_size;
            bad_row = &prev_row;
        } else if(prev_row.__offset__ + prev_row.__size__ > last_row.__offset__) {
            cause = "its content starts before the end of the content of the row before it";
        }
    }
    if(cause) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", why_not_checked?
                "md2 file of the key ends in a part of a row, and its last whole rows cannot be checked with the keys of this process: not cut, give the store its keys and open it again" :
                "md2 file of the key ends in a part of a row after a last whole row that is not valid: not cut, repair it by hand",
            "cause",        "%s", cause,
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "path",         "%s", md2_path,
            "md2_size",     "%ld", (long)md2_size,
            "content_size", "%lu", (unsigned long)content_size,
            "row_at",       "%ld", (long)bad_at,
            "__offset__",   "%lu", (unsigned long)bad_row->__offset__,
            "__size__",     "%lu", (unsigned long)bad_row->__size__,
            NULL
        );
        return TORN_TAIL_NOT_CUT;
    }

    return 0;
}

/***************************************************************************
 *  A md2 whose size is not a whole number of rows: can its tail be taken
 *  for a torn row, and cut back? Return 0 when yes. When not, a CRITICAL
 *  is logged and the return says why:
 *    - TORN_TAIL_NOT_CUT: the check found a tail that must not be cut.
 *    - TORN_TAIL_NOT_CHECKED: the check could not run (a file that cannot
 *      be opened or read, no memory). That says nothing about the file.
 *  `fd` is the md2, open for reading. `content_end` is where
 *  the content the md2 describes ends: an append passes the offset of its
 *  own record, which it already wrote to the content file; -1 takes the
 *  size of the content file.
 *
 *  Two shapes end on no row boundary:
 *    - a TORN ROW: whole rows, then 1 to 31 bytes of a row whose write did
 *      not end. That append was never acknowledged, and the cut is safe.
 *    - the shape 7.25.4 left: whole rows, the bytes of a torn row, then
 *      rows that 7.25.4 wrote at the end of the file and acknowledged. The
 *      last 32 bytes of the file are the last of these rows. A cut removes
 *      the end of that row.
 *  After the last row, the content file can have content that no row
 *  names: an append killed between its content and its md2 row, which
 *  7.25.4 did not cut back.
 *
 *  A row's content is WHOLE when it is what an append wrote for it: inside
 *  the content file, one json value and one NUL after it (or only zeros,
 *  for a deleted instance), see md2_row_content_is_whole(). E is the 32
 *  bytes at the end of the md2 read as a row, L the last whole row (on a
 *  row boundary), P the whole row before L. The tail is taken for a torn
 *  row only when:
 *    1. E is NOT a row of its own: its content does not end exactly at
 *       the end of the content, and its content is not whole; and
 *    2. L's content is whole, and, when there is a P, P's content is
 *       whole and ends at or before the start of L's.
 *  When 1 fails, it is the shape 7.25.4 left. When 2 fails, the tail does
 *  not follow good rows, and a cut does not make the file good.
 *
 *  Why 1 fails for every file 7.25.4 left. E is the last row 7.25.4 wrote
 *  and acknowledged. Its content was written before it, with the same
 *  bytes as now (json text and a NUL): it is whole, wherever the content
 *  file ends. Content that no row names after it does not change that.
 *  When the process that checks cannot parse E's content (MEM_MAX_BLOCK
 *  is set per yuno, and the writer's can be larger): a content larger
 *  than its block has its only NUL at its last byte, and a content that
 *  fits in the block and whose parse fails for memory is not found
 *  wrong. Either is CONTENT_TOO_LARGE, and that is enough to not cut:
 *  rule 1 fails for it too. Only a content damaged since (its bytes
 *  changed) lets such a file reach rule 2.
 *
 *  Why 1 holds for a torn row. With k torn bytes, E is the last 32-k bytes
 *  of the last whole row, then the first k bytes of the torn row. Its
 *  __offset__ and __size__ (bytes 16 to 31) are bytes moved out of their
 *  fields: for k < 8 the real ones multiplied by 256^k, with the top bytes
 *  of a time below them; for k >= 8 the bytes of a time (__t__ or __tm__,
 *  with its flags) are in one of them. For E's content to be whole, those
 *  moved bytes must name, to the byte, one record of the content file: its
 *  first byte, its NUL, and no other NUL between them. A span that starts
 *  inside a record, or crosses the NUL of one, is not whole. A span
 *  larger than the largest memory block is read in parts to find such a
 *  NUL, with no block of its size. So a torn row is taken for the 7.25.4
 *  shape only by a coincidence of 64-bit values, and then the file is
 *  flagged, not cut: the safe side.
 *
 *  Why 2 does not pass for a file 7.25.4 left (when its E was damaged).
 *  L and P are then rows moved by k bytes too, the same as E of a torn
 *  row: each must name one record to the byte, and the two in the order
 *  of the content. With tm 0 (no tkey, as in treedb topics) and every
 *  __offset__ a multiple of 256^k, a moved row names a span INSIDE the
 *  content file (the real one divided by 256^k), and a check of the range
 *  alone takes it for a good row. It is not whole: it starts where no
 *  record starts.
 *
 *  Why 2 holds for a torn row. L and P are rows that appends wrote, in
 *  order: their content is whole, and P's is before L's (the content file
 *  only grows, and an append writes its content at its end). A row whose
 *  content was damaged fails rule 2, and the file is flagged: its rows
 *  would fail to read too, and it is repaired by hand.
 *
 *  A row whose content this process cannot parse (L, P) is not taken for
 *  a good row: the file is flagged, not cut.
 *
 *  The content is read only here, on a md2 that is not a whole number of
 *  rows: at most three records.
 ***************************************************************************/
PRIVATE int check_torn_md2_tail(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    const char *file_id,
    int fd,
    off_t md2_size,
    off_t content_end   // the end of the content the md2 describes, -1: the content file size
)
{
    off_t row_size = (off_t)sizeof(md2_record_t);
    if(md2_size < row_size) {
        return 0;   // no whole row: the file's first row is the torn one
    }

    char name[NAME_MAX + 8];
    char md2_path[PATH_MAX];
    char content_path[PATH_MAX];
    snprintf(name, sizeof(name), "%s.md2", file_id);
    if(!build_path(md2_path, sizeof(md2_path), topic_directory, "keys", key, name, NULL)) {
        return TORN_TAIL_NOT_CHECKED;  // Error already logged
    }
    snprintf(name, sizeof(name), "%s.json", file_id);
    if(!build_path(content_path, sizeof(content_path), topic_directory, "keys", key, name, NULL)) {
        return TORN_TAIL_NOT_CHECKED;  // Error already logged
    }
    const char *topic_name = strrchr(topic_directory, '/');
    topic_name = topic_name? topic_name + 1: topic_directory;
    /*
     *  The frames of the topic are bound to the name its read gives them,
     *  which is not the name of a directory that was renamed
     */
    topic_name = cipher_topic_name_of_directory(
        tranger_of_path(content_path), topic_directory, topic_name
    );

    int content_fd = open(content_path, O_RDONLY|O_CLOEXEC, 0);
    struct stat content_st;
    if(content_fd < 0 || (content_end < 0 && fstat(content_fd, &content_st) < 0)) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot check the torn tail of a md2 file, its content file cannot be read: not cut",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "path",         "%s", content_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(content_fd >= 0) {
            close(content_fd);
        }
        return TORN_TAIL_NOT_CHECKED;
    }
    uint64_t content_size = (uint64_t)(content_end < 0? content_st.st_size: content_end);

    int ret = check_torn_md2_rows(
        gobj,
        topic_name,
        key,
        file_id,
        fd,
        md2_path,
        md2_size,
        content_fd,
        content_path,
        content_size
    );
    close(content_fd);
    return ret;
}

/***************************************************************************
 *  Is the content that `row` names inside a content file of `content_size`?
 ***************************************************************************/
static inline BOOL row_content_is_inside(const md2_record_t *row, uint64_t content_size)
{
    return (row->__offset__ <= content_size && row->__size__ <= content_size - row->__offset__)?
        TRUE : FALSE;
}

/***************************************************************************
 *  Find the last row whose content is inside the content file. The rows
 *  after it are the ones a power cut left with no content: each one starts
 *  at the end of the content of the row before it, or after it.
 *
 *  Return the size of the md2 up to that row (0: no row has its content),
 *  with the first and the last of the rows after it in `first_lost` and
 *  `last_lost`. Or -1 (logged): the md2 cannot be read, or -2 (silent):
 *  the rows with no content are not in that order, so no power cut left
 *  them.
 ***************************************************************************/
PRIVATE off_t find_last_row_with_content(
    hgobj gobj,
    int fd,
    const char *md2_path,
    off_t size,
    uint64_t content_size,
    md2_record_t *first_lost,
    md2_record_t *last_lost
)
{
    md2_record_t rows[128];
    off_t row_size = (off_t)sizeof(md2_record_t);
    BOOL some_lost = FALSE;
    off_t end = size;

    while(end > 0) {
        off_t want = MIN(end, (off_t)sizeof(rows));
        ssize_t ln = pread(fd, rows, (size_t)want, end - want);
        if(ln != (ssize_t)want) {
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot look for the rows of a md2 file whose content was lost, read FAILED",
                "path",         "%s", md2_path,
                "offset",       "%ld", (long)(end - want),
                "read",         "%ld", (long)ln,
                "expected",     "%ld", (long)want,
                "errno",        "%d", ln < 0? errno : 0,
                "serrno",       "%s", ln < 0? strerror(errno) : "short read",
                NULL
            );
            return -1;
        }
        for(int i = (int)(want/row_size) - 1; i >= 0; i--) {
            md2_record_t row;
            row.__t__ = ntohll(rows[i].__t__) & TIME_FLAG_MASK;
            row.__tm__ = ntohll(rows[i].__tm__) & TIME_FLAG_MASK;
            row.__offset__ = ntohll(rows[i].__offset__);
            row.__size__ = ntohll(rows[i].__size__);
            if(some_lost && (row.__offset__ > first_lost->__offset__ ||
                    row.__size__ > first_lost->__offset__ - row.__offset__)) {
                return -2;  // it ends after the start of the next one
            }
            if(row_content_is_inside(&row, content_size)) {
                return end - want + (off_t)(i + 1) * row_size;
            }
            if(!some_lost) {
                *last_lost = row;
                some_lost = TRUE;
            }
            *first_lost = row;
        }
        end -= want;
    }
    return 0;
}

/***************************************************************************
 *  The size of a md2 (`fd`, a whole number of rows) up to its last row
 *  whose content is in the content file.
 *
 *  An append writes the content and then the md2 row. That order holds when
 *  the process dies: what it wrote is in the memory of the kernel. It does
 *  not hold in a power cut: they are two files, and the kernel can write
 *  the row to the disk before the content. Such a store has rows that name
 *  a content past the end of the content file. The next append writes its
 *  content at that end, inside what those rows name, and from then on they
 *  read the content of other records: up to 7.35.0 with no error, also
 *  with the store encrypted (the frame of a record is bound to its offset,
 *  and the row names that offset).
 *
 *  So a MASTER cuts these rows from the md2, with an ERROR that says how
 *  many and their times: their records are lost, nothing else has them. It
 *  syncs the md2 before it goes on: the next append writes a content where
 *  they pointed, and a second power cut must not bring them back. A REPLICA
 *  never writes: it does not count them, with a WARNING.
 *
 *  They are cut only when they have the shape a power cut leaves:
 *    - they are the last rows of the file, each one after the content of
 *      the row before it (find_last_row_with_content()), and
 *    - the content file was not modified after the md2. An append writes the
 *      row last, so in a power cut the md2 is the newer one, and also in a
 *      copy of a live store (`<file>.json` is copied before `<file>.md2`).
 *      A newer content was cut from outside: a hand, a tool.
 *  With another shape no row is cut: `*pcontent_short` is set, a read of
 *  those rows fails (read_record_content()) and an append into the file is
 *  refused (check_content_before_append()), until the file is repaired by
 *  hand. A content file that is missing is that case too.
 *
 *  Return -1 (logged) when the md2 cannot be read or cut.
 ***************************************************************************/
PRIVATE off_t size_of_rows_with_content(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    const char *filename,   // the md2
    BOOL master,
    int fd,
    const char *md2_path,
    off_t size,
    const md2_record_t *md_last_record,
    BOOL *pcontent_short
)
{
    /*
     *  The path of the md2 with the other extension: a build_path() here is
     *  a cost of every file of the store at its open
     */
    char content_path[PATH_MAX + 8];
    size_t ln = strlen(md2_path);
    if(ln < 4 || ln >= PATH_MAX || strcmp(md2_path + ln - 4, ".md2") != 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Not the path of a md2 file",
            "path",         "%s", md2_path,
            NULL
        );
        return -1;
    }
    memcpy(content_path, md2_path, ln - 4);
    memcpy(content_path + ln - 4, ".json", sizeof(".json"));

    struct stat content_st;
    if(stat(content_path, &content_st) < 0) {
        /*
         *  Not logged here: the read of a record says it, and an append is
         *  refused. For a replica it can be a key deleted under the reader
         */
        *pcontent_short = TRUE;
        return size;
    }
    uint64_t content_size = (uint64_t)content_st.st_size;
    if(row_content_is_inside(md_last_record, content_size)) {
        return size;    // every healthy file ends here
    }

    struct stat md2_st;
    struct stat path_st;
    if(fstat(fd, &md2_st) < 0 || stat(md2_path, &path_st) < 0 ||
            md2_st.st_ino != path_st.st_ino || md2_st.st_dev != path_st.st_dev) {
        /*
         *  The key was deleted, and made again, under a replica: the
         *  content is the one of another life of the key. Its delete comes
         */
        return size;
    }

    if(content_st.st_mtim.tv_sec > md2_st.st_mtim.tv_sec ||
            (content_st.st_mtim.tv_sec == md2_st.st_mtim.tv_sec &&
             content_st.st_mtim.tv_nsec > md2_st.st_mtim.tv_nsec)) {
        *pcontent_short = TRUE;     // cut from outside: the read of its rows says it
        return size;
    }

    md2_record_t first_lost = {0};
    md2_record_t last_lost = {0};
    off_t with_content = find_last_row_with_content(
        gobj, fd, md2_path, size, content_size, &first_lost, &last_lost
    );
    if(with_content == -1) {
        return -1;  // Error already logged
    }

    const char *topic_name = strrchr(topic_directory, '/');
    topic_name = topic_name? topic_name + 1: topic_directory;
    char file_id[NAME_MAX];
    snprintf(file_id, sizeof(file_id), "%.*s", (int)strlen(filename) - 4, filename);

    if(with_content < 0) {
        *pcontent_short = TRUE;
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "md2 file of the key names contents past the end of its content file, and its rows are not in order: not cut, repair it by hand",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "path",         "%s", md2_path,
            "md2_size",     "%ld", (long)size,
            "content_size", "%lu", (unsigned long)content_size,
            "__offset__",   "%lu", (unsigned long)md_last_record->__offset__,
            "__size__",     "%lu", (unsigned long)md_last_record->__size__,
            NULL
        );
        return size;
    }

    long rows_lost = (long)((size - with_content) / (off_t)sizeof(md2_record_t));
    long rows_kept = (long)(with_content / (off_t)sizeof(md2_record_t));
    if(!master) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Records lost in a power cut, the content of the last rows of the md2 file never reached the disk: a replica does not count them, the master cuts them at its open",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "path",         "%s", md2_path,
            "rows_lost",    "%ld", rows_lost,
            "rows_kept",    "%ld", rows_kept,
            NULL
        );
        return with_content;
    }

    if(truncate(md2_path, with_content) < 0 || fsync(fd) < 0) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot cut from a md2 file the rows whose content was lost: the file is damaged",
            "topic",        "%s", topic_name,
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "path",         "%s", md2_path,
            "old_size",     "%ld", (long)size,
            "new_size",     "%ld", (long)with_content,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    gobj_log_error(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_TRANGER,
        "msg",              "%s", "Records lost in a power cut, the content of the last rows of the md2 file never reached the disk: the rows were cut",
        "topic",            "%s", topic_name,
        "key",              "%s", key,
        "file_id",          "%s", file_id,
        "path",             "%s", md2_path,
        "rows_lost",        "%ld", rows_lost,
        "rows_kept",        "%ld", rows_kept,
        "first_lost_t",     "%" PRIu64, (uint64_t)first_lost.__t__,
        "last_lost_t",      "%" PRIu64, (uint64_t)last_lost.__t__,
        "content_size",     "%lu", (unsigned long)content_size,
        "content_expected", "%lu", (unsigned long)(last_lost.__offset__ + last_lost.__size__),
        "old_size",         "%ld", (long)size,
        "new_size",         "%ld", (long)with_content,
        NULL
    );
    return with_content;
}

/***************************************************************************
 *  An append into a file that is not the last of its key: TRUE when the open
 *  did not look at its content, too old for a power cut
 *  (time_of_contents_on_disk()), and it is shorter than its rows say: cut by
 *  a hand, a tool. The append is refused (check_content_before_append()).
 *  Once the file takes an append its time is new, and its row is not read
 *  again for an hour.
 ***************************************************************************/
PRIVATE BOOL old_file_is_short(
    hgobj gobj,
    json_t *key_cache,
    const char *file_id,
    json_t *file_cell,
    int md2_fd,
    off_t md2_size,         // of whole rows
    off_t content_size      // before the append
)
{
    /*
     *  An hour before now is not before an hour before the last file of the
     *  key: what the open did not look at is older than this
     */
    time_t looked_from = (time_t)time_in_seconds() - CONTENTS_ON_DISK_S;
    struct stat md2_st;
    md2_record_t last_row = {0};
    if(md2_size == 0 ||
            fstat(md2_fd, &md2_st) < 0 || md2_st.st_mtim.tv_sec >= looked_from ||
            read_md2_row(gobj, md2_fd, file_id, md2_size - (off_t)sizeof(md2_record_t),
                &last_row, NULL, "last") < 0 ||     // Error already logged
            row_content_is_inside(&last_row, (uint64_t)content_size)) {
        return FALSE;
    }
    json_object_set_new(file_cell, "content_short", json_true());
    json_object_set_new(key_cache, "content_short", json_true());
    content_short_seen = TRUE;
    return TRUE;
}

/***************************************************************************
 *  An append into a file whose rows name contents past the end of its
 *  content file, that no power cut left (size_of_rows_with_content()): the
 *  new content would go where those rows point, and they would read it as
 *  theirs. The append is refused, unless the content file has them now.
 *  Return 0 when the append can go on, -1 (logged) when not.
 ***************************************************************************/
PRIVATE int check_content_before_append(
    hgobj gobj,
    json_t *topic,
    const char *key,
    json_t *key_cache,
    const char *file_id
)
{
    json_int_t file_base = 0;
    int insert_idx = 0;
    json_t *file_cell = find_cell_in_key_cache(key_cache, file_id, &file_base, &insert_idx);
    if(!json_object_get(file_cell, "content_short")) {
        return 0;   // another file of the key
    }

    char name[NAME_MAX + 8];
    char md2_path[PATH_MAX];
    char content_path[PATH_MAX];
    const char *topic_directory = json_string_value(json_object_get(topic, "directory"));
    snprintf(name, sizeof(name), "%s.json", file_id);
    if(!md2_path_of(md2_path, sizeof(md2_path), topic_directory, key, file_id) ||
            !build_path(content_path, sizeof(content_path), topic_directory, "keys", key, name, NULL)) {
        return -1;  // Error already logged
    }

    md2_record_t last_row = {0};
    struct stat md2_st;
    struct stat content_st = {0};
    int fd = open(md2_path, O_RDONLY|O_CLOEXEC);
    if(fd < 0 || fstat(fd, &md2_st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot append record, the md2 file of a content file that is short cannot be read",
            "path",         "%s", md2_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(fd >= 0) {
            close(fd);
        }
        return -1;
    }
    off_t rows = md2_st.st_size / (off_t)sizeof(md2_record_t);
    if(rows > 0 && read_md2_row(gobj, fd, md2_path, (rows - 1) * (off_t)sizeof(md2_record_t),
            &last_row, NULL, "last") < 0) {
        close(fd);
        return -1;  // Error already logged
    }
    close(fd);

    if(stat(content_path, &content_st) == 0 &&
            row_content_is_inside(&last_row, (uint64_t)content_st.st_size)) {
        json_object_del(file_cell, "content_short");    // repaired by hand
        return 0;
    }

    gobj_log_error(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_TRANGER,
        "msg",              "%s", "Cannot append record, the content file is shorter than what the rows of its md2 file name: those rows would read the new record as theirs. Repair the file by hand",
        "topic",            "%s", tranger2_topic_name(topic),
        "key",              "%s", key,
        "file_id",          "%s", file_id,
        "path",             "%s", content_path,
        "content_size",     "%ld", (long)content_st.st_size,
        "content_expected", "%lu", (unsigned long)(last_row.__offset__ + last_row.__size__),
        NULL
    );
    return -1;
}

/***************************************************************************
 *  Read the first and the last row of a md2 file.
 *  Return its number of rows, or -1 (logged) when it cannot be read.
 *
 *  A md2 whose size is not a whole number of rows ends in a TORN row: a
 *  power cut during the write of a row. The md2 row is the commit point of
 *  an append (the content is written first, the row after), and an append
 *  is acknowledged only once write() wrote the whole row. A torn row was
 *  therefore never acknowledged, the same as a md2 of 0 rows beside a
 *  content file that is not empty (load_key_cache_from_disk).
 *
 *  A MASTER cuts the md2 back to its whole rows, with one warning. The cut
 *  removes fewer bytes than one row, all of them after the last whole row.
 *  An append writes its row on a row boundary, it cuts a torn tail back
 *  first (tranger2_append_record). 7.25.4 did not: after a torn row it
 *  wrote the next rows at the end of the file, on no row boundary, and
 *  those rows were acknowledged. Cutting such a file removes the end of
 *  its last acknowledged row. So the tail is cut only when it is a torn
 *  row after good rows (check_torn_md2_tail); if not, a CRITICAL
 *  names the shape, the file is not cut, and the caller flags it. The
 *  content file is left as it is: its bytes after the last row belong to
 *  no row, and the next append writes at its end. Up to 7.25.4 the cache
 *  build logged a CRITICAL ("Cannot read last record, md2 file corrupted")
 *  and left the whole file out of the key, on a master and on a replica:
 *  its acknowledged rows were missing from every load, and nothing failed.
 *
 *  A REPLICA never writes: it reads the whole rows only. It also sees a
 *  torn row when the master is writing that row; the row is counted when
 *  the master's next notification of the file arrives. Nothing is logged
 *  for a torn row: for a replica it is not an error. The replica checks the tail
 *  as the master does, so it does not read the rows of a file that 7.25.4
 *  wrote on no row boundary. A file with no whole row is a md2 of 0 rows,
 *  and when its content is not empty the cache build logs the 0-rows
 *  warning for it (load_key_cache_from_disk).
 *
 *  The rows whose content is not in the content file are not counted, see
 *  size_of_rows_with_content().
 ***************************************************************************/
PRIVATE json_int_t load_first_and_last_record_md(
    hgobj gobj,
    const char *topic_directory,
    const char *key,
    const char *filename,
    BOOL master,
    int md2_fd,     // the md2 already open (not closed here), or -1: opened by its path
    BOOL *pcontent_short,   // NULL: the content file is not asked. See size_of_rows_with_content()
    time_t written_after,   // nor is it when the md2 is older than this. See time_of_contents_on_disk()
    md2_record_t *md_first_record,
    md2_record_t *md_last_record
)
{
    if(pcontent_short) {
        *pcontent_short = FALSE;
    }

    /*----------------------------------*
     *  Open the .md2 file of the key
     *  (name relative to time __t__)
     *----------------------------------*/
    char full_path[PATH_MAX];
    if(!build_path(full_path, sizeof(full_path), topic_directory, "keys", key, filename, NULL) &&
            md2_fd < 0) {
        return -1;  // Error already logged: a cut path is a directory, open() takes it
    }
    BOOL own_fd = (md2_fd < 0)? TRUE : FALSE;
    int fd = own_fd? open(full_path, O_RDONLY|O_CLOEXEC, 0) : md2_fd;
    if(fd<0) {
        int last_errno = errno;
        char key_path[PATH_MAX];
        build_path(key_path, sizeof(key_path), topic_directory, "keys", key, NULL);
        if(last_errno == ENOENT && master && is_directory(key_path)) {
            /*
             *  The master deletes a key whole, in this process: a file
             *  missing from a key still on disk is a store damaged, not a
             *  race (up to 7.25.21 it was a warning too)
             */
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open md2 file",
                "reason",       "%s", "missing from a key that is on disk: the store is damaged",
                "path",         "%s", full_path,
                "errno",        "%d", last_errno,
                "serrno",       "%s", strerror(last_errno),
                NULL
            );
        } else if(last_errno == ENOENT) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Cannot open md2 file",
                "reason",       "%s", "gone: its key deleted, or the file purged, under the reader",
                "path",         "%s", full_path,
                NULL
            );
        } else {
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open md2 file",
                "path",         "%s", full_path,
                "errno",        "%d", last_errno,
                "serrno",       "%s", strerror(last_errno),
                NULL
            );
        }
        return -1;
    }

    /*---------------------------*
     *      The size
     *---------------------------*/
    struct stat st_md2;
    off_t size = fstat(fd, &st_md2) == 0? st_md2.st_size : -1;
    if(size < 0) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read last record, fstat() FAILED",
            "path",         "%s", full_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(own_fd) {
            close(fd);
        }
        return -1;
    }

    off_t torn = size % (off_t)sizeof(md2_record_t);
    if(torn != 0) {
        off_t whole = size - torn;
        char file_id[NAME_MAX];
        snprintf(file_id, sizeof(file_id), "%s", filename);
        char *dot = strrchr(file_id, '.');
        if(dot) {
            *dot = 0;
        }
        /*
         *  A check that could not run (TORN_TAIL_NOT_CHECKED) flags the
         *  file too: without the check, the whole rows can be the rows of
         *  the shape 7.25.4 left, which are not rows. A master's next
         *  append into the file counts it again (count_flagged_file_again).
         */
        if(check_torn_md2_tail(gobj, topic_directory, key, file_id, fd, size, -1) < 0) {
            // Error already logged
            if(own_fd) {
                close(fd);
            }
            return -1;
        }
        if(master) {
            if(truncate(full_path, whole) < 0) {
                gobj_log_critical(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_SYSTEM,
                    "msg",              "%s", "Cannot cut back a md2 file that ends in a part of a row: the file is damaged",
                    "topic_directory",  "%s", topic_directory,
                    "key",              "%s", key,
                    "path",             "%s", full_path,
                    "old_size",         "%ld", (long)size,
                    "new_size",         "%ld", (long)whole,
                    "errno",            "%d", errno,
                    "serrno",           "%s", strerror(errno),
                    NULL
                );
                if(own_fd) {
                    close(fd);
                }
                return -1;
            }

            const char *topic_name = strrchr(topic_directory, '/');
            topic_name = topic_name? topic_name + 1: topic_directory;
            gobj_log_warning(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_TRANGER,
                "msg",              "%s", "md2 file of the key ends in a part of a row: an append that was never acknowledged was cut back",
                "topic",            "%s", topic_name,
                "key",              "%s", key,
                "file_id",          "%s", file_id,
                "path",             "%s", full_path,
                "old_size",         "%ld", (long)size,
                "new_size",         "%ld", (long)whole,
                NULL
            );
        }
        size = whole;
    }

    json_int_t file_rows = (json_int_t)(size / (off_t)sizeof(md2_record_t));
    if(file_rows == 0) {
        if(own_fd) {
            close(fd);
        }
        return 0;
    }

    /*---------------------------*
     *  Read first and last rows
     *---------------------------*/
    if(read_md2_row(gobj, fd, full_path, size - (off_t)sizeof(md2_record_t),
            md_last_record, NULL, "last") < 0) {
        // Error already logged
        if(own_fd) {
            close(fd);
        }
        return -1;
    }
    if(pcontent_short && own_fd && st_md2.st_mtim.tv_sec >= written_after) {
        /*
         *  Asked only of a file opened by its path: a descriptor given is
         *  the md2 a live master notifies, whose contents it wrote before
         */
        off_t with_content = size_of_rows_with_content(
            gobj, topic_directory, key, filename, master, fd, full_path, size, md_last_record, pcontent_short
        );
        if(with_content < 0) {
            // Error already logged
            close(fd);
            return -1;
        }
        if(with_content == 0) {
            close(fd);
            return 0;
        }
        if(with_content != size) {
            size = with_content;
            file_rows = (json_int_t)(size / (off_t)sizeof(md2_record_t));
            if(read_md2_row(gobj, fd, full_path, size - (off_t)sizeof(md2_record_t),
                    md_last_record, NULL, "last") < 0) {
                // Error already logged
                close(fd);
                return -1;
            }
        }
    }
    if(file_rows == 1) {
        *md_first_record = *md_last_record;
    } else if(read_md2_row(gobj, fd, full_path, 0, md_first_record, NULL, "first") < 0) {
        // Error already logged
        if(own_fd) {
            close(fd);
        }
        return -1;
    }

    if(own_fd) {
        close(fd);
    }

    return file_rows;
}

/***************************************************************************
 *  Update or create the files cache of a key,
 *  call from tranger2_append_record()
 *
 *  Return -1 if error and if successful return total rows ( > 0)
 ***************************************************************************/
PRIVATE json_int_t update_new_record_from_mem(
    hgobj gobj,
    json_t *topic,
    const char *key,
    json_t *key_cache,      // the key's cache (get_key_cache)
    const char *file_id,    // the file the record was written to
    json_t *cell,           // the file's cell (find_cell_in_key_cache), or NULL
    json_int_t file_base,   // from the same find_cell_in_key_cache()
    int insert_idx,         // from the same find_cell_in_key_cache()
    md2_record_t *md_record
)
{
    if(!json_is_object(key_cache)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no cache files",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    /*
     *  The cell of the record's file, wherever it is: a __t__ of an earlier
     *  file writes into that file (the caller opened it by this file_id).
     *  The caller found it with find_cell_in_key_cache() BEFORE the row
     *  was written, for the marker too: one search per append, not two.
     */
    json_t *cur_cache_cell = cell;
    cache_values_t values;

    /*
     *  UPDATE CACHE from mem
     */
    if(!cur_cache_cell) {
        json_t *cache_files = json_object_get(key_cache, "files");
        cur_cache_cell = update_cache_cell(0, file_id, md_record, 1, 1, &values);
        json_array_insert_new(cache_files, (size_t)insert_idx, cur_cache_cell);

    } else {
        // The file was marked before its row was written (mark_file_before_append)
        update_cache_cell(cur_cache_cell, file_id, md_record, 1, 1, &values);
    }

    if(update_key_totals(key_cache, &values, 1)<0) {
        // Error already logged
        return -1;
    }

    /*
     *  The record's GLOBAL rowid is its place in the order of the files, as
     *  a reload numbers it: the last row of its file plus the rows of the
     *  files before. For an append to the last file that is the total, as
     *  it always was. For an earlier file, every record of the later files
     *  moves one place up -- which a reload did anyway, unannounced.
     */
    return file_base + values.rows;
}

/***************************************************************************
 *  Update totals of a key, WARNING to use ONLY in initial load
 *  Return -1 if error and if successful return total rows ( > 0)
 ***************************************************************************/
PRIVATE json_int_t update_totals_of_key_cache(
    hgobj gobj,
    json_t *topic,
    const char *key
) {
    // "cache`%s`files", key
    json_t *cache_files = json_object_get(
        json_object_get(
            json_object_get(
                topic,
                "cache"
            ),
            key
        ),
        "files"
    );
    if(!cache_files) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no cache files",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
        return -1;
    }

    json_int_t total_rows = 0;
    uint64_t global_from_t = (uint64_t)(-1);
    uint64_t global_to_t = 0;
    uint64_t global_from_tm = (uint64_t)(-1);
    uint64_t global_to_tm = 0;

    int idx; json_t *cache_file;
    json_array_foreach(cache_files, idx, cache_file) {
        json_int_t fr_t = json_integer_value(json_object_get(cache_file, "fr_t"));
        json_int_t to_t = json_integer_value(json_object_get(cache_file, "to_t"));
        json_int_t fr_tm = json_integer_value(json_object_get(cache_file, "fr_tm"));
        json_int_t to_tm = json_integer_value(json_object_get(cache_file, "to_tm"));
        json_int_t rows = json_integer_value(json_object_get(cache_file, "rows"));

        if(fr_t < global_from_t) {
            global_from_t = fr_t;
        }
        if(fr_t > global_to_t) {
            global_to_t = fr_t;
        }
        if(fr_tm < global_from_tm) {
            global_from_tm = fr_tm;
        }
        if(fr_tm > global_to_tm) {
            global_to_tm = fr_tm;
        }
        if(to_t < global_from_t) {
            global_from_t = to_t;
        }
        if(to_t > global_to_t) {
            global_to_t = to_t;
        }
        if(to_tm < global_from_tm) {
            global_from_tm = to_tm;
        }
        if(to_tm > global_to_tm) {
            global_to_tm = to_tm;
        }

        total_rows += rows;
    }
    if(json_array_size(cache_files) == 0) {
        /*
         *  No file, no span: 0, what update_totals_of_key_cache2() and every
         *  reader take for "unset". The starting minimum was left here, -1 as
         *  a json integer: a key purged whole (tranger2_delete_key_files())
         *  or unlisted told list-keys it began in 1969
         */
        global_from_t = 0;
        global_from_tm = 0;
    }

    json_t *total_range = json_object_get(
        json_object_get(
            json_object_get(
                topic,
                "cache"
            ),
            key
        ),
        "total"
    );

    set_cache_int(total_range, "fr_t", (json_int_t)global_from_t);
    set_cache_int(total_range, "to_t", (json_int_t)global_to_t);
    set_cache_int(total_range, "fr_tm", (json_int_t)global_from_tm);
    set_cache_int(total_range, "to_tm", (json_int_t)global_to_tm);
    set_cache_int(total_range, "rows", (json_int_t)total_rows);

    return total_rows;
}

/***************************************************************************
 *  Update totals of a key, `key_cache` is the key's cache (get_key_cache)
 *
 *  Return -1 if error and if successful return total rows ( > 0)
 ***************************************************************************/
PRIVATE json_int_t update_totals_of_key_cache2(
    json_t *key_cache,
    json_t *cache_file,
    json_int_t rows_added
) {
    cache_values_t cell;
    cell.fr_t = json_integer_value(json_object_get(cache_file, "fr_t"));
    cell.to_t = json_integer_value(json_object_get(cache_file, "to_t"));
    cell.fr_tm = json_integer_value(json_object_get(cache_file, "fr_tm"));
    cell.to_tm = json_integer_value(json_object_get(cache_file, "to_tm"));
    cell.rows = 0;  // not read
    return update_key_totals(key_cache, &cell, rows_added);
}

/***************************************************************************
 *  update_totals_of_key_cache2() with the four times of the cell already
 *  read (update_cache_cell())
 ***************************************************************************/
PRIVATE json_int_t update_key_totals(
    json_t *key_cache,
    const cache_values_t *cell,
    json_int_t rows_added
) {
    json_t *total_range = json_object_get(key_cache, "total");
    cache_range_t total = {0};
    get_cache_range(total_range, &total);

    json_int_t total_rows = json_integer_value(total.rows);
    uint64_t global_from_t = json_integer_value(total.fr_t);
    uint64_t global_to_t = json_integer_value(total.to_t);
    uint64_t global_from_tm = json_integer_value(total.fr_tm);
    uint64_t global_to_tm = json_integer_value(total.to_tm);

    if(global_from_t == 0) {
        global_from_t = (uint64_t)(-1);
    }
    if(global_from_tm == 0) {
        global_from_tm = (uint64_t)(-1);
    }

    json_int_t fr_t = cell->fr_t;
    json_int_t to_t = cell->to_t;
    json_int_t fr_tm = cell->fr_tm;
    json_int_t to_tm = cell->to_tm;

    if(fr_t < global_from_t) {
        global_from_t = fr_t;
    }
    if(fr_t > global_to_t) {
        global_to_t = fr_t;
    }
    if(fr_tm < global_from_tm) {
        global_from_tm = fr_tm;
    }
    if(fr_tm > global_to_tm) {
        global_to_tm = fr_tm;
    }
    if(to_t < global_from_t) {
        global_from_t = to_t;
    }
    if(to_t > global_to_t) {
        global_to_t = to_t;
    }
    if(to_tm < global_from_tm) {
        global_from_tm = to_tm;
    }
    if(to_tm > global_to_tm) {
        global_to_tm = to_tm;
    }

    total_rows += rows_added;

    put_cache_int(total_range, "fr_t", &total.fr_t, (json_int_t)global_from_t);
    put_cache_int(total_range, "to_t", &total.to_t, (json_int_t)global_to_t);
    put_cache_int(total_range, "fr_tm", &total.fr_tm, (json_int_t)global_from_tm);
    put_cache_int(total_range, "to_tm", &total.to_tm, (json_int_t)global_to_tm);
    put_cache_int(total_range, "rows", &total.rows, (json_int_t)total_rows);

    return total_rows;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tranger2_open_iterator( // LOADING: load data from disk, APPENDING: add real time data
    json_t *tranger,
    const char *topic_name,
    const char *key,    // required
    json_t *match_cond, // owned
    tranger2_load_record_callback_t load_record_callback, // called on loading and appending new record, optional
    const char *iterator_id,     // iterator id, optional, if empty will be the key
    const char *creator,
    json_t *data,       // JSON array, if not empty, fills it with the LOADING data, not owned
    json_t *extra       // owned, user data, this json will be added to the return iterator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic = tranger2_topic(tranger, topic_name);
    if(!topic) {
        JSON_DECREF(match_cond)     // Error already logged
        JSON_DECREF(extra)
        return NULL;
    }

    /*----------------------*
     *  Check parameters
     *----------------------*/
    if(!match_cond) {
        match_cond = json_object();
    }
    if(empty_string(key)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "What key?",
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }
    if(read_time_bounds_of_match_cond(gobj, topic, match_cond) < 0) {
        // Error already logged
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }
    if(empty_string(iterator_id)) {
        iterator_id = key;
    }
    if(!creator) {
        creator = "";
    }

    if(tranger2_get_iterator_by_id(tranger, topic_name, iterator_id, creator)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Iterator already exists",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            "id",           "%s", iterator_id,
            "creator",      "%s", creator,
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    /*
     *  A purge of the master this replica did not hear goes before the
     *  load (check_purge_before_read), and so does a flag whose cause is
     *  gone (retry_key_flags)
     */
    check_purge_before_read(gobj, tranger, topic, key);
    json_t *key_cache_ = json_object_get(json_object_get(topic, "cache"), key);
    if(json_object_get(key_cache_, "unlisted") ||
            json_array_size(json_object_get(key_cache_, "unreadable")) > 0) {
        retry_key_flags(gobj, tranger, topic, key);
    }

    BOOL realtime;
    json_t *segments = get_segments(
        gobj,
        tranger,
        topic,
        key,
        match_cond, // NOT owned but can be modified
        &realtime
    );
    if(!load_record_callback) {
        realtime = FALSE;
    }

    json_t *iterator = json_object();
    json_object_set_new(iterator, "id", json_string(iterator_id));
    json_object_set_new(iterator, "creator", json_string(creator));
    json_object_set_new(iterator, "key", json_string(key));
    json_object_set_new(iterator, "topic_name", json_string(topic_name));
    json_object_set_new(iterator, "match_cond", match_cond);    // owned
    json_object_set_new(iterator, "segments", segments);        // owned
    json_object_set_new(iterator, "segments_stamp", key_cache_stamp(topic, key));
    json_int_t base_at_open = get_topic_key_purged(topic, key);
    if(base_at_open > 0) {
        /*  Where its page positions count from (a key never purged: 1, and no field)  */
        json_object_set_new(iterator, "base_at_open", json_integer(base_at_open));
    }

    json_object_set_new(iterator, "cur_segment", json_integer(0));
    json_object_set_new(iterator, "cur_rowid", json_integer(0));
    json_object_set_new(iterator, "list_type", json_string("iterator"));

    json_object_set_new(
        iterator,
        "load_record_callback",
        json_integer((json_int_t)(uintptr_t)load_record_callback)
    );
    json_object_update_missing_new(iterator, extra);

    /*
     *  A key with md2 files the cache build could not count (see
     *  load_key_cache_from_disk) has rows in no cell: its history is not
     *  whole, whatever the load finds, and the iterator says so. A load
     *  stops where the first of those files is in its direction -- where a
     *  running tranger stops when the damage happens behind its back.
     */
    json_t *key_cache = json_object_get(json_object_get(topic, "cache"), key);
    json_t *unreadable = json_object_get(key_cache, "unreadable");
    if(json_array_size(unreadable) > 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The history of the key is not whole: a md2 file of it could not be read when its cache was built",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            "files",        "%j", unreadable,
            NULL
        );
        json_object_set_new(iterator, "load_failed", json_true());
    } else {
        unreadable = NULL;
    }
    /*
     *  A key whose directory could not be listed (flag_key_unlisted) has
     *  no cell at all: the load reads nothing, and says so.
     */
    if(json_object_get(key_cache, "unlisted")) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The history of the key is not whole: its directory could not be listed when its cache was built",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        json_object_set_new(iterator, "load_failed", json_true());
    }

    /*-------------------------------------------------------------------------*
     *  WITH HISTORY:
     *      If there is "load_record_callback" then
     *          - callback all records in disk
     *  WITH REALTIME
     *      If there is "load_record_callback" and NO "to_rowid" defined then
     *          - get records in realtime, listening to changes in disk
     *-------------------------------------------------------------------------*/
    if(load_record_callback || data) {
        BOOL only_md = json_boolean_value(json_object_get(match_cond, "only_md"));

        /*---------------------------*
         *      History
         *---------------------------*/
        json_int_t rowid = 0;
        md2_record_ex_t md_record_ex;

        json_t *cache_total = get_cache_total(topic, key);
        BOOL backward = json_boolean_value(json_object_get(match_cond, "backward"));
        md_block_t blk;
        md_block_init(&blk, backward);
        json_int_t cur_segment = first_segment_row(
            segments,
            cache_total,
            match_cond,
            &rowid
        );

        /*
         *  Save the pointer
         */
        if(cur_segment >= 0) {
            json_object_set_new(iterator, "cur_segment", json_integer(cur_segment));
            json_object_set_new(iterator, "cur_rowid", json_integer(rowid));
        }

        json_int_t total_rows = get_topic_key_rows(gobj, topic, key);
        json_int_t purged = get_topic_key_purged(topic, key);

        /*
         *  A row whose metadata or whose content cannot be read ends the
         *  load, and the iterator says so in `load_failed` (the cause is
         *  logged where it failed): a caller that ASKS the history a
         *  question -- is any record of the key frozen by a snapshot? --
         *  must not read "no" in a load that stopped half way. The rows
         *  before it, in the load's direction, were handed to the callback.
         *
         *  Up to 7.25.4 a content that cannot be read was handed to the
         *  callback as NULL and the load went on: treedb made a node of
         *  it, with id "". An only_md load
         *  reads no content, and no content fails it.
         */
        const char *first_unreadable = json_string_value(json_array_get(unreadable, 0));
        const char *last_unreadable = json_string_value(
            json_array_get(unreadable, json_array_size(unreadable) - 1)
        );
        /*
         *  Parsed here, once for the scan: get_segments() has already
         *  resolved and written back its bounds. The scan's position goes to
         *  the iterator once, when it ends (nothing reads it during it)
         */
        match_cond_t mc;
        parse_match_cond(match_cond, &mc);
        seg_view_t sv = {0};
        json_int_t pos_segment = cur_segment;
        json_int_t pos_rowid = rowid;
        BOOL broken_by_callback = FALSE;

        BOOL end = FALSE;
        while(!end && cur_segment >= 0) {
            json_t *segment = json_array_get(segments, cur_segment);
            seg_view_of(&sv, segment);
            if(unreadable) {
                const char *seg_file_id = sv.file_id;
                if(!seg_file_id ||
                        (!backward && cmp_file_ids(seg_file_id, first_unreadable) > 0) ||
                        (backward && cmp_file_ids(seg_file_id, last_unreadable) < 0)) {
                    break;  // Error already logged, load_failed already set
                }
            }
            /*
             *  Get the metadata
             */
            if(get_md_by_rowid(
                gobj,
                tranger,
                topic,
                key,
                &sv,
                rowid,
                &blk,
                &md_record_ex
            )<0) {
                json_object_set_new(iterator, "load_failed", json_true());
                break;  // Error already logged
            }
            if(is_deleted_instance(&md_record_ex)) {
                cur_segment = next_segment_row(
                    segments,
                    mc.backward,
                    &sv,
                    cur_segment,
                    &rowid
                );
                if(cur_segment >= 0) {
                    pos_segment = cur_segment;
                    pos_rowid = rowid;
                }
                continue;
            }
            if(tranger2_match_metadata(
                &mc, purged, total_rows, rowid, &md_record_ex,
                sv.t_ordered, &end
            )) {
                const char *file_id = sv.file_id;
                json_t *record = NULL;

                md_record_ex.system_flag |= sf_loading_from_disk;

                if(!only_md) {
                    record = read_record_content(
                        tranger,
                        topic,
                        key,
                        file_id,
                        &md_record_ex
                    );
                    if(!record) {
                        json_object_set_new(iterator, "load_failed", json_true());
                        break;  // Error already logged
                    }
                    json_object_set_new(record, "__md_tranger__", md2json(&md_record_ex));
                }

                // Inform to the user list, historic
                if(load_record_callback) {
                    int ret = load_record_callback(
                        tranger,
                        topic,
                        key,    // key
                        iterator,
                        rowid,  // rowid
                        &md_record_ex,
                        json_incref(record) // must be owned
                    );
                    /*
                     *  Return:
                     *      0 do nothing (callback will create their own list, or not),
                     *      -1 break the load
                     */
                    if(ret < 0) {
                        JSON_DECREF(record)
                        broken_by_callback = TRUE;  // the iterator is not touched again
                        break;
                    }
                }
                if(data) {
                    json_array_append(data, record);
                }
                JSON_DECREF(record)
            }

            cur_segment = next_segment_row(
                segments,
                mc.backward,
                &sv,
                cur_segment,
                &rowid
            );
            if(cur_segment >= 0) {
                pos_segment = cur_segment;
                pos_rowid = rowid;
            }
        }
        if(pos_segment >= 0 && !broken_by_callback) {
            json_object_set_new(iterator, "cur_segment", json_integer(pos_segment));
            json_object_set_new(iterator, "cur_rowid", json_integer(pos_rowid));
        }
    } else if(match_cond_selects_records(match_cond)) {
        /*-------------------------------------------------------------------*
         *  PAGING, FILTERED (no callback, no data: the caller will pull
         *  pages with tranger2_iterator_get_page()).
         *
         *  The loading path above matches every record against match_cond as
         *  it walks; the paging path cannot, so it needs the row index built
         *  upfront — otherwise its conditions would only be honored at file
         *  granularity and total_rows/pages would count records the pages
         *  never return.
         *-------------------------------------------------------------------*/
        json_t *index = build_iterator_index(
            gobj, tranger, topic, key, segments, match_cond
        );
        if(!index) {
            // Error already logged
            add_iterator_to_topic(gobj, topic, iterator);
            tranger2_close_iterator(tranger, iterator);
            return NULL;
        }
        json_object_set_new(iterator, "index", index);
    }

    add_iterator_to_topic(gobj, topic, iterator);

    return iterator;
}

/***************************************************************************
 *  An open iterator lives in the topic's "iterators" array, the band every
 *  walk reads (close_all_lists, the key_deleted fan-out), and in
 *  "iterators_by_id" {creator: {id: iterator}}, what tranger2_get_iterator_
 *  by_id() reads. The lookup was a linear walk of the array, and it runs at
 *  every open to refuse a duplicate: a multi-key iterator of N keys opens N
 *  iterators, which made its open O(N^2). The index holds a second reference;
 *  tranger2_close_iterator() removes both.
 ***************************************************************************/
PRIVATE void add_iterator_to_topic(hgobj gobj, json_t *topic, json_t *iterator)
{
    json_t *index = kw_get_dict(gobj, topic, "iterators_by_id", 0, KW_REQUIRED);
    const char *creator = kw_get_str(gobj, iterator, "creator", "", 0);
    const char *id = kw_get_str(gobj, iterator, "id", "", 0);
    json_t *by_creator = json_object_get(index, creator);
    if(!by_creator) {
        by_creator = json_object();
        json_object_set_new(index, creator, by_creator);
    }
    json_object_set(by_creator, id, iterator);

    json_array_append_new(
        kw_get_list(gobj, topic, "iterators", 0, KW_REQUIRED),
        iterator
    );
}

/***************************************************************************
 *  Drop the index entry of `iterator`, only if it is THAT iterator.
 ***************************************************************************/
PRIVATE void remove_iterator_from_index(json_t *topic, json_t *iterator)
{
    json_t *index = json_object_get(topic, "iterators_by_id");
    const char *creator = json_string_value(json_object_get(iterator, "creator"));
    const char *id = json_string_value(json_object_get(iterator, "id"));
    json_t *by_creator = json_object_get(index, creator?creator:"");
    if(by_creator && json_object_get(by_creator, id?id:"") == iterator) {
        json_object_del(by_creator, id?id:"");
        if(json_object_size(by_creator) == 0) {
            json_object_del(index, creator?creator:"");
        }
    }
}

/***************************************************************************
 *  Close iterator
 ***************************************************************************/
PUBLIC int tranger2_close_iterator(
    json_t *tranger,
    json_t *iterator
)
{
    // TODO cierra los file handlers usados !!!

    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!iterator) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_iterator(): iterator NULL",
            NULL
        );
        return -1;
    }

    json_t *rt_mem = json_object_get(iterator, "rt_mem");
    if(rt_mem) {
        tranger2_close_rt_mem(tranger, rt_mem);
    }
    json_t *rt_disk = json_object_get(iterator, "rt_disk");
    if(rt_disk) {
        tranger2_close_rt_disk(tranger, rt_disk);
    }

    json_t *topic = tranger2_topic(tranger, kw_get_str(gobj, iterator, "topic_name", "", KW_REQUIRED));

    json_t *iterators = kw_get_list(gobj, topic, "iterators", 0, KW_REQUIRED);
    if(!iterators) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_iterator(): iterators not found",
            NULL
        );
        return -1;
    }

    int idx = json_array_find_idx(iterators, iterator);
    if(idx >=0 && idx < json_array_size(iterators)) {
        remove_iterator_from_index(topic, iterator);
        json_array_remove(
            iterators,
            idx
        );
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_close_iterator(): iterator not found",
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Get realtime list by his id
 ***************************************************************************/
PUBLIC json_t *tranger2_get_iterator_by_id(
    json_t *tranger,
    const char *topic_name,
    const char *id,
    const char *creator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(empty_string(id)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_get_iterator_by_id: What id?",
            NULL
        );
        return 0;
    }
    if(!creator) {
        creator = "";
    }

    json_t *topic = tranger2_topic(tranger, topic_name);
    json_t *by_creator = json_object_get(
        json_object_get(topic, "iterators_by_id"),
        creator
    );

    // Be silence, check at top.
    return json_object_get(by_creator, id);
}

/***************************************************************************
 *  TRUE if match_cond carries a condition that selects RECORDS, not just
 *  files. get_segments() can only reason about whole files (it compares the
 *  cache ranges of each .md2 file), so any of these needs a per-record pass
 *  to be honored exactly.
 ***************************************************************************/
PRIVATE BOOL match_cond_selects_records(json_t *match_cond)
{
    static const char *cond_keys[] = {
        "from_rowid", "to_rowid",
        "from_t", "to_t",
        "from_tm", "to_tm",
        "user_flag", "not_user_flag",
        "user_flag_mask_set", "user_flag_mask_notset",
        NULL
    };
    for(int i = 0; cond_keys[i] != NULL; i++) {
        if(json_integer_value(json_object_get(match_cond, cond_keys[i])) != 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Build the row INDEX of a paging iterator: the ordered list of the global
 *  rowids that actually match match_cond.
 *
 *  Without it a paged iterator can only filter by FILE: get_segments() drops
 *  the .md2 files whose cached range cannot intersect the conditions, but
 *  every record of a surviving file is still "in", and the row count is the
 *  file's. The index is what makes total_rows, the page count and the page
 *  contents exact — it applies tranger2_match_metadata() to each record's
 *  metadata (32 bytes, no record content is read).
 *
 *  Only built for iterators that filter (see match_cond_selects_records): an
 *  unfiltered iterator indexes nothing, keeps its zero-cost open, and its
 *  page positions are the global rowids (minus the base its key had at the
 *  open, on a purged key: tranger2_iterator_get_page()). The positions of a
 *  filtered one are its index's, and an entry purged since stays, empty.
 *
 *  Return is owned by the caller. NULL (error already logged) if the metadata
 *  cannot be read.
 ***************************************************************************/
PRIVATE json_t *build_iterator_index(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *segments,
    json_t *match_cond
)
{
    /*
     *  Walk FORWARD, always: the segments are in ascending order in both
     *  directions of get_segments(), and `backward` in match_cond would
     *  invert the meaning of match_metadata's early-exit flag. Direction is
     *  a property of the PAGE READ, not of the index.
     */
    match_cond_t mc;
    parse_match_cond(match_cond, &mc);  // after get_segments(): see match_cond_t
    mc.backward = FALSE;
    seg_view_t sv = {0};

    json_int_t total_rows = get_topic_key_rows(gobj, topic, key);
    json_int_t purged = get_topic_key_purged(topic, key);
    json_t *index = json_array();
    md2_record_ex_t md_record_ex;
    md_block_t blk;
    md_block_init(&blk, FALSE);     // the index is built forward
    BOOL end = FALSE;

    int idx; json_t *segment;
    json_array_foreach(segments, idx, segment) {
        seg_view_of(&sv, segment);

        for(json_int_t rowid = sv.first_row; rowid <= sv.last_row; rowid++) {
            if(get_md_by_rowid(gobj, tranger, topic, key, &sv, rowid, &blk, &md_record_ex) < 0) {
                // Error already logged
                JSON_DECREF(index)
                return NULL;
            }
            if(is_deleted_instance(&md_record_ex)) {
                continue;
            }
            if(tranger2_match_metadata(
                &mc, purged, total_rows, rowid, &md_record_ex,
                sv.t_ordered, &end
            )) {
                json_array_append_new(index, json_integer(rowid));
            }
            if(end) {
                break;
            }
        }
        if(end) {
            break;
        }
    }

    return index;
}

/***************************************************************************
 *  The segment holding a global rowid. NULL (silent) if no segment does —
 *  the caller decides how loud that is.
 ***************************************************************************/
PRIVATE json_t *segment_of_rowid(json_t *segments, json_int_t rowid)
{
    int idx; json_t *segment;
    json_array_foreach(segments, idx, segment) {
        json_int_t first_row = json_integer_value(json_object_get(segment, "first_row"));
        json_int_t last_row = json_integer_value(json_object_get(segment, "last_row"));
        if(rowid >= first_row && rowid <= last_row) {
            return segment;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Get Iterator size (nº of rows)
 *
 *  A FILTERED iterator answers with its index: the exact number of records
 *  matching match_cond. An unfiltered one answers its page positions: the
 *  rows of its segments, plus the rows purged since its open (whose
 *  positions stay, empty).
 ***************************************************************************/
PUBLIC size_t tranger2_iterator_size(
    json_t *iterator
)
{
    json_t *index = json_object_get(iterator, "index");
    if(index) {
        return json_array_size(index);
    }

    json_t *segments = json_object_get(iterator, "segments");
    size_t n = json_array_size(segments);
    if(match_cond_selects_records(json_object_get(iterator, "match_cond"))) {
        /*
         *  A loading iterator with bounds and no index: its segments are the
         *  part of the key it returns, so their rows (as before 7.27.5)
         */
        size_t rows = 0;
        int idx; json_t *segment;
        json_array_foreach(segments, idx, segment) {
            rows += (size_t)json_integer_value(json_object_get(segment, "rows"));
        }
        return rows;
    }

    /*
     *  Unfiltered: its page positions, 1..size: up to the last row of its
     *  segments (or the rows purged, on a key purged whole), counted from the
     *  base the key had at the open (tranger2_iterator_get_page()). With no
     *  purge since the open, the rows of its segments
     */
    json_int_t last_row = n? json_integer_value(
        json_object_get(json_array_get(segments, n - 1), "last_row")
    ) : 0;
    json_int_t purged_seen = json_integer_value(json_object_get(iterator, "purged_seen"));
    if(purged_seen > last_row) {
        last_row = purged_seen;
    }
    json_int_t base = json_integer_value(json_object_get(iterator, "base_at_open"));
    return (last_row > base)? (size_t)(last_row - base) : 0;
}

/***************************************************************************
 *  A page that cannot read a row of its key: is the key still on disk? The
 *  delete of a key is seen (key_deleted) only in the process that deleted
 *  it; a replica's iterator just meets the files gone. Say so, beside the
 *  read error, so the cause is not guessed from an errno.
 ***************************************************************************/
PRIVATE BOOL log_if_key_gone(hgobj gobj, json_t *topic, const char *key)
{
    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir),
        json_string_value(json_object_get(topic, "directory")), "keys", key, NULL
    );
    if(!is_directory(key_dir)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Key gone from disk while its iterator was open: deleted (by the master?)",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
        gobj_log_set_last_message("key '%s' was deleted", key);
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *      Get a page of records from iterator
 *      Return
 *          total_rows:     iterator size (nº of rows)
 *          pages:          number of pages with the required limit
 *          data:           list of required records found
 ***************************************************************************/
PUBLIC json_t *tranger2_iterator_get_page( // return must be owned
    json_t *tranger,
    json_t *iterator,
    json_int_t from_rowid,    // based 1
    size_t limit,
    BOOL backward
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!iterator) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger2_iterator_get_page(): iterator NULL",
            NULL
        );
        return NULL;
    }
    json_t *topic = tranger2_topic(
        tranger,
        kw_get_str(gobj, iterator, "topic_name", "", KW_REQUIRED)
    );
    const char *key = json_string_value(json_object_get(iterator, "key"));

    /*
     *  A purge of the master this replica did not hear goes before the page
     *  (it takes the segments, and the index, again)
     */
    check_purge_before_read(gobj, tranger, topic, key);
    json_t *segments = json_object_get(iterator, "segments");

    /*
     *  A FILTERED iterator pages over its INDEX: `from_rowid` is then a
     *  position among the MATCHING records (1-based), not a global rowid, and
     *  total_rows/pages count only those (an entry purged since the open is
     *  an empty position). An unfiltered iterator has no index and keeps the
     *  original meaning, positions are global rowids -- minus the base its
     *  key had at the open, on a purged key (below).
     */
    json_t *index = json_object_get(iterator, "index");
    if(index) {
        json_int_t indexed_rows = (json_int_t)json_array_size(index);
        json_int_t indexed_pages = (limit > 0)? (indexed_rows / (json_int_t)limit) : 0;
        if(limit > 0 && (indexed_rows % (json_int_t)limit) != 0) {
            indexed_pages++;
        }

        json_t *data = json_array();
        json_int_t purged = get_topic_key_purged(topic, key);
        if(from_rowid > 0 && from_rowid <= indexed_rows && limit > 0) {
            md2_record_ex_t md_record_ex;
            md_block_t blk;
            md_block_init(&blk, backward);
            seg_view_t sv = {0};
            for(size_t i = 0; i < limit; i++) {
                json_int_t pos = backward
                    ? (indexed_rows - (from_rowid - 1) - 1 - (json_int_t)i)
                    : (from_rowid - 1 + (json_int_t)i);
                if(pos < 0 || pos >= indexed_rows) {
                    break;
                }
                json_int_t rowid = json_integer_value(json_array_get(index, pos));
                if(rowid <= purged) {
                    continue;   // purged since the index was built: its position stays, empty
                }
                json_t *segment = sv.segment;
                if(!segment || rowid < sv.first_row || rowid > sv.last_row) {
                    segment = segment_of_rowid(segments, rowid);
                }
                if(!segment) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "indexed rowid without segment",
                        "key",          "%s", key,
                        "rowid",        "%ld", (long)rowid,
                        NULL
                    );
                    break;
                }
                seg_view_of(&sv, segment);
                if(get_md_by_rowid(
                    gobj, tranger, topic, key, &sv, rowid, &blk, &md_record_ex
                )<0) {
                    log_if_key_gone(gobj, topic, key);
                    break;      // Error already logged
                }
                const char *file_id = sv.file_id;
                json_t *record = read_record_content(
                    tranger, topic, key, file_id, &md_record_ex
                );
                if(!record) {
                    /*
                     *  The metadata can come from an fd opened before the
                     *  key went (the index was built with it): the content
                     *  file is the one that says so.
                     */
                    if(log_if_key_gone(gobj, topic, key)) {
                        break;  // Error already logged
                    }
                    continue;   // Error already logged
                }
                json_object_set_new(record, "__md_tranger__", md2json(&md_record_ex));
                json_array_append_new(data, record);
            }
        }

        return json_pack("{s:I, s:I, s:o}",
            "total_rows", indexed_rows,
            "pages", indexed_pages,
            "data", data
        );
    }

    /*
     *  An unfiltered iterator pages the key as it IS. Its segments were
     *  taken at the open and the appends since then are in none of them,
     *  while total_rows below is the live count: a page past the count of
     *  the open came back empty, and a client reading newest first missed
     *  the newest rows. Taken again from the
     *  cache, which every append keeps current -- but only when the key's
     *  cache moved since they were taken: get_segments() deep-copies every
     *  cell of the key, and a client paging an idle key paid it per page.
     */
    json_t *stamp = key_cache_stamp(topic, key);
    if(!json_equal(stamp, json_object_get(iterator, "segments_stamp"))) {
        BOOL realtime;
        segments = get_segments(
            gobj,
            tranger,
            topic,
            key,
            json_object_get(iterator, "match_cond"),
            &realtime
        );
        json_object_set_new(iterator, "segments", segments);
        json_object_set_new(iterator, "segments_stamp", stamp);
    } else {
        JSON_DECREF(stamp)
    }

    /*
     *  The positions of the pages count from the base the key had when the
     *  iterator opened: position N is g_rowid base_at_open+N, on a key never
     *  purged the g_rowid itself. A purge since the open (retention,
     *  tranger2_delete_key_files()) leaves the positions where they were,
     *  and the ones of the rows it took come back empty: counted from the
     *  base of NOW, every position moved by the rows purged, and a client
     *  paging forward skipped live rows.
     */
    json_int_t live_rows = get_topic_key_rows(gobj, topic, key);
    json_int_t live_purged = get_topic_key_purged(topic, key);
    json_int_t base = json_integer_value(json_object_get(iterator, "base_at_open"));
    if(base > live_purged) {
        base = live_purged;     // the key was deleted and written again: its numbering too
    }
    json_int_t total_rows = live_purged - base + live_rows;

    /*
     *  `pages` is a property of the KEY and the requested page size, not of
     *  this particular answer: an out-of-range page has no data, but the key
     *  still has its pages. Reporting 0 here told the client "there is
     *  nothing at all" and collapsed its pager to a single page.
     */
    json_int_t pages = (limit > 0)? (total_rows / (json_int_t)limit) : 0;
    if(limit > 0 && (total_rows % (json_int_t)limit) != 0) {
        pages++;
    }

    if(from_rowid <= 0 || from_rowid > total_rows || limit <= 0) {
        return json_pack("{s:I, s:I, s:[]}",
            "total_rows", total_rows,
            "pages", pages,
            "data"
        );
    }

    json_t *match_cond = json_object();
    json_object_set_new(match_cond, "from_rowid", json_integer(base + from_rowid));
    json_int_t to_rowid = base + from_rowid + (json_int_t)limit - 1;
    json_object_set_new(match_cond, "to_rowid", json_integer(to_rowid));
    json_object_set_new(match_cond, "backward", json_boolean(backward));

    json_int_t rowid = 0;
    json_t *cache_total = get_cache_total(topic, key);
    json_int_t cur_segment = first_segment_row(
        segments,
        cache_total,
        match_cond,
        &rowid
    );

    if(cur_segment < 0) {
        JSON_DECREF(match_cond)
        return json_pack("{s:I, s:I, s:[]}",
            "total_rows", total_rows,
            "pages", pages,
            "data"
        );
    }

    /*
     *  Save the pointer
     */
    json_object_set_new(iterator, "cur_segment", json_integer(cur_segment));
    json_object_set_new(iterator, "cur_rowid", json_integer(rowid));

    json_t *data = json_array();
    md2_record_ex_t md_record_ex;
    md_block_t blk;
    md_block_init(&blk, backward);
    match_cond_t mc;
    parse_match_cond(match_cond, &mc);  // the page's own, built above
    seg_view_t sv = {0};
    json_int_t pos_segment = cur_segment;
    json_int_t pos_rowid = rowid;

    BOOL end = FALSE;
    while(!end && cur_segment >= 0) {
        json_t *segment = json_array_get(segments, cur_segment);
        seg_view_of(&sv, segment);
        /*
         *  Get the metadata
         */
        if(get_md_by_rowid(
            gobj,
            tranger,
            topic,
            key,
            &sv,
            rowid,
            &blk,
            &md_record_ex
        )<0) {
            log_if_key_gone(gobj, topic, key);
            break;      // Error already logged
        }

        if(is_deleted_instance(&md_record_ex)) {
            cur_segment = next_segment_row(
                segments,
                mc.backward,
                &sv,
                cur_segment,
                &rowid
            );
            if(cur_segment >= 0) {
                pos_segment = cur_segment;
                pos_rowid = rowid;
            }
            continue;
        }

        if(tranger2_match_metadata(
            &mc, live_purged, live_rows, rowid, &md_record_ex,
            sv.t_ordered, &end
        )) {
            const char *file_id = sv.file_id;
            json_t *record = read_record_content(
                tranger,
                topic,
                key,
                file_id,
                &md_record_ex
            );
            if(record) {
                json_object_set_new(record, "__md_tranger__", md2json(&md_record_ex));
                json_array_append_new(data, record);
            } else if(log_if_key_gone(gobj, topic, key)) {
                break;  // Error already logged
            }
        }

        cur_segment = next_segment_row(
            segments,
            mc.backward,
            &sv,
            cur_segment,
            &rowid
        );
        if(cur_segment >= 0) {
            pos_segment = cur_segment;
            pos_rowid = rowid;
        }
    }
    json_object_set_new(iterator, "cur_segment", json_integer(pos_segment));
    json_object_set_new(iterator, "cur_rowid", json_integer(pos_rowid));

    JSON_DECREF(match_cond)
    return json_pack("{s:I, s:I, s:o}",
        "total_rows", total_rows,
        "pages", pages,
        "data", data
    );
}

/***************************************************************************
 *  What the segments of a key are taken from, in three numbers: the rows
 *  of the key, its files, and its last file. A purge of its old files
 *  (tranger2_delete_key_files()) takes the segments again itself. An append moves the rows, a
 *  new file the count and the last id. While the key lives its cells only
 *  grow, so equal stamps are equal segments. A key deleted and written
 *  again can come back with the same three numbers: its delete drops the
 *  stamp of every iterator of the key (forget_segments_of_key).
 ***************************************************************************/
PRIVATE json_t *key_cache_stamp(json_t *topic, const char *key)
{
    json_t *cache_files = get_cache_files(topic, key);
    json_t *cache_total = get_cache_total(topic, key);
    size_t n_files = json_array_size(cache_files);
    json_t *last_file = n_files > 0? json_array_get(cache_files, n_files - 1): NULL;
    return json_pack("{s:I, s:I, s:s}",
        "rows", (json_int_t)json_integer_value(json_object_get(cache_total, "rows")),
        "files", (json_int_t)n_files,
        "last_file", last_file? json_string_value(json_object_get(last_file, "id")): ""
    );
}

/***************************************************************************
 *  The key was deleted: what its iterators took from its cache names rows
 *  that are gone. The stamp above does not see it when the key is written
 *  again with the same numbers and its rows spread another way over its
 *  files, and a page then reads the new files with the old segments
 *  (7.25.4 did). So an unfiltered iterator loses its
 *  segments and its stamp, and takes them again at its next page; a
 *  filtered one loses its index -- the rows it indexed do not exist any
 *  more, and an index is built only at the open.
 ***************************************************************************/
PRIVATE void forget_segments_of_key(json_t *topic, const char *key)
{
    json_t *iterators = json_object_get(topic, "iterators");
    int idx; json_t *iterator;
    json_array_foreach(iterators, idx, iterator) {
        const char *key_ = json_string_value(json_object_get(iterator, "key"));
        if(!key_ || strcmp(key_, key) != 0) {
            continue;
        }
        json_object_set_new(iterator, "segments", json_array());
        json_object_set_new(iterator, "segments_stamp", json_null());
        json_object_del(iterator, "base_at_open");    // a key written again numbers from 1
        json_object_del(iterator, "purged_seen");
        if(json_object_get(iterator, "index")) {
            json_object_set_new(iterator, "index", json_array());
        }
    }
}

/***************************************************************************
 *  A file of the key was counted again (count_flagged_file_again), or
 *  flagged by an append (flag_file_unreadable_at_append): its rows got a
 *  cell in the MIDDLE of the key, or lost it, and every rowid after it
 *  moved. Or a delete of the key FAILED (tranger2_delete_key): its cache
 *  was read again from what is left on disk. That is not a delete, and
 *  the iterators of the key must not lose what they index: an unfiltered
 *  one loses its segments and takes them again at its next page (the
 *  stamp), a filtered one takes its segments and its index again now, as
 *  an open would build them.
 ***************************************************************************/
PRIVATE void retake_segments_of_key(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    json_t *iterators = json_object_get(topic, "iterators");
    int idx; json_t *iterator;
    json_array_foreach(iterators, idx, iterator) {
        const char *key_ = json_string_value(json_object_get(iterator, "key"));
        if(!key_ || strcmp(key_, key) != 0) {
            continue;
        }
        json_t *match_cond = json_object_get(iterator, "match_cond");
        BOOL realtime;
        if(!json_object_get(iterator, "index")) {
            /*
             *  Taken now, not at its next page: its size is read from them
             *  (tranger2_iterator_size()), and said 0 in between
             */
            json_object_set_new(iterator, "segments",
                get_segments(gobj, tranger, topic, key, match_cond, &realtime)
            );
            json_object_set_new(iterator, "segments_stamp", key_cache_stamp(topic, key));
            json_object_set_new(iterator, "purged_seen", json_integer(get_topic_key_purged(topic, key)));
            continue;
        }

        json_t *segments = get_segments(gobj, tranger, topic, key, match_cond, &realtime);
        json_t *index = build_iterator_index(gobj, tranger, topic, key, segments, match_cond);
        if(!index) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Cannot index the key again after its files changed: the filtered iterator is empty",
                "topic_name",   "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                "id",           "%s", json_string_value(json_object_get(iterator, "id")),
                NULL
            );
            index = json_array();
        }
        json_object_set_new(iterator, "segments", segments);
        json_object_set_new(iterator, "segments_stamp", key_cache_stamp(topic, key));
        json_object_set_new(iterator, "index", index);
    }
}

/***************************************************************************
 *  The old files of the key were purged (tranger2_delete_key_files(), or a
 *  replica applying the master's base): their cells are gone, and no g_rowid
 *  of the rest moved. Every iterator of the key takes its segments again now
 *  (an unfiltered one's positions count from its base_at_open, and its size
 *  is read from them: tranger2_iterator_size()). A filtered one KEEPS its
 *  index: it holds g_rowids, which a purge does not move, and the ones of
 *  the rows purged are skipped by its pages. Built again, the index lost its
 *  first entries and every position after them moved: a client paging
 *  forward skipped live rows.
 ***************************************************************************/
PRIVATE void retake_segments_after_purge(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    json_t *iterators = json_object_get(topic, "iterators");
    int idx; json_t *iterator;
    json_array_foreach(iterators, idx, iterator) {
        const char *key_ = json_string_value(json_object_get(iterator, "key"));
        if(!key_ || strcmp(key_, key) != 0) {
            continue;
        }
        BOOL realtime;
        json_t *segments = get_segments(
            gobj, tranger, topic, key, json_object_get(iterator, "match_cond"), &realtime
        );
        json_object_set_new(iterator, "segments", segments);
        json_object_set_new(iterator, "segments_stamp", key_cache_stamp(topic, key));
        json_object_set_new(iterator, "purged_seen",    // a key purged whole has no segment to say it
            json_integer(get_topic_key_purged(topic, key))
        );
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_cache_files(json_t *topic, const char *key)
{
    json_t *cache = json_object_get(topic, "cache");
    if(!cache) {
        return NULL;
    }
    json_t *key_cache = json_object_get(cache, key);
    if(!key_cache) {
        return NULL;
    }
    json_t *cache_files = json_object_get(key_cache, "files");
    return cache_files;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_cache_total(json_t *topic, const char *key)
{
    json_t *cache = json_object_get(topic, "cache");
    if(!cache) {
        return NULL;
    }
    json_t *key_cache = json_object_get(cache, key);
    if(!key_cache) {
        return NULL;
    }
    json_t *cache_total = json_object_get(key_cache, "total");
    return cache_total;
}

/***************************************************************************
 *  The tm of the key's last record -- the last row of the file that holds
 *  its highest t -- which a negative `from_tm` / `to_tm` is relative to.
 *  Before v7 it was the __tm__ of the TOPIC's last record, of any key
 *  (tr2migrate/30_timeranger.c); a v7 topic is read per key, and so is its
 *  last record. It is the same on the master in memory, the master reloaded
 *  and a replica; the tm range of the files is not (every row appended in
 *  memory, the first and last rows at a load). -1 when it cannot be read
 *  (logged).
 ***************************************************************************/
PRIVATE json_int_t key_last_record_tm(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key
)
{
    json_t *last_file = NULL;
    json_int_t last_t = -1;
    int idx; json_t *file;
    json_array_foreach(get_cache_files(topic, key), idx, file) {
        json_int_t to_t = json_integer_value(json_object_get(file, "to_t"));
        if(json_integer_value(json_object_get(file, "rows")) > 0 && to_t >= last_t) {
            last_file = file;
            last_t = to_t;
        }
    }
    if(!last_file) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "No file with rows for the key's last record",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    const char *file_id = json_string_value(json_object_get(last_file, "id"));
    json_int_t rows = json_integer_value(json_object_get(last_file, "rows"));
    int fd = get_topic_rd_fd(gobj, tranger, topic, key, file_id, FALSE);
    if(fd < 0) {
        return -1;  // Error already logged
    }
    char full_path[PATH_MAX];
    char md2_name[NAME_MAX];
    snprintf(md2_name, sizeof(md2_name), "%s.md2", file_id);
    build_path(full_path, sizeof(full_path),
        json_string_value(json_object_get(topic, "directory")), "keys", key, md2_name, NULL
    );
    md2_record_t md_record;
    if(read_md2_row(gobj, fd, full_path, (off_t)((rows - 1) * (json_int_t)sizeof(md2_record_t)),
            &md_record, NULL, "last") < 0) {
        return -1;  // Error already logged
    }
    return (json_int_t)md_record.__tm__;
}

/***************************************************************************
 *  The rowid bounds of a match_cond, resolved against the live rowids of a
 *  key: `purged`+1 .. `purged`+`rows`, where `purged` is the base of a key
 *  whose old files were deleted (tranger2_delete_key_files()), 0 for any
 *  other key. A bound is:
 *      0           the first live rowid (from), the last one (to)
 *      positive    a global rowid; one outside the live rowids is taken to
 *                  the nearest of them, or leaves no row
 *      negative    counted from the end: -1 is the last live rowid
 *  Return FALSE when the bound leaves no row: a from past the end, a to
 *  before the first live rowid, a negative to past the first.
 *
 *  It was the same code in four places (get_segments,
 *  tranger2_match_metadata, first_segment_row twice), each marked
 *  "WARNING adjust REPEATED", and each assumed that a key starts at 1.
 ***************************************************************************/
PRIVATE BOOL resolve_from_rowid(
    json_int_t from_rowid,
    json_int_t purged,
    json_int_t rows,
    json_int_t *resolved
)
{
    json_int_t first = purged + 1;
    json_int_t last = purged + rows;

    if(from_rowid == 0) {
        *resolved = first;
        return TRUE;
    }
    if(from_rowid > 0) {
        if(from_rowid > last) {
            return FALSE;   // past the end
        }
        *resolved = (from_rowid < first)? first : from_rowid;   // a purged row: from the first live one
        return TRUE;
    }
    if(from_rowid < -rows) {
        *resolved = first;  // more rows back than the key has: from its first
        return TRUE;
    }
    *resolved = last + from_rowid + 1;
    return TRUE;
}

PRIVATE BOOL resolve_to_rowid(
    json_int_t to_rowid,
    json_int_t purged,
    json_int_t rows,
    json_int_t *resolved
)
{
    json_int_t first = purged + 1;
    json_int_t last = purged + rows;

    if(to_rowid == 0) {
        *resolved = last;
        return TRUE;
    }
    if(to_rowid > 0) {
        if(to_rowid < first) {
            return FALSE;   // every row up to it was purged
        }
        *resolved = (to_rowid > last)? last : to_rowid;
        return TRUE;
    }
    if(to_rowid < -rows) {
        return FALSE;   // before the first row
    }
    *resolved = last + to_rowid + 1;
    return TRUE;
}

/***************************************************************************
 *  Is `s`, whole, the text of a JSON integer, -?(0|[1-9][0-9]*)? The
 *  grammar of the command parser for the text of an integer.
 ***************************************************************************/
PRIVATE BOOL is_json_integer_text(const char *s)
{
    const char *p = s;
    if(*p == '-') {
        p++;
    }
    if(*p == '0') {
        p++;
    } else if(*p >= '1' && *p <= '9') {
        while(*p >= '0' && *p <= '9') {
            p++;
        }
    } else {
        return FALSE;
    }
    return (*p == 0)? TRUE : FALSE;
}

/***************************************************************************
 *  Is `s` written as a number, of any shape strtoll() or strtod() take:
 *  blanks around it, a sign, digits with an optional fraction (at least
 *  one digit) and an optional exponent -- " 5", "007", "+5", "10.5", ".5",
 *  "1E5" --, or with a decimal COMMA, as a Spanish user writes it: "1,5",
 *  "10,5", ",5", "5," (as ".5" and "5."). A text like that is a number or
 *  nothing, never a date: approxidate() read "1,5" and "10,5" as May 1 and
 *  May 10, ",5" and "5," as the 5th of this month.
 ***************************************************************************/
PRIVATE BOOL is_number_shaped_text(const char *s)
{
    const char *p = s;
    while(isspace((unsigned char)*p)) {
        p++;
    }
    if(*p == '+' || *p == '-') {
        p++;
    }
    int digits = 0;
    while(*p >= '0' && *p <= '9') {
        digits++;
        p++;
    }
    if(*p == '.' || *p == ',') {
        p++;
        while(*p >= '0' && *p <= '9') {
            digits++;
            p++;
        }
    }
    if(digits == 0) {
        return FALSE;
    }
    if(*p == 'e' || *p == 'E') {
        p++;
        if(*p == '+' || *p == '-') {
            p++;
        }
        if(!(*p >= '0' && *p <= '9')) {
            return FALSE;
        }
        while(*p >= '0' && *p <= '9') {
            p++;
        }
    }
    while(isspace((unsigned char)*p)) {
        p++;
    }
    return (*p == 0)? TRUE : FALSE;
}

/***************************************************************************
 *  Is the word (`len` bytes) one of `names` as approxidate_careful() reads
 *  a name: three letters or more of it, in any case ("Oct", "Sept",
 *  "october", "Thu", "tues").
 ***************************************************************************/
PRIVATE BOOL word_is_one_of_names(const char *word, size_t len, const char *const names[], int n)
{
    if(len < 3) {
        return FALSE;
    }
    for(int i = 0; i < n; i++) {
        const char *name = names[i];
        size_t j = 0;
        while(j < len && name[j] && tolower((unsigned char)word[j]) == name[j]) {
            j++;
        }
        if(j == len) {
            return TRUE;
        }
    }
    return FALSE;
}

PRIVATE const char *const month_names_of_dates[12] = {
    "january", "february", "march", "april", "may", "june",
    "july", "august", "september", "october", "november", "december"
};
PRIVATE const char *const weekday_names_of_dates[7] = {
    "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"
};

/***************************************************************************
 *  Is the word the name of a month ("Oct", "Sept", "october")? Not a
 *  weekday, "yesterday" or any other word: "yesterday 1 2026" was
 *  September 30.
 ***************************************************************************/
PRIVATE BOOL word_is_month_name(const char *word, size_t len)
{
    return word_is_one_of_names(word, len, month_names_of_dates, 12);
}

/***************************************************************************
 *  Is the word the name of a weekday ("Thu", "friday")?
 ***************************************************************************/
PRIVATE BOOL word_is_weekday_name(const char *word, size_t len)
{
    return word_is_one_of_names(word, len, weekday_names_of_dates, 7);
}

/***************************************************************************
 *  Is the word one that approxidate_careful() passes over, in any case:
 *  "ago", "at", "on", "the", "of", or a weekday, which names a date and
 *  says nothing of it ("Thu, 01 Oct 2026", "march the 5 2026"). It is
 *  not between the words around it: "5 the 5" is "5 5", May 5.
 ***************************************************************************/
PRIVATE BOOL word_is_passed_over(const char *word, size_t len)
{
    static const char *const fillers[] = {"ago", "at", "on", "the", "of"};
    for(size_t i = 0; i < sizeof(fillers)/sizeof(fillers[0]); i++) {
        if(strlen(fillers[i]) == len && strncasecmp(fillers[i], word, len) == 0) {
            return TRUE;
        }
    }
    return word_is_weekday_name(word, len);
}

/***************************************************************************
 *  The letters a word starts with, as approxidate_careful() takes a word:
 *  "pm" of "pm+0000"
 ***************************************************************************/
PRIVATE size_t leading_letters(const char *word, size_t len)
{
    size_t n = 0;
    while(n < len && isalpha((unsigned char)word[n])) {
        n++;
    }
    return n;
}

PRIVATE size_t leading_digits(const char *word, size_t len)
{
    size_t n = 0;
    while(n < len && isdigit((unsigned char)word[n])) {
        n++;
    }
    return n;
}

/*
 *  "am" or "pm", in any case: the word after the hour of "3 pm"
 */
PRIVATE BOOL word_is_am_pm(const char *word, size_t len)
{
    if(len != 2) {
        return FALSE;
    }
    char c0 = (char)tolower((unsigned char)word[0]);
    char c1 = (char)tolower((unsigned char)word[1]);
    return ((c0 == 'a' || c0 == 'p') && c1 == 'm')? TRUE : FALSE;
}

/***************************************************************************
 *  Is the word (its leading letters) "noon" or "midnight", in any case?
 *  A 12 before it is their hour ("12 noon"), as approxidate_careful()
 *  reads it right after "at" or with no date before it.
 ***************************************************************************/
PRIVATE BOOL word_is_noon_or_midnight(const char *word, size_t len)
{
    len = leading_letters(word, len);
    return ((len == 4 && strncasecmp(word, "noon", 4) == 0) ||
        (len == 8 && strncasecmp(word, "midnight", 8) == 0))? TRUE : FALSE;
}

/***************************************************************************
 *  Does the word (its leading letters) make the number before it a
 *  count, as approxidate_careful() reads one: a unit ("2 days", "5 h",
 *  "3 M"), am/pm ("3 pm"), or a weekday ("2 friday", "2 fridays"). A
 *  weekday in the singular only when `weekday_counts`, in the plural only
 *  when `plural_counts` (see digits_are_no_date()). Any case. `*am_pm`
 *  says whether it is am/pm. The words are those of unit_of_word() and
 *  read_after_count() in helpers.c.
 ***************************************************************************/
PRIVATE BOOL word_makes_a_count(
    const char *word,
    size_t len,
    BOOL weekday_counts,
    BOOL plural_counts,
    BOOL *am_pm
)
{
    static const char *const units[] = {
        "s", "sec", "secs", "second", "seconds",
        "m", "mi", "min", "mins", "minute", "minutes",
        "h", "hr", "hrs", "hour", "hours",
        "d", "day", "days",
        "w", "wk", "wks", "week", "weeks",
        "mo", "mos", "month", "months",
        "y", "yr", "yrs", "year", "years"
    };
    *am_pm = FALSE;
    len = leading_letters(word, len);
    if(len == 0) {
        return FALSE;
    }
    if(word_is_am_pm(word, len)) {
        *am_pm = TRUE;
        return TRUE;
    }
    for(size_t i = 0; i < sizeof(units)/sizeof(units[0]); i++) {
        if(strlen(units[i]) == len && strncasecmp(units[i], word, len) == 0) {
            return TRUE;
        }
    }
    for(int i = 0; i < 7; i++) {
        size_t name_len = strlen(weekday_names_of_dates[i]);
        if(len == name_len + 1 && tolower((unsigned char)word[name_len]) == 's' &&
                strncasecmp(weekday_names_of_dates[i], word, name_len) == 0) {
            return plural_counts;   // in the plural: "2 fridays"
        }
    }
    return (weekday_counts && word_is_weekday_name(word, len))? TRUE : FALSE;
}

/***************************************************************************
 *  Is the group of digits that starts at `at` the seconds of a clock
 *  time, the SS of HH:MM:SS? "10:00:00,500": its comma is the decimal
 *  comma of ISO 8601.
 ***************************************************************************/
PRIVATE BOOL digits_are_seconds_of_clock(const char *s, const char *at)
{
    const char *q = at;
    for(int field = 0; field < 2; field++) {
        if(q == s || q[-1] != ':') {
            return FALSE;
        }
        q--;
        const char *group_end = q;
        while(q > s && isdigit((unsigned char)q[-1])) {
            q--;
        }
        if(q == group_end) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  Does the word start with a clock time, an hour of 1 or 2 digits and
 *  ':' ("10:00", "5:29")?
 ***************************************************************************/
PRIVATE BOOL word_is_clock_time(const char *word, size_t len)
{
    size_t d = leading_digits(word, len);
    return (d >= 1 && d <= 2 && d + 1 < len && word[d] == ':' &&
        isdigit((unsigned char)word[d + 1]))? TRUE : FALSE;
}

/*
 *  Are the two letters at `p` those of an ordinal after its digits, with
 *  no letter after them: "st", "nd", "rd", "th", in any case ("5th")?
 */
PRIVATE BOOL ordinal_suffix_at(const char *p)
{
    if(!isalpha((unsigned char)p[0]) || !isalpha((unsigned char)p[1]) ||
            isalpha((unsigned char)p[2])) {
        return FALSE;
    }
    char c0 = (char)tolower((unsigned char)p[0]);
    char c1 = (char)tolower((unsigned char)p[1]);
    return ((c0 == 's' && c1 == 't') || (c0 == 'n' && c1 == 'd') ||
        (c0 == 'r' && c1 == 'd') || (c0 == 't' && c1 == 'h'))? TRUE : FALSE;
}

/*
 *  Is the word an ordinal, digits and their two letters ("1st", "5th")?
 */
PRIVATE BOOL word_is_ordinal(const char *word, size_t len)
{
    size_t d = leading_digits(word, len);
    return (d >= 1 && d + 2 == len && ordinal_suffix_at(word + d))? TRUE : FALSE;
}

/*
 *  Is the word the text of a year, four digits from 1970 to 9999?
 */
PRIVATE BOOL digits_are_a_year(const char *word, size_t len)
{
    if(len != 4 || leading_digits(word, len) != 4) {
        return FALSE;
    }
    int year = (word[0] - '0')*1000 + (word[1] - '0')*100 + (word[2] - '0')*10 + (word[3] - '0');
    return (year >= 1970)? TRUE : FALSE;
}

/*
 *  Is the run of letters that ends at `end`, or the one that starts at
 *  `start`, the name of a month?
 */
PRIVATE BOOL month_name_ends_at(const char *s, const char *end)
{
    const char *b = end;
    while(b > s && isalpha((unsigned char)b[-1])) {
        b--;
    }
    return word_is_month_name(b, (size_t)(end - b));
}

PRIVATE BOOL month_name_starts_at(const char *start)
{
    size_t n = 0;
    while(isalpha((unsigned char)start[n])) {
        n++;
    }
    return word_is_month_name(start, n);
}

/***************************************************************************
 *  Is the '-' or '/' at `p` one of a date written with a month name,
 *  which approxidate_careful() reads as the words it parts: "Oct-01-2026"
 *  as "Oct 01 2026", "01/Oct/2026" as "01 Oct 2026", "2026-Oct-01"? The
 *  second one only when it is the same character as the first, as the
 *  reader takes it. "GMT-0500" and "2026-10-01" are no such date.
 ***************************************************************************/
PRIVATE BOOL is_month_date_separator(const char *s, const char *p)
{
    if(p == s) {
        return FALSE;
    }
    unsigned char before = (unsigned char)p[-1];
    unsigned char after = (unsigned char)p[1];
    if(isalpha(before) && isdigit(after)) {
        return month_name_ends_at(s, p);
    }
    if(isdigit(before) && isalpha(after)) {
        return month_name_starts_at(p + 1);
    }
    if(isdigit(before) && isdigit(after)) {
        const char *q = p;
        while(q > s && isdigit((unsigned char)q[-1])) {
            q--;
        }
        return (q - s >= 2 && q[-1] == *p && isalpha((unsigned char)q[-2]) &&
            month_name_ends_at(s, q - 1))? TRUE : FALSE;
    }
    return FALSE;
}

/*
 *  Does the character at `p` part two words? `word` is the start of the
 *  word it would end, NULL between words.
 */
PRIVATE BOOL is_word_separator(const char *s, const char *word, const char *p)
{
    unsigned char c = (unsigned char)*p;
    if(isspace(c) || c == '_' || c == '(') {
        return TRUE;
    }
    if(c == '-' || c == '/') {
        return is_month_date_separator(s, p);
    }
    BOOL between_digits = (p > s && isdigit((unsigned char)p[-1]) &&
        isdigit((unsigned char)p[1]))? TRUE : FALSE;
    if(c == '.') {
        return between_digits? FALSE : TRUE;
    }
    if(c == ',') {
        if(!between_digits || !word || p == word) {
            return TRUE;
        }
        const char *group = p;
        while(group > word && isdigit((unsigned char)group[-1])) {
            group--;
        }
        return digits_are_seconds_of_clock(word, group)? FALSE : TRUE;
    }
    return FALSE;
}

/*
 *  Do the letters and the digits that touch at `p` (inside a word that
 *  starts at `word`) part two words, as approxidate_careful() parts them:
 *  "1Oct" is "1 Oct", "2thu" "2 thu", "5the5" "5 the 5". The ordinal
 *  ("5th") and the 'T' of ISO 8601 between a date and its clock time
 *  ("2026-10-01T10:00", "20261001T1000") are one piece for the reader,
 *  and stay one word.
 */
PRIVATE BOOL letters_and_digits_part(const char *word, const char *p)
{
    unsigned char before = (unsigned char)p[-1];
    unsigned char c = (unsigned char)*p;
    if(isdigit(before) && isalpha(c)) {
        if(ordinal_suffix_at(p)) {
            return FALSE;
        }
        if((c == 'T' || c == 't') && isdigit((unsigned char)p[1])) {
            return FALSE;
        }
        return TRUE;
    }
    if(isalpha(before) && isdigit(c)) {
        if((before == 'T' || before == 't') && p - 2 >= word && isdigit((unsigned char)p[-2])) {
            return FALSE;
        }
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  The next word of `s` from `p`, as approxidate_careful() parts a text:
 *  NULL at the end, else the word and its length in *len. Words are
 *  parted by blanks, commas, underscores, and dots that are not between
 *  two digits ("Oct. 1", "3 pm."; "01.10.2026" and "10:00:00.5" are one
 *  word). A comma between two digits parts them too ("Oct 1,2026" is "Oct
 *  1 2026"), but for the decimal comma of the seconds of a clock time,
 *  which stays in its word ("10:00:00,500"). Letters and digits that touch
 *  are two words ("Oct1", "2thu"), but for an ordinal ("5th") and the 'T'
 *  of ISO 8601; the '-' or '/' of a date with a month name parts its
 *  words ("Oct-1-5" is "Oct 1 5"); a comment ("(CEST)") is passed over
 *  whole, as the reader passes over it.
 ***************************************************************************/
PRIVATE const char *next_word_of_text(const char *s, const char *p, size_t *len)
{
    for(;;) {
        if(*p == '(') {
            const char *close = strchr(p, ')');
            p = close? close + 1 : p + strlen(p);
            continue;
        }
        if(*p && is_word_separator(s, NULL, p)) {
            p++;
            continue;
        }
        break;
    }
    const char *word = p;
    while(*p && !is_word_separator(s, word, p) &&
            !(p > word && letters_and_digits_part(word, p))) {
        p++;
    }
    *len = (size_t)(p - word);
    return (*len > 0)? word : NULL;
}

/***************************************************************************
 *  Where a run of digit words stands, which says what it can be
 ***************************************************************************/
typedef enum {
    RUN_AFTER_NOTHING = 0,  // no month name and no day before it
    RUN_AFTER_MONTH,        // after a month name: its day, its year, or both ("Oct 1 2026")
    RUN_AFTER_DAY_MONTH,    // after a day and a month name, in either order ("1 Oct",
                            // "Oct 1st", "Oct 1 10:00"): only its year ("1 Oct 2026")
    RUN_AFTER_DAY,          // after an ordinal and no month name: its month and its
                            // year ("1st 10 2026")
} run_place_t;

/***************************************************************************
 *  A run of words that are all digits, as a date has them
 ***************************************************************************/
typedef struct {
    int count;          // digit words in the run
    size_t lens[3];     // the lengths of the first three
    run_place_t place;  // what comes before it
} digit_run_t;

/***************************************************************************
 *  Is the run a date as a person writes one? Day month year, the year of
 *  4 digits ("01 10 2026"; "1 2 34" would be February 1, 2034); after the
 *  name of a month a day or a year ("Oct 1", "Oct 2026") or a day and a
 *  year of 4 or 2 digits ("Oct 1 2026", "Oct 1 26"); after a day and a
 *  month name its year of 4 or 2 digits ("1 Oct 2026", "Oct 1st 26"; not
 *  "1 Oct 5", 2005); after an ordinal with no month name its month and
 *  its year of 4 digits ("1st 10 2026"; not "5th 2026", the 5th of a month
 *  the text does not say, nor "5th 2", February 5).
 ***************************************************************************/
PRIVATE BOOL digit_run_is_date(const digit_run_t *run)
{
    if(run->count == 3 && run->lens[0] <= 2 && run->lens[1] <= 2 && run->lens[2] == 4) {
        return TRUE;
    }
    switch(run->place) {
        case RUN_AFTER_MONTH:
            if(run->count == 1) {
                return TRUE;
            }
            return (run->count == 2 && run->lens[0] <= 2 &&
                (run->lens[1] == 4 || run->lens[1] == 2))? TRUE : FALSE;
        case RUN_AFTER_DAY_MONTH:
            return (run->count == 1 && (run->lens[0] == 4 || run->lens[0] == 2))? TRUE : FALSE;
        case RUN_AFTER_DAY:
            return (run->count == 2 && run->lens[0] <= 2 && run->lens[1] == 4)? TRUE : FALSE;
        case RUN_AFTER_NOTHING:
            break;
    }
    return FALSE;
}

/***************************************************************************
 *  Does the group of digits that ends before `end` close a date written
 *  with '-', '/' or '.' ("2026-10-01", "01.10.2026", "01/Oct/2026")?
 ***************************************************************************/
PRIVATE BOOL digits_close_a_date(const char *s, const char *end)
{
    const char *b = end;
    while(b > s && isdigit((unsigned char)b[-1])) {
        b--;
    }
    return (b - s >= 2 && (b[-1] == '-' || b[-1] == '/' || b[-1] == '.') &&
        isalnum((unsigned char)b[-2]))? TRUE : FALSE;
}

/***************************************************************************
 *  Has `s` a comment, a "(" closed by a ")"?
 ***************************************************************************/
PRIVATE BOOL text_has_comment(const char *s)
{
    const char *open = strchr(s, '(');
    return (open && strchr(open, ')'))? TRUE : FALSE;
}

/***************************************************************************
 *  Has `s` digits that approxidate_careful() misreads as a date? `*why`
 *  says which:
 *
 *  - "a comma between digits, not a date": a decimal comma, or digits run
 *    together -- "1,5 days ago" (September 26, 1 and 5 days ago),
 *    "2026,10,01" (January 10), "10:00,5" (the 5th), "1,5:29" (the 1st at
 *    05:29). Three commas are a date's, and kept: the decimal comma of the
 *    seconds of a clock time, ISO 8601's ("2026-10-01T10:00:00,500Z"); a
 *    comma that closes a date before its hour, a clock time or an hour
 *    with am/pm ("2026-10-01,10:00", "1 Oct 2026,10:00", "Oct 1,3 pm"; not
 *    "1 2,10:00", February 1, nor "12 2026,10:00", October 12); and the
 *    comma between a day and a year of 4 or 2 digits after the name of a
 *    month ("Oct 1,2026", "Oct 1,26"; not "Oct 1,50 days ago", whose 50
 *    is a count, nor "yesterday 1,2026", September 30).
 *
 *  - "numbers separated by blanks or commas, not a date": a text whose
 *    words are all digits ("5 5", "2026 10 01", ", 5", "-5 5": May 5,
 *    January 10, the 5th), or two or more digit words in a row among
 *    others ("5 5 ago", "1 5 days ago", "2026 10 01 10:00"), that are not
 *    a date as digit_run_is_date() takes one. A word approxidate_careful()
 *    passes over is not between them ("5 the 5" is May 5), and does not
 *    part a month from its run ("march the 5 2026" is March 5). Letters
 *    and digits that touch are two words for the reader, and for the
 *    rule: "5the5" is "5 the 5", "1 2thu" "1 2 thu", "Oct1 5 friday"
 *    "Oct 1 5 friday", "Oct-1 5" "Oct 1 5" (2005-10-01).
 *
 *    A number that a unit, am/pm or a weekday follows is a count ("5 days
 *    ago", "3 pm", "2 fridays"): it ends a run and is not in it, and the
 *    run before it must be a date, even of one number -- "12 10 pm" was
 *    the 12th at 22:00 (12:10 pm meant), "5 5 pm" the 5th at 17:00, "1
 *    5days ago" September 26. "Oct 1 2026 3 pm" and "01 10 2026 5 days
 *    ago" are dates. After a month, a day or a year a number before a
 *    weekday is no count but that date's ("Oct 1 2026 Thu", "Oct 5
 *    friday"), as approxidate_careful() reads it, and so is a year (4
 *    digits, 1970-9999) before a weekday, in the singular or the plural
 *    ("2026 Thu").
 *
 *    An ordinal ("1st", "5th") is a day: it is in no run, and what may
 *    follow it is said by digit_run_is_date(): "Oct 1st 2026 3 pm" is a
 *    date, "Oct 1st 2", "5th 2" and "5th 2026" are not. A run after a day
 *    and a month name is checked even alone ("1 Oct 5" was 2005-10-01),
 *    and a clock time between them does not change that ("Oct 1 10:00 5").
 *
 *  "1700000000 +0000" (git's raw date, a sign inside) and "01.10.2026"
 *  are not of these shapes, and stay dates; nor are epoch seconds (9
 *  digits or more, no leading zero) alone with a comment, "1761000000
 *  (UTC)", refused for a while. Without a comment they are a number with
 *  a blank or a mark about it, and refused as " 1761000000" is
 *  (is_number_shaped_text()): ", 1761000000", "_1761000000".
 ***************************************************************************/
PRIVATE BOOL digits_are_no_date(const char *s, const char **why)
{
    static const char *why_comma = "a comma between digits, not a date";
    static const char *why_groups = "numbers separated by blanks or commas, not a date";

    digit_run_t run = {0};
    run_place_t next_place = RUN_AFTER_NOTHING; // the place of a run that starts now
    BOOL prev_in_run = FALSE;   // the word before is the last of the run
    BOOL date_said = FALSE;     // a month, a day or a year came before
    BOOL after_at = FALSE;      // the word before is "at" (or "at the")
    const char *p = s;
    for(;;) {
        size_t len;
        const char *word = next_word_of_text(s, p, &len);
        BOOL word_after_at = after_at;
        after_at = FALSE;
        const char *count_end = NULL;   // a count: where it ends, past its word
        BOOL count_am_pm = FALSE;
        BOOL digits = FALSE;
        BOOL ordinal = FALSE;
        if(word) {
            size_t d = leading_digits(word, len);
            if(d == len) {
                BOOL year = digits_are_a_year(word, len);
                size_t next_len;
                const char *next = next_word_of_text(s, word + len, &next_len);
                if(next && word_makes_a_count(next, next_len,
                        !date_said && !year, !year, &count_am_pm)) {
                    count_end = next + next_len;
                } else if(next && len == 2 && word[0] == '1' && word[1] == '2' &&
                        (word_after_at || !date_said) &&
                        word_is_noon_or_midnight(next, next_len)) {
                    count_end = next + next_len;    // "12 noon", "Oct 1 at 12 noon": noon's hour
                } else {
                    digits = TRUE;
                }
            } else if(word_is_ordinal(word, len)) {
                ordinal = TRUE;
            }
        }

        if(word && word - s >= 2 && word[-1] == ',' &&
                isdigit((unsigned char)word[-2]) && isdigit((unsigned char)word[0])) {
            /*
             *  A comma between two digits that parts two words
             */
            if((count_end && count_am_pm) || word_is_clock_time(word, len)) {
                BOOL closes_date = prev_in_run?
                    digit_run_is_date(&run) : digits_close_a_date(s, word - 1);
                if(!closes_date) {
                    *why = why_comma;
                    return TRUE;
                }
            } else if(!(digits && (len == 4 || len == 2) && prev_in_run &&
                    run.count == 1 && run.place == RUN_AFTER_MONTH && run.lens[0] <= 2)) {
                *why = why_comma;
                return TRUE;
            }
        }

        if(digits) {
            if(run.count == 0) {
                run.place = next_place;
            }
            if(run.count < 3) {
                run.lens[run.count] = len;
            }
            run.count++;
            prev_in_run = TRUE;
            date_said = TRUE;
            p = word + len;
            continue;
        }
        prev_in_run = FALSE;
        if(word && !count_end && word_is_passed_over(word, len)) {
            if((len == 2 && strncasecmp(word, "at", 2) == 0) ||
                    (word_after_at && len == 3 && strncasecmp(word, "the", 3) == 0)) {
                after_at = TRUE;
            }
            p = word + len;
            continue;
        }

        /*
         *  The run ends here
         */
        if(run.count > 0 && (count_end || run.count >= 2 ||
                run.place == RUN_AFTER_DAY_MONTH || run.place == RUN_AFTER_DAY) &&
                !digit_run_is_date(&run)) {
            *why = why_groups;
            return TRUE;
        }
        digit_run_t ended = run;
        memset(&run, 0, sizeof(run));
        if(!word) {
            break;
        }

        /*
         *  Where a run that starts after this word stands
         */
        if(count_end) {
            next_place = RUN_AFTER_NOTHING;
        } else if(word_is_month_name(word, len)) {
            if(ended.count == 0) {
                next_place = (next_place == RUN_AFTER_DAY || next_place == RUN_AFTER_DAY_MONTH)?
                    RUN_AFTER_DAY_MONTH : RUN_AFTER_MONTH;
            } else {
                next_place = (ended.count == 1 && ended.lens[0] <= 2 &&
                    ended.place == RUN_AFTER_NOTHING)? RUN_AFTER_DAY_MONTH : RUN_AFTER_MONTH;
            }
            date_said = TRUE;
        } else if(ordinal) {
            next_place = (ended.count == 0 && next_place == RUN_AFTER_MONTH)?
                RUN_AFTER_DAY_MONTH : RUN_AFTER_DAY;
            date_said = TRUE;
        } else if(word_is_clock_time(word, len)) {
            if(ended.count > 0) {
                next_place = (ended.count == 1 && ended.place == RUN_AFTER_MONTH)?
                    RUN_AFTER_DAY_MONTH : RUN_AFTER_NOTHING;
            }
        } else {
            next_place = RUN_AFTER_NOTHING;
            if(isdigit((unsigned char)word[0])) {
                date_said = TRUE;   // "2026-10-01"
            }
        }
        p = count_end? count_end : word + len;
    }

    /*
     *  Every word digits (the first may carry a sign): numbers, unless day
     *  month year, or epoch seconds alone with a comment
     */
    p = s;
    int words = 0;
    BOOL signed_first = FALSE;
    BOOL zero_first = FALSE;
    size_t lens[3] = {0};
    for(;;) {
        size_t len;
        const char *word = next_word_of_text(s, p, &len);
        if(!word) {
            break;
        }
        p = word + len;
        if(words == 0 && len > 1 && (*word == '+' || *word == '-')) {
            signed_first = TRUE;
            word++;
            len--;
        }
        if(leading_digits(word, len) != len) {
            return FALSE;
        }
        if(words == 0 && *word == '0') {
            zero_first = TRUE;
        }
        if(words < 3) {
            lens[words] = len;
        }
        words++;
    }
    if(words == 1 && !signed_first && !zero_first && lens[0] >= DATE_EPOCH_DIGITS &&
            text_has_comment(s)) {
        return FALSE;   // "1761000000 (UTC)", "(EST) 1761000000"
    }
    if(words > 0 && !(!signed_first && words == 3 &&
            lens[0] <= 2 && lens[1] <= 2 && lens[2] == 4)) {
        *why = why_groups;
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  The time a text says, as a text time bound and a text tkey read it
 *  (see the header). Up to 7.29.3 a bound with no 'T' was cut by
 *  strtoll() (" 5" was 5, "10.5" 10, "2026-10-01 00:00:00" 2026) and a
 *  tkey read by approxidate() (a text that is no date was NOW, "5" the
 *  5th of this month). Unreleased development versions after it read
 *  every text that is not -?[0-9]+ as a date: " 5" was the 5th, "10.5"
 *  May 10, in silence. Then a word more
 *  kept a misreading ("1,5 days ago", "5 5 ago", "2026 10 01 10:00"), and
 *  "01 10 2026", a date read right, was refused. Then an hour
 *  with am/pm after a date ("Oct 1 2026 3 pm"), the decimal comma of the
 *  seconds ("10:00:00,500"), a comma before a clock time and a two-digit
 *  year after a month name ("Oct 1 26") were refused, and a day and a
 *  year after any word were a date ("yesterday 1 2026").
 ***************************************************************************/
PUBLIC int tranger2_time_of_text(
    const char *text,
    BOOL in_ms,
    BOOL end_of_second,
    json_int_t *value,
    const char **why
)
{
    const char *why_ = NULL;
    int ret = 0;
    *value = 0;

    if(!text || !*text) {
        ret = 0;    // no time: no bound, no tkey value
    } else if(is_json_integer_text(text)) {
        /*
         *  Before the limit of length: an integer of any length is past
         *  what a time holds, and says so (a development version answered
         *  "longer than 256 bytes" from 257 digits on, and -1, which its
         *  callers take for a text that is no date). Its shape is checked
         *  in one pass that stops at the first byte that is no digit.
         */
        errno = 0;
        long long v = strtoll(text, NULL, 10);
        if(errno == ERANGE) {
            why_ = "an integer past what a time holds";
            ret = -2;
        } else {
            *value = (json_int_t)v;
        }
    } else if(strnlen(text, TIME_TEXT_MAX + 1) > TIME_TEXT_MAX) {
        why_ = TIME_TEXT_TOO_LONG;
        ret = -1;
    } else if(is_number_shaped_text(text)) {
        why_ = "a number that is not the text of a JSON integer";
        ret = -1;
    } else if(digits_are_no_date(text, &why_)) {
        ret = -1;
    } else {
        int not_a_date = 0;
        timestamp_t timestamp = approxidate_careful(text, &not_a_date);
        if(not_a_date) {
            why_ = "a text that is no date";
            ret = -1;
        } else if(timestamp > (timestamp_t)(in_ms? (INT64_MAX - 999)/1000 : INT64_MAX)) {
            why_ = "a date past what a time holds";
            ret = -2;
        } else {
            *value = (json_int_t)timestamp;
            if(in_ms) {
                *value = *value*1000 + (end_of_second? 999 : 0);
            }
        }
    }
    if(why) {
        *why = why_;
    }
    return ret;
}

/***************************************************************************
 *  The time a json string says, judged WHOLE: a string with a NUL inside
 *  (json_stringn(), or "\u0000" in a json loaded with JSON_ALLOW_NUL) is
 *  refused. json_string_value() stops at the NUL, so "5\u0000junk" was the
 *  tkey 5 and "2026-10-01T00:00:00Z\u0000garbage" that date.
 ***************************************************************************/
PUBLIC int tranger2_time_of_json_text(
    json_t *jn_text,
    BOOL in_ms,
    BOOL end_of_second,
    json_int_t *value,
    const char **why
)
{
    *value = 0;
    if(!json_is_string(jn_text)) {
        if(why) {
            *why = "a time that is no text";
        }
        return -1;
    }
    const char *text = json_string_value(jn_text);
    if(json_string_length(jn_text) != strlen(text)) {
        if(why) {
            *why = "a text with a NUL in it";
        }
        return -1;
    }
    return tranger2_time_of_text(text, in_ms, end_of_second, value, why);
}

/***************************************************************************
 *  The time bounds of a match_cond given as TEXT (from_t, to_t, from_tm,
 *  to_tm), read once, at the open, by tranger2_time_of_json_text(), and
 *  written back as integers in the unit of their axis: "" is no bound
 *  (0), the text of a JSON integer that integer (a negative one is
 *  relative, resolved by get_segments()), a text written as another
 *  number (" 5", "007", "10.5", "1,5") or with a NUL inside refused, any
 *  other a date taken to milliseconds on an axis in ms (t on sf_t_ms, tm on sf_tm_ms; an end
 *  bound takes its whole second). What is refused logs a WARNING: it
 *  comes from a peer or a user. Up to 7.29.3 get_segments() read a text
 *  with a 'T' with approxidate(), NOW for one it could not read, and any
 *  other with strtoll(): "garbage" was 0, no bound, and
 *  "2000-01-02 00:00:00 +0000" the time 2000. A feed (rt_mem, rt_disk)
 *  did not read a text bound at all. Return -1 refused, 0 read.
 ***************************************************************************/
PRIVATE int read_time_bounds_of_match_cond(
    hgobj gobj,
    json_t *topic,
    json_t *match_cond  // NOT owned but can be modified
)
{
    static const struct {
        const char *name;
        system_flag2_t ms_flag;
        BOOL is_end;
    } bounds[] = {
        {"from_t",  sf_t_ms,    FALSE},
        {"to_t",    sf_t_ms,    TRUE},
        {"from_tm", sf_tm_ms,   FALSE},
        {"to_tm",   sf_tm_ms,   TRUE},
    };
    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));

    for(size_t i = 0; i < sizeof(bounds)/sizeof(bounds[0]); i++) {
        json_t *jn_bound = json_object_get(match_cond, bounds[i].name);
        if(!json_is_string(jn_bound)) {
            continue;
        }
        const char *text = json_string_value(jn_bound);
        json_int_t value = 0;
        const char *why = NULL;
        if(tranger2_time_of_json_text(
            jn_bound,
            (system_flag & bounds[i].ms_flag)? TRUE : FALSE,
            bounds[i].is_end,
            &value,
            &why
        ) < 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "match_cond refused: a time bound is no date",
                "why",          "%s", why,
                "topic_name",   "%s", tranger2_topic_name(topic),
                "bound",        "%s", bounds[i].name,
                "value",        "%.*s", utf8_prefix_len(text, 64), text,
                NULL
            );
            return -1;
        }
        json_object_set_new(match_cond, bounds[i].name, json_integer(value));
    }
    return 0;
}

/***************************************************************************
 *  Return a list of segments that match conditions. The time bounds given
 *  as text were read at the open (read_time_bounds_of_match_cond()).
 ***************************************************************************/
PRIVATE json_t *get_segments(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *match_cond, // NOT owned but can be modified
    BOOL *prealtime
)
{
    BOOL backward = json_boolean_value(json_object_get(match_cond, "backward"));
    BOOL realtime = FALSE;
    *prealtime = realtime;

    json_t *jn_segments = json_array();

    /*-------------------------------------*
     *      Recover cache data
     *-------------------------------------*/
    json_t *cache_files = get_cache_files(topic, key);
    if(!cache_files) {
        /*
         *  Key not exits
         */
        return jn_segments;
    }

    json_t *cache_total = get_cache_total(topic, key);
    if(!cache_total) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no cache",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
        return jn_segments;
    }
    if(json_object_size(cache_total) == 0) {
        /*
         *  A key with no row counted yet: on a follower, a new key whose
         *  first records are being read (find_cache_cell() creates its
         *  cache). Up to 7.31.29 a list or an iterator opened on it then
         *  logged four errors.
         */
        return jn_segments;
    }

    json_int_t total_from_t = kw_get_int(gobj, cache_total, "fr_t", 0, KW_REQUIRED);
    json_int_t total_to_t = kw_get_int(gobj, cache_total, "to_t", 0, KW_REQUIRED);
    json_int_t total_to_tm = kw_get_int(gobj, cache_total, "to_tm", 0, KW_REQUIRED);
    json_int_t total_rows = kw_get_int(gobj, cache_total, "rows", 0, KW_REQUIRED);
    json_int_t purged = json_integer_value(json_object_get(cache_total, "purged"));

    if(total_rows == 0) {
        // NO rows
        return jn_segments;
    }

    /*-------------------------------------*
     *      Check range rows in totals
     *-------------------------------------*/
    json_int_t from_rowid = 0;
    json_t *jn_from_rowid = json_object_get(match_cond, "from_rowid");
    if(json_is_string(jn_from_rowid)) {
        from_rowid = kw_get_int(gobj, match_cond, "from_rowid", 0, KW_WILD_NUMBER);
        json_object_set_new(match_cond, "from_rowid", json_integer(from_rowid));
    } else {
        from_rowid = json_integer_value(json_object_get(match_cond, "from_rowid"));
    }

    json_int_t to_rowid = 0;
    json_t *jn_to_rowid = json_object_get(match_cond, "to_rowid");
    if(json_is_string(jn_to_rowid)) {
        to_rowid = kw_get_int(gobj, match_cond, "to_rowid", 0, KW_WILD_NUMBER);
        json_object_set_new(match_cond, "to_rowid", json_integer(to_rowid));
    } else {
        to_rowid = json_integer_value(json_object_get(match_cond, "to_rowid"));
    }

    if(to_rowid == 0) {
        realtime = TRUE;
    }
    BOOL from_rowid_relative = (from_rowid < 0);
    BOOL to_rowid_relative = (to_rowid < 0);
    if(!resolve_from_rowid(from_rowid, purged, total_rows, &from_rowid) ||
            !resolve_to_rowid(to_rowid, purged, total_rows, &to_rowid)) {
        return jn_segments;
    }

    /*
     *  A negative rowid bound is counted from the key's end AT THE OPEN, and
     *  written back resolved, as a negative from_t is: the segments are taken
     *  again after a purge (retake_segments_after_purge) while a filtered
     *  iterator keeps its index. Resolved again against an end that grew
     *  since the open, the bound left the indexed rows out of every segment,
     *  and each page logged "indexed rowid without segment" (7.27.5)
     */
    if(from_rowid_relative) {
        json_object_set_new(match_cond, "from_rowid", json_integer(from_rowid));
    }
    if(to_rowid_relative) {
        json_object_set_new(match_cond, "to_rowid", json_integer(to_rowid));
    }

    if(to_rowid < from_rowid) {
        // Bad range
        return jn_segments;
    }

    /*-------------------------------------*
     *      Check range t in totals
     *-------------------------------------*/
    json_int_t from_t = json_integer_value(json_object_get(match_cond, "from_t"));   // read at the open

    /*
     *  A negative bound is relative to the key's last record (before v7, to
     *  the TOPIC's last record, of any key: tr2migrate/30_timeranger.c; a
     *  v7 topic is read per key): `from_t = -N` takes the records after
     *  its t - N (that bound excluded), `to_t = -N` the ones up to its
     *  t - N; the same for tm against its tm. Resolved here, once, and
     *  written back: the matcher compares absolute values. Up to 7.25.22 it
     *  got the negative raw and matched no row -- a db_history started
     *  with from_t=-86400 never read what had come while it was stopped
     */
    if(from_t < 0) {
        from_t = total_to_t + from_t + 1;
        if(from_t < total_from_t) {
            from_t = total_from_t;
        }
        json_object_set_new(match_cond, "from_t", json_integer(from_t));
    }

    // WARNING adjust
    if(from_t == 0) {
        from_t = total_from_t;
    } else {
        if(from_t > total_to_t) {
            // not exist
            return jn_segments;
        } else if(from_t < total_from_t) {
            // out of range, begin at start
            from_t = total_from_t;
        }
    }

    json_int_t to_t = json_integer_value(json_object_get(match_cond, "to_t"));

    if(to_t < 0) {
        json_int_t resolved = total_to_t + to_t;
        if(resolved > 0) {      // else before every row: left negative, the matcher takes none
            to_t = resolved;
            json_object_set_new(match_cond, "to_t", json_integer(to_t));
        }
    }

    // WARNING adjust
    if(to_t == 0) {
        to_t = total_to_t;
    } else {
        if(realtime) {
            realtime = FALSE;
        }
        if(to_t > total_to_t) {
            // out of range, begin at the end
            to_t = total_to_t;
        } else if(to_t < total_from_t) {
            // not exist
            return jn_segments;
        }
    }

    /*-------------------------------------*
     *      Check range tm in totals
     *-------------------------------------*/
    json_int_t from_tm = json_integer_value(json_object_get(match_cond, "from_tm"));

    json_int_t last_tm = -1;    // the tm of the key's last record, read once if asked
    if(from_tm < 0) {   // relative to the key's last record (see from_t above)
        last_tm = key_last_record_tm(gobj, tranger, topic, key);
        if(last_tm < 0) {
            last_tm = total_to_tm;  // Error already logged; the highest tm the cache knows
        }
        from_tm = last_tm + from_tm + 1;
        if(from_tm < 0) {
            from_tm = 0;    // before every tm: no bound (not the cache's lowest tm, approximate after a load)
        }
        json_object_set_new(match_cond, "from_tm", json_integer(from_tm));
    }

    /*
     *  A tm condition leaves no file out: `tm` is the producer's time,
     *  nothing orders it, and a file's tm range is its first and last rows
     *  unless the file was read whole. The rows are filtered, one by one
     *  (tranger2_match_metadata()). Up to 7.25.22 the files written since
     *  7.25.5 were marked when their tm went back (`<file>.tm_unordered`)
     *  and their ranges trusted; the markers are gone, and ignored.
     */

    json_int_t to_tm = json_integer_value(json_object_get(match_cond, "to_tm"));

    if(to_tm < 0) {
        if(last_tm < 0) {
            last_tm = key_last_record_tm(gobj, tranger, topic, key);
            if(last_tm < 0) {
                last_tm = total_to_tm;  // Error already logged; the highest tm the cache knows
            }
        }
        json_int_t resolved = last_tm + to_tm;
        if(resolved > 0) {
            to_tm = resolved;
            json_object_set_new(match_cond, "to_tm", json_integer(to_tm));
        }
    }

    if(to_tm != 0) {
        realtime = FALSE;   // a bound in the past: no realtime
    }

    *prealtime = realtime;

    /*------------------------------------------*
     *  Search the first file in cache files
     *  to begin the loop
     *  MATCHING RANGE
     *------------------------------------------*/
    if(!backward) {
        int idx; json_t *cache_file;
        json_int_t partial_rows2 = purged + 1;

        json_array_foreach(cache_files, idx, cache_file) {
            json_int_t rows2 = kw_get_int(gobj, cache_file, "rows", 0, KW_REQUIRED);
            json_int_t rangeStart = partial_rows2; // first row of this segment
            json_int_t rangeEnd = partial_rows2 + rows2 - 1; // last row of this segment
            // If the current range starts after the input range ends, stop further checks
            if (rangeStart > to_rowid) {
                break;
            }

            json_int_t rangeT_start = kw_get_int(gobj, cache_file, "fr_t", 0, KW_REQUIRED);
            json_int_t rangeT_end = kw_get_int(gobj, cache_file, "to_t", 0, KW_REQUIRED);
            if(rangeT_start > to_t) {
                break;
            }

            // Print only the valid ranges
            if (rangeStart <= to_rowid && rangeEnd >= from_rowid &&
                rangeT_start <= to_t && rangeT_end >= from_t
            ) {
                json_t *jn_segment = json_deep_copy(cache_file);
                json_object_set_new(jn_segment, "first_row", json_integer(rangeStart));
                json_object_set_new(jn_segment, "last_row", json_integer(rangeEnd));
                json_object_set_new(jn_segment, "key", json_string(key));
                json_array_append_new(jn_segments, jn_segment);
            }

            partial_rows2 += rows2;
        }
    } else {
        int idx; json_t *cache_file;
        json_int_t partial_rows2 = purged + total_rows;

        json_array_backward(cache_files, idx, cache_file) {
            json_int_t rows2 = kw_get_int(gobj, cache_file, "rows", 0, KW_REQUIRED);
            json_int_t rangeStart = partial_rows2 - rows2 + 1; // first row of this segment
            json_int_t rangeEnd = partial_rows2;  // last row of this segment
            // If the current range ends before the input range starts, stop further checks
            if (rangeEnd < from_rowid) {
                break;
            }

            json_int_t rangeT_start = kw_get_int(gobj, cache_file, "fr_t", 0, KW_REQUIRED);
            json_int_t rangeT_end = kw_get_int(gobj, cache_file, "to_t", 0, KW_REQUIRED);
            if (rangeT_end < from_t) {
                break;
            }

            // Print only the valid ranges
            if (rangeStart <= to_rowid && rangeEnd >= from_rowid &&
                rangeT_start <= to_t && rangeT_end >= from_t
            ) {

                json_t *jn_segment = json_deep_copy(cache_file);
                json_object_set_new(jn_segment, "first_row", json_integer(rangeStart));
                json_object_set_new(jn_segment, "last_row", json_integer(rangeEnd));
                json_object_set_new(jn_segment, "key", json_string(key));
                json_array_insert_new(jn_segments, 0, jn_segment);
            }
            partial_rows2 -= rows2;
        }
    }

    return jn_segments;
}

/***************************************************************************
 *  Are the rows of a segment in __t__ order? Not when the master marked
 *  its md2 file `unordered` (a late record); the flag travels in the
 *  segment, a deep copy of the cache cell.
 ***************************************************************************/
PRIVATE BOOL segment_t_ordered(json_t *segment)
{
    return json_is_true(json_object_get(segment, "unordered"))? FALSE: TRUE;
}

/***************************************************************************
 *  Used by tranger2_iterator_get_page() where rowid/limit is set
 *      as from_rowid/to_rowid in a self create match_cond
 *  and by tranger2_open_iterator()
 *
 *  `end` tells the scan that no later row (in the scan's direction) can
 *  match, so it may stop. That is only true of a field whose rows are in
 *  order:
 *      - rowid: always.
 *      - __t__: only in a segment whose md2 file is not marked `unordered`
 *        (`t_ordered`). A late record sits AFTER rows with a higher t, and
 *        a scan that stopped at the first row past the range lost it, in
 *        both directions. The files are cut by t, so the end of the segment
 *        is the end of the scan.
 *  Never __tm__: it is the time the record was CREATED, written by the
 *  producer, and nothing orders it; a tm condition skips a row and ends
 *  nothing. (Up to 7.25.22 a file known to be in tm order ended its scan
 *  at the first row past the tm range.)
 ***************************************************************************/
PRIVATE BOOL tranger2_match_metadata(
    const match_cond_t *mc,
    json_int_t purged,      // the key's base (get_topic_key_purged)
    json_int_t total_rows,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    BOOL t_ordered,
    BOOL *end
)
{
    BOOL backward = mc->backward;
    *end = FALSE;

    /*--------------------------*
     *      Rowid
     *--------------------------*/
    json_int_t from_rowid;
    json_int_t to_rowid;
    if(!resolve_from_rowid(mc->from_rowid, purged, total_rows, &from_rowid) ||
            !resolve_to_rowid(mc->to_rowid, purged, total_rows, &to_rowid)) {
        *end = TRUE;
        return FALSE;
    }

    if(from_rowid != 0) {
        if(rowid < from_rowid) {
            if(backward) {
                *end = TRUE;
            }
            return FALSE;
        }
    }

    if(to_rowid != 0) {
        if(rowid > to_rowid) {
            if(!backward) {
                *end = TRUE;
            }
            return FALSE;
        }
    }

    /*--------------------------*
     *      t
     *--------------------------*/
    json_int_t from_t = mc->from_t;
    json_int_t to_t = mc->to_t;

    /*
     *  A negative bound is relative to the key's last record, and
     *  get_segments() writes it back resolved. One still negative here was
     *  given for a key with no record yet: relative to nothing, a negative
     *  `from` bounds nothing and a negative `to` excludes every row (the
     *  pre-v7 meaning, with a last t of 0). Up to 7.25.22 a negative bound
     *  reached this comparison raw, against an unsigned __t__ (~1.8e19),
     *  and no row matched, silently
     */
    if(from_t > 0) {
        if(md_record_ex->__t__ < (uint64_t)from_t) {
            if(backward && t_ordered) {
                *end = TRUE;
            }
            return FALSE;
        }
    }

    if(to_t > 0) {
        if(md_record_ex->__t__ > (uint64_t)to_t) {
            if(!backward && t_ordered) {
                *end = TRUE;
            }
            return FALSE;
        }
    } else if(to_t < 0) {
        return FALSE;   // relative to a key with no record: before every row
    }

    /*--------------------------*
     *      tm
     *--------------------------*/
    json_int_t from_tm = mc->from_tm;
    json_int_t to_tm = mc->to_tm;

    if(from_tm > 0) {   // negative: see the t bounds above
        if(md_record_ex->__tm__ < (uint64_t)from_tm) {
            return FALSE;
        }
    }

    if(to_tm > 0) {
        if(md_record_ex->__tm__ > (uint64_t)to_tm) {
            return FALSE;
        }
    } else if(to_tm < 0) {
        return FALSE;
    }

    /*--------------------------*
     *  user_flag
     *  not_user_flag
     *  user_flag_mask_set
     *  user_flag_mask_notset
     *--------------------------*/
    uint16_t user_flag = mc->user_flag;
    if(user_flag) {
        if((md_record_ex->user_flag != user_flag)) {
            return FALSE;
        }
    }

    uint16_t not_user_flag = mc->not_user_flag;
    if(not_user_flag) {
        if(md_record_ex->user_flag == not_user_flag) {
            return FALSE;
        }
    }

    uint16_t user_flag_mask_set = mc->user_flag_mask_set;
    if(user_flag_mask_set) {
        if((md_record_ex->user_flag & user_flag_mask_set) != user_flag_mask_set) {
            return FALSE;
        }
    }

    uint16_t user_flag_mask_notset = mc->user_flag_mask_notset;
    if(user_flag_mask_notset) {
        if((md_record_ex->user_flag | ~user_flag_mask_notset) != ~user_flag_mask_notset) {
            return FALSE;
        }
    }

    return TRUE;
}

/***************************************************************************
 *  A match_cond parsed for one scan (see match_cond_t). Read it again for
 *  the next scan: get_segments() may have written a bound back since
 ***************************************************************************/
PRIVATE void parse_match_cond(json_t *match_cond, match_cond_t *mc)
{
    mc->backward = json_boolean_value(json_object_get(match_cond, "backward"));
    mc->from_rowid = json_integer_value(json_object_get(match_cond, "from_rowid"));
    mc->to_rowid = json_integer_value(json_object_get(match_cond, "to_rowid"));
    mc->from_t = json_integer_value(json_object_get(match_cond, "from_t"));
    mc->to_t = json_integer_value(json_object_get(match_cond, "to_t"));
    mc->from_tm = json_integer_value(json_object_get(match_cond, "from_tm"));
    mc->to_tm = json_integer_value(json_object_get(match_cond, "to_tm"));
    mc->user_flag = (uint16_t)json_integer_value(json_object_get(match_cond, "user_flag"));
    mc->not_user_flag = (uint16_t)json_integer_value(json_object_get(match_cond, "not_user_flag"));
    mc->user_flag_mask_set = (uint16_t)json_integer_value(
        json_object_get(match_cond, "user_flag_mask_set")
    );
    mc->user_flag_mask_notset = (uint16_t)json_integer_value(
        json_object_get(match_cond, "user_flag_mask_notset")
    );
}

/***************************************************************************
 *  The view of `segment` (see seg_view_t), read only when it changes
 ***************************************************************************/
PRIVATE void seg_view_of(seg_view_t *sv, json_t *segment)
{
    if(sv->segment == segment) {
        return;
    }
    sv->segment = segment;
    sv->first_row = json_integer_value(json_object_get(segment, "first_row"));
    sv->last_row = json_integer_value(json_object_get(segment, "last_row"));
    sv->file_id = json_string_value(json_object_get(segment, "id"));
    sv->t_ordered = segment_t_ordered(segment);
}

/***************************************************************************
 *  Here searching only by rowid between segments previously matched
 *  by all others like t, tm
 *  Used by tranger2_iterator_get_page() where rowid/limit is set
 *      as from_rowid/to_rowid in a self created match_cond
 *  and by tranger2_open_iterator()
 *  In this point all segments are matched, this function is only
 *  to search the first segment to begin.
 *
 *  The segments can have holes (a file left out by t): a rowid bound that
 *  falls in one begins at the first row of the next segment in the scan's
 *  direction, never at a row the segment does not hold. A tm bound picks
 *  no segment: a file's tm range is not trusted (see get_segments).
 ***************************************************************************/
PRIVATE json_int_t first_segment_row(
    json_t *segments,
    json_t *cache_total,
    json_t *match_cond,  // not owned
    json_int_t *prowid
)
{
    BOOL backward = json_boolean_value(json_object_get(match_cond, "backward"));

//    json_int_t total_from_t = json_integer_value(json_object_get(cache_total, "fr_t"));
//    json_int_t total_to_t = json_integer_value(json_object_get(cache_total, "to_t"));
//    json_int_t total_from_tm = json_integer_value(json_object_get(cache_total, "fr_tm"));
//    json_int_t total_to_tm = json_integer_value(json_object_get(cache_total, "to_tm"));
    json_int_t total_rows = json_integer_value(json_object_get(cache_total, "rows"));
    json_int_t purged = json_integer_value(json_object_get(cache_total, "purged"));

    *prowid = -1;
    size_t segments_size = json_array_size(segments);
    if(segments_size == 0) {
        // Here silence, avoid multiple logs, only logs in first/last
        return -1;
    }

    json_int_t rowid;
    int idx; json_t *segment;
    if(!backward) {
        json_int_t from_rowid;
        if(!resolve_from_rowid(
                json_integer_value(json_object_get(match_cond, "from_rowid")),
                purged, total_rows, &from_rowid)) {
            return -1;  // not exist
        }
        json_int_t from_t = json_integer_value(json_object_get(match_cond, "from_t"));

        json_array_foreach(segments, idx, segment) {
            json_int_t seg_first_rowid = json_integer_value(json_object_get(segment, "first_row"));
            json_int_t seg_last_rowid = json_integer_value(json_object_get(segment, "last_row"));

            json_int_t seg_last_t = json_integer_value(json_object_get(segment, "to_t"));

            rowid = from_rowid;

            do {
                if(rowid > seg_last_rowid) {
                    // no match, break and continue
                    break;
                }

                if(from_t != 0) {
                    if(from_t > seg_last_t) {
                        // no match, break and continue
                        break;
                    }
                }

                // Match
                if(rowid < seg_first_rowid) {
                    rowid = seg_first_rowid;    // the bound fell in a hole
                }
                *prowid = rowid;
                return idx;
            } while(0);
        }

    } else {
        json_int_t to_rowid;
        if(!resolve_to_rowid(
                json_integer_value(json_object_get(match_cond, "to_rowid")),
                purged, total_rows, &to_rowid)) {
            return -1;  // not exist
        }
        json_int_t to_t = json_integer_value(json_object_get(match_cond, "to_t"));

        json_array_backward(segments, idx, segment) {
            json_int_t seg_first_rowid = json_integer_value(json_object_get(segment, "first_row"));
            json_int_t seg_last_rowid = json_integer_value(json_object_get(segment, "last_row"));

            json_int_t seg_first_t = json_integer_value(json_object_get(segment, "fr_t"));

            rowid = to_rowid;

            do {
                if(rowid < seg_first_rowid) {
                    // no match, break and continue
                    break;
                }

                if(to_t != 0) {
                    if(to_t < seg_first_t) {
                        break;
                    }
                }

                // Match
                if(rowid > seg_last_rowid) {
                    rowid = seg_last_rowid;     // the bound fell in a hole
                }
                *prowid = rowid;
                return idx;
            } while(0);
        }
    }

    return -1;
}

/***************************************************************************
 *  The next row of a scan, in its direction, and the segment that holds
 *  it. The segments are in rowid order but need not be CONSECUTIVE: a file
 *  left out by a tm condition is a hole (get_segments), and the scan goes
 *  on at the first row of the next segment. Only rows going BACK in the
 *  scan's direction would be a broken invariant.
 ***************************************************************************/
PRIVATE json_int_t next_segment_row(
    json_t *segments,
    BOOL backward,
    const seg_view_t *sv,   // the view of cur_segment
    json_int_t cur_segment,
    json_int_t *rowid
)
{
    hgobj gobj = 0;
    json_int_t cur_rowid = *rowid;
    *rowid = -1;

    size_t segments_size = json_array_size(segments);
    if(segments_size == 0) {
        // Here silence, avoid multiple logs, only logs in first/last
        return -1;
    }

    json_t *segment;

    if(!backward) {
        /*
         *  Increment rowid
         */
        cur_rowid++;

        /*
         *  Check if is in the same segment, if not then go to the next segment
         */
        json_int_t segment_last_row = sv->last_row;

        if(cur_rowid > segment_last_row) {
            // Go to the next segment
            cur_segment++;
            if(cur_segment >= segments_size) {
                // No more
                return -1;
            }
            segment = json_array_get(segments, cur_segment);
            json_int_t segment_first_row = json_integer_value(json_object_get(segment, "first_row"));
            if(cur_rowid > segment_first_row) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "next segment begins before the row just read",
                    "cur_rowid",    "%ld", (long)cur_rowid,
                    "segment_first","%ld", (long)segment_first_row,
                    NULL
                );
                return -1;
            }
            cur_rowid = segment_first_row;  // over a hole, if any
        }

        *rowid = cur_rowid;

    } else {
        /*
         *  Decrement rowid
         */
        cur_rowid--;
        if(cur_rowid <= 0) {
            // No more
            return -1;
        }

        /*
         *  Check if is in the same segment, if not then go to the previous segment
         */
        json_int_t segment_first_row = sv->first_row;
        if(cur_rowid < segment_first_row) {
            // Go to the previous segment
            cur_segment--;
            if(cur_segment < 0) {
                // No more
                return -1;
            }
            segment = json_array_get(segments, cur_segment);

            json_int_t segment_last_row = json_integer_value(json_object_get(segment, "last_row"));
            if(cur_rowid < segment_last_row) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "previous segment ends after the row just read",
                    "cur_rowid",    "%ld", (long)cur_rowid,
                    "segment_last", "%ld", (long)segment_last_row,
                    NULL
                );
                return -1;
            }
            cur_rowid = segment_last_row;   // over a hole, if any
        }

        *rowid = cur_rowid;
    }

    return cur_segment;
}


/*
 *
 *  TODO To review below functions, perhaps not needed
 *
 */

/***************************************************************************
 *
 ***************************************************************************/
//PRIVATE json_int_t segments_first_row(json_t *segments)
//{
//    if (json_array_size(segments) == 0) {
//        return 0;
//    }
//    json_int_t cur_segment = 0;
//    json_t *segment = json_array_get(segments, cur_segment);
//    return json_integer_value(json_object_get(segment, "first_row"));
//}

/***************************************************************************
 *
 ***************************************************************************/
//PRIVATE json_int_t segments_last_row(json_t *segments)
//{
//    if (json_array_size(segments) == 0) {
//        return 0;
//    }
//    json_int_t cur_segment = (json_int_t)json_array_size(segments) - 1;
//    json_t *segment = json_array_get(segments, cur_segment);
//    return json_integer_value(json_object_get(segment, "last_row"));
//}

/***************************************************************************
 *
 ***************************************************************************/
//PRIVATE json_int_t segments_first_t(json_t *segments)
//{
//    if (json_array_size(segments) == 0) {
//        return 0;
//    }
//
//    json_int_t cur_segment = 0;
//    json_t *segment = json_array_get(segments, cur_segment);
//    return json_integer_value(json_object_get(segment, "fr_t"));
//}

/***************************************************************************
 *
 ***************************************************************************/
//PRIVATE json_int_t segments_last_t(json_t *segments)
//{
//    if (json_array_size(segments) == 0) {
//        return 0;
//    }
//
//    json_int_t cur_segment = (json_int_t)json_array_size(segments) - 1;
//    json_t *segment = json_array_get(segments, cur_segment);
//    return json_integer_value(json_object_get(segment, "to_t"));
//}

/***************************************************************************
 *  Get first_t
 ***************************************************************************/
//PRIVATE json_int_t segments_first_tm(json_t *segments)
//{
//    if (json_array_size(segments) == 0) {
//        return 0;
//    }
//
//    json_int_t cur_segment = 0;
//    json_t *segment = json_array_get(segments, cur_segment);
//    return json_integer_value(json_object_get(segment, "fr_tm"));
//}

/***************************************************************************
 *
 ***************************************************************************/
//PRIVATE json_int_t segments_last_tm(json_t *segments)
//{
//    if (json_array_size(segments) == 0) {
//        return 0;
//    }
//
//    json_int_t cur_segment = (json_int_t)json_array_size(segments) - 1;
//    json_t *segment = json_array_get(segments, cur_segment);
//    return json_integer_value(json_object_get(segment, "to_tm"));
//}

/***************************************************************************
 *  rkey: the regex a KEYLESS list matches the topic's keys against.
 *
 *  A list opened on one `key` receives that key and nothing else. A list
 *  opened with NO key receives every key of the topic — and `rkey` is what
 *  narrows that: "every key that matches this regex".
 *
 *  The compiled pattern lives IN the list (as a pointer stored in its json,
 *  the same way its load_record_callback does), because it is consulted once
 *  per appended record, on the hot path: compiling it per record would make
 *  a filter cost more than the load it saves. PCRE2 with JIT, like the rest
 *  of the framework (gobj-c's json_replace_vars, c_tranger's list-keys).
 ***************************************************************************/
PRIVATE void *rkey_gbmem_malloc(PCRE2_SIZE size, void *data)
{
    return gbmem_malloc(size);
}

PRIVATE void rkey_gbmem_free(void *ptr, void *data)
{
    gbmem_free(ptr);
}

PRIVATE void rkey_matcher_free(rkey_matcher_t *matcher)
{
    if(!matcher) {
        return;
    }
    if(matcher->mc) {
        pcre2_match_context_free(matcher->mc);
    }
    if(matcher->md) {
        pcre2_match_data_free(matcher->md);
    }
    if(matcher->re) {
        pcre2_code_free(matcher->re);
    }
    if(matcher->general) {
        pcre2_general_context_free(matcher->general);
    }
    GBMEM_FREE(matcher)
}

/***************************************************************************
 *  The compiled rkey, its memory in gbmem (a general context), its size
 *  and the cost of each match bounded (RKEY_*). NULL, logged, when it does
 *  not compile: a WARNING, the pattern is a peer's.
 ***************************************************************************/
PRIVATE rkey_matcher_t *rkey_compile(hgobj gobj, const char *rkey, size_t compiled_max)
{
    const char *form = rkey_refused_form(rkey);
    if(form) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Bad rkey regex",
            "rkey",         "%.256s", rkey,
            "error",        "%s", form,
            NULL
        );
        gobj_log_set_last_message("Bad rkey regex '%.64s': %s is refused in an rkey", rkey, form);
        return NULL;
    }

    rkey_matcher_t *matcher = GBMEM_MALLOC(sizeof(rkey_matcher_t));
    if(!matcher) {
        return NULL;    // Error already logged
    }
    matcher->general = pcre2_general_context_create(rkey_gbmem_malloc, rkey_gbmem_free, NULL);
    pcre2_compile_context *compile_context = matcher->general?
        pcre2_compile_context_create(matcher->general) : NULL;
    if(!compile_context) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "pcre2 contexts not created",
            NULL
        );
        rkey_matcher_free(matcher);
        return NULL;
    }
    pcre2_set_max_pattern_length(compile_context, RKEY_PATTERN_MAX);
    pcre2_set_max_pattern_compiled_length(compile_context, compiled_max);
    pcre2_set_compile_extra_options(compile_context, PCRE2_EXTRA_NEVER_CALLOUT);
    pcre2_set_newline(compile_context, PCRE2_NEWLINE_LF);

    /*
     *  As bytes (PCRE2_NEVER_UTF: a pattern cannot turn UTF on, so a key
     *  that is not UTF-8 is never an error; a UTF-8 text in the pattern
     *  still matches the same bytes in the key, and `.` is a byte), with
     *  no Unicode properties (PCRE2_NEVER_UCP: a key is bytes, and under
     *  (*UCP) a \b or a caseless back-reference looks up the properties
     *  of each byte), no \C and no callout: the options PCRE2 asks for a
     *  pattern from outside. A back-reference is accepted: a repeated one
     *  is a frame, and one that fails ends its frame, so it adds to a
     *  frame one compare of the key at most. The newline is LF: with CR
     *  in it, one search skips the LF of a CRLF as a start, and the
     *  position by position judgement does not (a pattern that sets
     *  another one, (*CRLF), is refused below).
     */
    int errornumber = 0;
    PCRE2_SIZE erroroffset = 0;
    matcher->re = pcre2_compile(
        (PCRE2_SPTR)rkey, PCRE2_ZERO_TERMINATED,
        PCRE2_NEVER_UTF|PCRE2_NEVER_UCP|PCRE2_NEVER_BACKSLASH_C,
        &errornumber, &erroroffset, compile_context
    );
    pcre2_compile_context_free(compile_context);
    if(!matcher->re) {
        /*
         *  Warning, not error: the pattern is CALLER input (it reaches here
         *  straight from a remote client via c_tranger's open-list), and a
         *  malformed peer parameter is not a broken internal invariant.
         *  gobj_log_set_last_message() feeds the refusal the caller answers
         *  with (see cmd_open_list).
         */
        PCRE2_UCHAR err[256];
        pcre2_get_error_message(errornumber, err, sizeof(err));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Bad rkey regex",
            "rkey",         "%.256s", rkey,
            "offset",       "%d", (int)erroroffset,
            "error",        "%s", (char *)err,
            NULL
        );
        gobj_log_set_last_message("Bad rkey regex '%.64s' at %d: %s",
            rkey, (int)erroroffset, (char *)err
        );
        rkey_matcher_free(matcher);
        return NULL;
    }
    uint32_t newline = 0;
    pcre2_pattern_info(matcher->re, PCRE2_INFO_NEWLINE, &newline);
    if(newline != PCRE2_NEWLINE_LF) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Bad rkey regex",
            "rkey",         "%.256s", rkey,
            "error",        "%s", "a newline other than LF",
            NULL
        );
        gobj_log_set_last_message("Bad rkey regex '%.64s': a newline other than LF", rkey);
        rkey_matcher_free(matcher);
        return NULL;
    }
    pcre2_jit_compile(matcher->re, PCRE2_JIT_COMPLETE);
    uint32_t all_options = 0;
    uint32_t first_code_type = 0;
    pcre2_pattern_info(matcher->re, PCRE2_INFO_ALLOPTIONS, &all_options);
    pcre2_pattern_info(matcher->re, PCRE2_INFO_FIRSTCODETYPE, &first_code_type);
    matcher->anchored = (all_options & PCRE2_ANCHORED)? TRUE : FALSE;
    matcher->startline = (first_code_type == 2)? TRUE : FALSE;

    matcher->md = pcre2_match_data_create_from_pattern(matcher->re, matcher->general);
    matcher->mc = pcre2_match_context_create(matcher->general);
    if(!matcher->md || !matcher->mc) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "pcre2 match data or context FAILED",
            NULL
        );
        rkey_matcher_free(matcher);
        return NULL;
    }
    /*
     *  The pattern is a peer's, judged for each key of the topic at the
     *  load and at the first append of a key: its cost is bounded
     *  (rkey_judge()). Up to 7.31.29 pcre2's defaults applied (ten million
     *  frames a position), on the writer's path.
     */
    pcre2_set_match_limit(matcher->mc, RKEY_FIRST_LIMIT);
    pcre2_set_depth_limit(matcher->mc, RKEY_DEPTH_LIMIT);
    pcre2_set_heap_limit(matcher->mc, RKEY_HEAP_LIMIT_KB);
    return matcher;
}

/***************************************************************************
 *  Arm a list with its rkey (from its match_cond), or leave it unarmed.
 *
 *  Returns 0 when the list is usable: no rkey, or an rkey that COMPILED.
 *  A malformed rkey returns -1 and the caller must refuse to open the list:
 *  degrading it to "every key" would hand the client records it explicitly
 *  asked not to receive, which is worse than failing.
 ***************************************************************************/
PRIVATE int rkey_arm(hgobj gobj, json_t *list, const char *key, json_t *match_cond)
{
    const char *rkey = kw_get_str(gobj, match_cond, "rkey", "", 0);
    if(!empty_string(key) || empty_string(rkey)) {
        return 0;   // a keyed list ignores rkey; no rkey is "every key"
    }

    /*
     *  The cap of the compiled code is the caller's, up to
     *  RKEY_COMPILED_MAX: C_TRANGER puts 1 KB in the match_cond of a
     *  peer's list (rkey_compiled_max), so a peer's key costs 2.6 ms, and
     *  9 ms the first key of a new list (worst measured), and a local
     *  caller (tr2list, tr2keys, a yuno's own code) keeps 64 KB (146 ms)
     */
    json_int_t compiled_max = kw_get_int(
        gobj, match_cond, "rkey_compiled_max", RKEY_COMPILED_MAX, KW_WILD_NUMBER
    );
    if(compiled_max <= 0 || compiled_max > RKEY_COMPILED_MAX) {
        compiled_max = RKEY_COMPILED_MAX;
    }
    rkey_matcher_t *matcher = rkey_compile(gobj, rkey, (size_t)compiled_max);
    if(!matcher) {
        return -1;      // Error already logged
    }
    matcher->verdicts = json_object();
    json_object_set_new(list, "rkey_matcher", json_integer((json_int_t)(uintptr_t)matcher));
    json_object_set_new(list, "rkey_verdicts", matcher->verdicts);
    return 0;
}

PRIVATE void rkey_disarm(json_t *list)
{
    rkey_matcher_t *matcher = (rkey_matcher_t *)(uintptr_t)json_integer_value(
        json_object_get(list, "rkey_matcher")
    );
    if(matcher) {
        rkey_matcher_free(matcher);
        json_object_del(list, "rkey_matcher");
    }
    json_object_del(list, "rkey_verdicts");
}

/***************************************************************************
 *  A key the rkey could not judge: a limit of one match, its time, what
 *  else the peer's pattern caused, or an error of pcre2 (no memory, its
 *  own). The key is not given to the list, and is NAMED in it
 *  (`rkey_unjudged_keys`, once each: its verdict is kept), with one WARNING
 *  per list for what the pattern caused and one ERROR for the errors.
 ***************************************************************************/
PRIVATE void rkey_unjudged(json_t *list, const char *key, int ret)
{
    json_t *unjudged = json_object_get(list, "rkey_unjudged_keys");
    if(!unjudged) {
        unjudged = json_array();
        json_object_set_new(list, "rkey_unjudged_keys", unjudged);
    }
    json_array_append_new(unjudged, json_string(key));

    BOOL limit = rkey_peer_caused(ret);
    const char *said = limit? "rkey_limit_said" : "rkey_error_said";
    if(json_object_get(list, said)) {
        return;
    }
    json_object_set_new(list, said, json_true());

    PCRE2_UCHAR err[256];
    if(ret == RKEY_OUT_OF_TIME) {
        snprintf((char *)err, sizeof(err), "the time of one key (RKEY_KEY_BUDGET_US)");
    } else {
        pcre2_get_error_message(ret, err, sizeof(err));
    }
    json_t *match_cond = json_object_get(list, "match_cond");
    if(limit) {
        gobj_log_warning(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "rkey regex too costly for a key, the key is not given to the list",
            "topic_name",   "%s", kw_get_str(0, list, "topic_name", "", 0),
            "list_id",      "%s", kw_get_str(0, list, "id", "", 0),
            "creator",      "%s", kw_get_str(0, list, "creator", "", 0),
            "rkey",         "%.256s", kw_get_str(0, match_cond, "rkey", "", 0),
            "key",          "%.256s", key,
            "error",        "%s", (char *)err,
            NULL
        );
    } else {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "pcre2_match() FAILED, the key is not given to the list",
            "topic_name",   "%s", kw_get_str(0, list, "topic_name", "", 0),
            "list_id",      "%s", kw_get_str(0, list, "id", "", 0),
            "creator",      "%s", kw_get_str(0, list, "creator", "", 0),
            "rkey",         "%.256s", kw_get_str(0, match_cond, "rkey", "", 0),
            "key",          "%.256s", key,
            "error",        "%s", (char *)err,
            NULL
        );
    }
}

/***************************************************************************
 *  A result of rkey_judge() that the peer's pattern caused: its limits, its
 *  time, the recursion loop pcre2 refuses ((?1) inside (?2) inside (?1)),
 *  a \K that a lookaround sets past the end ((?(DEFINE)(?<s>b\K))a(?=(?&s)),
 *  -75), whatever pcre2 answers for a pattern. "Too costly", a WARNING:
 *  the pattern is a peer's. Only no memory and pcre2's own fault are ours,
 *  ERRORs.
 ***************************************************************************/
PRIVATE BOOL rkey_peer_caused(int ret)
{
    return (ret < 0 && ret != PCRE2_ERROR_NOMATCH &&
        ret != PCRE2_ERROR_NOMEMORY && ret != PCRE2_ERROR_INTERNAL)? TRUE : FALSE;
}

/***************************************************************************
 *  A form of a pattern the position by position judgement (rkey_judge())
 *  would answer differently from one search, so it is refused: there each
 *  start position is an anchored match of its own, and (*COMMIT) and
 *  (*SKIP) act ACROSS start positions, \G is true at every start, and
 *  (*NOTEMPTY_ATSTART) locks out an empty match at every start. (*PRUNE)
 *  and (*THEN) give the same verdict, and are accepted. Looked for in the
 *  text, wherever it is written (escaped once, in a class, in \Q..\E: also
 *  refused). NULL: none.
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

/***************************************************************************
 *  Judge `key` with the rkey of a list: 1 it matches, PCRE2_ERROR_NOMATCH
 *  it does not, another < 0 not judged (a pcre2 error, a limit, or
 *  RKEY_OUT_OF_TIME).
 *
 *  pcre2's match limit counts FRAMES (backtracking points), not the work
 *  inside each, and it starts from zero at EACH start position. So a
 *  pattern can stay under any limit at every position and still cost, and
 *  inside a frame the work is bounded by the compiled code only:
 *    - the compiled code is RKEY_COMPILED_MAX at most, 64 KB, or the
 *      `rkey_compiled_max` of the match_cond: 1 KB for a peer's list
 *      (C_TRANGER puts it there). An alternation of 10 uuids compiles to
 *      916 bytes, a uuid's shape to 359;
 *    - the key is judged first with RKEY_FIRST_LIMIT frames a position,
 *      8 (^[IJ]$, sensor, (sensor|device)-[0-9]+, a uuid's shape need 1 to
 *      4 on keys of 255 bytes). This search has no clock;
 *    - only when that limit is hit it is judged again position by position
 *      (PCRE2_ANCHORED at each start), with RKEY_MATCH_LIMIT frames a
 *      position, 1000 ((\w|-)+$ needs 529 on 255 bytes, .*afa6$ 257,
 *      .*a.*b.*c.*d 25), asking the clock BEFORE EACH POSITION: the key's
 *      RKEY_KEY_BUDGET_US, from there, and `total_deadline` (msectimer, 0
 *      none). A pattern that can start only at the start or after a \n
 *      (startline: ^ in multiline, a leading .*) is tried only there, as
 *      one search tries it. `*costly`: it took that road, or its first
 *      search took RKEY_SLOW_US.
 *  So a key costs its first search and, when it goes on, its budget and
 *  one position. These two have no bound of their own but the compiled
 *  code, and the figures are the worst MEASURED (README of
 *  perf_timeranger2): with 64 KB (a local caller), 146 ms for the first
 *  search of a key of 255 bytes
 *  ((*NO_JIT)(?:h?|i?|j?|k?|l?|m?|n?)(?:~? x8){2048}(?!)) and 129 ms for
 *  one position (a back-reference x8 x2048 after a tree of optional
 *  items); with 1 KB (a peer's) 2.6 ms, and 9 ms for the first key a
 *  new matcher judges (it grows its heap frames, RKEY_HEAP_LIMIT_KB at
 *  most; back-references included). The first append of a new
 *  key pays it once for each list, and the load of a list once for each
 *  key, under its own budget (RKEY_LOAD_BUDGET_MS) asked before each key:
 *  a load is refused at 2.12 s at worst.
 ***************************************************************************/
PRIVATE int rkey_judge(
    rkey_matcher_t *matcher,
    const char *key,
    uint64_t total_deadline,    // msectimer, 0 none
    BOOL *costly
)
{
    size_t len = strlen(key);
    uint64_t slow = start_usectimer(RKEY_SLOW_US);
    pcre2_set_match_limit(matcher->mc, RKEY_FIRST_LIMIT);
    int ret = pcre2_match(
        matcher->re, (PCRE2_SPTR)key, len, 0, 0, matcher->md, matcher->mc
    );
    if(ret != PCRE2_ERROR_MATCHLIMIT) {
        if(test_usectimer(slow)) {
            *costly = TRUE;
        }
        return (ret >= 0)? 1 : ret;   // a match, no match, or not judged
    }

    *costly = TRUE;
    uint64_t key_deadline = start_usectimer(RKEY_KEY_BUDGET_US);
    pcre2_set_match_limit(matcher->mc, RKEY_MATCH_LIMIT);
    for(size_t pos = 0; pos <= len; pos++) {
        if(matcher->startline && pos > 0 && key[pos-1] != '\n') {
            continue;
        }
        if(test_usectimer(key_deadline) || (total_deadline && test_msectimer(total_deadline))) {
            ret = RKEY_OUT_OF_TIME;
            break;
        }
        ret = pcre2_match(
            matcher->re, (PCRE2_SPTR)key, len, pos, PCRE2_ANCHORED, matcher->md, matcher->mc
        );
        if(ret >= 0) {
            ret = 1;
            break;
        }
        if(ret != PCRE2_ERROR_NOMATCH || matcher->anchored) {
            break;
        }
    }
    pcre2_set_match_limit(matcher->mc, RKEY_FIRST_LIMIT);
    return ret;
}

/***************************************************************************
 *  Does this list want the records of `key`?
 *
 *  A keyed list: only its key. A keyless list: every key, unless it armed an
 *  rkey, in which case only the keys that match it. The ONE place that
 *  decides, so the disk load, the memory feed and the disk feed cannot drift
 *  apart — a list whose initial load was filtered and whose realtime was not
 *  is the worst of both worlds.
 *
 *  The verdict of a key is kept in the list (rkey_verdicts): a fixed
 *  pattern on a fixed key always gives the same one, and the feed asks it
 *  for every append (the follower, several times per record). Up to 7.31.29
 *  each append matched again, and a key the rkey could not judge paid its
 *  limit each time. RKEY_MEMO_MAX bounds the verdicts kept, but not those
 *  of the costly keys (not judged, judged position by position, or whose
 *  first search took RKEY_SLOW_US): past it only a cheap key is judged
 *  again.
 ***************************************************************************/
PRIVATE BOOL list_wants_key(json_t *list, const char *key)
{
    return (list_judge_key(list, key, 0) > 0)? TRUE : FALSE;
}

/***************************************************************************
 *  list_wants_key() with a deadline for the judgement (the load of a list,
 *  msectimer, 0 none): 1 the list wants the key, 0 it does not, and
 *  RKEY_OUT_OF_TIME when the deadline came first. Then the key is neither
 *  judged nor kept: the caller refuses the list.
 ***************************************************************************/
PRIVATE int list_judge_key(json_t *list, const char *key, uint64_t total_deadline)
{
    const char *key_ = json_string_value(json_object_get(list, "key"));
    if(!empty_string(key_)) {
        return (strcmp(key_, key?key:"")==0)? 1 : 0;
    }

    rkey_matcher_t *matcher = (rkey_matcher_t *)(uintptr_t)json_integer_value(
        json_object_get(list, "rkey_matcher")
    );
    if(!matcher) {
        return 1;       // keyless and no rkey: every key of the topic
    }
    if(!key) {
        key = "";
    }

    json_t *verdict = json_object_get(matcher->verdicts, key);
    if(verdict) {
        return json_is_true(verdict)? 1 : 0;
    }

    /*
     *  A costly key's verdict is kept past RKEY_MEMO_MAX: it would be paid
     *  again at every append.
     */
    BOOL costly = FALSE;
    int ret = rkey_judge(matcher, key, total_deadline, &costly);
    if(ret == RKEY_OUT_OF_TIME && total_deadline && test_msectimer(total_deadline)) {
        return RKEY_OUT_OF_TIME;
    }
    BOOL wants = (ret > 0)? TRUE : FALSE;
    if(ret < 0 && ret != PCRE2_ERROR_NOMATCH) {
        rkey_unjudged(list, key, ret);
        json_object_set_new(matcher->verdicts, key, json_false());  // kept past the max
    } else if(costly || json_object_size(matcher->verdicts) < RKEY_MEMO_MAX) {
        json_object_set_new(matcher->verdicts, key, json_boolean(wants));
    }
    return wants? 1 : 0;
}

/***************************************************************************
 *  What the load of a keyless list judged (`loader`, armed by
 *  tranger2_open_list()) goes to the list: its verdicts, so the feed does
 *  not match again what the load matched, and the keys it could not judge,
 *  and whether that was said. Then the loader is freed. `list` NULL: only
 *  free it.
 ***************************************************************************/
PRIVATE void rkey_handover(json_t *loader, json_t *list)
{
    if(!loader) {
        return;
    }
    if(list) {
        json_t *verdicts = json_object_get(loader, "rkey_verdicts");
        rkey_matcher_t *matcher = (rkey_matcher_t *)(uintptr_t)json_integer_value(
            json_object_get(list, "rkey_matcher")
        );
        if(verdicts && matcher) {
            json_object_set(list, "rkey_verdicts", verdicts);
            matcher->verdicts = verdicts;   // the list holds it now
        }
        const char *keys[] = {"rkey_unjudged_keys", "rkey_limit_said", "rkey_error_said", 0};
        for(int i = 0; keys[i]; i++) {
            json_t *value = json_object_get(loader, keys[i]);
            if(value) {
                json_object_set(list, keys[i], value);
            }
        }
    }
    rkey_disarm(loader);
    json_decref(loader);
}

/***************************************************************************
 *  The base of a key: the rows of its files deleted by
 *  tranger2_delete_key_files() (keys/<key>/.purged). Its live rowids are
 *  base+1 .. base+rows. 0 for a key never purged.
 ***************************************************************************/
PRIVATE json_int_t get_topic_key_purged(json_t *topic, const char *key)
{
    return json_integer_value(
        json_object_get(
            json_object_get(
                json_object_get(json_object_get(topic, "cache"), key),
                "total"
            ),
            "purged"
        )
    );
}

/***************************************************************************
 *  Get key rows (topic key size): the live rows, the purged ones not counted
 ***************************************************************************/
PRIVATE json_int_t get_topic_key_rows(hgobj gobj, json_t *topic, const char *key)
{
    // char path[PATH_MAX];
    //
    // // Silence, please
    //
    // if(empty_string(key)) {
    //     return 0;
    // }
    // snprintf(path, sizeof(path), "cache`%s`total`rows", key);
    // return kw_get_int(gobj, topic, path, 0, 0);

    // No big difference using this
    json_t *jn_rows = json_object_get(
        json_object_get(
            json_object_get(
                json_object_get(
                    topic,
                    "cache"
                ),
                key
            ),
            "total"
        ),
        "rows"
    );

    return json_integer_value(jn_rows);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int json_array_find_idx(json_t *jn_list, json_t *item)
{
    int idx;
    json_t *jn_value;
    json_array_foreach(jn_list, idx, jn_value) {
        if(jn_value == item) {
            return idx;
        }
    }
    return -1;
}

/***************************************************************************
 *  A feed (rt_mem list or rt_disk) that a batch of the follower holds,
 *  closed since the batch read `close_gen`: tranger2_close_rt_mem() and
 *  tranger2_close_rt_disk() mark it (`list_closed`) and raise
 *  feed_close_gen, so while nothing is closed no feed is looked at.
 ***************************************************************************/
PRIVATE BOOL feed_closed(json_t *feed, uint64_t close_gen)
{
    if(feed_close_gen == close_gen) {
        return FALSE;
    }
    return json_is_true(json_object_get(feed, "list_closed"))? TRUE : FALSE;
}

/***************************************************************************
 *  The mem lists of the topic opened since `*pknown` was taken from them
 *  (a copy of the topic's lists), still open, in their order; NULL when
 *  there are none. Then `*pknown` is taken again.
 *
 *  An open appends its list, and a close keeps the order of the others:
 *  the lists of `*pknown` still open are the first ones of the topic's
 *  lists, and the new ones come after them.
 ***************************************************************************/
PRIVATE json_t *lists_opened_since(json_t *topic, json_t **pknown, uint64_t close_gen)
{
    json_t *lists = json_object_get(topic, "lists");
    size_t size = json_array_size(lists);
    size_t still_open = json_array_size(*pknown);
    if(feed_close_gen != close_gen) {
        still_open = 0;
        int idx; json_t *list;
        json_array_foreach(*pknown, idx, list) {
            if(!feed_closed(list, close_gen)) {
                still_open++;
            }
        }
    }
    if(still_open >= size) {
        return NULL;
    }

    json_t *opened = json_array();
    for(size_t i = still_open; i < size; i++) {
        json_array_append(opened, json_array_get(lists, i));
    }
    JSON_DECREF(*pknown)
    *pknown = json_copy(lists);
    return opened;
}

/***************************************************************************
 *  Get md record by rowid
 *  A segment represents a file .json / .md2
 *
 *  Requirements:
 *      rowid belongs to the segment
 *  Internally
 *
 ***************************************************************************/
PRIVATE int get_md_by_rowid(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const seg_view_t *sv,
    uint64_t rowid, // relative to 1
    md_block_t *blk, // NULL: one read per row
    md2_record_ex_t *md_record_ex
)
{
    /*
     *  TODO Find in the cache the range md
     */

    /*
     *  Check rowid is in range of segment
     */
    json_int_t first_rowid = sv->first_row;
    json_int_t last_rowid = sv->last_row;
    if(!(rowid >= first_rowid && rowid <= last_rowid)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Bad rowid range in segment",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "rowid",        "%ld", (long)rowid,
            "first",        "%ld", (long)first_rowid,
            "last",         "%ld", (long)last_rowid,
            NULL
        );
        return -1;
    }

    json_int_t relative_rowid = (json_int_t)rowid - first_rowid + 1;
    if(relative_rowid <= 0) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record metadata, relative_rowid negative",
            "topic",        "%s", tranger2_topic_name(topic),
            "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "key",          "%s", key,
            "rowid",        "%ld", (long)rowid,
            "relative_rowid","%ld", (long)relative_rowid,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        gobj_trace_json(gobj, sv->segment,  "Cannot read record metadata, relative_rowid negative");
        return -1;
    }

    /*
     *  Get file handler
     */
    const char *file_id = sv->file_id;
    int ret;
    if(blk) {
        ret = read_md_blocked(
            gobj,
            tranger,
            topic,
            key,
            file_id,
            (uint64_t)relative_rowid,
            (uint64_t)(last_rowid - first_rowid + 1),
            blk,
            md_record_ex
        );
    } else {
        ret = read_md(
            gobj,
            tranger,
            topic,
            key,
            file_id,
            relative_rowid, // relative to 1
            md_record_ex
        );
    }
    if(ret < 0) {
        // Error already logged
        return -1;
    }
    md_record_ex->g_rowid = rowid;
    return 0;
}

/***************************************************************************
 *  Get md record by rowid
 *  A segment represents a file .json / .md2
 *
 *  Requirements:
 *      rowid belongs to the segment
 *  Internally
 ***************************************************************************/
PRIVATE int read_md(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    uint64_t rowid, // relative to 1
    md2_record_ex_t *md_record_ex
)
{
    /*
     *  TODO Find in the cache the range md
     */

    /*
     *  Check parameters
     */
    if(rowid <= 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "rowid must be relative to 1",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "rowid",        "%d", (int)rowid,
            NULL
        );
        return -1;
    }

    md2_record_t md_record;

    /*
     *  Get file handler
     */
    int fd = get_topic_rd_fd(
        gobj,
        tranger,
        topic,
        key,
        file_id,
        FALSE
    );
    if(fd<0) {
        return -1;
    }

    off_t offset = (off_t) ((rowid - 1) * sizeof(md2_record_t));
    off_t offset_ = lseek(fd, offset, SEEK_SET);
    if(offset != offset_) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record metadata, lseek FAILED",
            "topic",        "%s", tranger2_topic_name(topic),
            "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    ssize_t ln = read( // read direct md for segment
        fd,
        &md_record,
        sizeof(md2_record_t)
    );
    if(ln < 0) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record metadata, read FAILED",
            "topic",        "%s", tranger2_topic_name(topic),
            "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "key",          "%s", key,
            "rowid",        "%ld", (long)rowid,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    if(ln != (ssize_t)sizeof(md2_record_t)) {
        /*
         *  A short read returns a count and leaves errno as it was
         */
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record metadata, short read",
            "topic",        "%s", tranger2_topic_name(topic),
            "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "key",          "%s", key,
            "rowid",        "%ld", (long)rowid,
            "read",         "%ld", (long)ln,
            "expected",     "%ld", (long)sizeof(md2_record_t),
            NULL
        );
        return -1;
    }

    md2_row_to_ex(md_record, rowid, md_record_ex);
    return 0;
}

/***************************************************************************
 *  A row as read from disk (big-endian) to its md2_record_ex_t
 ***************************************************************************/
PRIVATE void md2_row_to_ex(md2_record_t md_record, uint64_t rowid, md2_record_ex_t *md_record_ex)
{
    md_record.__t__ = ntohll(md_record.__t__);
    md_record.__tm__ = ntohll(md_record.__tm__);
    md_record.__offset__ = ntohll(md_record.__offset__);
    md_record.__size__ = ntohll(md_record.__size__);

    md_record_ex->__t__ = get_time_t(&md_record);
    md_record_ex->__tm__ = get_time_tm(&md_record);
    md_record_ex->__offset__ = md_record.__offset__;
    md_record_ex->__size__ = md_record.__size__;
    md_record_ex->system_flag = get_system_flag(&md_record);
    md_record_ex->user_flag = get_user_flag(&md_record);
    md_record_ex->rowid = rowid;
}

/***************************************************************************
 *  An empty block for a scan in `backward` direction (see md_block_t)
 ***************************************************************************/
PRIVATE void md_block_init(md_block_t *blk, BOOL backward)
{
    blk->file_id[0] = 0;
    blk->first = 0;
    blk->count = 0;
    blk->gen = 0;
    blk->backward = backward;
}

/***************************************************************************
 *  read_md() through the scan's block: a row the block holds is served
 *  from memory; another one reads the block again with one pread(), the
 *  next MD_BLOCK_ROWS rows in the scan's direction, never past `max_rowid`.
 *  Same answers and same errors as read_md(): a row that is not on disk
 *  whole is a short read.
 ***************************************************************************/
PRIVATE int read_md_blocked(
    hgobj gobj,
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    uint64_t rowid,     // relative to 1
    uint64_t max_rowid, // the last row the scan may read
    md_block_t *blk,
    md2_record_ex_t *md_record_ex
)
{
    if(rowid <= 0 || rowid > max_rowid) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "rowid out of the rows the scan may read",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "file_id",      "%s", file_id,
            "rowid",        "%ld", (long)rowid,
            "max_rowid",    "%ld", (long)max_rowid,
            NULL
        );
        return -1;
    }

    BOOL held = (blk->count > 0 &&
        blk->gen == md_write_gen &&
        strcmp(blk->file_id, file_id) == 0 &&
        rowid >= blk->first &&
        rowid < blk->first + blk->count)? TRUE : FALSE;

    if(!held) {
        uint64_t first;
        uint64_t n;
        if(blk->backward) {
            first = (rowid > MD_BLOCK_ROWS)? rowid - MD_BLOCK_ROWS + 1 : 1;
            n = rowid - first + 1;
        } else {
            first = rowid;
            n = max_rowid - rowid + 1;
            if(n > MD_BLOCK_ROWS) {
                n = MD_BLOCK_ROWS;
            }
        }

        int fd = get_topic_rd_fd(
            gobj,
            tranger,
            topic,
            key,
            file_id,
            FALSE
        );
        if(fd<0) {
            blk->count = 0;
            return -1;  // Error already logged
        }

        blk->count = 0;
        ssize_t ln = pread( // read direct md for segment, a block
            fd,
            blk->rows,
            (size_t)n * sizeof(md2_record_t),
            (off_t)((first - 1) * sizeof(md2_record_t))
        );
        if(ln < 0) {
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read record metadata, read FAILED",
                "topic",        "%s", tranger2_topic_name(topic),
                "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
                "key",          "%s", key,
                "rowid",        "%ld", (long)rowid,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return -1;
        }
        snprintf(blk->file_id, sizeof(blk->file_id), "%s", file_id);
        blk->first = first;
        blk->count = (uint64_t)ln / sizeof(md2_record_t);
        blk->gen = md_write_gen;

        if(rowid >= blk->first + blk->count) {
            /*
             *  A short read returns a count and leaves errno as it was
             */
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read record metadata, short read",
                "topic",        "%s", tranger2_topic_name(topic),
                "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
                "key",          "%s", key,
                "rowid",        "%ld", (long)rowid,
                "read",         "%ld", (long)ln,
                "expected",     "%ld", (long)((rowid - first + 1) * sizeof(md2_record_t)),
                NULL
            );
            return -1;
        }
    }

    md2_row_to_ex(blk->rows[rowid - blk->first], rowid, md_record_ex);
    return 0;
}

/***************************************************************************
 *  Read record data
 *
 *  Read content, useful when you load only md and want recover the content
 *  Load the (JSON) message pointed by metadata (md_record_ex)
 ***************************************************************************/
PUBLIC json_t *tranger2_read_record_content( // return is yours
    json_t *tranger,
    json_t *topic,
    const char *key,
    md2_record_ex_t *md_record_ex
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "What topic?",
            NULL
        );
        return NULL;
    }

    system_flag2_t system_flag = json_integer_value(json_object_get(topic, "system_flag"));
    if(system_flag & sf_rowid_key) {
        key = "__rowid__";
    }

    if(empty_string(key)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "What key?",
            NULL
        );
        return NULL;
    }
    if(!md_record_ex) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "md_record_ex required",
            NULL
        );
        return NULL;
    }

    uint64_t t = md_record_ex->__t__;
    if(md_record_ex->system_flag & sf_t_ms) {
        t /= 1000;
    }

    char file_id[NAME_MAX];
    if(!get_file_id(
        file_id,
        sizeof(file_id),
        tranger,
        topic,
        t
    )) {
        // Error already logged
        return NULL;
    }

    json_t *record = read_record_content(
        tranger,
        topic,
        key,
        file_id,
        md_record_ex
    );
    if(!record) {
        // Error already logged
        return NULL;
    }
    json_object_set_new(record, "__md_tranger__", md2json(md_record_ex));

    return record;
}

/***************************************************************************
 *   Read record data
 ***************************************************************************/
PRIVATE json_t *read_record_content(
    json_t *tranger,
    json_t *topic,
    const char *key,
    const char *file_id,
    md2_record_ex_t *md_record_ex
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*
     *  Get file handler
     */
    //const char *file_id = json_string_value(json_object_get(segment, "id"));
    int fd = get_topic_rd_fd(
        gobj,
        tranger,
        topic,
        key,
        file_id,
        TRUE
    );
    if(fd<0) {
        return NULL;
    }

    /*
     *  Harden against corrupt/forged on-disk md2 records: __offset__ and
     *  __size__ come straight off disk (big-endian, byte-swapped) and below
     *  drive lseek/gbmem_malloc/read with no other bound. Validate them
     *  against the actual data-file size before use, so a bad header cannot
     *  oversize the allocation/read or seek out of range. Defense-in-depth
     *  for the case where topic files are authored by a less-trusted writer
     *  (e.g. an rt_by_disk follower); harmless for trusted single-writer use.
     *
     *  The size is asked (fstat) once for a run of records of one file, not
     *  at every record: a record inside the size the file had when it was
     *  last asked needs no other question, and one past it asks again (the
     *  file grows with each append). A content cut back since
     *  (cut_back_content(), a truncate from outside) is what the check of
     *  the count read answers, below.
     */
    if(fd != last_content_fd ||
            md_record_ex->__offset__ > last_content_size ||
            md_record_ex->__size__ > last_content_size - md_record_ex->__offset__) {
        struct stat content_st;
        if(fstat(fd, &content_st) < 0) {
            gobj_log_critical(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read record data, fstat FAILED",
                "topic",        "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return NULL;
        }
        last_content_fd = fd;
        last_content_size = (uint64_t)content_st.st_size;
    }
    if(md_record_ex->__size__ == 0 ||
            md_record_ex->__offset__ > last_content_size ||
            md_record_ex->__size__ > last_content_size - md_record_ex->__offset__) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Bad on-disk record: __offset__/__size__ out of range",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "__offset__",   "%lu", (unsigned long)md_record_ex->__offset__,
            "__size__",     "%lu", (unsigned long)md_record_ex->__size__,
            "filesize",     "%lu", (unsigned long)last_content_size,
            NULL
        );
        return NULL;
    }

    /*
     *  pread(): one syscall, not an lseek() and a read(). Nothing reads this
     *  descriptor by its position (it is the read descriptor of the content,
     *  get_topic_rd_fd(); the appends write through another one), and the
     *  offset is checked above against the size of the file.
     */
    off_t offset = (off_t)md_record_ex->__offset__;

    char *p = gbmem_malloc(md_record_ex->__size__);
    if(!p) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Cannot read record data. NO Memory",
            "topic",        "%s", tranger2_topic_name(topic),
            "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "size",         "%d", (int)md_record_ex->__size__,
            NULL
        );
        return NULL;
    }
    ssize_t ln = pread( // read content
        fd,
        p,
        md_record_ex->__size__,
        offset
    );

    if(ln < 0) {
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record data, read FAILED",
            "topic",        "%s", tranger2_topic_name(topic),
            "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "key",          "%s", key,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        gbmem_free(p);
        return NULL;
    }
    if((uint64_t)ln != md_record_ex->__size__) {
        /*
         *  A short read returns a count and leaves errno as it was
         */
        gobj_log_critical(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read record data, short read",
            "topic",        "%s", tranger2_topic_name(topic),
            "directory",    "%s", kw_get_str(gobj, topic, "directory", 0, KW_REQUIRED),
            "key",          "%s", key,
            "offset",       "%ld", (long)md_record_ex->__offset__,
            "read",         "%ld", (long)ln,
            "expected",     "%ld", (long)md_record_ex->__size__,
            NULL
        );
        gbmem_free(p);
        return NULL;
    }

    /*
     *  Restoring: an encrypted record (sf_cipher_record in its row) is a
     *  frame, see tr2_cipher.h. A first byte 0 is not a frame: it is a
     *  payload zeroed by tranger2_delete_instance(), read as the empty
     *  record below. Nor is a content that does not start with the version
     *  of a frame and ends in a NUL: up to 7.35.0 a topic created with
     *  sf_cipher_record wrote plain records with the flag in their rows,
     *  and they are read as what they are (no text of json starts with
     *  that byte). sf_zip_record is not implemented: when it is, decrypt
     *  first, decompress second.
     */
    size_t text_size = md_record_ex->__size__;
    if((md_record_ex->system_flag & sf_cipher_record) &&
            !(p[0] == 0 && (md_record_ex->system_flag & sf_deleted_instance)) &&
            !(!tr2_is_frame_version((uint8_t)p[0]) && p[text_size - 1] == 0)) {
        int opened = TR2_CIPHER_BAD_FRAME;
        char *plain = NULL;
        if(text_size > TR2_FRAME_OVERHEAD) {
            plain = gbmem_malloc(text_size - TR2_FRAME_OVERHEAD + 1);
            if(!plain) {
                gbmem_free(p);
                return NULL;    // Error already logged
            }
            opened = cipher_open(
                gobj,
                tranger,
                cipher_topic_name(topic),
                key,
                file_id,
                md_record_ex->__offset__,
                md_record_ex->__t__,
                md_record_ex->__tm__,
                (const uint8_t *)p,
                text_size,
                plain
            );
        }
        if(opened < 0) {
            const char *counter = opened == TR2_CIPHER_NO_KEY? "cipher_reads_no_key":
                opened == TR2_CIPHER_BAD_TAG? "cipher_reads_bad_tag": NULL;
            if(counter) {
                json_object_set_new(tranger, counter,
                    json_integer(json_integer_value(json_object_get(tranger, counter)) + 1)
                );
            }
            gobj_log_critical(gobj, 0, // Let continue, will be a message lost
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Cannot read the record, it is encrypted and it cannot be decrypted",
                "cause",        "%s", tr2_cipher_strerror(opened),
                "topic",        "%s", tranger2_topic_name(topic),
                "key",          "%s", key,
                "file_id",      "%s", file_id,
                "key_version",  "%d", tr2_cipher_frame_key_version((const uint8_t *)p, text_size),
                "__t__",        "%lu", (unsigned long)md_record_ex->__t__,
                "__size__",     "%lu", (unsigned long)md_record_ex->__size__,
                "__offset__",   "%lu", (unsigned long)md_record_ex->__offset__,
                NULL
            );
            GBMEM_FREE(plain)
            gbmem_free(p);
            return NULL;
        }
        plain[opened] = 0;
        gbmem_free(p);
        p = plain;
        text_size = (size_t)opened + 1;
    }

    json_t *record;
    json_error_t error = {0};
    if(empty_string(p)) {
        record = json_object();
    } else {
        // strnlen, not strlen: p is exactly text_size bytes and a forged/corrupt
        // record need not be NUL-terminated, so bound the scan to the buffer.
        record = json_loadb(p, strnlen(p, text_size), RECORD_LOAD_FLAGS, &error);
    }

    gbmem_free(p);

    if(!record) {
        /*
         *  A content that fits in the block can need more memory to parse
         *  (see parse_failed_for_memory): the record can be good, and a
         *  yuno with a larger MEM_MAX_BLOCK reads it
         */
        char error_shown[JSON_ERROR_TEXT_LENGTH];
        gobj_log_critical(gobj, 0, // Let continue, will be a message lost
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", parse_failed_for_memory(&error)?
                "Cannot read the record, this process has not the memory to parse its content (MEM_MAX_BLOCK)":
                "Bad data, the content of the record is not json",
            "topic",        "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            "__t__",        "%lu", (unsigned long)md_record_ex->__t__,
            "__size__",     "%lu", (unsigned long)md_record_ex->__size__,
            "__offset__",   "%lu", (unsigned long)md_record_ex->__offset__,
            "error",        "%s", json_error_for_log(&error, error_shown, sizeof(error_shown)),
            "position",     "%d", error.position,
            NULL
        );
        return NULL;
    }

    return record;
}

/***************************************************************************
 *  The keys of `jn_keys` (not owned) that `list`, armed with its rkey
 *  (rkey_arm()), wants: judged as the feed judges them (list_judge_key()),
 *  the verdicts kept in the list. The judgements have RKEY_LOAD_BUDGET_MS
 *  for all the keys, read before each key and before each position of a
 *  costly one: spent, NULL, with a WARNING and the cause in the last
 *  message. A key out of its own time is not chosen (rkey_unjudged()).
 *  Return is yours.
 ***************************************************************************/
PRIVATE json_t *judge_keys_of_list(hgobj gobj, json_t *list, json_t *jn_keys)
{
    uint64_t load_budget = start_msectimer(RKEY_LOAD_BUDGET_MS);
    json_t *chosen = json_array();
    int idx; json_t *jn_key;
    json_array_foreach(jn_keys, idx, jn_key) {
        const char *key = json_string_value(jn_key);
        int wants = test_msectimer(load_budget)?
            RKEY_OUT_OF_TIME : list_judge_key(list, key? key : "", load_budget);
        if(wants == RKEY_OUT_OF_TIME) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "rkey regex too costly, refused",
                "topic_name",   "%s", kw_get_str(gobj, list, "topic_name", "", 0),
                "list_id",      "%s", kw_get_str(gobj, list, "id", "", 0),
                "rkey",         "%.256s", kw_get_str(gobj, list, "match_cond`rkey", "", 0),
                "limit",        "%s", "the time of the load (RKEY_LOAD_BUDGET_MS)",
                "keys_judged",  "%d", idx,
                "keys",         "%d", (int)json_array_size(jn_keys),
                NULL
            );
            gobj_log_set_last_message(
                "rkey regex too costly: it reached the time of the load (RKEY_LOAD_BUDGET_MS)"
            );
            JSON_DECREF(chosen)
            return NULL;
        }
        if(wants > 0) {
            json_array_append(chosen, jn_key);
        }
    }
    return chosen;
}

/***************************************************************************
 *  The keys of a topic that `rkey` matches, judged as tranger2_open_list()
 *  judges those of a keyless list (see there). The caps are a local
 *  caller's: RKEY_COMPILED_MAX of compiled code. An empty rkey: every key.
 ***************************************************************************/
PUBLIC json_t *tranger2_list_keys_by_rkey( // return is yours, NULL: refused
    json_t *tranger,
    const char *topic_name,
    const char *rkey
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *jn_keys = tranger2_list_keys(tranger, topic_name);
    if(empty_string(rkey)) {
        return jn_keys;
    }

    json_t *judge = json_pack("{s:s, s:s, s:s, s:{s:s}}",
        "topic_name",   topic_name? topic_name : "",
        "id",           "",
        "creator",      "",
        "match_cond",
            "rkey", rkey
    );
    if(rkey_arm(gobj, judge, "", json_object_get(judge, "match_cond")) < 0) {
        JSON_DECREF(judge)      // Error already logged, the cause in the last message
        JSON_DECREF(jn_keys)
        return NULL;
    }
    json_t *chosen = judge_keys_of_list(gobj, judge, jn_keys);
    rkey_disarm(judge);
    JSON_DECREF(judge)
    JSON_DECREF(jn_keys)
    return chosen;
}

/***************************************************************************
 *
    Open a list: load the matching records from disk (calling load_record_callback
    on each), and, when the requested range is open-ended, keep the list live by
    also opening a realtime feed on top. High-level wrapper over
    tranger2_open_iterator() + tranger2_open_rt_mem()/tranger2_open_rt_disk().

    WARNING: loads every matching record into memory up front (delays start-up on
    large topics). Close the returned handle with tranger2_close_list().

    match_cond (second level, consumed here):
        key                 (str) exact key to load; if absent, rkey is used
        rkey                (str) regex (PCRE2) over the keys ("" == every key).
                            It governs BOTH halves of the list — the disk load
                            and the realtime feed — because a list whose initial
                            load is filtered and whose live records are not is
                            worse than no filter at all: the caller cannot even
                            tell that it is being lied to.
                            A malformed rkey REFUSES the list (returns NULL);
                            degrading it to "every key" would push the caller
                            exactly the records it asked not to receive.
        to_rowid            (int) upper bound of the range; see "realtime" below
        load_record_callback (tranger2_load_record_callback_t) REQUIRED
                            passed inside match_cond, not as a C argument.
                            Called on both LOADING (disk) and APPENDING (realtime).

    For the first-level match_cond see `Iterator match_cond` in timeranger2.h

    Realtime vs no_rt:
        - to_rowid == 0 (open-ended): open a realtime feed and return its handle.
            rt_by_disk TRUE  -> rt_disk
            rt_by_disk FALSE -> rt_mem (master only)
        - to_rowid != 0: one-shot load, no realtime; return `extra` tagged
          {"list_type": "no_rt"} (extra is REQUIRED in this case).

    Return of load_record_callback:
        0 do nothing (the callback may build its own list, or not),
        -1 break the load

    A key whose history cannot be loaded whole: the list of ONE key is
    refused (NULL). A keyless list logs the key, goes on with the others and
    opens its feed; the handle it returns says `"load_failed": true` and
    names the keys in `"load_failed_keys"`. The records of a failed key
    read BEFORE the failure WERE handed to the callback: in a forward load
    its oldest rows, in a backward one its newest. A key fails when a row's
    metadata or content cannot be read, and when the cache build flagged
    it (a md2 file it could not count, see load_key_cache_from_disk) --
    the same after a restart as behind a running tranger's back.

    Return: realtime handle (rt_mem / rt_disk) or the no_rt `extra`, NULL on error.
    Both match_cond and extra are owned (consumed).

 ***************************************************************************/
PUBLIC json_t *tranger2_open_list( // WARNING loading all records causes delay in starting applications
    json_t *tranger,
    const char *topic_name,
    json_t *match_cond, // owned
    json_t *extra,      // owned
    const char *rt_id,
    BOOL rt_by_disk,
    const char *creator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic = tranger2_topic(tranger, topic_name); // HACK will open the topic if not yet.
    if(!topic) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "topic not found",
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    tranger2_load_record_callback_t load_record_callback =
        (tranger2_load_record_callback_t)(size_t)json_integer_value(
            json_object_get(match_cond, "load_record_callback")
        );
    if(!load_record_callback) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "load_record_callback is required to tranger2_open_list",
            NULL
        );
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    /*
     *  Read once for the whole list: its iterators and its feed get the
     *  bounds as integers
     */
    if(read_time_bounds_of_match_cond(gobj, topic, match_cond) < 0) {
        // Error already logged
        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return NULL;
    }

    BOOL realtime = FALSE;
    json_int_t to_rowid = kw_get_int(gobj, match_cond, "to_rowid", 0, KW_WILD_NUMBER);
    if(to_rowid == 0) {
        realtime = TRUE;
    }

    /*
     *  The history is loaded with one-shot iterators, closed at once. Their
     *  creator is reserved: with the caller's default ("" and the key as the
     *  id) an iterator the caller keeps open on the key made this one
     *  "already exist", and the load did not happen.
     */
    const char *load_creator = "__tranger2_open_list__";

    json_t *load_failed_keys = NULL;    // keys of a keyless list whose history did not load
    json_t *rkey_load = NULL;           // what the load of a keyless list judged (rkey_handover())

    const char *key = kw_get_str(gobj, match_cond, "key", "", 0);
    if(!empty_string(key)) {
        json_t *ll = tranger2_open_iterator(
            tranger,
            topic_name,
            key,
            json_incref(match_cond),  // match_cond, owned
            load_record_callback, // called on LOADING and APPENDING
            "",     // iterator id: the key
            load_creator,
            NULL,   // to store LOADING data, not owned
            json_incref(extra) // extra, owned
        );
        /*
         *  The list IS the history of its key: one that could not be
         *  loaded is not a list. It was closed with the error swallowed,
         *  and the caller took the half it got for the whole.
         */
        BOOL load_failed = (!ll || json_is_true(json_object_get(ll, "load_failed")))? TRUE: FALSE;
        if(ll) {
            tranger2_close_iterator(tranger, ll);
        }
        if(load_failed) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Cannot load the history of the list's key",
                "topic_name",   "%s", topic_name,
                "key",          "%s", key,
                NULL
            );
            JSON_DECREF(match_cond)
            JSON_DECREF(extra)
            return NULL;
        }

    } else {
        /*
         *  No key: the list is the WHOLE topic — every key of it, unless `rkey`
         *  narrows it to the keys that match. This is where rkey was documented
         *  and never applied: the load visited every key and the caller was
         *  handed records of keys it had explicitly filtered out.
         *
         *  A malformed rkey refuses the list. Loading everything instead would
         *  be the same lie in a louder voice.
         */
        /*
         *  The keys of the load are judged as the feed judges them
         *  (list_wants_key()): the same limits, the same WARNING, and the
         *  verdicts handed to the list after. Up to 7.31.29 the load had a
         *  matcher of its own, with pcre2's defaults (ten million steps a
         *  key), and a key it could not judge was skipped with no log.
         */
        json_t *loader = json_pack("{s:s, s:s, s:s, s:O}",
            "topic_name",   topic_name,
            "id",           rt_id? rt_id : "",
            "creator",      creator? creator : "",
            "match_cond",   match_cond
        );
        if(rkey_arm(gobj, loader, "", match_cond) < 0) {
            JSON_DECREF(loader)         // Error already logged
            JSON_DECREF(match_cond)
            JSON_DECREF(extra)
            return NULL;
        }

        /*
         *  Every key's history, as much of it as can be read. A key that
         *  cannot be loaded is logged and NAMED in the list
         *  (`load_failed_keys`), and the load goes on with the next key:
         *  the list is handed over with every readable key loaded and its
         *  realtime feed open.
         *
         *  Up to 7.25.4 it was closed with its load_failed unread, and the
         *  caller took what it got for the whole topic: the snapshot guard
         *  of the assets read "held by nothing". A caller that must not act
         *  on a partial history
         *  reads `load_failed`.
         */
        json_t *failed_keys = json_array();
        json_t *jn_keys = tranger2_list_keys(tranger, topic_name);

        /*
         *  Two passes: every key judged first, then the history of the keys
         *  chosen loaded. The judgements have RKEY_LOAD_BUDGET_MS, asked
         *  before each key and before each position of a costly one: spent,
         *  the list is refused, as list-keys is, before a record is read.
         *  Up to 7.31.29 the load had no time. The time does not count the
         *  reading of the history: a cheap rkey over a big topic loads.
         */
        if(json_object_get(loader, "rkey_matcher")) {
            json_t *chosen = judge_keys_of_list(gobj, loader, jn_keys);
            JSON_DECREF(jn_keys)
            if(!chosen) {
                // Error already logged
                JSON_DECREF(failed_keys)
                rkey_handover(loader, NULL);
                JSON_DECREF(match_cond)
                JSON_DECREF(extra)
                return NULL;
            }
            jn_keys = chosen;
        }

        int idx; json_t *jn_key;
        json_array_foreach(jn_keys, idx, jn_key) {
            const char *key_ = json_string_value(jn_key);
            if(!key_) {
                key_ = "";
            }

            /*
             *  A copy per key: get_segments() writes a negative bound
             *  back resolved against ITS key's last record. Shared, the
             *  first key's bound was every other key's (up to 7.25.22
             *  invisible: a negative bound matched nothing at all)
             */
            json_t *ll = tranger2_open_iterator(
                tranger,
                topic_name,
                key_,
                json_deep_copy(match_cond),  // match_cond, owned
                load_record_callback, // called on LOADING and APPENDING
                "",     // iterator id: the key
                load_creator,
                NULL,   // to store LOADING data, not owned
                json_incref(extra) // extra, owned
            );
            BOOL load_failed = (!ll || json_is_true(json_object_get(ll, "load_failed")))?
                TRUE: FALSE;
            if(ll) {
                tranger2_close_iterator(tranger, ll);
            }
            if(load_failed) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Cannot load the whole history of a key of the list: the records read before the failure were handed, the list goes on with the next key",
                    "topic_name",   "%s", topic_name,
                    "key",          "%s", key_,
                    NULL
                );
                json_array_append_new(failed_keys, json_string(key_));
            }
        }
        json_decref(jn_keys);

        rkey_load = loader;     // what it judged goes to the list: rkey_handover()
        if(json_array_size(failed_keys) > 0) {
            load_failed_keys = failed_keys;
        } else {
            JSON_DECREF(failed_keys)
        }
    }

    /*-------------------------------*
     *  Open realtime for list
     *-------------------------------*/
    if(realtime) {
        json_t *rt = NULL;
        if(rt_by_disk) {
            rt = tranger2_open_rt_disk(
                tranger,
                topic_name,
                key,                    // if empty receives all keys, else only this key
                json_incref(match_cond),
                load_record_callback,   // called on append new record
                rt_id,
                creator,
                json_incref(extra)    // extra, owned
            );
        } else {
            rt = tranger2_open_rt_mem(
                tranger,
                topic_name,
                key,                    // if empty receives all keys, else only this key
                json_incref(match_cond),
                load_record_callback,   // called on append new record
                rt_id,
                creator,
                json_incref(extra)    // extra, owned
            );
        }

        if(!rt) {
            /*
             *  Error already logged, with its cause: an error with a stack
             *  here said "internal" of what is often a peer's bad rt id.
             */
            JSON_DECREF(load_failed_keys)
            rkey_handover(rkey_load, NULL);
            JSON_DECREF(match_cond)
            JSON_DECREF(extra)
            return NULL;
        }
        if(load_failed_keys) {
            json_object_set_new(rt, "load_failed", json_true());
            json_object_set_new(rt, "load_failed_keys", load_failed_keys);
        }
        rkey_handover(rkey_load, rt);

        JSON_DECREF(match_cond)
        JSON_DECREF(extra)
        return rt;

    } else {
        if(!extra) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "list with no-realtime require extra",
                "topic_name",   "%s", topic_name,
                NULL
            );
            JSON_DECREF(load_failed_keys)
            rkey_handover(rkey_load, NULL);
            JSON_DECREF(match_cond)
            JSON_DECREF(extra)
            return NULL;
        }
        json_object_set_new(extra, "list_type", json_string("no_rt"));
        if(load_failed_keys) {
            json_object_set_new(extra, "load_failed", json_true());
            json_object_set_new(extra, "load_failed_keys", load_failed_keys);
        }
        rkey_handover(rkey_load, extra);

        JSON_DECREF(match_cond)

        return extra;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int tranger2_close_list(
    json_t *tranger,
    json_t *list
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    const char *list_type = kw_get_str(gobj, list, "list_type", "", KW_REQUIRED);

    if(strcmp(list_type, "rt_mem")==0) {
        return tranger2_close_rt_mem(tranger, list);
    } else if(strcmp(list_type, "rt_disk")==0) {
        return tranger2_close_rt_disk(tranger, list);
    } else if(strcmp(list_type, "no_rt")==0) {
        JSON_DECREF(list)
        return 0;
    }
    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "list not found",
        NULL
    );
    return -1;
}

/***************************************************************************
 *  Close all or rt_id lists belongs to creator (rt_mem or rt_disk)
 ***************************************************************************/
PUBLIC int tranger2_close_all_lists(
    json_t *tranger,
    const char *topic_name,
    const char *creator,    // if empty, remove all
    const char *rt_id       // if empty, remove all lists of creator
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(empty_string(topic_name)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "What topic name?",
            NULL
        );
        return -1;
    }

    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(!topic) {
        return 0;
    }

    if(!creator) {
        creator = "";
    }
    if(!rt_id) {
        rt_id = "";
    }

    json_t *list_to_remove = json_array();
    int idx; json_t *rt;

    /*-------------------------------------*
     *      Get iterators to remove
     *-------------------------------------*/
    json_t *iterators = kw_get_list(gobj, topic, "iterators", 0, KW_REQUIRED);

    json_array_foreach(iterators, idx, rt) {
        const char *creator_ = kw_get_str(gobj, rt, "creator", "", KW_REQUIRED);
        if(empty_string(creator)) {
            json_array_append(list_to_remove, rt);
        } else {
            if(strcmp(creator, creator_)==0) {
                if(empty_string(rt_id)) {
                    json_array_append(list_to_remove, rt);
                } else {
                    const char *rt_id_ = kw_get_str(gobj, rt, "id", "", KW_REQUIRED);
                    if(strcmp(rt_id, rt_id_)==0) {
                        json_array_append(list_to_remove, rt);
                    }
                }
            }
        }
    }
    /*
     *  Remove iterators
     */
    json_array_foreach(list_to_remove, idx, rt) {
        tranger2_close_iterator(tranger, rt);
    }
    /*
     *  Clear list, prepare to the next
     */
    json_array_clear(list_to_remove);

    /*-------------------------------------*
     *      Get mem lists
     *-------------------------------------*/
    json_t *lists = kw_get_list(gobj, topic, "lists", 0, KW_REQUIRED);

    json_array_foreach(lists, idx, rt) {
        const char *creator_ = kw_get_str(gobj, rt, "creator", "", KW_REQUIRED);
        if(empty_string(creator)) {
            json_array_append(list_to_remove, rt);
        } else {
            if(strcmp(creator, creator_)==0) {
                if(empty_string(rt_id)) {
                    json_array_append(list_to_remove, rt);
                } else {
                    const char *rt_id_ = kw_get_str(gobj, rt, "id", "", KW_REQUIRED);
                    if(strcmp(rt_id, rt_id_)==0) {
                        json_array_append(list_to_remove, rt);
                    }
                }
            }
        }
    }
    /*
     *  Remove mem lists
     */
    json_array_foreach(list_to_remove, idx, rt) {
        tranger2_close_rt_mem(tranger, rt);
    }
    /*
     *  Clear list, prepare to the next
     */
    json_array_clear(list_to_remove);

    /*-------------------------------------*
     *      Get mem lists
     *-------------------------------------*/
    json_t *disks = kw_get_list(gobj, topic, "disks", 0, KW_REQUIRED);

    json_array_foreach(disks, idx, rt) {
        const char *creator_ = kw_get_str(gobj, rt, "creator", "", KW_REQUIRED);
        if(empty_string(creator)) {
            json_array_append(list_to_remove, rt);
        } else {
            if(strcmp(creator, creator_)==0) {
                if(empty_string(rt_id)) {
                    json_array_append(list_to_remove, rt);
                } else {
                    const char *rt_id_ = kw_get_str(gobj, rt, "id", "", KW_REQUIRED);
                    if(strcmp(rt_id, rt_id_)==0) {
                        json_array_append(list_to_remove, rt);
                    }
                }
            }
        }
    }
    /*
     *  Remove mem lists
     */
    json_array_foreach(list_to_remove, idx, rt) {
        tranger2_close_rt_disk(tranger, rt);
    }
    /*
     *  Clear list, prepare to the next
     */
    json_array_clear(list_to_remove);

    json_decref(list_to_remove);
    return 0;
}

/***************************************************************************
 *  The keys under which the tranger json holds an address of the process:
 *  timeranger2's (the callbacks and watchers of a list, the loop, the
 *  matcher of an rkey), tr_treedb's callback, and what C_TRANGER and
 *  tr_queue keep in the `extra` of their lists. Only an integer under
 *  them is an address: a field of a record with such a name and another
 *  type is shown as it is.
 ***************************************************************************/
PRIVATE BOOL is_pointer_key(const char *key)
{
    static const char *pointer_keys[] = {
        "gobj", "src_gobj", "ptr", "yev_loop", "user_data",
        "load_record_callback", "key_deleted_callback", "key_deleted_user_data",
        "rkey_matcher", "fs_event_master", "fs_event_client", "trq",
        "__treedb_callback__", "__treedb_callback_user_data__",
        0
    };
    for(int i = 0; pointer_keys[i]; i++) {
        if(strcmp(key, pointer_keys[i]) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A copy of `jn` (not owned) with every address as "<pointer>". It walks
 *  what kw_collapse() or collapse_one_level() answered, a tree: a
 *  container already on the walk, or VIEW_MAX_DEPTH levels down, answers
 *  "<cut>", a guard of its own.
 ***************************************************************************/
PRIVATE json_t *mask_pointers(json_t *jn, json_t **ancestors, int depth)
{
    if(!json_is_object(jn) && !json_is_array(jn)) {
        return json_incref(jn);
    }
    if(depth >= VIEW_MAX_DEPTH) {
        return json_string("<cut>");
    }
    for(int i = 0; i < depth; i++) {
        if(ancestors[i] == jn) {
            return json_string("<cut>");
        }
    }
    ancestors[depth] = jn;

    if(json_is_object(jn)) {
        json_t *copy = json_object();
        const char *key;
        json_t *value;
        json_object_foreach(jn, key, value) {
            json_object_set_new(copy, key,
                (json_is_integer(value) && is_pointer_key(key))?
                    json_string("<pointer>") : mask_pointers(value, ancestors, depth + 1)
            );
        }
        return copy;
    }

    json_t *copy = json_array();
    size_t idx;
    json_t *value;
    json_array_foreach(jn, idx, value) {
        json_array_append_new(copy, mask_pointers(value, ancestors, depth + 1));
    }
    return copy;
}

/***************************************************************************
 *  Not expanded: the keys of `value`, each dict or list under them (not
 *  empty) collapsed, as kw_collapse() collapses one.
 ***************************************************************************/
PRIVATE json_t *collapse_one_level(json_t *value)
{
    if(json_is_object(value)) {
        json_t *view = json_object();
        const char *key;
        json_t *jn;
        json_object_foreach(value, key, jn) {
            size_t size = json_is_object(jn)? json_object_size(jn) :
                json_is_array(jn)? json_array_size(jn) : 0;
            if(size == 0) {
                json_object_set(view, key, jn);
            } else if(json_is_object(jn)) {
                json_object_set_new(view, key, json_pack("{s:{s:s, s:I}}",
                    "__collapsed__", "path", key, "size", (json_int_t)size));
            } else {
                json_object_set_new(view, key, json_pack("[{s:{s:s, s:I}}]",
                    "__collapsed__", "path", key, "size", (json_int_t)size));
            }
        }
        return view;
    }

    json_t *view = json_array();
    size_t idx;
    json_t *jn;
    json_array_foreach(value, idx, jn) {
        size_t size = json_is_object(jn)? json_object_size(jn) :
            json_is_array(jn)? json_array_size(jn) : 0;
        char path[40];
        snprintf(path, sizeof(path), "%d", (int)idx);
        if(size == 0) {
            json_array_append(view, jn);
        } else if(json_is_object(jn)) {
            json_array_append_new(view, json_pack("{s:{s:s, s:I}}",
                "__collapsed__", "path", path, "size", (json_int_t)size));
        } else {
            json_array_append_new(view, json_pack("[{s:{s:s, s:I}}]",
                "__collapsed__", "path", path, "size", (json_int_t)size));
        }
    }
    return view;
}

/***************************************************************************
 *  What print-tranger shows (C_TRANGER and C_NODE): the path walked on
 *  the tranger itself, the part shown collapsed, and only that part
 *  copied with the addresses masked. A copy of the WHOLE tranger before
 *  the path is walked would copy every node of a treedb once for each
 *  container that reaches it, on each click of the JSON viewer.
 ***************************************************************************/
PUBLIC json_t *tranger2_view_json(
    json_t *tranger,
    const char *path,
    BOOL expanded,
    int lists_limit,
    int dicts_limit
)
{
    hgobj gobj = (hgobj)(uintptr_t)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *value = tranger;
    if(!empty_string(path)) {
        value = kw_find_path(gobj, tranger, path, FALSE);   // a path not there: nothing logged
        if(!value) {
            return NULL;
        }
    }

    if(!json_is_object(value) && !json_is_array(value)) {
        /*
         *  A scalar is masked by its own key, the last segment of the path:
         *  path=yev_loop answers "<pointer>"
         */
        const char *last = path? strrchr(path, '`') : NULL;
        last = last? last + 1 : (path? path : "");
        if(json_is_integer(value) && is_pointer_key(last)) {
            return json_string("<pointer>");
        }
        return json_incref(value);
    }

    json_t *collapsed = expanded?
        kw_collapse(gobj, value, lists_limit, dicts_limit) :
        collapse_one_level(value);
    if(!collapsed) {
        return NULL;    // Cannot happen, value is a dict or a list (logged)
    }
    json_t *ancestors[VIEW_MAX_DEPTH];
    json_t *view = mask_pointers(collapsed, ancestors, 0);
    JSON_DECREF(collapsed)
    return view;
}

/***************************************************************************
 *  Print rowid, t, tm, key
 ***************************************************************************/
PUBLIC void tranger2_print_md0_record(
    char *bf,
    int bfsize,
    const char *key,
    json_int_t rowid,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
)
{
    char fecha[90];
    char fecha_tm[90];

    system_flag2_t system_flag = md_record_ex->system_flag;

    time_t t = (time_t)md_record_ex->__t__;
    if(system_flag & sf_t_ms) {
        t /= 1000;
    }
    if(print_local_time) {
        strftime(fecha, sizeof(fecha), "%Y-%m-%dT%H:%M:%S%z", localtime(&t));
    } else {
        strftime(fecha, sizeof(fecha), "%Y-%m-%dT%H:%M:%S%z", gmtime(&t));
    }

    time_t t_m = (time_t)md_record_ex->__tm__;
    if(system_flag & sf_tm_ms) {
        t_m /= 1000;
    }
    if(print_local_time) {
        strftime(fecha_tm, sizeof(fecha_tm), "%Y-%m-%dT%H:%M:%S%z", localtime(&t_m));
    } else {
        strftime(fecha_tm, sizeof(fecha_tm), "%Y-%m-%dT%H:%M:%S%z", gmtime(&t_m));
    }

    system_flag2_t key_type = system_flag & KEY_TYPE_MASK2;

    if(key_type & (sf_int_key|sf_string_key|sf_rowid_key)) {
        snprintf(bf, bfsize,
            "rowid(g,i):%"JSON_INTEGER_FORMAT", %"PRIu64", "
            "t:%"PRIu64" %s, "
            "tm:%"PRIu64" %s, "
            "key: %s",
            rowid,
            (uint64_t)md_record_ex->rowid,
            (uint64_t)md_record_ex->__t__,
            fecha,
            (uint64_t)md_record_ex->__tm__,
            fecha_tm,
            key
        );
    } else {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "BAD metadata, without key type",
            "key",          "%s", key,
            NULL
        );
    }
}

/***************************************************************************
 *  Print rowid, uflag, sflag, t, tm, key
 ***************************************************************************/
PUBLIC void tranger2_print_md1_record(
    char *bf,
    int bfsize,
    const char *key,
    json_int_t rowid,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
)
{
    char fecha[90];
    char fecha_tm[90];

    system_flag2_t system_flag = md_record_ex->system_flag;
    unsigned user_flag = md_record_ex->user_flag;

    time_t t = (time_t)md_record_ex->__t__;
    if(system_flag & sf_t_ms) {
        t /= 1000;
    }
    if(print_local_time) {
        strftime(fecha, sizeof(fecha), "%Y-%m-%dT%H:%M:%S%z", localtime(&t));
    } else {
        strftime(fecha, sizeof(fecha), "%Y-%m-%dT%H:%M:%S%z", gmtime(&t));
    }

    time_t t_m = (time_t)md_record_ex->__tm__;
    if(system_flag & sf_tm_ms) {
        t_m /= 1000;
    }
    if(print_local_time) {
        strftime(fecha_tm, sizeof(fecha_tm), "%Y-%m-%dT%H:%M:%S%z", localtime(&t_m));
    } else {
        strftime(fecha_tm, sizeof(fecha_tm), "%Y-%m-%dT%H:%M:%S%z", gmtime(&t_m));
    }

    system_flag2_t key_type = system_flag & KEY_TYPE_MASK2;

    if(key_type & (sf_int_key|sf_string_key|sf_rowid_key)) {
        snprintf(bf, bfsize,
            "rowid(g,i):%"JSON_INTEGER_FORMAT", %"PRIu64", "
            "uflag:0x%"PRIX32", sflag:0x%"PRIX32", "
            "t:%"PRIu64" %s, "
            "tm:%"PRIu64" %s, "
            "key: %s",
            rowid,
            (uint64_t)md_record_ex->rowid,
            user_flag,
            system_flag,
            (uint64_t)md_record_ex->__t__,
            fecha,
            (uint64_t)md_record_ex->__tm__,
            fecha_tm,
            key
        );
    } else {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "BAD metadata, without key type",
            "key",          "%s", key,
            NULL
        );
    }
}

/***************************************************************************
 *  print rowid, offset, size, t, path
 ***************************************************************************/
PUBLIC void tranger2_print_md2_record(
    char *bf,
    int bfsize,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_int_t rowid,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
)
{
    system_flag2_t system_flag = md_record_ex->system_flag;

    time_t t = (time_t)md_record_ex->__t__;
    uint64_t offset = md_record_ex->__offset__;
    uint64_t size = md_record_ex->__size__;

    char filename[NAME_MAX*2];
    if(!get_t_filename(
        filename,
        sizeof(filename),
        tranger,
        topic,
        TRUE,   // TRUE for data, FALSE for md2
        (system_flag & sf_t_ms)? t/1000:t  // WARNING must be in seconds!
    )) {
        // Error already logged: the line says so instead of naming no file
        snprintf(filename, sizeof(filename), "%s", "?");
    }

    const char *topic_dir = kw_get_str(0, topic, "directory", "", KW_REQUIRED);

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/keys/%s/%s", topic_dir, key, filename);

    snprintf(bf, bfsize,
        "rowid(g,i):%"JSON_INTEGER_FORMAT", %"PRIu64", "
        "ofs:%7"PRIu64", sz:%7"PRIu64", "
        "t:%"PRIu64", "
        "f:%s",
        rowid,
        (uint64_t)md_record_ex->rowid,
        offset,
        size,
        (uint64_t)t,
        path
    );
}

/***************************************************************************
 *  Print path
 ***************************************************************************/
PUBLIC void tranger2_print_record_filename(
    char *bf,
    int bfsize,
    json_t *tranger,
    json_t *topic,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
)
{
    system_flag2_t system_flag = md_record_ex->system_flag;

    time_t t = (time_t)md_record_ex->__t__;
    /*  A failure is logged there, and leaves bf empty  */
    get_t_filename(
        bf,
        bfsize,
        tranger,
        topic,
        TRUE,   // TRUE for data, FALSE for md2
        (system_flag & sf_t_ms)? t/1000:t  // WARNING must be in seconds!
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tranger2_set_trace_level(
    json_t *tranger,
    int trace_level
)
{
    json_object_set_new(tranger, "trace_level", json_integer(trace_level));
}
