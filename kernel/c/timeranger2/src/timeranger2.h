/****************************************************************************
 *      TIMERANGER2.H
 *
 *      Time Ranger 2, a serie-time key-value database over flat files
 *
 *      Copyright (c) 2017-2024 Niyamaka.
 *      Copyright (c) 2024-2026, ArtGins.
 *      All Rights Reserved.
 *
 *  Disk layout:
 *
 *  (store directory) -> (database):
 *
 *      __timeranger2__.json    TimerRanger metadata.
 *          Created when the database is created, never modifiable.
 *          File used as a semaphore for processes to use.
 *          For now, a single master process opens it with exclusive write permission.
 *          Non-masters processes open the database in read-only mode.
 *
 *      __timeranger2__.min_sdk  The oldest SDK that can open the store, and
 *          that can write it. The master writes it before the first record or
 *          file of a format that an older SDK does not know. No file: any SDK.
 *
 *              {"min_read_version": "7.36.0", "min_write_version": "7.36.0"}
 *
 *      __timeranger2__.encrypted  The marker of a store that encrypts, with
 *          the fingerprints of its keys: see tranger2_set_keys().
 *
 *      __timeranger2__.known_keys  The same fingerprints, of a store whose
 *          keys say "encrypt": false. It is not a marker.
 *
 *
 *      /{topic}            Topic directory
 *
 *          topic_desc.json     Fixed topic metadata (Only read)
 *
 *                              "topic_name"    Topic name
 *                              "filename_mask"
 *                              "rpermission"
 *                              "xpermission"
 *                              "pkey"          Record's field with Key of message.
 *                              "tkey"          Record's field with Time of message.
 *                              "directory"
 *                              'system_flag'
 *
 *          topic_cols.json     Optional, defines fields of the topic.
 *
 *          topic_var.json      Variable topic metadata (Writable)
 *
 *                              'user_flag' data
 *                              Always written through topic_var.json.new and
 *                              a rename(), never in place.
 *
 *          /{topic}                        Topic directory
 *          /{topic}/keys/{key}             A directory for each key
 *          /{topic}/keys/{key}/fmt.json    Files containing the topic's records: {format-file}.json
 *          /{topic}/keys/{key}/fmt.md2     Files containing the topic's metadata: {format-file}.json
 *          /{topic}/keys/{key}/fmt.unordered     Marker: a __t__ went back in fmt.md2
 *
 *          The first and the last row of an md2 file give its t range only
 *          while its rows are in t order. The master leaves the marker when an
 *          append breaks that order, and a load reads a marked file whole.
 *          `tm` is the producer's time and nothing orders it: a tm condition
 *          leaves no file out and ends no scan, it skips rows. (A
 *          `marks_tm_unordered` in topic_desc.json and `fmt.tm_unordered`
 *          files, written by 7.25.5..7.25.22, are ignored.)
 *
 *          {format-file}.json  Data files
 *                              It should never be modified externally.
 *                              The data is immutable, once it is written, it can never be modified.
 *                              To change the data, add a new record with the desired changes.
 *                              (There is an option to delete a record overwriting to 0 the message)
 *
 *          metadata (32 bytes):
 *              __t__
 *              __tm__
 *              __offset__
 *              __size__
 *
 *  Realtime by disk
 *  ----------------
 *
 *  C   create
 *  MI  Monitor Inotify
 *  D   Delete
 *
 *      /{topic}
 *          /keys
 *              /{key}
 *                  {format-file}.json
 *                  {format-file}.md2
 *
 *          /disks                                          C master, MI master
 *              /{rt_id}                                    C non-m, MI non-m, D non-m (all tree)
 *                  /{key}                                  C master, MI non-m
 *                      {format-file}.json  (hard link)     C master, D non-m (when read)
 *                      {format-file}.md2   (hard link)     C master, D non-m (when read)
 *
 *
 *  The non-master is the agent creating the /disks/{rt_id} that the master is monitoring
 *
 *  - (1) MONITOR (MI) /disks/
 *      Master will monitor the (topic) directory where clients will mark their rt disks.
 *  - (2) MONITOR (C) (MI)r /disks/{rt_id}/
 *      Client will create the {rt_id} directory (usually the yuno_role^yuno_name)
 *  - (3) MONITOR Master knows that a Client has opened a rt disk for the topic,
 *      Master to open a mem rt to update /disks/rt_id/
 *  - (4) MONITOR Master update directory /disks/rt_id/ on new records
 *      It will Create a hard link of md2 file
 *  - (5) MONITOR Client notified of update directory /disks/rt_id/ on new records
 *      It will delete hard link and then will read the original .md2 file
 *
 *  HACK tranger is only append. No update, no insert.
 *  A whole record (a primary key + every instance under it) can be
 *  deleted via `tranger2_delete_key()` — irrecoverable. One instance of a
 *  key is deleted with `tranger2_delete_instance()` (its rows zeroed and
 *  flagged `sf_deleted_instance`).
 *  Only the master can write or delete, non-master only can read.
 *  The metadata `md2_record_t` can be updated only in cases:
 *    - any bit in `user_flag`
 *
 *  Tranger is based in __t__ of the record (time when was saved)
 *  The __t__ time gets the filename where to save the record,
 *      according to the defined mask in the topic or in the tranger.
 *  Each record's file (.json) has his own metadata (.md) file
 *  In memory, a cache is loaded with the first and last record metadata of each file .md file.
 ****************************************************************************/

#pragma once

#include <limits.h>
#include <yev_loop.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
/*
 *  In timeranger2 the key is stored as a directory name,
 *  so the maximum key size is NAME_MAX (255 on Linux).
 *  (In old timeranger the key was stored inline in the metadata record,
 *  limited to 48 bytes.)
 */
#define RECORD_KEY_VALUE_MAX   (NAME_MAX+1)
#define tranger2_max_key_size() (RECORD_KEY_VALUE_MAX-1)

/*
 *  The largest time an md2 row holds, as __t__ and as __tm__: 44 bits (the
 *  16 bits above them hold the user flag and the system flag). A larger time
 *  is cut: tranger2_append_record() writes the flags over its high bits.
 */
#define TRANGER2_MAX_TIME   0x00000FFFFFFFFFFFULL   /* UTC 559444-03-08T09:40:15+0000 in seconds */

/*
 *  The largest topic_version or schema_version taken from OUTSIDE (a
 *  command): a version is raised one at a time, and save-schema raises
 *  past it (+1), so a version near the end of a json_int_t overflowed
 *  there. The code compares them as json_int_t, whatever their size.
 */
#define TRANGER2_VERSION_MAX    0x7FFFFFFFLL

/***************************************************************
 *              Structures  timeranger2
 ***************************************************************/
#define KEY_TYPE_MASK2        0x000F
#define NOT_INHERITED_MASK    0xF000 /* HACK Remains 0x0FFF will be inherited by all records of topic */

typedef enum { /* WARNING table with name's strings in timeranger.c / sf_names */
    sf_string_key           = 0x0001,
    sf_rowid_key            = 0x0002,
    sf_int_key              = 0x0004,
    sf_zip_record           = 0x0010,
    sf_cipher_record        = 0x0020,
    sf_t_ms                 = 0x0100,   /* record time in milliseconds */
    sf_tm_ms                = 0x0200,   /* message time in milliseconds */
    sf_deleted_instance     = 0x0400,   /* per-instance tombstone, inherited by rt_by_disk followers */
    sf_immutable_record     = 0x0800,   /* record cannot be deleted; inherited band, set per-record */
    sf_loading_from_disk    = 0x1000,
} system_flag2_t;

typedef struct {
    uint64_t __t__;         // time when record is stored
    uint64_t __tm__;        // time when record was created

    uint64_t __offset__;    // offset where the record is stored
    uint64_t __size__;      // size of the record

    uint16_t system_flag;   // system flags managed internally by timeranger
    uint16_t user_flag;     // user flags managed by the user. Examples: tag in treedb, msg pending in queues
    uint64_t rowid;         // row id of the record in the flat file
    uint64_t g_rowid;       // GLOBAL row id of the key, files included: what __md_tranger__ stores as g_rowid
} md2_record_ex_t;

typedef struct {
    const char *topic_name;
    const char *pkey;   // Name of Primary key, usually "id"
    const system_flag2_t system_flag;
    const char *tkey;   // Name of Time key, usually "tm"
    const json_desc_t *jn_cols;
    const json_desc_t *jn_topic_ext;
} topic_desc_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/

/*
   Startup TimeRanger database
*/
static const json_desc_t tranger2_json_desc[] = {
// Name                 Type    Default     Fillspace
{"path",                "str",  "",         ""}, // If database exists then only needs (path,[database]) params
{"database",            "str",  "",         ""}, // If null, path must contains the 'database'

// Default for topics
{"filename_mask",       "str",  "%Y-%m-%d", ""}, // Organization of tables (file name format, see strftime())
{"xpermission" ,        "int",  "02770",    ""}, // Use in creation, default 02770;
{"rpermission",         "int",  "0660",     ""}, // Use in creation, default 0660;

// Volatil fields
{"on_critical_error",   "int",  "2",        ""}, // Volatil, default LOG_OPT_EXIT_ZERO (Zero to avoid restart)
{"master",              "bool", "false",    ""}, // Volatil, the master is the only that can write.
{"gobj",                "int",  "",         ""}, // Volatil, gobj of tranger
{"trace_level",         "int",  "0",        ""}, // Volatil, trace level

{0}
};

static const json_desc_t topic_json_desc[] = {
// Name                 Type    Default     Fillspace
{"on_critical_error",   "int",  "2",        ""}, // Volatil, default LOG_OPT_EXIT_ZERO (Zero to avoid restart)
{"filename_mask",       "str",  "%Y-%m-%d", ""}, // Organization of tables (file name format, see strftime())
{"xpermission" ,        "int",  "02770",    ""}, // Use in creation, default 02770;
{"rpermission",         "int",  "0660",     ""}, // Use in creation, default 0660;
{0}
};

/*
   Startup a TimeRanger2 database and return its in-memory handle.
   Builds `directory` from `path` (+`database`), then loads (or, if master,
   creates) the on-disk `__timeranger2__.json` metadata.

   `jn_tranger` is owned (consumed here, even on error); see tranger2_json_desc
   for its fields (`path` required; if `database` is empty it is taken from the
   last path segment).

   HACK master fallback: if `master` is requested but the exclusive lock fails,
   the handle silently downgrades to non-master (`"master": false`).

   Return: the tranger handle — it is YOURS, release it with tranger2_shutdown().
   NULL on error (empty path/database, metadata file missing on a non-master, or
   the metadata file cannot be opened).
*/
PUBLIC json_t *tranger2_startup(
    hgobj gobj,
    json_t *jn_tranger, // owned, See tranger2_json_desc for parameters
    yev_loop_h yev_loop
);

/*
   Close a TimeRanger database: close every opened topic and every opened file
   descriptor, and mark the handle `__closed__`. Memory is deliberately RETAINED
   (not freed) so pending yev_loop events can still drain; tranger2_shutdown()
   frees it. `tranger` is borrowed. Always returns 0.

   A closed fd is marked -1 in `fd_opened_files`, so no later stop closes its
   number again. A master gives its single-master lock back here.

   The first call after the stop that opens a topic OR writes (create_topic,
   delete_topic, backup_topic, write_topic_var/_cols, append_record,
   delete_key, delete_instance, write_user_flag, set_user_flag,
   set_system_flag) revives the handle (clears `__closed__`), and a
   master takes its lock again BEFORE anything is written. If another process
   holds it (flock() answers EWOULDBLOCK), that is the startup's single-master
   conflict and it is answered the same way: a CRITICAL at
   `on_critical_error`, so with a yuno's default (LOG_OPT_EXIT_ZERO) the
   process exits(0) and stays down. Any OTHER failure to take it (the lock
   file cannot be opened: EMFILE, ENOENT...; flock() fails with ENOLCK,
   EINTR...) is an ERROR, "Master lock NOT retaken after a stop: ...", and the
   process goes on. A handle that did not take its lock back (and did not
   exit) goes on as a replica: it reads, every write is refused, and its json
   says `"master": false, "master_lost": true`.
   A demoted handle never takes the lock again, not even once it is free (its
   memory did not follow what the other master wrote): shut it down and start
   it again. That holds for a TRANSIENT cause too (EMFILE, EINTR, ENOLCK): the
   process goes on, refuses every write for good, and only the ERROR and
   `master` false (`master_lost` true) say so -- monitor them, and restart. The `master` of the handle is what it holds NOW: read it again
   after the restart.
*/
PUBLIC int tranger2_stop(json_t *tranger);

/*
   Shutdown a TimeRanger database: run tranger2_stop() first if it was not already
   stopped (safe to call after an explicit stop), then FREE the handle.
   `tranger` is owned (consumed/decref'd here). Always returns 0.
*/
PUBLIC int tranger2_shutdown(json_t *tranger);

/*
   Encryption at rest. Give a tranger the keys of its store, `jn_keys`
   (owned; the text of its keys is zeroed before it is freed):

       {
           "encrypt": true,
           "current": 2,
           "suite": "aes-256-gcm",
           "keys": {
               "1": "<64 hex digits>",
               "2": "<64 hex digits>"
           }
       }

   `keys`: the store keys by version (1 to 65535, written as its decimal
   digits: "01", "+1" or " 1" are refused), 32 bytes each, never logged and
   never returned. `current`: the version the new records are
   written with (default: the highest). `suite`: "aes-256-gcm" (default) or
   "chacha20-poly1305", for the new records. `encrypt` (default true): the
   store writes EVERY new record encrypted, in every topic; with false the
   keys only read (the way back to a plain store), and only a topic created
   with sf_cipher_record writes encrypted records.

   An encrypted record is written as a frame (see tr2_cipher.h) and its md2
   row carries sf_cipher_record, so the flag is per record: a store holds
   plain and encrypted records at once, and a read decides row by row. The
   md2 rows, the names of the keys and the topic files stay in clear. Each
   file of each key has its own data key, derived from the store key; it is
   never stored. A frame is bound to its topic, key, file and offset: moved
   to another place it does not verify. The topic is the "topic_name" of
   its topic_desc.json, not the name of its directory: a topic whose
   directory was renamed (tranger2_backup_topic() does it) is still read,
   and what is appended to it is read too.

   Without the key of a record: its read fails (a CRITICAL, NULL) and the
   record is skipped, as a record that is not json is. An append that must
   be encrypted and cannot be (no keys) is refused: -1, an ERROR, nothing
   written. A plain record is never written in its place.

   A master that is given keys that encrypt leaves a marker in the store,
   the file `__timeranger2__.encrypted`. A master that opens a store
   with the marker and gets no keys refuses every append (the same ERROR):
   a key file that was lost, or a config that forgot it, never makes the
   store write plain records. Only keys with `"encrypt": false` take the
   marker away. What the marker knew goes to `__timeranger2__.known_keys`: the
   store still has encrypted records, and a topic created with
   sf_cipher_record goes on encrypting.

   The marker has the fingerprint of each key version the store was given,
   {"fingerprints": {"1": "<32 hex digits>"}}, and never a key. Keys with
   another key under one of those versions (the file of another store, a
   lost file made again) are refused, in a replica too: what they write is
   lost with the good ones. When the keys are lost for good, the two files are
   taken away by hand to go on with new ones: the old records do not load.

   Every reader of the files needs the keys: the master, each replica, and
   the utilities. Call it after tranger2_startup() and before the topics are
   opened. `jn_keys` NULL takes the keys away. A new call replaces the
   keyring: to rotate, give the old versions and the new one, with
   `current` the new one; the old files stay readable while their version
   is in the keyring.

   Return 0, or -1 (logged): a bad keyring, keys that are not the ones of
   the store, or no memory. On -1 nothing
   changed: the tranger keeps the keys it had. A process has as many stores
   with keys as it needs.

   A binary that calls this function links the TLS libraries
   (${OPENSSL_LIBS} ${MBEDTLS_LIBS}); one that never gives keys to a store
   does not need them.

   A lost key is lost data: the store has no other copy of it.
*/
PUBLIC int tranger2_set_keys(
    json_t *tranger,
    json_t *jn_keys     // owned
);

