/***********************************************************************
 *          c_document_source.c
 *          Document_source GClass.
 *
 *          Bring the documents of a source (a git repository, or a directory
 *          of the node) to memory.
 *
 *          EV_READ_SOURCE {commit, digests} asks for one read: `commit` and
 *          `digests` ({path: digest}) are what the host has already. The end
 *          always comes, and only once, in EV_SOURCE_READ:
 *
 *              result      "" when the read is good, else its cause:
 *                          bad-config, no-memory-directory, no-git, no-branch,
 *                          fetch-failed, git-failed, too-big, timeout,
 *                          job-error, directory-failed
 *              comment     what git said, for a person
 *              unchanged   true: nothing is new, and there is no more to read
 *              commit      the commit that was read ("" in a directory)
 *              paths       {path: digest} of every document of the source now
 *              documents   [{path, digest, changed_at, content}], the ones that
 *                          the host does not have, or has with another digest.
 *                          changed_at is 0 when its date is not known
 *              skipped     [{path, cause}] not served: too-big, not-text
 *
 *          A git repository never touches the disk in clear. git runs in a
 *          process of its own (the yuno must not wait for a remote), in a
 *          directory of a memory file system (`memory_path`), with a bare
 *          clone: the files of the repository are never written by their
 *          names, so there is no link to follow and no path to escape from.
 *          git writes the list of the last commit, this gclass chooses in it
 *          (regular files, `include`, `exclude`), git writes their contents
 *          in one file, and the directory is removed. Two steps, two scripts:
 *
 *              ST_IDLE -> ST_FETCHING -> ST_READING_CONTENTS -> ST_IDLE
 *
 *          The files come from the last commit alone. When each one changed is
 *          in the commits before it: `history_commits` of them are brought in a
 *          second clone, with the names of the files and no content.
 *
 *          A directory of the node is read at once. Its files stay where they
 *          are, in clear.
 *
 *          The arguments of git come from the configuration only, and with
 *          the characters that valid_url(), valid_branch() and safe_path()
 *          let pass: nothing that a client sends gets here.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <linux/magic.h>

#include "document_paths.h"
#include "c_document_source.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define COMMENT_MAX     300     // of what git said, the part that is told
#define SCRIPT_MAX      (16*1024)

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void finish_read(hgobj gobj, const char *result, const char *comment);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag--------default-----description---------- */
SDATA (DTP_STRING,      "type",                 SDF_RD,     "git",      "git: the last commit of a branch of a repository. directory: a directory of this node, read where it is"),
SDATA (DTP_STRING,      "url",                  SDF_RD,     "",         "git: the repository, as git@host:owner/name.git, ssh://, https:// (with no user nor token in it) or file:///"),
SDATA (DTP_STRING,      "branch",               SDF_RD,     "main",     "git: the branch"),
SDATA (DTP_STRING,      "ssh_key_file",         SDF_RD,     "",         "git by ssh: the path of the private key, one that can only read this repository (a deploy key). A path, never the key. Empty: the keys of the user of the yuno"),
SDATA (DTP_STRING,      "ssh_known_hosts_file", SDF_RD,     "",         "git by ssh: the file with the key of the server, which must be known before the first read. Empty: the known_hosts of the user of the yuno"),
SDATA (DTP_STRING,      "directory",            SDF_RD,     "",         "directory: the absolute path"),
SDATA (DTP_LIST,        "include",              SDF_RD,     "[\"*.md\"]", "Patterns of the documents to serve. With no / it is for the name, in any directory (*.md). With / it is for the whole path, and * goes through directories (docs/*.md). With / first it is for the path from the root, and * stays in its directory (/*.md)"),
SDATA (DTP_LIST,        "exclude",              SDF_RD,     "[]",       "Patterns of what is not served although `include` takes it. Hidden files and directories are never served"),
SDATA (DTP_STRING,      "memory_path",          SDF_RD,     "/dev/shm", "git: the memory file system (tmpfs) where a repository is for the seconds of its read. Another file system is refused: the documents would be in clear on the disk"),
SDATA (DTP_INTEGER,     "net_timeout",          SDF_RD,     "60",       "git: seconds of each request to the remote"),
SDATA (DTP_INTEGER,     "history_commits",      SDF_RD,     "1000",     "git: the last commits that are looked at for the date of each document. One that did not change in them has the date of the oldest. 0: none, and the date of a document is when its change was read"),
SDATA (DTP_INTEGER,     "max_documents",        SDF_RD,     "5000",     "Most documents of the source: with more, the read fails"),
SDATA (DTP_INTEGER,     "max_document_size",    SDF_RD,     "4194304",  "Bytes of the biggest document, a bigger one is skipped"),
SDATA (DTP_INTEGER,     "max_source_size",      SDF_RD,     "67108864", "Bytes of the biggest download, and of all the contents of one read: with more, the read fails"),
SDATA (DTP_POINTER,     "user_data",            0,          0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",           0,          0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",           0,          0,          "subscriber of output-events. If it's null then subscriber is the parent."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_READ = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"read",        "Trace the steps of a read, and what its scripts print. Never a content"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj gobj_pty;
    json_t *digests;        // {path: digest} that the host has
    json_t *paths;          // {path: digest} of the source now
    json_t *documents;      // [{path, digest, content}] to give
    json_t *wanted;         // [{path, digest}] whose content is asked to git, in the order asked
    json_t *skipped;        // [{path, cause}]
    json_t *dates;          // {path: changed_at} of `wanted`
    char known_commit[NAME_MAX];
    char commit[NAME_MAX];
    BOOL timed_out;
} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->digests)
    JSON_DECREF(priv->paths)
    JSON_DECREF(priv->documents)
    JSON_DECREF(priv->wanted)
    JSON_DECREF(priv->skipped)
    JSON_DECREF(priv->dates)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 *  A read in course ends with its terminal: see ac_tty_close()
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    if(priv->gobj_pty && gobj_is_running(priv->gobj_pty)) {
        gobj_stop(priv->gobj_pty);
    }

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  An absolute path that can go in a script as it is
 ***************************************************************************/
