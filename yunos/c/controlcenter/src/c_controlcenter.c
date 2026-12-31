/***********************************************************************
 *          C_CONTROLCENTER.C
 *          Controlcenter GClass.
 *
 *          Control Center of Yuneta Systems
 *
 *  The agents of the nodes dial out to it (`__input_side__`), the web
 *  consoles and `ycommand` connect to it (`__top_side__`), and it carries
 *  one to the other: `command-agent` / `stats-agent` forward a command to
 *  a node's agent and relay its answer, the PTY mirror, the pushed
 *  `EV_YUNO_STATS` and the answers of the agent's own requests (read-file,
 *  view-config, ...: EV_READ_FILE, EV_VIEW_CONFIG, ...) travel back to the
 *  client that asked.
 *
 *  Its treedb, `treedb_controlcenter` (treedb_schema_controlcenter.c),
 *  keeps the NODES and the keys of their agents (below).
 *      my-permissions                      what the user who asks may do here
 *  Up to 7.34.37 it also kept the SCENARIOS (sets of yunos to run and
 *  watch, with their runs): they live in the deploy center now, which runs
 *  them through command-agent, and 7.34.38 removed them (schema_version 8;
 *  the topics `scenarios` and `scenario_runs` stay on disk, unread).
 *  When what a user may do changes in the `authz` store -- a role created,
 *  changed or deleted, a role given or taken -- it publishes
 *  EV_PERMISSIONS_CHANGED (public, no data) to the clients that subscribed,
 *  which ask `my-permissions` again: a console shows the new controls
 *  without a reload. A user's own record is not watched: it changes at every
 *  login (its sessions), and disabling or deleting a user drops its sessions.
 *
 *  It publishes EV_NODE_ERRORS (public, permission read-node-errors) to the
 *  clients that subscribed: the warnings and errors of a node, grouped, as
 *  its agent tells them (EV_LOG_ERRORS, log_errors_to_controlcenter of the
 *  agent).
 *
 *  A web client is told apart by its CONNECTION, not by the name of its
 *  channel in `__top_side__`: that name is taken by the next client once
 *  it closes. Each connection gets a number when it opens
 *  (`cc_connection`, in the channel's user data), stamped on what it sends
 *  to an agent (command-agent, stats-agent); what comes back later -- the
 *  answer of a command or of a stats, the PTY of an open-console, an
 *  EV_YUNO_STATS still pushed by a watch that has not expired -- reaches
 *  the channel only if it is still that connection.
 *  And only from the agent it asked: a console's events only for a console
 *  it asked THAT agent to open, a watch's readings only from the agent it
 *  asked the watch of (record_stream_request(), stream_not_asked()).
 *  What it relays of an agent, to a web client or to a link, says which
 *  node gave it: `cc_answered_by` in its __md_iev__, the uuid and the host
 *  of the card of that agent's session, written here over whatever the
 *  agent wrote (stamp_answering_agent()). So an answer with no
 *  `cc_answered_by` is this control center's own. And the dispatch answer
 *  of a request it sends to an agent (command-agent, stats-agent,
 *  info-machine: "Command sent to 1 nodes") says where the
 *  request went: its `data` is {agent_id, id, host}, the agent_id as the
 *  client gave it and the node uuid and the host of the session it went to
 *  (sent_to_node()). A client learns from it which node a name reaches,
 *  as find_agent_channel() decided it, and takes for that name only the
 *  answers stamped with that uuid.
 *
 *  Users are NOT kept here: who may use this yuno is its C_AUTHZ's store.
 *
 *  NODE KEYS (7.30.10+). An agent shows who it is with its own pair (the
 *  client certificate of its link, made on each node), and this yuno pins
 *  each node uuid to the key it accepted: the `nodes` topic of its treedb
 *  (state pending / accepted / refused, the accepted key `spki_sha256`, the
 *  last key presented that is not it, hostname, address, when). An agent
 *  that opens its session is checked at its EV_ON_OPEN (check_node_key()):
 *    - a node never seen is recorded `pending`, with the key it presented
 *      (refused with `enforce_node_keys`: kept knocking, not recorded);
 *    - an accepted node must present ITS key: another key, or none, is
 *      said (WARNING) and, with `enforce_node_keys`, refused;
 *    - a pending or refused node is refused with `enforce_node_keys`;
 *    - a node that presents no key and has none accepted (an agent of
 *      before 7.30.10) is let in while `allow_nodes_without_key`;
 *    - a node accepted without key (`accepted_without_key`, accept-node
 *      without_key=1: the operator's decision about an agent of before,
 *      which can present none) is let in with no key while
 *      `allow_nodes_without_key`, as a pending one, and its agent that
 *      presents a key is said (WARNING) and, with `enforce_node_keys`,
 *      refused: that key is accepted with accept-node, read on the node.
 *      It is reached as a pending node (by its uuid, or by the hostname
 *      its agent gives), and no enrollment accepts a key for it.
 *  A refused agent's channel is dropped and skipped by the commands that
 *  look for an agent, and its open writes nothing. A card whose id, host,
 *  yuno_version or os pretty_name is not a string (or an id or a host too
 *  long; a version or an os too long is read cut to 64), is refused
 *  so too, enforce or not. Without `enforce_node_keys` nothing is refused: the
 *  keys are recorded, so an operator can accept the nodes that run before
 *  it is switched on. `list-nodes`, `accept-node` (pins the key GIVEN, read
 *  on the node itself: never the one presented; one key for one node: a
 *  key accepted for another node is refused) and `refuse-node`
 *  (permission `manage-nodes`). A decision drops the node's sessions it
 *  does not let in now (with `enforce_node_keys`, or logged in by the key).
 *  The keys are the listeners' business: a C_TCP_S with
 *  "ssl_verify_mode": "request" asks the client for its certificate.
 *  A node is reached (command-agent, stats-agent, write-tty, drop-agent)
 *  by the uuid its session was accepted for, or by a
 *  hostname that ONE node gives: a hostname is only what an agent writes
 *  in its card, so it names an accepted node by its record (which takes
 *  it only from a session that logged in by its key), and any other node
 *  only by the card of its agent in session; a name two nodes give, or
 *  that is a session's uuid and another node's hostname, is refused
 *  (find_agent_channel()).
 *  An accepted key is also the agent's LOGIN (7.30.11+): mt_authenticate()
 *  authenticates the identity card of an agent that presents it, as
 *  `agent:<node uuid>` reaching this service only, with no token; a key not
 *  accepted with no token is refused, and nothing of it is written: it is
 *  kept in memory (`knocking`, capped by max_knocking_nodes, the first key of
 *  a uuid kept) for list-nodes, with a WARNING every knocking_warning_period
 *  while it goes on knocking (a refused node too, out of the table). A knock
 *  evicted from a full table leaves its key behind (`evicted`, capped by
 *  max_evicted_knocks, a ring): back with another key, its uuid is not
 *  kept. Both are in memory only: a restart forgets them, and the nodes
 *  knock again. Anything else is C_AUTHZ's. The WARNINGs of agents that are
 *  not authenticated (a uuid that enters the table, a card that is not
 *  valid) are at most max_knock_warnings per knocking_warning_period, the
 *  rest counted (knock_warning_due()): anyone who reaches the port makes a
 *  new uuid, or a bad card, at every connection.
 *
 *  NODE ENROLLMENT (7.31.15+). `open-enrollment minutes= max_nodes=`
 *  (permission `manage-nodes`) opens a window in which the key that the
 *  agent of a node presents is accepted BY ITSELF at its authentication,
 *  with no token: for a migration of the control center, or a batch of new
 *  boxes, where accepting each key read on its node is the slow part. Only
 *  a uuid with no key accepted: never one accepted with another key (that
 *  is taking a node), never a refused one, never one let in with no key
 *  (an agent of before, which presents none: a key under its uuid is
 *  somebody else's), never a uuid that came with two keys (which one is
 *  the node's?), never a key accepted for another node. A full knocking
 *  table evicts a uuid that came with two keys last (while such uuids hold
 *  half the table at most), and when one is evicted all the same (a flood
 *  of knocks) an open enrollment closes and none opens for
 *  `mark_evicted_quarantine` (an hour), a WARNING: a flood can keep the
 *  enrollment shut, never slip a key in. A
 *  uuid of one key that a flood evicts keeps its key in `evicted`: the
 *  enrollment refuses it with another key ("it knocked with another key"),
 *  and from then on with either key (the tombstone is disputed, as a uuid
 *  of two keys in the table), and accepts it with its own key alone, so a
 *  batch of nodes larger than the knocking table closes nothing (up to
 *  7.31.29 the flood wiped the key, and another key took the uuid). A full
 *  ring of tombstones that overwrites a live one closes the enrollment so,
 *  as the eviction of a uuid of two keys. A refused knock is said
 *  the first time in each enrollment and then at the pace of the table,
 *  never once per knock.
 *  It closes when its minutes (1-60) are over, when it has accepted
 *  max_nodes (1-256), with `close-enrollment`, or when the control center
 *  pauses: it lives in memory only, a restart does not open it again. Each
 *  node it accepts is decided by `enrollment:<who opened it>`, and is said
 *  with an INFO (its address and hostname); the opening is a WARNING, the
 *  closing an INFO with why. `list-nodes` says in its comment that it is
 *  open. While it is open, anybody who reaches the port with a uuid never
 *  accepted is accepted: open it only for the minutes it is needed.
 *
 *  OPERATOR ASSERTIONS (7.30.9+). What it forwards to an agent says who
 *  asks in `__username__`, which the agent believes -- unless it verifies
 *  it (C_IEVENT_CLI `verify_operator`). For that, with
 *  `operator_assertion_key`, each command for an agent that announces
 *  `knows_operator_assertion` carries `__operator_assertion__`: a JWT
 *  (ES256) signed here, `iss` = `operator_assertion_issuer`, `sub` = the
 *  operator (the user C_IEVENT_SRV authenticated -- an email, or a local
 *  `yuneta`), `aud` = the node uuid of
 *  that agent (its identity card),
 *  living `operator_assertion_lifetime` seconds. write-tty carries one
 *  too (7.32.5+): the agents ask the operator for open-console before a
 *  key reaches a console. The agent verifies it
 *  with the public key in its C_AUTHZ `assertion_jwks`. The operator's
 *  login token never leaves this yuno: an assertion is good on one node,
 *  for a minute, and never at a login. A request with no user gets none,
 *  and the agent runs it as its `service_principal`. An agent of before is
 *  given none (it would hand an unknown key to its command).
 *
 *          Copyright (c) 2020 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <grp.h>
#include <ctype.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <pwd.h>
#include <time.h>
#include <jwt.h>
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include "c_controlcenter.h"
#include "treedb_schema_controlcenter.c"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  The filters of list-agents/list-nodes are PCRE2 patterns run with limits
 *  (compile_node_filters(), node_filter_search()), and the costs below were
 *  measured with PCRE2 10.49 on the dev machine.
 *
 *  What bounds a search. PCRE2's match limit counts FRAMES (backtracking
 *  points), not the work done inside one, and it starts from zero at EACH
 *  start position. So a pattern can keep every position under any limit
 *  and still cost: (?:[\s\S]?){12}(?:~?~?...x100){75}(?!)|$ (229 bytes,
 *  16 KB compiled) stays under 5000 frames a position and took 2.9 s on a
 *  uuid, 5.4 s on 64 bytes, in ONE search. Inside a frame PCRE2 goes
 *  forward in the code, and without a back-reference (refused,
 *  node_filter_refused_form()) an item that does not move forward in the
 *  field reads one or two bytes of it: the work of a frame is bounded by
 *  the code and by the field (64 bytes at most). So:
 *    - the compiled code is NODE_FILTER_COMPILED_MAX at most, 1 KB: what an
 *      operator writes compiles to a few hundred bytes of code (^web- 16,
 *      six uuids in an alternation 464, a uuid's shape 207);
 *    - a search runs first with NODE_FILTER_FIRST_LIMIT frames a position,
 *      100 (what an operator writes needs from 1 to 40; `.*x.*` about one
 *      a byte of the field);
 *    - only when that limit is hit it runs again position by position
 *      (PCRE2_ANCHORED at each start), with NODE_FILTER_MATCH_LIMIT frames
 *      a position, 5000 (`.*a.*b.*c` needs 998 on hex fields,
 *      `.*a.*b.*c.*d` 4289), asking the budget of the command BEFORE EACH
 *      POSITION.
 *  The ceiling is in frames: 100 at each of 65 positions for a first
 *  search, which asks no clock, and 5000 for one position. What a frame
 *  costs is measured, not proven. The worst measured, with the worst
 *  patterns found under 256 bytes and 1 KB of code, on fields of 64 bytes
 *  (pinned to one core, the median of 5 rounds of 8 runs; single runs took
 *  up to twice that while the machine was busy), is a code filled with one
 *  item after a tree of empty alternatives: a first search 14 ms (some 870
 *  \b at 99 frames on each position), one position 10 ms (some 790 \B at
 *  4900 frames), about 2 us a frame. Under (*UCP), refused, each \b reads
 *  the Unicode tables: a first search took 23 ms. With back-references,
 *  refused, (?i) and 150 optional ones to 32 bytes, one position took
 *  23 ms (42 ms under (*UCP)). The budget of all
 *  the searches of a command is NODE_FILTER_BUDGET_MS, 50, started at its
 *  first search, and asked before every call of pcre2_match(): so a command
 *  spends in its filters 50 ms plus its longest call, 14 ms worst measured.
 *  On 556 rows (300 records, 256 knocks) of 63 hex bytes an ordinary
 *  filter takes 0.3 ms at most, `.*a.*b.*c` 1 ms and `.*a.*b.*c.*d` 2 ms
 *  (5 and 16 ms while they were tried at every position, not only at the
 *  start of the field), so 50 ms leaves room for what an operator writes  */
#define NODE_FILTER_PATTERN_MAX     256
#define NODE_FILTER_COMPILED_MAX    1024
#define NODE_FILTER_FIRST_LIMIT     100
#define NODE_FILTER_MATCH_LIMIT     5000
#define NODE_FILTER_DEPTH_LIMIT     5000
#define NODE_FILTER_HEAP_LIMIT      1024
#define NODE_FILTER_BUDGET_MS       50

/*  The longest node uuid: what node_uuid() holds (its buffer of 64)  */
#define NODE_ID_MAX     63

/*  What the control center reads of the yuno_version and the os pretty
 *  name of an agent's card: their first 64 bytes, cut at a UTF-8 boundary
 *  (card_text()). The filters of list-agents/list-nodes match them, and the
 *  cost of a match grows with the length of its field  */
#define CARD_TEXT_MAX   64

/*  The longest open enrollment, in minutes, and the most nodes it accepts  */
#define MAX_ENROLLMENT_MINUTES  60
#define MAX_ENROLLMENT_NODES    256


/*  The causes of mark_evicted(), a bit each: each one is said once a
 *  quarantine  */
#define MARK_TWO_KEYS_EVICTED       0x01
#define MARK_TOMBSTONE_OVERWRITTEN  0x02
#define MARK_NO_TOMBSTONE_KEPT      0x04

/*  The shortest window of those WARNINGs, in seconds  */
#define MARK_SAID_WINDOW_MIN        60

/*  An open with nothing else changed, and a close, write the last_seen of
 *  their node only when it is this old, in seconds: a link that comes and
 *  goes does not append a record at every open  */
#define LAST_SEEN_STEP  3600
#define MAX_NODE_ALERTS     20      // alerts of a node, the last one says how many more it has
#define MAX_NODES_ALERTS    500     // of all the nodes: with no room, a node has the one that says how many
#define MAX_ALERT_DETAIL    1024    // bytes of the text of each one
#define MAX_LOG_ERRORS      100     // rows of an EV_LOG_ERRORS of a node, what its logcenter sends at most
#define MAX_LOG_ERROR_TEXT  256     // bytes of each text of a row
#define MAX_LOG_ERRORS_PER_MINUTE 120 // events of a session: its logcenter sends one a second at most
#define MAX_KEY_COPY        (64*1024) // bytes of the wrapped keys of an EV_STORE_KEY_COPY, what a holder takes at most
#define KEY_COPY_TIMEOUT    20000   // ms that a holder has to answer, before the 30 seconds that the node waits
#define MAX_KEY_COPY_TEXT   256     // bytes of the comment of a holder
#define MAX_ALERT_ID        512     // and of what names it (its yuno, its kind, its gobj, why): what the agent keeps of an id

/*  A store event that does not come from the store: one warning per this
 *  window, in ms  */
#define STORE_FORGED_LOG_INTERVAL   (10*1000)

/*  The consoles a web client may have asked one agent to open and not
 *  seen closed yet (console_requests): an agent opens 30 by default (its
 *  max_consoles)  */
#define MAX_CONSOLE_REQUESTS    64

/*  What the users store publishes when something in it changes  */
#define AUTHZ_STORE_EVENTS {                \
    EV_TREEDB_NODE_CREATED,                 \
    EV_TREEDB_NODE_UPDATED,                 \
    EV_TREEDB_NODE_DELETED,                 \
    EV_TREEDB_NODE_LINKED,                  \
    EV_TREEDB_NODE_UNLINKED,                \
    0                                       \
}

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  The filters of list-agents and list-nodes: one regular expression
 *  (PCRE2) per field of a node, all of them to match
 */
typedef enum {
    NODE_FILTER_UUID = 0,
    NODE_FILTER_VERSION,
    NODE_FILTER_HOSTNAME,
    NODE_FILTER_OS,
    NODE_FILTERS
} node_filter_field_t;