/*
   The same with the keys read from a json file, as above. The file must be
   a regular file that only its owner reads (mode 0600 or 0400): another
   mode is refused, and so is a file with a name written twice (the parser
   would keep the last one). Return 0 or -1 (logged).

   A replica looks at the file again at each notice of its master, and at
   the directory of its groups, and reads them again when they changed
   (7.46.0; an INFO). The new version of a rotation is in the file before
   the master writes with it, so the replica has it in time. A master takes
   a new version only from another call.
*/
PUBLIC int tranger2_set_keys_from_file(
    json_t *tranger,
    const char *path
);

/*
   The files of keys, for their keeper (the agent of the node, with its
   commands create-store-key, rotate-store-key and list-store-keys). No
   call returns or logs a key. A file is written whole or not at all (a
   file beside it, synced, then put under its name), with mode 0600.

   tranger2_generate_key(): a new key, 64 hex digits and a NUL, from the
   random generator of the crypto library. `bf` has 65 bytes at least.
   Return 0 or -1 (logged).

   tranger2_keys_file_create(): a NEW file with one key, version 1 (or the
   one after the keys that were deleted under this name). A file
   that exists is never replaced: NULL, with the ERROR "Cannot create the
   file of keys, it exists".

   Rotate and delete refuse a path that is a symbolic link: they act on the
   name, and the keys would stay in the file behind it.

   tranger2_keys_file_rotate(): adds a key to the file, with the version
   after its highest one, and makes it the current one. The other keys
   stay: the records written with them are still read. A store reads the
   file when it opens (keys_file) and when it is told to (the reload-keys
   command of C_TRANGER), so the order of a rotation is: rotate the file,
   reload every replica (they learn the new key), then reload the master
   (it writes with the new key from then on).

   tranger2_keys_file_delete(): deletes the file. Every record encrypted
   with its keys is lost for good. It leaves a mark beside it, the same name
   ended in ".gone" (<group>.gone for <group>.keys), with the last version
   of the deleted keys, the fingerprint of each one, and no key. The mark
   says that the group is deleted and not new: with `autocreate` no master
   makes it again, so its appends are refused. tranger2_keys_file_create()
   makes keys under that name again, and their version is the one after the
   deleted ones. tranger2_keys_file_unwrap() takes a copy of the deleted
   keys, and refuses other keys with a deleted version. A file taken
   away in another way (rm) leaves no mark. Return 0 or -1 (logged): the
   file is there as it was.

   tranger2_keys_file_info(): what the file holds.

   Create, rotate and info return a json that is yours, or NULL (logged):
       {"current": 2, "versions": [1, 2], "encrypt": true, "suite": "aes-256-gcm",
        "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
   `fingerprint`: 32 hex digits, the same for two files with the same keys
   under the same versions (whatever the order they are written in), and
   another one after a rotation. It says nothing of the keys. It is how
   two holders know that they have the same keys.
*/
PUBLIC int tranger2_generate_key(hgobj gobj, char *bf, size_t bfsize);
PUBLIC json_t *tranger2_keys_file_create(hgobj gobj, const char *path);
PUBLIC json_t *tranger2_keys_file_rotate(hgobj gobj, const char *path);
PUBLIC json_t *tranger2_keys_file_info(hgobj gobj, const char *path);
PUBLIC int tranger2_keys_file_delete(hgobj gobj, const char *path);

/*
   The WRAP of a file of keys: how the keys of a store or of a group go to
   another holder (another node, a replica, an operator, a safe copy)
   without ever being in clear on the way. The file is encrypted for the
   PUBLIC key of the holder, and only its private key opens it. The wrap is
   post-quantum: the hybrid KEM X25519MLKEM768 (X25519 and ML-KEM-768
   together: it holds while either of the two holds), then AES-256-GCM.
   It needs the OpenSSL backend (3.5 or later); with mbedTLS alone every
   call answers NULL with an ERROR.

   tranger2_wrap_keypair_create(): makes the private key of a holder in a
   NEW file, mode 0600 (a file that exists is never replaced), and returns
   its public key (yours):
       {"alg": "X25519MLKEM768", "public": "<base64>",
        "fingerprint": "8f3a1c9e4b7d2a605e1f8c3b9d4a7e12"}
   The public key is not a secret: it is what the others wrap for. It is
   not authentic either: who carries it can put another one in its place.
   Its `fingerprint` (32 hex digits) is what its holder gives to the one
   that wraps, by a channel that the public key did not take.

   tranger2_wrap_public_key(): the public key of a private file (yours),
   with its fingerprint.

   tranger2_keys_file_wrap(): the file of keys `keys_path`, wrapped for
   `jn_public` (NOT owned). When `jn_public` has a "fingerprint", the
   public key must be the one of that fingerprint, or nothing is wrapped
   (NULL, the ERROR "The public key is not the one of its fingerprint: the
   keys are not wrapped for it"). A caller that takes the public key from a
   channel it does not trust sets there the fingerprint it got from the
   holder (the agent does, with the `fingerprint` of export-store-key).
   Return (yours), with no secret in it:
       {"wrap": 1, "alg": "X25519MLKEM768+AES-256-GCM",
        "kem": "<base64>", "nonce": "<base64>", "data": "<base64>",
        "recipient_fingerprint": "<of the public key it is for>",
        "keys_fingerprint": "<of the keys inside>"}
   The bytes of the KEM and the public key of the holder are authenticated
   with the keys: the wrap is bound to its exchange.

   tranger2_keys_file_unwrap(): opens `jn_wrapped` (NOT owned) with the
   private key of `private_path` and writes the keys in the NEW file
   `keys_path` (never replaced). Wrapped keys that are for another private
   key, whose bytes changed, or that are not the keys of their
   `keys_fingerprint`, do not open: NULL, an ERROR, nothing written. Return
   what the file holds, never a key (yours):
       {"current": 2, "versions": [1, 2], "encrypt": true, "suite": "aes-256-gcm",
        "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
   Anybody with the public key can wrap keys for it: the caller compares
   that fingerprint with the one the sender said.

   tranger2_check_wrap_public_key(): is `jn_public` (NOT owned) the public
   key of a holder, and the one of its "fingerprint" when it has one? The
   same check that the wrap does, before there is anything to wrap. Return
   0 or -1 (logged).

   A holder that KEEPS wrapped keys (a safe copy of the keys of another
   node) never needs them in clear in its disk:

   tranger2_wrapped_keys_info(): opens `jn_wrapped` (NOT owned) in memory
   only and returns what the keys are, never a key, as the unwrap does. It
   is how the holder knows that the copy it was given opens. One that does
   not is what another node sent: a WARNING, not an ERROR.

   tranger2_wrapped_keys_rewrap(): opens `jn_wrapped` in memory only and
   wraps the keys again for `jn_public` (neither is owned; its
   "fingerprint" is checked as in tranger2_keys_file_wrap()): how the copy
   goes back to its node, or to the one that replaces it. The return is a
   wrap (yours), as the one of tranger2_keys_file_wrap().

   All return NULL (logged) on error.
*/
PUBLIC json_t *tranger2_wrap_keypair_create(hgobj gobj, const char *private_path);
PUBLIC json_t *tranger2_wrap_public_key(hgobj gobj, const char *private_path);
PUBLIC int tranger2_check_wrap_public_key(
    hgobj gobj,
    json_t *jn_public   // NOT owned
);
PUBLIC json_t *tranger2_keys_file_wrap(
    hgobj gobj,
    const char *keys_path,
    json_t *jn_public   // NOT owned
);
PUBLIC json_t *tranger2_keys_file_unwrap(
    hgobj gobj,
    json_t *jn_wrapped, // NOT owned
    const char *private_path,
    const char *keys_path
);
PUBLIC json_t *tranger2_wrapped_keys_info(
    hgobj gobj,
    json_t *jn_wrapped, // NOT owned
    const char *private_path
);
PUBLIC json_t *tranger2_wrapped_keys_rewrap(
    hgobj gobj,
    json_t *jn_wrapped, // NOT owned
    const char *private_path,
    json_t *jn_public   // NOT owned
);

/*
   ONE VALUE encrypted with a file of keys, out of any store: a password
   that a yuno saves in a file of its own (the persistent attributes of the
   services do it, see persistent_attrs_keys_file of C_YUNO).

   tranger2_seal_value(): `jn_value` (NOT owned, any json) encrypted with
   the current key of the file `keys_path`. Return (yours), to save it in
   the place of the value:
       {"__sealed__": "<base64>"}
   `place` and `name` say what the value is (whose it is, and its name
   there), at most NAME_MAX bytes each: it opens with the same two only, so
   a sealed value that is moved to another name does not open. NULL
   (logged) when it cannot be encrypted: do not save the value then.

   tranger2_open_value(): the value of `jn_sealed` (NOT owned), yours, or
   NULL. `*cause` (may be NULL) says then why, a text that is not to be
   freed: the caller logs it, with what it means for him (a file of keys
   that does not load is logged here too). `*old_key` (may be NULL) is TRUE
   when it was encrypted with a key that is not the current one of the
   file: it opens the same, and sealing it again gives it the current one.

   tranger2_is_sealed_value(): is it what tranger2_seal_value() returns?

   The file is read at each call, and no key stays in memory.
*/
PUBLIC json_t *tranger2_seal_value(
    hgobj gobj,
    const char *keys_path,
    const char *place,
    const char *name,
    json_t *jn_value    // NOT owned
);
PUBLIC json_t *tranger2_open_value(
    hgobj gobj,
    const char *keys_path,
    const char *place,
    const char *name,
    json_t *jn_sealed,  // NOT owned
    BOOL *old_key,
    const char **cause
);
PUBLIC BOOL tranger2_is_sealed_value(json_t *jn_value);

/*
   The key of a GROUP. A group is a set of keys (primary keys: devices,
   users, tenants) of the store whose records are encrypted with a keyring
   of their own, not with the keys of the store. Deleting the file of keys
   of a group makes its whole history unreadable at once, in the store and
   in each copy of it, and touches no other group. It sits on the keys of
   the store: tranger2_set_keys() first. With keys that say "encrypt"
   false (the way back to a plain store) the groups only read: their old
   records are read, and the new records of their keys are plain, as every
   new record of the store.

   tranger2_set_groups_dir(): the directory of the files of keys of the
   groups, <directory>/<group>.keys, each one as the file of the store
   (tranger2_keys_file_create(), tranger2_keys_file_rotate()). The
   directory is of its owner alone (0700), or it is refused. A file is
   read the first time a record of its group is written or read, and kept
   (about 2.4 KB of memory for each group in use). With `autocreate` a
   master makes the file of a group at its first record, and the
   directory when it is not there; without it, the keeper makes each one.
   A group deleted with tranger2_keys_file_delete() is not made again: it
   is locked until its keeper makes its keys. Nor is a group whose keys
   this store used and are not there (another directory, a disk that is not
   mounted, a file deleted by hand): it is locked until its file is back.
   The store keeps the fingerprint of each version it used, a small file
   for each group in <store>/.timeranger2.groups/, and refuses other keys
   under a version it used.
   An empty directory name takes the directory away. Return 0 or -1
   (logged).

   Which group a key is of, in this order:
     - tranger2_set_key_group(tranger, topic, key, group): said for the
       key. "" says that the key is of the store; NULL takes it back.
     - tranger2_set_topic_group(tranger, topic, group): every key of the
       topic. "{key}" is the group named as the key itself: a keyring for
       each key. "" or NULL takes it back.
     - tranger2_set_group_resolver(tranger, resolver, user_data): asked for
       a key with none of the above. It writes the name in `bf` and
       returns 0, or returns -1: the key is of the store.
   These are of the handle, not of the store: say them at each start,
   before the first append (the topic need not be open). A name of a group
   is a file name (no '/', no leading '.'): tranger2_group_name_ok().

   A record of a group is a frame that carries the id of its group, so a
   read does not depend on what is said now: it finds the file of keys by
   the id. A group with no file of keys is LOCKED: its records are not
   read, and its appends are refused (-1, the ERROR of an append that
   cannot be encrypted). They are never written with the key of the store.
   So a key with a group needs the directory: in a tranger where a group
   was said and tranger2_set_groups_dir() was not called (or its directory
   was taken away), the appends of that key are refused the same way.

   tranger2_group_name_ok(): can `group` be the name of a group? It is the
   name of a file, <group>.keys: not empty, no '/', no leading '.', and at
   most NAME_MAX - 8 bytes. With "{key}" every key of the topic is a group,
   so the names are those of the keys. The keeper of the files (the agent)
   asks this function: it names every group that the store can make.

   tranger2_forget_group(): drop the keyring of a group from memory (all
   of them with "" or NULL), so that its file is read again at its next
   record: after its key was rotated, or its file deleted.

   Not for a topic of a treedb: a treedb loads every node at its open, and
   a locked group there is a treedb that does not load.
*/
typedef int (*tranger2_group_resolver_t)(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    char *bf,           // the name of the group, when 0 is returned
    size_t bfsize,
    void *user_data
);
PUBLIC int tranger2_set_groups_dir(
    json_t *tranger,
    const char *directory,
    BOOL autocreate
);
PUBLIC int tranger2_set_topic_group(json_t *tranger, const char *topic_name, const char *group);
PUBLIC int tranger2_set_key_group(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const char *group
);
PUBLIC int tranger2_set_group_resolver(
    json_t *tranger,
    tranger2_group_resolver_t resolver,
    void *user_data
);
PUBLIC int tranger2_forget_group(json_t *tranger, const char *group);
PUBLIC BOOL tranger2_group_name_ok(const char *group);

