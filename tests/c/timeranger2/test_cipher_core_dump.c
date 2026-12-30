/****************************************************************************
 *          test_cipher_core_dump.c
 *
 *  Encryption at rest: the core dump of a process carries no key. A core
 *  is copied to another machine to look at a crash, and a key there opens
 *  the store.
 *
 *  The test reads its own memory as the kernel does to write a core: every
 *  mapping of /proc/self/smaps with no "dd" (do not dump) in its VmFlags,
 *  through /proc/self/mem. Memory that was freed is there too. It looks for
 *  pieces of 16 bytes of
 *
 *      - the key of the store: its 32 bytes, and its text of 64 hex digits
 *      - the key that is made of it at the load (HKDF-Extract)
 *      - the data key of the file of records
 *      - the private key of the wraps of a node: its text, and the bytes
 *        of its half of ML-KEM
 *
 *      1. the search finds a key that is in the heap, and in a block that
 *         was freed (else the test would prove nothing)
 *      2. a store with a file of keys, after its open, after its appends
 *         and after its reads
 *      3. the same with the keys of a group, and with ChaCha20-Poly1305
 *      4. after the commands of the files of keys: create, info, rotate,
 *         wrap and unwrap
 *      5. after a reload of the keys, and after the close
 *
 *  All of it twice: with gbmem, and in a child process with the allocators
 *  of libc. A gbmem that tracks its blocks (CONFIG_DEBUG_TRACK_MEMORY, off
 *  in the packages) zeroes a block that is freed, and would hide a key left
 *  in one.
 *
 *  And all of that once for each processor of processors[]: OpenSSL has
 *  other code for each one, and what it leaves behind is not the same. 7.36.0
 *  left the data key of ChaCha20-Poly1305 on the stack in a processor with
 *  no AVX-512, and half of a new key in the heap in one with no AES. The
 *  machine that ran the suite has both. OPENSSL_ia32cap hides instructions
 *  of an x86_64 from OpenSSL, which reads it before main(): each processor is
 *  a process of its own.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <yuneta_config.h>
#if defined(CONFIG_HAVE_OPENSSL)
    #include <openssl/evp.h>
    #include <openssl/hmac.h>
    #include <openssl/err.h>
#endif

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_cipher_core_dump"
#define DATABASE    "tr_cipher_core_dump"
#define TOPIC_NAME  "topic_core"
#define DAY1        946684800   // 2000-01-01
#define FILE_ID     "2000-01-01"
#define PIECE       16          // bytes of a key that must not be found
#define MAX_PIECES  32
#define BLOCK       (1024*1024)
#define WRAP_PRIVATE_SIZE 2432

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  All that the test itself knows of a key, in pages that are not dumped:
 *  the search does not find the copies of the test
 */
typedef struct {
    char file[16*1024];         // a file of keys, as it was read
    uint8_t raw[32];
    uint8_t prk[32];
    uint8_t dek[32];
    uint8_t info[256];          // what `dek` was derived with
    size_t info_len;
    uint8_t priv[4096];
    struct {
        const char *name;
        uint8_t bytes[PIECE];
    } pieces[MAX_PIECES];
    int n_pieces;
    uint8_t block[BLOCK + PIECE];
} hidden_t;

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE const struct {
    const char *name;
    const char *ia32cap;    // OPENSSL_ia32cap, NULL: not set
} processors[] = {
    {"this processor", NULL},
#if defined(CONFIG_HAVE_OPENSSL) && defined(__x86_64__)
    {"no AVX-512", ":~0xC0030000"},
    {"no AVX-512 and no AVX2", ":~0xC0030020"},
    {"no AES and no SSSE3", "~0x200020000000000"},
    {"no instructions of its own", ""},
#endif
};