typedef struct {
    const char *param;
    pcre2_general_context *general;     // its memory goes through gbmem
    pcre2_code *re;                     // NULL: no filter on this field
    pcre2_match_data *match_data;
    pcre2_match_context *match_context; // the NODE_FILTER_*_LIMIT
    /*  Where a match can start, from pcre2_pattern_info() at compile: the
     *  positions node_filter_search() skips, as one search skips them  */
    BOOL anchored;                      // at the start of the field only
    BOOL startline;                     // at the start or after a \n only
    int first_unit;                     // -1 none; else only at this byte...
    int first_unit_other;               // ...or at this one (its other ASCII case)
    const uint8_t *first_bitmap;        // NULL none; else only at a byte of this set
    uint32_t min_length;                // no match is shorter
    int failed;                         // the first pcre2_match() error (its limit): matches nothing more
    /*  Of the command, in filters[0]: the budget of all its searches  */
    uint64_t budget;                    // msectimer: NODE_FILTER_BUDGET_MS from the first search (0: none yet)
    BOOL budget_spent;                  // spent: no node is judged any more
    int not_judged;                     // nodes not judged once it was spent
} node_filter_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_logout_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_agents(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_command_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_stats_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_drop_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_accept_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *presented_key_compared(
    hgobj gobj,
    const char *node_id,
    const char *compared,
    const char *spki,
    char *presented,
    size_t presented_size
);
PRIVATE json_t *cmd_refuse_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_lost_alert(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_enrollment(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_close_enrollment(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *enrollment_status(hgobj gobj);
PRIVATE void close_enrollment(hgobj gobj, const char *why);
PRIVATE void mark_evicted(hgobj gobj, const char *node_id, int cause);
PRIVATE BOOL enroll_node(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    char *refusal,
    size_t refusal_size
);
PRIVATE void say_enrollment_refusal(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    const char *refusal
);
PRIVATE BOOL key_accepted_for_another_node(
    hgobj gobj,
    const char *spki,
    const char *node_id,
    char *other,
    size_t other_size
);
PRIVATE BOOL check_node_key(hgobj gobj, json_t *kw_open);
PRIVATE BOOL node_id_shaped(json_t *jn_id);
PRIVATE const char *card_texts_refused(json_t *card);
PRIVATE const char *card_text(const char *text, char buf[CARD_TEXT_MAX + 1]);
PRIVATE void drop_sessions_not_accepted(
    hgobj gobj,
    const char *node_id,
    const char *state,
    const char *spki
);
PRIVATE const char *note_knocking_node(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    const char *enroll_refusal,
    BOOL *in_table
);
PRIVATE void remember_evicted_knock(hgobj gobj, const char *node_id, json_t *knock);
PRIVATE BOOL refused_knock_due(hgobj gobj, const char *node_id, json_int_t *knocks);
PRIVATE const char *record_node_key(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    BOOL without_key_ok,
    BOOL by_key,
    BOOL enforce,
    const char *username,
    const char **warning
);
PRIVATE BOOL agent_is_refused(hgobj agent_srv);
PRIVATE const char *card_str(json_t *card, const char *key);
PRIVATE json_t *card_host_json(json_t *card);
PRIVATE const char *card_host(json_t *card);
PRIVATE const char *card_os(json_t *card);
PRIVATE void node_state(hgobj gobj, const char *node_id, char *state, size_t statesz);
PRIVATE json_t *say_why_no_agent(hgobj gobj, const char *agent_id);
PRIVATE json_t *compile_node_filters(hgobj gobj, json_t *kw, node_filter_t filters[NODE_FILTERS]);
PRIVATE BOOL node_filters_match(
    node_filter_t filters[NODE_FILTERS],
    const char *uuid,
    const char *version,
    const char *hostname,
    const char *os
);
PRIVATE void free_node_filters(node_filter_t filters[NODE_FILTERS]);
PRIVATE const char *node_filter_refused_form(pcre2_code *re, const char *pattern);
PRIVATE void node_filter_read_start(node_filter_t *filter);
PRIVATE BOOL node_filter_can_start(node_filter_t *filter, const char *field, size_t len, size_t pos);
PRIVATE int node_filter_search(node_filter_t *filter, const char *field, uint64_t budget, BOOL *spent);
PRIVATE BOOL node_filters_failed(
    node_filter_t filters[NODE_FILTERS],
    char *said,
    size_t said_size
);
PRIVATE BOOL same_address(const char *a, const char *b);
PRIVATE hgobj agent_channel_of_uuid(hgobj gobj, const char *uuid);
PRIVATE json_t *agent_channels_by_uuid(hgobj gobj);
PRIVATE hgobj find_agent_channel(hgobj gobj, const char *agent_id, BOOL *ambiguous);

PRIVATE json_t *cmd_my_permissions(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *forward_to_agent(hgobj gobj, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_machine(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE int ac_authz_store_changed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
GOBJ_DECLARE_EVENT(EV_PERMISSIONS_CHANGED);     // defined with the gclass, below
PRIVATE BOOL user_may(hgobj gobj, const char *permission, json_t *kw, hgobj src);
PRIVATE const char *username_of(hgobj gobj, json_t *kw, hgobj src);
PRIVATE BOOL requester_listens(hgobj requester);
PRIVATE BOOL requester_is_listening(hgobj gobj, hgobj requester, gobj_event_t event);
PRIVATE hgobj channel_of_side(hgobj side, hgobj g);
PRIVATE BOOL can_read_node_errors(hgobj gobj, hgobj subscriber, const char *refusal);
PRIVATE json_int_t connection_number(hgobj channel);
PRIVATE BOOL same_connection(hgobj gobj, json_t *kw, hgobj channel);
PRIVATE void report_twin_agents(hgobj gobj, json_t *identity_card);
PRIVATE void stamp_client_connection(hgobj gobj, json_t *kw, hgobj src);
PRIVATE json_t *kw_to_agent(hgobj gobj, json_t *kw, hgobj src, hgobj agent_channel);
PRIVATE int load_assertion_key(hgobj gobj);
PRIVATE int add_operator_assertion(hgobj gobj, json_t *kw_agent, const char *username, hgobj agent_channel);
PRIVATE BOOL client_relays(json_t *kw, gobj_event_t event);
PRIVATE void record_link_request(hgobj gobj, hgobj src, hgobj agent_srv);
PRIVATE void record_client_request(hgobj gobj, hgobj src, hgobj agent_srv);
PRIVATE const char *record_stream_request(
    hgobj gobj,
    hgobj src,
    hgobj agent_srv,
    const char *cmd2agent,
    json_t *kw
);
PRIVATE size_t console_requests_of(json_t *consoles, const char *client);
PRIVATE void forget_console_request(
    hgobj agent_channel,
    const char *name,
    const char *client,
    json_int_t connection
);
PRIVATE void forget_stamped_console_request(hgobj gobj, json_t *kw, hgobj agent_channel, hgobj client);
PRIVATE void forget_client_stream_requests(hgobj gobj, hgobj client_channel);
PRIVATE BOOL client_asked_agent(hgobj gobj, gobj_event_t event, json_t *kw, hgobj requester);
PRIVATE const char *stream_not_asked(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    hgobj agent_channel,
    hgobj requester,
    json_int_t connection
);
PRIVATE json_t *refused_by_agent_link(hgobj gobj, const char *what, json_t *webix, json_t *kw);
PRIVATE hgobj requester_of_route(
    hgobj gobj,
    json_t *kw,
    char *dst_service,
    size_t dst_service_size,
    BOOL *reconnected
);
PRIVATE hgobj requester_of_answer(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    char *dst_service,
    size_t dst_service_size
);
PRIVATE int relay_to_requester(hgobj gobj, gobj_event_t event, json_t *kw, hgobj requester);
PRIVATE BOOL client_takes_no_more(hgobj gobj, gobj_event_t event, hgobj channel);
PRIVATE void stamp_answering_agent(hgobj gobj, json_t *kw, hgobj agent_channel);
PRIVATE json_t *sent_to_node(hgobj gobj, const char *agent_id, hgobj agent_srv);
PRIVATE BOOL is_from_agent_side(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE void say_pending_drops(hgobj gobj, const char *when, BOOL only_ended);
PRIVATE void arm_drops_timer(hgobj gobj);
PRIVATE BOOL node_has_lost_alert(hgobj gobj, json_t *node);
PRIVATE json_t *presented_keys_by_uuid(hgobj gobj);
PRIVATE BOOL node_is_connected(hgobj gobj, json_t *node, json_t *jn_presented);
PRIVATE void note_lost_node(hgobj gobj, json_t *node, json_int_t since);
PRIVATE void save_last_seen(hgobj gobj, json_t *node, json_int_t now);
PRIVATE void save_last_seen_of_connected(hgobj gobj);
PRIVATE void review_lost_node(hgobj gobj, json_t *node);
PRIVATE void restart_time_of_lost_nodes(hgobj gobj);
PRIVATE void note_nodes_not_connected(hgobj gobj);
PRIVATE BOOL watches_users_store(hgobj gobj, hgobj gobj_treedb_authzs);
PRIVATE void watch_users_store(hgobj gobj);
PRIVATE void forget_lost_node(hgobj gobj, const char *node_id);
PRIVATE void forget_lost_nodes(hgobj gobj);
PRIVATE int set_node_alerts(hgobj gobj, const char *node_id, const char *hostname, json_t *jn_alerts, json_int_t more);
PRIVATE void end_node_alerts(hgobj gobj, const char *node_id);
PRIVATE void forget_nodes_alerts(hgobj gobj);
PRIVATE void take_waiting_node_alerts(hgobj gobj);
PRIVATE void say_lost_nodes(hgobj gobj);
PRIVATE void arm_node_alerts_timer(hgobj gobj);
PRIVATE void arm_lost_nodes_timer(hgobj gobj);
PRIVATE void update_rates(hgobj gobj);
PRIVATE void start_rates_tick(hgobj gobj);
PRIVATE int check_drops_warning_window(hgobj gobj);
PRIVATE BOOL drops_window_ended(hgobj gobj, uint64_t window_start);
PRIVATE BOOL knock_warning_due(hgobj gobj);
PRIVATE void count_dropped_stream(
    hgobj gobj,
    gobj_event_t event,
    const char *dst_service,
    BOOL reconnected,
    uint64_t *dropped,
    uint64_t *t_next_log
);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_agents[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "expand",        0,              0,          "Expand details"),
SDATAPM (DTP_STRING,    "uuid",          0,              0,          "Only the agents whose node uuid matches this regular expression (PCRE2)"),
SDATAPM (DTP_STRING,    "version",       0,              0,          "Only the agents whose version matches this regular expression (PCRE2)"),
SDATAPM (DTP_STRING,    "hostname",      0,              0,          "Only the agents whose hostname matches this regular expression (PCRE2)"),
SDATAPM (DTP_STRING,    "os",            0,              0,          "Only the agents whose os (its pretty name) matches this regular expression (PCRE2)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_info_machine[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "agent_id",     0,              0,          "agent id (UUID or HOSTNAME)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_info_certs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "agent_id",     0,              0,          "agent id (UUID or HOSTNAME)"),
SDATAPM (DTP_INTEGER,   "warn_days",    0,              0,          "A certificate with fewer days left is said expiring (the agent's default: 21)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_command_agent[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "agent_id",     0,              0,          "agent id (UUID or HOSTNAME)"),
SDATAPM (DTP_STRING,    "agent_service",0,              0,          "agent service"),
SDATAPM (DTP_STRING,    "cmd2agent",    0,              0,          "command to agent"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_stats_agent[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "agent_id",     0,              0,          "agent id (UUID or HOSTNAME)"),
SDATAPM (DTP_STRING,    "agent_service",0,              0,          "agent service"),
SDATAPM (DTP_STRING,    "stats2agent",  0,              0,          "stats to agent"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_drop_agent[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
    SDATAPM (DTP_STRING,    "agent_id",     0,              0,          "agent id (UUID or HOSTNAME)"),
    SDATA_END()
};
PRIVATE sdata_desc_t pm_list_nodes[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "state",        0,              0,          "Only the nodes in this state: pending, accepted, refused, knocking (a key not accepted, no token: in memory only), or other-key (an accepted node whose agent presents another key: in memory only)"),
SDATAPM (DTP_STRING,    "uuid",         0,              0,          "Only the nodes whose uuid matches this regular expression (PCRE2)"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "Only the nodes whose agent in session has a version that matches this regular expression (PCRE2); a node away has none"),
SDATAPM (DTP_STRING,    "hostname",     0,              0,          "Only the nodes whose hostname matches this regular expression (PCRE2)"),
SDATAPM (DTP_STRING,    "os",           0,              0,          "Only the nodes whose agent in session has an os (its pretty name) that matches this regular expression (PCRE2); a node away has none"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_accept_node[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node uuid"),
SDATAPM (DTP_STRING,    "spki_sha256",  0,              0,          "The key to pin, read on the node itself (sha256 of its SPKI, 64 lowercase hex; on the node: yuneta-agent-cert key)"),
SDATAPM (DTP_STRING,    "presented",    0,              0,          "The start of the key the node presented (list-nodes, a knocking or other-key row), at least 16 lowercase hex, as compared with the one the node gives (yuneta-agent-cert key): the whole key presented is pinned only if it starts so"),
SDATAPM (DTP_BOOLEAN,   "without_key",  0,              0,          "Accept a node whose agent presents no key (an agent before 7.30.10) as it is: state accepted_without_key, let in with no key while allow_nodes_without_key, refused with a key. Not for a node whose record holds a key, accepted or presented"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_open_enrollment[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "minutes",      0,              "10",       "Minutes the enrollment stays open, 1 to 60"),
SDATAPM (DTP_INTEGER,   "max_nodes",    0,              "20",       "Most nodes it accepts, 1 to 256: it closes when it has accepted them"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_refuse_node[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node uuid"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_lost_alert[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node uuid"),
SDATAPM (DTP_BOOLEAN,   "alert",        0,              0,          "1: say the alert node_lost of this node; 0: do not say it"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_node[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node uuid"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_write_tty[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "agent_id",     0,              0,          "agent id"),
SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,     0,          "Content64 data to write to tty: keystrokes, a typed password among them"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_logout_user[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,              0,          "Username"),
SDATAPM (DTP_BOOLEAN,   "disabled",     0,              0,          "Disable user"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_write_tty[] = {"EV_WRITE_TTY", 0};

/*  The kinds of the alerts of a node, as its agent says them  */
PRIVATE const char *alert_kinds[] = {"down", "degraded", "alert", 0};
PRIVATE const char *log_error_levels[] = {"ALERT", "CRITICAL", "ERROR", "WARNING", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATACM2 (DTP_SCHEMA,   "my-permissions",   0,                  0,              0,              cmd_my_permissions,"The permissions of the user who asks, in this service"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,              0,              0,              "\nAgents\n------"),
SDATACM (DTP_SCHEMA,    "list-agents",      0,                  pm_list_agents, cmd_list_agents, "List connected agents, those whose uuid, version, hostname or os match the regular expressions given (PCRE2, 256 bytes at most, run with a match limit and 50 ms per command: a filter too costly is said in the answer)"),
SDATACM2 (DTP_SCHEMA,   "command-agent",    SDF_WILD_CMD,       0,              pm_command_agent,cmd_command_agent,"Command to agent (agent id = UUID or HOSTNAME)"),
SDATACM2 (DTP_SCHEMA,   "stats-agent",      SDF_WILD_CMD,       0,              pm_stats_agent, cmd_stats_agent, "Get statistics of agent"),
SDATACM2 (DTP_SCHEMA,   "info-machine",     0,                  0,              pm_info_machine,cmd_info_machine,"The machine of a node (os, cpu, memory, disks, network interfaces, uptime): info-machine of its agent's yuno"),
SDATACM2 (DTP_SCHEMA,   "info-certs",       0,                  0,              pm_info_certs,  cmd_info_certs, "The certificates of a node (dates, status, key, chain, the yunos that use them): info-certs of its agent (agents 7.34.47+)"),
SDATACM2 (DTP_SCHEMA,   "drop-agent",       SDF_WILD_CMD,       0,              pm_drop_agent,cmd_drop_agent,"Drop connection to agent (agent id = UUID or HOSTNAME)"),
SDATACM2 (DTP_SCHEMA,   "write-tty",        0,                  a_write_tty,    pm_write_tty,   0,              "Write data to tty (internal use)"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,              0,              0,              "\nNodes and their keys\n--------------------"),
SDATACM2 (DTP_SCHEMA,   "list-nodes",       0,                  0,              pm_list_nodes,  cmd_list_nodes, "The nodes and the keys of their agents: pending, accepted, refused; filtered by state, and by uuid, version, hostname or os (regular expressions, as in list-agents)"),
SDATACM2 (DTP_SCHEMA,   "accept-node",      0,                  0,              pm_accept_node, cmd_accept_node,"Accept a node: pin its uuid to the key given (spki_sha256, read on the node), or to the one it presented that starts as compared (presented=<start>), or accept as it is a node whose agent presents no key (without_key=1)"),
SDATACM2 (DTP_SCHEMA,   "refuse-node",      0,                  0,              pm_refuse_node, cmd_refuse_node,"Refuse a node: its agent is dropped, and refused while enforce_node_keys"),
SDATACM2 (DTP_SCHEMA,   "delete-node",      0,                  0,              pm_delete_node, cmd_delete_node,"Delete the record of a node refused or pending, not connected: its agent, if it comes back, is a node never seen"),
SDATACM2 (DTP_SCHEMA,   "set-lost-alert",   0,                  0,              pm_set_lost_alert,cmd_set_lost_alert,"Say or not the alert node_lost of a node (its agent not connected for timeout_node_lost seconds). With no decision, a node accepted by its key has it and one accepted without key has not"),
SDATACM2 (DTP_SCHEMA,   "open-enrollment",  0,                  0,              pm_open_enrollment,cmd_open_enrollment,"For some minutes, accept by itself the key that the agent of a node with no key accepted presents (a migration, a batch of new boxes); in memory only"),
SDATACM2 (DTP_SCHEMA,   "close-enrollment", 0,                  0,              0,              cmd_close_enrollment,"Close the open enrollment now"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,              0,              0,              "\nUsers\n-----"),
SDATACM (DTP_SCHEMA,    "logout-user",      0,                  pm_logout_user, cmd_logout_user,"Logout user"),

SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description---------- */
SDATA (DTP_STRING,      "__username__",     SDF_RD,             "",         "Username 'yuneta', permission for all"),
SDATA (DTP_INTEGER,     "txMsgs",           SDF_RD|SDF_RSTATS,  0,          "Messages sent: command-agent/stats-agent/write-tty requests to the agents, answers and streams of the agents to the clients"),
SDATA (DTP_INTEGER,     "rxMsgs",           SDF_RD|SDF_RSTATS,  0,          "Messages received: command-agent/stats-agent/write-tty requests of the clients, answers and streams of the agents"),

SDATA (DTP_INTEGER,     "txMsgsec",         SDF_RD|SDF_RSTATS,  0,          "txMsgs by second over the last tick (`timeout`), exact interval"),
SDATA (DTP_INTEGER,     "rxMsgsec",         SDF_RD|SDF_RSTATS,  0,          "rxMsgs by second over the last tick (`timeout`), exact interval"),
SDATA (DTP_INTEGER,     "maxtxMsgsec",      SDF_WR|SDF_RSTATS,  0,          "Max Tx Messages by second (write 0 to start again)"),
SDATA (DTP_INTEGER,     "maxrxMsgsec",      SDF_WR|SDF_RSTATS,  0,          "Max Rx Messages by second (write 0 to start again)"),

SDATA (DTP_BOOLEAN,     "enforce_node_keys",SDF_RD,         "0",        "Set in the config (a write at run time would not survive a restart). Refuse the agent of a node whose key is not the one accepted (list-nodes, accept-node), and of a pending or refused node. Off: the keys are only recorded"),
SDATA (DTP_INTEGER,     "max_knocking_nodes",SDF_RD,        "256",      "Nodes whose agent presents a key not accepted, with no token, kept in memory for list-nodes (state knocking); a new one evicts the one knocked least recently, one that came with two keys last while those are half the table at most"),
SDATA (DTP_INTEGER,     "max_evicted_knocks",SDF_RD,        "1024",     "Uuids evicted from the knocking table (a full table) kept in memory with the key they knocked with: one that knocks again with another key is disputed, and an open enrollment refuses both keys; with its key alone it is accepted. A full ring overwrites the oldest, and that closes the open enrollment and opens none for mark_evicted_quarantine (a flood). 0: none kept, and every eviction does so"),
SDATA (DTP_INTEGER,     "mark_evicted_quarantine",SDF_RD,   "3600",     "Seconds no enrollment opens after a flood of knocks evicted what keeps an enrollment from taking a uuid (a uuid of two keys, a live tombstone overwritten); the open one closes. 0: it closes, and another one can open at once. Each cause is a WARNING once in a window of this, or of knocking_warning_period when longer, 60 s at least"),
SDATA (DTP_INTEGER,     "knocking_warning_period",SDF_RD,   "600",      "Seconds between the WARNINGs 'A node knocking' of a node that goes on knocking; 0: said once"),
SDATA (DTP_INTEGER,     "max_knock_warnings",SDF_RD,        "256",      "WARNINGs of agents not authenticated (a uuid that enters the knocking table, an identity card that is not valid) said in one knocking_warning_period (600 s when that is 0); the rest are counted, with one WARNING when the first is held and one with the count when the period ends. 0: no bound, every one is said"),
SDATA (DTP_BOOLEAN,     "allow_nodes_without_key",SDF_RD,   "1",        "Set in the config. Let in the agent of a node that presents no key and has none accepted (an agent before 7.30.10), pending or accepted without key"),
SDATA (DTP_STRING,      "operator_assertion_key",SDF_RD,    "",         "File of the PRIVATE key (a JWK, EC P-256) that signs the operator assertions sent to the agents (__operator_assertion__). Empty: none is sent, and an agent that verifies its operator runs every request as its service principal"),
SDATA (DTP_STRING,      "operator_assertion_issuer",SDF_RD, "controlcenter","iss of the operator assertions: the kid of their public key in the agents' C_AUTHZ assertion_jwks"),
SDATA (DTP_INTEGER,     "operator_assertion_lifetime",SDF_RD,"60",      "Seconds an operator assertion lives (the agents refuse one of more than their max_assertion_lifetime)"),
SDATA (DTP_INTEGER,     "client_max_tx_queue",SDF_WR,           "8192",     "Most messages a web client may have waiting to be sent when this yuno relays an agent's answer or stream to it (a console's output above all): over it the client is dropped, with a warning. 0: no bound"),
SDATA (DTP_INTEGER,     "client_max_tx_bytes",SDF_WR,           "33554432", "Most bytes a web client may have waiting to be sent when this yuno relays an agent's answer or stream to it: over it the client is dropped, with a warning (the one of client_max_tx_queue). A message is a frame of any size: an answer of an agent can be up to 512 MB (the largest block of memory of this yuno), so the messages alone do not bound the memory. 32 MB, many times the usual answer, and with one answer of the most on top a client that does not read holds some 544 MB of the 4 GB of this yuno. 0: no bound"),
SDATA (DTP_INTEGER,     "drops_warning_window",SDF_WR,          "60000",    "Milliseconds of a capped warning's window (dropped streams, unrouted PTY and answers, injected agent events): one warning per window, the rest counted and said when it ends"),
SDATA (DTP_INTEGER,     "timeout_node_lost",SDF_WR|SDF_PERSIST, "600",      "Seconds without the agent of an accepted node to say the alert node_lost (EV_YUNO_ALERT: the agent of this node lists it and mails it). 0: never"),
SDATA (DTP_INTEGER,     "node_alerts_period",SDF_WR|SDF_PERSIST, "5000",    "Milliseconds between two lists of alerts taken from the agent of a node (EV_NODE_ALERTS): of the ones that come before, only the last one is taken, when the time is over. 0: each list is taken when it comes"),
SDATA (DTP_BOOLEAN,     "drops_timer_armed",SDF_RD,             "0",        "A capped warning has a count to say when its window ends"),

SDATA (DTP_INTEGER,     "timeout",          SDF_WR,             "1000",     "Period of the rate tick, ms: txMsgsec/rxMsgsec and their maxima are computed on it"),
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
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


PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATAAUTHZ (DTP_SCHEMA, "list-agents",      0,      0,      0,      "Permission to list remote agents"),
SDATAAUTHZ (DTP_SCHEMA, "command-agent",    0,      0,      0,      "Permission to send command to remote agent"),
SDATAAUTHZ (DTP_SCHEMA, "drop-agent",       0,      0,      0,      "Permission to drop connection to remote agent"),
SDATAAUTHZ (DTP_SCHEMA, "logout-user",      0,      0,      0,      "Permission to logout users"),
SDATAAUTHZ (DTP_SCHEMA, "write-tty",        0,      0,      0,      "Internal use. Feed remote consola from local keyboard"),
SDATAAUTHZ (DTP_SCHEMA, "read-node-errors", 0,      0,      0,      "Permission to subscribe to EV_NODE_ERRORS: the warnings and errors of the nodes"),
SDATAAUTHZ (DTP_SCHEMA, "manage-nodes",     0,      0,      0,      "Permission to accept or refuse the key of a node, and its hostname and address"),

SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    int32_t timeout;
    json_int_t drops_warning_window;

    hgobj gobj_top_side;
    hgobj gobj_input_side;

    hgobj gobj_treedbs;
    hgobj gobj_treedb_controlcenter;
    uint64_t t_store_forged_log;    // msectimer: no warning of a store event not from the store before it
    json_int_t store_forged_suppressed; // those not said since the last one
    hgobj gobj_authz;


    json_int_t txMsgs;              // relayed: requests to agents, answers and streams to clients
    json_int_t rxMsgs;              // to relay: requests of clients, answers and streams of agents
    json_int_t last_txMsgs;         // at the last rate computation
    json_int_t last_rxMsgs;
    json_int_t txMsgsec;
    json_int_t rxMsgsec;
    uint64_t t_rates;               // msectimer of the last rate tick (0: none)
    hgobj rates_timer;              // the rate tick, every `timeout` ms while playing

    uint64_t stats_dropped;         // EV_YUNO_STATS for a web client that is gone
    uint64_t t_stats_dropped_log;   // msectimer: start of its window (0: none)
    uint64_t tty_dropped;           // EV_TTY_DATA for a web client that is gone
    uint64_t t_tty_dropped_log;     // msectimer: start of its window (0: none)
    uint64_t tty_unrouted;          // EV_TTY_DATA routed to no requester
    uint64_t t_tty_unrouted_log;    // msectimer: start of its window (0: none)
    uint64_t injected;              // events of an agent sent from __top_side__
    uint64_t t_injected_log;        // msectimer: start of its window (0: none)
    uint64_t unasked;               // answers of an agent's request for a client that did not ask it
    uint64_t t_unasked_log;         // msectimer: start of its window (0: none)
    uint64_t unrouted;              // answers of an agent routed to no requester
    uint64_t t_unrouted_log;        // msectimer: start of its window (0: none)
    uint64_t rerouted;              // answers of an agent for a channel that holds another connection now
    uint64_t t_rerouted_log;        // msectimer: start of its window (0: none)
    hgobj drops_timer;              // says the counts above when their window ends
    BOOL drops_timer_armed;
    uint64_t drops_timer_end;       // msectimer the drops timer is armed for

    json_t *knocking;               // node uuid -> {spki_sha256, hostname, peername, first_seen, last_seen, seq, and of the last OTHER key: other_spki, other_peername, other_seen}: not authenticated, in memory only
    json_int_t knock_seq;           // order of the last knock of each entry, for the eviction
    json_t *evicted;                // node uuid -> {spki_sha256, other_keys, hostname, first_seen, knocks, slot, said, next_warning, enrollment_said}: evicted from `knocking`, in memory only
    json_t *evicted_ring;           // the uuids of `evicted` by slot, the oldest at evicted_next once full (max_evicted_knocks)
    json_int_t evicted_next;        // the slot of evicted_ring the next one takes once it is full
    json_int_t enrollments;         // enrollments opened: a refusal is said the first time in each (enrollment_said)
    json_t *refused_knocks;         // node uuid -> {next_warning, knocks}: the knocks of a node in the store refused out of the knocking table (refused_knock_due())
    json_int_t knock_warnings;      // WARNINGs of agents not authenticated said in the period (max_knock_warnings)
    json_int_t knock_warnings_held; // those counted and not said in the period
    uint64_t t_knock_warnings;      // msectimer: the end of that period (0: none)
    hgobj enrollment_timer;         // closes the open enrollment when its minutes are over
    json_t *enrollment;             // the open enrollment {opened_by, opened_at, until, max_nodes, accepted: [uuid]}, or NULL: in memory only
    uint64_t mark_evicted_until;    // msectimer: a flood evicted what keeps an enrollment from taking a uuid, no enrollment opens before it (0: none)
    int mark_evicted_said;          // the MARK_* causes said before mark_said_until
    uint64_t mark_said_until;       // msectimer: the window of mark_evicted_said (0: none)

    json_int_t connections;         // number given to the last web client connection

    json_t *lost_nodes;             // node uuid -> {hostname, until (msectimer), said}: accepted, its agent not connected
    json_t *nodes_alerts;           // node uuid -> {id of the alert: detail}: what its agent tells (EV_NODE_ALERTS)
    json_t *nodes_telling;          // node uuid -> {next: when another list is taken, waits: that list, ignored_said}
    hgobj node_alerts_timer;        // the nearest `next` of a list that waits
    hgobj lost_nodes_timer;         // the nearest `until` not said
    BOOL lost_nodes_timer_armed;

    jwk_set_t *assertion_key_set;   // operator_assertion_key, while running
    const jwk_item_t *assertion_key;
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

    /*----------------------------------------*
     *      Check user yuneta
     *----------------------------------------*/
    gobj_write_str_attr(
        gobj,
        "__username__",
        gobj_read_str_attr(gobj_yuno(), "__username__")
    );

    priv->knocking = json_object();
    priv->evicted = json_object();
    priv->evicted_ring = json_array();
    priv->refused_knocks = json_object();
    priv->lost_nodes = json_object();
    priv->nodes_alerts = json_object();
    priv->nodes_telling = json_object();
    priv->node_alerts_timer = gobj_create_pure_child("node_alerts_timer", C_TIMER, 0, gobj);
    priv->lost_nodes_timer = gobj_create_pure_child("lost_nodes_timer", C_TIMER, 0, gobj);
    priv->enrollment_timer = gobj_create_pure_child("enrollment_timer", C_TIMER, 0, gobj);
    priv->rates_timer = gobj_create_pure_child("rates_timer", C_TIMER0, 0, gobj);
    priv->drops_timer = gobj_create_pure_child("drops_timer", C_TIMER, 0, gobj);

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout,               gobj_read_integer_attr)
    if(priv->timeout < 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "timeout (the rate tick) must be 1 ms or more, 1000 put back",
            "timeout",      "%d", (int)priv->timeout,
            NULL
        );
        gobj_write_integer_attr(gobj, "timeout", 1000);
        priv->timeout = 1000;
    }
    SET_PRIV(drops_warning_window,  gobj_read_integer_attr)
    check_drops_warning_window(gobj);
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout,             gobj_read_integer_attr)
        if(priv->timeout < 1) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "timeout (the rate tick) must be 1 ms or more, 1000 put back",
                "timeout",      "%d", (int)priv->timeout,
                NULL
            );
            gobj_write_integer_attr(gobj, "timeout", 1000);    // mt_writing() takes it
        } else if(gobj_is_playing(gobj)) {
            start_rates_tick(gobj);
        }
    ELIF_EQ_SET_PRIV(drops_warning_window, gobj_read_integer_attr)
        if(check_drops_warning_window(gobj) == 0) {
            arm_drops_timer(gobj);  // the windows that are open now end with the new value
        }
    END_EQ_SET_PRIV()

    if(strcmp(path, "timeout_node_lost")==0 && gobj_is_playing(gobj)) {
        restart_time_of_lost_nodes(gobj);
    }

    /*
     *  `stats=__reset__` writes the defaults of the SDF_RSTATS attrs: the
     *  counters live in priv (mt_reading), so they are zeroed here, with
     *  their rates
     */
    if(strcmp(path, "txMsgs")==0) {
        priv->txMsgs = 0;
        priv->last_txMsgs = 0;
        priv->txMsgsec = 0;
    } else if(strcmp(path, "rxMsgs")==0) {
        priv->rxMsgs = 0;
        priv->last_rxMsgs = 0;
        priv->rxMsgsec = 0;
    }
}

/***************************************************************************
 *      Framework Method reading
 *  The message counters and their rates (SDF_RSTATS, backed by priv), as
 *  the rate tick left them: a reading computes nothing, so whoever reads,
 *  and however often, reads the same.
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "txMsgs")==0) {
        v.found = 1;
        v.v.i = priv->txMsgs;
    } else if(strcmp(name, "rxMsgs")==0) {
        v.found = 1;
        v.v.i = priv->rxMsgs;
    } else if(strcmp(name, "txMsgsec")==0) {
        v.found = 1;
        v.v.i = priv->txMsgsec;
    } else if(strcmp(name, "rxMsgsec")==0) {
        v.found = 1;
        v.v.i = priv->rxMsgsec;
    }
    return v;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->knocking)
    JSON_DECREF(priv->evicted)
    JSON_DECREF(priv->evicted_ring)
    JSON_DECREF(priv->refused_knocks)
    JSON_DECREF(priv->enrollment)
    JSON_DECREF(priv->lost_nodes)
    JSON_DECREF(priv->nodes_alerts)
    JSON_DECREF(priv->nodes_telling)
}

/***************************************************************************
 *      Framework Method subscription_added
 *  The errors of the nodes are for who has the permission, whatever
 *  `enable_subscription_authz` of the yuno says: that gate is for all its
 *  events, and it is off by default
 ***************************************************************************/
PRIVATE int mt_subscription_added(hgobj gobj, json_t *subs)
{
    gobj_event_t event = (gobj_event_t)(size_t)kw_get_int(gobj, subs, "event", 0, KW_REQUIRED);
    hgobj subscriber = (hgobj)(size_t)kw_get_int(gobj, subs, "subscriber", 0, KW_REQUIRED);
    if(event != EV_NODE_ERRORS || !gobj_typeof_gclass(subscriber, C_IEVENT_SRV)) {
        return 0;
    }
    return can_read_node_errors(gobj, subscriber, "No permission to subscribe event")? 0: -1;
}

/***************************************************************************
 *      Framework Method publication_pre_filter
 *  What is published to a web client has the bound of what is relayed to
 *  it. And the errors of the nodes go to who has the permission NOW: a user
 *  can lose the role with its session open. The subscription stays, so the
 *  events come again if the role does.
 *  It is asked of every subscription, of any event: the ones of another
 *  event take nothing of this publication.
 *  Return: 0 not published to this subscriber, 1 go on
 ***************************************************************************/
PRIVATE BOOL mt_publication_pre_filter(hgobj gobj, json_t *subs, gobj_event_t event, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj subscriber = (hgobj)(size_t)kw_get_int(gobj, subs, "subscriber", 0, 0);
    gobj_event_t subs_event = (gobj_event_t)(size_t)kw_get_int(gobj, subs, "event", 0, 0);
    if((subs_event && subs_event != event) ||
            !subscriber || !gobj_typeof_gclass(subscriber, C_IEVENT_SRV)) {
        return TRUE;
    }

    if(event == EV_NODE_ERRORS && !can_read_node_errors(gobj, subscriber,
            "The user of a subscription has no permission now: event not published to it")) {
        return FALSE;
    }

    hgobj channel = channel_of_side(priv->gobj_top_side, subscriber);
    if(channel && client_takes_no_more(gobj, event, channel)) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *      Framework Method authenticate
 *
 *  An agent that presents the key accepted for its node (the client
 *  certificate of its link, `peer_cert` of its C_IEVENT_SRV, and the node
 *  uuid of its identity card) is authenticated here, by that key: as
 *  `agent:<node uuid>`, reaching this service only. Keycloak is not asked:
 *  an agent needs no token. An agent with a key that is not accepted and no
 *  token is refused, and nothing of it is written (it is not
 *  authenticated): it is kept in memory, `knocking` in list-nodes (a new
 *  box connects with nothing but its key, and an operator accepts it with
 *  the key read on the box). Anything else -- an operator, an
 *  agent of before with its token -- is C_AUTHZ's, as for any service.
 *  The card of an agent that presents a key is checked first, being a
 *  peer's not authenticated yet: an `id` that is no node uuid, or a `host`
 *  that is not a string or is longer than a host name, or a `yuno_version`
 *  or os `pretty_name` that is not a string (card_texts_refused()), is
 *  refused (a WARNING),
 *  and nothing of it is kept.
 ***************************************************************************/
PRIVATE json_t *mt_authenticate(hgobj gobj, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *dst_service = kw_get_str(gobj, kw, "__md_iev__`ievent_gate_stack`0`dst_service", "", 0);
    json_t *peer_cert = (src && gobj_has_attr(src, "peer_cert"))?
        gobj_read_json_attr(src, "peer_cert") : NULL;
    const char *spki = json_is_object(peer_cert)?
        kw_get_str(gobj, peer_cert, "spki_sha256", "", 0) : "";

    if(!empty_string(spki) && strcmp(dst_service, gobj_name(gobj))==0) {
        const char *peername = gobj_has_bottom_attr(src, "peername")?
            gobj_read_str_attr(src, "peername") : "";
        json_t *jn_id = json_object_get(kw, "id");
        json_t *jn_host = json_object_get(
            json_array_get(
                json_object_get(json_object_get(kw, "__md_iev__"), "ievent_gate_stack"),
                0
            ),
            "host"
        );
        const char *bad_card = NULL;
        if(!node_id_shaped(jn_id)) {
            bad_card = "its id is not a node uuid";
        } else if(jn_host && !json_is_string(jn_host)) {
            bad_card = "its host is not a string";
        } else if(jn_host && json_string_length(jn_host) > HOST_NAME_MAX) {
            bad_card = "its host is longer than a host name";
        } else {
            bad_card = card_texts_refused(kw);
        }
        if(bad_card) {
            if(knock_warning_due(gobj)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "Agent not authenticated: its identity card is not valid",
                    "refusal",      "%s", bad_card,
                    "peername",     "%s", peername? peername : "",
                    "spki_sha256",  "%s", spki,
                    NULL
                );
            }
            json_t *jn_resp = json_pack("{s:i, s:s, s:s}",
                "result", -1,
                "comment", "The identity card is not valid",
                "dst_service", dst_service
            );
            KW_DECREF(kw)
            return jn_resp;
        }
        const char *node_id = json_string_value(jn_id);
        const char *hostname = jn_host? json_string_value(jn_host) : "";
        json_t *node = priv->gobj_treedb_controlcenter?
            gobj_get_node(
                priv->gobj_treedb_controlcenter,
                "nodes",
                json_pack("{s:s}", "id", node_id),
                0,
                gobj
            ) : NULL;
        BOOL accepted = node &&
            strcmp(kw_get_str(gobj, node, "state", "", 0), "accepted")==0 &&
            strcmp(kw_get_str(gobj, node, "spki_sha256", "", 0), spki)==0;
        JSON_DECREF(node)

        char enroll_refusal[PATH_MAX] = "";
        if(!accepted && priv->enrollment) {
            accepted = enroll_node(gobj, node_id, hostname, peername, spki,
                enroll_refusal, sizeof(enroll_refusal));
        }

        if(accepted) {
            /*
             *  Back with its accepted key: what knocked under its uuid with
             *  another one is not it, or no longer (list-nodes "other-key")
             */
            json_object_del(priv->knocking, node_id);
            json_object_del(priv->evicted, node_id);
            char username[NAME_MAX];
            snprintf(username, sizeof(username), "agent:%s", node_id);
            gobj_write_str_attr(src, "__username__", username);
            gobj_write_str_attr(src, "__session_id__", "");
            json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s, s:s, s:{s:[s]}, s:b}",
                "result", 0,
                "comment", "Agent authenticated by the key of its node",
                "username", username,
                "session_id", "",
                "dst_service", dst_service,
                "services_roles", dst_service, "agent",
                "superuser", 0
            );
            KW_DECREF(kw)
            return jn_resp;
        }

        if(empty_string(kw_get_str(gobj, kw, "jwt", "", 0))) {
            /*
             *  Nothing of an unauthenticated peer is written to the store:
             *  anyone who reaches the port can make a key. It is kept in
             *  memory, capped, for list-nodes (knocking), and an operator
             *  accepts it giving the key read on the node itself.
             */
            BOOL in_table = FALSE;
            const char *refusal = note_knocking_node(gobj, node_id, hostname, peername, spki,
                enroll_refusal, &in_table);
            json_int_t knocks = 0;
            if(refusal && !in_table && refused_knock_due(gobj, node_id, &knocks)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "Agent not authenticated: its node key is not the one accepted",
                    "refusal",      "%s", refusal,
                    "node",         "%s", node_id,
                    "hostname",     "%s", hostname,
                    "peername",     "%s", peername? peername : "",
                    "spki_sha256",  "%s", spki,
                    "knocks",       "%lld", (long long)knocks,
                    NULL
                );
            }
            json_t *jn_resp = json_pack("{s:i, s:s, s:s}",
                "result", -1,
                "comment", (refusal && in_table)?
                    "This node is accepted with another key (accept-node with the key this "
                    "node gives: yuneta-agent-cert key)" :
                    "The key of this node is not accepted (accept-node)",
                "dst_service", dst_service
            );
            KW_DECREF(kw)
            return jn_resp;
        }
        if(!empty_string(enroll_refusal)) {
            say_enrollment_refusal(gobj, node_id, hostname, peername, spki, enroll_refusal);
        }
    }

    if(!priv->gobj_authz) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "No authz service to authenticate with",
            NULL
        );
        KW_DECREF(kw)
        return json_pack("{s:i, s:s}", "result", -1, "comment", "No authz service");
    }
    return gobj_authenticate(priv->gobj_authz, kw, src);
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-----------------------------*
     *      Get Authzs service
     *  Only to drop the sessions of a user (logout-user): the users
     *  are its business, nothing of them is kept here.
     *-----------------------------*/
    priv->gobj_authz =  gobj_find_service("authz", TRUE);

    /*
     *  Here and not in mt_create: libjwt allocates through gbmem only
     *  once C_AUTHZ's mt_create has said so (jwt_set_alloc)
     */
    load_assertion_key(gobj);

    return 0;   // the timers start when they are set (C_TIMER's msec)
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    say_pending_drops(gobj, "the control center stops", FALSE);
    /*
     *  clear_timeout() stops a C_TIMER that runs and leaves alone one that
     *  does not: a gobj_stop() after it logged "GObj NOT RUNNING"
     */
    clear_timeout(priv->drops_timer);
    priv->drops_timer_armed = FALSE;
    gobj_write_bool_attr(gobj, "drops_timer_armed", FALSE);
    clear_timeout(priv->enrollment_timer);
    clear_timeout(priv->node_alerts_timer);
    clear_timeout(priv->lost_nodes_timer);
    priv->lost_nodes_timer_armed = FALSE;
    clear_timeout0(priv->rates_timer);
    if(gobj_is_running(priv->rates_timer)) {
        gobj_stop(priv->rates_timer);
    }

    if(priv->assertion_key_set) {
        jwks_free(priv->assertion_key_set);
        priv->assertion_key_set = NULL;
        priv->assertion_key = NULL;
    }
    return 0;
}

/***************************************************************************
 *      Framework Method play
 *  cccc rule:
 *  If service has mt_play then start only the service gobj.
 *      (Let mt_play be responsible to start their tree)
 *  If service has not mt_play then start the tree with gobj_start_tree().
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-------------------------------------------*
     *          Create Treedb System
     *-------------------------------------------*/
    char path[PATH_MAX];
    if(!yuneta_realm_store_dir(
        path,
        sizeof(path),
        gobj_yuno_role(),
        gobj_yuno_realm_owner(),
        gobj_yuno_realm_id(),
        "",  // tenant
        "",  // gclass-treedb controls the directories
        TRUE
    )) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot build or create the store directory",
            NULL
        );
        return -1;
    }
    json_t *kw_treedbs = json_pack("{s:s, s:s, s:b, s:i, s:i, s:i}",
        "path", path,
        "filename_mask", "%Y",  // to management treedbs we don't need multifiles (per day)
        "master", 1,
        "xpermission", 02770,
        "rpermission", 0660,
        "exit_on_error", LOG_OPT_EXIT_ZERO
    );
    priv->gobj_treedbs = gobj_create_service(
        "treedbs",
        C_TREEDB,
        kw_treedbs,
        gobj
    );

    /*
     *  HACK pipe inheritance
     */
    gobj_set_bottom_gobj(gobj, priv->gobj_treedbs);

    /*
     *  Start treedbs
     */
    gobj_subscribe_event(priv->gobj_treedbs, 0, 0, gobj);
    gobj_start_tree(priv->gobj_treedbs);

    /*-------------------------------------------*
     *      Load schema
     *      Open treedb controlcenter service
     *-------------------------------------------*/
    helper_quote2doublequote(treedb_schema_controlcenter);
    json_t *jn_treedb_schema_controlcenter = legalstring2json(treedb_schema_controlcenter, TRUE);
    if(!jn_treedb_schema_controlcenter) {
        /*
         *  Exit if schema fails
         */
        exit(-1);
    }

    if(parse_schema(jn_treedb_schema_controlcenter)<0) {
        /*
         *  Exit if schema fails
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "Parse schema fails",
            NULL
        );
        exit(-1);
    }


    const char *treedb_name = kw_get_str(gobj,
        jn_treedb_schema_controlcenter,
        "id",
        "treedb_controlcenter",
        KW_REQUIRED
    );

    json_t *kw_treedb = json_pack("{s:s, s:i, s:s, s:o, s:b}",
        "filename_mask", "%Y",
        "exit_on_error", 0,
        "treedb_name", treedb_name,
        "treedb_schema", jn_treedb_schema_controlcenter,
        "impose_c_schema", 1    // the binary imposes its schema, whatever the attribute says
    );
    json_t *jn_resp = gobj_command(priv->gobj_treedbs,
        "open-treedb",
        kw_treedb,
        gobj
    );
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, KW_REQUIRED);
    if(result < 0) {
        const char *comment = kw_get_str(gobj, jn_resp, "comment", "", KW_REQUIRED);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", comment,
            NULL
        );
    }
    json_decref(jn_resp);

    /*
     *  Not subscribed: every write of this treedb is made by this gobj's
     *  own commands, which answer with what they wrote.
     */
    priv->gobj_treedb_controlcenter = gobj_find_service("treedb_controlcenter", TRUE);

    /*-------------------------*
     *      Start services
     *-------------------------*/
    priv->gobj_top_side = gobj_find_service("__top_side__", TRUE);
    gobj_subscribe_event(priv->gobj_top_side, 0, 0, gobj);
    gobj_start_tree(priv->gobj_top_side);

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->gobj_input_side, 0, 0, gobj);
    gobj_start_tree(priv->gobj_input_side);

    /*
     *  What a user may do lives in the users store of C_AUTHZ. A control
     *  center with no store (a test yuno) has no permissions to announce.
     */
    watch_users_store(gobj);

    note_nodes_not_connected(gobj);
    start_rates_tick(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gobj_treedb_authzs = gobj_find_service("treedb_authzs", FALSE);
    if(watches_users_store(gobj, gobj_treedb_authzs)) {
        gobj_event_t authz_store_events[] = AUTHZ_STORE_EVENTS;
        for(int i=0; authz_store_events[i]; i++) {
            gobj_unsubscribe_event(gobj_treedb_authzs, authz_store_events[i], 0, gobj);
        }
    }

    if(priv->enrollment) {
        close_enrollment(gobj, "the control center pauses");
    }
    clear_timeout0(priv->rates_timer);
    priv->txMsgsec = 0;
    priv->rxMsgsec = 0;

    /*---------------------------------------*
     *      Stop services
     *---------------------------------------*/
    if(priv->gobj_top_side) {
        if(gobj_is_playing(priv->gobj_top_side)) {
            gobj_pause(priv->gobj_top_side);
        }
        gobj_stop_tree(priv->gobj_top_side);
    }
    if(priv->gobj_input_side) {
        save_last_seen_of_connected(gobj);
        if(gobj_is_playing(priv->gobj_input_side)) {
            gobj_pause(priv->gobj_input_side);
        }
        gobj_stop_tree(priv->gobj_input_side);
    }
    forget_lost_nodes(gobj);    // nobody looks at the nodes in pause
    forget_nodes_alerts(gobj);  // each agent tells its own again in its next session

    /*---------------------------------------*
     *      Close treedb controlcenter
     *---------------------------------------*/
    json_decref(gobj_command(priv->gobj_treedbs,
        "close-treedb",
        json_pack("{s:s}",
            "treedb_name", "treedb_controlcenter"
        ),
        gobj
    ));
    priv->gobj_treedb_controlcenter = 0;

    /*-------------------------*
     *      Stop treedbs
     *-------------------------*/
    if(priv->gobj_treedbs) {
        gobj_unsubscribe_event(priv->gobj_treedbs, 0, 0, gobj);
        gobj_stop_tree(priv->gobj_treedbs);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_treedbs)
    }

    return 0;
}




            /***************************
             *      Commands
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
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
 *  Drop the sessions of a user (C_AUTHZ). `disabled` goes only when it is
 *  given: C_AUTHZ writes it in the user's record, and a false that nobody
 *  asked for enables a user disabled before.
 ***************************************************************************/
PRIVATE json_t *cmd_logout_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "logout-user";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *username = kw_get_str(gobj, kw, "username", "", 0);

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What realm owner?"),
            0,
            0,
            kw  // owned
        );
    }

    json_t *kw_reject = json_pack("{s:s}", "username", username);
    if(!json_absent(json_object_get(kw, "disabled"))) {
        json_object_set_new(kw_reject, "disabled",
            json_boolean(kw_get_bool(gobj, kw, "disabled", 0, KW_WILD_NUMBER))
        );
    }
    int result = gobj_send_event(
        priv->gobj_authz,
        EV_REJECT_USER,
        kw_reject,  // owned
        gobj
    );

    return msg_iev_build_response(
        gobj,
        0,
        result<0?
            json_sprintf("%s", gobj_log_last_message()):
            json_sprintf("%d sessions dropped", result),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_agents(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int expand = (int)kw_get_int(gobj, kw, "expand", 0, KW_WILD_NUMBER);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "list-agents";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The filters
     *----------------------------------------*/
    node_filter_t filters[NODE_FILTERS];
    json_t *jn_refusal = compile_node_filters(gobj, kw, filters);
    if(jn_refusal) {
        return msg_iev_build_response(
            gobj,
            -1,
            jn_refusal,
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Job
     *----------------------------------------*/
    json_t *jn_data = json_array();

    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    );
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);

    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        json_t *card = gobj_read_json_attr(child, "identity_card");
        char version_buf[CARD_TEXT_MAX + 1];
        char os_buf[CARD_TEXT_MAX + 1];
        const char *version = card_text(card_str(card, "yuno_version"), version_buf);
        const char *os = card_text(card_os(card), os_buf);
        if(!node_filters_match(filters, card_str(card, "id"), version, card_host(card), os)) {
            continue;
        }
        if(expand) {
            json_t *jn_attrs = json_deep_copy(card);
            json_object_del(jn_attrs, "jwt");
            json_array_append_new(jn_data, jn_attrs);
        } else {
            json_array_append_new(jn_data,
                json_sprintf("UUID:%s (%s,%s),  HOSTNAME:'%s',  OS:'%s'",
                    card_str(card, "id"),
                    card_str(card, "yuno_role"),
                    version,
                    card_host(card),
                    os
                )
            );
        }
    }
    gobj_free_iter(dl_children);
    char filters_failed[PATH_MAX];
    json_t *jn_comment = node_filters_failed(filters, filters_failed, sizeof(filters_failed))?
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), filters_failed) : NULL;
    free_node_filters(filters);

    return msg_iev_build_response(gobj,
        0,
        jn_comment,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_command_agent(hgobj gobj, const char *cmd, json_t *kw_, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *kw = kw_duplicate(gobj, kw_);  // a kw copy: its gbuffer goes with a reference
    KW_DECREF(kw_);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "command-agent";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Job
     *----------------------------------------*/
    priv->rxMsgs++;
    return forward_to_agent(gobj, kw, src);
}

/***************************************************************************
 *  The machine of a node, as its agent's yuno answers it (info-machine of
 *  C_YUNO, agents 7.31.21+): a command-agent with agent_service=__yuno__
 *  and cmd2agent=info-machine, under the read-only permission of
 *  list-agents. Answers at once with the dispatch; the node's answer comes
 *  after, as with command-agent.
 ***************************************************************************/
PRIVATE json_t *cmd_info_machine(hgobj gobj, const char *cmd, json_t *kw_, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *kw = kw_duplicate(gobj, kw_);  // a kw copy: its gbuffer goes with a reference
    KW_DECREF(kw_);

    const char *permission = "list-agents";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    if(empty_string(kw_get_str(gobj, kw, "agent_id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what agent_id? (a node uuid or hostname: list-agents)",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_object_set_new(kw, "agent_service", json_string("__yuno__"));
    json_object_set_new(kw, "cmd2agent", json_string("info-machine"));
    priv->rxMsgs++;
    return forward_to_agent(gobj, kw, src);
}

/***************************************************************************
 *  The certificates of a node, as its agent answers them (info-certs of
 *  C_AGENT, agents 7.34.47+): a command-agent with cmd2agent=info-certs to
 *  the agent's own service, under the read-only permission of
 *  list-agents, as info-machine. Answers at once with the dispatch; the
 *  node's answer comes after.
 ***************************************************************************/
PRIVATE json_t *cmd_info_certs(hgobj gobj, const char *cmd, json_t *kw_, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *kw = kw_duplicate(gobj, kw_);  // a kw copy: its gbuffer goes with a reference
    KW_DECREF(kw_);

    const char *permission = "list-agents";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    if(empty_string(kw_get_str(gobj, kw, "agent_id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what agent_id? (a node uuid or hostname: list-agents)",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_object_del(kw, "agent_service");   // the agent's own service, not one the client names
    json_object_set_new(kw, "cmd2agent", json_string("info-certs"));
    priv->rxMsgs++;
    return forward_to_agent(gobj, kw, src);
}

/***************************************************************************
 *  Send `cmd2agent` to the agent `agent_id`, along the route of the
 *  client's request: what the agent answers, or pushes, goes back to it.
 *  The kw is the client's, cleaned of what is not the agent's business.
 *  Answers at once with the dispatch ("Command sent to N nodes").
 ***************************************************************************/
PRIVATE json_t *forward_to_agent(hgobj gobj, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL client_takes_yuno_stats = client_relays(kw, EV_YUNO_STATS);

    const char *keys2delete[] = { // WARNING parameters of command-yuno command of agent
        "id",
        "command",
        "service",
        "realm_id",
        "yuno_role",
        "yuno_name",
        "yuno_release",
        "yuno_tag",
        "yuno_disabled",
        "yuno_running",
        "__relays__",   // only this control center says what it relays
        0
    };
    for(int i=0; keys2delete[i]!=0; i++) {
        json_object_del(kw, keys2delete[i]);
    }

    /*
     *  Tell the agent which of its pushed events reach the client: an
     *  agent sends a watch-yuno-stats through a control center only if it
     *  says EV_YUNO_STATS here. It is said only when BOTH take it: this
     *  control center relays it (an older one, which does not know the
     *  event, drops the agent's connection when it gets one, and does not
     *  write this key), and the client said so in its own __relays__ (a
     *  ycommand does not: it logs "Event NOT DEFINED" on each one). The
     *  client's other entries are not the agent's business.
     */
    if(client_takes_yuno_stats) {
        json_object_set_new(kw, "__relays__", json_pack("[s]", EV_YUNO_STATS));
    }

    stamp_client_connection(gobj, kw, src);

    const char *agent_id = kw_get_str(gobj, kw, "agent_id", "", 0);
    const char *cmd2agent = kw_get_str(gobj, kw, "cmd2agent", "", 0);
    const char *agent_service = kw_get_str(gobj, kw, "agent_service", "", 0);
    if(!empty_string(agent_service)) {
        json_object_set_new(kw, "service", json_string(agent_service));
    }

    if(empty_string(cmd2agent)) {
        return msg_iev_build_response(gobj,
            -1,
            json_string("What cmd2agent?"),
            0,
            0,
            kw  // owned
        );
    }

    BOOL ambiguous = FALSE;
    hgobj child = empty_string(agent_id)?
        agent_channel_of_uuid(gobj, NULL) : find_agent_channel(gobj, agent_id, &ambiguous);
    if(ambiguous) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: '%s' is the hostname of more than one node: give its node uuid",
                gobj_yuno_role_plus_name(), agent_id),
            0,
            0,
            kw  // owned
        );
    }

    int some = 0;
    if(child) {
        record_link_request(gobj, src, child);
        record_client_request(gobj, src, child);
        const char *refusal = record_stream_request(gobj, src, child, cmd2agent, kw);
        if(refusal) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: %s", gobj_yuno_role_plus_name(), refusal),
                0,
                0,
                kw  // owned
            );
        }
        json_t *webix = gobj_command(
            child,
            cmd2agent,
            kw_to_agent(gobj, kw, src, child),
            src
        );
        if(webix) {
            forget_stamped_console_request(gobj, kw,
                channel_of_side(priv->gobj_input_side, child),
                channel_of_side(priv->gobj_top_side, src)
            );
            return refused_by_agent_link(gobj, "Command", webix, kw);
        }
        priv->txMsgs++;
        some++;
    }

    return msg_iev_build_response(gobj, // Asynchronous response too
        some?0:-1,
        some? json_sprintf("Command sent to %d nodes", some) : say_why_no_agent(gobj, agent_id),
        0,
        some? sent_to_node(gobj, agent_id, child) : 0,
        kw  // owned
    );
}

/***************************************************************************
 *  The answer when the agent's link answered a request at once (`webix`,
 *  owned): nothing was sent. Its link is closing -- a C_IEVENT_SRV whose
 *  transport took the peer's Close is still in session until EV_ON_CLOSE,
 *  and refuses, -1 "not in session", its WARNING logged. Up to 7.30.26 that
 *  answer was dropped and the requester told "sent to 1 nodes": it waited
 *  for an answer nobody would send. `kw` owned.
 ***************************************************************************/
PRIVATE json_t *refused_by_agent_link(hgobj gobj, const char *what, json_t *webix, json_t *kw)
{
    json_t *jn_response = msg_iev_build_response(gobj,
        -1,
        json_sprintf("%s: %s sent to 0 nodes",
            kw_get_str(gobj, webix, "comment", "", 0), what),
        0,
        0,
        kw  // owned
    );
    JSON_DECREF(webix)
    return jn_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_stats_agent(hgobj gobj, const char *cmd, json_t *kw_, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *kw = kw_duplicate(gobj, kw_);  // a kw copy: its gbuffer goes with a reference
    KW_DECREF(kw_);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "command-agent";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Job
     *----------------------------------------*/
    priv->rxMsgs++;
    const char *keys2delete[] = { // WARNING parameters of command-yuno command of agent
        "id",
        "command",
        "service",
        "realm_id",
        "yuno_role",
        "yuno_name",
        "yuno_release",
        "yuno_tag",
        "yuno_disabled",
        "yuno_running",
        0
    };
    for(int i=0; keys2delete[i]!=0; i++) {
        json_object_del(kw, keys2delete[i]);
    }

    stamp_client_connection(gobj, kw, src);

    const char *agent_id = kw_get_str(gobj, kw, "agent_id", "", 0);
    const char *stats2agent = kw_get_str(gobj, kw, "stats2agent", "", 0);
    const char *agent_service = kw_get_str(gobj, kw, "agent_service", "", 0);
    if(!empty_string(agent_service)) {
        json_object_set_new(kw, "service", json_string(agent_service));
    }

    BOOL ambiguous = FALSE;
    hgobj child = empty_string(agent_id)?
        agent_channel_of_uuid(gobj, NULL) : find_agent_channel(gobj, agent_id, &ambiguous);
    if(ambiguous) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: '%s' is the hostname of more than one node: give its node uuid",
                gobj_yuno_role_plus_name(), agent_id),
            0,
            0,
            kw  // owned
        );
    }

    int some = 0;
    if(child) {
        record_link_request(gobj, src, child);
        record_client_request(gobj, src, child);
        json_t *webix = gobj_stats(
            child,
            stats2agent,
            kw_to_agent(gobj, kw, src, child),
            src
        );
        if(webix) {
            return refused_by_agent_link(gobj, "Stats", webix, kw);
        }
        priv->txMsgs++;
        some++;
    }

    return msg_iev_build_response(gobj, // Asynchronous response too
        some?0:-1,
        some? json_sprintf("Stats sent to %d nodes", some) : say_why_no_agent(gobj, agent_id),
        0,
        some? sent_to_node(gobj, agent_id, child) : 0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_drop_agent(hgobj gobj, const char *cmd, json_t *kw_, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *kw = kw_duplicate(gobj, kw_);  // a kw copy: its gbuffer goes with a reference
    KW_DECREF(kw_);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "drop-agent";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }


    const char *agent_id = kw_get_str(gobj, kw, "agent_id", "", 0);

    /*
     *  The node is named as for command-agent (find_agent_channel()); then
     *  every session of it is dropped. No agent_id: every agent.
     */
    char uuid[NAME_MAX] = "";   // a copy: the sessions are dropped while it is compared
    if(!empty_string(agent_id)) {
        BOOL ambiguous = FALSE;
        hgobj agent = find_agent_channel(gobj, agent_id, &ambiguous);
        if(ambiguous) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: '%s' is the hostname of more than one node: give its node uuid",
                    gobj_yuno_role_plus_name(), agent_id),
                0,
                0,
                kw  // owned
            );
        }
        if(!agent) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("Drop sent to %d nodes", 0),
                0,
                0,
                kw  // owned
            );
        }
        snprintf(uuid, sizeof(uuid), "%s", card_str(gobj_read_json_attr(agent, "identity_card"), "id"));
    }

    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    );
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);

    int some = 0;
    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        json_t *jn_attrs = gobj_read_json_attr(child, "identity_card");
        if(!empty_string(uuid) && strcmp(card_str(jn_attrs, "id"), uuid)!=0) {
            continue;
        }

        gobj_send_event( // debe retornar siempre 0.
            child,
            EV_DROP,
            json_object(),
            src
        );
        some++;
    }

    gobj_free_iter(dl_children);

    return msg_iev_build_response(gobj, // Asynchronous response too
        some?0:-1,
        json_sprintf("Drop sent to %d nodes", some),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  The nodes and the keys of their agents (`nodes`), each with
 *  "connected": an agent of it is in session now
 ***************************************************************************/
PRIVATE json_t *cmd_list_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "list-agents";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    if(!priv->gobj_treedb_controlcenter) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the treedb is not open", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    node_filter_t filters[NODE_FILTERS];
    json_t *jn_refusal = compile_node_filters(gobj, kw, filters);
    if(jn_refusal) {
        return msg_iev_build_response(
            gobj,
            -1,
            jn_refusal,
            0,
            0,
            kw  // owned
        );
    }

    const char *state = kw_get_str(gobj, kw, "state", "", 0);
    json_t *jn_nodes = gobj_list_nodes(
        priv->gobj_treedb_controlcenter,
        "nodes",
        empty_string(state)? 0 : json_pack("{s:s}", "state", state),
        0,
        gobj
    );

    json_t *channels = agent_channels_by_uuid(gobj);
    json_t *jn_data = json_array();
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        const char *uuid = kw_get_str(gobj, jn_node, "id", "", 0);
        hgobj agent = (hgobj)(size_t)json_integer_value(json_object_get(channels, uuid));
        json_t *card = agent? gobj_read_json_attr(agent, "identity_card") : NULL;
        char version_buf[CARD_TEXT_MAX + 1];
        char os_buf[CARD_TEXT_MAX + 1];
        const char *version = card? card_text(card_str(card, "yuno_version"), version_buf) : "";
        const char *os = card? card_text(card_os(card), os_buf) : "";
        if(!node_filters_match(filters,
                uuid, version, kw_get_str(gobj, jn_node, "hostname", "", 0), os)) {
            continue;
        }
        json_object_set_new(jn_node, "connected", json_boolean(agent? TRUE : FALSE));
        json_object_set_new(jn_node, "version", json_string(version));
        json_object_set_new(jn_node, "os", json_string(os));
        BOOL accepted = strcmp(kw_get_str(gobj, jn_node, "state", "", 0), "accepted")==0;
        json_object_set_new(jn_node, "key", json_string(kw_get_str(gobj, jn_node,
            accepted? "spki_sha256" : "presented_spki", "", 0)));
        json_object_set_new(jn_node, "lost_alert",
            json_string(node_has_lost_alert(gobj, jn_node)? "on" : "off"));
        json_array_append(jn_data, jn_node);
    }
    JSON_DECREF(channels)
    JSON_DECREF(jn_nodes)

    /*
     *  The table of the knocks (note_knocking_node()): "knocking", a node
     *  with no key accepted, and "other-key", an accepted node whose agent
     *  presents another key -- its own row, next to the accepted one, so
     *  the operator sees which key arrives (a reinstalled node makes a new
     *  one) and what to do with it
     */
    char rekey_hint[512] = "";
    int rekeys = 0;
    if(empty_string(state) || strcmp(state, "knocking")==0 || strcmp(state, "other-key")==0) {
        const char *node_id; json_t *jn_knock;
        json_object_foreach(priv->knocking, node_id, jn_knock) {
            BOOL other_key = kw_get_bool(gobj, jn_knock, "accepted_node", 0, 0);
            const char *row_state = other_key? "other-key" : "knocking";
            if(!empty_string(state) && strcmp(state, row_state)!=0) {
                continue;
            }
            if(!node_filters_match(filters,
                    node_id, "", kw_get_str(gobj, jn_knock, "hostname", "", 0), "")) {
                continue;
            }
            if(other_key && rekeys++ == 0) {
                snprintf(rekey_hint, sizeof(rekey_hint),
                    "node '%s' is accepted and its agent presents another key, '%.16s...': if "
                    "the node was reinstalled, compare it with the key the node gives "
                    "(yuneta-agent-cert key) and run accept-node node_id=%s presented=%.16s",
                    node_id, kw_get_str(gobj, jn_knock, "spki_sha256", "", 0),
                    node_id, kw_get_str(gobj, jn_knock, "spki_sha256", "", 0));
            }
            json_t *jn = json_deep_copy(jn_knock);
            json_object_del(jn, "seq");
            json_object_del(jn, "next_warning");
            json_object_del(jn, "next_key_warning");
            json_object_del(jn, "accepted_node");
            json_object_set_new(jn, "id", json_string(node_id));
            json_object_set_new(jn, "state", json_string(row_state));
            json_object_set_new(jn, "key", json_string(kw_get_str(gobj, jn_knock, "spki_sha256", "", 0)));
            json_object_set_new(jn, "connected", json_false());
            json_object_set_new(jn, "version", json_string(""));
            json_object_set_new(jn, "os", json_string(""));
            json_object_set_new(jn, "lost_alert", json_string("off"));
            json_array_append_new(jn_data, jn);
        }
    }
    char filters_failed[PATH_MAX];
    BOOL failed = node_filters_failed(filters, filters_failed, sizeof(filters_failed));
    free_node_filters(filters);

    /*
     *  The columns of a table view (ycli): the uuid whole, to copy it into
     *  accept-node; of the key (the accepted one, else the one presented),
     *  the start, to compare with the node's: whole in the form view.
     *  A string is painted as json, between quotes: 2 columns more
     */
    char enrollment_said[256] = "";
    if(priv->enrollment) {
        json_int_t left = kw_get_int(gobj, priv->enrollment, "until", 0, 0) - (json_int_t)time(NULL);
        snprintf(enrollment_said, sizeof(enrollment_said),
            "enrollment OPEN by '%s': %lld s left, %d of %lld nodes accepted (close-enrollment)",
            kw_get_str(gobj, priv->enrollment, "opened_by", "", 0),
            (long long)(left > 0? left : 0),
            (int)json_array_size(json_object_get(priv->enrollment, "accepted")),
            (long long)kw_get_int(gobj, priv->enrollment, "max_nodes", 0, 0));
    }
    char rekeys_more[64] = "";
    if(rekeys > 1) {
        snprintf(rekeys_more, sizeof(rekeys_more), " (and %d more: state other-key)", rekeys - 1);
    }
    json_t *jn_comment = NULL;
    if(!empty_string(enrollment_said) || rekeys > 0 || failed) {
        jn_comment = json_sprintf("%s: %s%s%s%s%s%s",
            gobj_yuno_role_plus_name(),
            failed? filters_failed : "",
            (failed && (!empty_string(enrollment_said) || rekeys > 0))? "; " : "",
            enrollment_said,
            (!empty_string(enrollment_said) && rekeys > 0)? "; " : "",
            rekey_hint,
            rekeys_more);
    }

    json_t *jn_schema = json_pack("[{s:s, s:s, s:s, s:i}, {s:s, s:s, s:s, s:i},"
        " {s:s, s:s, s:s, s:i}, {s:s, s:s, s:s, s:i}, {s:s, s:s, s:s, s:i},"
        " {s:s, s:s, s:s, s:i}, {s:s, s:s, s:s, s:i}, {s:s, s:s, s:s, s:i},"
        " {s:s, s:s, s:s, s:i}, {s:s, s:s, s:s, s:i}]",
        "id", "id",                 "header", "Node",               "type", "string",   "fillspace", 38,
        "id", "hostname",           "header", "Hostname",           "type", "string",   "fillspace", 24,
        "id", "state",              "header", "State",              "type", "string",   "fillspace", 10,
        "id", "connected",          "header", "Connected",          "type", "boolean",  "fillspace", 9,
        "id", "version",            "header", "Version",            "type", "string",   "fillspace", 9,
        "id", "os",                 "header", "OS",                 "type", "string",   "fillspace", 30,
        "id", "peername",           "header", "Address",            "type", "string",   "fillspace", 23,
        "id", "last_seen",          "header", "Last Seen",          "type", "time",     "fillspace", 24,
        "id", "key",                "header", "Key",                "type", "string",   "fillspace", 18,
        "id", "lost_alert",         "header", "Lost Alert",         "type", "string",   "fillspace", 10
    );

    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        jn_schema, // owned
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Write the decision about a node: `state` accepted (with its key),
 *  accepted_without_key or refused, who decided and when. Return the node
 *  written, yours, or NULL with the reason in `comment`. A key accepted
 *  for another node is not accepted for this one. A node is accepted
 *  without key only if its record holds no key: none accepted, none
 *  presented by a session of it. The
 *  sessions of the node that the decision does not let in any more are
 *  dropped (drop_sessions_not_accepted()).
 *  `session_hostname` and `session_peername`: those of the session that
 *  presents `spki` now (an enrollment, enroll_node()), NULL for an
 *  operator's decision.
 ***************************************************************************/
