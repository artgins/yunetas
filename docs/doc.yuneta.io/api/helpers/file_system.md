# File System

File and path utilities: existence checks, permissions, mkdir/rmdir, copy/move, size, mtime, and safe path building.

Source code:

- [`helpers.h`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.h)
- [`helpers.c`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c)

(file_exists)=
## [`file_exists()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L299)

The `file_exists()` function checks if a given file exists within a specified directory and is a regular file.

```C
BOOL file_exists(
    const char *directory,
    const char *filename
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `directory` | `const char *` | The path to the directory where the file is expected to be located. |
| `filename` | `const char *` | The name of the file to check for existence. |

**Returns**

Returns `TRUE` if the file exists and is a regular file, otherwise returns `FALSE`.

**Notes**

This function constructs the full file path by combining `directory` and `filename`, then checks if the file exists and is a regular file using `is_regular_file()`.

---

(file_permission)=
## [`file_permission()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L287)

The `file_permission()` function retrieves the permission mode of a specified file path.

```C
mode_t file_permission(const char *path);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The file path whose permission mode is to be retrieved. |

**Returns**

Returns the permission mode of the file as a `mode_t` value. If the file does not exist or an error occurs, returns 0.

**Notes**

This function internally uses `stat()` to obtain the file's mode and extracts the permission bits using bitwise operations.

---

(file_remove)=
## [`file_remove()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L333)

`file_remove()` deletes a specified file from a given directory if it exists and is a regular file.

```C
int file_remove(
    const char *directory,
    const char *filename
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `directory` | `const char *` | The path to the directory containing the file. |
| `filename` | `const char *` | The name of the file to be removed. |

**Returns**

Returns 0 on success, or -1 if the file does not exist or is not a regular file.

**Notes**

This function checks if the file exists and is a regular file before attempting to delete it.

---

(file_size)=
## [`file_size()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L272)

`file_size()` returns the size of a file in bytes, given its path.

```C
off_t file_size(const char *path);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | Path to the file whose size is to be determined. |

**Returns**

Returns the file size in bytes on success. Returns 0 if the file does not exist or an error occurs.

**Notes**

This function uses `stat()` to retrieve file information. If `stat()` fails, the function returns 0.

---

(filesize)=
## [`filesize()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L184)

`filesize()` returns the size of a file in bytes by using the `stat()` system call.

```C
off_t filesize(const char *path);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | Path to the file whose size is to be determined. |

**Returns**

Returns the size of the file in bytes. If the file does not exist or an error occurs, returns 0.

**Notes**

This function relies on `stat()`, which can fail if the file does not exist or if there are insufficient permissions.

---

(filesize2)=
## [`filesize2()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L198)

`filesize2()` returns the size of an open file descriptor in bytes.

```C
off_t filesize2(int fd);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fd` | `int` | The file descriptor of the open file. |

**Returns**

Returns the size of the file in bytes. If an error occurs, returns 0.

**Notes**

This function uses `fstat()` to retrieve the file size.

---

(is_directory)=
## [`is_directory()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L259)

The `is_directory()` function checks whether the given path corresponds to a directory by using the `stat()` system call.

```C
BOOL is_directory(const char *path);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The file system path to check. |

**Returns**

Returns `TRUE` if the path is a directory, otherwise returns `FALSE`.

**Notes**

This function relies on `stat()` to determine the file type. If `stat()` fails, the function returns `FALSE`.

---

(is_regular_file)=
## [`is_regular_file()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L246)

The `is_regular_file()` function checks if the given path corresponds to a regular file.

```C
BOOL is_regular_file(const char *path);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The file system path to check. |

**Returns**

Returns `TRUE` if the path corresponds to a regular file, otherwise returns `FALSE`.

**Notes**

['This function uses `stat()` to determine the file type.', 'If `stat()` fails, the function returns `FALSE`.']

---

(lock_file)=
## [`lock_file()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L212)

The `lock_file()` function applies an advisory write lock to the specified file descriptor using the `fcntl` system call.

```C
int lock_file(int fd);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fd` | `int` | The file descriptor of the file to be locked. |

**Returns**

Returns 0 on success. On failure, returns -1 and sets `errno` to indicate the error.

**Notes**

This function uses `fcntl` with `F_SETLKW` to apply a blocking write lock. Make sure that the file descriptor is valid before calling this function.

---

(mkrdir)=
## [`mkrdir()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L416)

`mkrdir()` creates a directory and all its parent directories if they do not exist, similar to the `mkdir -p` command.

