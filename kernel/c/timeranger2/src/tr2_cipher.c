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
 *          data are the same bytes as the HKDF info and the offset of the
 *          frame: a frame moved to another key, file or offset does not
 *          verify.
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
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <yuneta_config.h>

#if defined(CONFIG_HAVE_OPENSSL)
    #include <openssl/evp.h>
    #include <openssl/hmac.h>
    #include <openssl/rand.h>
#elif defined(CONFIG_HAVE_MBEDTLS)
    #include <psa/crypto.h>
#endif

#include <gbmem.h>
#include <glogger.h>
#include <helpers.h>

#include "timeranger2.h"
#include "tr2_cipher.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define NONCE_SIZE          12
#define DEK_CACHE_SIZE      64      /* data keys kept, one per open file in use */
#define NONCE_POOL_SIZE     (NONCE_SIZE * 128)
#define INFO_MAX            (4 + 3*(NAME_MAX + 1))
#define AAD_MAX             (INFO_MAX + 8)

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    uint16_t version;
    uint8_t prk[32];        // HKDF-Extract of the store key: the key itself is not kept
} store_key_t;

typedef struct {
    BOOL used;
    uint32_t hash;
    uint16_t version;
    size_t info_len;
    uint8_t *info;          // gbmem
    uint8_t dek[32];
#if defined(CONFIG_HAVE_OPENSSL)
    /*
     *  The cipher with the data key already set, one for each direction
     *  and made at its first use: a record then sets only its nonce
     */
    EVP_CIPHER_CTX *seal_ctx;
    int seal_suite;
    EVP_CIPHER_CTX *open_ctx;
    int open_suite;
#endif
} dek_cell_t;

struct tr2_keyring_s {
    int current;            // key version of the new records
    int suite;              // suite of the new records
    int n_keys;
    store_key_t *keys;      // gbmem
    dek_cell_t cache[DEK_CACHE_SIZE];
    uint8_t nonce_pool[NONCE_POOL_SIZE];
    size_t nonce_pool_left;
#if defined(CONFIG_HAVE_OPENSSL)
    EVP_CIPHER *aes;
    EVP_CIPHER *chacha;
#endif
};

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
 *  plain_len + TR2_FRAME_OVERHEAD bytes.
 *  Return 0, or TR2_CIPHER_NO_KEY / TR2_CIPHER_FAILED (logged).
 */
PRIVATE int tr2_cipher_seal(
    hgobj gobj,
    tr2_keyring_t *keyring,
    const char *topic_name,
    const char *key,
    const char *file_id,
    uint64_t offset,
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
    const uint8_t *frame,
    size_t frame_len,
    char *plain
);

