/****************************************************************************
 *          audit_record.c
 *
 *          What the agent writes to its audit file for one command.
 *
 *          Up to 7.25.4 the record was the command, the date and the WHOLE
 *          kw. On a staging node that was 0.6-1.2 GB on every deploy day: an
 *          install-binary carries the binary as base64 (43 MB for a 32 MB
 *          yuno) THREE times -- in the command text (ycommand puts
 *          `content64=...` inside it), in kw.__command__ and in the
 *          command_stack of kw.__md_iev__ -- about 130 MB per record. And
 *          the GUI's read-only polling wrote ~1 KB of routing metadata
 *          (__md_iev__) per record. And a password (check-user-pwd,
 *          set-user-pwd) was written in clear text.
 *
 *          Now:
 *
 *          - The command word is taken as the command parser takes it: the
 *            first word (blanks are ' ' and '\t'), without its quotes, and
 *            looked up in the command table of the agent, which knows the
 *            case (strcasecmp) and the aliases (EV_WRITE_TTY, "1", ...).
 *            WRITE-TTY, 'write-tty' and EV_WRITE_TTY are write-tty. A word
 *            the table does not know is compared in lower case. The
 *            command carried by command-agent is looked up the same way
 *            (it runs in the agent); the one carried by command-yuno runs
 *            in another yuno, whose table is not known here: lower case.
 *
 *          - A content64 value is never written: it is replaced by
 *            `<N bytes sha256:HEX>`, the size and the sha256 of the DECODED
 *            content (the same as `sha256sum` of the binary on disk). A
 *            value that is not base64 is replaced by
 *            `<N chars, not base64, sha256 of the text:HEX>`. In the record
 *            of a console write (write-tty, also carried by command-agent)
 *            it is `<N bytes>` only: a hash of one keystroke can be read
 *            back with a table of 256 entries.
 *
 *          - A secret given with its key is never written: its value is
 *            replaced by `<redacted>` (one given WITHOUT its key: see the
 *            nested command lines below). A secret is a parameter whose
 *            name holds (any case) one of the parts of is_secret_name()
 *            (helpers.h, the one list of the SDK), or one of its joined
 *            parts once '_', '-', '.' and blanks are taken out, or "priv"
 *            and "key", whatever
 *            else the name holds (is_secret_name_any(): api_key_max and
 *            token_endpoint too, which the traces show; up to 7.25.21 the
 *            record wrote them in clear):
 *            password, user_passw, client_secret, access_token, api_key,
 *            x-api-key, http_cookie, private_key, ... (see its lists in
 *            helpers.c for why each one is there). And a parameter that a
 *            command of the agent declares SDF_SECRET, whatever its name:
 *            its name is a secret's in the record of any command
 *            (is_declared_secret()). `key64` of install-cert, the private
 *            key of a certificate, has no secret's name: up to 7.34.57 it
 *            was written in clear. And the
 *            `value` of a write-attr whose `attribute` has such a name (any
 *            case, in the text, in the kw, in a kw string, or in the same
 *            json object; with its json escapes decoded: api\u005fkey).
 *            And whatever mask_secrets_inline() masks in a string, by the
 *            same rules and the same function (mark_secrets_inline() of
 *            helpers.h, each run of what it marks as one `<redacted>`): a
 *            JWT or a JWE (eyJ, base64url and a '.'; a '.' after it, the end
 *            of a sentence, is not its own), the credential after "Bearer"
 *            or "Basic", a name: value of a secret's name (X-Auth-Token: x,
 *            bearer: tok), a name=value to the next word= (password=correct
 *            horse battery). Up to 7.26.9 the audit had a JWT of its own,
 *            three parts exactly, and a JWE was written in clear. And on top
 *            of them, its own readings, stricter than the SDK's: the word
 *            after "Bearer " whatever it is (the SDK leaves prose: "the
 *            bearer of this letter"), and after
 *            "Basic " a base64 run of "user:password" inside a word.
 *
 *          - Both apply everywhere in the record: to a kw key of that name
 *            at any depth, and inside any string (the command text,
 *            __command__, the `command` carried by command-yuno, a json
 *            given as text) to `name=value` (quoted or not, blanks around
 *            the `=` as the command parser allows) and to `"name": value`
 *            (the name of a json key is read with its escapes: "\u0070"
 *            is "p"). The value of a `name=value` secret is its whole WORD,
 *            the shell's way: quoted pieces with their blanks, a \" inside
 *            "..." and the shell's '\'' (password="a\" S",
 *            password='it'\''s S'). A json string value of a secret goes to
 *            its own closing quote, also beyond a '...' that the first "'"
 *            of the string would end ('{"password":"it's S"}').
 *            And inside a json text given inside a json text,
 *            whose quotes are escaped ({"cfg":"{\"password\":\"x\"}"}),
 *            at any depth up to MAX_ESCAPE_LEVELS: a quoted run with a
 *            backslash is scanned again with its escapes decoded (see
 *            scan_escaped_run()). Deeper, such a run is not written: its
 *            size and sha256 only. Whatever quotes come before it (a stray
 *            quote, a "..." parameter: every quote begins a run), and when
 *            no run holds it whole (the parser's "..." ends at its first
 *            \", or it has no quote of its own: '{\"password\":\"x\"}'):
 *            its key is then read by its shape (\"name\": with the
 *            backslashes of its level, the whole string back to the quote
 *            of that level: \"secret key\" is a secret) and its value
 *            taken with the quotes of that level. What the audit sees as text is judged as text,
 *            whatever the parser does with it later.
 *
 *          - A word with no key in a NESTED command line is not written:
 *            `<...>`. The line carried by command-yuno / command-agent
 *            (their `command`, in the text, quoted or not, or in the kw),
 *            and the command the agent then forwards (its kw holds the
 *            wrapper's line in __command__), run under a parser whose
 *            table the agent does not know, and a bare word can be a
 *            secret given without its key: `command-yuno ...
 *            command=set-user-pwd username=bob hunter2` is written
 *            `... username=bob <...>` (up to 7.30.26 hunter2 was written
 *            in clear). A key=value stays; a word ending in '=' or "=="
 *            (a password in base64) is no key. The cost: a positional id
 *            of a nested line is `<...>` too (`kill-yuno <...>`). A
 *            command sent to the agent itself keeps its words. The
 *            command name of a nested line, and the command word of any
 *            record, is `<...>` when it holds a blank, a quote or a
 *            backslash (its own enclosing quotes apart): in its quotes a
 *            whole line is one word (command="'set-user-pwd username=bob
 *            <password>'"), written whole up to 7.30.26. And the words
 *            of a nested line are the shell's (word_end()), while its
 *            parser takes no '\' as an escape and a quote only where a
 *            value begins: from the first word the two cut otherwise
 *            (x=''\'' <password>, x=a' <password>', x='a'<password>), the
 *            rest of that line is `<...>` (up to 7.30.26 the bare word
 *            inside it was written in clear). What is compared is where
 *            the two END a word: a value that does not begin with a quote
 *            is cut by the parser at the first blank, so with no blank in
 *            it (a json without quotes of its own, record={"id":"x"}) it
 *            is read alike and written. See mask_nested_line(),
 *            word_read_alike() and command_word().
 *
 *          - A word with the shell's '\'' in it (a '\' before a "'"), or
 *            with a quoted piece closed and another one opened right after
 *            it (the quote splice '"'"', its twin "'"'", '"'<s>'"',
 *            'a''b'), fails closed,
 *            nested or not: from it on the line is `<...>`, its key kept.
 *            Json has no such thing and the parser takes no '\' as an
 *            escape: nobody can tell which quote opens a string, and the
 *            json reader paired them otherwise, so `update-node
 *            record='{'\''password'\'':'\''<s>'\''}'` and `update-node
 *            record='{'"'"'password'"'"':'"'"'<s>'"'"'}'` were written with
 *            <s> in clear (7.30.26). A quote of one kind inside a value
 *            quoted with the other (note="it's") is no switch. The value of
 *            a secret's own key keeps its whole shell word, redacted. See
 *            has_shell_quote() and mask_shell_quote_words().
 *
 *          - A KEY with quotes in it is judged as the shell reads it, without
 *            them: p'a'ssword=<s> and 'p'assword=<s> are password=<s>, and
 *            '{"p'a'ssword":"<s>"}' is {"password":"<s>"}, while the parser
 *            keeps the quotes and the scan judged the word after the last
 *            one ("ssword"): written with <s> in clear (7.30.26). A
 *            key=value word whose key is a secret's without its quotes fails
 *            closed, from it on `<...>`; a json key is judged without its
 *            quotes, and with the bytes before its string when they are
 *            glued to it ("pass"word":), and its value is redacted. A quote
 *            in a key that is no secret's, or in a value, is kept. See
 *            key_kind(), has_quoted_secret_key() and scan_json_member().
 *
 *          - The scan of a string is ONE pass, in linear time: a value
 *            inside a quoted value is followed with a small stack of
 *            regions (MAX_REGIONS), and the key of a json member is the
 *            last string seen before its ':'. The only recursion is one
 *            level for each level of escaped json (a quoted run with a
 *            backslash, decoded), at most MAX_ESCAPE_LEVELS deep, each
 *            level scanned in one pass and charged to the budget. The audit
 *            runs before the parser and the authz, on the text that any
 *            peer sends: a scan that went one level of recursion deeper
 *            for each '=' in a run without blanks (O(n^2) time, O(n)
 *            stack) would crash the agent with 150 000 '=' in one
 *            command. And the work of one record has a cap
 *            (AUDIT_SCAN_BUDGET bytes scanned): a string beyond it is not
 *            scanned and not written, only its size and its sha256:
 *            `<N bytes, not scanned, sha256:HEX>`, and for the command
 *            text its first word before that.
 *
 *          - __md_iev__ is not written. In its place, `source`:
 *              {
 *                  "console_purpose": "<if any>",
 *                  "hops": [   // one per inter-yuno hop, nearest first
 *                      {"role": src_role, "yuno": src_yuno,
 *                       "service": src_service, "user": user, "host": host}
 *                  ]
 *              }
 *            and `user` at the top: kw.__username__ (the end user), or the
 *            user of the nearest hop. The peer address of the channel is
 *            not in the kw and is not looked up. A field of a hop that is
 *            not a string is written as "" and logged as a WARNING (it is
 *            data of a peer). These strings, and the console name of a
 *            console write, are data of a peer too: each one is redacted
 *            like any other string, and one longer than
 *            AUDIT_PEER_FIELD_MAX is written as its size and sha256. One
 *            that is not UTF-8 is written as "" with a WARNING. A text
 *            whose redaction cannot be allocated is never written as it
 *            came: `<not written: no memory to redact it>` instead.
 *            __command__ is dropped when it repeats the command text.
 *
 *          - A read-only command is recorded as {command, date, user} and
 *            nothing else. The command tables declare no read-only
 *            property (their flags are 0, SDF_WILD_CMD or SDF_AUTHZ_X,
 *            and AUTHZ_X means "needs the execute permission" for reads and
 *            writes alike), so the list is by NAME: see read_only_prefixes[]
 *            and read_only_commands[]. A command with a `__reset__` value
 *            (stats=__reset__ resets the counters) is a write.
 *            command-yuno / command-agent are judged by the command they
 *            carry, taken where their handler takes it: the last
 *            top-level `command=` of the text, else kw.command. The key
 *            EXACTLY `command`: the parser matches a key of the text in any
 *            case, but it stores the value under the key as typed, and the
 *            handler reads kw["command"]. So `COMMAND=list-yunos` is not the
 *            command that runs: a text or kw key `command` in another case
 *            makes the record full (never read-only). That command is
 *            named in the record. The same for `name` and `content64` of a
 *            console write.
 *            Commands that read files of the node (read-file, read-json,
 *            read-binary-file), check a password (check-user-pwd) or open
 *            something (open-list, open-treedb, ...) keep the full record.
 *
 *          - A console write (write-tty: one command for each keystroke of
 *            ycommand, ycli and gui_agent) keeps only the FACT: who, when,
 *            which console, how many writes and bytes. Nothing of what is
 *            typed. See audit_tty_command().
 *
 *          The kw of the caller is never modified.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "audit_record.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CONTENT64_KEY   "content64"
#define REDACTED        "<redacted>"
#define RESET_VALUE     "__reset__"
#define TTY_WRITE       "write-tty"
#define CLOSE_CONSOLE   "close-console"

/*
 *  The bytes scanned for one record (all its strings). An install-binary of
 *  a 96 MB binary (128 MB of base64) is still scanned: its record says the
 *  size and the sha256 of the binary.
 */
#define AUDIT_SCAN_BUDGET   (128*1024*1024)

/*
 *  Quoted values inside quoted values that the scan follows. Deeper, the
 *  scan goes on over the text all the same (nothing is left unscanned):
 *  only the end of a value is then the end of the outer one.
 */
#define MAX_REGIONS     16

/*
 *  Levels of a json text inside a json text (quotes escaped once more at
 *  each level) that the scan decodes. A quoted run with a backslash below
 *  the last level is not written: its size and sha256 only.
 */
#define MAX_ESCAPE_LEVELS   8

/*
 *  How far back a json key glued to the bytes before its string
 *  ("pass"word":) is read: a secret's name is short, and the scan stays
 *  linear
 */
#define GLUED_KEY_MAX   128

/*
 *  A key with quotes in it longer than this is not read again without its
 *  quotes (key_kind()): it is judged a secret's. No cap on the bytes judged
 *  could be sound, a secret's name is found anywhere in a key
 *  (<200 x>_password), and the copy and the second judgment made a crafted
 *  line of 4 MB 2.4 times slower to audit (7.30.26).
 */
#define QUOTED_KEY_MAX  128

/*
 *  A string of the routing of a peer (a field of a hop, the user, the
 *  console purpose, the console name) is written redacted, and up to this
 *  size: a longer one is not scanned and not written, its size and sha256
 *  only.
 */
#define AUDIT_PEER_FIELD_MAX    1024

/*
 *  Written in place of a text whose redaction could not be allocated:
 *  never the text itself, it may hold what was to be redacted
 */
#define NOT_WRITTEN_NO_MEMORY   "<not written: no memory to redact it>"

/*
 *  Written in place of a word that may be a secret given without its key
 *  (see mask_nested_line()), and of a command word that is no name (see
 *  command_word())
 */
#define BARE_WORD       "<...>"

/*
 *  Read-only commands, by name
 */
PRIVATE const char *read_only_prefixes[] = {
    "list-",    // list-yunos, list-binaries, list-keys, list-jwk, ...
    "view-",    // view-config, view-attrs, view-cert, ...
    "get-",     // get-node, get-page, get-global-trace, ...
    "info-",    // info-cpus, info-mem, ...
    "dir-",     // dir-logs, dir-realms, ...
    0
};
PRIVATE const char *read_only_commands[] = {
    "help", "authzs", "ping", "node-uuid", "can-execute",
    "top", "top-services", "services",
    "stats", "stats-agent", "stats-yuno", "authzs-yuno",     // a __reset__ makes them writes
    "treedbs", "treedb-info", "topics", "desc", "descs", "system-schema", "schema-file",
    "saved-schema", "diff-schema", "jtree",
    "nodes", "node", "instances", "hooks", "links", "parents", "children", "pkey2s",
    "snaps", "snap-content",
    "print-role", "print-tranger", "check-json", "check-realm",
    "cert-expiry-status", "cert-sync-status", "global-variables",
    "running-keys", "running-bin",
    "users", "accesses", "roles", "user-roles", "user-authzs",
    0
};

/*
 *  Commands that carry another command in their `command` parameter
 */
#define COMMAND_AGENT   "command-agent"
#define COMMAND_YUNO    "command-yuno"

/*
 *  A parameter with a secret's name is a secret: is_secret_name_any() of
 *  helpers.h, on the one list of the SDK
 */

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef enum {
    KEY_PLAIN = 0,
    KEY_CONTENT64,
    KEY_SECRET,
} key_kind_t;

