/****************************************************************************
 *          tr2_cipher.c
 *
 *          The encryption at rest of timeranger2: the keyring of a tranger
 *          and the frame of an encrypted record (sf_cipher_record).
 *
 *          A record is encrypted with the data key of its file, which is
 *          never stored: it is derived from the store key,
 *
 *              DEK = HKDF-SHA256(store_key, "tr2" 0 topic 0 key 0 file_id)
 *
 *          so a data key protects one file of one key (one day, with the
 *          usual filename mask), and nothing is written beside the md2.
 *          The cipher is an AEAD with a key of 256 bits (AES-256-GCM or
 *          ChaCha20-Poly1305) and a random nonce of 96 bits. The associated
 *          data are the same bytes as the HKDF info, the offset of the
 *          frame and the two times of its md2 row (__t__ and __tm__): a frame
 *          moved to another key, file or offset, or whose row says another
 *          time, does not verify. The frame of a group has its header there
 *          too. The header of the others is not, and its version of the key
 *          needs no tag: with another version the frame does not open.
 *
 *          Both TLS backends give the primitives: OpenSSL (EVP) and mbedTLS
 *          (PSA). With the two built, OpenSSL is used.
 *
 *          See DESIGN-encryption-at-rest.md.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

#include <yuneta_config.h>

#if defined(CONFIG_HAVE_OPENSSL)
    #include <openssl/evp.h>
    #include <openssl/hmac.h>
    #include <openssl/rand.h>
    #include <openssl/core_names.h>
    #include <openssl/params.h>
#elif defined(CONFIG_HAVE_MBEDTLS)
    #include <psa/crypto.h>
#endif

#include <gbmem.h>
#include <gbuffer.h>
#include <glogger.h>
#include <helpers.h>

#include "timeranger2.h"
#include "tr2_cipher.h"
#include "tr2_secret.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define NONCE_SIZE          12

/*
 *  The wrap of a file of keys for a public key: the hybrid KEM of
 *  X25519 and ML-KEM-768 (the wrap holds while either of the two holds),
 *  then AES-256-GCM with a key derived from its shared secret
 */
#define TR2_WRAP_KEM            "X25519MLKEM768"
#define TR2_WRAP_ALG            "X25519MLKEM768+AES-256-GCM"
#define TR2_WRAP_PUBLIC_SIZE    1216
#define TR2_WRAP_PRIVATE_SIZE   2432
#define TR2_WRAP_KEM_SIZE       1120
/*
 *  A fingerprint: what two people compare, by a channel they trust, to
 *  know that two keys are the same one. 16 bytes, written as 32 hex digits
 */
#define TR2_FINGERPRINT_SIZE    16
#define FINGERPRINT_TEXT_SIZE   (2*TR2_FINGERPRINT_SIZE + 1)
#define WRAP_PUBLIC_LABEL       "tr2-wrap-public"
#define KEYS_LABEL              "tr2-keys"
#define KEY_LABEL               "tr2-key-fingerprint"
#define KEY_VERSION_LABEL       "tr2-key-version"
/*
 *  A value out of any store (tranger2_seal_value()): its only field, and
 *  the name that it has in the place of the topic of a record
 */
#define SEALED_FIELD            "__sealed__"
#define SEALED_BLOCK            64      // bytes: its text is filled with blanks to a multiple of it
/*
 *  The cache of the data keys: sets of DEK_WAYS cells, one cell for each
 *  file in use. A keyring starts with one set (the keyring of a group of
 *  one key needs no more) and doubles its sets as its files in use ask
 *  for, up to DEK_SETS_MAX: 32768 cells, the files that a tranger keeps
 *  open at once.
 *
 *  A file that is not written any more (the one of yesterday) must not
 *  hold its cell for ever: a cell holds a data key and the names of its
 *  file, about 200 bytes. A cell is STALE, by either of two measures:
 *      - by time: it was not used in a whole period of DEK_STALE_MS. The
 *        clock is read only when a file is not in the cache; a period
 *        that ended releases every cell that was not used in the period
 *        before it.
 *      - by uses: it was not used in the last DEK_STALE_USES(cells in use)
 *        uses of the keyring. This one works when the clock does not move:
 *        a load of many days in a second. Files written in turn are never
 *        stale by it: each one is used once in as many uses as files.
 *  A stale cell gives its place before the cache grows.
 */
#define DEK_WAYS            4
#define DEK_SETS_MAX        8192
#define DEK_STALE_MS        60000
#define DEK_STALE_USES(n)   (4*(uint64_t)(n) + 32)
#define NONCE_POOL_SIZE     (NONCE_SIZE * 128)
#define KEYS_FILE_MAX       (8*1024*1024)   // 65535 keys fit
#define KEYS_TMP_PREFIX     ".keys.tmp."    // and the pid: a file of keys being written
#define KEYS_TMP_MAX_AGE    60              // seconds: a write of one never takes so long
#define INFO_MAX            (5 + TR2_GROUP_ID_SIZE + 3*(NAME_MAX + 1))
#define AAD_PLACE_SIZE      24      // offset, __t__ and __tm__, 8 bytes each
#define AAD_MAX             (INFO_MAX + AAD_PLACE_SIZE + TR2_FRAME_GROUP_HEADER_SIZE)

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    uint16_t version;
    uint8_t *prk;           // tr2_secret_new(). HKDF-Extract of the store key: the key itself is not kept
} store_key_t;

typedef struct {
    uint64_t used_at;       // 0: a free cell. Else the tick of its last use: the oldest of a full set goes
    uint32_t hash;
    uint16_t version;
    size_t info_len;
    uint8_t *info;          // gbmem
    uint8_t *dek;           // tr2_secret_new()
} dek_cell_t;

struct tr2_keyring_s {
    BOOL of_group;          // the keyring of a group: its frames carry group_id
    uint8_t group_id[TR2_GROUP_ID_SIZE];
    int current;            // key version of the new records
    int suite;              // suite of the new records
    int n_keys;
    store_key_t *keys;      // gbmem
    dek_cell_t *cache;      // gbmem: n_sets * DEK_WAYS cells
    size_t n_sets;          // a power of 2
    size_t n_cells_used;
    uint64_t tick;          // raised at each use of a cell
    uint64_t period_tick;   // the tick when the period of DEK_STALE_MS began
    uint64_t stale_tick;    // and the period before it: a cell not used since then is stale
    uint64_t period_end;    // msectimer
    uint8_t nonce_pool[NONCE_POOL_SIZE];
    size_t nonce_pool_left;
};

#if defined(CONFIG_HAVE_OPENSSL)
/*
 *  The ciphers, for all the keyrings of the process: a context for each
 *  suite and direction. OpenSSL allocates a context in the heap and expands
 *  the key in it, so the heap would hold a copy of each data key that a
 *  context of its own had, and a core dump gets the heap. A record sets the
 *  key in the context of its suite, and takes it away when it is done:
 *  about 0.15 microseconds more than a context that keeps its key.
 */
#define N_SUITES    2
#define SUITE_INDEX(suite) (((suite) == TR2_SUITE_CHACHA20_POLY1305)? 1: 0)
typedef struct {
    int n_keyrings;         // with none, all this is released
    EVP_CIPHER *cipher[N_SUITES];
    EVP_CIPHER_CTX *seal[N_SUITES];
    EVP_CIPHER_CTX *open[N_SUITES];
} engine_t;
#endif

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  Make a keyring from its json (NOT owned):
 *
 *      {
 *          "current": 2,
 *          "suite": "aes-256-gcm",
 *          "keys": {
 *              "1": "<64 hex digits>",
 *              "2": "<64 hex digits>"
 *          }
 *      }
 *
 *  `keys`: the store keys by version (1 to 65535), 32 bytes each.
 *  `current`: the version that new records are written with. Optional: the
 *  highest version.
 *  `suite`: "aes-256-gcm" (the default) or "chacha20-poly1305", for the new
 *  records. A read takes the suite from the frame.
 *  Return NULL (logged) when the json is not that.
 */
PRIVATE tr2_keyring_t *tr2_keyring_create(hgobj gobj, json_t *jn_keys);

/*
 *  Zero the keys and free the keyring. NULL is accepted.
 */
PRIVATE void tr2_keyring_destroy(tr2_keyring_t *keyring);

/*
 *  The key version of the new records, and the versions the keyring holds
 *  (a json list of integers, yours). No key is ever returned.
 */
PRIVATE int tr2_keyring_current(tr2_keyring_t *keyring);
PRIVATE json_t *tr2_keyring_versions(tr2_keyring_t *keyring);

/*
 *  Encrypt `plain` into a frame. `frame` has room for
 *  plain_len + TR2_FRAME_MAX_OVERHEAD bytes. The keyring of a group
 *  (tr2_keyring_load()) writes a group frame, which carries its id.
 *  Return the length of the frame, or TR2_CIPHER_NO_KEY /
 *  TR2_CIPHER_FAILED (logged) below 0.
 */
PRIVATE int tr2_cipher_seal(
    hgobj gobj,
    tr2_keyring_t *keyring,
    const char *topic_name,
    const char *key,
    const char *file_id,
    uint64_t offset,
    uint64_t t,
    uint64_t tm,
    const char *plain,
    size_t plain_len,
    uint8_t *frame
);

/*
 *  Decrypt a frame. `plain` has room for frame_len - TR2_FRAME_OVERHEAD
 *  bytes; with `plain` NULL the tag is only verified.
 *  Return the length of the plain content, or a TR2_CIPHER_* below 0.
 *  Nothing is logged but for TR2_CIPHER_FAILED: the caller knows the record.
 */
PRIVATE int tr2_cipher_open(
    hgobj gobj,
    tr2_keyring_t *keyring,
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

PRIVATE int tr2_group_id(hgobj gobj, const char *group, uint8_t id[TR2_GROUP_ID_SIZE]);
PRIVATE tr2_keyring_t *tr2_keyring_load(hgobj gobj, const char *path, const char *group);
PRIVATE int tr2_keys_file_make(hgobj gobj, const char *path);
PRIVATE void wipe_json_keys(json_t *jn_keys);
PRIVATE json_t *load_keys_file(hgobj gobj, const char *path);
PRIVATE int save_keys_file(hgobj gobj, const char *path, json_t *jn_keys, BOOL new_file);
PRIVATE int sync_directory_of(hgobj gobj, const char *path);
PRIVATE void directory_of(const char *path, char *bf, size_t bfsize);
PRIVATE void remove_dead_tmp_files(hgobj gobj, const char *directory);
PRIVATE int check_it_is_the_file(hgobj gobj, const char *path);
PRIVATE int gone_mark_path(hgobj gobj, const char *path, char *bf, size_t bfsize);
PRIVATE int gone_last_version(hgobj gobj, const char *path, json_t **jn_fingerprints);
PRIVATE json_t *keys_file_summary(hgobj gobj, json_t *jn_keys);
PRIVATE int fingerprint(
    hgobj gobj,
    const char *label,
    const uint8_t *data,
    size_t data_len,
    char bf[FINGERPRINT_TEXT_SIZE]
);
PRIVATE int keyring_fingerprint(hgobj gobj, tr2_keyring_t *keyring, char bf[FINGERPRINT_TEXT_SIZE]);
PRIVATE json_t *tr2_keyring_fingerprints(hgobj gobj, tr2_keyring_t *keyring);
PRIVATE json_t *tr2_keyring_fingerprint(hgobj gobj, tr2_keyring_t *keyring);
PRIVATE int hmac_sha256(
    hgobj gobj,
    const uint8_t *key,
    size_t key_len,
    const uint8_t *data,
    size_t data_len,
    uint8_t out[32]
);
PRIVATE int random_bytes(hgobj gobj, uint8_t *p, size_t len);
PRIVATE store_key_t *find_store_key(tr2_keyring_t *keyring, int version);
PRIVATE size_t build_info(
    uint8_t *info,
    const uint8_t *group_id,
    const char *topic_name,
    const char *key,
    const char *file_id
);
PRIVATE size_t build_place(uint8_t *place, uint64_t offset, uint64_t t, uint64_t tm);
PRIVATE int open_engine(hgobj gobj);
PRIVATE void close_engine(void);
PRIVATE void release_dek_cell(dek_cell_t *cell);
PRIVATE void release_stale_dek_cells(tr2_keyring_t *keyring);
PRIVATE int grow_dek_cache(tr2_keyring_t *keyring);
PRIVATE dek_cell_t *get_dek(
    hgobj gobj,
    tr2_keyring_t *keyring,
    store_key_t *store_key,
    const uint8_t *info,
    size_t info_len
);
PRIVATE int aead_seal(
    hgobj gobj,
    int suite,
    dek_cell_t *cell,
    const uint8_t *nonce,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *plain,
    size_t plain_len,
    uint8_t *out
);
PRIVATE int aead_open(
    hgobj gobj,
    int suite,
    dek_cell_t *cell,
    const uint8_t *nonce,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *cipher,
    size_t cipher_len,
    uint8_t *plain
);




/***************************************************************
 *              Data
 ***************************************************************/
#if defined(CONFIG_HAVE_OPENSSL)
PRIVATE engine_t engine = {0};
PRIVATE const uint8_t no_key[TR2_SECRET_SIZE] = {0};    // takes the key of a record out of a context
#endif

PRIVATE const tr2_cipher_ops_t cipher_ops = {
    .destroy = tr2_keyring_destroy,
    .current = tr2_keyring_current,
    .versions = tr2_keyring_versions,
    .fingerprints = tr2_keyring_fingerprints,
    .fingerprint = tr2_keyring_fingerprint,
    .seal = tr2_cipher_seal,
    .open = tr2_cipher_open,
    .group_id = tr2_group_id,
    .load = tr2_keyring_load,
    .make_file = tr2_keys_file_make,
    .set_keys_from_file = tranger2_set_keys_from_file,
};




                    /***************************
                     *      Public
                     ***************************/




/***************************************************************************
 *  Zero every text of a keyring json before it is freed, wherever it is: a
 *  file written by hand can have its keys out of their place. The name of
 *  an item is not wiped: jansson has it as a constant
 ***************************************************************************/
PRIVATE void wipe_json_keys(json_t *jn_keys)
{
    if(json_is_string(jn_keys)) {
        volatile char *v = (volatile char *)json_string_value(jn_keys);
        size_t len = json_string_length(jn_keys);
        while(len--) {
            *v++ = 0;
        }
    } else if(json_is_object(jn_keys)) {
        const char *name; json_t *jn_value;
        json_object_foreach(jn_keys, name, jn_value) {
            wipe_json_keys(jn_value);
        }
    } else if(json_is_array(jn_keys)) {
        int idx; json_t *jn_value;
        json_array_foreach(jn_keys, idx, jn_value) {
            wipe_json_keys(jn_value);
        }
    }
}

/***************************************************************************
 *  Give a tranger its keys. See timeranger2.h.
 ***************************************************************************/
PUBLIC int tranger2_set_keys(
    json_t *tranger,
    json_t *jn_keys     // owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    tr2_keyring_t *keyring = NULL;
    BOOL encrypt = FALSE;
    if(jn_keys) {
        keyring = tr2_keyring_create(gobj, jn_keys);
        encrypt = json_is_false(json_object_get(jn_keys, "encrypt"))? FALSE: TRUE;
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
        if(!keyring) {
            return -1;  // Error already logged
        }
    }
    if(tranger2_install_keyring(tranger, keyring, encrypt, &cipher_ops) < 0) {
        return -1;  // Error already logged
    }
    tranger2_note_keys_file(tranger, NULL, 0);
    return 0;
}

/***************************************************************************
 *  Give a tranger the keys of a file. See timeranger2.h.
 ***************************************************************************/
PUBLIC int tranger2_set_keys_from_file(
    json_t *tranger,
    const char *path
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!empty_string(path) && tranger2_check_keys_place(tranger, path) < 0) {
        return -1;  // Error already logged
    }
    json_int_t stamp = tranger2_keys_stamp(path);
    json_t *jn_keys = load_keys_file(gobj, path);
    if(!jn_keys || tranger2_set_keys(tranger, jn_keys) < 0) {
        return -1;  // Error already logged
    }
    tranger2_note_keys_file(tranger, path, stamp);
    return 0;
}

