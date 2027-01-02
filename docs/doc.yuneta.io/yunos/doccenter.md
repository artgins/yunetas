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
3. Write the configuration of the yuno, with its sources and its roles ([below](#doccenter-sources)). The
   pieces of configuration of this page go in one file: put what each one has in `global` in one `global`, with the
   `services` of the page beside it.
4. Install the yuno as any other. See [Deploying yunos](../deploying-yunos.md).
5. Install the page and its login ([below](#doccenter-page)).
6. Make sure that each source is read:

   ```bash
   ycommand -c 'command-yuno yuno_role=doccenter service=doccenter command=list-sources'
   ```

   ```json
   [{"source": "handbook", "title": "The handbook", "commit": "3f0c6a…", "changed_at": 1798840923,
     "read_at": 1798840923, "result": "", "comment": "", "failed_at": 0, "reading": false, "documents": 42}]
   ```

   `result` is empty when the last read was good. If it is not,
   [this table](#doccenter-results) says what to do.
7. Give each reader their role ([below](#doccenter-readers)).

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
                },
                {
                    "id": "reader-manuals", "disabled": false, "description": "Reads the manuals",
                    "realm_id": "*", "service": "doccenter",
                    "permissions": [
                        {"permission": "__execute_command__"},
                        {"permission": "__subscribe_event__"},
                        {"permission": "read-documents", "parameters": {"source": "manuals"}}
                    ]
                }
            ],
            "users": [
                {"id": "yuneta", "roles": ["roles^root^users"]}
            ]
        }
    }
}
```

CAUTION: do not write `read-documents` without its `parameters`. With no `parameters`, or with `{}`, the role
reads **all** the sources, also the ones that you add later. For more than one source, write a list:

```json
{"permission": "read-documents", "parameters": {"source": ["handbook", "manuals"]}}
```

The other two permissions of the role open no document. `__execute_command__` lets the user send the commands of
`doccenter`, and `__subscribe_event__` lets the page hear the end of each read.

| Key of a source | Default | What it does |
|---|---|---|
| `id` | — | The name of the source: `a-z`, `0-9`, `-` and `_`, 64 characters at most, and not `-` first. A source with another `id`, or with the `id` of another source, is left out with an ERROR. It is in clear on the disk, because it is the name of a directory of the store |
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
| `memory_path` | `/dev/shm` | For git: the directory where the repository is while it is read. It must be there, in a file system in memory. Example: `"memory_path": "/run/doccenter"` |
| `net_timeout` | 60 | Seconds of each request to the remote of git |
| `history_commits` | 1000 | For git: the last commits that are looked at for the date of each document. A document that did not change in them has the date of the oldest one. With 0 there is no look, and the date is the time of the read |

A pattern has three forms:

| Pattern | What it matches |
|---|---|
| `*.md` | With no `/`: the name of the file, in any directory |
| `docs/*.md` | With `/`: the whole path, and `*` goes through directories. It matches `docs/a.md` and `docs/old/b.md` |
| `/docs/*.md` | With `/` first: the whole path, and `*` stays in its directory. It matches `docs/a.md` only |

A hidden file or directory (`.github/x.md`), a symbolic link, and a file that is
not text are never served. `skipped` of `list-documents` names the ones that
`include` takes and that are not served, with the cause:

| `cause` | Why |
|---|---|
| `too-big` | The file is bigger than `max_document_size` |
| `not-text` | It is not text in UTF-8 |
| `bad-name` | Its name is not text in UTF-8. Its `path` has a `?` in the place of each byte that is not ASCII |
| `not-readable` | The yuno cannot read the file of a directory, for its permissions for example |

### A key that only reads one repository

```bash
ssh-keygen -t ed25519 -N '' -C doccenter -f ~/.ssh/handbook
ssh-keyscan -t ed25519 github.com > ~/.ssh/known_hosts_github
ssh-keygen -lf ~/.ssh/known_hosts_github
```

1. Compare the last line with the fingerprint that the server publishes. GitHub
   has it in its docs, in *GitHub's SSH key fingerprints*.
2. Add `~/.ssh/handbook.pub` to the repository as a deploy key, with no write access.

(doccenter-readers)=
## Who can read

A user reads a source when a role gives the permission `read-documents` of that source,
and the user has that role. The id of the user is the email of their token.

To add a reader:

1. Make sure that the person has an account in the identity provider of the login. To make
   one, see §7.3 of [Authentication, authorization, and TLS](../../../yunos/c/yuno_agent/YUNO_AUTH.md).
2. On the node of `doccenter`, make the user with the role of the source:

   ```bash
   ycommand -c 'command-yuno yuno_role=doccenter service=authz command=create-user username=ana@example.com role=roles^reader-handbook^users'
   ```

3. Read what the user can do. The answer has each role, with its permissions:

   ```bash
   ycommand -c 'command-yuno yuno_role=doccenter service=authz command=user-authzs username=ana@example.com'
   ```

No restart is necessary. The reader opens the page and enters with their account.

To change a reader later:

```bash
# one source more: the user can read the manuals too
ycommand -c 'command-yuno yuno_role=doccenter service=treedb_authzs command=link-nodes parent_ref=roles^reader-manuals^users child_ref=users^ana@example.com'
# one source less: the user cannot read the manuals any more, and keeps the other roles
ycommand -c 'command-yuno yuno_role=doccenter service=treedb_authzs command=unlink-nodes parent_ref=roles^reader-manuals^users child_ref=users^ana@example.com'

# no access, and access again with the same roles
ycommand -c 'command-yuno yuno_role=doccenter service=authz command=disable-user username=ana@example.com'
ycommand -c 'command-yuno yuno_role=doccenter service=authz command=enable-user username=ana@example.com'

# the user and its roles, out. Without force, a user with roles is not deleted
ycommand -c 'command-yuno yuno_role=doccenter service=authz command=delete-user username=ana@example.com force=1'

# who can read
ycommand -c 'command-yuno yuno_role=doccenter service=authz command=users'
```

`disable-user` and `delete-user` close the open sessions of the user. `link-nodes` and
`unlink-nodes` do not, but the next request of an open session already has the new
roles. A document that the page has on the screen stays there until the user leaves it. The account of
the identity provider does not change with these commands.

Put in `Authz.initial_load` the roles, and only the users that must always be there:

- `doccenter` reads it at each start, and it makes what is missing. To add a source, add
  its role there too. The role is made at the next start, and then you give it to the readers.
- It never changes a role or a user that is there already. If you change the
  permissions of a role in the configuration, nothing changes. Make another role, with another id.
- A user of `Authz.initial_load` cannot be deleted, and cannot lose the roles that are
  written there. To take the access from that user, use `disable-user`. A restart does not enable
  the user again.

## When a source is read

No timer reads the sources. `doccenter` reads each one when it starts, and when a
user asks for it with `refresh-source`. A reader opens the page, and the page
asks. Two reads of one source are at least `min_refresh_seconds` apart
(30 by default), whoever asks.

For a git repository, a read asks for the last commit first. If the commit is the one of
the last good read since the yuno started, the read ends there. The first read after a start always brings the
commit, because the configuration can be another one. In the other cases, git brings that commit to `/dev/shm`, a
file system in memory, with the dates of the commits before it
(`history_commits`). Only the documents that changed go to the store. Then the
yuno removes what it brought. The repository is never in clear on the disk:
if `memory_path` is not a file system in memory, the read fails.

Each read has a directory of its own, `/dev/shm/<role>^<realm>^<name>^<six letters>`,
that only the user `yuneta` can open. When the yuno stops, or the read takes too
long, it stops git and removes the directory at once. A yuno that dies cannot do it:
git ends by its own time limit, and the next start of the yuno removes what was
left, also for a source that is not in the configuration now. For that, the yuno keeps the `memory_path` of each source that has
one of its own, in its persistent attribute `own_memory_paths`. Up to 7.48.1 it cleaned only `/dev/shm` for a source that was not
there.

A directory of the node is read where it is. Its files are in clear, and only the
copy in the store is encrypted.

If a read fails, the last documents continue to be served.

The configuration of now decides what is served, also before the first read. When
the yuno starts, it removes from its store the documents that `include` and
`exclude` do not serve now. If the source has another repository, branch or
directory than before, it removes all the documents of that source. So a
configuration with an error gives fewer documents, and never the documents that a
reader must not see.

If you take a source out of the configuration, nobody can read it, but its documents stay in the store, encrypted. A WARNING
says it at each start, with the source and how many documents it has:

```text
"msg": "The store has documents of a source that is not in the configuration: nobody can read them, and they stay",
"source": "team", "documents": 41
```

To remove them, see [what stays in the store](#doccenter-old-documents).

(doccenter-results)=
| `result` | What happened | What to do |
|---|---|---|
| empty | The read was good | |
| `bad-config` | The configuration of the source is not good: a `type`, `url` or `branch` that is not valid, a path that is not absolute or that has spaces or quotes, or a limit that is not greater than 0 (`history_commits` can be 0) | `comment` says which key |
| `no-git` | The node has no `git` | Install it |
| `no-branch` | The repository does not have that branch | Correct `branch` |
| `fetch-failed` | git cannot read the repository | `comment` has the text of git: the network, the key or the `known_hosts` |
| `timeout` | The remote does not answer in `net_timeout` seconds. Or the whole work of git takes too long: 3 times `net_timeout` and 30 seconds more to bring the commit, and `net_timeout` to take the documents out of it | Raise `net_timeout`, or lower `history_commits` |
| `too-big` | The source is bigger than `max_source_size` or `max_documents` | Exclude something, or raise the limit |
| `no-memory-directory` | `memory_path` is not a file system in memory, or it is full | The log says which one |
| `git-failed`, `job-error` | git started, and it did not end well | `comment` and the log |
| `directory-failed` | The directory cannot be read | Its path and its permissions |
| `store-failed` | The store did not take all the documents | The log. The next read writes what is missing |

## Commands and events

Each one asks for the permission `read-documents` with the source. The commands also need `__execute_command__`,
and the event needs `__subscribe_event__`, as in [the roles of the example](#doccenter-sources). A source that
the user cannot read has the same answer as a source that does not exist.

| Command | Parameters | What it gives |
|---|---|---|
| `list-sources` | — | The sources of the user, and how the last read of each one ended |
| `list-documents` | `source` | The fields of `list-sources`, but `documents` is here the list of the documents (`path`, `title`, `size`, `changed_at`) and not their number. Also the sections of the home page (`home`) and the files that are not served (`skipped`) |
| `get-document` | `source`, `document` | One document, with its `content` |
| `refresh-source` | `source` | Asks for a read. `reading` says if one is running now |

```bash
ycommand -c 'command-yuno yuno_role=doccenter service=doccenter command=get-document source=handbook document=news/one.md'
```

```json
{"source": "handbook", "path": "news/one.md", "title": "The first news", "size": 1043,
 "changed_at": 1798840923, "content": "# The first news\n\n…"}
```

```bash
ycommand -c 'command-yuno yuno_role=doccenter service=doccenter command=list-documents source=handbook'
```

```json
{"source": "handbook", "title": "The handbook", "commit": "3f0c6a…", "changed_at": 1798840923,
 "read_at": 1798840923, "result": "", "comment": "", "failed_at": 0, "reading": false,
 "documents": [{"path": "news/one.md", "title": "The first news", "size": 1043, "changed_at": 1798840923}],
 "home": [{"title": "News", "documents": [
     {"path": "news/one.md", "title": "The first news", "opening": "Today…", "changed_at": 1798840923}]}],
 "skipped": [{"path": "news/big.md", "cause": "too-big"}]}
```

```bash
ycommand -c 'command-yuno yuno_role=doccenter service=doccenter command=refresh-source source=handbook'
```

```json
{"source": "handbook", "title": "The handbook", "commit": "3f0c6a…", "changed_at": 1798840923,
 "read_at": 1798840923, "result": "", "comment": "", "failed_at": 0, "reading": true, "documents": 42}
```

The title is the first heading `# ` of the document. The `changed_at` of a
document is the date of the last commit that changed it, or the date of its file
in a source of type `directory`. The `changed_at` of a source is the time when
`doccenter` read its last change.

The event `EV_SOURCE_UPDATED` says the end of each read to every session that
subscribed and that can read that source. It has the fields of
`list-sources`, and `changed`. If `changed` is `true`, ask for the documents again:

```json
{"source": "handbook", "title": "The handbook", "commit": "91b7e2…", "changed_at": 1798844523,
 "read_at": 1798844523, "result": "", "comment": "", "failed_at": 0, "reading": false, "documents": 43,
 "changed": true}
```

(doccenter-page)=
## The page for the browser

`gui_doccenter` is the page: a home with the sections of each source, the tree of
its documents with a filter, and the document with its index. It is in
[`yunos-js`](https://github.com/artgins/yunos-js), the submodule `yunos/js` of the SDK. The same
build serves every installation, because the page, the login and the yuno have one
host name:

| Path | What answers |
|---|---|
| `/` | The files of the page |
| `/auth/` | [`auth_bff`](#yuno-auth_bff), the login |
| `/ws` | `doccenter` |

1. Build the page and send it to the node:

   ```bash
   cd /yuneta/development/yunetas/yunos/js/gui_doccenter
   npm ci && npm run build
   yunetas publish-gui dist --fqdn docs.example.com --exclude '*.map' --node prod
   ```

2. Add the site to nginx. The `Host` must keep the name that the browser wrote, because
   the yuno and the BFF compare it with the `Origin`:

   ```nginx
   server {
       listen      443 ssl;
       listen      [::]:443 ssl;
       http2       on;
       server_name docs.example.com;
       root        /yuneta/gui/docs.example.com;

       ssl_certificate     /yuneta/store/certs/docs.example.com.crt;
       ssl_certificate_key /yuneta/store/certs/private/docs.example.com.key;

       add_header Strict-Transport-Security "max-age=31536000" always;
       add_header X-Content-Type-Options    "nosniff" always;
       add_header X-Frame-Options           "DENY" always;
       add_header Referrer-Policy           "no-referrer" always;

       location / {
           try_files $uri $uri/ =404;
           expires -1;
       }
       location /assets/ {
           expires 1y;
       }
       location /auth/ {
           proxy_pass http://127.0.0.1:1840;
           proxy_set_header Host $http_host;
           proxy_set_header X-Real-IP $remote_addr;
       }
       location /ws {
           proxy_pass http://127.0.0.1:1640;
           proxy_http_version 1.1;
           proxy_set_header Upgrade $http_upgrade;
           proxy_set_header Connection "upgrade";
           proxy_set_header Host $http_host;
           proxy_read_timeout 1h;
       }
   }
   ```

3. Give `doccenter` its port, in its configuration. It listens on `127.0.0.1` only, and
   `__range__` is the number of sessions at the same time:

   ```json
   "services": [
       {
           "name": "__input_side__",
           "gclass": "C_IOGATE",
           "autostart": false,
           "autoplay": false,
           "children": [
               {
                   "name": "server_port",
                   "gclass": "C_TCP_S",
                   "kw": {
                       "url": "ws://127.0.0.1:1640",
                       "child_tree_filter": {
                           "kw": {"__gclass_name__": "C_CHANNEL", "__disabled__": false, "connected": false}
                       }
                   }
               }
           ],
           "[^^children^^]": {
               "__range__": [1, 50],
               "__vars__": {},
               "__content__": {
                   "name": "input-(^^__range__^^)",
                   "gclass": "C_CHANNEL",
                   "children": [
                       {
                           "name": "input-(^^__range__^^)",
                           "gclass": "C_IEVENT_SRV",
                           "children": [
                               {
                                   "name": "input-(^^__range__^^)",
                                   "gclass": "C_WEBSOCKET",
                                   "kw": {"iamServer": true},
                                   "children": [
                                       {"name": "input-(^^__range__^^)", "gclass": "C_TCP"}
                                   ]
                               }
                           ]
                       }
                   ]
               }
           }
       }
   ]
   ```

4. Say which tokens `doccenter` takes: the key of the identity provider, and the one client that
   can bring a user. See [The login keys](#authz-jwks).

   CAUTION: do not leave `Authz.accepted_clients` out. Without it, a token that the user gave to any other
   application of the same identity provider opens a session here too:

   ```json
   "global": {
       "Authz.jwks": [
           {
               "kid": "https://auth.example.com/realms/example",
               "use": "sig", "kty": "RSA", "alg": "RS256",
               "n": "…", "e": "AQAB"
           }
       ],
       "Authz.accepted_clients": ["docs.example.com"]
   }
   ```

5. Install an `auth_bff` on port 1840, with the same client. In the `kw` of its `C_AUTH_BFF`:

   ```json
   "issuer": "https://auth.example.com/realms/example/",
   "client_id": "docs.example.com",
   "allowed_origin": "https://docs.example.com",
   "client_address_header": "X-Real-IP",
   "max_login_failures": 5
   ```

Then give each reader their role. See [Who can read](#doccenter-readers).

(doccenter-browser)=
### What stays in the browser

| What | Where | Until when |
|---|---|---|
| The documents, their titles and the list | In the memory of the page, and in the log of its developer window while a trace is on | The logout, or the page is closed |
| The session | Two cookies that no script of the page can read | The logout, or they expire |
| The address of each page, with the path of the document | The history of the browser | The user deletes it |
| The language, the theme, the form of the menu, and the choice of the developer tools with its traces | `localStorage` | The user deletes them |

The developer window is off. The box "Developer tools" of the Preferences page adds the
entry "Developer" to the account menu. When the user clears the box, the window closes,
its traces stop and its log is cleared.

A logout in one tab ends the session in the other tabs of the browser too, also in a
tab that is still loading, and the address bar goes back to the home page. A new login
over an open session does the same in the other tabs. If the server did not end the
session, each tab says so, with the cause. When the session ends by itself, the
address stays, and the reader goes on in the same document after the next login.
If a trace wrote to the console of the browser, the logout clears it. A console that the
user set to keep its lines (*Preserve log*) keeps them.

A document travels in the websocket, so it is never in the cache of the browser. The
policy of the page lets it connect to its own host and to no other. A document is
data: its HTML is shown as text, an image of another site is shown as a link, and
a link to another site opens in another tab. An image that is a file of the source is not served, and the page
shows its text. An image inside the document (`data:image/png;base64,…`) is shown.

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
`"Authz.keys_file": ""`. The log then has a warning at each start. Do it only before the first start. If the store has
encrypted records, the yuno with no keys cannot read them, and it ends at its start. To go back to a plain store, see
[Go back to a plain store](#guide-encrypt-store).

What stays in clear in the disk, and what the design does about it:

| In clear | Why | What `doccenter` does |
|---|---|---|
| The key of each record | It is the name of a directory | The `id` of a document is a number. Its path, its title and its content are inside the record |
| The `id` of each source | It is the key of its record | Choose a name that says nothing private |
| The name of each user | It is the key of its record in the store of `C_AUTHZ` | |
| The log | Somebody must read it | It says how many documents are not served, and never the name of one. When a read of a repository fails, it has the text of git and ssh, and the readers of that source see the same text in `comment` |
| How many documents there are, when each one changed, and how much it takes | They are the number, the date and the size of the records | |

The memory of the machine has documents in clear while the yuno works. Two things can
write that memory to the disk:

| What | When | What to do |
|---|---|---|
| The core dump, `/var/crash/core.doccenter` | The yuno crashes. It has the documents that were in the memory, and never the keys | Delete it after you read it |
| The swap | The machine has little free memory. `/dev/shm` and the keys can go there too | Encrypt the swap of the node, or have none |

(doccenter-old-documents)=
A document that was deleted from its source stays in the store, encrypted, as
every record of an append-only store. To remove it, remove the store of the documents, and
the next read brings the documents of today.

:::{warning}
Remove only the directory `treedb_doccenter`. The directory beside it, `authzs`, has the
users and their roles. If you remove it, each reader that you made with `create-user` is lost.
:::

1. Read the `path` of the store whose `database` is `treedb_doccenter`:

   ```bash
   ycommand -c 'list-stores yuno_role=doccenter'
   ```

2. Stop the yuno, remove that directory, and start the yuno again:

   ```bash
   ycommand -c 'kill-yuno id=<id>'
   rm -r /yuneta/store/doccenter/<owner>/<realm>/treedb_doccenter
   ycommand -c 'run-yuno id=<id>'
   ```

3. If the store has [copies](#c-tranger-copy-directory), delete the ones that are older. They keep what the store had.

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
| `Authz.max_sessions_per_user` | 4 | The logins that a user can have open at the same time. The tabs of one browser are one login. A new one over the limit closes the oldest one. For another number for one user: `service=authz command=set-max-sessions username=ana@example.com max_sessions=8` |
| `Authz.trust_peer_ip` | `false` | nginx is on the same host, so the address of every browser is `127.0.0.1`. With `true`, each one enters as `yuneta`, who is root |

To see what each read does, set the trace levels `reads` of `C_DOCCENTER` and `read`
of `C_DOCUMENT_SOURCE`. They never show a content.