PRIVATE void wipe_json_keys(json_t *jn_keys);
PRIVATE json_t *load_keys_file(hgobj gobj, const char *path);
PRIVATE int save_keys_file(hgobj gobj, const char *path, json_t *jn_keys, BOOL new_file);
PRIVATE json_t *keys_file_summary(hgobj gobj, json_t *jn_keys);
PRIVATE void wipe(void *p, size_t len);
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
    const char *topic_name,
    const char *key,
    const char *file_id
);
PRIVATE dek_cell_t *get_dek(
    hgobj gobj,
    tr2_keyring_t *keyring,
    store_key_t *store_key,
    const uint8_t *info,
    size_t info_len
);
PRIVATE int aead_seal(
    hgobj gobj,
    tr2_keyring_t *keyring,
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
    tr2_keyring_t *keyring,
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
PRIVATE const tr2_cipher_ops_t cipher_ops = {
    .destroy = tr2_keyring_destroy,
    .current = tr2_keyring_current,
    .versions = tr2_keyring_versions,
    .seal = tr2_cipher_seal,
    .open = tr2_cipher_open,
};




                    /***************************
                     *      Public
                     ***************************/




/***************************************************************************
 *  Zero the text of the keys of a keyring json before it is freed
 ***************************************************************************/
PRIVATE void wipe_json_keys(json_t *jn_keys)
{
    const char *name;
    json_t *jn_key;
    json_object_foreach(json_object_get(jn_keys, "keys"), name, jn_key) {
        if(json_is_string(jn_key)) {
            volatile char *v = (volatile char *)json_string_value(jn_key);
            size_t len = json_string_length(jn_key);
            while(len--) {
                *v++ = 0;
            }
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
    return tranger2_install_keyring(tranger, keyring, encrypt, &cipher_ops);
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

    json_t *jn_keys = load_keys_file(gobj, path);
    if(!jn_keys) {
        return -1;  // Error already logged
    }
    return tranger2_set_keys(tranger, jn_keys);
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
    wipe(raw, sizeof(raw));
    return 0;
}

/***************************************************************************
 *  Load a file of keys, with the checks of its owner and its mode.
 *  Return is yours (wipe_json_keys() before its decref), or NULL (logged).
 ***************************************************************************/
PRIVATE json_t *load_keys_file(hgobj gobj, const char *path)
{
    struct stat st;
    if(empty_string(path) || stat(path, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the file of keys of the store",
            "path",         "%s", path? path: "",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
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
        return NULL;
    }

    json_error_t error = {0};
    json_t *jn_keys = json_load_file(path, 0, &error);
    if(!json_is_object(jn_keys)) {
        /*
         *  The text of the parse error is not logged: it can quote a key
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "The file of keys of the store is not json",
            "path",         "%s", path,
            "line",         "%d", error.line,
            NULL
        );
        JSON_DECREF(jn_keys)
        return NULL;
    }
    return jn_keys;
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
    char tmp_path[PATH_MAX];
    int ln = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", path, (int)getpid());
    if(ln < 0 || (size_t)ln >= sizeof(tmp_path)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Path of the file of keys too long",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }

    char *text = json_dumps(jn_keys, JSON_INDENT(4));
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
    } else if(write(fd, text, text_len) != (ssize_t)text_len) {
        failed = "write";
    } else if(fsync(fd) < 0) {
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
    wipe(text, text_len);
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
        /*
         *  The name reaches the disk too
         */
        char dir_path[PATH_MAX];
        snprintf(dir_path, sizeof(dir_path), "%s", path);
        char *slash = strrchr(dir_path, '/');
        if(slash && slash != dir_path) {
            *slash = 0;
        } else if(slash) {
            dir_path[1] = 0;
        } else {
            snprintf(dir_path, sizeof(dir_path), ".");
        }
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
        }
        if(dir_fd >= 0) {
            close(dir_fd);
        }
    }
    return ret;
}

/***************************************************************************
 *  What a file of keys holds, never the keys: {"current", "versions",
 *  "encrypt", "suite"}. NULL (logged) when its keys are not a keyring.
 *  `jn_keys` is NOT owned.
 ***************************************************************************/
PRIVATE json_t *keys_file_summary(hgobj gobj, json_t *jn_keys)
{
    tr2_keyring_t *keyring = tr2_keyring_create(gobj, jn_keys);
    if(!keyring) {
        return NULL;    // Error already logged
    }
    const char *suite = json_string_value(json_object_get(jn_keys, "suite"));
    json_t *jn_info = json_pack("{s:i, s:o, s:b, s:s}",
        "current", tr2_keyring_current(keyring),
        "versions", tr2_keyring_versions(keyring),
        "encrypt", json_is_false(json_object_get(jn_keys, "encrypt"))? 0: 1,
        "suite", empty_string(suite)? "aes-256-gcm": suite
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
    if(tranger2_generate_key(gobj, hex, sizeof(hex)) < 0) {
        return NULL;    // Error already logged
    }
    json_t *jn_keys = json_pack("{s:i, s:{s:s}}", "current", 1, "keys", "1", hex);
    wipe(hex, sizeof(hex));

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

    /*
     *  The file is a good keyring before anything is added to it
     */
    json_t *jn_before = keys_file_summary(gobj, jn_keys);
    if(!jn_before) {
        wipe_json_keys(jn_keys);
        JSON_DECREF(jn_keys)
        return NULL;    // Error already logged
    }
    int highest = 0;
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
        json_object_set_new(json_object_get(jn_keys, "keys"), name, json_string(hex));
        json_object_set_new(jn_keys, "current", json_integer(highest + 1));
        wipe(hex, sizeof(hex));
        if(save_keys_file(gobj, path, jn_keys, FALSE) == 0) {
            jn_info = keys_file_summary(gobj, jn_keys);
        }   // else Error already logged
    }   // else Error already logged

    wipe_json_keys(jn_keys);
    JSON_DECREF(jn_keys)
    return jn_info;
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
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad keyring: unknown 'suite' (aes-256-gcm, chacha20-poly1305)",
                "suite",        "%s", suite_name,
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

    tr2_keyring_t *keyring = gbmem_malloc(sizeof(tr2_keyring_t));
    if(!keyring) {
        return NULL;    // Error already logged
    }
    memset(keyring, 0, sizeof(tr2_keyring_t));
    keyring->suite = suite;
    keyring->keys = gbmem_malloc(sizeof(store_key_t) * json_object_size(jn_dict));
    if(!keyring->keys) {
        tr2_keyring_destroy(keyring);
        return NULL;    // Error already logged
    }

    const uint8_t zero_salt[32] = {0};
    int highest = 0;
    const char *name;
    json_t *jn_key;
    json_object_foreach(jn_dict, name, jn_key) {
        char *end = NULL;
        long version = strtol(name, &end, 10);
        const char *hex = json_string_value(jn_key);
        uint8_t raw[TR2_STORE_KEY_SIZE];
        BOOL good = TRUE;

        if(!end || *end != 0 || empty_string(name) || version < 1 || version > 65535) {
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
             *  The name is said, never the value
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Bad keyring: a key is {\"<version 1..65535>\": \"<64 hex digits>\"}",
                "version",      "%s", name,
                NULL
            );
            wipe(raw, sizeof(raw));
            tr2_keyring_destroy(keyring);
            return NULL;
        }

        store_key_t *store_key = &keyring->keys[keyring->n_keys];
        store_key->version = (uint16_t)version;
        int ret = hmac_sha256(gobj, zero_salt, sizeof(zero_salt), raw, sizeof(raw), store_key->prk);
        wipe(raw, sizeof(raw));
        if(ret < 0) {
            tr2_keyring_destroy(keyring);
            return NULL;    // Error already logged
        }
        keyring->n_keys++;
        if(version > highest) {
            highest = (int)version;
        }
    }

    json_t *jn_current = json_object_get(jn_keys, "current");
    if(jn_current) {
        keyring->current = (int)json_integer_value(jn_current);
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

#if defined(CONFIG_HAVE_OPENSSL)
    keyring->aes = EVP_CIPHER_fetch(NULL, "AES-256-GCM", NULL);
    keyring->chacha = EVP_CIPHER_fetch(NULL, "ChaCha20-Poly1305", NULL);
    if(!keyring->aes || !keyring->chacha) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "OpenSSL gives no AES-256-GCM or no ChaCha20-Poly1305",
            NULL
        );
        tr2_keyring_destroy(keyring);
        return NULL;
    }
#endif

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
#if defined(CONFIG_HAVE_OPENSSL)
    for(int i = 0; i < DEK_CACHE_SIZE; i++) {
        if(keyring->cache[i].seal_ctx) {
            EVP_CIPHER_CTX_free(keyring->cache[i].seal_ctx);
        }
        if(keyring->cache[i].open_ctx) {
            EVP_CIPHER_CTX_free(keyring->cache[i].open_ctx);
        }
    }
    if(keyring->aes) {
        EVP_CIPHER_free(keyring->aes);
    }
    if(keyring->chacha) {
        EVP_CIPHER_free(keyring->chacha);
    }
#endif
    for(int i = 0; i < DEK_CACHE_SIZE; i++) {
        if(keyring->cache[i].info) {
            gbmem_free(keyring->cache[i].info);
        }
    }
    if(keyring->keys) {
        wipe(keyring->keys, sizeof(store_key_t) * keyring->n_keys);
        gbmem_free(keyring->keys);
    }
    wipe(keyring, sizeof(tr2_keyring_t));
    gbmem_free(keyring);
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
    const char *plain,
    size_t plain_len,
    uint8_t *frame
)
{
    store_key_t *store_key = keyring? find_store_key(keyring, keyring->current): NULL;
    if(!store_key) {
        return TR2_CIPHER_NO_KEY;
    }
    if(plain_len > INT_MAX - TR2_FRAME_OVERHEAD) {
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
    size_t info_len = build_info(aad, topic_name, key, file_id);
    dek_cell_t *cell = get_dek(gobj, keyring, store_key, aad, info_len);
    if(!cell) {
        return TR2_CIPHER_FAILED;   // Error already logged
    }
    uint64_t be_offset = htonll(offset);
    memcpy(aad + info_len, &be_offset, 8);

    if(keyring->nonce_pool_left < NONCE_SIZE) {
        if(random_bytes(gobj, keyring->nonce_pool, NONCE_POOL_SIZE) < 0) {
            return TR2_CIPHER_FAILED;   // Error already logged
        }
        keyring->nonce_pool_left = NONCE_POOL_SIZE;
    }
    keyring->nonce_pool_left -= NONCE_SIZE;

    frame[0] = TR2_FRAME_VERSION;
    frame[1] = (uint8_t)keyring->suite;
    frame[2] = (uint8_t)(store_key->version >> 8);
    frame[3] = (uint8_t)(store_key->version & 0xFF);
    memcpy(frame + 4, keyring->nonce_pool + keyring->nonce_pool_left, NONCE_SIZE);
    /*
     *  A nonce is used once: it does not stay in the pool
     */
    memset(keyring->nonce_pool + keyring->nonce_pool_left, 0, NONCE_SIZE);

    return aead_seal(
        gobj,
        keyring,
        keyring->suite,
        cell,
        frame + 4,
        aad,
        info_len + 8,
        (const uint8_t *)plain,
        plain_len,
        frame + TR2_FRAME_HEADER_SIZE
    );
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

    uint8_t aad[AAD_MAX];
    size_t info_len = build_info(aad, topic_name, key, file_id);
    dek_cell_t *cell = get_dek(gobj, keyring, store_key, aad, info_len);
    if(!cell) {
        return TR2_CIPHER_FAILED;   // Error already logged
    }
    uint64_t be_offset = htonll(offset);
    memcpy(aad + info_len, &be_offset, 8);

    size_t plain_len = frame_len - TR2_FRAME_OVERHEAD;
    uint8_t *scratch = NULL;
    if(!plain) {
        scratch = gbmem_malloc(plain_len + 1);
        if(!scratch) {
            return TR2_CIPHER_FAILED;   // Error already logged
        }
    }

    int ret = aead_open(
        gobj,
        keyring,
        frame[1],
        cell,
        frame + 4,
        aad,
        info_len + 8,
        frame + TR2_FRAME_HEADER_SIZE,
        frame_len - TR2_FRAME_HEADER_SIZE,
        plain? (uint8_t *)plain: scratch
    );
    if(scratch) {
        wipe(scratch, plain_len);
        gbmem_free(scratch);
    }
    if(ret < 0) {
        return ret;
    }
    return (int)plain_len;
}




                    /***************************
                     *      Local
                     ***************************/




/***************************************************************************
 *  Zero memory that held a key (a plain memset before a free can be
 *  removed by the compiler)
 ***************************************************************************/
PRIVATE void wipe(void *p, size_t len)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while(len--) {
        *v++ = 0;
    }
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
    const char *topic_name,
    const char *key,
    const char *file_id
)
{
    const char *parts[3] = {topic_name, key, file_id};
    size_t len = 0;
    memcpy(info, "tr2", 4);
    len = 4;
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
 *  The data key of a file: HKDF-Expand of the store key with the info of
 *  the file, kept in a small cache (an append and a read stay on the same
 *  few files). Return NULL when the library fails (logged).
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

    dek_cell_t *cell = &keyring->cache[hash % DEK_CACHE_SIZE];
    if(cell->used && cell->hash == hash && cell->version == store_key->version &&
            cell->info_len == info_len && memcmp(cell->info, info, info_len) == 0) {
        return cell;
    }

    /*
     *  HKDF-Expand, one block: T(1) = HMAC(PRK, info | 0x01)
     */
    uint8_t expand[INFO_MAX + 1];
    memcpy(expand, info, info_len);
    expand[info_len] = 1;

    uint8_t *cell_info = gbmem_malloc(info_len);
    if(!cell_info) {
        return NULL;    // Error already logged
    }
    cell->used = FALSE;
    if(cell->info) {
        gbmem_free(cell->info);
        cell->info = NULL;
    }
#if defined(CONFIG_HAVE_OPENSSL)
    if(cell->seal_ctx) {
        EVP_CIPHER_CTX_free(cell->seal_ctx);
        cell->seal_ctx = NULL;
    }
    if(cell->open_ctx) {
        EVP_CIPHER_CTX_free(cell->open_ctx);
        cell->open_ctx = NULL;
    }
#endif
    if(hmac_sha256(gobj, store_key->prk, sizeof(store_key->prk), expand, info_len + 1, cell->dek) < 0) {
        gbmem_free(cell_info);
        return NULL;    // Error already logged
    }
    memcpy(cell_info, info, info_len);
    cell->info = cell_info;
    cell->info_len = info_len;
    cell->hash = hash;
    cell->version = store_key->version;
    cell->used = TRUE;
    return cell;
}

/***************************************************************************
 *  AEAD seal: `out` gets plain_len bytes of ciphertext and the tag.
 *  Return 0 or TR2_CIPHER_FAILED (logged).
 ***************************************************************************/
PRIVATE int aead_seal(
    hgobj gobj,
    tr2_keyring_t *keyring,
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
    EVP_CIPHER *cipher = (suite == TR2_SUITE_CHACHA20_POLY1305)? keyring->chacha: keyring->aes;
    int len = 0;
    int final_len = 0;
    BOOL ready = TRUE;
    if(cell->seal_ctx && cell->seal_suite != suite) {
        EVP_CIPHER_CTX_free(cell->seal_ctx);
        cell->seal_ctx = NULL;
    }
    if(!cell->seal_ctx) {
        cell->seal_ctx = EVP_CIPHER_CTX_new();
        cell->seal_suite = suite;
        if(!cell->seal_ctx ||
                EVP_EncryptInit_ex(cell->seal_ctx, cipher, NULL, cell->dek, NULL) != 1) {
            ready = FALSE;
        }
    }
    EVP_CIPHER_CTX *ctx = cell->seal_ctx;
    if(!ready ||
            EVP_EncryptInit_ex(ctx, NULL, NULL, NULL, nonce) != 1 ||
            EVP_EncryptUpdate(ctx, NULL, &len, aad, (int)aad_len) != 1 ||
            EVP_EncryptUpdate(ctx, out, &len, plain, (int)plain_len) != 1 ||
            EVP_EncryptFinal_ex(ctx, out + len, &final_len) != 1 ||
            EVP_CIPHER_CTX_ctrl(
                ctx, EVP_CTRL_AEAD_GET_TAG, TR2_FRAME_TAG_SIZE, out + plain_len
            ) != 1 ||
            (size_t)(len + final_len) != plain_len) {
        if(cell->seal_ctx) {
            EVP_CIPHER_CTX_free(cell->seal_ctx);
            cell->seal_ctx = NULL;
        }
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
    tr2_keyring_t *keyring,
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
    EVP_CIPHER *evp_cipher = (suite == TR2_SUITE_CHACHA20_POLY1305)? keyring->chacha: keyring->aes;
    int len = 0;
    int final_len = 0;
    BOOL ready = TRUE;
    if(cell->open_ctx && cell->open_suite != suite) {
        EVP_CIPHER_CTX_free(cell->open_ctx);
        cell->open_ctx = NULL;
    }
    if(!cell->open_ctx) {
        cell->open_ctx = EVP_CIPHER_CTX_new();
        cell->open_suite = suite;
        if(!cell->open_ctx ||
                EVP_DecryptInit_ex(cell->open_ctx, evp_cipher, NULL, cell->dek, NULL) != 1) {
            ready = FALSE;
        }
    }
    EVP_CIPHER_CTX *ctx = cell->open_ctx;
    if(!ready ||
            EVP_DecryptInit_ex(ctx, NULL, NULL, NULL, nonce) != 1 ||
            EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len) != 1 ||
            EVP_DecryptUpdate(ctx, plain, &len, cipher, (int)plain_len) != 1 ||
            EVP_CIPHER_CTX_ctrl(
                ctx, EVP_CTRL_AEAD_SET_TAG, TR2_FRAME_TAG_SIZE,
                (void *)(cipher + plain_len)
            ) != 1) {
        if(cell->open_ctx) {
            EVP_CIPHER_CTX_free(cell->open_ctx);
            cell->open_ctx = NULL;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot decrypt a record, the EVP cipher FAILED",
            "suite",        "%d", suite,
            NULL
        );
        return TR2_CIPHER_FAILED;
    }
    if(EVP_DecryptFinal_ex(ctx, plain + len, &final_len) != 1) {
        wipe(plain, plain_len);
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