/*
 *  A value of a json text decoded from a quoted run that reaches the end
 *  of that text (see redact_param_value())
 */
typedef enum {
    CUT_NONE = 0,
    CUT_PARAM_EMPTY,        // `key=` at the end: the value is all after the run
    CUT_PARAM_TAIL,         // `key=va` at the end: the value goes on after the run
    CUT_PARAM_WORD,         // `key='a'` at the end: its word can go on after the run
    CUT_JSON_EMPTY,         // `"key":` at the end
} cut_t;

typedef struct {
    const sdata_desc_t *command_table;  // whose SDF_SECRET parameters are secrets, NULL: by name only
    BOOL tty;               // content64 of a console write: its size only
    BOOL value_is_secret;   // write-attr of a secret attribute: `value` is a secret
    size_t budget;          // bytes that can still be scanned for this record
    int escape_level;       // the json text being scanned is inside this many quoted runs
    cut_t cut;              // how the last value of the decoded text was cut by its end
    key_kind_t cut_kind;
    BOOL no_memory;         // a redaction could not be allocated: the text is not written
    const uint8_t *inherited_marks; // for the next redact_text(): what the text around marks in it
} redact_ctx_t;

/*
 *  The copy of a text being redacted. Made at the first change only.
 */
typedef struct {
    const char *text;
    size_t text_len;        // the bytes of `text` (and of `marks`)
    const char *from;       // next byte of `text` still to copy
    char *out;
    size_t out_len;
    size_t out_size;
    size_t redacted_end;    // out_len after the last REDACTED written: one follows none
    const uint8_t *marks;   // the bytes of `text` that mask_secrets_inline() masks, NULL: none
    BOOL no_memory;
    BOOL broken;            // a replacement behind the copy (never): nothing is written
    redact_ctx_t *ctx;
} redact_scan_t;

/*
 *  The state of the scan of one string
 */
typedef struct {
    const char *end;        // the end of the text
    const char *lo;         // the region: where a key can begin
    const char *hi;         //   and where a value ends (its closing quote)
    int depth;
    const char *region_begin[MAX_REGIONS];
    const char *region_end[MAX_REGIONS];
    const char *q_last;     // the last '"' not escaped, and the one before:
    const char *q_prev;     //   a json key is the string between them
    const char *eq_last;    // the last '"' escaped (an odd run of '\' before
    const char *eq_prev;    //   it), and the one before, with their runs:
    size_t eq_last_r;       //   an escaped json key is the string between
    size_t eq_prev_r;       //   two of the same run (see scan_json_member())
    size_t backslashes;     // the run of '\' just before the current byte
    const char *run_end;    // the closing '"' of the last quoted run looked at
} scan_state_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE char *redact_text(const char *text, size_t len, redact_ctx_t *ctx);
PRIVATE json_t *peer_field(const char *text);
PRIVATE char *not_scanned_text(const char *text, size_t len);
PRIVATE json_t *redacted_copy(json_t *jn, redact_ctx_t *ctx);
PRIVATE const char *scan_escaped_run(redact_scan_t *sc, scan_state_t *st, const char *q, BOOL value_run);
PRIVATE BOOL is_marked_byte(redact_scan_t *sc, const char *p);
PRIVATE const char *redact_json_value(
    redact_scan_t *sc,
    key_kind_t kind,
    const char *v,
    const char *bound,
    size_t n
);

/***************************************************************************
 *  The descriptor of the command `word` (a word without blanks), found as
 *  command_get_cmd_desc() finds it: the same order, any case, an alias
 *  first when the command has no json_fn. Without its copy of the text
 *  and with a look at the first letter before the compare: the audit
 *  runs it twice for every command (test_audit_record checks that both
 *  answer the same).
 ***************************************************************************/
PRIVATE BOOL same_word(const char *name, const char *word, int first)
{
    return (tolower((unsigned char)name[0]) == first && strcasecmp(name, word) == 0)?
        TRUE: FALSE;
}

PRIVATE BOOL alias_matches(const char **alias, const char *word, int first)
{
    while(alias && *alias) {
        if(same_word(*alias, word, first)) {
            return TRUE;
        }
        alias++;
    }
    return FALSE;
}

PRIVATE const sdata_desc_t *find_command_in_table(const sdata_desc_t *command_table, const char *word)
{
    int first = tolower((unsigned char)word[0]);
    const sdata_desc_t *pcmd = command_table;
    while(pcmd->name) {
        BOOL alias_checked = FALSE;
        if(!pcmd->json_fn && pcmd->alias) {
            alias_checked = TRUE;
            if(alias_matches(pcmd->alias, word, first)) {
                return pcmd;
            }
        }
        if(same_word(pcmd->name, word, first)) {
            return pcmd;
        }
        if(!alias_checked && alias_matches(pcmd->alias, word, first)) {
            return pcmd;
        }
        pcmd++;
    }
    return NULL;
}

/*
 *  The last words looked up: a few commands come again and again (the
 *  polling of a GUI, the keystrokes of a console). The tables are static
 *  arrays of the gclasses, so an answer stays valid.
 */
#define LOOKUP_CACHE_SIZE   16

typedef struct {
    const sdata_desc_t *command_table;
    char word[64];
    const sdata_desc_t *cmd_desc;
} lookup_cache_t;

PRIVATE lookup_cache_t lookup_cache[LOOKUP_CACHE_SIZE];   // one place for each hash of a word

PRIVATE const sdata_desc_t *find_command(const sdata_desc_t *command_table, const char *word)
{
    size_t len = strlen(word);
    if(len >= sizeof(lookup_cache[0].word)) {
        return find_command_in_table(command_table, word);
    }
    unsigned hash = (unsigned)len;
    for(size_t i=0; i<len; i++) {
        hash = hash*31 + (unsigned char)word[i];
    }
    lookup_cache_t *c = &lookup_cache[hash % LOOKUP_CACHE_SIZE];
    if(c->command_table == command_table && strcmp(c->word, word) == 0) {
        return c->cmd_desc;
    }
    const sdata_desc_t *cmd_desc = find_command_in_table(command_table, word);
    c->command_table = command_table;
    memcpy(c->word, word, len + 1);
    c->cmd_desc = cmd_desc;
    return cmd_desc;
}

/***************************************************************************
 *  TRUE if [s, e) holds a blank, a quote or a backslash: no command name
 ***************************************************************************/