PRIVATE BOOL safe_path(const char *path)
{
    if(empty_string(path) || path[0] != '/' || strlen(path) >= PATH_MAX || strstr(path, "/../")) {
        return FALSE;
    }
    return path[strspn(path,
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/._+@:=,^-")] == 0;
}

/***************************************************************************
 *  A https url with a user is refused: a token would be in a configuration
 ***************************************************************************/
PRIVATE BOOL valid_url(const char *url)
{
    if(empty_string(url) || url[0] == '-' || strlen(url) >= PATH_MAX) {
        return FALSE;
    }
    if(url[strspn(url,
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/._+@:~-")] != 0) {
        return FALSE;
    }
    if(strncmp(url, "https://", 8)==0) {
        return strchr(url, '@')? FALSE : TRUE;
    }
    if(strncmp(url, "ssh://", 6)==0 || strncmp(url, "file:///", 8)==0) {
        return TRUE;
    }
    const char *at = strchr(url, '@');
    const char *colon = strchr(url, ':');
    return at && colon && at < colon && colon[1] != '/' && !strstr(url, "::");
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL valid_branch(const char *branch)
{
    if(empty_string(branch) || branch[0] == '-' || branch[0] == '/' ||
            strlen(branch) >= NAME_MAX || strstr(branch, "..")) {
        return FALSE;
    }
    return branch[strspn(branch,
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/._-")] == 0;
}

/***************************************************************************
 *  What is wrong in the configuration of this source, NULL when nothing is
 ***************************************************************************/
PRIVATE const char *fault_of_config(hgobj gobj)
{
    const char *limits[] = {
        "net_timeout", "max_documents", "max_document_size", "max_source_size", 0
    };
    for(int i=0; limits[i]; i++) {
        if(gobj_read_integer_attr(gobj, limits[i]) <= 0) {
            return "net_timeout, max_documents, max_document_size and max_source_size must be greater than 0";
        }
    }

    if(gobj_read_integer_attr(gobj, "history_commits") < 0) {
        return "history_commits must be 0 or greater";
    }

    const char *type = gobj_read_str_attr(gobj, "type");
    if(strcmp(type, "directory")==0) {
        return safe_path(gobj_read_str_attr(gobj, "directory"))?
            NULL : "directory must be an absolute path, with no spaces nor quotes";
    }
    if(strcmp(type, "git")!=0) {
        return "type must be git or directory";
    }
    if(!valid_url(gobj_read_str_attr(gobj, "url"))) {
        return "url must be git@host:owner/name.git, ssh://, https:// with no user in it, or file:///";
    }
    if(!valid_branch(gobj_read_str_attr(gobj, "branch"))) {
        return "branch is not a name of a branch";
    }
    if(!safe_path(gobj_read_str_attr(gobj, "memory_path"))) {
        return "memory_path must be an absolute path, with no spaces nor quotes";
    }
    const char *files[] = {"ssh_key_file", "ssh_known_hosts_file", 0};
    for(int i=0; files[i]; i++) {
        const char *path = gobj_read_str_attr(gobj, files[i]);
        if(!empty_string(path) && !safe_path(path)) {
            return "ssh_key_file and ssh_known_hosts_file must be absolute paths, with no spaces nor quotes";
        }
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_served(hgobj gobj, const char *path)
{
    return path_is_served(
        gobj_read_json_attr(gobj, "include"), gobj_read_json_attr(gobj, "exclude"), path
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void skip_document(hgobj gobj, const char *path, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_del(priv->paths, path);
    json_array_append_new(priv->skipped, json_pack("{s:s, s:s}",
        "path", path,
        "cause", cause
    ));
}

/***************************************************************************
 *  A document to give, or to skip when it is not text
 ***************************************************************************/
PRIVATE void add_document(
    hgobj gobj,
    const char *path,
    const char *digest,
    json_int_t changed_at,
    const char *content,
    size_t size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_content = memchr(content, 0, size)? NULL : json_stringn(content, size);
    if(!jn_content) {
        skip_document(gobj, path, "not-text");
        return;
    }
    json_array_append_new(priv->documents, json_pack("{s:s, s:s, s:I, s:o}",
        "path", path,
        "digest", digest,
        "changed_at", changed_at,
        "content", jn_content
    ));
}

/***************************************************************************
 *  The directory of the read in the memory file system. Its name is of
 *  this source alone, so what a yuno that died left is found and removed.
 ***************************************************************************/
PRIVATE char *memory_directory(hgobj gobj, char *bf, size_t bfsize)
{
    char name[NAME_MAX];
    int n = snprintf(name, sizeof(name), "%s-%s-%s-%s",
        gobj_yuno_role(), gobj_yuno_realm_id(), gobj_yuno_name(), gobj_name(gobj)
    );
    if(n < 0 || n >= (int)sizeof(name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The name of the memory directory of a source does not fit",
            "source",       "%s", gobj_name(gobj),
            NULL
        );
        return NULL;
    }
    for(char *c = name; *c; c++) {
        if(*c == '/') {
            *c = '_';
        }
    }
    return build_path(bf, bfsize, gobj_read_str_attr(gobj, "memory_path"), name, NULL);
}

/***************************************************************************
 *  Remove the directory of the read, if it is there and it is of this user
 ***************************************************************************/
PRIVATE int remove_memory_directory(hgobj gobj)
{
    char path[PATH_MAX];
    if(!memory_directory(gobj, path, sizeof(path))) {
        return -1;  // Error already logged
    }
    struct stat st;
    if(lstat(path, &st) < 0) {
        return 0;
    }
    if(!S_ISDIR(st.st_mode) || st.st_uid != geteuid()) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The memory directory of a source is not a directory of this user",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    return rmrdir(path);    // Error already logged
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int make_memory_directory(hgobj gobj)
{
    const char *memory_path = gobj_read_str_attr(gobj, "memory_path");
    struct statfs fs;
    if(statfs(memory_path, &fs) < 0 || (fs.f_type != TMPFS_MAGIC && fs.f_type != RAMFS_MAGIC)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "memory_path is not a memory file system: no repository is downloaded to a disk",
            "memory_path",  "%s", memory_path,
            NULL
        );
        return -1;
    }
    char path[PATH_MAX];
    if(remove_memory_directory(gobj) < 0 || !memory_directory(gobj, path, sizeof(path))) {
        return -1;  // Error already logged
    }
    if(mkdir(path, 0700) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot make the memory directory of a source",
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
 *  The bytes of a file, never through a link. NULL with `cause`:
 *  "too-big", or "" when it cannot be read. Nothing is logged here.
 ***************************************************************************/
PRIVATE gbuffer_t *read_file(const char *path, json_int_t max_size, const char **cause)
{
    *cause = "";
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if(fd < 0) {
        return NULL;
    }
    struct stat st;
    if(fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return NULL;
    }
    if(st.st_size > max_size) {
        close(fd);
        *cause = "too-big";
        return NULL;
    }
    gbuffer_t *gbuf = gbuffer_create((size_t)st.st_size + 1, (size_t)st.st_size + 1);
    size_t left = (size_t)st.st_size;
    while(gbuf && left > 0) {
        ssize_t n = read(fd, gbuffer_cur_wr_pointer(gbuf), left);
        if(n < 0 && errno == EINTR) {
            continue;
        }
        if(n <= 0) {
            GBUFFER_DECREF(gbuf)    // cut while it was read
            break;
        }
        gbuffer_set_wr(gbuf, gbuffer_totalbytes(gbuf) + (size_t)n);
        left -= (size_t)n;
    }
    close(fd);
    return gbuf;
}

/***************************************************************************
 *  A file that a script wrote in the memory directory
 ***************************************************************************/
PRIVATE gbuffer_t *read_memory_file(hgobj gobj, const char *filename)
{
    char directory[PATH_MAX];
    char path[PATH_MAX];
    if(!memory_directory(gobj, directory, sizeof(directory)) ||
            !build_path(path, sizeof(path), directory, filename, NULL)) {
        return NULL;    // Error already logged
    }
    const char *cause;
    return read_file(path, gobj_read_integer_attr(gobj, "max_source_size"), &cause);
}

/***************************************************************************
 *  The first line of a file that a script wrote, "" when there is none
 ***************************************************************************/
PRIVATE void read_memory_line(hgobj gobj, const char *filename, char *bf, size_t bfsize)
{
    bf[0] = 0;
    gbuffer_t *gbuf = read_memory_file(gobj, filename);
    if(!gbuf) {
        return;
    }
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    size_t i = 0;
    while(i < len && i < bfsize - 1 && (unsigned char)p[i] >= ' ' && p[i] != 127) {
        bf[i] = p[i];
        i++;
    }
    bf[i] = 0;
    GBUFFER_DECREF(gbuf)
}

/***************************************************************************
 *  What git said, in one line for a person
 ***************************************************************************/
PRIVATE void read_git_comment(hgobj gobj, char *bf, size_t bfsize)
{
    bf[0] = 0;
    gbuffer_t *gbuf = read_memory_file(gobj, "error");
    if(!gbuf) {
        return;
    }
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    size_t i = 0;
    while(i < len && i < bfsize - 1) {
        unsigned char c = (unsigned char)p[i];
        bf[i++] = (c >= ' ' && c < 127)? (char)c : ' ';
    }
    bf[i] = 0;
    left_justify(bf);
    GBUFFER_DECREF(gbuf)
}

/***************************************************************************
 *  What the two scripts have in common. Nothing of a configuration of git
 *  is read: a hook or an alias of the user would run.
 ***************************************************************************/
PRIVATE int write_script_header(hgobj gobj, gbuffer_t *gbuf)
{
    char directory[PATH_MAX];
    if(!memory_directory(gobj, directory, sizeof(directory))) {
        return -1;  // Error already logged
    }
    if(!safe_path(directory)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The names of this yuno cannot go in a script",
            "path",         "%s", directory,
            NULL
        );
        return -1;
    }
    gbuffer_printf(gbuf,
        "#!/bin/bash\n"
        "#   Bring the source '%s' to memory (doccenter)\n"
        "umask 0077\n"
        "export LC_ALL=C PATH='/usr/local/bin:/usr/bin:/bin'\n"
        "export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null GIT_TEMPLATE_DIR=\n"
        "export GIT_TERMINAL_PROMPT=0 SSH_ASKPASS_REQUIRE=never GIT_NO_LAZY_FETCH=1\n"
        "export GIT_ALLOW_PROTOCOL=ssh:https:file\n"
        "export GIT_HTTP_LOW_SPEED_LIMIT=1000 GIT_HTTP_LOW_SPEED_TIME=30\n"
        "ulimit -f %lld\n"
        "cd '%s' || exit 1\n"
        "end() { printf '%%s\\n' \"$1\" > result.new; mv result.new result; exit 0; }\n",
        gobj_name(gobj),
        (long long)(gobj_read_integer_attr(gobj, "max_source_size") / 1024 + 1),
        directory
    );
    return 0;
}

/***************************************************************************
 *  `git clone` brings one commit, and no file bigger than a document can be.
 *  The marks of a partial clone are removed: git would go to the remote for
 *  each file that it did not bring.
 ***************************************************************************/
PRIVATE int write_fetch_script(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(write_script_header(gobj, gbuf) < 0) {
        return -1;  // Error already logged
    }
    const char *key = gobj_read_str_attr(gobj, "ssh_key_file");
    const char *known_hosts = gobj_read_str_attr(gobj, "ssh_known_hosts_file");
    gbuffer_printf(gbuf,
        "export GIT_SSH_COMMAND='ssh -F /dev/null -o BatchMode=yes -o ConnectTimeout=15 -o StrictHostKeyChecking=yes"
    );
    if(!empty_string(key)) {
        gbuffer_printf(gbuf, " -o IdentitiesOnly=yes -i %s", key);
    }
    if(!empty_string(known_hosts)) {
        gbuffer_printf(gbuf, " -o UserKnownHostsFile=%s", known_hosts);
    }
    gbuffer_printf(gbuf,
        "'\n"
        "URL='%s' BRANCH='%s' KNOWN='%s' NET=%d MAX=%lld HISTORY=%lld\n",
        gobj_read_str_attr(gobj, "url"),
        gobj_read_str_attr(gobj, "branch"),
        priv->known_commit,
        (int)gobj_read_integer_attr(gobj, "net_timeout"),
        (long long)gobj_read_integer_attr(gobj, "max_document_size") + 1,
        (long long)gobj_read_integer_attr(gobj, "history_commits")
    );
    gbuffer_append_string(gbuf,
        "remote() {\n"
        "    timeout -k 5 \"$NET\" git \"$@\" 2> error\n"
        "    local RC=$?\n"
        "    if [ $RC -eq 124 ] || [ $RC -eq 137 ]; then end timeout; fi\n"
        "    if grep -q 'signal 25\\|File too large' error; then end too-big; fi\n"
        "    return $RC\n"
        "}\n"
        "command -v git > /dev/null || end no-git\n"
        "remote ls-remote --exit-code -- \"$URL\" \"refs/heads/$BRANCH\" > head\n"
        "RC=$?\n"
        "if [ $RC -eq 2 ]; then end no-branch; fi\n"
        "if [ $RC -ne 0 ]; then end fetch-failed; fi\n"
        "read -r COMMIT REST < head\n"
        "if [ \"$COMMIT\" = \"$KNOWN\" ]; then end unchanged; fi\n"
        "remote clone --quiet --bare --depth 1 --single-branch --no-tags --filter=blob:limit=\"$MAX\""
            " --branch \"$BRANCH\" -- \"$URL\" repository > /dev/null || end fetch-failed\n"
        "cd repository || end git-failed\n"
        "git config --unset-all remote.origin.promisor\n"
        "git config --unset-all remote.origin.partialclonefilter\n"
        "git config --unset-all extensions.partialclone\n"
        "cd ..\n"
        "git -C repository rev-parse --verify HEAD > commit 2> error || end git-failed\n"
        "git -C repository ls-tree -r -z --full-tree HEAD > tree 2> error || end git-failed\n"
        "if [ \"$HISTORY\" -gt 0 ]; then\n"
        "    remote clone --quiet --bare --depth \"$HISTORY\" --single-branch --no-tags --filter=blob:none"
                " --branch \"$BRANCH\" -- \"$URL\" history > /dev/null || end fetch-failed\n"
        "    git -C history log --format=%x00%ct --name-only --no-renames -z HEAD > dates 2> error"
                " || end git-failed\n"
        "fi\n"
        "end done\n"
    );
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int write_contents_script(hgobj gobj, gbuffer_t *gbuf)
{
    if(write_script_header(gobj, gbuf) < 0) {
        return -1;  // Error already logged
    }
    gbuffer_append_string(gbuf,
        "rm -f result\n"
        "git -C repository cat-file --batch < wanted > contents 2> error\n"
        "if [ $? -ne 0 ]; then\n"
        "    if [ \"$(stat -c %s contents)\" -ge $(( $(ulimit -f) * 1024 )) ]; then end too-big; fi\n"
        "    end git-failed\n"
        "fi\n"
        "end done\n"
    );
    return 0;
}

/***************************************************************************
 *  Write a file with exactly these bytes, of this user alone
 ***************************************************************************/
PRIVATE int write_private_file(hgobj gobj, const char *path, gbuffer_t *gbuf, mode_t mode)
{
    unlink(path);
    int fd = open(path, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, mode);
    size_t len = gbuffer_leftbytes(gbuf);
    BOOL written = fd >= 0 && fchmod(fd, mode) == 0 &&
        write(fd, gbuffer_cur_rd_pointer(gbuf), len) == (ssize_t)len;
    int last_errno = errno;
    if(fd >= 0 && close(fd) < 0) {
        last_errno = errno;
        written = FALSE;
    }
    if(!written) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write a file of the read of a source",
            "path",         "%s", path,
            "errno",        "%d", last_errno,
            "serrno",       "%s", strerror(last_errno),
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Run one of the two scripts in a process of its own. Its end comes with
 *  EV_TTY_CLOSE. The script has no document in it, and it is not in the
 *  memory directory: that file system can refuse to execute (noexec).
 ***************************************************************************/
PRIVATE int run_script(
    hgobj gobj,
    const char *step,
    int (*write_script)(hgobj gobj, gbuffer_t *gbuf),
    json_int_t seconds
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char filename[NAME_MAX];
    char path[PATH_MAX];
    snprintf(filename, sizeof(filename), "%s-%s.sh", gobj_name(gobj), step);
    if(!yuneta_realm_file(path, sizeof(path), "temp", filename, TRUE)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "No directory for the script of a source",
            "filename",     "%s", filename,
            NULL
        );
        return -1;
    }
    gbuffer_t *gbuf = gbuffer_create(4*1024, SCRIPT_MAX);
    int ret = gbuf? write_script(gobj, gbuf) : -1;
    if(ret == 0) {
        ret = write_private_file(gobj, path, gbuf, 0700);
    }
    GBUFFER_DECREF(gbuf)
    if(ret < 0) {
        return -1;  // Error already logged
    }

    hgobj gobj_pty = gobj_create_volatil(
        step,
        C_PTY,
        json_pack("{s:s, s:i, s:i}",
            "process", path,
            "rows", 10,
            "cols", 300
        ),
        gobj
    );
    if(!gobj_pty) {
        return -1;  // Error already logged
    }
    priv->gobj_pty = gobj_pty;
    set_timeout(priv->timer, seconds * 1000);
    if(gobj_start(gobj_pty) < 0) {
        EXEC_AND_RESET(gobj_destroy, priv->gobj_pty)
        clear_timeout(priv->timer);
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  `<mode> <type> <digest>\t<path>\0` for each file of the commit. Only a
 *  regular file is a document: a link (120000) and a submodule (160000)
 *  are not. Return -1 when there are too many.
 ***************************************************************************/
PRIVATE int read_tree(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t max_documents = gobj_read_integer_attr(gobj, "max_documents");
    char *p = gbuffer_cur_rd_pointer(gbuf);
    char *end = p + gbuffer_leftbytes(gbuf);
    while(p < end) {
        char *nul = memchr(p, 0, (size_t)(end - p));
        if(!nul) {
            break;
        }
        char *entry = p;
        p = nul + 1;

        char *tab = strchr(entry, '\t');
        if(!tab || (strncmp(entry, "100644 blob ", 12)!=0 && strncmp(entry, "100755 blob ", 12)!=0)) {
            continue;
        }
        *tab = 0;
        const char *digest = entry + 12;
        const char *path = tab + 1;
        if(!is_served(gobj, path)) {
            continue;
        }
        json_t *jn_digest = json_string(digest);
        if(json_object_set_new(priv->paths, path, jn_digest) < 0) {
            continue;   // the name is not UTF-8
        }
        if((json_int_t)json_object_size(priv->paths) > max_documents) {
            return -1;
        }
        const char *known = json_string_value(json_object_get(priv->digests, path));
        if(!known || strcmp(known, digest)!=0) {
            json_array_append_new(priv->wanted, json_pack("{s:s, s:s}",
                "path", path,
                "digest", digest
            ));
        }
    }
    return 0;
}

/***************************************************************************
 *  The date of the last commit that changed each wanted document. git writes
 *  the commits from the last to the first, each one as \0<date>\0 and, when it
 *  has files, \n<path>\0<path>\0...
 ***************************************************************************/
PRIVATE void read_dates(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_wanted_paths = json_object();
    size_t idx; json_t *jn_wanted;
    json_array_foreach(priv->wanted, idx, jn_wanted) {
        json_object_set_new(
            jn_wanted_paths, json_string_value(json_object_get(jn_wanted, "path")), json_true()
        );
    }

    enum {IN_NAMES, IN_DATE, IN_FIRST_NAME} at = IN_NAMES;
    json_int_t date = 0;
    char *p = gbuffer_cur_rd_pointer(gbuf);
    char *end = p + gbuffer_leftbytes(gbuf);
    while(p < end) {
        char *nul = memchr(p, 0, (size_t)(end - p));
        if(!nul) {
            break;
        }
        const char *entry = p;
        p = nul + 1;
        if(*entry == 0) {
            at = IN_DATE;
            continue;
        }
        if(at == IN_DATE) {
            date = atoll(entry);
            at = IN_FIRST_NAME;
            continue;
        }
        if(at == IN_FIRST_NAME) {
            at = IN_NAMES;
            if(*entry == '\n') {
                entry++;
            }
        }
        if(json_object_get(jn_wanted_paths, entry) && !json_object_get(priv->dates, entry)) {
            json_object_set_new(priv->dates, entry, json_integer(date));
        }
    }
    JSON_DECREF(jn_wanted_paths)
}

/***************************************************************************
 *  Ask git for the contents, one digest in each line
 ***************************************************************************/
PRIVATE int write_wanted(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char directory[PATH_MAX];
    char path[PATH_MAX];
    if(!memory_directory(gobj, directory, sizeof(directory)) ||
            !build_path(path, sizeof(path), directory, "wanted", NULL)) {
        return -1;  // Error already logged
    }
    size_t size = json_array_size(priv->wanted) * (SHA256_DIGEST_LEN*2 + 2) + 1;
    gbuffer_t *gbuf = gbuffer_create(size, size);
    if(!gbuf) {
        return -1;  // Error already logged
    }
    size_t idx; json_t *jn_wanted;
    json_array_foreach(priv->wanted, idx, jn_wanted) {
        gbuffer_append_string(gbuf, json_string_value(json_object_get(jn_wanted, "digest")));
        gbuffer_append_string(gbuf, "\n");
    }
    int ret = write_private_file(gobj, path, gbuf, 0600);
    GBUFFER_DECREF(gbuf)
    return ret;
}

/***************************************************************************
 *  `<digest> blob <size>\n<bytes>\n`, in the order asked, or
 *  `<digest> missing\n`: a file that was too big to be brought.
 *  Return -1 when it is another thing.
 ***************************************************************************/
PRIVATE int read_contents(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t max_document_size = gobj_read_integer_attr(gobj, "max_document_size");
    char *p = gbuffer_cur_rd_pointer(gbuf);
    char *end = p + gbuffer_leftbytes(gbuf);

    size_t idx; json_t *jn_wanted;
    json_array_foreach(priv->wanted, idx, jn_wanted) {
        const char *path = json_string_value(json_object_get(jn_wanted, "path"));
        const char *digest = json_string_value(json_object_get(jn_wanted, "digest"));
        char *nl = p < end? memchr(p, '\n', (size_t)(end - p)) : NULL;
        size_t digest_len = strlen(digest);
        if(!nl || (size_t)(nl - p) < digest_len + 2 || strncmp(p, digest, digest_len)!=0) {
            return -1;
        }
        *nl = 0;
        const char *said = p + digest_len + 1;
        p = nl + 1;
        if(strcmp(said, "missing")==0) {
            skip_document(gobj, path, "too-big");
            continue;
        }
        long long size = -1;
        if(sscanf(said, "blob %lld", &size) != 1 || size < 0 || size >= end - p) {
            return -1;
        }
        if(size > max_document_size) {
            skip_document(gobj, path, "too-big");
        } else {
            add_document(
                gobj, path, digest, json_integer_value(json_object_get(priv->dates, path)), p, (size_t)size
            );
        }
        p += size + 1;
    }
    return 0;
}

/***************************************************************************
 *  One file of a directory of the node
 ***************************************************************************/
PRIVATE BOOL directory_file_cb(
    hgobj gobj,
    void *user_data,
    wd_found_type type,
    char *fullpath,
    const char *directory,
    char *name,
    int level,
    wd_option opt
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_int_t *left = user_data;   // bytes that can be read yet, -1 when the read fails

    const char *root = gobj_read_str_attr(gobj, "directory");
    const char *path = fullpath + strlen(root);
    while(*path == '/') {
        path++;
    }
    if(!is_served(gobj, path)) {
        return TRUE;
    }
    if((json_int_t)json_object_size(priv->paths) >= gobj_read_integer_attr(gobj, "max_documents")) {
        *left = -1;
        return FALSE;
    }
    const char *cause;
    gbuffer_t *gbuf = read_file(fullpath, gobj_read_integer_attr(gobj, "max_document_size"), &cause);
    if(!gbuf) {
        skip_document(gobj, path, empty_string(cause)? "not-readable" : cause);
        return TRUE;
    }
    char *content = gbuffer_cur_rd_pointer(gbuf);
    size_t size = gbuffer_leftbytes(gbuf);
    if((json_int_t)size > *left) {
        GBUFFER_DECREF(gbuf)
        *left = -1;
        return FALSE;
    }
    *left -= (json_int_t)size;

    char digest[SHA256_DIGEST_LEN*2 + 1];
    sha256_hex(content, size, digest, sizeof(digest));
    if(json_object_set_new(priv->paths, path, json_string(digest)) == 0) {
        const char *known = json_string_value(json_object_get(priv->digests, path));
        if(!known || strcmp(known, digest)!=0) {
            struct stat st;     // a file deleted just now has no date: 0
            add_document(gobj, path, digest, stat(fullpath, &st)==0? st.st_mtime : 0, content, size);
        }
    }
    GBUFFER_DECREF(gbuf)
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void read_directory(hgobj gobj)
{
    json_int_t left = gobj_read_integer_attr(gobj, "max_source_size");
    int ret = walk_dir_tree(
        gobj,
        gobj_read_str_attr(gobj, "directory"),
        0,
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        directory_file_cb,
        &left
    );
    if(left < 0) {
        finish_read(gobj, "too-big", "more documents than max_documents, or more bytes than max_source_size");
    } else if(ret < 0) {
        finish_read(gobj, "directory-failed", gobj_log_last_message());
    } else {
        finish_read(gobj, "", "");
    }
}

/***************************************************************************
 *  The one end of a read
 ***************************************************************************/
PRIVATE void finish_read(hgobj gobj, const char *result, const char *comment)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    BOOL unchanged = strcmp(result, "unchanged")==0;
    if(unchanged) {
        result = "";
    }
    if(strcmp(gobj_read_str_attr(gobj, "type"), "git")==0) {
        remove_memory_directory(gobj);
    }

    json_t *kw_read = json_pack("{s:s, s:s, s:s, s:b, s:s, s:o, s:o, s:o}",
        "source", gobj_name(gobj),
        "result", result,
        "comment", comment? comment : "",
        "unchanged", unchanged,
        "commit", unchanged? priv->known_commit : priv->commit,
        "paths", priv->paths,
        "documents", priv->documents,
        "skipped", priv->skipped
    );
    priv->paths = 0;
    priv->documents = 0;
    priv->skipped = 0;
    JSON_DECREF(priv->digests)
    JSON_DECREF(priv->wanted)
    JSON_DECREF(priv->dates)

    if(gobj_trace_level(gobj) & TRACE_READ) {
        gobj_trace_msg(gobj, "source '%s': end of the read, result '%s', unchanged %d, documents %d",
            gobj_name(gobj), result, unchanged,
            (int)json_array_size(json_object_get(kw_read, "documents"))
        );
    }

    gobj_change_state(gobj, ST_IDLE);
    gobj_publish_event(gobj, EV_SOURCE_READ, kw_read);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Its end can come inside this action
 ***************************************************************************/
PRIVATE int ac_read_source(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *commit = kw_get_str(gobj, kw, "commit", "", 0);
    if(commit[strspn(commit, "0123456789abcdef")] != 0) {
        commit = "";    // it goes in a script
    }
    snprintf(priv->known_commit, sizeof(priv->known_commit), "%s", commit);
    priv->commit[0] = 0;
    priv->timed_out = FALSE;
    priv->digests = json_incref(kw_get_dict(gobj, kw, "digests", 0, KW_REQUIRED));
    priv->paths = json_object();
    priv->documents = json_array();
    priv->wanted = json_array();
    priv->skipped = json_array();
    priv->dates = json_object();
    KW_DECREF(kw)

    const char *fault = fault_of_config(gobj);
    if(fault) {
        finish_read(gobj, "bad-config", fault);
        return 0;
    }
    if(strcmp(gobj_read_str_attr(gobj, "type"), "directory")==0) {
        read_directory(gobj);
        return 0;
    }

    /*
     *  A commit of another thing than a digest never goes in the script
     */
    if(priv->known_commit[strspn(priv->known_commit, "0123456789abcdef")] != 0) {
        priv->known_commit[0] = 0;
    }
    if(make_memory_directory(gobj) < 0) {
        finish_read(gobj, "no-memory-directory", "no directory in memory_path, see the log");
        return 0;
    }
    gobj_change_state(gobj, ST_FETCHING);
    if(run_script(gobj, "fetch", write_fetch_script, gobj_read_integer_attr(gobj, "net_timeout")*3 + 30) < 0) {
        finish_read(gobj, "job-error", "the script does not run, see the log");
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tty_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The scripts write in files: what comes here is a complaint of bash
 ***************************************************************************/
PRIVATE int ac_tty_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_trace_level(gobj) & TRACE_READ) {
        gobj_trace_json(gobj, kw, "source '%s': the script says", gobj_name(gobj));
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  How the script ended: its result, or the cause why it has none
 ***************************************************************************/
PRIVATE void script_result(hgobj gobj, char *result, size_t result_size, char *comment, size_t comment_size)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    priv->gobj_pty = 0;     // volatile: it destroys itself after EV_TTY_CLOSE

    comment[0] = 0;
    read_memory_line(gobj, "result", result, result_size);
    if(priv->timed_out) {
        snprintf(result, result_size, "timeout");
    } else if(empty_string(result)) {
        snprintf(result, result_size, "job-error");
    }
    if(strcmp(result, "done")!=0 && strcmp(result, "unchanged")!=0) {
        read_git_comment(gobj, comment, comment_size);
    }
}

/***************************************************************************
 *  End of the first script: choose the documents in the list of the commit
 ***************************************************************************/
PRIVATE int ac_fetched(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    char result[NAME_MAX];
    char comment[COMMENT_MAX];
    script_result(gobj, result, sizeof(result), comment, sizeof(comment));
    if(strcmp(result, "done")!=0 || !gobj_is_running(gobj)) {
        finish_read(gobj, strcmp(result, "done")==0? "job-error" : result, comment);
        return 0;
    }

    read_memory_line(gobj, "commit", priv->commit, sizeof(priv->commit));
    gbuffer_t *gbuf = read_memory_file(gobj, "tree");
    if(!gbuf || empty_string(priv->commit)) {
        GBUFFER_DECREF(gbuf)
        finish_read(gobj, "git-failed", "no list of the files of the commit");
        return 0;
    }
    int ret = read_tree(gobj, gbuf);
    GBUFFER_DECREF(gbuf)
    if(ret < 0) {
        finish_read(gobj, "too-big", "more documents than max_documents");
        return 0;
    }
    if(json_array_size(priv->wanted)==0) {
        finish_read(gobj, "", "");
        return 0;
    }
    if(gobj_read_integer_attr(gobj, "history_commits") > 0) {
        gbuf = read_memory_file(gobj, "dates");
        if(!gbuf) {
            finish_read(gobj, "git-failed", "no dates of the files of the commit");
            return 0;
        }
        read_dates(gobj, gbuf);
        GBUFFER_DECREF(gbuf)
    }

    gobj_change_state(gobj, ST_READING_CONTENTS);
    if(write_wanted(gobj) < 0 ||
            run_script(gobj, "contents", write_contents_script, gobj_read_integer_attr(gobj, "net_timeout")) < 0) {
        finish_read(gobj, "job-error", "the script does not run, see the log");
    }
    return 0;
}

/***************************************************************************
 *  End of the second script
 ***************************************************************************/
PRIVATE int ac_contents_read(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)

    char result[NAME_MAX];
    char comment[COMMENT_MAX];
    script_result(gobj, result, sizeof(result), comment, sizeof(comment));
    if(strcmp(result, "done")!=0) {
        finish_read(gobj, result, comment);
        return 0;
    }
    gbuffer_t *gbuf = read_memory_file(gobj, "contents");
    int ret = gbuf? read_contents(gobj, gbuf) : -1;
    GBUFFER_DECREF(gbuf)
    if(ret < 0) {
        finish_read(gobj, "git-failed", "the contents of the documents are not what was asked");
    } else {
        finish_read(gobj, "", "");
    }
    return 0;
}

/***************************************************************************
 *  The script ran out of time: killed, its end comes with EV_TTY_CLOSE
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timed_out = TRUE;
    if(priv->gobj_pty && gobj_is_running(priv->gobj_pty)) {
        gobj_stop(priv->gobj_pty);
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_DOCUMENT_SOURCE);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DEFINE_STATE(ST_FETCHING);
GOBJ_DEFINE_STATE(ST_READING_CONTENTS);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_READ_SOURCE);
GOBJ_DEFINE_EVENT(EV_SOURCE_READ);

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_READ_SOURCE,            ac_read_source,          0},
        {0,0,0}
    };
    ev_action_t st_fetching[] = {
        {EV_TTY_OPEN,               ac_tty_open,             0},
        {EV_TTY_DATA,               ac_tty_data,             0},
        {EV_TTY_CLOSE,              ac_fetched,              0},
        {EV_TIMEOUT,                ac_timeout,              0},
        {0,0,0}
    };
    ev_action_t st_reading_contents[] = {
        {EV_TTY_OPEN,               ac_tty_open,             0},
        {EV_TTY_DATA,               ac_tty_data,             0},
        {EV_TTY_CLOSE,              ac_contents_read,        0},
        {EV_TIMEOUT,                ac_timeout,              0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {ST_FETCHING,               st_fetching},
        {ST_READING_CONTENTS,       st_reading_contents},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_READ_SOURCE,            0},
        {EV_SOURCE_READ,            EVF_OUTPUT_EVENT},
        {EV_TTY_OPEN,               0},
        {EV_TTY_DATA,               0},
        {EV_TTY_CLOSE,              0},
        {EV_TIMEOUT,                0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        0, // authz_table,
        0, // command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_document_source(void)
{
    return create_gclass(C_DOCUMENT_SOURCE);
}