PRIVATE json_t *decide_node(
    hgobj gobj,
    const char *node_id,
    const char *state,
    const char *spki,       // the key to pin, accepted only
    const char *session_hostname,   // NULL: no session presents the key now
    const char *session_peername,
    json_t *kw,             // not owned: who asks
    hgobj src,
    json_t **comment
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_treedb_controlcenter) {
        *comment = json_sprintf("%s: the treedb is not open", gobj_yuno_role_plus_name());
        return NULL;
    }
    if(empty_string(node_id)) {
        *comment = json_sprintf("%s: what node_id?", gobj_yuno_role_plus_name());
        return NULL;
    }
    json_t *node = gobj_get_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s}", "id", node_id),
        0,
        gobj
    );
    json_t *knock = json_object_get(priv->knocking, node_id);
    if(!node && strcmp(state, "accepted")!=0) {
        *comment = json_sprintf("%s: node not found: '%s' (its agent has never connected)",
            gobj_yuno_role_plus_name(), node_id);
        return NULL;
    }

    BOOL without_key = strcmp(state, "accepted_without_key")==0;
    if(without_key && (
            !empty_string(kw_get_str(gobj, node, "spki_sha256", "", 0)) ||
            !empty_string(kw_get_str(gobj, node, "presented_spki", "", 0)))) {
        /*
         *  A node with a key is accepted by its key: without it, its agent
         *  would be let in with none, and refused with its own. A knock
         *  does not count: anyone who reaches the port knocks with any
         *  uuid, and would keep the node from being accepted
         */
        *comment = json_sprintf("%s: node '%s' has a key (accepted, or presented by its "
            "agent): accept-node spki_sha256= the key read on the node", gobj_yuno_role_plus_name(),
            node_id);
        JSON_DECREF(node)
        return NULL;
    }

    json_t *update = json_pack("{s:s, s:s, s:s, s:I}",
        "id", node_id,
        "state", state,
        "decided_by", username_of(gobj, kw, src),
        "decided_at", (json_int_t)time(NULL)
    );
    if(strcmp(state, "accepted")==0) {
        /*
         *  The key is the operator's: read on the node, or the one it
         *  presented when it starts as the operator compared
         *  (presented_key_compared()). Never taken by itself: anyone who
         *  reaches the port can make one
         */
        size_t len = strlen(spki);
        BOOL hex = (len == 64);
        for(size_t i = 0; hex && i < len; i++) {
            hex = (spki[i] >= '0' && spki[i] <= '9') || (spki[i] >= 'a' && spki[i] <= 'f');
        }
        if(!hex) {
            *comment = json_sprintf("%s: node '%s': what key? spki_sha256= the key read on the "
                "node (64 lowercase hex; on the node: yuneta-agent-cert key), or presented= its "
                "start, to pin the key it presented (list-nodes)", gobj_yuno_role_plus_name(), node_id);
            JSON_DECREF(update)
            JSON_DECREF(node)
            return NULL;
        }
        /*
         *  One key, one node: a copy of a node's disk carries its pair,
         *  and the copy, under another uuid, would log in as both
         */
        char other[NAME_MAX];
        if(key_accepted_for_another_node(gobj, spki, node_id, other, sizeof(other))) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Node not accepted: its key is accepted for another node",
                "node",         "%s", node_id,
                "other_node",   "%s", other,
                "spki_sha256",  "%s", spki,
                "decided_by",   "%s", username_of(gobj, kw, src),
                NULL
            );
            *comment = json_sprintf("%s: node '%s': its key is already accepted for node '%s' "
                "(a copy of that node? give the copy its own pair, and accept that key)",
                gobj_yuno_role_plus_name(), node_id, other);
            JSON_DECREF(update)
            JSON_DECREF(node)
            return NULL;
        }

        /*
         *  A node not accepted until now: the operator's node_id and key are
         *  what counts. The hostname and address of its record were written
         *  by any session of its uuid, a token's included, and what its agent
         *  said while knocking (if it still is in the table) is only a hint:
         *  a hostname names a node, so they are kept only when written by
         *  the key accepted (the record's last session presented it, or the
         *  node knocked with it). An accepted node's were written by its key.
         *  An enrollment takes those of the session that presents the key
         *  now, also for a node that never knocked (without them its
         *  accepted hostname and address stay empty).
         */
        if(!node || strcmp(kw_get_str(gobj, node, "state", "", 0), "accepted")!=0) {
            if(session_hostname) {
                json_object_set_new(update, "hostname", json_string(session_hostname));
                json_object_set_new(update, "peername",
                    json_string(session_peername? session_peername : ""));
            } else {
                BOOL same_key = knock &&
                    strcmp(kw_get_str(gobj, knock, "spki_sha256", "", 0), spki)==0;
                if(!node || strcmp(kw_get_str(gobj, node, "presented_spki", "", 0), spki)!=0) {
                    json_object_set_new(update, "hostname",
                        json_string(same_key? kw_get_str(gobj, knock, "hostname", "", 0) : ""));
                    json_object_set_new(update, "peername",
                        json_string(same_key? kw_get_str(gobj, knock, "peername", "", 0) : ""));
                }
            }
        }
        json_object_set_new(update, "spki_sha256", json_string(spki));
        json_object_set_new(update, "presented_spki", json_string(""));
        if(!node) {
            json_int_t first_seen = 0;
            if(knock) {
                first_seen = kw_get_int(gobj, knock, "first_seen", 0, 0);
            } else if(session_hostname) {
                first_seen = (json_int_t)time(NULL);
            }
            json_object_set_new(update, "state", json_string("accepted"));
            json_object_set_new(update, "first_seen", json_integer(first_seen));
        }
        json_object_del(priv->knocking, node_id);
        json_object_del(priv->evicted, node_id);
    }
    BOOL create = node? FALSE : TRUE;
    JSON_DECREF(node)

    json_t *written = gobj_update_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        update, // owned
        create? json_pack("{s:b}", "create", 1) : 0,
        gobj
    );
    if(!written) {
        *comment = json_sprintf("%s: node '%s' cannot be written", gobj_yuno_role_plus_name(), node_id);
        return NULL;
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Node key decided",
        "node",         "%s", node_id,
        "state",        "%s", state,
        "spki_sha256",  "%s", kw_get_str(gobj, written, "spki_sha256", "", 0),
        "decided_by",   "%s", kw_get_str(gobj, written, "decided_by", "", 0),
        NULL
    );
    drop_sessions_not_accepted(gobj, node_id, state, kw_get_str(gobj, written, "spki_sha256", "", 0));
    review_lost_node(gobj, written);
    *comment = json_sprintf("%s: node '%s' %s", gobj_yuno_role_plus_name(), node_id,
        without_key? "accepted without key" : state);
    return written;
}

/***************************************************************************
 *  The key node_id presented, when it starts with `compared`: the start
 *  the operator compared with the key the node gives. The check and the
 *  pin are one call, so the key pinned is the one compared, whatever the
 *  node presents before or after. Returns NULL with the key in `presented`,
 *  or why not (a comment, yours).
 *
 *  For an ACCEPTED node, only the key that knocked under its uuid since
 *  (note_knocking_node(), list-nodes "other-key") is a candidate: never the
 *  presented_spki of its record, written before. A uuid that knocked with
 *  two keys is refused, as a pending one. Up to 7.31.25 an accepted node
 *  was refused outright, and the operator, who has only the control
 *  center, did not see which key arrived nor how to go on.
 ***************************************************************************/
PRIVATE json_t *presented_key_compared(
    hgobj gobj,
    const char *node_id,
    const char *compared,
    const char *spki,
    char *presented,
    size_t presented_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t len = strlen(compared);
    BOOL hex = (len >= 16 && len <= 64);
    for(size_t i = 0; hex && i < len; i++) {
        hex = (compared[i] >= '0' && compared[i] <= '9') || (compared[i] >= 'a' && compared[i] <= 'f');
    }
    if(!hex) {
        return json_sprintf("%s: presented= the start of the key the node gives "
            "(yuneta-agent-cert key), at least 16 lowercase hex", gobj_yuno_role_plus_name());
    }
    if(!empty_string(spki)) {
        return json_sprintf("%s: give spki_sha256= or presented=, not both",
            gobj_yuno_role_plus_name());
    }
    if(empty_string(node_id)) {
        return json_sprintf("%s: what node_id?", gobj_yuno_role_plus_name());
    }

    json_t *node = priv->gobj_treedb_controlcenter?
        gobj_get_node(
            priv->gobj_treedb_controlcenter,
            "nodes",
            json_pack("{s:s}", "id", node_id),
            0,
            gobj
        ) : NULL;
    BOOL accepted = node && strcmp(kw_get_str(gobj, node, "state", "", 0), "accepted")==0;
    char recorded[80];
    snprintf(recorded, sizeof(recorded), "%s",
        node? kw_get_str(gobj, node, "presented_spki", "", 0) : "");
    char accepted_key[80];
    snprintf(accepted_key, sizeof(accepted_key), "%s",
        node? kw_get_str(gobj, node, "spki_sha256", "", 0) : "");
    JSON_DECREF(node)
    if(accepted) {
        json_t *knock = json_object_get(priv->knocking, node_id);
        if(!knock || !kw_get_bool(gobj, knock, "accepted_node", 0, 0)) {
            return json_sprintf("%s: node '%s' is accepted with key '%.16s...' and its agent "
                "presents no other key: nothing to change (a node that cannot reach this "
                "control center: spki_sha256= the key the node gives, whole)",
                gobj_yuno_role_plus_name(), node_id, accepted_key);
        }
        if(kw_get_bool(gobj, knock, "other_keys", 0, 0)) {
            return json_sprintf("%s: node '%s' is accepted, and knocked with more than one "
                "other key: which is it? give spki_sha256= the key the node gives "
                "(yuneta-agent-cert key)", gobj_yuno_role_plus_name(), node_id);
        }
        const char *knocked = kw_get_str(gobj, knock, "spki_sha256", "", 0);
        if(strncmp(knocked, compared, len)==0) {
            snprintf(presented, presented_size, "%s", knocked);
            return NULL;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Node key not changed: the key it presents is not the one compared",
            "node",         "%s", node_id,
            "compared",     "%s", compared,
            "knocked_spki", "%s", knocked,
            NULL
        );
        return json_sprintf("%s: node '%s' is accepted and its agent presents '%.16s...', "
            "which does not start with '%s' (another key under its uuid? give spki_sha256= "
            "the key the node gives, whole)",
            gobj_yuno_role_plus_name(), node_id, knocked, compared);
    }

    json_t *knock = json_object_get(priv->knocking, node_id);
    if(knock && kw_get_bool(gobj, knock, "other_keys", 0, 0)) {
        return json_sprintf("%s: node '%s' knocked with more than one key: which is it? "
            "give spki_sha256= the key the node gives (yuneta-agent-cert key)",
            gobj_yuno_role_plus_name(), node_id);
    }
    const char *knocked = knock? kw_get_str(gobj, knock, "spki_sha256", "", 0) : "";
    const char *candidates[] = {knocked, recorded, 0};
    BOOL some = FALSE;
    for(int i = 0; candidates[i]; i++) {
        if(empty_string(candidates[i])) {
            continue;
        }
        some = TRUE;
        if(strncmp(candidates[i], compared, len)==0) {
            snprintf(presented, presented_size, "%s", candidates[i]);
            return NULL;
        }
    }
    if(!some) {
        return json_sprintf("%s: node '%s' has presented no key to accept",
            gobj_yuno_role_plus_name(), node_id);
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Node not accepted: the key it presents is not the one compared",
        "node",         "%s", node_id,
        "compared",     "%s", compared,
        "knocked_spki", "%s", knocked,
        "presented_spki","%s", recorded,
        NULL
    );
    return json_sprintf("%s: node '%s': the key it presents does not start with '%s' "
        "(another key under its uuid? give spki_sha256= the key the node gives, whole)",
        gobj_yuno_role_plus_name(), node_id, compared);
}

/***************************************************************************
 *  Accept a node: pin its uuid to the key given, or, with
 *  presented=<start>, to the one its agent presented if it starts as the
 *  operator compared. An agent refused before connects again by itself.
 *  With without_key=1, a node whose agent presents no key (an agent of
 *  before 7.30.10) is accepted as it is: accepted_without_key.
 ***************************************************************************/
PRIVATE json_t *cmd_accept_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "manage-nodes";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    const char *spki = kw_get_str(gobj, kw, "spki_sha256", "", 0);
    const char *compared = kw_get_str(gobj, kw, "presented", "", 0);
    BOOL without_key = kw_get_bool(gobj, kw, "without_key", 0, 0);

    if(without_key) {
        json_t *comment = NULL;
        json_t *written = NULL;
        if(!empty_string(spki) || !empty_string(compared)) {
            comment = json_sprintf("%s: give without_key=1 alone, or a key (spki_sha256= or "
                "presented=), not both", gobj_yuno_role_plus_name());
        } else {
            written = decide_node(
                gobj,
                node_id,
                "accepted_without_key",
                "",
                NULL,
                NULL,
                kw,
                src,
                &comment
            );
        }
        return msg_iev_build_response(
            gobj,
            written? 0 : -1,
            comment,
            0,
            written? json_pack("[o]", written) : 0,
            kw  // owned
        );
    }

    char presented[80] = "";
    if(!empty_string(compared)) {
        json_t *refusal = presented_key_compared(gobj, node_id, compared, spki,
            presented, sizeof(presented));
        if(refusal) {
            return msg_iev_build_response(
                gobj,
                -1,
                refusal,
                0,
                0,
                kw  // owned
            );
        }
        spki = presented;
    }

    json_t *comment = NULL;
    json_t *written = decide_node(
        gobj,
        node_id,
        "accepted",
        spki,
        NULL,
        NULL,
        kw,
        src,
        &comment
    );
    return msg_iev_build_response(
        gobj,
        written? 0 : -1,
        comment,
        0,
        written? json_pack("[o]", written) : 0,
        kw  // owned
    );
}

/***************************************************************************
 *  Refuse a node: its agent is dropped now (decide_node(): with
 *  enforce_node_keys, or if it logged in by the key), and refused when it
 *  comes back.
 ***************************************************************************/
PRIVATE json_t *cmd_refuse_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "manage-nodes";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    json_t *comment = NULL;
    json_t *written = decide_node(gobj, node_id, "refused", "", NULL, NULL, kw, src, &comment);
    return msg_iev_build_response(
        gobj,
        written? 0 : -1,
        comment,
        0,
        written? json_pack("[o]", written) : 0,
        kw  // owned
    );
}

/***************************************************************************
 *  A node that is switched off on purpose stays accepted, and nobody wants
 *  its alert node_lost
 ***************************************************************************/
PRIVATE json_t *cmd_set_lost_alert(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "manage-nodes";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    json_t *jn_alert = json_object_get(kw, "alert");
    json_t *jn_refusal = NULL;
    json_t *node = NULL;
    if(!priv->gobj_treedb_controlcenter) {
        jn_refusal = json_sprintf("%s: the treedb is not open", gobj_yuno_role_plus_name());
    } else if(empty_string(node_id)) {
        jn_refusal = json_sprintf("%s: what node_id?", gobj_yuno_role_plus_name());
    } else if(!json_is_boolean(jn_alert)) {
        jn_refusal = json_sprintf("%s: what alert? 1 or 0", gobj_yuno_role_plus_name());
    } else {
        node = gobj_get_node(
            priv->gobj_treedb_controlcenter,
            "nodes",
            json_pack("{s:s}", "id", node_id),
            0,
            gobj
        );
        if(!node) {
            jn_refusal = json_sprintf("%s: node not found: '%s'", gobj_yuno_role_plus_name(), node_id);
        }
    }
    if(jn_refusal) {
        return msg_iev_build_response(gobj, -1, jn_refusal, 0, 0, kw);
    }
    JSON_DECREF(node)

    BOOL alert = json_is_true(jn_alert);
    node = gobj_update_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s, s:s}", "id", node_id, "lost_alert", alert? "on" : "off"),
        0,
        gobj
    );
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: node '%s' cannot be written", gobj_yuno_role_plus_name(), node_id),
            0,
            0,
            kw  // owned
        );
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Alert node_lost of a node decided",
        "node",         "%s", node_id,
        "hostname",     "%s", kw_get_str(gobj, node, "hostname", "", 0),
        "lost_alert",   "%s", alert? "on" : "off",
        "decided_by",   "%s", username_of(gobj, kw, src),
        NULL
    );
    review_lost_node(gobj, node);

    json_t *jn_comment = json_sprintf("%s: alert node_lost of node '%s' ('%s'): %s",
        gobj_yuno_role_plus_name(), node_id, kw_get_str(gobj, node, "hostname", "", 0),
        alert? "on" : "off");
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        json_pack("[o]", node),
        kw  // owned
    );
}

/***************************************************************************
 *  Delete the record of a node that is refused or pending, and whose agent
 *  is not in session: a machine that is gone (wiped, switched off). What
 *  was decided about it goes with the record, so if its agent comes back
 *  it is a node never seen (pending, or knocking with enforce_node_keys).
 *  An accepted node, with its key or without key, is refused first
 *  (refuse-node): one command never takes a node out of service AND
 *  forgets it. A uuid only knocking (no record) is forgotten from the
 *  table in memory.
 ***************************************************************************/
PRIVATE json_t *cmd_delete_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "manage-nodes";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    if(!priv->gobj_treedb_controlcenter) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the treedb is not open", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    if(empty_string(node_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what node_id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *node = gobj_get_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s}", "id", node_id),
        0,
        gobj
    );
    if(!node) {
        if(json_object_get(priv->knocking, node_id) || json_object_get(priv->evicted, node_id)) {
            json_object_del(priv->knocking, node_id);
            json_object_del(priv->evicted, node_id);
            return msg_iev_build_response(
                gobj,
                0,
                json_sprintf("%s: node '%s' had no record, only knocked: forgotten",
                    gobj_yuno_role_plus_name(), node_id),
                0,
                0,
                kw  // owned
            );
        }
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: node not found: '%s'", gobj_yuno_role_plus_name(), node_id),
            0,
            0,
            kw  // owned
        );
    }

    const char *state = kw_get_str(gobj, node, "state", "", 0);
    json_t *jn_refusal = NULL;
    if(strcmp(state, "accepted")==0) {
        jn_refusal = json_sprintf("%s: node '%s' is accepted: refuse it first (refuse-node)",
            gobj_yuno_role_plus_name(), node_id);
    } else if(strcmp(state, "accepted_without_key")==0) {
        jn_refusal = json_sprintf("%s: node '%s' is accepted without key: refuse it first "
            "(refuse-node)", gobj_yuno_role_plus_name(), node_id);
    } else if(agent_channel_of_uuid(gobj, node_id)) {
        jn_refusal = json_sprintf("%s: node '%s' has its agent connected: delete it when it is away",
            gobj_yuno_role_plus_name(), node_id);
    }
    if(jn_refusal) {
        JSON_DECREF(node)
        return msg_iev_build_response(
            gobj,
            -1,
            jn_refusal,
            0,
            0,
            kw  // owned
        );
    }

    int ret = gobj_delete_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s}", "id", node_id),
        0,
        gobj
    );
    if(ret < 0) {
        JSON_DECREF(node)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: node '%s' cannot be deleted", gobj_yuno_role_plus_name(), node_id),
            0,
            0,
            kw  // owned
        );
    }
    json_object_del(priv->knocking, node_id);
    json_object_del(priv->evicted, node_id);
    json_object_del(priv->refused_knocks, node_id);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Node deleted",
        "node",         "%s", node_id,
        "hostname",     "%s", kw_get_str(gobj, node, "hostname", "", 0),
        "state",        "%s", state,
        "deleted_by",   "%s", username_of(gobj, kw, src),
        NULL
    );
    json_t *jn_comment = json_sprintf("%s: node '%s' ('%s', %s) deleted",
        gobj_yuno_role_plus_name(), node_id, kw_get_str(gobj, node, "hostname", "", 0), state);
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        json_pack("[o]", node),
        kw  // owned
    );
}

/***************************************************************************
 *  Open the enrollment: for `minutes`, the key that the agent of a node
 *  with no key accepted presents is accepted by itself (enroll_node()), up
 *  to `max_nodes`. Opening it again while it is open starts it again.
 ***************************************************************************/
PRIVATE json_t *cmd_open_enrollment(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "manage-nodes";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    if(!priv->gobj_treedb_controlcenter) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the treedb is not open", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_int_t minutes = kw_get_int(gobj, kw, "minutes", 10, 0);
    json_int_t max_nodes = kw_get_int(gobj, kw, "max_nodes", 20, 0);
    if(minutes < 1 || minutes > MAX_ENROLLMENT_MINUTES) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: minutes= 1 to %d", gobj_yuno_role_plus_name(), MAX_ENROLLMENT_MINUTES),
            0,
            0,
            kw  // owned
        );
    }
    if(max_nodes < 1 || max_nodes > MAX_ENROLLMENT_NODES) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: max_nodes= 1 to %d", gobj_yuno_role_plus_name(), MAX_ENROLLMENT_NODES),
            0,
            0,
            kw  // owned
        );
    }

    if(priv->mark_evicted_until && !test_msectimer(priv->mark_evicted_until)) {
        uint64_t now_ms = time_in_milliseconds_monotonic();
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: a flood of knocks (?) evicted what keeps an enrollment from "
                "taking a uuid: no enrollment opens for %llu more minutes; accept "
                "the nodes with accept-node", gobj_yuno_role_plus_name(),
                (unsigned long long)((priv->mark_evicted_until - now_ms) / 60000 + 1)),
            0,
            0,
            kw  // owned
        );
    }

    const char *opened_by = username_of(gobj, kw, src);
    json_int_t now = (json_int_t)time(NULL);
    BOOL again = priv->enrollment? TRUE : FALSE;
    JSON_DECREF(priv->enrollment)
    priv->enrollments++;
    priv->enrollment = json_pack("{s:s, s:I, s:I, s:I, s:[]}",
        "opened_by", opened_by,
        "opened_at", now,
        "until", now + minutes * 60,
        "max_nodes", max_nodes,
        "accepted"
    );
    clear_timeout(priv->enrollment_timer);
    set_timeout(priv->enrollment_timer, minutes * 60 * 1000);

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Node enrollment open: the key that an agent of a node with no key accepted presents is accepted by itself",
        "opened_by",    "%s", opened_by,
        "minutes",      "%lld", (long long)minutes,
        "max_nodes",    "%lld", (long long)max_nodes,
        NULL
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: enrollment %s for %lld minutes, up to %lld nodes",
            gobj_yuno_role_plus_name(), again? "open again" : "open",
            (long long)minutes, (long long)max_nodes),
        0,
        enrollment_status(gobj),
        kw  // owned
    );
}

/***************************************************************************
 *  Close the open enrollment now.
 ***************************************************************************/
PRIVATE json_t *cmd_close_enrollment(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "manage-nodes";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    if(!priv->enrollment) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: the enrollment is not open", gobj_yuno_role_plus_name()),
            0,
            enrollment_status(gobj),
            kw  // owned
        );
    }

    json_t *jn_accepted = json_incref(json_object_get(priv->enrollment, "accepted"));
    char why[NAME_MAX];
    snprintf(why, sizeof(why), "closed by '%s'", username_of(gobj, kw, src));
    close_enrollment(gobj, why);

    json_t *jn_comment = json_sprintf("%s: enrollment closed, %d nodes accepted by it",
        gobj_yuno_role_plus_name(), (int)json_array_size(jn_accepted));
    json_t *jn_data = enrollment_status(gobj);
    json_object_set_new(jn_data, "accepted", jn_accepted);
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *  The enrollment as the commands answer it: {open, and while it is open
 *  opened_by, opened_at, until, seconds_left, max_nodes, accepted}. Yours.
 ***************************************************************************/
PRIVATE json_t *enrollment_status(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->enrollment) {
        return json_pack("{s:b}", "open", 0);
    }
    json_t *jn = json_deep_copy(priv->enrollment);
    json_int_t left = kw_get_int(gobj, jn, "until", 0, 0) - (json_int_t)time(NULL);
    json_object_set_new(jn, "open", json_true());
    json_object_set_new(jn, "seconds_left", json_integer(left > 0? left : 0));
    return jn;
}

