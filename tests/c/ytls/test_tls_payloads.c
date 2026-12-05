/****************************************************************************
 *          test_tls_payloads.c
 *
 *  What a ytls session does with the payloads it is given, whatever the
 *  sizes of the buffers the backend works with inside. Two sessions, a
 *  client and a server, joined in memory:
 *
 *      1. A small message arrives as it was sent: one write of encrypted
 *         data (on_encrypted_data_cb) and one read of clear data
 *         (on_clear_data_cb).
 *      2. A payload of 200 000 bytes, many TLS records, larger than any
 *         buffer the backends create: it arrives whole, and its encrypted
 *         data is handed over in ONE write (C_TCP has one write in flight
 *         at a time; two writes of one encrypt could reach the socket out
 *         of order).
 *      3. Two messages whose encrypted data arrives in one read of the
 *         transport: both are delivered, in order.
 *         (The transport of the test hands over 16 KB at most in a read,
 *         as C_TCP does with its rx_buffer_size; see 9 for larger reads.)
 *      4. The encrypted data of a message arrives cut in two reads of the
 *         transport: nothing wrong is delivered at the first, the message
 *         is whole at the second.
 *      5. A server with an `rx_buffer_size` of 1000, smaller than a TLS
 *         record: a message of 5000 bytes arrives whole, in pieces of 1000
 *         bytes at most.
 *      6. After all of it the other direction still works.
 *
 *  Run for every backend compiled in (OpenSSL, mbedTLS).
 *
 *  And the memory the mbedTLS backend asks for to move a small message
 *  (every gbmem block is zeroed, so what is asked is what is written):
 *
 *      7. its write asks for less than 16 KB. Up to 7.33.0 each write made
 *         a new output buffer of 64 KB.
 *      8. its read asks for one gbuffer of `rx_buffer_size` (32 KB), not
 *         two. Up to 7.33.0 a second one was made to learn that nothing
 *         was left to read, and thrown away.
 *
 *  Nothing of 1 to 6 changed when those two went away.
 *
 *  And a transport that reads more than 16 KB (a C_TCP with a larger
 *  `rx_buffer_size`, any other caller of ytls_decrypt_data()):
 *
 *      9. the encrypted data of a payload of 200 000 bytes handed over in
 *         ONE call arrives whole, and so does the message after it; and
 *         in reads of 40 000 bytes, in the other direction. Up to 7.33.0
 *         the mbedTLS backend kept 32 KB of a call and dropped the rest
 *         ("encrypted_buffer full, dropping data"): the session broke.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_tls_payloads"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <yuneta_config.h>
#include <gobj.h>
#include <kwid.h>
#include <gbuffer.h>
#include <glogger.h>
#include <helpers.h>
#include <testing.h>
#include <ytls.h>

/***************************************************************
 *              Constants
 ***************************************************************/
#define TMP_DIR   "/tmp/ytls_tls_payloads"
#define CERT_PATH (TMP_DIR "/cert.pem")
#define KEY_PATH  (TMP_DIR "/key.pem")

#define BIG_PAYLOAD     200000
#define MAX_BUFFER      (4*1024*1024)
#define TRANSPORT_READ  (16*1024)

/***************************************************************
 *              Data
 ***************************************************************/
typedef struct {
    hytls ytls;
    hsskt sskt;
    gbuffer_t *out;         // the encrypted bytes it sent
    gbuffer_t *in;          // the clear bytes it received
    int handshake_done;
    int writes;             // calls to on_encrypted_data
    int reads;              // calls to on_clear_data
    size_t max_read;        // the largest gbuffer of clear data received
} peer_t;

PRIVATE peer_t client;
PRIVATE peer_t server;
PRIVATE size_t transport_read = TRANSPORT_READ; // the most a read of the transport hands over

/*
 *  The bytes asked to gbmem, counted by the allocators of the test
 */