PRIVATE yev_loop_h yev_loop;
PRIVATE hidden_t *hidden;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE char path_keys[PATH_MAX];
PRIVATE char path_groups[PATH_MAX];
PRIVATE int records_read;

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int on_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    if(record) {
        records_read++;
        JSON_DECREF(record)
    }
    return 0;
}

/***************************************************************************
 *  The bytes of a key to look for, in pieces: one of its middle too, a
 *  block that was freed loses its first bytes
 ***************************************************************************/
PRIVATE int look_for(const char *name, const uint8_t *key, size_t len)
{
    size_t offsets[3] = {0, len/2 - PIECE/2, len - PIECE};
    if(hidden->n_pieces + 3 > MAX_PIECES) {
        printf("%sERROR --> %sno room to look for: %s\n", On_Red BWhite, Color_Off, name);
        return -1;
    }
    for(int i = 0; i < 3; i++) {
        hidden->pieces[hidden->n_pieces].name = name;
        memcpy(hidden->pieces[hidden->n_pieces].bytes, key + offsets[i], PIECE);
        hidden->n_pieces++;
    }
    return 0;
}

/***************************************************************************
 *  How many pieces of the keys are in the memory that a core dump gets.
 *  `found` says which ones, by their names
 ***************************************************************************/
PRIVATE int search_core(char *found, size_t found_size)
{
    BOOL seen[MAX_PIECES] = {0};
    int count = 0;
    found[0] = 0;

    FILE *smaps = fopen("/proc/self/smaps", "r");
    int mem = open("/proc/self/mem", O_RDONLY|O_CLOEXEC);
    if(!smaps || mem < 0) {
        printf("%sERROR --> %s cannot read /proc/self\n", On_Red BWhite, Color_Off);
        if(smaps) {
            fclose(smaps);
        }
        if(mem >= 0) {
            close(mem);
        }
        return -1;
    }

    char line[1024];
    unsigned long start = 0;
    unsigned long end = 0;
    BOOL readable = FALSE;
    char mapping[64] = {0};
    while(fgets(line, sizeof(line), smaps)) {
        unsigned long from;
        unsigned long to;
        char perms[8];
        if(sscanf(line, "%lx-%lx %7s", &from, &to, perms) == 3) {
            start = from;
            end = to;
            readable = (perms[0] == 'r' && !strstr(line, "[v"))? TRUE: FALSE;
            const char *tail = strpbrk(line, "/[");
            snprintf(mapping, sizeof(mapping), "%.*s",
                tail? (int)strcspn(tail, "\n"): 9, tail? tail: "anonymous");
            continue;
        }
        if(strncmp(line, "VmFlags:", 8) != 0 || !readable || strstr(line, " dd")) {
            continue;
        }
        for(unsigned long at = start; at < end; at += BLOCK) {
            size_t want = MIN(end - at, BLOCK + PIECE - 1);
            ssize_t ln = pread(mem, hidden->block, want, (off_t)at);
            if(ln < PIECE) {
                continue;
            }
            for(int i = 0; i < hidden->n_pieces; i++) {
                if(!seen[i] && memmem(hidden->block, (size_t)ln, hidden->pieces[i].bytes, PIECE)) {
                    seen[i] = TRUE;
                    count++;
                    size_t used = strlen(found);
                    snprintf(found + used, found_size - used, "%s%s in %s",
                        used? ", ": "", hidden->pieces[i].name, mapping);
                }
            }
        }
    }
    fclose(smaps);
    close(mem);
    return count;
}

PRIVATE int expect_no_key(const char *when)
{
    char found[1024];
    int count = search_core(found, sizeof(found));
    if(count != 0) {
        printf("%sERROR --> %s%s: %d pieces of the keys are in the core dump: %s\n",
            On_Red BWhite, Color_Off, when, count, found);
        return -1;
    }
    return 0;
}