/***************************************************************************
 *  Close the open enrollment, saying why and what it accepted.
 ***************************************************************************/
PRIVATE void close_enrollment(hgobj gobj, const char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->enrollment_timer);
    json_t *jn_accepted = json_object_get(priv->enrollment, "accepted");
    char *accepted = jn_accepted? json_dumps(jn_accepted, JSON_COMPACT) : NULL;
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Node enrollment closed",
        "why",          "%s", why,
        "opened_by",    "%s", kw_get_str(gobj, priv->enrollment, "opened_by", "", 0),
        "accepted",     "%s", accepted? accepted : "[]",
        NULL
    );
    if(accepted) {
        gbmem_free(accepted);
    }
    JSON_DECREF(priv->enrollment)
}

/***************************************************************************
 *  What keeps an enrollment from taking a uuid is lost to a flood of
 *  knocks (`what`, the WARNING's message): a uuid that came with two keys
 *  evicted from the knocking table (note_knocking_node()), or the
 *  tombstone of an evicted knock overwritten in a full ring
 *  (remember_evicted_knock()). Its loss is not silent: an open enrollment
 *  closes, and none opens for `mark_evicted_quarantine`. A WARNING, once per
 *  cause in a window of the quarantine (or of knocking_warning_period, when
 *  longer; MARK_SAID_WINDOW_MIN at least): a mask, because remembering
 *  only the last cause said, two causes in turn gave a WARNING per call.
 ***************************************************************************/
PRIVATE void mark_evicted(hgobj gobj, const char *node_id, int cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *what;
    switch(cause) {
        case MARK_TWO_KEYS_EVICTED:
            what = "A uuid that came with two keys evicted from the knocking table: no "
                "enrollment opens for mark_evicted_quarantine seconds";
            break;
        case MARK_TOMBSTONE_OVERWRITTEN:
            what = "The tombstones of evicted knocks are full, one overwritten (a flood of "
                "knocks?): no enrollment opens for mark_evicted_quarantine seconds";
            break;
        case MARK_NO_TOMBSTONE_KEPT:
            what = "A knock evicted from the knocking table and no tombstone kept "
                "(max_evicted_knocks 0): no enrollment opens for mark_evicted_quarantine seconds";
            break;
        default:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "mark_evicted(): unknown cause",
                "cause",        "%d", cause,
                NULL
            );
            what = "A mark evicted: no enrollment opens for mark_evicted_quarantine seconds";
            break;
    }
    json_int_t quarantine = gobj_read_integer_attr(gobj, "mark_evicted_quarantine");
    if(quarantine < 0) {
        quarantine = 0;
    }
    if(!priv->mark_said_until || test_msectimer(priv->mark_said_until)) {
        /*
         *  A new window: a quarantine, or knocking_warning_period when that
         *  is longer, and MARK_SAID_WINDOW_MIN at least (with both at 0 a
         *  flood would say each mark)
         */
        json_int_t period = gobj_read_integer_attr(gobj, "knocking_warning_period");
        json_int_t window = period > quarantine? period : quarantine;
        if(window < MARK_SAID_WINDOW_MIN) {
            window = MARK_SAID_WINDOW_MIN;
        }
        priv->mark_evicted_said = 0;
        priv->mark_said_until = start_msectimer((uint64_t)window * 1000);
    }
    BOOL said = (priv->mark_evicted_said & cause)? TRUE : FALSE;
    priv->mark_evicted_said |= cause;
    priv->mark_evicted_until = start_msectimer((uint64_t)quarantine * 1000);
    if(!said) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", what,
            "node",         "%s", node_id,
            "max_knocking_nodes", "%lld", (long long)gobj_read_integer_attr(gobj, "max_knocking_nodes"),
            "max_evicted_knocks", "%lld", (long long)gobj_read_integer_attr(gobj, "max_evicted_knocks"),
            NULL
        );
    }
    if(priv->enrollment) {
        close_enrollment(gobj, what);
    }
}

/***************************************************************************
 *  While the enrollment is open: accept the key that the agent of
 *  `node_id` presents, at its authentication (mt_authenticate()), if the
 *  node has no key accepted. Not a node accepted with another key (taking
 *  it), nor a refused one, nor a node let in with no key (an agent of
 *  before never presents one: a key under its uuid is somebody else's), nor
 *  a uuid that came with another key (in its record, knocking, or evicted
 *  from the knocking table: which one is the node's?), nor a key accepted
 *  for another node (decide_node()). The node is accepted with the
 *  `hostname` and `peername` of this session, which presents the key.
 *  TRUE: accepted, its agent logs in by it. FALSE: why not in `refusal`,
 *  and not said here: a refused node knocks again and again, so the caller
 *  says it under the pace of the knocking table (note_knocking_node()), or
 *  with say_enrollment_refusal(). Up to 7.31.29 every refused knock was a
 *  WARNING, two for a refused node.
 ***************************************************************************/
PRIVATE BOOL enroll_node(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    char *refusal,
    size_t refusal_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    refusal[0] = 0;
    if(!priv->gobj_treedb_controlcenter) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "An enrollment open with the treedb closed",
            "node",         "%s", node_id,
            NULL
        );
        snprintf(refusal, refusal_size, "%s", "the treedb is not open");
        return FALSE;
    }
    json_t *node = gobj_get_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s}", "id", node_id),
        0,
        gobj
    );
    const char *why = NULL;
    if(node) {
        const char *state = kw_get_str(gobj, node, "state", "", 0);
        const char *recorded = kw_get_str(gobj, node, "presented_spki", "", 0);
        if(strcmp(state, "accepted")==0) {
            why = "the node is accepted with another key";
        } else if(strcmp(state, "refused")==0) {
            why = "the node is refused";
        } else if(strcmp(state, "accepted_without_key")==0) {
            why = "the node is accepted without key (accept-node, with the key read on it)";
        } else if(empty_string(recorded)) {
            /*
             *  Its agent was let in with no key (an agent of before
             *  7.30.10, allow_nodes_without_key): such an agent never
             *  presents one, so a key under its uuid is somebody else's,
             *  and accepted it would lock the node out (enforce_node_keys)
             */
            why = "the node was let in with no key (accept-node, with the key read on it)";
        } else if(strcmp(recorded, spki)!=0) {
            why = "its record holds another key presented";
        }
    }
    JSON_DECREF(node)
    json_t *knock = json_object_get(priv->knocking, node_id);
    if(!why && knock && (kw_get_bool(gobj, knock, "other_keys", 0, 0) ||
            strcmp(kw_get_str(gobj, knock, "spki_sha256", "", 0), spki)!=0)) {
        why = "it knocked with another key";
    }
    /*
     *  A full knocking table evicted its knock (a flood?): the key it
     *  knocked with is kept apart (remember_evicted_knock()), and another
     *  key under its uuid is not taken
     */
    json_t *evicted = knock? NULL : json_object_get(priv->evicted, node_id);
    if(!why && evicted && (kw_get_bool(gobj, evicted, "other_keys", 0, 0) ||
            strcmp(kw_get_str(gobj, evicted, "spki_sha256", "", 0), spki)!=0)) {
        why = "it knocked with another key";
    }
    if(why) {
        snprintf(refusal, refusal_size, "%s", why);
        return FALSE;
    }
    char other[NAME_MAX];
    if(key_accepted_for_another_node(gobj, spki, node_id, other, sizeof(other))) {
        snprintf(refusal, refusal_size, "its key is accepted for another node, '%s'", other);
        return FALSE;
    }

    char decided_by[NAME_MAX];
    snprintf(decided_by, sizeof(decided_by), "enrollment:%s",
        kw_get_str(gobj, priv->enrollment, "opened_by", "", 0));
    json_t *kw_who = json_pack("{s:s}", "__username__", decided_by);
    json_t *comment = NULL;
    json_t *written = decide_node(gobj, node_id, "accepted", spki,
        hostname? hostname : "", peername? peername : "", kw_who, NULL, &comment);
    JSON_DECREF(kw_who)
    if(!written) {
        snprintf(refusal, refusal_size, "%s", comment? json_string_value(comment) : "not written");
        JSON_DECREF(comment)
        return FALSE;
    }
    JSON_DECREF(comment)
    JSON_DECREF(written)

    json_t *jn_accepted = json_object_get(priv->enrollment, "accepted");
    json_array_append_new(jn_accepted, json_string(node_id));
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Node accepted by the enrollment",
        "node",         "%s", node_id,
        "hostname",     "%s", hostname,
        "peername",     "%s", peername? peername : "",
        "spki_sha256",  "%s", spki,
        "decided_by",   "%s", decided_by,
        NULL
    );
    if((json_int_t)json_array_size(jn_accepted) >=
            kw_get_int(gobj, priv->enrollment, "max_nodes", 0, 0)) {
        close_enrollment(gobj, "it has accepted max_nodes");
    }
    return TRUE;
}

/***************************************************************************
 *  The WARNING of a node that an open enrollment does not accept
 *  (enroll_node()): its caller decides when it is said.
 ***************************************************************************/
PRIVATE void say_enrollment_refusal(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    const char *refusal
)
{
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Node not accepted by the enrollment",
        "refusal",      "%s", refusal,
        "node",         "%s", node_id,
        "hostname",     "%s", hostname? hostname : "",
        "peername",     "%s", peername? peername : "",
        "spki_sha256",  "%s", spki,
        NULL
    );
}

/***************************************************************************
 *  Is `spki` the key accepted for a node other than `node_id`? Its uuid in
 *  `other` then. One key, one node: a copy of a node's disk carries its
 *  pair, and the copy, under another uuid, would log in as both.
 ***************************************************************************/
PRIVATE BOOL key_accepted_for_another_node(
    hgobj gobj,
    const char *spki,
    const char *node_id,
    char *other,
    size_t other_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    other[0] = 0;
    json_t *holders = gobj_list_nodes(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s, s:s}", "spki_sha256", spki, "state", "accepted"),
        0,
        gobj
    );
    size_t idx; json_t *jn_holder;
    json_array_foreach(holders, idx, jn_holder) {
        const char *holder_id = kw_get_str(gobj, jn_holder, "id", "", 0);
        if(strcmp(holder_id, node_id)!=0) {
            snprintf(other, other_size, "%s", holder_id);
            break;
        }
    }
    JSON_DECREF(holders)
    return !empty_string(other);
}

/***************************************************************************
 *  What the user who asks may do here: every permission of this service,
 *  true or false. A permission that a role grants with a scope (C_AUTHZ
 *  `parameters`) is false here: no command of this service asks one with
 *  a scope (up to 7.34.37 the scenario permissions did, and answered the
 *  list of the scenarios in scope). A console shows what it can use,
 *  instead of controls that are refused.
 ***************************************************************************/
PRIVATE json_t *cmd_my_permissions(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = json_object();
    for(const sdata_desc_t *it = authz_table; it->name; it++) {
        json_object_set_new(jn_data, it->name, json_boolean(user_may(gobj, it->name, kw, src)));
    }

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
 *  Is the requester still there to take its answer? A client that left
 *  before it (a ycommand that timed out, a closed tab) leaves its channel
 *  of __top_side__ CLOSED, and a link that dropped leaves its C_IEVENT_CLI
 *  out of session: neither takes EV_SEND_IEV. The answer has nowhere to go,
 *  and that is the client's leaving, not an error here.
 ***************************************************************************/
PRIVATE BOOL requester_listens(hgobj requester)
{
    if(gobj_has_attr(requester, "opened")) {
        return gobj_read_bool_attr(requester, "opened");
    }
    return gobj_in_this_state(requester, ST_SESSION);
}

PRIVATE BOOL requester_is_listening(hgobj gobj, hgobj requester, gobj_event_t event)
{
    BOOL listening = requester_listens(requester);
    if(!listening) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "requester gone before its answer, answer dropped",
            "requester",    "%s", gobj_short_name(requester),
            "event",        "%s", event,
            NULL
        );
    }
    return listening;
}

/***************************************************************************
 *  Has the user `permission` here? The check carries who asks (the user
 *  C_IEVENT_SRV authenticated) and NOTHING of the client's kw: a key of
 *  it could answer for a scope.
 ***************************************************************************/
PRIVATE BOOL user_may(
    hgobj gobj,
    const char *permission,
    json_t *kw, // not owned
    hgobj src
)
{
    json_t *kw_check = json_object();
    const char *username = username_of(gobj, kw, src);
    if(!empty_string(username)) {
        json_object_set_new(kw_check, "__username__", json_string(username));
    }
    return gobj_user_has_authz(gobj, permission, kw_check, src);
}

/***************************************************************************
 *  Who asks: the user C_IEVENT_SRV put in the kw, or the channel's.
 ***************************************************************************/
PRIVATE const char *username_of(hgobj gobj, json_t *kw, hgobj src)
{
    const char *username = kw_get_str(gobj, kw, "__username__", "", 0);
    if(empty_string(username) && src && gobj_has_attr(src, "__username__")) {
        username = gobj_read_str_attr(src, "__username__");
    }
    return username? username : "";
}

/***************************************************************************
 *  The channel of a connected agent of the node `uuid`: the uuid its
 *  session was accepted for (by its key in mt_authenticate(), against the
 *  node's record in check_node_key()). Two sessions of one uuid (a link
 *  that came back before the old one closed, or a copy of a node:
 *  report_twin_agents()) give the one that logged in by the node's key
 *  (`agent:<uuid>`), else the first: without enforce_node_keys a session
 *  of a token is let in with the uuid of an accepted node, and it must not
 *  take what goes to the node. NULL `uuid`: the first agent in session
 *  (command-agent and stats-agent with no agent_id).
 ***************************************************************************/
PRIVATE hgobj agent_channel_of_uuid(hgobj gobj, const char *uuid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char by_key[NAME_MAX];
    snprintf(by_key, sizeof(by_key), "agent:%s", uuid? uuid : "");

    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    );
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);

    hgobj found = 0;
    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        if(agent_is_refused(child)) {
            continue;
        }
        if(!uuid) {
            found = child;
            break;
        }
        if(strcmp(card_str(gobj_read_json_attr(child, "identity_card"), "id"), uuid)!=0) {
            continue;
        }
        const char *username = gobj_read_str_attr(child, "__username__");
        if(strcmp(username? username : "", by_key)==0) {
            found = child;
            break;
        }
        if(!found) {
            found = child;
        }
    }
    gobj_free_iter(dl_children);
    return found;
}

/***************************************************************************
 *  agent_channel_of_uuid() of every uuid in session, in one pass: uuid ->
 *  its channel (an integer), yours. For a command that answers each node
 *  (list-nodes): a pass per node was O(nodes x gobjs). Same choice: a
 *  refused session is skipped, and of two sessions of one uuid the one that
 *  logged in by the node's key, else the first.
 ***************************************************************************/
PRIVATE json_t *agent_channels_by_uuid(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *channels = json_object();
    json_t *by_key = json_object();     // uuid -> true: its channel logged in by the key

    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    );
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);

    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        if(agent_is_refused(child)) {
            continue;
        }
        const char *uuid = card_str(gobj_read_json_attr(child, "identity_card"), "id");
        if(json_object_get(by_key, uuid)) {
            continue;
        }
        char key_login[NAME_MAX];
        snprintf(key_login, sizeof(key_login), "agent:%s", uuid);
        const char *username = gobj_read_str_attr(child, "__username__");
        BOOL logged_by_key = strcmp(username? username : "", key_login)==0;
        if(logged_by_key || !json_object_get(channels, uuid)) {
            json_object_set_new(channels, uuid, json_integer((json_int_t)(size_t)child));
        }
        if(logged_by_key) {
            json_object_set_new(by_key, uuid, json_true());
        }
    }
    gobj_free_iter(dl_children);
    JSON_DECREF(by_key)
    return channels;
}

/***************************************************************************
 *  The channel of the connected agent named `agent_id`: a node uuid, or a
 *  hostname. The uuid of an accepted node always names it. A hostname is
 *  only what an agent writes in its card, so it names:
 *    - an ACCEPTED node by its record, even while the node is away: that
 *      hostname is written only by a session that logged in by the node's
 *      key (record_node_key());
 *    - any other node (pending, or with no record) by the card of an agent
 *      of it in session, and only then: its record is written by any
 *      session of its uuid, a token's included, so the record names
 *      nobody (a session of a token could rename it, and leave a name to
 *      itself), and a session that went away leaves no name behind.
 *  A refused node names nothing. A name that two nodes give, or that is
 *  the uuid of a session and the hostname of another node, is no name
 *  (NULL, `ambiguous` TRUE): an agent cannot take the commands, or the
 *  keyboard, of another by giving its name as its hostname or as its uuid.
 *  The uuid of a PENDING node that is away is no name of anybody: an
 *  accepted node that gives it as its hostname gets it (protecting it
 *  would let any session of a token block the hostname of an accepted
 *  node for ever, with one record whose uuid is that hostname).
 ***************************************************************************/
PRIVATE hgobj find_agent_channel(hgobj gobj, const char *agent_id, BOOL *ambiguous)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(ambiguous) {
        *ambiguous = FALSE;
    }
    if(empty_string(agent_id)) {
        return 0;
    }
    hgobj by_uuid = agent_channel_of_uuid(gobj, agent_id);
    if(!priv->gobj_treedb_controlcenter) {
        return by_uuid;
    }
    char state[NAME_MAX];
    node_state(gobj, agent_id, state, sizeof(state));
    if(strcmp(state, "accepted")==0) {
        return by_uuid;     // the uuid of an accepted node is nobody's hostname
    }

    json_t *named = gobj_list_nodes(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s, s:s}", "hostname", agent_id, "state", "accepted"),
        0,
        gobj
    );
    size_t n = json_array_size(named);
    hgobj found = (n == 1)?
        agent_channel_of_uuid(gobj, kw_get_str(gobj, json_array_get(named, 0), "id", "", 0)) : 0;
    JSON_DECREF(named)

    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    );
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);

    const char *live_id = NULL;
    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        if(n > 1) {
            break;
        }
        if(agent_is_refused(child)) {
            continue;
        }
        json_t *card = gobj_read_json_attr(child, "identity_card");
        const char *id_ = card_str(card, "id");
        if(strcmp(card_host(card), agent_id)!=0 || empty_string(id_) || strcmp(id_, agent_id)==0) {
            continue;   // not this name; no node; a node named by its own uuid (by_uuid)
        }
        if(live_id && strcmp(id_, live_id)==0) {
            continue;   // another session of the same node
        }
        node_state(gobj, id_, state, sizeof(state));
        if(strcmp(state, "accepted")==0 || strcmp(state, "refused")==0) {
            continue;   // named by its record (above), or by nothing
        }
        live_id = id_;
        found = child;
        n++;
    }
    gobj_free_iter(dl_children);

    if(n > 1 || (n == 1 && by_uuid)) {
        if(ambiguous) {
            *ambiguous = TRUE;
        }
        return 0;
    }
    return (n == 1)? found : by_uuid;
}

/***************************************************************************
 *  A node uuid as an agent's card says it (C_IEVENT_CLI writes
 *  node_uuid()): a string of letters, digits and '-', of 1 to NODE_ID_MAX.
 *  Not the strict 8-4-4-4-12: node_uuid() reads uuid.json as it is written.
 ***************************************************************************/
PRIVATE BOOL node_id_shaped(json_t *jn_id)
{
    if(!json_is_string(jn_id)) {
        return FALSE;
    }
    size_t len = json_string_length(jn_id);
    if(len == 0 || len > NODE_ID_MAX) {
        return FALSE;
    }
    const char *id = json_string_value(jn_id);
    for(size_t i = 0; i < len; i++) {
        char c = id[i];
        BOOL ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '-';
        if(!ok) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The texts of an agent's card that the filters match besides its id and
 *  host: its `yuno_version` and the `pretty_name` of its `os`, a string
 *  when present. NULL, or why not. A longer one is accepted and read cut
 *  (card_text()): a node whose os has a long name is still a node. Up to
 *  7.31.29 neither was checked.
 ***************************************************************************/
PRIVATE const char *card_texts_refused(json_t *card)
{
    json_t *jn_version = json_object_get(card, "yuno_version");
    json_t *jn_os = json_object_get(json_object_get(card, "os"), "pretty_name");
    if(jn_version && !json_is_string(jn_version)) {
        return "its yuno_version is not a string";
    }
    if(jn_os && !json_is_string(jn_os)) {
        return "its os pretty_name is not a string";
    }
    return NULL;
}

/***************************************************************************
 *  `text` as the control center reads it: its first CARD_TEXT_MAX bytes,
 *  cut at a UTF-8 boundary, in `buf` when it is longer.
 ***************************************************************************/
PRIVATE const char *card_text(const char *text, char buf[CARD_TEXT_MAX + 1])
{
    size_t len = strnlen(text, CARD_TEXT_MAX + 1);
    if(len <= CARD_TEXT_MAX) {
        return text;
    }
    size_t cut = CARD_TEXT_MAX;
    while(cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80) {
        cut--;
    }
    memcpy(buf, text, cut);
    buf[cut] = 0;
    return buf;
}

/***************************************************************************
 *  A decision about a node (decide_node()) holds for its sessions in
 *  course too: each session of `node_id` whose key is not the one accepted
 *  now -- every one, if the node is refused; one that presents a key, if
 *  it is accepted without key -- is dropped (an INFO), and marked so that
 *  nothing goes to it meanwhile. Without enforce_node_keys only a session
 *  that logged in BY the key (agent:<uuid>) goes: a session of a token is
 *  let in with any key then, as at its open.
 ***************************************************************************/
PRIVATE void drop_sessions_not_accepted(
    hgobj gobj,
    const char *node_id,
    const char *state,
    const char *spki    // the key accepted now
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL enforce = gobj_read_bool_attr(gobj, "enforce_node_keys");
    BOOL accepted = strcmp(state, "accepted")==0;
    BOOL without_key = strcmp(state, "accepted_without_key")==0;
    char by_key[NAME_MAX];
    snprintf(by_key, sizeof(by_key), "agent:%s", node_id);

    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    );
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);

    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        if(agent_is_refused(child)) {
            continue;
        }
        if(strcmp(card_str(gobj_read_json_attr(child, "identity_card"), "id"), node_id)!=0) {
            continue;
        }
        json_t *peer_cert = gobj_read_json_attr(child, "peer_cert");
        const char *presented = json_is_object(peer_cert)?
            kw_get_str(gobj, peer_cert, "spki_sha256", "", 0) : "";
        if(accepted && strcmp(presented, spki)==0) {
            continue;
        }
        if(without_key && empty_string(presented)) {
            continue;
        }
        const char *username = gobj_read_str_attr(child, "__username__");
        if(!enforce && strcmp(username? username : "", by_key)!=0) {
            continue;
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "A session of the node dropped: its key is not accepted now",
            "node",         "%s", node_id,
            "state",        "%s", state,
            "spki_sha256",  "%s", presented,
            NULL
        );
        gobj_write_user_data(gobj_parent(child), "node_refused", json_true());
        gobj_send_event(child, EV_DROP, json_object(), gobj);
    }
    gobj_free_iter(dl_children);
}

/***************************************************************************
 *  An agent (its C_IEVENT_SRV) whose node key was refused at its open: its
 *  channel is being dropped, nothing goes to it meanwhile.
 ***************************************************************************/
PRIVATE BOOL agent_is_refused(hgobj agent_srv)
{
    hgobj channel = gobj_parent(agent_srv);
    json_t *jn_refused = channel? gobj_read_user_data(channel, "node_refused") : NULL;
    return json_is_true(jn_refused)? TRUE : FALSE;
}

/***************************************************************************
 *  What an agent's identity card says (a peer's, so read by its type: no
 *  log, and "" when it is absent or not a string): `key` of the card, and
 *  the `host` of its first hop (C_IEVENT_CLI writes the hostname there).
 ***************************************************************************/
PRIVATE const char *card_str(json_t *card, const char *key)
{
    json_t *jn = json_object_get(card, key);
    return json_is_string(jn)? json_string_value(jn) : "";
}

PRIVATE json_t *card_host_json(json_t *card)
{
    return json_object_get(
        json_array_get(
            json_object_get(json_object_get(card, "__md_iev__"), "ievent_gate_stack"),
            0
        ),
        "host"
    );
}

PRIVATE const char *card_host(json_t *card)
{
    json_t *jn = card_host_json(card);
    return json_is_string(jn)? json_string_value(jn) : "";
}

/***************************************************************************
 *  The os an agent's card says (7.31.21+: `os` of get_os_info()), as a
 *  person reads it: its pretty_name; "" for an agent before.
 ***************************************************************************/
PRIVATE const char *card_os(json_t *card)
{
    json_t *jn = json_object_get(json_object_get(card, "os"), "pretty_name");
    return json_is_string(jn)? json_string_value(jn) : "";
}

/***************************************************************************
 *  The state of the `nodes` record of `node_id`: pending, accepted or
 *  refused; "" when it has none.
 ***************************************************************************/
PRIVATE void node_state(hgobj gobj, const char *node_id, char *state, size_t statesz)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *node = priv->gobj_treedb_controlcenter?
        gobj_get_node(
            priv->gobj_treedb_controlcenter,
            "nodes",
            json_pack("{s:s}", "id", node_id),
            0,
            gobj
        ) : NULL;
    snprintf(state, statesz, "%s", node? kw_get_str(gobj, node, "state", "", 0) : "");
    JSON_DECREF(node)
}

/***************************************************************************
 *  The answer to a command that reached no agent: why `agent_id` names no
 *  agent in session. The node of a record is said with its hostname, its
 *  uuid and its state, and when it was last seen: a node that went away is
 *  told apart from a name that was never a node.
 ***************************************************************************/
PRIVATE json_t *say_why_no_agent(hgobj gobj, const char *agent_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(agent_id)) {
        return json_sprintf("%s: no agent connected", gobj_yuno_role_plus_name());
    }

    json_t *node = NULL;
    if(priv->gobj_treedb_controlcenter) {
        node = gobj_get_node(
            priv->gobj_treedb_controlcenter,
            "nodes",
            json_pack("{s:s}", "id", agent_id),
            0,
            gobj
        );
        if(!node) {
            json_t *named = gobj_list_nodes(
                priv->gobj_treedb_controlcenter,
                "nodes",
                json_pack("{s:s, s:s}", "hostname", agent_id, "state", "accepted"),
                0,
                gobj
            );
            if(json_array_size(named) == 1) {
                node = json_incref(json_array_get(named, 0));
            }
            JSON_DECREF(named)
        }
    }
    if(!node) {
        return json_sprintf("%s: '%s' names no node connected: neither the uuid of a node "
            "nor the hostname of an accepted one",
            gobj_yuno_role_plus_name(), agent_id
        );
    }

    const char *uuid = kw_get_str(gobj, node, "id", "", 0);
    const char *hostname = kw_get_str(gobj, node, "hostname", "", 0);
    const char *state = kw_get_str(gobj, node, "state", "", 0);
    time_t last_seen = (time_t)kw_get_int(gobj, node, "last_seen", 0, KW_WILD_NUMBER);

    json_t *jn_comment;
    if(strcmp(state, "refused")==0) {
        jn_comment = json_sprintf("%s: node '%s' (%s) is refused",
            gobj_yuno_role_plus_name(), hostname, uuid
        );
    } else if(last_seen > 0) {
        char seen[NAME_MAX];
        t2timestamp(seen, sizeof(seen), last_seen, TRUE);
        jn_comment = json_sprintf("%s: node '%s' (%s, %s) is not connected, last seen %s",
            gobj_yuno_role_plus_name(), hostname, uuid, state, seen
        );
    } else {
        jn_comment = json_sprintf("%s: node '%s' (%s, %s) is not connected, never seen",
            gobj_yuno_role_plus_name(), hostname, uuid, state
        );
    }
    JSON_DECREF(node)
    return jn_comment;
}

/***************************************************************************
 *  PCRE2 allocates through gbmem: its memory is the yuno's, under its
 *  limits and its leak audit
 ***************************************************************************/
PRIVATE void *pcre2_gbmem_malloc(PCRE2_SIZE size, void *data)
{
    return gbmem_malloc(size);
}

PRIVATE void pcre2_gbmem_free(void *ptr, void *data)
{
    if(ptr) {
        gbmem_free(ptr);
    }
}

/***************************************************************************
 *  Compile the filters of list-agents / list-nodes given in `kw` (`uuid`,
 *  `version`, `hostname`, `os`). Return NULL, or the answer that refuses one that
 *  does not compile (nothing left to free then).
 *
 *  A filter is a PCRE2 pattern, searched anywhere in its field (`^` and `$`
 *  anchor it), run with the limits of NODE_FILTER_*: the control center is
 *  one thread, and any user with the permission list-agents writes the
 *  pattern. Up to 7.31.29 they were POSIX patterns of glibc's regcomp(),
 *  whose compilation can take all the memory ((a{32767}){32767}, a and 24
 *  `+`) or an exponential time with what no rule of shape closes
 *  ((a??a??...)*: 24 of them about 3 s, 40 for days): every rule against
 *  one shape left another. PCRE2 compiles in a bounded size
 *  (NODE_FILTER_COMPILED_MAX), each search stops at its limits, and all the
 *  searches of a command at NODE_FILTER_BUDGET_MS (node_filter_search()).
 *  In the pattern, (*LIMIT_MATCH=n) and the like can only lower the limits.
 *  Compiled as bytes (PCRE2_NEVER_UTF: a
 *  pattern cannot turn UTF on, and an invalid sequence in a field is never
 *  an error; a UTF-8 text in the pattern still matches the same bytes in
 *  the field, and `.` is a byte), with no Unicode properties
 *  (PCRE2_NEVER_UCP: (*UCP) is refused, \w and \b are ASCII; under it
 *  each \b reads the Unicode tables, the costliest item measured), no \C
 *  and no callout (the options PCRE2 asks for a pattern from outside), and
 *  LF as its newline.
 *  node_filter_refused_form() says what else is refused, and why.
 ***************************************************************************/
PRIVATE json_t *compile_node_filters(hgobj gobj, json_t *kw, node_filter_t filters[NODE_FILTERS])
{
    static const char *params[NODE_FILTERS] = {
        [NODE_FILTER_UUID]      = "uuid",
        [NODE_FILTER_VERSION]   = "version",
        [NODE_FILTER_HOSTNAME]  = "hostname",
        [NODE_FILTER_OS]        = "os",
    };

    memset(filters, 0, sizeof(node_filter_t) * NODE_FILTERS);
    for(int i=0; i<NODE_FILTERS; i++) {
        filters[i].param = params[i];
        const char *pattern = kw_get_str(gobj, kw, params[i], "", 0);
        if(empty_string(pattern)) {
            continue;
        }
        if(strnlen(pattern, NODE_FILTER_PATTERN_MAX + 1) > NODE_FILTER_PATTERN_MAX) {
            free_node_filters(filters);
            return json_sprintf("%s: %s: a regular expression longer than 256 bytes is refused",
                gobj_yuno_role_plus_name(), params[i]
            );
        }
        filters[i].general = pcre2_general_context_create(
            pcre2_gbmem_malloc, pcre2_gbmem_free, NULL
        );
        pcre2_compile_context *compile_context = filters[i].general?
            pcre2_compile_context_create(filters[i].general) : NULL;
        filters[i].match_context = filters[i].general?
            pcre2_match_context_create(filters[i].general) : NULL;
        if(!compile_context || !filters[i].match_context) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "pcre2 contexts not created",
                "param",        "%s", params[i],
                NULL
            );
            if(compile_context) {
                pcre2_compile_context_free(compile_context);
            }
            free_node_filters(filters);
            return json_sprintf("%s: %s: no memory to compile it", gobj_yuno_role_plus_name(), params[i]);
        }
        pcre2_set_max_pattern_length(compile_context, NODE_FILTER_PATTERN_MAX);
        pcre2_set_max_pattern_compiled_length(compile_context, NODE_FILTER_COMPILED_MAX);
        pcre2_set_compile_extra_options(compile_context, PCRE2_EXTRA_NEVER_CALLOUT);
        pcre2_set_newline(compile_context, PCRE2_NEWLINE_LF);
        pcre2_set_match_limit(filters[i].match_context, NODE_FILTER_FIRST_LIMIT);
        pcre2_set_depth_limit(filters[i].match_context, NODE_FILTER_DEPTH_LIMIT);
        pcre2_set_heap_limit(filters[i].match_context, NODE_FILTER_HEAP_LIMIT);

        int errornumber = 0;
        PCRE2_SIZE erroroffset = 0;
        filters[i].re = pcre2_compile(
            (PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
            PCRE2_NEVER_UTF|PCRE2_NEVER_UCP|PCRE2_NEVER_BACKSLASH_C,
            &errornumber, &erroroffset, compile_context
        );
        pcre2_compile_context_free(compile_context);
        if(!filters[i].re) {
            PCRE2_UCHAR err[NAME_MAX];
            pcre2_get_error_message(errornumber, err, sizeof(err));
            free_node_filters(filters);
            return json_sprintf("%s: %s='%s' is no regular expression: %s (at byte %d)",
                gobj_yuno_role_plus_name(), params[i], pattern, (char *)err, (int)erroroffset
            );
        }
        const char *refused = node_filter_refused_form(filters[i].re, pattern);
        if(refused) {
            free_node_filters(filters);
            return json_sprintf("%s: %s='%s' is refused: a filter cannot use %s",
                gobj_yuno_role_plus_name(), params[i], pattern, refused
            );
        }
        node_filter_read_start(&filters[i]);
        filters[i].match_data = pcre2_match_data_create_from_pattern(
            filters[i].re, filters[i].general
        );
        if(!filters[i].match_data) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "pcre2_match_data_create_from_pattern() FAILED",
                "param",        "%s", params[i],
                NULL
            );
            free_node_filters(filters);
            return json_sprintf("%s: %s: no memory to run it", gobj_yuno_role_plus_name(), params[i]);
        }
    }
    return NULL;
}

/***************************************************************************
 *  What a compiled filter uses that the control center refuses, NULL if
 *  nothing (said in the answer: "a filter cannot use <it>").
 *
 *  A back-reference: the only item that reads the field, for as long as
 *  the text it refers to, without moving forward and without a frame, so
 *  with it the work inside one frame grows with the field: `(?i)` and 150
 *  optional back-references to 32 bytes took 23 ms at one position of 64
 *  bytes, 10 ms the worst measured without them (NODE_FILTER_*).
 *
 *  And what makes a search position by position (node_filter_search())
 *  answer otherwise than one search, since it starts pcre2_match() again at
 *  each position:
 *    - \G: true at the start_offset, so at every position;
 *    - (*COMMIT) and (*SKIP): one search stops, or jumps ahead, where the
 *      positions go on one by one;
 *    - (*NOTEMPTY_ATSTART): one search refuses an empty match at the start
 *      of the field, the positions at each of them;
 *    - a newline other than LF ((*CR), (*CRLF), (*ANY)...): one search
 *      steps over the LF of a CRLF, and node_filter_can_start() finds the
 *      start of a line after a \n.
 *  (*PRUNE) and (*THEN) fail one position, as they do in one search, and
 *  are let in. \G and the verbs are found in the TEXT: an escape takes the
 *  byte after it (\c the two after it), so one written inside \Q...\E, a
 *  class or a comment is refused too.
 ***************************************************************************/
PRIVATE const char *node_filter_refused_form(pcre2_code *re, const char *pattern)
{
    static const struct {
        const char *name;
        const char *said;
    } verbs[] = {
        {"COMMIT",              "(*COMMIT)"},
        {"SKIP",                "(*SKIP)"},
        {"NOTEMPTY_ATSTART",    "(*NOTEMPTY_ATSTART)"},
    };

    uint32_t newline = 0;
    uint32_t backref_max = 0;
    pcre2_pattern_info(re, PCRE2_INFO_NEWLINE, &newline);
    pcre2_pattern_info(re, PCRE2_INFO_BACKREFMAX, &backref_max);
    if(newline != PCRE2_NEWLINE_LF) {
        return "a newline other than LF";
    }
    if(backref_max > 0) {
        return "a back-reference";
    }
    for(const char *p = pattern; *p; p++) {
        if(*p == '\\') {
            if(p[1] == 'G') {
                return "\\G";
            }
            if(p[1] == 'c' && p[2]) {
                p++;
            }
            if(p[1]) {
                p++;
            }
            continue;
        }
        if(p[0] != '(' || p[1] != '*') {
            continue;
        }
        size_t n = strspn(p + 2, "ABCDEFGHIJKLMNOPQRSTUVWXYZ_");
        for(size_t i=0; i<ARRAY_SIZE(verbs); i++) {
            if(n == strlen(verbs[i].name) && strncmp(p + 2, verbs[i].name, n)==0) {
                return verbs[i].said;
            }
        }
    }
    return NULL;
}

/***************************************************************************
 *  Read once, at compile, where a match of the filter can start: what
 *  pcre2 knows and uses to skip positions in one search (nothing with
 *  (*NO_START_OPT)). The first byte only when it is ASCII: its other case
 *  is then the only other byte a caseless pattern starts with.
 ***************************************************************************/
