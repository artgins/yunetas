/****************************************************************************
 *              helpers.h
 *
 *              Several helpers
 *
 *              Copyright (c) 2014,2023 Niyamaka.
 *              Copyright (c) 2024-2026, ArtGins.
 *              All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <sys/types.h>
#include <regex.h>
#include <inttypes.h>
#include <stdio.h>
#include <time.h>
#include <sys/socket.h>

/*
 * Do not remove, include the list of dependencies
 */
#include "llhttp.h"
#include "00_security.h"
#include "replace_string.h"
#include "ansi_escape_codes.h"
#include "gtypes.h"
#include "dl_list.h"
#include "gbmem.h"
#include "gbuffer.h"
#include "glogger.h"


#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define INLINE_COMMENT "#^^"

/***********************************************************************
 *  A switch on a string: each case compares it, the first one that
 *  matches runs, and a case with no `break` (or `return`) goes on into
 *  the next one, as in a C switch. DEFAULTS runs when no case before it
 *  matched, or when one falls into it.

    SWITCHS(command) {
        CASES("start")
        CASES("run")
            gobj_start(gobj);           // "start" or "run", exactly
            break;

        ICASES("stop")
            gobj_stop(gobj);            // "stop", "STOP", "Stop"...
            break;

        CASES_RE("^list-", 0)
            list_things(command);       // anything starting with "list-"
            break;

        CASES_RE("^help$", REG_ICASE)
            print_help();               // regcomp(3) flags
            break;

        DEFAULTS
            unknown_command(command);
            break;
    } SWITCHS_END

 *  NOTHING IS ALLOCATED BY A SWITCHS, so leaving it from inside a case --
 *  a `return`, a `goto` -- is safe.
 *
 *  Up to 7.25.6 SWITCHS compiled a regex (".*") on ENTRY and only SWITCHS_END
 *  freed it, so every `return` inside a case lost glibc's compiled automaton,
 *  ~1 KB, outside gbmem (invisible to its audit and to cur_system_memory).
 *  29 of the 63 SWITCHS of the tree return from a case, several per message:
 *  C_MQIOGATE's send path lost ~1.1 KB per message and a gate_b grew to
 *  1 GB in 25 minutes. Now only CASES_RE touches a regex, and it frees it
 *  before the case body runs.
 *
 *  How it is built: the `do { ... } while(0)` is what a `break` leaves, and
 *  each case closes the block of the case before it and opens its own.
 *  switchs_taken_ says that a case was entered: from then on every case
 *  opens without comparing, which is the fall-through. A case that was
 *  entered and left with `break` never reaches the next one, so DEFAULTS
 *  needs no test: getting to it means nothing before it matched, or a
 *  case fell into it.
 ***********************************************************************/
#define SWITCHS(x) \
    { const char *switchs_text_ = (x); BOOL switchs_taken_ = FALSE; do {

#define CASES(x) \
    } if(switchs_taken_ || strcmp(switchs_text_, (x)) == 0) { switchs_taken_ = TRUE;

#define ICASES(x) \
    } if(switchs_taken_ || strcasecmp(switchs_text_, (x)) == 0) { switchs_taken_ = TRUE;

#define CASES_RE(x, flags) \
    } if(switchs_taken_ || str_match_regex(switchs_text_, (x), (flags))) { switchs_taken_ = TRUE;

#define DEFAULTS \
    } {

#define SWITCHS_END \
    } while(0); }

/*****************************************************************
 *     Structures
 *****************************************************************/
typedef struct {
    time_t start;
    time_t end;
} time_range_t;

/***************************************************************
 *  inline functions
 ***************************************************************/
static inline BOOL empty_string(const char *str)
{
    return (str && *str)?0:1;
}

/*
 *  How much content a json carries: elements of a container, 1 for a
 *  non-empty string, 0 for everything else (NULL, json null, scalars).
 *  It is the size half of empty_json(); use that one to ask a question.
 */
static inline size_t json_size(const json_t *jn)
{
    if(!jn) {
        return 0;
    }
    switch(json_typeof(jn)) {
    case JSON_ARRAY:
        return json_array_size(jn);
    case JSON_OBJECT:
        return json_object_size(jn);
    case JSON_STRING:
        return strlen(json_string_value(jn))?1:0;
    default:
        return 0;
    }
}

/*
 *  "There is nothing usable here": C NULL, json null, {} , [] , "" and any
 *  scalar. THIS is the guard to write over a json, never `if(!jn)` -- a
 *  DTP_JSON attr with a null default is json_null(), a valid pointer, so
 *  `if(!jn)` is dead code. See CLAUDE.md, "C API footguns".
 */
static inline BOOL empty_json(const json_t *jn)
{
    return json_size(jn)==0;
}

/*
 *  "There is no value here": C NULL or an explicit json null, and nothing
 *  else. Use it only where null and empty mean different things (a field
 *  written null on purpose vs a field never written); otherwise the
 *  question is empty_json().
 */
static inline BOOL json_absent(const json_t *jn)
{
    return (!jn || json_is_null(jn))?TRUE:FALSE;
}

/*****************************************************************
 *     Prototypes
 *****************************************************************/
/*------------------------------------*
 *  ### File System
 *------------------------------------*/
PUBLIC void clear_umask(void);      // umask 0: every file made takes its mode explicitly. newdir() and newfile() do it
PUBLIC int umask_of_children(void); // The umask to give to a program that is not a yuno, never writable by others
PUBLIC int newdir(const char *path, int xpermission);
PUBLIC int newfile(const char *path, int rpermission, BOOL overwrite);
PUBLIC FILE *open_file_to_write(const char *path, int rpermission); // fopen(path, "w") with the mode of the file: with umask 0, fopen() gives 0666
PUBLIC int open_exclusive(const char *path, int flags, int rpermission);  // open exclusive

PUBLIC off_t filesize(const char *path);
PUBLIC off_t filesize2(int fd);

PUBLIC int lock_file(int fd);
PUBLIC int unlock_file(int fd);

PUBLIC BOOL is_regular_file(const char *path);
PUBLIC BOOL is_directory(const char *path);
PUBLIC off_t file_size(const char *path);
PUBLIC mode_t file_permission(const char *path);
PUBLIC BOOL file_exists(const char *directory, const char *filename);
PUBLIC BOOL subdir_exists(const char *directory, const char *subdir);
PUBLIC int file_remove(const char *directory, const char *filename);

PUBLIC int mkrdir(const char *path, int xpermission); // -1 logged, errno the cause
PUBLIC int rmrdir(const char *path);
PUBLIC int rmrcontentdir(const char *root_dir);

/*------------------------------------*
 *  ### Strings
 *------------------------------------*/
PUBLIC char *delete_right_char(char *s, char x);
PUBLIC char *delete_left_char(char *s, char x);
/*
 *  Join the segments (NULL-terminated list) with one '/'. The first segment
 *  is the root: '..' in the others never rises above it. Returns bf, or NULL
 *  when the path does not fit bfsize: logged, errno ENAMETOOLONG, bf holds
 *  the segments that fitted (terminated), never a path to use. A NULL bf or
 *  a bfsize 0 answers NULL, logged, errno EINVAL. A root "/" stays: ("/",
 *  "tmp") is "/tmp".
 */
PUBLIC char *build_path(char *bf, size_t bfsize, ...);
PUBLIC char *get_last_segment(char *path);
PUBLIC char *pop_last_segment(char *path); // WARNING path modified

/**rst**
   Change ' by ".
   Useful for easier json representation in C strings,
   **BUT** you cannot use true '
**rst**/
PUBLIC char *helper_quote2doublequote(char *str);

/**rst**
   Change " by '.
   Useful for easier json representation in C strings,
   **BUT** you cannot use true "
**rst**/
PUBLIC char *helper_doublequote2quote(char *str);

/**rst**
    Return TRUE if all characters (not empty) are numbers
**rst**/
PUBLIC BOOL all_numbers(const char* s);
PUBLIC void nice_size(char* bf, size_t bfsize, uint64_t bytes, BOOL b1024);
PUBLIC void delete_right_blanks(char *s);
PUBLIC void delete_left_blanks(char *s);
PUBLIC void left_justify(char *s);
PUBLIC char *strntoupper(char* s, size_t n);
PUBLIC char *strntolower(char* s, size_t n);

/**rst**
    The bytes of `s` that fit in `max_bytes` WITHOUT cutting a UTF-8
    character: the precision to cap a string with, as `"%.*s"`. A cap by
    bytes (`"%.64s"`) can end in the middle of a character, and the json
    built with it is refused (json_sprintf() checks UTF-8) or logged broken.
**rst**/
PUBLIC int utf8_prefix_len(const char *s, int max_bytes);