PRIVATE int expect_true(const char *what, BOOL is_true)
{
    if(!is_true) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A command of the files of keys answered: its info is not used here
 ***************************************************************************/
PRIVATE int expect_info(json_t *jn_info)
{
    int result = expect_true("a command of the files of keys failed", jn_info != NULL);
    JSON_DECREF(jn_info)
    return result;
}

/***************************************************************************
 *  Read a file into the hidden pages, with no stdio
 ***************************************************************************/
PRIVATE int read_hidden(const char *path)
{
    memset(hidden->file, 0, sizeof(hidden->file));
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return expect_true("cannot open the file of keys", FALSE);
    }
    ssize_t ln = read(fd, hidden->file, sizeof(hidden->file) - 1);
    close(fd);
    return expect_true("the file of keys is empty", ln > 0);
}

/***************************************************************************
 *  Learn the keys of version `version` of a file of keys: what must not be
 *  in the core dump from now on. With `label` the data key of the file of
 *  records too.
 ***************************************************************************/
PRIVATE int learn_store_key(const char *path, const char *version, const char *label, size_t label_len)
{
    int result = 0;
    char name[16];
    if(read_hidden(path) < 0) {
        return -1;
    }
    snprintf(name, sizeof(name), "\"%s\": \"", version);
    char *hex = strstr(hidden->file, name);
    if(!hex) {
        return expect_true("the file of keys has not that version", FALSE);
    }
    hex += strlen(name);
    result += look_for("text of the key", (const uint8_t *)hex, 64);
    for(int i = 0; i < 32; i++) {
        int hi = (hex[2*i] <= '9')? hex[2*i] - '0': hex[2*i] - 'a' + 10;
        int lo = (hex[2*i + 1] <= '9')? hex[2*i + 1] - '0': hex[2*i + 1] - 'a' + 10;
        hidden->raw[i] = (uint8_t)((hi << 4) | lo);
    }
    result += look_for("key", hidden->raw, 32);

#if defined(CONFIG_HAVE_OPENSSL)
    const uint8_t zero_salt[32] = {0};
    unsigned int out_len = 0;
    HMAC(EVP_sha256(), zero_salt, 32, hidden->raw, 32, hidden->prk, &out_len);
    result += look_for("extracted key", hidden->prk, 32);

    /*
     *  The info of the file: its label, the topic, the key and the file
     */
    uint8_t *info = hidden->info;
    size_t len = 0;
    memcpy(info, label, label_len);
    len += label_len;
    len += (size_t)snprintf((char *)info + len, 64, "%s", TOPIC_NAME) + 1;
    len += (size_t)snprintf((char *)info + len, 64, "%s", "A") + 1;
    len += (size_t)snprintf((char *)info + len, 64, "%s", FILE_ID);
    hidden->info_len = len;
    info[len++] = 1;
    HMAC(EVP_sha256(), hidden->prk, 32, info, len, hidden->dek, &out_len);
    result += look_for("data key", hidden->dek, 32);
#endif
    return result;
}

/***************************************************************************
 *  The control of the search of the data key: the one that this test
 *  derived opens the first record of the file, so it is the one that the
 *  store used. With another one, a search that finds nothing says nothing.
 ***************************************************************************/
