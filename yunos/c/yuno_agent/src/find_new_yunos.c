/****************************************************************************
 *          find_new_yunos.c
 *
 *          The rows of the agent's find-new-yunos command. See
 *          find_new_yunos.h.
 *
 *          Up to 7.25.4 the preview listed, as "would be created", every
 *          yuno with a newer release, also the ones a previous
 *          `find-new-yunos create=1` had already registered and nothing had
 *          promoted yet (a resumed upgrade): the old release stays the
 *          primary until `deactivate-snap`, so it keeps matching. And
 *          `create=1` then failed on each of them with "Yuno already exists".
 *          Each row now says whether its instance exists.
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <limits.h>

#include "find_new_yunos.h"
#include "node_ports.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SDATA_GET_ID(hs)  kw_get_str(gobj, (hs), "id", "", KW_REQUIRED)
#define SDATA_GET_STR(hs, field)  kw_get_str(gobj, (hs), (field), "", KW_REQUIRED)
#define SDATA_GET_BOOL(hs, field)  kw_get_bool(gobj, (hs), (field), 0, KW_REQUIRED)

/***************************************************************************
 *  See find_new_yunos.h
 ***************************************************************************/
PUBLIC int build_yuno_release_name(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *role_version,
    const char *name_version
)
{
    int n = snprintf(bf, bfsize, "%s-%s", role_version, name_version);
    if(n < 0 || (size_t)n >= bfsize) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno release name too long",
            "role_version", "%s", role_version,
            "name_version", "%s", name_version,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See find_new_yunos.h. A binary version the releases of a yuno compare in order with: `x.y.z`
 *  (a yuno of the SDK, APP_VERSION YUNETA_VERSION) or `x.y.z-a.b.c` (a
 *  project yuno, "x.y.z" "-" YUNETA_VERSION, since 7.27.11).
 *
 *  promote_highest_release_yunos() compares the whole `yuno_release`,
 *  `<binary version>-<config version>`, with version_cmp(), one list of
 *  numbers split at '.' and '-'. When the count of the yuno's OWN numbers
 *  changes, the SDK's land in another position: 1.0-7.27.11 compared NEWER
 *  than 1.0.1-7.27.11 (7 > 1), and an old 1.0.0-9 newer than
 *  1.0.0-7.27.11-1 (9 > 7). The pre-7.27.11 form x.y.z.0 is accepted too:
 *  its 0 sits where the SDK's major goes, so it compares older. Only a 0:
 *  up to 7.29.1 any x.y.z.N passed, and 1.9.1.8 compares NEWER than
 *  1.9.1-7.27.11 (8 > 7).
 ***************************************************************************/
PUBLIC BOOL yuno_version_has_a_comparable_shape(const char *version)
{
    int numbers = 0;
    int dashes = 0;
    BOOL in_number = FALSE;
    const char *last_number = NULL;
    for(const char *p = version; p && *p; p++) {
        if(*p >= '0' && *p <= '9') {
            if(!in_number) {
                numbers++;
                in_number = TRUE;
                last_number = p;
            }
        } else if((*p == '.' || *p == '-') && in_number) {
            if(*p == '-') {
                dashes++;
                if(numbers != 3) {
                    return FALSE;
                }
            }
            in_number = FALSE;
        } else {
            return FALSE;
        }
    }
    if(!in_number) {
        return FALSE;   // empty, or ends with a separator
    }
    if(dashes == 0) {
        if(numbers == 4) {
            return strcmp(last_number, "0")==0? TRUE : FALSE;   // x.y.z.0
        }
        return numbers == 3? TRUE : FALSE;
    }
    return (dashes == 1 && numbers == 6)? TRUE : FALSE;
}

/***************************************************************************
 *  Take a candidate release only when it moves FORWARD, and say out loud
 *  which way it moves. Returns TRUE to take it.
 *
 *  A version is only ever supposed to go forward, and until now the
 *  comparison that picked the candidate was the ONLY thing standing between
 *  a deploy and a downgrade. When that comparison was wrong -- get_n_v()
 *  overflowed an int and read 1.9.0.0-2 as NEGATIVE -- nothing else noticed:
 *  the agent re-appended the older release as the primary at every restart
 *  for eleven days on a client node, and no log line said so, because a
 *  comparison that comes out backwards says nothing.
 *
 *  So the direction is named in the log whichever way it goes, and going
 *  backwards needs `force=1` from whoever is asking.
 ***************************************************************************/
PRIVATE BOOL accept_new_release(
    hgobj gobj,
    const char *what,       // "binary" or "config", for the log
    const char *id,
    const char *current,
    const char *candidate,
    BOOL force
)
{
    if(version_cmp(candidate, current) > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_STARTUP,
            "msg",          "%s", "new release found",
            "what",         "%s", what,
            "id",           "%s", id,
            "from",         "%s", current,
            "to",           "%s", candidate,
            NULL
        );
        return TRUE;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", force?
                                "release does NOT move forward, taken anyway (force=1)":
                                "release does NOT move forward, NOT taken",
        "what",         "%s", what,
        "id",           "%s", id,
        "from",         "%s", current,
        "to",           "%s", candidate,
        NULL
    );

    return force?TRUE:FALSE;
}

