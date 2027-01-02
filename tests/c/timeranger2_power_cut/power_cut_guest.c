/****************************************************************************
 *          power_cut_guest.c
 *
 *  The only program of the virtual machine of test_power_cut: it is its
 *  /init. It writes a store in the disk of the machine, and says by the
 *  serial line what the store says that is on the disk. run_test.py kills the
 *  machine in the middle: the pages that its kernel had not written are gone,
 *  as in a power cut. The next boot reads the store.
 *
 *  The command line of the kernel says what to do:
 *
 *      pc_synced=<n>,<n>...    what each round before this one had on the
 *                              disk: the records 1..n of the topic of the
 *                              round must be there, whole. Empty: no round
 *      pc_write=1              then write the topic of a new round, until the
 *                              power cut
 *      pc_no_sync=1            the control: syncfs() writes nothing and says
 *                              that it did. A store that lies must be found
 *
 *  The even rounds sync with tranger2_sync(), which blocks, and the odd ones
 *  with tranger2_start_sync(), which writes file by file while the appends go
 *  on: the one of the `sync_ms` of C_TRANGER.
 *
 *  Each round has new topics, new keys all the time and a new file for each
 *  key every 8 records, so what has to reach the disk is not only the content
 *  of files that are there: it is their names and their directories too.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/reboot.h>
#include <sys/random.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define DATABASE        "tr_power_cut"
#define T0              1767225600      // 2026-01-01
#define MAX_RECORDS     30000           // of a round
#define MAX_ROUNDS      100
#define MAX_BATCH       40
#define KEY_AFTER       "after"         // of the record that each check appends

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE BOOL no_sync = FALSE;
PRIVATE BOOL sync_ended = FALSE;
PRIVATE int sync_result = 0;
PRIVATE unsigned char seen[MAX_RECORDS + 1];
PRIVATE int bad_records = 0;

/***************************************************************************
 *  The disk that says that it wrote, and did not
 ***************************************************************************/
int __real_syncfs(int fd);
int __wrap_syncfs(int fd);
int __wrap_syncfs(int fd)
{
    return no_sync? 0 : __real_syncfs(fd);
}

/***************************************************************************
 *  The record `n` of a topic: its key, its time and its text come from `n`
 ***************************************************************************/
PRIVATE void key_of(int n, char *bf, size_t bfsize)
{
    if(n % 25 == 0) {
        snprintf(bf, bfsize, "new-%d", n);
    } else {
        snprintf(bf, bfsize, "key-%d", n % 5);
    }
}

PRIVATE json_int_t time_of(int n)
{
    return T0 + (json_int_t)n * 3600 * 3;
}

PRIVATE void text_of(int n, char *bf, size_t bfsize)
{
    size_t len = (size_t)(n * 7919) % (bfsize - 1);
    memset(bf, 'a' + n % 26, len);
    bf[len] = 0;
}

PRIVATE int append(json_t *tranger, const char *topic_name, int n)
{
    char key[64];
    char text[1500];
    key_of(n, key, sizeof(key));
    text_of(n, text, sizeof(text));
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, topic_name, (uint64_t)time_of(n), 0, &md,
        json_pack("{s:s, s:I, s:i, s:s}", "id", key, "tm", time_of(n), "n", n, "text", text)
    );
}

/***************************************************************************
 *  A record of the disk: is it the one that was written?
 ***************************************************************************/
PRIVATE int record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record   // owned
)
{
    if(strcmp(key, KEY_AFTER)==0) {
        JSON_DECREF(jn_record)
        return 0;   // of the checks of the boots before
    }
    int n = (int)json_integer_value(json_object_get(jn_record, "n"));
    char good_key[64];
    char text[1500];
    key_of(n, good_key, sizeof(good_key));
    text_of(n, text, sizeof(text));
    const char *its_text = json_string_value(json_object_get(jn_record, "text"));
    if(n < 1 || n > MAX_RECORDS || seen[n] || strcmp(key, good_key) != 0 ||
            (json_int_t)md_record->__t__ != time_of(n) || !its_text || strcmp(its_text, text) != 0) {
        printf("BAD RECORD key %s rowid %d n %d\n", key, (int)rowid, n);
        bad_records++;
    } else {
        seen[n] = 1;
    }
    JSON_DECREF(jn_record)
    return 0;
}

/***************************************************************************
 *  The topic of a round that ended in a power cut
 ***************************************************************************/
PRIVATE int check_round(json_t *tranger, int round, int synced)
{
    char topic_name[64];
    snprintf(topic_name, sizeof(topic_name), "round-%d", round);
    memset(seen, 0, sizeof(seen));
    bad_records = 0;

    if(!tranger2_open_topic(tranger, topic_name, FALSE)) {
        printf("ROUND %d synced %d topic NOT THERE\n", round, synced);
        return synced > 0? -1 : 0;
    }
    json_t *list = tranger2_open_list(
        tranger,
        topic_name,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)MAX_RECORDS,    // no feed
            "load_record_callback", (json_int_t)(uintptr_t)record_callback
        ),
        json_pack("{s:i}", "round", round),
        NULL,
        FALSE,
        NULL
    );
    if(!list) {
        printf("ROUND %d synced %d NOT READ\n", round, synced);
        return -1;
    }
    tranger2_close_list(tranger, list);

    int lost = 0;
    int first_lost = 0;
    int found = 0;
    for(int n = 1; n <= MAX_RECORDS; n++) {
        if(seen[n]) {
            found++;
        } else if(n <= synced) {
            lost++;
            first_lost = first_lost? first_lost : n;
        }
    }
    printf("ROUND %d synced %d found %d lost %d first_lost %d bad %d\n",
        round, synced, found, lost, first_lost, bad_records);

    /*
     *  The store goes on: a record more, in the key of a file that the cut
     *  could leave torn
     */
    md2_record_ex_t md = {0};
    if(tranger2_append_record(tranger, topic_name, (uint64_t)time_of(MAX_RECORDS + 5), 0, &md,
            json_pack("{s:s, s:I}", "id", KEY_AFTER, "tm", time_of(MAX_RECORDS + 5))) < 0) {
        printf("ROUND %d an append after the cut FAILED\n", round);
        return -1;
    }
    tranger2_close_topic(tranger, topic_name);
    return (lost || bad_records)? -1 : 0;
}