/**rst**
    Puts a space in the place of each character of `s` that does something
    instead of being seen: the control characters (C0, DEL and C1), the line
    and paragraph separators of Unicode and the marks that turn the direction
    of the text. In place, and it returns `s`: for a text of a peer that goes
    to a terminal, to an email or to a list, where a line break or an escape
    sequence looks like something else.
**rst**/
PUBLIC char *control_chars_to_spaces(char *s);

/**rst**
    The COLUMNS a string takes on a terminal: one per UTF-8 character, not
    one per byte. `utf8_columns()` measures the whole string;
    `utf8_prefix_columns()` returns the bytes of the longest prefix that
    fits in `max_columns` without cutting a character, and writes in
    `columns` (if not NULL) how many columns those bytes take. A table cell
    is padded with the two answers:

        int cols;
        int bytes = utf8_prefix_columns(text, width, &cols);
        printf("%.*s%*s", bytes, text, width - cols, "");

    `"%-*.*s"` counts BYTES: each non-ASCII character of a cell ("·", "ñ")
    pulls every column after it one place to the left, and its cut can split
    a character. One column per character is right for the Latin text these
    tables carry; wide (CJK) and combining characters are not measured.
**rst**/
PUBLIC int utf8_columns(const char *s);
PUBLIC int utf8_prefix_columns(const char *s, int max_columns, int *columns);
PUBLIC char *translate_string(
    char *to,
    int tolen,
    const char *from,
    const char *mk_to,
    const char *mk_from
);
PUBLIC int change_char(char *s, char old_c, char new_c);

/**rst**
   Extract parameter: delimited by blanks (\b\t) or quotes ('' "")
   The string is modified (nulls inserted)!
**rst**/
PUBLIC char *get_parameter(char *s, char **save_ptr);

/**rst**
 *  Extract key=value or key='this value' parameter
 *  Return the value, the key in `key`
 *  The string is modified (nulls inserted)!
**rst**/
PUBLIC char *get_key_value_parameter(char *s, char **key, char **save_ptr);

/**rst**
 *  TRUE if `name` (of `len` bytes, not NUL-terminated) is the name of a
 *  secret: a password, a token, a key... by NAME, for what cannot be
 *  known by its declaration (SDF_SECRET): the free keys of a command that
 *  is forwarded (SDF_WILD_CMD), a config variable, an audit record.
 *  Any case. A name holds one of the parts "passw", "pwd", "passphrase",
 *  "secret", "token", "jwt", "bearer", "authorization", "cookie",
 *  "credential", "salt"; or one of "apikey", "sessionid", "sessionkey",
 *  "authdata" once '_', '-', '.' and blanks are taken out; or one of
 *  "pass", "pin", "otp" as a WHOLE segment, a run of letters and digits
 *  (db_pass, user-pin, sim_pin; not passive, bypass, ping, spinner, otpx);
 *  or "priv" and "key" both (private_key). But not a name with a segment
 *  (split by '_', '-', '.' and blanks) that names something ABOUT a
 *  credential (endpoint, url, domain, path, file, public, count, type,
 *  name, ...: token_endpoint, cookie_domain, jwt_public_keys, pin_count).
 *  "key" and "cert" alone are NOT secrets' names: a key is the key of a
 *  record of timeranger as often as a credential, and a certificate is
 *  public (ssl_certificate_key is a path). An attribute flagged SDF_SECRET
 *  must have a name it takes: gclass_create() refuses the gclass otherwise
 *  (not on the ESP32 port), and so does a command table whose required
 *  secret parameter is followed by another required one. A known effect,
 *  accepted: an ordinary name with a segment pass, pin or otp is a secret's
 *  too (gpio_pin, a `pass` that counts passes, first_pass, sum_sla_pass).
 *  Compared in ASCII, whatever the locale. The one list of the SDK; gobj-js
 *  has the same (its is_secret_name()).
**rst**/
PUBLIC BOOL is_secret_name(const char *name, size_t len);

/**rst**
 *  TRUE if `name` holds a part of a secret's name (the parts of
 *  is_secret_name()), WHATEVER other segment it has: token_endpoint,
 *  api_key_max and token_mode are TRUE here and FALSE for
 *  is_secret_name(). For a record that is kept and must never hold a
 *  secret (the agent's audit log): there a name about a credential
 *  redacted costs nothing, and one that holds a secret in clear does.
**rst**/
PUBLIC BOOL is_secret_name_any(const char *name, size_t len);

/**rst**
 *  A text (a command line) with the value of every "name=value" and every
 *  "name: value" (its name quoted or not: "password": x, bearer: tok)
 *  whose name is a secret's written as "********" (quoted or not; the
 *  "value" of a write-attr whose attribute names a secret too; a scheme and
 *  its credential whole: token=Bearer abc). The name of a "name=value" is
 *  the word before the '=', and also the run of name characters before it,
 *  as in a query string ("https://my-file-server.com/get?token=x&y=1": its
 *  word holds "file", a segment about a credential), and the name as a form
 *  writes it, a part of it in brackets or quotes, %XX decoded
 *  (user[password], user%5Bpassword%5D, t%6Fken); in the word, pass, pin
 *  and otp count only after its last '&', '?' or ';'. The password of the
 *  userinfo of a URL (scheme://user:password@host). A URL or a query
 *  %-encoded inside a value (next=%2Flogin%3Fpassword%3Dx) is read decoded
 *  too, twice at most. And, under any name
 *  or none, a JWT or a JWE ("eyJ...", base64url and a '.' of its own: a JWT
 *  cut by a cap too; "eyJhIjoxfQ." is a header, no JWT) and the credential
 *  after "Bearer " or "Basic " (any case) when it can be one:
 *  quoted, after the scheme doubled, or not a word of prose -- a digit, a
 *  symbol of its own, a byte that is no ASCII, its case mixed, 24
 *  characters or more; for Bearer 8 at least, for Basic a run of base64
 *  that decodes to a "user:password". "the bearer of this letter" is left
 *  as it is. Each rule judges the text as it came, and a run of bytes to
 *  mask is ONE "********". The rest as it is.
 *  A gbmem string to GBMEM_FREE, or NULL when there was nothing to mask.
**rst**/
PUBLIC char *mask_secrets_inline(const char *str);

/**rst**
 *  The bytes of `text` (its `len` bytes, not NUL-terminated) that
 *  mask_secrets_inline() masks, MARKED in `marks`: a map of (len + 7) / 8
 *  bytes, zeroed by the caller, bit i % 8 of byte i / 8 set for byte i.
 *  Marks are only ever set, so a caller can add its own. For a writer of
 *  its own (the agent's audit record) that must hide at least what
 *  mask_secrets_inline() hides, with the same rules. Return the bytes
 *  marked.
**rst**/
PUBLIC size_t mark_secrets_inline(const char *text, size_t len, uint8_t *marks);

/**rst**
 *  `text` (its first `len` bytes) as a log line shows it, CAPPED: masked as
 *  mask_secrets_inline() masks it, and THEN cut to bfsize - 1 bytes (a
 *  whole UTF-8 character) into `bf`. Capped first, a credential that the
 *  cap cut lost its shape and showed ("Bearer abcdefg" of "Bearer
 *  abcdefghijk"). The bytes judged are the cap and 256 more, a credential
 *  that reaches their end masked whatever its shape (a URL authority from
 *  its first ':', '@' or not); the "value" of a write-attr is judged by the
 *  whole text. Return strlen(bf).
**rst**/
PUBLIC size_t mask_secrets_inline_capped(char *bf, size_t bfsize, const char *text, size_t len);

/**rst**
 *  A json as a log or a trace may show it: at any depth, the value of a
 *  key with a secret's name is "********" (whatever its json type; not an
 *  absent one, a null or an empty string), so is the "value" of a dict
 *  whose "attribute" names a secret, and every string, under any key, is
 *  masked as mask_secrets_inline() (a JWT, a "Bearer x", a password=x or a
 *  "token": x in it). A key is judged and copied by all its bytes, a NUL
 *  among them. A key is judged as a NAME, never as a value: a key that is
 *  itself a credential (a dict keyed by tokens, {"eyJ...": 1}) is shown
 *  as it is. Return a NEW reference: a masked copy, or jn itself when
 *  there was nothing to mask. NULL for NULL.
**rst**/
PUBLIC json_t *json_mask_secrets(json_t *jn);

/**rst**
 *  json_mask_secrets() on a budget of `max_bytes` units (json_mask_secrets()
 *  has 4 MB): every node walked costs one unit, a key or a string its bytes
 *  too. Once the budget is spent the walk STOPS: one placeholder,
 *  "<not shown: too large to mask>", stands for the rest of each container
 *  being walked (a "<more>" key in a dict, a last item in a list), never in
 *  clear. A string is walked whole or not shown at all. For a dump of a
 *  few bytes of a kw from a peer: the work is bounded by the cap, not by
 *  what was sent.
**rst**/
PUBLIC json_t *json_mask_secrets_capped(json_t *jn, size_t max_bytes);