PRIVATE int expect_the_data_key(const char *path_json, BOOL of_group)
{
#if defined(CONFIG_HAVE_OPENSSL)
    char path_md2[PATH_MAX];
    uint64_t row[4] = {0};      // __t__, __tm__, __offset__, __size__, big endian
    build_path(path_md2, sizeof(path_md2), path_database, TOPIC_NAME, "keys", "A", FILE_ID ".md2", NULL);
    int fd_md2 = open(path_md2, O_RDONLY|O_CLOEXEC);
    int fd_json = open(path_json, O_RDONLY|O_CLOEXEC);
    uint8_t frame[1024] = {0};
    size_t size = 0;
    if(fd_md2 >= 0 && fd_json >= 0 && read(fd_md2, row, sizeof(row)) == (ssize_t)sizeof(row)) {
        size = (size_t)ntohll(row[3]);
        if(size > sizeof(frame) || pread(fd_json, frame, size, (off_t)ntohll(row[2])) != (ssize_t)size) {
            size = 0;
        }
    }
    if(fd_md2 >= 0) {
        close(fd_md2);
    }
    if(fd_json >= 0) {
        close(fd_json);
    }
    size_t header_size = of_group? 24: 16;
    if(size <= header_size + 16) {
        return expect_true("the first record of the file cannot be read", FALSE);
    }

    /*
     *  The associated data: the info, the place of the frame and its two
     *  times, and the first 12 bytes of a frame of a group
     */
    uint8_t aad[sizeof(hidden->info) + 24 + 12];
    size_t aad_len = hidden->info_len;
    memcpy(aad, hidden->info, aad_len);
    uint64_t place[3] = {row[2], htonll(DAY1), htonll(DAY1)};
    memcpy(aad + aad_len, place, sizeof(place));
    aad_len += sizeof(place);
    if(of_group) {
        memcpy(aad + aad_len, frame, 12);
        aad_len += 12;
    }

    uint8_t plain[sizeof(frame) + 1] = {0};
    int len = 0;
    int plain_len = (int)(size - header_size - 16);
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    BOOL opened = (ctx &&
        EVP_DecryptInit_ex(ctx, frame[1] == 2? EVP_chacha20_poly1305(): EVP_aes_256_gcm(),
            NULL, hidden->dek, frame + header_size - 12) == 1 &&
        EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1 &&
        EVP_DecryptUpdate(ctx, plain, &len, frame + header_size, plain_len) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, 16, frame + header_size + plain_len) == 1 &&
        EVP_DecryptFinal_ex(ctx, plain + plain_len, &len) == 1)? TRUE: FALSE;
    EVP_CIPHER_CTX_free(ctx);
    ERR_clear_error();
    return expect_true("the data key looked for is not the one of the file",
        opened && strstr((char *)plain, "\"tm\"") != NULL);
#else
    return 0;
#endif
}

/***************************************************************************
 *  Set the suite of a file of keys, with no copy of its text in the heap
 ***************************************************************************/
PRIVATE int set_suite(const char *path, const char *suite)
{
    if(read_hidden(path) < 0) {
        return -1;
    }
    int fd = open(path, O_WRONLY|O_TRUNC|O_CLOEXEC);
    if(fd < 0) {
        return expect_true("cannot write the file of keys", FALSE);
    }
    char head[64];
    int head_len = snprintf(head, sizeof(head), "{\"suite\": \"%s\",", suite);
    size_t rest = strlen(hidden->file) - 1;     // its first character is the {
    BOOL written = (write(fd, head, (size_t)head_len) == head_len &&
        write(fd, hidden->file + 1, rest) == (ssize_t)rest)? TRUE: FALSE;
    close(fd);
    return expect_true("cannot write the suite", written);
}

PRIVATE json_t *startup(void)
{
    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", 0,
        "filename_mask", "%Y-%m-%d",
        "xpermission", 02770,
        "rpermission", 0660
    );
    return tranger2_startup(0, jn_tranger, yev_loop);
}

PRIVATE int append_records(json_t *tranger, int n)
{
    int result = 0;
    for(int v = 0; v < n; v++) {
        md2_record_ex_t md = {0};
        json_t *jn_record = json_pack("{s:s, s:I, s:i}",
            "id", "A", "tm", (json_int_t)(DAY1 + v), "v", v);
        result += expect_true("append",
            tranger2_append_record(tranger, TOPIC_NAME, DAY1 + v, 0, &md, jn_record) == 0);
    }
    return result;
}