/***************************************************************************
 *  The directory of the keys of the groups of a store. See timeranger2.h.
 ***************************************************************************/
PUBLIC int tranger2_set_groups_dir(
    json_t *tranger,
    const char *directory,
    BOOL autocreate
)
{
    return tranger2_install_groups_dir(tranger, directory, autocreate, &cipher_ops);
}

/***************************************************************************
 *  A new key of a store: 64 hex digits and a NUL. See timeranger2.h.
 ***************************************************************************/
PUBLIC int tranger2_generate_key(hgobj gobj, char *bf, size_t bfsize)
{
    uint8_t raw[TR2_STORE_KEY_SIZE];

    if(!bf || bfsize < 2*TR2_STORE_KEY_SIZE + 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Buffer too small for a key of a store",
            "size",         "%d", (int)bfsize,
            NULL
        );
        return -1;
    }
#if !defined(CONFIG_HAVE_OPENSSL) && defined(CONFIG_HAVE_MBEDTLS)
    if(psa_crypto_init() != PSA_SUCCESS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "psa_crypto_init() FAILED",
            NULL
        );
        return -1;
    }
#endif
    if(random_bytes(gobj, raw, sizeof(raw)) < 0) {
        return -1;  // Error already logged
    }
    static const char digits[] = "0123456789abcdef";
    for(int i = 0; i < TR2_STORE_KEY_SIZE; i++) {
        bf[2*i] = digits[raw[i] >> 4];
        bf[2*i + 1] = digits[raw[i] & 0x0F];
    }
    bf[2*TR2_STORE_KEY_SIZE] = 0;
    tr2_wipe(raw, sizeof(raw));

    /*
     *  In a processor with no instructions for AES the random generator of
     *  OpenSSL keeps in the heap the last 16 bytes that it gave, half of
     *  this key, until it is asked again
     */
    uint8_t next[TR2_STORE_KEY_SIZE];
    if(random_bytes(gobj, next, sizeof(next)) < 0) {
        tr2_wipe(bf, bfsize);
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  Load a file of keys, with the check of its mode: only its owner reads it.
 *  Return is yours (wipe_json_keys() before its decref), or NULL (logged).
 ***************************************************************************/
PRIVATE json_t *load_keys_file(hgobj gobj, const char *path)
{
    struct stat st;
    int fd = empty_string(path)? -1: open(path, O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    if(fd < 0 || fstat(fd, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the file of keys of the store",
            "path",         "%s", path? path: "",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(fd >= 0) {
            close(fd);
        }
        return NULL;
    }
    if(!S_ISREG(st.st_mode) || (st.st_mode & 077)) {
        char mode_text[16];
        snprintf(mode_text, sizeof(mode_text), "0%o", (unsigned)(st.st_mode & 07777));
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The file of keys of the store must be a file that only its owner reads (0600 or 0400): refused",
            "path",         "%s", path,
            "mode",         "%s", mode_text,
            NULL
        );
        close(fd);
        return NULL;
    }

    /*
     *  Read with no stdio: a FILE frees its buffer with the keys in it
     */
    size_t size = (size_t)st.st_size + 1;   // with room to see a file that grew
    size_t len = 0;
    char *text = (st.st_size <= KEYS_FILE_MAX)? tr2_secret_text_new(gobj, size): NULL;
    if(!text && st.st_size <= KEYS_FILE_MAX) {
        close(fd);
        return NULL;    // Error already logged
    }
    ssize_t n = -1;
    while(text && (n = read(fd, text + len, size - len)) > 0) {
        len += (size_t)n;
        if(len == size) {
            n = -1;
            errno = 0;
            break;
        }
    }
    int read_errno = (n < 0 && text)? errno: 0;     // 0: it is too large, or it grew
    close(fd);
    if(n < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the whole file of keys of the store: too large, it changed while it was read, or read() FAILED",
            "path",         "%s", path,
            "size",         "%ld", (long)st.st_size,
            "errno",        "%d", read_errno,
            "serrno",       "%s", read_errno? strerror(read_errno): "",
            NULL
        );
        tr2_secret_text_free(text, size);
        return NULL;
    }

    /*
     *  A name written twice is refused: the parser would keep the last one
     *  and say nothing, and two keys of one version are two keys too many
     */
    json_error_t error = {0};
    json_t *jn_keys = tr2_secret_json_loadb(text, len, JSON_REJECT_DUPLICATES, &error);
    tr2_secret_text_free(text, size);
    if(!json_is_object(jn_keys)) {
        /*
         *  The text of the parse error is not logged: it can quote a key
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", (!jn_keys && json_error_code(&error) == json_error_duplicate_key)?
                "The file of keys of the store has a name twice":
                "The file of keys of the store is not json",
            "path",         "%s", path,
            "line",         "%d", error.line,
            NULL
        );
        tr2_wipe(&error, sizeof(error));
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
        return NULL;
    }
    return jn_keys;
}

/***************************************************************************
 *  The directory of a path, "." when it says none
 ***************************************************************************/
PRIVATE void directory_of(const char *path, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s", path);
    char *slash = strrchr(bf, '/');
    if(slash && slash != bf) {
        *slash = 0;
    } else if(slash) {
        bf[1] = 0;
    } else {
        snprintf(bf, bfsize, ".");
    }
}

/***************************************************************************
 *  A process that died while it wrote a file of keys left its temporary
 *  one, with keys in it, and nobody else would look for it. The pid in the
 *  name says whose it is: the one of a process that lives is not touched,
 *  while it can be its own. An old one is of a process that died: its pid
 *  was given again (the agent after a boot of the node has often the same).
 ***************************************************************************/
PRIVATE void remove_dead_tmp_files(hgobj gobj, const char *directory)
{
    DIR *dp = opendir(directory);
    if(!dp) {
        return;     // the open of the new file says it, with its error
    }
    size_t prefix_len = strlen(KEYS_TMP_PREFIX);
    struct dirent *entry;
    while((entry = readdir(dp)) != NULL) {
        if(strncmp(entry->d_name, KEYS_TMP_PREFIX, prefix_len) != 0) {
            continue;   // not a temporary file of keys
        }
        char *end = NULL;
        long pid = strtol(entry->d_name + prefix_len, &end, 10);
        if(pid <= 0 || pid > INT_MAX || *end) {
            continue;   // not ours to judge
        }
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), directory, entry->d_name, NULL)) {
            continue;   // Error already logged
        }
        if(kill((pid_t)pid, 0) == 0 || errno != ESRCH) {
            struct stat st;
            if(lstat(path, &st) < 0 || time(NULL) - st.st_mtime <= KEYS_TMP_MAX_AGE) {
                continue;   // its process lives, and can be writing it
            }
        }
        int ret = unlink(path);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", (ret < 0)?
                "Cannot delete a temporary file of keys left by a process that died":
                "Temporary file of keys left by a process that died, deleted",
            "path",         "%s", path,
            "serrno",       "%s", (ret < 0)? strerror(errno): "",
            NULL
        );
    }
    closedir(dp);
}

/***************************************************************************
 *  Rotate and delete act on the NAME of a file of keys: over a symbolic
 *  link the first one would leave the old file as it was, for who opens it
 *  by its own name, and the second one would delete the link and leave the
 *  keys. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int check_it_is_the_file(hgobj gobj, const char *path)
{
    struct stat st;
    if(lstat(path, &st) == 0 && S_ISREG(st.st_mode)) {
        return 0;
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The path is not the file of keys itself (a symbolic link?): refused, give the path of the file",
        "path",         "%s", path,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  Write a file of keys so that it is whole or it is not there: a file
 *  beside it (0600), synced, then put under its name, and the directory
 *  synced. With `new_file` the name must not exist (link(), which never
 *  replaces); else it replaces the file (rename()).
 *  `jn_keys` is NOT owned. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int save_keys_file(hgobj gobj, const char *path, json_t *jn_keys, BOOL new_file)
{
    /*
     *  A name of its own, not the one of the file and a suffix: a group
     *  can have the longest name that a directory takes
     */
    char directory[PATH_MAX];
    char tmp_name[NAME_MAX + 1];
    char tmp_path[PATH_MAX];
    directory_of(path, directory, sizeof(directory));
    snprintf(tmp_name, sizeof(tmp_name), KEYS_TMP_PREFIX "%d", (int)getpid());
    if(!build_path(tmp_path, sizeof(tmp_path), directory, tmp_name, NULL)) {
        return -1;  // Error already logged
    }
    remove_dead_tmp_files(gobj, directory);

    char *text = tr2_secret_json_dumps(jn_keys, JSON_INDENT(4));
    if(!text) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Cannot write the file of keys, json_dumps() FAILED",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    size_t text_len = strlen(text);

    int ret = 0;
    const char *failed = NULL;
    unlink(tmp_path);   // of a process with this pid that died here
    int fd = open(tmp_path, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600);
    if(fd < 0) {
        failed = "open";
    }
    size_t written = 0;
    while(!failed && written < text_len) {
        ssize_t n = write(fd, text + written, text_len - written);
        if(n > 0) {
            written += (size_t)n;
        } else if(n == 0 || errno != EINTR) {
            failed = "write";
        }
    }
    if(!failed && fsync(fd) < 0) {
        failed = "fsync";
    }
    int err = errno;
    if(fd >= 0) {
        close(fd);
    }
    if(!failed) {
        if(new_file) {
            if(link(tmp_path, path) < 0) {
                failed = "link";
                err = errno;
            }
        } else {
            if(rename(tmp_path, path) < 0) {
                failed = "rename";
                err = errno;
            }
        }
    }
    tr2_wipe(text, text_len);
    gbmem_free(text);

    if(failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", (new_file && err == EEXIST)?
                "Cannot create the file of keys, it exists":
                "Cannot write the file of keys",
            "path",         "%s", path,
            "step",         "%s", failed,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        ret = -1;
    }
    unlink(tmp_path);   // with new_file it is a second name; after a rename it is gone

    if(ret == 0) {
        sync_directory_of(gobj, path);  // a failure is a warning, already logged
    }
    return ret;
}

/***************************************************************************
 *  The name of a file reaches the disk too: sync its directory. Return 0,
 *  or -1 (a warning, logged)
 ***************************************************************************/