/**rst**
 *  The bytes of a traffic dump with the credentials that can be told
 *  soundly written as '*', IN PLACE, the length kept: the value of an HTTP
 *  Cookie, Set-Cookie, Authorization or Proxy-Authorization header at the
 *  start of a line (after the scheme for the last two), of a "name=value",
 *  a json "name": value (or 'name': value) and a name: value whose name is
 *  a secret's (is_secret_name(); a scheme and its credential whole; the
 *  name as a form writes it too: user%5Bpassword%5D=x, 'password'=x), the
 *  password of the userinfo of a URL (scheme://user:password@host) -- in a
 *  URL or a query %-encoded inside a value too, read decoded, twice at
 *  most --, and a JWT or the credential after "Bearer " or "Basic "
 *  wherever they are, as mask_secrets_inline() tells them -- at the END of
 *  the bytes whatever its shape, and a URL authority that reaches it from
 *  its first ':' ('@' or not, a port too): a dump is the first bytes of a
 *  frame, and its end may cut one.
 *  Each rule judges the bytes as they came.
 *  Work on a COPY of what you dump. Return the bytes masked.
**rst**/
PUBLIC size_t mask_secrets_in_text(char *bf, size_t len);

/**rst**
    Split a string by delim returning the list of strings.
    Return filling `list_size` if not null with items size,
    WARNING Remember free with split_free2().
    HACK: No, It does NOT include the empty strings!
**rst**/
PUBLIC const char **split2(const char *str, const char *delim, int *list_size);

/**rst**
    Compare two dotted versions, SEGMENT BY SEGMENT. Returns <0, 0 or >0,
    like strcmp.

    Both '.' and '-' separate, so a release and its revision order together
    ("1.9.0.0-2" is five segments), and a missing segment counts as 0, so
    "7.11" and "7.11.0" are the same version.

    WARNING do not "simplify" this into a single number. The agent used to
    weigh each segment by 1000 and accumulate: "1.9.0.0-2" needs 10^12, which
    overflowed an int and came out NEGATIVE, so the older release won every
    comparison and the agent promoted it back on every restart for eleven
    days on a client node. A wider accumulator only moves the ceiling -- and
    it still assumes every segment stays under 1000, so "1.2000.0" would
    outrank "2.0.0". Comparing segment by segment assumes neither, which is
    what the JS and Python sides of this project already do.
**rst**/
PUBLIC int version_cmp(const char *version1, const char *version2);
PUBLIC void split_free2(const char **list);

/**rst**
    Split string `str` by `delim` chars returning the list of strings.
    Return filling `list_size` if not null with items size,
    WARNING Remember free with split_free3().
    HACK: Yes, It does include the empty strings!
**rst**/
PUBLIC const char **split3(const char *str, const char *delim, int *plist_size);
PUBLIC void split_free3(const char **list);

/**rst**
    Concat two strings or three strings
    WARNING Remember free with str_concat_free().
**rst**/
PUBLIC char *str_concat(const char *str1, const char *str2);
PUBLIC char *str_concat3(const char *str1, const char *str2, const char *str3);
PUBLIC void str_concat_free(char *s);

/**rst**
    Return idx of str in string list.
    Return -1 if not exist
**rst**/
PUBLIC int idx_in_list(const char **list, const char *str, BOOL ignore_case);

/**rst**
    Return TRUE if str is in string list.
**rst**/
PUBLIC BOOL str_in_list(const char **list, const char *str, BOOL ignore_case);
/*
 *  Does `str` match the regular expression `pattern` (regcomp(3) `cflags`)?
 *  Compiles, matches and frees on each call: nothing is kept. A pattern that
 *  does not compile is logged and answers FALSE. It is what CASES_RE uses.
 */
PUBLIC BOOL str_match_regex(const char *str, const char *pattern, int cflags);

/*------------------------------------*
 *  json_config
 *------------------------------------*/
/**rst**

    PUBLIC char *json_config(
        BOOL print_verbose_config,
        BOOL print_final_config,
        const char *fixed_config,
        const char *variable_config,
        const char *config_json_file,
        const char *parameter_config,
        pe_flag_t quit
    );

   Return a malloc'ed string with the final configuration
   of joining the json format input string parameters.

   If there is an error in json format, the function will exit according
   to quit parameter and printing the error

   If ``print_verbose_config`` or ``print_final_config`` is TRUE then
   the function will print the result and will exit(0).

   The json string can contain one-line comments with combination: #^^

   The config is load in next order:

    - fixed_config          string, this config is NOT writable, usually yuno info in main.c
    - variable_config:      string, this config is writable, usually config in main.c
    - config_json_file:     file of file's list, overwriting variable_config, external to main.c
    - parameter_config:     string, overwriting variable_config, usually from command line

    The json string can contain one-line comments with combination: ##^

**rst**/
PUBLIC json_t *json_config(
    BOOL print_verbose_config,      // WARNING, if true will exit(0)
    BOOL print_final_config,        // WARNING, if true will exit(0)
    const char *fixed_config,
    const char *variable_config,
    const char *config_json_file,
    const char *parameter_config,
    pe_flag_t quit                  // What to do in case of error
);

/*------------------------------------*
 *  json_replace_vars
 *------------------------------------*/

/**rst**
    Main API: Replace (^^var^^) or
    custom-delimited variables in jn_dict using jn_vars
**rst**/
PUBLIC json_t *json_replace_var_custom(
    json_t *jn_dict, // owned
    json_t *jn_vars, // owned
    const char *open,
    const char *close
);

/**rst**
    Default version: uses (^^var^^)
**rst**/
PUBLIC json_t *json_replace_var(
    json_t *jn_dict, // owned
    json_t *jn_vars  // owned
);

/*------------------------------------*
 *  ### Json
 *------------------------------------*/

/*
 *  If exclusive then let file opened and return the fd, else close the file
 */
PUBLIC json_t *load_persistent_json(
    hgobj gobj,
    const char *directory,
    const char *filename,
    log_opt_t on_critical_error,
    int *pfd,
    BOOL exclusive,
    BOOL silence  // HACK to silence TRUE you MUST set on_critical_error=LOG_NONE
);

PUBLIC json_t *load_json_from_file(
    hgobj gobj,
    const char *directory,
    const char *filename,
    log_opt_t on_critical_error
);

PUBLIC int save_json_to_file(
    hgobj gobj,
    const char *directory,
    const char *filename,
    int xpermission,
    int rpermission,
    log_opt_t on_critical_error,
    BOOL create,        // Create file if not exists or overwrite.
    BOOL only_read,
    json_t *jn_data     // owned
);

/***************************************************************************
 *
 *  type can be:
 *      str|string,
 *      int|integer,
 *      real,
 *      bool|boolean,
 *      null,
 *      dict|object,
 *      list|array,
 *      time            if default is "now" set the current time
 *
 *  Example:

static json_desc_t jn_xxx_desc[] = {
    // Name         Type        Default
    {"string",      "str",      "",         "10"},  // First item is the pkey
    {"string2",     "str",      "Pepe",     "20"},
    {"integer",     "int",      "0660",     "8"},   // beginning with "0":octal,"x":hexa, others: integer
    {"boolean",     "bool",     "false",    "8"},
    {0}   // HACK important, final null
};
 ***************************************************************************/
typedef struct {
    const char *name;
    const char *type;   // type can be: "str", "int", "real", "bool", "null", "dict", "list", "time"
    const char *defaults;
    const char *fillspace;
} json_desc_t;

PUBLIC json_t *create_json_record(
    hgobj gobj,
    const json_desc_t *json_desc
);

/***************************************************************************
 *
 *  Convert a json record desc to a topic schema
 *
    json_desc
    {
        name: string
        type: string
        defaults: string
        fillspace: string
    }

    schema
    {
        id: string
        header: string
        type: string
        fillspace: integer
    }

 ***************************************************************************/
PUBLIC json_t *json_desc_to_schema(const json_desc_t *json_desc);

/***
 *  Utilities to manage strict ascendant string tables representing bit values of maximum 64 bits.
 *  Convert to json list of strings or a gbuffer with string1|string2|...
 *  The table must be end by NULL
 *  Example:
 *
    typedef enum { // HACK strict ascendant value!, strings in sample_flag_names
        case1       = 0x0001,
        case2       = 0x0002,
        case3       = 0x0004,
    } sample_flag_t;

    const char *sample_flag_names[] = { // Strings of sample_flag_t type
        "case1",
        "case2",
        "case3",
        0
    };

 */
