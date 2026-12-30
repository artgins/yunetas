/****************************************************************************
 *          test_json_config_file.c
 *
 *          json_config() (gobj-c) and its files of configuration:
 *          `--config-file` of every yuno. A file is read to its end
 *          whatever it is: a regular file of any size, or a pipe, which has
 *          no size to ask for (`--config-file=<(...)` of a shell). Up to
 *          7.44.5 a pipe overflowed the heap: its size was the -1 of
 *          ftell(). What cannot be read (a directory) is said, and the
 *          configuration goes on without it when the caller asked for that
 *          (PEF_CONTINUE).
 *
 *          And json_print_refcounts() of a NULL: -1, not a crash.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <yunetas.h>

#define APP "test_json_config_file"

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
 *  A configuration of exactly `size` bytes. It is yours (gbmem_free)
 ***************************************************************************/
PRIVATE char *make_config(size_t size)
{
    const char *head = "{\"global\": {\"text\": \"";
    const char *tail = "\", \"last\": 7}}";
    char *text = gbmem_malloc(size + 1);
    memset(text, 'x', size);
    memcpy(text, head, strlen(head));
    memcpy(text + size - strlen(tail), tail, strlen(tail));
    text[size] = 0;
    return text;
}

/***************************************************************************
 *  The configuration of `path` over a fixed one is whole
 ***************************************************************************/
PRIVATE BOOL config_is_whole(const char *path, const char *text)
{
    json_t *jn_expected = json_loads(text, 0, NULL);
    json_object_set_new(jn_expected, "fixed", json_true());

    json_t *jn_config = json_config(
        FALSE,
        FALSE,
        "{\"fixed\": true}",
        NULL,
        path,
        NULL,
        PEF_CONTINUE
    );
    BOOL ok = jn_expected && json_equal(jn_config, jn_expected);
    JSON_DECREF(jn_config)
    JSON_DECREF(jn_expected)
    return ok;
}

/***************************************************************************
 *  The sizes around a block of the reader, and some blocks
 ***************************************************************************/
PRIVATE void test_regular_file(const char *file)
{
    size_t sizes[] = {
        100, 16*1024 - 2, 16*1024 - 1, 16*1024, 16*1024 + 1, 32*1024 - 1, 32*1024, 100*1000
    };
    for(size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
        char name[80];
        char *text = make_config(sizes[i]);
        FILE *f = fopen(file, "w");
        BOOL ok = f && fwrite(text, 1, sizes[i], f) == sizes[i];
        if(f) {
            fclose(f);
        }
        snprintf(name, sizeof(name), "a file of %zu bytes is read whole", sizes[i]);
        ok_or_fail(ok && config_is_whole(file, text), name);
        gbmem_free(text);
    }
}

/***************************************************************************
 *  As the <(...) of a shell: /dev/fd/<n>, the end of a pipe
 ***************************************************************************/
PRIVATE void test_pipe(void)
{
    size_t sizes[] = {100, 16*1024 - 1, 100*1000};
    for(size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
        char name[80];
        char path[80];
        int fds[2];
        char *text = make_config(sizes[i]);
        if(pipe(fds) < 0) {
            ok_or_fail(FALSE, "a pipe is made");
            gbmem_free(text);
            continue;
        }
        fflush(stdout);
        pid_t pid = fork();
        if(pid == 0) {
            close(fds[0]);
            size_t written = 0;
            while(written < sizes[i]) {
                ssize_t n = write(fds[1], text + written, sizes[i] - written);
                if(n <= 0) {
                    _exit(1);
                }
                written += (size_t)n;
            }
            _exit(0);
        }
        close(fds[1]);

        snprintf(path, sizeof(path), "/dev/fd/%d", fds[0]);
        snprintf(name, sizeof(name), "a pipe with %zu bytes is read whole", sizes[i]);
        ok_or_fail(pid > 0 && config_is_whole(path, text), name);

        close(fds[0]);
        if(pid > 0) {
            waitpid(pid, NULL, 0);
        }
        gbmem_free(text);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gbmem_setup(
        0,          // mem_max_block, the default
        0           // mem_max_system_memory, the default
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

    char file[] = "/tmp/test_json_config_file_XXXXXX";
    int fd = mkstemp(file);
    if(fd < 0) {
        printf("FAIL cannot write %s\n", file);
        global_result += -1;
    } else {
        close(fd);
        test_regular_file(file);
        unlink(file);
    }
    test_pipe();
    ok_or_fail(config_is_whole("/tmp", "{}"), "a directory is no configuration, and is no crash");
    ok_or_fail(json_print_refcounts(NULL, 0) == -1, "json_print_refcounts() of a NULL answers -1");

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("FAIL system memory not free: %lu\n", (unsigned long)get_cur_system_memory());
        print_track_mem();
        global_result += -1;
    }

    printf("\n%s: %s\n", APP, global_result == 0 ? "PASS" : "FAIL");
    return global_result == 0 ? 0 : -1;
}
