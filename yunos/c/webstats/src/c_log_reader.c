/***********************************************************************
 *          c_log_reader.c
 *          Log_reader GClass.
 *
 *          Read a text file and publish its lines
 *
 *          The gclass knows nothing about nginx. It turns a file into
 *          events: batches of complete lines, then EOF, or an error.
 *
 *          A file that cannot be opened is a WARNING, except a file that
 *          does not exist when the parent set `missing_ok` (the tree of a
 *          web server the node does not run): that one is not an error,
 *          and only EV_LOG_ERROR says it. The parent records it as a file
 *          not read, as it does every EV_LOG_ERROR. So is a file that is not
 *          a plain one: a symbolic link, a fifo, a directory.
 *
 *          The file is read in bounded chunks and each chunk is a new
 *          action, so a log of any size cannot hold the event loop. The
 *          continuation is EV_READ_CHUNK posted to itself: there is
 *          nothing to wait for, so it is not a timer -- it is the way to
 *          give the loop a turn between chunks. Delivery is a snapshot
 *          per cycle, so the chain advances one chunk per turn of the
 *          loop and the completions of everything else keep arriving.
 *
 *          io_uring is not used here on purpose. yev_create_read_event()
 *          submits its reads with offset 0, which is what a socket wants
 *          and is wrong for a regular file: every chunk would read the
 *          head of the file again. When yev learns a read offset this
 *          gclass can change, and the events it publishes do not.
 *
 *          Two kinds of line are not published as they are, and neither
 *          is logged here: EV_LOG_EOF counts them, and the parent says it
 *          once for its whole pass. A visitor makes both, so a log line
 *          for each one is a log that a visitor writes.
 *            - too_long: a line longer than max_line_size is skipped, up
 *              to its newline, and the lines after it are read. One
 *              request with long headers makes an access line of 100 KB
 *              (nginx escapes each byte above 126 as 4). Up to 7.32.13 the
 *              buffer overflowed: three ERRORs (and a WARNING), and the
 *              lines after it in its chunk (256 KB) were lost, as was the
 *              first line of the next chunk.
 *            - not_utf8: a line that is not UTF-8 cannot be a json string.
 *              Each byte that is not part of a character becomes U+FFFD,
 *              and the line is published. nginx does not escape the error
 *              log, so a request for "/%C0%AE" writes such a line there.
 *              Up to 7.32.13 it was dropped with no word.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "c_log_reader.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int read_chunk(hgobj gobj);
PRIVATE int publish_error(hgobj gobj, const char *error);
PRIVATE void append_line(hgobj gobj, json_t *jn_lines, const char *line, size_t len);
PRIVATE size_t utf8_char_at(const unsigned char *s, size_t len);
PRIVATE json_t *repaired_line(hgobj gobj, const char *line, size_t len);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_STRING,  "path",             SDF_RD,             "",         "File to read"),
SDATA (DTP_INTEGER, "chunk_size",       SDF_RD,             "262144",   "Bytes read per turn"),
SDATA (DTP_INTEGER, "max_line_size",    SDF_RD,             "65536",    "Longest line accepted"),
SDATA (DTP_INTEGER, "batch_lines",      SDF_RD,             "2000",     "Lines per published batch"),
SDATA (DTP_BOOLEAN, "missing_ok",       SDF_RD,             "0",        "A file that does not exist is not an error: EV_LOG_ERROR says it, nothing is logged"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_READ = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"read",            "Trace file open, chunks and eof"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    istream_h istream;
    char *bf;
    int fd;
    const char *path;
    int32_t chunk_size;
    int32_t max_line_size;
    int32_t batch_lines;
    BOOL missing_ok;
    uint64_t lines;
    uint64_t bytes;
    uint64_t too_long;
    uint64_t not_utf8;
    BOOL skipping;          // inside a line too long, up to its newline
    BOOL eof_published;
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

    priv->fd = -1;

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(path,                  gobj_read_str_attr)
    SET_PRIV(chunk_size,            gobj_read_integer_attr)
    SET_PRIV(max_line_size,         gobj_read_integer_attr)
    SET_PRIV(batch_lines,           gobj_read_integer_attr)
    SET_PRIV(missing_ok,            gobj_read_bool_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(chunk_size,          gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
}

/***************************************************************************
 *      Framework Method start
 *
 *  The file is opened here, but nothing is published from here: the parent
 *  is inside gobj_start() and must not be re-entered. Every exit posts
 *  EV_READ_CHUNK, so whatever this found is reported on the next cycle,
 *  out of the parent's stack.
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->bf = gbmem_malloc(priv->chunk_size);
    if(!priv->bf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory for the read buffer",
            "chunk_size",   "%d", priv->chunk_size,
            NULL
        );
        gobj_post_event(gobj, EV_READ_CHUNK, 0, gobj);
        return 0;
    }

    ISTREAM_CREATE(priv->istream, gobj, 4*1024, priv->max_line_size);
    if(!priv->istream) {
        // Error already logged
        gobj_post_event(gobj, EV_READ_CHUNK, 0, gobj);
        return 0;
    }
    istream_read_until_delimiter(priv->istream, "\n", 1, 0);

    /*
     *  Only a plain file: the directory of the logs is of the user of the
     *  web server, which whoever takes nginx can use. A link there named as
     *  a log gave a file of this user to the report, and the open of a fifo
     *  stopped the yuno.
     */
    priv->fd = open(priv->path, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    struct stat st;
    if(priv->fd >= 0 && (fstat(priv->fd, &st) < 0 || !S_ISREG(st.st_mode))) {
        close(priv->fd);
        priv->fd = -1;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read log file: it is not a plain file",
            "path",         "%s", priv->path,
            NULL
        );
        gobj_post_event(gobj, EV_READ_CHUNK, 0, gobj);
        return 0;
    }
    if(priv->fd < 0) {
        int open_errno = errno;
        if(open_errno == ENOENT && priv->missing_ok) {
            /*
             *  Not an error, by the parent's word: ac_read_chunk() still
             *  publishes EV_LOG_ERROR, and the parent records the file
             *  as not read.
             */
            if(gobj_trace_level(gobj) & TRACE_READ) {
                gobj_trace_msg(gobj, "log_reader: no file '%s', missing_ok", priv->path);
            }
        } else {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open log file",
                "path",         "%s", priv->path,
                "errno",        "%d", open_errno,
                "strerror",     "%s", strerror(open_errno),
                NULL
            );
        }
        gobj_post_event(gobj, EV_READ_CHUNK, 0, gobj);
        return 0;
    }

    if(gobj_trace_level(gobj) & TRACE_READ) {
        gobj_trace_msg(gobj, "log_reader: open '%s'", priv->path);
    }

    gobj_post_event(gobj, EV_READ_CHUNK, 0, gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->fd >= 0) {
        close(priv->fd);
        priv->fd = -1;
    }

    ISTREAM_DESTROY(priv->istream)

    GBMEM_FREE(priv->bf)

    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Publish the failure and stop the work. The parent decides what a file
 *  it cannot read means for the report.
 ***************************************************************************/
