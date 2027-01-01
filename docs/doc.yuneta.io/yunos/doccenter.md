(yuno-doccenter)=
# `doccenter`

Gives private documents to the people who can read them, in a browser. The
documents are in git repositories or in directories of the node. `doccenter` keeps
a copy of them in an encrypted store, and it gives each user only the sources that their
role names. Available from SDK 7.48.0.

`doccenter` is also the model of a yuno with an encrypted store. It is the one
yuno of the SDK that encrypts by default. See
[The encryption, as an example](#doccenter-encryption).

## Put it to work

You need `git` on the node, and `ssh` for a repository that is read by ssh.

1. Make the keys of the store, on the node where `doccenter` runs:

   ```bash
   ycommand -c 'create-store-key name=doccenter'
   ```

2. Make a copy of the keys outside the node. A lost key is lost data. See
   [A new installation, step by step](#encryption-new-installation).
3. Write the configuration of the yuno, with its sources and its roles ([below](#doccenter-sources)).
4. Install the yuno as any other. See [Deploying yunos](../deploying-yunos.md).
5. Make sure that each source is read:

   ```bash
   ycommand -c 'command-yuno yuno_role=doccenter service=doccenter command=list-sources'
   ```

   ```json
   [{"source": "handbook", "title": "The handbook", "commit": "3f0c6a…", "changed_at": 1798840923,
     "read_at": 1798840923, "result": "", "comment": "", "failed_at": 0, "reading": false, "documents": 42}]
   ```

   `result` is empty when the last read was good. If it is not,
   [this table](#doccenter-results) says what to do.

:::{warning}
Who can send commands to the agent of the node can read every document. The
agent runs as the user of the yunos, and that user reads the file of keys. The
encryption protects the disk and the copies of the store. It does not protect from the people who
command the node. To limit them, give a role to each operator and set
`enable_command_authz` in the agent.
:::

(doccenter-sources)=
## The sources

A source is a git repository or a directory. This configuration has one of each,
and a role for each one:

```json
{
    "global": {
        "doccenter.sources": [
            {
                "id": "handbook",
                "title": "The handbook",
                "type": "git",
                "url": "git@github.com:example/handbook.git",
                "branch": "main",
                "ssh_key_file": "/home/yuneta/.ssh/handbook",
                "ssh_known_hosts_file": "/home/yuneta/.ssh/known_hosts_github",
                "exclude": ["drafts/*"],
                "home": [
                    {"title": "News", "include": ["/news/*.md"], "exclude": ["/news/README.md"]},
                    {"title": "Start here", "include": ["/README.md"]}
                ]
            },
            {
                "id": "manuals",
                "type": "directory",
                "directory": "/yuneta/share/manuals",
                "include": ["*.md", "*.txt"]
            }
        ],
        "Authz.initial_load": {
            "roles": [
                {
                    "id": "root", "disabled": false, "description": "Super-Owner of system", "realm_id": "*",
                    "parent_role_id": "", "service": "*", "permission": "*"
                },
                {
                    "id": "reader-handbook", "disabled": false, "description": "Reads the handbook",
                    "realm_id": "*", "service": "doccenter",
                    "permissions": [
                        {"permission": "__execute_command__"},
                        {"permission": "__subscribe_event__"},
                        {"permission": "read-documents", "parameters": {"source": "handbook"}}
                    ]
                }
            ],
            "users": [
                {"id": "yuneta", "roles": ["roles^root^users"]},
                {"id": "ana@example.com", "roles": ["roles^reader-handbook^users"]}
            ]
        }
    }
}
```

| Key of a source | Default | What it does |
|---|---|---|
| `id` | — | The name of the source: `a-z`, `0-9`, `-` and `_`. It is in clear on the disk, because it is the name of a directory of the store |
| `title` | the `id` | The name that a person reads |
| `type` | `git` | `git`, or `directory` |
| `url` | — | For git: `git@host:owner/name.git`, `ssh://`, `https://` or `file:///`. An `https://` with a user or a token in it is refused, because the configuration is not a place for a secret |
| `branch` | `main` | For git: the branch |
| `ssh_key_file` | the keys of the user of the yuno | For git by ssh: the path of the private key. Use a key that can only read this repository (a *deploy key* in GitHub) |
| `ssh_known_hosts_file` | the `known_hosts` of that user | For git by ssh: the file with the key of the server. The server must be in it before the first read |
| `directory` | — | For a directory: its absolute path |
| `include` | `["*.md"]` | The documents that are served |
| `exclude` | `[]` | The ones that are not, although `include` has them |
| `home` | the `README.md` of the root | The sections of the home page: `title`, `include` and `exclude` of each one |
| `max_document_size` | 4 MB | A bigger document is not served |
| `max_source_size` | 64 MB | The biggest download, and the most bytes of one read |
| `max_documents` | 5000 | The most documents of a source |
| `net_timeout` | 60 | Seconds of each request to the remote of git |

A pattern has three forms:

| Pattern | What it matches |
|---|---|
| `*.md` | With no `/`: the name of the file, in any directory |
| `docs/*.md` | With `/`: the whole path, and `*` goes through directories. It matches `docs/a.md` and `docs/old/b.md` |
| `/docs/*.md` | With `/` first: the whole path, and `*` stays in its directory. It matches `docs/a.md` only |

A hidden file or directory (`.github/x.md`), a symbolic link, and a file that is
not text are never served. `skipped` of `list-documents` names the ones that
`include` takes and that are not served, with the cause.

### A key that only reads one repository

```bash
ssh-keygen -t ed25519 -N '' -C doccenter -f ~/.ssh/handbook
ssh-keyscan -t ed25519 github.com > ~/.ssh/known_hosts_github
ssh-keygen -lf ~/.ssh/known_hosts_github
```

1. Compare the last line with the fingerprint that the server publishes. GitHub
   has it in its docs, in *GitHub's SSH key fingerprints*.
2. Add `~/.ssh/handbook.pub` to the repository as a deploy key, with no write access.

## When a source is read

No timer reads the sources. `doccenter` reads each one when it starts, and when a
user asks for it with `refresh-source`. A reader opens the page, and the page
asks. Two reads of one source are at least `min_refresh_seconds` apart
(30 by default), whoever asks.

For a git repository, a read asks for the last commit first. If the commit is the one of
the store, the read ends there. If not, git brings one commit to `/dev/shm`, a
file system in memory, and only the documents that changed go to the store. Then
the yuno removes what it brought. The repository is never in clear on the disk:
if `memory_path` is not a file system in memory, the read fails.

A directory of the node is read where it is. Its files are in clear, and only the
copy in the store is encrypted.

If a read fails, the last documents continue to be served.

The configuration of now decides what is served, also before the first read. When
the yuno starts, it removes from its store the documents that `include` and
`exclude` do not serve now. If the source has another repository, branch or
directory than before, it removes all the documents of that source. So a
configuration with an error gives fewer documents, and never the documents that a
reader must not see.

(doccenter-results)=
| `result` | What happened | What to do |
|---|---|---|
| empty | The read was good | |
| `bad-config` | The configuration of the source is not good | `comment` says which key |
| `no-git` | The node has no `git` | Install it |
| `no-branch` | The repository does not have that branch | Correct `branch` |
| `fetch-failed` | git cannot read the repository | `comment` has the text of git: the network, the key or the `known_hosts` |
| `timeout` | The remote does not answer in `net_timeout` seconds | |
| `too-big` | The source is bigger than `max_source_size` or `max_documents` | Exclude something, or raise the limit |
| `no-memory-directory` | `memory_path` is not a file system in memory, or it is full | The log says which one |
| `git-failed`, `job-error` | git started, and it did not end well | `comment` and the log |
| `directory-failed` | The directory cannot be read | Its path and its permissions |
| `store-failed` | The store did not take all the documents | The log. The next read writes what is missing |

## Commands and events

Each one asks for the permission `read-documents` with the source. A source that
the user cannot read has the same answer as a source that does not exist.

| Command | Parameters | What it gives |
|---|---|---|
| `list-sources` | — | The sources of the user, and how the last read of each one ended |
| `list-documents` | `source` | The documents (`path`, `title`, `size`, `changed_at`), the sections of the home page (`home`) and the ones that are not served (`skipped`) |
| `get-document` | `source`, `document` | One document, with its `content` |
| `refresh-source` | `source` | Asks for a read. `reading` says if one is running now |

```bash
ycommand -c 'command-yuno yuno_role=doccenter service=doccenter command=get-document source=handbook document=news/one.md'
```

```json
{"source": "handbook", "path": "news/one.md", "title": "The first news", "size": 1043,
 "changed_at": 1798840923, "content": "# The first news\n\n…"}
```

The title is the first heading `# ` of the document. `changed_at` is the time when
`doccenter` saw the change, not the time of the commit.

The event `EV_SOURCE_UPDATED` says the end of each read to every session that
subscribed and that can read that source. It has the fields of
`list-sources`, and `changed`. If `changed` is `true`, ask for the documents again.

(doccenter-encryption)=
## The encryption, as an example

These are all the pieces that a yuno needs to keep an encrypted store. Copy
them to your yuno.

1. The gclass has an attribute with the path of the file of keys, never with the
   keys:

   ```c
   SDATA (DTP_STRING, "keys_file", SDF_RD, "", "The path of the file with the keys of the store"),
   ```

2. It gives that path to the service that opens the store, and nothing more. The code
   that reads and writes the nodes does not change:

   ```c
   priv->gobj_treedbs = gobj_create_service(
       "treedbs",
       C_TREEDB,
       json_pack("{s:s, s:s, s:s, s:b, s:i, s:i, s:i}",
           "path", path,
           "keys_file", gobj_read_str_attr(gobj, "keys_file"),
           "filename_mask", "%Y",
           "master", 1,
           "xpermission", 02770,
           "rpermission", 0660,
           "exit_on_error", LOG_OPT_EXIT_ZERO
       ),
       gobj
   );
   ```

3. `main.c` has the path by default. The store of the users of the yuno
   (`C_AUTHZ`) uses the same keys:

   ```json
   "global": {
       "doccenter.keys_file": "/yuneta/agent/keys/doccenter.keys",
       "Authz.keys_file": "/yuneta/agent/keys/doccenter.keys"
   }
   ```

4. With no keys, the yuno ends and its log says it: *"The keys of the store do not
   load"*. It does not write plain records, and it does not make keys by itself. Who installs it must
   know that there is a key to keep.

5. After it opens the store, the yuno asks if the keys read all of it. An old copy
   of the file of keys does not have the last key, and then what is read is not
   all that is there. The yuno ends and says it:

   ```c
   json_t *jn_keys_info = tranger2_keys_info(gobj_read_pointer_attr(priv->gobj_treedb, "tranger"));
   BOOL reads_all = kw_get_bool(gobj, jn_keys_info, "reads_all", 0, KW_REQUIRED);
   JSON_DECREF(jn_keys_info)
   ```

If you want a store in clear, write `"doccenter.keys_file": ""` and
`"Authz.keys_file": ""`. The log then has a warning at each start.

What stays in clear in the disk, and what the design does about it:

| In clear | Why | What `doccenter` does |
|---|---|---|
| The key of each record | It is the name of a directory | The `id` of a document is a number. Its path, its title and its content are inside the record |
| The `id` of each source | It is the key of its record | Choose a name that says nothing private |
| The name of each user | It is the key of its record in the store of `C_AUTHZ` | |
| The log | Somebody must read it | It says how many documents are not served, and never the name of one |
| How many documents there are, when each one changed, and how much it takes | They are the number, the date and the size of the records | |

A document that was deleted from its source stays in the store, encrypted, as
every record of an append-only store. To remove it, remove the store: the
next read brings the documents of today.

## Configuration

| Attribute of `C_DOCCENTER` | Default | What it does |
|---|---|---|
| `sources` | `[]` | [The sources](#doccenter-sources) |
| `keys_file` | `/yuneta/agent/keys/doccenter.keys` (from `main.c`) | The file of keys of the store |
| `min_refresh_seconds` | 30 | Seconds between two reads of a source |

`main.c` also sets these, because what `doccenter` keeps is private:

| Setting | Value | Why |
|---|---|---|
| `enable_command_authz`, `enable_subscription_authz`, `enable_stats_authz` | `true` | Each command, event and statistic asks for a permission |
| `Authz.trust_peer_ip` | `false` | nginx is on the same host, so the address of every browser is `127.0.0.1`. With `true`, each one enters as `yuneta`, who is root |

Put the port in the configuration, in a service `__input_side__`, as in any yuno that a
browser uses. Listen on `127.0.0.1` only, behind nginx. The login goes through
[`auth_bff`](#yuno-auth_bff).

To see what each read does, set the trace levels `reads` of `C_DOCCENTER` and `read`
of `C_DOCUMENT_SOURCE`. They never show a content.