```C
int mkrdir(
    const char *path,
    int xpermission
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The directory path to be created. |
| `xpermission` | `int` | The permission mode for the created directories. |

**Returns**

Returns `0` on success, or `-1` if an error occurs.

**Notes**

If a directory in the path already exists, it is not modified. The function makes sure that all parent directories are created as needed.

A symbolic link to a directory counts as a directory, as in `mkdir -p`. These are errors, logged, and the function returns `-1`:

- A path component exists and is not a directory. The log is *"Not a directory: the path exists and is not a directory"*, with `errno` `ENOTDIR`.
- A path component is a dangling symbolic link. The log is *"newdir() FAILED"*, with `errno` `EEXIST`.

Up to 7.25.4 the function returned `0` in both cases, with no directory there, and the log of a component in the middle of the path showed an old `errno`.

A `path` of `PATH_MAX` bytes or more is refused: the log is *"Path too long, not created"*, and the function returns `-1`. Up to 7.25.4 the path was cut to `PATH_MAX` without a log, the cut path was created, and the function returned `0`.

**On `-1`, `errno` is the cause**, after the function's own log: the `errno` of the `stat()` or `mkdir()` that failed, `ENOTDIR` for a component that is not a directory, `ENAMETOOLONG` for a path too long, `EINVAL` for an empty one. A caller can log `strerror(errno)` and name the same cause (see [Log](#gobj_log_error): a log leaves `errno` as it found it). Up to 7.25.4, the log in between sometimes changed it, and the callers' logs said *"Success"*.

**Example**

```C
char path[PATH_MAX];
build_path(path, sizeof(path), yuneta_root_dir(), "store", "my_topic", NULL);
if(mkrdir(path, yuneta_xpermission()) < 0) {
    // Error already logged; errno is still the cause
    if(errno == ENOTDIR) {
        // a component of the path is a file
    }
    return -1;
}
```

---

(newdir)=
## [`newdir()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L128)

`newdir()` creates a new directory with the specified permissions. This makes sure that the umask is set to zero for controlled permission handling.

```C
int newdir(
    const char *path,
    int xpermission
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The path of the directory to be created. |
| `xpermission` | `int` | The permission mode for the new directory. |

**Returns**

Returns `0` on success, or `-1` if an error occurs.

**Notes**

This function makes sure that the umask is cleared before creating the directory to allow precise permission control. See [`clear_umask()`](#clear_umask).

---

(newfile)=
## [`newfile()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L144)

`newfile()` creates a new file with the specified permissions, optionally overwriting an existing file.