PRIVATE sys_malloc_fn_t base_malloc;
PRIVATE sys_realloc_fn_t base_realloc;
PRIVATE sys_calloc_fn_t base_calloc;
PRIVATE sys_free_fn_t base_free;
PRIVATE size_t bytes_asked;

/***************************************************************
 *              Allocators
 ***************************************************************/
PRIVATE void *counting_malloc(size_t size)
{
    bytes_asked += size;
    return base_malloc(size);
}

PRIVATE void *counting_realloc(void *ptr, size_t size)
{
    bytes_asked += size;
    return base_realloc(ptr, size);
}

PRIVATE void *counting_calloc(size_t n, size_t size)
{
    bytes_asked += n * size;
    return base_calloc(n, size);
}

PRIVATE void counting_free(void *ptr)
{
    base_free(ptr);
}

/***************************************************************
 *              Callbacks
 ***************************************************************/
PRIVATE int on_handshake_done(void *user_data, int error)
{
    peer_t *peer = user_data;
    if(error == 0) {
        peer->handshake_done = 1;
    }
    return 0;
}

PRIVATE int on_clear_data(void *user_data, gbuffer_t *gbuf)
{
    peer_t *peer = user_data;
    peer->reads++;
    if(gbuffer_leftbytes(gbuf) > peer->max_read) {
        peer->max_read = gbuffer_leftbytes(gbuf);
    }
    gbuffer_append_gbuf(peer->in, gbuf);
    GBUFFER_DECREF(gbuf)
    return 0;
}

PRIVATE int on_encrypted_data(void *user_data, gbuffer_t *gbuf)
{
    peer_t *peer = user_data;
    peer->writes++;
    gbuffer_append_gbuf(peer->out, gbuf);
    GBUFFER_DECREF(gbuf)
    return 0;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int generate_self_signed(void)
{
    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
        "openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 30 "
        "-keyout '%s' -out '%s' -subj '/CN=localhost' "
        "-addext 'subjectAltName=DNS:localhost' >/dev/null 2>&1",
        KEY_PATH, CERT_PATH
    );
    if(system(cmd) != 0) {
        return -1;
    }
    struct stat st;
    if(stat(CERT_PATH, &st) != 0 || st.st_size == 0) {
        return -1;
    }
    return 0;
}

/*
 *  `len` of the bytes one peer sent (0: all of them), into the other one,
 *  in reads of `transport_read` bytes at most, as a transport hands them
 *  over (C_TCP reads into a gbuffer of its rx_buffer_size)
 */
PRIVATE int deliver(peer_t *from, peer_t *to, size_t len)
{
    int ret = 0;
    size_t left = gbuffer_leftbytes(from->out);
    if(len == 0 || len > left) {
        len = left;
    }
    while(len > 0) {
        size_t chunk = len > transport_read? transport_read : len;
        gbuffer_t *gbuf = gbuffer_create(chunk, chunk);
        gbuffer_append(gbuf, gbuffer_get(from->out, chunk), chunk);
        len -= chunk;
        if(ytls_decrypt_data(to->ytls, to->sskt, gbuf) < 0) {
            ret = -1;
        }
    }
    if(gbuffer_leftbytes(from->out) == 0) {
        gbuffer_clear(from->out);
    }
    return ret;
}

PRIVATE void reset_counters(void)
{
    peer_t *peers[] = {&client, &server};
    for(int i = 0; i < 2; i++) {
        peers[i]->writes = 0;
        peers[i]->reads = 0;
        peers[i]->max_read = 0;
        gbuffer_clear(peers[i]->in);
    }
}

/*
 *  A payload of `len` bytes that no shift nor repetition leaves the same
 */
PRIVATE gbuffer_t *make_payload(size_t len, unsigned seed)
{
    gbuffer_t *gbuf = gbuffer_create(len, len);
    char *p = gbuffer_cur_wr_pointer(gbuf);
    unsigned x = seed;
    for(size_t i = 0; i < len; i++) {
        x = x * 1103515245u + 12345u;
        p[i] = (char)(x >> 16);
    }
    gbuffer_set_wr(gbuf, len);
    return gbuf;
}

