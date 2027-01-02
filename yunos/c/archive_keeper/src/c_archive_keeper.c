/***********************************************************************
 *          c_archive_keeper.c
 *          Archive_keeper GClass.
 *
 *          Keep the batches of timeranger2 archives that archive_senders
 *          ship
 *
 *          The other end of the "native" transport of archive_sender (see
 *          its README.md for the frames). Each channel of the C_IOGATE
 *          named by `input_service` (C_TCP_S -> C_CHANNEL -> C_PROT_TCP4H
 *          -> C_TCP, TLS with a tcps:// url) is one sender, with at most
 *          one batch in flight. A batch is kept at
 *
 *              <backup_directory>/<node>/<database>/<topic>/<key>/<batch>/
 *
 *          It is written aside, in .part-<batch> next to it, and hashed as
 *          it arrives (the files in their order). It is renamed when every
 *          file has its size and the sha256 that the "end" declares, and is
 *          fsync'ed, with every directory above it up to backup_directory
 *          (the begin may have created them): a name without the '.' is a
 *          whole batch. Only then
 *          "stored" is answered, and only that removes the batch at the
 *          sender.
 *
 *          One batch is in flight on one channel at a time: a begin of a
 *          batch that another channel is receiving is refused, so a
 *          .part-<batch> is never written by two sessions (the second one
 *          used to remove the first's and the first answered "stored" for
 *          files it had not written). Unless that channel has sent nothing
 *          for `stale_session_timeout`: then it is a sender gone without a
 *          close (a half-open connection, which the keepalive of the
 *          system ends later, or never when its machine still answers), its
 *          batch is taken over by the new begin and the channel dropped.
 *          With no other begin, a timer drops it a little later. A channel
 *          with nothing on its way is silent too, and it is not touched. What
 *          counts is the bytes that arrive, not the whole frames: a slow link
 *          can take longer than that for one frame.
 *
 *          A begin must fit in the free space with the bytes that the
 *          batches in flight still have to write: those are reserved. So
 *          every begin drops every channel silent for
 *          `stale_session_timeout`, whatever its batch, and frees what it
 *          reserved (a half-open channel whose batch was never begun again
 *          used to reserve it for ever, and a peer that declared the free
 *          space and sent nothing made every begin of every node "not
 *          fit"). A channel that keeps sending, however slowly, keeps its
 *          batch and its reservation: there is no deadline for a whole
 *          batch, because a slow link may need hours for a big one. Such a
 *          channel is an allowed sender (with a certificate, of its own
 *          node only), which could fill the backup with real batches as
 *          well.
 *
 *          A batch that is already there is "stored" when its end comes
 *          (a sender that crashed between the answer and its removal ships
 *          it again), and only if the batch here has the files, the sizes
 *          and the sha256 of what arrived: it is hashed again to know, in
 *          slices of SLICE_MS (EV_COMPARE_BATCH, to itself). A
 *          batch of the same name with other content is kept, and the one
 *          that arrived is refused: a peer that wrote a batch of that name
 *          first does not make the real sender remove its own.
 *
 *          Everything in a frame is the peer's: a name that is not one
 *          plain name (empty, hidden, with a '/', too long), data out of
 *          its place, of a file before the ones before it are whole, or
 *          beyond the size declared, an end without a sha256 per file or
 *          with one that is not of what arrived, is refused with a WARNING,
 *          and the batch aside is removed. `allowed_nodes` is required
 *          (["*"]: any node, said on purpose).
 *
 *          Mutual TLS binds the node: with `require_client_certificate`
 *          (the default) the node a begin names must be the cn, or a DNS
 *          name, of the client certificate of its channel, verified against
 *          the CA of the C_TCP_S (`ssl_trusted_certificate`, with
 *          "ssl_verify_mode": "required"). C_TCP gives it in its
 *          EV_CONNECTED (`peer_cert`), which reaches here as EV_ON_OPEN.
 *          A channel without one is refused everything: a peer cannot
 *          write, nor make fail, the batches of a node it is not.
 *
 *          The copies of the stores (`copies_directory`): the frames "copy-..."
 *          come by the same channels, and the same rules say what node a
 *          channel is. A child, C_COPY_KEEPER, does the rest. The live
 *          replicas (`replicas_directory`), with the frames "replica-...", are
 *          the same with C_REPLICA_KEEPER. A keeper can take any of the three.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include "c_archive_keeper.h"
#include "c_copy_keeper.h"
#include "c_replica_keeper.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MAX_LOG_DUMP_SIZE   (256)   // Cap the data dump added to logs, for very large frames
#define HASH_READ_SIZE      (65536) // bytes read at a time to hash a batch that is here already
#define SLICE_MS            5       // of that hash, in each turn of the loop
#define HEAR_MS             1000    // a silent channel is heard once more: this loop can have been busy

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  The two things that a child keeps
 */