PRIVATE int read_records(json_t *tranger, int n)
{
    records_read = 0;
    json_t *list = tranger2_open_list(
        tranger,
        TOPIC_NAME,
        json_pack("{s:b, s:s, s:I}", "backward", 0, "id", "A",
            "load_record_callback", (json_int_t)(size_t)on_record),
        json_pack("{}"),
        "",
        FALSE,
        ""
    );
    int result = expect_true("open the list", list != NULL);
    tranger2_close_list(tranger, list);
    if(records_read != n) {
        printf("%sERROR --> %s%d records read, expected %d\n", On_Red BWhite, Color_Off, records_read, n);
        result += -1;
    }
    return result;
}

/***************************************************************
 *              Tests
 ***************************************************************/

/***************************************************************************
 *  1. The search finds what is in the heap
 ***************************************************************************/
PRIVATE int test_search(void)
{
    int result = 0;
    char found[1024];

    if(tranger2_generate_key(0, hidden->file, sizeof(hidden->file)) < 0) {
        return -1;
    }
    result += look_for("control", (const uint8_t *)hidden->file, 64);
    result += expect_true("a key that is nowhere is not found", search_core(found, sizeof(found)) == 0);

    char *copy = gbmem_malloc(200);
    memcpy(copy + 100, hidden->file, 64);
    result += expect_true("a key in the heap is found", search_core(found, sizeof(found)) == 3);
    gbmem_free(copy);

    /*
     *  A block that libc freed: the search sees what a free leaves
     */
    char *volatile freed = malloc(200);
    for(int i = 0; i < 64; i++) {
        ((volatile char *)freed)[100 + i] = hidden->file[i];
    }
    free(freed);
    result += expect_true("a key in a freed block is found", search_core(found, sizeof(found)) == 3);
    freed = malloc(200);
    for(int i = 0; i < 200; i++) {
        ((volatile char *)freed)[i] = 0;
    }
    free(freed);
    result += expect_true("the control is gone", search_core(found, sizeof(found)) == 0);

    hidden->n_pieces = 0;
    return result;
}

/***************************************************************************
 *  2 and 3. A store in use: its open, its appends, its reads, its reload
 *  and its close
 ***************************************************************************/