PUBLIC json_t *bits2jn_strlist(
    const char **strings_table,
    uint64_t bits
);
PUBLIC gbuffer_t *bits2gbuffer(
    const char **strings_table,
    uint64_t bits
);

/**
 *  Convert strings
 *      by default separators are "|, "
 *          "s|s|s" or "s s s" or "s,s,s" or any combinations of them
 *  into bits according the string table
 *  The strings table must be end by NULL
*/
PUBLIC uint64_t strings2bits(
    const char **strings_table,
    const char *str,
    const char *separators
);

/**rst**
    Get a the idx of string value in a strings json list.
    Return -1 if not exist
**rst**/
PUBLIC int json_list_str_index(json_t *jn_list, const char *str, BOOL ignore_case);

/**rst**
    Get a integer value from an integers json list search by idx
**rst**/
PUBLIC json_int_t json_list_int(json_t *jn_list, size_t idx);

/**rst**
    Get the idx of integer value in a integers json list.
    Return -1 if not exist
**rst**/
PUBLIC int json_list_int_index(json_t *jn_list, json_int_t value);

/**rst**
    Find a json value in the list.
    Return index or -1 if not found or the index relative to 0.
    WARNING slow function
**rst**/
PUBLIC int json_list_find(json_t *list, json_t *value); // WARNING slow function

/**rst**
 *  Extend array values.
 *  If as_set_type is TRUE then not repeated values (WARNING slow function)
**rst**/
PUBLIC int json_list_update(json_t *list, json_t *other, BOOL as_set_type); // WARNING slow function

/**rst**
 *  Check if a list is a integer range:
 *      - must be a list of two integers (first <= second)
 *  Set first and second values in pfirst or psecond are not null
**rst**/
PUBLIC BOOL json_is_range(json_t *list, json_int_t *pfirst, json_int_t *psecond);

/**rst**
 *  Return a expanded integer range
 *  WARNING slow function, don't use in large ranges
**rst**/
PUBLIC json_t *json_range_list(json_t *list); // WARNING slow function, don't use in large ranges

/**rst**
 *  Build a list (set) with lists of integer ranges.
 *  [[#from, #to], [#from, #to], #integer, #integer, ...] -> list
 *  WARNING: Arrays of two integers are considered range of integers.
 *  Arrays of one or more of two integers are considered individual integers.
 *
 *  Return the json list
**rst**/
PUBLIC json_t *json_listsrange2set( // WARNING function TOO SLOW, use for short ranges
    json_t *listsrange // not owned
);

/**rst**
 *  Update keys and values, recursive through all objects
 *  If overwrite is FALSE then not update existing keys (protected write)
**rst**/
PUBLIC int json_dict_recursive_update(json_t *object, json_t *other, BOOL overwrite);

/**rst**
    Simple json to real
**rst**/
PUBLIC double jn2real(
    json_t *jn_var
);

/**rst**
    Simple json to int
**rst**/
PUBLIC json_int_t jn2integer(
    json_t *jn_var
);

/**rst**
    Simple json to string, WARNING free return with gbmem_free
**rst**/
PUBLIC char *jn2string(
    json_t *jn_var
);

/**rst**
    Simple json to boolean
**rst**/
PUBLIC BOOL jn2bool(
    json_t *jn_var
);

/**rst**
    Only compare str/int/real/bool items
    Complex types are done as matched
    Return lower, iqual, higher (-1, 0, 1), like strcmp
**rst**/
PUBLIC int cmp_two_simple_json(
    json_t *jn_var1,    // NOT owned
    json_t *jn_var2     // NOT owned
);
/**rst**
    Compare two json and return TRUE if they are identical.
**rst**/
PUBLIC BOOL json_is_identical(
    json_t *kw1,    // NOT owned
    json_t *kw2     // NOT owned
);

PUBLIC json_t *anystring2json(const char *bf, size_t len, BOOL verbose);
PUBLIC json_t *anyfile2json(const char *path, BOOL verbose);
PUBLIC json_t *string2json(const char *str, BOOL verbose); /* only [] or {}, old legalstring2json()*/
#define legalstring2json string2json
#define str2json string2json
#define nonlegalstring2json anystring2json

/*
 *  Convert a legal json string to json binary removing comments.
 */
PUBLIC json_t *json_config_string2json(const char *bf, BOOL verbose);

/**rst**
    A member of a json object as json_scan_object_members() finds it in
    the TEXT of the object: offsets into that text, nothing copied.
**rst**/
typedef struct {
    const char *key;        // in: the key of the member to find (keys must differ)
    int count;              // out: times the key is in the object, 0 if absent
    json_type type;         // out: type of its value (when count > 0)
    size_t value_offset;    // out: its value is text + value_offset, value_length bytes
    size_t value_length;
    size_t cut_offset;      // out: remove these bytes and the object is valid without it
    size_t cut_length;      //      (only when count is 1)
} json_member_span_t;

/**rst**
    Scan `text` (`len` bytes, no NUL needed): 0 if it is ONE json object
    that json_loadb(text, len, flags) accepts, -1 if not. `flags` is 0 or
    JSON_ALLOW_NUL. It builds nothing and allocates nothing.
    For each of `members` it says whether the object has that key at its
    top level, and where: of a repeated key, the LAST one, as jansson
    keeps it. With -1 the members are not to be read.
    Logs only a bad parameter: a text that is not json is an answer.
**rst**/
PUBLIC int json_scan_object_members(
    const char *text,
    size_t len,
    size_t flags,
    json_member_span_t *members,    // in/out, NULL when n_members is 0
    int n_members
);

/**rst**
    An item of a json array as json_scan_array_items() finds it in the
    TEXT of the array: offsets into that text, nothing copied.
**rst**/
typedef struct {
    json_type type;         // type of the item
    size_t value_offset;    // the item is text + value_offset, value_length bytes
    size_t value_length;
} json_item_span_t;

/**rst**
    Scan `text` (`len` bytes, no NUL needed): the number of items (0 or
    more) if it is ONE json array that json_loadb(text, len, flags)
    accepts, -1 if not. `flags` is 0 or JSON_ALLOW_NUL. It builds nothing
    and allocates nothing.
    The spans of the first `max_items` items go to `items`; an answer above
    `max_items` says how many to ask for, as snprintf() does. With -1 the
    items are not to be read.
    Logs only a bad parameter: a text that is not json is an answer.
**rst**/
PUBLIC int json_scan_array_items(
    const char *text,
    size_t len,
    size_t flags,
    json_item_span_t *items,        // out, NULL when max_items is 0
    int max_items
);


/**rst**
    Set real precision (use in conversion of json to string functions)
    Return the previous precision
**rst**/
PUBLIC int set_real_precision(int precision);
PUBLIC int get_real_precision(void);


/**rst**
    Any json to indented string
    Remember gbmem_free the returned string
**rst**/
PUBLIC char *json2str(const json_t *jn); // jn not owned

/**rst**
    Any json to ugly (non-tabular) string
    Remember gbmem_free the returned string
**rst**/
PUBLIC char *json2uglystr(const json_t *jn); // jn not owned

/**rst**
    Check all refcounts
**rst**/
PUBLIC int json_check_refcounts(
    json_t *kw, // not owned
    int max_refcount,
    int *result // firstly initalize to 0
);

/**rst**
    What the refcounts of a json say, as a REPORT, logging nothing: the jsons
    held more than `max_refcount` times (0 or less: not asked) and the
    corrupted ones, with the kw path of the first `max_shown`. Corrupted: a
    type jansson does not have, a refcount of 0, or a refcount BELOW the
    truth -- a json reached by the walk more times than its refcount says it
    is held (a cycle whose refcounts are corrupted, a json set with
    json_object_set_new() in two places); its path is where it was reached
    once too many. The root is reached once by the caller, who holds it.
    Each json is walked ONCE, in a loop: a json held in several places (a
    node of a treedb is in its indexes and in the hooks of its parents) is
    reported once, and a cycle (two nodes in each other's hooks) does not
    loop the walk. Its memory: a set of the jsons met, 24 to 48 bytes per
    json, up to 72 while the set doubles, and a frame of 32 bytes per dict or
    list (a scalar takes none); in chunks, so no block grows with the json
    and MAX_BLOCK bounds none. Measured at its peak: 38 bytes per json for a
    list of a million integers, 45 for a dict of 125 000 records, 59 to 72
    at ten thousand jsons (the set just doubled). `truncated` is TRUE when
    the walk stopped short, with no memory left for what it remembers (the
    gbmem ERROR says why): the totals are then of what was walked. A NEW
    json, NULL if `jn` is NULL:

        {"max_refcount": 1, "jsons": 431, "corrupted": 0, "over_max": 27,
         "truncated": false,
         "shown": [{"path": "topics`users`...", "refcount": 2,
                    "fault": "over_max"}, ...]}
**rst**/
PUBLIC json_t *json_refcounts_report(
    json_t *jn, // not owned
    json_int_t max_refcount,
    int max_shown
);