PRIVATE void node_filter_read_start(node_filter_t *filter)
{
    uint32_t all_options = 0;
    uint32_t first_type = 0;
    uint32_t first_unit = 0;
    pcre2_pattern_info(filter->re, PCRE2_INFO_ALLOPTIONS, &all_options);
    pcre2_pattern_info(filter->re, PCRE2_INFO_FIRSTCODETYPE, &first_type);
    pcre2_pattern_info(filter->re, PCRE2_INFO_FIRSTCODEUNIT, &first_unit);
    pcre2_pattern_info(filter->re, PCRE2_INFO_FIRSTBITMAP, &filter->first_bitmap);
    pcre2_pattern_info(filter->re, PCRE2_INFO_MINLENGTH, &filter->min_length);

    filter->anchored = (all_options & PCRE2_ANCHORED)? TRUE : FALSE;
    filter->startline = (first_type == 2)? TRUE : FALSE;
    filter->first_unit = -1;
    filter->first_unit_other = -1;
    if(first_type == 1 && first_unit < 128) {
        filter->first_unit = (int)first_unit;
        filter->first_unit_other = (int)first_unit;
        if(first_unit >= 'a' && first_unit <= 'z') {
            filter->first_unit_other = (int)first_unit - 'a' + 'A';
        } else if(first_unit >= 'A' && first_unit <= 'Z') {
            filter->first_unit_other = (int)first_unit - 'A' + 'a';
        }
    }
}

/***************************************************************************
 *  Can a match of the filter start at `pos` of `field` (of `len` bytes)?
 *  The positions one search tries (node_filter_read_start()), the end of
 *  the field included where it tries it: a position it skips cannot match.
 *  An anchored filter stops at the first position (node_filter_search()).
 ***************************************************************************/
PRIVATE BOOL node_filter_can_start(node_filter_t *filter, const char *field, size_t len, size_t pos)
{
    if(filter->startline) {
        return (pos == 0 || pos == len || field[pos - 1] == '\n')? TRUE : FALSE;
    }
    if(filter->first_unit >= 0) {
        if(pos >= len) {
            return FALSE;
        }
        int c = (unsigned char)field[pos];
        return (c == filter->first_unit || c == filter->first_unit_other)? TRUE : FALSE;
    }
    if(filter->first_bitmap) {
        if(pos >= len) {
            return FALSE;
        }
        unsigned c = (unsigned char)field[pos];
        return (filter->first_bitmap[c/8] & (1u << (c%8)))? TRUE : FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  One search of a filter in `field`: as pcre2_match() answers (a match,
 *  PCRE2_ERROR_NOMATCH, or an error: a limit of this filter), or
 *  PCRE2_ERROR_NOMATCH with `*spent` when the budget of the command ran out
 *  before it ended. First with NODE_FILTER_FIRST_LIMIT frames a position;
 *  when that is hit, again position by position (anchored at each start,
 *  as the search tries them), NODE_FILTER_MATCH_LIMIT frames each, the
 *  budget asked before each one: no single call of pcre2_match() runs
 *  longer than one position (see NODE_FILTER_* for the figures). Only the
 *  positions where a match can start are tried (node_filter_can_start()),
 *  up to the last one that leaves room for the shortest match: so the
 *  answer is the one of one search (node_filter_refused_form() refuses what
 *  would make it another), and `.*a.*b.*c` tries the start of the field only.
 ***************************************************************************/
PRIVATE int node_filter_search(node_filter_t *filter, const char *field, uint64_t budget, BOOL *spent)
{
    size_t len = strlen(field);
    pcre2_set_match_limit(filter->match_context, NODE_FILTER_FIRST_LIMIT);
    int rc = pcre2_match(
        filter->re, (PCRE2_SPTR)field, len, 0, 0, filter->match_data, filter->match_context
    );
    if(rc != PCRE2_ERROR_MATCHLIMIT) {
        return rc;
    }
    pcre2_set_match_limit(filter->match_context, NODE_FILTER_MATCH_LIMIT);
    for(size_t pos = 0; pos + filter->min_length <= len; pos++) {
        if(filter->anchored && pos > 0) {
            break;
        }
        if(!node_filter_can_start(filter, field, len, pos)) {
            continue;
        }
        if(test_msectimer(budget)) {
            *spent = TRUE;
            return PCRE2_ERROR_NOMATCH;
        }
        rc = pcre2_match(
            filter->re, (PCRE2_SPTR)field, len, pos, PCRE2_ANCHORED,
            filter->match_data, filter->match_context
        );
        if(rc != PCRE2_ERROR_NOMATCH) {
            return rc;      // a match, or this filter's own limit
        }
    }
    return PCRE2_ERROR_NOMATCH;
}

/***************************************************************************
 *  A node matches when every filter given matches its field. A search that
 *  fails (its limit) is no match, and its filter matches nothing more in
 *  this command. The budget of the command starts at its first search
 *  (what the command did before, reading its store, is not the filters'):
 *  once it is spent no node is judged any more. node_filters_failed() says
 *  both in the answer.
 ***************************************************************************/
PRIVATE BOOL node_filters_match(
    node_filter_t filters[NODE_FILTERS],
    const char *uuid,
    const char *version,
    const char *hostname,
    const char *os
)
{
    const char *fields[NODE_FILTERS] = {
        [NODE_FILTER_UUID]      = uuid,
        [NODE_FILTER_VERSION]   = version,
        [NODE_FILTER_HOSTNAME]  = hostname,
        [NODE_FILTER_OS]        = os,
    };
    node_filter_t *command = &filters[0];
    if(command->budget_spent) {
        command->not_judged++;
        return FALSE;
    }
    for(int i=0; i<NODE_FILTERS; i++) {
        if(!filters[i].re) {
            continue;
        }
        if(filters[i].failed) {
            return FALSE;
        }
        if(!command->budget) {
            command->budget = start_msectimer(NODE_FILTER_BUDGET_MS);
        }
        if(test_msectimer(command->budget)) {
            command->budget_spent = TRUE;
            command->not_judged++;
            return FALSE;
        }
        BOOL spent = FALSE;
        int rc = node_filter_search(&filters[i], fields[i], command->budget, &spent);
        if(spent) {
            command->budget_spent = TRUE;
            command->not_judged++;
            return FALSE;
        }
        if(rc == PCRE2_ERROR_NOMATCH) {
            return FALSE;
        }
        if(rc < 0) {
            filters[i].failed = rc;
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  What failed in this command, said for its answer in `said`: each filter
 *  that hit its own limit (named: it is too costly), and the budget of the
 *  command once spent (no filter named: a long table can spend it with
 *  cheap ones). TRUE if any.
 ***************************************************************************/
PRIVATE BOOL node_filters_failed(
    node_filter_t filters[NODE_FILTERS],
    char *said,
    size_t said_size
)
{
    said[0] = 0;
    for(int i=0; i<NODE_FILTERS; i++) {
        if(!filters[i].failed) {
            continue;
        }
        PCRE2_UCHAR err[NAME_MAX];
        pcre2_get_error_message(filters[i].failed, err, sizeof(err));
        size_t len = strlen(said);
        snprintf(said + len, said_size - len, "%s%s: too costly to match (%s): it matched "
            "nothing from the first node that hit the limit; write a simpler one",
            len? "; " : "", filters[i].param, (char *)err);
    }
    if(filters[0].budget_spent) {
        size_t len = strlen(said);
        snprintf(said + len, said_size - len, "%sthe filters spent the %d ms of the command: "
            "%d nodes not judged, not listed",
            len? "; " : "", NODE_FILTER_BUDGET_MS, filters[0].not_judged);
    }
    return !empty_string(said);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void free_node_filters(node_filter_t filters[NODE_FILTERS])
{
    for(int i=0; i<NODE_FILTERS; i++) {
        if(filters[i].match_data) {
            pcre2_match_data_free(filters[i].match_data);
        }
        if(filters[i].re) {
            pcre2_code_free(filters[i].re);
        }
        if(filters[i].match_context) {
            pcre2_match_context_free(filters[i].match_context);
        }
        if(filters[i].general) {
            pcre2_general_context_free(filters[i].general);
        }
        memset(&filters[i], 0, sizeof(node_filter_t));
    }
}

/***************************************************************************
 *  Two peernames (address:port, [address]:port) of one address: the port
 *  of an agent changes at every connection.
 ***************************************************************************/
PRIVATE BOOL same_address(const char *a, const char *b)
{
    const char *colon_a = strrchr(a, ':');
    const char *colon_b = strrchr(b, ':');
    size_t len_a = colon_a? (size_t)(colon_a - a) : strlen(a);
    size_t len_b = colon_b? (size_t)(colon_b - b) : strlen(b);
    return len_a == len_b && strncmp(a, b, len_a)==0;
}

/***************************************************************************
 *  A uuid that knocked with two keys while it had no key accepted: its
 *  mark keeps an enrollment from accepting either (enroll_node()). The two
 *  keys of an accepted node are not that: no enrollment takes it.
 ***************************************************************************/
PRIVATE BOOL knock_is_contested(hgobj gobj, json_t *knock)
{
    return kw_get_bool(gobj, knock, "other_keys", 0, 0) &&
        !kw_get_bool(gobj, knock, "accepted_node", 0, 0);
}

/***************************************************************************
 *  A knock with a key that is not the first one of its uuid (`entry`, of the
 *  knocking table). The first stays, the last other one is kept beside it for
 *  list-nodes, and a key not seen in the knock before is said with both keys:
 *  a node made a new pair, or somebody knocks with its uuid. The first time
 *  at once, then one per `knocking_warning_period` at most (0: the first
 *  only), and within the bound of the agents not authenticated
 *  (knock_warning_due()): anyone can alternate keys. Up to 7.44.5 the second
 *  key set `other_keys` and nothing else.
 ***************************************************************************/
PRIVATE void note_other_key(
    hgobj gobj,
    const char *node_id,
    json_t *entry,
    const char *hostname,
    const char *peername,
    const char *spki
)
{
    json_int_t period = gobj_read_integer_attr(gobj, "knocking_warning_period");
    BOOL new_key = strcmp(kw_get_str(gobj, entry, "other_spki", "", 0), spki)!=0;
    BOOL said = json_object_get(entry, "next_key_warning")? TRUE : FALSE;

    json_object_set_new(entry, "other_keys", json_true());
    json_object_set_new(entry, "other_spki", json_string(spki));
    json_object_set_new(entry, "other_peername", json_string(peername? peername : ""));
    json_object_set_new(entry, "other_seen", json_integer((json_int_t)time(NULL)));

    if(!new_key) {
        return;
    }
    if(said && !(period > 0 &&
            test_msectimer((uint64_t)kw_get_int(gobj, entry, "next_key_warning", 0, 0)))) {
        return;
    }
    if(!knock_warning_due(gobj)) {
        return;
    }
    json_object_set_new(entry, "next_key_warning", json_integer(period > 0?
        (json_int_t)start_msectimer((uint64_t)period * 1000) : 0));
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "A node knocking came with another key: the first one is kept (list-nodes "
            "shows both; accept-node spki_sha256= with the one the node gives: yuneta-agent-cert key)",
        "node",         "%s", node_id,
        "hostname",     "%s", hostname? hostname : "",
        "peername",     "%s", peername? peername : "",
        "spki_sha256",  "%s", spki,
        "first_spki",   "%s", kw_get_str(gobj, entry, "spki_sha256", "", 0),
        "first_peername", "%s", kw_get_str(gobj, entry, "peername", "", 0),
        NULL
    );
}

/***************************************************************************
 *  An agent that presents a key not accepted and no token: not
 *  authenticated, so nothing of it goes to the store. It is kept in memory
 *  (`knocking`, the first key of a uuid kept: a later one does not replace
 *  it, and each knock with that key writes its hostname and address, the
 *  ones accept-node takes; a later key is kept apart, the last one, in
 *  `other_spki`, and said: note_other_key()), said with a WARNING the first time and again every
 *  `knocking_warning_period` while it goes on knocking (a WARNING per knock
 *  would let anyone flood the log), and shown by list-nodes. At most
 *  `max_knocking_nodes`: a new one evicts the one knocked least recently, so
 *  a flood cannot keep the table full of its own (and accept-node does not
 *  depend on it). Returns, for the uuid of a node in the store that is not
 *  pending, why its agent is not let in (NULL otherwise: knocking).
 *
 *  An ACCEPTED node whose agent presents another key is kept too, marked
 *  `accepted_node` (list-nodes state "other-key"): a node reinstalled keeps
 *  its uuid (it comes from the hardware) and makes a new key, and the
 *  operator, who has only the control center, must see which key arrives
 *  to compare it with the one read on the node (accept-node
 *  presented=<start>). Its agent is refused all the same. Its two-key mark
 *  (`other_keys`) refuses presented= but closes no enrollment: an
 *  enrollment never takes an accepted node (enroll_node()).
 *
 *  Any other knock that is evicted leaves its key behind, in `evicted`
 *  (remember_evicted_knock()): back with that key (or with its two-key
 *  mark), the uuid takes its place in the table again; back with another
 *  key, it is not taken in (its first key is the one evicted), a WARNING
 *  at the pace of the table, and an open enrollment refuses it.
 *
 *  `enroll_refusal` (NULL or empty: none): why an open enrollment did not
 *  accept this knock (enroll_node()). It is said here, at the pace of the
 *  table: the first time in each enrollment and with the knock's WARNING,
 *  never once per knock.
 *  `in_table` (may be NULL): TRUE when the knock was kept in the table, and
 *  its WARNING is the table's (said once a period), not the caller's.
 ***************************************************************************/
PRIVATE const char *note_knocking_node(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    const char *enroll_refusal,
    BOOL *in_table
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(in_table) {
        *in_table = FALSE;
    }
    if(empty_string(node_id)) {
        return NULL;
    }
    if(empty_string(enroll_refusal)) {
        enroll_refusal = NULL;
    }
    json_t *node = priv->gobj_treedb_controlcenter?
        gobj_get_node(
            priv->gobj_treedb_controlcenter,
            "nodes",
            json_pack("{s:s}", "id", node_id),
            0,
            gobj
        ) : NULL;
    const char *state = node? kw_get_str(gobj, node, "state", "", 0) : "";
    const char *refusal = NULL;
    BOOL accepted_node = FALSE;
    if(strcmp(state, "refused")==0) {
        refusal = "The node is refused";
    } else if(strcmp(state, "accepted")==0) {
        refusal = "The agent of an accepted node presents another key";
        accepted_node = TRUE;
    }
    JSON_DECREF(node)
    if(refusal && !accepted_node) {
        return refusal;     // the caller says it, with the enrollment's same refusal
    }

    const char *knock_msg = accepted_node?
        "An accepted node knocking with another key (reinstalled? compare it with the one "
        "the node gives, yuneta-agent-cert key, then accept-node presented=<its start>)" :
        "A node knocking: its agent presents a key not accepted (accept-node, compare its "
        "key with the one the node gives: yuneta-agent-cert key)";
    json_int_t now = (json_int_t)time(NULL);
    json_int_t period = gobj_read_integer_attr(gobj, "knocking_warning_period");
    json_t *entry = json_object_get(priv->knocking, node_id);
    if(entry) {
        if(in_table) {
            *in_table = TRUE;
        }
        json_object_set_new(entry, "accepted_node", json_boolean(accepted_node));
        if(strcmp(kw_get_str(gobj, entry, "spki_sha256", "", 0), spki)==0) {
            json_object_set_new(entry, "last_seen", json_integer(now));
            json_object_set_new(entry, "seq", json_integer(++priv->knock_seq));
            // what accept-node takes: the last knock's, a node changes its address
            json_object_set_new(entry, "hostname", json_string(hostname? hostname : ""));
            json_object_set_new(entry, "peername", json_string(peername? peername : ""));
        } else {
            note_other_key(gobj, node_id, entry, hostname, peername, spki);
        }
        json_int_t knocks = kw_get_int(gobj, entry, "knocks", 0, 0) + 1;
        json_object_set_new(entry, "knocks", json_integer(knocks));
        BOOL due = period > 0 &&
            test_msectimer((uint64_t)kw_get_int(gobj, entry, "next_warning", 0, 0));
        if(enroll_refusal && (due ||
                kw_get_int(gobj, entry, "enrollment_said", 0, 0) != priv->enrollments)) {
            json_object_set_new(entry, "enrollment_said", json_integer(priv->enrollments));
            say_enrollment_refusal(gobj, node_id, hostname, peername, spki, enroll_refusal);
        }
        if(due) {
            json_object_set_new(entry, "next_warning",
                json_integer((json_int_t)start_msectimer((uint64_t)period * 1000)));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", knock_msg,
                "node",         "%s", node_id,
                "hostname",     "%s", kw_get_str(gobj, entry, "hostname", "", 0),
                "peername",     "%s", peername? peername : "",
                "spki_sha256",  "%s", kw_get_str(gobj, entry, "spki_sha256", "", 0),
                "knocks",       "%lld", (long long)knocks,
                "first_seen",   "%lld", (long long)kw_get_int(gobj, entry, "first_seen", 0, 0),
                NULL
            );
        }
        return refusal;
    }

    /*
     *  Evicted before: back with its key, it takes its place again (below).
     *  Back with another key it is not taken in, and its tombstone is
     *  DISPUTED: two keys under one uuid, as in the table, so no enrollment
     *  accepts either (the first to knock does not win). A disputed
     *  tombstone (or one of a uuid of two keys) takes no knock back: the
     *  operator gives the key (accept-node spki_sha256=) or forgets the
     *  uuid (delete-node)
     */
    json_t *evicted = accepted_node? NULL : json_object_get(priv->evicted, node_id);
    BOOL other_keys = FALSE;
    json_int_t first_seen = now;
    json_int_t knocks = 1;
    json_int_t enrollment_said = 0;
    char kept_spki[80];
    snprintf(kept_spki, sizeof(kept_spki), "%s", spki);
    if(evicted) {
        other_keys = kw_get_bool(gobj, evicted, "other_keys", 0, 0);
        knocks = kw_get_int(gobj, evicted, "knocks", 0, 0) + 1;
        if(other_keys || strcmp(kw_get_str(gobj, evicted, "spki_sha256", "", 0), spki)!=0) {
            json_object_set_new(evicted, "other_keys", json_true());
            json_object_set_new(evicted, "knocks", json_integer(knocks));
            BOOL due = !kw_get_bool(gobj, evicted, "said", 0, 0) || (period > 0 &&
                test_msectimer((uint64_t)kw_get_int(gobj, evicted, "next_warning", 0, 0)));
            if(due) {
                json_object_set_new(evicted, "said", json_true());
                json_object_set_new(evicted, "next_warning", json_integer(period > 0?
                    (json_int_t)start_msectimer((uint64_t)period * 1000) : 0));
            }
            if(enroll_refusal && (due ||
                    kw_get_int(gobj, evicted, "enrollment_said", 0, 0) != priv->enrollments)) {
                json_object_set_new(evicted, "enrollment_said", json_integer(priv->enrollments));
                say_enrollment_refusal(gobj, node_id, hostname, peername, spki, enroll_refusal);
            } else if(due && !enroll_refusal) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "A uuid evicted from the knocking table has two keys under it: not kept, no enrollment accepts either (accept-node spki_sha256=, or delete-node)",
                    "node",         "%s", node_id,
                    "hostname",     "%s", hostname? hostname : "",
                    "peername",     "%s", peername? peername : "",
                    "spki_sha256",  "%s", spki,
                    "evicted_spki", "%s", kw_get_str(gobj, evicted, "spki_sha256", "", 0),
                    "knocks",       "%lld", (long long)knocks,
                    NULL
                );
            }
            return refusal;
        }
        first_seen = kw_get_int(gobj, evicted, "first_seen", now, 0);
        enrollment_said = kw_get_int(gobj, evicted, "enrollment_said", 0, 0);
        snprintf(kept_spki, sizeof(kept_spki), "%s",
            kw_get_str(gobj, evicted, "spki_sha256", "", 0));    // its first key, as in the table
        json_object_del(priv->evicted, node_id);
    }

    if(enroll_refusal && enrollment_said != priv->enrollments) {
        enrollment_said = priv->enrollments;
        say_enrollment_refusal(gobj, node_id, hostname, peername, spki, enroll_refusal);
    }
    json_int_t max_knocking = gobj_read_integer_attr(gobj, "max_knocking_nodes");
    if(max_knocking <= 0) {
        return refusal;
    }
    while((json_int_t)json_object_size(priv->knocking) >= max_knocking) {
        /*
         *  A uuid that came with two keys goes last: that mark is what keeps
         *  an open enrollment from accepting either key (enroll_node()). But
         *  only while such uuids hold half the table at most: anyone can
         *  knock with two keys, and a table full of them would leave one
         *  place to the nodes that knock with one
         */
        json_int_t contested_count = 0;
        const char *key; json_t *jn;
        json_object_foreach(priv->knocking, key, jn) {
            if(knock_is_contested(gobj, jn)) {
                contested_count++;
            }
        }
        BOOL keep_contested = contested_count * 2 <= max_knocking;
        const char *oldest = NULL;
        json_int_t oldest_seq = 0;
        BOOL oldest_kept = FALSE;
        json_object_foreach(priv->knocking, key, jn) {
            json_int_t seq = kw_get_int(gobj, jn, "seq", 0, 0);
            BOOL kept = keep_contested && knock_is_contested(gobj, jn);
            if(!oldest || (oldest_kept && !kept) ||
                    (kept == oldest_kept && seq < oldest_seq)) {
                oldest = key;
                oldest_seq = seq;
                oldest_kept = kept;
            }
        }
        if(!oldest) {
            break;
        }
        json_t *oldest_knock = json_object_get(priv->knocking, oldest);
        if(knock_is_contested(gobj, oldest_knock)) {
            mark_evicted(gobj, oldest, MARK_TWO_KEYS_EVICTED);
        }
        if(!kw_get_bool(gobj, oldest_knock, "accepted_node", 0, 0)) {
            remember_evicted_knock(gobj, oldest, oldest_knock);
        }
        json_object_del(priv->knocking, oldest);
    }
    json_object_set_new(priv->knocking, node_id, json_pack(
        "{s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:I, s:b, s:b, s:I}",
        "spki_sha256", kept_spki,
        "hostname", hostname? hostname : "",
        "peername", peername? peername : "",
        "first_seen", first_seen,
        "last_seen", now,
        "knocks", knocks,
        "seq", ++priv->knock_seq,
        "next_warning", (json_int_t)(period > 0? start_msectimer((uint64_t)period * 1000) : 0),
        "accepted_node", accepted_node,
        "other_keys", other_keys,
        "enrollment_said", enrollment_said
    ));
    if(in_table) {
        *in_table = TRUE;
    }
    /*
     *  A uuid that enters the table: a new one at every connection is free
     *  for anyone who reaches the port, so these are bounded together
     *  (max_knock_warnings). The knock is in the table all the same.
     */
    if(knock_warning_due(gobj)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", knock_msg,
            "node",         "%s", node_id,
            "hostname",     "%s", hostname? hostname : "",
            "peername",     "%s", peername? peername : "",
            "spki_sha256",  "%s", kept_spki,
            "knocks",       "%lld", (long long)knocks,
            NULL
        );
    }
    return refusal;
}

/***************************************************************************
 *  May one more WARNING about an agent that is not authenticated be said?
 *  An agent with a key nobody accepted and a uuid never seen, or with an
 *  identity card that is not valid, is anyone who reaches the port of the
 *  agents: a new uuid (or a bad card) at each connection was one WARNING
 *  each, with no bound (up to 7.33.0). At most `max_knock_warnings` are
 *  said in a period (knocking_warning_period, 600 s when that is 0); the
 *  rest are counted, with ONE WARNING when the first is held, and one with
 *  their count when the next period starts (at the next of them) or when
 *  the bound is taken away. 0: no bound, nothing is counted. Nothing but
 *  the WARNING is held: the knocking table, list-nodes and the answer to
 *  the agent are the same.
 ***************************************************************************/
PRIVATE BOOL knock_warning_due(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t max_warnings = gobj_read_integer_attr(gobj, "max_knock_warnings");
    json_int_t period = gobj_read_integer_attr(gobj, "knocking_warning_period");
    if(period <= 0) {
        period = 600;
    }
    if(max_warnings <= 0 || !priv->t_knock_warnings || test_msectimer(priv->t_knock_warnings)) {
        if(priv->knock_warnings_held > 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "WARNINGs of agents not authenticated that were counted and not said (list-nodes shows the knocking table)",
                "not_said",     "%lld", (long long)priv->knock_warnings_held,
                NULL
            );
        }
        priv->knock_warnings = 0;
        priv->knock_warnings_held = 0;
        priv->t_knock_warnings = max_warnings > 0? start_msectimer((uint64_t)period * 1000) : 0;
    }
    if(max_warnings <= 0) {
        return TRUE;
    }
    if(priv->knock_warnings < max_warnings) {
        priv->knock_warnings++;
        return TRUE;
    }
    if(priv->knock_warnings_held++ == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Too many agents not authenticated: their WARNINGs are counted and not said until the period ends (list-nodes shows the knocking table)",
            "max_knock_warnings", "%lld", (long long)max_warnings,
            "period",       "%lld", (long long)period,
            NULL
        );
    }
    return FALSE;
}

/***************************************************************************
 *  The knock of a node in the store that is refused out of the knocking
 *  table (a refused node, or any while max_knocking_nodes is 0): its agent
 *  knocks again every few seconds, so its WARNING is said the first time
 *  and once every knocking_warning_period (0: once), as the table's. Up to
 *  7.31.29 it was one per knock. `knocks`: how many since the last said.
 *  One entry per uuid with a record: as bounded as the store.
 ***************************************************************************/
PRIVATE BOOL refused_knock_due(hgobj gobj, const char *node_id, json_int_t *knocks)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t period = gobj_read_integer_attr(gobj, "knocking_warning_period");
    json_t *jn = json_object_get(priv->refused_knocks, node_id);
    if(!jn) {
        jn = json_object();
        json_object_set_new(priv->refused_knocks, node_id, jn);
    }
    *knocks = kw_get_int(gobj, jn, "knocks", 0, 0) + 1;
    BOOL said = json_object_get(jn, "next_warning")? TRUE : FALSE;
    if(said && !(period > 0 &&
            test_msectimer((uint64_t)kw_get_int(gobj, jn, "next_warning", 0, 0)))) {
        json_object_set_new(jn, "knocks", json_integer(*knocks));
        return FALSE;
    }
    json_object_set_new(jn, "knocks", json_integer(0));
    json_object_set_new(jn, "next_warning", json_integer(period > 0?
        (json_int_t)start_msectimer((uint64_t)period * 1000) : 0));
    return TRUE;
}

/***************************************************************************
 *  A knock that leaves the knocking table (a full table:
 *  note_knocking_node()) leaves its key behind, `evicted`: an enrollment
 *  then refuses its uuid with another key, and accepts it with that key
 *  (enroll_node()). Without it a flood of knocks between two knocks of a
 *  node that waits wiped what the node knocked with, and another key took
 *  its uuid in the next enrollment (up to 7.31.29). At most
 *  `max_evicted_knocks`, a ring, so a flood costs a bounded memory. A
 *  batch of nodes larger than the knocking table is no attack and closes
 *  nothing; but to overwrite a LIVE tombstone (the ring is full: more than
 *  max_knocking_nodes + max_evicted_knocks evictions) loses what keeps an
 *  enrollment from taking that uuid, so it is a flood, as the eviction of a
 *  uuid of two keys: mark_evicted() closes the open enrollment and no
 *  enrollment opens for `mark_evicted_quarantine`. With max_evicted_knocks 0 nothing is kept,
 *  and every eviction is such a loss. In memory only, as the knocks: a
 *  restart forgets them both.
 ***************************************************************************/
PRIVATE void remember_evicted_knock(hgobj gobj, const char *node_id, json_t *knock)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t max_evicted = gobj_read_integer_attr(gobj, "max_evicted_knocks");
    if(max_evicted <= 0) {
        mark_evicted(gobj, node_id, MARK_NO_TOMBSTONE_KEPT);
        return;
    }
    json_object_del(priv->evicted, node_id);
    while((json_int_t)json_array_size(priv->evicted_ring) > max_evicted) {
        size_t last = json_array_size(priv->evicted_ring) - 1;
        const char *uuid = json_string_value(json_array_get(priv->evicted_ring, last));
        json_t *jn = uuid? json_object_get(priv->evicted, uuid) : NULL;
        if(jn && kw_get_int(gobj, jn, "slot", -1, 0) == (json_int_t)last) {
            json_object_del(priv->evicted, uuid);
        }
        json_array_remove(priv->evicted_ring, last);
    }
    if(priv->evicted_next >= max_evicted) {
        priv->evicted_next = 0;
    }
    json_int_t slot;
    if((json_int_t)json_array_size(priv->evicted_ring) < max_evicted) {
        slot = (json_int_t)json_array_size(priv->evicted_ring);
        json_array_append_new(priv->evicted_ring, json_string(node_id));
    } else {
        slot = priv->evicted_next;
        const char *uuid = json_string_value(json_array_get(priv->evicted_ring, (size_t)slot));
        json_t *jn = uuid? json_object_get(priv->evicted, uuid) : NULL;
        if(jn && kw_get_int(gobj, jn, "slot", -1, 0) == slot) {
            mark_evicted(gobj, uuid, MARK_TOMBSTONE_OVERWRITTEN);
            json_object_del(priv->evicted, uuid);
        }
        json_array_set_new(priv->evicted_ring, (size_t)slot, json_string(node_id));
    }
    priv->evicted_next = (slot + 1) % max_evicted;
    json_object_set_new(priv->evicted, node_id, json_pack("{s:s, s:b, s:s, s:I, s:I, s:I, s:b, s:I, s:I}",
        "spki_sha256", kw_get_str(gobj, knock, "spki_sha256", "", 0),
        "other_keys", kw_get_bool(gobj, knock, "other_keys", 0, 0),
        "hostname", kw_get_str(gobj, knock, "hostname", "", 0),
        "first_seen", kw_get_int(gobj, knock, "first_seen", 0, 0),
        "knocks", kw_get_int(gobj, knock, "knocks", 0, 0),
        "slot", slot,
        "said", 0,
        "next_warning", (json_int_t)0,
        "enrollment_said", kw_get_int(gobj, knock, "enrollment_said", 0, 0)
    ));
}

/***************************************************************************
 *  The `nodes` record of `node_id`, written for an agent that presents
 *  `spki` (or none): created pending the first time, said with the user of
 *  the session and its address (a WARNING when it comes with a key: a node
 *  to accept; an INFO without one: a session of a token, which up to
 *  7.31.29 wrote a record per uuid it gave and said nothing), its
 *  hostname, address and last_seen each
 *  time, and the key presented when it is not the accepted one. Returns why
 *  such an agent would be refused (NULL: it may be let in), and in
 *  `warning` what is said even when nothing is refused. An open REFUSED
 *  (a refusal with `enforce`) writes nothing, as an agent with a key and
 *  no token (mt_authenticate()): a node never seen that presents a key is
 *  kept knocking, in memory (note_knocking_node()). An open that changes
 *  nothing (its hostname, address -- the port aside: it changes at every
 *  connection -- and key presented) is not written, unless its last_seen
 *  is LAST_SEEN_STEP old: a link that comes and goes does not append a
 *  record at every open. The hostname and the address of an ACCEPTED node
 *  are written only by a session that logged in by its key (`by_key`):
 *  they name the node (find_agent_channel()), and a session of a token
 *  could rename it and take its name. Its last_seen, only by one that
 *  presents its key: another is not the node (session_is_of_node()).
 ***************************************************************************/
PRIVATE const char *record_node_key(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    const char *peername,
    const char *spki,
    BOOL without_key_ok,
    BOOL by_key,    // the session logged in by the accepted key of node_id
    BOOL enforce,   // a refusal refuses the agent (enforce_node_keys)
    const char *username,   // who the session is
    const char **warning
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *warning = NULL;
    if(empty_string(node_id)) {
        return without_key_ok? NULL : "The agent says no node uuid";
    }
    if(!priv->gobj_treedb_controlcenter) {
        if(without_key_ok) {
            return NULL;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "No treedb to check the node key in",
            "node",         "%s", node_id,
            NULL
        );
        return "No treedb to check the node key in";
    }

    const char *refusal = NULL;
    BOOL unchanged = FALSE;
    json_int_t now = (json_int_t)time(NULL);
    json_t *node = gobj_get_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s}", "id", node_id),
        0,
        gobj
    );
    json_t *update = json_pack("{s:s, s:s, s:s, s:I}",
        "id", node_id,
        "hostname", hostname? hostname : "",
        "peername", peername? peername : "",
        "last_seen", now
    );
    if(!node) {
        if(!without_key_ok) {
            refusal = "The node is not accepted (pending)";
        }
        if(refusal && enforce) {
            if(!empty_string(spki)) {
                note_knocking_node(gobj, node_id, hostname, peername, spki, NULL, NULL);
            }
            JSON_DECREF(update)
            return refusal;
        }
        json_object_set_new(update, "state", json_string("pending"));
        json_object_set_new(update, "first_seen", json_integer(now));
        json_object_set_new(update, "presented_spki", json_string(spki));
        /*
         *  Every record written is said, and only then: as many lines as
         *  records in the store, so no pace. A session of a token that gives
         *  a new uuid at each open writes a record each time (there is no
         *  bound: the user decided to log it), and its user is named
         */
        if(!empty_string(spki)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "A node to accept: its agent presents a key never accepted (accept-node)",
                "node",         "%s", node_id,
                "hostname",     "%s", hostname? hostname : "",
                "username",     "%s", username? username : "",
                "peername",     "%s", peername? peername : "",
                "spki_sha256",  "%s", spki,
                NULL
            );
        } else {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "A node recorded pending: its agent presents no key (a session of a token)",
                "node",         "%s", node_id,
                "hostname",     "%s", hostname? hostname : "",
                "username",     "%s", username? username : "",
                "peername",     "%s", peername? peername : "",
                NULL
            );
        }
    } else {
        const char *state = kw_get_str(gobj, node, "state", "", 0);
        const char *accepted = kw_get_str(gobj, node, "spki_sha256", "", 0);
        if(strcmp(state, "accepted")==0 && !by_key) {
            json_object_del(update, "hostname");
            json_object_del(update, "peername");
        }
        if(strcmp(state, "accepted")==0) {
            if(empty_string(spki)) {
                *warning = refusal = "The agent of an accepted node presents no key";
            } else if(strcmp(spki, accepted)!=0) {
                *warning = refusal = "The agent of an accepted node presents another key";
            }
            json_object_set_new(update, "presented_spki", json_string(refusal? spki : ""));
            if(refusal) {
                json_object_del(update, "last_seen");
            }
        } else {
            const char *before = kw_get_str(gobj, node, "presented_spki", "", 0);
            if(!enforce && !empty_string(before) && !empty_string(spki) && strcmp(before, spki)!=0) {
                /*
                 *  The record keeps the last key presented: the change is
                 *  said, as many lines as records written
                 */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "A node not accepted presents another key: the record keeps the last one",
                    "node",         "%s", node_id,
                    "state",        "%s", state,
                    "hostname",     "%s", hostname? hostname : "",
                    "username",     "%s", username? username : "",
                    "peername",     "%s", peername? peername : "",
                    "spki_sha256",  "%s", spki,
                    "previous_spki", "%s", before,
                    NULL
                );
            }
            json_object_set_new(update, "presented_spki", json_string(spki));
            if(strcmp(state, "refused")==0) {
                refusal = "The node is refused";
            } else if(strcmp(state, "accepted_without_key")==0) {
                /*
                 *  Accepted as an agent of before, which presents no key:
                 *  a key under its uuid is somebody else's, or a new agent
                 *  that accept-node takes with the key read on the node
                 */
                if(!empty_string(spki)) {
                    *warning = refusal = "The agent of a node accepted without key presents a key";
                } else if(!without_key_ok) {
                    refusal = "The node is accepted without key, and allow_nodes_without_key is off";
                }
            } else if(!without_key_ok) {
                refusal = "The node is not accepted (pending)";
            }
        }
        json_t *jn_name = json_object_get(update, "hostname");
        json_t *jn_address = json_object_get(update, "peername");
        unchanged = (refusal && enforce) || (
            (!jn_name ||
                strcmp(kw_get_str(gobj, node, "hostname", "", 0), json_string_value(jn_name))==0) &&
            (!jn_address ||
                same_address(kw_get_str(gobj, node, "peername", "", 0), json_string_value(jn_address))) &&
            strcmp(kw_get_str(gobj, node, "presented_spki", "", 0),
                kw_get_str(gobj, update, "presented_spki", "", 0))==0 &&
            (!json_object_get(update, "last_seen") ||
                now - kw_get_int(gobj, node, "last_seen", 0, KW_WILD_NUMBER) < LAST_SEEN_STEP)
        );
        JSON_DECREF(node)
    }
    if(unchanged) {
        JSON_DECREF(update)
        return refusal;
    }
    json_t *written = gobj_update_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        update, // owned
        json_pack("{s:b}", "create", 1),
        gobj
    );
    JSON_DECREF(written)
    return refusal;
}

/***************************************************************************
 *  Does the key of the agent that opens its session (kw_open: the
 *  EV_ON_OPEN of __input_side__, not owned) let it in? Its record is
 *  written (record_node_key()). With `enforce_node_keys` a node that is not
 *  accepted, or presents another key, is refused: its channel is marked
 *  and dropped, and FALSE is returned. A card whose `id` or `host` is not a
 *  string, or is longer than a node uuid or a host name, is refused so
 *  too, enforce_node_keys or not (a WARNING): a session of a token is let
 *  in with the card its peer wrote, and what names the nodes reads it. Its
 *  `yuno_version` and os `pretty_name` too, when not a string; longer than
 *  CARD_TEXT_MAX they are read cut (card_texts_refused(), card_text()). See
 *  NODE KEYS in the header.
 ***************************************************************************/
