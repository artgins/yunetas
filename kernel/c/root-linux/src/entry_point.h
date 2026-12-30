/****************************************************************************
 *          entry_point.c
 *
 *          Entry point for yunos (yuneta daemons).
 *
 *          Copyright (c) 2014-2015 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/*********************************************************************
 *  Prototypes
 *********************************************************************/
/*
 *  Yuneta setup function.
 */
PUBLIC int yuneta_setup(
    const persistent_attrs_t    *persistent_attrs,      // default internal dbsimple
    json_function_fn            command_parser,         // default internal command_parser
    json_function_fn            stats_parser,           // default internal stats_parser
    authorization_checker_fn    authz_checker,          // default Monoclass C_AUTHZ
    authentication_parser_fn    authentication_parser,  // default Monoclass C_AUTHZ
    size_t                      mem_max_block,
    size_t                      mem_max_system_memory
);

/*
 *  Run the yuno. In the foreground (not --start) it returns, at the end:
 *  -1 when the end audit of the memory (print_track_mem(), with
 *  CONFIG_DEBUG_TRACK_MEMORY) finds blocks still busy after gobj_end()
 *  and cleaning_fn(), so a test whose yuno leaks, or that holds a block
 *  across the end, fails even when it frees it later; else the result of
 *  its start up (0).
 */
PUBLIC int yuneta_entry_point(int argc, char *argv[],
    const char *APP_NAME,
    const char *APP_VERSION,
    const char *APP_SUPPORT,
    const char *APP_DOC,
    const char *APP_DATETIME,
    const char *fixed_config,
    const char *variable_config,
    int (*register_yuno_and_more)(void), // HACK This function is executed on yunetas environment (mem, log, paths) BEFORE creating the yuno
    void (*cleaning_fn)(void) // HACK This function is executed after free all yuneta resources
);

/*
 *  For TEST: end the yuno in `seconds`, only if not running as daemon.
 *  yuneta_entry_point() returns -1 then: a test that does not end is a test that fails.
 */
PUBLIC void set_auto_kill_time(int seconds);

/*
 *  TRUE when the process was launched with --start, i.e. it runs under the
 *  ydaemon watcher. FALSE for a plain foreground process: a CLI utility, a
 *  test, a yuno run by hand. Signal policy depends on it — see the SIGTERM
 *  case in c_yuno.c.
 */
PUBLIC BOOL yuneta_is_daemon(void);

PUBLIC json_t *yuneta_json_config(void); // It's NOT yours

/*
 *  How this binary was built, taken at its link (tools/cmake/build_facts.cmake):
 *  compiler, build_type, static, glibc, tls, debug, sdk_commit, sdk_dirty,
 *  project_commit, project_dirty. An empty dict in a binary with no facts.
 */
PUBLIC json_t *yuneta_build_facts(void); // It's yours

#ifdef __cplusplus
}
#endif