```C
int newfile(
    const char *path,
    int rpermission,
    BOOL overwrite
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The file path to create. |
| `permission` | `int` | The file permission mode (for example 0660). |
| `overwrite` | `BOOL` | If `TRUE`, an existing file will be truncated. Otherwise, creation fails if the file exists. |

**Returns**

Returns a file descriptor on success, or `-1` on failure.

**Notes**

This function sets `umask(0)` to make sure that the specified permissions are applied. See [`clear_umask()`](#clear_umask).

---

(open_file_to_write)=
## `open_file_to_write()`

`open_file_to_write()` opens a file to write it from its start, as
`fopen(path, "w")` does, and gives it a mode.

```C
FILE *open_file_to_write(
    const char *path,
    int rpermission
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The path of the file. |
| `rpermission` | `int` | The mode of the file (for example `0660`). |

**Returns**

The `FILE *`, or `NULL` on error with its `errno`. It does not log the error.

**Notes**

- Use it in a yuno in place of `fopen(path, "w")` and of `json_dump_file()`. A
  yuno has the umask 0, so these two make a file with the mode `0666`.
- A regular file that exists only loses permissions: the ones that
  `rpermission` does not have, if the user of the process owns the file. A file
  with `0600` stays `0600`.
- A device, for example `/dev/null`, keeps its mode.

**Example**

```C
FILE *file = open_file_to_write(path, yuneta_rpermission());
if(!file) {
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot create the file",
        "path",         "%s", path,
        "errno",        "%d", errno,
        "serrno",       "%s", strerror(errno),
        NULL
    );
    return -1;
}
json_dumpf(jn, file, JSON_INDENT(4));
fclose(file);
```

---

(clear_umask)=
## `clear_umask()`

`clear_umask()` sets the umask of the process to 0. After that, each file and
each directory has the mode that the code gives to it.

```C
void clear_umask(void);
```

**Notes**

- A yuno calls it when it starts as a daemon. `newdir()` and `newfile()` call it
  too. Only the first call has an effect.
- The umask that the process had is not lost.
  [`umask_of_children()`](#umask_of_children) gives it to the programs that the
  process runs.

---

(umask_of_children)=
## `umask_of_children()`

`umask_of_children()` returns the umask for a program that the process runs.
It is the umask that the process had before `clear_umask()`, and it never lets
other users write.

```C
int umask_of_children(void);
```

**Returns**

The umask of the starter of the process, with `S_IWOTH` (`0002`) always set.

| Umask of the starter | Returns |
|---|---|
| `0022` | `0022` |
| `0027` | `0027` |
| `0000` | `0002` |

**Notes**

- A program that is not a yuno trusts its umask. Up to 7.34.57 it inherited the
  0 of the yuno, and the files of a build that the agent started had the mode
  `0777`.
- [`run_command()`](#run_command), [`run_process2()`](#run_process2),
  [`launch_daemon()`](#launch_daemon), [`pty_sync_spawn()`](#pty_sync_spawn)
  and the console of `C_PTY` use it.

**Example**

`posix_spawn()` has no attribute for the umask. Set it around the call:

```C
mode_t own_umask = umask((mode_t)umask_of_children());
int err = posix_spawn(&pid, path, &actions, &attr, argv, environ);
umask(own_umask);
```

---

(open_exclusive)=
## [`open_exclusive()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L166)

`open_exclusive()` opens a file with exclusive access. This makes sure that no other process can lock it simultaneously.

```C
int open_exclusive(
    const char *path,
    int flags,
    int rpermission
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The file path to be opened. |
| `flags` | `int` | Flags for opening the file. If set to 0, default flags (`O_RDWR \| O_NOFOLLOW`) are used. |
| `permission` | `int` | The file permission mode, used when creating a new file. |

**Returns**

Returns a file descriptor on success, or -1 on failure.

**Notes**

This function applies an exclusive lock (`LOCK_EX | LOCK_NB`) to the file. This makes sure that no other process can acquire a lock on it.

---

(rmrcontentdir)=
## [`rmrcontentdir()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L736)

The function `rmrcontentdir` recursively removes the contents of a directory without deleting the directory itself.

```C
int rmrcontentdir(const char *root_dir);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `root_dir` | `const char *` | Path to the directory whose contents must be removed. |

**Returns**

Returns 0 on success, or -1 if an error occurs.

**Notes**

This function does not remove the root directory itself, only its contents. It skips special entries like `.` and `..` and handles both files and subdirectories recursively.

A symbolic link inside the directory is removed as a link. The function never goes into it, so the files of the link target stay (see [`rmrdir()`](#rmrdir)). An entry that another process removes during the walk is not an error. Every failure is logged. A tree that is too long or too deep is refused, as in [`rmrdir()`](#rmrdir-deep-tree).

A `readdir()` that fails (`EIO`, a stale NFS handle) is a removal that fails: the function returns `-1` and logs *"Cannot remove the content of directory, readdir() FAILED"* (or, in a subdirectory, *"Cannot remove directory, readdir() FAILED"*), with the `errno`. What was not read yet stays. Up to 7.25.4 the failure was taken as the end of the directory: the function returned `0` with the content still there and nothing logged.

**Example**

```C
// Empty the cache directory, keep the directory
if(rmrcontentdir("/yuneta/store/cache") < 0) {
    // Error already logged
}
```

---

(rmrdir)=
## [`rmrdir()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L716)

`rmrdir()` recursively removes a directory and all its contents, including subdirectories and files.

```C
int rmrdir(
    const char *path
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The path of the directory to be removed. |

**Returns**

Returns 0 on success, or -1 if an error occurs.

**Notes**

This function removes all files and subdirectories within the specified directory before deleting the directory itself.

A symbolic link is removed as a link and is never followed:

- A link to a directory is removed. The files of the target stay.
- A dangling link is removed. It does not make the removal fail.
- If `path` itself is a symbolic link, the function removes the link, not the target.

Up to 7.25.4 the function used `stat()`, which follows links. A link to a directory made it go into the target and delete the files there, outside the tree. A dangling link made it fail.

A `path` that does not exist returns `-1` without a log, because callers use `rmrdir()` to make sure that a directory is gone. Every other failure is logged.

An entry inside the tree that another process removes during the walk (between `readdir()` and `lstat()`) is already gone, so it is not an error: the walk continues. Up to 7.25.4 that case returned `-1` with no log.

An entry that another process makes in a directory while it is walked (after its last `readdir()`, before its `rmdir()`) makes the `rmdir()` fail with `ENOTEMPTY`: the directory is walked once more, and only a second failure is logged. Up to 7.25.21 the first one was an ERROR, even when the caller's own retry then removed the directory (a timeranger2 reader closing a feed the master was still linking into).

A `readdir()` that fails inside the tree returns `-1` with *"Cannot remove directory, readdir() FAILED"* and its `errno`, and what was not read stays. Up to 7.25.4 the failure was taken as the end of the directory, and the log blamed the `rmdir()` that followed (*"rmdir() FAILED"*, `ENOTEMPTY`).

(rmrdir-deep-tree)=
A tree whose paths do not fit in `PATH_MAX`, or deeper than 1024 levels, is refused: the log is *"Path too long, the tree is not removed"* or *"Tree too deep, it is not removed"*, and the function returns `-1`. What the walk removed before it stays removed, the rest stays. The walk keeps one path buffer for the whole tree, and one open directory for each level. To remove such a tree, use `rm -rf`.

**Example**

```C
char path[PATH_MAX];
build_path(path, sizeof(path), "/yuneta/store", "old_topic", NULL);
if(is_directory(path)) {
    if(rmrdir(path) < 0) {
        // Error already logged
    }
}
```

---

(subdir_exists)=
## [`subdir_exists()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L316)

Checks if a given subdirectory exists within a specified directory.

```C
BOOL subdir_exists(
    const char *directory,
    const char *subdir
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `directory` | `const char *` | The path of the parent directory. |
| `subdir` | `const char *` | The name of the subdirectory to check. |

**Returns**

Returns `TRUE` if the subdirectory exists, otherwise returns `FALSE`.

**Notes**

This function constructs the full path of the subdirectory and verifies its existence using `is_directory()`.

---

(unlock_file)=
## [`unlock_file()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L229)