/*
   What a tranger does with its keys, never the keys (return is yours):
       {"keys": true, "encrypt": true, "required": true, "reads_all": true,
        "current": 2, "versions": [1, 2],
        "not_read": {"no_key": 0, "bad_tag": 0},
        "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
   `fingerprint`: of the keys it has, the one tranger2_keys_file_info() says.
   `required`: the store has the marker of a store that encrypts.
   `reads_all`: its keys open every record. False when they lack a version
   that the store was written with (`versions_lacking`: its marker says it,
   or a record that was not read for it), and when there are
   no keys and the store has encrypted records, also the ones of a store
   that writes plain again. Then what is read is not what is there: who
   takes a permission from a store looks at this first. The keys of the
   groups are not looked at.
   `not_read`: the reads of an encrypted record that this handle refused,
   for want of its key, or because its tag did not verify. With a
   directory of groups, also `groups_dir` and `groups`, the groups in
   memory: [{"group": "dev1", "current": 1}], and `topic_groups`, what
   tranger2_set_topic_group() was told:
       [{"topic": "tracks", "group": "{key}", "open": true}]
   `open` false: no topic of that name is open (a name with a typo?).
*/
PUBLIC json_t *tranger2_keys_info(json_t *tranger);

/*
   `callback` is called when a record that the master wrote comes to a feed
   of this tranger and it is not read (7.46.0): its metadata or its content
   cannot be read, the keys lack its version, its tag does not verify, it is
   not a json. The feed is not given the record, now or later: what a replica
   has in memory is not what its master has any more. Who takes a permission
   from it must load the store again, or stop. It is not called for a record
   whose file the master deleted since (its key, or a purge).
   It is called once for each record not read, from inside the feed, so it
   must not close the topic nor shut the tranger: post an event to yourself.
   One per tranger; NULL takes it away. Always returns 0.
*/
typedef void (*tranger2_lost_record_callback_t)(
    json_t *tranger,
    json_t *topic,
    const char *key,
    void *user_data
);
PUBLIC int tranger2_set_lost_record_callback(
    json_t *tranger,
    tranger2_lost_record_callback_t callback,
    void *user_data
);

/*
   The handle refuses every append until it gets keys that encrypt
   (tranger2_set_keys()), as a store with the marker does. For the caller
   that was told to give keys and could not (a key file that does not
   load): the store then never writes plain records by that failure.
   Nothing is written to the store. Always returns 0.
*/
PUBLIC int tranger2_require_keys(json_t *tranger);

/*
   The oldest SDK that can open this store (7.38.0): to write it with
   `to_write`, as a master does, else to read it. "" when any SDK can. NOT
   yours: it is of the tranger.

   A store with encrypted records or with compressed files needs "7.36.0".
   The master writes it in the store, in `__timeranger2__.min_sdk`, before
   it writes the first one. tranger2_startup() of an SDK older than that is
   a CRITICAL with `on_critical_error`, and returns NULL. The versions only
   go up: to open a store again with an older SDK, take away first what
   it does not know (tranger2_expand_key_files()) and then remove the file.
*/
PUBLIC const char *tranger2_min_sdk_version(json_t *tranger, BOOL to_write);

/*
   `callback` is called each time the version of above goes up while the
   store is open (7.38.0): keys are set, a file is compressed, or a file
   that an SDK 7.36 or 7.37 compressed is read, that wrote no version. It is
   called from the function of the tranger that did it, so it must not shut
   the tranger. Only for a master: a replica never moves the version. One
   per tranger; NULL takes it away. Always returns 0.
*/
typedef void (*tranger2_min_sdk_callback_t)(json_t *tranger, void *user_data);
PUBLIC int tranger2_set_min_sdk_callback(
    json_t *tranger,
    tranger2_min_sdk_callback_t callback,
    void *user_data
);

/*
   Call `callback` when this process has a store open as its master, at the
   end of tranger2_startup(): who watches the stores of a yuno knows them all,
   also the ones that no C_TRANGER opens. `gobj` is the one given to
   tranger2_startup(), it can be NULL. A replica is not said. One for the
   process, C_YUNO sets it; NULL takes it away. Always returns 0.
*/
typedef void (*tranger2_store_opened_callback_t)(json_t *tranger, hgobj gobj);
PUBLIC int tranger2_set_store_opened_callback(
    tranger2_store_opened_callback_t callback
);

/*
   Does the store of this directory encrypt its records? Asked to the disk
   (its marker), so nobody has to have the store open. FALSE for a directory
   that is no store.
*/
PUBLIC BOOL tranger2_is_encrypted_store(const char *directory);

/*
   Durability against a power cut. An append does not wait for the disk
   (write(), no fsync()): the kernel has the bytes, so a yuno that dies
   loses nothing, and a machine that loses power loses what the kernel had
   not written yet, some seconds. This call asks the kernel to write NOW
   everything the filesystem of the store holds (syncfs() on the directory
   of the store), and returns when it is on the disk. Called once a second,
   a power cut loses one second at most.

   It BLOCKS the caller for the time of the write, and that time includes
   what the other processes of the machine have to write in the same disk:
   under a millisecond with a quiet disk, hundreds of them with a busy one.
   A yuno that serves does not call it on a timer: tranger2_start_sync() is
   for that. This one is for the stop of the store, and for a program with
   no event loop. A call with nothing written by this process since the
   last one does nothing, with no system call. MASTER-only: a replica
   returns 0. It ends a tranger2_start_sync() that is on, whose callback is
   not called: all it had to write is on the disk.

   Return 1 when it synced, 0 when there was nothing to sync, -1 on error
   (logged).
*/
PUBLIC int tranger2_sync(json_t *tranger);

/*
   The same without blocking: the files and directories that the store
   touched since the last time are written one by one with the fsync() of
   io_uring, 32 at once, and `callback` is called from the event loop when
   they are on the disk.

   Return 1 when it is on: `callback` will be called, once.
          0 when all is on the disk already: `callback` is NOT called.
         -1 on error (logged): `callback` is NOT called.

   With `result` 0, `gen` is the tranger2_write_gen() of the moment of the
   call: every append made until then is on the disk. With `result` -1
   (logged) `gen` is the one of the END of the sync: some of what was
   appended until then may not be on the disk, also what was appended while
   the sync was on, and it may be lost: the kernel gives up the bytes that
   the disk refused, and says it once. The next call tries those files
   again and can answer 0, which says nothing of the bytes given up: do not
   acknowledge with it what a -1 covered.

   A call while one is on starts nothing and returns 1: the callback to come
   is the one of the first call. It says up to what `gen` it goes; if that is
   not enough, call again from there.

   The first call of a handle blocks: it is a syncfs(), for what the handle
   wrote before, and for what a process that died left in the kernel. It
   answers 0 or -1. From then on the store remembers what it touches. With
   no event loop in tranger2_startup() every call is that one.

   `callback` can call this function again, and it can shut the tranger
   down. tranger2_stop() and tranger2_sync() end the one that is on, and its
   callback is not called.

        PRIVATE void synced(json_t *tranger, uint64_t gen, int result, void *user_data)
        {
            if(result == 0) {
                // all that was appended up to `gen` is on the disk
            } else {
                // what was appended up to `gen` may be lost, for good
            }
        }

        tranger2_append_record(tranger, "tracks", 0, 0, &md, jn_track);
        uint64_t my_gen = tranger2_write_gen();
        if(tranger2_start_sync(tranger, synced, gobj) == 0) {
            // on the disk already
        }
*/
typedef void (*tranger2_sync_callback_t)(
    json_t *tranger,
    uint64_t gen,
    int result,
    void *user_data
);
PUBLIC int tranger2_start_sync(
    json_t *tranger,
    tranger2_sync_callback_t callback,
    void *user_data
);

/*
   The number of the last write of a row by this process, in any store: each
   append raises it. See tranger2_start_sync().
*/
PUBLIC uint64_t tranger2_write_gen(void);

/*
   Convert string "s|s|s" or "s s s" or "s,s,s"
   or any combinations of them to system_flag_t integer
*/
PUBLIC system_flag2_t tranger2_str2system_flag(const char *system_flag);

/*
   Create a topic if it does not exist (alias: create table), then open and
   return it.

       HACK IDEMPOTENT: if the topic already exists it is just opened; the
       creation branch is skipped.

   Creation is MASTER-ONLY: on a non-master (or a master that lost its lock at a
   stop, see tranger2_stop), if the topic directory is absent the call fails,
   and an existing topic is opened read-only, nothing written. On the master it
   writes topic_desc.json / topic_cols.json /
   topic_var.json plus the keys/ and disks/ subdirs. If `jn_var`'s topic_version
   is greater than the on-disk one, topic_cols.json is REPLACED and then
   topic_var.json (temporary file + rename each, both fsync'ed with their
   directory; the treedb counter `last_rowid_id` is carried over). When either cannot be
   written the call returns NULL (logged) and the topic is not opened: the
   version on disk has not moved, and the next create tries again.

   Key type: if `system_flag` carries no key-type bit it defaults to
        sf_string_key   if pkey is defined
        sf_int_key      otherwise

   `jn_topic_ext`, `jn_cols` and `jn_var` are all owned (consumed here, even on
   every error path).

   Return: the topic — NOT YOURS (it lives inside tranger["topics"]). NULL on
   error (empty topic_name, directory missing on a non-master, empty pkey, no
   resolvable key type, a NEW topic that cannot be made whole, topic_cols.json
   or topic_var.json that cannot be written at a version change, or the topic
   that cannot then be OPENED: see the causes of tranger2_open_topic(), a
   topic_desc.json missing or not loading, keys/ that cannot be listed).
   A new topic is made whole or not at all: when its directory,
   topic_desc.json, topic_cols.json, topic_var.json, keys/ or disks/ cannot
   be made, the directory it made is removed, nothing is kept in memory, and
   NULL is answered ("Cannot create topic: it is not whole, what was made is
   removed"); the next create starts again from nothing. That last line is
   the one CRITICAL at the tranger's on_critical_error: the failures before
   it are logged without the exit bits, so with LOG_OPT_EXIT_ZERO the process
   exits only once what was made is removed.
*/
PUBLIC json_t *tranger2_create_topic( // WARNING returned json IS NOT YOURS
    json_t *tranger,    // If the topic exists then only needs (tranger, topic_name) parameters
    const char *topic_name,
    const char *pkey,
    const char *tkey,
    json_t *jn_topic_ext,   // owned, See topic_json_desc for parameters
    system_flag2_t system_flag,
    json_t *jn_cols,    // owned
    json_t *jn_var      // owned
);

/*
   Open a topic from disk into memory: load its desc/var/cols, build the in-memory
   key cache, register it under tranger["topics"], and (master + yev_loop) start
   the inotify watcher on its disks/ directory.
   HACK IDEMPOTENT: if already opened, the SAME json_t topic is returned without
   reloading.
   `verbose` TRUE logs an error when the topic directory does not exist.
   Return: the topic — NOT YOURS (owned by tranger["topics"]). NULL on empty name,
   a non-existent topic directory, a topic_desc.json that is missing ("Not a
   topic") or does not load, or a keys/ directory that cannot be listed
   (opendir() or readdir() fails): the topic is then NOT opened -- opened
   empty, a key nobody read would look like a key that does not exist -- and
   the next open tries again. A KEY directory that cannot be listed does not
   fail the open: the key is flagged `unlisted` (see tranger2_open_iterator).
*/
PUBLIC json_t *tranger2_open_topic( // WARNING returned json IS NOT YOURS
    json_t *tranger,
    const char *topic_name,
    BOOL verbose
);

/*
   Get an opened topic by its topic_name, lazily opening it (with verbose=FALSE)
   if not yet in memory.
   HACK a topic can exist on disk but is not opened until tranger2_open_topic().
   Return: the topic — NOT YOURS. NULL if it cannot be opened, and in that case
   an ERROR is logged (callers that expect a possible miss, e.g. delete_topic,
   probe with access() first to avoid the log).
*/
PUBLIC json_t *tranger2_topic( // WARNING returned json IS NOT YOURS
    json_t *tranger,
    const char *topic_name
);

/*
   Write "<tranger directory>/<topic_name>" into the caller buffer `bf`.
   Pure string build: it does NOT validate that the topic exists on disk or in
   memory. Returns 0, or -1 (logged, `bf` empty) for a topic name that is not
   a single directory component of the store (a '/', "..", a leading '.').
*/
PUBLIC int tranger2_topic_path(
    char *bf,
    size_t bfsize,
    json_t *tranger,
    const char *topic_name
);

/*
   Return an array of the names (strings) of the topics currently OPENED in memory
   (from tranger["topics"]) — not a disk scan. Compare tranger2_list_topic_names(),
   which scans the database directory on disk.
   Return is yours; never NULL (empty array when no topic is opened).
*/
PUBLIC json_t *tranger2_list_topics( // return is yours
    json_t *tranger
);

/*
   Return an array of names (strings) of every subdirectory found in the tranger
   database directory on disk — each subdir is treated as a topic. Disk scan on
   every call (no caching); any subdirectory counts (not validated as a real
   topic); order is filesystem-dependent.
   Return is yours. NULL (logged, and in gobj_log_last_message()) when the
   directory cannot be listed: a store that cannot be listed is not a store
   with no topic (up to 7.25.4 it answered an empty array, with no log).
*/
PUBLIC json_t *tranger2_list_topic_names( // return is yours, WARNING works in disk, not in memory
    json_t *tranger
);

/*
   Return an array of the key names (strings) of a topic, read from its in-memory
   `cache`. Return is yours; never NULL — a missing topic yields an EMPTY array.
   Slow for thousands of keys (O(n), allocates a string per key).
*/
PUBLIC json_t *tranger2_list_keys(// return is yours, WARNING fn slow for thousands of keys!
    json_t *tranger,
    const char *topic_name
);

/*
   The keys of a topic that `rkey` (PCRE2) matches, judged as
   tranger2_open_list() judges the keys of a keyless list with an `rkey`:
   the same refused forms, the same limits for each key, RKEY_LOAD_BUDGET_MS
   (2 s) for all of them, and a local caller's cap of compiled code (64 KB).
   A key its rkey cannot judge in its own time is not in the answer (a
   WARNING says it). An empty rkey: every key, as tranger2_list_keys().
   Return is yours. NULL when the rkey is refused (malformed, a refused
   form, or its judgements pass 2 s): the cause is in
   gobj_log_last_message(). tr2keys --rkey uses it, so tr2keys and tr2list
   --rkey choose the same keys.
*/
PUBLIC json_t *tranger2_list_keys_by_rkey( // return is yours, NULL: refused
    json_t *tranger,
    const char *topic_name,
    const char *rkey
);