PRIVATE int publish_error(hgobj gobj, const char *error)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = json_pack("{s:s, s:s}",
        "path", priv->path,
        "error", error
    );

    return gobj_publish_event(gobj, EV_LOG_ERROR, kw);
}

/***************************************************************************
 *  The bytes of the UTF-8 character at s (len bytes are left), or 0 when
 *  what is there is no character. The rules are jansson's, which refuses
 *  a string that breaks any of them: a continuation byte with no first
 *  byte, an overlong form, a UTF-16 surrogate, a code point past U+10FFFF.
 ***************************************************************************/
PRIVATE size_t utf8_char_at(const unsigned char *s, size_t len)
{
    unsigned char c = s[0];
    size_t count;
    uint32_t value;

    if(c < 0x80) {
        return 1;
    } else if(c >= 0xC2 && c <= 0xDF) {
        count = 2;
        value = c & 0x1F;
    } else if(c >= 0xE0 && c <= 0xEF) {
        count = 3;
        value = c & 0x0F;
    } else if(c >= 0xF0 && c <= 0xF4) {
        count = 4;
        value = c & 0x07;
    } else {
        return 0;       // a continuation byte, C0 or C1 (overlong), or F5 and up
    }

    if(count > len) {
        return 0;
    }
    for(size_t i = 1; i < count; i++) {
        if((s[i] & 0xC0) != 0x80) {
            return 0;
        }
        value = (value << 6) | (s[i] & 0x3F);
    }

    if(value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        return 0;
    }
    if((count == 3 && value < 0x800) || (count == 4 && value < 0x10000)) {
        return 0;       // overlong
    }
    return count;
}