typedef struct {
    hgobj gobj_keeper;          // NULL: it has no directory for them
    const char *what;           // the field of a frame that names one of them
    const char *begin;
    const char *refused;
    gobj_event_t event;
    const char *bytes_received; // attribute
    const char *no_directory;
} kept_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void discard_session(hgobj gobj, const char *channel, BOOL remove_aside);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE BOOL is_same_directory(const char *path1, const char *path2);
PRIVATE BOOL is_directory_inside(const char *path, const char *of);
PRIVATE void end_compared(hgobj gobj, const char *channel, BOOL same);
PRIVATE void post_compare(hgobj gobj);
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_sessions(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_copies(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_replicas(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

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

PRIVATE sdata_desc_t pm_list_copies[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    0,              "",         "Only the copies of this node"),
SDATAPM (DTP_STRING,    "copy_name",    0,              "",         "Only the copies of the stores and directories with this name"),
SDATAPM (DTP_BOOLEAN,   "newest",       0,              "0",        "One row for each store and directory: its newest copy, with how many there are (copies, damaged_copies)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_check_copy[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    SDF_REQUIRED,   0,          "The node of the copy"),
SDATAPM (DTP_STRING,    "copy_name",    SDF_REQUIRED,   0,          "The database of the store, or the name of the directory"),
SDATAPM (DTP_STRING,    "copy_id",      0,              "",         "The copy. Empty: the newest one"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_copy[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    SDF_REQUIRED,   0,          "The node of the copy"),
SDATAPM (DTP_STRING,    "copy_name",    SDF_REQUIRED,   0,          "The database of the store, or the name of the directory"),
SDATAPM (DTP_STRING,    "copy_id",      SDF_REQUIRED,   0,          "The copy, also one that is arriving"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_test_restore[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    SDF_REQUIRED,   0,          "The node of the copy"),
SDATAPM (DTP_STRING,    "copy_name",    SDF_REQUIRED,   0,          "The database of the store, or the name of the directory"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_list_replicas[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", 0,              "",         "Only the replicas of this node"),
SDATAPM (DTP_STRING,    "replica_name", 0,              "",         "Only the replicas of the stores with this name"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_check_replica[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", SDF_REQUIRED,   0,          "The node of the replica"),
SDATAPM (DTP_STRING,    "replica_name", SDF_REQUIRED,   0,          "The database of the store"),
SDATAPM (DTP_BOOLEAN,   "repair",       0,              "0",        "What differs comes again from the store. Without it a difference is only said: the damaged disk can be the one of the store"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_promote_replica[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", SDF_REQUIRED,   0,          "The node of the replicas"),
SDATAPM (DTP_STRING,    "replica_names",SDF_REQUIRED,   0,          "The replicas of ALL the stores of the yuno, with commas between them, or *: all the ones of the node"),
SDATAPM (DTP_BOOLEAN,   "dry",          0,              "0",        "Only say what cannot be promoted: nothing changes"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_replica[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", SDF_REQUIRED,   0,          "The node of the replica"),
SDATAPM (DTP_STRING,    "replica_name", SDF_REQUIRED,   0,          "The database of the store"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              "0",        "Delete it also when its node is not connected: it can be the only good data of the store. A promoted one needs it only when its directory has more files"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATACM2 (DTP_SCHEMA,   "list-sessions",    SDF_AUTHZ_X,        0,              0,              cmd_list_sessions,"The batches being received, one per channel"),
SDATACM2 (DTP_SCHEMA,   "list-copies",      SDF_AUTHZ_X,        0,              pm_list_copies, cmd_copies,     "The copies of the stores and directories of each node, whole or arriving, and the expected ones that never came"),
SDATACM2 (DTP_SCHEMA,   "check-copy",       SDF_AUTHZ_X,        0,              pm_check_copy,  cmd_copies,     "Read a copy again, in the background, and compare each file with what arrived. The result is in list-copies"),
SDATACM2 (DTP_SCHEMA,   "delete-copy",      SDF_AUTHZ_X,        0,              pm_delete_copy, cmd_copies,     "Delete a copy, also one that is arriving. The other copies keep their files"),
SDATACM2 (DTP_SCHEMA,   "test-restore",     SDF_AUTHZ_X,        0,              pm_test_restore,cmd_copies,     "Restore the newest copy of a store or directory in restore_test_directory, compare it, read the records of the store, and remove it, in the background. The result is in list-copies"),
SDATACM2 (DTP_SCHEMA,   "list-replicas",    SDF_AUTHZ_X,        0,              pm_list_replicas,cmd_replicas,  "The live replicas of the stores of each node, what can be missing in each one, and the expected ones that never came"),
SDATACM2 (DTP_SCHEMA,   "check-replica",    SDF_AUTHZ_X,        0,              pm_check_replica,cmd_replicas,  "Compare the bytes of a replica with the ones of its store, in the background: each node reads its own disk. The result is in list-replicas"),
SDATACM2 (DTP_SCHEMA,   "promote-replica",  SDF_AUTHZ_X,        0,              pm_promote_replica,cmd_replicas,"The replicas of a yuno take the place of its stores, all of them or none, each one in its directory of promoted_directories. The keeper takes no more of those stores. Its end is in list-replicas"),
SDATACM2 (DTP_SCHEMA,   "delete-replica",   SDF_AUTHZ_X,        0,              pm_delete_replica,cmd_replicas,"Delete a replica: if its node brings it again, it begins from zero. Of one that was promoted, only forget it: its store stays"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_STRING,  "backup_directory", SDF_RD,             "",         "Absolute directory where the batches are kept: <backup_directory>/<node>/<database>/<topic>/<key>/<batch>/. Empty, with a copies_directory or a replicas_directory: no batch is taken"),
SDATA (DTP_STRING,  "copies_directory", SDF_RD,             "",         "Absolute directory where the copies of the stores and directories are kept: <copies_directory>/<node>/<name>/<copy_id>/, another one than backup_directory. Empty: no copy is taken"),
SDATA (DTP_INTEGER, "copies_kept",      SDF_RD,             "3",        "Copies kept of each store or directory: a new one that is whole removes the oldest ones. The files that did not change are the same file in all of them. Two at least when a store names records of another one. 0: all of them"),
SDATA (DTP_INTEGER, "min_kept_days",    SDF_RD,             "2",        "Days, since it arrived, that a copy stays and does not count for copies_kept: a node that sends bad copies one behind another does not remove the good ones in those days. 0: every copy counts"),
SDATA (DTP_INTEGER, "min_free_percent", SDF_RD,             "10",       "Percent of the disk of copies_directory that must be free after a copy. One that leaves less is refused, with the alert copies_disk_low. The same with the bytes of a replica in the disk of replicas_directory, with the alert replica_failed"),
SDATA (DTP_INTEGER, "max_sources_per_node", SDF_RD,         "200",      "Stores and directories that a node can have in copies_directory, and stores in replicas_directory: the first copy, or the replica, of one more is refused. 0: no limit"),
SDATA (DTP_DICT,    "expected_copies",  SDF_RD,             "{}",       "The copies that must come, {\"<node>\": {\"<name>\": <hours>}}: when the newest copy is older than those hours, or there is none, the alert copy_late"),
SDATA (DTP_INTEGER, "check_days",       SDF_RD,             "30",       "Days after which the newest copy of each store or directory is read again and compared with what arrived. A damaged file raises the alert copy_damaged. The bytes of each replica are compared with the ones of its store too, with the alert replica_differs. 0: never"),
SDATA (DTP_INTEGER, "restore_test_days", SDF_RD,            "0",        "Days after which the newest copy of each store or directory is restored in restore_test_directory, in a test that leaves nothing. A copy that is not good raises the alert restore_failed. 0: only with test-restore"),
SDATA (DTP_STRING,  "restore_test_directory", SDF_RD,       "",         "Absolute directory where a test restores a copy, one at a time, out of copies_directory. Its disk needs room for the biggest copy, and min_free_percent is asked for too. Empty: no copy is tested"),
SDATA (DTP_INTEGER, "restore_test_timeout", SDF_RD,         "86400",    "Seconds that a test can take: then it is killed, and restore_state is not_done. 0: no limit"),
SDATA (DTP_STRING,  "tr2restore_path",  SDF_RD,             "/yuneta/bin/tr2restore", "The program that restores the copies of the tests"),
SDATA (DTP_STRING,  "replicas_directory", SDF_RD,           "",         "Absolute directory where the live replicas of the stores are kept: <replicas_directory>/<node>/<name>/, another one than the two before. Empty: no replica is taken"),
SDATA (DTP_DICT,    "expected_replicas", SDF_RD,            "{}",       "The replicas that must come, {\"<node>\": {\"<name>\": <seconds>}}: when what the store wrote in more than those last seconds can be missing in its replica, the alert replica_late"),
SDATA (DTP_DICT,    "promoted_directories", SDF_RD,         "{}",       "Where the store of each replica goes with promote-replica, {\"<node>\": {\"<name>\": \"<absolute path>\"}}: a directory that is not there, in the disk of replicas_directory and out of it"),
SDATA (DTP_LIST,    "allowed_nodes",    SDF_RD,             "[]",       "The node names whose batches are taken, [\"*\"] any. Required: empty, nothing is received"),
SDATA (DTP_STRING,  "input_service",    SDF_RD,             "__input_side__", "The C_IOGATE service whose channels are the archive_senders"),
SDATA (DTP_INTEGER, "max_files",        SDF_RD,             "100000",   "Most files a batch may declare (the first archive of an hourly topic holds two files per hour)"),
SDATA (DTP_INTEGER, "stale_session_timeout", SDF_RD,        "60000",    "Milliseconds without a frame after which a channel with a batch or a copy on its way is dropped: its reserved space is free again, and another channel can bring the same. 0: never"),
SDATA (DTP_BOOLEAN, "require_client_certificate", SDF_RD,   "1",        "The node of a batch must be the cn or a DNS name of the verified client certificate of its channel (mutual TLS). FALSE: the node is the claim of the sender, said on purpose"),

SDATA (DTP_INTEGER, "batches_stored",   SDF_RD|SDF_STATS,   "0",        "Batches received whole"),
SDATA (DTP_INTEGER, "bytes_stored",     SDF_RD|SDF_STATS,   "0",        "Bytes of the batches received whole"),
SDATA (DTP_INTEGER, "batches_already",  SDF_RD|SDF_STATS,   "0",        "Batches offered that were already here (answered stored)"),
SDATA (DTP_INTEGER, "batches_refused",  SDF_RD|SDF_STATS,   "0",        "Batches refused (logged)"),
SDATA (DTP_INTEGER, "copies_stored",    SDF_RD|SDF_STATS,   "0",        "Copies that are whole here, also the ones offered that were here already"),
SDATA (DTP_INTEGER, "copies_refused",   SDF_RD|SDF_STATS,   "0",        "Copies refused (logged)"),
SDATA (DTP_INTEGER, "copies_bytes_received",SDF_RD|SDF_STATS,"0",       "Bytes of the files of copies received"),
SDATA (DTP_INTEGER, "replicas_refused", SDF_RD|SDF_STATS,   "0",        "Times that a replica was refused (logged)"),
SDATA (DTP_INTEGER, "replicas_bytes_received",SDF_RD|SDF_STATS,"0",     "Bytes of the replicas received"),

SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_BATCHES   = 0x0001,
    TRACE_FRAMES    = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"batches",         "Trace the batches begun, stored and refused"},
{"frames",          "Trace the frames to and from the archive_senders"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;                // of the silent channels
    hgobj gobj_input_side;
    hgobj gobj_copy_keeper;     // NULL: no copies_directory
    hgobj gobj_replica_keeper;  // NULL: no replicas_directory
    char backup_directory[PATH_MAX];
    json_int_t max_files;
    json_int_t stale_session_timeout;

    /*
     *  channel name -> {node, batch, aside, final, files: [{name, size, written, sha256}],
     *  file, fd, hash, channel_gobj, idle, remaining}: `file` the one being written,
     *  `hash` its sha256_ctx_t (gbmem), `idle` the msectimer of its last bytes,
     *  `rx_bytes` the ones of its link then,
     *  `remaining` the bytes not written yet. `silent`: its time is over, and it
     *  goes if nothing is heard in HEAR_MS. After its end, with a batch of its name
     *  here: `compare` [{path, sha256}], and `compare_at` the one that is hashed
     */
    json_t *jn_sessions;
    json_t *jn_comparing;       // the channels whose batch is compared, in their turns
    BOOL compare_posted;

    /*
     *  channel name -> the batch last refused on it: the frames of it that
     *  were already on their way are answered, not counted nor logged again
     */
    json_t *jn_refused;

    /*
     *  channel name -> the peer_cert of its EV_ON_OPEN (only a channel whose
     *  peer presented a certificate)
     */
    json_t *jn_peers;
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    priv->jn_sessions = json_object();
    priv->jn_comparing = json_array();
    priv->jn_peers = json_object();
    priv->jn_refused = json_object();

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
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(max_files,             gobj_read_integer_attr)
    SET_PRIV(stale_session_timeout, gobj_read_integer_attr)

    const char *copies_directory = gobj_read_str_attr(gobj, "copies_directory");
    if(!empty_string(copies_directory)) {
        priv->gobj_copy_keeper = gobj_create_pure_child(
            gobj_name(gobj),
            C_COPY_KEEPER,
            json_pack("{s:s, s:[s, s], s:I, s:I, s:I, s:I, s:O, s:I, s:I, s:s, s:I, s:s, s:I}",
                "copies_directory", copies_directory,
                "other_directories",
                    gobj_read_str_attr(gobj, "backup_directory"),
                    gobj_read_str_attr(gobj, "replicas_directory"),
                "copies_kept", gobj_read_integer_attr(gobj, "copies_kept"),
                "min_kept_days", gobj_read_integer_attr(gobj, "min_kept_days"),
                "min_free_percent", gobj_read_integer_attr(gobj, "min_free_percent"),
                "max_sources_per_node", gobj_read_integer_attr(gobj, "max_sources_per_node"),
                "expected_copies", gobj_read_json_attr(gobj, "expected_copies"),
                "check_days", gobj_read_integer_attr(gobj, "check_days"),
                "restore_test_days", gobj_read_integer_attr(gobj, "restore_test_days"),
                "restore_test_directory", gobj_read_str_attr(gobj, "restore_test_directory"),
                "restore_test_timeout", gobj_read_integer_attr(gobj, "restore_test_timeout"),
                "tr2restore_path", gobj_read_str_attr(gobj, "tr2restore_path"),
                "stale_session_timeout", priv->stale_session_timeout
            ),
            gobj
        );
    }
    const char *replicas_directory = gobj_read_str_attr(gobj, "replicas_directory");
    if(!empty_string(replicas_directory)) {
        priv->gobj_replica_keeper = gobj_create_pure_child(
            gobj_name(gobj),
            C_REPLICA_KEEPER,
            json_pack("{s:s, s:O, s:O, s:I, s:I, s:I, s:I}",
                "replicas_directory", replicas_directory,
                "promoted_directories", gobj_read_json_attr(gobj, "promoted_directories"),
                "expected_replicas", gobj_read_json_attr(gobj, "expected_replicas"),
                "check_days", gobj_read_integer_attr(gobj, "check_days"),
                "min_free_percent", gobj_read_integer_attr(gobj, "min_free_percent"),
                "max_sources_per_node", gobj_read_integer_attr(gobj, "max_sources_per_node"),
                "stale_session_timeout", priv->stale_session_timeout
            ),
            gobj
        );
    }
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *channel; json_t *jn_session; void *tmp;
    json_object_foreach_safe(priv->jn_sessions, tmp, channel, jn_session) {
        discard_session(gobj, channel, FALSE);
    }
    JSON_DECREF(priv->jn_sessions)
    JSON_DECREF(priv->jn_comparing)
    JSON_DECREF(priv->jn_peers)
    JSON_DECREF(priv->jn_refused)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *backup_directory = gobj_read_str_attr(gobj, "backup_directory");
    if(!empty_string(backup_directory) &&
            !build_path(priv->backup_directory, sizeof(priv->backup_directory), backup_directory, NULL)) {
        return -1;  // Error already logged
    }
    if(empty_string(backup_directory)? !priv->gobj_copy_keeper && !priv->gobj_replica_keeper: backup_directory[0] != '/') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "backup_directory must be an absolute path: NOTHING received",
            "backup_directory", "%s", backup_directory,
            NULL
        );
        return -1;
    }
    const char *directories[] = {
        backup_directory,
        gobj_read_str_attr(gobj, "copies_directory"),
        gobj_read_str_attr(gobj, "replicas_directory")
    };
    for(size_t i = 0; i < ARRAY_SIZE(directories); i++) {
        // two paths of one directory are seen when it is there
        if(!empty_string(directories[i]) && directories[i][0] == '/' && !is_directory(directories[i])) {
            if(mkrdir(directories[i], 02770) < 0) {
                return -1;  // Error already logged
            }
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "A directory of this keeper was not there, and now it is there and empty. If this is not the first start, is its disk mounted?",
                "directory",    "%s", directories[i],
                NULL
            );
        }
    }
    for(size_t i = 0; i < ARRAY_SIZE(directories); i++) {
        const char *other = directories[(i + 1) % ARRAY_SIZE(directories)];
        if(is_same_directory(directories[i], other)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "The directories of the batches, of the copies and of the replicas must be different ones: NOTHING received",
                "directory",    "%s", directories[i],
                "the_same",     "%s", other,
                NULL
            );
            return -1;
        }
        const char *inside = is_directory_inside(directories[i], other)? directories[i]:
            is_directory_inside(other, directories[i])? other: NULL;
        if(inside) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "The directories of the batches, of the copies and of the replicas cannot be one inside another: NOTHING received",
                "directory",    "%s", inside,
                "is_inside",    "%s", inside == other? directories[i] : other,
                NULL
            );
            return -1;
        }
    }

    if(json_array_size(gobj_read_json_attr(gobj, "allowed_nodes")) == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "allowed_nodes is empty: NOTHING received. Name the nodes, or [\"*\"] for any",
            NULL
        );
        return -1;
    }

    const char *input_service = gobj_read_str_attr(gobj, "input_service");
    priv->gobj_input_side = gobj_find_service(input_service, FALSE);
    if(!priv->gobj_input_side) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The input service is not there: NOTHING received",
            "input_service", "%s", input_service,
            NULL
        );
        return -1;
    }
    gobj_subscribe_event(priv->gobj_input_side, 0, 0, gobj);
    int ret = 0;
    if(priv->gobj_copy_keeper) {
        ret += gobj_start(priv->gobj_copy_keeper);
    }
    if(priv->gobj_replica_keeper) {
        ret += gobj_start(priv->gobj_replica_keeper);
    }
    return ret;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    if(priv->gobj_input_side) {
        gobj_unsubscribe_event(priv->gobj_input_side, 0, 0, gobj);
        priv->gobj_input_side = 0;
    }
    if(priv->gobj_copy_keeper && gobj_is_running(priv->gobj_copy_keeper)) {
        gobj_stop(priv->gobj_copy_keeper);
    }
    if(priv->gobj_replica_keeper && gobj_is_running(priv->gobj_replica_keeper)) {
        gobj_stop(priv->gobj_replica_keeper);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_input_side) {
        return -1;  // Error already logged, in mt_start
    }
    if(priv->gobj_copy_keeper) {
        gobj_play(priv->gobj_copy_keeper);
    }
    if(priv->gobj_replica_keeper) {
        gobj_play(priv->gobj_replica_keeper);
    }
    gobj_start_tree(priv->gobj_input_side);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_input_side) {
        gobj_stop_tree(priv->gobj_input_side);
    }
    if(priv->gobj_copy_keeper && gobj_is_playing(priv->gobj_copy_keeper)) {
        gobj_pause(priv->gobj_copy_keeper);
    }
    if(priv->gobj_replica_keeper && gobj_is_playing(priv->gobj_replica_keeper)) {
        gobj_pause(priv->gobj_replica_keeper);
    }
    const char *channel; json_t *jn_session; void *tmp;
    json_object_foreach_safe(priv->jn_sessions, tmp, channel, jn_session) {
        discard_session(gobj, channel, TRUE);
    }
    json_array_clear(priv->jn_comparing);
    clear_timeout(priv->timer);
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
    /*
     *  The authzs doc is a LIST: it goes in `jn_data`, never in
     *  `jn_comment`, which must be a json string -- the client reads it
     *  with kw_get_str(). And a command handler must always come back
     *  through msg_iev_build_response(): it is what sets `__md_iev__`
     *  back, and an answer without it never reaches the requester.
     */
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
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_sessions(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *list = json_array();
    const char *channel; json_t *jn_session;
    json_object_foreach(priv->jn_sessions, channel, jn_session) {
        json_t *peer = json_object_get(priv->jn_peers, channel);
        json_array_append_new(list, json_pack("{s:s, s:s, s:O, s:O, s:O}",
            "channel", channel,
            "client_cert_cn", peer? kw_get_str(gobj, peer, "cn", "", 0) : "",
            "node", json_object_get(jn_session, "node"),
            "batch", json_object_get(jn_session, "batch"),
            "files", json_object_get(jn_session, "files")
        ));
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        list,
        kw  // owned
    );
}

/***************************************************************************
 *  The commands of the copies are of C_COPY_KEEPER
 ***************************************************************************/
PRIVATE json_t *cmd_copies(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_copy_keeper) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: this keeper takes no copies, it has no copies_directory", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    return gobj_command(priv->gobj_copy_keeper, cmd, kw, src);
}

/***************************************************************************
 *  The commands of the replicas are of C_REPLICA_KEEPER
 ***************************************************************************/
PRIVATE json_t *cmd_replicas(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_replica_keeper) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: this keeper takes no replicas, it has no replicas_directory", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    return gobj_command(priv->gobj_replica_keeper, cmd, kw, src);
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  One plain name: not empty, not hidden, no '/', not too long
 ***************************************************************************/
PRIVATE BOOL is_plain_name(const char *name)
{
    if(!name || !*name || name[0] == '.' || strchr(name, '/') || strlen(name) > NAME_MAX) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The same directory can have two paths
 ***************************************************************************/
PRIVATE BOOL is_same_directory(const char *path1, const char *path2)
{
    struct stat st1;
    struct stat st2;
    if(empty_string(path1) || empty_string(path2)) {
        return FALSE;
    }
    if(strcmp(path1, path2) == 0) {
        return TRUE;
    }
    return (stat(path1, &st1) == 0 && stat(path2, &st2) == 0 &&
        st1.st_dev == st2.st_dev && st1.st_ino == st2.st_ino)? TRUE: FALSE;
}

/***************************************************************************
 *  Is `path` below `of`? The two are there
 ***************************************************************************/
PRIVATE BOOL is_directory_inside(const char *path, const char *of)
{
    char real[PATH_MAX];
    char real_of[PATH_MAX];
    if(empty_string(path) || empty_string(of) || !realpath(path, real) || !realpath(of, real_of)) {
        return FALSE;
    }
    size_t len = strlen(real_of);
    return (strncmp(real, real_of, len) == 0 && (real[len] == '/' || strcmp(real_of, "/") == 0))? TRUE: FALSE;
}

/***************************************************************************
 *  <database>/<topic>/<key>/<batch>, four plain names
 ***************************************************************************/
PRIVATE BOOL is_batch_path(const char *relpath)
{
    if(!relpath) {
        return FALSE;
    }
    char bf[PATH_MAX];
    if(snprintf(bf, sizeof(bf), "%s", relpath) >= (int)sizeof(bf)) {
        return FALSE;
    }
    int parts = 0;
    char *save = NULL;
    if(!bf[0] || bf[0] == '/' || bf[strlen(bf) - 1] == '/' || strstr(bf, "//")) {
        return FALSE;
    }
    for(char *p = strtok_r(bf, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
        if(!is_plain_name(p)) {
            return FALSE;
        }
        parts++;
    }
    return parts == 4;
}

/***************************************************************************
 *  The files of a batch that is here, when they have the names and the sizes of
 *  `files` ([{name, size, sha256}]) and there is no other: [{path, sha256}],
 *  yours. NULL: it is another batch, or it cannot be read (logged)
 ***************************************************************************/
PRIVATE json_t *files_to_compare(hgobj gobj, const char *path, json_t *files)
{
    DIR *dir = opendir(path);
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the directory of a batch that is here",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }
    json_t *jn_declared = json_object();    // name -> its file
    size_t idx; json_t *jn_file;
    json_array_foreach(files, idx, jn_file) {
        json_object_set(jn_declared, json_string_value(json_object_get(jn_file, "name")), jn_file);
    }
    json_t *jn_here = json_array();
    struct dirent *entry;
    BOOL same = TRUE;
    while(same && (entry = readdir(dir)) != NULL) {
        if(entry->d_name[0] == '.') {
            continue;
        }
        char file[PATH_MAX];
        struct stat st;
        json_t *declared = json_object_get(jn_declared, entry->d_name);
        if(!declared ||
                !build_path(file, sizeof(file), path, entry->d_name, NULL) ||
                stat(file, &st) < 0 || !S_ISREG(st.st_mode) ||
                (json_int_t)st.st_size != json_integer_value(json_object_get(declared, "size"))) {
            same = FALSE;
        } else {
            json_array_append_new(jn_here, json_pack("{s:s, s:s}",
                "path", file,
                "sha256", json_string_value(json_object_get(declared, "sha256"))
            ));
        }
    }
    closedir(dir);
    JSON_DECREF(jn_declared)
    if(!same || json_array_size(jn_here) != json_array_size(files)) {
        JSON_DECREF(jn_here)
    }
    return jn_here;
}

/***************************************************************************
 *  A slice of the hash of the files of a batch that is here. Return TRUE: it
 *  goes on. FALSE: it is over, and `same` says if they are the ones that arrived
 ***************************************************************************/
PRIVATE BOOL compare_slice(hgobj gobj, json_t *jn_session, BOOL *same)
{
    sha256_ctx_t *hash = (sha256_ctx_t *)(size_t)json_integer_value(json_object_get(jn_session, "hash"));
    json_t *jn_compare = json_object_get(jn_session, "compare");
    json_int_t at = json_integer_value(json_object_get(jn_session, "compare_at"));
    int fd = (int)json_integer_value(json_object_get(jn_session, "fd"));
    *same = FALSE;
    char *bf = gbmem_malloc(HASH_READ_SIZE);
    if(!bf) {
        return FALSE;   // Error already logged
    }
    BOOL goes_on = TRUE;
    uint64_t t_slice = start_msectimer(SLICE_MS);
    while(goes_on && !test_msectimer(t_slice)) {
        json_t *jn_file = json_array_get(jn_compare, (size_t)at);
        if(!jn_file) {
            *same = TRUE;
            goes_on = FALSE;
            break;
        }
        const char *path = json_string_value(json_object_get(jn_file, "path"));
        if(fd < 0) {
            sha256_init(hash);
            fd = open(path, O_RDONLY|O_CLOEXEC);
        }
        ssize_t got = fd < 0? -1: read(fd, bf, HASH_READ_SIZE);
        if(got > 0) {
            sha256_update(hash, bf, (size_t)got);
        } else if(got < 0 && errno != EINTR) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read a file of a batch to hash it",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            goes_on = FALSE;    // not the same either
        } else if(got == 0) {
            char hex[SHA256_HEX_LEN + 1];
            close(fd);
            fd = -1;
            at++;
            sha256_final_hex(hash, hex, sizeof(hex));
            goes_on = strcmp(hex, json_string_value(json_object_get(jn_file, "sha256"))) == 0? TRUE: FALSE;
        }
    }
    GBMEM_FREE(bf)
    json_object_set_new(jn_session, "fd", json_integer(fd));    // discard_session() closes it
    json_object_set_new(jn_session, "compare_at", json_integer(at));
    return goes_on;
}

/***************************************************************************
 *  64 lowercase hex chars
 ***************************************************************************/
PRIVATE BOOL is_sha256_hex(const char *s)
{
    if(!s || strlen(s) != SHA256_HEX_LEN) {
        return FALSE;
    }
    for(const char *p = s; *p; p++) {
        if(!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The file being written is whole: its sha256, and the hash starts again
 ***************************************************************************/
PRIVATE void close_hashed_file(json_t *jn_session)
{
    sha256_ctx_t *hash = (sha256_ctx_t *)(size_t)json_integer_value(json_object_get(jn_session, "hash"));
    json_int_t cur = json_integer_value(json_object_get(jn_session, "file"));
    if(cur >= 0) {
        char hex[SHA256_HEX_LEN + 1];
        sha256_final_hex(hash, hex, sizeof(hex));
        json_object_set_new(
            json_array_get(json_object_get(jn_session, "files"), (size_t)cur),
            "sha256",
            json_string(hex)
        );
    }
    sha256_init(hash);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int fsync_path(hgobj gobj, const char *path, BOOL directory)
{
    int fd = open(path, (directory? O_RDONLY|O_DIRECTORY : O_WRONLY)|O_CLOEXEC);
    if(fd < 0 || fsync(fd) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "fsync() FAILED",
            "path",         "%s", path,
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
    return 0;
}

/***************************************************************************
 *  The directories above a batch, up to backup_directory: the entry of the
 *  batch in its key, and each level that a begin may have created in its
 *  parent. A batch is not durable while one of them may be lost
 ***************************************************************************/
PRIVATE int fsync_ancestors(hgobj gobj, const char *final)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", final);
    size_t base_len = strlen(priv->backup_directory);
    while(strlen(dir) > base_len) {
        char *slash = strrchr(dir, '/');
        if(!slash || (size_t)(slash - dir) < base_len) {
            break;
        }
        *slash = 0;
        if(fsync_path(gobj, dir, TRUE) < 0) {
            return -1;  // Error already logged
        }
    }
    return 0;
}

/***************************************************************************
 *  A frame to a sender: compact json
 ***************************************************************************/
PRIVATE int send_answer(hgobj gobj, hgobj channel_gobj, json_t *jn_answer)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_FRAMES) {
        gobj_trace_json(gobj, jn_answer, "frame to an archive_sender");
    }
    gbuffer_t *gbuf = json2gbuf(0, jn_answer, JSON_COMPACT);    // jn_answer owned
    if(!gbuf) {
        return -1;  // Error already logged
    }
    if(!priv->gobj_input_side) {
        GBUFFER_DECREF(gbuf)
        return -1;  // stopping: nobody to answer
    }
    return gobj_send_event(
        priv->gobj_input_side,
        EV_SEND_MESSAGE,
        json_pack("{s:I, s:{s:I}}",
            "gbuffer", (json_int_t)(size_t)gbuf,
            "__temp__",
                "channel_gobj", (json_int_t)(size_t)channel_gobj
        ),
        gobj
    );
}

/***************************************************************************
 *  "refused": WARNING (the cause is the peer, or this disk: logged where it
 *  was seen), the batch aside removed. Once per batch: the frames of a batch
 *  just refused that the sender had already sent (its window) are answered,
 *  and are neither logged nor counted again
 ***************************************************************************/
PRIVATE int refuse(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    const char *batch,
    const char *reason
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *last_refused = json_string_value(json_object_get(priv->jn_refused, channel));
    BOOL echo = !json_object_get(priv->jn_sessions, channel) &&
        batch && last_refused && strcmp(batch, last_refused) == 0;
    if(!echo) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Batch refused",
            "channel",      "%s", channel,
            "batch",        "%s", batch? batch : "",
            "reason",       "%s", reason,
            NULL
        );
        gobj_write_integer_attr(gobj, "batches_refused",
            gobj_read_integer_attr(gobj, "batches_refused") + 1);
        json_object_set_new(priv->jn_refused, channel, json_string(batch? batch : ""));
    }
    discard_session(gobj, channel, TRUE);
    return send_answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:s}",
        "cmd", "refused",
        "batch", batch? batch : "",
        "msg", reason
    ));
}

/***************************************************************************
 *  The msectimer after which a session without frames is stale; 0 (never)
 *  with a stale_session_timeout of 0 or less
 ***************************************************************************/
PRIVATE uint64_t idle_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->stale_session_timeout <= 0) {
        return 0;
    }
    return start_msectimer((uint64_t)priv->stale_session_timeout);
}

