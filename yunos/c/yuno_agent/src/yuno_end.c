/****************************************************************************
 *          yuno_end.c
 *
 *          How a yuno ended, for check-yunos. See yuno_end.h
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

#include "yuno_config_file.h"
#include "yuno_end.h"

/***************************************************************************
 *  The name of the end file in the bin directory of the yuno
 ***************************************************************************/
PRIVATE int build_end_file_name(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *role_plus_name
)
{
    int n = snprintf(bf, bfsize, "%s.end.json", role_plus_name);
    if(n < 0 || (size_t)n >= bfsize) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "name of the end file too long",
            "role_plus_name", "%s", role_plus_name,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See yuno_end.h
 ***************************************************************************/
PUBLIC char *build_yuno_end_path(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *bin_path,
    const char *role_plus_name
)
{
    char filename[NAME_MAX];
    if(build_end_file_name(gobj, filename, sizeof(filename), role_plus_name) < 0) {
        return NULL;    // Error already logged
    }
    return build_path(bf, bfsize, bin_path, filename, NULL);    // Error already logged
}

/***************************************************************************
 *  See yuno_end.h
 ***************************************************************************/
PUBLIC int forget_yuno_end(
    hgobj gobj,
    const char *bin_path,
    const char *role_plus_name
)
{
    char path[PATH_MAX];
    if(!build_yuno_end_path(gobj, path, sizeof(path), bin_path, role_plus_name)) {
        return -1;  // Error already logged
    }
    if(unlink(path) < 0 && errno != ENOENT) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove the end file of a yuno: check-yunos can say an old end",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See yuno_end.h
 ***************************************************************************/
PUBLIC int note_yuno_not_launched(
    hgobj gobj,
    const char *bin_path,
    const char *role_plus_name,
    int exit_code
)
{
    char path[PATH_MAX];
    if(!build_yuno_end_path(gobj, path, sizeof(path), bin_path, role_plus_name)) {
        return -1;  // Error already logged
    }
    return write_yuno_json_file(    // Error already logged
        gobj,
        json_pack("{s:s, s:I, s:i, s:i, s:b, s:i, s:[{s:s}]}",
            "end", "not launched",
            "end_at", (json_int_t)time_in_seconds(),
            "exit_code", exit_code,
            "signal", 0,
            "relaunch", 0,
            "relaunch_times", 0,
            "errors",
                "msg", exit_code < 0?
                    "It did not start: it was not run, a signal ended it, or its start did not end in timeout_run_yuno (the log of the agent says which)" :
                    "It ended before its start: a configuration that it refuses, or a binary that does not run (its text is in syslog)"
        ),
        path
    );
}

/***************************************************************************
 *  See yuno_end.h
 ***************************************************************************/
PUBLIC json_t *read_yuno_end(
    hgobj gobj,
    const char *bin_path,
    const char *role_plus_name
)
{
    json_t *jn_file = NULL;
    char filename[NAME_MAX];
    if(!empty_string(bin_path) &&
            build_end_file_name(gobj, filename, sizeof(filename), role_plus_name) == 0) {
        jn_file = load_json_from_file(gobj, bin_path, filename, 0);  // NULL: none (silent), or logged
    }

    /*
     *  The yuno and its watcher are other processes: only what has the
     *  type that it must have is taken
     */
    json_t *jn_errors = json_array();
    const char *last_error = "";
    int idx; json_t *jn_error;
    json_array_foreach(json_object_get(jn_file, "errors"), idx, jn_error) {
        if(json_is_object(jn_error)) {
            json_array_append(jn_errors, jn_error);
            const char *msg = json_string_value(json_object_get(jn_error, "msg"));
            last_error = msg? msg : "";
        }
    }
    const char *end = json_string_value(json_object_get(jn_file, "end"));

    json_t *jn_end = json_pack("{s:s, s:I, s:I, s:I, s:b, s:I, s:s, s:o}",
        "end", end? end : "",
        "end_at", json_integer_value(json_object_get(jn_file, "end_at")),
        "end_exit_code", json_integer_value(json_object_get(jn_file, "exit_code")),
        "end_signal", json_integer_value(json_object_get(jn_file, "signal")),
        "end_relaunch", json_is_true(json_object_get(jn_file, "relaunch")),
        "end_relaunches", json_integer_value(json_object_get(jn_file, "relaunch_times")),
        "end_last_error", last_error,
        "end_errors", jn_errors
    );
    JSON_DECREF(jn_file)
    return jn_end;
}