PRIVATE BOOL check_node_key(hgobj gobj, json_t *kw_open)
{
    json_t *identity_card = json_object_get(kw_open, "identity_card");
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw_open, "__temp__`channel_gobj", 0, 0);
    json_t *jn_id = json_object_get(identity_card, "id");
    json_t *jn_host = card_host_json(identity_card);
    const char *node_id = card_str(identity_card, "id");
    const char *hostname = card_host(identity_card);
    json_t *peer_cert = kw_get_dict(gobj, kw_open, "peer_cert", 0, 0);
    const char *spki = peer_cert? kw_get_str(gobj, peer_cert, "spki_sha256", "", 0) : "";
    const char *peername = (channel_gobj && gobj_has_bottom_attr(channel_gobj, "peername"))?
        gobj_read_str_attr(channel_gobj, "peername") : "";
    BOOL enforce = gobj_read_bool_attr(gobj, "enforce_node_keys");
    BOOL without_key_ok = empty_string(spki) && gobj_read_bool_attr(gobj, "allow_nodes_without_key");
    char key_login[NAME_MAX];
    snprintf(key_login, sizeof(key_login), "agent:%s", node_id);
    BOOL by_key = !empty_string(node_id) &&
        strcmp(kw_get_str(gobj, kw_open, "__username__", "", 0), key_login)==0;

    if(channel_gobj) {
        gobj_write_user_data(channel_gobj, "node_refused", json_false());
        gobj_write_user_data(channel_gobj, "alerts_refused", json_false());
        gobj_write_user_data(channel_gobj, "log_errors_refused", json_false());
        gobj_write_user_data(channel_gobj, "log_errors_window", json_integer(0));
        gobj_write_user_data(channel_gobj, "key_copies_refused", json_false());
        gobj_write_user_data(channel_gobj, "key_copy", json_null());
    }

    const char *bad_card = NULL;
    if(identity_card && !json_is_object(identity_card)) {
        bad_card = "it is not a dict";
    } else if(jn_id && !json_is_string(jn_id)) {
        bad_card = "its id is not a string";
    } else if(jn_id && json_string_length(jn_id) > NODE_ID_MAX) {
        bad_card = "its id is longer than a node uuid";
    } else if(jn_host && !json_is_string(jn_host)) {
        bad_card = "its host is not a string";
    } else if(jn_host && json_string_length(jn_host) > HOST_NAME_MAX) {
        bad_card = "its host is longer than a host name";
    } else {
        bad_card = card_texts_refused(identity_card);
    }
    if(bad_card) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Agent refused: its identity card is not valid",
            "refusal",      "%s", bad_card,
            "peername",     "%s", peername? peername : "",
            "spki_sha256",  "%s", spki,
            NULL
        );
        if(channel_gobj) {
            gobj_write_user_data(channel_gobj, "node_refused", json_true());
            gobj_send_event(channel_gobj, EV_DROP, 0, gobj);
        }
        return FALSE;
    }

    const char *warning = NULL;
    const char *refusal = record_node_key(
        gobj, node_id, hostname, peername, spki, without_key_ok, by_key, enforce,
        kw_get_str(gobj, kw_open, "__username__", "", 0), &warning
    );

    if(refusal && enforce) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Agent refused: its node key is not the one accepted",
            "refusal",      "%s", refusal,
            "node",         "%s", node_id,
            "hostname",     "%s", hostname,
            "peername",     "%s", peername? peername : "",
            "spki_sha256",  "%s", spki,
            NULL
        );
        if(channel_gobj) {
            gobj_write_user_data(channel_gobj, "node_refused", json_true());
            gobj_send_event(channel_gobj, EV_DROP, 0, gobj);
        }
        return FALSE;
    }
    if(warning) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Agent let in with a node key that is not the one accepted (enforce_node_keys is off)",
            "refusal",      "%s", warning,
            "node",         "%s", node_id,
            "hostname",     "%s", hostname,
            "peername",     "%s", peername? peername : "",
            "spki_sha256",  "%s", spki,
            NULL
        );
    }
    return TRUE;
}

/***************************************************************************
 *  Two nodes with one uuid: an agent that opens its session with the uuid
 *  of another agent in session, from another host. A copy of a node's disk
 *  does it, and so does a board whose hardware gives every board of its
 *  model the same identifier. command-agent reaches a node
 *  by its uuid, and they would reach the first of the two. The same host
 *  is not reported: it is a node whose link came back before its old
 *  session was seen to close.
 *  And two nodes with one hostname: an agent that gives the hostname of an
 *  agent in session of another uuid. A name is the node's whose record has
 *  it (an accepted node: written by its key) or whose agent in session gives
 *  it (any other node); a name that two nodes have that way names neither
 *  (find_agent_channel()), and the agent of an accepted node that gives
 *  another hostname over a token renames nothing.
 *  WARNINGs: an agent can make either happen.
 ***************************************************************************/
PRIVATE void report_twin_agents(hgobj gobj, json_t *identity_card)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *id = card_str(identity_card, "id");
    const char *host = card_host(identity_card);
    if(empty_string(id)) {
        return;
    }

    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    );
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);

    BOOL twin_uuid = FALSE;
    BOOL twin_name = FALSE;
    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        if(agent_is_refused(child)) {
            continue;
        }
        json_t *jn_attrs = gobj_read_json_attr(child, "identity_card");
        const char *id_ = card_str(jn_attrs, "id");
        const char *host_ = card_host(jn_attrs);
        if(!twin_uuid && strcmp(id_, id)==0 && strcmp(host_, host)!=0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Two agents with the same node uuid on other hosts: a copy of a node, give each its own uuid (yuneta-node-uuid)",
                "uuid",         "%s", id,
                "hostname",     "%s", host,
                "hostname2",    "%s", host_,
                NULL
            );
            twin_uuid = TRUE;
        }
        if(!twin_name && !empty_string(host) && strcmp(host_, host)==0 && strcmp(id_, id)!=0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Two agents of different nodes give one hostname: reach them by their node uuid",
                "hostname",     "%s", host,
                "uuid",         "%s", id,
                "uuid2",        "%s", id_,
                NULL
            );
            twin_name = TRUE;
        }
    }
    gobj_free_iter(dl_children);
}

/***************************************************************************
 *  The channel of `side` (an iogate: its children are the channels) that
 *  `g` hangs from, or 0 when `g` is not under it.
 ***************************************************************************/
PRIVATE hgobj channel_of_side(hgobj side, hgobj g)
{
    if(!side) {
        return 0;
    }
    while(g && gobj_parent(g) != side) {
        g = gobj_parent(g);
    }
    return g;
}

/***************************************************************************
 *  Can the user of a session of a web client read the errors of the nodes?
 *  The WARNING goes once in each connection: a client can ask, and lose the
 *  permission, as many times as it wants
 ***************************************************************************/
PRIVATE BOOL can_read_node_errors(hgobj gobj, hgobj subscriber, const char *refusal)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "read-node-errors";
    if(gobj_user_has_authz(gobj, permission, json_object(), subscriber)) {
        return TRUE;
    }
    hgobj channel = channel_of_side(priv->gobj_top_side, subscriber);
    if(!channel) {
        channel = subscriber;
    }
    if(!json_is_true(gobj_read_user_data(channel, "node_errors_refused"))) {
        const char *username = gobj_read_str_attr(subscriber, "__username__");
        gobj_write_user_data(channel, "node_errors_refused", json_true());
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", refusal,
            "event",        "%s", EV_NODE_ERRORS,
            "permission",   "%s", permission,
            "username",     "%s", username? username : "",
            NULL
        );
    }
    return FALSE;
}

/***************************************************************************
 *  The number of the web client connection a channel of __top_side__
 *  holds now (given by ac_on_open), 0 if none.
 ***************************************************************************/
PRIVATE json_int_t connection_number(hgobj channel)
{
    return json_integer_value(gobj_read_user_data(channel, "cc_connection"));
}

/***************************************************************************
 *  Is `channel` still the connection that asked what `kw` answers? The
 *  first frame of its ievent stack (the client's, once this control
 *  center's own is popped) carries the number stamped by command-agent.
 *  Without the stamp (sent before 7.25.15) there is nothing to tell.
 ***************************************************************************/
PRIVATE BOOL same_connection(hgobj gobj, json_t *kw, hgobj channel)
{
    json_t *jn_client = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, 0);
    if(!json_is_object(jn_client) || !kw_has_key(jn_client, "cc_connection")) {
        return TRUE;
    }
    return kw_get_int(gobj, jn_client, "cc_connection", 0, KW_WILD_NUMBER) ==
        connection_number(channel);
}

/***************************************************************************
 *  Which connection of a web client asks (kw not owned, the request to an
 *  agent): what the agent sends back later, an answer or a stream, reaches
 *  its channel only while it is still that connection.
 ***************************************************************************/
PRIVATE void stamp_client_connection(hgobj gobj, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj client_channel = channel_of_side(priv->gobj_top_side, src);
    if(!client_channel) {
        return;     // not a web client: a local service, found by its name
    }
    json_t *jn_client = json_array_get(
        kw_get_list(gobj, kw, "__md_iev__`ievent_gate_stack", 0, 0), 0
    );
    if(json_is_object(jn_client)) {
        json_object_set_new(jn_client, "cc_connection",
            json_integer(connection_number(client_channel)));
    }
}

/***************************************************************************
 *  The private key of the operator assertions (operator_assertion_key), a
 *  JWK of EC P-256 that can sign: or none, said, and none is sent.
 ***************************************************************************/
PRIVATE int load_assertion_key(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *path = gobj_read_str_attr(gobj, "operator_assertion_key");
    if(empty_string(path)) {
        return 0;
    }

    /*
     *  The token libjwt makes is freed with gbmem (add_operator_assertion()):
     *  so libjwt must allocate with it, which C_AUTHZ sets (jwt_set_alloc)
     */
    jwt_malloc_t jwt_malloc_fn = NULL;
    jwt_free_t jwt_free_fn = NULL;
    jwt_get_alloc(&jwt_malloc_fn, &jwt_free_fn);
    if(!jwt_malloc_fn || !jwt_free_fn) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "No C_AUTHZ has set libjwt's allocators: no operator assertion is sent",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }

    jwk_set_t *jwk_set = jwks_create_fromfile(path);
    const jwk_item_t *key = NULL;
    const char *error = NULL;
    if(!jwk_set) {
        error = "cannot read it";
    } else if(jwks_error(jwk_set)) {
        error = jwks_error_msg(jwk_set);
    } else if(jwks_item_count(jwk_set) != 1) {
        error = "it must hold one key";
    } else {
        key = jwks_item_get(jwk_set, 0);
        if(!key || jwks_item_error(key)) {
            error = key? jwks_item_error_msg(key) : "no key";
        } else if(!jwks_item_is_private(key)) {
            error = "it is not a private key";
        } else {
            jwt_builder_t *builder = jwt_builder_new();
            if(!builder || jwt_builder_setkey(builder, JWT_ALG_ES256, key) != 0) {
                error = "it is not a key of EC P-256 (ES256)";
            }
            if(builder) {
                jwt_builder_free(builder);
            }
        }
    }

    if(error) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "The key of the operator assertions is not usable: none is sent",
            "path",         "%s", path,
            "error",        "%s", error? error : "",
            NULL
        );
        if(jwk_set) {
            jwks_free(jwk_set);
        }
        return -1;
    }

    priv->assertion_key_set = jwk_set;
    priv->assertion_key = key;
    return 0;
}

/***************************************************************************
 *  Add to `kw_agent` (a kw of THIS request, not shared) the operator
 *  assertion of `username` for the agent of `agent_channel`, when there is
 *  a key, the agent takes it, and there is a user. Otherwise nothing:
 *  the agent runs the request as its service principal (or, if it does not
 *  verify, as `__username__` says).
 ***************************************************************************/
PRIVATE int add_operator_assertion(
    hgobj gobj,
    json_t *kw_agent,
    const char *username,
    hgobj agent_channel
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->assertion_key) {
        return 0;
    }
    json_t *jn_agent_card = gobj_read_json_attr(agent_channel, "identity_card");
    if(!json_is_true(json_object_get(jn_agent_card, "knows_operator_assertion"))) {
        return 0;
    }
    const char *node = card_str(jn_agent_card, "id");
    if(empty_string(node) || empty_string(username)) {
        return 0;
    }

    jwt_builder_t *builder = jwt_builder_new();
    if(!builder || jwt_builder_setkey(builder, JWT_ALG_ES256, priv->assertion_key) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot build an operator assertion",
            "error",        "%s", builder? jwt_builder_error_msg(builder) : "jwt_builder_new() FAILED",
            NULL
        );
        if(builder) {
            jwt_builder_free(builder);
        }
        return -1;
    }

    jwt_builder_enable_iat(builder, 0);     // set below, with the exp it goes with
    time_t now = time(NULL);
    jwt_value_t jval;
    jwt_set_SET_STR(&jval, "iss", gobj_read_str_attr(gobj, "operator_assertion_issuer"));
    jwt_builder_claim_set(builder, &jval);
    jwt_set_SET_STR(&jval, "sub", username);
    jwt_builder_claim_set(builder, &jval);
    jwt_set_SET_STR(&jval, "aud", node);
    jwt_builder_claim_set(builder, &jval);
    jwt_set_SET_INT(&jval, "iat", (jwt_long_t)now);
    jwt_builder_claim_set(builder, &jval);
    jwt_set_SET_INT(&jval, "exp",
        (jwt_long_t)(now + gobj_read_integer_attr(gobj, "operator_assertion_lifetime")));
    jwt_builder_claim_set(builder, &jval);

    char *token = jwt_builder_generate(builder);
    if(!token) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot sign an operator assertion",
            "error",        "%s", jwt_builder_error_msg(builder),
            "username",     "%s", username,
            "node",         "%s", node,
            NULL
        );
        jwt_builder_free(builder);
        return -1;
    }
    jwt_builder_free(builder);

    json_object_set_new(kw_agent, "__operator_assertion__", json_string(token));
    GBMEM_FREE(token)  // libjwt allocates with gbmem (C_AUTHZ's jwt_set_alloc)
    return 0;
}

/***************************************************************************
 *  The kw of a request for an agent (kw not owned; return is yours): a
 *  copy, with the operator assertion of who asks (add_operator_assertion()),
 *  when there is one to give. Always a copy: the agent's gate changes the kw
 *  it is given and serializes its gbuffer away (C_IEVENT_SRV's
 *  mt_command()), so the request itself would lose the gbuffer before its
 *  owner released it -- up to 7.30.17 one reference was never released
 *  without an operator_assertion_key.
 ***************************************************************************/
PRIVATE json_t *kw_to_agent(hgobj gobj, json_t *kw, hgobj src, hgobj agent_channel)
{
    json_t *kw_agent = kw_duplicate(gobj, kw);    // a kw copy: its gbuffer goes with a reference
    add_operator_assertion(gobj, kw_agent, username_of(gobj, kw, src), agent_channel);
    return kw_agent;
}

/***************************************************************************
 *  Does the client of a request (kw not owned) say it takes `event`, in
 *  its `__relays__` (a list naming it)?
 ***************************************************************************/
PRIVATE BOOL client_relays(json_t *kw, gobj_event_t event)
{
    json_t *jn_relays = json_object_get(kw, "__relays__");
    size_t idx; json_t *jn_relay;
    json_array_foreach(jn_relays, idx, jn_relay) {
        if(json_is_string(jn_relay) && strcmp(json_string_value(jn_relay), event)==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A request that came in by one of this yuno's own ievent links (a
 *  C_IEVENT_CLI service, its agent's `agent_client`) goes to the agent of
 *  `agent_srv`: the agent's channel remembers that link, the only one whose
 *  name it may route an answer back to (requester_of_route()). Forgotten
 *  when the agent's channel closes.
 ***************************************************************************/
PRIVATE void record_link_request(hgobj gobj, hgobj src, hgobj agent_srv)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!src || !gobj_is_service(src) || !gobj_typeof_gclass(src, C_IEVENT_CLI)) {
        return;
    }
    hgobj agent_channel = channel_of_side(priv->gobj_input_side, agent_srv);
    if(!agent_channel) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "agent not under __input_side__, the link's answers will be dropped",
            "link",         "%s", gobj_name(src),
            NULL
        );
        return;
    }
    json_t *links = gobj_read_user_data(agent_channel, "link_requesters");
    if(!json_is_object(links)) {
        links = json_object();
        gobj_write_user_data(agent_channel, "link_requesters", links);
    }
    json_object_set_new(links, gobj_name(src), json_true());
}

/***************************************************************************
 *  A web client sends a command to the agent of `agent_srv`: the agent's
 *  channel remembers that client (the name of its channel of __top_side__
 *  and its connection), the only clients the answers of the agent's own
 *  requests (read-file, edit-config...) are relayed to
 *  (client_asked_agent()). One entry per channel of a client, the last
 *  connection that asked; forgotten when the agent's channel closes.
 ***************************************************************************/
PRIVATE void record_client_request(hgobj gobj, hgobj src, hgobj agent_srv)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj client_channel = channel_of_side(priv->gobj_top_side, src);
    if(!client_channel) {
        return;     // not a web client: a link (record_link_request()) or a local service
    }
    hgobj agent_channel = channel_of_side(priv->gobj_input_side, agent_srv);
    if(!agent_channel) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "agent not under __input_side__, the answers of its requests will be dropped",
            "client",       "%s", gobj_short_name(client_channel),
            NULL
        );
        return;
    }
    json_t *clients = gobj_read_user_data(agent_channel, "client_requests");
    if(!json_is_object(clients)) {
        clients = json_object();
        gobj_write_user_data(agent_channel, "client_requests", clients);
    }
    json_object_set_new(clients, gobj_name(client_channel),
        json_integer(connection_number(client_channel)));
}

/***************************************************************************
 *  A web client asks the agent of `agent_srv` for a stream (kw not
 *  owned): an `open-console` or a `watch-yuno-stats` in `cmd2agent`, its
 *  first word, read as the agent's command parser reads it. The agent's
 *  channel remembers it BEFORE the agent answers: the console's name
 *  (`console_requests`: name -> {client channel: connection}; the line's
 *  `name=` has the last word over the kw's, as for the parser) or the
 *  watch (`watch_requests`: client channel -> {connection, and the
 *  `monitor_node` the client wrote in its __md_iev__, if it wrote one}).
 *  What the agent streams is relayed only for these (client_asked_agent()):
 *  any agent a client sent a command to could otherwise send output and a
 *  close for another agent's console, or plant a mirror whose close
 *  dropped the client (up to 7.30.26).
 *  A console request lives while it can be used: the agent refusing the
 *  open (ac_command_yuno_answer()), the console's close
 *  (ac_tty_mirror_close()), the client leaving and the agent's channel
 *  closing (ac_on_close()) forget it. The client's frame of the stack is
 *  stamped with the name (`cc_console`), for the agent's answer to say
 *  which request it refuses. A name longer than NAME_MAX (no agent opens
 *  one: a gobj name) and a request past MAX_CONSOLE_REQUESTS of the
 *  client on that agent are refused here: the reason is returned, and
 *  nothing is sent. Up to 7.30.26 every name was kept until the agent's
 *  channel closed, refused ones too, with no bound.
 ***************************************************************************/
PRIVATE const char *record_stream_request(
    hgobj gobj,
    hgobj src,
    hgobj agent_srv,
    const char *cmd2agent,
    json_t *kw
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_client = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);
    if(json_is_object(jn_client)) {
        json_object_del(jn_client, "cc_console");   // only this control center writes it
    }

    hgobj client_channel = channel_of_side(priv->gobj_top_side, src);
    hgobj agent_channel = channel_of_side(priv->gobj_input_side, agent_srv);
    if(!client_channel || !agent_channel) {
        return NULL;    // not a web client; an agent not under __input_side__ is logged by record_client_request()
    }

    char *line = gbmem_strdup(cmd2agent);
    if(!line) {
        return NULL;    // Error already logged
    }
    char *parameters = line;
    char *command = get_parameter(line, &parameters);
    const char *client = gobj_name(client_channel);
    json_int_t connection = connection_number(client_channel);
    const char *refusal = NULL;

    if(command && strcasecmp(command, "open-console")==0) {
        const char *name = json_string_value(json_object_get(kw, "name"));
        char *key;
        char *value;
        while((value = get_key_value_parameter(parameters, &key, &parameters))) {
            if(key && strcasecmp(key, "name")==0) {
                name = value;
            }
        }
        if(!name) {
            name = "";
        }
        json_t *consoles = gobj_read_user_data(agent_channel, "console_requests");
        if(!json_is_object(consoles)) {
            consoles = json_object();
            gobj_write_user_data(agent_channel, "console_requests", consoles);
        }
        json_t *clients = json_object_get(consoles, name);
        if(strlen(name) > NAME_MAX) {
            refusal = "console name too long";
        } else if(!json_object_get(clients, client) &&
                console_requests_of(consoles, client) >= MAX_CONSOLE_REQUESTS) {
            refusal = "too many consoles asked of that agent and not closed";
        } else {
            if(!json_is_object(clients)) {
                clients = json_object();
                json_object_set_new(consoles, name, clients);
            }
            json_object_set_new(clients, client, json_integer(connection));
            if(json_is_object(jn_client)) {
                json_object_set_new(jn_client, "cc_console", json_string(name));
            }
        }

    } else if(command && strcasecmp(command, "watch-yuno-stats")==0) {
        json_t *watches = gobj_read_user_data(agent_channel, "watch_requests");
        if(!json_is_object(watches)) {
            watches = json_object();
            gobj_write_user_data(agent_channel, "watch_requests", watches);
        }
        json_t *jn_watch = json_pack("{s:I}", "connection", connection);
        json_t *jn_node = json_object_get(json_object_get(kw, "__md_iev__"), "monitor_node");
        if(json_is_string(jn_node)) {
            json_object_set_new(jn_watch, "monitor_node", json_string(json_string_value(jn_node)));
        }
        json_object_set_new(watches, client, jn_watch);
    }

    GBMEM_FREE(line)
    return refusal;
}

/***************************************************************************
 *  How many consoles `client` asked of an agent (its `console_requests`)
 ***************************************************************************/
PRIVATE size_t console_requests_of(json_t *consoles, const char *client)
{
    size_t n = 0;
    const char *name; json_t *clients;
    json_object_foreach(consoles, name, clients) {
        if(json_object_get(clients, client)) {
            n++;
        }
    }
    return n;
}

/***************************************************************************
 *  The open-console of the console `name` that `client` asked the agent of
 *  `agent_channel` will open nothing (`connection`: of that connection
 *  only; 0, of any): forgotten.
 ***************************************************************************/
PRIVATE void forget_console_request(
    hgobj agent_channel,
    const char *name,
    const char *client,
    json_int_t connection
)
{
    json_t *consoles = gobj_read_user_data(agent_channel, "console_requests");
    json_t *clients = json_object_get(consoles, name);
    json_t *jn_connection = json_object_get(clients, client);
    if(!jn_connection) {
        return;
    }
    if(connection && json_integer_value(jn_connection) != connection) {
        return;     // asked again by a later connection of that channel
    }
    json_object_del(clients, client);
    if(json_object_size(clients) == 0) {
        json_object_del(consoles, name);
    }
}

/***************************************************************************
 *  The request in `kw` (not owned; a request of `client`, or the agent's
 *  answer to it, the CC's hop popped) opens no console: the open-console
 *  its stamp names (`cc_console`, `cc_connection`) is forgotten.
 ***************************************************************************/
PRIVATE void forget_stamped_console_request(hgobj gobj, json_t *kw, hgobj agent_channel, hgobj client)
{
    if(!agent_channel || !client) {
        return;     // not a web client
    }
    json_t *jn_client = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);
    const char *name = json_string_value(json_object_get(jn_client, "cc_console"));
    json_t *jn_stamp = json_object_get(jn_client, "cc_connection");
    if(!name || !json_is_integer(jn_stamp) || json_integer_value(jn_stamp) == 0) {
        return;     // no open-console of a web client
    }
    forget_console_request(agent_channel, name, gobj_name(client), json_integer_value(jn_stamp));
}

/***************************************************************************
 *  A web client leaves: what it asked of the agents (their channels'
 *  `console_requests` and `watch_requests`) is forgotten. Nothing of it
 *  could be used again: what comes for it is checked against the
 *  connection, and the next connection of the channel asks again.
 ***************************************************************************/
PRIVATE void forget_client_stream_requests(hgobj gobj, hgobj client_channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_input_side) {
        return;     // no agents' side: nothing was asked of an agent
    }
    const char *client = gobj_name(client_channel);
    for(hgobj agent_channel = gobj_first_child(priv->gobj_input_side);
            agent_channel;
            agent_channel = gobj_next_child(agent_channel)) {
        json_t *consoles = gobj_read_user_data(agent_channel, "console_requests");
        const char *name; json_t *clients; void *tmp;
        json_object_foreach_safe(consoles, tmp, name, clients) {
            json_object_del(clients, client);
            if(json_object_size(clients) == 0) {
                json_object_del(consoles, name);
            }
        }
        json_t *watches = gobj_read_user_data(agent_channel, "watch_requests");
        if(json_is_object(watches)) {
            json_object_del(watches, client);
        }
    }
}

/***************************************************************************
 *  May an answer of an agent (kw not owned, the CC's hop popped) go to
 *  `requester`? The answer of a command or of a stats sent by
 *  command-agent / stats-agent, and of the agent's own requests
 *  (read-file, edit-config...). A link: requester_of_route() checked that it
 *  asked this agent, and it gets no stream. A web client: only if it asked
 *  THIS agent in the connection it holds now (record_client_request()), and
 *  the answer carries that connection (the stamp of command-agent). The
 *  agent writes the route of its answers: up to 7.30.26 an agent could send them to any
 *  web client of the control center by its channel's name, with no stamp
 *  or with the stamp of another client. Dropped with a WARNING that names
 *  the agent, one per window (drops_warning_window), the rest counted.
 *  The same for what the agent sends of a console (EV_TTY_*, asked by an
 *  open-console) and of a watch (EV_YUNO_STATS, asked by a
 *  watch-yuno-stats): up to 7.30.26 relayed to any web client. And a
 *  stream only for what the client asked THAT agent (stream_not_asked()).
 *  A client that is gone (its channel closed: no connection) is not asked
 *  here: relay_to_requester() drops the answer as "requester gone", an
 *  INFO, and an honest agent is not counted with the forgers.
 ***************************************************************************/
PRIVATE BOOL client_asked_agent(hgobj gobj, gobj_event_t event, json_t *kw, hgobj requester)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj agent_channel = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    json_int_t connection = connection_number(requester);
    json_t *jn_client = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, 0);
    json_t *jn_stamp = json_is_object(jn_client)? json_object_get(jn_client, "cc_connection") : NULL;
    const char *stream_detail = NULL;

    if(gobj_typeof_gclass(requester, C_IEVENT_CLI)) {
        /*
         *  A link (requester_of_route() checked it asked this agent) gets
         *  the answers of its requests, never a stream: its peer, the
         *  agent of this node, takes no console's events nor readings from
         *  a yuno. Up to 7.30.26 any agent the link had asked something
         *  could send it any.
         */
        if(event != EV_TTY_OPEN && event != EV_TTY_DATA && event != EV_TTY_CLOSE &&
                event != EV_YUNO_STATS) {
            return TRUE;
        }
        stream_detail = "a stream for a link of this control center: none is relayed to a link";
    } else {
        if(!requester_listens(requester)) {
            return TRUE;    // nothing reaches it: relay_to_requester() says "requester gone"
        }
        json_t *clients = agent_channel? gobj_read_user_data(agent_channel, "client_requests") : NULL;
        if(connection && json_is_integer(jn_stamp) && json_integer_value(jn_stamp) == connection &&
                json_integer_value(json_object_get(clients, gobj_name(requester))) == connection) {
            stream_detail = stream_not_asked(gobj, event, kw, agent_channel, requester, connection);
            if(!stream_detail) {
                return TRUE;
            }
        }
    }

    priv->unasked++;
    if(drops_window_ended(gobj, priv->t_unasked_log)) {
        hgobj agent_srv = agent_channel? gobj_find_child(agent_channel,
            json_pack("{s:s}", "__gclass_name__", C_IEVENT_SRV)) : NULL;
        json_t *card = agent_srv? gobj_read_json_attr(agent_srv, "identity_card") : NULL;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "answer of an agent for a web client that did not ask that agent, dropped",
            "event",        "%s", event,
            "agent",        "%s", card_str(card, "id"),
            "agent_host",   "%s", card_host(card),
            "channel",      "%s", agent_channel? gobj_short_name(agent_channel) : "",
            "client",       "%s", gobj_short_name(requester),
            "detail",       "%s", stream_detail? stream_detail :
                                  !json_is_integer(jn_stamp)? "no connection stamp" :
                                  json_integer_value(jn_stamp) != connection?
                                      "the stamp of another connection" :
                                      "the client did not ask that agent",
            "dropped",      "%lu", (unsigned long)priv->unasked,
            NULL
        );
        priv->unasked = 0;
        priv->t_unasked_log = start_msectimer(0);
    }
    arm_drops_timer(gobj);
    return FALSE;
}

/***************************************************************************
 *  A stream of an agent (kw not owned) for a client that asked that
 *  agent something: is it one the client asked THAT agent for? NULL when
 *  it is, else why not (the detail of the WARNING).
 *  - EV_TTY_OPEN: an open-console of that name, by that connection
 *    (record_stream_request());
 *  - EV_TTY_DATA, EV_TTY_CLOSE: a console of that name that this agent's
 *    channel opened for that connection (its mirror, ac_tty_mirror_open());
 *  - EV_YUNO_STATS: a watch-yuno-stats, by that connection.
 *  Up to 7.30.26 any agent the client had sent a command to could send
 *  output and a close of another agent's console (a console is named by
 *  the client, not by the node), and plant a mirror of a console nobody
 *  opened, whose close dropped the client.
 ***************************************************************************/
PRIVATE const char *stream_not_asked(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    hgobj agent_channel,
    hgobj requester,
    json_int_t connection
)
{
    const char *client = gobj_name(requester);

    if(event == EV_TTY_OPEN) {
        json_t *consoles = gobj_read_user_data(agent_channel, "console_requests");
        json_t *clients = json_object_get(consoles, kw_get_str(gobj, kw, "data`name", "", 0));
        if(json_integer_value(json_object_get(clients, client)) != connection) {
            return "the client did not ask that agent to open that console";
        }
    } else if(event == EV_TTY_DATA || event == EV_TTY_CLOSE) {
        json_t *mirrors = gobj_read_user_data(agent_channel, "tty_mirrors");
        json_t *mirror = json_object_get(mirrors, kw_get_str(gobj, kw, "data`name", "", 0));
        const char *mirror_client = json_string_value(json_object_get(mirror, "dst_service"));
        if(!mirror_client || strcmp(mirror_client, client)!=0 ||
                json_integer_value(json_object_get(mirror, "connection")) != connection) {
            return "no console of that name opened through that agent for the client";
        }
    } else if(event == EV_YUNO_STATS) {
        json_t *watches = gobj_read_user_data(agent_channel, "watch_requests");
        json_t *jn_watch = json_object_get(watches, client);
        if(json_integer_value(json_object_get(jn_watch, "connection")) != connection) {
            return "the client did not ask that agent for a watch";
        }
    }
    return NULL;
}

/***************************************************************************
 *  Who gets what an agent sends back along the route of a request (kw not
 *  owned): pops this control center's hop off the stack, whose
 *  `dst_service` is who asked -- the channel of __top_side__ of a web
 *  client, or, for a request that came in by one of this yuno's own
 *  ievent links (its agent's `agent_client`: a C_IEVENT_CLI dispatches a
 *  command as its own src), that C_IEVENT_CLI service -- and only if a
 *  request of that link went to the agent this comes from
 *  (record_link_request()). Its name is copied in `dst_service` (the
 *  popped frame is freed here). Nothing else is a requester: the hops
 *  below were written by the client, and a name the agent echoed that
 *  names another local service, or a link that never asked it, is not
 *  believed.
 *  NULL when there is nobody; NULL and `reconnected` when the channel is
 *  held by another connection now: its name was taken by the next client.
 *  A closed channel is returned, to be found not listening.
 ***************************************************************************/
PRIVATE hgobj requester_of_route(
    hgobj gobj,
    json_t *kw,
    char *dst_service,
    size_t dst_service_size,
    BOOL *reconnected
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *reconnected = FALSE;
    json_t *jn_ievent_id = msg_iev_pop_stack(gobj, kw, IEVENT_STACK_ID);
    snprintf(dst_service, dst_service_size, "%s",
        kw_get_str(gobj, jn_ievent_id, "dst_service", "", 0));
    JSON_DECREF(jn_ievent_id);

    hgobj gobj_requester = gobj_child_by_name(priv->gobj_top_side, dst_service);
    if(gobj_requester) {
        if(!same_connection(gobj, kw, gobj_requester) &&
                connection_number(gobj_requester) != 0) {
            *reconnected = TRUE;
            return NULL;
        }
        return gobj_requester;
    }

    hgobj gobj_link = gobj_find_service(dst_service, FALSE);
    if(!gobj_link || !gobj_typeof_gclass(gobj_link, C_IEVENT_CLI)) {
        return NULL;
    }
    hgobj agent_channel = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    json_t *links = agent_channel? gobj_read_user_data(agent_channel, "link_requesters") : NULL;
    if(!json_is_true(json_object_get(links, dst_service))) {
        return NULL;
    }
    return gobj_link;
}

/***************************************************************************
 *  The requester of an answer (kw not owned), as requester_of_route()
 *  finds it; NULL, logged, when there is none, or when its channel is
 *  held by another connection now. The agent writes the route of what it
 *  sends, and sends as many as it likes: each of the two is said by the
 *  one that opens a window (drops_warning_window), the others counted. Up
 *  to 7.33.0, one WARNING per frame.
 ***************************************************************************/
PRIVATE hgobj requester_of_answer(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    char *dst_service,
    size_t dst_service_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL reconnected;
    hgobj gobj_requester = requester_of_route(
        gobj, kw, dst_service, dst_service_size, &reconnected
    );
    if(reconnected) {
        priv->rerouted++;
        if(drops_window_ended(gobj, priv->t_rerouted_log)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "answer for a web client that is gone, dropped: its channel holds another connection now",
                "service",      "%s", dst_service,
                "event",        "%s", event,
                "dropped",      "%lu", (unsigned long)priv->rerouted,
                NULL
            );
            priv->rerouted = 0;
            priv->t_rerouted_log = start_msectimer(0);
        }
        arm_drops_timer(gobj);
        return NULL;
    }
    if(!gobj_requester) {
        priv->unrouted++;
        if(drops_window_ended(gobj, priv->t_unrouted_log)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "answer of an agent for no requester of this control center, dropped",
                "service",      "%s", dst_service,
                "event",        "%s", event,
                "dropped",      "%lu", (unsigned long)priv->unrouted,
                NULL
            );
            priv->unrouted = 0;
            priv->t_unrouted_log = start_msectimer(0);
        }
        arm_drops_timer(gobj);
    }
    return gobj_requester;
}

/***************************************************************************
 *  What an agent sends back (an answer, a stream) is public for the
 *  agents' sake, so a web client can send it too: it would be relayed by
 *  the routing IT wrote, to another client. Taken only from __input_side__.
 *  An authenticated client can send them as fast as it likes: the one that
 *  opens a window (drops_warning_window) is said, with the ones counted since, the others counted.
 ***************************************************************************/
PRIVATE BOOL is_from_agent_side(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_input_side) {
        priv->rxMsgs++;
        return TRUE;
    }
    priv->injected++;
    if(drops_window_ended(gobj, priv->t_injected_log)) {
        hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "event of an agent not from the agents' side, dropped",
            "event",        "%s", event,
            "src",          "%s", gobj_short_name(src),
            "channel",      "%s", channel_gobj? gobj_short_name(channel_gobj) : "",
            "dropped",      "%lu", (unsigned long)priv->injected,
            NULL
        );
        priv->injected = 0;
        priv->t_injected_log = start_msectimer(0);
    }
    arm_drops_timer(gobj);
    return FALSE;
}

/***************************************************************************
 *  What waits for a web client (`channel`, of __top_side__) is bounded, in
 *  messages and in bytes: one that does not take what the agents send it (a
 *  console's output, the answers of an agent) or what this control center
 *  publishes is dropped, ONE WARNING. Up to 7.30.26 its queue grew with all
 *  of it, in this yuno; and a bound in messages alone let a client hold
 *  sixteen answers of 24 MB (C_TCP's cur_tx_bytes: what it holds to send).
 *  Return TRUE if nothing must be sent to it.
 ***************************************************************************/