/***************************************************************************
 *  The bytes that the transport of a channel received, of whole frames or not
 ***************************************************************************/
PRIVATE json_int_t bytes_of_link(hgobj channel_gobj)
{
    return gobj_has_bottom_attr(channel_gobj, "rxBytes")? gobj_read_integer_attr(channel_gobj, "rxBytes"): 0;
}

/***************************************************************************
 *  Something of a session was heard
 ***************************************************************************/
PRIVATE void not_silent(hgobj gobj, json_t *jn_session)
{
    hgobj channel_gobj = (hgobj)(size_t)json_integer_value(json_object_get(jn_session, "channel_gobj"));

    json_object_set_new(jn_session, "idle", json_integer((json_int_t)idle_timer(gobj)));
    json_object_set_new(jn_session, "rx_bytes", json_integer(bytes_of_link(channel_gobj)));
    json_object_del(jn_session, "silent");
}

/***************************************************************************
 *  Is the time of a session over? A slow link can take longer than that for
 *  one frame, and its bytes come
 ***************************************************************************/
PRIVATE BOOL is_silent(hgobj gobj, json_t *jn_session)
{
    if(!test_msectimer((uint64_t)json_integer_value(json_object_get(jn_session, "idle")))) {
        return FALSE;
    }
    hgobj channel_gobj = (hgobj)(size_t)json_integer_value(json_object_get(jn_session, "channel_gobj"));
    if(json_integer_value(json_object_get(jn_session, "rx_bytes")) != bytes_of_link(channel_gobj)) {
        not_silent(gobj, jn_session);
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Drop a channel that says nothing. `channel`: the one that brings the batch
 *  `same`, or another one. "": none, its time is over
 ***************************************************************************/
PRIVATE void drop_silent_channel(hgobj gobj, const char *stale_channel, const char *channel, BOOL same)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *stale_session = json_object_get(priv->jn_sessions, stale_channel);
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", same?
            "A batch in flight on a channel without frames for stale_session_timeout is taken over by another channel: the silent one is dropped" :
            "A channel without frames for stale_session_timeout is dropped: the space its batch in flight reserved is free again",
        "node",         "%s", kw_get_str(gobj, stale_session, "node", "", 0),
        "batch",        "%s", kw_get_str(gobj, stale_session, "batch", "", 0),
        "remaining",    "%ld", (long)kw_get_int(gobj, stale_session, "remaining", 0, 0),
        "channel",      "%s", channel,
        "stale_channel","%s", stale_channel,
        "stale_session_timeout", "%ld", (long)priv->stale_session_timeout,
        NULL
    );
    hgobj stale_gobj = (hgobj)(size_t)json_integer_value(
        json_object_get(stale_session, "channel_gobj")
    );
    discard_session(gobj, stale_channel, TRUE);
    gobj_send_event(stale_gobj, EV_DROP, 0, gobj);
}