PRIVATE BOOL is_no_name(const char *s, const char *e)
{
    for(const char *p = s; p < e; p++) {
        if(*p == ' ' || *p == '\t' || *p == '\'' || *p == '"' || *p == '\\') {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The command word of a text, taken as the command parser takes it
 *  (get_parameter(), then command_get_cmd_desc()): the first word after
 *  ' ' and '\t', without its quotes if they close, looked up in the
 *  command table (any case, aliases). The name of the command if the
 *  table knows it, else the word in lower case. A word with a blank, a
 *  quote or a backslash in it is BARE_WORD: in its own quotes a whole
 *  line is one word ('set-user-pwd username=bob <password>'), and it is
 *  written after "command=" in the record of a wrapper (up to 7.30.26 the
 *  password was written there).
 ***************************************************************************/
PRIVATE void command_word(
    const char *text,
    const sdata_desc_t *command_table,
    char *bf,
    size_t bfsize
)
{
    const char *s = text;
    while(*s == ' ' || *s == '\t') {
        s++;
    }
    const char *e = NULL;
    if(*s == '\'' || *s == '"') {
        const char *q = strchr(s + 1, *s);
        if(q) {
            e = q;
            s++;
        }
    }
    if(!e) {
        e = s;
        while(*e && *e != ' ' && *e != '\t') {
            e++;
        }
    }

    if(is_no_name(s, e)) {
        snprintf(bf, bfsize, "%s", BARE_WORD);
        return;
    }
    size_t len = (size_t)(e - s);
    if(len >= bfsize) {
        len = bfsize - 1;   // not a command name: the parser does not know it either
    }
    memcpy(bf, s, len);
    bf[len] = 0;

    if(command_table && len > 0) {
        const sdata_desc_t *cmd_desc = find_command(command_table, bf);
        if(cmd_desc && cmd_desc->name) {
            size_t name_len = strlen(cmd_desc->name);
            if(name_len >= bfsize) {
                name_len = bfsize - 1;
            }
            memcpy(bf, cmd_desc->name, name_len);
            bf[name_len] = 0;
            return;
        }
    }
    for(size_t i=0; i<len; i++) {
        bf[i] = (char)tolower((unsigned char)bf[i]);
    }
}

/***************************************************************************
 *  The value of the top-level parameter `name` of a command text, as the
 *  handler gets it: get_parameter() for the command, then
 *  get_key_value_parameter(), the last one wins. The key EXACTLY `name`:
 *  build_cmd_kw() stores a value under the key as typed, and the handler
 *  reads the exact key. `*other_case` (optional): the value of the last
 *  key that is `name` in another case (COMMAND=...), a value the handler
 *  does not read, else NULL. NULL if absent. Free the results with
 *  gbmem_free().
 ***************************************************************************/
PRIVATE char *text_param(const char *text, const char *name, char **other_case)
{
    if(other_case) {
        *other_case = NULL;
    }
    if(!strchr(text, '=')) {
        return NULL;
    }
    char *copy = gbmem_strdup(text);
    if(!copy) {
        return NULL;    // Error already logged
    }
    char *p = copy;
    get_parameter(p, &p);   // the command

    const char *found = NULL;
    const char *found_other_case = NULL;
    char *key;
    char *value;
    while((value = get_key_value_parameter(p, &key, &p))) {
        if(!key) {
            break;
        }
        if(strcmp(key, name) == 0) {
            found = value;
        } else if(strcasecmp(key, name) == 0) {
            found_other_case = value;
        }
    }
    char *ret = found? gbmem_strdup(found): NULL;
    if(other_case && found_other_case) {
        *other_case = gbmem_strdup(found_other_case);
    }
    gbmem_free(copy);
    return ret;
}

/***************************************************************************
 *  The string value of `name`, as the command parser takes it: the text
 *  first, else the kw. NULL if none. Free with gbmem_free().
 ***************************************************************************/
PRIVATE char *param_value(const char *command, json_t *kw, const char *name)
{
    char *value = text_param(command, name, NULL);
    if(value) {
        return value;
    }
    json_t *jn_value = json_is_object(kw)? json_object_get(kw, name): NULL;
    if(json_is_string(jn_value)) {
        return gbmem_strdup(json_string_value(jn_value));
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL name_in_list(const char *s, const char **list)
{
    for(int i=0; list[i]; i++) {
        if(strcmp(s, list[i]) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

PRIVATE BOOL verb_is_read_only(const char *verb)
{
    for(int i=0; read_only_prefixes[i]; i++) {
        if(strncmp(verb, read_only_prefixes[i], strlen(read_only_prefixes[i])) == 0) {
            return TRUE;
        }
    }
    return name_in_list(verb, read_only_commands);
}

PRIVATE BOOL is_wrapper(const char *verb)
{
    return (strcmp(verb, COMMAND_AGENT) == 0 || strcmp(verb, COMMAND_YUNO) == 0)? TRUE: FALSE;
}

/***************************************************************************
 *  The command carried by a wrapper (command-yuno, command-agent), "" if
 *  none. Where the handler takes it: the text wins over the kw, the key
 *  exactly `command`.
 *  `other_bf`: the word of a command under a key `command` in another
 *  case (COMMAND=..., in the text or in the kw), "" if none. It does not
 *  run, but it is judged all the same: its presence makes the record full
 *  (see command_is_read_only()), and a write-tty there hides its
 *  keystroke (the redaction is stricter than the parser, never looser).
 *  command-agent runs it in the agent: looked up in its table.
 ***************************************************************************/
PRIVATE void inner_command(
    const char *command,
    json_t *kw,
    const char *verb,
    const sdata_desc_t *command_table,
    char *bf,
    size_t bfsize,
    BOOL *in_text,
    char *other_bf,
    size_t other_bfsize,
    BOOL *other_case
)
{
    const sdata_desc_t *table = (strcmp(verb, COMMAND_AGENT) == 0)? command_table: NULL;

    *bf = 0;
    *in_text = FALSE;
    *other_bf = 0;
    *other_case = FALSE;

    char *value_other_case = NULL;
    char *value = text_param(command, "command", &value_other_case);
    if(value_other_case) {
        *other_case = TRUE;
        command_word(value_other_case, table, other_bf, other_bfsize);
        gbmem_free(value_other_case);
    }
    if(json_is_object(kw)) {
        const char *key;
        json_t *jn_value;
        json_object_foreach(kw, key, jn_value) {
            if(strcmp(key, "command") != 0 && strcasecmp(key, "command") == 0) {
                *other_case = TRUE;
                if(!*other_bf && json_is_string(jn_value)) {
                    command_word(json_string_value(jn_value), table, other_bf, other_bfsize);
                }
            }
        }
    }

    if(value) {
        *in_text = TRUE;
        command_word(value, table, bf, bfsize);
        gbmem_free(value);
        return;
    }
    json_t *jn_inner = json_is_object(kw)? json_object_get(kw, "command"): NULL;
    if(json_is_string(jn_inner)) {
        command_word(json_string_value(jn_inner), table, bf, bfsize);
    }
}

/***************************************************************************
 *  TRUE if a `__reset__` value is in the text or in a top-level string of
 *  the kw: `stats=__reset__` resets counters, it is a write
 ***************************************************************************/
PRIVATE BOOL has_reset(const char *command, json_t *kw)
{
    if(strstr(command, RESET_VALUE)) {
        return TRUE;
    }
    if(!json_is_object(kw)) {
        return FALSE;
    }
    const char *key;
    json_t *value;
    json_object_foreach(kw, key, value) {
        if(json_is_string(value) && strstr(json_string_value(value), RESET_VALUE)) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The kind of a key of a kw (`content64`, a secret name, or plain), in any
 *  case; ascii_lower() is the case folding of the text scanner too.
 ***************************************************************************/
PRIVATE char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z')? (char)(c + ('a' - 'A')): c;
}

/*
 *  The parameters that a command table declares SDF_SECRET and whose name
 *  is no secret's (the others is_secret_name_any() knows). Of every command
 *  of the table, not of the one recorded: a command can carry another one.
 *  Made once for a table (a static array of its gclass): a peer can send a
 *  text with millions of keys.
 */
#define DECLARED_SECRETS_MAX    32

typedef struct {
    const sdata_desc_t *command_table;
    size_t n;
    BOOL full;          // more than the names kept: every key is a secret's
    const char *names[DECLARED_SECRETS_MAX];
} declared_secrets_t;

PRIVATE declared_secrets_t declared_secrets;

PRIVATE BOOL name_is_kept(const declared_secrets_t *d, const char *key, size_t len)
{
    for(size_t i=0; i<d->n; i++) {
        if(strlen(d->names[i]) == len && strncasecmp(d->names[i], key, len) == 0) {
            return TRUE;    // any case, as the parser takes a key
        }
    }
    return FALSE;
}

PRIVATE void make_declared_secrets(declared_secrets_t *d, const sdata_desc_t *command_table)
{
    memset(d, 0, sizeof(*d));
    d->command_table = command_table;
    for(const sdata_desc_t *pcmd = command_table; pcmd->name; pcmd++) {
        for(const sdata_desc_t *pm = pcmd->schema; pm && pm->name; pm++) {
            size_t len = strlen(pm->name);
            if(!(pm->flag & SDF_SECRET) || is_secret_name_any(pm->name, len) ||
                    strcasecmp(pm->name, CONTENT64_KEY) == 0 || name_is_kept(d, pm->name, len)) {
                continue;
            }
            if(d->n >= DECLARED_SECRETS_MAX) {
                d->full = TRUE;
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "Audit: too many secret parameters in the command table, no value is written",
                    "max",          "%d", DECLARED_SECRETS_MAX,
                    NULL
                );
                return;
            }
            d->names[d->n++] = pm->name;
        }
    }
}

PRIVATE BOOL is_declared_secret(const char *key, size_t len, const sdata_desc_t *command_table)
{
    if(!command_table || len == 0) {
        return FALSE;
    }
    if(declared_secrets.command_table != command_table) {
        make_declared_secrets(&declared_secrets, command_table);
    }
    return declared_secrets.full || name_is_kept(&declared_secrets, key, len);
}

PRIVATE key_kind_t key_kind_as_is(const char *key, size_t len, const redact_ctx_t *ctx)
{
    if(len == strlen(CONTENT64_KEY) && strncasecmp(key, CONTENT64_KEY, len) == 0) {
        return KEY_CONTENT64;
    }
    if(is_secret_name_any(key, len) || is_declared_secret(key, len, ctx->command_table)) {
        return KEY_SECRET;
    }
    if(ctx->value_is_secret && len == 5 && strncasecmp(key, "value", 5) == 0) {
        return KEY_SECRET;
    }
    return KEY_PLAIN;
}

/*
 *  A key with quotes in it is judged as written and, if that is plain,
 *  with its quotes removed: that is the key the shell reads
 *  (p'a'ssword=x is password=x, and so is the json member "p'a'ssword"
 *  of '{"p'a'ssword":"x"}').
 */
PRIVATE key_kind_t key_kind(const char *key, size_t len, const redact_ctx_t *ctx)
{
    key_kind_t kind = key_kind_as_is(key, len, ctx);
    if(kind != KEY_PLAIN || (!memchr(key, '\'', len) && !memchr(key, '"', len))) {
        return kind;
    }
    if(len > QUOTED_KEY_MAX) {
        return KEY_SECRET;  // Fails closed, see QUOTED_KEY_MAX
    }
    char *bf = gbmem_malloc(len + 1);
    if(!bf) {
        return KEY_SECRET;  // Error already logged. Never write what cannot be judged
    }
    size_t n = 0;
    for(size_t i = 0; i < len; i++) {
        if(key[i] != '\'' && key[i] != '"') {
            bf[n++] = key[i];
        }
    }
    kind = key_kind_as_is(bf, n, ctx);
    gbmem_free(bf);
    return kind;
}

/***************************************************************************
 *  The kind of a json key written in a text: its escapes are decoded
 *  first ("pass\u0077ord" is "password"). A \u of a code point that is
 *  not ASCII becomes a byte that no secret name holds.
 ***************************************************************************/
PRIVATE int hex_value(char c)
{
    if(c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    if(c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

/*
 *  The 4 hex digits of a \u at s[i] (s[i] is the 'u'), -1 if they are not
 */
PRIVATE int u_escape_code(const char *s, size_t len, size_t i)
{
    if(i + 4 >= len) {
        return -1;
    }
    int code = 0;
    for(int h=1; h<=4; h++) {
        int v = hex_value(s[i+h]);
        if(v < 0) {
            return -1;
        }
        code = code*16 + v;
    }
    return code;
}

PRIVATE size_t put_utf8(char *out, unsigned code)
{
    if(code < 0x80) {
        out[0] = (char)code;
        return 1;
    }
    if(code < 0x800) {
        out[0] = (char)(0xC0 | (code >> 6));
        out[1] = (char)(0x80 | (code & 0x3F));
        return 2;
    }
    if(code < 0x10000) {
        out[0] = (char)(0xE0 | (code >> 12));
        out[1] = (char)(0x80 | ((code >> 6) & 0x3F));
        out[2] = (char)(0x80 | (code & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (code >> 18));
    out[1] = (char)(0x80 | ((code >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((code >> 6) & 0x3F));
    out[3] = (char)(0x80 | (code & 0x3F));
    return 4;
}

#define REPLACEMENT_CHAR    0xFFFD

/*
 *  The text of a json string with its escapes decoded, leniently (it is
 *  scanned, not validated): an escape that json does not know stays as it
 *  is, backslash and char (the shell's \' of password='it'\''s S': taken
 *  as "'" it would make a different word of the value, and the rest of
 *  the secret would be written), a \u
 *  without 4 hex digits is "u", a code point that is not ASCII is written
 *  in UTF-8, and a lone surrogate and \u0000 as U+FFFD (the text stays a
 *  C string). `out` holds `len` + 1 bytes: a decoded text is never longer.
 *  Return its length.
 */
PRIVATE size_t json_unescape_marked(
    const char *s,
    size_t len,
    char *out,
    redact_scan_t *sc,
    uint8_t *out_marks
)
{
    size_t n = 0;
    for(size_t i=0; i<len; i++) {
        size_t i0 = i;
        size_t n0 = n;
        char c = s[i];
        if(c != '\\' || i + 1 >= len) {
            out[n++] = c;
        } else {
            char e = s[++i];
            switch(e) {
                case 'b':
                    out[n++] = '\b';
                    break;
                case 'f':
                    out[n++] = '\f';
                    break;
                case 'n':
                    out[n++] = '\n';
                    break;
                case 'r':
                    out[n++] = '\r';
                    break;
                case 't':
                    out[n++] = '\t';
                    break;
                case 'u':
                    {
                        int code = u_escape_code(s, len, i);
                        if(code < 0) {
                            out[n++] = e;
                            break;
                        }
                        i += 4;
                        unsigned cp = (unsigned)code;
                        if(cp >= 0xD800 && cp <= 0xDBFF && i + 2 < len &&
                                s[i+1] == '\\' && s[i+2] == 'u') {
                            int low = u_escape_code(s, len, i + 2);
                            if(low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + ((unsigned)low - 0xDC00);
                                i += 6;
                            }
                        }
                        if(cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) {
                            cp = REPLACEMENT_CHAR;
                        }
                        n += put_utf8(out + n, cp);
                    }
                    break;
                case '"':
                case '\\':
                case '/':
                    out[n++] = e;
                    break;
                default:    // not a json escape: as it is (n+2 <= i+1, in place too)
                    out[n++] = '\\';
                    out[n++] = e;
                    break;
            }
        }
        if(out_marks) {
            /*
             *  A byte decoded from bytes of which one is marked is marked
             */
            for(size_t k=i0; k<=i && k<len; k++) {
                if(is_marked_byte(sc, s + k)) {
                    for(size_t j=n0; j<n; j++) {
                        out_marks[j >> 3] |= (uint8_t)(1u << (j & 7));
                    }
                    break;
                }
            }
        }
    }
    out[n] = 0;
    return n;
}

PRIVATE size_t json_unescape(const char *s, size_t len, char *out)
{
    return json_unescape_marked(s, len, out, NULL, NULL);
}

PRIVATE key_kind_t json_key_kind(const char *key, size_t len, const redact_ctx_t *ctx)
{
    if(!memchr(key, '\\', len)) {
        return key_kind(key, len, ctx);
    }

    char *bf = gbmem_malloc(len + 1);
    if(!bf) {
        return KEY_SECRET;  // Error already logged. Never write what cannot be judged
    }
    /*
     *  A key of a json text N levels deep has its escapes written N times
     *  ("pass\\u0077ord" two levels down): decoded while a backslash is
     *  left. A decoded text is never longer: in place.
     */
    memcpy(bf, key, len);
    size_t n = len;
    for(int level=0; level<=MAX_ESCAPE_LEVELS && memchr(bf, '\\', n); level++) {
        size_t n2 = json_unescape(bf, n, bf);
        if(n2 == n) {
            break;  // only escapes that json does not know are left
        }
        n = n2;
    }
    key_kind_t kind = key_kind(bf, n, ctx);
    gbmem_free(bf);
    return kind;
}

/***************************************************************************
 *  TRUE if a write-attr names a secret attribute (its `value` is then a
 *  secret): `attribute=<name>` or `"attribute": "<name>"` (the key in any
 *  case, blanks and quotes around, escaped or not), anywhere in the text, or
 *  kw.attribute. One pass over the text, and when it holds a "\u", one
 *  more over it with its json escapes decoded, for each level of them (at
 *  most MAX_ESCAPE_LEVELS): "api\u005fkey" is api_key, and so is
 *  "api\\u005fkey" one json text down; "attr\u0069bute" is the key too.
 *  A name read only up to its first '\' would let the value of such a
 *  write-attr be written.
 ***************************************************************************/
#define ATTRIBUTE_KEY   "attribute"
#define ATTRIBUTE_AROUND " \t'\"\\"    // blanks, quotes and the backslashes of an escaped json

PRIVATE BOOL kw_names_secret_attribute(json_t *kw)
{
    if(!json_is_object(kw)) {
        return FALSE;
    }
    const char *key;
    json_t *value;
    json_object_foreach(kw, key, value) {
        if((key[0] == 'a' || key[0] == 'A') && strcasecmp(key, ATTRIBUTE_KEY) == 0 &&
                json_is_string(value) &&
                is_secret_name_any(json_string_value(value), json_string_length(value))) {
            return TRUE;
        }
    }
    return FALSE;
}

/*
 *  The first `word` (lower case, ASCII case folded) from `p`, whole before
 *  `end`. Not strcasestr(): it reads to the NUL, and a sanitizer reads it
 *  to the NUL at each call, which made the scan below quadratic.
 */
PRIVATE const char *find_word_nocase(const char *p, const char *end, const char *word, size_t word_len)
{
    for(; p + word_len <= end; p++) {
        if(ascii_lower(*p) != word[0]) {
            continue;
        }
        size_t i = 1;
        while(i < word_len && ascii_lower(p[i]) == word[i]) {
            i++;
        }
        if(i == word_len) {
            return p;
        }
    }
    return NULL;
}

PRIVATE BOOL text_names_secret_attribute(const char *text, size_t len)
{
    size_t key_len = strlen(ATTRIBUTE_KEY);
    const char *end = text + strnlen(text, len);   // a nul ends the text
    const char *p = text;
    while(p + key_len <= end && (p = find_word_nocase(p, end, ATTRIBUTE_KEY, key_len)) != NULL) {
        const char *v = p + key_len;
        while(v < end && strchr(ATTRIBUTE_AROUND, *v)) {
            v++;
        }
        if(v >= end || (*v != '=' && *v != ':')) {
            p = v;
            continue;
        }
        v++;
        while(v < end && strchr(ATTRIBUTE_AROUND, *v)) {
            v++;
        }
        const char *e = v;
        while(e < end && !strchr(" \t'\",}\\", *e)) {
            e++;
        }
        if(is_secret_name_any(v, (size_t)(e - v))) {
            return TRUE;
        }
        p = (e > p)? e: p + 1;
    }
    return FALSE;
}

PRIVATE BOOL names_secret_attribute(const char *text, size_t len, json_t *kw)
{
    if(kw_names_secret_attribute(kw)) {
        return TRUE;
    }
    if(text_names_secret_attribute(text, len)) {
        return TRUE;
    }
    if(!memmem(text, len, "\\u", 2)) {
        return FALSE;   // the pass above reads a name around its quotes and backslashes
    }

    char *bf = gbmem_malloc(len + 1);
    if(!bf) {
        return TRUE;    // Error already logged. Never write what cannot be judged
    }
    memcpy(bf, text, len);
    bf[len] = 0;
    size_t n = len;
    BOOL found = FALSE;
    for(int level=0; level<=MAX_ESCAPE_LEVELS && !found && memchr(bf, '\\', n); level++) {
        size_t n2 = json_unescape(bf, n, bf);
        if(n2 == n) {
            break;  // only escapes that json does not know are left
        }
        n = n2;
        found = text_names_secret_attribute(bf, n);
    }
    gbmem_free(bf);
    return found;
}

/***************************************************************************
 *  TRUE if the command is read-only (by name, see the header)
 ***************************************************************************/
PRIVATE BOOL command_is_read_only(
    const char *command,
    json_t *kw,
    const char *verb,
    BOOL wrapper,
    const char *inner,
    BOOL inner_other_case
)
{
    if(has_reset(command, kw)) {
        return FALSE;
    }
    if(wrapper) {
        if(!*inner || is_wrapper(inner) || inner_other_case) {
            return FALSE;
        }
        return verb_is_read_only(inner);
    }
    return verb_is_read_only(verb);
}

/***************************************************************************
 *  Decode a base64 value, strictly and without a log: NULL if it is not
 *  base64 (the value comes from a peer; the command handler says its own
 *  error). Blanks are skipped, as the decoder of the handlers does.
 *  Free the result with gbmem_free().
 ***************************************************************************/
PRIVATE int b64_value(char c)
{
    if(c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if(c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if(c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if(c == '+') {
        return 62;
    }
    if(c == '/') {
        return 63;
    }
    return -1;
}

/*
 *  The decoded size of a base64 value, -1 if it is not base64
 */
PRIVATE ssize_t base64_decoded_size(const char *s, size_t len)
{
    size_t count = 0;
    size_t pads = 0;
    int last = 0;   // the value of the last character before the padding
    for(size_t i=0; i<len; i++) {
        char c = s[i];
        if(isspace((unsigned char)c)) {
            continue;
        }
        if(c == '=') {
            pads++;
            if(pads > 2) {
                return -1;
            }
        } else {
            last = b64_value(c);
            if(pads > 0 || last < 0) {
                return -1;  // a character after the padding, or not of base64
            }
        }
        count++;
    }
    if(count == 0 || (count % 4) != 0) {
        return -1;
    }
    if((pads == 2 && (last & 0x0F)) || (pads == 1 && (last & 0x03))) {
        return -1;  // bits after the last byte: refused by the decoder of the handlers too
    }
    return (ssize_t)((count / 4) * 3 - pads);
}

PRIVATE uint8_t *base64_decode(const char *s, size_t len, size_t *out_len)
{
    ssize_t size = base64_decoded_size(s, len);
    if(size < 0) {
        return NULL;
    }
    uint8_t *out = gbmem_malloc((size_t)size + 1);
    if(!out) {
        return NULL;    // Error already logged
    }
    size_t n = 0;
    uint32_t acc = 0;
    int bits = 0;
    for(size_t i=0; i<len; i++) {
        int v = b64_value(s[i]);
        if(v < 0) {
            continue;   // a blank or the padding
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if(bits >= 8) {
            bits -= 8;
            if(n < (size_t)size) {
                out[n++] = (uint8_t)(acc >> bits);
            }
        }
    }
    *out_len = n;
    return out;
}

/***************************************************************************
 *  What a content64 value becomes in the record
 ***************************************************************************/
PRIVATE void content64_summary(
    const char *value,
    size_t len,
    BOOL tty,
    char *bf,
    size_t bfsize
)
{
    char hex[SHA256_HEX_LEN + 1];

    if(tty) {
        ssize_t size = base64_decoded_size(value, len);
        if(size >= 0) {
            snprintf(bf, bfsize, "<%zd bytes>", size);
        } else {
            snprintf(bf, bfsize, "<%zu chars, not base64>", len);
        }
        return;
    }

    size_t n = 0;
    uint8_t *binary = base64_decode(value, len, &n);
    if(binary) {
        sha256_hex(binary, n, hex, sizeof(hex));
        snprintf(bf, bfsize, "<%zu bytes sha256:%s>", n, hex);
        gbmem_free(binary);
        return;
    }
    sha256_hex(value, len, hex, sizeof(hex));
    snprintf(bf, bfsize, "<%zu chars, not base64, sha256 of the text:%s>", len, hex);
}


/***************************************************************************
 *  The copy of a text: append
 ***************************************************************************/
PRIVATE void out_append(redact_scan_t *sc, const char *data, size_t len)
{
    if(sc->no_memory || len == 0) {
        return;
    }
    if(sc->out_len + len + 1 > sc->out_size) {
        size_t size = sc->out_size? sc->out_size: 256;
        while(size < sc->out_len + len + 1) {
            size *= 2;
        }
        char *p = gbmem_realloc(sc->out, size);
        if(!p) {
            sc->no_memory = TRUE;   // Error already logged
            return;
        }
        sc->out = p;
        sc->out_size = size;
    }
    memcpy(sc->out + sc->out_len, data, len);
    sc->out_len += len;
    sc->out[sc->out_len] = 0;
}

/*
 *  REDACTED, once: right after another one it is not written again (the
 *  scan's value and the run of mask_secrets_inline() around it)
 */
PRIVATE void out_append_redacted(redact_scan_t *sc)
{
    if(sc->out_len > 0 && sc->out_len == sc->redacted_end) {
        return;
    }
    out_append(sc, REDACTED, strlen(REDACTED));
    sc->redacted_end = sc->out_len;
}

/*
 *  The bytes [from, to) of the text as they are written: each run of the
 *  ones mask_secrets_inline() masks as REDACTED (sc->marks). A quote that
 *  begins or ends a run (with its backslashes: \") is written as it is, as
 *  the audit keeps the quotes of every value it redacts
 *  (password='<redacted>'): mask_secrets_inline() masks a quoted value
 *  with its quotes.
 */
PRIVATE BOOL is_marked_byte(redact_scan_t *sc, const char *p)
{
    if(!sc->marks || p < sc->text || p >= sc->text + sc->text_len) {
        return FALSE;
    }
    size_t i = (size_t)(p - sc->text);
    return (sc->marks[i >> 3] & (1u << (i & 7)))? TRUE: FALSE;
}

PRIVATE BOOL is_quote(char c)
{
    return (c == '"' || c == '\'')? TRUE: FALSE;
}

PRIVATE void out_append_text(redact_scan_t *sc, const char *from, const char *to)
{
    const char *p = from;
    while(p < to) {
        const char *q = p;
        if(!is_marked_byte(sc, p)) {
            while(q < to && !is_marked_byte(sc, q)) {
                q++;
            }
            out_append(sc, p, (size_t)(q - p));
            p = q;
            continue;
        }
        while(q < to && is_marked_byte(sc, q)) {
            q++;
        }
        const char *b = p;
        const char *e = q;
        if(!is_marked_byte(sc, p - 1)) {
            /*
             *  The quote that opens the run, escaped or not (\"two words\")
             */
            const char *t = b;
            while(t < e && *t == '\\') {
                t++;
            }
            if(t < e && is_quote(*t)) {
                b = t + 1;
            }
        }
        if(!is_marked_byte(sc, q) && e > b && is_quote(e[-1])) {
            e--;    // the quote that closes it, and its backslashes
            while(e > b && e[-1] == '\\') {
                e--;
            }
        }
        out_append(sc, p, (size_t)(b - p));
        if(e > b || (!is_marked_byte(sc, p - 1) && !is_marked_byte(sc, q))) {
            out_append_redacted(sc);    // and inside an empty quoted value: ''
        }
        out_append(sc, e, (size_t)(q - e));
        p = q;
    }
}

/*
 *  Copy the text up to `p`. Every scan replaces ahead of what was
 *  copied: a `p` behind it is a broken invariant, and then the text is
 *  not written at all (it may hold what was to be redacted).
 */
PRIVATE BOOL out_copy_upto(redact_scan_t *sc, const char *p)
{
    if(p < sc->from) {
        if(!sc->broken) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "audit scan: a replacement behind the copy",
                "offset",       "%zu", (size_t)(p - sc->text),
                "from",         "%zu", (size_t)(sc->from - sc->text),
                NULL
            );
        }
        sc->broken = TRUE;
        return FALSE;
    }
    out_append_text(sc, sc->from, p);
    return TRUE;
}

/*
 *  Replace the bytes [begin, end) of the text by `replacement`
 */
PRIVATE void out_replace(
    redact_scan_t *sc,
    const char *begin,
    const char *end,
    const char *replacement
)
{
    if(end < begin || !out_copy_upto(sc, begin)) {
        sc->broken = TRUE;  // Error already logged (or a value that ends before it begins: never)
        return;
    }
    if(strcmp(replacement, REDACTED) == 0) {
        out_append_redacted(sc);
    } else {
        out_append(sc, replacement, strlen(replacement));
    }
    sc->from = end;
}

/*
 *  The replacement of a value of this kind
 */
PRIVATE void replace_value(
    redact_scan_t *sc,
    key_kind_t kind,
    const char *begin,
    const char *end
)
{
    if(kind == KEY_CONTENT64) {
        char summary[SHA256_HEX_LEN + 128];
        content64_summary(begin, (size_t)(end - begin), sc->ctx->tty, summary, sizeof(summary));
        out_replace(sc, begin, end, summary);
    } else {
        out_replace(sc, begin, end, REDACTED);
    }
}

/***************************************************************************
 *  The scan jumped over a value: what came before is no json key
 ***************************************************************************/
PRIVATE void forget_quotes(scan_state_t *st)
{
    st->q_last = NULL;
    st->q_prev = NULL;
    st->eq_last = NULL;
    st->eq_prev = NULL;
    st->eq_last_r = 0;
    st->eq_prev_r = 0;
    st->backslashes = 0;
}

PRIVATE BOOL is_blank(char c)
{
    return (c == ' ' || c == '\t')? TRUE: FALSE;
}

/***************************************************************************
 *  A json text inside a json text has its quotes escaped once more at
 *  each level: a quote of level 0 is `"`, of level 1 `\"`, of level 2
 *  `\\\"`: n = 2^L - 1 backslashes. Inside a string of level n, a quote
 *  with r backslashes before it closes the string when r % (2n+2) == n
 *  (the other r are a quote or a backslash of a deeper level), and one
 *  with fewer than n closes the string AROUND it.
 ***************************************************************************/
PRIVATE size_t backslashes_before(const char *lo, const char *p)
{
    size_t r = 0;
    while(p > lo && p[-1] == '\\') {
        p--;
        r++;
    }
    return r;
}

/*
 *  The end of the text of a string of level `n` that begins at `s` (the
 *  backslashes of its closing quote are not its text), and in `next`
 *  where the scan goes on. Never closed: `bound`.
 */
PRIVATE const char *level_string_end(const char *s, const char *bound, size_t n, const char **next)
{
    size_t r = 0;
    for(const char *e = s; e < bound; e++) {
        if(*e == '\\') {
            r++;
            continue;
        }
        if(*e == '"') {
            if(r < n) {
                *next = e - r;      // the string around it ends: so does this one
                return e - r;
            }
            if((r % (2*n + 2)) == n) {
                *next = e + 1;
                return e - n;
            }
        }
        r = 0;
    }
    *next = bound;
    return bound;
}

/*
 *  The end of an object or a list of level `n` that begins at `v`
 */
PRIVATE const char *level_container_end(const char *v, const char *bound, size_t n)
{
    int depth = 0;
    BOOL in_string = FALSE;
    size_t r = 0;
    for(const char *e = v; e < bound; e++) {
        char c = *e;
        if(c == '\\') {
            r++;
            continue;
        }
        if(c == '"') {
            if(r < n) {
                return e - r;       // the string around it ends
            }
            if((r % (2*n + 2)) == n) {
                in_string = in_string? FALSE: TRUE;
            }
            r = 0;
            continue;
        }
        r = 0;
        if(in_string) {
            continue;
        }
        if(c == '{' || c == '[') {
            depth++;
        } else if(c == '}' || c == ']') {
            depth--;
            if(depth == 0) {
                return e + 1;
            }
        }
    }
    return bound;
}

/*
 *  Redact the value of a json member at `v` (after its ':'), whose key's
 *  quotes are of level `n`: a string (the quotes stay), an object or a
 *  list (up to the bracket that closes it), or a scalar. Return where the
 *  scan goes on.
 */
#define MAX_QUOTE_BACKSLASHES   63

PRIVATE const char *redact_json_value(
    redact_scan_t *sc,
    key_kind_t kind,
    const char *v,
    const char *bound,
    size_t n
)
{
    while(v < bound && isspace((unsigned char)*v)) {
        v++;
    }
    if(v >= bound) {
        return bound;
    }

    size_t r = 0;
    while(v + r < bound && v[r] == '\\') {
        r++;
    }
    if(v + r < bound && v[r] == '"') {
        /*
         *  Of level r: an escaped key whose value is not escaped (a run cut
         *  where the escaped json is not whole) is still a value
         */
        const char *next;
        const char *e = level_string_end(v + r + 1, bound, r, &next);
        replace_value(sc, kind, v + r + 1, e);
        return next;
    }

    const char *e = v;
    if(r == 0 && (*v == '{' || *v == '[')) {
        e = level_container_end(v, bound, n);
    } else {
        const char *ends = n? ",}] \t\r\n\\\"": ",}] \t\r\n";
        while(e < bound && !strchr(ends, *e)) {
            e++;
        }
        if(e == v) {
            return v;
        }
    }

    /*
     *  A string in place of it, with the quotes of its level
     */
    char replacement[2*MAX_QUOTE_BACKSLASHES + sizeof(REDACTED) + 3];
    size_t len = 0;
    size_t nq = (n <= MAX_QUOTE_BACKSLASHES)? n: 0;
    for(int side=0; side<2; side++) {
        for(size_t i=0; i<nq; i++) {
            replacement[len++] = '\\';
        }
        replacement[len++] = '"';
        if(side == 0) {
            memcpy(replacement + len, REDACTED, strlen(REDACTED));
            len += strlen(REDACTED);
        }
    }
    replacement[len] = 0;
    out_replace(sc, v, e, replacement);
    return e;
}

/*
 *  A byte of the name of a json key read without its quotes paired (the
 *  backslash: its \u escapes)
 */
PRIVATE BOOL is_key_byte(char c)
{
    return (isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.' || c == '\\')? TRUE: FALSE;
}

/***************************************************************************
 *  The closing quote of the quoted value at `v` ('...' or "..."), NULL if
 *  there is none before `bound`. Inside "..." a quote with an odd run of
 *  '\' before it is escaped (password="a\" S"); inside '...' nothing is.
 ***************************************************************************/
PRIVATE const char *closing_quote(const char *v, const char *bound)
{
    char quote = *v;
    size_t r = 0;
    for(const char *e = v + 1; e < bound; e++) {
        if(*e == quote && (quote == '\'' || (r % 2) == 0)) {
            return e;
        }
        r = (*e == '\\')? r + 1: 0;
    }
    return NULL;
}

/*
 *  The end of the word that goes on at `p`, up to a blank, the shell's
 *  way: a quoted piece is taken whole (blanks included), and a '\' takes
 *  the byte after it. So the shell's quote inside a quoted value,
 *  password='it'\''s S', is ONE word. In `last_quote` the closing quote of
 *  its last piece when the word ends with it, else NULL. A piece never
 *  closed goes to `bound`.
 */
PRIVATE const char *word_end(const char *p, const char *bound, const char **last_quote)
{
    *last_quote = NULL;
    while(p < bound && !is_blank(*p)) {
        *last_quote = NULL;
        if(*p == '\\') {
            p += (p + 1 < bound)? 2: 1;
        } else if(*p == '\'' || *p == '"') {
            const char *q = closing_quote(p, bound);
            if(!q) {
                return bound;
            }
            *last_quote = q;
            p = q + 1;
        } else {
            p++;
        }
    }
    return p;
}

/*
 *  A word that ends at the quote closing its region goes on beyond it
 *  when a byte of a word follows that quote: the quote is in the word
 *  (x="a password='a'"b S"'c T'"). Before a blank, a json separator or the
 *  end, it closes the region and the word (command="... password='S'" n=1).
 */
PRIVATE BOOL word_goes_on(const char *quote, const char *end)
{
    return (quote + 1 < end && !is_blank(quote[1]) && !strchr(",:}]", quote[1]))? TRUE: FALSE;
}

PRIVATE const char *word_beyond_region(scan_state_t *st, const char *w, const char **last_quote)
{
    if(st->depth > 0 && w == st->hi && w < st->end && word_goes_on(w, st->end)) {
        return word_end(w, st->end, last_quote);
    }
    return w;
}

/***************************************************************************
 *  The value at `v` of a secret or a content64 parameter (see
 *  scan_param()): its whole word, the shell's way (see word_end()), not
 *  what the parser would take. A quoted value that ended at the first
 *  quote of its kind, escaped or not, would let a quote inside a secret
 *  leave the rest of it in the record (password="a\" S",
 *  password='it'\''s S'). In a json text decoded from a quoted run
 *  (escape_level > 0), a value that reaches the end of the text can go on
 *  after the run's closing quote: the run is the text between two
 *  quotes, not always a string (x" token="S T"). Nothing of it here: it
 *  is left to the level above, which sees the key too (ctx->cut). Some of
 *  it here: redacted, and the level above redacts the rest. A quoted piece
 *  that closes at the very end is whole here, but its word can go on
 *  after the run all the same (a stray quote began the run, and the quote
 *  that ended it is in the word: x" \ token='a'"b S"): the level above
 *  goes on after the run's quote (see CUT_PARAM_WORD in
 *  scan_escaped_run()).
 *  Return where the scan goes on.
 ***************************************************************************/
PRIVATE const char *redact_param_value(
    redact_scan_t *sc,
    scan_state_t *st,
    key_kind_t kind,
    const char *v
)
{
    if(v >= st->end && sc->ctx->escape_level > 0) {
        sc->ctx->cut = CUT_PARAM_EMPTY;
        sc->ctx->cut_kind = kind;
        forget_quotes(st);
        return st->end;
    }

    const char *hi = st->hi;
    if(v == st->hi && st->depth > 0 && v < st->end && (*v == '\'' || *v == '"')) {
        hi = st->end;   // the quote that closes the region opens the value
    }
    size_t r = 0;
    while(v + r < hi && v[r] == '\\') {
        r++;
    }

    const char *v_begin;
    const char *v_end;
    const char *next;
    cut_t cut = CUT_NONE;
    if(v < hi && (*v == '\'' || *v == '"')) {
        /*
         *  Up to its own quote even beyond the region (see scan_param()),
         *  and on to the end of its word: in the region when that quote is
         *  in it, else in the text
         */
        const char *q = closing_quote(v, st->end);
        v_begin = v + 1;
        if(!q) {
            v_end = st->end;
            next = st->end;
            cut = CUT_PARAM_TAIL;
        } else {
            const char *last_quote;
            const char *w = word_end(q + 1, (q < st->hi)? st->hi: st->end, &last_quote);
            w = word_beyond_region(st, w, &last_quote);
            if(w == q + 1) {
                v_end = q;
                last_quote = q;
            } else {
                v_end = last_quote? last_quote: w;
            }
            next = w;
            if(w >= st->end) {
                cut = last_quote? CUT_PARAM_WORD: CUT_PARAM_TAIL;
            }
        }
    } else if(r % 2 == 1 && v + r < st->end && v[r] == '"') {
        v_begin = v + r + 1;
        v_end = level_string_end(v_begin, st->end, r, &next);
        if(next <= v_end) {
            cut = CUT_PARAM_TAIL;
        }
    } else {
        const char *last_quote;
        v_begin = v;
        v_end = word_end(v, st->hi, &last_quote);
        v_end = word_beyond_region(st, v_end, &last_quote);
        next = v_end;
        if(v_end >= st->end) {
            cut = last_quote? CUT_PARAM_WORD: CUT_PARAM_TAIL;
        }
    }

    replace_value(sc, kind, v_begin, v_end);
    if(cut != CUT_NONE && sc->ctx->escape_level > 0) {
        sc->ctx->cut = cut;
        sc->ctx->cut_kind = kind;
    }
    forget_quotes(st);
    return next;
}

/***************************************************************************
 *  `key=value` at `eq`, the parser's way: the key is the last word before
 *  the '=' (blanks allowed around it, or a quoted word); the value is
 *  quoted ('' or "", up to the same quote, or to the end of the region if
 *  it never closes) or runs to a blank. A plain value is not skipped: the
 *  scan goes on inside it (a command or a json inside the value), and a
 *  quoted one becomes a region.
 *
 *  The value of a secret or a content64 is taken WHOLE, whatever the
 *  parser would take: a quoted one up to its own quote even beyond the
 *  region (the quote that closes a region can be the one that opens the
 *  value: x="a password="S T"), and \"two words\" up to its escaped
 *  quote. And the "..." value of a plain key is first looked at as a
 *  quoted run (scan_escaped_run()): the parser ends it at the first '"',
 *  escaped or not, and a json text inside it ("{\"password\":...}") is
 *  the run up to the first '"' NOT escaped. Return where the scan goes on.
 ***************************************************************************/
PRIVATE const char *scan_param(redact_scan_t *sc, scan_state_t *st, const char *eq)
{
    const char *k_end = eq;
    while(k_end > st->lo && is_blank(k_end[-1])) {
        k_end--;
    }
    const char *k = k_end;
    if(k_end > st->lo && (k_end[-1] == '\'' || k_end[-1] == '"')) {
        /*
         *  A quoted key ('password'=x): the parser keeps the quotes in the
         *  key, the audit judges the word between them
         */
        char quote = k_end[-1];
        k_end--;
        k = k_end;
        while(k > st->lo && k[-1] != quote) {
            k--;
        }
    } else {
        while(k > st->lo && !strchr(" \t'\"=", k[-1])) {
            k--;
        }
    }
    key_kind_t kind = json_key_kind(k, (size_t)(k_end - k), sc->ctx);  // pass\u0077ord too

    const char *v = eq + 1;
    if(kind != KEY_PLAIN) {
        while(v < st->hi && is_blank(*v)) {
            v++;    // the value goes to the next word, better said than written
        }
    }

    if(kind == KEY_PLAIN) {
        if(v >= st->hi || (*v != '\'' && *v != '"')) {
            return eq + 1;
        }
        if(*v == '"' && (!st->run_end || v >= st->run_end)) {
            const char *next = scan_escaped_run(sc, st, v, TRUE);
            if(next) {
                return next;
            }
        }
        const char *q = memchr(v + 1, *v, (size_t)(st->hi - (v + 1)));
        if(q && st->depth < MAX_REGIONS) {
            st->region_begin[st->depth] = v + 1;
            st->region_end[st->depth] = q;
            st->depth++;
            st->lo = v + 1;
            st->hi = q;
        }
        forget_quotes(st);
        return v + 1;
    }

    return redact_param_value(sc, st, kind, v);
}

/***************************************************************************
 *  `"key": value` at `colon` (a json inside a string). The key is the
 *  last string before the ':' (only blanks between). The value is a
 *  string (with its escapes), an object or a list (up to the bracket that
 *  closes it), or a scalar.
 *
 *  A key whose quotes the pass did not pair is read by its shape: a '"'
 *  (with the backslashes of its level) and a ':'. That is an escaped key
 *  (\"password\":) of a json text that no quoted run holds whole -- the
 *  parser's quote cut it (x="{\"password\":...}"), or it has no quote of
 *  its own ('{\"password\":...}') -- or a key after a value the scan
 *  jumped over. An escaped key is the WHOLE string from the escaped quote
 *  before it with the same backslashes (\"secret key\", \"password/db\"),
 *  judged as a paired key is; read as its last word only, "secret key"
 *  would be "key". A key whose opening quote is not
 *  the escaped quote just before (a deeper quote inside it), or a key of
 *  plain quotes, is the word before the quote. Its value is then taken
 *  with the quotes of that level, up to the end of the text.
 *
 *  A string value of a secret goes to its closing quote even beyond the
 *  region: a region ends at the first quote of its kind, and a json string
 *  inside a '...' value can hold a "'" ('{"password":"it's S"}').
 *  Return where the scan goes on.
 ***************************************************************************/
PRIVATE const char *scan_json_member(redact_scan_t *sc, scan_state_t *st, const char *colon)
{
    const char *k_end = colon;
    while(k_end > st->lo && isspace((unsigned char)k_end[-1])) {
        k_end--;
    }

    key_kind_t kind;
    size_t n = 0;
    const char *bound = st->hi;
    if(st->q_last && st->q_prev && k_end - 1 == st->q_last && st->q_prev >= st->lo) {
        const char *k = st->q_prev + 1;
        kind = json_key_kind(k, (size_t)(st->q_last - k), sc->ctx);
        if(kind == KEY_PLAIN && st->q_prev > st->lo && !strchr("{[,: \t", st->q_prev[-1])) {
            /*
             *  A string glued to the bytes before it ("pass"word":, a key
             *  split by the shell's quotes): the key the shell reads goes
             *  back to the member's start, judged without its quotes
             */
            const char *w = st->q_prev;
            while(w > st->lo && !strchr("{[,: \t", w[-1]) && st->q_prev - w < GLUED_KEY_MAX) {
                w--;
            }
            kind = json_key_kind(w, (size_t)(st->q_last - w), sc->ctx);
        }
    } else if(k_end > st->lo && k_end[-1] == '"') {
        size_t r = backslashes_before(st->lo, k_end - 1);
        const char *w_end = k_end - 1;
        if(r % 2 == 1) {
            n = r;
            w_end -= r;
        }
        const char *w = w_end;
        if(r % 2 == 1 && st->eq_last == k_end - 1 && st->eq_prev &&
                st->eq_prev_r == r && st->eq_prev + 1 >= st->lo && st->eq_prev + 1 <= w_end) {
            w = st->eq_prev + 1;
        } else {
            while(w > st->lo && is_key_byte(w[-1])) {
                w--;
            }
        }
        if(w == w_end) {
            return colon + 1;
        }
        kind = json_key_kind(w, (size_t)(w_end - w), sc->ctx);
        bound = st->end;
    } else {
        return colon + 1;
    }
    if(kind == KEY_PLAIN) {
        return colon + 1;
    }

    const char *v = colon + 1;
    while(v < st->end && isspace((unsigned char)*v)) {
        v++;
    }
    if(v >= st->end && sc->ctx->escape_level > 0) {
        sc->ctx->cut = CUT_JSON_EMPTY;  // the value is after the run (see redact_param_value())
        sc->ctx->cut_kind = kind;
        forget_quotes(st);
        return st->end;
    }
    size_t rv = 0;
    while(v + rv < st->end && v[rv] == '\\') {
        rv++;
    }
    if(v + rv < st->end && v[rv] == '"') {
        bound = st->end;
    }

    const char *next = redact_json_value(sc, kind, colon + 1, bound, n);
    forget_quotes(st);
    return next;
}

/***************************************************************************
 *  "Bearer <token>" at `p` (any case, a word of its own): the token is
 *  redacted. Return where the scan goes on, NULL if it is not one.
 ***************************************************************************/
#define BEARER_WORD     "bearer"

PRIVATE const char *scan_bearer(redact_scan_t *sc, scan_state_t *st, const char *p)
{
    size_t word_len = strlen(BEARER_WORD);
    if((size_t)(st->hi - p) <= word_len || strncasecmp(p, BEARER_WORD, word_len) != 0) {
        return NULL;
    }
    if(p > st->lo && isalnum((unsigned char)p[-1])) {
        return NULL;
    }
    const char *t = p + word_len;
    if(!is_blank(*t)) {
        return NULL;
    }
    while(t < st->hi && is_blank(*t)) {
        t++;
    }
    const char *e = t;
    while(e < st->hi && !is_blank(*e) && !strchr("'\",;}]", *e)) {
        e++;
    }
    if(e == t) {
        return NULL;
    }
    out_replace(sc, t, e, REDACTED);
    forget_quotes(st);
    return e;
}

/***************************************************************************
 *  "Basic <credentials>" at `p` (any case, a word of its own), the
 *  credentials of an HTTP Authorization header: redacted when they have
 *  their shape, base64 of "user:password" (a "basic" in a text is most
 *  often the word). Return where the scan goes on, NULL if it is not one.
 ***************************************************************************/
#define BASIC_WORD      "basic"

PRIVATE const char *scan_basic(redact_scan_t *sc, scan_state_t *st, const char *p)
{
    size_t word_len = strlen(BASIC_WORD);
    if((size_t)(st->hi - p) <= word_len || strncasecmp(p, BASIC_WORD, word_len) != 0) {
        return NULL;
    }
    if(p > st->lo && isalnum((unsigned char)p[-1])) {
        return NULL;
    }
    const char *t = p + word_len;
    if(!is_blank(*t)) {
        return NULL;
    }
    while(t < st->hi && is_blank(*t)) {
        t++;
    }
    const char *e = t;
    while(e < st->hi && b64_value(*e) >= 0) {
        e++;
    }
    while(e < st->hi && *e == '=') {
        e++;
    }
    if(e - t < 4) {
        return NULL;
    }
    size_t n = 0;
    uint8_t *credentials = base64_decode(t, (size_t)(e - t), &n);
    BOOL is_credentials = (credentials && memchr(credentials, ':', n))? TRUE: FALSE;
    GBMEM_FREE(credentials);
    if(!is_credentials) {
        return NULL;
    }
    out_replace(sc, t, e, REDACTED);
    forget_quotes(st);
    return e;
}

/***************************************************************************
 *  A quoted run at `q` (a '"' not escaped) that holds a backslash is
 *  scanned again with its escapes decoded: a json text inside a json text
 *  has its quotes escaped (\"password\":\"x\"), and the scan of this
 *  level cannot tell a key there. The decoded text is redacted like any
 *  string (redact_text(), within the budget), so a json text two or more
 *  levels deep is decoded one level at a time. When something is
 *  replaced, the run is written back as the redacted text with its
 *  escapes; else the scan goes on inside the run, as before.
 *
 *  The run ends at the next '"' not escaped, in the region (never
 *  closed: at its end); in a '...' region, in the text (see below). EVERY quote not escaped begins a run, the closing
 *  quote of the last one included: a run is the text between two quotes
 *  in a row, so a json string is one whatever quotes came before it (a
 *  stray quote, the closing quote of a "..." parameter). Pairing them
 *  two by two would let one quote earlier shift the pairs, and the
 *  escaped json would never be decoded. A run between two json
 *  strings is decoded too: harmless, it only ever redacts more. Each
 *  run is looked at once (st->run_end), and runs share only their
 *  quotes: linear time at each level.
 *
 *  The levels are bounded (MAX_ESCAPE_LEVELS): a backslash at level N
 *  costs 2^N bytes when written as "\\", but only N+1 more bytes each
 *  with "\u005c", so the text alone does not bound them. Deeper than
 *  that, a run with a backslash is not written (its size and sha256).
 *  Return where the scan goes on, NULL to go on at `q` as before.
 ***************************************************************************/
PRIVATE void out_append_json_escaped(redact_scan_t *sc, const char *s, size_t len)
{
    const char *from = s;
    const char *end = s + len;
    for(const char *p = s; p < end; p++) {
        unsigned char c = (unsigned char)*p;
        if(c != '"' && c != '\\' && c >= 0x20) {
            continue;
        }
        out_append(sc, from, (size_t)(p - from));
        char esc[8];
        switch(c) {
            case '"':
                snprintf(esc, sizeof(esc), "\\\"");
                break;
            case '\\':
                snprintf(esc, sizeof(esc), "\\\\");
                break;
            case '\n':
                snprintf(esc, sizeof(esc), "\\n");
                break;
            case '\r':
                snprintf(esc, sizeof(esc), "\\r");
                break;
            case '\t':
                snprintf(esc, sizeof(esc), "\\t");
                break;
            default:
                snprintf(esc, sizeof(esc), "\\u%04x", c);
                break;
        }
        out_append(sc, esc, strlen(esc));
        from = p + 1;
    }
    out_append(sc, from, (size_t)(end - from));
}

PRIVATE const char *scan_escaped_run(redact_scan_t *sc, scan_state_t *st, const char *q, BOOL value_run)
{
    /*
     *  In a '...' region the run goes on to its quote beyond the region: the
     *  region ends at the first "'", and a json string can hold one
     *  (cfg='{"a":"{\"password\":\"it's S\"}"}': a run ended at the region
     *  would end at "it", and the rest of the secret would be written)
     */
    const char *hi = (st->depth > 0 && st->lo[-1] == '\'')? st->end: st->hi;
    BOOL has_backslash = FALSE;
    const char *e = q + 1;
    while(e < hi && *e != '"') {
        if(*e == '\\' && e + 1 < hi) {
            has_backslash = TRUE;
            e++;
        } else if(*e == '\\') {
            has_backslash = TRUE;
        }
        e++;
    }
    st->run_end = e;    // `hi` if never closed
    if(!has_backslash) {
        return NULL;
    }

    const char *v = q + 1;
    size_t len = (size_t)(e - v);
    char *redacted = NULL;
    cut_t cut = CUT_NONE;
    key_kind_t cut_kind = KEY_PLAIN;
    if(sc->ctx->escape_level >= MAX_ESCAPE_LEVELS) {
        redacted = not_scanned_text(v, len);
        if(!redacted) {
            sc->ctx->no_memory = TRUE;  // Error already logged
        }
    } else {
        char *decoded = gbmem_malloc(len + 1);
        // A value marked in the text around can go on inside the run: its decoded bytes keep the marks
        size_t marks_size = len/8 + 1;
        uint8_t *inherited = sc->marks? gbmem_malloc(marks_size) : NULL;
        if(!decoded || (sc->marks && !inherited)) {
            // Error already logged. Never write what cannot be judged
            redacted = gbmem_strdup(NOT_WRITTEN_NO_MEMORY);
            if(!redacted) {
                sc->ctx->no_memory = TRUE;  // Error already logged
            }
        } else {
            if(inherited) {
                memset(inherited, 0, marks_size);
            }
            size_t n = json_unescape_marked(v, len, decoded, sc, inherited);
            BOOL value_is_secret = sc->ctx->value_is_secret;
            if(!value_is_secret && names_secret_attribute(decoded, n, NULL)) {
                sc->ctx->value_is_secret = TRUE;
            }
            sc->ctx->escape_level++;
            sc->ctx->cut = CUT_NONE;
            sc->ctx->inherited_marks = inherited;
            redacted = redact_text(decoded, n, sc->ctx);
            sc->ctx->inherited_marks = NULL;
            cut = sc->ctx->cut;
            cut_kind = sc->ctx->cut_kind;
            sc->ctx->cut = CUT_NONE;
            sc->ctx->escape_level--;
            sc->ctx->value_is_secret = value_is_secret;
        }
        GBMEM_FREE(inherited);
        GBMEM_FREE(decoded);
    }
    if(!redacted) {
        /*
         *  Nothing to redact inside: the scan goes on in the run (and sees
         *  the key of a value cut by its end: it takes the value itself)
         */
        return NULL;
    }

    if(out_copy_upto(sc, v)) {
        out_append_json_escaped(sc, redacted, strlen(redacted));
        sc->from = e;
    }
    gbmem_free(redacted);
    forget_quotes(st);

    /*
     *  The run is written back redacted: the value that its end cut is
     *  taken here, from its closing quote
     */
    if(e >= st->end && sc->ctx->escape_level > 0 &&
            (cut == CUT_PARAM_WORD || cut == CUT_PARAM_TAIL || cut == CUT_JSON_EMPTY)) {
        /*
         *  A run never closed: its end is the end of this text too, the
         *  level above goes on
         */
        sc->ctx->cut = cut;
        sc->ctx->cut_kind = cut_kind;
        return e;
    }
    switch(cut) {
        case CUT_PARAM_EMPTY:
            return redact_param_value(sc, st, cut_kind, e);
        case CUT_PARAM_WORD:
            /*
             *  The quote that ends the run of a "..." value ends the value
             *  when a blank follows it (command="... password='S'" n=1);
             *  a run begun by any other quote (a stray one) ends inside
             *  the word, blank or not (x" \ password='a'" S"), unless json
             *  goes on after it (the end of a json string)
             */
            if(value_run? !word_goes_on(e, st->end):
                    (e + 1 >= st->end || strchr(",:}]", e[1]))) {
                break;  // the run's quote ends the word too
            }
            /* Falls through */
        case CUT_PARAM_TAIL:
            if(cut == CUT_PARAM_TAIL && value_run && !word_goes_on(e, st->end)) {
                /*
                 *  The value reached the end of a "..." value: its quote
                 *  ends it (command="write-attr ... value=S" n=1), and it
                 *  stays: the quote, and all after it up to the next '"',
                 *  is not the secret's.
                 */
                break;
            }
            {
                const char *last_quote;
                const char *t = word_end(e, st->end, &last_quote);
                out_replace(sc, e, t, REDACTED);
                if(t >= st->end && sc->ctx->escape_level > 0) {
                    sc->ctx->cut = CUT_PARAM_TAIL;
                    sc->ctx->cut_kind = cut_kind;
                }
                return t;
            }
        case CUT_JSON_EMPTY:
            return redact_json_value(sc, cut_kind, e, st->end, 0);
        case CUT_NONE:
        default:
            break;
    }
    return e;   // its closing quote begins the next run
}

/***************************************************************************
 *  Scan the bytes [begin, end) of the text: one pass (and one more over a
 *  quoted run with escapes, see scan_escaped_run())
 ***************************************************************************/
PRIVATE void scan_text(redact_scan_t *sc, const char *begin, const char *end)
{
    scan_state_t st;    // the regions are written before they are read: no memset
    st.end = end;
    st.lo = begin;
    st.hi = end;
    st.depth = 0;
    forget_quotes(&st);
    st.run_end = NULL;

    const char *p = begin;
    while(p < end) {
        while(st.depth > 0 && p >= st.hi) {
            /*
             *  The end of a quoted value (its closing quote): back to the
             *  region around it
             */
            st.depth--;
            st.lo = st.depth? st.region_begin[st.depth-1]: begin;
            st.hi = st.depth? st.region_end[st.depth-1]: end;
        }

        char c = *p;
        const char *next = NULL;
        if(c == '=') {
            next = scan_param(sc, &st, p);
        } else if(c == ':') {
            next = scan_json_member(sc, &st, p);
        } else if((c == 'b' || c == 'B') && st.hi - p > 1 && ascii_lower(p[1]) == 'e') {
            next = scan_bearer(sc, &st, p);
        } else if((c == 'b' || c == 'B') && st.hi - p > 1 && ascii_lower(p[1]) == 'a') {
            next = scan_basic(sc, &st, p);
        } else if(c == '"' && (st.backslashes % 2) == 0 && (!st.run_end || p >= st.run_end)) {
            next = scan_escaped_run(sc, &st, p, FALSE);
        }
        if(next) {
            p = next;
            continue;
        }

        if(c == '"' && (st.backslashes % 2) == 0) {
            st.q_prev = st.q_last;
            st.q_last = p;
        } else if(c == '"') {
            st.eq_prev = st.eq_last;
            st.eq_prev_r = st.eq_last_r;
            st.eq_last = p;
            st.eq_last_r = st.backslashes;
        }
        st.backslashes = (c == '\\')? st.backslashes + 1: 0;
        p++;
    }
}

/***************************************************************************
 *  A copy of `text` with every content64 and secret replaced (see the
 *  header). NULL if there is nothing to replace (use the text as it is),
 *  or if a copy could not be allocated: then ctx->no_memory is set, and
 *  the text must not be written. not_scanned_text() is NULL only for
 *  that. Free the result with gbmem_free().
 ***************************************************************************/
PRIVATE char *not_scanned_text(const char *text, size_t len)
{
    char hex[SHA256_HEX_LEN + 1];
    if(sha256_hex(text, len, hex, sizeof(hex)) < 0) {
        snprintf(hex, sizeof(hex), "?");    // Error already logged
    }
    char bf[SHA256_HEX_LEN + 64];
    snprintf(bf, sizeof(bf), "<%zu bytes, not scanned, sha256:%s>", len, hex);
    return gbmem_strdup(bf);
}

PRIVATE char *redact_text(const char *text, size_t len, redact_ctx_t *ctx)
{
    const uint8_t *inherited = ctx->inherited_marks;
    ctx->inherited_marks = NULL;    // this text's only: not the texts inside it

    char *redacted;
    if(len > ctx->budget) {
        ctx->budget = 0;
        redacted = not_scanned_text(text, len);
        if(!redacted) {
            ctx->no_memory = TRUE;  // Error already logged
        }
        return redacted;
    }
    ctx->budget -= len;

    // What mask_secrets_inline() masks is redacted too: the same rules as the SDK's logs
    size_t marks_size = (len + 7)/8;
    uint8_t *marks = marks_size? gbmem_malloc(marks_size) : NULL;
    if(marks_size && !marks) {
        ctx->no_memory = TRUE;  // Error already logged. Never the text: it is not judged
        return NULL;
    }
    size_t n_marked = 0;
    if(marks) {
        memset(marks, 0, marks_size);
        n_marked = mark_secrets_inline(text, len, marks);
        if(inherited) {
            for(size_t i=0; i<marks_size; i++) {
                marks[i] |= inherited[i];
                if(inherited[i]) {
                    n_marked++;     // any count but 0 says it
                }
            }
        }
    }

    redact_scan_t sc = {
        .text = text,
        .text_len = len,
        .from = text,
        .marks = n_marked? marks: NULL,
        .ctx = ctx
    };
    scan_text(&sc, text, text + len);

    if(sc.broken) {
        gbmem_free(sc.out);
        GBMEM_FREE(marks);
        // Error already logged. Never the text: it holds what is redacted
        redacted = gbmem_strdup("<not written: the audit scan broke>");
        if(!redacted) {
            ctx->no_memory = TRUE;  // Error already logged
        }
        return redacted;
    }
    if(sc.from == text && !n_marked) {
        GBMEM_FREE(marks);
        return NULL;    // Nothing replaced
    }
    out_append_text(&sc, sc.from, text + len);
    GBMEM_FREE(marks);
    if(sc.no_memory) {
        gbmem_free(sc.out);
        // Error already logged. Never the text: it holds what is redacted
        redacted = gbmem_strdup(NOT_WRITTEN_NO_MEMORY);
        if(!redacted) {
            ctx->no_memory = TRUE;  // Error already logged
        }
        return redacted;
    }
    return sc.out;
}

/***************************************************************************
 *  A copy of a json value with every content64 and secret replaced
 *  (see the header). Values with nothing to redact are shared, not copied.
 ***************************************************************************/
PRIVATE json_t *redacted_member(const char *key, json_t *value, redact_ctx_t *ctx)
{
    key_kind_t kind = key_kind(key, strlen(key), ctx);
    if(kind == KEY_SECRET) {
        return json_string(REDACTED);
    }
    if(kind == KEY_CONTENT64 && json_is_string(value)) {
        size_t len = json_string_length(value);
        char summary[SHA256_HEX_LEN + 128];
        if(len > ctx->budget) {
            ctx->budget = 0;
            char *s = redact_text(json_string_value(value), len, ctx);  // not scanned: its sha256
            json_t *jn = json_string(s? s: "");
            GBMEM_FREE(s);
            return jn;
        }
        ctx->budget -= len;
        content64_summary(json_string_value(value), len, ctx->tty, summary, sizeof(summary));
        return json_string(summary);
    }
    return redacted_copy(value, ctx);
}

PRIVATE json_t *redacted_copy(json_t *jn, redact_ctx_t *ctx)
{
    if(json_is_object(jn)) {
        /*
         *  A write-attr given as a json object ({"attribute": "api_key",
         *  "value": ...}): its `value` is a secret, at this level and below
         */
        BOOL value_is_secret = ctx->value_is_secret;
        if(!value_is_secret && kw_names_secret_attribute(jn)) {
            ctx->value_is_secret = TRUE;
        }
        json_t *jn_copy = json_object();
        const char *key;
        json_t *value;
        json_object_foreach(jn, key, value) {
            json_object_set_new(jn_copy, key, redacted_member(key, value, ctx));
        }
        ctx->value_is_secret = value_is_secret;
        return jn_copy;
    }

    if(json_is_array(jn)) {
        json_t *jn_copy = json_array();
        size_t idx;
        json_t *value;
        json_array_foreach(jn, idx, value) {
            json_array_append_new(jn_copy, redacted_copy(value, ctx));
        }
        return jn_copy;
    }

    if(json_is_string(jn)) {
        /*
         *  A write-attr given as json text in a string: its `value` is a
         *  secret in that string, not only in the command text and in a
         *  decoded run
         */
        size_t len = json_string_length(jn);
        BOOL value_is_secret = ctx->value_is_secret;
        if(!value_is_secret && len <= ctx->budget &&
                names_secret_attribute(json_string_value(jn), len, NULL)) {
            ctx->value_is_secret = TRUE;
        }
        BOOL no_memory = ctx->no_memory;
        ctx->no_memory = FALSE;
        char *redacted = redact_text(json_string_value(jn), len, ctx);
        ctx->value_is_secret = value_is_secret;
        if(ctx->no_memory) {
            GBMEM_FREE(redacted);   // Error already logged
            return json_string(NOT_WRITTEN_NO_MEMORY);
        }
        ctx->no_memory = no_memory;
        if(redacted) {
            json_t *jn_redacted = json_string(redacted);
            gbmem_free(redacted);
            return jn_redacted;
        }
    }

    return json_incref(jn);
}

/***************************************************************************
 *  A string field of a hop of __md_iev__ (data of a peer): "" if absent,
 *  and "" + the name in `bad` if it is not a string
 ***************************************************************************/
PRIVATE const char *hop_str(json_t *jn_hop, const char *key, const char **bad)
{
    json_t *jn = json_object_get(jn_hop, key);
    if(json_is_string(jn)) {
        return json_string_value(jn);
    }
    if(jn && !*bad) {
        *bad = key;
    }
    return "";
}

/***************************************************************************
 *  A string of the routing of a peer as the record writes it: redacted
 *  (redact_text(), with a budget of its own: a big command does not leave
 *  the user unscanned), and beyond AUDIT_PEER_FIELD_MAX its size and sha256
 *  only. Written as sent, a JWT or a `password=...` there would be in the
 *  file, which says a token is never written, wherever it is.
 ***************************************************************************/
PRIVATE json_t *peer_field(const char *text)
{
    size_t len = strlen(text);
    redact_ctx_t ctx = {
        .tty = FALSE,
        .value_is_secret = FALSE,
        .budget = len
    };
    char *written;
    if(len > AUDIT_PEER_FIELD_MAX) {
        written = not_scanned_text(text, len);
        if(!written) {
            ctx.no_memory = TRUE;
        }
    } else {
        written = redact_text(text, len, &ctx);
    }
    if(ctx.no_memory) {
        GBMEM_FREE(written);
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Audit: no memory to redact a field of a peer, not written",
            "len",          "%zu", len,
            NULL
        );
        return json_string(NOT_WRITTEN_NO_MEMORY);
    }

    json_t *jn = json_string(written? written: text);
    GBMEM_FREE(written);
    if(!jn) {
        /*
         *  Not UTF-8: bytes of a peer
         */
        char hex[2*64 + 1];
        bin2hex(hex, sizeof(hex), (const uint8_t *)text, MIN(len, (size_t)64));
        gobj_log_warning(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Audit: a field of a peer is not UTF-8, written as empty",
            "len",          "%zu", len,
            "hex",          "%s", hex,
            NULL
        );
        jn = json_string("");
    }
    return jn;
}

PRIVATE void warn_bad_md_iev(const char *what, const char *field, json_t *jn)
{
    char *text = jn? json2uglystr(jn): NULL;
    gobj_log_warning(0, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Audit: bad __md_iev__ from a peer, written as empty",
        "what",         "%s", what,
        "field",        "%s", field?field:"",
        "value",        "%.256s", text?text:"",
        NULL
    );
    GBMEM_FREE(text);
}

/***************************************************************************
 *  The source summary of __md_iev__, NULL if the kw has none
 ***************************************************************************/
PRIVATE json_t *source_summary(json_t *kw)
{
    json_t *jn_md = json_is_object(kw)? json_object_get(kw, "__md_iev__"): NULL;
    if(!json_is_object(jn_md)) {
        return NULL;
    }

    json_t *jn_source = json_object();
    json_t *jn_purpose = json_object_get(jn_md, "console_purpose");
    if(json_is_string(jn_purpose) && json_string_length(jn_purpose) > 0) {
        json_object_set_new(jn_source, "console_purpose", peer_field(json_string_value(jn_purpose)));
    }

    json_t *jn_stack = json_object_get(jn_md, "ievent_gate_stack");
    if(jn_stack && !json_is_array(jn_stack)) {
        warn_bad_md_iev("ievent_gate_stack is not a list", "ievent_gate_stack", jn_stack);
    }
    json_t *jn_hops = json_array();
    size_t idx;
    json_t *jn_hop;
    json_array_foreach(jn_stack, idx, jn_hop) {
        if(!json_is_object(jn_hop)) {
            warn_bad_md_iev("a hop is not an object", "", jn_hop);
            continue;
        }
        const char *bad = NULL;
        const char *user = hop_str(jn_hop, "user", &bad);
        if(empty_string(user)) {
            user = hop_str(jn_hop, "__username__", &bad);
        }
        json_array_append_new(jn_hops, json_pack("{s:o, s:o, s:o, s:o, s:o}",
            "role",     peer_field(hop_str(jn_hop, "src_role", &bad)),
            "yuno",     peer_field(hop_str(jn_hop, "src_yuno", &bad)),
            "service",  peer_field(hop_str(jn_hop, "src_service", &bad)),
            "user",     peer_field(user),
            "host",     peer_field(hop_str(jn_hop, "host", &bad))
        ));
        if(bad) {
            warn_bad_md_iev("a field of a hop is not a string", bad, json_object_get(jn_hop, bad));
        }
    }
    if(json_array_size(jn_hops) > 0) {
        json_object_set_new(jn_source, "hops", jn_hops);
    } else {
        JSON_DECREF(jn_hops)
    }
    return jn_source;
}

/***************************************************************************
 *  The user of the command: the end user if known, as written (peer_field())
 ***************************************************************************/
PRIVATE json_t *command_user(json_t *kw)
{
    if(!json_is_object(kw)) {
        return json_string("");
    }
    json_t *jn_user = json_object_get(kw, "__username__");
    if(json_is_string(jn_user) && json_string_length(jn_user) > 0) {
        return peer_field(json_string_value(jn_user));
    }
    json_t *jn_md = json_object_get(kw, "__md_iev__");
    json_t *jn_stack = json_is_object(jn_md)? json_object_get(jn_md, "ievent_gate_stack"): NULL;
    json_t *jn_hop = json_array_get(jn_stack, 0);
    if(json_is_object(jn_hop)) {
        const char *bad = NULL;
        return peer_field(hop_str(jn_hop, "user", &bad));   // a bad one is logged by source_summary()
    }
    return json_string("");
}

/***************************************************************************
 *  The command text of the record: redacted, or beyond the budget its
 *  first word, size and sha256 only. NULL if the text is written as it
 *  is, or with ctx->no_memory set if it cannot be written (see
 *  redact_text()). Free with gbmem_free().
 ***************************************************************************/
PRIVATE char *record_command_text(const char *command, const char *verb, redact_ctx_t *ctx)
{
    size_t len = strlen(command);
    if(len > ctx->budget) {
        ctx->budget = 0;
        char hex[SHA256_HEX_LEN + 1];
        if(sha256_hex(command, len, hex, sizeof(hex)) < 0) {
            snprintf(hex, sizeof(hex), "?");    // Error already logged
        }
        char bf[NAME_MAX + SHA256_HEX_LEN + 64];
        snprintf(bf, sizeof(bf), "%s <%zu bytes, not scanned, sha256:%s>", verb, len, hex);
        char *s = gbmem_strdup(bf);
        if(!s) {
            ctx->no_memory = TRUE;  // Error already logged
        }
        return s;
    }
    return redact_text(command, len, ctx);
}

/***************************************************************************
 *  A command line nested in another one: the `command` carried by
 *  command-yuno / command-agent, and the command they forward. The audit
 *  runs before the parser that will run it, in another yuno or another
 *  service, and does not know its table: a word with no key may be a
 *  secret given without its key (`set-user-pwd username=bob <password>`).
 *  So every BARE word after the command name of a nested line is written
 *  BARE_WORD; a key=value stays (a named secret is redacted afterwards
 *  as anywhere). A word is keyed when it has a '=' with a key before it
 *  (no quote nor backslash in the key) and a value after it that does not
 *  begin with another '=': a password in base64 ends in '=' or "==", and
 *  the parser reads it as an unknown key.
 *  The words are the shell's (word_end()). In the line of a wrapper the
 *  value of a key `command` (any case: stricter than the handler) is a
 *  nested line too: quoted, its words are judged the same way, at most
 *  MAX_ESCAPE_LEVELS deep (deeper, the whole value is BARE_WORD); what
 *  goes on in its word after the closing quote is BARE_WORD.
 *  The command name is a word too: one with a blank, a quote or a
 *  backslash in it (its own enclosing quotes apart) is BARE_WORD -- the
 *  shell's quotes make a whole line one word ("'set-user-pwd username=bob
 *  <password>'"), and the parser runs the command of its first word.
 *  A word the parser cuts otherwise (word_read_alike()) is BARE_WORD with
 *  the rest of its line: from there on the parser's words are not these
 *  (x=''\'' <password> is one keyed word here, and a value and two
 *  words there).
 ***************************************************************************/

/*
 *  TRUE if the first word of [p, end), without its quotes, is the name of
 *  a wrapper (any case)
 */
PRIVATE BOOL line_is_wrapper(const char *p, const char *end)
{
    while(p < end && is_blank(*p)) {
        p++;
    }
    const char *last_quote;
    const char *e = word_end(p, end, &last_quote);
    if(e - p >= 2 && is_quote(*p) && e[-1] == *p) {
        p++;
        e--;
    }
    size_t len = (size_t)(e - p);
    return ((len == strlen(COMMAND_YUNO) && strncasecmp(p, COMMAND_YUNO, len) == 0) ||
        (len == strlen(COMMAND_AGENT) && strncasecmp(p, COMMAND_AGENT, len) == 0))? TRUE: FALSE;
}

/*
 *  The '=' of a keyed word [w, e), NULL if the word is bare
 */
PRIVATE const char *keyed_word_equal(const char *w, const char *e)
{
    for(const char *p = w; p < e; p++) {
        if(*p == '=') {
            if(p == w || p + 1 >= e || p[1] == '=') {
                return NULL;
            }
            return p;
        }
        if(is_quote(*p) || *p == '\\') {
            return NULL;
        }
    }
    return NULL;
}

/*
 *  TRUE if the word [w, e) quotes a quote the shell's way, which no other
 *  reader of the line pairs alike:
 *  - '\'' (a '\' before a "'"),
 *  - a quoted piece closed and another one opened right after it, of
 *    either kind: the quote splice '"'"' (close the piece, quote the quote
 *    with the other kind, open the piece again), its twin "'"'", and any
 *    other switch ('"'<s>'"', 'a''b'),
 *  - a piece that holds only quotes of the other kind ("'" or '"'), the
 *    shell's way to write a quote between unquoted bytes:
 *    {'"'password'"':'"'<s>'"'} is {"password":"<s>"} to the shell. But
 *    such a piece that is the whole value (note="'") is a value.
 *  The word is read the shell's way (in a '...' piece nothing is special,
 *  in a "..." piece and outside a '\' escapes the next byte). Json has no
 *  such thing, the command parser takes no '\' as an escape and a quote
 *  only where a value begins: no reader of the audit can tell which quote
 *  opens a string and which one closes it. The json reader of the text
 *  (mask_secrets_inline()) paired them otherwise and wrote the password
 *  after them in clear: {'\''password'\'':'\''<s>'\''} was written
 *  {'\''password'\'':'<redacted>'<s>'\''}, and {'"'"'password'"'"':
 *  '"'"'<s>'"'"'}, {'"'password'"':'"'<s>'"'} and {'"'password'"':
 *  '"'<s>'"'} unquoted were written with <s> after their '<redacted>'
 *  (7.30.26). Json never closes a string right before a quote, and a quote
 *  inside a piece with other bytes is no such thing (note="it's",
 *  {"id":"a'b"}); the cost is a json string that is one quote between
 *  unquoted bytes ({"id":"'"}), which fails closed too.
 */
PRIVATE BOOL has_shell_quote(const char *w, const char *e)
{
    for(const char *p = w; p + 1 < e; p++) {
        if(p[0] == '\\' && p[1] == '\'') {
            return TRUE;
        }
    }
    const char *eq = keyed_word_equal(w, e);
    const char *v = eq? eq + 1 : w;
    char in = 0;            // the quote of the piece the byte is in, 0 outside
    const char *piece = NULL;
    BOOL only_quotes = FALSE;
    for(const char *p = w; p < e; p++) {
        if(in != '\'' && *p == '\\') {
            p++;    // an escaped byte
            only_quotes = FALSE;
            continue;
        }
        if(in) {
            if(*p != in) {
                if(!is_quote(*p)) {
                    only_quotes = FALSE;
                }
                continue;
            }
            in = 0;
            if(p + 1 < e && is_quote(p[1])) {
                return TRUE;
            }
            if(only_quotes && p > piece + 1 && !(piece == v && p == e - 1)) {
                return TRUE;
            }
            continue;
        }
        if(is_quote(*p)) {
            in = *p;
            piece = p;
            only_quotes = TRUE;
        }
    }
    return FALSE;
}

/*
 *  TRUE if the key of the word [w, e) -- its bytes up to the first '=',
 *  quoted or not, the bytes of a key and quotes only -- holds a quote and,
 *  read the shell's way, without its quotes, is a secret's or content64:
 *  p'a'ssword=x and 'p'assword=x are password=x to the shell, while the
 *  parser keeps the quotes in the key and the scan of the text judges the
 *  word after the last quote ("ssword"): they were written with x in clear
 *  (7.30.26).
 */
PRIVATE BOOL has_quoted_secret_key(const char *w, const char *e, const redact_ctx_t *ctx)
{
    const char *eq = memchr(w, '=', (size_t)(e - w));
    if(!eq || eq == w) {
        return FALSE;
    }
    BOOL quoted = FALSE;
    for(const char *p = w; p < eq; p++) {
        if(is_quote(*p)) {
            quoted = TRUE;
        } else if(!is_key_byte(*p)) {
            return FALSE;   // no key's shape ({token:"a b"=c}): the scan judges it
        }
    }
    if(!quoted) {
        return FALSE;
    }
    return (key_kind(w, (size_t)(eq - w), ctx) != KEY_PLAIN)? TRUE: FALSE;
}

/*
 *  TRUE if the text may hold a word that has_shell_quote() or
 *  has_quoted_secret_key() takes: a '\', two quotes in a row, or a quote
 *  with a '=' after it. A quick look before the scan of the words.
 */
PRIVATE BOOL may_have_shell_quote(const char *text, size_t len)
{
    if(memchr(text, '\\', len)) {
        return TRUE;
    }
    BOOL quote_seen = FALSE;
    for(size_t i = 0; i < len; i++) {
        if(is_quote(text[i])) {
            if(i + 1 < len && is_quote(text[i+1])) {
                return TRUE;
            }
            quote_seen = TRUE;
        } else if(text[i] == '=' && quote_seen) {
            return TRUE;
        }
    }
    return FALSE;
}

/*
 *  TRUE if the command parser cuts the word [w, e) where word_end() does
 *  (get_parameter(), get_key_value_parameter()): the parser takes no '\'
 *  as an escape, and a quote only where a value begins, closed by the
 *  next quote of its kind.
 *  - A value that does not begin with a quote is cut by the parser at the
 *    first blank, whatever quotes or '\' it holds: the two cut it at the
 *    same byte when the word has no blank (no quoted piece with a blank,
 *    no '\' before a blank). So a json written without quotes of its own
 *    (record={"id":"item1"}) is read alike; up to the fix it made the
 *    rest of the line BARE_WORD.
 *  - Else (a value in quotes, a word with no key): no '\' and no quote
 *    outside one quoted piece, which opens the value (after `eq`, or at
 *    `w` in a word with no key) and whose first quote of its kind ends
 *    the word.
 *  Elsewhere the two read otherwise: x=''\'' <password> is ONE keyed
 *  word of the shell, and a value '' and two more words of the parser;
 *  x=a' <password>' is one word of the shell and two of the parser.
 *  And a word with the shell's '\'' in it (has_shell_quote()) is judged
 *  as one the two read otherwise, whatever its blanks: where its "'"
 *  pieces begin and end is known to nobody (record={'\''password'\'':
 *  '\''<s>'\''} was written with the password in clear, 7.30.26). But the
 *  quoted value of a wrapper's `command`, whose words are judged one by
 *  one (mask_command_value()).
 */
PRIVATE BOOL word_read_alike(const char *w, const char *e, const char *eq)
{
    const char *v = eq? eq + 1 : w;
    if(eq && v < e && !is_quote(*v)) {
        for(const char *p = w; p < e; p++) {
            if(is_blank(*p)) {
                return FALSE;
            }
        }
        return TRUE;
    }
    for(const char *p = w; p < e; p++) {
        if(*p == '\\') {
            return FALSE;
        }
        if(is_quote(*p)) {
            if(p != v) {
                return FALSE;
            }
            const char *q = v + 1;
            while(q < e && *q != *v) {
                q++;
            }
            return (q == e - 1)? TRUE: FALSE;
        }
    }
    return TRUE;
}

PRIVATE void mask_line_words(
    redact_scan_t *sc,
    const char *p,
    const char *end,
    BOOL wrapper,
    int level,
    BOOL *changed
);

PRIVATE void mask_command_value(
    redact_scan_t *sc,
    const char *v,
    const char *e,
    int level,
    BOOL *changed
)
{
    const char *q = is_quote(*v)? closing_quote(v, e) : NULL;
    if(!q) {
        if(memchr(v, '\'', (size_t)(e - v)) || memchr(v, '"', (size_t)(e - v)) ||
                memchr(v, '\\', (size_t)(e - v))) {
            out_append(sc, BARE_WORD, strlen(BARE_WORD));
            *changed = TRUE;
        } else {
            out_append(sc, v, (size_t)(e - v));   // a command name alone
        }
        return;
    }
    out_append(sc, v, 1);
    if(level >= MAX_ESCAPE_LEVELS) {
        out_append(sc, BARE_WORD, strlen(BARE_WORD));
        *changed = TRUE;
    } else {
        mask_line_words(sc, v + 1, q, line_is_wrapper(v + 1, q), level + 1, changed);
    }
    out_append(sc, q, 1);
    if(q + 1 < e) {
        out_append(sc, BARE_WORD, strlen(BARE_WORD));
        *changed = TRUE;
    }
}

PRIVATE void mask_line_words(
    redact_scan_t *sc,
    const char *p,
    const char *end,
    BOOL wrapper,
    int level,
    BOOL *changed
)
{
    BOOL first = TRUE;
    while(p < end) {
        if(is_blank(*p)) {
            const char *b = p;
            while(p < end && is_blank(*p)) {
                p++;
            }
            out_append(sc, b, (size_t)(p - b));
            continue;
        }
        const char *last_quote;
        const char *e = word_end(p, end, &last_quote);
        const char *eq = first? NULL : keyed_word_equal(p, e);
        BOOL command_value = (wrapper && eq && eq - p == (ptrdiff_t)strlen("command") &&
            strncasecmp(p, "command", strlen("command")) == 0)? TRUE: FALSE;
        if(!word_read_alike(p, e, eq) || (!command_value && has_shell_quote(p, e))) {
            out_append(sc, BARE_WORD, strlen(BARE_WORD));  // and the rest of the line
            *changed = TRUE;
            return;
        }
        if(first) {
            const char *n = p;
            const char *n_end = e;
            if(n_end - n >= 2 && is_quote(*n) && n_end[-1] == *n) {
                n++;
                n_end--;
            }
            if(is_no_name(n, n_end)) {
                out_append(sc, BARE_WORD, strlen(BARE_WORD));
                *changed = TRUE;
            } else {
                out_append(sc, p, (size_t)(e - p));     // the command name
            }
        } else if(!eq) {
            out_append(sc, BARE_WORD, strlen(BARE_WORD));
            *changed = TRUE;
        } else if(command_value) {
            out_append(sc, p, (size_t)(eq + 1 - p));
            mask_command_value(sc, eq + 1, e, level, changed);
        } else {
            out_append(sc, p, (size_t)(e - p));
        }
        first = FALSE;
        p = e;
    }
}

/*
 *  The nested line `text` with its bare words as BARE_WORD (see above);
 *  `wrapper`: it is the line of a wrapper. NULL if there is nothing to
 *  mask (use the text), or if the copy could not be allocated: then
 *  ctx->no_memory is set, and the text must not be written. Free with
 *  gbmem_free().
 */
PRIVATE char *mask_nested_line(const char *text, size_t len, BOOL wrapper, redact_ctx_t *ctx)
{
    redact_scan_t sc = {
        .text = text,
        .text_len = len,
        .from = text,
        .ctx = ctx
    };
    BOOL changed = FALSE;
    mask_line_words(&sc, text, text + len, wrapper, 0, &changed);
    if(sc.no_memory) {
        gbmem_free(sc.out);
        ctx->no_memory = TRUE;  // Error already logged
        return NULL;
    }
    if(!changed) {
        gbmem_free(sc.out);
        return NULL;
    }
    return sc.out;
}

/*
 *  A line that is not nested (a command of the agent itself keeps its
 *  words): from a word with the shell's '\'' or a quote switch in it
 *  ('"'"', 'a''b'; has_shell_quote()) on,
 *  and from a word whose key holds a quote and is a secret's without it
 *  (p'a'ssword=<s>; has_quoted_secret_key()) on,
 *  the line is BARE_WORD, that word's key kept -- fail closed, as a nested
 *  line does with a word the two read otherwise. The rest goes too: a word
 *  kept after it could be a secret only by what came before it ("Basic
 *  <s>", "Authorization: <s>"), and that is gone. But the value of a
 *  secret or a content64 key, which is its whole word, the shell's way,
 *  redacted whole by redact_param_value() (password='it'\''s <s>' is
 *  password='<redacted>'), and the line goes on.
 *  NULL if there is nothing to mask (use the text), or if the copy could
 *  not be allocated: then ctx->no_memory is set, and the text must not be
 *  written. Free with gbmem_free().
 */
PRIVATE char *mask_shell_quote_words(const char *text, size_t len, redact_ctx_t *ctx)
{
    if(!may_have_shell_quote(text, len)) {
        return NULL;
    }
    redact_scan_t sc = {
        .text = text,
        .text_len = len,
        .from = text,
        .ctx = ctx
    };
    BOOL changed = FALSE;
    const char *p = text;
    const char *end = text + len;
    while(p < end) {
        if(is_blank(*p)) {
            const char *b = p;
            while(p < end && is_blank(*p)) {
                p++;
            }
            out_append(&sc, b, (size_t)(p - b));
            continue;
        }
        const char *last_quote;
        const char *e = word_end(p, end, &last_quote);
        const char *eq = keyed_word_equal(p, e);
        if(!has_quoted_secret_key(p, e, ctx) &&
                (!has_shell_quote(p, e) || (eq && key_kind(p, (size_t)(eq - p), ctx) != KEY_PLAIN))) {
            out_append(&sc, p, (size_t)(e - p));
            p = e;
            continue;
        }
        if(eq) {
            out_append(&sc, p, (size_t)(eq + 1 - p));
        }
        out_append(&sc, BARE_WORD, strlen(BARE_WORD));  // and the rest of the line
        changed = TRUE;
        break;
    }
    if(sc.no_memory) {
        gbmem_free(sc.out);
        ctx->no_memory = TRUE;  // Error already logged
        return NULL;
    }
    if(!changed) {
        gbmem_free(sc.out);
        return NULL;
    }
    return sc.out;
}

/*
 *  A kw member that is a nested line: masked, then redacted
 */
PRIVATE json_t *redacted_nested_member(const char *key, json_t *value, redact_ctx_t *ctx)
{
    if(!json_is_string(value) || json_string_length(value) > ctx->budget) {
        return redacted_member(key, value, ctx);    // beyond the budget: its size and sha256
    }
    const char *line = json_string_value(value);
    size_t len = json_string_length(value);
    char *masked = mask_nested_line(line, len, line_is_wrapper(line, line + len), ctx);
    if(ctx->no_memory) {
        ctx->no_memory = FALSE;
        return json_string(NOT_WRITTEN_NO_MEMORY);   // Error already logged
    }
    if(!masked) {
        return redacted_member(key, value, ctx);
    }
    json_t *jn_masked = json_string(masked);
    gbmem_free(masked);
    json_t *jn = redacted_member(key, jn_masked, ctx);
    JSON_DECREF(jn_masked)
    return jn;
}

/*
 *  TRUE if the command was forwarded by a wrapper: the ievent layer puts
 *  the line of the command received in kw.__command__, and the agent
 *  hands that kw on with the command it forwards (to the yuno, or to a
 *  service of its own)
 */
PRIVATE BOOL forwarded_by_wrapper(json_t *kw)
{
    json_t *jn_line = json_is_object(kw)? json_object_get(kw, "__command__"): NULL;
    if(!json_is_string(jn_line)) {
        return FALSE;
    }
    const char *line = json_string_value(jn_line);
    return line_is_wrapper(line, line + json_string_length(jn_line));
}

/***************************************************************************
 *  Build the audit record of a command whose word is `verb`
 ***************************************************************************/
PRIVATE json_t *record_build(
    const char *command,
    json_t *kw,
    const char *date,
    const sdata_desc_t *command_table,
    const char *verb
)
{
    char inner[NAME_MAX] = "";
    char inner_other_case[NAME_MAX] = "";
    BOOL inner_in_text = FALSE;
    BOOL has_other_case = FALSE;
    BOOL wrapper = is_wrapper(verb);
    size_t command_len = strlen(command);
    if(wrapper && command_len <= AUDIT_SCAN_BUDGET) {
        inner_command(
            command, kw, verb, command_table,
            inner, sizeof(inner), &inner_in_text,
            inner_other_case, sizeof(inner_other_case), &has_other_case
        );
    }

    redact_ctx_t ctx = {
        .command_table = command_table,
        .tty = (strcmp(verb, TTY_WRITE) == 0 || strcmp(inner, TTY_WRITE) == 0 ||
            strcmp(inner_other_case, TTY_WRITE) == 0)? TRUE: FALSE,
        .value_is_secret = FALSE,
        .budget = AUDIT_SCAN_BUDGET
    };
    if(command_len <= AUDIT_SCAN_BUDGET) {
        ctx.value_is_secret = names_secret_attribute(command, command_len, kw);
    } else {
        ctx.value_is_secret = kw_names_secret_attribute(kw);
    }
    if(!ctx.value_is_secret && wrapper && json_is_object(kw)) {
        /*
         *  kw.command, and a key `command` in another case too (it does not
         *  run, but it is written: the redaction is never looser)
         */
        const char *key;
        json_t *jn_inner;
        json_object_foreach(kw, key, jn_inner) {
            if(strcasecmp(key, "command") != 0 || !json_is_string(jn_inner) ||
                    json_string_length(jn_inner) > AUDIT_SCAN_BUDGET) {
                continue;
            }
            if(names_secret_attribute(json_string_value(jn_inner), json_string_length(jn_inner), NULL)) {
                ctx.value_is_secret = TRUE;
                break;
            }
        }
    }

    /*
     *  A nested line (the wrapper's own, or the one it forwards): its
     *  bare words are not written
     */
    BOOL forwarded = (!wrapper && forwarded_by_wrapper(kw))? TRUE: FALSE;
    char *command_masked = NULL;
    if((wrapper || forwarded) && command_len <= ctx.budget) {
        command_masked = mask_nested_line(command, command_len, wrapper, &ctx);
    } else if(command_len <= ctx.budget) {
        command_masked = mask_shell_quote_words(command, command_len, &ctx);
    }
    char *command_redacted = NULL;
    const char *command_text = command;
    if(!ctx.no_memory) {
        const char *text = command_masked? command_masked: command;
        command_redacted = record_command_text(text, verb, &ctx);
        command_text = command_redacted? command_redacted: text;
    }
    if(ctx.no_memory) {
        command_text = NOT_WRITTEN_NO_MEMORY;   // Error already logged
        ctx.no_memory = FALSE;
    }
    json_t *jn_record = NULL;

    if(command_is_read_only(command, kw, verb, wrapper, inner, has_other_case)) {
        /*
         *  command, date, user: nothing else. A wrapper names the command
         *  it carries when the text does not.
         */
        json_t *jn_command = (wrapper && !inner_in_text)?
            json_sprintf("%s command=%s", command_text, inner):
            json_string(command_text);
        jn_record = json_pack("{s:o, s:s, s:o}",
            "command", jn_command,
            "date", date,
            "user", command_user(kw)
        );

    } else {
        json_t *jn_kw = json_object();
        if(json_is_object(kw)) {
            const char *key;
            json_t *value;
            json_object_foreach(kw, key, value) {
                if(strcmp(key, "__md_iev__") == 0) {
                    continue;   // See source_summary()
                }
                if(strcmp(key, "__command__") == 0 && json_is_string(value) &&
                        strcmp(json_string_value(value), command) == 0) {
                    continue;   // The command text again
                }
                json_t *jn_value;
                if((wrapper || forwarded) && strcasecmp(key, "command") == 0) {
                    jn_value = redacted_nested_member(key, value, &ctx);
                } else if(strcmp(key, "__command__") == 0 && json_is_string(value) &&
                        line_is_wrapper(json_string_value(value),
                            json_string_value(value) + json_string_length(value))) {
                    jn_value = redacted_nested_member(key, value, &ctx);
                } else {
                    jn_value = redacted_member(key, value, &ctx);
                }
                json_object_set_new(jn_kw, key, jn_value);
            }
        }

        jn_record = json_pack("{s:s, s:s, s:o}",
            "command", command_text,
            "date", date,
            "user", command_user(kw)
        );
        if(jn_record) {
            json_t *jn_source = source_summary(kw);
            if(jn_source) {
                json_object_set_new(jn_record, "source", jn_source);
            }
            json_object_set_new(jn_record, "kw", jn_kw);
        } else {
            JSON_DECREF(jn_kw)
        }
    }

    GBMEM_FREE(command_redacted);
    GBMEM_FREE(command_masked);
    if(!jn_record) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot build the audit record",
            "command",      "%.64s", verb,
            NULL
        );
    }
    return jn_record;
}

/***************************************************************************
 *  Build the audit record of a command, see audit_record.h
 ***************************************************************************/
PUBLIC json_t *audit_record_build(
    const char *command,
    json_t *kw,         // not owned
    const char *date,
    const sdata_desc_t *command_table
)
{
    if(!command) {
        command = "";
    }
    if(!date) {
        date = "";
    }
    char verb[NAME_MAX];
    command_word(command, command_table, verb, sizeof(verb));
    return record_build(command, kw, date, command_table, verb);
}

/***************************************************************************
 *  The record of a run of writes of one burst
 ***************************************************************************/
PRIVATE json_t *tty_record(
    const char *date,
    const char *until,
    const char *user,
    const char *console,
    json_int_t writes,
    json_int_t bytes,
    json_t *jn_source    // not owned
)
{
    json_t *jn_record = json_pack("{s:s, s:s, s:s, s:o, s:I, s:I}",
        "command",  TTY_WRITE,
        "date",     date,
        "user",     user,           // already written by command_user()
        "console",  peer_field(console),
        "writes",   writes,
        "bytes",    bytes
    );
    if(!jn_record) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot build the audit record of a console write",
            "console",      "%.64s", console,
            NULL
        );
        return NULL;
    }
    if(until) {
        json_object_set_new(jn_record, "until", json_string(until));
    }
    if(json_is_object(jn_source)) {
        json_object_set(jn_record, "source", jn_source);
    }
    return jn_record;
}

/*
 *  End a burst: the record of the writes after its first one, if any
 */
PRIVATE void tty_close_burst(json_t *jn_burst, const char *console, json_t *jn_records)
{
    json_int_t writes = json_integer_value(json_object_get(jn_burst, "writes"));
    if(writes <= 0) {
        return;
    }
    json_t *jn_record = tty_record(
        json_string_value(json_object_get(jn_burst, "date")),
        json_string_value(json_object_get(jn_burst, "until")),
        json_string_value(json_object_get(jn_burst, "user")),
        console,
        writes,
        json_integer_value(json_object_get(jn_burst, "bytes")),
        json_object_get(jn_burst, "source")
    );
    if(jn_record) {
        json_array_append_new(jn_records, jn_record);
    }
}

/***************************************************************************
 *  End the bursts: all, or those whose interval has passed
 ***************************************************************************/
PRIVATE void tty_close_bursts(json_t *jn_bursts, BOOL all, json_t *jn_records)
{
    const char *console;
    json_t *jn_burst;
    void *tmp;
    json_object_foreach_safe(jn_bursts, tmp, console, jn_burst) {
        uint64_t deadline = (uint64_t)json_integer_value(json_object_get(jn_burst, "deadline"));
        if(all || test_msectimer(deadline)) {
            tty_close_burst(jn_burst, console, jn_records);
            json_object_del(jn_bursts, console);
        }
    }
}

PUBLIC void audit_tty_close_bursts(json_t *jn_bursts, json_t *jn_records)
{
    if(!json_is_object(jn_bursts) || !json_is_array(jn_records)) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "jn_bursts must be a dict and jn_records a list",
            NULL
        );
        return;
    }
    tty_close_bursts(jn_bursts, TRUE, jn_records);
}

/***************************************************************************
 *  Console writes of a command whose word is `verb`: TRUE if it is a
 *  write-tty (its records are made here)
 ***************************************************************************/
PRIVATE BOOL tty_command(
    json_t *jn_bursts,
    const char *command,
    json_t *kw,
    const char *date,
    unsigned burst_seconds,
    const char *verb,
    json_t *jn_records
)
{
    tty_close_bursts(jn_bursts, FALSE, jn_records);

    if(strcmp(verb, CLOSE_CONSOLE) == 0) {
        tty_close_bursts(jn_bursts, TRUE, jn_records);
        return FALSE;   // close-console has its own record
    }
    if(strcmp(verb, TTY_WRITE) != 0) {
        return FALSE;
    }

    const char *text = (strlen(command) <= AUDIT_SCAN_BUDGET)? command: "";    // beyond: the kw only
    char *console = param_value(text, kw, "name");
    char *content64 = param_value(text, kw, CONTENT64_KEY);
    ssize_t size = content64? base64_decoded_size(content64, strlen(content64)): -1;
    json_int_t bytes = (size > 0)? (json_int_t)size: 0;
    json_t *jn_user = command_user(kw);
    const char *user = json_string_value(jn_user);
    json_t *jn_source = source_summary(kw);
    const char *console_name = console? console: "";

    json_t *jn_burst = json_object_get(jn_bursts, console_name);
    if(jn_burst) {
        const char *burst_user = json_string_value(json_object_get(jn_burst, "user"));
        json_t *burst_source = json_object_get(jn_burst, "source");
        BOOL same_source = (!jn_source && json_is_null(burst_source)) ||
            (jn_source && json_equal(jn_source, burst_source));
        if(strcmp(burst_user? burst_user: "", user) != 0 || !same_source) {
            tty_close_burst(jn_burst, console_name, jn_records);
            json_object_del(jn_bursts, console_name);
            jn_burst = NULL;
        }
    }

    if(jn_burst) {
        /*
         *  Counted in its burst: written when the burst ends
         */
        json_int_t writes = json_integer_value(json_object_get(jn_burst, "writes"));
        if(writes == 0) {
            json_object_set_new(jn_burst, "date", json_string(date));
        }
        json_object_set_new(jn_burst, "writes", json_integer(writes + 1));
        json_object_set_new(jn_burst, "bytes",
            json_integer(json_integer_value(json_object_get(jn_burst, "bytes")) + bytes)
        );
        json_object_set_new(jn_burst, "until", json_string(date));

    } else {
        /*
         *  A new burst: its first write is written at once
         */
        json_t *jn_record = tty_record(date, NULL, user, console_name, 1, bytes, jn_source);
        if(jn_record) {
            json_array_append_new(jn_records, jn_record);
        }
        json_object_set_new(jn_bursts, console_name, json_pack("{s:s, s:O, s:I, s:I, s:I, s:s, s:s}",
            "user",     user,
            "source",   jn_source? jn_source: json_null(),
            "deadline", (json_int_t)start_msectimer((uint64_t)burst_seconds * 1000),
            "writes",   (json_int_t)0,
            "bytes",    (json_int_t)0,
            "date",     "",
            "until",    ""
        ));
    }

    JSON_DECREF(jn_source)
    JSON_DECREF(jn_user)
    GBMEM_FREE(console);
    GBMEM_FREE(content64);
    return TRUE;
}

/***************************************************************************
 *  Parameters of the public functions
 ***************************************************************************/
PRIVATE BOOL bursts_and_records_ok(json_t *jn_bursts, json_t *jn_records, const char *fn)
{
    if(!json_is_object(jn_bursts) || !json_is_array(jn_records)) {
        gobj_log_error(0, 0,
            "function",     "%s", fn,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "jn_bursts must be a dict and jn_records a list",
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Console writes, see audit_record.h
 ***************************************************************************/
PUBLIC BOOL audit_tty_command(
    json_t *jn_bursts,
    const char *command,
    json_t *kw,
    const char *date,
    unsigned burst_seconds,
    const sdata_desc_t *command_table,
    json_t *jn_records
)
{
    if(!bursts_and_records_ok(jn_bursts, jn_records, __FUNCTION__)) {
        return FALSE;
    }
    if(!command) {
        command = "";
    }
    if(!date) {
        date = "";
    }
    char verb[NAME_MAX];
    command_word(command, command_table, verb, sizeof(verb));
    return tty_command(jn_bursts, command, kw, date, burst_seconds, verb, jn_records);
}

/***************************************************************************
 *  The records of one command, see audit_record.h
 ***************************************************************************/
PUBLIC int audit_command_records(
    json_t *jn_bursts,
    const char *command,
    json_t *kw,
    const char *date,
    unsigned burst_seconds,
    const sdata_desc_t *command_table,
    json_t *jn_records
)
{
    if(!bursts_and_records_ok(jn_bursts, jn_records, __FUNCTION__)) {
        return -1;
    }
    if(!command) {
        command = "";
    }
    if(!date) {
        date = "";
    }
    char verb[NAME_MAX];
    command_word(command, command_table, verb, sizeof(verb));   // once for both
    if(tty_command(jn_bursts, command, kw, date, burst_seconds, verb, jn_records)) {
        return 0;
    }
    json_t *jn_record = record_build(command, kw, date, command_table, verb);
    if(!jn_record) {
        return -1;  // Error already logged
    }
    json_array_append_new(jn_records, jn_record);
    return 0;
}