PRIVATE int sync_directory_of(hgobj gobj, const char *path)
{
    int ret = 0;
    char dir_path[PATH_MAX];
    directory_of(path, dir_path, sizeof(dir_path));
    int dir_fd = open(dir_path, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(dir_fd < 0 || fsync(dir_fd) < 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot sync the directory of the file of keys",
            "path",         "%s", dir_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        ret = -1;
    }
    if(dir_fd >= 0) {
        close(dir_fd);
    }
    return ret;
}

/***************************************************************************
 *  The path of the mark that the delete of a file of keys leaves: its name
 *  with TR2_GONE_SUFFIX in the place of TR2_KEYS_SUFFIX (after the name,
 *  when it has another suffix). Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int gone_mark_path(hgobj gobj, const char *path, char *bf, size_t bfsize)
{
    size_t len = strlen(path);
    size_t suffix_len = strlen(TR2_KEYS_SUFFIX);
    if(len > suffix_len && strcmp(path + len - suffix_len, TR2_KEYS_SUFFIX) == 0) {
        len -= suffix_len;
    }
    int ln = snprintf(bf, bfsize, "%.*s" TR2_GONE_SUFFIX, (int)len, path);
    if(ln < 0 || (size_t)ln >= bfsize) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Path of the file of keys too long",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The last version of the keys that were deleted under this path: 0 when
 *  none were, -1 (logged) when their mark does not read.
 *  `jn_fingerprints` (can be NULL): the fingerprint of each deleted version
 *  that the mark says, {"1": "<32 hex digits>"}, yours, or NULL.
 ***************************************************************************/
PRIVATE int gone_last_version(hgobj gobj, const char *path, json_t **jn_fingerprints)
{
    char mark_path[PATH_MAX];
    if(jn_fingerprints) {
        *jn_fingerprints = NULL;
    }
    if(gone_mark_path(gobj, path, mark_path, sizeof(mark_path)) < 0) {
        return -1;  // Error already logged
    }
    if(access(mark_path, F_OK) != 0) {
        return 0;
    }
    json_t *jn_mark = load_keys_file(gobj, mark_path);
    if(!jn_mark) {
        return -1;  // Error already logged
    }
    json_t *jn_last = json_object_get(jn_mark, "last_version");
    json_int_t last = json_integer_value(jn_last);
    BOOL good = json_is_integer(jn_last) && last >= 0 && last <= 65535;
    if(good && jn_fingerprints && json_is_object(json_object_get(jn_mark, "fingerprints"))) {
        *jn_fingerprints = json_incref(json_object_get(jn_mark, "fingerprints"));
    }
    JSON_DECREF(jn_mark)
    if(!good) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The mark of deleted keys has no good 'last_version' (0..65535)",
            "path",         "%s", mark_path,
            NULL
        );
        return -1;
    }
    return (int)last;
}

/***************************************************************************
 *  The fingerprint of each version of a file of keys, yours, or NULL
 *  (logged). `jn_keys` is NOT owned.
 ***************************************************************************/
PRIVATE json_t *keys_file_fingerprints(hgobj gobj, json_t *jn_keys)
{
    tr2_keyring_t *keyring = tr2_keyring_create(gobj, jn_keys);
    if(!keyring) {
        return NULL;    // Error already logged
    }
    json_t *jn_fingerprints = tr2_keyring_fingerprints(gobj, keyring);
    tr2_keyring_destroy(keyring);
    return jn_fingerprints;
}

#if defined(CONFIG_HAVE_OPENSSL)     // only tranger2_keys_file_unwrap() asks for it
/***************************************************************************
 *  Can these keys take a name whose keys were deleted? The same keys can
 *  (a copy brings its records back). Another key under a deleted version
 *  cannot: the old records of that version would say that their bytes
 *  changed. Return 0, or -1 (logged). `jn_keys` is NOT owned.
 ***************************************************************************/
PRIVATE int check_deleted_keys(hgobj gobj, const char *path, json_t *jn_keys)
{
    json_t *jn_gone;
    if(gone_last_version(gobj, path, &jn_gone) < 0) {
        return -1;  // Error already logged
    }
    if(!jn_gone) {
        return 0;
    }
    json_t *jn_given = keys_file_fingerprints(gobj, jn_keys);
    int ret = jn_given? 0: -1;  // Error already logged
    const char *version;
    json_t *jn_fingerprint;
    json_object_foreach(jn_given, version, jn_fingerprint) {
        json_t *jn_deleted = json_object_get(jn_gone, version);
        if(jn_deleted && !json_equal(jn_deleted, jn_fingerprint)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Other keys were deleted under this name with the same version: these ones cannot take it",
                "path",         "%s", path,
                "version",      "%s", version,
                NULL
            );
            ret = -1;
            break;
        }
    }
    JSON_DECREF(jn_given)
    JSON_DECREF(jn_gone)
    return ret;
}
#endif /* CONFIG_HAVE_OPENSSL */

/***************************************************************************
 *  What a file of keys holds, never the keys: {"current", "versions",
 *  "encrypt", "suite", "fingerprint"}. NULL (logged) when its keys are not
 *  a keyring.
 *  `jn_keys` is NOT owned.
 ***************************************************************************/
PRIVATE json_t *keys_file_summary(hgobj gobj, json_t *jn_keys)
{
    tr2_keyring_t *keyring = tr2_keyring_create(gobj, jn_keys);
    if(!keyring) {
        return NULL;    // Error already logged
    }
    char fp[FINGERPRINT_TEXT_SIZE];
    if(keyring_fingerprint(gobj, keyring, fp) < 0) {
        tr2_keyring_destroy(keyring);
        return NULL;    // Error already logged
    }
    const char *suite = json_string_value(json_object_get(jn_keys, "suite"));
    json_t *jn_info = json_pack("{s:i, s:o, s:b, s:s, s:s}",
        "current", tr2_keyring_current(keyring),
        "versions", tr2_keyring_versions(keyring),
        "encrypt", json_is_false(json_object_get(jn_keys, "encrypt"))? 0: 1,
        "suite", empty_string(suite)? "aes-256-gcm": suite,
        "fingerprint", fp
    );
    tr2_keyring_destroy(keyring);
    return jn_info;
}

/***************************************************************************
 *  Make a new file of keys, with one key. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_keys_file_create(hgobj gobj, const char *path)
{
    char hex[2*TR2_STORE_KEY_SIZE + 1];
    if(empty_string(path)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "What file of keys?",
            NULL
        );
        return NULL;
    }
    /*
     *  Keys that were deleted under this name wrote records with their
     *  versions: the new keys go on from the last one, so an old record
     *  says that its key is not here, and not that its bytes changed
     */
    int last = gone_last_version(gobj, path, NULL);
    if(last < 0) {
        return NULL;    // Error already logged
    }
    if(last >= 65535) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The deleted keys of this name had the last version (65535): no key can be added",
            "path",         "%s", path,
            NULL
        );
        return NULL;
    }
    if(tranger2_generate_key(gobj, hex, sizeof(hex)) < 0) {
        return NULL;    // Error already logged
    }
    char version[16];
    snprintf(version, sizeof(version), "%d", last + 1);
    json_t *jn_keys = json_pack("{s:i, s:{s:s}}", "current", last + 1, "keys", version, hex);
    tr2_wipe(hex, sizeof(hex));

    json_t *jn_info = NULL;
    if(jn_keys && save_keys_file(gobj, path, jn_keys, TRUE) == 0) {
        jn_info = keys_file_summary(gobj, jn_keys);
    }   // else Error already logged
    if(jn_keys) {
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
    }
    return jn_info;
}

/***************************************************************************
 *  Add a key version to a file of keys, the new current one. See
 *  timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_keys_file_rotate(hgobj gobj, const char *path)
{
    json_t *jn_keys = load_keys_file(gobj, path);
    if(!jn_keys) {
        return NULL;    // Error already logged
    }
    if(check_it_is_the_file(gobj, path) < 0) {
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
        return NULL;    // Error already logged
    }

    /*
     *  The file is a good keyring before anything is added to it
     */
    json_t *jn_before = keys_file_summary(gobj, jn_keys);
    if(!jn_before) {
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
        return NULL;    // Error already logged
    }
    /*
     *  An old copy of deleted keys can lack their last versions: the new
     *  one goes after them too
     */
    int highest = gone_last_version(gobj, path, NULL);
    if(highest < 0) {
        JSON_DECREF(jn_before)
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
        return NULL;    // Error already logged
    }
    int idx;
    json_t *jn_version;
    json_array_foreach(json_object_get(jn_before, "versions"), idx, jn_version) {
        if(json_integer_value(jn_version) > highest) {
            highest = (int)json_integer_value(jn_version);
        }
    }
    JSON_DECREF(jn_before)

    json_t *jn_info = NULL;
    char hex[2*TR2_STORE_KEY_SIZE + 1];
    char name[16];
    if(highest >= 65535) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The file of keys has its last version (65535): no key can be added",
            "path",         "%s", path,
            NULL
        );
    } else if(tranger2_generate_key(gobj, hex, sizeof(hex)) == 0) {
        snprintf(name, sizeof(name), "%d", highest + 1);
        int set = json_object_set_new(json_object_get(jn_keys, "keys"), name, json_string(hex));
        if(set == 0) {
            set = json_object_set_new(jn_keys, "current", json_integer(highest + 1));
        }
        tr2_wipe(hex, sizeof(hex));
        if(set < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_JSON,
                "msg",          "%s", "Cannot add a key to the file of keys: no memory",
                "path",         "%s", path,
                NULL
            );
        } else if(save_keys_file(gobj, path, jn_keys, FALSE) == 0) {
            jn_info = keys_file_summary(gobj, jn_keys);
        }   // else Error already logged
    }   // else Error already logged

    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    return jn_info;
}

/***************************************************************************
 *  Delete a file of keys. See timeranger2.h.
 ***************************************************************************/
PUBLIC int tranger2_keys_file_delete(hgobj gobj, const char *path)
{
    char mark_path[PATH_MAX];
    if(empty_string(path) || access(path, F_OK) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete the file of keys, it does not exist",
            "path",         "%s", path? path: "",
            NULL
        );
        return -1;
    }
    if(check_it_is_the_file(gobj, path) < 0 ||
            gone_mark_path(gobj, path, mark_path, sizeof(mark_path)) < 0) {
        return -1;  // Error already logged
    }

    /*
     *  The last version and the fingerprints, of these keys and of others
     *  deleted before them. A file (or a mark) that does not load is
     *  deleted all the same: its versions are not known, and that is in
     *  the log.
     */
    json_t *jn_fingerprints;
    int last = gone_last_version(gobj, path, &jn_fingerprints);
    if(last < 0) {
        last = 0;   // Error already logged
    }
    if(!jn_fingerprints) {
        jn_fingerprints = json_object();
    }
    json_t *jn_keys = load_keys_file(gobj, path);
    json_t *jn_these = jn_keys? keys_file_fingerprints(gobj, jn_keys): NULL;    // NULL: Error already logged
    if(jn_keys) {
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
    }
    const char *version;
    json_t *jn_fingerprint;
    json_object_foreach(jn_these, version, jn_fingerprint) {
        if(atoi(version) > last) {
            last = atoi(version);
        }
    }
    json_object_update(jn_fingerprints, jn_these);
    JSON_DECREF(jn_these)

    /*
     *  The mark first: a machine that dies between the two has a mark and
     *  its keys, which are in use as before
     */
    json_t *jn_mark = json_pack("{s:i, s:o}", "last_version", last, "fingerprints", jn_fingerprints);
    int ret = jn_mark? save_keys_file(gobj, mark_path, jn_mark, FALSE): -1;
    JSON_DECREF(jn_mark)
    if(ret < 0) {
        return -1;  // Error already logged
    }
    if(unlink(path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot delete the file of keys",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    sync_directory_of(gobj, path);  // a failure is a warning, already logged
    return 0;
}

/***************************************************************************
 *  What a file of keys holds, never the keys. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_keys_file_info(hgobj gobj, const char *path)
{
    json_t *jn_keys = load_keys_file(gobj, path);
    if(!jn_keys) {
        return NULL;    // Error already logged
    }
    json_t *jn_info = keys_file_summary(gobj, jn_keys);
    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    return jn_info;
}

#if defined(CONFIG_HAVE_OPENSSL)
/***************************************************************************
 *  base64 of `len` bytes. Return is yours (gbmem), NULL with no memory.
 ***************************************************************************/
PRIVATE char *b64_encode(const uint8_t *p, size_t len)
{
    char *text = gbmem_malloc(4*((len + 2)/3) + 1);
    if(!text) {
        return NULL;    // Error already logged
    }
    EVP_EncodeBlock((unsigned char *)text, p, (int)len);
    return text;
}

/***************************************************************************
 *  The bytes of a base64 text, at most `size`. Return their count, or -1.
 ***************************************************************************/
PRIVATE int b64_decode(const char *text, uint8_t *p, size_t size)
{
    size_t text_len = text? strlen(text): 0;
    if(text_len == 0 || text_len % 4 != 0 || 3*(text_len/4) > size) {
        return -1;
    }
    int len = EVP_DecodeBlock(p, (const unsigned char *)text, (int)text_len);
    if(len < 0) {
        return -1;
    }
    if(text[text_len - 1] == '=') {
        len--;
    }
    if(text[text_len - 2] == '=') {
        len--;
    }
    return len;
}

/***************************************************************************
 *  The key that wraps, from the shared secret of the KEM:
 *  HKDF-SHA256(secret, "tr2-wrap"), one block
 ***************************************************************************/
PRIVATE int wrap_key_of_secret(hgobj gobj, const uint8_t *secret, size_t secret_len, uint8_t key[32])
{
    const uint8_t zero_salt[32] = {0};
    const uint8_t info[] = "tr2-wrap\x01";
    uint8_t prk[32];
    if(hmac_sha256(gobj, zero_salt, sizeof(zero_salt), secret, secret_len, prk) < 0 ||
            hmac_sha256(gobj, prk, sizeof(prk), info, sizeof(info) - 1, key) < 0) {
        tr2_wipe(prk, sizeof(prk));
        return -1;  // Error already logged
    }
    tr2_wipe(prk, sizeof(prk));
    return 0;
}

/***************************************************************************
 *  The key of a wrap key json (a public one, or with `with_private` the
 *  pair of a private file). Its public bytes are written in `pub_out`
 *  (TR2_WRAP_PUBLIC_SIZE). Return is yours (EVP_PKEY_free), NULL (logged).
 ***************************************************************************/
PRIVATE EVP_PKEY *wrap_pkey_of_json(
    hgobj gobj,
    json_t *jn_key,
    BOOL with_private,
    uint8_t pub_out[TR2_WRAP_PUBLIC_SIZE]
)
{
    uint8_t pub[TR2_WRAP_PUBLIC_SIZE + 3];    // + the padding a base64 decode writes
    uint8_t priv[TR2_WRAP_PRIVATE_SIZE + 3];
    EVP_PKEY *pkey = NULL;
    EVP_PKEY_CTX *ctx = NULL;

    const char *alg = json_string_value(json_object_get(jn_key, "alg"));
    int pub_len = b64_decode(json_string_value(json_object_get(jn_key, "public")), pub, sizeof(pub));
    int priv_len = with_private?
        b64_decode(json_string_value(json_object_get(jn_key, "private")), priv, sizeof(priv)): 0;
    if(!alg || strcmp(alg, TR2_WRAP_KEM) != 0 || pub_len != TR2_WRAP_PUBLIC_SIZE ||
            (with_private && priv_len != TR2_WRAP_PRIVATE_SIZE)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", with_private?
                "Not the private key of a wrap: {\"alg\": \"X25519MLKEM768\", \"public\": \"<base64>\", \"private\": \"<base64>\"}":
                "Not the public key of a wrap: {\"alg\": \"X25519MLKEM768\", \"public\": \"<base64>\"}",
            NULL
        );
    } else {
        OSSL_PARAM params[3];
        int n = 0;
        if(with_private) {
            params[n++] = OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PRIV_KEY, priv, (size_t)priv_len);
        }
        params[n++] = OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, pub, (size_t)pub_len);
        params[n] = OSSL_PARAM_construct_end();
        ctx = EVP_PKEY_CTX_new_from_name(NULL, TR2_WRAP_KEM, NULL);
        if(!ctx || EVP_PKEY_fromdata_init(ctx) != 1 ||
                EVP_PKEY_fromdata(ctx, &pkey, with_private? EVP_PKEY_KEYPAIR: EVP_PKEY_PUBLIC_KEY, params) != 1) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "The key of a wrap is not a key of X25519MLKEM768",
                NULL
            );
            pkey = NULL;
        }
    }
    if(ctx) {
        EVP_PKEY_CTX_free(ctx);
    }
    if(pkey) {
        memcpy(pub_out, pub, TR2_WRAP_PUBLIC_SIZE);
    }
    tr2_wipe(priv, sizeof(priv));
    return pkey;
}
#endif /* CONFIG_HAVE_OPENSSL */

