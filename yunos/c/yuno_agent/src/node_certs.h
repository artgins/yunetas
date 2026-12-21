/****************************************************************************
 *          node_certs.h
 *
 *          The certificates of the node, for the info-certs command: one
 *          row for each certificate file of a directory, with its dates,
 *          its status, its key and its chain, and the yunos whose
 *          configuration names it.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <time.h>
#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  The certificates of `dir`: one row for each `*.crt` file of it (not of
 *  its subdirectories), sorted by name. The row of `<name>.crt`:
 *
 *      store           `store`, the name given to the directory
 *      name            <name>
 *      path            the path of the certificate
 *      status          valid, expiring (fewer than `warn_days` days left),
 *                      expired, not-yet-valid, unreadable (the file cannot
 *                      be read) or invalid (it holds no certificate);
 *                      missing in a row of add_missing_certs()
 *      days_remaining  whole days to not_after, negative once expired
 *      expires         not_after as a UTC date, YYYY-MM-DD
 *      cn, dns_names, subject, issuer, not_before, not_after, serial,
 *      spki_sha256, certs_in_file
 *                      as ytls_read_cert_file() reads them
 *      self_signed     subject and issuer are the same
 *      key             match, mismatch, none (no `<key_dir>/<name>.key`)
 *                      or unreadable; "" when the certificate is not read
 *      key_path        the path of the key, "" when there is none
 *      chain           there is a `<dir>/<name>.chain`
 *      chain_path      its path, "" when there is none
 *      used_by         [], filled by add_cert_users()
 *      mtime           the time of the last change of the certificate file
 *      error           why the certificate or its key is not read, or ""
 *
 *  Returns the list of rows, or NULL when `dir` cannot be read, with the
 *  reason in `why`. Nothing is logged: the caller says it. The WARNINGs of
 *  ytls_read_cert_file() and ytls_read_key_file() are theirs.
 */
PUBLIC json_t *certs_of_dir(
    hgobj gobj,
    const char *store,
    const char *dir,
    const char *key_dir,
    time_t now,
    json_int_t warn_days,
    char *why,
    size_t why_size
);

/*
 *  `user` is added to the used_by of each row of `jn_rows` whose path, key
 *  path or chain path is a string of `jn_config` (at any depth: a value of
 *  `__json_config_variables__` counts). Once per row.
 */
PUBLIC void add_cert_users(
    json_t *jn_rows,        // not owned
    json_t *jn_config,      // not owned
    const char *user
);

/*
 *  A row with status `missing` for each certificate that `jn_config` names
 *  in a string and that is not on disk: a path `<dir>/<name>.crt` of the
 *  top of `dir` (the store `store`). `user` is in its used_by, once. The
 *  row of a file that is there is not touched.
 */
PUBLIC void add_missing_certs(
    json_t *jn_rows,        // not owned
    json_t *jn_config,      // not owned
    const char *user,
    const char *store,
    const char *dir
);

#ifdef __cplusplus
}
#endif