/***************************************************************************
 *  Does the yuno instance at `yuno_release` exist already? The filter of
 *  create-yuno's "Yuno already exists" guard, plus the id for a multiple
 *  yuno (create-yuno does not guard those, and without the id another
 *  instance of the same role and name would answer for this one).
 ***************************************************************************/
PRIVATE BOOL yuno_release_exists(
    hgobj gobj,
    hgobj gobj_resource,
    const char *id,
    const char *realm_id,
    const char *yuno_role,
    const char *yuno_name,
    const char *yuno_release,
    BOOL multiple,
    hgobj src
)
{
    json_t *kw_find = json_pack("{s:s, s:s, s:s, s:s}",
        "realm_id", realm_id,
        "yuno_role", yuno_role,
        "yuno_name", yuno_name,
        "yuno_release", yuno_release
    );
    if(multiple) {
        json_object_set_new(kw_find, "id", json_string(id));
    }
    json_t *iter_find = gobj_list_nodes(
        gobj_resource,
        "yunos",
        kw_find, // filter
        json_pack("{s:b, s:b}", "include-instances", 1, "only_id", 1),
        src
    );
    BOOL exists = json_array_size(iter_find)>0?TRUE:FALSE;
    JSON_DECREF(iter_find)
    return exists;
}

/***************************************************************************
 *  See find_new_yunos.h
 ***************************************************************************/