/***************************************************************************
 *  Append for ever: the power cut ends it
 ***************************************************************************/
PRIVATE void synced_callback(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    sync_ended = TRUE;
    sync_result = result;
}

PRIVATE int write_round(json_t *tranger, int round)
{
    char topic_name[64];
    snprintf(topic_name, sizeof(topic_name), "round-%d", round);
    if(!tranger2_create_topic(
            tranger, topic_name, "id", "tm", NULL, sf_string_key,
            json_pack("{s:s, s:I}", "id", "", "tm", (json_int_t)0), 0)) {
        printf("CANNOT CREATE THE TOPIC\n");
        return -1;
    }

    BOOL blocking = round % 2 == 0;
    int n = 0;
    while(n < MAX_RECORDS - MAX_BATCH*2) {
        unsigned random = 0;
        if(getrandom(&random, sizeof(random), 0) < 0) {
            printf("NO RANDOM NUMBERS\n");
            return -1;
        }
        int batch = 1 + (int)(random % MAX_BATCH);
        for(int i = 0; i < batch; i++) {
            if(append(tranger, topic_name, ++n) < 0) {
                printf("AN APPEND FAILED\n");
                return -1;
            }
        }
        int on_disk = n;
        if(blocking) {
            if(tranger2_sync(tranger) < 0) {
                printf("THE SYNC FAILED\n");
                return -1;
            }
        } else {
            sync_ended = FALSE;
            int on = tranger2_start_sync(tranger, synced_callback, NULL);
            if(on < 0) {
                printf("THE SYNC FAILED\n");
                return -1;
            }
            int more = 0;
            while(on && !sync_ended) {
                if(more++ < MAX_BATCH && n < MAX_RECORDS) {
                    append(tranger, topic_name, ++n);   // it goes on: not of this sync
                }
                yev_loop_run_once(yev_loop);
            }
            if(on && sync_result < 0) {
                printf("THE SYNC FAILED\n");
                return -1;
            }
        }
        printf("SYNCED %d\n", on_disk);
    }
    printf("FULL\n");
    while(TRUE) {
        pause();
    }
    return 0;
}

/***************************************************************************
 *  The value of a parameter of the command line of the kernel
 ***************************************************************************/
PRIVATE void parameter(const char *cmdline, const char *name, char *bf, size_t bfsize)
{
    bf[0] = 0;
    const char *p = strstr(cmdline, name);
    if(p) {
        p += strlen(name);
        snprintf(bf, bfsize, "%.*s", (int)strcspn(p, " \n"), p);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void power_off(void)
{
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
    while(TRUE) {
        pause();
    }
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    if(getpid() != 1) {
        printf("It is the /init of a virtual machine: see run_test.py\n");
        return 77;
    }
    mkdir("/dev", 0755);
    mkdir("/proc", 0755);
    mkdir("/disk", 0755);
    mount("none", "/dev", "devtmpfs", 0, NULL);
    mount("none", "/proc", "proc", 0, NULL);
    int tty = open("/dev/ttyS0", O_RDWR);
    dup2(tty, 0);
    dup2(tty, 1);
    dup2(tty, 2);
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("\n");   // after what the firmware wrote

    char cmdline[4096] = "";
    int fd = open("/proc/cmdline", O_RDONLY);
    ssize_t len = read(fd, cmdline, sizeof(cmdline) - 1);
    cmdline[len > 0? len : 0] = 0;
    close(fd);

    char rounds[2048];
    char value[16];
    parameter(cmdline, "pc_no_sync=", value, sizeof(value));
    no_sync = atoi(value)? TRUE : FALSE;
    parameter(cmdline, "pc_write=", value, sizeof(value));
    BOOL write_more = atoi(value)? TRUE : FALSE;
    parameter(cmdline, "pc_synced=", rounds, sizeof(rounds));

    if(mount("/dev/vda", "/disk", "ext4", 0, NULL) < 0) {
        printf("CANNOT MOUNT THE DISK: %s\n", strerror(errno));
        power_off();
    }

    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);
    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    yev_loop_create(0, 256, 10, NULL, &yev_loop);

    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", "/disk",
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), yev_loop);
    if(!tranger) {
        printf("THE STORE DOES NOT OPEN\n");
        power_off();
    }

    int result = 0;
    int round = 0;
    for(char *p = rounds; *p && round < MAX_ROUNDS; round++) {
        result += check_round(tranger, round, atoi(p));
        p += strcspn(p, ",");
        p += *p == ','? 1 : 0;
    }
    printf("CHECKED %d rounds: %s\n", round, result < 0? "WRONG" : "GOOD");

    if(write_more) {
        write_round(tranger, round);
    }
    tranger2_shutdown(tranger);
    umount("/disk");
    printf("END\n");
    power_off();
    return 0;
}
