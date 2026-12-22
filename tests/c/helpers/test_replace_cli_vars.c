/****************************************************************************
 *          test_replace_cli_vars.c
 *
 *          replace_cli_vars() (gobj-c): $$(file) and ^^(file) of a command
 *          line are the base64 of that local file, and (^^name^^), a
 *          variable of a configuration, is text of the command. Up to
 *          7.34.54 a (^^name^^) was refused as a bad ^^(...).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <yunetas.h>

#define APP "test_replace_cli_vars"

PRIVATE int global_result = 0;

PRIVATE void ok_or_fail(int cond, const char *name)
{
    if(cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        global_result += -1;
    }
}

/***************************************************************************
 *  `expected` NULL: refused, and the comment says why
 ***************************************************************************/
PRIVATE void check(const char *command, const char *expected)
{
    char comment[512] = {0};
    char name[1024];
    gbuffer_t *gbuf = replace_cli_vars(command, comment, sizeof(comment));
    char *s = gbuf? gbuffer_cur_rd_pointer(gbuf) : NULL;
    if(expected) {
        snprintf(name, sizeof(name), "<%s> is <%s>: <%s>", command, expected, s? s : comment);
        ok_or_fail(s && strcmp(s, expected) == 0, name);
    } else {
        snprintf(name, sizeof(name), "<%s> is refused, and says why: <%s>", command, comment);
        ok_or_fail(!s && !empty_string(comment), name);
    }
    GBUFFER_DECREF(gbuf)
}

/***************************************************************************
 *  FILE is a file with "GOOD": R09PRA==
 ***************************************************************************/
PRIVATE void test_replace(const char *file)
{
    char command[PATH_MAX + 256];
    char expected[256];

    check("list-yunos", "list-yunos");
    check("", "");

    snprintf(command, sizeof(command), "x content64=$$(%s) y=1", file);
    check(command, "x content64='R09PRA==' y=1");
    snprintf(command, sizeof(command), "x content64=^^(%s) y=1", file);
    check(command, "x content64='R09PRA==' y=1");
    snprintf(command, sizeof(command), "x a=$$(%s) b=$$(%s)", file, file);
    check(command, "x a='R09PRA==' b='R09PRA=='");

    /*
     *  A variable of a configuration is text
     */
    check("x from=(^^__hostname__^^)@a.com", "x from=(^^__hostname__^^)@a.com");
    check("(^^a^^)", "(^^a^^)");
    check("x (^^a^^)(^^b^^) c", "x (^^a^^)(^^b^^) c");
    snprintf(command, sizeof(command), "x a=(^^v^^) b=$$(%s) c=(^^w^^)", file);
    check(command, "x a=(^^v^^) b='R09PRA==' c=(^^w^^)");
    snprintf(command, sizeof(command), "x a=(^^v^^) b=^^(%s) c=(^^w^^)", file);
    snprintf(expected, sizeof(expected), "x a=(^^v^^) b='R09PRA==' c=(^^w^^)");
    check(command, expected);
    snprintf(command, sizeof(command), "x (^^(%s)", file);
    check(command, "x ('R09PRA=='");

    /*
     *  What is refused, as before
     */
    check("x a$$b", NULL);
    check("x a^^b", NULL);
    check("^^", NULL);
    check("x (^^", NULL);
    check("x (^^^^)", NULL);
    check("x (^^name", NULL);
    check("x (^^name^^", NULL);
    check("x $$(file", NULL);
    check("x $$()", NULL);
    check("x $$(/not/a/file)", NULL);
}

/***************************************************************************
 *
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gbmem_setup(
        0,          // mem_max_block, the default
        0,          // mem_max_system_memory, the default
        FALSE,      // use_own_system_memory
        0,          // mem_min_block
        0           // mem_superblock
    );

    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    gobj_start_up(
        argc,
        argv,
        NULL,   // jn_global_settings
        NULL,   // persistent_attrs
        NULL,   // global_command_parser
        NULL,   // global_stats_parser
        NULL,   // global_authz_checker
        NULL    // global_authentication_parser
    );

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    char file[] = "/tmp/test_replace_cli_vars_XXXXXX";
    int fd = mkstemp(file);
    if(fd < 0 || write(fd, "GOOD", 4) != 4) {
        printf("FAIL cannot write %s\n", file);
        global_result += -1;
    } else {
        test_replace(file);
    }
    if(fd >= 0) {
        close(fd);
        unlink(file);
    }

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("FAIL system memory not free: %lu\n", (unsigned long)get_cur_system_memory());
        print_track_mem();
        global_result += -1;
    }

    printf("\n%s: %s\n", APP, global_result == 0 ? "PASS" : "FAIL");
    return global_result == 0 ? 0 : -1;
}