PRIVATE BOOL client_takes_no_more(hgobj gobj, gobj_event_t event, hgobj channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_is_true(gobj_read_user_data(channel, "cc_dropping"))) {
        return TRUE;        // dropped already, said once
    }
    if(gobj_parent(channel) != priv->gobj_top_side) {
        return FALSE;
    }

    json_int_t max_tx_queue = gobj_read_integer_attr(gobj, "client_max_tx_queue");
    json_int_t max_tx_bytes = gobj_read_integer_attr(gobj, "client_max_tx_bytes");
    json_int_t tx_queue = (max_tx_queue > 0 && gobj_has_bottom_attr(channel, "cur_tx_queue"))?
        gobj_read_integer_attr(channel, "cur_tx_queue") : 0;
    json_int_t tx_bytes = (max_tx_bytes > 0 && gobj_has_bottom_attr(channel, "cur_tx_bytes"))?
        gobj_read_integer_attr(channel, "cur_tx_bytes") : 0;
    if((max_tx_queue <= 0 || tx_queue < max_tx_queue) &&
            (max_tx_bytes <= 0 || tx_bytes < max_tx_bytes)) {
        return FALSE;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "web client that does not take what is relayed to it, dropped",
        "client",       "%s", gobj_short_name(channel),
        "peername",     "%s", gobj_read_str_attr(channel, "peername"),
        "event",        "%s", event,
        "tx_queue",     "%ld", (long)tx_queue,
        "client_max_tx_queue", "%ld", (long)max_tx_queue,
        "tx_bytes",     "%ld", (long)tx_bytes,
        "client_max_tx_bytes", "%ld", (long)max_tx_bytes,
        NULL
    );
    gobj_write_user_data(channel, "cc_dropping", json_true());
    gobj_send_event(channel, EV_DROP, 0, gobj);
    return TRUE;
}

/***************************************************************************
 *  Send `event` (kw owned) back to its requester, if it is listening
 ***************************************************************************/
PRIVATE int relay_to_requester(hgobj gobj, gobj_event_t event, json_t *kw, hgobj requester)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!requester_is_listening(gobj, requester, event) || client_takes_no_more(gobj, event, requester)) {
        KW_DECREF(kw);
        return 0;
    }

    hgobj agent_channel = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    KW_INCREF(kw);
    json_t *kw_redirect = msg_iev_set_back_metadata(gobj, kw, kw, TRUE);
    stamp_answering_agent(gobj, kw_redirect, agent_channel);

    json_t *iev = iev_create(
        gobj,
        event,
        kw_redirect    // owned
    );

    priv->txMsgs++;
    return gobj_send_event(
        requester,
        EV_SEND_IEV,
        iev,
        gobj
    );
}

/***************************************************************************
 *  Which node gave what is relayed (kw not owned, its __md_iev__ already
 *  the requester's copy): `cc_answered_by`, {id, host}, the node uuid and
 *  the host of the identity card of the session of `agent_channel`, as
 *  list-agents says them. Written here over whatever the agent wrote there:
 *  an agent echoes the route and the stamps of a request, so only this
 *  control center can say which agent answered. A client that asked
 *  several nodes takes an answer as the one of the node it asked only when
 *  this says so. Up to 7.32.13 nothing said it, and a node that answered
 *  in the route of the request of another node was taken for it.
 *  Every frame relayed gets one: an answer with none is this control
 *  center's own, so a channel with no card (never, in session) gets a
 *  stamp of no node (`id` ""), never none.
 ***************************************************************************/
PRIVATE void stamp_answering_agent(hgobj gobj, json_t *kw, hgobj agent_channel)
{
    json_t *jn_md = json_object_get(kw, "__md_iev__");
    if(!json_is_object(jn_md)) {
        jn_md = json_object();
        json_object_set_new(kw, "__md_iev__", jn_md);
    }
    json_t *card = NULL;
    for(hgobj child = agent_channel? gobj_first_child(agent_channel) : 0;
            child;
            child = gobj_next_child(child)) {
        if(gobj_typeof_gclass(child, C_IEVENT_SRV)) {
            card = gobj_read_json_attr(child, "identity_card");
            break;
        }
    }
    if(!json_is_object(card)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "what an agent sends back has no card in its channel: stamped as of no node",
            "channel",      "%s", agent_channel? gobj_short_name(agent_channel) : "",
            NULL
        );
    }
    json_object_set_new(jn_md, "cc_answered_by", json_pack("{s:s, s:s}",
        "id", card_str(card, "id"),
        "host", card_host(card)
    ));
}

/***************************************************************************
 *  The `data` of the dispatch answer of a request sent to the agent of
 *  `agent_srv` (its C_IEVENT_SRV in session), yours: {agent_id, id, host},
 *  the agent_id as the client gave it, and the node uuid and the host of
 *  that session's identity card, as `cc_answered_by` says them in the
 *  answers of the request. A client learns from it which node the name it
 *  sends reaches, as find_agent_channel() decided it (the lines of
 *  list-agents carry what the agents write: no name can be learned there).
 *  The dispatch answer goes back before anything the agent sends, and it
 *  carries no `cc_answered_by`: an answer of an agent that looks like it
 *  carries one.
 ***************************************************************************/
PRIVATE json_t *sent_to_node(hgobj gobj, const char *agent_id, hgobj agent_srv)
{
    json_t *card = agent_srv? gobj_read_json_attr(agent_srv, "identity_card") : NULL;
    if(!json_is_object(card)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "the session a request was sent to has no card: its dispatch names no node",
            "agent_id",     "%s", agent_id? agent_id : "",
            NULL
        );
    }
    return json_pack("{s:s, s:s, s:s}",
        "agent_id", agent_id? agent_id : "",
        "id", card_str(card, "id"),
        "host", card_host(card)
    );
}

/***************************************************************************
 *  A frame of a stream (a PTY, a watch) for a web client that is gone.
 *  Expected -- the agent learns it only when the stream ends -- and many:
 *  counted, and said once a window (drops_warning_window), not once per frame.
 ***************************************************************************/
PRIVATE void count_dropped_stream(
    hgobj gobj,
    gobj_event_t event,
    const char *dst_service,
    BOOL reconnected,
    uint64_t *dropped,
    uint64_t *t_next_log
)
{
    (*dropped)++;
    if(drops_window_ended(gobj, *t_next_log)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", event == EV_YUNO_STATS?
                "yuno stats for a web client that is gone, dropped (the agent's watch expires)" :
                "stream for a web client that is gone, dropped",
            "event",        "%s", event,
            "service",      "%s", dst_service,
            "reconnected",  "%s", reconnected? "its channel holds another connection now" : "",
            "dropped",      "%lu", (unsigned long)*dropped,
            NULL
        );
        *dropped = 0;
        *t_next_log = start_msectimer(0);
    }
    arm_drops_timer(gobj);
}

/***************************************************************************
 *  The rate tick (re)starts: a periodic timer of `timeout` ms, the rates
 *  measured from now. A deliberate timer: the rates are SAMPLED each
 *  period over the exact interval, not computed by whoever reads them (two
 *  readers would share one window), and the maxima catch a burst nobody
 *  read. It re-issues no query: it is not polling.
 *
 *  A C_TIMER0 (io_uring, a real period), not a C_TIMER: a C_TIMER checks
 *  its deadline on the yuno's periodic grain (1000 ms) and re-arms from
 *  when it was served, so a tick of 1000 came every 1 or 2 s, and a burst
 *  of 1 s in a tick of 2 s was halved in the maxima (up to 7.25.21).
 ***************************************************************************/
PRIVATE void start_rates_tick(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_rates = start_msectimer(0);
    priv->last_txMsgs = priv->txMsgs;
    priv->last_rxMsgs = priv->rxMsgs;
    if(!gobj_is_running(priv->rates_timer)) {
        gobj_start(priv->rates_timer);
    }
    set_timeout_periodic0(priv->rates_timer, priv->timeout);
}

/***************************************************************************
 *  A rate tick: messages by second since the previous one, over the exact
 *  milliseconds between them, and the maxima written into their attrs
 *  when passed.
 ***************************************************************************/
PRIVATE void update_rates(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint64_t now = start_msectimer(0);
    uint64_t elapsed = priv->t_rates? now - priv->t_rates : 0;
    if(elapsed > 0) {
        priv->txMsgsec = (json_int_t)((uint64_t)(priv->txMsgs - priv->last_txMsgs)*1000/elapsed);
        priv->rxMsgsec = (json_int_t)((uint64_t)(priv->rxMsgs - priv->last_rxMsgs)*1000/elapsed);
    }
    priv->t_rates = now;
    priv->last_txMsgs = priv->txMsgs;
    priv->last_rxMsgs = priv->rxMsgs;

    if(priv->txMsgsec > gobj_read_integer_attr(gobj, "maxtxMsgsec")) {
        gobj_write_integer_attr(gobj, "maxtxMsgsec", priv->txMsgsec);
    }
    if(priv->rxMsgsec > gobj_read_integer_attr(gobj, "maxrxMsgsec")) {
        gobj_write_integer_attr(gobj, "maxrxMsgsec", priv->rxMsgsec);
    }
}

/***************************************************************************
 *  The capped warnings: what each counted since it last spoke, and when its
 *  window started.
 ***************************************************************************/
typedef struct {
    uint64_t *count;
    uint64_t *t_window;
    const char *msgset;
    const char *msg;
} drop_cap_t;

#define DROP_CAPS 7

PRIVATE void drop_caps(PRIVATE_DATA *priv, drop_cap_t caps[DROP_CAPS])
{
    caps[0] = (drop_cap_t){&priv->stats_dropped, &priv->t_stats_dropped_log, MSGSET_INFO,
        "yuno stats for a web client that is gone, dropped (the agent's watch expires)"};
    caps[1] = (drop_cap_t){&priv->tty_dropped, &priv->t_tty_dropped_log, MSGSET_INFO,
        "stream for a web client that is gone, dropped"};
    caps[2] = (drop_cap_t){&priv->tty_unrouted, &priv->t_tty_unrouted_log, MSGSET_PROTOCOL,
        "PTY output of an agent for no requester of this control center, dropped"};
    caps[3] = (drop_cap_t){&priv->injected, &priv->t_injected_log, MSGSET_PROTOCOL,
        "event of an agent not from the agents' side, dropped"};
    caps[4] = (drop_cap_t){&priv->unasked, &priv->t_unasked_log, MSGSET_PROTOCOL,
        "answer of an agent for a web client that did not ask that agent, dropped"};
    caps[5] = (drop_cap_t){&priv->unrouted, &priv->t_unrouted_log, MSGSET_PROTOCOL,
        "answer of an agent for no requester of this control center, dropped"};
    caps[6] = (drop_cap_t){&priv->rerouted, &priv->t_rerouted_log, MSGSET_APP,
        "answer for a web client that is gone, dropped: its channel holds another connection now"};
}

/***************************************************************************
 *  A capped warning says what it counted when it speaks NEXT, and there may
 *  be no next one: what is still counted is said when its window
 *  (drops_warning_window) ends (`only_ended`, the drops timer) or when the
 *  control center stops. Never on a connection's close: a client that
 *  connects, sends one, and leaves, in a loop, would be said once per loop.
 ***************************************************************************/
PRIVATE void say_pending_drops(hgobj gobj, const char *when, BOOL only_ended)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    drop_cap_t caps[DROP_CAPS];
    drop_caps(priv, caps);
    for(int i=0; i<DROP_CAPS; i++) {
        if(*caps[i].count == 0) {
            continue;
        }
        if(only_ended && !drops_window_ended(gobj, *caps[i].t_window)) {
            continue;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", caps[i].msgset,
            "msg",          "%s", caps[i].msg,
            "when",         "%s", when,
            "dropped",      "%lu", (unsigned long)*caps[i].count,
            NULL
        );
        *caps[i].count = 0;
        *caps[i].t_window = start_msectimer(0);
    }
}

/***************************************************************************
 *  Has the window that started at `window_start` (0: none) ended?
 ***************************************************************************/
PRIVATE BOOL drops_window_ended(hgobj gobj, uint64_t window_start)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!window_start) {
        return TRUE;
    }
    return test_msectimer(window_start + (uint64_t)priv->drops_warning_window);
}

/***************************************************************************
 *  A drops_warning_window under 1 ms would say every drop: refused, the
 *  default put back. Returns 0 if it was good, -1 (logged) if not.
 ***************************************************************************/
PRIVATE int check_drops_warning_window(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->drops_warning_window >= 1) {
        return 0;
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "drops_warning_window must be 1 ms or more, 60000 put back",
        "drops_warning_window", "%lld", (long long)priv->drops_warning_window,
        NULL
    );
    gobj_write_integer_attr(gobj, "drops_warning_window", 60000);  // mt_writing() takes it
    return -1;
}

/***************************************************************************
 *  The drops timer fires when the first window with a count ends (a real
 *  time, not a deferral): armed while something is counted and not said,
 *  moved when that end moves, cleared when nothing is counted.
 ***************************************************************************/
PRIVATE void arm_drops_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    drop_cap_t caps[DROP_CAPS];
    drop_caps(priv, caps);
    uint64_t now = start_msectimer(0);
    uint64_t first_end = 0;
    for(int i=0; i<DROP_CAPS; i++) {
        if(*caps[i].count == 0) {
            continue;
        }
        uint64_t end = *caps[i].t_window?
            *caps[i].t_window + (uint64_t)priv->drops_warning_window : now;
        if(end <= now) {
            end = now + 1;
        }
        if(!first_end || end < first_end) {
            first_end = end;
        }
    }
    if(!first_end) {
        if(priv->drops_timer_armed) {
            clear_timeout(priv->drops_timer);
            priv->drops_timer_armed = FALSE;
            gobj_write_bool_attr(gobj, "drops_timer_armed", FALSE);
        }
        return;
    }
    if(priv->drops_timer_armed && priv->drops_timer_end == first_end) {
        return;
    }
    set_timeout(priv->drops_timer, (json_int_t)(first_end - now));
    priv->drops_timer_armed = TRUE;
    priv->drops_timer_end = first_end;
    gobj_write_bool_attr(gobj, "drops_timer_armed", TRUE);
}

/***************************************************************************
 *  Is the alert node_lost of this node on? What set-lost-alert said, else a
 *  node accepted by its key has it and one accepted without key has not
 *  (an agent of before, that nobody manages from here).
 ***************************************************************************/
PRIVATE BOOL node_has_lost_alert(hgobj gobj, json_t *node)
{
    const char *state = kw_get_str(gobj, node, "state", "", 0);
    BOOL accepted = strcmp(state, "accepted")==0;
    if(!accepted && strcmp(state, "accepted_without_key")!=0) {
        return FALSE;
    }
    const char *lost_alert = kw_get_str(gobj, node, "lost_alert", "", 0);
    if(empty_string(lost_alert)) {
        return accepted;
    }
    return strcmp(lost_alert, "on")==0;
}

/***************************************************************************
 *  node uuid -> {key presented ("": none): true}, of the agents in session
 ***************************************************************************/
PRIVATE json_t *presented_keys_by_uuid(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_keys = json_object();
    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, json_pack("{s:s, s:s}",
        "__gclass_name__", C_IEVENT_SRV,
        "__state__", ST_SESSION
    ));
    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        if(agent_is_refused(child)) {
            continue;
        }
        const char *uuid = card_str(gobj_read_json_attr(child, "identity_card"), "id");
        json_t *peer_cert = gobj_read_json_attr(child, "peer_cert");
        json_t *jn_presented = json_object_get(jn_keys, uuid);
        if(!jn_presented) {
            jn_presented = json_object();
            json_object_set_new(jn_keys, uuid, jn_presented);
        }
        json_object_set_new(jn_presented, json_is_object(peer_cert)?
            kw_get_str(gobj, peer_cert, "spki_sha256", "", 0) : "", json_true());
    }
    gobj_free_iter(dl_children);
    return jn_keys;
}

/***************************************************************************
 *  Is a session that gives the uuid of the node and presents `spki` the one
 *  of its agent? The agent of an accepted node presents its key: without
 *  enforce_node_keys, a session with a token gives any uuid in its card, and
 *  it would hide that the node is lost.
 ***************************************************************************/
PRIVATE BOOL session_is_of_node(
    hgobj gobj,
    json_t *node,       // NOT owned
    const char *spki    // NULL or "": no key
)
{
    if(strcmp(kw_get_str(gobj, node, "state", "", 0), "accepted")!=0) {
        return TRUE;
    }
    return strcmp(kw_get_str(gobj, node, "spki_sha256", "", 0), spki? spki : "")==0;
}

/***************************************************************************
 *  The record of the node `node_id` when it is accepted with the key `spki`,
 *  yours, or NULL (no log)
 ***************************************************************************/
PRIVATE json_t *node_accepted_with_key(hgobj gobj, const char *node_id, const char *spki)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(node_id) || empty_string(spki) || !priv->gobj_treedb_controlcenter) {
        return NULL;
    }
    json_t *jn_nodes = gobj_list_nodes(priv->gobj_treedb_controlcenter, "nodes",
        json_pack("{s:s, s:s, s:s}", "id", node_id, "state", "accepted", "spki_sha256", spki), 0, gobj);
    json_t *jn_node = json_incref(json_array_get(jn_nodes, 0));
    JSON_DECREF(jn_nodes)
    return jn_node;
}

/***************************************************************************
 *  A text that a node says, in one line: it goes in an email and to a
 *  terminal. `jn_text` owned, the return is yours
 ***************************************************************************/
PRIVATE json_t *one_line(json_t *jn_text)
{
    char *text = control_chars_to_spaces(gbmem_strdup(json_string_value(jn_text)? json_string_value(jn_text) : ""));
    JSON_DECREF(jn_text)
    jn_text = json_string(text? text : "");
    GBMEM_FREE(text)
    return jn_text;
}

/***************************************************************************
 *  A text of a row of EV_NODE_ALERTS
 ***************************************************************************/
PRIVATE const char *text_of_alert(json_t *jn_alert, const char *key)
{
    const char *text = json_string_value(json_object_get(jn_alert, key));
    return text? text : "";
}

/***************************************************************************
 *  Is the agent of the node in session (session_is_of_node())?
 ***************************************************************************/
PRIVATE BOOL node_is_connected(
    hgobj gobj,
    json_t *node,           // NOT owned
    json_t *jn_presented    // NOT owned: {key: true}, NULL: no session gives its uuid
)
{
    if(!jn_presented) {
        return FALSE;
    }
    if(strcmp(kw_get_str(gobj, node, "state", "", 0), "accepted")!=0) {
        return TRUE;
    }
    return json_object_get(jn_presented, kw_get_str(gobj, node, "spki_sha256", "", 0))? TRUE : FALSE;
}

/***************************************************************************
 *  The agent of the node was here until now: its last_seen is not only the
 *  time of its last open, which a node connected for days has far behind
 ***************************************************************************/
PRIVATE void save_last_seen(
    hgobj gobj,
    json_t *node,   // NOT owned
    json_int_t now
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(now - kw_get_int(gobj, node, "last_seen", 0, KW_WILD_NUMBER) < LAST_SEEN_STEP) {
        return;
    }
    json_t *written = gobj_update_node(
        priv->gobj_treedb_controlcenter,
        "nodes",
        json_pack("{s:s, s:I}",
            "id", kw_get_str(gobj, node, "id", "", KW_REQUIRED),
            "last_seen", now
        ),
        0,
        gobj
    );
    JSON_DECREF(written)    // NULL: Error already logged
}

/***************************************************************************
 *  A pause closes the sessions when the treedb is closed already
 ***************************************************************************/
PRIVATE void save_last_seen_of_connected(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_treedb_controlcenter) {
        return;     // Error already logged
    }
    json_int_t now = (json_int_t)time(NULL);
    json_t *jn_keys = presented_keys_by_uuid(gobj);
    json_t *jn_nodes = gobj_list_nodes(priv->gobj_treedb_controlcenter, "nodes", 0, 0, gobj);
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        const char *node_id = kw_get_str(gobj, jn_node, "id", "", KW_REQUIRED);
        if(json_object_get(jn_keys, node_id)) {
            save_last_seen(gobj, jn_node, now);
        }
    }
    JSON_DECREF(jn_nodes)
    JSON_DECREF(jn_keys)
}

/***************************************************************************
 *  A node without its agent. Whether another agent of it is connected is
 *  looked at when its time ends (say_lost_nodes()). `since`: when its agent
 *  left, 0 when this process did not see it. A node in the list whose agent
 *  leaves again had two sessions, the old one closed late: it left now.
 ***************************************************************************/
PRIVATE void note_lost_node(
    hgobj gobj,
    json_t *node,   // NOT owned
    json_int_t since
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *node_id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
    json_int_t timeout = gobj_read_integer_attr(gobj, "timeout_node_lost");
    json_t *jn_lost = json_object_get(priv->lost_nodes, node_id);
    if(jn_lost) {
        if(since && !json_is_true(json_object_get(jn_lost, "said"))) {
            json_object_set_new(jn_lost, "since", json_integer(since));
            json_object_set_new(jn_lost, "until", json_integer((json_int_t)start_msectimer(timeout * 1000)));
        }
        return;
    }
    if(timeout <= 0 || !node_has_lost_alert(gobj, node) ||
            kw_get_int(gobj, node, "last_seen", 0, KW_WILD_NUMBER) <= 0) {  // it never connected
        return;
    }
    json_object_set_new(priv->lost_nodes, node_id, json_pack("{s:s, s:I, s:I, s:I, s:b}",
        "hostname", kw_get_str(gobj, node, "hostname", "", 0),
        "since", since,
        "last_seen", kw_get_int(gobj, node, "last_seen", 0, KW_WILD_NUMBER),
        "until", (json_int_t)start_msectimer(timeout * 1000),
        "said", 0
    ));
    if(!priv->lost_nodes_timer_armed) {
        arm_lost_nodes_timer(gobj);     // armed: the time of this one ends after
    }
}

/***************************************************************************
 *  Somebody decided about the node (its state, its alert): lost or not, as
 *  it is now
 ***************************************************************************/
PRIVATE void review_lost_node(
    hgobj gobj,
    json_t *node    // NOT owned
)
{
    const char *node_id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
    if(strcmp(kw_get_str(gobj, node, "state", "", 0), "accepted")!=0) {
        end_node_alerts(gobj, node_id);     // nobody takes what it tells
    }
    json_t *jn_keys = presented_keys_by_uuid(gobj);
    if(!node_has_lost_alert(gobj, node) ||
            node_is_connected(gobj, node, json_object_get(jn_keys, node_id))) {
        forget_lost_node(gobj, node_id);
    } else {
        note_lost_node(gobj, node, 0);
    }
    JSON_DECREF(jn_keys)
}

/***************************************************************************
 *  Is this yuno told what changes in the users store of C_AUTHZ?
 ***************************************************************************/
PRIVATE BOOL watches_users_store(hgobj gobj, hgobj gobj_treedb_authzs)
{
    if(!gobj_treedb_authzs) {
        return FALSE;
    }
    json_t *dl_subs = gobj_find_subscriptions(gobj_treedb_authzs, EV_TREEDB_NODE_UPDATED, 0, gobj);
    BOOL watches = json_array_size(dl_subs) > 0? TRUE: FALSE;
    JSON_DECREF(dl_subs)
    return watches;
}

/***************************************************************************
 *  Be told of what changes in the users store. Asked at the play and again
 *  when a client opens: a C_AUTHZ that only reads its store loads it again
 *  when it cannot read a change (EV_REOPEN_STORE), and then the store is
 *  another gobj and every client was dropped.
 ***************************************************************************/
PRIVATE void watch_users_store(hgobj gobj)
{
    hgobj gobj_treedb_authzs = gobj_find_service("treedb_authzs", FALSE);
    if(gobj_treedb_authzs && !watches_users_store(gobj, gobj_treedb_authzs)) {
        gobj_event_t authz_store_events[] = AUTHZ_STORE_EVENTS;
        for(int i=0; authz_store_events[i]; i++) {
            gobj_subscribe_event(gobj_treedb_authzs, authz_store_events[i], 0, gobj);
        }
    }
}

/***************************************************************************
 *  At the start no agent is connected: a node that connected some day and
 *  does not come back is lost too
 ***************************************************************************/
PRIVATE void note_nodes_not_connected(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_treedb_controlcenter) {
        return;     // Error already logged
    }
    json_t *jn_keys = presented_keys_by_uuid(gobj);
    json_t *jn_nodes = gobj_list_nodes(priv->gobj_treedb_controlcenter, "nodes", 0, 0, gobj);
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        const char *node_id = kw_get_str(gobj, jn_node, "id", "", KW_REQUIRED);
        if(!node_is_connected(gobj, jn_node, json_object_get(jn_keys, node_id))) {
            note_lost_node(gobj, jn_node, 0);
        }
    }
    JSON_DECREF(jn_nodes)
    JSON_DECREF(jn_keys)
}

/***************************************************************************
 *  Its agent is back, or the node is not accepted any more
 ***************************************************************************/
PRIVATE void forget_lost_node(hgobj gobj, const char *node_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_lost = json_object_get(priv->lost_nodes, node_id);
    if(!jn_lost) {
        return;
    }
    if(json_is_true(json_object_get(jn_lost, "said"))) {
        gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s}",
            "alert", 0,
            "why", "node_lost",
            "id", node_id
        ), gobj);
    }
    json_object_del(priv->lost_nodes, node_id);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void forget_lost_nodes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->lost_nodes_timer);
    priv->lost_nodes_timer_armed = FALSE;
    const char *node_id; json_t *jn_lost; void *n;
    json_object_foreach_safe(priv->lost_nodes, n, node_id, jn_lost) {
        forget_lost_node(gobj, node_id);
    }
}

/***************************************************************************
 *  The alerts that last in a node with no emailsender, as its agent tells
 *  them: each one is an alert of this yuno (node_alert), so the agent of
 *  this node says it. NOT the address: an agent never says who gets an
 *  email. Those that the agent does not tell any more are over. A node that
 *  leaves keeps its own: nobody knows if they ended, and node_lost says it.
 *  One whose name does not fit in an id is one of the `more`: cut, two of
 *  them can be the same.
 *  Return how many it did not take because they are no alert.
 ***************************************************************************/
PRIVATE int set_node_alerts(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    json_t *jn_alerts,  // NOT owned, a list. NULL: none
    json_int_t more     // how many more the node has: its agent does not send all
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_before = json_object_get(priv->nodes_alerts, node_id);
    int others = 0;
    const char *id; json_t *jn_row;
    json_object_foreach(priv->nodes_alerts, id, jn_row) {
        if(strcmp(id, node_id)!=0) {
            others += (int)json_object_size(jn_row);
        }
    }
    int room = MAX(MAX_NODES_ALERTS - others, (int)json_object_size(jn_before));    // it keeps the ones it has
    room = MIN(MAX(room, 1), MAX_NODE_ALERTS);

    int ignored = 0;
    more = MIN(MAX(more, 0), INT32_MAX/2);
    json_t *jn_told = json_object();
    size_t idx; json_t *jn_alert;
    json_array_foreach(jn_alerts, idx, jn_alert) {
        if(json_object_size(jn_told) >= MAX_NODE_ALERTS) {
            more += (json_int_t)(json_array_size(jn_alerts) - idx);
            break;
        }
        const char *yuno = text_of_alert(jn_alert, "yuno");
        const char *kind = text_of_alert(jn_alert, "kind");
        const char *why = text_of_alert(jn_alert, "why");
        const char *detail = text_of_alert(jn_alert, "detail");
        json_t *jn_id = one_line(json_sprintf("%s`%s`%s`%s`%s`%s", node_id, yuno, kind,
            text_of_alert(jn_alert, "gobj"), why, text_of_alert(jn_alert, "id")));
        if(empty_string(why) || !str_in_list(alert_kinds, kind, FALSE)) {
            ignored++;
            JSON_DECREF(jn_id)
            continue;
        }
        if(json_string_length(jn_id) > MAX_ALERT_ID) {
            more++;
            JSON_DECREF(jn_id)
            continue;
        }
        json_object_set_new(jn_told, json_string_value(jn_id),
            one_line(json_sprintf("node '%s': %s: %s (%s): %.*s", hostname, yuno, kind, why,
                utf8_prefix_len(detail, MAX_ALERT_DETAIL), detail)));
        JSON_DECREF(jn_id)
    }

    /*
     *  The rest of them in one row: no node hides the alerts of the others
     */
    int take = (int)json_object_size(jn_told);
    if(more > 0 || take > room) {
        more += MAX(take - (room - 1), 0);
        take = MIN(take, room - 1);
    }
    json_t *jn_now = json_object();
    json_object_foreach(jn_told, id, jn_row) {
        if((int)json_object_size(jn_now) >= take) {
            break;
        }
        json_object_set(jn_now, id, jn_row);
    }
    if(more > 0) {
        json_t *jn_id = json_sprintf("%s`more", node_id);
        json_object_set_new(jn_now, json_string_value(jn_id),
            one_line(json_sprintf("node '%s': %lld alerts more: list-alerts of the node says them",
                hostname, (long long)more)));
        JSON_DECREF(jn_id)
    }
    JSON_DECREF(jn_told)

    json_object_foreach(jn_now, id, jn_row) {
        if(!json_equal(json_object_get(jn_before, id), jn_row)) {
            gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:O}",
                "alert", 1,
                "why", "node_alert",
                "id", id,
                "detail", jn_row
            ), gobj);
        }
    }

    json_object_foreach(jn_before, id, jn_row) {
        if(!json_object_get(jn_now, id)) {
            gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s}",
                "alert", 0,
                "why", "node_alert",
                "id", id
            ), gobj);
        }
    }

    if(json_object_size(jn_now) > 0) {
        json_object_set(priv->nodes_alerts, node_id, jn_now);
    } else {
        json_object_del(priv->nodes_alerts, node_id);
    }
    JSON_DECREF(jn_now)
    return ignored;
}

/***************************************************************************
 *  A list of alerts of a node. The first one is taken at once, and the next
 *  one node_alerts_period later: each list has all the alerts that last, so
 *  the last one that came says it all. A node cannot fill the log of this
 *  one, nor the table of its agent, with lists that change all the time.
 ***************************************************************************/
PRIVATE void take_node_alerts(
    hgobj gobj,
    const char *node_id,
    const char *hostname,
    json_t *jn_alerts,  // NOT owned, a list
    json_int_t more
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_telling = json_object_get(priv->nodes_telling, node_id);
    if(!jn_telling) {
        jn_telling = json_object();
        json_object_set_new(priv->nodes_telling, node_id, jn_telling);
    }
    uint64_t next = (uint64_t)json_integer_value(json_object_get(jn_telling, "next"));
    if(next && !test_msectimer(next)) {
        json_object_set_new(jn_telling, "waits", json_pack("{s:s, s:O, s:I}",
            "hostname", hostname,
            "alerts", jn_alerts,
            "more", more
        ));
        arm_node_alerts_timer(gobj);
        return;
    }
    json_int_t period = gobj_read_integer_attr(gobj, "node_alerts_period");
    json_object_set_new(jn_telling, "next",
        json_integer(period > 0? (json_int_t)start_msectimer((uint64_t)period) : 0));

    int ignored = set_node_alerts(gobj, node_id, hostname, jn_alerts, more);
    if(ignored > 0 && !json_is_true(json_object_get(jn_telling, "ignored_said"))) {
        json_object_set_new(jn_telling, "ignored_said", json_true());   // one WARNING for each session
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "The agent of a node tells alerts with no known kind, or no why: ignored",
            "node",         "%s", node_id,
            "alerts",       "%d", (int)json_array_size(jn_alerts),
            "ignored",      "%d", ignored,
            NULL
        );
    }
}

/***************************************************************************
 *  The nearest time of a list that waits
 ***************************************************************************/
PRIVATE void arm_node_alerts_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint64_t nearest = 0;
    const char *node_id; json_t *jn_telling;
    json_object_foreach(priv->nodes_telling, node_id, jn_telling) {
        uint64_t next = (uint64_t)json_integer_value(json_object_get(jn_telling, "next"));
        if(json_object_get(jn_telling, "waits") && (nearest == 0 || next < nearest)) {
            nearest = next;
        }
    }
    if(nearest == 0) {
        clear_timeout(priv->node_alerts_timer);
        return;
    }
    uint64_t now = time_in_milliseconds_monotonic();
    set_timeout(priv->node_alerts_timer, nearest > now? (json_int_t)(nearest - now) : 1);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void take_waiting_node_alerts(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *node_id; json_t *jn_telling; void *n;
    json_object_foreach_safe(priv->nodes_telling, n, node_id, jn_telling) {
        json_t *jn_waits = json_object_get(jn_telling, "waits");
        if(!jn_waits || !test_msectimer((uint64_t)json_integer_value(json_object_get(jn_telling, "next")))) {
            continue;
        }
        json_incref(jn_waits);
        json_object_del(jn_telling, "waits");
        take_node_alerts(
            gobj,
            node_id,
            kw_get_str(gobj, jn_waits, "hostname", "", KW_REQUIRED),
            kw_get_list(gobj, jn_waits, "alerts", 0, KW_REQUIRED),
            kw_get_int(gobj, jn_waits, "more", 0, KW_REQUIRED)
        );
        JSON_DECREF(jn_waits)
    }
    arm_node_alerts_timer(gobj);
}

/***************************************************************************
 *  The alerts of a node are over, and the list that waits is not taken
 ***************************************************************************/
PRIVATE void end_node_alerts(hgobj gobj, const char *node_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_del(priv->nodes_telling, node_id);
    set_node_alerts(gobj, node_id, "", NULL, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void forget_nodes_alerts(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->node_alerts_timer);
    json_object_clear(priv->nodes_telling);
    const char *node_id; json_t *jn_ids; void *n;
    json_object_foreach_safe(priv->nodes_alerts, n, node_id, jn_ids) {
        set_node_alerts(gobj, node_id, "", NULL, 0);
    }
}

/***************************************************************************
 *  timeout_node_lost is another: the nodes not said wait the new time from
 *  now, and with 0 nobody is lost
 ***************************************************************************/
PRIVATE void restart_time_of_lost_nodes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t timeout = gobj_read_integer_attr(gobj, "timeout_node_lost");
    if(timeout <= 0) {
        forget_lost_nodes(gobj);
        return;
    }
    const char *node_id; json_t *jn_lost;
    json_object_foreach(priv->lost_nodes, node_id, jn_lost) {
        json_object_set_new(jn_lost, "until", json_integer((json_int_t)start_msectimer(timeout * 1000)));
    }
    note_nodes_not_connected(gobj);     // from 0: nobody noted the nodes that left meanwhile
    arm_lost_nodes_timer(gobj);
}

/***************************************************************************
 *  The nodes whose time ended: an alert for each one accepted
 ***************************************************************************/
PRIVATE void say_lost_nodes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_keys = presented_keys_by_uuid(gobj);
    const char *node_id; json_t *jn_lost; void *n;
    json_object_foreach_safe(priv->lost_nodes, n, node_id, jn_lost) {
        if(json_is_true(json_object_get(jn_lost, "said")) ||
                !test_msectimer((uint64_t)json_integer_value(json_object_get(jn_lost, "until")))) {
            continue;
        }
        json_t *jn_node = gobj_get_node(
            priv->gobj_treedb_controlcenter,
            "nodes",
            json_pack("{s:s}", "id", node_id),
            0,
            gobj
        );
        BOOL lost = jn_node && node_has_lost_alert(gobj, jn_node) &&
            !node_is_connected(gobj, jn_node, json_object_get(jn_keys, node_id));
        JSON_DECREF(jn_node)
        if(!lost) {
            json_object_del(priv->lost_nodes, node_id);     // not accepted, or another agent of it is connected
            continue;
        }
        json_int_t since = kw_get_int(gobj, jn_lost, "since", 0, KW_REQUIRED);
        char when[90];
        t2timestamp(when, sizeof(when),
            (time_t)(since? since : kw_get_int(gobj, jn_lost, "last_seen", 0, KW_REQUIRED)), TRUE);
        json_object_set_new(jn_lost, "said", json_true());
        gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:o}",
            "alert", 1,
            "why", "node_lost",
            "id", node_id,
            "detail", one_line(json_sprintf("the agent of the node '%s' is not connected%s %s",
                kw_get_str(gobj, jn_lost, "hostname", "", 0), since? " since" : ", last seen", when))
        ), gobj);
    }
    JSON_DECREF(jn_keys)
    arm_lost_nodes_timer(gobj);
}

/***************************************************************************
 *  The timer of the first node whose time ends. One that comes back does not
 *  move it: it finds nothing to say, and is armed for the next.
 ***************************************************************************/