/***************************************************************************
 *  The kernel of a sender that hangs goes on answering, so nobody closes its
 *  link. Only a channel with a batch on its way is looked at: a sender with
 *  nothing to send is silent too
 ***************************************************************************/
PRIVATE void look_at_silent_channels(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint64_t now = time_in_milliseconds_monotonic();
    uint64_t next = 0;
    json_t *jn_silent = json_array();
    const char *channel; json_t *jn_session;
    json_object_foreach(priv->jn_sessions, channel, jn_session) {
        BOOL silent = is_silent(gobj, jn_session);
        uint64_t idle = (uint64_t)json_integer_value(json_object_get(jn_session, "idle"));
        uint64_t left = 0;
        if(idle > 0 && !silent) {
            left = idle > now? idle - now: 1;
        } else if(silent && json_is_true(json_object_get(jn_session, "silent"))) {
            json_array_append_new(jn_silent, json_string(channel));
        } else if(silent) {
            json_object_set_new(jn_session, "silent", json_true());
            left = HEAR_MS;
        }
        if(left > 0) {
            next = next > 0? MIN(next, left): left;
        }
    }
    size_t idx; json_t *jn_channel;
    json_array_foreach(jn_silent, idx, jn_channel) {
        drop_silent_channel(gobj, json_string_value(jn_channel), "", FALSE);
    }
    JSON_DECREF(jn_silent)
    if(next > 0) {
        set_timeout(priv->timer, (json_int_t)next);
    }
}

