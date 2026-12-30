/****************************************************************************
 *          test_delete_topic.c
 *
 *  tranger2_delete_topic() is one step: the directory of the topic is moved
 *  to a name of its own, `.deleted_topic.<pid>.<start>.<n>`, and then
 *  removed. So:
 *
 *      - a removal that fails half way (a directory that cannot be written),
 *        as a stop does, is a topic deleted: its name is free, it is not
 *        listed, and it can be created again, empty. What is left is swept,
 *        with a WARNING, at the next start of the master, not of a replica;
 *      - a move that fails leaves the topic whole: -1, and it opens again
 *        with its records;
 *      - a topic whose name only begins as one of those directories (the
 *        queue of an MQTT client id) is not swept;
 *      - the empty directory that a create cut at its beginning leaves does
 *        not block its name.
 *
 *  Up to 7.44.5 the directory was removed in place, file by file: with no
 *  topic_desc.json the topic did not open, and its name could not be created
 *  nor deleted again.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <limits.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <testing.h>

#define APP             "test_delete_topic"
#define DATABASE        "tr_delete_topic"
#define TOPIC_NAME      "tracks"
#define EMPTY_TOPIC     "empty"
#define DOT_TOPIC       ".deleted_topic.1-IN"
#define RECORDS         5

#define LEFT_REMOVED_MSG    "A directory of a deleted topic, left by a delete, was removed"
#define HALF_TOPIC_MSG      "A topic with no record, that a create left half made, was removed"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int expect_int(const char *what, json_int_t seen, json_int_t expected)
{
    if(seen != expected) {
        printf("%sERROR%s --> %s: expected %lld, got %lld\n",
            On_Red BWhite, Color_Off, what, (long long)expected, (long long)seen);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *start_store(BOOL master)
{
    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y",
        "xpermission" , 02770,
        "rpermission", 0660
    );
    return tranger2_startup(0, jn_tranger, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL create_topic(json_t *tranger, const char *topic_name)
{
    return tranger2_create_topic(
        tranger, topic_name, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I}", "id", "", "tm", (json_int_t)0), 0
    )? TRUE: FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int lose_topic_desc(json_t *tranger, const char *directory)
{
    const char *name = strrchr(directory, '/') + 1;
    char path[PATH_MAX];
    build_path(path, sizeof(path), directory, "topic_desc.json", NULL);
    tranger2_close_topic(tranger, name);
    chmod(path, 0660);
    return expect_int("topic_desc.json of 0 bytes", truncate(path, 0), 0);
}

/***************************************************************************
 *  A power cut takes the bytes of every file under `directory`: how many
 ***************************************************************************/
