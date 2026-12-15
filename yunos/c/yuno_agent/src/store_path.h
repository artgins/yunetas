/****************************************************************************
 *          store_path.h
 *
 *          The paths of /yuneta/store that delete-store and check-store
 *          take: where a path ends up, whether it walks through a link,
 *          which yunos own it, and which processes have a file open
 *          under it.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  Write in `bf` the absolute path of `path` in the store `store_dir`
 *  ("/yuneta/store"): `path` is relative to it, or absolute inside it.
 *  Refused, NULL and *jn_comment (yours) says why: an empty path, a
 *  segment that is empty, "." or "..", fewer than `min_depth` segments
 *  below the store, a path that does not fit. Nothing on disk is looked
 *  at: see store_path_walk().
 */
PUBLIC char *store_path_resolve(
    char *bf,
    size_t bfsize,
    const char *store_dir,
    const char *path,
    int min_depth,
    json_t **jn_comment
);

/*
 *  Walk `abs_path` from `store_dir` down, with lstat(): 0 when every
 *  component is a directory and none is a symbolic link, 1 when a
 *  component does not exist (nothing there), -1 when one is a link or no
 *  directory (*jn_comment, yours, says which).
 */
PUBLIC int store_path_walk(
    const char *store_dir,
    const char *abs_path,
    json_t **jn_comment
);

/*
 *  TRUE when the first segment of `rel_path` (the path relative to the
 *  store) is a directory of the agents and the node, never a store of a
 *  yuno: agent, certs, packages, backups.
 */
PUBLIC BOOL store_path_is_reserved(const char *rel_path);

/*
 *  The yunos that own `rel_path` (the path relative to the store), from
 *  `jn_yunos` (not owned), a list of yuno records ({id, realm_id,
 *  yuno_role, yuno_name, ...}, realm_id a string or the list of the
 *  agent's treedb). A yuno owns it in two cases, each one at its place:
 *  - the store of its realm, <service>/<owner>/<realm_id>/...: the third
 *    segment is its realm_id, and the second one the owner of that realm
 *    in `jn_realm_owners` ({realm_id: realm_owner}, not owned);
 *  - a store of its own: a segment below the first one starts with
 *    "<yuno_role>^<yuno_name>" and goes on with nothing, '-', '.' or '_'
 *    (queues/gate_msgs2/gate_central^2120-0).
 *  Returns the list of their records (yours), empty when none owns it.
 */
PUBLIC json_t *store_path_owners(
    const char *rel_path,
    json_t *jn_yunos,
    json_t *jn_realm_owners
);

/*
 *  The processes of the user `uid` that have a file open under
 *  `abs_path`, read from `proc_dir` ("/proc"): [{pid, name, file}], one
 *  entry per process (yours). A process that ends while it is read is
 *  left out.
 */
PUBLIC json_t *store_path_open_by(
    const char *proc_dir,
    uid_t uid,
    const char *abs_path
);

#ifdef __cplusplus
}
#endif