/**rst**
    What is wrong with a json that C reads by its strings, as a short
    phrase, or NULL when nothing is: "a string with a NUL in it" (a json
    decoded with JSON_ALLOW_NUL, as an ievent frame is: C reads a string up
    to its first NUL, so "dx\u0000evil" is "dx"), "a key with a NUL in it",
    or "a json nested deeper than a parser builds" (JSON_PARSER_MAX_DEPTH
    levels: a cycle built with json_object_set() is one). At any depth;
    the json of a peer, which a parser built, is walked once.
**rst**/
PUBLIC const char *json_nul_fault(
    json_t *jn  // not owned
);

/**rst**
    Check deeply the refcount of kw
**rst**/
PUBLIC int json_print_refcounts(
    json_t *jn, // not owned
    int level
);

/**rst**
    Check if a string item are in `list` array:
**rst**/
PUBLIC BOOL json_str_in_list(hgobj gobj, json_t *jn_list, const char *str, BOOL ignore_case);


/*---------------------------------*
 *  ### Walkdir functions
 *---------------------------------*/
typedef enum {
    WD_RECURSIVE            = 0x0001,   /* traverse all tree */
    WD_HIDDENFILES          = 0x0002,   /* show hidden files too */
    WD_ONLY_NAMES           = 0x0004,   /* save only names (without full path) */
    WD_MATCH_DIRECTORY      = 0x0010,   /* if pattern is used on dir names */
    WD_MATCH_REGULAR_FILE   = 0x0020,   /* if pattern is used on regular files */
    WD_MATCH_PIPE           = 0x0040,   /* if pattern is used on pipes */
    WD_MATCH_SYMBOLIC_LINK  = 0x0080,   /* if pattern is used on symbolic links */
    WD_MATCH_SOCKET         = 0x0100,   /* if pattern is used on sockets */
} wd_option;

typedef enum {
    WD_TYPE_DIRECTORY = 1,
    WD_TYPE_REGULAR_FILE,
    WD_TYPE_PIPE,
    WD_TYPE_SYMBOLIC_LINK,
    WD_TYPE_SOCKET,
} wd_found_type;

typedef BOOL (*walkdir_cb)(
    hgobj gobj,
    void *user_data,
    wd_found_type type,     // type found
    char *fullpath,         // directory+filename found
    const char *directory,  // directory of found filename
    char *name,             // dname[256]  filename
    int level,              // level of tree where the file is found
    wd_option opt           // option parameter
);
/*
 *  Walk directory tree calling callback with each file found.
 *  If the callback returns FALSE, the WHOLE walk stops, every level of it
 *  (0 is returned). `pattern` NULL matches every name.
 *  Return standard unix: 0 success, -1 fail (logged): the root cannot be
 *  opened, a directory of the tree cannot be read (readdir() fails), a
 *  SUBdirectory cannot be opened for a transient cause (EMFILE, ENFILE,
 *  ENOMEM, EIO), an entry cannot be stat'ed (other than EACCES, ENOENT),
 *  a path does not fit in PATH_MAX, or the tree is deeper than 1024 levels
 *  (16 on ESP32).
 *  A SUBdirectory that cannot be opened because of EACCES, ENOENT, ENOTDIR
 *  or ELOOP is skipped, with a warning.
 */
PUBLIC int walk_dir_tree(
    hgobj gobj,
    const char *root_dir,
    const char *pattern,
    wd_option opt,
    walkdir_cb cb,
    void *user_data
);

/*
 *  find_files_with_suffix_array
Example of use:

    dir_array_t da;

    find_files_with_suffix_array(
        gobj,
        "/yuneta/store",
        ".json",
        &da
    );
    printf("Found %d files\n", da.count);

    dir_array_sort(&da);

    // Use the array
    for(int i=0; i<da.count; i++) {
        char *filename = da.items[i];
        //...
    }

    dir_array_free(&da);

 */
typedef struct dir_array_s {
    char    **items;
    json_int_t count;
    json_int_t capacity;
} dir_array_t;

/*
 *  find_files_with_suffix_array(), walk_dir_array(), get_ordered_filename_array():
 *  0 on success; -1 (logged) when the directory cannot be opened, cannot be
 *  read (readdir() fails: EIO, ESTALE), an entry cannot be kept (no
 *  memory), a path does not fit in PATH_MAX, or (a walk) a SUBdirectory
 *  cannot be opened for a transient cause (EMFILE, ENFILE, ENOMEM, EIO) or
 *  the tree is deeper than 1024 levels; and then 'da' is EMPTY: a listing
 *  that lost an entry is not the listing of the directory. A walk skips,
 *  with a warning, a SUBdirectory it cannot open because of EACCES, ENOENT,
 *  ENOTDIR or ELOOP. `re` NULL (walk_dir_array, get_ordered_filename_array)
 *  matches every name.
 */
PUBLIC int find_files_with_suffix_array( // Remember to free 'da' with dir_array_free()
    hgobj gobj,
    const char *directory,
    const char *suffix,
    dir_array_t *da
);

PUBLIC void dir_array_sort(
    dir_array_t *da
);

PUBLIC void dir_array_free(
    dir_array_t *da
);

PUBLIC int walk_dir_array( // Remember to free 'da' with dir_array_free()
    hgobj gobj,
    const char *root_dir,
    const char *re, // regular expression
    wd_option opt,
    dir_array_t *da
);

/*
 *  Get ordered full tree filenames of root_dir
Example of use:

    dir_array_t da;

    get_ordered_filename_array(
        gobj,
        "/yuneta/store",
        ".*\\.json",
        WD_MATCH_REGULAR_FILE|WD_ONLY_NAMES,
        &da
    );
    printf("Found %d files\n", da.count);

    // Use the array
    for(int i=0; i<da.count; i++) {
        char *filename = da.items[i];
        //...
    }

    dir_array_free(&da);

 */
PUBLIC int get_ordered_filename_array( // Remember to free 'da' with dir_array_free()
    hgobj gobj,
    const char *root_dir,
    const char *re, // regular expression
    wd_option opt,
    dir_array_t *da
);

/*---------------------------------*
 *  ### Time functions
 *---------------------------------*/
typedef uintmax_t timestamp_t;     // seconds since the epoch, as dates are read and written
#define PRItime PRIuMAX

PUBLIC void show_date_relative( // "2 hours ago", "1 year, 3 months ago", "in the future"
    timestamp_t time,
    char *timebuf,
    int timebufsize
);
PUBLIC int parse_date_basic(const char *date, timestamp_t *timestamp, int *offset);

#define approxidate(s) approxidate_careful((s), NULL)
PUBLIC timestamp_t approxidate_careful(const char *date, int *error_ret);