/*
   Get the topic size (total record count across all keys), summed from the
   in-memory cache counters (not a live disk count). Returns 0 if the topic is
   not found (ambiguous with a genuinely empty topic). Slow for thousands of keys
   (iterates every key).
*/
PUBLIC uint64_t tranger2_topic_size( // WARNING fn slow for thousands of keys!
    json_t *tranger,
    const char *topic_name
);

/*
   Get the record count of one `key` of a topic (from the in-memory cache
   counter). If `key` is empty it falls back to tranger2_topic_size() (the whole
   topic). Returns 0 if the topic is not found.
*/
PUBLIC uint64_t tranger2_topic_key_size(
    json_t *tranger,
    const char *topic_name,
    const char *key
);

/*
   TRUE if a file of the `key`, or its directory, could not be read when its
   cache was built: its records are in no count, so a size of 0 does not say
   that the key is empty. If `key` is empty, any key of the topic. Ask it
   before a delete that trusts the size. FALSE if the topic is not found.
*/
PUBLIC BOOL tranger2_topic_key_unreadable(
    json_t *tranger,
    const char *topic_name,
    const char *key
);

/*
   Get the time span of one `key` of a topic, from the in-memory cache totals
   (maintained on load and on every append):

        {"fr_t": t, "to_t": t, "fr_tm": tm, "to_tm": tm, "rows": n}

   `rows` is the live count, the rows that can be read. A key whose old files
   were deleted (tranger2_delete_key_files()) also has `"purged": n`, its
   base: the rows of the files deleted. Its live rowids are purged+1 ..
   purged+rows, and its last g_rowid is purged+rows. A key never purged has
   no `purged`. On a replica, `"renumbered": n` counts how far the g_rowids
   of the key moved when it took a base of the master that counted rows it
   had not (a file it had flagged unreadable): whoever keeps positions of the
   key outside its iterators moves them by it.

   `t`/`tm` are in the topic's own unit: seconds, or milliseconds when the topic
   sets sf_t_ms / sf_tm_ms (see `system_flag` in the topic desc).
   Return is yours. NULL (silent) if the topic or the key is unknown.
*/
PUBLIC json_t *tranger2_topic_key_range( // return is yours
    json_t *tranger,
    const char *topic_name,
    const char *key
);

/*
   TRUE if `name` can name a topic, a treedb, a column, a hook: THE name rule
   of timeranger2 and treedb, kept in one place. A name is a directory (a
   topic is `<database>/<topic>/`), a key of the in-memory json and a
   segment of the kw paths built from it, so it must not be empty, "." or
   "..", nor hold '/' or the path delimiter '`'. A leading '.' is allowed.
   Silent: the caller says what the name was for.
*/
PUBLIC BOOL tranger2_name_is_identifier(
    const char *name
);

/*
   Why `name` cannot name a NEW topic handed from OUTSIDE (a command), or
   NULL. The directory of a store holds, beside its topics, what the
   libraries keep there, and a topic of that name is a directory over it,
   now or when the file is written later (a store that does not exist yet):
   - a leading '.': hidden names (`.blobs` of a treedb, the temporary
     `.<treedb>.treedb_schema.json.tmp` of apply-schema);
   - a leading "__": the namespace of the system (`__timeranger2__.json`,
     the system topics of a treedb `__snaps__`, `__graphs__`, `__assets__`,
     `__icons__`);
   - a ".json" suffix: the files of a store (`__timeranger2__.json`,
     `<treedb>.treedb_schema.json`, `<msg2db>.msg2db_schema.json`);
   - a ".bak" suffix: the backup of a topic (tranger2_backup_topic()).
   The name rule (tranger2_name_is_identifier()) is not asked here.
   Silent: the caller says what the name was for.
*/
PUBLIC const char *tranger2_reserved_name_fault(
    const char *name
);

/*
   Why `jn_var` cannot be the topic_var.json of a topic handed from OUTSIDE
   (a command), or NULL. NULL or a json null is no var. Else a dict, which
   the tranger merges into the topic it opens:
   - none of the fields the tranger keeps itself (the topic's desc and its
     run-time state: `topic_name`, `pkey`, `system_flag`, `directory`,
     `cache`, `lists`...), which an open does not read from the var;
   - no `system_topic`: it marks a topic nothing deletes, the system's;
   - `topic_version` an integer, 0 to TRANGER2_VERSION_MAX;
   - `last_rowid_id` an integer, 0 or more (the counter of a rowid key).
   Silent: the caller says it.
*/
PUBLIC const char *tranger2_topic_var_fault(
    json_t *jn_var
);

/*
   TRUE if the topic is currently OPEN in this tranger. Silent (a closed topic
   is a legitimate answer, not an error).

   WARNING a topic OWNS the iterators, rt_mem and rt_disk handles opened on it:
   tranger2_close_topic() closes them all (tranger2_close_all_lists) and frees
   the topic. Anyone caching such a handle must therefore check the topic is
   still open before touching it — the handle is dead memory once it is not.
*/
PUBLIC BOOL tranger2_topic_is_open(
    json_t *tranger,
    const char *topic_name
);

/*
   Return the topic_name string stored in a topic object. Takes the TOPIC object
   (not tranger + name). The returned pointer is borrowed (owned by the topic
   json; valid while the topic lives) — do not free it. "" if absent.
*/
PUBLIC const char *tranger2_topic_name(
    json_t *topic
);

/*
   Close an OPENED topic: close its fds, stop the master disk watcher, drop all
   its lists/iterators, and remove it from tranger["topics"] (frees the topic
   memory). Affects memory only — does NOT touch disk. Returns -1 (with an error
   log) if the topic was never opened, else 0.
*/
PUBLIC int tranger2_close_topic(
    json_t *tranger,
    const char *topic_name
);

/*
   Delete a topic (alias: delete table): close it in memory, move its
   directory to `.deleted_topic.<pid>.<start>.<n>` of the store (a rename():
   the topic is there whole, or its name is free), then remove that directory
   -- irrecoverable. What cannot be removed is logged, and swept at the next
   tranger2_startup() of the master: the topic is deleted all the same (0).
   Returns 0 as a no-op if the directory does not exist (supports pre-creation
   cleanup). Returns -1 if the topic cannot be opened, is a system_topic, or
   its directory cannot be moved: it stays on disk as it was, closed.
*/
PUBLIC int tranger2_delete_topic(
    json_t *tranger,
    const char *topic_name
);

/*
   Backup topic and re-create it.
   If ``backup_path`` is empty then it will be used the topic path
   If ``backup_name`` is empty then it will be used ``topic_name``.bak
   If overwrite_backup is true and backup exists then it will be overwrite
        but before tranger_backup_deleting_callback() will be called
            and if it returns TRUE then the existing backup will be not removed.
   Return the new topic, or NULL (logged). A failure after the topic was
   closed (the backup exists and overwrite_backup is FALSE, topic_desc.json
   does not load, the rename fails) opens the topic again as it was: a
   caller that held the old topic takes it again with tranger2_topic().
   So does a failure after the rename, when the new topic cannot be created
   (ENOSPC, a mkdir that fails): what the create left is removed and the
   backup is moved back first. Only when it cannot be moved back is nothing
   opened: logged CRITICAL, the data is in the backup.
   The create of a backup runs with the exit bits of on_critical_error off
   (LOG_OPT_EXIT_ZERO, LOG_OPT_EXIT_NEGATIVE, LOG_OPT_ABORT): its failure is
   recovered, so its CRITICALs are logged and do not end the process, also in
   a tranger that exits on a CRITICAL (the MQTT broker's queues). Up to 7.25.4
   such a tranger exited before the backup was moved back.
*/

typedef BOOL (*tranger_backup_deleting_callback_t)( // Return TRUE if you control the backup
    json_t *tranger,
    const char *topic_name,
    const char *path
);
PUBLIC json_t *tranger2_backup_topic(
    json_t *tranger,
    const char *topic_name,
    const char *backup_path,
    const char *backup_name,
    BOOL overwrite_backup,
    tranger_backup_deleting_callback_t tranger_backup_deleting_callback
);

/*
   Write topic vars. MASTER-ONLY. MERGES `jn_topic_var` into the existing
   topic_var.json (update, not replace) and persists it through
   topic_var.json.new and a rename(): the file on disk is the old one or the new
   one, never a truncated one (safe against the death of the process; not
   fsync'ed, so not against a power cut). The in-memory topic takes the values,
   except the immutable desc fields, only when the file did. `jn_topic_var` is
   owned (consumed, even on error). Returns 0, or -1 if it is NULL/not a dict,
   the handle is not master, or the file cannot be written.
*/
PUBLIC int tranger2_write_topic_var(
    json_t *tranger,
    const char *topic_name,
    json_t *jn_topic_var  // owned
);

/*
   Write topic cols. MASTER-ONLY. REPLACES the topic's cols WHOLESALE — both the
   in-memory topic["cols"] and topic_cols.json (not a merge). `jn_cols` (a dict or
   a list) is owned (consumed, even on error). Returns 0, or -1 if it is NULL/not
   dict|list, the handle is not master, or the file cannot be written: the file
   is replaced through `topic_cols.json.new` and a rename(), fsync'ed with its
   directory (safe against a power cut: a topic_version change writes these
   cols before the version), and the memory takes the new cols only when the
   file did.
   NOTE: a cols change must bump the topic's topic_version (and schema_version for
   structural changes) or the persisted topic_cols.json masks the new schema.
*/
PUBLIC int tranger2_write_topic_cols(
    json_t *tranger,
    const char *topic_name,
    json_t *jn_cols  // owned
);

/*
   Return a fresh descriptor dict of a topic: {topic_name, pkey, tkey,
   system_flag, topic_version, cols} where `cols` is the columns as a LIST.
   Return MUST be decref'd. NULL if the topic cannot be opened (error logged).
*/
PUBLIC json_t *tranger2_topic_desc( // Return MUST be decref
    json_t *tranger,
    const char *topic_name
);

/*
   Return a topic's columns as a LIST (array). Return MUST be decref'd. NULL if
   the topic cannot be opened. (old tranger_list_topic_desc())
*/
PUBLIC json_t *tranger2_list_topic_desc_cols( // Return MUST be decref, old tranger_list_topic_desc()
    json_t *tranger,
    const char *topic_name
);

/*
   Return a topic's columns as a DICT keyed by column id. Return MUST be decref'd.
   NULL if the topic cannot be opened. (old tranger_dict_topic_desc())
*/
PUBLIC json_t *tranger2_dict_topic_desc_cols( // Return MUST be decref,old tranger_dict_topic_desc()
    json_t *tranger,
    const char *topic_name
);