/***************************************************************************
 *  Make the private key of the wraps of a node. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_wrap_keypair_create(hgobj gobj, const char *private_path)
{
#if defined(CONFIG_HAVE_OPENSSL)
    json_t *jn_public = NULL;
    uint8_t pub[TR2_WRAP_PUBLIC_SIZE];
    uint8_t priv[TR2_WRAP_PRIVATE_SIZE];
    size_t pub_len = 0;
    size_t priv_len = 0;

    EVP_PKEY *pkey = EVP_PKEY_Q_keygen(NULL, NULL, TR2_WRAP_KEM);
    if(!pkey ||
            EVP_PKEY_get_octet_string_param(
                pkey, OSSL_PKEY_PARAM_ENCODED_PUBLIC_KEY, pub, sizeof(pub), &pub_len) != 1 ||
            EVP_PKEY_get_octet_string_param(
                pkey, OSSL_PKEY_PARAM_PRIV_KEY, priv, sizeof(priv), &priv_len) != 1 ||
            pub_len != TR2_WRAP_PUBLIC_SIZE || priv_len != TR2_WRAP_PRIVATE_SIZE) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot make a key of X25519MLKEM768: it needs OpenSSL 3.5 or later",
            NULL
        );
    } else {
        char *pub_text = b64_encode(pub, pub_len);
        char *priv_text = b64_encode(priv, priv_len);
        char fp[FINGERPRINT_TEXT_SIZE];
        if(pub_text && priv_text && fingerprint(gobj, WRAP_PUBLIC_LABEL, pub, pub_len, fp) == 0) {
            json_t *jn_private = json_pack("{s:s, s:s, s:s}",
                "alg", TR2_WRAP_KEM, "public", pub_text, "private", priv_text);
            if(jn_private && save_keys_file(gobj, private_path, jn_private, TRUE) == 0) {
                jn_public = json_pack("{s:s, s:s, s:s}",
                    "alg", TR2_WRAP_KEM, "public", pub_text, "fingerprint", fp);
            }   // else Error already logged
            if(jn_private) {
                volatile char *v = (volatile char *)json_string_value(json_object_get(jn_private, "private"));
                size_t len = json_string_length(json_object_get(jn_private, "private"));
                while(v && len--) {
                    *v++ = 0;
                }
                JSON_DECREF(jn_private)
            }
        }   // else Error already logged
        if(priv_text) {
            tr2_wipe(priv_text, strlen(priv_text));
        }
        GBMEM_FREE(pub_text)
        GBMEM_FREE(priv_text)
    }
    if(pkey) {
        EVP_PKEY_free(pkey);
    }
    tr2_wipe(priv, sizeof(priv));
    return jn_public;
#else
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The wrap of the keys needs the OpenSSL backend",
        NULL
    );
    return NULL;
#endif
}

/***************************************************************************
 *  The public key of the private key of a node. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_wrap_public_key(hgobj gobj, const char *private_path)
{
#if defined(CONFIG_HAVE_OPENSSL)
    json_t *jn_private = load_keys_file(gobj, private_path);
    if(!jn_private) {
        return NULL;    // Error already logged
    }
    const char *alg = json_string_value(json_object_get(jn_private, "alg"));
    const char *pub = json_string_value(json_object_get(jn_private, "public"));
    uint8_t pub_bytes[TR2_WRAP_PUBLIC_SIZE + 3];    // + the padding a base64 decode writes
    char fp[FINGERPRINT_TEXT_SIZE];
    json_t *jn_public = NULL;
    if(!alg || !pub || strcmp(alg, TR2_WRAP_KEM) != 0 ||
            b64_decode(pub, pub_bytes, sizeof(pub_bytes)) != TR2_WRAP_PUBLIC_SIZE) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Not the private key of a wrap",
            "path",         "%s", private_path,
            NULL
        );
    } else if(fingerprint(gobj, WRAP_PUBLIC_LABEL, pub_bytes, TR2_WRAP_PUBLIC_SIZE, fp) == 0) {
        jn_public = json_pack("{s:s, s:s, s:s}", "alg", alg, "public", pub, "fingerprint", fp);
    }   // else Error already logged
    volatile char *v = (volatile char *)json_string_value(json_object_get(jn_private, "private"));
    size_t len = json_string_length(json_object_get(jn_private, "private"));
    while(v && len--) {
        *v++ = 0;
    }
    JSON_DECREF(jn_private)
    return jn_public;
#else
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The wrap of the keys needs the OpenSSL backend",
        NULL
    );
    return NULL;
#endif
}

#if defined(CONFIG_HAVE_OPENSSL)
/***************************************************************************
 *  The public key of a holder, and the one its holder says it is: the
 *  "fingerprint" that came with it, by a channel that the public key did not
 *  take. Its bytes in `pub_out`, its own fingerprint in `pub_fp`. Return is
 *  yours (EVP_PKEY_free), NULL (logged).
 ***************************************************************************/
PRIVATE EVP_PKEY *public_pkey_of_holder(
    hgobj gobj,
    json_t *jn_public,
    uint8_t pub_out[TR2_WRAP_PUBLIC_SIZE],
    char pub_fp[FINGERPRINT_TEXT_SIZE]
)
{
    EVP_PKEY *pkey = wrap_pkey_of_json(gobj, jn_public, FALSE, pub_out);
    if(!pkey) {
        return NULL;    // Error already logged
    }
    const char *said_fp = json_string_value(json_object_get(jn_public, "fingerprint"));
    BOOL good = fingerprint(gobj, WRAP_PUBLIC_LABEL, pub_out, TR2_WRAP_PUBLIC_SIZE, pub_fp) == 0;
    if(good && !empty_string(said_fp) && strcasecmp(said_fp, pub_fp) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The public key is not the one of its fingerprint: the keys are not wrapped for it",
            "fingerprint",  "%s", said_fp,
            "of_the_key",   "%s", pub_fp,
            NULL
        );
        good = FALSE;
    }
    if(!good) {
        EVP_PKEY_free(pkey);    // Error already logged
        return NULL;
    }
    return pkey;
}

/***************************************************************************
 *  The keys of a file (jn_keys, NOT owned), wrapped for a public key
 ***************************************************************************/
PRIVATE json_t *wrap_keys(hgobj gobj, json_t *jn_keys, json_t *jn_public)
{
    json_t *jn_summary = keys_file_summary(gobj, jn_keys);
    if(!jn_summary) {
        return NULL;    // Error already logged: not a keyring
    }
    char keys_fp[FINGERPRINT_TEXT_SIZE];
    snprintf(keys_fp, sizeof(keys_fp), "%s",
        json_string_value(json_object_get(jn_summary, "fingerprint")));
    JSON_DECREF(jn_summary)
    char *plain = tr2_secret_json_dumps(jn_keys, JSON_COMPACT);

    uint8_t pub[TR2_WRAP_PUBLIC_SIZE];
    char pub_fp[FINGERPRINT_TEXT_SIZE];
    EVP_PKEY *pkey = plain? public_pkey_of_holder(gobj, jn_public, pub, pub_fp) : NULL;
    if(!pkey) {
        if(plain) {
            tr2_wipe(plain, strlen(plain));
            gbmem_free(plain);
        }
        return NULL;    // Error already logged
    }
    size_t plain_len = strlen(plain);

    json_t *jn_wrapped = NULL;
    uint8_t kem[TR2_WRAP_KEM_SIZE];
    uint8_t secret[64];
    uint8_t key[32];
    uint8_t nonce[NONCE_SIZE];
    size_t kem_len = sizeof(kem);
    size_t secret_len = sizeof(secret);
    uint8_t *data = gbmem_malloc(plain_len + TR2_FRAME_TAG_SIZE);
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_pkey(NULL, pkey, NULL);
    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    EVP_CIPHER *aes = EVP_CIPHER_fetch(NULL, "AES-256-GCM", NULL);
    int len = 0;
    int final_len = 0;
    const char *aad = TR2_WRAP_ALG;

    /*
     *  Authenticated with the keys, and not encrypted: the name of the
     *  wrap, the bytes of the KEM and the public key they are for. The
     *  wrap is bound to its exchange.
     */
    if(!data || !ctx || !cctx || !aes ||
            EVP_PKEY_encapsulate_init(ctx, NULL) != 1 ||
            EVP_PKEY_encapsulate(ctx, kem, &kem_len, secret, &secret_len) != 1 ||
            kem_len != TR2_WRAP_KEM_SIZE ||
            wrap_key_of_secret(gobj, secret, secret_len, key) < 0 ||
            random_bytes(gobj, nonce, sizeof(nonce)) < 0 ||
            EVP_EncryptInit_ex(cctx, aes, NULL, key, nonce) != 1 ||
            EVP_EncryptUpdate(cctx, NULL, &len, (const unsigned char *)aad, (int)strlen(aad)) != 1 ||
            EVP_EncryptUpdate(cctx, NULL, &len, kem, (int)kem_len) != 1 ||
            EVP_EncryptUpdate(cctx, NULL, &len, pub, (int)sizeof(pub)) != 1 ||
            EVP_EncryptUpdate(cctx, data, &len, (const unsigned char *)plain, (int)plain_len) != 1 ||
            EVP_EncryptFinal_ex(cctx, data + len, &final_len) != 1 ||
            EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_GET_TAG, TR2_FRAME_TAG_SIZE, data + plain_len) != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot wrap the keys: the crypto library failed",
            NULL
        );
    } else {
        char *kem_text = b64_encode(kem, kem_len);
        char *nonce_text = b64_encode(nonce, sizeof(nonce));
        char *data_text = b64_encode(data, plain_len + TR2_FRAME_TAG_SIZE);
        if(kem_text && nonce_text && data_text) {
            jn_wrapped = json_pack("{s:i, s:s, s:s, s:s, s:s, s:s, s:s}",
                "wrap", 1,
                "alg", TR2_WRAP_ALG,
                "kem", kem_text,
                "nonce", nonce_text,
                "data", data_text,
                "recipient_fingerprint", pub_fp,
                "keys_fingerprint", keys_fp
            );
        }
        GBMEM_FREE(kem_text)
        GBMEM_FREE(nonce_text)
        GBMEM_FREE(data_text)
    }

    tr2_wipe(plain, plain_len);
    gbmem_free(plain);
    tr2_wipe(secret, sizeof(secret));
    tr2_wipe(key, sizeof(key));
    GBMEM_FREE(data)
    if(ctx) {
        EVP_PKEY_CTX_free(ctx);
    }
    if(cctx) {
        EVP_CIPHER_CTX_free(cctx);
    }
    if(aes) {
        EVP_CIPHER_free(aes);
    }
    EVP_PKEY_free(pkey);
    return jn_wrapped;
}

/***************************************************************************
 *  Open wrapped keys with the private key of `private_path`: the keys, in
 *  memory only (yours: wipe_json_keys() before their decref), and in
 *  `*pjn_info` what they are, with no key (yours). NULL (logged): not opened.
 *  `of_a_peer`: another node sent them, so what is bad in them is a WARNING
 ***************************************************************************/