/*
 *  All the bytes written in `sent`, from its head: ytls_encrypt_data()
 *  reads them out, so nothing is left to read in a payload that was sent
 *  (up to 7.33.0 this compared what was left, no byte at all)
 */
PRIVATE BOOL same_bytes(gbuffer_t *received, size_t offset, gbuffer_t *sent)
{
    size_t len = gbuffer_totalbytes(sent);
    if(len == 0 || gbuffer_leftbytes(received) < offset + len) {
        return FALSE;
    }
    return memcmp(
        (char *)gbuffer_cur_rd_pointer(received) + offset,
        gbuffer_head_pointer(sent),
        len
    ) == 0? TRUE : FALSE;
}

PRIVATE int open_peers(const char *library, int server_rx_buffer_size)
{
    json_t *server_cfg = json_pack("{s:s, s:s, s:s}",
        "library",             library,
        "ssl_certificate",     CERT_PATH,
        "ssl_certificate_key", KEY_PATH
    );
    if(server_rx_buffer_size > 0) {
        json_object_set_new(server_cfg, "rx_buffer_size", json_integer(server_rx_buffer_size));
    }
    json_t *client_cfg = json_pack("{s:s, s:b}",
        "library",                      library,
        "ssl_allow_insecure_client",    1
    );
    memset(&client, 0, sizeof(client));
    memset(&server, 0, sizeof(server));
    server.ytls = ytls_init(0, server_cfg, TRUE);
    client.ytls = ytls_init(0, client_cfg, FALSE);
    JSON_DECREF(server_cfg)
    JSON_DECREF(client_cfg)
    if(!server.ytls || !client.ytls) {
        printf("%s: %s: ytls_init FAILED\n", APP, library);
        return -1;
    }
    server.out = gbuffer_create(64*1024, MAX_BUFFER);
    client.out = gbuffer_create(64*1024, MAX_BUFFER);
    server.in = gbuffer_create(64*1024, MAX_BUFFER);
    client.in = gbuffer_create(64*1024, MAX_BUFFER);
    server.sskt = ytls_new_secure_filter(server.ytls, on_handshake_done, on_clear_data, on_encrypted_data, &server);
    client.sskt = ytls_new_secure_filter(client.ytls, on_handshake_done, on_clear_data, on_encrypted_data, &client);
    if(!server.sskt || !client.sskt) {
        printf("%s: %s: ytls_new_secure_filter FAILED\n", APP, library);
        return -1;
    }

    ytls_do_handshake(server.ytls, server.sskt);
    ytls_do_handshake(client.ytls, client.sskt);
    for(int i = 0; i < 10 && !(client.handshake_done && server.handshake_done); i++) {
        deliver(&client, &server, 0);
        deliver(&server, &client, 0);
    }
    if(!client.handshake_done || !server.handshake_done) {
        printf("%s: %s: the handshake did not end\n", APP, library);
        return -1;
    }
    deliver(&server, &client, 0);   // what is left (TLS 1.3 tickets)
    deliver(&client, &server, 0);
    reset_counters();
    return 0;
}

PRIVATE void close_peers(void)
{
    peer_t *peers[] = {&client, &server};
    for(int i = 0; i < 2; i++) {
        if(peers[i]->sskt) {
            ytls_free_secure_filter(peers[i]->ytls, peers[i]->sskt);
            peers[i]->sskt = NULL;
        }
        if(peers[i]->ytls) {
            ytls_cleanup(peers[i]->ytls);
            peers[i]->ytls = NULL;
        }
        GBUFFER_DECREF(peers[i]->out)
        GBUFFER_DECREF(peers[i]->in)
    }
}