/*
    The time a TEXT says, read as timeranger2 reads a text time bound of a
    match_cond (from_t, to_t, from_tm, to_tm) and a text tkey -- one rule
    for both, the command parser's for an integer:
      - "" is no time: 0 (no bound; no tkey value).
      - The text of a JSON integer, -?(0|[1-9][0-9]*), is that integer, in
        the unit of its axis ("1761000000000" on a ms axis is milliseconds,
        "-5" a negative, relative bound). Past what a json_int_t holds it is
        -2, of any length (*why "an integer past what a time holds").
      - Any other text longer than 256 bytes is refused (*why "a time text
        longer than 256 bytes"): no date needs more, and the reading takes
        time that grows with the length of a text that may come from a
        peer.
      - A text written as another number is refused: blanks around it
        (" 5", "5 "), leading zeros ("007"), a '+' ("+5"), decimals or an
        exponent ("10.5", ".5", "1E5"), a decimal comma ("1,5", "10,5",
        ",5", "5,"), or words that are all digits, between blanks and
        commas ("5 5", "2026 10 01", "2026, 10, 01", ", 5"). It is never
        read as a date: up to 7.29.3 a bound read it with strtoll() (" 5"
        was 5, "10.5" 10), and approxidate() reads "1,5" as May 1, "5 5"
        as May 5, "2026 10 01" as January 10.
      - Nor is a text that holds such numbers among other words. Its words
        are parted as approxidate_careful() parts them: by blanks, commas,
        '_', and a '.' that is not between two digits ("Oct. 1", "3 pm.";
        "01.10.2026" is one word); where letters and digits touch ("Oct1"
        is "Oct 1", "1 2thu" "1 2 thu", "5the5" "5 the 5"), but for an
        ordinal ("5th") and the 'T' of ISO 8601 ("2026-10-01T10:00"); and
        by the '-' or '/' of a date with a month name ("Oct-1-5" is "Oct 1
        5", "01/Oct/2026" "01 Oct 2026"). A comment ("(CEST)") is passed
        over whole, also between a count and its am/pm or unit, as the
        reader passes over it ("Oct 1 5 (CEST) pm" is 17:00 CEST; up to
        7.29.3 it was 2005-10-01). "ago", "at", "on", "the", "of" and a weekday are passed
        over, as approxidate_careful() passes over them: they part no
        digits ("5 the 5" is "5 5") and no month from its day ("march the
        5 2026" is March 5). The reader takes "ago" only right after its
        count: "1 day 5 ago" is no date (it was October 4).
        - A comma between two digits ("1,5 days ago", "2026,10,01",
          "1,5:29"), read as September 26, January 10, the 1st at 05:29.
          Three are a date's and kept: the decimal comma of the seconds of
          a clock time ("2026-10-01T10:00:00,500Z"; not "10:00,5", read as
          the 5th); a comma that closes a date before its hour, a clock
          time or an hour with am/pm ("2026-10-01,10:00", "1 Oct
          2026,10:00", "Oct 1,3 pm"; not "1 2,10:00", read as February 1,
          nor "2026,10:00"); and one between a day and a year after a
          month name ("Oct 1,2026", "Oct 1,26"; not "Oct 1,50 days ago",
          whose 50 is a count).
        - Two or more words of digits in a row ("5 5 ago", "2026 10 01
          10:00", "12 2026 10:00", "2026_10_01"), read as May 5, January
          10, October 12. A run of digits is a date only as a person
          writes one: day month year ("01 10 2026", "01 10 2026 10:00";
          with numbers alone the year has 4 digits, "1 2 34" is refused),
          or after the name of a month, 3 letters or more of it in any
          case, a day, or a day and a year of 4 or 2 digits ("Oct 1",
          "1 Oct 2026", "Oct 1 2026", "Oct 1, 2026", "Oct 1 26", "Sept. 1
          2026"; after another word it is refused: "yesterday 1 2026" is
          read as September 30). After a day and a month name, in either
          order, only a year of 4 or 2 digits ("1 Oct 2026", "Oct 1st 26";
          "1 Oct 5", "Oct 1st 2" and "Oct 1 10:00 5" are refused, read as
          2005 and 2002). An ordinal is a day: after it, with no month
          name, only a month and a year of 4 digits ("1st 10 2026"; "5th
          2026", the 5th of a month the text does not say, and "5th 2",
          February 5, are refused). A number alone is no hour: "Oct 29 10"
          is 2010-10-29; after "at" (or "at the") a person means a time,
          and approxidate_careful() refuses a number alone there, of any
          value ("Oct 1 at 10", "at 3", "Oct 1 at 24", "Oct 1 at the 10"),
          a count back ("at 5 days", "at 2 fridays ago", "at -1d", "at last
          friday"), and a number with dots and no year of 4 digits ("at
          10.30", "at 10.30.00"); "Oct 1 at 10:00", "Oct 1 at 10 pm", "at
          15h" and "at 10h30" (15:00 and 10:30, as Spanish and French
          write them), "at 5 Oct 2026" and "at 5 of October" (a day before
          a month name) are dates.
        - A number that a unit, am/pm or a weekday follows is a count
          ("5 days", "3 pm", "3pm", "2 fridays"): it ends a run and is not
          in it, and the run before it must be a date, even of one number:
          "Oct 1 2026 3 pm", "01 10 2026 5 days ago" are dates; "12 10 pm"
          (read as the 12th at 22:00), "5 5 pm", "2026 3 pm" and "1 5days
          ago" are refused. After a month, a day or a year, a number
          before a weekday is that date's ("Oct 1 2026 Thu", "Oct 5
          friday"), and so is a year (4 digits, 1970-9999) before any
          weekday, as approxidate_careful() reads them ("Oct 1 2026
          thursdays" is no date; and "2026 Thu", a weekday with no day, is
          refused by approxidate_careful()). The weekday is not checked
          against a date: "Oct 5 2026 friday" is Monday, October 5; beside
          a day counted from today approxidate_careful() refuses a weekday
          that is not that day's ("now Mon" on a Wednesday; the day the
          text counted, in the zone said or the UTC offset of now), and a
          second weekday ("Mon Thu now"). A 12 that noon or midnight
          follows is their hour, right after "at" or with no date before
          it, as approxidate_careful() reads it: it ends a run too ("Oct 1
          2026 at 12 noon" is a date; "2026 12 noon" is refused).
        - Not refused: epoch seconds (9 digits or more, no leading zero)
          alone with a comment, "1761000000 (UTC)", "(EST) 1761000000",
          as "1761000000 UTC" (refused for a while). Without a comment a
          blank or a mark about them leaves a number, refused as " 5" is:
          " 1761000000", ", 1761000000", "_1761000000".
        A DOT between digits cannot be refused by its shape: "1.10 2026"
        and "01.10.2026" are dates (day.month), and only
        approxidate_careful() judges it.
      - Any other text is a date, read by approxidate_careful(), and taken
        to milliseconds when `in_ms`; `end_of_second` (an end bound) then
        takes the last millisecond of its second. approxidate_careful() is
        lenient past these shapes ("yesterday 10.30" is now): a time that
        must be exact is written as an integer or as ISO 8601. A local
        time that a change of hour repeats is its first one, and one that
        a change of hour skips is read with the offset before the change
        (in Madrid "2026-10-25 02:30" is 02:30 +0200, "2026-03-29 02:30"
        03:30 +0200), whatever text was read before it; am/pm with no
        hour ("today pm"), a day word right after "at" ("at yesterday")
        and "never" with a zone ("never (+0200)") are no date, and an
        offset after a date or a day is its zone ("yesterday +0000"): not
        one glued to the digits of a date with only a day before it
        ("2026-10-01-10:00"), but one right after the digits of a clock
        time ("2026-10-01T10:00-05:00") or after a clock time, noon or
        epoch seconds said before it ("10:00 2026-10-01-0500",
        "1790000000-0500"), where a minus sign, a count and its unit is a
        duration ("10:00 2026-10-01-1d" is September 30 at 10:00) but
        where an offset can stand four digits are that offset ("10:00
        -0500 hours", "noon -0500 hours", "2026-10-01 -0500 hours" are
        no date); nor, with no clock time, one outside
        -12:00..+14:00 ("now-2026"). A run of 12 digits with a sign after
        it is no date ("202610011000-0500": a date and a time with no 'T',
        epoch seconds have 11 digits at most). A
        count right after a month name, with no day in the text, is no
        date ("Oct 1 pm", "Jan 1 pm", "Oct 5 days ago"), and nor is a day
        counted back that the zone skipped whole ("yesterday noon" in Apia
        on 2011-12-31).
    Return 0 and the time in *value; -1 for a text that is no time, -2 for
    a time past what a json_int_t holds (an integer of 300 digits too);
    *why (when not NULL) says it.
    Nothing is logged: the text comes from a peer or a user, the caller
    says it.
*/
PUBLIC int tranger2_time_of_text(
    const char *text,
    BOOL in_ms,
    BOOL end_of_second,
    json_int_t *value,
    const char **why
);

/*
    The time a json STRING says, judged whole: tranger2_time_of_text() of
    its text, and -1 for a string with a NUL inside ("5\u0000junk", from
    json_stringn() or a json loaded with JSON_ALLOW_NUL; *why "a text with
    a NUL in it"), or for a `jn_text` that is no string. This is how a
    text bound of a match_cond and a text tkey are read: the C text of
    such a string stops at the NUL, and "5\u0000junk" was the tkey 5.
*/
PUBLIC int tranger2_time_of_json_text(
    json_t *jn_text,    // NOT owned
    BOOL in_ms,
    BOOL end_of_second,
    json_int_t *value,
    const char **why
);

/*
    The time tranger2_append_record() keeps as the __tm__ of `record` in the
    topic `topic` (the json of an open topic): the value of its tkey -- an
    integer as it is, a string read by tranger2_time_of_json_text() (a
    JSON integer text as that integer, a date in the unit of the tm axis;
    a string with a NUL inside is no time) --, 0
    when the topic has no tkey or the record no value of it (or "").
    `*fits` is FALSE when an md2 row cannot keep that time: negative, or
    past TRANGER2_MAX_TIME, and for a string that is no time (0 returned;
    up to 7.29.3 a text that is no date was NOW). The append keeps such a
    time cut (and logs it): a caller that takes the tkey from a peer refuses
    the record on `*fits` FALSE, before the append.
*/
PUBLIC uint64_t tranger2_record_tkey_time(
    json_t *topic,      // NOT owned
    json_t *record,     // NOT owned
    BOOL *fits
);

/*
    Append a new record to a topic. The primary key (`pkey`) and time key (`tkey`)
    are extracted from `jn_record` per the topic schema. MASTER-ONLY.
    If `__t__` is 0 the time is set to now (milliseconds if the topic is sf_t_ms,
    else seconds). The new record's metadata is returned through the required
    `md_record_ex` out-param (NOT the return value), its global rowid included
    (`md_record_ex->g_rowid`). `jn_record` is owned (consumed, even on error).
    The record is stored WITHOUT a `__md_tranger__` (one it carries from an
    earlier append or a load is dropped: it is metadata, not content), and the
    function adds one only to the record it hands to the realtime lists that
    take it (a list on the key that is not `only_md`). It is not added FOR the
    caller: read the out-param. The function owns the record and changes it IN
    PLACE, so a caller that keeps a reference of its own (json_incref before
    the call) sees both: the carried `__md_tranger__` gone, and a fresh one
    when a list took the record (plus `__rowid__` on an sf_rowid_key topic).
    The content is written before the md2 row. When the md2 cannot be opened,
    created, sought or written, the append is not acknowledged (-1) and the
    content is cut back to where the record began (a partial md2 row too).
    An append into a file flagged unreadable at the cache build counts the
    file again first: readable now, the file gets its cell and loses its
    flag; still unreadable, the append is refused (-1, nothing written) --
    its row would follow rows no cell counts.
    An append into a key flagged unlisted at the cache build lists the key
    again first: listed now, its cache is built again from the disk and the
    append goes on; still unlisted, the append is refused (-1, nothing
    written).
    An md2 row keeps 44 bits of each time (TRANGER2_MAX_TIME): a `__t__`, or
    a time of the tkey (tranger2_record_tkey_time()), that does not fit is
    appended CUT, as it always was, and logged as an ERROR. A caller that
    takes times from a peer asks tranger2_record_tkey_time() first. A tkey
    that is a text that is no date is refused, with a WARNING and nothing
    written (up to 7.29.3 it was NOW, in silence).
    Return: 0 on success, -1 on error (record NULL, not master, topic not found,
    missing/oversized pkey, a tkey that is a text that is no date, an unsafe key that would escape keys/, a file of
    the key flagged unreadable, a key flagged unlisted that still cannot be
    listed, or a write that failed).
*/
PUBLIC int tranger2_append_record(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,         // if 0 then the time will be set by TimeRanger with now time
    uint16_t user_flag,
    md2_record_ex_t *md_record_ex, // required, to return the metadata
    json_t *jn_record       // JSON owned
);

/*
    Append several records of one topic in one call: a burst that the caller
    has in hand (the messages of a queue, the rows of a frame). The records
    that go one after the other to the same key are written with one write of
    contents and one of md2 rows, not four system calls each. The records of a
    list whose keys all differ cost the same as one tranger2_append_record()
    each.
    It loses nothing: when it returns, each record is where
    tranger2_append_record() leaves it, with the same bytes, cache, metadata
    and realtime lists, in the order of the list.
    The records are appended in order and the first one that cannot be
    appended ends the call (logged): the ones before it are in the topic, that
    one and the ones after it are not.
    Return: how many records were appended, from the first; less than the size
    of the list is an error, already logged. -1: no list, nothing done.

    Example:
        md2_record_ex_t md[3];
        json_t *jn_msgs = json_pack("[{s:s}, {s:s}, {s:s}]",
            "id", "a", "id", "a", "id", "a");
        if(tranger2_append_records(tranger, "msgs", 0, 0, md, jn_msgs) != 3) {
            // Error already logged
        }
*/
PUBLIC int tranger2_append_records(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,         // of all the records; 0: now
    uint16_t user_flag,     // of all the records
    md2_record_ex_t *md_records, // required, an array of as many as records, to return their metadata
    json_t *jn_records      // JSON owned, a list of records
);

/*
    Append a record whose content is already TEXT: one json object, as a
    peer sent it, written as it is -- no parse, no dump. The store reads
    what it needs from the text (json_scan_object_members()): it checks
    that the text is one json object that a read of the record parses
    (json_loadb with JSON_ALLOW_NUL), and takes the pkey and the tkey from
    it, as tranger2_append_record() takes them from a json. A text it
    refuses is never written, so a topic never holds a record nobody can
    read back.
    `content` is `content_len` bytes followed by a NUL (content[content_len]
    is 0, and is written as the end of the record, as json_dumps()'s is).
    It is NOT owned and not modified.
    The rest is tranger2_append_record()'s: the same checks of the key, the
    same write (one content, one md2 row, the same cut back of a failed
    write), the same cache and realtime lists. A list that wants the record
    gets it parsed once, for all the lists.
    Differences, all refused with an ERROR, nothing written:
      - a topic keyed by rowid (sf_rowid_key): its record gets a "__rowid__"
        member, which a text cannot be given; use tranger2_append_record();
      - a text that carries "__md_tranger__" (the metadata of an append; the
        json append drops it, the text append cannot cut it);
      - a string pkey with a NUL in it ("dx\u0000evil"): the json append
        takes it as "dx".
    The text keeps its spaces and escapes: the record is read back as the
    same json, not as the same bytes json_dumps() would write.
    Return: 0 on success, -1 on error.
*/
PUBLIC int tranger2_append_record_text(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,         // if 0 then the time will be set by TimeRanger with now time
    uint16_t user_flag,
    md2_record_ex_t *md_record_ex, // required, to return the metadata
    const char *content,    // NOT owned: content_len bytes of json text, and a NUL
    size_t content_len
);

/*
    Trace a record (or a node, that is a record) next to the ERROR it caused:
    whole, or only its topic and its "id" when the log must not show it.
    The log is not encrypted. It does not show a record of a store with
    keys, of a topic created with sf_cipher_record or that has an 'e2e'
    column, nor of a topic that is not open, of which nobody knows if it
    encrypts. With a NULL topic_name (not known) it shows the record when no
    open topic of the store hides its own.
    It is for an ERROR that nobody asked to trace. A dump behind a trace
    level is the choice of who sets the level, and uses gobj_trace_json().
*/
PUBLIC void tranger2_trace_record(
    json_t *tranger,        // NOT owned
    const char *topic_name,
    json_t *record,         // NOT owned
    const char *msg
);

/*
    Delete a whole record (= primary key) from a topic.
    Removes the `keys/<key>/` directory and every instance it
    holds. Irrecoverable. Only the master can delete.

    Propagates the deletion to:
      - in-memory subscribers (rt_mem, iterators, rt_disk in this
        process) that registered a key-delete callback via
        `tranger2_set_rt_key_deleted_callback()`;
      - external `rt_by_disk` followers, by removing the matching
        `topic/disks/<rt_id>/<key>/` subdirectories. Followers
        watching their `disks/<rt_id>/` recursively pick it up via
        the standard inotify channel and run the same callback
        fan-out on their side.

    See `tranger2_delete_instance()` for per-instance delete (the
    row in the .md2 index is marked dead and the payload bytes are
    optionally zeroed — irrecoverable, no resurrection).

    The directory of the key is first moved out of `keys/`, whole (a
    rename(), atomic: the key is there whole, or its name is gone), and
    then removed. A moved directory that cannot be removed is the key
    deleted all the same (0, logged; swept at the master's next open).

    Return 0, or -1 (logged): not master, a key with path metacharacters,
    the topic cannot be opened, or the directory of the key cannot be moved
    out of `keys/`. Then the key is on disk as it was, and NOTHING is
    announced (the propagation above runs only after the key left
    `keys/`); the key's cache is read again from the disk, and its
    iterators take their segments again from it (a filtered one rebuilds
    its index at once). Up to 7.27.5 a key without a base was removed in
    place, file by file: a removal that failed half way left some of its
    files, and the key read again from them numbered its rows anew.
*/
PUBLIC int tranger2_delete_key(
    json_t *tranger,
    const char *topic_name,
    const char *key
);

/* Legacy name kept as a source-level alias so existing callers
   keep compiling. New code should use `tranger2_delete_key`.
   Will be removed in a future major bump. */
#define tranger2_delete_record tranger2_delete_key