PRIVATE json_t *open_wrapped_keys(
    hgobj gobj,
    json_t *jn_wrapped,
    const char *private_path,
    BOOL of_a_peer,
    json_t **pjn_info
)
{
    void (*log_bad)(hgobj gobj, log_opt_t opt, ...) = of_a_peer? gobj_log_warning : gobj_log_error;
    const char *msgset = of_a_peer? MSGSET_PROTOCOL : MSGSET_PARAMETER;
    *pjn_info = NULL;
    const char *alg = json_string_value(json_object_get(jn_wrapped, "alg"));
    const char *data_text = json_string_value(json_object_get(jn_wrapped, "data"));
    uint8_t kem[TR2_WRAP_KEM_SIZE + 3];      // + the padding a base64 decode writes
    uint8_t nonce[NONCE_SIZE + 3];
    size_t data_size = data_text? 3*(strlen(data_text)/4): 0;
    uint8_t *data = data_size? gbmem_malloc(data_size + 1): NULL;
    int kem_len = b64_decode(json_string_value(json_object_get(jn_wrapped, "kem")), kem, sizeof(kem));
    int nonce_len = b64_decode(json_string_value(json_object_get(jn_wrapped, "nonce")), nonce, sizeof(nonce));
    int data_len = data? b64_decode(data_text, data, data_size): -1;
    if(json_integer_value(json_object_get(jn_wrapped, "wrap")) != 1 ||
            !alg || strcmp(alg, TR2_WRAP_ALG) != 0 ||
            kem_len != TR2_WRAP_KEM_SIZE || nonce_len != NONCE_SIZE ||
            data_len <= TR2_FRAME_TAG_SIZE) {
        log_bad(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", msgset,
            "msg",          "%s", "Not wrapped keys: {\"wrap\": 1, \"alg\": \"X25519MLKEM768+AES-256-GCM\", \"kem\", \"nonce\", \"data\"}",
            NULL
        );
        GBMEM_FREE(data)
        return NULL;
    }

    uint8_t pub[TR2_WRAP_PUBLIC_SIZE];
    char pub_fp[FINGERPRINT_TEXT_SIZE];
    json_t *jn_private = load_keys_file(gobj, private_path);
    EVP_PKEY *pkey = jn_private? wrap_pkey_of_json(gobj, jn_private, TRUE, pub): NULL;
    if(jn_private) {
        volatile char *v = (volatile char *)json_string_value(json_object_get(jn_private, "private"));
        size_t len = json_string_length(json_object_get(jn_private, "private"));
        while(v && len--) {
            *v++ = 0;
        }
        JSON_DECREF(jn_private)
    }
    if(!pkey || fingerprint(gobj, WRAP_PUBLIC_LABEL, pub, sizeof(pub), pub_fp) < 0) {
        if(pkey) {
            EVP_PKEY_free(pkey);
        }
        GBMEM_FREE(data)
        return NULL;    // Error already logged
    }

    /*
     *  Wrapped for another holder: said before the keys are tried
     */
    const char *for_fp = json_string_value(json_object_get(jn_wrapped, "recipient_fingerprint"));
    if(!empty_string(for_fp) && strcasecmp(for_fp, pub_fp) != 0) {
        log_bad(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", msgset,
            "msg",          "%s", "The wrapped keys are for another holder: its fingerprint is not the one of this private key",
            "wrapped_for",  "%s", for_fp,
            "this_holder",  "%s", pub_fp,
            NULL
        );
        EVP_PKEY_free(pkey);
        GBMEM_FREE(data)
        return NULL;
    }

    json_t *jn_opened = NULL;
    size_t plain_len = (size_t)data_len - TR2_FRAME_TAG_SIZE;
    char *plain = gbmem_malloc(plain_len + 1);
    uint8_t secret[64];
    uint8_t key[32];
    size_t secret_len = sizeof(secret);
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_pkey(NULL, pkey, NULL);
    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    EVP_CIPHER *aes = EVP_CIPHER_fetch(NULL, "AES-256-GCM", NULL);
    int len = 0;
    int final_len = 0;

    if(!plain || !ctx || !cctx || !aes ||
            EVP_PKEY_decapsulate_init(ctx, NULL) != 1 ||
            EVP_PKEY_decapsulate(ctx, secret, &secret_len, kem, (size_t)kem_len) != 1 ||
            wrap_key_of_secret(gobj, secret, secret_len, key) < 0 ||
            EVP_DecryptInit_ex(cctx, aes, NULL, key, nonce) != 1 ||
            EVP_DecryptUpdate(cctx, NULL, &len, (const unsigned char *)alg, (int)strlen(alg)) != 1 ||
            EVP_DecryptUpdate(cctx, NULL, &len, kem, kem_len) != 1 ||
            EVP_DecryptUpdate(cctx, NULL, &len, pub, (int)sizeof(pub)) != 1 ||
            EVP_DecryptUpdate(cctx, (unsigned char *)plain, &len, data, (int)plain_len) != 1 ||
            EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_TAG, TR2_FRAME_TAG_SIZE, data + plain_len) != 1 ||
            EVP_DecryptFinal_ex(cctx, (unsigned char *)plain + len, &final_len) != 1) {
        /*
         *  Another private key, or changed bytes: the KEM answers a secret
         *  that is not the one of the wrap, and the tag does not verify
         */
        log_bad(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", msgset,
            "msg",          "%s", "The wrapped keys do not open: they are not for this private key, or their bytes changed",
            NULL
        );
    } else {
        plain[plain_len] = 0;
        json_t *jn_keys = tr2_secret_json_loadb(plain, plain_len, JSON_REJECT_DUPLICATES, NULL);
        json_t *jn_summary = jn_keys? keys_file_summary(gobj, jn_keys): NULL;
        const char *said_fp = json_string_value(json_object_get(jn_wrapped, "keys_fingerprint"));
        const char *keys_fp = json_string_value(json_object_get(jn_summary, "fingerprint"));
        if(!jn_summary) {
            log_bad(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", msgset,
                "msg",          "%s", "The wrapped keys are not the keys of a store",
                NULL
            );
        } else if(!empty_string(said_fp) && strcasecmp(said_fp, keys_fp? keys_fp: "") != 0) {
            log_bad(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", msgset,
                "msg",          "%s", "The wrapped keys are not the keys of their fingerprint: nothing made",
                "fingerprint",  "%s", said_fp,
                "of_the_keys",  "%s", keys_fp? keys_fp: "",
                NULL
            );
        } else {
            jn_opened = jn_keys;
            jn_keys = NULL;
            *pjn_info = jn_summary;
            jn_summary = NULL;
        }
        JSON_DECREF(jn_summary)
        if(jn_keys) {
            wipe_json_keys(jn_keys);
            JSON_DECREF(jn_keys)
        }
    }

    if(plain) {
        tr2_wipe(plain, plain_len);
        gbmem_free(plain);
    }
    tr2_wipe(secret, sizeof(secret));
    tr2_wipe(key, sizeof(key));
    GBMEM_FREE(data)
    if(ctx) {
        EVP_PKEY_CTX_free(ctx);
    }
    if(cctx) {
        EVP_CIPHER_CTX_free(cctx);
    }
    if(aes) {
        EVP_CIPHER_free(aes);
    }
    EVP_PKEY_free(pkey);
    return jn_opened;
}
#endif /* CONFIG_HAVE_OPENSSL */

/***************************************************************************
 *  Wrap a file of keys for a public key. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_keys_file_wrap(hgobj gobj, const char *keys_path, json_t *jn_public)
{
#if defined(CONFIG_HAVE_OPENSSL)
    json_t *jn_keys = load_keys_file(gobj, keys_path);
    if(!jn_keys) {
        return NULL;    // Error already logged
    }
    json_t *jn_wrapped = wrap_keys(gobj, jn_keys, jn_public);   // Error already logged
    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    return jn_wrapped;
#else
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The wrap of the keys needs the OpenSSL backend",
        NULL
    );
    return NULL;
#endif
}

/***************************************************************************
 *  Open wrapped keys into a NEW file of keys. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_keys_file_unwrap(
    hgobj gobj,
    json_t *jn_wrapped,
    const char *private_path,
    const char *keys_path
)
{
#if defined(CONFIG_HAVE_OPENSSL)
    json_t *jn_info;
    json_t *jn_keys = open_wrapped_keys(gobj, jn_wrapped, private_path, FALSE, &jn_info);
    if(!jn_keys) {
        return NULL;    // Error already logged
    }
    if(check_deleted_keys(gobj, keys_path, jn_keys) < 0 ||
            save_keys_file(gobj, keys_path, jn_keys, TRUE) < 0) {
        JSON_DECREF(jn_info)    // Error already logged
    }
    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    return jn_info;
#else
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The wrap of the keys needs the OpenSSL backend",
        NULL
    );
    return NULL;
#endif
}

/***************************************************************************
 *  Is it the public key of a holder? See timeranger2.h.
 ***************************************************************************/
PUBLIC int tranger2_check_wrap_public_key(hgobj gobj, json_t *jn_public)
{
#if defined(CONFIG_HAVE_OPENSSL)
    uint8_t pub[TR2_WRAP_PUBLIC_SIZE];
    char pub_fp[FINGERPRINT_TEXT_SIZE];
    EVP_PKEY *pkey = public_pkey_of_holder(gobj, jn_public, pub, pub_fp);
    if(!pkey) {
        return -1;  // Error already logged
    }
    EVP_PKEY_free(pkey);
    return 0;
#else
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The wrap of the keys needs the OpenSSL backend",
        NULL
    );
    return -1;
#endif
}

/***************************************************************************
 *  What wrapped keys are, opened in memory only. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_wrapped_keys_info(
    hgobj gobj,
    json_t *jn_wrapped,
    const char *private_path
)
{
#if defined(CONFIG_HAVE_OPENSSL)
    json_t *jn_info;
    json_t *jn_keys = open_wrapped_keys(gobj, jn_wrapped, private_path, TRUE, &jn_info);
    if(!jn_keys) {
        return NULL;    // Error already logged
    }
    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    return jn_info;
#else
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The wrap of the keys needs the OpenSSL backend",
        NULL
    );
    return NULL;
#endif
}

/***************************************************************************
 *  Wrapped keys, wrapped again for another holder. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_wrapped_keys_rewrap(
    hgobj gobj,
    json_t *jn_wrapped,
    const char *private_path,
    json_t *jn_public
)
{
#if defined(CONFIG_HAVE_OPENSSL)
    json_t *jn_info;
    json_t *jn_keys = open_wrapped_keys(gobj, jn_wrapped, private_path, FALSE, &jn_info);
    if(!jn_keys) {
        return NULL;    // Error already logged
    }
    JSON_DECREF(jn_info)
    json_t *jn_rewrapped = wrap_keys(gobj, jn_keys, jn_public);     // Error already logged
    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    return jn_rewrapped;
#else
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The wrap of the keys needs the OpenSSL backend",
        NULL
    );
    return NULL;
#endif
}

/***************************************************************************
 *  Make a keyring from its json. See its prototype.
 ***************************************************************************/
PRIVATE tr2_keyring_t *tr2_keyring_create(hgobj gobj, json_t *jn_keys)
{
#if !defined(CONFIG_HAVE_OPENSSL) && !defined(CONFIG_HAVE_MBEDTLS)
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "Built with no crypto backend: a store cannot have keys",
        NULL
    );
    return NULL;