/***************************************************************************
 *  A line that is not UTF-8, as a json string: each byte that is not part
 *  of a character becomes U+FFFD, the replacement character, and the rest
 *  stays as it is. A line is text with any bytes in it, and json wants
 *  UTF-8; dropping the line hides what a visitor asked for.
 ***************************************************************************/
PRIVATE json_t *repaired_line(hgobj gobj, const char *line, size_t len)
{
    char *bf = gbmem_malloc(len * 3 + 1);      // U+FFFD is 3 bytes
    if(!bf) {
        // Error already logged
        return NULL;
    }

    size_t out = 0;
    size_t i = 0;
    while(i < len) {
        size_t n = utf8_char_at((const unsigned char *)line + i, len - i);
        if(n == 0) {
            memcpy(bf + out, "\xEF\xBF\xBD", 3);
            out += 3;
            i++;
            continue;
        }
        memcpy(bf + out, line + i, n);
        out += n;
        i += n;
    }

    json_t *jn_line = json_stringn(bf, out);
    GBMEM_FREE(bf)
    if(!jn_line) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A repaired line is still not UTF-8, dropped",
            "path",         "%s", gobj_read_str_attr(gobj, "path"),
            NULL
        );
    }
    return jn_line;
}

/***************************************************************************
 *  Add one line to the batch, repaired when it is not UTF-8.
 ***************************************************************************/
PRIVATE void append_line(hgobj gobj, json_t *jn_lines, const char *line, size_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_line = json_stringn(line, len);
    if(!jn_line) {
        priv->not_utf8++;
        jn_line = repaired_line(gobj, line, len);
        if(!jn_line) {
            return;     // Error already logged
        }
    }
    json_array_append_new(jn_lines, jn_line);
}

/***************************************************************************
 *  Read one chunk, publish the complete lines it closes.
 *
 *  Returns 0 when there is more to read, 1 at the end of the file, -1 on
 *  a failure already published.
 ***************************************************************************/