/*
    Delete the OLD FILES of a key, with every g_rowid kept: the third
    granularity of a delete, between a whole key (tranger2_delete_key())
    and one instance (tranger2_delete_instance()). It is what retention is
    made of: "keep the last 30 days" deletes, once a day, the files before
    now - 30 days. Only the master can delete. Design and contract in
    `kernel/c/timeranger2/DESIGN-retention.md`.

    Deleted: every file of the key whose id sorts BEFORE the id of the file
    that `before_t` would go to (`before_t` in the topic's unit of t: ms with
    sf_t_ms). The cut is by file and by the time of the append (__t__), never
    by tm: at least the period asked for is kept, and at most one file more.
    No row is read.

    The rows deleted go to the base of the key, `keys/<key>/.purged`, made
    durable (fsync of the file and of its directory) BEFORE any file is
    deleted. The remaining records keep their g_rowid, the next append gets
    the next one, and a crash leaves the key as it was or purged, never
    renumbered. A key purged whole keeps its directory and its base (rows 0),
    and goes on numbering. `tranger2_topic_key_size()` counts the live rows.

    Refused with -1 (logged, nothing deleted):
      - a cut in the future (its file sorts after the file of now): the
        file being written would go, and every append of the period after;
      - a topic whose file name mask gives ids that do not sort as time
        (tranger2_mask_sorts_as_time(): a tr_queue topic, %d-%m-%Y, %Y-%b);
      - a topic of a treedb or a msg2db open on the tranger: its keys are
        their nodes, written through them. But a topic of a treedb with the
        mark `history` in its schema is taken, all but the last file of a
        key: its last record is the node. The snaps are not looked at here:
        cut where treedb_history_cut() says;
      - a topic whose treedb or msg2db was closed, and it stays open in the
        tranger: nobody can say what is of a node or of a snap;
      - a key flagged unlisted, or with an unreadable file in the period:
        its rows are in no cell, and the base would miss them.

    An append whose __t__ falls in a purged period is refused afterwards.

    Return the rows deleted (0: nothing to do), -1 on error (logged). One
    -1 is a purge APPLIED: the base was written but its directory could not
    be fsync'ed -- the cache and the followers took the purge, and the files
    stay on disk until the next open of the master removes them.
    Cost: one file and two fsync() per key purged, plus 2-3 unlinks per file
    deleted. An owner purging thousands of keys does a slice per tick.
*/
PUBLIC json_int_t tranger2_delete_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t
);

/*
    The purge of tranger2_delete_key_files() -- the same cut, the same
    guards, the same base, the same answer -- with the files it takes out of
    the topic KEPT instead of lost: each purge of a key hard-links them into
    a new BATCH of `archive_directory`,

        <archive_directory>/<database>/<topic>/<key>/<upto>@<t>/
            <file_id>.json <file_id>.md2 [.unordered] [.tm_unordered]
            topic_desc.json topic_cols.json     (the schema, as it is now)
            manifest.json   {database, topic, key, files, rows,
                             first_g_rowid, last_g_rowid, upto, t}

    where `upto` is the last file id taken and `t` the time of the purge.
    What is done with a batch (sent to a backup machine, compressed, read)
    is the job of another process, which removes it when it is done: until
    then the disk is NOT freed. The SDK puts no limit on the archive.

    A batch is built as `.new-<upto>@<t>` and renamed when it is whole and
    durable: a name that starts with '.' is not finished, and a reader leaves
    it alone. When the base is written, an empty READY MARK is created in
    <archive_directory>/.ready/, named by the path of the batch under the
    archive with '%' written %25 and '/' written %2F: a reader watches that
    one directory. The mark is a hint (not fsync'ed; a failure is logged and
    the purge goes on): a batch without one is found by scanning the tree.
    The archive_sender yuno reads the archive this way. The batch is made
    durable BEFORE the base of the key, so:
      - a crash while it is built leaves a `.new-*`, removed by the next
        archive of the key; the key as it was;
      - a crash between the batch and the base leaves a whole batch of files
        that are still live: the next purge archives them again, in another
        batch (another `@<t>`). Until then the batch holds hard links to
        files of the topic, so a late append, tranger2_write_user_flag() or
        tranger2_delete_instance() changes them there too, after its
        manifest.json: two batches of one file id can differ, and the older
        one may not match its manifest. A reader takes a file id from the
        batch with the latest `@<t>`;
      - a base that cannot be written removes the batch: -1, nothing deleted.
    The followers see what a delete shows them, and the numbering is the
    same: with first_g_rowid of the manifest, row N of the k-th file is
    first_g_rowid + (the rows of the files before it) + N - 1.

    `archive_directory` must be an absolute path of a directory that EXISTS,
    on the filesystem of the topic (a hard link cannot cross filesystems),
    and neither inside the directory of the tranger nor holding it.
    Otherwise: -1, logged, nothing deleted. The levels under it are created.
    Cost: three fsync() more per key purged than a delete (four the first
    time a key is archived): about three times the time of a delete.
*/
PUBLIC json_int_t tranger2_archive_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t,
    const char *archive_directory
);

/*
    Compress the content of the old files of a key, or of all the keys of a
    topic (`key` empty): every file whose id sorts before the id of the file
    that `before_t` would go to. MASTER-ONLY, and nothing is compressed until
    somebody asks for it. See DESIGN-compression.md.

    The content of a file, `<file_id>.json`, is replaced by
    `<file_id>.zjson`. Its md2 does not change: g_rowid, the flags, the
    iterators, the lists and the pages are the same, and a record is read and
    appended as always (an append into a compressed file goes to a new
    `<file_id>.json` that the next pass merges). With keys in the store the
    file is encrypted too.

    Refused (NULL, logged): not the master, a topic or a key that does not
    exist, a cut in the future, and a mask whose ids do not sort as time
    (tranger2_mask_sorts_as_time()). With nothing to gain, and not counted: a
    file of 4096 bytes or less, and a late tail of less than 64 KB. Left as
    they are, counted in "files_left" and the first ones named with the
    cause: a file written in the last 10 seconds or while the job was on, one
    that another job has in hand, one that does not get smaller, one with
    records of two groups of keys, and one whose rows, content or keys are
    not good (all but the first two with a WARNING).

    The file is encrypted when the store encrypts, or when something in it
    is encrypted already: with the keyring of its records, whatever the group
    of the key is now, so it goes away with the keys of that group. With no
    encrypted record in it, with the key of the store.

    A program that reads the store must know the format: one of 7.35 or
    before does not find the content. tranger2_expand_key_files() goes back.

    The job works in slices, for a yuno that cannot stop meanwhile:

        tranger2_compress_t *job = tranger2_open_compress(
            tranger, "tracks", "", time_in_seconds() - 30*24*60*60, TRANGER2_COMPRESS
        );
        while(tranger2_compress_step(job, 5) > 0) {     // 5 milliseconds
            // let the yuno work: come back in the next turn of the loop
        }
        json_t *jn_report = tranger2_compress_report(job);
        tranger2_close_compress(job);       // before the shutdown of the tranger

    A slice ends after `max_ms` and the unit of work in hand: 64 KB of
    content, or the fsync() of a file that is finished.
    Between two slices the store can be used as always. A wipe in the file in
    hand, a late append that makes a new .json for it, other keys
    (tranger2_set_keys(), tranger2_forget_group()) or the close of the topic
    make the job begin that file again.
    The report: {"topic_name", "finished", "failed" (a file could not be
    written: the job stopped), "keys", "files", "rows", "bytes_before",
    "bytes_after", "files_left", "left": [{"key", "file_id", "cause"}]}.
*/
typedef struct tranger2_compress_s tranger2_compress_t;
typedef enum {
    TRANGER2_COMPRESS = 0,
    TRANGER2_COMPRESS_NEW,  // skips what this process looked at and nobody wrote since: for a pass that is repeated
    TRANGER2_EXPAND
} tranger2_compress_op_t;

PUBLIC tranger2_compress_t *tranger2_open_compress(
    json_t *tranger,
    const char *topic_name,
    const char *key,            // empty: all the keys of the topic
    uint64_t before_t,          // in the unit of the topic (sf_t_ms: milliseconds)
    tranger2_compress_op_t op
);
PUBLIC int tranger2_compress_step(  // 1: there is more to do, 0: finished
    tranger2_compress_t *job,
    int max_ms                  // 0: to the end
);
PUBLIC json_t *tranger2_compress_report(tranger2_compress_t *job);  // return is yours
PUBLIC void tranger2_close_compress(tranger2_compress_t *job);

/*
    The same job in one call, to the end. Return the report (yours), NULL
    when it is refused.
*/
PUBLIC json_t *tranger2_compress_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t
);
PUBLIC json_t *tranger2_expand_key_files(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t before_t
);

/*
    MASTER: a coherent copy of the store while it works, in
    `<copy_directory>/<database>/<copy_id>/`. It has the records that the
    store had at one instant, T1, the end of its last round, and none
    appended later. See DESIGN-store-copy.md.

    The files of the copy are hard links, so it takes no disk until the
    store purges, compresses or deletes them, and the flag of a record or a
    delete of an instance made after T1 is seen in the copy too. It is for
    tranger2_restore_copy() and for who ships it: do not open its `store/`
    (as master it is refused).

    `copy_directory`: an absolute path that exists, in the filesystem of the
    store, neither inside it nor holding it. The directory of the database is
    of the first store that copies there: another one is refused.
    `copies_kept`: the copies left when the new one is whole, the oldest ones
    go. 0: all of them. A copy that fails removes none.

    The job works in slices, for a yuno that cannot stop meanwhile:

        tranger2_copy_t *job = tranger2_open_copy(
            tranger, "/yuneta/copies", 1, TRANGER2_COPY
        );
        while(tranger2_copy_step(job, 5) > 0) {     // 5 milliseconds
            // let the yuno work: come back in the next turn of the loop
        }
        json_t *jn_report = tranger2_copy_report(job);
        tranger2_close_copy(job);       // before the shutdown of the tranger

    A slice ends after `max_ms`, except the one of the last round: it does
    up to 200 files with no pause, more if the store writes so many files that
    10 rounds were not enough. And the walk and each round begin with the
    close of the files that the store has open to write.
    The copy is written to the disk before it has its name, and the older ones
    are removed after that. The event loop of tranger2_startup() does it, so
    run it between two slices: a step has nothing to do meanwhile, and
    returns 1. With no loop, or with `max_ms` 0, it is a syncfs() that blocks.
    The report: {"copy_id" ("": there is no copy), "step", "finished",
    "failed", "comment" (why), "files", "bytes", "rounds",
    "last_round_us"}.

    TRANGER2_COPY_CLEAN makes no copy: it removes the files of the copies
    that were deleted, and of a copy that did not finish. TRANGER2_COPY does
    it too.
    Refused (NULL, logged): not the master, a copy of this store that is on,
    and a `copy_directory` that is not good.
*/
typedef struct tranger2_copy_s tranger2_copy_t;
typedef enum {
    TRANGER2_COPY = 0,
    TRANGER2_COPY_CLEAN
} tranger2_copy_op_t;

PUBLIC tranger2_copy_t *tranger2_open_copy(
    json_t *tranger,
    const char *copy_directory,
    int copies_kept,
    tranger2_copy_op_t op
);
PUBLIC int tranger2_copy_step(  // 1: there is more to do, 0: finished
    tranger2_copy_t *job,
    int max_ms                  // 0: to the end
);
PUBLIC json_t *tranger2_copy_report(tranger2_copy_t *job);  // return is yours
PUBLIC void tranger2_close_copy(tranger2_copy_t *job);

/*
    The copies of a store, the oldest first: a list (yours) with the manifest
    of each one, {"copy_id", "database", "t", "directory", "files", "bytes",
    "encrypted", "min_read_version", "sdk"}, and its "path".
*/
PUBLIC json_t *tranger2_list_copies(
    hgobj gobj,
    const char *copy_directory,
    const char *database
);

/*
    Take a copy out of the list. Its files are removed by the next job.
    Return 0, or -1 (logged).
*/
PUBLIC int tranger2_delete_copy(
    hgobj gobj,
    const char *copy_directory,
    const char *database,
    const char *copy_id
);

/*
    Restore a copy in `directory`, that must not exist: a store of its own,
    with no file shared with the copy. The bytes are copied, so it blocks: it
    is for a program (tr2restore), not for a yuno that works.
    `directory` NULL or empty: only look that the copy is good (every file of
    its list is there, and is not shorter than it says).
    Return the manifest of the copy (yours), or NULL (logged) with nothing in
    `directory`.
*/
PUBLIC json_t *tranger2_restore_copy(
    hgobj gobj,
    const char *copy_path,      // <copy_directory>/<database>/<copy_id>
    const char *directory
);

/*
    For who writes a file of its own in the directory of a store (C_TREEDB,
    its schemas): after it puts the file in place or removes it, it says the
    path, so a copy that is on has it as it is at T1. The path begins as the
    "directory" of the tranger. Write such a file whole, with another name and
    a rename(): the copy shares its files with the store.
*/
PUBLIC void tranger2_file_replaced(const char *path);

/*
    Do the file ids of a file name mask (strftime(), the `filename_mask` of a
    topic) sort as time? They are compared as strings, so only when every
    field is numeric and of a fixed width, the year FIRST, and each field the
    NEXT one down from the last, with literal text anywhere:
        %Y -> %m -> %d,   %Y -> %j,   %G -> %V -> %u,   %F (%Y-%m-%d),
        then (after %F %j %d %u) %H -> %M -> %S, or %R (%H:%M) -> %S, or %T,
    any of them ending the mask but %G. %s is refused (the epoch has no fixed
    width: 9 digits before 2001-09-09).
    TRUE: "tracks-%Y-%m-%d", "series-1d-%Y", "%Y", "%Y-%m", "%FT%T",
    "%G-W%V". FALSE: "queue" (a tr_queue topic), "%d-%m-%Y", "%Y-%d-%m",
    "%Y-%d" (a field left out), "%Y-%b", "%s", and any %E/%O modifier (glibc
    prints most of them as text). tranger2_delete_key_files()
    refuses a topic whose mask does not sort, since it cannot tell which of
    its files are old.
*/
PUBLIC BOOL tranger2_mask_sorts_as_time(
    const char *filename_mask
);

/*
    The time, in seconds, where a period of a mask begins: the period of `t`
    with `periods_ago` 0, and the one that many periods before with another
    number. The period is the last field of the mask: a year with "%Y", a
    month with "%Y-%m", a day with "%Y-%m-%d" (or %F, %j, %u), a week that
    begins on Monday with "%G-W%V", and so on. In UTC, as the file ids.

    It is where to cut (`before_t` of tranger2_delete_key_files()) to keep
    the files of the last periods and the one of now. To keep 5 years and the
    current one, with the mask "%Y":

        json_int_t before = tranger2_period_start("%Y", time_in_seconds(), 5);
        // on 2026-12-30: 1609459200, 2021-01-01T00:00:00Z

    The start before 1970 is 0. -1 with a mask that does not sort as time
    (tranger2_mask_sorts_as_time()), or a negative argument.
*/
PUBLIC json_int_t tranger2_period_start(
    const char *filename_mask,
    json_int_t t,           // in seconds
    int periods_ago
);