/*
    approxidate_careful() reads a date as a person types it on a command
    line, against NOW. A text it cannot read is NOW, with *error_ret 1
    (approxidate() has no flag: NOW is all a caller sees). A piece of the
    text that says nothing it knows makes the whole text unreadable.

    Durations back from now: a count and a unit, "ago" is optional, but
    says how long back a count is, so it follows one, with only blanks,
    dots, commas, underscores or comments between them ("1.day.ago", "2
    days (x) ago"; "5 ago", "5 (days) ago" and "1 day 5 ago" are no date):
        "2 hours ago"  "3 days"  "1.day"  "2 days 3 hours ago"  "one week ago"
        short units, attached or not: "1s" "5m" "2h" "1d" "1w" "1M" "1y"
        ("m" is a minute, "M" a month; "1min" "1mo" "2hrs" "3wks" "1yr")
        a minus sign before a count and its unit is read too, after a
        clock time as well: "-1d" "-2 hours" "10:00 -1d" (yesterday 10:00)
        number words zero..ten; "last week", "last month", "last year"
        ("last" goes with a unit or a weekday: "last pm" is no date)
        Months and years are of the calendar: "1 month ago" on Mar 31 is
        Feb 28 (29). A count of days or weeks moves the DAY: with no clock
        time it is 24 hours a day back from now (the time of day of now,
        in the UTC offset of now, or of the zone said), and a clock time,
        noon, midnight or tea is then that time of the day reached. A
        count of hours, minutes or seconds is taken back from the time the
        rest of the text says. So "1 day ago" and "24 hours ago" are the
        same time, but beside noon they are not: "noon 1 day ago" is
        yesterday's noon, and "noon 24 hours ago" 24 hours before the last
        noon that passed (before noon, the day before yesterday's).

    Days and times:
        "now" "today" "yesterday"
        "never" (the epoch, 0) is a whole text: "now never", "never 10:00",
        "never Mon", "never UTC", "never (+0200)" are no date
        "noon" "midnight" "tea" (17:00): of the day the text names ("today
        noon" is today's, ahead of now or not, "yesterday tea", "2 days ago
        noon", "last friday noon", "Oct 1 noon"); with no day named, the
        last one that passed ("noon", "noon 2 hours ago"); a zone after it
        says where: "noon +0200", "noon CEST". A 12 before noon or
        midnight is their hour, right after "at" or with no date before it:
        "12 noon", "Oct 1 at 12 noon", "yesterday 12 midnight"; after a
        date it is the date's ("Oct 12 noon" is October 12, "Oct 1 12
        noon" 2012-10-01, as "Oct 1 12")
        "last friday": the Friday before today; "2 friday" ("2 fridays ago"):
        the one before it. After a month, a day or a year a number before a
        weekday is that date's, the weekday only names it: "Oct 1 2026 Thu"
        is Oct 1 (up to 7.29.3 it was 2026 Thursdays back), "Oct 5 friday"
        Oct 5; in the plural it stays a count ("Oct 1 2 fridays"). Beside
        a date the weekday is not checked: "Oct 5 2026 friday" is Monday,
        Oct 5. A year (4 digits, 1970-9999) before a weekday is a year,
        never a count (up to 7.29.3 "2026 Thu" was 2026 Thursdays back, 38
        years):
        "Oct 1 2026 thursdays" and "2000 mondays ago" are no date (write
        weeks). A weekday names a day, and the text must say it, as a date
        or counted from today ("yesterday Tue", "2 days ago Mon"; a count
        of zero and "now" are today: "0 days ago Wed", "now Wed" on a
        Wednesday): "monday 10:00", "2026 Thu" are no date (up to 7.29.3
        today at 10:00, and today in 2026). Beside a day counted from
        today the weekday must be that day's: on a Wednesday "now Mon",
        "yesterday Wed" and "now 2026 Mon" are no date (up to 7.29.3 today,
        yesterday, and 1988). That day is the one the text counted, in the
        zone said or in the UTC offset of now (days are 24 hours), not the
        local day of the time reached: on Sunday 2026-10-25 at 23:30 CET,
        the night of a change of hour, "yesterday Sat" is Saturday at 23:30
        +0100 (Sunday at 00:30 CEST), and "yesterday Sun" is no date. A
        count of hours is in that frame too: "24 hours ago Sat", said
        then, is Sunday at 00:30 CEST. A
        text says one weekday: "Mon Thu now",
        "Mon Thu, 01 Oct 2026" are no date. A count and its unit, weekday
        or am/pm touch ("2h") or are parted by blanks of any kind ("Oct 1
        10\vpm" is 22:00), dots, commas, underscores or comments ("Oct 1 5
        (CEST) pm" is 17:00 CEST; up to 7.29.3 it was 2005-10-01)
        "10:30"  "10:30:15"  "3pm"  "3:45 PM"  "12am": a clock time of today;
        am/pm is the half of the day of an hour of 12: "15:00 am", "13 pm",
        "0:30 pm", "noon am" and "tea pm" are no date, and so is am/pm with
        no hour ("pm", "today pm", "pm 3", "yesterday am")
        A local time that a change of hour repeats is the first one, with
        the offset in force before the change: in Madrid "2026-10-25
        02:30" is 02:30 +0200, never 02:30 +0100 (write "02:30 CET" or
        "02:30 +0100" for the second one). A local time that a change of
        hour skips is read with that offset too, so it is that many
        minutes after the change: in Madrid "2026-03-29 02:30" is 02:30
        +0100, which is 03:30 +0200. The answer does not depend on what
        was read before it. A day that the zone skips whole is no day
        counted back from today: in Apia, which skipped 2011-12-30, on the
        31st "yesterday noon" and "yesterday 12:30" are no date, and
        "noon" before noon (the last one that passed) is the 29th's
        ("noon -2 hours" its 10:00: a count of hours counts no day); a date
        said is read as any time skipped ("2011-12-30 12:00" is the 31st at
        12:00). The offsets before and after a change are taken a day
        away from the time read: exact for a zone that does not change
        its offset twice in less than 48 hours (tzdata has none since
        1970; a POSIX TZ can, "AAA0BBB-1,J60/0,J61/0", and a time of its
        one day of summer time is read an hour late). The zone is the TZ
        of the process when the text is read, whatever other code did
        before it: a TZ set, changed or unset with setenv() or unsetenv()
        alone is seen, also after other code made libc load another zone
        (localtime(), mktime() and ctime() call tzset(): a line of log
        does), and also when that zone has the names and offsets of the
        local one and other rules (Africa/Cairo and Europe/Athens). So
        tzset() is called before the first look of each text at the local
        zone, TZ set or unset (with TZ unset glibc then looks at
        /etc/localtime: a change of it is seen at the next text). A text
        that says its zone ("2026-10-01T10:00:00Z") or only counts back
        from now ("3 hours ago", "now", epoch seconds) is the same time in
        any zone: it looks at none and costs no tzset(). The price, with
        TZ unset: one stat() of /etc/localtime per text that reads the
        local zone, as for a line of log. TZ=:/etc/localtime takes it
        away, and with it the sight of a change of that file at each
        text (it is seen again after TZ held another zone, as in
        gmtime2timezone())
        "yesterday 15:00"  "3 days 10:00"  "noon yesterday"
        after "at" comes a time of day or a date: "at yesterday", "at
        now", "at today", "at never" are no date
        right after "at", an hour with an 'h' (24 hours, as Spanish and
        French write it): "at 15h" is 15:00, "at 10h30" 10:30 (up to
        7.29.3 15 hours back, and 10 hours back from the 30th), and am/pm
        with it is no date ("at 15h am", "at 12h am"); "15h" anywhere else
        is 15 hours back

    Dates:
        "2026-10-01"  "2026/10/01"  "2026.10.01"  (Y-M-D)
        "10/01/2026"  "1/10/26": M/D/Y first, D/M/Y when M/D is not a date
                      or is more than 10 days ahead ("13/10/2026" is Oct 13)
        "1.10.2026": D.M.Y first; M.D.Y only when D.M.Y is more than 10
                     days ahead and M.D.Y is not: "5.4.2027" is Apr 5,
                     "1.12.2026" (on 2026-10-29) is Jan 12
        With its year and a clock time after it, a date is read as written,
        however far ahead: "1.12.2026 10:00" is Dec 1, "10/01/2027 10:00"
        is Oct 1 (without the clock time, "1.12.2026" more than 10 days
        ahead is Jan 12)
        "2026-10"  "2026/10"  "2026.10": a year and its month (Y-M; the day
                   is today's, as in "Sep 2024"); "10.2026" is no date
        "Oct 1 2026"  "1 Oct 2026"  "October 1, 2026"  "Sep 2024"  "2024"
        A count right after a month name says no day: with no day in the
        text it is no date ("Oct 1 pm", "Jan 1 pm", "Oct 5 days ago", "Oct
        2 fridays"); "Oct 1 3 pm", "1 Oct 3 pm" are read
        "July 5th"  "1st Oct"  "the 5th of July" (ordinals: st, nd, rd, th)
        "01-Oct-2026"  "Oct-01-2026"  "2026-Oct-01"  "2026/Oct/01"
        "01/Oct/2026:10:00:00 +0200" (the log format of web servers)
        "2026-10-01 10:00"  "2026-10-01T10:00:00.123+02:00"  "10:00:00,5"
        "Thu, 01 Oct 2026 10:00:00 +0000"  "Thu Oct 1 10:00:00 2026 +0200"
        "Thu Oct 01 2026 10:00:00 GMT+0200 (CEST)" (Date.toString() of js)
        "20261001T100000"
        Two-digit years: 00-37 are 20xx, 70-99 are 19xx.
        What a date does not say is taken from now: "May 11" is of this
        year, or of the year before when it is more than 10 days ahead.
        A date with no clock time keeps the time of day of now, in the UTC
        offset of now, or of the zone said.

    Zones (a clock time is local when none is given):
        "+0200"  "+02:00"  "+02"  "-0500"  "Z"  "UTC"  "GMT"  "CET"  "CEST"
        "EST"  "PST" ... (an abbreviation names one offset in any season)
        An offset follows a clock time, noon, midnight, tea, epoch seconds
        or a day (a date, "now", "today", a count back): "yesterday
        +0000" as "yesterday UTC", "2026-10-01 -05"; with nothing of them
        before it a sign is no date ("+0200", "+0200 10:00"). With no clock
        time the date is of that zone: "2026-10-01 UTC" is October 1 at
        the time of day of now in UTC; the offset must then be one of a
        zone there is, -12:00 to +14:00 ("now-2026", "yesterday -2300",
        "2026-10-01 +1500", "now (+1500)" are no date). After epoch
        seconds the offset moves nothing, it only says the offset to show
        the time with, and any offset is read ("@1761000000 +1500"), as
        after a clock time ("10:00 +2300"). A clock time with a zone and no
        date is of the day of now in that zone: at 00:30 CEST on
        2026-10-25 (23:30 CET of the 24th) "02:30 CET" is the 24th's.
        A sign that touches digits is an offset right after a clock time,
        as ISO 8601 writes it ("2026-10-01T10:00-05:00", "10:00-0500"),
        and after a clock time (noon, midnight, tea) or epoch seconds said
        before it, where no clock time can follow ("10:00 2026-10-01-0500",
        "@1700000000-0500", "1700000000-0500"). Glued to the digits of a
        date with only a day before it, it is no date ("2026-10-01-10:00",
        "1.10.2026-23": the -10:00 may be a clock time): write "2026-10-01
        -10:00". A minus sign, a count and its unit is a duration, glued
        or not, after a date or a clock time ("2026-10-01-1d" is Sep 30,
        "10:00 2026-10-01-1d" Sep 30 at 10:00, "10:00 -5 hours" 05:00);
        but where an offset can stand, after a clock time, noon, a date or
        a day, a minus sign and four digits is that offset, a unit after
        it or not: "10:00 -0500 hours", "noon -0500 hours", "yesterday
        -0500 hours" and "2026-10-01 -0500 hours" are no date. With
        nothing before it, it is a count ("-0500 hours")
        "GMT+0200"  "UTC-03:00": an offset after GMT or UTC says the zone
        "(CEST)": a zone name in a comment is the zone when no other is
        given ("2026-10-01 10:00:00 (UTC)" is 10:00 UTC); an offset in a
        comment comes first ("(UTC+02:00)", "(GMT-0500)", "(+0200)")

    Epoch seconds:
        "@1700000000"  "1700000000" (9 to 11 digits): a bare number of 12
        digits is a date and a time with no 'T' ("202610011000", write
        "20261001T1000"), no date, and so is one with an offset glued
        ("202610011000-0500"); with "@" up to the year 9999
        ("@202610011000" is the year 8390): "1761000000000" (milliseconds)
        is no date
        "@99999999999999 +0000": with "@" and an offset, no year limit
        (but a value no calendar holds, "@9223372036854775807", is no date)

    Not read (error): "tomorrow", "next friday", "in 3 days",
    "2 days from now" (no time ahead of now), "1.5 hours", a date that is
    not in the calendar ("2026-02-30"), a lone sign or number that is no
    day, month or year ("+5", "-5", "100"), a number alone after "at"
    (or "at the"), of any value: after "at" a person means a time, and a
    number alone says an hour with no half of the day ("Oct 1 at 10", "at
    3": write "at 10:00", "at 3 pm") or no hour ("Oct 1 at 24", "at
    2026"); up to 7.29.3 they were 2010-10-01, the 3rd of the month,
    2024-10-01 and today in 2026. Before a month name it is a day: "at 5
    Oct 2026" and "at 5 of October" are read. Nor is a count back right
    after "at" ("at 5 days", "at 2 fridays ago", "at -1d", "Oct 1 at -2
    days", "at last friday", "at last week"; "at 3 pm" is read), nor
    "at 10.30" and "at 10.30.00" (10:30 and 10:30:00 for a person, October
    30 and 2000-10-30 up to 7.29.3): write "at 10:30". After "at" a date
    of numbers with dots needs its year of 4 digits ("at 1.10.2026"; "at
    1.10.26" may be 01:10:26), or a year and its month ("at 2026.10", as
    "2026.10"). And a plus sign before a duration ("+1d").

    parse_date_basic() reads only a whole date and time, or epoch seconds,
    and returns the offset it was written in (the local one at that time
    when none), in minutes: -1 for anything else.

        parse_date_basic("2026-10-01 10:00:00 +0200", &t, &offset);  // 0, 1790841600, 120
        parse_date_basic("2 days ago", &t, &offset);                 // -1
 */