PRIVATE int test_store(const char *group, const char *suite)
{
    int result = 0;
    char when[128];
    char path_group[PATH_MAX];
    uint8_t label[5 + 8];
    size_t label_len = 4;

    hidden->n_pieces = 0;
    rmrdir(path_database);
    unlink(path_keys);
    rmrdir(path_groups);
    mkdir(path_groups, 0700);

    result += expect_info(tranger2_keys_file_create(0, path_keys));
    if(!empty_string(suite)) {
        result += set_suite(path_keys, suite);
    }
    memcpy(label, "tr2", 4);
    result += learn_store_key(path_keys, "1", (const char *)label, label_len);

    if(group) {
        char file_name[NAME_MAX];
        snprintf(file_name, sizeof(file_name), "%s.keys", group);
        build_path(path_group, sizeof(path_group), path_groups, file_name, NULL);
        result += expect_info(tranger2_keys_file_create(0, path_group));
#if defined(CONFIG_HAVE_OPENSSL)
        uint8_t digest[32];
        unsigned int digest_len = 0;
        HMAC(EVP_sha256(), "tr2-group", 9, (const uint8_t *)group, strlen(group), digest, &digest_len);
        memcpy(label, "tr2g", 5);
        memcpy(label + 5, digest, 8);
        label_len = 5 + 8;
#endif
        result += learn_store_key(path_group, "1", (const char *)label, label_len);
    }
    snprintf(when, sizeof(when), "%s %s", group? "group": "store", suite);
    result += expect_no_key(when);

    json_t *tranger = startup();
    result += expect_true("the store takes its keys", tranger2_set_keys_from_file(tranger, path_keys) == 0);
    if(group) {
        result += expect_true("the store takes its groups", tranger2_set_groups_dir(tranger, path_groups, FALSE) == 0);
    }
    json_t *topic = tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm",
        json_pack("{s:i, s:s, s:i, s:i}",
            "on_critical_error", 0, "filename_mask", "%Y-%m-%d",
            "xpermission", 02770, "rpermission", 0660),
        sf_string_key,
        json_pack("{s:s, s:I, s:i}", "id", "", "tm", (json_int_t)0, "v", 0),
        0
    );
    result += expect_true("the topic", topic != NULL);
    if(group) {
        result += expect_true("the group of the topic",
            tranger2_set_topic_group(tranger, TOPIC_NAME, group) == 0);
    }
    snprintf(when, sizeof(when), "%s %s, after the open", group? "group": "store", suite);
    result += expect_no_key(when);

    result += append_records(tranger, 20);
    snprintf(when, sizeof(when), "%s %s, after the appends", group? "group": "store", suite);
    result += expect_no_key(when);

    result += read_records(tranger, 20);
    snprintf(when, sizeof(when), "%s %s, after the reads", group? "group": "store", suite);
    result += expect_no_key(when);

    result += expect_true("the store takes its keys again", tranger2_set_keys_from_file(tranger, path_keys) == 0);
    result += read_records(tranger, 20);
    snprintf(when, sizeof(when), "%s %s, after the reload", group? "group": "store", suite);
    result += expect_no_key(when);

    tranger2_shutdown(tranger);
    yev_loop_run_once(yev_loop);    // the watcher of the store ends
    snprintf(when, sizeof(when), "%s %s, after the close", group? "group": "store", suite);
    result += expect_no_key(when);

    /*
     *  What was written is encrypted, with the data key looked for
     */
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_database, TOPIC_NAME, "keys", "A", FILE_ID ".json", NULL);
    result += read_hidden(path);
    result += expect_true("the records are encrypted",
        hidden->file[0] == (group? 2: 1) &&
        hidden->file[1] == (strcmp(suite, "chacha20-poly1305") == 0? 2: 1) &&
        !memmem(hidden->file, sizeof(hidden->file), "\"tm\"", 4));
    result += expect_the_data_key(path, group? TRUE: FALSE);
    return result;
}

/***************************************************************************
 *  4. The commands of the files of keys
 ***************************************************************************/
PRIVATE int test_keys_files(void)
{
    int result = 0;

    hidden->n_pieces = 0;
    unlink(path_keys);
    result += expect_info(tranger2_keys_file_create(0, path_keys));
    result += learn_store_key(path_keys, "1", "tr2", 4);
    result += expect_no_key("after create");
    result += expect_info(tranger2_keys_file_info(0, path_keys));
    result += expect_no_key("after info");
    result += expect_info(tranger2_keys_file_rotate(0, path_keys));
    result += learn_store_key(path_keys, "2", "tr2", 4);
    result += expect_no_key("after rotate");

#if defined(CONFIG_HAVE_OPENSSL)
    char path_private[PATH_MAX];
    char path_copy[PATH_MAX];
    build_path(path_private, sizeof(path_private), path_root, "core_node.key", NULL);
    build_path(path_copy, sizeof(path_copy), path_root, "core_copy.json", NULL);
    unlink(path_private);
    unlink(path_copy);

    hidden->n_pieces = 0;
    json_t *jn_public = tranger2_wrap_keypair_create(0, path_private);
    result += expect_true("the key of the node", jn_public != NULL);
    result += read_hidden(path_private);
    char *text = strstr(hidden->file, "\"private\": \"");
    if(!text) {
        return expect_true("the private key of the node", FALSE);
    }
    text += strlen("\"private\": \"");
    size_t text_len = strcspn(text, "\"");
    int priv_len = EVP_DecodeBlock(hidden->priv, (const unsigned char *)text, (int)text_len);
    /*
     *  ML-KEM-768 and X25519: 1152 bytes of the first one are secret, then
     *  come its public key and 64 bytes more, and the last 32 are X25519.
     *  Those 32 are not looked for: the export of a key of X25519 of
     *  OpenSSL (3.6.5) frees a block with a copy of them. A wrap does not
     *  open without the half of ML-KEM, and that one is cleared.
     */
    if(priv_len < WRAP_PRIVATE_SIZE) {
        return expect_true("the size of the private key of the node", FALSE);
    }
    result += look_for("text of the private key", (const uint8_t *)text, 4*1152/3);
    result += look_for("text of the private key", (const uint8_t *)text + text_len - 44, 40);
    result += look_for("private key", hidden->priv, 1152);
    result += expect_no_key("after node-wrap-key");

    result += learn_store_key(path_keys, "2", "tr2", 4);
    json_t *jn_wrapped = tranger2_keys_file_wrap(0, path_keys, jn_public);
    result += expect_true("the wrap", jn_wrapped != NULL);
    result += expect_no_key("after wrap");
    json_t *jn_info = tranger2_keys_file_unwrap(0, jn_wrapped, path_private, path_copy);
    result += expect_true("the unwrap", jn_info != NULL);
    result += expect_no_key("after unwrap");
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_wrapped)
    JSON_DECREF(jn_public)
    unlink(path_private);
    unlink(path_copy);