/***************************************************************************
 *  A session ends: its file closed, and its batch aside removed if asked
 ***************************************************************************/
PRIVATE void discard_session(hgobj gobj, const char *channel, BOOL remove_aside)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_session = json_object_get(priv->jn_sessions, channel);
    if(!jn_session) {
        return;
    }
    int fd = (int)json_integer_value(json_object_get(jn_session, "fd"));
    if(fd >= 0) {
        close(fd);
    }
    sha256_ctx_t *hash = (sha256_ctx_t *)(size_t)json_integer_value(json_object_get(jn_session, "hash"));
    GBMEM_FREE(hash)
    const char *aside = json_string_value(json_object_get(jn_session, "aside"));
    if(remove_aside && aside && is_directory(aside)) {
        rmrdir(aside);  // a failure is logged by it, and it is wiped by the next begin
    }
    json_object_del(priv->jn_sessions, channel);
}

/***************************************************************************
 *  Can this channel bring things of that node? NULL: yes. Else, why not
 ***************************************************************************/
PRIVATE const char *refused_node(hgobj gobj, const char *channel, const char *node)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_plain_name(node)) {
        return "the node is not a plain name";
    }
    json_t *allowed = gobj_read_json_attr(gobj, "allowed_nodes");
    BOOL found = FALSE;
    size_t i; json_t *jn_node;
    json_array_foreach(allowed, i, jn_node) {
        const char *allowed_node = json_string_value(jn_node);
        if(allowed_node && (strcmp(allowed_node, "*") == 0 || strcmp(allowed_node, node) == 0)) {
            found = TRUE;
            break;
        }
    }
    if(!found) {
        return "the node is not in allowed_nodes";
    }
    if(!gobj_read_bool_attr(gobj, "require_client_certificate")) {
        return NULL;
    }
    json_t *peer = json_object_get(priv->jn_peers, channel);
    if(!peer || !json_is_true(json_object_get(peer, "verified"))) {
        return "no verified client certificate on this channel: the node cannot be bound to it";
    }
    const char *cn = json_string_value(json_object_get(peer, "cn"));
    BOOL bound = cn && strcmp(cn, node) == 0;
    size_t d; json_t *jn_dns;
    json_array_foreach(json_object_get(peer, "dns_names"), d, jn_dns) {
        if(!bound && json_string_value(jn_dns) && strcmp(json_string_value(jn_dns), node) == 0) {
            bound = TRUE;
        }
    }
    if(!bound) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "A sender names a node that is not the name of its client certificate",
            "channel",      "%s", channel,
            "node",         "%s", node,
            "cn",           "%s", cn? cn : "",
            "subject",      "%s", kw_get_str(gobj, peer, "subject", "", 0),
            NULL
        );
        return "the node is not the cn nor a DNS name of the client certificate";
    }
    return NULL;
}

/***************************************************************************
 *  "begin": a batch, aside, with its files created empty
 ***************************************************************************/