PUBLIC json_t *find_new_yunos(
    hgobj gobj,
    hgobj gobj_resource,
    json_t *filter,     // owned
    BOOL force,
    hgobj src
)
{
    json_t *jn_rows = json_array();

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = gobj_list_nodes(
        gobj_resource,
        "yunos",
        filter, // owned
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        const char *id = SDATA_GET_ID(yuno);
        const char *realm_id = SDATA_GET_STR(yuno, "realm_id`0");
        const char *yuno_role = SDATA_GET_STR(yuno, "yuno_role");
        const char *yuno_name = SDATA_GET_STR(yuno, "yuno_name");
        const char *role_version = SDATA_GET_STR(yuno, "role_version");
        const char *name_version = SDATA_GET_STR(yuno, "name_version");

        /*
         *  Find a greater config version
         */
        char config_name[NAME_MAX];
        snprintf(config_name, sizeof(config_name), "%s.%s", yuno_role, yuno_name);
        json_t *configs = gobj_list_instances(
            gobj_resource,
            "configurations",
            "",
            json_pack("{s:s}", "id", config_name),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
        json_t *config_found = 0;
        int ix; json_t *config;
        json_array_foreach(configs, ix, config) {
            const char *name_version_ = SDATA_GET_STR(config, "version");
            if(config_found) {
                if(version_cmp(SDATA_GET_STR(config_found, "version"), name_version_) < 0) {
                    config_found = config;
                }
            } else {
                if(version_cmp(name_version, name_version_) < 0) {
                    config_found = config;
                }
            }
        }
        json_incref(config_found);
        JSON_DECREF(configs);

        /*
         *  Find a greater role version
         */
        json_t *binaries = gobj_list_instances(
            gobj_resource,
            "binaries",
            "",
            json_pack("{s:s}", "id", yuno_role),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
        json_t *binary_found = 0;
        json_t *binary;
        json_array_foreach(binaries, ix, binary) {
            const char *role_version_ = SDATA_GET_STR(binary, "version");
            if(binary_found) {
                if(version_cmp(SDATA_GET_STR(binary_found, "version"), role_version_) < 0) {
                    binary_found = binary;
                }
            } else {
                if(version_cmp(role_version, role_version_) < 0) {
                    binary_found = binary;
                }
            }
        }
        json_incref(binary_found);
        JSON_DECREF(binaries);

        /*
         *  Both picks above are "the greatest one, if greater than what we
         *  run". Check the direction ONE more time, on its own, so it lands
         *  in the log either way and a backwards move needs force=1. See
         *  accept_new_release().
         */
        if(config_found) {
            if(!accept_new_release(
                    gobj, "config", id, name_version,
                    SDATA_GET_STR(config_found, "version"), force)) {
                JSON_DECREF(config_found)
            }
        }
        if(binary_found) {
            if(!accept_new_release(
                    gobj, "binary", id, role_version,
                    SDATA_GET_STR(binary_found, "version"), force)) {
                JSON_DECREF(binary_found)
            }
        }

        if(!config_found && !binary_found) {
            continue;
        }
        const char *new_name_version = config_found?
            SDATA_GET_STR(config_found, "version"):
            SDATA_GET_STR(yuno, "name_version");

        const char *new_role_version = binary_found?
            SDATA_GET_STR(binary_found, "version"):
            SDATA_GET_STR(yuno, "role_version");

        BOOL multiple = SDATA_GET_BOOL(yuno, "yuno_multiple");

        char yuno_release[NAME_MAX];
        BOOL registered = FALSE;
        if(build_yuno_release_name(
                gobj, yuno_release, sizeof(yuno_release),
                new_role_version, new_name_version)<0) {
            // Error already logged; the row is offered as new, create-yuno judges it
        } else {
            registered = yuno_release_exists(
                gobj,
                gobj_resource,
                id,
                realm_id,
                yuno_role,
                yuno_name,
                yuno_release,
                multiple,
                src
            );
        }

        /*
         *  Inherit the operator-set node placement from the prior primary row.
         *  Without this a version-bump deploy would reset start_priority /
         *  sched_priority / cpu_core to the schema defaults, collapsing the
         *  launch tiers and forcing a re-run of `yunetas set-start-priorities`.
         */
        json_t *jn_command = json_sprintf(
            "create-yuno id=%s realm_id=%s yuno_role=%s role_version=%s "
            "yuno_name=%s name_version=%s yuno_tag=%s yuno_multiple=%d "
            "start_priority=%d sched_priority=%d cpu_core=%d",
            id,
            realm_id,
            yuno_role,
            new_role_version,
            yuno_name,
            new_name_version,
            SDATA_GET_STR(yuno, "yuno_tag"),
            multiple,
            (int)kw_get_int(gobj, yuno, "start_priority", 5, KW_REQUIRED),
            (int)kw_get_int(gobj, yuno, "sched_priority", 20, KW_REQUIRED),
            (int)kw_get_int(gobj, yuno, "cpu_core", 0, KW_REQUIRED)
        );

        json_t *jn_row = json_object();
        json_object_set_new(jn_row, "command", jn_command);
        json_object_set_new(jn_row, "registered", json_boolean(registered));
        json_array_append_new(jn_rows, jn_row);

        json_decref(binary_found);
        json_decref(config_found);
    }
    json_decref(iter);

    return jn_rows;
}

/***************************************************************************
 *  See find_new_yunos.h
 ***************************************************************************/
PUBLIC json_t *find_new_yunos_preview(
    hgobj gobj,
    json_t *jn_rows,
    json_t *jn_commands,
    int *registered
)
{
    json_t *jn_preview = json_array();
    *registered = 0;

    int idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        const char *command = kw_get_str(gobj, jn_row, "command", "", KW_REQUIRED);
        if(kw_get_bool(gobj, jn_row, "registered", 0, KW_REQUIRED)) {
            (*registered)++;
            json_array_append_new(
                jn_preview,
                json_sprintf("already registered, pending promotion (deactivate-snap): %s", command)
            );
        } else {
            json_array_append_new(jn_preview, json_string(command));
            json_array_append_new(jn_commands, json_string(command));
        }
    }

    return jn_preview;
}

/***************************************************************************
 *  See find_new_yunos.h. Up to 7.28.9 a version that matched nothing gave
 *  the LAST instance: json_array_foreach() leaves its value on the last
 *  element when it ends without a break.
 ***************************************************************************/
PUBLIC json_t *find_binary_version(
    hgobj gobj,
    hgobj gobj_resource,
    const char *role,
    const char *version
)
{
    json_t *iter_find = gobj_list_instances(
        gobj_resource,
        "binaries",
        "",
        json_pack("{s:s}", "id", role), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    json_t *found = NULL;
    int idx; json_t *hs;
    json_array_foreach(iter_find, idx, hs) {
        if(empty_string(version) || strcmp(version, SDATA_GET_STR(hs, "version"))==0) {
            /*
             *  FUTURE we can manage operators like python (>=, =, <=)
             */
            found = hs;
            break;
        }
    }

    json_incref(found);
    JSON_DECREF(iter_find);

    return found;
}

/***************************************************************************
 *  See find_new_yunos.h. Same fix as find_binary_version().
 ***************************************************************************/
PUBLIC json_t *find_configuration_version(
    hgobj gobj,
    hgobj gobj_resource,
    const char *role,
    const char *name,
    const char *version
)
{
    /*
     *  Search with role prefix.
     */
    char with_prefix[NAME_MAX];
    int n = snprintf(with_prefix, sizeof(with_prefix), "%s.%s", role, name);
    if(n < 0 || (size_t)n >= sizeof(with_prefix)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "configuration id too long",
            "role",         "%s", role,
            "name",         "%s", name,
            NULL
        );
        return NULL;
    }

    json_t *iter_find = gobj_list_instances(
        gobj_resource,
        "configurations",
        "",
        json_pack("{s:s}", "id", with_prefix), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    json_t *found = NULL;
    int idx; json_t *hs;
    json_array_foreach(iter_find, idx, hs) {
        if(empty_string(version) || strcmp(version, SDATA_GET_STR(hs, "version"))==0) {
            /*
             *  FUTURE we can manage operators like python (>=, =, <=)
             */
            found = hs;
            break;
        }
    }

    json_incref(found);
    JSON_DECREF(iter_find);

    return found;
}

/***************************************************************************
 *  Does `version` compare in order with the other versions of its topic?
 ***************************************************************************/
PRIVATE BOOL version_compares_in_order(const char *topic_name, const char *version)
{
    if(strcmp(topic_name, "binaries")==0) {
        return yuno_version_has_a_comparable_shape(version);
    }
    if(empty_string(version)) {
        return FALSE;
    }
    BOOL in_number = FALSE;
    for(const char *p = version; *p; p++) {
        if(*p >= '0' && *p <= '9') {
            in_number = TRUE;
        } else if((*p == '.' || *p == '-') && in_number) {
            in_number = FALSE;
        } else {
            return FALSE;
        }
    }
    return in_number;
}

/***************************************************************************
 *  See find_new_yunos.h. Up to 7.34.42 the version written last was the
 *  primary after a reload: `list-binaries` and `list-configs` showed it as
 *  the one in use, and a snap shot then kept it, not the version the yunos
 *  run (up to 7.48.0, the yuno that ran another version did not start under
 *  that snap: "primary binary not found").
 ***************************************************************************/
PUBLIC int save_highest_version_last(
    hgobj gobj,
    hgobj gobj_resource,
    const char *topic_name,
    const char *id,
    const char *version_written,
    char *bf,
    size_t bfsize
)
{
    bf[0] = 0;
    if(!version_compares_in_order(topic_name, version_written)) {
        return 0;
    }

    json_t *instances = gobj_list_instances(
        gobj_resource,
        topic_name,
        "",
        json_pack("{s:s}", "id", id), // filter
        json_pack("{s:b}", "only_id", 1),
        gobj
    );

    const char *highest = NULL;
    int idx; json_t *instance;
    json_array_foreach(instances, idx, instance) {
        const char *version = kw_get_str(gobj, instance, "version", "", 0);
        if(!version_compares_in_order(topic_name, version)) {
            continue;
        }
        if(version_cmp(version, highest? highest : version_written) > 0) {
            highest = version;
        }
    }
    if(!highest) {
        JSON_DECREF(instances)
        return 0;
    }
    snprintf(bf, bfsize, "%s", highest);

    json_t *node = gobj_update_node(
        gobj_resource,
        topic_name,
        json_pack("{s:s, s:s}", "id", id, "version", highest),
        json_pack("{s:b}", "only_id", 1),
        gobj
    );
    if(!node) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_TREEDB,
            "msg",              "%s", "cannot save the highest version again: the next reload can make an older version the primary",
            "topic_name",       "%s", topic_name,
            "id",               "%s", id,
            "version",          "%s", highest,
            "version_written",  "%s", version_written,
            NULL
        );
        JSON_DECREF(instances)
        return -1;
    }
    JSON_DECREF(node)
    JSON_DECREF(instances)
    return 1;
}