#else
    json_t *jn_dict = json_object_get(jn_keys, "keys");
    if(!json_is_object(jn_dict) || json_object_size(jn_dict) == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Bad keyring: 'keys' must be a dict of {\"<version>\": \"<64 hex digits>\"} with a key at least",
            NULL
        );
        return NULL;
    }

    int suite = TR2_SUITE_AES_256_GCM;
    const char *suite_name = json_string_value(json_object_get(jn_keys, "suite"));
    if(!empty_string(suite_name)) {
        if(strcasecmp(suite_name, "aes-256-gcm") == 0) {
            suite = TR2_SUITE_AES_256_GCM;
        } else if(strcasecmp(suite_name, "chacha20-poly1305") == 0) {
            suite = TR2_SUITE_CHACHA20_POLY1305;
        } else {
            /*
             *  Not said: in a file written by hand it can be a key
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad keyring: unknown 'suite' (aes-256-gcm, chacha20-poly1305)",
                "suite_len",    "%d", (int)strlen(suite_name),
                NULL
            );
            return NULL;
        }
    }

#if !defined(CONFIG_HAVE_OPENSSL)
    if(psa_crypto_init() != PSA_SUCCESS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "psa_crypto_init() FAILED",
            NULL
        );
        return NULL;
    }
#endif

    if(open_engine(gobj) < 0) {
        return NULL;    // Error already logged
    }
    tr2_keyring_t *keyring = gbmem_malloc(sizeof(tr2_keyring_t));
    if(!keyring) {
        close_engine();
        return NULL;    // Error already logged
    }
    memset(keyring, 0, sizeof(tr2_keyring_t));
    keyring->suite = suite;
    keyring->keys = gbmem_malloc(sizeof(store_key_t) * json_object_size(jn_dict));
    keyring->cache = gbmem_malloc(sizeof(dek_cell_t) * DEK_WAYS);
    if(!keyring->keys || !keyring->cache) {
        tr2_keyring_destroy(keyring);
        return NULL;    // Error already logged
    }
    memset(keyring->cache, 0, sizeof(dek_cell_t) * DEK_WAYS);
    keyring->n_sets = 1;
    keyring->period_end = start_msectimer(DEK_STALE_MS);

    const uint8_t zero_salt[32] = {0};
    int highest = 0;
    const char *name;
    json_t *jn_key;
    json_object_foreach(jn_dict, name, jn_key) {
        /*
         *  A version is written in one way: its decimal digits, with no
         *  sign, no blank and no leading zero. "1" and "01" would be two
         *  keys of the version 1, and a frame names its key by the number.
         */
        long version = 0;
        size_t name_len = strlen(name);
        const char *hex = json_string_value(jn_key);
        uint8_t raw[TR2_STORE_KEY_SIZE];
        BOOL good = TRUE;

        if(name_len < 1 || name_len > 5 || name[0] == '0') {
            good = FALSE;
        }
        for(size_t i = 0; good && i < name_len; i++) {
            if(name[i] < '0' || name[i] > '9') {
                good = FALSE;
            } else {
                version = version*10 + (name[i] - '0');
            }
        }
        if(good && (version < 1 || version > 65535)) {
            good = FALSE;
        }
        if(good && (!hex || strlen(hex) != 2*TR2_STORE_KEY_SIZE)) {
            good = FALSE;
        }
        if(good) {
            for(int i = 0; i < TR2_STORE_KEY_SIZE; i++) {
                int nibbles[2];
                for(int j = 0; j < 2; j++) {
                    char c = hex[2*i + j];
                    if(c >= '0' && c <= '9') {
                        nibbles[j] = c - '0';
                    } else if(c >= 'a' && c <= 'f') {
                        nibbles[j] = c - 'a' + 10;
                    } else if(c >= 'A' && c <= 'F') {
                        nibbles[j] = c - 'A' + 10;
                    } else {
                        nibbles[j] = 0;
                        good = FALSE;
                    }
                }
                raw[i] = (uint8_t)((nibbles[0] << 4) | nibbles[1]);
            }
        }
        if(!good) {
            /*
             *  The name is said, never the value. A long name is not said:
             *  written by hand, the two can be changed
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad keyring: a key is {\"<version 1..65535>\": \"<64 hex digits>\"}",
                "version",      "%s", name_len <= 5? name: "(not a version)",
                "version_len",  "%d", (int)name_len,
                NULL
            );
            tr2_wipe(raw, sizeof(raw));
            tr2_keyring_destroy(keyring);
            return NULL;
        }

        store_key_t *store_key = &keyring->keys[keyring->n_keys];
        store_key->version = (uint16_t)version;
        store_key->prk = tr2_secret_new(gobj);
        keyring->n_keys++;
        int ret = store_key->prk?
            hmac_sha256(gobj, zero_salt, sizeof(zero_salt), raw, sizeof(raw), store_key->prk): -1;
        tr2_wipe(raw, sizeof(raw));
        tr2_secret_wipe_cipher_stack();     // the copy of the key that the hash left
        if(ret < 0) {
            tr2_keyring_destroy(keyring);
            return NULL;    // Error already logged
        }
        if(version > highest) {
            highest = (int)version;
        }
    }

    json_t *jn_current = json_object_get(jn_keys, "current");
    if(jn_current) {
        json_int_t current = json_integer_value(jn_current);
        keyring->current = (current >= 1 && current <= 65535)? (int)current: 0;
        if(!json_is_integer(jn_current) || !find_store_key(keyring, keyring->current)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad keyring: 'current' is not the version of one of its keys",
                NULL
            );
            tr2_keyring_destroy(keyring);
            return NULL;
        }
    } else {
        keyring->current = highest;
    }

    return keyring;
#endif
}

/***************************************************************************
 *  Zero the keys and free the keyring
 ***************************************************************************/
PRIVATE void tr2_keyring_destroy(tr2_keyring_t *keyring)
{
    if(!keyring) {
        return;
    }
    if(keyring->cache) {
        for(size_t i = 0; i < keyring->n_sets * DEK_WAYS; i++) {
            release_dek_cell(&keyring->cache[i]);
        }
        gbmem_free(keyring->cache);
    }
    if(keyring->keys) {
        for(int i = 0; i < keyring->n_keys; i++) {
            tr2_secret_free(keyring->keys[i].prk);
        }
        gbmem_free(keyring->keys);
    }
    tr2_wipe(keyring, sizeof(tr2_keyring_t));
    gbmem_free(keyring);
    close_engine();
}

/***************************************************************************
 *  The key version of the new records
 ***************************************************************************/
PRIVATE int tr2_keyring_current(tr2_keyring_t *keyring)
{
    if(!keyring) {
        return 0;
    }
    return keyring->current;
}

/***************************************************************************
 *  The versions the keyring holds. Return is yours.
 ***************************************************************************/
PRIVATE json_t *tr2_keyring_versions(tr2_keyring_t *keyring)
{
    json_t *jn_versions = json_array();
    if(keyring) {
        for(int i = 0; i < keyring->n_keys; i++) {
            json_array_append_new(jn_versions, json_integer(keyring->keys[i].version));
        }
    }
    return jn_versions;
}

/***************************************************************************
 *  Encrypt a content into a frame. See its prototype.
 ***************************************************************************/
PRIVATE int tr2_cipher_seal(
    hgobj gobj,
    tr2_keyring_t *keyring,
    const char *topic_name,
    const char *key,
    const char *file_id,
    uint64_t offset,
    uint64_t t,
    uint64_t tm,
    const char *plain,
    size_t plain_len,
    uint8_t *frame
)
{
    store_key_t *store_key = keyring? find_store_key(keyring, keyring->current): NULL;
    if(!store_key) {
        return TR2_CIPHER_NO_KEY;
    }
    const uint8_t *group_id = keyring->of_group? keyring->group_id: NULL;
    if(plain_len > INT_MAX - TR2_FRAME_MAX_OVERHEAD) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Content too large to encrypt",
            "size",         "%lu", (unsigned long)plain_len,
            NULL
        );
        return TR2_CIPHER_FAILED;
    }

    uint8_t aad[AAD_MAX];
    size_t info_len = build_info(aad, group_id, topic_name, key, file_id);
    dek_cell_t *cell = get_dek(gobj, keyring, store_key, aad, info_len);
    if(!cell) {
        return TR2_CIPHER_FAILED;   // Error already logged
    }
    size_t aad_len = info_len + build_place(aad + info_len, offset, t, tm);

    if(keyring->nonce_pool_left < NONCE_SIZE) {
        if(random_bytes(gobj, keyring->nonce_pool, NONCE_POOL_SIZE) < 0) {
            return TR2_CIPHER_FAILED;   // Error already logged
        }
        keyring->nonce_pool_left = NONCE_POOL_SIZE;
    }
    keyring->nonce_pool_left -= NONCE_SIZE;

    size_t header_size = group_id? TR2_FRAME_GROUP_HEADER_SIZE: TR2_FRAME_HEADER_SIZE;
    uint8_t *nonce = frame + header_size - NONCE_SIZE;
    frame[0] = group_id? TR2_FRAME_VERSION_GROUP: TR2_FRAME_VERSION;
    frame[1] = (uint8_t)keyring->suite;
    frame[2] = (uint8_t)(store_key->version >> 8);
    frame[3] = (uint8_t)(store_key->version & 0xFF);
    if(group_id) {
        /*
         *  The header of a group frame is authenticated too
         */
        memcpy(frame + 4, group_id, TR2_GROUP_ID_SIZE);
        memcpy(aad + aad_len, frame, 4 + TR2_GROUP_ID_SIZE);
        aad_len += 4 + TR2_GROUP_ID_SIZE;
    }
    memcpy(nonce, keyring->nonce_pool + keyring->nonce_pool_left, NONCE_SIZE);
    /*
     *  A nonce is used once: it does not stay in the pool
     */
    memset(keyring->nonce_pool + keyring->nonce_pool_left, 0, NONCE_SIZE);

    int ret = aead_seal(
        gobj,
        keyring->suite,
        cell,
        nonce,
        aad,
        aad_len,
        (const uint8_t *)plain,
        plain_len,
        frame + header_size
    );
    if(ret < 0) {
        return ret;
    }
    return (int)(header_size + plain_len + TR2_FRAME_TAG_SIZE);
}

/***************************************************************************
 *  Decrypt a frame, or only verify it. See its prototype.
 ***************************************************************************/
PRIVATE int tr2_cipher_open(
    hgobj gobj,
    tr2_keyring_t *keyring,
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
    int version = (frame[2] << 8) | frame[3];
    store_key_t *store_key = keyring? find_store_key(keyring, version): NULL;
    if(!store_key) {
        return TR2_CIPHER_NO_KEY;
    }
    const uint8_t *group_id = (frame[0] == TR2_FRAME_VERSION_GROUP)? frame + 4: NULL;
    size_t header_size = group_id? TR2_FRAME_GROUP_HEADER_SIZE: TR2_FRAME_HEADER_SIZE;

    uint8_t aad[AAD_MAX];
    size_t info_len = build_info(aad, group_id, topic_name, key, file_id);
    dek_cell_t *cell = get_dek(gobj, keyring, store_key, aad, info_len);
    if(!cell) {
        return TR2_CIPHER_FAILED;   // Error already logged
    }
    size_t aad_len = info_len + build_place(aad + info_len, offset, t, tm);
    if(group_id) {
        memcpy(aad + aad_len, frame, 4 + TR2_GROUP_ID_SIZE);
        aad_len += 4 + TR2_GROUP_ID_SIZE;
    }

    size_t plain_len = frame_len - header_size - TR2_FRAME_TAG_SIZE;
    uint8_t *scratch = NULL;
    if(!plain) {
        scratch = gbmem_malloc(plain_len + 1);
        if(!scratch) {
            return TR2_CIPHER_FAILED;   // Error already logged
        }
    }

    int ret = aead_open(
        gobj,
        frame[1],
        cell,
        frame + header_size - NONCE_SIZE,
        aad,
        aad_len,
        frame + header_size,
        frame_len - header_size,
        plain? (uint8_t *)plain: scratch
    );
    if(scratch) {
        tr2_wipe(scratch, plain_len);
        gbmem_free(scratch);
    }
    if(ret < 0) {
        return ret;
    }
    return (int)plain_len;
}

/***************************************************************************
 *  The id of a group in its frames: the first bytes of the SHA-256 of
 *  "tr2-group" and its name. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int tr2_group_id(hgobj gobj, const char *group, uint8_t id[TR2_GROUP_ID_SIZE])
{
    uint8_t digest[32];
    const uint8_t label[] = "tr2-group";
    if(hmac_sha256(gobj, label, sizeof(label) - 1, (const uint8_t *)group, strlen(group), digest) < 0) {
        return -1;  // Error already logged
    }
    memcpy(id, digest, TR2_GROUP_ID_SIZE);
    return 0;
}

/***************************************************************************
 *  The keyring of a file of keys, or NULL (logged). With `group` it is the
 *  keyring of that group: it writes group frames, with the id of the group
 ***************************************************************************/
PRIVATE tr2_keyring_t *tr2_keyring_load(hgobj gobj, const char *path, const char *group)
{
#if !defined(CONFIG_HAVE_OPENSSL) && defined(CONFIG_HAVE_MBEDTLS)
    if(psa_crypto_init() != PSA_SUCCESS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "psa_crypto_init() FAILED",
            "path",         "%s", path,
            NULL
        );
        return NULL;
    }
#endif
    json_t *jn_keys = load_keys_file(gobj, path);
    if(!jn_keys) {
        return NULL;    // Error already logged
    }
    tr2_keyring_t *keyring = tr2_keyring_create(gobj, jn_keys);
    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    if(keyring && group) {
        if(tr2_group_id(gobj, group, keyring->group_id) < 0) {
            tr2_keyring_destroy(keyring);
            return NULL;    // Error already logged
        }
        keyring->of_group = TRUE;
    }
    return keyring;
}

/***************************************************************************
 *  One value encrypted with a file of keys. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_seal_value(
    hgobj gobj,
    const char *keys_path,
    const char *place,
    const char *name,
    json_t *jn_value    // NOT owned
)
{
    /*
     *  build_info() cuts a longer name: two values would have one place
     */
    if(empty_string(place) || strlen(place) > NAME_MAX || empty_string(name) || strlen(name) > NAME_MAX) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot encrypt a value: its place and its name have from 1 to NAME_MAX bytes",
            "place",        "%s", place? place: "",
            "name",         "%s", name? name: "",
            NULL
        );
        return NULL;
    }
    char *text = jn_value? tr2_secret_json_dumps(jn_value, JSON_COMPACT|JSON_ENCODE_ANY): NULL;
    if(!text) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Cannot encrypt a value: there is no text of it",
            "place",        "%s", place,
            "name",         "%s", name,
            NULL
        );
        return NULL;
    }
    /*
     *  An encrypted text has the length of its content: with no fill it
     *  would say how long a password is. A json with blanks after it parses
     */
    size_t text_len = strlen(text);
    size_t plain_len = (text_len/SEALED_BLOCK + 1)*SEALED_BLOCK;
    char *plain = gbmem_malloc(plain_len);
    if(plain) {
        memset(plain, ' ', plain_len);
        memcpy(plain, text, text_len);
    }
    tr2_wipe(text, text_len);
    gbmem_free(text);
    if(!plain) {
        return NULL;    // Error already logged
    }

    json_t *jn_sealed = NULL;
    tr2_keyring_t *keyring = tr2_keyring_load(gobj, keys_path, NULL);   // NULL: Error already logged
    uint8_t *frame = keyring? gbmem_malloc(plain_len + TR2_FRAME_MAX_OVERHEAD): NULL;
    if(frame) {
        int len = tr2_cipher_seal(
            gobj, keyring, SEALED_FIELD, place, name, 0, 0, 0, plain, plain_len, frame
        );
        tr2_secret_wipe_cipher_stack();
        if(len < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "Cannot encrypt a value",
                "cause",        "%s", tr2_cipher_strerror(len),
                "place",        "%s", place,
                "name",         "%s", name,
                "keys_file",    "%s", keys_path,
                NULL
            );
        } else {
            gbuffer_t *gbuf = gbuffer_binary_to_base64((const char *)frame, (size_t)len);
            if(gbuf) {
                jn_sealed = json_pack("{s:s#}",
                    SEALED_FIELD, gbuffer_cur_rd_pointer(gbuf), (int)gbuffer_leftbytes(gbuf)
                );
            }
            GBUFFER_DECREF(gbuf)
        }
    }
    GBMEM_FREE(frame)
    tr2_keyring_destroy(keyring);
    tr2_wipe(plain, plain_len);
    gbmem_free(plain);
    return jn_sealed;
}