PRIVATE int on_begin(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    json_t *jn_msg
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *node = json_string_value(json_object_get(jn_msg, "node"));
    const char *batch = json_string_value(json_object_get(jn_msg, "batch"));
    json_t *files = json_object_get(jn_msg, "files");

    discard_session(gobj, channel, TRUE);   // a batch left by this channel goes
    json_object_del(priv->jn_refused, channel);

    if(!priv->backup_directory[0]) {
        return refuse(gobj, channel_gobj, channel, batch, "this keeper takes no batches, it has no backup_directory");
    }
    const char *refused = refused_node(gobj, channel, node);
    if(refused) {
        return refuse(gobj, channel_gobj, channel, batch, refused);
    }
    if(!is_batch_path(batch)) {
        return refuse(gobj, channel_gobj, channel, batch,
            "the batch is not <database>/<topic>/<key>/<batch> of plain names");
    }
    if(!json_is_array(files) || json_array_size(files) == 0 ||
            (json_int_t)json_array_size(files) > priv->max_files) {
        char reason[160];
        snprintf(reason, sizeof(reason),
            "the files are not a list of 1 to max_files (%ld files, max_files %ld)",
            (long)json_array_size(files), (long)priv->max_files
        );
        return refuse(gobj, channel_gobj, channel, batch, reason);
    }
    json_t *names = json_object();
    json_int_t total = 0;
    size_t idx; json_t *jn_file;
    json_array_foreach(files, idx, jn_file) {
        const char *name = json_string_value(json_object_get(jn_file, "name"));
        json_t *jn_size = json_object_get(jn_file, "size");
        if(!is_plain_name(name) || !json_is_integer(jn_size) || json_integer_value(jn_size) < 0 ||
                json_integer_value(jn_size) > INT64_MAX - total ||
                json_object_get(names, name)) {
            JSON_DECREF(names)
            return refuse(gobj, channel_gobj, channel, batch,
                "a file is not {name: a plain name, not repeated, size: >= 0}");
        }
        total += json_integer_value(jn_size);
        json_object_set_new(names, name, json_true());
    }
    JSON_DECREF(names)

    char final[PATH_MAX];
    if(!build_path(final, sizeof(final), priv->backup_directory, node, batch, NULL)) {
        return refuse(gobj, channel_gobj, channel, batch, "the path of the batch is too long");
    }
    char parent[PATH_MAX];
    char aside[PATH_MAX];
    char aside_name[NAME_MAX + 1];
    snprintf(parent, sizeof(parent), "%s", final);
    char *slash = strrchr(parent, '/');
    *slash = 0;
    if(snprintf(aside_name, sizeof(aside_name), ".part-%s", slash + 1) >= (int)sizeof(aside_name) ||
            !build_path(aside, sizeof(aside), parent, aside_name, NULL)) {
        return refuse(gobj, channel_gobj, channel, batch, "the name of the batch is too long");
    }

    /*
     *  A channel without frames for stale_session_timeout is a sender gone
     *  without a close (a half-open connection, see the file header):
     *  it is dropped, and the space its batch reserved is free again. If it
     *  was receiving this batch, the batch is taken over. Its .part- is of
     *  one session only: the batch in flight on a live channel is refused
     */
    json_t *jn_stale = json_object();   // channel -> TRUE if its batch is this one
    BOOL in_flight_here = FALSE;
    json_int_t in_flight_bytes = 0;
    const char *other_channel; json_t *other_session;
    json_object_foreach(priv->jn_sessions, other_channel, other_session) {
        BOOL same = strcmp(json_string_value(json_object_get(other_session, "final")), final) == 0;
        if(is_silent(gobj, other_session)) {
            json_object_set_new(jn_stale, other_channel, json_boolean(same));
        } else if(same) {
            in_flight_here = TRUE;
        } else {
            in_flight_bytes += json_integer_value(json_object_get(other_session, "remaining"));
        }
    }
    const char *stale_channel; json_t *jn_same;
    json_object_foreach(jn_stale, stale_channel, jn_same) {
        drop_silent_channel(gobj, stale_channel, channel, json_is_true(jn_same)? TRUE: FALSE);
    }
    JSON_DECREF(jn_stale)
    if(in_flight_here) {
        return refuse(gobj, channel_gobj, channel, batch, "the batch is in flight on another channel");
    }

    /*
     *  It must fit, with what the other batches in flight still have to write
     */
    struct statvfs st_fs;
    if(statvfs(priv->backup_directory, &st_fs) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "statvfs() of the backup_directory FAILED",
            "path",         "%s", priv->backup_directory,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be written here");
    }
    uint64_t free_bytes = (uint64_t)st_fs.f_bavail * (uint64_t)st_fs.f_frsize;
    if((uint64_t)total + (uint64_t)in_flight_bytes > free_bytes) {
        char reason[160];
        snprintf(reason, sizeof(reason),
            "the batch does not fit in the free space of the backup (%ld bytes, %lu free, %ld in flight)",
            (long)total, (unsigned long)free_bytes, (long)in_flight_bytes
        );
        return refuse(gobj, channel_gobj, channel, batch, reason);
    }
    if((!is_directory(parent) && mkrdir(parent, 02770) < 0) ||
            (is_directory(aside) && rmrdir(aside) < 0) ||
            mkrdir(aside, 02770) < 0) {
        // Error already logged
        return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be written here");
    }

    json_t *jn_files = json_array();
    json_array_foreach(files, idx, jn_file) {
        const char *name = json_string_value(json_object_get(jn_file, "name"));
        char path[PATH_MAX];
        int fd = -1;
        if(build_path(path, sizeof(path), aside, name, NULL)) {
            fd = open(path, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0660);
        }
        if(fd < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create a file of a batch",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            JSON_DECREF(jn_files)
            rmrdir(aside);
            return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be written here");
        }
        close(fd);
        json_array_append_new(jn_files, json_pack("{s:s, s:I, s:I}",
            "name", name,
            "size", json_integer_value(json_object_get(jn_file, "size")),
            "written", (json_int_t)0
        ));
    }

    sha256_ctx_t *hash = gbmem_malloc(sizeof(sha256_ctx_t));
    if(!hash) {
        // Error already logged
        JSON_DECREF(jn_files)
        rmrdir(aside);
        return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be written here");
    }
    sha256_init(hash);
    json_object_set_new(priv->jn_sessions, channel, json_pack("{s:s, s:s, s:s, s:s, s:o, s:i, s:i, s:I, s:I, s:I, s:I}",
        "node", node,
        "batch", batch,
        "aside", aside,
        "final", final,
        "files", jn_files,
        "file", -1,
        "fd", -1,
        "hash", (json_int_t)(size_t)hash,
        "channel_gobj", (json_int_t)(size_t)channel_gobj,
        "idle", (json_int_t)0,
        "remaining", total
    ));
    not_silent(gobj, json_object_get(priv->jn_sessions, channel));
    look_at_silent_channels(gobj);
    if(gobj_trace_level(gobj) & TRACE_BATCHES) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Batch begun",
            "node",         "%s", node,
            "batch",        "%s", batch,
            "files",        "%d", (int)json_array_size(jn_files),
            NULL
        );
    }
    return send_answer(gobj, channel_gobj, json_pack("{s:s, s:s}",
        "cmd", "begin-ack",
        "batch", batch
    ));
}

/***************************************************************************
 *  "data": bytes of one file, at the place it is written up to
 ***************************************************************************/
PRIVATE int on_data(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    json_t *jn_msg,
    const char *data,
    size_t len
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *batch = json_string_value(json_object_get(jn_msg, "batch"));
    json_t *jn_session = json_object_get(priv->jn_sessions, channel);
    if(!jn_session || !batch ||
            strcmp(batch, json_string_value(json_object_get(jn_session, "batch"))) != 0) {
        return refuse(gobj, channel_gobj, channel, batch, "data of a batch not begun");
    }
    if(json_object_get(jn_session, "compare")) {
        return refuse(gobj, channel_gobj, channel, batch, "data of a batch after its end");
    }
    json_t *jn_idx = json_object_get(jn_msg, "file");
    json_t *jn_offset = json_object_get(jn_msg, "offset");
    json_t *files = json_object_get(jn_session, "files");
    if(!json_is_integer(jn_idx) || !json_is_integer(jn_offset) ||
            json_integer_value(jn_idx) < 0 ||
            (size_t)json_integer_value(jn_idx) >= json_array_size(files)) {
        return refuse(gobj, channel_gobj, channel, batch, "data of no file of the batch");
    }
    json_int_t file_idx = json_integer_value(jn_idx);
    json_int_t offset = json_integer_value(jn_offset);
    json_t *jn_file = json_array_get(files, (size_t)file_idx);
    json_int_t size = json_integer_value(json_object_get(jn_file, "size"));
    json_int_t written = json_integer_value(json_object_get(jn_file, "written"));
    if(offset != written || offset + (json_int_t)len > size) {
        return refuse(gobj, channel_gobj, channel, batch,
            "data out of its place, or beyond the size of its file");
    }

    int fd = (int)json_integer_value(json_object_get(jn_session, "fd"));
    json_int_t cur = json_integer_value(json_object_get(jn_session, "file"));
    if(cur != file_idx) {
        /*
         *  The files in their order, each one whole before the next: the
         *  hash is of one file at a time
         */
        BOOL in_order = file_idx > cur;
        for(json_int_t i = (cur < 0? 0 : cur); in_order && i < file_idx; i++) {
            json_t *jn_before = json_array_get(files, (size_t)i);
            if(json_integer_value(json_object_get(jn_before, "written")) !=
                    json_integer_value(json_object_get(jn_before, "size"))) {
                in_order = FALSE;
            }
        }
        if(!in_order) {
            return refuse(gobj, channel_gobj, channel, batch,
                "data of a file before the files before it are whole");
        }
        close_hashed_file(jn_session);
        if(fd >= 0) {
            close(fd);
        }
        char path[PATH_MAX];
        fd = -1;
        if(build_path(path, sizeof(path),
                json_string_value(json_object_get(jn_session, "aside")),
                json_string_value(json_object_get(jn_file, "name")),
                NULL)) {
            fd = open(path, O_WRONLY|O_CLOEXEC);
        }
        json_object_set_new(jn_session, "fd", json_integer(fd));
        json_object_set_new(jn_session, "file", json_integer(file_idx));
        if(fd < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open a file of a batch",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be written here");
        }
    }

    size_t done = 0;
    while(done < len) {
        ssize_t n = pwrite(fd, data + done, len - done, (off_t)(offset + (json_int_t)done));
        if(n < 0) {
            if(errno == EINTR) {
                continue;
            }
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot write a file of a batch",
                "batch",        "%s", batch,
                "file",         "%s", json_string_value(json_object_get(jn_file, "name")),
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be written here");
        }
        done += (size_t)n;
    }
    sha256_update(
        (sha256_ctx_t *)(size_t)json_integer_value(json_object_get(jn_session, "hash")),
        data,
        len
    );
    json_object_set_new(jn_file, "written", json_integer(written + (json_int_t)len));
    json_object_set_new(jn_session, "remaining", json_integer(
        json_integer_value(json_object_get(jn_session, "remaining")) - (json_int_t)len
    ));
    not_silent(gobj, jn_session);

    return send_answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:I, s:I}",
        "cmd", "data-ack",
        "batch", batch,
        "file", file_idx,
        "offset", offset + (json_int_t)len
    ));
}