/*
    Does a record fall in a purged period of its key? TRUE when
    tranger2_append_record() would refuse it for that ("Cannot append record,
    it falls in a purged period of its key"): its __t__ names a file at or
    before the `upto` of the key's base (tranger2_delete_key_files()). Asked
    BEFORE the append by whoever must answer the cause to a peer instead of
    leaving an ERROR in the log (C_TRANGER's add-record).
    `__t__` and `record` as tranger2_append_record() takes them (0: now, which
    no purge reaches). FALSE for a key with no base, a key not in the topic,
    and a record whose key or time cannot be read: the append says why.
    A key flagged unlisted (its `.purged` or its directory could not be read
    at the open) has no base in its cache: its base is read from the disk,
    as the append reads it when it lists the key again.
    Silence inside, but a topic that does not exist (logged).
*/
PUBLIC BOOL tranger2_record_in_purged_period(
    json_t *tranger,
    const char *topic_name,
    uint64_t __t__,
    json_t *record      // not owned
);

/*
    Delete a single instance (one row of the per-key .md2 index).

    The .md2 row is mutated in place: `sf_deleted_instance` is OR'd
    into the system_flag bits. The on-disk `.md2`/`.json` files
    stay append-only — the row's slot is kept, only its tombstone
    bit is set. Read paths (iterator history, iterator pages,
    rt_by_disk follower) skip rows with the bit set; downstream
    consumers like treedb inherit the skip transparently.

    Side effects:
      - `rowid`s do NOT renumber. Slot N stays slot N (dark).
      - `iterator_size()`, `total_rows`, `pages` keep counting the
        slot. Cache cells (fr_t/to_t/fr_tm/to_tm) are not refreshed.
      - `tranger2_read_record_content()` and
        `tranger2_read_user_flag()` still return the row when the
        caller supplies (key, __t__, rowid) directly. The skip only
        applies to iteration. This is intentional, for audit /
        wipe-verification tooling.

    If `zero_payload` is TRUE, the matching `__size__` bytes at
    `__offset__` in the corresponding `data/<mask>.json` are
    overwritten with zeros (sensitive-data wipe). Opt-in because
    the JSON file is no longer a parseable concatenation after the
    hole — only the .md2 index makes sense of it.
    An instance that is deleted already is wiped too: a wipe that failed, or
    that was not asked for, is done by the next call.
    In a compressed file the other blocks are copied to a new file, and the
    call returns when it is on the disk: 1 to 2 ms for each MB of it. It
    needs room for that copy: with a full disk it answers -1 (a CRITICAL that
    does not end the process, whatever on_critical_error says), nothing
    changed but the mark of the row, and it can be called again.
    A follower that has the old file open holds the content until it closes
    it: its iterators skip the record, tranger2_read_record_content() with a
    row taken before does not.
    In a file that is not compressed the call does not wait for the disk:
    tranger2_sync() does it.
    The wipe is of the store. What was taken out of it before stays with its
    content: the copies of the store (tranger2_open_copy()) and the archives
    (tranger2_archive_key_files()).

    Irrecoverable. Master-only.
*/
PUBLIC int tranger2_delete_instance(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    uint64_t __t__,
    uint64_t rowid,         // per-key i_rowid (slot in .md2), based 1
    BOOL zero_payload
);

/*
    Write record user flag
    This function works directly in disk, segments in memory not used or updated
    Master only: a replica (or a master that lost its lock) logs "Only master
    can write" and gets -1.
*/
PUBLIC int tranger2_write_user_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t rowid,         // Must be real rowid in the file, not in topic global rowid
    uint16_t user_flag
);

/*
    Write record user flag using mask
    This function works directly in disk, segments in memory not used or updated
    Master only: a replica (or a master that lost its lock) logs "Only master
    can write" and gets -1.
*/
PUBLIC int tranger2_set_user_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t rowid,         // Must be real rowid in the file, not in topic global
    uint16_t mask,
    BOOL set
);

/*
    Set/reset writable system-flag bits using a mask.
    Only sf_immutable_record may be written; any other bit is refused so a
    caller cannot flip key-type / ms / tombstone / loading bits.
    This function works directly in disk, segments in memory not used or updated
    Master only: a replica (or a master that lost its lock) logs "Only master
    can write" and gets -1.
*/
PUBLIC int tranger2_set_system_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t rowid,         // Must be real rowid in the file, not in topic global
    uint16_t mask,
    BOOL set
);

/*
    Read record user flag
    This function works directly in disk, segments in memory not used or updated
*/
PUBLIC uint16_t tranger2_read_user_flag(
    json_t *tranger,
    const char *topic_name, // In old tranger with 'rowid' was enough to get a record md
    const char *key,        // In tranger2 ('key', '__t__', 'rowid') is required
    uint64_t __t__,
    uint64_t rowid          // Must be real rowid in the file, not in topic global
);




        /*********************************************
         *          Read mode functions
         *********************************************/




/*
 *  HACK Return of callback:
 *      0 do nothing (callback will create their own list, or not),
 *      1 add record to returned list.data,
 *      -1 break the load
 */
typedef int (*tranger2_load_record_callback_t)(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_mem/rt_disk, don't own
    json_int_t rowid,   // in a rt_mem will be the relative rowid, in rt_disk the absolute rowid
                        // WARNING absolute = the key's GLOBAL rowid, files included: a topic
                        // rotates its md2 (filename_mask) and the position INSIDE the new file
                        // restarts at 1, so a consumer deduping/paging by this must be given
                        // the global one (md_record_ex->g_rowid, what __md_tranger__ stores as g_rowid)
    md2_record_ex_t *md_record_ex,
    json_t *jn_record  // must be JSON owned
);

/*
    Key-delete callback for rt_mem / rt_disk / iterators.

    Fires when `tranger2_delete_key()` runs against a key this
    subscriber tracks:
      - on the master: directly from `tranger2_delete_key()`.
      - on `rt_by_disk` followers: from the inotify watcher on
        `disks/<rt_id>/`, when the master mirrors the deletion.

    The subscriber's `key` filter is honoured: an empty `key` ("")
    matches every deletion; a specific key only matches that one.

    Returning non-zero is allowed but currently ignored — there is
    nothing to break out of.

    Register with `tranger2_set_rt_key_deleted_callback()`.
*/
typedef int (*tranger2_key_deleted_callback_t)(
    json_t *tranger,
    json_t *topic,
    const char *key,        // the deleted key
    json_t *list,           // iterator / rt_mem / rt_disk entry, don't own
    void *user_data
);

/*
    Register a key-delete callback on a list/iterator/rt_disk
    handle returned by `tranger2_open_rt_mem()`,
    `tranger2_open_rt_disk()` or `tranger2_open_iterator()`.

    Additive: existing handles default to "no callback", behaviour
    unchanged. `user_data` is opaque; it is passed back verbatim.
    Passing `cb=NULL` clears any previously registered callback.

    WARNING the callback can be called INSIDE this function (7.45.0+): the
    rt_disk feed of a follower is told here, once, the keys deleted after
    the follower read the topic and before the feed was opened. Set the
    callback right after the open, when what `user_data` points to is
    ready. The callback may close the feed.
*/
PUBLIC int tranger2_set_rt_key_deleted_callback(
    json_t *list,
    tranger2_key_deleted_callback_t cb,
    void *user_data
);

/*
    Iterator match_cond:

        backward
        only_md     (don't load jn_record on calling callbacks; honored by the
                     historical load AND the realtime feeds — rt_mem and rt_disk
                     hand the callback NULL jn_record, saving the disk read)

        from_rowid  // if to_rowid && to_t && to_tm is 0 then there is realtime
        to_rowid
        from_t      // t:  PERSISTENCE time (when the record was appended)
        to_t
        from_tm     // tm: MESSAGE time (the record's tkey field)
        to_tm

        user_flag
        not_user_flag
        user_flag_mask_set
        user_flag_mask_notset
        system_flag_mask_set        // bits of system_flag2_t, 0x0020: the encrypted records
        system_flag_mask_notset

    `t` and `tm` are two INDEPENDENT axes and their ranges combine (AND). Both
    are expressed in the TOPIC's own unit: seconds, or milliseconds when the
    topic sets sf_t_ms / sf_tm_ms.

    A time bound may be given as TEXT, read once when the iterator, list or
    feed opens, by tranger2_time_of_json_text(): "" is no bound, the text
    of a JSON integer that integer, a text written as another number (" 5",
    "10.5", "007", "1,5", "5 5", "1,5 days ago") refused, any other a date
    read by approxidate_careful() and taken to the unit of its axis (an end
    bound takes its whole second): {"from_t": "2026-10-01T00:00:00+0000"}. A text that is no date
    ("garbage"), or a number refused, is refused with a WARNING, and the
    open answers NULL. Up to 7.29.3 a text with a 'T' that was no date was NOW, a
    text without one was cut by strtoll() ("garbage" no bound,
    "2026-10-01 00:00:00 +0000" the time 2026), and a feed (rt_mem, rt_disk)
    did not read a text bound at all. The open WRITES the bound it read
    into its match_cond, as an integer in the unit of THIS topic, and so
    the negative bounds it resolves for the key: a match_cond is the open's
    own, and a caller that opens several topics or keys with one hands each
    open a copy (json_deep_copy()), never the same json increfed. Only the
    library shares one, where it is the same topic and key:
    tranger2_open_list() with a `key` hands its history iterator and then
    its feed the same match_cond, so the feed gets the bounds the iterator
    resolved for that key (a keyless list gives each key's iterator a
    copy, and its feed the negative bounds unresolved).

    A NEGATIVE bound counts from the key's end AS THE ITERATOR OPENS, and is
    resolved then, once: `from_rowid = -4` is the last 4 rows of the key at
    the open, and stays those rows when the key grows or its old files are
    purged (the iterator's match_cond holds the absolute value). The same for
    `to_rowid`, and for `from_t` / `to_t` / `from_tm` / `to_tm`, relative to
    the t / tm of the key's last record. A replica whose numbering of the key
    moves to the master's (a purge of rows it had not counted: the WARNING
    "The numbering of the key moved to the master's") moves the absolute
    rowid bounds of its iterators with it, positive ones included: they name
    the same rows.

    Every condition above is honored per RECORD, in both modes of the iterator:
      - LOADING (a load_record_callback and/or `data`): each record is matched
        as the history is walked.
      - PAGING (neither): a filtered iterator builds its row INDEX at open, so
        tranger2_iterator_size() and tranger2_iterator_get_page() count and
        return exactly the matching records. In that case get_page's
        `from_rowid` is a position among the MATCHING records (1-based), not a
        global rowid; an UNFILTERED iterator builds no index (open stays
        O(1) on the key size) and its positions are the global rowids --
        minus the base the key had at its open, on a key whose old files were
        purged (tranger2_delete_key_files()).

    WARNING an unfiltered iterator counts its rows from the segment totals, so
    a deleted instance (tranger2_delete_instance) still adds to its total_rows
    while its pages skip it. A filtered one never indexes a dead row, so its
    count and its pages agree.

    WARNING the index is a SNAPSHOT taken at open: records appended after a
    FILTERED iterator opens never enter its total_rows or its pages, while an
    unfiltered iterator recounts the key on every call and keeps growing.
    Reopen the iterator (or pair it with a realtime feed) to see new appends.

    A LOADING that meets a row whose metadata or whose CONTENT cannot be read
    stops there, logs it, and leaves `"load_failed": true` in the returned
    iterator: the history the callback saw is incomplete. The rows before it,
    in the load's direction, WERE handed to the callback: forward the oldest
    ones, backward the newest. (Up to 7.25.4 a content that could not be read
    was handed as NULL and the load went on; an `only_md` load reads no
    content, and no content fails it.)
    The same holds after a RESTART: a md2 file the topic's cache could not
    count when it was built from disk -- one that cannot be opened or
    read -- flags its key. Every iterator of that key says
    `"load_failed": true` (paging ones too, and logs it), and a loading
    stops where the first flagged file is in its direction. E.g. key A with
    files d1 d2 d3 and d2's md2 unreadable while the yuno was down:
        forward load  -> the rows of d1, then load_failed
        backward load -> the rows of d3, then load_failed
    A md2 of 0 rows gets no cell and flags nothing. With a content file that
    is not empty it is what an append never acknowledged leaves (content
    written, md2 row not): a WARNING names the file and the key loads from
    its other files ("md2 file of the key with no rows and a content file
    that is not empty: an append that was never acknowledged, the file is
    ignored"). A md2 whose size is not a whole number of rows is not damage
    either: its last row is torn (a power cut during the write of a row),
    an append that was never acknowledged. A MASTER cuts the md2 back to
    its whole rows with a WARNING ("md2 file of the key ends in a part of a
    row: an append that was never acknowledged was cut back", with the
    old_size and the new_size), and the key loads whole. A replica never
    writes: it reads the whole rows. Its content file is left as it is.
    A key whose directory cannot be LISTED at the cache build (opendir() or
    readdir() fails) is flagged whole, `unlisted`: every load of it says
    load_failed, as for a flagged file.
    The flag of a file goes when a cell counts it again (an append
    into it that finds it readable, or a follower that reads it whole);
    the flag of an unlisted key when the key is listed again (an append of
    the master, or a replica's notification). And a LOAD tries the flags
    first (the retry): it counts a flagged file again when the file changed
    since it was flagged (ctime or size) or could not be opened then and
    opens now, and lists an unlisted key again when its directory changed
    (ctime) or could not be opened then and opens now. A flag whose cause
    looks as it did is not tried: nothing is read, and nothing more is
    logged, at every load.
    tranger2_delete_key() of the key clears every flag with the key.
    tranger2_open_list() answers NULL for such a load of its one key; a
    keyless list goes on with the other keys and names the failed ones in the
    handle it returns (see tranger2_open_list).

    `tm` is written by the producer and the md2 files are cut by `t`: a tm
    condition is a filter on every row of the key's files; it leaves out no
    file and ends no scan.

    A delete of the key (tranger2_delete_key(), or a replica's key-deleted
    notice) drops the segments of every iterator of the key: an unfiltered one
    takes them again at its next page, a filtered one keeps an EMPTY index.
    A delete that FAILS (its directory cannot be removed) reads the key's
    cache again from what is left on disk, and the iterators take their
    segments again from it: an unfiltered one at its next page, a filtered
    one at once, its index built again as an open builds it.

    Return: the iterator, NOT YOURS (the topic owns it). NULL (error logged,
    match_cond and extra consumed) if the topic cannot be opened, `key` is
    empty, a time bound is a text that is no date, an iterator with this id
    and creator already exists, or a filtered paging index cannot be built.
*/
/*
 *  LOADING: load data from disk, APPENDING: add real time data
 *      rt_by_disk  if TRUE  => rt by disk
 *                  if FALSE => realtime by memory
 */
PUBLIC json_t *tranger2_open_iterator(
    json_t *tranger,
    const char *topic_name,
    const char *key,    // required
    json_t *match_cond, // owned
    tranger2_load_record_callback_t load_record_callback, // called on LOADING and APPENDING, optional
    const char *iterator_id,     // iterator id, optional, if empty will be the key
    const char *creator,     // creator
    json_t *data,       // JSON array, if not empty, fills it with the LOADING data, not owned
    json_t *extra       // owned, user data, this json will be added to the return iterator
);