/***************************************************************************
 *  The value of a sealed one. See timeranger2.h.
 ***************************************************************************/
PUBLIC json_t *tranger2_open_value(
    hgobj gobj,
    const char *keys_path,
    const char *place,
    const char *name,
    json_t *jn_sealed,  // NOT owned
    BOOL *old_key,
    const char **cause
)
{
    const char *why = "";
    if(old_key) {
        *old_key = FALSE;
    }

    json_t *jn_value = NULL;
    json_t *jn_text = json_object_get(jn_sealed, SEALED_FIELD);
    gbuffer_t *gbuf = json_string_length(jn_text) > 0?
        gbuffer_base64_to_binary(json_string_value(jn_text), json_string_length(jn_text)): NULL;
    tr2_keyring_t *keyring = NULL;
    if(!gbuf) {
        why = "it is not the text of an encrypted value";
    } else if(empty_string(keys_path)) {
        why = "there is no file of keys";
    } else if(!(keyring = tr2_keyring_load(gobj, keys_path, NULL))) {
        why = "its file of keys does not load";     // Error already logged
    } else {
        const uint8_t *frame = (const uint8_t *)gbuffer_cur_rd_pointer(gbuf);
        size_t frame_len = gbuffer_leftbytes(gbuf);
        char *plain = gbmem_malloc(frame_len + 1);
        int len = plain? tr2_cipher_open(
            gobj, keyring, SEALED_FIELD, place, name, 0, 0, 0, frame, frame_len, plain
        ): TR2_CIPHER_FAILED;
        tr2_secret_wipe_cipher_stack();
        if(!plain) {
            why = "no memory";                      // Error already logged
        } else if(len < 0) {
            why = (len == TR2_CIPHER_NO_KEY)? "its file of keys has not the key that it was encrypted with":
                (len == TR2_CIPHER_BAD_TAG)? "it was encrypted with other keys, or for another name, or its bytes changed":
                (len == TR2_CIPHER_BAD_FRAME)? "it is not an encrypted value":
                "the crypto library failed";
        } else {
            jn_value = tr2_secret_json_loadb(plain, (size_t)len, JSON_DECODE_ANY, NULL);
            if(!jn_value) {
                why = "what was encrypted is not a json";
            } else if(old_key) {
                *old_key = (tr2_cipher_frame_key_version(frame, frame_len) != tr2_keyring_current(keyring))?
                    TRUE: FALSE;
            }
        }
        if(plain) {
            tr2_wipe(plain, frame_len + 1);
            gbmem_free(plain);
        }
    }
    tr2_keyring_destroy(keyring);
    GBUFFER_DECREF(gbuf)
    if(cause) {
        *cause = why;
    }
    return jn_value;
}

/***************************************************************************
 *  See timeranger2.h
 ***************************************************************************/
PUBLIC BOOL tranger2_is_sealed_value(json_t *jn_value)
{
    return (json_is_object(jn_value) && json_object_size(jn_value) == 1 &&
        json_is_string(json_object_get(jn_value, SEALED_FIELD)))? TRUE: FALSE;
}

/***************************************************************************
 *  Make the file of keys of a group that has none. Return 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int tr2_keys_file_make(hgobj gobj, const char *path)
{
    json_t *jn_info = tranger2_keys_file_create(gobj, path);
    if(!jn_info) {
        return -1;  // Error already logged
    }
    JSON_DECREF(jn_info)
    return 0;
}




                    /***************************
                     *      Local
                     ***************************/




/***************************************************************************
 *  A fingerprint: the first TR2_FINGERPRINT_SIZE bytes of
 *  HMAC-SHA256(label, data), in hex. The label says what it is the
 *  fingerprint of. Return 0, or -1 (logged) with an empty text.
 ***************************************************************************/
PRIVATE int fingerprint(
    hgobj gobj,
    const char *label,
    const uint8_t *data,
    size_t data_len,
    char bf[FINGERPRINT_TEXT_SIZE]
)
{
    static const char digits[] = "0123456789abcdef";
    uint8_t digest[32];

    bf[0] = 0;
    if(hmac_sha256(gobj, (const uint8_t *)label, strlen(label), data, data_len, digest) < 0) {
        return -1;  // Error already logged
    }
    for(int i = 0; i < TR2_FINGERPRINT_SIZE; i++) {
        bf[2*i] = digits[digest[i] >> 4];
        bf[2*i + 1] = digits[digest[i] & 0x0F];
    }
    bf[2*TR2_FINGERPRINT_SIZE] = 0;
    return 0;
}

/***************************************************************************
 *  The fingerprint of the keys of a keyring: two holders with the same
 *  fingerprint have the same keys under the same versions. It says nothing
 *  of the keys: each one enters as HMAC(its key, a label), and no data key
 *  is derived with that label. The order of the keys in their json does
 *  not change it. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int compare_store_keys(const void *a, const void *b)
{
    return (int)(*(const store_key_t * const *)a)->version - (int)(*(const store_key_t * const *)b)->version;
}

PRIVATE int keyring_fingerprint(hgobj gobj, tr2_keyring_t *keyring, char bf[FINGERPRINT_TEXT_SIZE])
{
    const uint8_t label[] = KEY_LABEL;
    size_t item = 2 + 32;
    int ret = -1;

    bf[0] = 0;
    store_key_t **sorted = gbmem_malloc(sizeof(store_key_t *) * keyring->n_keys);
    uint8_t *data = gbmem_malloc(item * keyring->n_keys);
    if(sorted && data) {
        for(int i = 0; i < keyring->n_keys; i++) {
            sorted[i] = &keyring->keys[i];
        }
        qsort(sorted, keyring->n_keys, sizeof(store_key_t *), compare_store_keys);
        ret = 0;
        for(int i = 0; i < keyring->n_keys && ret == 0; i++) {
            uint8_t *p = data + item*i;
            p[0] = (uint8_t)(sorted[i]->version >> 8);
            p[1] = (uint8_t)(sorted[i]->version & 0xFF);
            ret = hmac_sha256(gobj, sorted[i]->prk, TR2_SECRET_SIZE, label, sizeof(label) - 1, p + 2);
        }
        if(ret == 0) {
            ret = fingerprint(gobj, KEYS_LABEL, data, item * keyring->n_keys, bf);
        }   // else Error already logged
        tr2_wipe(data, item * keyring->n_keys);
    }   // else Error already logged
    GBMEM_FREE(sorted)
    GBMEM_FREE(data)
    return ret;
}

/***************************************************************************
 *  The same text as a json string, as `list-store-keys` of the agent and
 *  `cipher-info` of C_TRANGER say it. NULL (logged) when it fails.
 ***************************************************************************/
PRIVATE json_t *tr2_keyring_fingerprint(hgobj gobj, tr2_keyring_t *keyring)
{
    char fp[FINGERPRINT_TEXT_SIZE];
    if(keyring_fingerprint(gobj, keyring, fp) < 0) {
        return NULL;    // Error already logged
    }
    return json_string(fp);
}

/***************************************************************************
 *  The fingerprint of each key of a keyring, {"1": "<32 hex digits>"}: what
 *  the marker of a store keeps to know its keys again. As in the one of the
 *  whole keyring, a key enters as HMAC(its key, a label): it says nothing
 *  of the key. Return is yours, NULL (logged) when it fails.
 ***************************************************************************/
PRIVATE json_t *tr2_keyring_fingerprints(hgobj gobj, tr2_keyring_t *keyring)
{
    const uint8_t label[] = KEY_LABEL;
    json_t *jn_fingerprints = json_object();
    for(int i = 0; i < keyring->n_keys; i++) {
        uint8_t data[2 + 32];
        char fp[FINGERPRINT_TEXT_SIZE];
        char version[16];
        data[0] = (uint8_t)(keyring->keys[i].version >> 8);
        data[1] = (uint8_t)(keyring->keys[i].version & 0xFF);
        if(hmac_sha256(
                gobj, keyring->keys[i].prk, TR2_SECRET_SIZE, label, sizeof(label) - 1, data + 2) < 0 ||
                fingerprint(gobj, KEY_VERSION_LABEL, data, sizeof(data), fp) < 0) {
            JSON_DECREF(jn_fingerprints)
            return NULL;    // Error already logged
        }
        snprintf(version, sizeof(version), "%d", (int)keyring->keys[i].version);
        json_object_set_new(jn_fingerprints, version, json_string(fp));
    }
    return jn_fingerprints;
}

/***************************************************************************
 *  HMAC-SHA256. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int hmac_sha256(
    hgobj gobj,
    const uint8_t *key,
    size_t key_len,
    const uint8_t *data,
    size_t data_len,
    uint8_t out[32]
)
{
#if defined(CONFIG_HAVE_OPENSSL)
    unsigned int out_len = 0;
    if(!HMAC(EVP_sha256(), key, (int)key_len, data, data_len, out, &out_len) || out_len != 32) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "HMAC() FAILED",
            NULL
        );
        return -1;
    }
    return 0;
#elif defined(CONFIG_HAVE_MBEDTLS)
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key_id = 0;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_status_t status = psa_import_key(&attr, key, key_len, &key_id);
    size_t out_len = 0;
    if(status == PSA_SUCCESS) {
        status = psa_mac_compute(
            key_id, PSA_ALG_HMAC(PSA_ALG_SHA_256), data, data_len, out, 32, &out_len
        );
        psa_destroy_key(key_id);
    }
    if(status != PSA_SUCCESS || out_len != 32) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "PSA HMAC FAILED",
            "status",       "%d", (int)status,
            NULL
        );
        return -1;
    }
    return 0;
#else
    return -1;
#endif
}

/***************************************************************************
 *  Random bytes of the library. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int random_bytes(hgobj gobj, uint8_t *p, size_t len)
{
#if defined(CONFIG_HAVE_OPENSSL)
    if(RAND_bytes(p, (int)len) != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "RAND_bytes() FAILED",
            NULL
        );
        return -1;
    }
    return 0;
#elif defined(CONFIG_HAVE_MBEDTLS)
    if(psa_generate_random(p, len) != PSA_SUCCESS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "psa_generate_random() FAILED",
            NULL
        );
        return -1;
    }
    return 0;
#else
    return -1;
#endif
}

/***************************************************************************
 *  The store key of a version, or NULL
 ***************************************************************************/
PRIVATE store_key_t *find_store_key(tr2_keyring_t *keyring, int version)
{
    for(int i = 0; i < keyring->n_keys; i++) {
        if(keyring->keys[i].version == version) {
            return &keyring->keys[i];
        }
    }
    return NULL;
}

/***************************************************************************
 *  The HKDF info of a file, and the first part of the associated data of
 *  its records: "tr2" 0 topic 0 key 0 file_id. The NUL separates: no name
 *  holds one. `info` has AAD_MAX bytes. Return its length.
 ***************************************************************************/
PRIVATE size_t build_info(
    uint8_t *info,
    const uint8_t *group_id,
    const char *topic_name,
    const char *key,
    const char *file_id
)
{
    const char *parts[3] = {topic_name, key, file_id};
    size_t len = 0;
    if(group_id) {
        /*
         *  A group has its own label and its id: the data key of a file
         *  under a group is never the one of the same file under the store
         */
        memcpy(info, "tr2g", 5);
        len = 5;
        memcpy(info + len, group_id, TR2_GROUP_ID_SIZE);
        len += TR2_GROUP_ID_SIZE;
    } else {
        memcpy(info, "tr2", 4);
        len = 4;
    }
    for(int i = 0; i < 3; i++) {
        const char *part = parts[i]? parts[i]: "";
        size_t part_len = strlen(part);
        if(part_len > NAME_MAX) {
            part_len = NAME_MAX;    // a name of the store is a file name
        }
        memcpy(info + len, part, part_len);
        len += part_len;
        if(i < 2) {
            info[len++] = 0;
        }
    }
    return len;
}

/***************************************************************************
 *  The rest of the associated data of a record, after its info: where its
 *  frame is and when it is, as its md2 row says them. Return its length.
 ***************************************************************************/
PRIVATE size_t build_place(uint8_t *place, uint64_t offset, uint64_t t, uint64_t tm)
{
    uint64_t be[3] = {
        htonll(offset),
        htonll(t & TRANGER2_MAX_TIME),
        htonll(tm & TRANGER2_MAX_TIME)
    };
    memcpy(place, be, AAD_PLACE_SIZE);
    return AAD_PLACE_SIZE;
}

/***************************************************************************
 *  A keyring more, and the ciphers with the first one. Return 0, or -1
 *  (logged) with nothing opened
 ***************************************************************************/
PRIVATE int open_engine(hgobj gobj)
{
#if defined(CONFIG_HAVE_OPENSSL)
    engine.n_keyrings++;
    if(engine.n_keyrings > 1) {
        return 0;
    }
    BOOL good = TRUE;
    engine.cipher[0] = EVP_CIPHER_fetch(NULL, "AES-256-GCM", NULL);
    engine.cipher[1] = EVP_CIPHER_fetch(NULL, "ChaCha20-Poly1305", NULL);
    for(int i = 0; i < N_SUITES; i++) {
        engine.seal[i] = EVP_CIPHER_CTX_new();
        engine.open[i] = EVP_CIPHER_CTX_new();
        if(!engine.cipher[i] || !engine.seal[i] || !engine.open[i] ||
                EVP_EncryptInit_ex(engine.seal[i], engine.cipher[i], NULL, NULL, NULL) != 1 ||
                EVP_DecryptInit_ex(engine.open[i], engine.cipher[i], NULL, NULL, NULL) != 1) {
            good = FALSE;
        }
    }
    if(!good) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "OpenSSL gives no AES-256-GCM or no ChaCha20-Poly1305",
            NULL
        );
        close_engine();
        return -1;
    }