/*---------------------------------*
 *  ### Utilities functions
 *---------------------------------*/
typedef int (*view_fn_t)(const char *format, ...)JANSSON_ATTRS((format(printf, 1, 2)));
PUBLIC char *hex2bin(char *bf, int bfsize, const char *hex, size_t hex_len, size_t *out_len); // return bf
PUBLIC char *bin2hex(char *bf, int bfsize, const uint8_t *bin, size_t bin_len); // return bf
PUBLIC void tdump(const char *prefix, const uint8_t *s, size_t len, view_fn_t view, int nivel);
PUBLIC json_t *tdump2json(const uint8_t *s, size_t len);
PUBLIC int print_json(const char *label, json_t *jn);
PUBLIC int debug_json(const char *label, json_t *jn, BOOL verbose);
PUBLIC int debug_json2(json_t *jn, const char *format, ...)JANSSON_ATTRS((format(printf, 2, 3)));
PUBLIC char *current_timestamp(char *bf, size_t bfsize); // `bf` must be 90 bytes minimum
PUBLIC char *tm2timestamp(char *bf, int bfsize, struct tm *tm);
PUBLIC char *t2timestamp(char *bf, int bfsize, time_t t, BOOL local);
PUBLIC time_t start_sectimer(time_t seconds);   /* value <=0 will disable the timer */
PUBLIC BOOL   test_sectimer(time_t value);      /* Return TRUE if timer has finish */
PUBLIC uint64_t start_msectimer(uint64_t milliseconds);   /* value <=0 will disable the timer */
PUBLIC BOOL   test_msectimer(uint64_t value);           /* Return TRUE if timer has finish */
PUBLIC uint64_t time_in_milliseconds_monotonic(void); // Return MONOTONIC time in milliseconds
PUBLIC uint64_t start_usectimer(uint64_t microseconds);   /* value <=0 will disable the timer */
PUBLIC BOOL   test_usectimer(uint64_t value);           /* Return TRUE if timer has finish */
PUBLIC uint64_t time_in_microseconds_monotonic(void); // Return MONOTONIC time in microseconds
PUBLIC uint64_t time_in_milliseconds(void);   // Return current **real** time in milliseconds
PUBLIC time_t time_in_seconds(void);       // Return current time in seconds (standard time(&t))

PUBLIC uint64_t cpu_usage(void);
PUBLIC double cpu_usage_percent(
    uint64_t *last_cpu_ticks,
    uint64_t *last_ms
);

PUBLIC uint64_t htonll(uint64_t value); /* Convert a 64-bit integer to network byte order*/
PUBLIC uint64_t ntohll(uint64_t value); /* Convert a 64-bit integer to host byte order */
PUBLIC void list_open_files(void);

PUBLIC time_t gmtime2timezone(time_t t, const char *tz, struct tm *ltm, time_t *offset);
PUBLIC char *formatdate(time_t t, char *bf, int bfsize, const char *format);

/**rst**
   Cuenta cuantos caracteres de 'c' hay en 's'
**rst**/
PUBLIC int count_char(const char *s, char c);

PUBLIC const char *get_hostname(void);

/*
 *  The operating system of this machine, a new json object (yours):
 *  {"id", "name", "version_id", "pretty_name"} of os-release(5), and
 *  {"kernel", "machine"} of uname(2); "" for what the machine does not say.
 *  Each value 64 bytes at most, cut at a whole UTF-8 character (the card of
 *  an agent carries them to its control center).
 */
PUBLIC json_t *get_os_info(void);

// Create a new random uuid, bfsize must be >=37 bytes (used by treedb)
PUBLIC int create_random_uuid(char *bf, int bfsize);

PUBLIC const char *node_uuid(void); // Get the uuid of the machine

PUBLIC BOOL is_metadata_key(const char *key); // Metadata key (variable) has a prefix of 2 underscore
PUBLIC BOOL is_private_key(const char *key); // Private key (variable) has a prefix of 1 underscore

/*------------------------------------*
 *  ### Common protocols
 *------------------------------------*/
/**rst**
   Register a gclass with a communication protocol
**rst**/
PUBLIC int comm_prot_register(gclass_name_t gclass_name, const char *schema);

/**rst**
   Get the gclass name implementing the schema
**rst**/
PUBLIC gclass_name_t comm_prot_get_gclass(const char *schema);

/**rst**
   Free comm_prot register
**rst**/
PUBLIC void comm_prot_free(void);

#ifdef __cplusplus
}
#endif

/*------------------------------------*
 *  ### Daemons
 *------------------------------------*/