PRIVATE int check(const char *library, const char *what, BOOL ok)
{
    printf("%s %s: %s\n", ok? "ok  " : "FAIL", library, what);
    return ok? 0 : -1;
}

/***************************************************************
 *              Tests
 ***************************************************************/
PRIVATE int test_backend(const char *library)
{
    int result = 0;
    int ret;

    if(open_peers(library, 0) < 0) {
        close_peers();
        return -1;
    }

    /*
     *  1. A small message
     */
    gbuffer_t *sent = make_payload(300, 1);
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
    ret += deliver(&client, &server, 0);
    result += check(library, "a small message arrives as sent, in one write and one read",
        ret == 0 && client.writes == 1 && server.reads == 1 &&
        gbuffer_leftbytes(server.in) == 300 && same_bytes(server.in, 0, sent));
    GBUFFER_DECREF(sent)
    reset_counters();

    /*
     *  7, 8. The memory mbedTLS asks for to move a small message
     */
    if(strcmp(library, "mbedtls") == 0) {
        sent = make_payload(300, 9);
        bytes_asked = 0;
        ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
        size_t asked_to_write = bytes_asked;
        bytes_asked = 0;
        ret += deliver(&client, &server, 0);
        size_t asked_to_read = bytes_asked;
        printf("     mbedtls: a message of 300 bytes asked for %zu bytes to write it and %zu to read it\n",
            asked_to_write, asked_to_read);
        result += check(library, "the write of a small message asks for less than 16 KB",
            ret == 0 && same_bytes(server.in, 0, sent) && asked_to_write < 16*1024);
        result += check(library, "the read of a small message asks for one gbuffer of rx_buffer_size, not two",
            asked_to_read >= 32*1024 && asked_to_read < 48*1024);
        GBUFFER_DECREF(sent)
        reset_counters();
    }

    /*
     *  2. A payload of many records
     */
    sent = make_payload(BIG_PAYLOAD, 2);
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
    result += check(library, "the encrypted data of a payload of 200000 bytes is handed over in one write",
        ret == 0 && client.writes == 1 && gbuffer_leftbytes(client.out) > BIG_PAYLOAD);
    ret = deliver(&client, &server, 0);
    result += check(library, "a payload of 200000 bytes arrives whole",
        ret == 0 && gbuffer_leftbytes(server.in) == BIG_PAYLOAD && same_bytes(server.in, 0, sent));
    GBUFFER_DECREF(sent)
    reset_counters();

    /*
     *  3. Two messages in one read of the transport
     */
    sent = make_payload(700, 3);
    gbuffer_t *sent2 = make_payload(900, 4);
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
    ret += ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent2));
    ret += deliver(&client, &server, 0);
    result += check(library, "two messages that arrive in one read are both delivered, in order",
        ret == 0 && client.writes == 2 && gbuffer_leftbytes(server.in) == 1600 &&
        same_bytes(server.in, 0, sent) && same_bytes(server.in, 700, sent2));
    GBUFFER_DECREF(sent)
    GBUFFER_DECREF(sent2)
    reset_counters();

    /*
     *  4. A message cut in two reads of the transport
     */
    sent = make_payload(2000, 5);
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
    ret += deliver(&client, &server, 1000);
    BOOL nothing_yet = gbuffer_leftbytes(server.in) == 0;
    ret += deliver(&client, &server, 0);
    result += check(library, "a message cut in two reads is delivered whole at the second",
        ret == 0 && nothing_yet && gbuffer_leftbytes(server.in) == 2000 &&
        same_bytes(server.in, 0, sent));
    GBUFFER_DECREF(sent)
    reset_counters();

    /*
     *  9. Reads of the transport above 32 KB
     */
    sent = make_payload(BIG_PAYLOAD, 10);
    sent2 = make_payload(300, 11);
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
    transport_read = MAX_BUFFER;
    ret += deliver(&client, &server, 0);
    result += check(library, "a payload of 200000 bytes whose encrypted data arrives in one call arrives whole",
        ret == 0 && gbuffer_leftbytes(server.in) == BIG_PAYLOAD && same_bytes(server.in, 0, sent));
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent2));
    ret += deliver(&client, &server, 0);
    result += check(library, "and the message after it too",
        ret == 0 && gbuffer_leftbytes(server.in) == BIG_PAYLOAD + 300 &&
        same_bytes(server.in, BIG_PAYLOAD, sent2));
    reset_counters();
    gbuffer_reset_rd(sent);     // sent again, the other way
    gbuffer_reset_rd(sent2);
    ret = ytls_encrypt_data(server.ytls, server.sskt, gbuffer_incref(sent));
    ret += ytls_encrypt_data(server.ytls, server.sskt, gbuffer_incref(sent2));
    transport_read = 40000;
    ret += deliver(&server, &client, 0);
    result += check(library, "a payload of 200000 bytes and a message arrive whole in reads of 40000 bytes",
        ret == 0 && gbuffer_leftbytes(client.in) == BIG_PAYLOAD + 300 &&
        same_bytes(client.in, 0, sent) && same_bytes(client.in, BIG_PAYLOAD, sent2));
    transport_read = TRANSPORT_READ;
    GBUFFER_DECREF(sent)
    GBUFFER_DECREF(sent2)
    reset_counters();

    /*
     *  6. The other direction, after all of it
     */
    sent = make_payload(BIG_PAYLOAD, 6);
    ret = ytls_encrypt_data(server.ytls, server.sskt, gbuffer_incref(sent));
    ret += deliver(&server, &client, 0);
    result += check(library, "the server's payload of 200000 bytes arrives whole, in one write",
        ret == 0 && server.writes == 1 &&
        gbuffer_leftbytes(client.in) == BIG_PAYLOAD && same_bytes(client.in, 0, sent));
    GBUFFER_DECREF(sent)
    close_peers();

    /*
     *  5. A read buffer smaller than a record
     */
    if(open_peers(library, 1000) < 0) {
        close_peers();
        return -1;
    }
    sent = make_payload(5000, 7);
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
    ret += deliver(&client, &server, 0);
    result += check(library, "with rx_buffer_size 1000 a message of 5000 bytes arrives whole, in pieces of 1000 at most",
        ret == 0 && gbuffer_leftbytes(server.in) == 5000 && same_bytes(server.in, 0, sent) &&
        server.max_read <= 1000 && server.reads >= 5);
    GBUFFER_DECREF(sent)
    reset_counters();
    sent = make_payload(300, 8);
    ret = ytls_encrypt_data(client.ytls, client.sskt, gbuffer_incref(sent));
    ret += deliver(&client, &server, 0);
    result += check(library, "and the message after it too",
        ret == 0 && gbuffer_leftbytes(server.in) == 300 && same_bytes(server.in, 0, sent));
    GBUFFER_DECREF(sent)
    close_peers();

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    int result = 0;

    gbmem_get_allocators(&base_malloc, &base_realloc, &base_calloc, &base_free);
    gbmem_set_allocators(counting_malloc, counting_realloc, counting_calloc, counting_free);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    rmrdir(TMP_DIR);
    mkdir(TMP_DIR, 0700);
    if(generate_self_signed() != 0) {
        printf("%s: cert generation FAILED (is `openssl` installed?)\n", APP);
        result = -1;
    } else {
#ifdef CONFIG_HAVE_OPENSSL
        result += test_backend("openssl");
#endif
#ifdef CONFIG_HAVE_MBEDTLS
        result += test_backend("mbedtls");
#endif
    }
    rmrdir(TMP_DIR);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%s: system memory not free\n", APP);
        print_track_mem();
        result = -1;
    }
    printf("%s: %s\n", APP, result == 0? "PASS" : "FAIL");
    return test_exit_code(result);
}