/***************************************************************************
 *  The end of a batch whose name is here already. `same`: with its content
 ***************************************************************************/
PRIVATE void end_compared(hgobj gobj, const char *channel, BOOL same)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_session = json_object_get(priv->jn_sessions, channel);
    hgobj channel_gobj = (hgobj)(size_t)json_integer_value(json_object_get(jn_session, "channel_gobj"));
    const char *node = json_string_value(json_object_get(jn_session, "node"));
    const char *final = json_string_value(json_object_get(jn_session, "final"));
    char batch[PATH_MAX];       // the session goes before the answer
    snprintf(batch, sizeof(batch), "%s", json_string_value(json_object_get(jn_session, "batch")));
    if(!same) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "A batch of this name is here with other content: kept as it is, nothing overwritten",
            "node",         "%s", node,
            "batch",        "%s", batch,
            "path",         "%s", final,
            NULL
        );
        refuse(gobj, channel_gobj, channel, batch, "a different batch of this name is here");
        return;
    }
    if(fsync_ancestors(gobj, final) < 0) {
        // Error already logged
        refuse(gobj, channel_gobj, channel, batch, "the batch cannot be made durable here");
        return;
    }
    gobj_write_integer_attr(gobj, "batches_already",
        gobj_read_integer_attr(gobj, "batches_already") + 1);
    if(gobj_trace_level(gobj) & TRACE_BATCHES) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Batch already here: stored",
            "node",         "%s", node,
            "batch",        "%s", batch,
            NULL
        );
    }
    discard_session(gobj, channel, TRUE);
    send_answer(gobj, channel_gobj, json_pack("{s:s, s:s}",
        "cmd", "stored",
        "batch", batch
    ));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void post_compare(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->compare_posted) {
        priv->compare_posted = gobj_post_event(gobj, EV_COMPARE_BATCH, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
    }
}

/***************************************************************************
 *  "end": every file whole, fsync'ed, then the rename makes the batch
 ***************************************************************************/
PRIVATE int on_end(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    json_t *jn_msg
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *batch = json_string_value(json_object_get(jn_msg, "batch"));
    json_t *jn_session = json_object_get(priv->jn_sessions, channel);
    if(!jn_session || !batch ||
            strcmp(batch, json_string_value(json_object_get(jn_session, "batch"))) != 0) {
        return refuse(gobj, channel_gobj, channel, batch, "end of a batch not begun");
    }
    if(json_object_get(jn_session, "compare")) {
        return refuse(gobj, channel_gobj, channel, batch, "a second end of the batch");
    }
    int fd = (int)json_integer_value(json_object_get(jn_session, "fd"));
    if(fd >= 0) {
        close(fd);
        json_object_set_new(jn_session, "fd", json_integer(-1));
    }
    close_hashed_file(jn_session);
    json_object_set_new(jn_session, "file", json_integer(-1));

    const char *aside = json_string_value(json_object_get(jn_session, "aside"));
    const char *final = json_string_value(json_object_get(jn_session, "final"));
    json_t *files = json_object_get(jn_session, "files");
    json_t *digests = json_object_get(jn_msg, "sha256");
    if(!json_is_array(digests) || json_array_size(digests) != json_array_size(files)) {
        return refuse(gobj, channel_gobj, channel, batch, "the end does not carry a sha256 for each file");
    }
    json_int_t bytes = 0;
    size_t idx; json_t *jn_file;
    json_array_foreach(files, idx, jn_file) {
        json_int_t size = json_integer_value(json_object_get(jn_file, "size"));
        if(json_integer_value(json_object_get(jn_file, "written")) != size) {
            return refuse(gobj, channel_gobj, channel, batch, "end of a batch with a file not whole");
        }
        if(!json_object_get(jn_file, "sha256")) {
            char hex[SHA256_HEX_LEN + 1];   // a file of 0 bytes: no data came
            sha256_hex("", 0, hex, sizeof(hex));
            json_object_set_new(jn_file, "sha256", json_string(hex));
        }
        const char *declared = json_string_value(json_array_get(digests, idx));
        if(!is_sha256_hex(declared) ||
                strcmp(declared, json_string_value(json_object_get(jn_file, "sha256"))) != 0) {
            return refuse(gobj, channel_gobj, channel, batch,
                "a file is not the content that its sha256 says");
        }
        bytes += size;
    }

    if(is_directory(final)) {
        /*
         *  Here already: the sender did not hear its "stored". Only if it
         *  is THIS batch, the files, sizes and content that arrived: a
         *  batch of the same name written first by another peer is kept,
         *  and refused
         */
        json_t *jn_compare = files_to_compare(gobj, final, files);
        if(!jn_compare) {
            end_compared(gobj, channel, FALSE);
            return 0;
        }
        json_object_set_new(jn_session, "compare", jn_compare);
        json_object_set_new(jn_session, "compare_at", json_integer(0));
        json_object_set_new(jn_session, "idle", json_integer(0));   // the silence is of this side
        json_array_append_new(priv->jn_comparing, json_string(channel));
        post_compare(gobj);
        return 0;
    }

    json_array_foreach(files, idx, jn_file) {
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), aside, json_string_value(json_object_get(jn_file, "name")), NULL) ||
                fsync_path(gobj, path, FALSE) < 0) {
            // Error already logged
            return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be made durable here");
        }
    }
    if(fsync_path(gobj, aside, TRUE) < 0) {
        // Error already logged
        return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be made durable here");
    }
    if(rename(aside, final) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "rename() of a batch FAILED",
            "path",         "%s", aside,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return refuse(gobj, channel_gobj, channel, batch, "the batch cannot be made durable here");
    }
    if(fsync_ancestors(gobj, final) < 0) {
        /*
         *  Error already logged: the batch may not survive a power cut, so
         *  it is not said stored. It is here: the next end of it fsyncs
         *  them again, and says stored.
         */
        discard_session(gobj, channel, FALSE);
        return send_answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:s}",
            "cmd", "refused",
            "batch", batch,
            "msg", "the batch cannot be made durable here"
        ));
    }

    gobj_write_integer_attr(gobj, "batches_stored",
        gobj_read_integer_attr(gobj, "batches_stored") + 1);
    gobj_write_integer_attr(gobj, "bytes_stored",
        gobj_read_integer_attr(gobj, "bytes_stored") + bytes);
    if(gobj_trace_level(gobj) & TRACE_BATCHES) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Batch stored",
            "node",         "%s", json_string_value(json_object_get(jn_session, "node")),
            "batch",        "%s", batch,
            "bytes",        "%ld", (long)bytes,
            NULL
        );
    }
    discard_session(gobj, channel, FALSE);
    return send_answer(gobj, channel_gobj, json_pack("{s:s, s:s}",
        "cmd", "stored",
        "batch", batch
    ));
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", 0);
    json_t *peer_cert = json_object_get(kw, "peer_cert");
    if(!empty_string(channel)) {
        json_object_del(priv->jn_peers, channel);
        if(json_is_object(peer_cert)) {
            json_object_set(priv->jn_peers, channel, peer_cert);
        }
    }
    if(gobj_trace_level(gobj) & TRACE_BATCHES) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Sender connected",
            "channel",      "%s", channel,
            "peername",     "%s", kw_get_str(gobj, kw, "peername", "", 0),
            "cn",           "%s", peer_cert? kw_get_str(gobj, peer_cert, "cn", "", 0) : "",
            "verified",     "%d", peer_cert? json_is_true(json_object_get(peer_cert, "verified")) : 0,
            NULL
        );
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A sender went: its batch aside goes
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", 0);
    discard_session(gobj, channel, TRUE);
    json_object_del(priv->jn_peers, channel);
    json_object_del(priv->jn_refused, channel);
    if(priv->gobj_copy_keeper) {
        gobj_send_event(priv->gobj_copy_keeper, EV_COPY_CHANNEL_CLOSED, json_pack("{s:s}", "channel", channel), gobj);
    }
    if(priv->gobj_replica_keeper) {
        gobj_send_event(priv->gobj_replica_keeper, EV_REPLICA_CHANNEL_CLOSED, json_pack("{s:s}", "channel", channel), gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A frame about a copy or a replica, for the child that keeps them, with the
 *  bytes after its NUL
 ***************************************************************************/
PRIVATE int on_kept_frame(
    hgobj gobj,
    const kept_t *kept,
    hgobj channel_gobj,
    const char *channel,
    json_t *jn_msg,
    gbuffer_t *gbuf     // not owned, at its first byte
)
{
    const char *cmd = kw_get_str(gobj, jn_msg, "cmd", "", 0);
    const char *node = json_string_value(json_object_get(jn_msg, "node"));
    const char *refused = NULL;
    if(!kept->gobj_keeper) {
        const char *name = json_string_value(json_object_get(jn_msg, kept->what));
        if(strcmp(cmd, kept->begin) == 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "A node sends what this keeper does not take",
                "channel",      "%s", channel,
                "node",         "%s", node? node : "",
                "name",         "%s", name? name : "",
                "cause",        "%s", kept->no_directory,
                NULL
            );
        }
        return send_answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:I, s:s}",
            "cmd", kept->refused,
            kept->what, name? name : "",
            "try", json_integer_value(json_object_get(jn_msg, "try")),
            "msg", kept->no_directory
        ));
    }
    if(strcmp(cmd, kept->begin) == 0) {
        refused = refused_node(gobj, channel, node);
    }
    json_t *kw_frame = json_pack("{s:s, s:s, s:O, s:{s:s, s:I}}",
        "node", node? node : "",
        "refused", refused? refused : "",
        "frame", jn_msg,
        "__temp__",
            "channel", channel,
            "channel_gobj", (json_int_t)(size_t)channel_gobj
    );
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    const char *nul = memchr(p, 0, gbuffer_leftbytes(gbuf));
    if(nul) {
        gbuffer_get(gbuf, (size_t)(nul - p) + 1);
        gobj_write_integer_attr(gobj, kept->bytes_received,
            gobj_read_integer_attr(gobj, kept->bytes_received) + (json_int_t)gbuffer_leftbytes(gbuf));
        json_object_set_new(kw_frame, "gbuffer", json_integer((json_int_t)(size_t)gbuffer_incref(gbuf)));
    }
    return gobj_send_event(kept->gobj_keeper, kept->event, kw_frame, gobj);
}