PUBLIC int launch_daemon( // Return pid of daemon
    BOOL redirect_stdio_to_null,
    const char *program,
    ...
);

/*
 *  In a forked child, right before its exec: no signal blocked, every
 *  ignored signal back to its default, every fd above stderr closed
 *  but `keep_fd` (-1: none), and the umask of umask_of_children()
 */
PUBLIC void clean_child_before_exec(int keep_fd);

/*
 *  Close every fd of [first, last] (~0U: to the last one) that is open:
 *  close_range(), or on a kernel without it (before 5.9) each one that
 *  /proc/self/fd lists. Nothing is said: a child about to exec, or a
 *  daemon at its start, has nobody to tell.
 */
PUBLIC void close_fd_range(unsigned int first, unsigned int last);

/*------------------------------------*
 *  ### Parse url
 *------------------------------------*/
PUBLIC int parse_url(
    hgobj gobj,
    const char *uri,
    char *schema, size_t schema_size,
    char *host, size_t host_size,
    char *port, size_t port_size,
    char *path, size_t path_size,
    char *query, size_t query_size,
    BOOL no_schema // only host:port
);

/**rst**
   Get the schema of an url
**rst**/
PUBLIC int get_url_schema(
    hgobj gobj,
    const char *uri,
    char *schema, size_t schema_size
);

/*------------------------------------*
 *  ### Debug
 *------------------------------------*/
int init_backtrace_with_backtrace(
    const char *program
);
void show_backtrace_with_backtrace(
    loghandler_fwrite_fn_t fwrite_fn,
    void *h
);

PUBLIC unsigned long free_ram_in_kb(void);
PUBLIC unsigned long total_ram_in_kb(void);

/*
 * Read the command line of a process into a caller-provided buffer.
 *
 * @param bf        Buffer to store the command line
 * @param bfsize    Size of the buffer in bytes (maximum cmd line is ARG_MAX)
 * @param pid       Process ID (use 0 for current process)
 * @return          0 on success, -1 on error (errno set)
 */
PUBLIC int read_process_cmdline(char *bf, size_t bfsize, pid_t pid);

PUBLIC int copyfile(
    const char* source,
    const char* destination,
    int permission,
    BOOL overwrite
);

PUBLIC int set_nonblocking(int fd);
PUBLIC int set_cloexec(int fd); // children must not inherit
PUBLIC char *upper(char *s);
PUBLIC char *lower(char *s);
PUBLIC char *capitalize(char *s);

/*
 *  Set TCP_NODELAY, SO_KEEPALIVE and SO_LINGER options to socket
 */
PUBLIC int set_tcp_socket_options(int fd, int delay); // Set internally in tcp sockets (client and clisrv)

PUBLIC BOOL is_tcp_socket(int fd);
PUBLIC BOOL is_udp_socket(int fd);
PUBLIC int print_socket_address(char *buf, size_t buflen, const struct sockaddr *sa);
PUBLIC int get_peername(char *bf, size_t bfsize, int fd);
PUBLIC int get_sockname(char *bf, size_t bfsize, int fd);

PUBLIC int check_open_fds(void); // return # opened fd's
PUBLIC int print_open_fds(const char *fmt, ...);

/*
 *  The hard limit of open files of this process, down to fs.nr_open when it
 *  is above it (and the soft limit with it, when it is above too). Linux
 *  refuses (EPERM) every setrlimit(RLIMIT_NOFILE) of a process whose hard
 *  limit is above fs.nr_open, also one that only lowers the soft limit, so
 *  neither it nor its children can change their limit; lowering the hard
 *  limit to fs.nr_open is the one change allowed, and costs nothing: no
 *  descriptor is given from fs.nr_open on.
 *  Return 1 if it was lowered, 0 if it was not above (and out of Linux),
 *  -1 if error (logged). `hard_was` and `nr_open` (may be NULL) get the
 *  hard limit found and fs.nr_open; 0 both when they could not be read.
 */
PUBLIC int cap_open_files_limit_to_nr_open(
    hgobj gobj,
    unsigned long long *hard_was,
    unsigned long long *nr_open
);
PUBLIC int get_inotify_self_usage(int *instances, int *watches); // this process; 0 ok, -1 error
PUBLIC int is_yuneta_user(const char *username);

#include <pwd.h>
#include <grp.h>
/*
 * Portable user/group lookup wrappers.
 * In CONFIG_FULLY_STATIC builds these read /etc/passwd and /etc/group
 * directly (no glibc NSS / dlopen). In dynamic builds they delegate to
 * the standard glibc functions.
 */
PUBLIC struct passwd *yuneta_getpwuid(uid_t uid);
PUBLIC struct passwd *yuneta_getpwnam(const char *name);
PUBLIC struct group *yuneta_getgrnam(const char *name);
PUBLIC struct group *yuneta_getgrgid(gid_t gid);
PUBLIC int yuneta_getgrouplist(const char *user, gid_t group, gid_t *groups, int *ngroups);

PUBLIC const char *path_basename(const char *path);
PUBLIC const char *get_yunetas_base(void);
PUBLIC gbuffer_t *source2base64_for_yunetas(
    const char *source,
    char *comment,
    int commentlen
);
PUBLIC gbuffer_t *replace_cli_vars(
    const char *command,
    char *comment,
    int commentlen
);

typedef struct { // WARNING the table must end with {0,0}
    int number;
    char *name;
} number_name_table_t;

PUBLIC int get_number_from_nn_table(const number_name_table_t *table, const char *name);
PUBLIC const char *get_name_from_nn_table(const number_name_table_t *table, int number);

/**rst**
    Return in gmt time range in hours of time t, TZ optional. An hour is
    one of the zone: a change of offset that is no whole hour, or not at a
    whole hour (Australia/Lord_Howe changes by 30 minutes, Pacific/Chatham
    at 02:45), ends one hour and starts the next, which is shorter. A
    negative range counts back. A TZ that libc does not know is UTC, with
    an ERROR, and an end no calendar holds the range {0, 0}, with an ERROR.
    In a zone the cost grows with the years the range covers: a year of
    hours is some 1400 calls of localtime_r(). In UTC it is one step.
**rst**/
PUBLIC time_range_t get_hours_range(time_t t, int range, const char *TZ);

/**rst**
    Return in gmt time range in days of time t, TZ optional. Like the
    weeks, months and years below, a range back past the year 1 is
    proleptic (the year 0 before it), and an end no calendar holds the
    range {0, 0}, with an ERROR.
**rst**/
PUBLIC time_range_t get_days_range(time_t t, int range, const char *TZ);

/**rst**
    Return in gmt time range in weeks of time t, TZ optional
**rst**/
PUBLIC time_range_t get_weeks_range(time_t t, int range, const char *TZ);

/**rst**
    Return in gmt time range in month of time t, TZ optional
**rst**/
PUBLIC time_range_t get_months_range(time_t t, int range, const char *TZ);

/**rst**
    Return in gmt time range in year of time t, TZ optional
**rst**/
PUBLIC time_range_t get_years_range(time_t t, int range, const char *TZ);

/*------------------------------------*
 *  ### Hashing
 *------------------------------------*/
/**rst**
    sha256 of a buffer, standalone (FIPS 180-4), no TLS backend involved.
    `sha256_hex()` writes the 64 lowercase hex chars plus the nul; `bflen`
    must be at least SHA256_HEX_LEN + 1. Return 0 or -1 (error logged).
**rst**/
#define SHA256_DIGEST_LEN   32
#define SHA256_HEX_LEN      64
PUBLIC void sha256_digest(const void *data, size_t len, uint8_t digest[SHA256_DIGEST_LEN]);
PUBLIC int sha256_hex(const void *data, size_t len, char *bf, size_t bflen);

/**rst**
    sha256 of bytes that come in parts (a file read a chunk at a time, data
    that arrives in frames): sha256_init(), sha256_update() for each part,
    sha256_final(). The digest is the one of sha256_digest() over all the
    parts joined; sha256_final_hex() writes it as sha256_hex() does (same
    `bflen`, 0 or -1 with the error logged and the context not spent).
    After a final the context is spent: init it again to hash something
    else. The context holds no memory: nothing to free.
**rst**/
typedef struct {
    uint32_t h[8];
    uint64_t len;           // bytes hashed
    uint8_t block[64];      // bytes not hashed yet, `used` of them
    size_t used;
} sha256_ctx_t;
PUBLIC void sha256_init(sha256_ctx_t *ctx);
PUBLIC void sha256_update(sha256_ctx_t *ctx, const void *data, size_t len);
PUBLIC void sha256_final(sha256_ctx_t *ctx, uint8_t digest[SHA256_DIGEST_LEN]);
PUBLIC int sha256_final_hex(sha256_ctx_t *ctx, char *bf, size_t bflen);