/***************************************************************************
 *  See find_new_yunos.h. Two realms on one node with the same service and
 *  yuno_name each get their own, and a client still reaches a service of
 *  another realm when its own realm has none. Up to 7.34.44 it was the
 *  first one of the node, of whatever realm.
 ***************************************************************************/
PUBLIC json_t *find_required_service(
    hgobj gobj,
    hgobj gobj_resource,
    const char *service_,
    const char *realm_id
)
{
    char *service = gbmem_strdup(service_);
    char *service_yuno_name = strchr(service, '.'); // `service` or `service.yuno_name`
    if(service_yuno_name) {
        *service_yuno_name = 0;
        service_yuno_name++; // yuno_name of service required
    }

    json_t *kw_find = json_pack("{s:s}",
        "service", service
    );
    if(service_yuno_name) {
        json_object_set_new(kw_find, "yuno_name", json_string(service_yuno_name));
    }

    json_t *hs = NULL;
    for(int round = 0; round < 2 && !hs; round++) {
        if(round == 0 && empty_string(realm_id)) {
            continue;
        }
        json_t *kw_round = kw_duplicate(gobj, kw_find);
        if(round == 0) {
            json_object_set_new(kw_round, "realm_id", json_string(realm_id));
        }
        json_t *iter_find = gobj_list_nodes(
            gobj_resource,
            "public_services",
            kw_round, // filter
            json_pack("{s:b}", "only_id", 1),
            gobj
        );
        hs = json_incref(json_array_get(iter_find, 0));
        json_decref(iter_find);
    }
    JSON_DECREF(kw_find)
    gbmem_free(service);

    return hs;
}