/*
    Close an iterator: close any rt_mem/rt_disk feed attached to it, then remove
    it from the topic's iterators list. Returns -1 (error logged) if `iterator`
    is NULL or not found in the topic, else 0.
*/
PUBLIC int tranger2_close_iterator(
    json_t *tranger,
    json_t *iterator
);

/*
    Get an open iterator by its id (optionally filtered by creator). Returns the
    iterator — NOT YOURS (borrowed, owned by the topic). NULL if none matches or
    `id` is empty. Stays silent on a miss (only the empty-id case is logged).
    A NULL or empty `creator` matches only creatorless iterators; to reach one
    registered with a creator, pass that same creator.
*/
PUBLIC json_t *tranger2_get_iterator_by_id( // Silence inside. Check out.
    json_t *tranger,
    const char *topic_name,
    const char *iterator_id,
    const char *creator
);

/*
    Get the iterator size: the number of rows it will return.
    A FILTERED iterator answers with its index (the records matching
    match_cond); an unfiltered one, its page positions: the rows of its
    segments, plus the rows purged since its open (tranger2_delete_key_files()),
    whose positions stay, empty. 0 if it has neither.
*/
PUBLIC size_t tranger2_iterator_size(
    json_t *iterator
);

/*
    Get a page of records from iterator.
    `from_rowid` (1-based) is a position among the rows the iterator RETURNS:
    a global rowid when it is unfiltered, a position among the matching
    records when it filters (see `Iterator match_cond` above).
    On a key whose old files were purged (tranger2_delete_key_files()) the
    positions of an unfiltered iterator count from the base the key had at
    its OPEN: position N is g_rowid base+N. A purge since the open leaves
    every position where it was, and the ones of the rows it took come back
    empty: a client paging forward skips no live row. A filtered iterator
    keeps its index across a purge (it holds g_rowids, which a purge does not
    move), and its pages skip the rows purged.
    Return
        total_rows:     iterator size (nº of rows)
        pages:          number of pages with the required limit
        data:           list of required records found
*/
PUBLIC json_t *tranger2_iterator_get_page( // return must be owned
    json_t *tranger,
    json_t *iterator,
    json_int_t from_rowid,    // based 1
    size_t limit,
    BOOL backward
);


/*
    Open a realtime-by-memory feed — valid on the MASTER that writes the topic;
    `load_record_callback` fires on each append (from tranger2_append_record()).
    `key` empty means all keys, else only that key. `load_record_callback` is
    REQUIRED. `list_id` is optional (defaults to the handle pointer). `match_cond`
    and `extra` are owned (consumed, even on error); `extra`'s fields are merged
    into the handle without overwriting the reserved ones.
    Return: the rt_mem handle — NOT YOURS (owned by the topic; close with
    tranger2_close_rt_mem()). NULL if the topic is missing, the callback is NULL,
    a time bound of match_cond is a text that is no date (a warning, see
    `Iterator match_cond`), or a feed with the same id already exists.
*/
PUBLIC json_t *tranger2_open_rt_mem(
    json_t *tranger,
    const char *topic_name,
    const char *key,        // if empty receives all keys, else only this key
    json_t *match_cond,     // owned
    tranger2_load_record_callback_t load_record_callback,   // called on append new record on mem
    const char *list_id,    // rt list id, optional (internally will use the pointer of rt)
    const char *creator,
    json_t *extra           // owned, user data, this json will be added to the return iterator
);

/*
    Close a realtime-by-memory feed and remove it from the topic. Returns -1 if
    `mem` is NULL, else 0.
*/
PUBLIC int tranger2_close_rt_mem(
    json_t *tranger,
    json_t *mem
);

/*
    Get an open rt_mem feed by its id (optionally filtered by creator). Returns the
    handle — NOT YOURS (borrowed). NULL if none matches or `id` is empty (only the
    empty-id case is logged). A NULL or empty `creator` matches only creatorless
    feeds; to reach one registered with a creator, pass that same creator.
*/
PUBLIC json_t *tranger2_get_rt_mem_by_id( // Silence inside. Check out.
    json_t *tranger,
    const char *topic_name,
    const char *rt_id,
    const char *creator
);

/*
    Open a realtime-by-disk feed — valid on the master writing OR a non-master
    reading; `load_record_callback` fires on disk-change events. `key` empty means
    all keys, else only that key. `load_record_callback` is REQUIRED and `rt_id`
    is REQUIRED (unlike rt_mem). `match_cond` and `extra` are owned (consumed, even
    on error). Creates the realtime disk directory and its inotify monitor.
    Return: the rt_disk handle — NOT YOURS (owned by the topic; close with
    tranger2_close_rt_disk()). NULL if the topic is missing, the callback is NULL,
    a time bound of match_cond is a text that is no date (a warning, see
    `Iterator match_cond`), `rt_id` is refused (empty, a path metacharacter, longer than NAME_MAX: a
    warning), or a feed already uses the id (a warning): one of this tranger,
    whatever its creator, or one of ANOTHER follower of the store -- another
    process, or another tranger of this one. With a loop the feed makes its
    directory, disks/<id>/, and holds a lock on it (flock()) until it is
    closed or its process ends: the directory of a feed that is alive is
    never taken, and the one a dead process left is deleted and made again.
    A directory that cannot be taken under its lock is an error, and NULL.
    (Up to 7.33.0 the guard was per process: two processes that followed one
    store with the same id took each other's directory, and the first one
    heard nothing more, with no log.)

    A follower misses nothing of what the master writes while the feed
    opens: the first records of the feed are the ones written after the
    follower read the topic (7.45.0+; disks/.since.<id>/ tells the master
    that time). The keys deleted meanwhile are told when the key-delete
    callback is set.

    Example, two followers of one store that ask for the same id:

        json_t *feed = tranger2_open_rt_disk(
            replica_b, "devices", "", NULL, my_callback, "history", "", NULL
        );  // the feed, disks/history/ is its own
        json_t *other = tranger2_open_rt_disk(
            replica_a, "devices", "", NULL, my_callback, "history", "", NULL
        );  // NULL: "rt disk id already in use by another follower of the store, refused"
*/
PUBLIC json_t *tranger2_open_rt_disk(
    json_t *tranger,
    const char *topic_name,
    const char *key,        // if empty receives all keys, else only this key
    json_t *match_cond,     // owned
    tranger2_load_record_callback_t load_record_callback,   // called on append new record on disk
    const char *rt_id,      // rt disk id, REQUIRED
    const char *creator,
    json_t *extra           // owned, user data, this json will be added to the return iterator
);

/*
    Close a realtime-by-disk feed: stop its inotify monitor and remove it from the
    topic. Returns -1 if `disk` is NULL, else 0.
*/
PUBLIC int tranger2_close_rt_disk(
    json_t *tranger,
    json_t *disk
);

/*
    Get an open rt_disk feed by its id (optionally filtered by creator). Returns
    the handle — NOT YOURS (borrowed). NULL if none matches or `id` is empty (only
    the empty-id case is logged). A NULL or empty `creator` matches only creatorless
    feeds; to reach one registered with a creator, pass that same creator.
*/
PUBLIC json_t *tranger2_get_rt_disk_by_id( // Silence inside. Check out.
    json_t *tranger,
    const char *topic_name,
    const char *rt_id,
    const char *creator
);

/*
    Open a list: load the matching records from disk (calling load_record_callback
    on each), and, when the requested range is open-ended, keep the list live by
    also opening a realtime feed on top. It is the high-level wrapper over
    tranger2_open_iterator() + tranger2_open_rt_mem()/tranger2_open_rt_disk().

    WARNING: this loads every matching record into memory up front, which can delay
    application start-up on large topics. Close the returned handle with
    tranger2_close_list() (routes to the right closer by "list_type").

    match_cond (second level, consumed by this function):
        key                 (str) exact key to load; if absent, rkey is used
        rkey                (str) PCRE2 regular expression over keys ("" == ".*")
                            Honoured by BOTH halves of the list: the DISK load
                            only visits keys matching rkey, and the REALTIME feed
                            only dispatches appends of keys matching it. The
                            compiled pattern lives in the list and dies with it.
        to_rowid            (int) upper bound of the range; see "realtime" below
        load_record_callback (tranger2_load_record_callback_t) REQUIRED
                            passed inside match_cond, not as a C argument.
                            Called on both LOADING (disk) and APPENDING (realtime).

    For the first-level match_cond (backward, from/to_rowid|t|tm, user_flag, ...) see:

        `Iterator match_cond` in this header.

    Realtime vs no_rt:
        - If to_rowid == 0 (open-ended range) a realtime feed is opened:
            rt_by_disk == TRUE  -> realtime by disk (tranger2_open_rt_disk)
            rt_by_disk == FALSE -> realtime by memory (tranger2_open_rt_mem,
                                   only valid on the master that writes the topic)
          Returns the realtime handle (list_type "rt_mem" or "rt_disk").
        - Otherwise (to_rowid != 0) no realtime is opened: the load is one-shot and
          the function returns `extra` tagged {"list_type": "no_rt"}. In this case
          `extra` is REQUIRED (a NULL extra is an error).

    Return of load_record_callback:
        0   do nothing (the callback may build its own list, or not)
        -1  break the load

    The history is loaded with one-shot iterators of a reserved creator
    ("__tranger2_open_list__"), so an iterator the caller keeps open on a key
    does not get in the way.

    A key whose history cannot be loaded whole (see `load_failed` of
    tranger2_open_iterator()):
        - a list of ONE key (`key` set) is refused: NULL, error logged.
        - a KEYLESS list logs the key ("Cannot load the whole history of a
          key of the list: the records read before the failure were handed,
          the list goes on with the next key"), loads every other key,
          opens its realtime feed, and says what it lacks in the handle:
              "load_failed": true,
              "load_failed_keys": ["B", ...]
          A caller that must not act on a partial history reads it, e.g.:
              json_t *list = tranger2_open_list(tranger, "devices", match_cond, extra, "", FALSE, "");
              if(json_is_true(json_object_get(list, "load_failed"))) {
                  // do not take "not found in the list" as "not on disk"
              }
    The records already handed to the callback stay handed in both cases: of
    a failed key, the ones read before the failure (forward: its oldest,
    backward: its newest).

    Return: the realtime handle (rt_mem / rt_disk) or the no_rt `extra`, NULL on error.
    Both `match_cond` and `extra` are owned (consumed) by this call.
*/
PUBLIC json_t *tranger2_open_list( // WARNING loading all records causes delay in starting applications
    json_t *tranger,
    const char *topic_name,
    json_t *match_cond, // owned
    json_t *extra,      // owned; added to the returned rt, or IS the returned handle when no_rt
    const char *rt_id,  // rt_by_disk: REQUIRED (disks/<rt_id>/, empty is refused); rt_mem: optional
    BOOL rt_by_disk,    // TRUE: realtime by disk; FALSE: realtime by memory (master only)
    const char *creator
);

/*
    Close a list opened with tranger2_open_list(), dispatching by its "list_type":
    rt_mem -> tranger2_close_rt_mem, rt_disk -> tranger2_close_rt_disk, no_rt ->
    just decref the handle. Returns -1 (error logged) on an unknown list_type.
*/
PUBLIC int tranger2_close_list(
    json_t *tranger,
    json_t *list
);

/*
    Close the iterators, rt_mem and rt_disk lists of a topic that belong to
    `creator`. An empty `creator` removes ALL of them; a non-empty `creator` with
    an empty `rt_id` removes all of that creator's; both set narrows to one id.
    No-op (returns 0) if the topic is not opened.
    (Parameter order is (creator, rt_id) — matches the implementation and all
    callers; the previous header listed them swapped.)
*/
PUBLIC int tranger2_close_all_lists(
    json_t *tranger,
    const char *topic_name,
    const char *creator,    // if empty, remove all
    const char *rt_id       // if empty, remove all lists of creator
);

/*
 *  Read a record's content: load the JSON message pointed to by `md_record_ex`
 *  (offset/size/__t__), for the case where only the metadata was loaded. Takes
 *  the TOPIC object (not tranger + name). The returned record has its
 *  "__md_tranger__" metadata attached; return is yours (decref it). NULL if
 *  topic/key/md_record_ex are missing or the payload cannot be read.
 *  NOTE: this returns the row even if its sf_deleted_instance tombstone is set —
 *  the skip only applies to iteration (see tranger2_delete_instance).
 */
PUBLIC json_t *tranger2_read_record_content( // return is yours
    json_t *tranger,
    json_t *topic,
    const char *key,
    md2_record_ex_t *md_record_ex
);

/*
 *  Format record metadata into caller buffer `bf` (bfsize):
 *    print_md0_record:      rowid, t, tm, key
 *    print_md1_record:      rowid, uflag, sflag, t, tm, key
 *    print_md2_record:      rowid, offset, size, t, path
 *    print_record_filename: the data-file path
 *  `print_local_time` selects local vs UTC for the t/tm timestamps
 *  (md0/md1 only; md2 and print_record_filename ignore it).
 */
PUBLIC void tranger2_print_md0_record(
    char *bf,
    int bfsize,
    const char *key,
    json_int_t rowid,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
);
PUBLIC void tranger2_print_md1_record(
    char *bf,
    int bfsize,
    const char *key,
    json_int_t rowid,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
);
PUBLIC void tranger2_print_md2_record(
    char *bf,
    int bfsize,
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_int_t rowid,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
);

PUBLIC void tranger2_print_record_filename(
    char *bf,
    int bfsize,
    json_t *tranger,
    json_t *topic,
    const md2_record_ex_t *md_record_ex,
    BOOL print_local_time
);

/*
   The tranger json as print-tranger shows it (C_TRANGER and C_NODE): the
   value at `path` (segments joined by '`', a list indexed by number, ""
   the whole tranger), with every address of the process (a callback, a
   gobj, a matcher, a watcher, the loop) as "<pointer>". Not `expanded`:
   the value's own keys, each dict or list under them collapsed
   ({"__collapsed__": {"path", "size"}}, a list as [{...}]). `expanded`:
   kw_collapse() with `lists_limit` and `dicts_limit` (0 and 0: all of it).
   A dict or a list that holds itself (a cycle of hooks) or 64 levels down
   answers collapsed.
   Only the part shown is copied: the path is walked on the tranger itself.
   Return is yours. NULL when the path names nothing (silent: a peer's
   path).
*/
PUBLIC json_t *tranger2_view_json( // return is yours
    json_t *tranger,
    const char *path,
    BOOL expanded,
    int lists_limit,
    int dicts_limit
);

/*
   Set the tranger trace_level (stored on the handle; controls internal FS/dump
   tracing).
*/
PUBLIC void tranger2_set_trace_level(
    json_t *tranger,
    int trace_level
);

#ifdef __cplusplus
}
#endif