PRIVATE void arm_lost_nodes_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t first = 0;
    const char *node_id; json_t *jn_lost;
    json_object_foreach(priv->lost_nodes, node_id, jn_lost) {
        json_int_t until = json_integer_value(json_object_get(jn_lost, "until"));
        if(!json_is_true(json_object_get(jn_lost, "said")) && (!first || until < first)) {
            first = until;
        }
    }
    if(!first) {
        clear_timeout(priv->lost_nodes_timer);
        priv->lost_nodes_timer_armed = FALSE;
        return;
    }
    json_int_t left = first - (json_int_t)start_msectimer(0);
    set_timeout(priv->lost_nodes_timer, MAX(left, 1));
    priv->lost_nodes_timer_armed = TRUE;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  Identity_card on from
 *      Web clients (__top_side__)
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->gobj_top_side && src != priv->gobj_input_side) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "on_open NOT from GOBJ_TOP_SIDE",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }

    if(src == priv->gobj_top_side) {
        watch_users_store(gobj);
        hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
        if(channel_gobj) {
            gobj_write_user_data(channel_gobj, "cc_connection", json_integer(++priv->connections));
            gobj_write_user_data(channel_gobj, "cc_dropping", json_false());
            gobj_write_user_data(channel_gobj, "node_errors_refused", json_false());
        }
    }
    if(src == priv->gobj_input_side) {
        if(!check_node_key(gobj, kw)) {
            KW_DECREF(kw);
            return 0;   // refused, its channel dropped: it is no agent of this yuno
        }
        json_t *identity_card = json_object_get(kw, "identity_card");
        report_twin_agents(gobj, identity_card);

        const char *node_id = card_str(identity_card, "id");
        json_t *jn_telling = json_object_get(priv->nodes_telling, node_id);
        json_object_del(jn_telling, "ignored_said");
        if((json_object_get(priv->nodes_alerts, node_id) || jn_telling) &&
                !json_is_true(json_object_get(identity_card, "tells_alerts"))) {
            json_t *jn_cert = kw_get_dict(gobj, kw, "peer_cert", 0, 0);
            json_t *jn_node = node_accepted_with_key(gobj, node_id,
                jn_cert? kw_get_str(gobj, jn_cert, "spki_sha256", "", 0) : "");
            if(jn_node) {
                end_node_alerts(gobj, node_id);     // it does not tell them any more
                JSON_DECREF(jn_node)
            }
        }
        if(json_object_get(priv->lost_nodes, node_id)) {
            json_t *jn_node = gobj_get_node(
                priv->gobj_treedb_controlcenter,
                "nodes",
                json_pack("{s:s}", "id", node_id),
                0,
                gobj
            );
            if(jn_node) {
                review_lost_node(gobj, jn_node);
                JSON_DECREF(jn_node)
            }
        }
        hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
        if(channel_gobj) {
            json_t *peer_cert = kw_get_dict(gobj, kw, "peer_cert", 0, 0);
            gobj_write_user_data(channel_gobj, "node_id", json_string(node_id));
            gobj_write_user_data(channel_gobj, "node_key",
                json_string(peer_cert? kw_get_str(gobj, peer_cert, "spki_sha256", "", 0) : ""));
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The agent of a node tells the alerts that last in it (alerts_to_controlcenter)
 ***************************************************************************/
PRIVATE int ac_node_alerts(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    const char *node_id = json_string_value(gobj_read_user_data(channel_gobj, "node_id"));
    json_t *jn_alerts = json_object_get(kw, "alerts");
    json_t *jn_node = node_accepted_with_key(gobj, node_id? node_id : "",
        json_string_value(gobj_read_user_data(channel_gobj, "node_key")));
    if(!jn_node || !json_is_array(jn_alerts)) {
        if(!json_is_true(gobj_read_user_data(channel_gobj, "alerts_refused"))) {
            gobj_write_user_data(channel_gobj, "alerts_refused", json_true());
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", jn_node? "The alerts of a node are not a list: ignored" :
                    "The alerts of a node are ignored: it is not accepted with its key",
                "node",         "%s", node_id? node_id : "",
                "channel",      "%s", gobj_short_name(channel_gobj),
                NULL
            );
        }
        JSON_DECREF(jn_node)
        KW_DECREF(kw);
        return 0;
    }

    take_node_alerts(gobj, node_id, kw_get_str(gobj, jn_node, "hostname", "", 0), jn_alerts,
        json_integer_value(json_object_get(kw, "more")));

    JSON_DECREF(jn_node)
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A row of EV_LOG_ERRORS with the fields that a subscriber gets, each one
 *  of its type and in its size, or NULL if it is no row. Yours.
 ***************************************************************************/
PRIVATE json_t *row_of_log_errors(json_t *jn_row)
{
    const char *level = text_of_alert(jn_row, "level");
    json_int_t count = json_integer_value(json_object_get(jn_row, "count"));
    if(!str_in_list(log_error_levels, level, FALSE) || count <= 0) {
        return NULL;
    }
    const char *names[] = {"yuno", "msgset", "msg", "detail", 0};
    json_t *jn_clean = json_pack("{s:s, s:I, s:I, s:I}",
        "level", level,
        "count", count,
        "first_t", json_integer_value(json_object_get(jn_row, "first_t")),
        "last_t", json_integer_value(json_object_get(jn_row, "last_t"))
    );
    for(int i = 0; names[i]; i++) {
        const char *text = text_of_alert(jn_row, names[i]);
        json_object_set_new(jn_clean, names[i],
            one_line(json_stringn(text, (size_t)utf8_prefix_len(text, MAX_LOG_ERROR_TEXT))));
    }
    return jn_clean;
}

/***************************************************************************
 *  The agent of a node tells the warnings and errors that its logcenter
 *  counted (log_errors_to_controlcenter): published with the node they are
 *  of, the one that is accepted with the key of this session. An agent that
 *  sends them without a pause is not told on: the subscribers would pay it.
 ***************************************************************************/
PRIVATE int ac_log_errors(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    const char *node_id = json_string_value(gobj_read_user_data(channel_gobj, "node_id"));
    json_t *jn_errors = json_object_get(kw, "errors");

    uint64_t window_end = (uint64_t)json_integer_value(gobj_read_user_data(channel_gobj, "log_errors_window"));
    json_int_t in_window = json_integer_value(gobj_read_user_data(channel_gobj, "log_errors_in_window"));
    if(!window_end || test_msectimer(window_end)) {
        gobj_write_user_data(channel_gobj, "log_errors_window", json_integer((json_int_t)start_msectimer(60000)));
        in_window = 0;
    }
    gobj_write_user_data(channel_gobj, "log_errors_in_window", json_integer(++in_window));

    BOOL too_often = in_window > MAX_LOG_ERRORS_PER_MINUTE? TRUE: FALSE;
    json_t *jn_node = too_often? NULL: node_accepted_with_key(gobj, node_id? node_id : "",
        json_string_value(gobj_read_user_data(channel_gobj, "node_key")));
    const char *refusal = NULL;
    if(too_often) {
        refusal = "The agent of a node tells its errors too often: the rest of the minute is ignored";
    } else if(!jn_node) {
        refusal = "The errors of a node are ignored: it is not accepted with its key";
    } else if(!json_is_array(jn_errors)) {
        refusal = "The errors of a node are not a list: ignored";
    }

    json_t *jn_clean = json_array();
    json_int_t more = json_integer_value(json_object_get(kw, "more"));
    more = MIN(MAX(more, 0), INT32_MAX);
    int ignored = 0;
    if(!refusal) {
        size_t idx; json_t *jn_row;
        json_array_foreach(jn_errors, idx, jn_row) {
            json_t *jn_clean_row = json_array_size(jn_clean) < MAX_LOG_ERRORS? row_of_log_errors(jn_row) : NULL;
            if(jn_clean_row) {
                json_array_append_new(jn_clean, jn_clean_row);
            } else {
                ignored++;
            }
        }
        if(ignored > 0) {
            refusal = "The agent of a node tells errors that are not right, or too many: those are ignored";
        }
    }
    if(refusal && !json_is_true(gobj_read_user_data(channel_gobj, "log_errors_refused"))) {
        gobj_write_user_data(channel_gobj, "log_errors_refused", json_true());  // one WARNING for each session
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", refusal,
            "node",         "%s", node_id? node_id : "",
            "channel",      "%s", gobj_short_name(channel_gobj),
            "ignored",      "%d", ignored,
            NULL
        );
    }

    if(json_array_size(jn_clean) > 0) {
        gobj_publish_event(gobj, EV_NODE_ERRORS, json_pack("{s:s, s:s, s:O, s:I}",
            "node_id", node_id,
            "hostname", kw_get_str(gobj, jn_node, "hostname", "", 0),
            "errors", jn_clean,
            "more", more
        ));
    }

    JSON_DECREF(jn_clean)
    JSON_DECREF(jn_node)
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  What is wrong with a session that sends or answers the copy of some keys,
 *  one WARNING for each session
 ***************************************************************************/
PRIVATE void say_key_copy_refused(hgobj gobj, hgobj channel_gobj, const char *msg, const char *cause)
{
    if(json_is_true(gobj_read_user_data(channel_gobj, "key_copies_refused"))) {
        return;
    }
    gobj_write_user_data(channel_gobj, "key_copies_refused", json_true());
    const char *node_id = json_string_value(gobj_read_user_data(channel_gobj, "node_id"));
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", msg,
        "cause",        "%s", cause,
        "node",         "%s", node_id? node_id : "",
        "channel",      "%s", gobj_short_name(channel_gobj),
        NULL
    );
}

/***************************************************************************
 *  Is the copy `name`, `group` for `holder_id` the one that waits for its
 *  answer in this session of the node?
 ***************************************************************************/
PRIVATE BOOL waits_for_key_copy(hgobj channel_gobj, const char *holder_id, const char *name, const char *group)
{
    json_t *jn_waits = gobj_read_user_data(channel_gobj, "key_copy");
    return json_is_object(jn_waits) &&
        strcmp(text_of_alert(jn_waits, "holder_id"), holder_id)==0 &&
        strcmp(text_of_alert(jn_waits, "name"), name)==0 &&
        strcmp(text_of_alert(jn_waits, "group"), group)==0;
}

/***************************************************************************
 *  Send an event of the copies of the keys to the service `agent` of a node,
 *  `agent_srv` its C_IEVENT_SRV. Return -1 (logged) on error.
 ***************************************************************************/
PRIVATE int send_to_agent(hgobj gobj, hgobj agent_srv, gobj_event_t event, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_set_new(kw, "__service__", json_string("agent"));
    priv->txMsgs++;
    return gobj_send_event(agent_srv, event, kw, gobj);
}

/***************************************************************************
 *  The copy of a file of keys, from the agent of its node to the one of its
 *  holder. The keys go wrapped for the holder: nobody opens them here, and
 *  nothing of them is kept. The holder is told who the node is by its session,
 *  not by what the event says. Every refusal is answered: the node waits.
 ***************************************************************************/
PRIVATE int ac_store_key_copy(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    const char *node_id = json_string_value(gobj_read_user_data(channel_gobj, "node_id"));
    const char *holder_id = text_of_alert(kw, "holder_id");
    const char *name = text_of_alert(kw, "name");
    const char *group = text_of_alert(kw, "group");
    json_t *jn_wrapped = json_object_get(kw, "wrapped");
    json_t *jn_waits = gobj_read_user_data(channel_gobj, "key_copy");

    json_t *jn_node = node_accepted_with_key(gobj, node_id? node_id : "",
        json_string_value(gobj_read_user_data(channel_gobj, "node_key")));
    hgobj holder_srv = empty_string(holder_id)? NULL : agent_channel_of_uuid(gobj, holder_id);
    hgobj holder_channel = channel_of_side(priv->gobj_input_side, holder_srv);
    json_t *jn_holder = holder_channel? node_accepted_with_key(gobj, holder_id,
        json_string_value(gobj_read_user_data(holder_channel, "node_key"))) : NULL;

    const char *cause = NULL;
    if(!jn_node) {
        cause = "this node is not accepted with its key in the control center";
        say_key_copy_refused(gobj, channel_gobj, "The copy of the keys of a node is refused", cause);
    } else if(empty_string(holder_id) || empty_string(name) || strlen(name) > NAME_MAX || strlen(group) > NAME_MAX ||
            !json_is_object(jn_wrapped) || json_dumpb(jn_wrapped, NULL, 0, JSON_COMPACT) > MAX_KEY_COPY) {
        cause = "it is no copy of keys, or it is too big";
        say_key_copy_refused(gobj, channel_gobj, "The copy of the keys of a node is refused", cause);
    } else if(strcmp(holder_id, node_id)==0) {
        cause = "a node is not the holder of its own keys";
    } else if(json_is_object(jn_waits) &&
            !test_msectimer((uint64_t)json_integer_value(json_object_get(jn_waits, "until")))) {
        cause = "another copy of this node waits for its answer";
    } else if(!holder_channel) {
        cause = "the holder is not connected to the control center of this node";
    } else if(!jn_holder) {
        cause = "the holder is not accepted with its key in the control center";
    } else if(!json_is_true(json_object_get(gobj_read_json_attr(holder_srv, "identity_card"), "takes_store_key_copies"))) {
        cause = "the holder takes no copies of keys: its agent is older than 7.46.0, or it has no OpenSSL";
    }

    if(!cause) {
        gobj_write_user_data(channel_gobj, "key_copy", json_pack("{s:s, s:s, s:s, s:I}",
            "holder_id", holder_id,
            "name", name,
            "group", group,
            "until", (json_int_t)start_msectimer(KEY_COPY_TIMEOUT)
        ));
        if(send_to_agent(gobj, holder_srv, EV_STORE_KEY_COPY, json_pack("{s:s, s:s, s:s, s:s, s:O}",
                "node_id", node_id,
                "hostname", kw_get_str(gobj, jn_node, "hostname", "", 0),
                "name", name,
                "group", group,
                "wrapped", jn_wrapped
            )) < 0) {
            // Error already logged
            gobj_write_user_data(channel_gobj, "key_copy", json_null());
            cause = "the copy could not be sent to the holder";
        }
    }
    if(cause) {
        hgobj node_srv = gobj_find_child(channel_gobj, json_pack("{s:s}", "__gclass_name__", C_IEVENT_SRV));
        send_to_agent(gobj, node_srv, EV_STORE_KEY_KEPT, json_pack("{s:s, s:s, s:s, s:s, s:s, s:i, s:s, s:b}",
            "holder_id", holder_id,
            "holder_hostname", text_of_alert(jn_holder, "hostname"),
            "name", name,
            "group", group,
            "keys_fingerprint", "",
            "result", -1,
            "comment", cause,
            "delivered", 0
        ));     // Error already logged: the node asks again
    }

    JSON_DECREF(jn_holder)
    JSON_DECREF(jn_node)
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The answer of a holder, to the node that waits for it: the one that sent
 *  that copy to this holder, and nobody else
 ***************************************************************************/
PRIVATE int ac_store_key_kept(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    const char *holder_id = json_string_value(gobj_read_user_data(channel_gobj, "node_id"));
    const char *node_id = text_of_alert(kw, "node_id");
    const char *name = text_of_alert(kw, "name");
    const char *group = text_of_alert(kw, "group");

    json_t *jn_holder = node_accepted_with_key(gobj, holder_id? holder_id : "",
        json_string_value(gobj_read_user_data(channel_gobj, "node_key")));
    hgobj node_srv = jn_holder && !empty_string(node_id)? agent_channel_of_uuid(gobj, node_id) : NULL;
    hgobj node_channel = channel_of_side(priv->gobj_input_side, node_srv);
    if(!jn_holder) {
        say_key_copy_refused(gobj, channel_gobj, "The answer of a holder of keys is ignored",
            "the holder is not accepted with its key");
    } else if(!node_channel || !waits_for_key_copy(node_channel, holder_id, name, group)) {
        /*
         *  The node left, or did not wait so long: it asks again
         */
        say_key_copy_refused(gobj, channel_gobj, "The answer of a holder of keys is ignored",
            "no node waits for it");
    } else {
        gobj_write_user_data(node_channel, "key_copy", json_null());
        const char *comment = text_of_alert(kw, "comment");
        json_t *jn_result = json_object_get(kw, "result");
        send_to_agent(gobj, node_srv, EV_STORE_KEY_KEPT, json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:i, s:o, s:b}",
            "holder_id", holder_id,
            "holder_hostname", text_of_alert(jn_holder, "hostname"),
            "name", name,
            "group", group,
            "keys_fingerprint", text_of_alert(kw, "keys_fingerprint"),
            "recipient_fingerprint", text_of_alert(kw, "recipient_fingerprint"),
            "result", json_is_integer(jn_result) && json_integer_value(jn_result) >= 0? 0 : -1,
            "comment", one_line(json_stringn(comment, (size_t)utf8_prefix_len(comment, MAX_KEY_COPY_TEXT))),
            "delivered", 1
        ));     // Error already logged: the node asks again
    }

    JSON_DECREF(jn_holder)
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Something changed in the users store: a change of what a user may do
 *  -- a role, or a link from a role (a user given or taken it, a child
 *  role) -- is told to the clients, which ask `my-permissions` again. A
 *  user's own record changes at every login and is not one.
 ***************************************************************************/
PRIVATE int ac_authz_store_changed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Only the store it subscribed to says what changed in it: anything
     *  else (a peer's frame that got past the frontier) would make every
     *  client ask my-permissions again
     */
    if(!src || src != gobj_find_service("treedb_authzs", FALSE)) {
        if(priv->t_store_forged_log && !test_msectimer(priv->t_store_forged_log)) {
            priv->store_forged_suppressed++;
        } else {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "event of the users store not sent by the store, ignored",
                "event",        "%s", event,
                "src",          "%s", gobj_short_name(src),
                "suppressed",   "%ld", (long)priv->store_forged_suppressed,
                NULL
            );
            priv->t_store_forged_log = start_msectimer(STORE_FORGED_LOG_INTERVAL);
            priv->store_forged_suppressed = 0;
        }
        KW_DECREF(kw)
        return 0;
    }

    const char *topic = (event == EV_TREEDB_NODE_LINKED || event == EV_TREEDB_NODE_UNLINKED)?
        kw_get_str(gobj, kw, "parent_topic_name", "", 0) :
        kw_get_str(gobj, kw, "topic_name", "", 0);
    if(strcmp(topic, "roles")==0) {
        gobj_publish_event(gobj, EV_PERMISSIONS_CHANGED, json_object());
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Identity_card off from
 *      Web clients (__top_side__)
 *      agent clients (__input_side__)
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);

    if(src == priv->gobj_top_side && channel_gobj) {
        gobj_write_user_data(channel_gobj, "cc_connection", json_integer(0));
        forget_client_stream_requests(gobj, channel_gobj);
    }
    if(src == priv->gobj_input_side && channel_gobj) {
        gobj_write_user_data(channel_gobj, "link_requesters", json_object());
        gobj_write_user_data(channel_gobj, "client_requests", json_object());
        gobj_write_user_data(channel_gobj, "console_requests", json_object());
        gobj_write_user_data(channel_gobj, "watch_requests", json_object());
        gobj_write_user_data(channel_gobj, "node_refused", json_false());

        const char *node_id = json_string_value(gobj_read_user_data(channel_gobj, "node_id"));
        if(!empty_string(node_id) && priv->gobj_treedb_controlcenter) {
            json_t *jn_node = gobj_get_node(
                priv->gobj_treedb_controlcenter,
                "nodes",
                json_pack("{s:s}", "id", node_id),
                0,
                gobj
            );
            if(jn_node && session_is_of_node(gobj, jn_node,
                    json_string_value(gobj_read_user_data(channel_gobj, "node_key")))) {
                json_int_t now = (json_int_t)time(NULL);
                save_last_seen(gobj, jn_node, now);
                note_lost_node(gobj, jn_node, now);
            }
            JSON_DECREF(jn_node)
        }
        gobj_write_user_data(channel_gobj, "node_id", json_string(""));
    }

    /*
     *  The consoles mirrored through an agent's channel end with it: their
     *  clients are dropped, each only if it is still the connection that
     *  opened its console. A mirror is only of a console the client asked
     *  THAT agent to open (stream_not_asked()), and the drop is what a
     *  client of a console expects: it reconnects and opens its consoles
     *  again, by their names, and an agent that kept them re-attaches it
     *  (an EV_TTY_CLOSE instead would tell it the shell ended).
     */
    json_t *mirrors = gobj_read_user_data(channel_gobj, "tty_mirrors");
    if(json_object_size(mirrors) > 0) {
        json_t *dropped = json_object();
        const char *console; json_t *jn_mirror;
        json_object_foreach(mirrors, console, jn_mirror) {
            const char *dst_service = kw_get_str(gobj, jn_mirror, "dst_service", "", 0);
            hgobj gobj_requester = gobj_child_by_name(priv->gobj_top_side, dst_service);
            json_int_t mirror_connection = kw_get_int(gobj, jn_mirror, "connection", 0, 0);
            if(!gobj_requester || json_object_get(dropped, dst_service)) {
                continue;
            }
            if(!mirror_connection || mirror_connection != connection_number(gobj_requester)) {
                continue;   // its channel is another client's now, or it is no client's
            }
            json_object_set_new(dropped, dst_service, json_true());
            gobj_send_event(gobj_requester, EV_DROP, 0, gobj);
        }
        JSON_DECREF(dropped)
        gobj_write_user_data(channel_gobj, "tty_mirrors", json_object());
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  HACK intermediate node
 *  An answer reaches the web client only while its channel is still the
 *  connection that asked (the name of a closed channel is the next
 *  client's).
 ***************************************************************************/
PRIVATE int ac_stats_yuno_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    char dst_service[NAME_MAX];
    hgobj gobj_requester = requester_of_answer(gobj, event, kw, dst_service, sizeof(dst_service));
    if(!gobj_requester) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }
    if(!client_asked_agent(gobj, event, kw, gobj_requester)) {
        // Warning already logged, or counted
        KW_DECREF(kw);
        return 0;
    }

    return relay_to_requester(gobj, event, kw, gobj_requester);
}

/***************************************************************************
 *  HACK intermediate node
 *  As ac_stats_yuno_answer(): what the agent answers to its own requests
 *  (read-file, view-config, edit-yuno-config...), each with its own event,
 *  to a client that asked them by command-agent. Up to 7.30.26 none of
 *  those events was public here: the agent's channel refused the frame
 *  ("Frame of an event that is not public, refused") and the client had
 *  only "Command sent to 1 nodes".
 ***************************************************************************/
PRIVATE int ac_agent_request_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    char dst_service[NAME_MAX];
    hgobj gobj_requester = requester_of_answer(gobj, event, kw, dst_service, sizeof(dst_service));
    if(!gobj_requester) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }
    if(!client_asked_agent(gobj, event, kw, gobj_requester)) {
        // Warning already logged, or counted
        KW_DECREF(kw);
        return 0;
    }

    return relay_to_requester(gobj, event, kw, gobj_requester);
}

/***************************************************************************
 *  HACK intermediate node
 *  As ac_stats_yuno_answer().
 ***************************************************************************/
PRIVATE int ac_command_yuno_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    char dst_service[NAME_MAX];
    hgobj gobj_requester = requester_of_answer(gobj, event, kw, dst_service, sizeof(dst_service));
    if(!gobj_requester) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }

    /*
     *  A refused open-console opens nothing: its request is forgotten
     */
    if(kw_get_int(gobj, kw, "result", 0, KW_WILD_NUMBER) < 0) {
        forget_stamped_console_request(gobj, kw,
            (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0),
            channel_of_side(priv->gobj_top_side, gobj_requester)
        );
    }

    if(!client_asked_agent(gobj, event, kw, gobj_requester)) {
        // Warning already logged, or counted
        KW_DECREF(kw);
        return 0;
    }

    return relay_to_requester(gobj, event, kw, gobj_requester);
}

/***************************************************************************
 *  HACK intermediate node
 *  The PTY of an open-console opens: the agent's channel remembers, per
 *  console, the client of its mirror and its connection, to drop it if the
 *  agent goes. Several consoles go through one agent's channel; a console
 *  opened again by another client is that client's now, as the agent
 *  routes it (add_console_route() refreshes the route of the channel).
 ***************************************************************************/
PRIVATE int ac_tty_mirror_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    char dst_service[NAME_MAX];
    hgobj gobj_requester = requester_of_answer(gobj, event, kw, dst_service, sizeof(dst_service));
    if(!gobj_requester) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }
    if(!requester_is_listening(gobj, gobj_requester, event)) {
        /*
         *  Its client left: no mirror is recorded. Up to the fix one was,
         *  with no connection, and the agent's close dropped whoever held
         *  the channel then.
         */
        KW_DECREF(kw);  // Info already logged
        return 0;
    }
    if(!client_asked_agent(gobj, event, kw, gobj_requester)) {
        // Warning already logged, or counted
        KW_DECREF(kw);
        return 0;
    }

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    json_t *mirrors = gobj_read_user_data(channel_gobj, "tty_mirrors");
    if(!json_is_object(mirrors)) {
        mirrors = json_object();
        gobj_write_user_data(channel_gobj, "tty_mirrors", mirrors);
    }
    json_object_set_new(mirrors, kw_get_str(gobj, kw, "data`name", "", 0), json_pack("{s:s, s:I}",
        "dst_service", dst_service,
        "connection", channel_of_side(priv->gobj_top_side, gobj_requester)?
            connection_number(gobj_requester) : (json_int_t)0
    ));

    return relay_to_requester(gobj, event, kw, gobj_requester);
}

/***************************************************************************
 *  HACK intermediate node
 *  The PTY closes: the agent's channel forgets that console's mirror,
 *  whoever holds the client's channel now.
 ***************************************************************************/
PRIVATE int ac_tty_mirror_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);

    char dst_service[NAME_MAX];
    hgobj gobj_requester = requester_of_answer(gobj, event, kw, dst_service, sizeof(dst_service));
    BOOL relay = (gobj_requester && client_asked_agent(gobj, event, kw, gobj_requester))? TRUE : FALSE;

    /*
     *  Asked with its mirror (client_asked_agent()), then forgotten, and
     *  so is its client's request to open it
     */
    const char *name = kw_get_str(gobj, kw, "data`name", "", 0);
    json_t *mirrors = gobj_read_user_data(channel_gobj, "tty_mirrors");
    if(json_is_object(mirrors)) {
        json_object_del(mirrors, name);
    }
    hgobj client_channel = gobj_requester? channel_of_side(priv->gobj_top_side, gobj_requester) : 0;
    if(client_channel) {
        forget_console_request(channel_gobj, name, gobj_name(client_channel), 0);
    }

    if(!relay) {
        // Error already logged, or warning logged, or counted
        KW_DECREF(kw);
        return 0;
    }
    return relay_to_requester(gobj, event, kw, gobj_requester);
}

/***************************************************************************
 *  HACK intermediate node
 *  The PTY's output, relayed as ac_yuno_stats_relay() relays a watch: a
 *  frame for a client that is gone is counted, not logged one by one.
 ***************************************************************************/
PRIVATE int ac_tty_mirror_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    char dst_service[NAME_MAX];
    BOOL reconnected;
    hgobj gobj_requester = requester_of_route(
        gobj, kw, dst_service, sizeof(dst_service), &reconnected
    );
    if(reconnected || (gobj_requester && !requester_listens(gobj_requester))) {
        count_dropped_stream(gobj, event, dst_service, reconnected,
            &priv->tty_dropped, &priv->t_tty_dropped_log);
        KW_DECREF(kw);
        return 0;
    }
    if(!gobj_requester) {
        /*
         *  A route of the agent that names nobody here: said once a
         *  window, as the frames of a client that is gone
         */
        priv->tty_unrouted++;
        if(drops_window_ended(gobj, priv->t_tty_unrouted_log)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "PTY output of an agent for no requester of this control center, dropped",
                "service",      "%s", dst_service,
                "dropped",      "%lu", (unsigned long)priv->tty_unrouted,
                NULL
            );
            priv->tty_unrouted = 0;
            priv->t_tty_unrouted_log = start_msectimer(0);
        }
        arm_drops_timer(gobj);
        KW_DECREF(kw);
        return 0;
    }
    if(!client_asked_agent(gobj, event, kw, gobj_requester)) {
        // Warning already logged, or counted
        KW_DECREF(kw);
        return 0;
    }
    return relay_to_requester(gobj, event, kw, gobj_requester);
}

/***************************************************************************
 *  A reading of a watch-yuno-stats, sent by an agent along the route of the
 *  web client that asked for it: relay it to that client, the way
 *  ac_tty_mirror_data() relays the PTY. The client may be gone -- a tab
 *  closed: the agent only learns when its watch expires, not renewed -- so
 *  a reading for nobody is expected. It is counted, and said once a window,
 *  not once per reading.
 ***************************************************************************/
PRIVATE int ac_yuno_stats_relay(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_from_agent_side(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return 0;
    }

    char dst_service[NAME_MAX];
    BOOL reconnected;
    hgobj gobj_requester = requester_of_route(
        gobj, kw, dst_service, sizeof(dst_service), &reconnected
    );

    if(!gobj_requester || !requester_listens(gobj_requester)) {
        count_dropped_stream(gobj, event, dst_service, reconnected,
            &priv->stats_dropped, &priv->t_stats_dropped_log);
        KW_DECREF(kw);
        return 0;
    }
    if(!client_asked_agent(gobj, event, kw, gobj_requester)) {
        // Warning already logged, or counted
        KW_DECREF(kw);
        return 0;
    }

    /*
     *  The node of a reading is what the client wrote in its watch of
     *  THIS agent (`monitor_node`, which gui_agent reads to know whose
     *  reading it is), not what the agent echoes: up to 7.30.26 an agent
     *  the client watched could paint its readings on the cards of
     *  another node.
     */
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    json_t *jn_watch = json_object_get(
        gobj_read_user_data(channel_gobj, "watch_requests"), gobj_name(gobj_requester)
    );
    json_t *jn_md = json_object_get(kw, "__md_iev__");
    if(json_is_object(jn_md)) {
        json_t *jn_node = json_object_get(jn_watch, "monitor_node");
        if(jn_node) {
            json_object_set(jn_md, "monitor_node", jn_node);
        } else {
            json_object_del(jn_md, "monitor_node");
        }
    }

    return relay_to_requester(gobj, event, kw, gobj_requester);
}

/***************************************************************************
 *  HACK intermediate node, pero al revés(???)
 ***************************************************************************/
PRIVATE int ac_write_tty(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS TODO función interna para todos? marca con flag
     *----------------------------------------*/
    const char *permission = "write-tty";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        /*
         *  Answered as a command is (EV_MT_COMMAND_ANSWER, what a client
         *  takes): up to 7.30.17 it went back as EV_WRITE_TTY, which none
         *  declares, and the kw handed over owned was released again
         */
        gobj_send_event(
            src,
            EV_MT_COMMAND_ANSWER,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
        return 0;
    }

    /*----------------------------------------*
     *  Job
     *----------------------------------------*/
    priv->rxMsgs++;
    const char *agent_id = kw_get_str(gobj, kw, "agent_id", "", 0);
    if(empty_string(agent_id)) {
        /*
         *  Keystrokes for no node in particular went to every agent
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "write-tty without agent_id, nothing written",
            NULL
        );
        KW_DECREF(kw);
        return 0;
    }

    /*
     *  By uuid or hostname, like command-agent (the browser console
     *  addresses nodes by hostname), and to ONE agent: what is typed in a
     *  console, passwords included, is for that node only
     */
    BOOL ambiguous = FALSE;
    hgobj child = find_agent_channel(gobj, agent_id, &ambiguous);
    if(child) {
        /*
         *  With the operator assertion of who types, as every command for
         *  an agent: the agent asks that operator for open-console. Up to
         *  7.32.4 it went with none, as a request of this yuno's own.
         */
        json_t *webix = gobj_command(
            child,
            "write-tty",
            kw_to_agent(gobj, kw, src, child),  // a kw copy: the agent's gate serializes what it is given
            src
        );
        if(webix) {
            /*
             *  Answered at once, not written: the agent's link is closing
             *  (see refused_by_agent_link()). Answered as a refusal is
             *  (EV_MT_COMMAND_ANSWER, what a client takes); up to 7.30.26
             *  the keystrokes were lost with no word.
             */
            gobj_send_event(
                src,
                EV_MT_COMMAND_ANSWER,
                msg_iev_build_response(
                    gobj,
                    -1,
                    json_string(kw_get_str(gobj, webix, "comment", "", 0)),
                    0,
                    0,
                    kw  // owned
                ),
                gobj
            );
            JSON_DECREF(webix)
            return 0;
        }
        priv->txMsgs++;
    } else if(ambiguous) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "write-tty: the agent_id names more than one node, nothing written",
            "agent_id",     "%s", agent_id,
            NULL
        );
    } else {
        /*
         *  No connected agent matched agent_id. Do NOT drop src: it is a
         *  shared control channel (the browser console multiplexes every
         *  panel and several PTY consoles over one link), so a single stray
         *  write-tty must not tear the whole session down. Log and ignore;
         *  a truly gone console is cleaned up via EV_TTY_CLOSE / on_close.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "write-tty: no connected agent matched",
            "agent_id",     "%s", agent_id,
            NULL
        );
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->enrollment_timer) {
        if(priv->enrollment) {
            close_enrollment(gobj, "its minutes are over");
        }
        KW_DECREF(kw);
        return 0;
    }
    if(src == priv->drops_timer) {
        priv->drops_timer_armed = FALSE;    // it fired: a one-shot is not armed
        gobj_write_bool_attr(gobj, "drops_timer_armed", FALSE);
        say_pending_drops(gobj, "its window ended", TRUE);
        arm_drops_timer(gobj);
        KW_DECREF(kw);
        return 0;
    }

    if(src == priv->node_alerts_timer) {
        take_waiting_node_alerts(gobj);
        KW_DECREF(kw);
        return 0;
    }

    if(src == priv->lost_nodes_timer) {
        priv->lost_nodes_timer_armed = FALSE;
        say_lost_nodes(gobj);
        KW_DECREF(kw);
        return 0;
    }

    if(src == priv->rates_timer) {
        update_rates(gobj);
        KW_DECREF(kw);
        return 0;
    }

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "a timeout of a timer this gobj does not have",
        "event",        "%s", event,
        "src",          "%s", gobj_short_name(src),
        NULL
    );
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create                  = mt_create,
    .mt_destroy                 = mt_destroy,
    .mt_start                   = mt_start,
    .mt_stop                    = mt_stop,
    .mt_play                    = mt_play,
    .mt_pause                   = mt_pause,
    .mt_writing                 = mt_writing,
    .mt_reading                 = mt_reading,
    .mt_authenticate            = mt_authenticate,
    .mt_subscription_added      = mt_subscription_added,
    .mt_publication_pre_filter  = mt_publication_pre_filter,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_CONTROLCENTER);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_PERMISSIONS_CHANGED);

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
        {EV_MT_STATS_ANSWER,        ac_stats_yuno_answer,    0},
        {EV_MT_COMMAND_ANSWER,      ac_command_yuno_answer,  0},
        {EV_TTY_DATA,               ac_tty_mirror_data,      0},
        {EV_YUNO_STATS,             ac_yuno_stats_relay,     0},
        {EV_NODE_ALERTS,            ac_node_alerts,          0},
        {EV_LOG_ERRORS,             ac_log_errors,           0},
        {EV_STORE_KEY_COPY,         ac_store_key_copy,       0},
        {EV_STORE_KEY_KEPT,         ac_store_key_kept,       0},
        {EV_WRITE_TTY,              ac_write_tty,            0},

        {EV_ON_OPEN,                ac_on_open,              0},
        {EV_ON_CLOSE,               ac_on_close,             0},
        {EV_TTY_OPEN,               ac_tty_mirror_open,      0},
        {EV_TTY_CLOSE,              ac_tty_mirror_close,     0},

        {EV_EDIT_CONFIG,            ac_agent_request_answer, 0},
        {EV_VIEW_CONFIG,            ac_agent_request_answer, 0},
        {EV_EDIT_YUNO_CONFIG,       ac_agent_request_answer, 0},
        {EV_VIEW_YUNO_CONFIG,       ac_agent_request_answer, 0},
        {EV_READ_JSON,              ac_agent_request_answer, 0},
        {EV_READ_FILE,              ac_agent_request_answer, 0},
        {EV_READ_BINARY_FILE,       ac_agent_request_answer, 0},

        {EV_TIMEOUT,                ac_timeout,              0},
        {EV_TIMEOUT_PERIODIC,       ac_timeout,              0},
        {EV_STOPPED,                0,                       0},

        {EV_TREEDB_NODE_CREATED,    ac_authz_store_changed,  0},
        {EV_TREEDB_NODE_UPDATED,    ac_authz_store_changed,  0},
        {EV_TREEDB_NODE_DELETED,    ac_authz_store_changed,  0},
        {EV_TREEDB_NODE_LINKED,     ac_authz_store_changed,  0},
        {EV_TREEDB_NODE_UNLINKED,   ac_authz_store_changed,  0},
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
        {EV_MT_COMMAND_ANSWER,      EVF_PUBLIC_EVENT},
        {EV_TTY_DATA,               EVF_PUBLIC_EVENT},
        {EV_YUNO_STATS,             EVF_PUBLIC_EVENT},
        {EV_NODE_ALERTS,            EVF_PUBLIC_EVENT},
        {EV_LOG_ERRORS,             EVF_PUBLIC_EVENT},
        {EV_STORE_KEY_COPY,         EVF_PUBLIC_EVENT},
        {EV_STORE_KEY_KEPT,         EVF_PUBLIC_EVENT},
        {EV_NODE_ERRORS,            EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_MT_STATS_ANSWER,        EVF_PUBLIC_EVENT},
        {EV_WRITE_TTY,              0},

        {EV_TTY_OPEN,               EVF_PUBLIC_EVENT},
        {EV_TTY_CLOSE,              EVF_PUBLIC_EVENT},

        /*  What the agent answers to its own requests, relayed to who asked  */
        {EV_EDIT_CONFIG,            EVF_PUBLIC_EVENT},
        {EV_VIEW_CONFIG,            EVF_PUBLIC_EVENT},
        {EV_EDIT_YUNO_CONFIG,       EVF_PUBLIC_EVENT},
        {EV_VIEW_YUNO_CONFIG,       EVF_PUBLIC_EVENT},
        {EV_READ_JSON,              EVF_PUBLIC_EVENT},
        {EV_READ_FILE,              EVF_PUBLIC_EVENT},
        {EV_READ_BINARY_FILE,       EVF_PUBLIC_EVENT},

        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_TIMEOUT,                0},
        {EV_TIMEOUT_PERIODIC,       0},
        {EV_STOPPED,                0},

        {EV_TREEDB_NODE_CREATED,    0},
        {EV_TREEDB_NODE_UPDATED,    0},
        {EV_TREEDB_NODE_DELETED,    0},
        {EV_TREEDB_NODE_LINKED,     0},
        {EV_TREEDB_NODE_UNLINKED,   0},

        /*  What a user may do changed: a client asks my-permissions again  */
        {EV_PERMISSIONS_CHANGED,    EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},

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
        authz_table,
        command_table,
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
PUBLIC int register_c_controlcenter(void)
{
    return create_gclass(C_CONTROLCENTER);
}