/***************************************************************************
 *  See find_new_yunos.h. Ports stay unique on the node, whatever the
 *  ranges. Up to 7.34.44 it was the port after the highest port of the
 *  topic, in the agent's range: a port given by hand outside the range
 *  made that fail ("integer not in list"), and the new row got port 0.
 ***************************************************************************/
PUBLIC unsigned choose_service_port(
    hgobj gobj,
    hgobj gobj_resource,
    json_t *hs_realm,
    json_t *jn_agent_range,
    char *why,
    size_t why_size
)
{
    json_t *jn_range = kw_get_dict_value(gobj, hs_realm, "range_ports", 0, 0);
    if(json_array_size(jn_range) == 0) {
        jn_range = jn_agent_range;
    }

    json_t *jn_used = json_object();
    json_t *jn_services = gobj_list_instances(
        gobj_resource,
        "public_services",
        "",
        json_object(),  // filter: every service of the node
        json_pack("{s:b}", "only_id", 1),
        gobj
    );
    int idx; json_t *jn_service;
    json_array_foreach(jn_services, idx, jn_service) {
        char key[16];
        snprintf(key, sizeof(key), "%d", (int)kw_get_int(gobj, jn_service, "port", 0, 0));
        json_object_set_new(jn_used, key, json_true());
    }
    JSON_DECREF(jn_services)

    json_t *jn_sockets = node_listening_sockets(gobj);  // NULL is logged: the services alone then
    const char *inode; json_t *jn_socket;
    json_object_foreach(jn_sockets, inode, jn_socket) {
        char key[16];
        snprintf(key, sizeof(key), "%d", (int)kw_get_int(gobj, jn_socket, "port", 0, 0));
        json_object_set_new(jn_used, key, json_true());
    }
    JSON_DECREF(jn_sockets)

    unsigned port = first_free_port(jn_range, jn_used);
    JSON_DECREF(jn_used)
    if(!port) {
        char *range = json2uglystr(jn_range);
        snprintf(why, why_size, "no free port for a public service in the range %s of realm '%s'",
            range? range : "?",
            kw_get_str(gobj, hs_realm, "id", "", 0)
        );
        GBMEM_FREE(range)
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "No free port for a public service",
            "realm_id",     "%s", kw_get_str(gobj, hs_realm, "id", "", 0),
            "why",          "%s", why,
            NULL
        );
        return 0;
    }
    return port;
}