PRIVATE int lose_files(const char *directory)
{
    dir_array_t da;
    get_ordered_filename_array(0, directory, ".*", WD_RECURSIVE|WD_MATCH_REGULAR_FILE, &da);
    int n = 0;
    for(int i = 0; i < da.count; i++) {
        chmod(da.items[i], 0660);
        if(truncate(da.items[i], 0) == 0) {
            n++;
        }
    }
    dir_array_free(&da);
    return n;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int append_records(json_t *tranger, const char *topic_name)
{
    for(int i = 1; i <= RECORDS; i++) {
        md2_record_ex_t md_record;
        if(tranger2_append_record(
                tranger, topic_name, 946684800 + i, 0, &md_record,
                json_pack("{s:s, s:I}", "id", "A", "tm", (json_int_t)946684800 + i)) < 0) {
            printf("%sERROR%s --> cannot append in %s\n", On_Red BWhite, Color_Off, topic_name);
            return -1;
        }
    }
    return 0;
}

/***************************************************************************
 *  How many directories of deleted topics are in the store. `first`: the
 *  path of one
 ***************************************************************************/
PRIVATE int directories_left(char *first, size_t first_size)
{
    int left = 0;
    DIR *dir = opendir(path_database);
    struct dirent *entry;
    while(dir && (entry = readdir(dir)) != NULL) {
        if(strncmp(entry->d_name, ".deleted_topic.", 15) == 0 && strcmp(entry->d_name, DOT_TOPIC) != 0) {
            left++;
            if(first) {
                build_path(first, first_size, path_database, entry->d_name, NULL);
            }
        }
    }
    if(dir) {
        closedir(dir);
    }
    return left;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_listed(json_t *tranger, const char *topic_name)
{
    json_t *jn_list = tranger2_list_topics(tranger);
    int idx; json_t *jn_name;
    BOOL listed = FALSE;
    json_array_foreach(jn_list, idx, jn_name) {
        if(strcmp(json_string_value(jn_name), topic_name) == 0) {
            listed = TRUE;
        }
    }
    JSON_DECREF(jn_list)
    return listed;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    char path_topic[PATH_MAX];
    char path_empty[PATH_MAX];

    const char *home = getenv("HOME");
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_topic, sizeof(path_topic), path_database, TOPIC_NAME, NULL);
    build_path(path_empty, sizeof(path_empty), path_database, EMPTY_TOPIC, NULL);
    rmrdir(path_database);

    /*-------------------------------------*
     *  A delete, and the topic again
     *-------------------------------------*/
    set_expected_results(
        "a topic is deleted, and created again",
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic",
            "msg", "Deleting topic",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = start_store(TRUE);
    result += expect_int("the topic is created", create_topic(tranger, TOPIC_NAME), TRUE);
    result += append_records(tranger, TOPIC_NAME);
    result += expect_int("the delete", tranger2_delete_topic(tranger, TOPIC_NAME), 0);
    result += expect_int("its directory is gone", access(path_topic, F_OK) != 0, TRUE);
    result += expect_int("nothing is left", directories_left(0, 0), 0);
    result += expect_int("it is created again", create_topic(tranger, TOPIC_NAME), TRUE);
    result += expect_int("empty", (json_int_t)tranger2_topic_size(tranger, TOPIC_NAME), 0);
    result += append_records(tranger, TOPIC_NAME);
    result += test_json(NULL);

    if(geteuid() == 0) {
        printf("skipped: root writes in a directory of any mode\n");
        tranger2_shutdown(tranger);
        return result;
    }

    /*-------------------------------------*
     *  The move fails: the topic stays
     *-------------------------------------*/
    set_expected_results(
        "a move that fails leaves the topic whole",
        json_pack("[{s:s},{s:s}]",
            "msg", "Deleting topic",
            "msg", "Cannot delete topic, rename() of its directory FAILED: the topic stays as it was, closed"
        ),
        NULL, NULL, 1
    );
    struct stat st;
    stat(path_database, &st);
    chmod(path_database, 0550);
    result += expect_int("the delete fails", tranger2_delete_topic(tranger, TOPIC_NAME), -1);
    chmod(path_database, st.st_mode & 07777);
    result += expect_int("every record is there",
        (json_int_t)tranger2_topic_size(tranger, TOPIC_NAME), RECORDS);
    result += expect_int("and it goes on", append_records(tranger, TOPIC_NAME), 0);
    result += expect_int("nothing is left", directories_left(0, 0), 0);
    result += test_json(NULL);

    /*-------------------------------------*
     *  The removal fails half way
     *-------------------------------------*/
    set_expected_results(
        "a removal that fails half way is a topic deleted",
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Deleting topic",
            "msg", "remove() FAILED",
            "msg", "Topic deleted, but its directory moved aside cannot be removed: it is swept at the next start of the store",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    char path_key[PATH_MAX];
    build_path(path_key, sizeof(path_key), path_topic, "keys", "A", NULL);
    chmod(path_key, 0500);
    result += expect_int("the delete", tranger2_delete_topic(tranger, TOPIC_NAME), 0);
    result += expect_int("its name is free", access(path_topic, F_OK) != 0, TRUE);
    char left[PATH_MAX] = "";
    result += expect_int("its directory is left aside", directories_left(left, sizeof(left)), 1);
    result += expect_int("it is not listed", is_listed(tranger, TOPIC_NAME), FALSE);
    result += expect_int("it is created again", create_topic(tranger, TOPIC_NAME), TRUE);
    result += expect_int("empty", (json_int_t)tranger2_topic_size(tranger, TOPIC_NAME), 0);
    result += append_records(tranger, TOPIC_NAME);
    result += test_json(NULL);

    set_expected_results(
        "a topic with the beginning of those names",
        json_pack("[{s:s}]", "msg", "Creating topic"), NULL, NULL, 1
    );
    result += expect_int("it is created", create_topic(tranger, DOT_TOPIC), TRUE);
    result += append_records(tranger, DOT_TOPIC);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*-------------------------------------*
     *  The next start sweeps
     *-------------------------------------*/
    build_path(path_key, sizeof(path_key), left, "keys", "A", NULL);
    chmod(path_key, 0770);

    set_expected_results("a replica sweeps nothing", NULL, NULL, NULL, 1);
    tranger = start_store(FALSE);
    result += expect_int("a replica reads the topic", (json_int_t)tranger2_topic_size(tranger, TOPIC_NAME), RECORDS);
    result += expect_int("it is left", directories_left(0, 0), 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results(
        "the master sweeps what a delete left",
        json_pack("[{s:s}]", "msg", LEFT_REMOVED_MSG), NULL, NULL, 1
    );
    tranger = start_store(TRUE);
    result += expect_int("nothing is left", directories_left(0, 0), 0);
    result += expect_int("the topic is there", (json_int_t)tranger2_topic_size(tranger, TOPIC_NAME), RECORDS);
    result += expect_int("the other one too", (json_int_t)tranger2_topic_size(tranger, DOT_TOPIC), RECORDS);
    result += test_json(NULL);

    /*-------------------------------------*
     *  A create cut at its beginning
     *-------------------------------------*/
    set_expected_results(
        "the empty directory of a create cut does not block its name",
        json_pack("[{s:s},{s:s}]",
            "msg", HALF_TOPIC_MSG,
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    mkdir(path_empty, 0770);
    result += expect_int("it is created", create_topic(tranger, EMPTY_TOPIC), TRUE);
    result += append_records(tranger, EMPTY_TOPIC);
    result += expect_int("it works", (json_int_t)tranger2_topic_size(tranger, EMPTY_TOPIC), RECORDS);
    result += test_json(NULL);

    /*
     *  A power cut takes the bytes of the topic_desc.json of a new topic
     */
    set_expected_results(
        "a topic_desc.json of 0 bytes does not block the name of a topic with no record",
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Deleting topic",
            "msg", "Creating topic",
            "msg", HALF_TOPIC_MSG,
            "msg", "Creating topic",
            "msg", HALF_TOPIC_MSG
        ),
        NULL, NULL, 1
    );
    result += expect_int("the delete of the one of before", tranger2_delete_topic(tranger, EMPTY_TOPIC), 0);
    result += expect_int("it is created", create_topic(tranger, EMPTY_TOPIC), TRUE);
    result += lose_topic_desc(tranger, path_empty);
    result += expect_int("it is created again", create_topic(tranger, EMPTY_TOPIC), TRUE);
    result += lose_topic_desc(tranger, path_empty);
    result += expect_int("or deleted", tranger2_delete_topic(tranger, EMPTY_TOPIC), 0);
    result += expect_int("and it is gone", access(path_empty, F_OK) != 0, TRUE);
    result += test_json(NULL);

    /*
     *  ... and those of the files of its first records
     */
    set_expected_results(
        "a topic whose files are all of 0 bytes does not block its name",
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Creating topic",
            "msg", HALF_TOPIC_MSG,
            "msg", "Creating topic",
            "msg", "Deleting topic"
        ),
        NULL, NULL, 1
    );
    result += expect_int("it is created", create_topic(tranger, EMPTY_TOPIC), TRUE);
    result += append_records(tranger, EMPTY_TOPIC);
    result += lose_topic_desc(tranger, path_empty);
    build_path(path_key, sizeof(path_key), path_empty, "keys", NULL);
    result += expect_int("the files of its keys", lose_files(path_key) > 0, TRUE);
    result += expect_int("it is created again", create_topic(tranger, EMPTY_TOPIC), TRUE);
    result += expect_int("with no record", (json_int_t)tranger2_topic_size(tranger, EMPTY_TOPIC), 0);
    result += expect_int("and deleted", tranger2_delete_topic(tranger, EMPTY_TOPIC), 0);
    result += test_json(NULL);

    set_expected_results(
        "with a record in it, the topic stays",
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Creating topic",
            "msg", "Cannot load json file, bad json",
            "msg", "Cannot open topic: topic_desc.json does not load",
            "msg", "Cannot open topic",
            "msg", "Topic not found",
            "msg", "Cannot load json file, bad json",
            "msg", "Cannot open topic: topic_desc.json does not load",
            "msg", "Cannot open topic",
            "msg", "Topic not found"
        ),
        NULL, NULL, 1
    );
    result += expect_int("it is created", create_topic(tranger, EMPTY_TOPIC), TRUE);
    result += append_records(tranger, EMPTY_TOPIC);
    result += lose_topic_desc(tranger, path_empty);
    result += expect_int("its delete is refused", tranger2_delete_topic(tranger, EMPTY_TOPIC), -1);
    build_path(path_key, sizeof(path_key), path_empty, "keys", "A", NULL);
    result += expect_int("its records are there", access(path_key, F_OK), 0);

    /*
     *  Its keys can be listed and not looked at: nobody knows that it has no
     *  record
     */
    char path_keys[PATH_MAX];
    build_path(path_keys, sizeof(path_keys), path_empty, "keys", NULL);
    chmod(path_keys, 0440);
    result += expect_int("its delete is refused with keys that cannot be read",
        tranger2_delete_topic(tranger, EMPTY_TOPIC), -1
    );
    chmod(path_keys, 0770);
    result += expect_int("its records are there after it", access(path_key, F_OK), 0);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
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
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    int result = do_test();

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