The `unlock_file()` function releases an advisory lock on a file descriptor using the `fcntl` system call.

```C
int unlock_file(int fd);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fd` | `int` | The file descriptor of the file to be unlocked. |

**Returns**

Returns 0 on success, or -1 if an error occurs.

**Notes**

This function is typically used in conjunction with [`lock_file()`](#lock_file) to manage file locking in multi-process environments.

---

(copyfile)=
## [`copyfile()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L11790)

Copies a file. The destination is made by [`newfile()`](#newfile) with
`permission`, so its mode is exactly that one. On Linux the kernel copies the
bytes (`sendfile()`, as many calls as the size takes). Elsewhere, a read/write
loop copies them.

```C
int copyfile(
    const char* source,
    const char* destination,
    int permission,
    BOOL overwrite
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `source` | `const char *` | Path to the source file. |
| `destination` | `const char *` | Path to the destination file. |
| `permission` | `int` | The permission mode for the destination file. |
| `overwrite` | `BOOL` | If `TRUE`, an existing destination file will be overwritten. Otherwise, the copy fails if the file exists. |

**Returns**

`0`, or `-1` (logged) when the source cannot be opened, the destination cannot
be made (it exists and `overwrite` is `FALSE`), or a read or write fails.

**Notes**

Written again after 7.28.4: it was an answer of StackOverflow (CC BY-SA). The old
one copied with ONE `sendfile()`, which stops at 2 GB, answered the number of
bytes on Linux, and failed without a log.

**Example**

```C
if(copyfile("/yuneta/store/x.json", "/yuneta/store/x.json.bak", 0660, TRUE) < 0) {
    // Error already logged
    return -1;
}
```

---

(read_process_cmdline)=
## [`read_process_cmdline()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L11740)

Reads the command-line arguments of a process into a buffer.

```C
int read_process_cmdline(
    char *bf,
    size_t bfsize,
    pid_t pid
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `bf` | `char *` | Buffer to receive the command-line string. |
| `bfsize` | `size_t` | Size of the buffer in bytes. |
| `pid` | `pid_t` | Process ID to read. Pass `0` for the current process. |

**Returns**

Returns `0` on success, or `-1` on error.

**Notes**

On Linux, this function reads from `/proc/[pid]/cmdline`.

---

(set_cloexec)=
## [`set_cloexec()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L11952)

Sets the `FD_CLOEXEC` flag on a file descriptor to prevent inheritance by child processes.

```C
int set_cloexec(
    int fd
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fd` | `int` | The file descriptor to modify. |

**Returns**

Returns `0` on success, or `-1` on error.

---

(set_nonblocking)=
## [`set_nonblocking()`](https://github.com/artgins/yunetas/blob/7.34.57/kernel/c/gobj-c/src/helpers.c#L11919)

Sets a file descriptor to non-blocking mode.

```C
int set_nonblocking(
    int fd
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fd` | `int` | The file descriptor to set to non-blocking mode. |

**Returns**

Returns `0`.

---