#endif
    return 0;
}

/***************************************************************************
 *  A keyring less, and the ciphers released with the last one
 ***************************************************************************/
PRIVATE void close_engine(void)
{
#if defined(CONFIG_HAVE_OPENSSL)
    engine.n_keyrings--;
    if(engine.n_keyrings > 0) {
        return;
    }
    for(int i = 0; i < N_SUITES; i++) {
        EVP_CIPHER_CTX_free(engine.seal[i]);    // NULL is accepted
        EVP_CIPHER_CTX_free(engine.open[i]);
        EVP_CIPHER_free(engine.cipher[i]);
    }
    memset(&engine, 0, sizeof(engine));
#endif
}

/***************************************************************************
 *  Empty a cell of the cache: its info and its data key
 ***************************************************************************/
PRIVATE void release_dek_cell(dek_cell_t *cell)
{
    if(cell->info) {
        gbmem_free(cell->info);
    }
    tr2_secret_free(cell->dek);
    memset(cell, 0, sizeof(dek_cell_t));
}

/***************************************************************************
 *  A period of DEK_STALE_MS ended: release every cell that was not used
 *  in the period before it, and begin another period
 ***************************************************************************/
PRIVATE void release_stale_dek_cells(tr2_keyring_t *keyring)
{
    keyring->stale_tick = keyring->period_tick;
    keyring->period_tick = keyring->tick;
    keyring->period_end = start_msectimer(DEK_STALE_MS);

    size_t cells = keyring->n_sets * DEK_WAYS;
    for(size_t i = 0; i < cells; i++) {
        dek_cell_t *cell = &keyring->cache[i];
        if(cell->used_at && cell->used_at < keyring->stale_tick) {
            release_dek_cell(cell);
            keyring->n_cells_used--;
        }
    }
}

/***************************************************************************
 *  Double the sets of the cache. A cell stays in its set or goes to the
 *  new set above it (its hash has one bit more), so no set gets more
 *  cells than the set they come from had. Return 0, or -1 when the cache
 *  cannot grow: it is at its largest, a block of its new size is not
 *  allowed (MEM_MAX_BLOCK), or there is no memory (logged). The cache then
 *  stays as it is, and its oldest cells give their place.
 ***************************************************************************/
PRIVATE int grow_dek_cache(tr2_keyring_t *keyring)
{
    size_t n_sets = keyring->n_sets * 2;
    size_t size = sizeof(dek_cell_t) * n_sets * DEK_WAYS;
    if(n_sets > DEK_SETS_MAX || size > gbmem_get_maximum_block()) {
        return -1;
    }
    dek_cell_t *cache = gbmem_malloc(size);
    if(!cache) {
        return -1;  // Error already logged
    }
    memset(cache, 0, size);

    size_t old_cells = keyring->n_sets * DEK_WAYS;
    for(size_t i = 0; i < old_cells; i++) {
        dek_cell_t *cell = &keyring->cache[i];
        if(!cell->used_at) {
            continue;
        }
        dek_cell_t *set = &cache[(cell->hash & (n_sets - 1)) * DEK_WAYS];
        for(int way = 0; way < DEK_WAYS; way++) {
            if(!set[way].used_at) {
                set[way] = *cell;
                break;
            }
        }
    }
    gbmem_free(keyring->cache);
    keyring->cache = cache;
    keyring->n_sets = n_sets;
    return 0;
}

/***************************************************************************
 *  The data key of a file: HKDF-Expand of the store key with the info of
 *  the file, kept in a cache. A file that is not there takes a free cell of
 *  its set.
 *  With none, the cell of the set that was used the longest ago gives its
 *  place when it is stale (see DEK_STALE_MS). Else the cache grows when a
 *  quarter of its cells are in use: the files in use are many. Else, and
 *  at its largest size, that oldest cell gives its place all the same: a
 *  miss costs a derivation, about a microsecond.
 *  Return NULL when the library fails (logged).
 ***************************************************************************/
PRIVATE dek_cell_t *get_dek(
    hgobj gobj,
    tr2_keyring_t *keyring,
    store_key_t *store_key,
    const uint8_t *info,
    size_t info_len
)
{
    uint32_t hash = 2166136261u;    // FNV-1a
    for(size_t i = 0; i < info_len; i++) {
        hash ^= info[i];
        hash *= 16777619u;
    }
    hash ^= store_key->version;
    hash *= 16777619u;

    dek_cell_t *cell = NULL;
    BOOL can_grow = TRUE;
    while(!cell) {
        dek_cell_t *set = &keyring->cache[(hash & (keyring->n_sets - 1)) * DEK_WAYS];
        dek_cell_t *free_cell = NULL;
        dek_cell_t *oldest = &set[0];
        for(int way = 0; way < DEK_WAYS; way++) {
            dek_cell_t *c = &set[way];
            if(!c->used_at) {
                if(!free_cell) {
                    free_cell = c;
                }
                continue;
            }
            if(c->hash == hash && c->version == store_key->version &&
                    c->info_len == info_len && memcmp(c->info, info, info_len) == 0) {
                c->used_at = ++keyring->tick;
                return c;
            }
            if(c->used_at < oldest->used_at) {
                oldest = c;
            }
        }
        if(test_msectimer(keyring->period_end)) {
            release_stale_dek_cells(keyring);
            continue;   // the set of the file can have a free cell now
        }
        if(free_cell) {
            cell = free_cell;
        } else if(oldest->used_at >= keyring->stale_tick &&
                keyring->tick - oldest->used_at <= DEK_STALE_USES(keyring->n_cells_used) &&
                can_grow && keyring->n_cells_used * 4 >= keyring->n_sets * DEK_WAYS &&
                grow_dek_cache(keyring) == 0) {
            continue;   // look in the set the file has now
        } else {
            can_grow = FALSE;
            release_dek_cell(oldest);
            keyring->n_cells_used--;
            cell = oldest;
        }
    }

    /*
     *  HKDF-Expand, one block: T(1) = HMAC(PRK, info | 0x01)
     */
    uint8_t expand[INFO_MAX + 1];
    memcpy(expand, info, info_len);
    expand[info_len] = 1;

    uint8_t *cell_info = gbmem_malloc(info_len);
    uint8_t *dek = tr2_secret_new(gobj);
    if(!cell_info || !dek) {
        GBMEM_FREE(cell_info)
        tr2_secret_free(dek);
        return NULL;    // Error already logged
    }
    if(hmac_sha256(gobj, store_key->prk, TR2_SECRET_SIZE, expand, info_len + 1, dek) < 0) {
        gbmem_free(cell_info);
        tr2_secret_free(dek);
        return NULL;    // Error already logged
    }
    memcpy(cell_info, info, info_len);
    cell->info = cell_info;
    cell->dek = dek;
    cell->info_len = info_len;
    cell->hash = hash;
    cell->version = store_key->version;
    cell->used_at = ++keyring->tick;
    keyring->n_cells_used++;
    return cell;
}

/***************************************************************************
 *  AEAD seal: `out` gets plain_len bytes of ciphertext and the tag.
 *  Return 0 or TR2_CIPHER_FAILED (logged).
 ***************************************************************************/
PRIVATE int aead_seal(
    hgobj gobj,
    int suite,
    dek_cell_t *cell,
    const uint8_t *nonce,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *plain,
    size_t plain_len,
    uint8_t *out
)
{
#if defined(CONFIG_HAVE_OPENSSL)
    EVP_CIPHER_CTX *ctx = engine.seal[SUITE_INDEX(suite)];
    int len = 0;
    int final_len = 0;
    BOOL good = (EVP_EncryptInit_ex(ctx, NULL, NULL, cell->dek, nonce) == 1 &&
        EVP_EncryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1 &&
        EVP_EncryptUpdate(ctx, out, &len, plain, (int)plain_len) == 1 &&
        EVP_EncryptFinal_ex(ctx, out + len, &final_len) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, TR2_FRAME_TAG_SIZE, out + plain_len) == 1 &&
        (size_t)(len + final_len) == plain_len)? TRUE: FALSE;
    if(EVP_EncryptInit_ex(ctx, NULL, NULL, no_key, NULL) != 1) {
        good = FALSE;
    }
    tr2_secret_wipe_cipher_stack();
    if(!good) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot encrypt a record, the EVP cipher FAILED",
            "suite",        "%d", suite,
            NULL
        );
        return TR2_CIPHER_FAILED;
    }
    return 0;
#elif defined(CONFIG_HAVE_MBEDTLS)
    psa_algorithm_t alg = (suite == TR2_SUITE_CHACHA20_POLY1305)?
        PSA_ALG_CHACHA20_POLY1305: PSA_ALG_GCM;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key_id = 0;
    psa_set_key_type(
        &attr,
        (suite == TR2_SUITE_CHACHA20_POLY1305)? PSA_KEY_TYPE_CHACHA20: PSA_KEY_TYPE_AES
    );
    psa_set_key_bits(&attr, 256);
    psa_set_key_algorithm(&attr, alg);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    psa_status_t status = psa_import_key(&attr, cell->dek, 32, &key_id);
    size_t out_len = 0;
    if(status == PSA_SUCCESS) {
        status = psa_aead_encrypt(
            key_id, alg, nonce, NONCE_SIZE, aad, aad_len, plain, plain_len,
            out, plain_len + TR2_FRAME_TAG_SIZE, &out_len
        );
        psa_destroy_key(key_id);
    }
    tr2_secret_wipe_cipher_stack();
    if(status != PSA_SUCCESS || out_len != plain_len + TR2_FRAME_TAG_SIZE) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot encrypt a record, the PSA cipher FAILED",
            "suite",        "%d", suite,
            "status",       "%d", (int)status,
            NULL
        );
        return TR2_CIPHER_FAILED;
    }
    return 0;
#else
    return TR2_CIPHER_FAILED;
#endif
}

/***************************************************************************
 *  AEAD open: `cipher` is the ciphertext and its tag, `plain` gets
 *  cipher_len - TR2_FRAME_TAG_SIZE bytes.
 *  Return 0, TR2_CIPHER_BAD_TAG, or TR2_CIPHER_FAILED (logged).
 ***************************************************************************/
PRIVATE int aead_open(
    hgobj gobj,
    int suite,
    dek_cell_t *cell,
    const uint8_t *nonce,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *cipher,
    size_t cipher_len,
    uint8_t *plain
)
{
    size_t plain_len = cipher_len - TR2_FRAME_TAG_SIZE;

#if defined(CONFIG_HAVE_OPENSSL)
    EVP_CIPHER_CTX *ctx = engine.open[SUITE_INDEX(suite)];
    int len = 0;
    int final_len = 0;
    BOOL verified = FALSE;
    BOOL good = (EVP_DecryptInit_ex(ctx, NULL, NULL, cell->dek, nonce) == 1 &&
        EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1 &&
        EVP_DecryptUpdate(ctx, plain, &len, cipher, (int)plain_len) == 1 &&
        EVP_CIPHER_CTX_ctrl(
            ctx, EVP_CTRL_AEAD_SET_TAG, TR2_FRAME_TAG_SIZE, (void *)(cipher + plain_len)
        ) == 1)? TRUE: FALSE;
    if(good && EVP_DecryptFinal_ex(ctx, plain + len, &final_len) == 1) {
        verified = TRUE;
    }
    if(EVP_DecryptInit_ex(ctx, NULL, NULL, no_key, NULL) != 1) {
        good = FALSE;
    }
    tr2_secret_wipe_cipher_stack();
    if(!good) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot decrypt a record, the EVP cipher FAILED",
            "suite",        "%d", suite,
            NULL
        );
        return TR2_CIPHER_FAILED;
    }
    if(!verified) {
        tr2_wipe(plain, plain_len);
        return TR2_CIPHER_BAD_TAG;
    }
    return 0;
#elif defined(CONFIG_HAVE_MBEDTLS)
    psa_algorithm_t alg = (suite == TR2_SUITE_CHACHA20_POLY1305)?
        PSA_ALG_CHACHA20_POLY1305: PSA_ALG_GCM;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key_id = 0;
    psa_set_key_type(
        &attr,
        (suite == TR2_SUITE_CHACHA20_POLY1305)? PSA_KEY_TYPE_CHACHA20: PSA_KEY_TYPE_AES
    );
    psa_set_key_bits(&attr, 256);
    psa_set_key_algorithm(&attr, alg);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DECRYPT);
    psa_status_t status = psa_import_key(&attr, cell->dek, 32, &key_id);
    size_t out_len = 0;
    if(status == PSA_SUCCESS) {
        status = psa_aead_decrypt(
            key_id, alg, nonce, NONCE_SIZE, aad, aad_len, cipher, cipher_len,
            plain, plain_len, &out_len
        );
        psa_destroy_key(key_id);
    }
    tr2_secret_wipe_cipher_stack();
    if(status == PSA_ERROR_INVALID_SIGNATURE) {
        return TR2_CIPHER_BAD_TAG;
    }
    if(status != PSA_SUCCESS || out_len != plain_len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot decrypt a record, the PSA cipher FAILED",
            "suite",        "%d", suite,
            "status",       "%d", (int)status,
            NULL
        );
        return TR2_CIPHER_FAILED;
    }
    return 0;
#else
    return TR2_CIPHER_FAILED;
#endif
}