#endif
    return result;
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE int do_test(const char *directory)
{
    int result = 0;

    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", directory, NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_keys, sizeof(path_keys), path_root, "core_keys.json", NULL);
    build_path(path_groups, sizeof(path_groups), path_root, "core_groups", NULL);

    hidden = mmap(NULL, sizeof(hidden_t), PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    if(hidden == MAP_FAILED || madvise(hidden, sizeof(hidden_t), MADV_DONTDUMP) < 0) {
        return expect_true("pages that are not dumped", FALSE);
    }

    result += test_search();
    result += test_store(NULL, "aes-256-gcm");
    result += test_store(NULL, "chacha20-poly1305");
    result += test_store("people", "aes-256-gcm");
    result += test_keys_files();

    rmrdir(path_root);
    munmap(hidden, sizeof(hidden_t));
    return result;
}

/***************************************************************************
 *  A block of gbmem_malloc() is at zero
 ***************************************************************************/
PRIVATE void *libc_malloc(size_t size)
{
    return calloc(1, size);
}

/***************************************************************************
 *  The test once for each processor, in a process of its own
 ***************************************************************************/
PRIVATE int test_processors(const char *program)
{
    int result = 0;
    for(size_t i = 0; i < ARRAY_SIZE(processors); i++) {
        printf("==> %s\n", processors[i].name);
        fflush(stdout);
        pid_t pid = fork();
        if(pid == 0) {
            if(processors[i].ia32cap) {
                setenv("OPENSSL_ia32cap", processors[i].ia32cap, 1);
            } else {
                unsetenv("OPENSSL_ia32cap");
            }
            execl("/proc/self/exe", program, processors[i].name, (char *)NULL);
            _exit(127);
        }
        int status = -1;
        if(pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            printf("%sERROR --> %s%s: the test failed\n", On_Red BWhite, Color_Off, processors[i].name);
            result += -1;
        }
    }
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
#if defined(__SANITIZE_ADDRESS__)
    printf("SKIPPED: with ASan the search leaves copies of what it looks for in the stack\n");
    return 77;
#endif
    if(argc == 1) {
        return test_exit_code(test_processors(argv[0]));
    }

    fflush(stdout);
    pid_t child = fork();
    if(child == 0) {
        gbmem_set_allocators(libc_malloc, realloc, calloc, free);
    }

    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test((child == 0)? "tr_cipher_core_dump_libc": "tr_cipher_core_dump_gbmem");

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(child == 0) {
        printf("with the allocators of libc: %s\n", (result < 0)? "FAILED": "ok");
        return test_exit_code(result);
    }
    int status = -1;
    if(waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, Color_Off, "the test with the allocators of libc failed");
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