/***************************************************************************
 *  A frame of C_COPY_KEEPER, or of C_REPLICA_KEEPER, for a node
 ***************************************************************************/
PRIVATE int ac_kept_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_t *jn_frame = kw_get_dict(gobj, kw, "frame", 0, KW_REQUIRED);
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    if(!jn_frame || !channel_gobj) {
        KW_DECREF(kw);
        return -1;  // Error already logged
    }
    const char *cmd = kw_get_str(gobj, jn_frame, "cmd", "", 0);
    if(strcmp(cmd, "copy-stored") == 0) {
        gobj_write_integer_attr(gobj, "copies_stored", gobj_read_integer_attr(gobj, "copies_stored") + 1);
    } else if(strcmp(cmd, "copy-refused") == 0) {
        gobj_write_integer_attr(gobj, "copies_refused", gobj_read_integer_attr(gobj, "copies_refused") + 1);
    } else if(strcmp(cmd, "replica-refused") == 0) {
        gobj_write_integer_attr(gobj, "replicas_refused", gobj_read_integer_attr(gobj, "replicas_refused") + 1);
    }
    int ret = send_answer(
        gobj,
        channel_gobj,
        json_incref(jn_frame)
    );

    KW_DECREF(kw);
    return ret;
}

/***************************************************************************
 *  A frame of a sender: a json header, and with data a NUL and the bytes
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", 0);
    if(!gbuf || !channel_gobj || empty_string(channel)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Message without gbuffer or channel",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    const char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    const char *nul = memchr(p, 0, len);
    size_t header_len = nul? (size_t)(nul - p) : len;
    json_error_t error;
    json_t *jn_msg = json_loadb(p, header_len, 0, &error);
    if(!json_is_object(jn_msg)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Frame of an archive_sender whose header is not a json object: channel dropped",
            "channel",      "%s", channel,
            "peername",     "%s", gobj_read_str_attr(gobj_bottom_gobj(channel_gobj), "peername"),
            "error",        "%s", error.text,
            NULL
        );
        gobj_trace_dump(gobj, p, MIN(len, MAX_LOG_DUMP_SIZE), "frame of an archive_sender");
        JSON_DECREF(jn_msg)
        discard_session(gobj, channel, TRUE);
        gobj_send_event(channel_gobj, EV_DROP, 0, gobj);
        KW_DECREF(kw)
        return -1;
    }
    if(gobj_trace_level(gobj) & TRACE_FRAMES) {
        gobj_trace_json(gobj, jn_msg, "frame from an archive_sender (+%lu bytes)",
            (unsigned long)(nul? len - header_len - 1 : 0));
    }

    const char *cmd = kw_get_str(gobj, jn_msg, "cmd", "", 0);
    if(strncmp(cmd, "copy-", strlen("copy-")) == 0) {
        kept_t copies = {
            .gobj_keeper = priv->gobj_copy_keeper,
            .what = "copy",
            .begin = "copy-begin",
            .refused = "copy-refused",
            .event = EV_COPY_FRAME,
            .bytes_received = "copies_bytes_received",
            .no_directory = "this keeper takes no copies, it has no copies_directory"
        };
        on_kept_frame(gobj, &copies, channel_gobj, channel, jn_msg, gbuf);
    } else if(strncmp(cmd, "replica-", strlen("replica-")) == 0) {
        kept_t replicas = {
            .gobj_keeper = priv->gobj_replica_keeper,
            .what = "replica",
            .begin = "replica-begin",
            .refused = "replica-refused",
            .event = EV_REPLICA_FRAME,
            .bytes_received = "replicas_bytes_received",
            .no_directory = "this keeper takes no replicas, it has no replicas_directory"
        };
        on_kept_frame(gobj, &replicas, channel_gobj, channel, jn_msg, gbuf);
    } else if(strcmp(cmd, "begin") == 0) {
        on_begin(gobj, channel_gobj, channel, jn_msg);
    } else if(strcmp(cmd, "data") == 0) {
        if(!nul) {
            refuse(gobj, channel_gobj, channel, kw_get_str(gobj, jn_msg, "batch", "", 0),
                "data without its bytes");
        } else {
            on_data(gobj, channel_gobj, channel, jn_msg, nul + 1, len - header_len - 1);
        }
    } else if(strcmp(cmd, "end") == 0) {
        on_end(gobj, channel_gobj, channel, jn_msg);
    } else {
        refuse(gobj, channel_gobj, channel, kw_get_str(gobj, jn_msg, "batch", "", 0),
            "cmd unknown");
    }

    JSON_DECREF(jn_msg)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A slice of a batch that is compared with the one that is here, one batch in
 *  each turn of the loop
 ***************************************************************************/
PRIVATE int ac_compare_batch(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->compare_posted = FALSE;
    json_t *jn_channel = json_incref(json_array_get(priv->jn_comparing, 0));
    if(jn_channel) {
        const char *channel = json_string_value(jn_channel);
        json_array_remove(priv->jn_comparing, 0);
        json_t *jn_session = json_object_get(priv->jn_sessions, channel);
        BOOL same = FALSE;
        if(json_object_get(jn_session, "compare")) {    // else its link closed, or it began another one
            if(compare_slice(gobj, jn_session, &same)) {
                json_array_append(priv->jn_comparing, jn_channel);
            } else {
                end_compared(gobj, channel, same);
            }
        }
        if(json_array_size(priv->jn_comparing) > 0) {
            post_compare(gobj);
        }
        JSON_DECREF(jn_channel)
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A channel can be silent for too long
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    look_at_silent_channels(gobj);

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
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
    .mt_writing = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_ARCHIVE_KEEPER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_COMPARE_BATCH);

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
        {EV_ON_OPEN,                ac_on_open,             0},
        {EV_ON_CLOSE,               ac_on_close,            0},
        {EV_ON_MESSAGE,             ac_on_message,          0},
        {EV_COPY_ANSWER,            ac_kept_answer,         0},
        {EV_REPLICA_ANSWER,         ac_kept_answer,         0},
        {EV_COMPARE_BATCH,          ac_compare_batch,       0},
        {EV_TIMEOUT,                ac_timeout,             0},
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
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_ON_MESSAGE,             0},
        {EV_COPY_ANSWER,            0},
        {EV_REPLICA_ANSWER,         0},
        {EV_COMPARE_BATCH,          0},
        {EV_TIMEOUT,                0},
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
PUBLIC int register_c_archive_keeper(void)
{
    return create_gclass(C_ARCHIVE_KEEPER);
}