PRIVATE int read_chunk(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    ssize_t nread;
    do {
        nread = read(priv->fd, priv->bf, priv->chunk_size);
    } while(nread < 0 && errno == EINTR);

    if(nread < 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read log file",
            "path",         "%s", priv->path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        publish_error(gobj, strerror(errno));
        return -1;
    }

    priv->bytes += (uint64_t)nread;

    /*
     *  A line that crosses the chunk boundary is the classic bug of every
     *  chunked reader: it eats one line per chunk, a small and stable
     *  percentage, so the numbers stay plausible and are wrong. The istream
     *  holds the incomplete tail between chunks, so it cannot happen here.
     */
    json_t *jn_lines = json_array();

    char *bf = priv->bf;
    size_t len = (size_t)nread;

    while(len > 0) {
        if(priv->skipping) {
            /*
             *  The rest of a line too long, up to its newline, in this
             *  chunk or in the next ones.
             */
            char *nl = memchr(bf, '\n', len);
            if(!nl) {
                break;          // all of this chunk is the line too long
            }
            len -= (size_t)(nl - bf) + 1;
            bf = nl + 1;
            priv->skipping = FALSE;
            continue;
        }

        /*
         *  Never more than the istream can hold (max_line_size - 1 bytes,
         *  the newline included). Past it, gbuffer and the istream log
         *  three ERRORs, and up to 7.32.13 read_chunk() then left the rest
         *  of the chunk unread: the lines that followed a line too long
         *  were lost, and the first line of the next chunk with them.
         */
        size_t room = (size_t)priv->max_line_size - 1 - istream_length(priv->istream);
        size_t consumed = istream_consume(priv->istream, bf, len < room? len : room);
        bf += consumed;
        len -= consumed;

        if(!istream_is_completed(priv->istream)) {
            if(istream_length(priv->istream) + 1 >= (size_t)priv->max_line_size) {
                /*
                 *  Full, and no newline: the line is longer than
                 *  max_line_size. Drop what is held and skip up to the
                 *  newline. Counted, and said once for the whole pass by
                 *  the parent (see the header): a visitor makes such a
                 *  line with one request.
                 */
                if(gobj_trace_level(gobj) & TRACE_READ) {
                    gobj_trace_msg(gobj, "log_reader: line longer than %d bytes skipped, '%s'",
                        priv->max_line_size, priv->path
                    );
                }
                priv->too_long++;
                istream_clear(priv->istream);
                istream_read_until_delimiter(priv->istream, "\n", 1, 0);
                priv->skipping = TRUE;
                continue;
            }
            break;              // the tail waits for the next chunk
        }

        size_t line_len = 0;
        char *line = istream_extract_matched_data(priv->istream, &line_len);
        if(line) {
            if(line_len > 0 && line[line_len-1] == '\n') {
                line_len--;     // the matched data carries the delimiter
            }
            if(line_len > 0 && line[line_len-1] == '\r') {
                line_len--;
            }
            append_line(gobj, jn_lines, line, line_len);
            priv->lines++;
        }
        istream_reset_wr(priv->istream);
        istream_read_until_delimiter(priv->istream, "\n", 1, 0);

        if(json_array_size(jn_lines) >= (size_t)priv->batch_lines) {
            gobj_publish_event(gobj, EV_LOG_LINES, json_pack("{s:s, s:o}",
                "path", priv->path,
                "lines", jn_lines
            ));
            jn_lines = json_array();
        }
    }

    if(nread == 0) {
        /*
         *  A last line with no newline is a line. nginx does not write one,
         *  but a truncated file does, and dropping it silently is how a
         *  reader loses the newest record of the day.
         */
        size_t pending = istream_length(priv->istream);
        if(pending > 0) {
            char *p = istream_cur_rd_pointer(priv->istream);
            if(p) {
                append_line(gobj, jn_lines, p, pending);
                priv->lines++;
            }
        }
    }

    if(json_array_size(jn_lines) > 0) {
        gobj_publish_event(gobj, EV_LOG_LINES, json_pack("{s:s, s:o}",
            "path", priv->path,
            "lines", jn_lines
        ));
    } else {
        JSON_DECREF(jn_lines)
    }

    return (nread == 0)? 1:0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Read the next chunk, or report what mt_start could not do.
 ***************************************************************************/
PRIVATE int ac_read_chunk(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->fd < 0) {
        publish_error(gobj, "cannot open file");
        KW_DECREF(kw)
        return 0;
    }

    int ret = read_chunk(gobj);
    if(ret < 0) {
        // Error already published
        KW_DECREF(kw)
        return 0;
    }

    if(ret == 0) {
        gobj_post_event(gobj, EV_READ_CHUNK, 0, gobj);
        KW_DECREF(kw)
        return 0;
    }

    if(!priv->eof_published) {
        priv->eof_published = TRUE;

        if(gobj_trace_level(gobj) & TRACE_READ) {
            gobj_trace_msg(gobj, "log_reader: eof '%s', %llu lines",
                priv->path, (unsigned long long)priv->lines
            );
        }

        gobj_publish_event(gobj, EV_LOG_EOF, json_pack("{s:s, s:I, s:I, s:I, s:I}",
            "path", priv->path,
            "lines", (json_int_t)priv->lines,
            "bytes", (json_int_t)priv->bytes,
            "too_long", (json_int_t)priv->too_long,
            "not_utf8", (json_int_t)priv->not_utf8
        ));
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
    .mt_writing = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_LOG_READER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_LOG_LINES);
GOBJ_DEFINE_EVENT(EV_LOG_EOF);
GOBJ_DEFINE_EVENT(EV_LOG_ERROR);
GOBJ_DEFINE_EVENT(EV_READ_CHUNK);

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
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_READ_CHUNK,             ac_read_chunk,           0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_READ_CHUNK,             0},
        {EV_LOG_LINES,              EVF_OUTPUT_EVENT},
        {EV_LOG_EOF,                EVF_OUTPUT_EVENT},
        {EV_LOG_ERROR,              EVF_OUTPUT_EVENT},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        0, // authz_table,
        0, // command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_log_reader(void)
{
    return create_gclass(C_LOG_READER);
}
